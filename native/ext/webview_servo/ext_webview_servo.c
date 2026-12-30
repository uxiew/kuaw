// @kuaw-ext/webview-servo：把 Servo 接成 <WebView backend="servo"> 的外挂内核。实验性质，只有点名才会用到。
// - 编译和安装都不需要 libservo，运行时按绝对路径加载；仓库里没有任何 Servo（MPL-2.0）代码；
// - 软件离屏渲染：Servo 画好一帧 → 取回 RGBA → 转成宿主的预乘 ARGB → 贴到 <surface> 上；什么时候出下一帧由我们说了算（refresh driver），看不见时就放慢；
// - 全部在界面主线程上跑。Servo 的回调里只记事，等 servo_spin_event_loop 返回之后再处理：在回调里调回 Servo 可能撞上它内部的借用检查而直接退出进程。
#include "servo_abi.h"
#include "../webview_sidecar/sidecar_kit.h"
#include "../webview_sidecar/sidecar_timer.h"

#define SV_HIST 32
#define SV_DATA_URL "data:text/html;charset=utf-8;base64,"

typedef struct { char *src, *base; bool html; } SvEntry; // 上游接口没有前进后退，历史自己记：能回到之前的地址，但滚动位置、表单内容不会保留
enum { SV_ASK_EVAL = 0, SV_ASK_LOADED, SV_ASK_DRAIN };
typedef struct {
  uint32_t seq;
  int kind;
  bool sent;
  void *token;
  char *js; // 页面还没准备好，先存着
} SvAsk;

typedef struct {
  uint32_t id; // 0 = 空位
  WvkView v;
  SvView *web;
  SvRefresh *drv;
  bool visible, ready, bridged, want_frame, frame_ready, shooting, ours, armed;
  uint8_t st[16];
  uint32_t nst;
  char *ua, *init, *url, *title;
  SvEntry hist[SV_HIST];
  int nhist, at;
  SvAsk *ask;
  uint32_t nask, cap_ask;
  uint64_t next_drain;
  float mx, my;
} SvWv;

static SvWv g_wv[WVK_MAX];
static SvServo *g_servo;
static char g_path[1200], g_why[1500], *g_ua;
static bool g_gave_up, g_in_pump;
static int32_t g_wake_posted;
static uint32_t g_seq;
static ExtMu g_load_mu = EXT_MU_INIT;
static const KuawWvSidecarBackendV1 SV_BACKEND;

static SvWv *sv_find(uint32_t id) {
  for (int i = 0; id && i < WVK_MAX; i++)
    if (g_wv[i].id == id) return &g_wv[i];
  return NULL;
}
static SvWv *ud_wv(void *ud) { return sv_find((uint32_t)(uintptr_t)ud); }
static void sv_event(SvWv *w, int kind, const char *a, const char *b) { g_api->event(w->id, kind, a, b, w->at > 0, w->at + 1 < w->nhist); }

// ---------- 找库 ----------
static bool sv_file(const char *p) {
#ifdef _WIN32
  wchar_t w[1200];
  DWORD a = MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1200) > 0 ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
#else
  return access(p, R_OK) == 0;
#endif
}
static bool sv_abs(const char *p) {
#ifdef _WIN32
  return p[0] && p[1] == ':' && (p[2] == '\\' || p[2] == '/');
#else
  return p[0] == '/';
#endif
}
static bool sv_locate(void) {
#if defined(_WIN32)
  static const char *const NAMES[] = {"servo_capi.dll", "servo.dll"};
#elif defined(__APPLE__)
  static const char *const NAMES[] = {"libservo_capi.dylib", "libservo.dylib"};
#else
  static const char *const NAMES[] = {"libservo_capi.so", "libservo.so"};
#endif
  char exe[1024], self[1024], dir[1100];
  if (!wvk_dir(false, exe, sizeof exe, NULL, 0) || !wvk_dir(true, self, sizeof self, NULL, 0)) return false;
#ifdef __APPLE__
  // 打成 .app 的应用只认包里那份，不看环境变量（理由同 CEF）
  bool app = strlen(exe) > 15 && !strcmp(exe + strlen(exe) - 15, "/Contents/MacOS");
#else
  bool app = false;
#endif
  char env[1100] = "";
#ifdef _WIN32
  wchar_t we[1100];
  DWORD en = GetEnvironmentVariableW(L"KUAW_SERVO_LIB", we, 1100);
  if (en > 0 && en < 1100) WideCharToMultiByte(CP_UTF8, 0, we, -1, env, sizeof env, NULL, NULL);
#else
  const char *e = getenv("KUAW_SERVO_LIB");
  if (e) snprintf(env, sizeof env, "%s", e);
#endif
  if (env[0] && !app) {
    if (sv_abs(env) && sv_file(env)) {
      snprintf(g_path, sizeof g_path, "%s", env);
      return true;
    }
    snprintf(g_why, sizeof g_why, "KUAW_SERVO_LIB=%s 不是一个存在的文件（要写绝对路径）", env);
    return false;
  }
  for (int d = 0; d < 3; d++) {
    snprintf(dir, sizeof dir, d == 0 ? "%s/../Frameworks" : "%s/servo", d == 2 ? self : exe);
    for (int n = 0; n < 2; n++) {
      snprintf(g_path, sizeof g_path, "%s/%s", dir, NAMES[n]);
      if (sv_file(g_path)) return true;
    }
  }
  g_path[0] = 0;
  snprintf(g_why, sizeof g_why, "没找到 libservo。上游不发布现成的动态库，要自己从 Servo 0.9.0+ 的 ffi/capi 编一个，再用 KUAW_SERVO_LIB 指过去");
  return false;
}
static bool sv_probe(uint32_t platform, bool load, char *why, size_t cap) { // 任何线程
  (void)platform;
  ext_mu_lock(&g_load_mu);
  bool ok = !g_gave_up && (g_path[0] || sv_locate());
  if (ok && load && !sv_load(g_path, g_why, sizeof g_why)) {
    ok = false;
    g_gave_up = true;
  }
  if (!ok) snprintf(why, cap, "Servo 用不了：%s", g_why);
  ext_mu_unlock(&g_load_mu);
  return ok;
}
static bool sv_needs_surface(void) { return true; }

// ---------- Servo 的回调：只记事 ----------
static void sv_fire(void) { // 任何线程
  if (__atomic_exchange_n(&g_wake_posted, 1, __ATOMIC_ACQ_REL) == 0) g_api->wake(&SV_BACKEND);
}
static void on_ping(const SvRequest *rq, SvResponse *rs, void *ud) { // Servo 的内部线程。页面有消息要取
  (void)rq; (void)rs; (void)ud;
  __atomic_store_n((int32_t *)ud, 1, __ATOMIC_RELEASE);
  sv_fire();
}
static int32_t g_pinged;
static void on_status(SvView *web, int32_t status, void *ud) {
  (void)web;
  SvWv *w = ud_wv(ud);
  if (w && w->nst < sizeof w->st) w->st[w->nst++] = (uint8_t)status;
}
static void on_frame(SvView *web, void *ud) {
  (void)web;
  SvWv *w = ud_wv(ud);
  if (w) w->frame_ready = true;
}
static void on_want_frame(void *ud) {
  SvWv *w = ud_wv(ud);
  if (w) w->want_frame = true;
}
static void on_shot(const uint8_t *rgba, uint32_t pw, uint32_t ph, int32_t err, void *ud) {
  SvWv *w = ud_wv(ud);
  if (!w) return;
  w->shooting = false;
  if (err || !rgba || !wvk_image_fit(&w->v.img, pw, ph)) return;
  uint64_t n = (uint64_t)pw * ph; // 上面已经保证单边不超过 8192，不会溢出
  for (uint64_t i = 0; i < n; i++, rgba += 4) { // Servo 给的是没有预乘的 RGBA
    uint32_t a = rgba[3];
    w->v.img.px[i] = a == 255 ? 0xff000000u | (uint32_t)rgba[0] << 16 | (uint32_t)rgba[1] << 8 | rgba[2]
                              : a << 24 | (rgba[0] * a + 127) / 255 << 16 | (rgba[1] * a + 127) / 255 << 8 | (rgba[2] * a + 127) / 255;
  }
  wvk_damage(&w->v, 0, 0, (int)pw, (int)ph);
}

// ---------- 执行 JS ----------
static const char *sv_js_error(int32_t e) {
  static const char *const T[] = {"页面已经不在了", "脚本有语法错误", "脚本执行出错", "Servo 内部错误", "页面还没准备好", "返回值没法转换"};
  return e >= 0 && e < 6 ? T[e] : "脚本执行失败";
}
static void sv_drained(SvWv *w, const char *s, size_t n, bool loaded);
static void on_js(const SvValue *val, int32_t err, void *ud) {
  uint32_t seq = (uint32_t)(uintptr_t)ud;
  for (int k = 0; k < WVK_MAX; k++) {
    SvWv *w = &g_wv[k];
    for (uint32_t i = 0; w->id && i < w->nask; i++) {
      if (w->ask[i].seq != seq) continue;
      SvAsk a = w->ask[i];
      w->ask[i] = w->ask[--w->nask];
      size_t n = 0;
      const char *s = val && V.js_kind(val) == SV_JS_STRING ? V.js_string(val, &n) : NULL;
      char *z = (char *)malloc(n + 1); // 上游给的不带结尾的 0
      if (z) {
        if (n) memcpy(z, s, n);
        z[n] = 0;
      }
      if (a.kind == SV_ASK_EVAL) g_api->js_done(a.token, val != NULL, val ? (s && z ? z : "null") : sv_js_error(err));
      else sv_drained(w, s && z ? z : "", n, a.kind == SV_ASK_LOADED);
      free(z);
      free(a.js);
      return;
    }
  }
}
static void sv_ask(SvWv *w, int kind, const char *js, void *token) {
  if (w->nask == w->cap_ask) {
    uint32_t cap = w->cap_ask ? w->cap_ask * 2 : 8;
    SvAsk *t = (SvAsk *)realloc(w->ask, cap * sizeof *t);
    if (!t) {
      if (kind == SV_ASK_EVAL && token) g_api->js_done(token, false, "内存不足");
      return;
    }
    w->ask = t;
    w->cap_ask = cap;
  }
  bool now = w->ready && w->web;
  uint32_t seq = ++g_seq ? g_seq : ++g_seq;
  w->ask[w->nask++] = (SvAsk){seq, kind, now, token, now ? NULL : wvk_dup(js)};
  if (now) V.eval(w->web, js, on_js, (void *)(uintptr_t)seq);
}
static void sv_flush_asks(SvWv *w) {
  for (uint32_t i = 0; i < w->nask; i++) {
    if (w->ask[i].sent) continue;
    w->ask[i].sent = true;
    char *js = w->ask[i].js;
    w->ask[i].js = NULL;
    V.eval(w->web, js ? js : "null", on_js, (void *)(uintptr_t)w->ask[i].seq);
    free(js);
  }
}
static void sv_drop_asks(SvWv *w, const char *why) {
  for (uint32_t i = 0; i < w->nask; i++) {
    if (w->ask[i].kind == SV_ASK_EVAL && w->ask[i].token) g_api->js_done(w->ask[i].token, false, why);
    free(w->ask[i].js);
  }
  w->nask = 0;
}

// ---------- 消息桥 ----------
// 上游没有“网页调原生”的接口。页面把消息攒在数组里，再请求一次 kuaw-ping: 协议叫醒我们，我们用执行 JS 的办法取走。
// 没有自定义协议的版本就只剩定时取，慢一点（最多 250 ms）但不丢
#define SV_PUSH "(window.__kuaw_q=window.__kuaw_q||[]).push(s===undefined?'null':s);"
static const char SV_BRIDGE_PING[] = KUAW_WV_BRIDGE_JS(SV_PUSH "try{fetch('kuaw-ping:m',{mode:'no-cors'}).catch(function(){});}catch(_){}");
static const char SV_BRIDGE_POLL[] = KUAW_WV_BRIDGE_JS(SV_PUSH);
static const char SV_DRAIN[] = // 一行一个 JSON：网址、标题、每条消息。JSON.stringify 不会吐出换行，所以能拿换行当分隔
  "(function(){var q=window.__kuaw_q||[];window.__kuaw_q=[];var j=function(v){return JSON.stringify({v:String(v)});};"
  "return [location.href,document.title].concat(q).map(j).join('\\n');})()";
static void sv_public_url(SvWv *w, char *href) { // setHtml 是用 data: 网址打开的，对外说成 baseUrl 或 about:blank
  SvEntry *e = w->nhist ? &w->hist[w->at] : NULL;
  if (!strncmp(href, "data:", 5) && e && e->html) {
    free(href);
    href = wvk_dup(e->base[0] ? e->base : "about:blank");
  }
  wvk_set(&w->url, href);
}
static void sv_push(SvWv *w, bool html, const char *src, const char *base) {
  while (w->nhist > w->at + 1) { // 从中间去了新地方，后面的作废
    SvEntry *e = &w->hist[--w->nhist];
    free(e->src);
    free(e->base);
  }
  if (w->nhist == SV_HIST) {
    free(w->hist[0].src);
    free(w->hist[0].base);
    memmove(w->hist, w->hist + 1, (SV_HIST - 1) * sizeof *w->hist);
    w->nhist--;
  }
  w->hist[w->nhist] = (SvEntry){wvk_dup(src), wvk_dup(base), html};
  w->at = w->nhist++;
}
static void sv_drained(SvWv *w, const char *s, size_t n, bool loaded) {
  uint32_t id = w->id;
  int line = 0;
  bool moved = false, retitled = false;
  for (const char *p = s, *end = s + n; p < end && w->id == id; line++) {
    const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
    size_t len = (size_t)((nl ? nl : end) - p);
    char *one = (char *)malloc(len + 1), *v = NULL;
    if (one) {
      memcpy(one, p, len);
      one[len] = 0;
      v = ext_json_str_alloc(one, "v", NULL);
      free(one);
    }
    p = nl ? nl + 1 : end;
    if (!v) continue;
    if (line == 0) {
      char *was = wvk_dup(w->url);
      sv_public_url(w, v);
      moved = was && strcmp(was, w->url) != 0;
      free(was);
    } else if (line == 1) {
      retitled = strcmp(w->title, v) != 0;
      wvk_set(&w->title, v);
      if (loaded) {
        if (!w->ours) sv_push(w, false, w->url, ""); // 页面自己跳的
        w->ours = false;
        sv_event(w, KUAW_WV_EV_LOAD, w->url, w->title);
      } else if (moved || retitled) sv_event(w, retitled ? KUAW_WV_EV_TITLE : KUAW_WV_EV_NAV, w->url, w->title);
    } else {
      sv_event(w, KUAW_WV_EV_MESSAGE, v, NULL);
      free(v);
    }
  }
}
static void sv_inject(SvWv *w) { // 从网址打开的页面：没有“文档一开始就执行”的接口，最早只能等 <head> 解析完
  if (w->bridged) return;
  w->bridged = true;
  V.eval(w->web, V.add_protocol ? SV_BRIDGE_PING : SV_BRIDGE_POLL, on_js, NULL);
  if (w->init[0]) V.eval(w->web, w->init, on_js, NULL);
}
static void sv_status(SvWv *w, int st) {
  if (st == SV_LOAD_STARTED) {
    w->ready = w->bridged = false;
  } else if (st == SV_LOAD_HEAD_PARSED || st == SV_LOAD_COMPLETE) {
    w->ready = true;
    if (V.eval) {
      sv_inject(w);
      sv_flush_asks(w);
    }
    if (st == SV_LOAD_COMPLETE) {
      if (V.eval) sv_ask(w, SV_ASK_LOADED, SV_DRAIN, NULL);
      else { // 拿不到网页里的实际网址和标题，只能报我们让它去的那个
        w->ours = false;
        sv_event(w, KUAW_WV_EV_LOAD, w->url, w->title);
      }
    }
  }
}

// ---------- 主循环 ----------
static void sv_pump(void) {
  __atomic_store_n(&g_wake_posted, 0, __ATOMIC_RELEASE);
  if (!g_servo) return;
  if (g_in_pump) {
    tm_at_most(10);
    return;
  }
  g_in_pump = true;
  V.spin(g_servo);
  bool pinged = __atomic_exchange_n(&g_pinged, 0, __ATOMIC_ACQ_REL) != 0, soon = false, any = false;
  uint64_t now = g_host->now_ns();
  for (int i = 0; i < WVK_MAX; i++) {
    SvWv *w = &g_wv[i];
    if (!w->id || !w->web) continue;
    any = true;
    uint8_t st[sizeof w->st];
    uint32_t n = w->nst;
    memcpy(st, w->st, n);
    w->nst = 0;
    uint32_t id = w->id;
    for (uint32_t k = 0; k < n && w->id == id; k++) sv_status(w, st[k]);
    if (w->id != id || !w->web) continue;
    if (w->frame_ready && !w->shooting) {
      w->frame_ready = false;
      w->shooting = true;
      V.view_paint(w->web);
      V.view_shot(w->web, on_shot, (void *)(uintptr_t)id);
    }
    if (w->want_frame) {
      w->want_frame = false;
      V.refresh_start_frame(w->drv);
      soon = soon || w->visible;
    }
    if (V.eval && w->bridged && (pinged || now >= w->next_drain)) {
      w->next_drain = now + 250000000ull;
      sv_ask(w, SV_ASK_DRAIN, SV_DRAIN, NULL);
    }
  }
  g_in_pump = false;
  if (any) tm_at_most(soon ? 16 : 100);
}

static bool sv_start(const char *ua, char *why, size_t cap) {
  if (g_servo) {
    if (ua[0] && strcmp(ua, g_ua ? g_ua : "")) g_host->log("webview-servo：Servo 的 User-Agent 整个进程只有一个，以第一个 <WebView> 的为准");
    return true;
  }
  if (g_gave_up || !sv_probe(0, true, why, cap)) return false;
  SvBuilder *b = V.builder_create();
  SvOptions *o = V.options_create();
  V.options_set_multiprocess(o, false); // 多进程模式要求主程序的 main 配合，做不到
  V.builder_set_options(b, o);
  if (ua[0]) {
    SvPrefs *p = V.prefs_create();
    V.prefs_set_string(p, "user_agent", ua);
    V.builder_set_prefs(b, p);
    g_ua = wvk_dup(ua);
  }
  V.builder_set_waker(b, (SvWaker){sv_fire});
  if (V.add_protocol && V.add_protocol(b, "kuaw-ping", on_ping, &g_pinged, true) != 0) V.add_protocol = NULL;
  tm_start(sv_fire);
  g_servo = V.builder_build(b); // b 由它拿走
  if (!g_servo) {
    tm_stop();
    g_gave_up = true;
    snprintf(g_why, sizeof g_why, "servo_builder_build 返回空");
    snprintf(why, cap, "Servo 用不了：%s", g_why);
    return false;
  }
  if (!V.eval) g_host->log("webview-servo：这个 libservo 没有导出 servo_webview_evaluate_javascript（0.9.0 就没有），evaluateJavaScript、window.kuaw 消息和标题都用不了，只能显示网页");
  return true;
}

// ---------- 输入 ----------
static uint32_t sv_mods(uint32_t m) {
  return (m & KMOD_ALT ? SV_MOD_ALT : 0) | (m & KMOD_CTRL ? SV_MOD_CTRL : 0) | (m & KMOD_META ? SV_MOD_META : 0) | (m & KMOD_SHIFT ? SV_MOD_SHIFT : 0);
}
static void sv_key1(SvWv *w, const char *key, const char *code, uint32_t mods) {
  V.keyboard(w->web, 0, key, code, mods);
  V.keyboard(w->web, 1, key, code, mods);
  tm_at_most(0);
}
static int surf_key(void *ud, const KKey *k) {
  SvWv *w = ud_wv(ud);
  if (!w || !w->web || !V.keyboard) return SURF_KEY_APP;
  if (k->up) return SURF_KEY_EATEN;
  bool chord = (k->mods & (KMOD_CTRL | KMOD_META)) != 0;
  if (!k->name[1] || !strcmp(k->name, "Space")) { // 打字的键等上屏的字来了再发，免得发两遍
    if (!chord && k->text && k->text[0]) return SURF_KEY_TEXT;
    char code[8] = "";
    char c = k->name[0];
    if (c >= 'a' && c <= 'z') snprintf(code, sizeof code, "Key%c", c - 32);
    else if (c >= '0' && c <= '9') snprintf(code, sizeof code, "Digit%c", c);
    sv_key1(w, k->name[1] ? " " : k->name, code[0] ? code : NULL, sv_mods(k->mods));
  } else sv_key1(w, k->name, k->name, sv_mods(k->mods)); // Enter、ArrowLeft 这些两边叫法一样
  return SURF_KEY_EATEN;
}
static void surf_text(void *ud, const char *s, uint32_t n) { // 上游没有输入法接口，只能一个字一个字当按键发
  SvWv *w = ud_wv(ud);
  if (!w || !w->web || !V.keyboard) return;
  for (uint32_t i = 0; i < n;) {
    uint8_t c = (uint8_t)s[i];
    uint32_t len = c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
    if (i + len > n) break;
    char one[5] = {0};
    memcpy(one, s + i, len);
    sv_key1(w, one, NULL, 0);
    i += len;
  }
}
static bool surf_caret(void *ud, float out[4]) {
  SvWv *w = ud_wv(ud);
  if (!w) return false;
  out[0] = w->mx;
  out[1] = w->my - 10.f;
  out[2] = 1.f;
  out[3] = 20.f;
  return true;
}
static bool surf_pointer(void *ud, uint32_t phase, uint32_t button, float x, float y, uint32_t mods) {
  (void)mods;
  SvWv *w = ud_wv(ud);
  if (!w || !w->web || !V.mouse_move || !V.mouse_button) return false;
  float s = wvk_scale(&w->v);
  V.mouse_move(w->web, x * s, y * s);
  if (phase == SURF_DOWN || phase == SURF_UP) V.mouse_button(w->web, phase == SURF_UP, button == 1 ? 2 : 0, x * s, y * s);
  if (phase == SURF_DOWN) w->mx = x, w->my = y;
  tm_at_most(0);
  return phase != SURF_HOVER;
}
static bool surf_wheel(void *ud, float x, float y, float dy, uint32_t mods) {
  SvWv *w = ud_wv(ud);
  if (!w || !w->web || !V.wheel) return false;
  float s = wvk_scale(&w->v);
  bool side = (mods & KMOD_SHIFT) != 0;
  float d = -dy * s; // 宿主往下滚是正。上游头文件写的是“和 DOM 一样”，实现却是往上滚为正（DOM 那头会再取反），以实现为准
  V.wheel(w->web, side ? d : 0, side ? 0 : d, 0, 0, x * s, y * s);
  tm_at_most(0);
  return true;
}
static void surf_resize(void *ud, float vw, float vh, float scale) {
  SvWv *w = ud_wv(ud);
  if (!w || vw < 1.f || vh < 1.f) return;
  scale = wvk_fit_scale(vw, vh, scale);
  bool rescaled = w->v.scale != scale;
  w->v.w = vw;
  w->v.h = vh;
  w->v.scale = scale;
  if (!w->web) return;
  if (rescaled) V.view_set_scale(w->web, scale);
  V.view_resize(w->web, (uint32_t)ceilf(vw * scale), (uint32_t)ceilf(vh * scale));
  tm_at_most(0);
}
static void surf_paint(void *ud, void *g, const float box[4], const float dirty[4], float alpha) {
  (void)dirty;
  SvWv *w = ud_wv(ud);
  if (w) wvk_paint(&w->v, g, box, alpha);
}
static void surf_drop(void *ud) {
  SvWv *w = ud_wv(ud);
  if (w) w->v.surface = 0;
}
static const KSurfaceOps SV_SURF = {surf_paint, surf_resize, surf_key, surf_text, NULL, surf_caret, surf_pointer, surf_wheel, NULL, surf_drop};

// ---------- 外挂内核协议 ----------
static void sv_place(uint32_t id, const KuawWvPlace *at) {
  SvWv *w = sv_find(id);
  if (!w) return;
  wvk_bind(&w->v, at, &SV_SURF, (void *)(uintptr_t)id);
  if (!w->v.surface) surf_resize((void *)(uintptr_t)id, at->geom.box[2], at->geom.box[3], at->scale);
  if (at->geom.visible && !w->visible) tm_at_most(0);
  w->visible = at->geom.visible;
}
static void sv_create(uint32_t id, const KuawWvPlace *at, const char *ua, const char *init) {
  SvWv *w = NULL;
  char why[1600];
  for (int i = 0; i < WVK_MAX && !w; i++)
    if (!g_wv[i].id) w = &g_wv[i];
  if (!w) return;
  *w = (SvWv){.id = id, .ua = wvk_dup(ua), .init = wvk_dup(init), .url = wvk_dup(""), .title = wvk_dup("")};
  if (!sv_start(w->ua, why, sizeof why)) {
    g_api->event(id, KUAW_WV_EV_ERROR, "", why, false, false);
    return;
  }
  sv_place(id, at);
}

static bool sv_open(SvWv *w, const char *url) {
  if (w->web) return V.view_load(w->web, url) == 0;
  if (!g_servo) return false;
  float s = wvk_scale(&w->v), vw = w->v.w >= 1.f ? w->v.w : 1.f, vh = w->v.h >= 1.f ? w->v.h : 1.f;
  void *ud = (void *)(uintptr_t)w->id;
  w->drv = V.refresh_create(ud, on_want_frame);
  SvContext *cx = V.context_create((uint32_t)ceilf(vw * s), (uint32_t)ceilf(vh * s), w->drv);
  if (!cx) {
    V.refresh_free(w->drv);
    w->drv = NULL;
    return false;
  }
  SvViewBuilder *b = V.vb_create(g_servo, cx); // cx 由它拿走
  V.vb_set_delegate(b, (SvDelegate){ud, on_status, on_frame, NULL});
  bool ok = V.vb_set_url(b, url) == 0;
  w->web = V.vb_build(b); // b 由它拿走
  if (w->web) V.view_set_scale(w->web, s);
  return ok && w->web;
}

/** 把 setHtml 的内容做成 data: 网址。桥和 initScript 直接写进文档最前面，比从网址打开的页面早 */
static char *sv_data_url(SvWv *w, const char *html, const char *base) {
  ExtStr doc = {0};
  size_t skip = 0;
  while (html[skip] == ' ' || html[skip] == '\n' || html[skip] == '\r' || html[skip] == '\t') skip++;
  static const char DT[] = "<!doctype";
  size_t k = 0;
  while (DT[k] && (html[skip + k] | 32) == (DT[k] | 32)) k++;
  if (!DT[k]) { // <!doctype> 必须在最前面，插到它前头页面就进怪异模式了
    const char *gt = strchr(html + skip, '>');
    size_t n = gt ? (size_t)(gt + 1 - html) : 0;
    ext_str_add_n(&doc, html, n);
    html += n;
  }
  if (base[0]) {
    ext_str_add(&doc, "<base href=\"");
    for (const char *p = base; *p; p++) {
      if (*p == '"') ext_str_add(&doc, "&quot;");
      else if (*p == '&') ext_str_add(&doc, "&amp;");
      else ext_str_add_ch(&doc, *p);
    }
    ext_str_add(&doc, "\">");
  }
  const char *part[] = {V.eval ? (V.add_protocol ? SV_BRIDGE_PING : SV_BRIDGE_POLL) : "", w->init};
  for (int i = 0; i < 2; i++) {
    if (!part[i][0]) continue;
    ext_str_add(&doc, "<script>");
    for (const char *p = part[i]; *p; p++) { // 脚本里的 </script 会提前结束标签
      if (p[0] == '<' && p[1] == '/') ext_str_add(&doc, "<\\/"), p++;
      else ext_str_add_ch(&doc, *p);
    }
    ext_str_add(&doc, "</script>");
  }
  ext_str_add(&doc, html);
  static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t pre = sizeof SV_DATA_URL - 1;
  char *u = (char *)malloc(pre + (doc.len + 2) / 3 * 4 + 1), *o = u;
  if (u) {
    memcpy(o, SV_DATA_URL, pre);
    o += pre;
    for (size_t i = 0; i < doc.len; i += 3) {
      uint32_t a = (uint8_t)doc.b[i], b = i + 1 < doc.len ? (uint8_t)doc.b[i + 1] : 0, c = i + 2 < doc.len ? (uint8_t)doc.b[i + 2] : 0, x = a << 16 | b << 8 | c;
      *o++ = B64[x >> 18];
      *o++ = B64[x >> 12 & 63];
      *o++ = i + 1 < doc.len ? B64[x >> 6 & 63] : '=';
      *o++ = i + 2 < doc.len ? B64[x & 63] : '=';
    }
    *o = 0;
  }
  ext_str_free(&doc);
  return u;
}
static void sv_visit(SvWv *w) { // 打开历史里当前这一条
  SvEntry *e = &w->hist[w->at];
  char *data = e->html ? sv_data_url(w, e->src, e->base) : NULL;
  uint32_t id = w->id;
  w->ours = true;
  w->ready = false;
  if (!e->html) wvk_set(&w->url, wvk_dup(e->src));
  else wvk_set(&w->url, wvk_dup(e->base[0] ? e->base : "about:blank"));
  bool ok = (!e->html || data) && sv_open(w, data ? data : e->src);
  w = sv_find(id);
  if (!ok && w) {
    w->ours = false;
    sv_event(w, KUAW_WV_EV_ERROR, w->url, g_servo ? "Servo 打不开这个网址" : g_why);
  }
  free(data);
  tm_at_most(0);
}
static void sv_do_load(uint32_t id, bool html, const char *src, const char *base) {
  SvWv *w = sv_find(id);
  if (!w || !g_servo) return;
  sv_push(w, html, src && src[0] ? src : html ? "" : "about:blank", base ? base : "");
  sv_visit(w);
}
static void sv_command(uint32_t id, int op) {
  SvWv *w = sv_find(id);
  if (!w || !w->nhist) return;
  int to = w->at + (op == KUAW_WV_BACK ? -1 : op == KUAW_WV_FORWARD ? 1 : 0);
  if (to < 0 || to >= w->nhist) return;
  w->at = to;
  sv_visit(w);
}
static void sv_run_js(uint32_t id, const char *js, void *token) {
  SvWv *w = sv_find(id);
  if (w && g_servo && V.eval) {
    if (!w->web) sv_do_load(id, false, "about:blank", "");
    w = sv_find(id);
    if (w) sv_ask(w, SV_ASK_EVAL, js, token);
    tm_at_most(0);
  }
  if (token && !(w && g_servo && V.eval)) g_api->js_done(token, false, !g_servo ? (g_why[0] ? g_why : "Servo 没有启动") : !V.eval ? "这个 libservo 不支持执行 JS：0.9.0 的 C 接口没有 servo_webview_evaluate_javascript，要用更新的版本" : "WebView 实例不存在");
}
static void sv_destroy(uint32_t id) {
  SvWv *w = sv_find(id);
  if (!w) return;
  sv_drop_asks(w, "WebView 已销毁");
  SvWv gone = *w;
  memset(w, 0, sizeof *w);
  wvk_unbind(&gone.v);
  if (gone.web) V.view_free(gone.web);
  if (gone.drv) V.refresh_free(gone.drv);
  wvk_image_free(&gone.v.img);
  for (int i = 0; i < gone.nhist; i++) {
    free(gone.hist[i].src);
    free(gone.hist[i].base);
  }
  free(gone.ask);
  free(gone.ua);
  free(gone.init);
  free(gone.url);
  free(gone.title);
}

static const KuawWvSidecarBackendV1 SV_BACKEND = {
  KUAW_WV_SIDECAR_V1, sizeof(KuawWvSidecarBackendV1), "servo", 0, // 0：不参与 auto
  sv_probe, sv_needs_surface, sv_create, sv_place, sv_do_load, sv_command, sv_run_js, sv_destroy, sv_pump,
};

static void m_info(KuawExtCall *call, KuawExtResult *res) {
  char why[1600] = "";
  bool ok = g_api && sv_probe(0, true, why, sizeof why); // 真的加载：不加载就不知道有哪些能力
  if (!g_api) snprintf(why, sizeof why, "宿主没有带 webview 扩展，或者宿主版本太旧");
  ExtStr j = {0};
  const struct { const char *k; bool v; } F[] = {
    {"{\"available\":", ok}, {",\"started\":", g_servo != NULL}, {",\"evaluateJavaScript\":", ok && V.eval}, {",\"input\":", ok && V.keyboard && V.mouse_button}, {",\"instantMessages\":", ok && V.eval && V.add_protocol},
  };
  for (size_t i = 0; i < sizeof F / sizeof *F; i++) {
    ext_str_add(&j, F[i].k);
    ext_str_add(&j, F[i].v ? "true" : "false");
  }
  ext_str_add(&j, ",\"library\":");
  ext_str_add_json_str(&j, ok ? g_path : "");
  ext_str_add(&j, ",\"reason\":");
  ext_str_add_json_str(&j, ok ? "" : why);
  ext_str_add_ch(&j, '}');
  kuaw_ext_ok_text(res, call->host, j.b, j.len);
  ext_str_free(&j);
}
static bool sv_on_init(const KuawExtHostApi *host, void **state) {
  (void)state;
  g_host = host;
  g_api = (const KuawWvSidecarApiV1 *)host->query_service(KUAW_WV_SIDECAR_SERVICE, KUAW_WV_SIDECAR_V1);
  if (!g_api || !g_api->register_backend(&SV_BACKEND)) {
    g_api = NULL;
    host->log("webview-servo：宿主没有带 webview 扩展，Servo 不会生效");
  }
  return true;
}
static void sv_on_cleanup(const KuawExtHostApi *host, void *state) {
  (void)host; (void)state;
  if (g_api) g_api->unregister_backend(&SV_BACKEND);
  if (g_servo) V.servo_free(g_servo); // 上游约定：这之后不会再有 waker 回调
  g_servo = NULL;
  tm_stop();
  free(g_ua);
  g_ua = NULL;
  g_gave_up = true;
}
static const KuawExtMethod SV_METHODS[] = {{"info", m_info, KUAW_EXT_ASYNC}};
static const KuawExtensionV1 SV_EXT = {KUAW_EXT_ABI_V1, "webview_servo", "1.0.0", sv_on_init, sv_on_cleanup, SV_METHODS, 1};
KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_entry(void) { return &SV_EXT; }
