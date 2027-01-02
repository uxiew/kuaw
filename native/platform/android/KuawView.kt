// Android 原生宿主视图（Kotlin + StaticLayout + Canvas 硬件绘制 + 单 DirectByteBuffer 帧协议 + TalkBack）：
// - 每帧仅调用 1 次 nativeStep，从 DirectByteBuffer 顺序解码 KDL_* 指令，直驱 Android 硬件加速 Canvas；
// - 文字折行与省略号复用 StaticLayout.Builder，配合 C 侧 512 槽位缓存彻底消除滚动时的 JNI 与排版抖动；
// - 单个共享 EditText 按需切换单行 / 密码 / 多行模式，通过 BaseInputConnection.getComposingSpanStart 保护中文输入法拼音组词；
// - 自动监听 WindowInsets（状态栏挖孔 / 底部手势条）下发给 core_safe_insets，松手惯性由 postInvalidateOnAnimation 120Hz 驱动；
// - 内置零 AndroidX 依赖的 KuawFileProvider（修复 API 24+ 分享本地附件 FileUriExposedException）与系统 TLS 流式 HttpURLConnection。
package dev.kuaw

import android.animation.ValueAnimator
import android.app.Activity
import android.content.ClipData
import android.content.ClipboardManager
import android.content.ContentProvider
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.database.Cursor
import android.database.MatrixCursor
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
import android.os.Handler
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.provider.OpenableColumns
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
import android.util.Base64
import android.util.TypedValue
import android.view.GestureDetector
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityNodeInfo
import android.view.accessibility.AccessibilityNodeProvider
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.webkit.JavascriptInterface
import android.webkit.MimeTypeMap
import android.webkit.WebChromeClient
import android.webkit.WebResourceError
import android.webkit.WebResourceRequest
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.PopupMenu
import java.io.File
import java.io.FileNotFoundException
import java.net.HttpURLConnection
import java.net.URL
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.Collections
import java.util.concurrent.ConcurrentHashMap
import kotlin.math.ceil
import kotlin.math.max
import kotlin.math.roundToInt

/**
 * 零第三方依赖的只读文件分享 ContentProvider（替代 AndroidX FileProvider，避免 Android 7.0+ FileUriExposedException）。
 * 仅允许暴露应用私有沙盒（filesDir / cacheDir / externalFilesDir / externalCacheDir）与系统临时目录下的规范化文件，严格阻断目录穿越。
 */
class KuawFileProvider : ContentProvider() {
  companion object {
    const val AUTHORITY_SUFFIX = ".kuaw.fileprovider"
    private const val KUAW_HTTP_MAX_BODY = 32 * 1024 * 1024

    fun authorityOf(context: Context): String = context.packageName + AUTHORITY_SUFFIX

    fun mimeOf(fileName: String): String {
      val dot = fileName.lastIndexOf('.')
      val ext = if (dot >= 0 && dot + 1 < fileName.length) fileName.substring(dot + 1).lowercase() else ""
      return if (ext.isNotEmpty()) {
        MimeTypeMap.getSingleton().getMimeTypeFromExtension(ext) ?: "application/octet-stream"
      } else {
        "application/octet-stream"
      }
    }

    internal fun rootsOf(context: Context): List<Pair<String, File>> {
      val list = ArrayList<Pair<String, File>>(5)
      fun addRoot(tag: String, dir: File?) {
        if (dir == null) return
        try {
          list.add(tag to dir.canonicalFile)
        } catch (_: Throwable) {}
      }
      addRoot("files", context.filesDir)
      addRoot("cache", context.cacheDir)
      addRoot("ext_files", context.getExternalFilesDir(null))
      addRoot("ext_cache", context.externalCacheDir)
      addRoot("tmp", System.getProperty("java.io.tmpdir")?.let { File(it) })
      return list
    }

    fun uriForFile(context: Context, rawPath: String): Uri {
      val target = File(rawPath).canonicalFile
      if (!target.exists() || !target.isFile) {
        throw FileNotFoundException("分享附件不存在: $rawPath")
      }
      val tPath = target.path
      for ((tag, root) in rootsOf(context)) {
        val pfx = if (root.path.endsWith(File.separator)) root.path else root.path + File.separator
        if (tPath.startsWith(pfx)) {
          val rel = tPath.substring(pfx.length).replace(File.separatorChar, '/')
          val b = Uri.Builder().scheme("content").authority(authorityOf(context)).appendPath(tag)
          for (seg in rel.split('/')) {
            if (seg.isNotEmpty()) b.appendPath(seg)
          }
          return b.build()
        }
      }
      throw SecurityException("禁止分享沙盒白名单目录之外的文件: $rawPath")
    }
  }

  private fun resolve(uri: Uri): File {
    val ctx = context ?: throw SecurityException("KuawFileProvider 未就绪")
    val segs = uri.pathSegments
    if (segs == null || segs.size < 2) throw FileNotFoundException("非法分享 URI: $uri")
    val tag = segs[0]
    val root = rootsOf(ctx).firstOrNull { it.first == tag }?.second
      ?: throw SecurityException("未知分享根目录标识: $tag")
    val relPath = segs.subList(1, segs.size).joinToString(File.separator)
    val candidate = File(root, relPath).canonicalFile
    val pfx = if (root.path.endsWith(File.separator)) root.path else root.path + File.separator
    if (!candidate.path.startsWith(pfx) || !candidate.isFile) {
      throw SecurityException("拒绝越界或不存在的文件访问: $uri")
    }
    return candidate
  }

  override fun onCreate(): Boolean = true

  override fun getType(uri: Uri): String = mimeOf(resolve(uri).name)

  override fun query(
    uri: Uri,
    projection: Array<out String>?,
    selection: String?,
    selectionArgs: Array<out String>?,
    sortOrder: String?,
  ): Cursor {
    val file = resolve(uri)
    val cols = projection ?: arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE)
    val outCols = ArrayList<String>(cols.size)
    val outVals = ArrayList<Any?>(cols.size)
    for (col in cols) {
      when (col) {
        OpenableColumns.DISPLAY_NAME -> {
          outCols.add(OpenableColumns.DISPLAY_NAME)
          outVals.add(file.name)
        }
        OpenableColumns.SIZE -> {
          outCols.add(OpenableColumns.SIZE)
          outVals.add(file.length())
        }
      }
    }
    val cursor = MatrixCursor(outCols.toTypedArray(), 1)
    cursor.addRow(outVals.toArray())
    return cursor
  }

  override fun openFile(uri: Uri, mode: String): ParcelFileDescriptor {
    if (mode != "r") throw SecurityException("KuawFileProvider 仅允许只读访问")
    return ParcelFileDescriptor.open(resolve(uri), ParcelFileDescriptor.MODE_READ_ONLY)
  }

  override fun insert(uri: Uri, values: ContentValues?): Uri? = throw UnsupportedOperationException("只读 Provider")
  override fun delete(uri: Uri, selection: String?, selectionArgs: Array<out String>?): Int = throw UnsupportedOperationException("只读 Provider")
  override fun update(uri: Uri, values: ContentValues?, selection: String?, selectionArgs: Array<out String>?): Int = throw UnsupportedOperationException("只读 Provider")
}

class KuawView(
  context: Context,
  jsAssetOrPath: String = "",
) : FrameLayout(context) {

  companion object {
    init {
      System.loadLibrary("kuaw")
    }

    // 请求是 JS 发的，JS 跟着进程走。放在视图里的话，界面一重建请求就断了，新界面也没法取消旧界面发的
    private val activeHttp = ConcurrentHashMap<Int, HttpURLConnection>()
    private val abortedHttp = Collections.newSetFromMap(ConcurrentHashMap<Int, Boolean>())

    const val LIFE_ACTIVE = 1
    const val LIFE_INACTIVE = 2
    const val LIFE_BACKGROUND = 3
    const val LIFE_MEMORY_WARNING = 4

    const val CMD_CLIP_GET = 1
    const val CMD_CLIP_SET = 2
    const val CMD_MENU = 3
    const val CMD_OPEN_FILE = 4
    const val CMD_SAVE_FILE = 5
    const val CMD_HTTP = 6
    const val CMD_TITLE = 8
    const val CMD_HTTP_STREAM = 10
    const val CMD_HTTP_ABORT = 11
    const val CMD_SHARE = 18
    const val CMD_SHELL = 19
    const val CMD_ALERT = 20
    const val CMD_APP = 21
    private const val APP_OP_BACK = 8L
    private const val KMOD_BACK = 32

    const val WV_OP_PROBE = 0
    const val WV_OP_CREATE = 1
    const val WV_OP_DESTROY = 2
    const val WV_OP_GEOM = 3
    const val WV_OP_LOAD_URL = 4
    const val WV_OP_LOAD_HTML = 5
    const val WV_OP_RELOAD = 6
    const val WV_OP_BACK = 7
    const val WV_OP_FORWARD = 8
    const val WV_OP_EVAL = 9
    const val WV_OP_INSPECT = 10

    const val WV_EV_MESSAGE = 1
    const val WV_EV_LOAD = 2
    const val WV_EV_TITLE = 3
    const val WV_EV_ERROR = 4

    private const val KUAW_HTTP_MAX_BODY = 32 * 1024 * 1024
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
    private const val KDL_ROTATE_PUSH = 11
    private const val KDL_BLIT_ARGB = 12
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

  private data class ParsedHttpEnvelope(
    val method: String,
    val url: String,
    val headers: List<Pair<String, String>>,
    val body: ByteArray,
  )

  private class WvHolder(
    val clip: FrameLayout,
    val webView: WebView,
    val preambleJs: String,
  )

  private inner class KuawJsBridge(private val wvId: Int) {
    @JavascriptInterface
    fun postMessage(msg: String?) {
      val text = msg ?: ""
      mainHandler.post {
        if (webViews.containsKey(wvId)) {
          nativeWebViewEvent(wvId, WV_EV_MESSAGE, text, "", false, false)
        }
      }
    }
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
  private val mainHandler = Handler(Looper.getMainLooper())
  private val mainTaskRunner = Runnable { nativeDrainMainTasks() }
  private val webViews = HashMap<Int, WvHolder>()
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
    nativeSetDataDir(context.filesDir.absolutePath)
    KuawPlugins.attach(context) // 必须早于 nativeInit：JS 一启动就可能调插件
    nativeInit(jsAssetOrPath, density)
    syncReduceMotion()
  }

  override fun onDetachedFromWindow() {
    mainHandler.removeCallbacks(mainTaskRunner)
    destroyAllWebViews()
    bitmapCache.clear()
    KuawPlugins.detach(context)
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

  /** 业务线程交来新帧或新平台命令时由 C 侧调，可能在任意线程 */
  @Suppress("unused")
  fun requestFrame() = postInvalidateOnAnimation()

  /** wss:// 用：连上对方，再和 fd 那头的 C 代码互相转发。连好了返回 null，否则返回出错说明。由 C 侧的网络线程调，可以慢慢等 */
  @Suppress("unused")
  fun tlsOpen(host: String, port: Int, fd: Int): String? {
    var fdOwner: ParcelFileDescriptor? = null
    val raw = java.net.Socket()
    val tls = try {
      fdOwner = ParcelFileDescriptor.adoptFd(fd)
      raw.apply { connect(java.net.InetSocketAddress(host, port), 30_000); tcpNoDelay = true; soTimeout = 30_000 }
      (javax.net.ssl.SSLSocketFactory.getDefault() as javax.net.ssl.SSLSocketFactory).createSocket(raw, host, port, true).let { it as javax.net.ssl.SSLSocket }.apply {
        sslParameters = sslParameters.apply { endpointIdentificationAlgorithm = "HTTPS" } // 默认只验证书真假，不验是不是这个网站的
        startHandshake()
        soTimeout = 0
      }
    } catch (t: Throwable) { // 这里是 C 的线程，漏出去一个异常整个应用就崩了
      try { fdOwner?.close(); raw.close() } catch (_: Throwable) {}
      return t.message ?: t.javaClass.simpleName
    }
    val local = fdOwner!!
    val left = java.util.concurrent.atomic.AtomicInteger(2)
    fun pump(from: java.io.InputStream, to: java.io.OutputStream) = Thread {
      try {
        val buf = ByteArray(65536)
        while (true) { val n = from.read(buf); if (n < 0) break; to.write(buf, 0, n); to.flush() }
      } catch (_: Exception) {}
      // 一头断了，另一头也要断。只 close 叫不醒正在等的那个线程，要 shutdown
      try { android.system.Os.shutdown(local.fileDescriptor, android.system.OsConstants.SHUT_RDWR) } catch (_: Exception) {}
      try { tls.close() } catch (_: Exception) {}
      if (left.decrementAndGet() == 0) local.close()
    }.start()
    pump(java.io.FileInputStream(local.fileDescriptor), tls.outputStream)
    pump(tls.inputStream, java.io.FileOutputStream(local.fileDescriptor))
    return null
  }

  /** 扩展后台工作线程投递主线程 UI 任务时由 C 侧调用，确保即使当前未处于动画重绘循环也立即在 UI Looper 执行 */
  @Suppress("unused")
  fun scheduleMainTasks() {
    mainHandler.post(mainTaskRunner)
  }

  private fun buildWebViewPreamble(initScript: String): String {
    val initBody = if (initScript.isNotEmpty()) "try{$initScript\n}catch(_){}" else ""
    return "(function(){" +
      "if(!window.kuaw||!window.kuaw.__bridged){" +
      "var ls=[];" +
      "window.kuaw={" +
      "__bridged:true," +
      "postMessage:function(m){" +
      "var s=typeof m==='string'?m:JSON.stringify(m===undefined?null:m);" +
      "if(window.__kuawAndroid&&typeof window.__kuawAndroid.postMessage==='function'){" +
      "window.__kuawAndroid.postMessage(s===undefined?'null':String(s));" +
      "}" +
      "}," +
      "onMessage:function(fn){" +
      "if(typeof fn==='function')ls.push(fn);" +
      "return function(){var i=ls.indexOf(fn);if(i>=0)ls.splice(i,1);};" +
      "}," +
      "_deliver:function(s){" +
      "for(var i=0;i<ls.length;i++){try{ls[i](s);}catch(_){}}" +
      "try{window.dispatchEvent(new MessageEvent('kuaw-message',{data:s}));}catch(_){}" +
      "}" +
      "};" +
      "}" +
      "if(!window.__kuawInitApplied){" +
      "window.__kuawInitApplied=true;" +
      initBody +
      "}" +
      "})();"
  }

  private fun escapeJsForInlineEval(js: String): String {
    val sb = StringBuilder(js.length + 32)
    for (ch in js) {
      when (ch) {
        '\\' -> sb.append("\\\\")
        '"' -> sb.append("\\\"")
        '/' -> sb.append("\\/")
        '\n' -> sb.append("\\n")
        '\r' -> sb.append("\\r")
        '\t' -> sb.append("\\t")
        '\u2028' -> sb.append("\\u2028")
        '\u2029' -> sb.append("\\u2029")
        else -> sb.append(ch)
      }
    }
    return sb.toString()
  }

  private fun injectPreambleIntoHtml(rawHtml: String, preambleJs: String): String {
    val tag = "<script>(0,eval)(\"${escapeJsForInlineEval(preambleJs)}\");</script>"
    val lower = rawHtml.lowercase()
    val headIdx = lower.indexOf("<head")
    if (headIdx >= 0) {
      val gt = rawHtml.indexOf('>', headIdx)
      if (gt >= 0) return rawHtml.substring(0, gt + 1) + tag + rawHtml.substring(gt + 1)
    }
    val htmlIdx = lower.indexOf("<html")
    if (htmlIdx >= 0) {
      val gt = rawHtml.indexOf('>', htmlIdx)
      if (gt >= 0) return rawHtml.substring(0, gt + 1) + tag + rawHtml.substring(gt + 1)
    }
    val docIdx = lower.indexOf("<!doctype")
    if (docIdx >= 0) {
      val gt = rawHtml.indexOf('>', docIdx)
      if (gt >= 0) return rawHtml.substring(0, gt + 1) + tag + rawHtml.substring(gt + 1)
    }
    return tag + rawHtml
  }

  private fun destroySingleWebView(wvId: Int) {
    val h = webViews.remove(wvId) ?: return
    try {
      h.webView.stopLoading()
      h.webView.removeJavascriptInterface("__kuawAndroid")
      h.webView.webChromeClient = null
      h.webView.webViewClient = WebViewClient()
      h.clip.removeAllViews()
      removeView(h.clip)
      h.webView.destroy()
    } catch (_: Throwable) {}
  }

  private fun destroyAllWebViews() {
    if (webViews.isEmpty()) return
    val ids = ArrayList(webViews.keys)
    for (id in ids) destroySingleWebView(id)
  }

  /** 由 C 侧 WV_ANDROID_OPS 在 UI 主线程同步分派全部 android.webkit.WebView 生命周期、几何裁剪、导航与 JS 求值操作 */
  @Suppress("unused", "SetJavaScriptEnabled")
  fun webViewOp(op: Int, wvId: Int, auxId: Int, s1: String?, s2: String?, geom: FloatArray?): String? {
    return when (op) {
      WV_OP_PROBE -> "1"
      WV_OP_CREATE -> {
        destroySingleWebView(wvId)
        try {
          val preamble = buildWebViewPreamble(s2 ?: "")
          val clip = FrameLayout(context).apply {
            clipChildren = true
            clipToPadding = true
            visibility = View.INVISIBLE
          }
          val wv = WebView(context).apply {
            settings.javaScriptEnabled = true
            settings.domStorageEnabled = true
            settings.allowFileAccess = false
            settings.allowContentAccess = false
            if (!s1.isNullOrEmpty()) settings.userAgentString = s1
            addJavascriptInterface(KuawJsBridge(wvId), "__kuawAndroid")
            webChromeClient = object : WebChromeClient() {
              override fun onReceivedTitle(view: WebView?, title: String?) {
                if (!webViews.containsKey(wvId) || title.isNullOrEmpty()) return
                nativeWebViewEvent(wvId, WV_EV_TITLE, title, view?.url ?: "", false, false)
              }
            }
            webViewClient = object : WebViewClient() {
              override fun onPageStarted(view: WebView?, url: String?, favicon: Bitmap?) {
                if (!webViews.containsKey(wvId) || view == null) return
                view.evaluateJavascript(preamble, null)
              }
              override fun onPageFinished(view: WebView?, url: String?) {
                if (!webViews.containsKey(wvId) || view == null) return
                view.evaluateJavascript(preamble) {
                  if (webViews.containsKey(wvId)) {
                    nativeWebViewEvent(
                      wvId,
                      WV_EV_LOAD,
                      view.url ?: url ?: "",
                      view.title ?: "",
                      view.canGoBack(),
                      view.canGoForward(),
                    )
                  }
                }
              }
              override fun onReceivedError(view: WebView?, request: WebResourceRequest?, error: WebResourceError?) {
                if (!webViews.containsKey(wvId) || request?.isForMainFrame != true) return
                val errUrl = request.url?.toString() ?: view?.url ?: ""
                val desc = error?.description?.toString()?.takeIf { it.isNotEmpty() } ?: "Android WebView 导航失败"
                nativeWebViewEvent(wvId, WV_EV_ERROR, errUrl, desc, false, false)
              }
            }
          }
          clip.addView(wv, LayoutParams(1, 1))
          addView(clip, LayoutParams(1, 1))
          if (sharedEdit.visibility == View.VISIBLE) sharedEdit.bringToFront()
          webViews[wvId] = WvHolder(clip, wv, preamble)
          "1"
        } catch (_: Throwable) {
          null
        }
      }
      WV_OP_DESTROY -> {
        destroySingleWebView(wvId)
        "1"
      }
      WV_OP_GEOM -> {
        val h = webViews[wvId] ?: return null
        if (geom == null || geom.size < 8) return null
        val vis = auxId != 0
        if (!vis) {
          if (h.clip.visibility != View.INVISIBLE) h.clip.visibility = View.INVISIBLE
          return "1"
        }
        val bx = geom[0]; val by = geom[1]; val bw = geom[2]; val bh = geom[3]
        val cx = geom[4]; val cy = geom[5]; val cw = geom[6]; val ch = geom[7]
        val clipLp = h.clip.layoutParams as LayoutParams
        val cLeft = (cx * density).roundToInt()
        val cTop = (cy * density).roundToInt()
        val cW = (cw * density).roundToInt().coerceAtLeast(1)
        val cH = (ch * density).roundToInt().coerceAtLeast(1)
        if (clipLp.leftMargin != cLeft || clipLp.topMargin != cTop || clipLp.width != cW || clipLp.height != cH) {
          clipLp.leftMargin = cLeft
          clipLp.topMargin = cTop
          clipLp.width = cW
          clipLp.height = cH
          h.clip.layoutParams = clipLp
        }
        val wvLp = h.webView.layoutParams as LayoutParams
        val wLeft = ((bx - cx) * density).roundToInt()
        val wTop = ((by - cy) * density).roundToInt()
        val wW = (bw * density).roundToInt().coerceAtLeast(1)
        val wH = (bh * density).roundToInt().coerceAtLeast(1)
        if (wvLp.leftMargin != wLeft || wvLp.topMargin != wTop || wvLp.width != wW || wvLp.height != wH) {
          wvLp.leftMargin = wLeft
          wvLp.topMargin = wTop
          wvLp.width = wW
          wvLp.height = wH
          h.webView.layoutParams = wvLp
        }
        if (h.clip.visibility != View.VISIBLE) h.clip.visibility = View.VISIBLE
        "1"
      }
      WV_OP_LOAD_URL -> {
        val h = webViews[wvId] ?: return null
        if (!s1.isNullOrEmpty()) h.webView.loadUrl(s1)
        "1"
      }
      WV_OP_LOAD_HTML -> {
        val h = webViews[wvId] ?: return null
        val base = if (s2.isNullOrEmpty()) "about:blank" else s2
        val fullHtml = injectPreambleIntoHtml(s1 ?: "", h.preambleJs)
        h.webView.loadDataWithBaseURL(base, fullHtml, "text/html", "UTF-8", null)
        "1"
      }
      WV_OP_RELOAD -> {
        val h = webViews[wvId] ?: return null
        h.webView.reload()
        "1"
      }
      WV_OP_BACK -> {
        val h = webViews[wvId] ?: return null
        if (h.webView.canGoBack()) {
          h.webView.goBack()
          "1"
        } else "0"
      }
      WV_OP_FORWARD -> {
        val h = webViews[wvId] ?: return null
        if (h.webView.canGoForward()) {
          h.webView.goForward()
          "1"
        } else "0"
      }
      WV_OP_EVAL -> {
        val h = webViews[wvId] ?: return null
        val code = s1 ?: "null"
        if (auxId == 0) {
          h.webView.evaluateJavascript(code, null)
        } else {
          h.webView.evaluateJavascript(code) { rawJson ->
            nativeWebViewEvalDone(auxId, 1, rawJson ?: "null")
          }
        }
        "1"
      }
      WV_OP_INSPECT -> {
        val h = webViews[wvId] ?: return null
        val mounted = if (h.clip.parent != null) 1 else 0
        val vis = if (h.clip.visibility == View.VISIBLE) 1 else 0
        val back = if (h.webView.canGoBack()) 1 else 0
        val fwd = if (h.webView.canGoForward()) 1 else 0
        val lp = h.clip.layoutParams as LayoutParams
        val cx = lp.leftMargin / density
        val cy = lp.topMargin / density
        val cw = lp.width.coerceAtLeast(0) / density
        val ch = lp.height.coerceAtLeast(0) / density
        val liveUrl = (h.webView.url ?: "").replace('\n', ' ').replace('\r', ' ')
        val liveTitle = (h.webView.title ?: "").replace('\n', ' ').replace('\r', ' ')
        "$mounted,$vis,$back,$fwd,$cx,$cy,$cw,$ch\n$liveUrl\n$liveTitle"
      }
      else -> null
    }
  }

  /** 设置 → 无障碍 → 移除动画。回到前台时重读一遍，用户可能刚改过 */
  private fun syncReduceMotion() {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) nativeReduceMotion(!ValueAnimator.areAnimatorsEnabled())
  }

  override fun onWindowFocusChanged(hasWindowFocus: Boolean) {
    super.onWindowFocusChanged(hasWindowFocus)
    if (hasWindowFocus) syncReduceMotion()
  }

  /** 返回键。界面上有弹层就由它关掉；没有的话 JS 回一条 APP_OP_BACK，应用退到后台（不销毁，回来还在原处） */
  fun goBack() {
    nativeKey("Escape", KMOD_BACK)
    postInvalidateOnAnimation()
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

  // 状态栏和手势条是透明的，图标画在应用内容上面，系统不知道底下是深是浅。不说的话浅色界面上是白图标，看不见
  private var topColor = 0
  private var bottomColor = 0
  private var barsLight = -1

  private fun over(below: Int, rgba: Int): Int {
    val a = rgba and 0xff
    fun mix(shift: Int) = ((rgba ushr shift and 0xff) * a + (below ushr shift and 0xff) * (255 - a)) / 255
    return (mix(24) shl 24) or (mix(16) shl 16) or (mix(8) shl 8) or 0xff
  }
  private fun isLight(c: Int) = (c ushr 24 and 0xff) * 299 + (c ushr 16 and 0xff) * 587 + (c ushr 8 and 0xff) * 114 > 150_000

  private fun syncBarIcons() {
    val light = (if (isLight(topColor)) 1 else 0) or (if (isLight(bottomColor)) 2 else 0)
    val window = (context as? Activity)?.window
    if (light == barsLight || window == null) return
    barsLight = light
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
      val st = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
      val nav = WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS
      window.insetsController?.setSystemBarsAppearance((if (light and 1 != 0) st else 0) or (if (light and 2 != 0) nav else 0), st or nav)
    } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
      @Suppress("DEPRECATION")
      window.decorView.systemUiVisibility = (window.decorView.systemUiVisibility and (View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR or View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR).inv()) or
        (if (light and 1 != 0) View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR else 0) or (if (light and 2 != 0) View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR else 0)
    }
  }

  private fun renderDisplayList(canvas: Canvas, b: ByteBuffer) {
    canvas.save()
    canvas.scale(density, density)
    val base = canvas.saveCount // 在滚动区或动画里面的不算，它们的坐标不是屏幕坐标
    val midX = width / density / 2f
    val lastY = height / density - 1f
    loop@ while (b.hasRemaining()) {
      when (b.int) {
        KDL_END -> break@loop
        KDL_CLEAR -> {
          val c = b.int
          topColor = c
          bottomColor = c
          canvas.drawColor(rgbaToArgb(c))
        }
        KDL_RRECT -> {
          val x = b.float; val y = b.float; val w = b.float; val h = b.float
          val rad = b.float; val bw = b.float
          val bg = b.int; val border = b.int
          if (canvas.saveCount == base && x <= midX && x + w >= midX) {
            if (y <= 1f && y + h > 1f) topColor = over(topColor, bg)
            if (y <= lastY && y + h > lastY) bottomColor = over(bottomColor, bg)
          }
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
        KDL_ROTATE_PUSH -> {
          val cx = b.float; val cy = b.float; val deg = b.float
          canvas.save()
          canvas.rotate(deg, cx, cy)
        }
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
        KDL_BLIT_ARGB -> {
          val dx = b.float; val dy = b.float; val dw = b.float; val dh = b.float; val alpha = b.float
          val pw = b.int; val ph = b.int
          val n = b.int
          val pad = (4 - (n and 3)) and 3
          if (pw in 1..8192 && ph in 1..8192 && n.toLong() == pw.toLong() * ph.toLong() * 4L && b.remaining() >= n + pad) {
            val startPos = b.position()
            if (dw > 0f && dh > 0f) {
              val slice = b.duplicate().order(ByteOrder.LITTLE_ENDIAN)
              slice.limit(startPos + n)
              val bmp = Bitmap.createBitmap(pw, ph, Bitmap.Config.ARGB_8888)
              bmp.copyPixelsFromBuffer(slice)
              tmpRect.set(dx, dy, dx + dw, dy + dh)
              boxPaint.isFilterBitmap = true
              boxPaint.alpha = (alpha * 255f + 0.5f).toInt().coerceIn(0, 255)
              canvas.drawBitmap(bmp, null, tmpRect, boxPaint)
              bmp.recycle()
            }
            b.position(startPos + n + pad)
          } else if (n >= 0) {
            b.position((b.position().toLong() + n.toLong() + pad.toLong()).coerceAtMost(b.limit().toLong()).toInt())
          } else {
            break@loop
          }
        }
        else -> break@loop
      }
    }
    canvas.restore()
    syncBarIcons()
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

  private fun parseHttpEnvelope(payload: String): ParsedHttpEnvelope {
    val nl0 = payload.indexOf('\n')
    if (nl0 <= 0) throw IllegalArgumentException("非法 HTTP 请求头")
    val firstLine = payload.substring(0, nl0).trimEnd('\r')
    val sp = firstLine.indexOf(' ')
    if (sp <= 0) throw IllegalArgumentException("缺少 HTTP 方法与 URL")
    val method = firstLine.substring(0, sp).trim()
    val urlStr = firstLine.substring(sp + 1).trim()
    if (method.isEmpty() || urlStr.isEmpty()) throw IllegalArgumentException("HTTP 方法或 URL 为空")
    val headers = ArrayList<Pair<String, String>>()
    var pos = nl0 + 1
    while (pos <= payload.length) {
      val nextNl = payload.indexOf('\n', pos)
      val lineEnd = if (nextNl >= 0) nextNl else payload.length
      val line = payload.substring(pos, lineEnd).trimEnd('\r')
      pos = if (nextNl >= 0) nextNl + 1 else payload.length + 1
      if (line.isEmpty()) break
      val col = line.indexOf(':')
      if (col > 0) {
        headers.add(line.substring(0, col).trim() to line.substring(col + 1).trim())
      }
    }
    val body = if (pos <= payload.length) payload.substring(pos).toByteArray(Charsets.UTF_8) else ByteArray(0)
    return ParsedHttpEnvelope(method, urlStr, headers, body)
  }

  private fun executeHttp(reqId: Int, timeoutMsArg: Int, payload: String, stream: Boolean) {
    Thread {
      var conn: HttpURLConnection? = null
      try {
        if (abortedHttp.remove(reqId)) {
          if (stream) nativeHttpStream(reqId, 0, "ABORTED") else nativeReplyCmd(reqId, 0, "ABORTED")
          postInvalidateOnAnimation()
          return@Thread
        }
        val env = parseHttpEnvelope(payload)
        val connectMs = if (timeoutMsArg > 0) timeoutMsArg else if (stream) 15_000 else 30_000
        val readMs = if (timeoutMsArg > 0) timeoutMsArg else if (stream) 0 else 30_000
        val opened = (URL(env.url).openConnection() as HttpURLConnection).apply {
          requestMethod = env.method
          connectTimeout = connectMs
          readTimeout = readMs
          instanceFollowRedirects = true
        }
        conn = opened
        activeHttp[reqId] = opened
        if (abortedHttp.remove(reqId)) {
          activeHttp.remove(reqId)
          try { opened.disconnect() } catch (_: Throwable) {}
          if (stream) nativeHttpStream(reqId, 0, "ABORTED") else nativeReplyCmd(reqId, 0, "ABORTED")
          postInvalidateOnAnimation()
          return@Thread
        }
        for ((k, v) in env.headers) {
          opened.setRequestProperty(k, v)
        }
        if (env.body.isNotEmpty() || env.method == "POST" || env.method == "PUT" || env.method == "PATCH") {
          opened.doOutput = true
          opened.outputStream.use { it.write(env.body) }
        }
        val code = opened.responseCode.coerceAtLeast(100)
        val hdrSb = StringBuilder()
        for ((k, vals) in opened.headerFields) {
          if (k != null && vals != null) {
            hdrSb.append(k).append(": ").append(vals.joinToString(", ")).append('\n')
          }
        }
        val inStream = if (code >= 400) (opened.errorStream ?: try { opened.inputStream } catch (_: Throwable) { null }) else opened.inputStream
        if (stream) {
          nativeHttpStream(reqId, code, hdrSb.toString())
          if (inStream != null && env.method != "HEAD" && code != 204 && code != 304) {
            inStream.use { inp ->
              val buf = ByteArray(16384)
              var total = 0
              while (true) {
                if (!activeHttp.containsKey(reqId) || abortedHttp.contains(reqId)) {
                  abortedHttp.remove(reqId)
                  nativeHttpStream(reqId, 0, "ABORTED")
                  postInvalidateOnAnimation()
                  return@Thread
                }
                val n = inp.read(buf)
                if (n < 0) break
                if (n == 0) continue
                if (total + n > KUAW_HTTP_MAX_BODY) {
                  throw IllegalStateException("HTTP 响应体积超过 32 MB 上限")
                }
                total += n
                val b64 = Base64.encodeToString(buf, 0, n, Base64.NO_WRAP)
                nativeHttpStream(reqId, 1, b64)
              }
            }
          }
          if (!activeHttp.containsKey(reqId) || abortedHttp.remove(reqId)) {
            nativeHttpStream(reqId, 0, "ABORTED")
          } else {
            nativeHttpStream(reqId, 2, "")
          }
          postInvalidateOnAnimation()
        } else {
          val out = ByteArrayOutputStreamWithLimit(KUAW_HTTP_MAX_BODY)
          inStream?.use { inp ->
            val buf = ByteArray(16384)
            while (true) {
              if (!activeHttp.containsKey(reqId) || abortedHttp.contains(reqId)) {
                abortedHttp.remove(reqId)
                nativeReplyCmd(reqId, 0, "ABORTED")
                postInvalidateOnAnimation()
                return@Thread
              }
              val n = inp.read(buf)
              if (n < 0) break
              if (n > 0) out.writeSlice(buf, n)
            }
          }
          if (!activeHttp.containsKey(reqId) || abortedHttp.remove(reqId)) {
            nativeReplyCmd(reqId, 0, "ABORTED")
          } else {
            hdrSb.append('\n').append(out.toUtf8String())
            nativeReplyCmd(reqId, code, hdrSb.toString())
          }
          postInvalidateOnAnimation()
        }
      } catch (e: Throwable) {
        val wasAborted = abortedHttp.remove(reqId) || (conn != null && !activeHttp.containsKey(reqId))
        val msg = if (wasAborted) "ABORTED" else (e.message ?: "Android HTTP 请求失败")
        if (stream) nativeHttpStream(reqId, 0, msg) else nativeReplyCmd(reqId, 0, msg)
        postInvalidateOnAnimation()
      } finally {
        activeHttp.remove(reqId)
        try { conn?.disconnect() } catch (_: Throwable) {}
      }
    }.start()
  }

  private class ByteArrayOutputStreamWithLimit(private val maxBytes: Int) {
    private val bos = java.io.ByteArrayOutputStream()
    fun writeSlice(buf: ByteArray, len: Int) {
      if (bos.size() + len > maxBytes) throw IllegalStateException("HTTP 响应体积超过 32 MB 上限")
      bos.write(buf, 0, len)
    }
    fun toUtf8String(): String = bos.toByteArray().toString(Charsets.UTF_8)
  }

  private fun drainPendingCmds() {
    while (true) {
      val raw = nativeTakePendingCmd() ?: break
      val nl = raw.indexOf('\n')
      if (nl <= 0) continue
      val hdr = raw.substring(0, nl).split('\t')
      if (hdr.size < 4) continue
      val reqId = hdr[0].toUIntOrNull()?.toInt() ?: continue // 不要回复的命令编号是 4294967295，按 Int 读会得到空，整条命令就悄悄丢了
      val cmd = hdr[1].toIntOrNull() ?: continue
      val argA = hdr[2].toUIntOrNull() ?: 0u
      val argB = hdr[3].toUIntOrNull() ?: 0u
      val payload = raw.substring(nl + 1)
      when (cmd) {
        CMD_CLIP_GET -> {
          val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
          val txt = cm?.primaryClip?.takeIf { it.itemCount > 0 }?.getItemAt(0)?.coerceToText(context)?.toString() ?: ""
          nativeReplyCmd(reqId, if (txt.isNotEmpty()) 1 else 0, txt)
          postInvalidateOnAnimation()
        }
        CMD_CLIP_SET -> {
          val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
          cm?.setPrimaryClip(ClipData.newPlainText("kuaw", payload))
          nativeReplyCmd(reqId, 1, "")
          postInvalidateOnAnimation()
        }
        CMD_MENU -> {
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
        CMD_OPEN_FILE, CMD_SAVE_FILE -> {
          val lines = payload.split('\n')
          val title = lines.getOrElse(0) { "" }
          val defName = lines.getOrElse(1) { "" }
          val h = fileDialogHandler
          if (h == null) {
            nativeReplyCmd(reqId, 0, "")
          } else {
            h.onFileDialog(cmd == CMD_SAVE_FILE, (argA and 1u) != 0u, (argA and 2u) != 0u, title, defName) { uriOrPath ->
              nativeReplyCmd(reqId, if (!uriOrPath.isNullOrEmpty()) 1 else 0, uriOrPath ?: "")
              postInvalidateOnAnimation()
            }
          }
        }
        CMD_HTTP -> executeHttp(reqId, argA.toInt(), payload, stream = false)
        CMD_TITLE -> {
          (context as? android.app.Activity)?.title = payload
          nativeReplyCmd(reqId, 1, "")
        }
        CMD_HTTP_STREAM -> executeHttp(reqId, argA.toInt(), payload, stream = true)
        CMD_HTTP_ABORT -> {
          val targetId = argA.toInt()
          if (targetId > 0) {
            abortedHttp.add(targetId)
            val conn = activeHttp.remove(targetId)
            if (conn != null) {
              Thread {
                try { conn.disconnect() } catch (_: Throwable) {}
              }.start()
            }
            nativeReplyCmd(reqId, 1, "")
          } else {
            nativeReplyCmd(reqId, 0, "")
          }
        }
        CMD_SHARE -> {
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
                  uris.add(if (fp.startsWith("content://")) Uri.parse(fp) else KuawFileProvider.uriForFile(context, fp))
                }
                val mime = if (uris.isEmpty()) {
                  "text/plain"
                } else if (uris.size == 1) {
                  KuawFileProvider.mimeOf(files[0])
                } else {
                  "*/*"
                }
                val send = Intent(if (uris.size > 1) Intent.ACTION_SEND_MULTIPLE else Intent.ACTION_SEND).apply {
                  type = mime
                  if (title.isNotEmpty()) putExtra(Intent.EXTRA_SUBJECT, title)
                  if (body.isNotEmpty()) putExtra(Intent.EXTRA_TEXT, body)
                  if (uris.size == 1) {
                    putExtra(Intent.EXTRA_STREAM, uris[0])
                  } else if (uris.size > 1) {
                    putParcelableArrayListExtra(Intent.EXTRA_STREAM, uris)
                  }
                  if (uris.isNotEmpty()) {
                    val clip = ClipData.newRawUri("kuaw_share", uris[0])
                    for (i in 1 until uris.size) clip.addItem(ClipData.Item(uris[i]))
                    clipData = clip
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
        CMD_SHELL -> {
          val lower = payload.lowercase()
          val safeScheme = argA == 0u && payload.length in 7..4096 &&
            (lower.startsWith("https://") || lower.startsWith("http://") || lower.startsWith("mailto:")) &&
            payload.none { it.code <= 0x20 || it.code == 0x7f || it == '"' || it == '\'' || it == '`' }
          if (!safeScheme) {
            nativeReplyCmd(reqId, 0, "")
          } else {
            try {
              val intent = Intent(Intent.ACTION_VIEW, Uri.parse(payload)).apply {
                if (context !is android.app.Activity) addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
              }
              context.startActivity(intent)
              nativeReplyCmd(reqId, 1, "")
            } catch (_: Throwable) {
              nativeReplyCmd(reqId, 0, "")
            }
          }
          postInvalidateOnAnimation()
        }
        CMD_ALERT -> {
          val n0 = payload.indexOf('\n')
          val n1 = if (n0 >= 0) payload.indexOf('\n', n0 + 1) else -1
          val n2 = if (n1 >= 0) payload.indexOf('\n', n1 + 1) else -1
          val title = if (n0 >= 0) payload.substring(0, n0) else payload
          val okLbl = if (n0 >= 0 && n1 >= 0) payload.substring(n0 + 1, n1) else ""
          val cancelLbl = if (n1 >= 0 && n2 >= 0) payload.substring(n1 + 1, n2) else ""
          val msg = if (n2 >= 0) payload.substring(n2 + 1) else ""
          if (argA == 1u) {
            val txt = if (title.isNotEmpty() && msg.isNotEmpty()) "$title: $msg" else msg.ifEmpty { title }
            android.widget.Toast.makeText(context, txt.ifEmpty { "kuaw" }, android.widget.Toast.LENGTH_LONG).show()
            nativeReplyCmd(reqId, 1, "")
            postInvalidateOnAnimation()
          } else if (context is android.app.Activity) {
            var replied = false
            val b = android.app.AlertDialog.Builder(context)
              .setTitle(title.ifEmpty { "kuaw" })
              .setMessage(msg)
              .setPositiveButton(okLbl.ifEmpty { "确定" }) { _, _ ->
                if (!replied) {
                  replied = true
                  nativeReplyCmd(reqId, 1, "")
                  postInvalidateOnAnimation()
                }
              }
              .setOnCancelListener {
                if (!replied) {
                  replied = true
                  nativeReplyCmd(reqId, 0, "")
                  postInvalidateOnAnimation()
                }
              }
            if (cancelLbl.isNotEmpty()) {
              b.setNegativeButton(cancelLbl) { _, _ ->
                if (!replied) {
                  replied = true
                  nativeReplyCmd(reqId, 0, "")
                  postInvalidateOnAnimation()
                }
              }
            }
            b.show()
          } else {
            nativeReplyCmd(reqId, 0, "")
            postInvalidateOnAnimation()
          }
        }
        CMD_APP -> {
          if (argA.toLong() == APP_OP_BACK) (context as? android.app.Activity)?.let { if (!it.moveTaskToBack(false)) it.finish() }
          nativeReplyCmd(reqId, 0, "")
          postInvalidateOnAnimation()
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

  private external fun nativeSetDataDir(dirPath: String)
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
  private external fun nativeHttpStream(reqId: Int, seq: Int, payload: String)
  private external fun nativeDrainMainTasks()
  private external fun nativeWebViewEvent(wvId: Int, kind: Int, s1: String, s2: String, canBack: Boolean, canFwd: Boolean)
  private external fun nativeWebViewEvalDone(evalId: Int, ok: Int, result: String)
}
