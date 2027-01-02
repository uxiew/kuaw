package dev.kuaw.probe

import android.os.Looper
import android.util.Log
import dev.kuaw.KuawPlugin
import dev.kuaw.KuawPluginException
import dev.kuaw.KuawPluginHost
import org.json.JSONObject

/** 把 Kotlin 插件的每条路都走一遍，结果由 src/main.ts 核对 */
class ProbePlugin : KuawPlugin {
  override val name = "probe"
  private lateinit var host: KuawPluginHost
  private var running = 0

  override fun onAttach(host: KuawPluginHost) { this.host = host }

  override fun call(method: String, args: JSONObject): Any? = when (method) {
    "echo" -> args
    "note" -> host.context.getString(R.string.probe_note)
    "onMain" -> Looper.myLooper() == Looper.getMainLooper()
    "nothing" -> Unit
    "refuse" -> throw KuawPluginException("TOO_LOUD", "音量太大 🔊")
    "crash" -> throw IllegalStateException("没接住的异常")
    "tick" -> host.emit("tick", JSONObject().put("n", args.getInt("n")).put("face", "😀"))
    "exclusive" -> {
      synchronized(this) { running++ }
      val seen = running
      Thread.sleep(20)
      synchronized(this) { running-- }
      seen
    }
    "report" -> Log.i("KuawProbe", args.toString())
    else -> throw KuawPluginException("NO_METHOD", "没有 $method")
  }
}
