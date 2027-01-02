// 把应用用 Kotlin 写的安卓原生能力接到 JS（KuawPlugins.kt ↔ @kuaw/native 的 defineKotlinPlugin）。
// 有了它，应用不用再写 C 和 JNI：线程挂接、字符串编码、引用释放、异常清理都在这里做一遍，只做这一遍。
// 安卓以外的平台也能编，调用时明确报错，让 JS 那边走自己的模拟实现。
#include "kuaw_ext.h"
#include <stdatomic.h>
#include <stdio.h>

static _Atomic(const KuawExtHostApi *) g_host; // 宿主的函数表，进程内一直有效

#if defined(__ANDROID__) || defined(KUAW_ANDROID_JNI_TEST)
#include "jni_abi.h"
#include <pthread.h>

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static jobject g_plugins;
static jmethodID g_dispatch;

// 界面重建会再调一次。KuawPlugins 是单例，引用和进程同寿命，绑一次就够
JNIEXPORT void JNICALL Java_dev_kuaw_KuawPlugins_nativeBind(JNIEnv *env, jobject thiz) {
  pthread_mutex_lock(&g_mu);
  if (!g_plugins) {
    jclass cls = (*env)->GetObjectClass(env, thiz);
    jmethodID mid = cls ? (*env)->GetMethodID(env, cls, "dispatch", "(Ljava/lang/String;)Ljava/lang/String;") : NULL;
    if (mid) {
      g_plugins = (*env)->NewGlobalRef(env, thiz);
      g_dispatch = mid;
    }
    if (cls) (*env)->DeleteLocalRef(env, cls);
  }
  pthread_mutex_unlock(&g_mu);
}

static char *take_utf8(JNIEnv *env, jstring s, uint32_t *len) {
  const char *raw = s ? (*env)->GetStringUTFChars(env, s, NULL) : NULL;
  char *u = raw ? kuaw_android_mutf8_to_utf8(raw, len) : NULL;
  if (raw) (*env)->ReleaseStringUTFChars(env, s, raw);
  return u;
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawPlugins_nativeEmit(JNIEnv *env, jobject thiz, jstring event, jstring json) {
  (void)thiz;
  const KuawExtHostApi *host = atomic_load(&g_host);
  uint32_t n = 0, m = 0;
  char *e = take_utf8(env, event, &n), *j = take_utf8(env, json, &m);
  if (host && host->emit_event && e && j) host->emit_event("kotlin", e, j, m);
  free(e);
  free(j);
}

// 入参原样交给 Kotlin："插件名\n方法名\nJSON"。回来的第一个字符是 O（成功）或 E（失败），后面是内容
static void m_call(KuawExtCall *call, KuawExtResult *res) {
  pthread_mutex_lock(&g_mu);
  jobject obj = g_plugins;
  jmethodID mid = g_dispatch;
  pthread_mutex_unlock(&g_mu);
  JNIEnv *env = obj ? kuaw_android_env() : NULL;
  if (!env) {
    kuaw_ext_err(res, call->host, "NOT_READY\nKotlin 插件还没接上：KuawView 要先创建");
    return;
  }
  char *m = kuaw_android_utf8_to_mutf8(call->text, call->text_len), *out = NULL;
  uint32_t n = 0;
  jstring in = m ? (*env)->NewStringUTF(env, m) : NULL;
  free(m);
  jstring back = in ? (jstring)(*env)->CallObjectMethod(env, obj, mid, in) : NULL;
  if ((*env)->ExceptionCheck(env)) { // 带着没清的异常再调 JNI，ART 会直接中止进程。dispatch 自己会接住异常，走到这里多半是内存不足
    (*env)->ExceptionClear(env);
    back = NULL;
  }
  out = take_utf8(env, back, &n);
  // 工作线程一直挂着不退，局部引用不会自动回收，攒到 512 个会溢出
  if (back) (*env)->DeleteLocalRef(env, back);
  if (in) (*env)->DeleteLocalRef(env, in);
  if (out && n && out[0] == 'O') kuaw_ext_ok_text(res, call->host, out + 1, n - 1u);
  else kuaw_ext_err(res, call->host, out && n > 1u ? out + 1 : "FAILED\nKotlin 插件没有返回结果，详情看 logcat");
  free(out);
}
#else
static void m_call(KuawExtCall *call, KuawExtResult *res) { kuaw_ext_err(res, call->host, "UNSUPPORTED\nKotlin 插件只在安卓上能用"); }
#endif

static bool on_init(const KuawExtHostApi *host, void **state) {
  (void)state;
  atomic_store(&g_host, host);
  return true;
}

KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_kotlin(void) {
  static const KuawExtMethod methods[] = {
    {"call", m_call, KUAW_EXT_ASYNC},
    {"callSerial", m_call, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL}, // 会改动系统状态的方法用它，按先后一个个执行
  };
  static const KuawExtensionV1 ext = {
    .abi_version = KUAW_EXT_ABI_V1, .name = "kotlin", .version = "1.0.0", .on_init = on_init, .methods = methods, .method_count = sizeof methods / sizeof *methods,
  };
  return &ext;
}
