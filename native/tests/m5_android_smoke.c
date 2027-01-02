// Android JNI 宿主（native/platform/android/android_jni.c）ASan + UBSan 全路径冒烟测试：
// 构造模拟 JNIEnv 与 DirectByteBuffer，逐字节校验单帧显示列表（KDL_MAGIC / KDL_CLEAR / KDL_RRECT / KDL_TEXT / KDL_SVG /
// KDL_CLIP_PUSH / KDL_EDIT_SYNC）、512 槽位文字测量缓存命中、120Hz 触屏惯性位标记、BaseInputConnection 拼音 composing 门控及 TalkBack 树。
#include "../platform/android/jni_abi.h"
#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
#endif
#include "scenes.h"
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

jint JNI_OnLoad(JavaVM *vm, void *reserved);
void Java_dev_kuaw_KuawView_nativeSetDataDir(JNIEnv *env, jobject thiz, jstring dirPath);
void Java_dev_kuaw_KuawView_nativeInit(JNIEnv *env, jobject thiz, jstring jsPath, jfloat scale);
void Java_dev_kuaw_KuawView_nativeDestroy(JNIEnv *env, jobject thiz);
char *plat_tls_open(const char *host, int port, int fd);
void Java_dev_kuaw_KuawView_nativeReduceMotion(JNIEnv *env, jobject thiz, jboolean on);
void Java_dev_kuaw_KuawView_nativeResize(JNIEnv *env, jobject thiz, jfloat w, jfloat h, jfloat scale, jfloat top, jfloat right, jfloat bottom, jfloat left);
void Java_dev_kuaw_KuawView_nativeKeyboard(JNIEnv *env, jobject thiz, jfloat heightDip);
void Java_dev_kuaw_KuawView_nativeLifecycle(JNIEnv *env, jobject thiz, jint state);
jint Java_dev_kuaw_KuawView_nativeStep(JNIEnv *env, jobject thiz, jlong nowNs, jobject directBuf);
jboolean Java_dev_kuaw_KuawView_nativeTouch(JNIEnv *env, jobject thiz, jint action, jfloat x, jfloat y, jlong timeNs);
jboolean Java_dev_kuaw_KuawView_nativeLongPress(JNIEnv *env, jobject thiz, jfloat x, jfloat y);
void Java_dev_kuaw_KuawView_nativeOnInput(JNIEnv *env, jobject thiz, jstring text, jboolean composing);
void Java_dev_kuaw_KuawView_nativeBlurInput(JNIEnv *env, jobject thiz);
jint Java_dev_kuaw_KuawView_nativeCollectAx(JNIEnv *env, jobject thiz, jobject directBuf);
jboolean Java_dev_kuaw_KuawView_nativeAxPress(JNIEnv *env, jobject thiz, jint id);
jboolean Java_dev_kuaw_KuawView_nativeKey(JNIEnv *env, jobject thiz, jstring key, jint mods);
jstring Java_dev_kuaw_KuawView_nativeTakePendingCmd(JNIEnv *env, jobject thiz);
void Java_dev_kuaw_KuawView_nativeReplyCmd(JNIEnv *env, jobject thiz, jint reqId, jint ok, jstring payload);
void Java_dev_kuaw_KuawView_nativeHttpStream(JNIEnv *env, jobject thiz, jint reqId, jint seq, jstring payload);
void Java_dev_kuaw_KuawView_nativeDrainMainTasks(JNIEnv *env, jobject thiz);
void Java_dev_kuaw_KuawView_nativeWebViewEvent(JNIEnv *env, jobject thiz, jint wvId, jint kind, jstring s1, jstring s2, jboolean canBack, jboolean canFwd);
void Java_dev_kuaw_KuawView_nativeWebViewEvalDone(JNIEnv *env, jobject thiz, jint evalId, jint ok, jstring result);

static uint32_t g_and_ev[4];
static char g_and_payload[512];
static int g_and_ev_n, g_kotlin_meas_calls;
static atomic_int g_frame_reqs, g_sched_main_reqs;
static pthread_mutex_t g_ev_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_anim_done[2];
static char g_meas_sig[64], g_wv_op_sig[96];
static int g_meas_mono, g_meas_nspan; // 最近一次 measureText 收到的等宽标志、分段数组长度（-1 = null）
static jint g_meas_spans[12];

static int g_js_starts;
void js_start(const char *path) { (void)path; g_js_starts++; }
void js_event(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  pthread_mutex_lock(&g_ev_mu);
  if (kind == EV_ANIM_DONE) g_anim_done[0] = node, g_anim_done[1] = seq;
  g_and_ev[0] = kind; g_and_ev[1] = node; g_and_ev[2] = seq; g_and_ev[3] = n;
  uint32_t c = n < sizeof g_and_payload - 1 ? n : (uint32_t)sizeof g_and_payload - 1;
  if (c && s) memcpy(g_and_payload, s, c);
  g_and_payload[c] = 0;
  g_and_ev_n++;
  pthread_mutex_unlock(&g_ev_mu);
}

typedef struct {
  uint8_t *data;
  jlong cap;
} MockDirectBuf;

typedef struct {
  jint n;
  jfloat v[];
} MockFloatArr;

static jclass jni_get_cls(JNIEnv *e, jobject o) { (void)e; (void)o; return calloc(1, 4); }
static jmethodID jni_get_mid(JNIEnv *e, jclass c, const char *n, const char *s) {
  (void)e; (void)c;
  if (!strcmp(n, "measureText")) snprintf(g_meas_sig, sizeof g_meas_sig, "%s", s);
  if (!strcmp(n, "webViewOp")) snprintf(g_wv_op_sig, sizeof g_wv_op_sig, "%s", s);
  if (!strcmp(n, "measureText")) return (jmethodID)(uintptr_t)0x1234;
  if (!strcmp(n, "requestFrame")) return (jmethodID)(uintptr_t)0x5678;
  if (!strcmp(n, "scheduleMainTasks")) return (jmethodID)(uintptr_t)0x9abc;
  if (!strcmp(n, "webViewOp")) return (jmethodID)(uintptr_t)0xdef0;
  if (!strcmp(n, "tlsOpen")) return (jmethodID)(uintptr_t)0x7715;
  if (!strcmp(n, "dispatch") && !strcmp(s, "(Ljava/lang/String;)Ljava/lang/String;")) return (jmethodID)(uintptr_t)0xca11;
  return NULL;
}
static int g_tls_mode, g_local_views; // tlsOpen 演哪种：0 连好了，1 说出错原因，2 抛异常，3 半路上界面被销毁
static bool g_exc;
static jobject jni_new_local(JNIEnv *e, jobject o) { (void)e; (void)o; g_local_views++; return calloc(1, 4); }
static jboolean jni_same(JNIEnv *e, jobject a, jobject b) { (void)e; return a == b; }
static jboolean jni_exc_check(JNIEnv *e) { (void)e; return g_exc; }
static void jni_exc_clear(JNIEnv *e) { (void)e; g_exc = false; }
static jobject mock_tls_open(JNIEnv *e) {
  if (g_tls_mode == 2) g_exc = true;
  if (g_tls_mode == 3) Java_dev_kuaw_KuawView_nativeDestroy(e, NULL); // 等连接的这几十秒里不能占着锁，不然界面线程就卡死在这
  return g_tls_mode == 1 ? (jobject)strdup("证书不对") : NULL;
}
static jobject jni_new_gref(JNIEnv *e, jobject o) { (void)e; return o; }
static void jni_del_ref(JNIEnv *e, jobject o) { (void)e; (void)o; }
static jstring jni_new_str(JNIEnv *e, const char *bytes) { (void)e; return (jstring)strdup(bytes ? bytes : ""); }
static const char *jni_get_utf(JNIEnv *e, jstring s, jboolean *cp) { (void)e; if (cp) *cp = JNI_FALSE; return (const char *)s; }
static void jni_rel_utf(JNIEnv *e, jstring s, const char *u) { (void)e; (void)s; (void)u; }
static jfloatArray jni_new_farr(JNIEnv *e, jint len) {
  (void)e;
  MockFloatArr *fa = calloc(1, sizeof *fa + (size_t)(len > 0 ? len : 2) * sizeof(jfloat));
  fa->n = len;
  return fa;
}
static void jni_get_farr(JNIEnv *e, jfloatArray arr, jint st, jint len, jfloat *buf) {
  (void)e;
  MockFloatArr *fa = (MockFloatArr *)arr;
  for (jint i = 0; i < len && st + i < fa->n; i++) buf[i] = fa->v[st + i];
}
static void jni_set_farr(JNIEnv *e, jfloatArray arr, jint st, jint len, const jfloat *buf) {
  (void)e;
  MockFloatArr *fa = (MockFloatArr *)arr;
  for (jint i = 0; i < len && st + i < fa->n; i++) fa->v[st + i] = buf[i];
}
typedef struct {
  jint n, v[];
} MockIntArr;
static jintArray jni_new_iarr(JNIEnv *e, jint len) {
  (void)e;
  MockIntArr *a = calloc(1, sizeof *a + (size_t)len * sizeof(jint));
  a->n = len;
  return a;
}
static void jni_set_iarr(JNIEnv *e, jintArray arr, jint st, jint len, const jint *buf) { (void)e; memcpy(((MockIntArr *)arr)->v + st, buf, (size_t)len * sizeof(jint)); }
static void jni_del_local(JNIEnv *e, jobject ref) { (void)e; free(ref); }
static void jni_call_void(JNIEnv *e, jobject obj, jmethodID mid, ...) {
  (void)e; (void)obj;
  if (mid == (jmethodID)(uintptr_t)0x5678) atomic_fetch_add(&g_frame_reqs, 1);
  if (mid == (jmethodID)(uintptr_t)0x9abc) atomic_fetch_add(&g_sched_main_reqs, 1);
  if (mid != (jmethodID)(uintptr_t)0x1234) return;
  va_list ap;
  va_start(ap, mid);
  const char *txt = (const char *)va_arg(ap, jstring);
  double sz = va_arg(ap, double);
  int bold = va_arg(ap, int);
  g_meas_mono = va_arg(ap, int);
  double maxw = va_arg(ap, double);
  const MockIntArr *spans = (const MockIntArr *)va_arg(ap, jintArray);
  MockFloatArr *out = (MockFloatArr *)va_arg(ap, jfloatArray);
  va_end(ap);
  (void)bold;
  g_kotlin_meas_calls++;
  g_meas_nspan = spans ? spans->n : -1;
  if (spans && spans->n <= 12) memcpy(g_meas_spans, spans->v, (size_t)spans->n * sizeof(jint));
  float raw_w = (float)strlen(txt ? txt : "") * (float)sz * (g_meas_mono ? 0.60f : 0.56f);
  for (jint i = 0; spans && i + 2 < spans->n; i += 3) raw_w += (float)(spans->v[i + 1] - spans->v[i]); // 有分段就宽一点，看得出来算没算
  float lh = ceilf((float)sz * 1.35f);
  if (maxw > 0.0 && raw_w > (float)maxw) {
    int lines = (int)ceilf(raw_w / (float)maxw);
    out->v[0] = (float)maxw;
    out->v[1] = (float)lines * lh;
  } else {
    out->v[0] = raw_w;
    out->v[1] = lh;
  }
}
static JNIEnv *g_mock_env;
static jint jvm_get_env(JavaVM *vm, void **env, jint ver) { (void)vm; (void)env; (void)ver; return -2; } // 业务线程还没挂到虚拟机上
static jint jvm_attach(JavaVM *vm, JNIEnv **env, void *args) { (void)vm; (void)args; *env = g_mock_env; return JNI_OK; }
static atomic_int g_detached;
static jint jvm_detach(JavaVM *vm) { (void)vm; atomic_fetch_add(&g_detached, 1); return JNI_OK; }
static void *jni_buf_addr(JNIEnv *e, jobject b) { (void)e; return ((MockDirectBuf *)b)->data; }
static jlong jni_buf_cap(JNIEnv *e, jobject b) { (void)e; return ((MockDirectBuf *)b)->cap; }

#ifdef KUAW_WITH_EXT
typedef struct {
  bool used;
  int id;
  bool vis;
  bool can_back;
  bool can_fwd;
  int hist_len;
  int hist_idx;
  float geom[8];
  char ua[96];
  char init_js[128];
  char url[160];
  char title[96];
  char delivered[160];
} MockAndWv;
static MockAndWv g_mock_wvs[8];
static int g_mock_wv_live;

static MockAndWv *mock_wv_find(int id) {
  for (int i = 0; i < 8; i++) if (g_mock_wvs[i].used && g_mock_wvs[i].id == id) return &g_mock_wvs[i];
  return NULL;
}

void Java_dev_kuaw_KuawPlugins_nativeBind(JNIEnv *env, jobject thiz);
void Java_dev_kuaw_KuawPlugins_nativeEmit(JNIEnv *env, jobject thiz, jstring event, jstring json);
const KuawExtensionV1 *kuaw_ext_kotlin(void);
/** 演 KuawPlugins.dispatch：正常回显、业务错误、抛异常、什么都不返回 */
static jobject mock_dispatch(JNIEnv *e, const char *wire) {
  if (strstr(wire, "\nthrow\n")) {
    g_exc = true;
    return NULL;
  }
  if (strstr(wire, "\nsilent\n")) return NULL;
  if (strstr(wire, "\nrefuse\n")) return jni_new_str(e, "ETOO_LOUD\n太吵");
  char buf[256];
  snprintf(buf, sizeof buf, "O%s", strrchr(wire, '\n') + 1);
  return jni_new_str(e, buf);
}

static jobject jni_call_obj(JNIEnv *e, jobject obj, jmethodID mid, ...) {
  if (mid == (jmethodID)(uintptr_t)0x7715) return mock_tls_open(e);
  if (mid == (jmethodID)(uintptr_t)0xca11) {
    va_list one;
    va_start(one, mid);
    const char *wire = (const char *)va_arg(one, jstring);
    va_end(one);
    return mock_dispatch(e, wire);
  }
  if (mid != (jmethodID)(uintptr_t)0xdef0) return NULL;
  va_list ap;
  va_start(ap, mid);
  int op = va_arg(ap, jint);
  int wv_id = va_arg(ap, jint);
  int aux_id = va_arg(ap, jint);
  const char *s1 = (const char *)va_arg(ap, jstring);
  const char *s2 = (const char *)va_arg(ap, jstring);
  const MockFloatArr *jg = (const MockFloatArr *)va_arg(ap, jfloatArray);
  va_end(ap);

  if (op == WV_OP_PROBE) return jni_new_str(e, "1");
  if (op == WV_OP_CREATE) {
    for (int i = 0; i < 8; i++) {
      if (!g_mock_wvs[i].used) {
        memset(&g_mock_wvs[i], 0, sizeof g_mock_wvs[i]);
        g_mock_wvs[i].used = true;
        g_mock_wvs[i].id = wv_id;
        g_mock_wvs[i].hist_idx = -1;
        snprintf(g_mock_wvs[i].ua, sizeof g_mock_wvs[i].ua, "%s", s1 ? s1 : "");
        snprintf(g_mock_wvs[i].init_js, sizeof g_mock_wvs[i].init_js, "%s", s2 ? s2 : "");
        g_mock_wv_live++;
        return jni_new_str(e, "1");
      }
    }
    return NULL;
  }
  MockAndWv *w = mock_wv_find(wv_id);
  if (!w) return op == WV_OP_DESTROY ? jni_new_str(e, "1") : NULL;
  if (op == WV_OP_DESTROY) {
    memset(w, 0, sizeof *w);
    g_mock_wv_live--;
    return jni_new_str(e, "1");
  }
  if (op == WV_OP_GEOM) {
    w->vis = aux_id != 0;
    if (jg && jg->n >= 8) memcpy(w->geom, jg->v, 8 * sizeof(float));
    return jni_new_str(e, "1");
  }
  if (op == WV_OP_LOAD_URL || op == WV_OP_LOAD_HTML) {
    snprintf(w->url, sizeof w->url, "%s", op == WV_OP_LOAD_URL ? (s1 ? s1 : "") : ((s2 && s2[0]) ? s2 : "about:blank"));
    snprintf(w->title, sizeof w->title, "%s", op == WV_OP_LOAD_HTML ? "Android 富文本" : "Android OAuth");
    w->hist_idx++;
    w->hist_len = w->hist_idx + 1;
    w->can_back = w->hist_idx > 0;
    w->can_fwd = false;
    jstring ju = jni_new_str(e, w->url);
    jstring jt = jni_new_str(e, w->title);
    Java_dev_kuaw_KuawView_nativeWebViewEvent(e, obj, wv_id, WV_EV_LOAD, ju, jt,
                                              w->can_back ? JNI_TRUE : JNI_FALSE, JNI_FALSE);
    jni_del_local(e, jt);
    jni_del_local(e, ju);
    return jni_new_str(e, "1");
  }
  if (op == WV_OP_BACK && w->can_back) {
    w->hist_idx--;
    w->can_back = w->hist_idx > 0;
    w->can_fwd = true;
    snprintf(w->title, sizeof w->title, "Android OAuth");
    jstring ju = jni_new_str(e, w->url);
    jstring jt = jni_new_str(e, w->title);
    Java_dev_kuaw_KuawView_nativeWebViewEvent(e, obj, wv_id, WV_EV_LOAD, ju, jt,
                                              w->can_back ? JNI_TRUE : JNI_FALSE, JNI_TRUE);
    jni_del_local(e, jt);
    jni_del_local(e, ju);
    return jni_new_str(e, "1");
  }
  if (op == WV_OP_FORWARD && w->can_fwd) {
    w->hist_idx++;
    w->can_back = true;
    w->can_fwd = w->hist_idx + 1 < w->hist_len;
    snprintf(w->title, sizeof w->title, "Android 富文本");
    jstring ju = jni_new_str(e, w->url);
    jstring jt = jni_new_str(e, w->title);
    Java_dev_kuaw_KuawView_nativeWebViewEvent(e, obj, wv_id, WV_EV_LOAD, ju, jt,
                                              JNI_TRUE, w->can_fwd ? JNI_TRUE : JNI_FALSE);
    jni_del_local(e, jt);
    jni_del_local(e, ju);
    return jni_new_str(e, "1");
  }
  if (op == WV_OP_RELOAD) return jni_new_str(e, "1");
  if (op == WV_OP_EVAL) {
    if (aux_id == 0) {
      snprintf(w->delivered, sizeof w->delivered, "%s", s1 ? s1 : "");
      return jni_new_str(e, "1");
    }
    // 模拟 Chromium WebView.evaluateJavascript 返回的外层 JSON 字符串（含 UTF-16 Emoji 代理对与异常前缀）
    const char *raw_json = (s1 && strstr(s1, "boom_err"))
      ? "\"__KUAW_WV_ERR__:boom_err\""
      : "\"{\\\"sum\\\":42,\\\"rocket\\\":\\\"\\uD83D\\uDE80\\\"}\"";
    jstring jr = jni_new_str(e, raw_json);
    Java_dev_kuaw_KuawView_nativeWebViewEvalDone(e, obj, aux_id, 1, jr);
    jni_del_local(e, jr);
    return jni_new_str(e, "1");
  }
  if (op == WV_OP_INSPECT) {
    char buf[384];
    snprintf(buf, sizeof buf, "1,%d,%d,%d,%.2f,%.2f,%.2f,%.2f\n%s\n%s",
             w->vis ? 1 : 0, w->can_back ? 1 : 0, w->can_fwd ? 1 : 0,
             w->geom[4], w->geom[5], w->geom[6], w->geom[7], w->url, w->title);
    return jni_new_str(e, buf);
  }
  return NULL;
}

typedef struct {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  bool done;
  bool ok;
  char text[1024];
} AsyncWaitBox;

static void on_ext_async_done(uint32_t req_id, KuawExtResult *res, void *ud) {
  (void)req_id;
  AsyncWaitBox *b = (AsyncWaitBox *)ud;
  pthread_mutex_lock(&b->mu);
  b->ok = res->ok;
  snprintf(b->text, sizeof b->text, "%s", res->text ? res->text : "");
  b->done = true;
  pthread_cond_broadcast(&b->cv);
  pthread_mutex_unlock(&b->mu);
  kuaw_ext_result_dispose(res);
}

static bool call_kotlin(const char *method, const char *wire, char *out, size_t cap) {
  AsyncWaitBox box;
  memset(&box, 0, sizeof box);
  pthread_mutex_init(&box.mu, NULL);
  pthread_cond_init(&box.cv, NULL);
  if (!kuaw_ext_call_async(2u, "kotlin", method, wire, strlen(wire), NULL, 0, on_ext_async_done, &box)) return false;
  pthread_mutex_lock(&box.mu);
  while (!box.done) pthread_cond_wait(&box.cv, &box.mu);
  pthread_mutex_unlock(&box.mu);
  pthread_cond_destroy(&box.cv);
  pthread_mutex_destroy(&box.mu);
  snprintf(out, cap, "%s", box.text);
  return box.ok;
}

static bool call_wv_pumping_ui(JNIEnv *env, jobject view, const char *method, const char *text,
                               const char *html_in, char *out_buf, size_t out_cap) {
  AsyncWaitBox box;
  memset(&box, 0, sizeof box);
  pthread_mutex_init(&box.mu, NULL);
  pthread_cond_init(&box.cv, NULL);
  bool queued = kuaw_ext_call_async(
    1u, "webview", method, text ? text : "", text ? strlen(text) : 0u,
    html_in ? (const uint8_t *)html_in : NULL, html_in ? strlen(html_in) : 0u,
    on_ext_async_done, &box);
  if (!queued) return false;
  for (int tick = 0; tick < 2000; tick++) {
    Java_dev_kuaw_KuawView_nativeDrainMainTasks(env, view);
    pthread_mutex_lock(&box.mu);
    bool d = box.done;
    pthread_mutex_unlock(&box.mu);
    if (d) break;
    usleep(1000);
  }
  pthread_cond_destroy(&box.cv);
  pthread_mutex_destroy(&box.mu);
  if (out_buf && out_cap) snprintf(out_buf, out_cap, "%s", box.text);
  return box.done && box.ok;
}
#else
static jobject jni_call_obj(JNIEnv *e, jobject obj, jmethodID mid, ...) {
  (void)obj;
  return mid == (jmethodID)(uintptr_t)0x7715 ? mock_tls_open(e) : NULL;
}
#endif

int main(void) {
  struct JNINativeInterface tbl = {
    .GetObjectClass = jni_get_cls,
    .GetMethodID = jni_get_mid,
    .NewGlobalRef = jni_new_gref,
    .DeleteGlobalRef = jni_del_ref,
    .DeleteLocalRef = jni_del_local,
    .NewLocalRef = jni_new_local,
    .IsSameObject = jni_same,
    .ExceptionCheck = jni_exc_check,
    .ExceptionClear = jni_exc_clear,
    .NewStringUTF = jni_new_str,
    .GetStringUTFChars = jni_get_utf,
    .ReleaseStringUTFChars = jni_rel_utf,
    .NewFloatArray = jni_new_farr,
    .GetFloatArrayRegion = jni_get_farr,
    .SetFloatArrayRegion = jni_set_farr,
    .NewIntArray = jni_new_iarr,
    .SetIntArrayRegion = jni_set_iarr,
    .CallVoidMethod = jni_call_void,
    .CallObjectMethod = jni_call_obj,
    .GetDirectBufferAddress = jni_buf_addr,
    .GetDirectBufferCapacity = jni_buf_cap,
  };
  JNIEnv env = &tbl;
  int dummy_view = 1;
  g_mock_env = &env;
  const struct JNIInvokeInterface vm_tbl = {jvm_get_env, jvm_attach, jvm_detach};
  JavaVM vm = &vm_tbl;
  if (JNI_OnLoad(&vm, NULL) != JNI_VERSION_1_6) return 1;

  Java_dev_kuaw_KuawView_nativeInit(&env, &dummy_view, NULL, 3.0f);
  // Pixel 9 Pro (Android 17) 视口 + 挖孔状态栏 48dp / 手势导航条 24dp
  Java_dev_kuaw_KuawView_nativeResize(&env, &dummy_view, 412.f, 915.f, 3.0f, 48.f, 0.f, 24.f, 0.f);

  // 1. 构建含按钮、输入框、SVG 图标与 300 行虚拟列表的帧，检验单 DirectByteBuffer 绘制指令流与 512 槽缓存命中
  Fb f = {0};
  sc_style(&f, 1, 0, 412, 915, 10, 8, 0xf8fafcffu, SC_INK);
  sc_style(&f, 2, S_BOLD | (8u << S_RADIUS), 140, 38, 8, 6, 0x2563ebffu, SC_WHITE);
  sc_style(&f, 3, (1u << S_BORDER) | (6u << S_RADIUS), 280, 36, 8, 6, SC_WHITE, SC_INK);
  sc_style(&f, 4, 0, 20, 20, 0, 0, 0, 0x2563ebffu);
  sc_style(&f, 5, 0, 392, 420, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 6, S_WRAP, 0, 0, 4, 0, SC_WHITE, SC_INK);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  FB_OP(&f, OP_CREATE, 11, K_BUTTON, 2 | (NF_CLICK << 16));
  FB_OP(&f, OP_INSERT, 10, 11, 0);
  sc_text(&f, 11, "清空抓包");
  FB_OP(&f, OP_CREATE, 12, K_INPUT, 3);
  FB_OP(&f, OP_INSERT, 10, 12, 0);
  sc_text(&f, 12, "200");
  sc_hint(&f, 12, "状态码过滤");
  FB_OP(&f, OP_CREATE, 13, K_SVG, 4);
  FB_OP(&f, OP_INSERT, 10, 13, 0);
  sc_svg(&f, 13, SVG_STROKE, 24.f, 24.f, 2.f, "M3 12h18M12 3v18");
  FB_OP(&f, OP_CREATE, 15, K_IMAGE, 4);
  FB_OP(&f, OP_INSERT, 10, 15, 0);
  sc_img(&f, 15, IMG_FIT_CONTAIN, 0.f, 0.f, SC_TINY_PNG_URI);
  FB_OP(&f, OP_CREATE, 14, K_VLIST, 5);
  FB_OP(&f, OP_INSERT, 10, 14, 0);
  FB_OP(&f, OP_VLIST, 14, 300, 30);
  for (uint32_t r = 0; r < 16; r++) {
    sc_node(&f, 100 + r, K_TEXT, 6, 14, "POST /v1/query 200 OK 12.4ms");
    FB_OP(&f, OP_INDEX, 100 + r, r);
  }
  uint8_t *raw = NULL;
  size_t raw_len = fb_raw(&f, &raw);
  host_submit(raw, raw_len);
  free(raw);

  uint8_t *dl_mem = calloc(256 * 1024, 1);
  MockDirectBuf db = {dl_mem, 256 * 1024};
  jint step1 = Java_dev_kuaw_KuawView_nativeStep(&env, &dummy_view, 1000000000ll, &db);
  int bytes1 = step1 & 0x3fffffff;
  if (bytes1 < 64) { fprintf(stderr, "DisplayList 过短: %d\n", bytes1); return 2; }

  // 逐条解析并核验二进制显示列表结构完整性
  size_t p = 0;
  uint32_t magic = 0, ver = 0;
  memcpy(&magic, dl_mem + p, 4); p += 4;
  memcpy(&ver, dl_mem + p, 4); p += 4;
  if (magic != KDL_MAGIC || ver != KDL_VERSION || ver != 3 || atomic_load(&g_frame_reqs) != 1) return 3;
  if (strcmp(g_meas_sig, "(Ljava/lang/String;FZZF[I[F)V")) return 29; // 和 KuawView.kt 的 measureText 对得上才行，m5.mjs 会比对那一头
  if (strcmp(g_wv_op_sig, "(IIILjava/lang/String;Ljava/lang/String;[F)Ljava/lang/String;")) return 47;
  int n_clear = 0, n_rrect = 0, n_text = 0, n_svg = 0, n_img = 0, n_img_payload = 0, n_clip = 0, n_edit = 0, saw_end = 0;
  while (p + 4 <= (size_t)bytes1) {
    uint32_t op = 0;
    memcpy(&op, dl_mem + p, 4); p += 4;
    if (op == KDL_END) { saw_end = 1; break; }
    else if (op == KDL_CLEAR) { p += 4; n_clear++; }
    else if (op == KDL_RRECT) { p += 32; n_rrect++; }
    else if (op == KDL_TEXT) {
      p += 28;
      uint32_t sl = 0;
      memcpy(&sl, dl_mem + p, 4); p += 4;
      p += sl + ((4u - (sl & 3u)) & 3u);
      uint32_t nsp = 1;
      memcpy(&nsp, dl_mem + p, 4); p += 4;
      if (nsp) return 4; // 这一帧里没有富文本
      n_text++;
    } else if (op == KDL_SVG) {
      uint32_t ncmd = 0;
      memcpy(&ncmd, dl_mem + p + 24, 4);
      p += 28 + (size_t)ncmd * 28;
      n_svg++;
    } else if (op == KDL_IMAGE) {
      uint32_t has_pl = 0;
      memcpy(&has_pl, dl_mem + p + 48, 4);
      p += 52;
      if (has_pl) {
        uint32_t sl = 0;
        memcpy(&sl, dl_mem + p, 4); p += 4;
        p += sl + ((4u - (sl & 3u)) & 3u);
        n_img_payload++;
      }
      n_img++;
    } else if (op == KDL_CLIP_PUSH) { p += 20; n_clip++; }
    else if (op == KDL_CLIP_POP) { n_clip--; }
    else if (op == KDL_EDIT_SYNC) {
      p += 40;
      for (int k = 0; k < 2; k++) {
        uint32_t sl = 0;
        memcpy(&sl, dl_mem + p, 4); p += 4;
        p += sl + ((4u - (sl & 3u)) & 3u);
      }
      n_edit++;
    } else return 4;
  }
  jint step2 = Java_dev_kuaw_KuawView_nativeStep(&env, &dummy_view, 1016000000ll, &db);
  int bytes2 = step2 & 0x3fffffff;
  if (!saw_end || n_clear != 1 || n_rrect < 3 || n_text < 5 || n_svg != 1 || n_img != 1 || n_img_payload != 1 || bytes2 >= bytes1 - 60 || n_clip != 0 || n_edit != 1) {
    fprintf(stderr, "DisplayList 解码计数异常: rrect=%d text=%d svg=%d img=%d/%d b1=%d b2=%d clip=%d edit=%d\n", n_rrect, n_text, n_svg, n_img, n_img_payload, bytes1, bytes2, n_clip, n_edit);
    return 5;
  }
  // 16 行相同文本应当触发 C 侧 512 槽位文字测量缓存，避免重复回调 Kotlin StaticLayout
  if (kuaw_android_measure_cache_hits() < 10 || g_kotlin_meas_calls > 6) {
    fprintf(stderr, "Android C 侧文字测量缓存未生效: hits=%u kotlinCalls=%d\n", kuaw_android_measure_cache_hits(), g_kotlin_meas_calls);
    return 6;
  }

  // 2. BaseInputConnection 中文拼音 composing 门控校验
  float ibox[4], iclip[4];
  core_box(12, ibox, iclip);
  Java_dev_kuaw_KuawView_nativeTouch(&env, &dummy_view, 0, ibox[0] + 10.f, ibox[1] + 10.f, 2000000000ll);
  Java_dev_kuaw_KuawView_nativeTouch(&env, &dummy_view, 1, ibox[0] + 10.f, ibox[1] + 10.f, 2016000000ll);
  Java_dev_kuaw_KuawView_nativeStep(&env, &dummy_view, 2020000000ll, &db);
  if (g_field != 12) return 7;
  g_and_ev_n = 0;
  Java_dev_kuaw_KuawView_nativeOnInput(&env, &dummy_view, (jstring)"200_ni", JNI_TRUE);
  if (g_and_ev_n != 0) return 8;
  Java_dev_kuaw_KuawView_nativeOnInput(&env, &dummy_view, (jstring)"200_你好", JNI_FALSE);
  if (g_and_ev_n != 1 || g_and_ev[0] != EV_INPUT || strcmp(g_and_payload, "200_你好") != 0) return 9;
  Java_dev_kuaw_KuawView_nativeBlurInput(&env, &dummy_view);

  // 3. 120Hz 触屏快划触发 nativeStep bit30 惯性滑行标记（列表 y 范围约 176..596）
  jlong t0 = 3000000000ll;
  Java_dev_kuaw_KuawView_nativeTouch(&env, &dummy_view, 0, 200.f, 480.f, t0);
  for (int i = 1; i <= 5; i++) {
    Java_dev_kuaw_KuawView_nativeTouch(&env, &dummy_view, 2, 200.f, 480.f - (float)i * 25.f, t0 + i * 8333333ll);
  }
  Java_dev_kuaw_KuawView_nativeTouch(&env, &dummy_view, 1, 200.f, 355.f, t0 + 6 * 8333333ll);
  jint step_fling = Java_dev_kuaw_KuawView_nativeStep(&env, &dummy_view, t0 + 7 * 8333333ll, &db);
  if ((step_fling & (1 << 30)) == 0 || core_scroll_pos(14) < 100.f) return 10;

  // 3.5 动画：给按钮、图片、列表各来一段，解码出变形和乘过不透明度的颜色；播完后 bit30 要灭掉
  core_touch_cancel();
  SC_ANIM(&f, 11, 0, 100, KEASE_LINEAR, KANIM_OPACITY | KANIM_TX | KANIM_SCALE, 0, sc_f(0), sc_f(1), sc_f(-40), sc_f(0), sc_f(.5f), sc_f(1));
  SC_ANIM(&f, 15, 0, 100, KEASE_LINEAR, KANIM_OPACITY, 0, sc_f(0), sc_f(1));
  SC_ANIM(&f, 14, 77, 100, KEASE_LINEAR, KANIM_H, 0, sc_f(0), sc_f(420));
  raw_len = fb_raw(&f, &raw);
  host_submit(raw, raw_len);
  free(raw);
  if (atomic_load(&g_frame_reqs) != 2) return 15;
  jint a0 = Java_dev_kuaw_KuawView_nativeStep(&env, &dummy_view, 5000000000ll, &db), a1 = Java_dev_kuaw_KuawView_nativeStep(&env, &dummy_view, 5050000000ll, &db);
  if (!(a0 & (1 << 30)) || !(a1 & (1 << 30))) return 16;
  int n_push = 0, n_pop = 0;
  bool xf = false, faded = false, img = false;
  for (p = 8; p + 4 <= (size_t)(a1 & 0x3fffffff);) {
    uint32_t op, sl, u[12] = {0};
    memcpy(&op, dl_mem + p, 4), p += 4;
    memcpy(u, dl_mem + p, sizeof u);
    float *v = (float *)u;
    if (op == KDL_END) break;
    else if (op == KDL_CLEAR) p += 4;
    else if (op == KDL_RRECT) faded |= u[6] == 0x2563eb80u, p += 32; // 按钮底色 #2563eb 的不透明度减半
    else if (op == KDL_TEXT) memcpy(&sl, dl_mem + p + 28, 4), p += 36 + sl + ((4u - (sl & 3u)) & 3u);
    else if (op == KDL_SVG) p += 28 + (size_t)u[6] * 28;
    else if (op == KDL_IMAGE) img |= fabsf(v[11] - .5f) < .01f, p += 52;
    else if (op == KDL_CLIP_PUSH) p += 20;
    else if (op == KDL_CLIP_POP) {}
    else if (op == KDL_XFORM_PUSH) xf |= fabsf(v[2] + 20.f) < .01f && v[3] == 0.f && fabsf(v[4] - .75f) < .01f && fabsf(v[0] - (g_nodes[11].x + g_nodes[11].w / 2)) < .01f, n_push++, p += 20;
    else if (op == KDL_XFORM_POP) n_pop++;
    else if (op == KDL_EDIT_SYNC) break;
    else return 17;
  }
  if (!xf || !faded || !img || n_push != 1 || n_pop != 1 || fabsf(g_nodes[14].h - 210.f) > 1.f) {
    fprintf(stderr, "Android 动画指令不对：变形=%d 淡色=%d 图片=%d push=%d pop=%d 列表高=%.1f\n", xf, faded, img, n_push, n_pop, g_nodes[14].h);
    return 18;
  }
  jint a2 = Java_dev_kuaw_KuawView_nativeStep(&env, &dummy_view, 5200000000ll, &db);
  if ((a2 & (1 << 30)) || core_animating() || g_anim_done[0] != 14 || g_anim_done[1] != 77 || g_nodes[14].h != 420.f) return 19;
  Java_dev_kuaw_KuawView_nativeReduceMotion(&env, &dummy_view, JNI_TRUE);
  if (!core_reduce_motion()) return 20;
  core_set_reduce_motion(false);

  // 4. OP_CMD 异步队列取出与回执 + TalkBack 无障碍序列化与激活
  plat_cmd(901, CMD_CLIP_SET, 0, 0, "Android剪贴板", (uint32_t)strlen("Android剪贴板"));
  jstring pending = Java_dev_kuaw_KuawView_nativeTakePendingCmd(&env, &dummy_view);
  if (!pending || !strstr((const char *)pending, "901\t2\t")) return 11;
  free(pending);
  Java_dev_kuaw_KuawView_nativeReplyCmd(&env, &dummy_view, 901, 1, (jstring)"");
  if (g_and_ev[0] != EV_REPLY || g_and_ev[1] != 901) return 12;

  jint ax_len = Java_dev_kuaw_KuawView_nativeCollectAx(&env, &dummy_view, &db);
  uint32_t ax_magic = 0, ax_cnt = 0;
  memcpy(&ax_magic, dl_mem, 4);
  memcpy(&ax_cnt, dl_mem + 4, 4);
  if (ax_len < 16 || ax_magic != KAX_MAGIC || ax_cnt < 3) return 13;
  g_and_ev_n = 0;
  if (!Java_dev_kuaw_KuawView_nativeAxPress(&env, &dummy_view, 11) || g_and_ev_n != 1 || g_and_ev[0] != EV_PRESS || g_and_ev[1] != 11) return 14;

  // 5. 内联富文本：分段换算成 UTF-16 下标进测量和显示列表，颜色跟着不透明度变淡，等宽输入框把字体带过去
  core_reset();
  sc_style(&f, 1, 1u << S_ALIGN, 412, 915, 0, 8, SC_WHITE, SC_INK);
  sc_style(&f, 2, S_BOLD, 0, 0, 0, 0, 0, SC_INK);
  sc_style(&f, 3, 0, 0, 0, 0, 0, 0xfde047ffu, 0xef4444ffu);
  sc_style(&f, 4, S_MONO, 0, 0, 0, 0, 0, 0x00000000u);
  sc_style(&f, 5, S_MONO, 200, 36, 0, 0, SC_WHITE, SC_INK);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  sc_node(&f, 20, K_TEXT, 2, 10, "\xF0\x9F\x9A\x80 状态 OK 完"); // UTF-16：🚀 占 0..2，状态 占 3..5，OK 占 6..8，完 在 9
  sc_node(&f, 21, K_INPUT, 5, 10, "abc");
  if (fb_apply(&f)) return 21;
  core_layout(412, 915);
  float plain_w = g_nodes[20].w;
  int calls = g_kotlin_meas_calls;
  FB_OP(&f, OP_SPANS, 20, 1, 5, 6, 3 | ((KSPAN_FG | KSPAN_BG) << 16)); // 只改颜色：测量结果还能用原来缓存的
  if (fb_apply(&f)) return 21;
  core_layout(412, 915);
  if (g_kotlin_meas_calls != calls || g_nodes[20].w != plain_w) return 22;
  FB_OP(&f, OP_SPANS, 20, 3, 5, 6, 3 | ((KSPAN_FG | KSPAN_BG | KSPAN_BOLD) << 16), 12, 2, 4 | ((KSPAN_FG | KSPAN_MONO) << 16), 15, 3, 3 | (KSPAN_MONO << 16));
  if (fb_apply(&f)) return 21;
  core_layout(412, 915);
  static const jint want_meas[9] = {3, 5, KDS_NORMAL, 6, 8, KDS_MONO, 9, 10, KDS_SANS};
  if (g_nodes[20].w <= plain_w || g_meas_nspan != 9 || memcmp(g_meas_spans, want_meas, sizeof want_meas)) {
    fprintf(stderr, "Android 分段没算进测量：宽 %.0f → %.0f，分段数组长 %d\n", plain_w, g_nodes[20].w, g_meas_nspan);
    return 23;
  }
  SC_ANIM(&f, 20, 0, 100, KEASE_LINEAR, KANIM_OPACITY | KANIM_HOLD_END, 0, sc_f(.5f), sc_f(.5f));
  if (fb_apply(&f)) return 21;
  field_enter(21);
  jint r0 = Java_dev_kuaw_KuawView_nativeStep(&env, &dummy_view, 9000000000ll, &db) & 0x3fffffff;
  static const uint32_t want_dl[15] = {3, 5, 0xef444480u, 0xfde04780u, KDS_NORMAL, 6, 8, 0xffffff00u, 0, KDS_MONO, 9, 10, 0, 0, KDS_SANS};
  bool rich = false, ed_mono = false;
  for (p = 8; p + 4 <= (size_t)r0;) {
    uint32_t op, sl, cnt, mode;
    memcpy(&op, dl_mem + p, 4), p += 4;
    if (op == KDL_END) break;
    else if (op == KDL_CLEAR) p += 4;
    else if (op == KDL_RRECT) p += 32;
    else if (op == KDL_TEXT) {
      memcpy(&sl, dl_mem + p + 28, 4), p += 32 + sl + ((4u - (sl & 3u)) & 3u);
      memcpy(&cnt, dl_mem + p, 4), p += 4;
      if (cnt == 3) rich = !memcmp(dl_mem + p, want_dl, sizeof want_dl);
      p += (size_t)cnt * 20;
    } else if (op == KDL_EDIT_SYNC) memcpy(&mode, dl_mem + p + 8, 4), ed_mono = mode == 512u, p = (size_t)r0;
    else if (op != KDL_CLIP_POP) return 24;
  }
  if (!rich || !ed_mono) {
    fprintf(stderr, "Android 显示列表里的分段不对：分段=%d 等宽输入框=%d\n", rich, ed_mono);
    return 25;
  }
  sc_style(&f, 6, S_MONO, 0, 0, 0, 0, 0, SC_INK); // 整段等宽、没有分段
  FB_OP(&f, OP_CREATE, 22, K_TEXT, 6);
  FB_OP(&f, OP_INSERT, 10, 22, 0);
  sc_text(&f, 22, "mono");
  if (fb_apply(&f)) return 21;
  core_layout(412, 915);
  if (g_meas_mono != 1 || g_meas_nspan != -1) return 26;

  // 6. M13 静态文本选区 UTF-16 背景分段编码与 Mod+C 静默剪贴板命令
  Java_dev_kuaw_KuawView_nativeBlurInput(&env, &dummy_view);
  FB_OP(&f, OP_STYLE, 22, 6 | (NF_SELECT << 16));
  if (fb_apply(&f)) return 21;
  core_layout(412, 915);
  if (plat_text_hit(22, 0.f, 4.f) != 0 || plat_text_hit(22, 200.f, 4.f) != 4) return 27;
  if (!core_select_range(22, 1, 3)) return 27;
  jint r_sel = Java_dev_kuaw_KuawView_nativeStep(&env, &dummy_view, 9100000000ll, &db) & 0x3fffffff;
  static const uint32_t want_sel_dl[5] = {1, 3, 0, KSEL_BG, 0};
  bool saw_sel_span = false;
  for (p = 8; p + 4 <= (size_t)r_sel;) {
    uint32_t op, sl, cnt;
    memcpy(&op, dl_mem + p, 4), p += 4;
    if (op == KDL_END || op == KDL_EDIT_SYNC) break;
    else if (op == KDL_CLEAR) p += 4;
    else if (op == KDL_RRECT) p += 32;
    else if (op == KDL_TEXT) {
      memcpy(&sl, dl_mem + p + 28, 4);
      bool is_mono_node = (sl == 4 && !memcmp(dl_mem + p + 32, "mono", 4));
      p += 32 + sl + ((4u - (sl & 3u)) & 3u);
      memcpy(&cnt, dl_mem + p, 4), p += 4;
      if (is_mono_node && cnt == 1 && !memcmp(dl_mem + p, want_sel_dl, sizeof want_sel_dl)) saw_sel_span = true;
      p += (size_t)cnt * 20;
    } else if (op != KDL_CLIP_POP) return 28;
  }
  if (!saw_sel_span) return 28;
  g_and_ev_n = 0;
  if (!core_key("c", KMOD_PRIMARY)) return 30;
  jstring clip_cmd = Java_dev_kuaw_KuawView_nativeTakePendingCmd(&env, &dummy_view);
  if (!clip_cmd || strncmp((const char *)clip_cmd, "0\t2\t", 4) != 0 || !strstr((const char *)clip_cmd, "\non")) return 31;
  free(clip_cmd);
  Java_dev_kuaw_KuawView_nativeReplyCmd(&env, &dummy_view, 0, 1, (jstring)"");
  if (g_and_ev_n != 0) return 32;

  // 7. M17 Android IME 软键盘高度同步、Activity 前后台生命周期与 CMD_SHARE 分享面板队列验证
  Java_dev_kuaw_KuawView_nativeKeyboard(&env, &dummy_view, 310.f);
  (void)Java_dev_kuaw_KuawView_nativeStep(&env, &dummy_view, 9200000000ll, &db);
  if (fabsf(core_keyboard_height() - 310.f) > 0.1f || g_and_ev[0] != EV_VIEWPORT || !strstr(g_and_payload, ",310.0")) return 33;
  Java_dev_kuaw_KuawView_nativeKeyboard(&env, &dummy_view, 0.f);
  (void)Java_dev_kuaw_KuawView_nativeStep(&env, &dummy_view, 9300000000ll, &db);
  if (core_keyboard_height() != 0.f || g_and_ev[0] != EV_VIEWPORT || strstr(g_and_payload, ",310.0") != NULL) return 34;

  // 返回键要带着记号交给业务层，少了它业务不知道没人要时该还给系统，用户按返回就退不出去
  (void)Java_dev_kuaw_KuawView_nativeKey(&env, &dummy_view, (jstring)"Escape", KMOD_BACK); // 第一下先清掉上面留着的文字选区
  (void)Java_dev_kuaw_KuawView_nativeKey(&env, &dummy_view, (jstring)"Escape", KMOD_BACK);
  if (g_and_ev[0] != EV_KEY || g_and_ev[2] != KMOD_BACK || strcmp(g_and_payload, "Escape") != 0) return 108;

  Java_dev_kuaw_KuawView_nativeLifecycle(&env, &dummy_view, LIFE_BACKGROUND);
  if (g_and_ev[0] != EV_LIFECYCLE || g_and_ev[2] != LIFE_BACKGROUND || strcmp(g_and_payload, "background") != 0) return 35;
  Java_dev_kuaw_KuawView_nativeLifecycle(&env, &dummy_view, LIFE_ACTIVE);
  if (g_and_ev[0] != EV_LIFECYCLE || g_and_ev[2] != LIFE_ACTIVE || strcmp(g_and_payload, "active") != 0) return 36;

  sc_cmd(&f, 818, CMD_SHARE, 0xffffffffu, 0xffffffffu, "Android 分享\n\n/sdcard/log.txt\n首行\n次行");
  if (fb_apply(&f)) return 37;
  jstring share_cmd = Java_dev_kuaw_KuawView_nativeTakePendingCmd(&env, &dummy_view);
  if (!share_cmd || strncmp((const char *)share_cmd, "818\t18\t", 7) != 0 || !strstr((const char *)share_cmd, "\n首行\n次行")) return 38;
  free(share_cmd);
  Java_dev_kuaw_KuawView_nativeReplyCmd(&env, &dummy_view, 818, 1, (jstring)"android.intent.action.SEND");
  if (g_and_ev[0] != EV_REPLY || g_and_ev[1] != 818 || g_and_ev[2] != 1 || strcmp(g_and_payload, "android.intent.action.SEND") != 0) return 39;

  // 8. Android KUAW_DATA_DIR 沙盒路径注入、4 字节 Emoji -> Modified UTF-8（CheckJNI 安全）及异步 HTTP 队列唤醒验证
  Java_dev_kuaw_KuawView_nativeSetDataDir(&env, &dummy_view, (jstring)"/tmp/kuaw-android-sandbox");
  const char *and_dd = getenv("KUAW_DATA_DIR");
  if (!and_dd || strcmp(and_dd, "/tmp/kuaw-android-sandbox") != 0) return 40;

  // "A🚀\0Z"（UTF-8 共 7 字节）-> Modified UTF-8: 'A'(0x41) + CESU-8 U+D83D(ED A0 BD) + U+DE80(ED BA 80) + NUL(C0 80) + 'Z'(0x5A)
  static const uint8_t expect_mutf8[10] = {0x41, 0xED, 0xA0, 0xBD, 0xED, 0xBA, 0x80, 0xC0, 0x80, 0x5A};
  char *mutf8 = kuaw_android_utf8_to_mutf8("A\xF0\x9F\x9A\x80\0Z", 7);
  if (!mutf8 || strlen(mutf8) != 10 || memcmp(mutf8, expect_mutf8, 10) != 0) {
    free(mutf8);
    return 41;
  }
  uint32_t rt_len = 0;
  char *rt_utf8 = kuaw_android_mutf8_to_utf8(mutf8, &rt_len);
  free(mutf8);
  if (!rt_utf8 || rt_len != 7 || memcmp(rt_utf8, "A\xF0\x9F\x9A\x80\0Z", 7) != 0) {
    free(rt_utf8);
    return 48;
  }
  free(rt_utf8);

  // 验证输入法传入 JNI Modified UTF-8 Emoji 时自动还原为标准 4 字节 UTF-8 上报 EV_INPUT
  field_enter(21);
  g_and_ev_n = 0;
  Java_dev_kuaw_KuawView_nativeOnInput(&env, &dummy_view, (jstring)"Hi_\xED\xA0\xBD\xED\xBA\x80", JNI_FALSE);
  if (g_and_ev_n != 1 || g_and_ev[0] != EV_INPUT || strcmp(g_and_payload, "Hi_\xF0\x9F\x9A\x80") != 0) return 49;
  Java_dev_kuaw_KuawView_nativeBlurInput(&env, &dummy_view);

  int reqs_before_http = atomic_load(&g_frame_reqs);
  const char *and_http_env = "POST https://api.kuaw.test/v1/stream\n\n{\"k\":1}";
  plat_cmd(950, CMD_HTTP_STREAM, 15000, 0, and_http_env, (uint32_t)strlen(and_http_env));
  if (atomic_load(&g_frame_reqs) != reqs_before_http + 1) {
    fprintf(stderr, "Android plat_cmd 异步入队未主动触发 requestFrame 唤醒: before=%d after=%d\n", reqs_before_http, atomic_load(&g_frame_reqs));
    return 42;
  }
  jstring http_cmd = Java_dev_kuaw_KuawView_nativeTakePendingCmd(&env, &dummy_view);
  if (!http_cmd || strcmp((const char *)http_cmd, "950\t10\t15000\t0\nPOST https://api.kuaw.test/v1/stream\n\n{\"k\":1}") != 0) {
    fprintf(stderr, "Android CMD_HTTP_STREAM 出队格式不符: %s\n", http_cmd ? (const char *)http_cmd : "(null)");
    free(http_cmd);
    return 43;
  }
  free(http_cmd);
  Java_dev_kuaw_KuawView_nativeHttpStream(&env, &dummy_view, 950, 200, (jstring)"content-type: text/event-stream\n");
  if (g_and_ev[0] != EV_HTTP_STREAM || g_and_ev[1] != 950 || g_and_ev[2] != 200) return 44;
  Java_dev_kuaw_KuawView_nativeHttpStream(&env, &dummy_view, 950, 1, (jstring)"SGVsbG8=");
  if (g_and_ev[0] != EV_HTTP_STREAM || g_and_ev[1] != 950 || g_and_ev[2] != 1 || strcmp(g_and_payload, "SGVsbG8=") != 0) return 45;
  Java_dev_kuaw_KuawView_nativeHttpStream(&env, &dummy_view, 950, 2, (jstring)"");
  if (g_and_ev[0] != EV_HTTP_STREAM || g_and_ev[1] != 950 || g_and_ev[2] != 2) return 46;

#ifdef KUAW_WITH_EXT
  // 9. --ext webview Android 原生 WV_ANDROID_OPS 多线程全链路检验（挂载 / 双向 Emoji 消息桥 / JSON 代理对求值 / 历史栈 / <Dialog> 模态遮挡 / 销毁回收）
  if (!kuaw_ext_register(kuaw_ext_webview())) return 50;
  core_reset();
  sc_style(&f, 1, 0, 412, 915, 10, 8, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 360, 220, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 3, 0, 320, 180, 0, 0, SC_WHITE, SC_INK);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  sc_node(&f, 30, K_BOX, 2, 10, NULL);
  sc_node(&f, 40, K_BOX, 3, 10, NULL);
  sc_node(&f, 41, K_BOX, 3, 40, NULL);
  if (fb_apply(&f)) return 51;
  (void)Java_dev_kuaw_KuawView_nativeStep(&env, &dummy_view, 9500000000ll, &db);

  KuawExtResult sync_res;
  if (!kuaw_ext_call_sync("webview", "info", "", 0, NULL, 0, &sync_res)) return 52;
  bool info_ok = sync_res.text && strstr(sync_res.text, "\"backend\":\"android-webview\"") &&
                 strstr(sync_res.text, "\"nativeAvailable\":true") &&
                 strstr(sync_res.text, "\"platform\":\"android\"");
  kuaw_ext_result_dispose(&sync_res);
  if (!info_ok) return 53;

  char wv_out[1024] = {0};
  int sched_before = atomic_load(&g_sched_main_reqs);
  if (!call_wv_pumping_ui(&env, &dummy_view, "create",
                          "30\tKuawAndroidUA/0.5\nhttps://oauth.kuaw.test/authorize\n\nwindow.__init=1;",
                          NULL, wv_out, sizeof wv_out)) {
    return 54;
  }
  int wv1 = atoi(wv_out);
  if (wv1 <= 0 || atomic_load(&g_sched_main_reqs) <= sched_before || g_mock_wv_live != 1) return 55;

  // HTML 导航 -> 历史栈前进/后退
  char arg_buf[256];
  snprintf(arg_buf, sizeof arg_buf, "%d\nhttps://app.kuaw.test/", wv1);
  if (!call_wv_pumping_ui(&env, &dummy_view, "setHtml", arg_buf, "<h1>报表</h1>", wv_out, sizeof wv_out)) return 56;
  snprintf(arg_buf, sizeof arg_buf, "%d", wv1);
  if (!call_wv_pumping_ui(&env, &dummy_view, "inspect", arg_buf, NULL, wv_out, sizeof wv_out) ||
      !strstr(wv_out, "\"backend\":\"android-webview\"") ||
      !strstr(wv_out, "\"canGoBack\":true") ||
      !strstr(wv_out, "\"visible\":true")) {
    return 57;
  }
  if (!call_wv_pumping_ui(&env, &dummy_view, "goBack", arg_buf, NULL, wv_out, sizeof wv_out) || strcmp(wv_out, "1") != 0) return 58;
  if (!call_wv_pumping_ui(&env, &dummy_view, "goForward", arg_buf, NULL, wv_out, sizeof wv_out) || strcmp(wv_out, "1") != 0) return 59;

  // 宿主 -> WebView postMessage 队列派发 + WebView -> 宿主 Modified UTF-8 Emoji 消息回传
  snprintf(arg_buf, sizeof arg_buf, "%d\n{\"hello\":\"android\"}", wv1);
  if (!call_wv_pumping_ui(&env, &dummy_view, "postMessage", arg_buf, NULL, wv_out, sizeof wv_out)) return 60;
  Java_dev_kuaw_KuawView_nativeDrainMainTasks(&env, &dummy_view);
  MockAndWv *mw1 = mock_wv_find(wv1);
  if (!mw1 || !strstr(mw1->delivered, "_deliver(")) return 61;

  jstring j_em_msg = jni_new_str(&env, "oauth_ok_\xED\xA0\xBD\xED\xBA\x80");
  jstring j_empty = jni_new_str(&env, "");
  Java_dev_kuaw_KuawView_nativeWebViewEvent(&env, &dummy_view, wv1, WV_EV_MESSAGE, j_em_msg, j_empty, JNI_FALSE, JNI_FALSE);
  jni_del_local(&env, j_empty);
  jni_del_local(&env, j_em_msg);
  if (g_and_ev[0] != EV_EXT || !strstr(g_and_payload, "oauth_ok_\xF0\x9F\x9A\x80")) return 62;

  // evaluateJavaScript：Chromium 外层 JSON 字符串 + \uD83D\uDE80 代理对解码 + JS 异常前缀拒绝传播
  snprintf(arg_buf, sizeof arg_buf, "%d\n({ sum: 42 })", wv1);
  if (!call_wv_pumping_ui(&env, &dummy_view, "eval", arg_buf, NULL, wv_out, sizeof wv_out) ||
      !strstr(wv_out, "\"sum\":42") || !strstr(wv_out, "\xF0\x9F\x9A\x80")) {
    return 63;
  }
  snprintf(arg_buf, sizeof arg_buf, "%d\nthrow new Error('boom_err')", wv1);
  if (call_wv_pumping_ui(&env, &dummy_view, "eval", arg_buf, NULL, wv_out, sizeof wv_out) ||
      !strstr(wv_out, "boom_err")) {
    return 64;
  }

  // 打开 <Dialog> 模态框（作用域锁定在节点 40）：背景 WebView(节点 30) 自动隐藏，模态内 WebView(节点 41) 正常可见
  if (!call_wv_pumping_ui(&env, &dummy_view, "create", "41\t\n\n\n", "<p>modal</p>", wv_out, sizeof wv_out)) return 65;
  int wv2 = atoi(wv_out);
  sc_cmd(&f, 801, CMD_MODAL, 40, 0, "");
  if (fb_apply(&f)) return 66;
  (void)kuaw_ext_call_sync("webview", "sync", "", 0, NULL, 0, &sync_res);
  kuaw_ext_result_dispose(&sync_res);
  Java_dev_kuaw_KuawView_nativeDrainMainTasks(&env, &dummy_view);

  snprintf(arg_buf, sizeof arg_buf, "%d", wv1);
  if (!call_wv_pumping_ui(&env, &dummy_view, "inspect", arg_buf, NULL, wv_out, sizeof wv_out) ||
      !strstr(wv_out, "\"occludedByModal\":true") || !strstr(wv_out, "\"visible\":false")) {
    return 67;
  }
  snprintf(arg_buf, sizeof arg_buf, "%d", wv2);
  if (!call_wv_pumping_ui(&env, &dummy_view, "inspect", arg_buf, NULL, wv_out, sizeof wv_out) ||
      !strstr(wv_out, "\"occludedByModal\":false") || !strstr(wv_out, "\"visible\":true")) {
    return 68;
  }

  // 关闭模态框 -> 背景 WebView 自动恢复可见；随后卸载全部实例 -> 0 残留
  sc_cmd(&f, 802, CMD_MODAL, 0, 0, "");
  if (fb_apply(&f)) return 69;
  snprintf(arg_buf, sizeof arg_buf, "%d", wv1);
  if (!call_wv_pumping_ui(&env, &dummy_view, "inspect", arg_buf, NULL, wv_out, sizeof wv_out) ||
      !strstr(wv_out, "\"occludedByModal\":false") || !strstr(wv_out, "\"visible\":true")) {
    return 70;
  }
  // 10. Kotlin 插件：没接上、正常、业务错误、抛异常、不返回、主动发事件，都不能崩也不能漏
  if (!kuaw_ext_register(kuaw_ext_kotlin())) return 72;
  char kt[256];
  if (call_kotlin("call", "probe\necho\n{}", kt, sizeof kt) || strncmp(kt, "NOT_READY\n", 10)) return 73;
  Java_dev_kuaw_KuawPlugins_nativeBind(&env, &dummy_view);
  Java_dev_kuaw_KuawPlugins_nativeBind(&env, &dummy_view); // 界面重建会再调一次
  if (!call_kotlin("call", "probe\necho\n{\"t\":\"😀\"}", kt, sizeof kt) || strcmp(kt, "{\"t\":\"😀\"}")) return 74;
  if (!call_kotlin("callSerial", "probe\necho\n7", kt, sizeof kt) || strcmp(kt, "7")) return 75;
  if (call_kotlin("call", "probe\nrefuse\n", kt, sizeof kt) || strcmp(kt, "TOO_LOUD\n太吵")) return 76;
  if (call_kotlin("call", "probe\nthrow\n", kt, sizeof kt) || strncmp(kt, "FAILED\n", 7) || g_exc) return 77;
  if (call_kotlin("call", "probe\nsilent\n", kt, sizeof kt) || strncmp(kt, "FAILED\n", 7)) return 78;
  jstring ev = jni_new_str(&env, "probe.tick"), ej = jni_new_str(&env, "{\"f\":\"\xED\xA0\xBD\xED\xB8\x80\"}"); // Java 给的表情是两个三字节的半截
  Java_dev_kuaw_KuawPlugins_nativeEmit(&env, &dummy_view, ev, ej);
  jni_del_local(&env, ev);
  jni_del_local(&env, ej);
  if (g_and_ev[0] != EV_EXT || strcmp(g_and_payload, "kotlin\tprobe.tick\n{\"f\":\"😀\"}")) return 79;

  // 11. 换窗后网页组件要在新窗里重建，并回到当时的网址。换过去再换回来，各验一遍
  int other_view = 3;
  jobject to[] = {&other_view, &dummy_view};
  char was[160];
  snprintf(was, sizeof was, "%s", mock_wv_find(wv1)->url);
  for (int k = 0; k < 2; k++) {
    memset(g_mock_wvs, 0, sizeof g_mock_wvs); // 旧窗里的组件跟着旧窗一起没了
    g_mock_wv_live = 0;
    Java_dev_kuaw_KuawView_nativeInit(&env, to[k], NULL, 3.0f);
    const int both[] = {wv1, wv2};
    for (int w = 0; w < 2; w++) {
      snprintf(arg_buf, sizeof arg_buf, "%d", both[w]);
      if (!call_wv_pumping_ui(&env, to[k], "inspect", arg_buf, NULL, wv_out, sizeof wv_out)) return 93;
      if (!mock_wv_find(both[w])) return 94;
    }
    if (!was[0] || strcmp(mock_wv_find(wv1)->url, was)) return 95;
    if (g_mock_wv_live != 2) return 96;
  }

  kuaw_ext_shutdown();
  Java_dev_kuaw_KuawView_nativeDrainMainTasks(&env, &dummy_view);
  if (g_mock_wv_live != 0) return 71;
  if (!atomic_load(&g_detached)) return 92; // 工作线程退出前没从虚拟机上摘下来，真机上系统会直接中止进程
#endif

  // wss:// 的 Java 桥：四种结局都要说得清楚，不能崩、不能卡
  static const char *const say[] = {NULL, "证书不对", "Java 那边出错了", NULL, "界面还没准备好"};
  for (g_tls_mode = 0; g_tls_mode < 5; g_tls_mode++) { // 最后一轮：界面已经没了
    int fd = open("/dev/null", O_RDONLY);
    char *e = plat_tls_open("example.com", 443, fd);
    bool same = e && say[g_tls_mode] ? !strcmp(e, say[g_tls_mode]) : !e && !say[g_tls_mode];
    free(e);
    if (!same || g_exc) return 80 + g_tls_mode;
    if ((g_tls_mode == 4) != (fcntl(fd, F_GETFD) < 0)) return 90; // 没交给 Java 的要自己关掉
    close(fd);
  }
  if (g_local_views != 4) return 91;
  Java_dev_kuaw_KuawView_nativeDestroy(&env, &dummy_view);

  // 界面重建：按返回退出再打开、装完新版系统自动重开，都是同一个进程里换一个 KuawView。新的先建好，旧的才收到 onStop 和销毁
  int old_view = 1, new_view = 2;
  uint32_t hits = kuaw_android_measure_cache_hits();
  core_reset();
  Java_dev_kuaw_KuawView_nativeInit(&env, &old_view, NULL, 3.0f);
  sc_style(&f, 1, 0, 412, 915, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 4, 0, 20, 20, 0, 0, 0, SC_INK);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  FB_OP(&f, OP_CREATE, 15, K_IMAGE, 4);
  FB_OP(&f, OP_INSERT, 10, 15, 0);
  sc_img(&f, 15, IMG_FIT_CONTAIN, 0.f, 0.f, SC_TINY_PNG_URI);
  if (fb_apply(&f)) return 100;
  Java_dev_kuaw_KuawView_nativeResize(&env, &old_view, 412.f, 915.f, 3.0f, 48.f, 0.f, 24.f, 0.f);
  jint with_png = Java_dev_kuaw_KuawView_nativeStep(&env, &old_view, 20000000000ll, &db);
  jint id_only = Java_dev_kuaw_KuawView_nativeStep(&env, &old_view, 20010000000ll, &db);
  if (id_only >= with_png) return 101;
  Java_dev_kuaw_KuawView_nativeInit(&env, &new_view, NULL, 3.0f);
  if (g_js_starts != 1) return 102; // 起第二个 JS 引擎的话，两个抢同一棵界面树，屏幕就白了
  if (!g_nodes[10].used || !g_nodes[15].used) return 103;
  Java_dev_kuaw_KuawView_nativeResize(&env, &new_view, 412.f, 915.f, 3.0f, 48.f, 0.f, 24.f, 0.f);
  if (Java_dev_kuaw_KuawView_nativeStep(&env, &new_view, 20020000000ll, &db) != with_png) return 104; // 新界面手里没有图片，要重新送
  int evs = g_and_ev_n;
  Java_dev_kuaw_KuawView_nativeLifecycle(&env, &new_view, LIFE_ACTIVE);
  evs = g_and_ev_n;
  Java_dev_kuaw_KuawView_nativeLifecycle(&env, &old_view, LIFE_BACKGROUND);
  if (g_and_ev_n != evs) return 105; // 旧界面迟到的“进后台”不能算到新界面头上
  jint stale = Java_dev_kuaw_KuawView_nativeStep(&env, &old_view, 20030000000ll, &db);
  if (stale <= 0 || stale >= 12) return 106; // 0 会让 Kotlin 那头以为缓冲区不够，一路加大到 8 MB
  Java_dev_kuaw_KuawView_nativeDestroy(&env, &old_view);
  int reqs = atomic_load(&g_frame_reqs);
  plat_frame();
  if (atomic_load(&g_frame_reqs) != reqs + 1) return 107; // 旧界面销毁不能把新界面的绑定也拆掉
  (void)Java_dev_kuaw_KuawView_nativeStep(&env, &new_view, 20040000000ll, &db);
  Java_dev_kuaw_KuawView_nativeDestroy(&env, &new_view);
  free(dl_mem);
  core_reset();
  printf("Android JNI 单缓冲宿主 ASan+UBSan 全路径自检通过（DisplayList=%d B, 缓存命中=%u, TalkBack 节点=%u, CheckJNI MUTF-8 与流式 HTTP 通过）\n",
         bytes1, hits, ax_cnt);
  return 0;
}
