// Android 原生宿主视图（Kotlin + StaticLayout + Canvas 硬件绘制 + 单 DirectByteBuffer 帧协议 + TalkBack）：
// - 每帧仅调用 1 次 nativeStep，从 DirectByteBuffer 顺序解码 KDL_* 指令，直驱 Android 硬件加速 Canvas；
// - 文字折行与省略号复用 StaticLayout.Builder，配合 C 侧 512 槽位缓存彻底消除滚动时的 JNI 与排版抖动；
// - 单个共享 EditText 按需切换单行 / 密码 / 多行模式，通过 BaseInputConnection.getComposingSpanStart 保护中文输入法拼音组词；
// - 自动监听 WindowInsets（状态栏挖孔 / 底部手势条）下发给 core_safe_insets，松手惯性由 postInvalidateOnAnimation 120Hz 驱动。
package dev.kuaw

import android.animation.ValueAnimator
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Rect
import android.graphics.RectF
import android.graphics.Typeface
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.text.Editable
import android.text.InputType
import android.text.Layout
import android.text.SpannableString
import android.text.Spanned
import android.text.StaticLayout
import android.text.TextPaint
import android.text.TextUtils
import android.text.TextWatcher
import android.text.style.BackgroundColorSpan
import android.text.style.ForegroundColorSpan
import android.text.style.MetricAffectingSpan
import android.util.TypedValue
import android.view.GestureDetector
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.WindowInsets
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityNodeInfo
import android.view.accessibility.AccessibilityNodeProvider
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.PopupMenu
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.ceil
import kotlin.math.max
import kotlin.math.roundToInt

class KuawView(
  context: Context,
  jsAssetOrPath: String = "",
) : FrameLayout(context) {

  companion object {
    init {
      System.loadLibrary("kuaw")
    }

    const val LIFE_ACTIVE = 1
    const val LIFE_INACTIVE = 2
    const val LIFE_BACKGROUND = 3
    const val LIFE_MEMORY_WARNING = 4

    private const val KDL_MAGIC = 0x4C44574B
    private const val KDL_VERSION = 3
    private const val KDL_END = 0
    private const val KDL_CLEAR = 1
    private const val KDL_RRECT = 2
    private const val KDL_TEXT = 3
    private const val KDL_SVG = 4
    private const val KDL_CLIP_PUSH = 5
    private const val KDL_CLIP_POP = 6
    private const val KDL_EDIT_SYNC = 7
    private const val KDL_IMAGE = 8
    private const val KDL_XFORM_PUSH = 9
    private const val KDL_XFORM_POP = 10
    private const val KAX_MAGIC = 0x5841574B
    private const val KDS_BOLD = 1
    private const val KDS_MONO = 2
    private const val KDS_NORMAL = 4
    private const val KDS_SANS = 8
    private val MONO_BOLD: Typeface = Typeface.create(Typeface.MONOSPACE, Typeface.BOLD)

    private fun typefaceOf(bold: Boolean, mono: Boolean): Typeface = when {
      mono -> if (bold) MONO_BOLD else Typeface.MONOSPACE
      else -> if (bold) Typeface.DEFAULT_BOLD else Typeface.DEFAULT
    }
  }

  /** 直接指定字体。系统的 StyleSpan 只会加粗、不会变回常规，外层是粗体时 `<Span :bold="false">` 就不生效 */
  private class FontSpan(private val face: Typeface) : MetricAffectingSpan() {
    override fun updateMeasureState(p: TextPaint) { p.typeface = face }
    override fun updateDrawState(p: TextPaint) { p.typeface = face }
  }

  fun interface FileDialogHandler {
    fun onFileDialog(isSave: Boolean, multi: Boolean, directory: Boolean, title: String, defaultName: String, reply: (String?) -> Unit)
  }

  fun interface ShareHandler {
    fun onShare(title: String, text: String, url: String, files: List<String>, reply: (Boolean, String) -> Unit)
  }

  var fileDialogHandler: FileDialogHandler? = null
  var shareHandler: ShareHandler? = null

  private val density: Float = resources.displayMetrics.density.coerceAtLeast(1f)
  private var dlBuffer: ByteBuffer = ByteBuffer.allocateDirect(256 * 1024).order(ByteOrder.LITTLE_ENDIAN)
  private var axBuffer: ByteBuffer = ByteBuffer.allocateDirect(64 * 1024).order(ByteOrder.LITTLE_ENDIAN)
  private val boxPaint = Paint(Paint.ANTI_ALIAS_FLAG)
  private val svgPaint = Paint(Paint.ANTI_ALIAS_FLAG)
  private val textPaint = TextPaint(Paint.ANTI_ALIAS_FLAG)
  private val tmpRect = RectF()
  private val svgPath = Path()
  private val bitmapCache = object : LinkedHashMap<Long, Bitmap>(64, 0.75f, true) {
    override fun removeEldestEntry(eldest: MutableMap.MutableEntry<Long, Bitmap>?): Boolean = size > 128
  }

  private var safeTop = 0f
  private var safeRight = 0f
  private var safeBottom = 0f
  private var safeLeft = 0f
  private var imeBottom = 0f

  private var suppressWatcher = false
  private var activeMode = -1
  private val sharedEdit = EditText(context).apply {
    background = null
    setPadding(0, 0, 0, 0)
    visibility = View.GONE
    imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_ACTION_DONE
    setOnEditorActionListener { _, actionId, _ ->
      if (activeMode != 2 && (actionId == EditorInfo.IME_ACTION_DONE || actionId == EditorInfo.IME_ACTION_SEARCH || actionId == EditorInfo.IME_ACTION_GO)) {
        val composing = text?.let { BaseInputConnection.getComposingSpanStart(it) != -1 } ?: false
        if (!composing) {
          nativeKey("Enter", 0)
          nativeBlurInput()
          postInvalidateOnAnimation()
        }
        true
      } else false
    }
    addTextChangedListener(object : TextWatcher {
      override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit
      override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) = Unit
      override fun afterTextChanged(s: Editable?) {
        if (suppressWatcher || s == null) return
        val composing = BaseInputConnection.getComposingSpanStart(s) != -1
        nativeOnInput(s.toString(), composing)
        postInvalidateOnAnimation()
      }
    })
  }

  private val gestureDetector = GestureDetector(context, object : GestureDetector.SimpleOnGestureListener() {
    override fun onLongPress(e: MotionEvent) {
      if (nativeLongPress(e.x / density, e.y / density)) {
        drainPendingCmds()
        postInvalidateOnAnimation()
      }
    }
  })

  init {
    setWillNotDraw(false)
    importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_YES
    addView(sharedEdit, LayoutParams(0, 0))
    nativeInit(jsAssetOrPath, density)
    syncReduceMotion()
  }

  override fun onDetachedFromWindow() {
    bitmapCache.clear()
    nativeDestroy()
    super.onDetachedFromWindow()
  }

  override fun onApplyWindowInsets(insets: WindowInsets): WindowInsets {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
      val sys = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
      val ime = insets.getInsets(WindowInsets.Type.ime())
      safeTop = sys.top / density
      safeRight = sys.right / density
      safeBottom = sys.bottom / density
      safeLeft = sys.left / density
      imeBottom = (ime.bottom / density).coerceAtLeast(0f)
    } else {
      @Suppress("DEPRECATION")
      safeTop = insets.systemWindowInsetTop / density
      @Suppress("DEPRECATION")
      safeRight = insets.systemWindowInsetRight / density
      @Suppress("DEPRECATION")
      val rawBot = insets.systemWindowInsetBottom / density
      if (rawBot > 96f) {
        imeBottom = rawBot
      } else {
        safeBottom = rawBot
        imeBottom = 0f
      }
      @Suppress("DEPRECATION")
      safeLeft = insets.systemWindowInsetLeft / density
    }
    nativeKeyboard(imeBottom)
    if (width > 0 && height > 0) {
      nativeResize(width / density, height / density, density, safeTop, safeRight, safeBottom, safeLeft)
      postInvalidateOnAnimation()
    }
    return insets
  }

  override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
    super.onSizeChanged(w, h, oldw, oldh)
    if (w > 0 && h > 0) {
      nativeResize(w / density, h / density, density, safeTop, safeRight, safeBottom, safeLeft)
    }
  }

  /** 业务线程交来新帧时由 C 侧调，可能在任意线程 */
  @Suppress("unused")
  fun requestFrame() = postInvalidateOnAnimation()

  /** 设置 → 无障碍 → 移除动画。回到前台时重读一遍，用户可能刚改过 */
  private fun syncReduceMotion() {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) nativeReduceMotion(!ValueAnimator.areAnimatorsEnabled())
  }

  override fun onWindowFocusChanged(hasWindowFocus: Boolean) {
    super.onWindowFocusChanged(hasWindowFocus)
    if (hasWindowFocus) syncReduceMotion()
  }

  /** 由宿主 Activity（onResume / onPause / onStop / onTrimMemory）同步应用前后台与内存告警生命周期 */
  fun notifyLifecycle(state: Int) {
    if (state == LIFE_ACTIVE) syncReduceMotion()
    nativeLifecycle(state)
    postInvalidateOnAnimation()
  }

  @Suppress("unused")
  fun measureText(raw: String, fontSizeDip: Float, bold: Boolean, mono: Boolean, maxWidthDip: Float, spans: IntArray?, out: FloatArray) {
    textPaint.textSize = fontSizeDip * density
    textPaint.typeface = typefaceOf(bold, mono)
    val text: CharSequence = if (spans == null) raw else SpannableString(raw).also {
      for (i in 0 until spans.size / 3) setFontSpan(it, spans[i * 3], spans[i * 3 + 1], spans[i * 3 + 2], bold, mono)
    }
    val single = maxWidthDip <= 0f && !raw.contains('\n')
    if (single && spans == null) {
      val fm = textPaint.fontMetrics
      out[0] = ceil(textPaint.measureText(raw) / density)
      out[1] = ceil((fm.descent - fm.ascent) / density)
      return
    }
    val availPx = if (maxWidthDip > 0f) ceil(maxWidthDip * density).toInt().coerceAtLeast(1) else 1_000_000
    val layout = StaticLayout.Builder.obtain(text, 0, text.length, textPaint, availPx)
      .setAlignment(Layout.Alignment.ALIGN_NORMAL)
      .setIncludePad(false)
      .build()
    var maxLine = 0f
    for (i in 0 until layout.lineCount) {
      maxLine = max(maxLine, layout.getLineWidth(i))
    }
    out[0] = ceil(maxLine / density)
    out[1] = ceil(layout.height / density)
  }

  /** kds 是 KDS_*。没写明的那一半跟着外层走 */
  private fun setFontSpan(s: SpannableString, start: Int, end: Int, kds: Int, bold: Boolean, mono: Boolean) {
    val b = if ((kds and KDS_BOLD) != 0) true else if ((kds and KDS_NORMAL) != 0) false else bold
    val m = if ((kds and KDS_MONO) != 0) true else if ((kds and KDS_SANS) != 0) false else mono
    setSpan(s, FontSpan(typefaceOf(b, m)), start, end)
  }

  private fun setSpan(s: SpannableString, what: Any, start: Int, end: Int) {
    val from = start.coerceIn(0, s.length)
    val to = end.coerceIn(from, s.length)
    if (to > from) s.setSpan(what, from, to, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
  }

  private fun rgbaToArgb(rgba: Int): Int {
    val a = rgba and 0xff
    val rgb = rgba ushr 8
    return (a shl 24) or rgb
  }

  private fun readBytesUtf8(b: ByteBuffer): String {
    val n = b.int
    val pad = (4 - (n and 3)) and 3
    if (n <= 0) {
      b.position(b.position() + pad)
      return ""
    }
    val arr = ByteArray(n)
    b.get(arr)
    b.position(b.position() + pad)
    return String(arr, Charsets.UTF_8)
  }

  override fun onDraw(canvas: Canvas) {
    super.onDraw(canvas)
    var packed = nativeStep(System.nanoTime(), dlBuffer)
    while (packed == 0 && dlBuffer.capacity() < 8 * 1024 * 1024) {
      dlBuffer = ByteBuffer.allocateDirect(dlBuffer.capacity() * 2).order(ByteOrder.LITTLE_ENDIAN)
      packed = nativeStep(System.nanoTime(), dlBuffer)
    }
    val byteLen = packed and 0x3fffffff
    val moving = (packed and (1 shl 30)) != 0 // 有动画或惯性滑行：还要下一帧
    if (byteLen >= 12) {
      dlBuffer.position(0)
      dlBuffer.limit(byteLen)
      if (dlBuffer.int == KDL_MAGIC) {
        val ver = dlBuffer.int
        check(ver == KDL_VERSION) { "KuawView.kt 和 libkuaw.so 不是同一个版本（$KDL_VERSION / $ver）：两个文件要一起换" }
        renderDisplayList(canvas, dlBuffer)
      }
      dlBuffer.clear()
    }
    drainPendingCmds()
    if (moving) postInvalidateOnAnimation()
  }

  private fun renderDisplayList(canvas: Canvas, b: ByteBuffer) {
    canvas.save()
    canvas.scale(density, density)
    loop@ while (b.hasRemaining()) {
      when (b.int) {
        KDL_END -> break@loop
        KDL_CLEAR -> canvas.drawColor(rgbaToArgb(b.int))
        KDL_RRECT -> {
          val x = b.float; val y = b.float; val w = b.float; val h = b.float
          val rad = b.float; val bw = b.float
          val bg = b.int; val border = b.int
          val inset = if (bw > 0f) bw * 0.5f else 0f
          tmpRect.set(x + inset, y + inset, x + w - inset, y + h - inset)
          if (tmpRect.width() > 0f && tmpRect.height() > 0f) {
            if ((bg and 0xff) != 0) {
              boxPaint.style = Paint.Style.FILL
              boxPaint.color = rgbaToArgb(bg)
              canvas.drawRoundRect(tmpRect, rad, rad, boxPaint)
            }
            if (bw > 0f && (border and 0xff) != 0) {
              boxPaint.style = Paint.Style.STROKE
              boxPaint.strokeWidth = bw
              boxPaint.color = rgbaToArgb(border)
              canvas.drawRoundRect(tmpRect, rad, rad, boxPaint)
            }
          }
        }
        KDL_TEXT -> {
          val x = b.float; val y = b.float; val w = b.float; val h = b.float; val fs = b.float
          val fg = b.int; val flags = b.int
          val raw = readBytesUtf8(b)
          val bold = (flags and 1) != 0
          val mono = (flags and 64) != 0
          val spanCount = b.int
          var str: CharSequence = raw
          if (spanCount > 0) {
            val rich = SpannableString(raw)
            for (i in 0 until spanCount) {
              val st = b.int; val ed = b.int; val sfg = b.int; val sbg = b.int; val kds = b.int
              if (sfg != 0) setSpan(rich, ForegroundColorSpan(rgbaToArgb(sfg)), st, ed)
              if (sbg != 0) setSpan(rich, BackgroundColorSpan(rgbaToArgb(sbg)), st, ed)
              if (kds != 0) setFontSpan(rich, st, ed, kds, bold, mono)
            }
            str = rich
          }
          if (str.isNotEmpty() && w > 0f && h > 0f) {
            val single = (flags and 2) != 0
            val ellip = (flags and 4) != 0
            val center = (flags and 8) != 0
            val vcenter = (flags and 16) != 0
            val right = (flags and 32) != 0
            textPaint.textSize = fs * density
            textPaint.typeface = typefaceOf(bold, mono)
            textPaint.color = rgbaToArgb(fg)
            val widthPx = ceil(w * density).toInt().coerceAtLeast(1)
            val builder = StaticLayout.Builder.obtain(str, 0, str.length, textPaint, widthPx)
              .setAlignment(when {
                right -> Layout.Alignment.ALIGN_OPPOSITE
                center -> Layout.Alignment.ALIGN_CENTER
                else -> Layout.Alignment.ALIGN_NORMAL
              })
              .setIncludePad(false)
            if (single) builder.setMaxLines(1)
            if (ellip) builder.setEllipsize(TextUtils.TruncateAt.END)
            val layout = builder.build()
            val topDip = if (vcenter) max(0f, (h - layout.height / density) * 0.5f) else 0f
            canvas.save()
            canvas.clipRect(x, y, x + w, y + h)
            canvas.translate(x, y + topDip)
            canvas.scale(1f / density, 1f / density)
            layout.draw(canvas)
            canvas.restore()
          }
        }
        KDL_SVG -> {
          val ox = b.float; val oy = b.float; val sc = b.float; val sw = b.float
          val fg = b.int; val mode = b.int; val ncmd = b.int
          svgPath.reset()
          for (i in 0 until ncmd) {
            val op = b.int
            val p0 = b.float; val p1 = b.float; val p2 = b.float
            val p3 = b.float; val p4 = b.float; val p5 = b.float
            when (op) {
              0 -> svgPath.moveTo(ox + p4 * sc, oy + p5 * sc)
              1 -> svgPath.lineTo(ox + p4 * sc, oy + p5 * sc)
              2 -> svgPath.cubicTo(ox + p0 * sc, oy + p1 * sc, ox + p2 * sc, oy + p3 * sc, ox + p4 * sc, oy + p5 * sc)
              3 -> svgPath.close()
            }
          }
          svgPaint.color = rgbaToArgb(fg)
          if ((mode and 2) != 0) {
            svgPath.fillType = if ((mode and 4) != 0) Path.FillType.EVEN_ODD else Path.FillType.WINDING
            svgPaint.style = Paint.Style.FILL
            canvas.drawPath(svgPath, svgPaint)
          }
          if ((mode and 1) != 0) {
            svgPaint.style = Paint.Style.STROKE
            svgPaint.strokeWidth = sw
            svgPaint.strokeCap = Paint.Cap.ROUND
            svgPaint.strokeJoin = Paint.Join.ROUND
            canvas.drawPath(svgPath, svgPaint)
          }
        }
        KDL_CLIP_PUSH -> {
          val x = b.float; val y = b.float; val w = b.float; val h = b.float; val scrollY = b.float
          canvas.save()
          canvas.clipRect(x, y, x + w, y + h)
          canvas.translate(0f, -scrollY)
        }
        KDL_CLIP_POP -> canvas.restore()
        KDL_XFORM_PUSH -> {
          val cx = b.float; val cy = b.float; val tx = b.float; val ty = b.float; val sc = b.float
          canvas.save()
          canvas.translate(cx + tx, cy + ty)
          canvas.scale(sc, sc)
          canvas.translate(-cx, -cy)
        }
        KDL_XFORM_POP -> canvas.restore()
        KDL_EDIT_SYNC -> {
          val vis = b.int != 0
          b.int
          val mode = b.int
          val dirty = b.int != 0
          val x = b.float; val y = b.float; val w = b.float; val h = b.float; val fs = b.float
          val fg = b.int
          val txt = readBytesUtf8(b)
          val hint = readBytesUtf8(b)
          syncSharedEdit(vis, mode and 0xff, typefaceOf((mode and 256) != 0, (mode and 512) != 0), dirty, x, y, w, h, fs, fg, txt, hint)
        }
        KDL_IMAGE -> {
          val nodeId = b.int
          val rev = b.int
          val cx = b.float; val cy = b.float; val cw = b.float; val ch = b.float; val rad = b.float
          val dx = b.float; val dy = b.float; val dw = b.float; val dh = b.float
          val alpha = b.float
          val hasPayload = b.int != 0
          val key = (nodeId.toLong() shl 32) or (rev.toLong() and 0xffffffffL)
          if (hasPayload) {
            val n = b.int
            val pad = (4 - (n and 3)) and 3
            if (n > 0) {
              val arr = ByteArray(n)
              b.get(arr)
              b.position(b.position() + pad)
              BitmapFactory.decodeByteArray(arr, 0, n)?.let { bitmapCache[key] = it }
            } else {
              b.position(b.position() + pad)
            }
          }
          val bmp = bitmapCache[key]
          if (bmp != null && dw > 0f && dh > 0f && cw > 0f && ch > 0f) {
            canvas.save()
            if (rad > 0f) {
              svgPath.reset()
              tmpRect.set(cx, cy, cx + cw, cy + ch)
              svgPath.addRoundRect(tmpRect, rad, rad, Path.Direction.CW)
              canvas.clipPath(svgPath)
            } else {
              canvas.clipRect(cx, cy, cx + cw, cy + ch)
            }
            tmpRect.set(dx, dy, dx + dw, dy + dh)
            boxPaint.isFilterBitmap = true
            boxPaint.alpha = (alpha * 255f + 0.5f).toInt().coerceIn(0, 255)
            canvas.drawBitmap(bmp, null, tmpRect, boxPaint)
            canvas.restore()
          }
        }
        else -> break@loop
      }
    }
    canvas.restore()
  }

  private fun syncSharedEdit(
    vis: Boolean, mode: Int, face: Typeface, dirty: Boolean,
    x: Float, y: Float, w: Float, h: Float, fs: Float, fg: Int,
    txt: String, hint: String,
  ) {
    if (!vis) {
      if (sharedEdit.visibility == View.VISIBLE) {
        sharedEdit.visibility = View.GONE
        val imm = context.getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
        imm?.hideSoftInputFromWindow(windowToken, 0)
      }
      return
    }
    if (mode != activeMode) {
      activeMode = mode
      suppressWatcher = true
      sharedEdit.inputType = when (mode) {
        1 -> InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
        2 -> InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE
        else -> InputType.TYPE_CLASS_TEXT
      }
      sharedEdit.isSingleLine = mode != 2
      sharedEdit.gravity = if (mode == 2) (Gravity.TOP or Gravity.START) else (Gravity.CENTER_VERTICAL or Gravity.START)
      suppressWatcher = false
    }
    sharedEdit.typeface = face // 要在 inputType 之后设：切到密码框时系统会自己换成等宽
    sharedEdit.setTextSize(TypedValue.COMPLEX_UNIT_DIP, fs)
    sharedEdit.setTextColor(rgbaToArgb(fg))
    sharedEdit.hint = hint
    if (dirty && sharedEdit.text?.toString() != txt) {
      suppressWatcher = true
      sharedEdit.setText(txt)
      sharedEdit.setSelection(txt.length)
      suppressWatcher = false
    }
    val lp = sharedEdit.layoutParams as LayoutParams
    val pxW = (w * density).roundToInt().coerceAtLeast(8)
    val pxH = (h * density).roundToInt().coerceAtLeast(16)
    val pxX = (x * density).roundToInt()
    val pxY = (y * density).roundToInt()
    if (lp.width != pxW || lp.height != pxH || lp.leftMargin != pxX || lp.topMargin != pxY) {
      lp.width = pxW
      lp.height = pxH
      lp.leftMargin = pxX
      lp.topMargin = pxY
      sharedEdit.layoutParams = lp
    }
    if (sharedEdit.visibility != View.VISIBLE) {
      sharedEdit.visibility = View.VISIBLE
      sharedEdit.requestFocus()
      val imm = context.getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
      imm?.showSoftInput(sharedEdit, InputMethodManager.SHOW_IMPLICIT)
    }
  }

  override fun onTouchEvent(event: MotionEvent): Boolean {
    gestureDetector.onTouchEvent(event)
    val act = when (event.actionMasked) {
      MotionEvent.ACTION_DOWN -> 0
      MotionEvent.ACTION_UP -> 1
      MotionEvent.ACTION_MOVE -> 2
      else -> 3
    }
    if (nativeTouch(act, event.x / density, event.y / density, event.eventTime * 1_000_000L)) {
      postInvalidateOnAnimation()
    }
    return true
  }

  private fun drainPendingCmds() {
    while (true) {
      val raw = nativeTakePendingCmd() ?: break
      val nl = raw.indexOf('\n')
      if (nl <= 0) continue
      val hdr = raw.substring(0, nl).split('\t')
      if (hdr.size < 4) continue
      val reqId = hdr[0].toIntOrNull() ?: continue
      val cmd = hdr[1].toIntOrNull() ?: continue
      val argA = hdr[2].toUIntOrNull() ?: 0u
      val argB = hdr[3].toUIntOrNull() ?: 0u
      val payload = raw.substring(nl + 1)
      when (cmd) {
        1 -> {
          val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
          val txt = cm?.primaryClip?.takeIf { it.itemCount > 0 }?.getItemAt(0)?.coerceToText(context)?.toString() ?: ""
          nativeReplyCmd(reqId, if (txt.isNotEmpty()) 1 else 0, txt)
          postInvalidateOnAnimation()
        }
        2 -> {
          val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
          cm?.setPrimaryClip(ClipData.newPlainText("kuaw", payload))
          nativeReplyCmd(reqId, 1, "")
          postInvalidateOnAnimation()
        }
        3 -> {
          val anchor = View(context)
          val fx = if (argA != 0xffffffffu) Float.fromBits(argA.toInt()) else 16f
          val fy = if (argB != 0xffffffffu) Float.fromBits(argB.toInt()) else 16f
          addView(anchor, LayoutParams(1, 1).apply {
            leftMargin = (fx * density).roundToInt()
            topMargin = (fy * density).roundToInt()
          })
          val pop = PopupMenu(context, anchor)
          val ids = HashMap<Int, String>()
          var idx = 1
          for (line in payload.split('\n')) {
            val parts = line.split('\t')
            if (parts.size < 3) continue
            val fl = parts[1].toIntOrNull() ?: 0
            if ((fl and 4) != 0) continue
            val title = if ((fl and 2) != 0) "✓ ${parts[2]}" else parts[2]
            val item = pop.menu.add(0, idx, idx, title)
            item.isEnabled = (fl and 1) == 0
            ids[idx] = parts[0]
            idx++
          }
          var picked = false
          pop.setOnMenuItemClickListener { item ->
            picked = true
            nativeReplyCmd(reqId, 1, ids[item.itemId] ?: "")
            postInvalidateOnAnimation()
            true
          }
          pop.setOnDismissListener {
            removeView(anchor)
            if (!picked) {
              nativeReplyCmd(reqId, 0, "")
              postInvalidateOnAnimation()
            }
          }
          pop.show()
        }
        4, 5 -> {
          val lines = payload.split('\n')
          val title = lines.getOrElse(0) { "" }
          val defName = lines.getOrElse(1) { "" }
          val h = fileDialogHandler
          if (h == null) {
            nativeReplyCmd(reqId, 0, "")
          } else {
            h.onFileDialog(cmd == 5, (argA and 1u) != 0u, (argA and 2u) != 0u, title, defName) { uriOrPath ->
              nativeReplyCmd(reqId, if (!uriOrPath.isNullOrEmpty()) 1 else 0, uriOrPath ?: "")
              postInvalidateOnAnimation()
            }
          }
        }
        6 -> {
          val timeoutMs = if (argA > 0u) argA.toInt() else 30_000
          Thread {
            try {
              val nl0 = payload.indexOf('\n')
              if (nl0 <= 0) throw IllegalArgumentException("非法 HTTP 请求头")
              val firstLine = payload.substring(0, nl0).trimEnd('\r')
              val sp = firstLine.indexOf(' ')
              if (sp <= 0) throw IllegalArgumentException("缺少 HTTP 方法与 URL")
              val method = firstLine.substring(0, sp).trim()
              val urlStr = firstLine.substring(sp + 1).trim()
              val sepIdx = payload.indexOf("\n\n", nl0)
              val hdrPart = if (sepIdx >= 0) payload.substring(nl0 + 1, sepIdx) else payload.substring(nl0 + 1)
              val bodyPart = if (sepIdx >= 0) payload.substring(sepIdx + 2) else ""
              val conn = (java.net.URL(urlStr).openConnection() as java.net.HttpURLConnection).apply {
                requestMethod = method
                connectTimeout = timeoutMs
                readTimeout = timeoutMs
                instanceFollowRedirects = true
              }
              for (line in hdrPart.split('\n')) {
                val trimmed = line.trimEnd('\r')
                val col = trimmed.indexOf(':')
                if (col > 0) {
                  conn.setRequestProperty(trimmed.substring(0, col).trim(), trimmed.substring(col + 1).trim())
                }
              }
              if (bodyPart.isNotEmpty() || method == "POST" || method == "PUT" || method == "PATCH") {
                conn.doOutput = true
                conn.outputStream.use { it.write(bodyPart.toByteArray(Charsets.UTF_8)) }
              }
              val code = conn.responseCode.coerceAtLeast(100)
              val sb = StringBuilder()
              for ((k, vals) in conn.headerFields) {
                if (k != null && vals != null) {
                  sb.append(k).append(": ").append(vals.joinToString(", ")).append('\n')
                }
              }
              sb.append('\n')
              val stream = if (code >= 400) (conn.errorStream ?: conn.inputStream) else conn.inputStream
              val bodyTxt = stream?.use { it.readBytes().toString(Charsets.UTF_8) } ?: ""
              sb.append(bodyTxt)
              conn.disconnect()
              post {
                nativeReplyCmd(reqId, code, sb.toString())
                postInvalidateOnAnimation()
              }
            } catch (e: Throwable) {
              val msg = e.message ?: "Android HTTP 请求失败"
              post {
                nativeReplyCmd(reqId, 0, msg)
                postInvalidateOnAnimation()
              }
            }
          }.start()
        }
        8 -> {
          (context as? android.app.Activity)?.title = payload
          nativeReplyCmd(reqId, 1, "")
        }
        18 -> {
          val n0 = payload.indexOf('\n')
          val n1 = if (n0 >= 0) payload.indexOf('\n', n0 + 1) else -1
          val n2 = if (n1 >= 0) payload.indexOf('\n', n1 + 1) else -1
          val title = if (n0 >= 0) payload.substring(0, n0) else payload
          val url = if (n0 >= 0 && n1 >= 0) payload.substring(n0 + 1, n1) else ""
          val filesRaw = if (n1 >= 0 && n2 >= 0) payload.substring(n1 + 1, n2) else ""
          val text = if (n2 >= 0) payload.substring(n2 + 1) else ""
          val files = if (filesRaw.isEmpty()) emptyList() else filesRaw.split('\t').filter { it.isNotEmpty() }
          val sh = shareHandler
          if (sh != null) {
            sh.onShare(title, text, url, files) { ok, activity ->
              nativeReplyCmd(reqId, if (ok) 1 else 0, activity)
              postInvalidateOnAnimation()
            }
          } else {
            val body = when {
              text.isNotEmpty() && url.isNotEmpty() -> "$text\n$url"
              text.isNotEmpty() -> text
              url.isNotEmpty() -> url
              else -> title
            }
            if (body.isEmpty() && files.isEmpty()) {
              nativeReplyCmd(reqId, 0, "")
            } else {
              try {
                val uris = ArrayList<Uri>(files.size)
                for (fp in files) {
                  uris.add(if (fp.startsWith("content:")) Uri.parse(fp) else Uri.fromFile(java.io.File(fp)))
                }
                val send = Intent(if (uris.size > 1) Intent.ACTION_SEND_MULTIPLE else Intent.ACTION_SEND).apply {
                  type = if (uris.isNotEmpty()) "*/*" else "text/plain"
                  if (title.isNotEmpty()) putExtra(Intent.EXTRA_SUBJECT, title)
                  if (body.isNotEmpty()) putExtra(Intent.EXTRA_TEXT, body)
                  if (uris.size == 1) {
                    putExtra(Intent.EXTRA_STREAM, uris[0])
                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                  } else if (uris.size > 1) {
                    putParcelableArrayListExtra(Intent.EXTRA_STREAM, uris)
                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                  }
                }
                val chooser = Intent.createChooser(send, title.ifEmpty { null }).apply {
                  if (context !is android.app.Activity) addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                }
                context.startActivity(chooser)
                nativeReplyCmd(reqId, 1, "android.intent.action.SEND")
              } catch (_: Throwable) {
                nativeReplyCmd(reqId, 0, "")
              }
            }
            postInvalidateOnAnimation()
          }
        }
        else -> nativeReplyCmd(reqId, 0, "")
      }
    }
  }

  private data class AxNode(
    val id: Int, val role: Int, val flags: Int,
    val x: Float, val y: Float, val w: Float, val h: Float,
    val label: String, val value: String, val hint: String,
  )

  private fun readAxNodes(): List<AxNode> {
    var len = nativeCollectAx(axBuffer)
    while (len == 0 && axBuffer.capacity() < 2 * 1024 * 1024) {
      axBuffer = ByteBuffer.allocateDirect(axBuffer.capacity() * 2).order(ByteOrder.LITTLE_ENDIAN)
      len = nativeCollectAx(axBuffer)
    }
    if (len < 8) return emptyList()
    axBuffer.position(0)
    axBuffer.limit(len)
    if (axBuffer.int != KAX_MAGIC) {
      axBuffer.clear()
      return emptyList()
    }
    val count = axBuffer.int
    val out = ArrayList<AxNode>(count)
    for (i in 0 until count) {
      val id = axBuffer.int
      val role = axBuffer.int
      val flags = axBuffer.int
      val x = axBuffer.float; val y = axBuffer.float; val w = axBuffer.float; val h = axBuffer.float
      val label = readBytesUtf8(axBuffer)
      val value = readBytesUtf8(axBuffer)
      val hint = readBytesUtf8(axBuffer)
      out.add(AxNode(id, role, flags, x, y, w, h, label, value, hint))
    }
    axBuffer.clear()
    return out
  }

  private val axProvider = object : AccessibilityNodeProvider() {
    override fun createAccessibilityNodeInfo(virtualViewId: Int): AccessibilityNodeInfo? {
      val nodes = readAxNodes()
      if (virtualViewId == HOST_VIEW_ID) {
        val root = AccessibilityNodeInfo.obtain(this@KuawView)
        onInitializeAccessibilityNodeInfo(root)
        for (n in nodes) root.addChild(this@KuawView, n.id)
        return root
      }
      val n = nodes.firstOrNull { it.id == virtualViewId } ?: return null
      val info = AccessibilityNodeInfo.obtain(this@KuawView, n.id)
      info.setParent(this@KuawView)
      info.packageName = context.packageName
      info.className = when (n.role) {
        3 -> "android.widget.Button"
        4 -> "android.widget.EditText"
        5 -> "android.widget.ImageView"
        else -> "android.widget.TextView"
      }
      info.contentDescription = n.label.ifEmpty { n.hint }
      if (n.value.isNotEmpty()) info.text = n.value
      info.isPassword = (n.flags and 2) != 0
      info.isFocused = (n.flags and 1) != 0
      info.isEnabled = true
      info.isVisibleToUser = true
      if (n.role == 3 || n.role == 4) {
        info.isClickable = true
        info.addAction(AccessibilityNodeInfo.AccessibilityAction.ACTION_CLICK)
      }
      val loc = IntArray(2)
      getLocationOnScreen(loc)
      val r = Rect(
        loc[0] + (n.x * density).roundToInt(),
        loc[1] + (n.y * density).roundToInt(),
        loc[0] + ((n.x + n.w) * density).roundToInt(),
        loc[1] + ((n.y + n.h) * density).roundToInt(),
      )
      info.setBoundsInScreen(r)
      return info
    }

    override fun performAction(virtualViewId: Int, action: Int, arguments: Bundle?): Boolean {
      if (virtualViewId == HOST_VIEW_ID) return performAccessibilityAction(action, arguments)
      if (action == AccessibilityNodeInfo.ACTION_CLICK) {
        if (nativeAxPress(virtualViewId)) {
          sendAccessibilityEvent(AccessibilityEvent.TYPE_VIEW_CLICKED)
          postInvalidateOnAnimation()
          return true
        }
      }
      return false
    }
  }

  override fun onKeyDown(keyCode: Int, event: android.view.KeyEvent): Boolean {
    val k = when (keyCode) {
      android.view.KeyEvent.KEYCODE_TAB -> "Tab"
      android.view.KeyEvent.KEYCODE_ENTER, android.view.KeyEvent.KEYCODE_NUMPAD_ENTER -> "Enter"
      android.view.KeyEvent.KEYCODE_ESCAPE -> "Escape"
      android.view.KeyEvent.KEYCODE_DPAD_UP -> "ArrowUp"
      android.view.KeyEvent.KEYCODE_DPAD_DOWN -> "ArrowDown"
      android.view.KeyEvent.KEYCODE_DPAD_LEFT -> "ArrowLeft"
      android.view.KeyEvent.KEYCODE_DPAD_RIGHT -> "ArrowRight"
      android.view.KeyEvent.KEYCODE_PAGE_UP -> "PageUp"
      android.view.KeyEvent.KEYCODE_PAGE_DOWN -> "PageDown"
      android.view.KeyEvent.KEYCODE_MOVE_HOME -> "Home"
      android.view.KeyEvent.KEYCODE_MOVE_END -> "End"
      android.view.KeyEvent.KEYCODE_SLASH -> "/"
      else -> {
        val ch = event.unicodeChar
        if (ch in 0x21..0x7e) ch.toChar().lowercaseChar().toString() else null
      }
    }
    if (k != null) {
      var mods = 0
      if (event.isCtrlPressed) mods = mods or 1 or 16
      if (event.isMetaPressed) mods = mods or 2
      if (event.isAltPressed) mods = mods or 4
      if (event.isShiftPressed) mods = mods or 8
      if (nativeKey(k, mods)) {
        postInvalidateOnAnimation()
        return true
      }
    }
    return super.onKeyDown(keyCode, event)
  }

  override fun getAccessibilityNodeProvider(): AccessibilityNodeProvider = axProvider

  private external fun nativeInit(jsPath: String, scale: Float)
  private external fun nativeReduceMotion(on: Boolean)
  private external fun nativeDestroy()
  private external fun nativeResize(w: Float, h: Float, scale: Float, top: Float, right: Float, bottom: Float, left: Float)
  private external fun nativeKeyboard(heightDip: Float)
  private external fun nativeLifecycle(state: Int)
  private external fun nativeStep(nowNs: Long, directBuf: ByteBuffer): Int
  private external fun nativeTouch(action: Int, x: Float, y: Float, timeNs: Long): Boolean
  private external fun nativeLongPress(x: Float, y: Float): Boolean
  private external fun nativeOnInput(text: String, composing: Boolean)
  private external fun nativeBlurInput()
  private external fun nativeKey(key: String, mods: Int): Boolean
  private external fun nativeCollectAx(directBuf: ByteBuffer): Int
  private external fun nativeAxPress(id: Int): Boolean
  private external fun nativeTakePendingCmd(): String?
  private external fun nativeReplyCmd(reqId: Int, ok: Int, payload: String)
}
