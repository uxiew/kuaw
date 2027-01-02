// 用 Kotlin 写安卓原生能力，直接给 JS 调，不用写 C 和 JNI。
//
//   1. android-overlay/java/ 下写一个类：class Vibrate : KuawPlugin { override val name = "vibrate"; override fun call(…) … }
//   2. package.json 里登记：  "kuaw": { "android": { "plugins": ["com.example.app.Vibrate"] } }
//   3. JS 里用：              const vibrate = defineKotlinPlugin<形状>('vibrate', { mock: { … } });  await vibrate.call('buzz', { ms: 30 })
package dev.kuaw

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Handler
import android.os.Looper
import android.util.Log
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import org.json.JSONObject

/** 要有无参构造函数。整个进程只创建一次，界面重建时不会重新创建 */
interface KuawPlugin {
  /** JS 里 defineKotlinPlugin 用的名字 */
  val name: String
  /** 在主线程上调，早于 JS 的第一个请求。界面重建会再调一次，host 换成新的 */
  fun onAttach(host: KuawPluginHost) {}
  /** 界面销毁时在主线程上调 */
  fun onDetach() {}
  /**
   * 在后台线程上调，可以慢慢做，但同时最多两个在跑，别长期占着。返回 JSONObject、JSONArray、字符串、数字、布尔或 Unit。
   * 出错就抛异常：抛 KuawPluginException 时 JS 能拿到 code，其他异常的 code 是 FAILED。
   */
  fun call(method: String, args: JSONObject): Any?
}

/** 业务失败。code 给程序判断，message 给人看 */
class KuawPluginException(val code: String, message: String) : Exception(message)

/** 插件能用的宿主能力 */
class KuawPluginHost internal constructor(private val plugin: String, val context: Context) {
  class Result(val code: Int, val data: Intent?) { val ok get() = code == Activity.RESULT_OK }

  /** 界面所在的 Activity。要弹系统界面就得用它：从后台 Context 启动会被系统静默拦掉 */
  val activity: Activity? get() = (context as? Activity)?.takeIf { !it.isFinishing && !it.isDestroyed }

  /** 主动给 JS 发事件，JS 用 plugin.on(event, …) 接。任意线程都能调。在 onAttach 里发的收不到，那时 JS 还没启动 */
  fun emit(event: String, data: Any? = null) = KuawPlugins.emit("$plugin.$event", data)

  /** 打开一个界面并等它返回结果。打不开时抛 CANNOT_OPEN。只能在 call() 所在的后台线程上用 */
  @Suppress("DEPRECATION")
  fun startForResult(intent: Intent, timeoutSeconds: Long = 600): Result =
    KuawPlugins.await(timeoutSeconds, { a, code -> a.startActivityForResult(intent, code) }, need())

  /** 申请运行时权限并等用户选完，返回是否全部给了。已经有的不会再弹。只能在后台线程上用 */
  fun requestPermissions(vararg names: String): Boolean {
    fun granted() = names.all { context.checkSelfPermission(it) == PackageManager.PERMISSION_GRANTED }
    if (!granted()) KuawPlugins.await(600, { a, code -> a.requestPermissions(names, code) }, need())
    return granted()
  }

  private fun need() = activity ?: throw KuawPluginException("NO_ACTIVITY", "应用不在前台，弹不出系统界面")
}

/** 插件的登记处。由 KuawView 和 MainActivity 调用，应用代码用不到它 */
object KuawPlugins {
  private const val TAG = "KuawPlugins"
  private const val MARK = "dev.kuaw.plugin"
  private val main = Handler(Looper.getMainLooper())
  private val plugins = LinkedHashMap<String, KuawPlugin>()
  private val nextCode = AtomicInteger(0x4b00) // 避开应用自己常用的小编号
  private class Waiting { val done = CountDownLatch(1); @Volatile var result: KuawPluginHost.Result? = null; @Volatile var error: Exception? = null }
  private val waiting = ConcurrentHashMap<Int, Waiting>()
  private var owner: Context? = null

  private external fun nativeBind()
  private external fun nativeEmit(event: String, json: String)

  internal fun attach(context: Context) {
    if (plugins.isEmpty()) for (cls in declared(context)) {
      val p = try { Class.forName(cls).getDeclaredConstructor().newInstance() as KuawPlugin } catch (e: Exception) {
        throw IllegalStateException("创建 Kotlin 插件 $cls 失败：它要实现 KuawPlugin，并且有无参构造函数", e)
      }
      check(plugins.put(p.name, p) == null) { "有两个 Kotlin 插件都叫 ${p.name}" }
    }
    if (plugins.isEmpty()) return
    try { nativeBind() } catch (e: UnsatisfiedLinkError) {
      throw IllegalStateException("libkuaw.so 里没有编进 Kotlin 插件支持。重新执行 kuaw apk，或 kuaw eject --sync", e)
    }
    owner = context
    for (p in plugins.values) p.onAttach(KuawPluginHost(p.name, context))
  }

  /** 新界面可能比旧界面先就位，所以旧的走时要认一下：插件已经归新界面了就不能再通知它断开 */
  internal fun detach(context: Context) {
    if (owner !== context) return
    owner = null
    for (p in plugins.values) p.onDetach()
  }

  /** 插件写在清单里，启动时读出来，这样导出的工程不用再生成一份登记代码 */
  private fun declared(context: Context): List<String> {
    val meta = context.packageManager.getApplicationInfo(context.packageName, PackageManager.GET_META_DATA).metaData ?: return emptyList()
    return meta.keySet().filter { meta.get(it) == MARK }.sorted()
  }

  /** 由 ext_kotlin.c 在工作线程上按名字调用，改名或改签名会让所有插件一起失效 */
  @Suppress("unused")
  private fun dispatch(wire: String): String = try {
    val (name, method, json) = wire.split('\n', limit = 3)
    val p = plugins[name] ?: throw KuawPluginException("NO_PLUGIN", "没有叫 $name 的 Kotlin 插件。检查 package.json 的 kuaw.android.plugins")
    "O" + encode(p.call(method, if (json.isBlank()) JSONObject() else JSONObject(json)))
  } catch (e: KuawPluginException) {
    "E${e.code}\n${e.message}"
  } catch (e: Throwable) {
    Log.e(TAG, wire.substringBefore('{').replace('\n', ' '), e)
    "EFAILED\n${e.message ?: e.javaClass.simpleName}"
  }

  private fun encode(v: Any?): String = when (v) {
    null, Unit -> "null"
    is JSONObject -> v.toString()
    else -> JSONObject().put("v", JSONObject.wrap(v)).toString().let { it.substring(5, it.length - 1) } // 借它转义字符串，再去掉外面的 {"v": 和 }
  }

  internal fun emit(event: String, data: Any?) = nativeEmit(event, encode(data))

  internal fun await(seconds: Long, start: (Activity, Int) -> Unit, activity: Activity): KuawPluginHost.Result {
    check(Looper.myLooper() != Looper.getMainLooper()) { "这个方法会一直等到用户操作完，不能在主线程上调" }
    val code = nextCode.updateAndGet { if (it >= 0xfff0) 0x4b00 else it + 1 }
    val w = Waiting()
    waiting[code] = w
    try {
      main.post { try { start(activity, code) } catch (e: Exception) { w.error = e; w.done.countDown() } }
      if (!w.done.await(seconds, TimeUnit.SECONDS)) throw KuawPluginException("TIMEOUT", "等了 $seconds 秒没有结果")
      w.error?.let { throw KuawPluginException("CANNOT_OPEN", it.message ?: it.javaClass.simpleName) } // 手机上没有能处理的应用时多半走到这里，不能和“用户取消”混在一起
      return w.result ?: KuawPluginHost.Result(Activity.RESULT_CANCELED, null)
    } finally { waiting.remove(code) }
  }

  /** @return 是不是插件发起的。不是就交回给 Activity 自己处理 */
  fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?): Boolean {
    val w = waiting[requestCode] ?: return false
    w.result = KuawPluginHost.Result(resultCode, data)
    w.done.countDown()
    return true
  }

  fun onPermissionsResult(requestCode: Int): Boolean {
    waiting[requestCode]?.done?.countDown() ?: return false
    return true
  }
}
