// @kuaw-ext/webview-cef：把 Chromium（CEF）接成 <WebView> 的一个外挂内核。
// - 编译和安装都不需要 libcef：运行时才按绝对路径加载，没有它时 probe 返回 false，应用照常用系统内核；
// - 默认离屏渲染，画面由宿主贴到 <surface> 节点上，所以圆角、滚动裁剪、模态遮挡、多窗口都和普通组件一样，三个平台同一套代码；
//   KUAW_CEF_WINDOWED=1 改成往原生窗口里放子视图（macOS、Windows），系统输入法和读屏更完整，但会盖在所有自绘内容上面；
// - 除特别注明外都在界面主线程上跑（external_message_pump），所以 g_wv 不用锁。只有资源请求在 IO 线程，它只碰 g_docs。
#include "cef_native.h"
#include "cef_keys.h"

#define CF_HTML_HOST "http://kuaw-html.localhost/" // setHtml 没给 baseUrl 时用的假网址。Chromium 会抢在我们拦截之前先去连这个主机，所以必须是 .localhost：
// 它只会解析到本机，不走 DNS 和代理，又算安全来源（Worker、剪贴板这些接口才可用）。换成 .invalid 之类的会往用户的代理发请求
#define CF_DOCS_PER_VIEW 32

typedef struct {
  int id;
  uint32_t nav; // 发出去的时候是第几次导航
  void *token;
} CfEval;

typedef struct {
  uint32_t id; // 0 = 空位
  KCef_browser *br;
  WvkView v;
  WvkImage pop; // 下拉框之类的浮层，CEF 单独给一张图
  KCef_rect pop_at;
  bool pop_on;
  bool visible, failed, composing;
  bool ended; // 主页面加载完了，等 on_state 一起报
  uint32_t nav, doc_seq;
  char *ua, *init, *url, *title;
  char *hold; // 等自定义 UA 生效之后才去的网址
  uint64_t hold_until;
  KCef_registration *watch;
  CfEval *ev;
  uint32_t nev, cap_ev;
  void *parent; // 原生子视图模式下的裁剪容器
  float caret[4];
  float press_x, press_y; // 判断双击用
  uint64_t press_at;
  int clicks;
  bool held;
} CfWv;

typedef struct CfDoc { // setHtml 的内容。后退、刷新时 CEF 会重新要一遍，所以得留着
  struct CfDoc *next;
  uint32_t wv;
  char *url;
  char *html;
  size_t len;
  bool armed; // 刚由 setHtml 发起、还没被取走过
} CfDoc;

static CfWv g_wv[WVK_MAX];
static CfDoc *g_docs;
static ExtMu g_doc_mu = EXT_MU_INIT;

static ExtMu g_load_mu = EXT_MU_INIT;
static char g_dir[1024], g_helper[1200], g_why[1500];
static bool g_started, g_gave_up, g_in_pump, g_windowed, g_sandbox;
static int32_t g_wake_posted;
static int g_live, g_eval_seq;

static CfWv *cf_find(uint32_t id) {
  for (int i = 0; id && i < WVK_MAX; i++)
    if (g_wv[i].id == id) return &g_wv[i];
  return NULL;
}
static void cf_event(CfWv *w, int kind, const char *a, const char *b) {
  bool back = w->br && w->br->can_go_back(w->br), fwd = w->br && w->br->can_go_forward(w->br);
  g_api->event(w->id, kind, a, b, back, fwd);
}
static KCef_browser_host *cf_host(CfWv *w) { return w && w->br ? w->br->get_host(w->br) : NULL; } // 用完要 KDROP

// ---------- 找 libcef 和 helper ----------
static bool cf_try_dir(const char *fmt, const char *a, const char *b) {
  char d[1024], lib[1200];
  int n = snprintf(d, sizeof d, fmt, a, b);
  if (n <= 0 || (size_t)n >= sizeof d || !kcef_abs(d)) return false;
  snprintf(lib, sizeof lib, "%s/%s", d, KCEF_LIB_REL);
  if (!kcef_file(lib)) return false;
  snprintf(g_dir, sizeof g_dir, "%s", d);
  return true;
}
#ifdef __APPLE__
#include <dirent.h>
// .app 里的 helper 叫“<应用名> Helper”。应用名可能被用户改过（在访达里重命名），所以按后缀找，不按名字拼
static bool cf_bundle_helper(const char *frameworks) {
  DIR *d = opendir(frameworks);
  static const char SUF[] = " Helper.app";
  bool hit = false;
  for (struct dirent *e; d && !hit && (e = readdir(d));) {
    size_t n = strlen(e->d_name), k = sizeof SUF - 1;
    if (n <= k || strcmp(e->d_name + n - k, SUF)) continue;
    snprintf(g_helper, sizeof g_helper, "%s/%s/Contents/MacOS/%.*s", frameworks, e->d_name, (int)(n - 4), e->d_name);
    hit = kcef_file(g_helper);
  }
  if (d) closedir(d);
  return hit;
}
#endif
static bool cf_locate(void) {
#ifdef _WIN32
#define CF_HELPER "kuaw-cef-helper.exe"
#define CF_PLAT "win32-x64"
#elif defined(__APPLE__)
#define CF_HELPER "kuaw-cef-helper"
#if defined(__aarch64__)
#define CF_PLAT "darwin-arm64"
#else
#define CF_PLAT "darwin-x64"
#endif
#else
#define CF_HELPER "kuaw-cef-helper"
#if defined(__aarch64__)
#define CF_PLAT "linux-arm64"
#else
#define CF_PLAT "linux-x64"
#endif
#endif
  char exe[1024], self[1024], leaf[256];
  if (!wvk_dir(false, exe, sizeof exe, leaf, sizeof leaf) || !wvk_dir(true, self, sizeof self, NULL, 0)) return false;
  g_dir[0] = g_helper[0] = 0;
#ifdef __APPLE__
  // 正式打成 .app 的应用只认包里那份：包是签过名的，不能让一个环境变量把别的 libcef 塞进来
  char fw[1100];
  snprintf(fw, sizeof fw, "%s/../Frameworks", exe);
  char real[PATH_MAX];
  if (realpath(fw, real) && cf_try_dir("%s%s", real, "")) return cf_bundle_helper(real);
#endif
  char env[1024] = "";
#ifdef _WIN32
  wchar_t we[1024];
  DWORD en = GetEnvironmentVariableW(L"KUAW_CEF_DIR", we, 1024);
  if (en > 0 && en < 1024) WideCharToMultiByte(CP_UTF8, 0, we, -1, env, sizeof env, NULL, NULL);
#else
  const char *e = getenv("KUAW_CEF_DIR");
  if (e) snprintf(env, sizeof env, "%s", e);
#endif
  bool got = env[0] ? cf_try_dir("%s%s", env, "") || cf_try_dir("%s%s", env, "/Release") // 官方包解压出来的样子
                    : cf_try_dir("%s/cef%s", exe, "") || cf_try_dir("%s/../lib/%s/cef", exe, leaf) || cf_try_dir("%s/cef%s", self, "") ||
                        cf_try_dir("%s/../../cef/%s", self, CF_PLAT) || cf_try_dir("%s/../webview-cef/cef/%s", self, CF_PLAT);
  if (!got) {
    if (env[0]) snprintf(g_why, sizeof g_why, "KUAW_CEF_DIR=%s 里没有 %s（要写绝对路径）", env, KCEF_LIB_REL);
    else snprintf(g_why, sizeof g_why, "没找到 libcef：先运行 node node_modules/@kuaw-ext/webview-cef/scripts/fetch-cef.mjs；发布出去的程序要把 cef 目录放在程序旁边，或用 KUAW_CEF_DIR 指过去");
    return false;
  }
  const char *beside[] = {g_dir, self};
  for (int i = 0; i < 2 && !g_helper[0]; i++) {
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", beside[i], CF_HELPER);
    if (kcef_abs(p) && kcef_file(p)) snprintf(g_helper, sizeof g_helper, "%s", p);
  }
  if (!g_helper[0]) {
    snprintf(g_why, sizeof g_why, "有 libcef，但旁边和插件目录里都没有 %s（渲染要在单独的进程里跑）", CF_HELPER);
    return false;
  }
#ifndef __APPLE__
  char icu[1200];
  snprintf(icu, sizeof icu, "%s/icudtl.dat", g_dir);
  if (!kcef_file(icu)) {
    snprintf(g_why, sizeof g_why, "%s 里缺 icudtl.dat：官方包的 Resources/ 和 Release/ 要合到同一个目录，fetch-cef 会替你合好", g_dir);
    return false;
  }
#endif
  return true;
}
static bool cf_probe(uint32_t platform, bool load, char *why, size_t cap) { // 任何线程
  (void)platform;
  ext_mu_lock(&g_load_mu);
  bool ok = !g_gave_up && (g_dir[0] || cf_locate());
  if (ok && load && !C.lib && !kcef_load(g_dir, g_why, sizeof g_why)) {
    ok = false;
    g_gave_up = true; // 加载失败不会自己变好，之后别再试
  }
  if (!ok) {
    if (!g_gave_up) g_dir[0] = 0;
    snprintf(why, cap, "CEF 用不了：%s", g_why);
  }
  ext_mu_unlock(&g_load_mu);
  return ok;
}
static bool cf_needs_surface(void) { return !g_windowed; }

// ---------- 处理器：每个 WebView 一套 ----------
typedef struct {
  KRef ref;
  uint32_t wv; // 只存编号。CEF 可能在 WebView 销毁之后还拿着我们，那时按编号查不到，自然什么都不做
  KHANDLER(KCef_client) client;
  KHANDLER(KCef_life_span_handler) life;
  KHANDLER(KCef_load_handler) load;
  KHANDLER(KCef_display_handler) display;
  KHANDLER(KCef_render_handler) render;
  KHANDLER(KCef_request_handler) request;
  KHANDLER(KCef_resource_request_handler) resource;
  KHANDLER(KCef_context_menu_handler) menu;
  KHANDLER(KCef_dev_tools_message_observer) devtools;
} CfClient;
static int32_t g_objs; // 还没被释放的处理器对象，收尾时应该是 0
static void client_free(KRef *r) {
  __atomic_sub_fetch(&g_objs, 1, __ATOMIC_ACQ_REL);
  free(r);
}
static CfClient *client_of(void *handler) { return (CfClient *)(void *)kref_of((KCef_base_ref_counted *)handler); } // ref 是第一个成员
static CfWv *wv_of(void *handler) { return cf_find(client_of(handler)->wv); }

#define GETTER(field, T) \
  static T *get_##field(KCef_client *self) { return KKEEP(&client_of(self)->field.h); }
GETTER(life, KCef_life_span_handler)
GETTER(load, KCef_load_handler)
GETTER(display, KCef_display_handler)
GETTER(render, KCef_render_handler)
GETTER(request, KCef_request_handler)
GETTER(menu, KCef_context_menu_handler)
#undef GETTER

static void on_after_created(KCef_life_span_handler *self, KCef_browser *b) {
  CfWv *w = wv_of(self);
  g_live++;
  if (w && !w->br) w->br = b; // 创建函数还没返回，后面的回调就要用到它了，所以在这里就记下来。引用留着，不 KDROP
  else KDROP(b);
}
// 子视图模式下返回 1：“窗口我自己拆”。返回 0 的话 CEF 会去关最外层的窗口，也就是把整个应用关了
static int do_close(KCef_life_span_handler *self, KCef_browser *b) {
  (void)self;
  KDROP(b);
  return g_windowed;
}
static void on_before_close(KCef_life_span_handler *self, KCef_browser *b) {
  (void)self;
  g_live--;
  KDROP(b);
}
static int on_before_popup(KCef_life_span_handler *self, KCef_browser *b, KCef_frame *f, int id, const KCefStr *url, const KCefStr *name, int how, int gesture,
                           const void *features, KCef_window_info *info, KCef_client **client, KCef_browser_settings *st, KCef_dictionary_value **extra, int *no_js) {
  (void)self; (void)id; (void)url; (void)name; (void)how; (void)gesture; (void)features; (void)info; (void)client; (void)st; (void)extra; (void)no_js;
  KDROP(f);
  KDROP(b);
  return 1; // 不许网页自己开新窗口，和系统内核的表现一致
}

// 对外只露真网址：假网址说成 about:blank
static char *cf_public_url(char *u) {
  if (u && !strncmp(u, CF_HTML_HOST, sizeof CF_HTML_HOST - 1)) strcpy(u, "about:blank"); // 比原来的短，放得下
  return u;
}
// 第 before 次导航之前发出去、到现在还没回音的 evaluateJavaScript：页面已经换了，不会再有结果
static void cf_fail_evals(CfWv *w, uint32_t before, const char *why) {
  for (uint32_t i = 0; i < w->nev;) {
    if (w->ev[i].nav >= before) {
      i++;
      continue;
    }
    void *t = w->ev[i].token;
    w->ev[i] = w->ev[--w->nev];
    g_api->js_done(t, false, why);
  }
}

// 没有 <title> 时 Chromium 拿网址当标题，系统内核是给空串，这里抹平
static char *cf_clean_title(const CfWv *w, char *t) {
  const char *u = w->url ? w->url : "", *host = strstr(u, "://");
  if (t && (!strcmp(t, u) || (host && !strncmp(host + 3, t, strlen(t)) && (!host[3 + strlen(t)] || strchr("/?#:", host[3 + strlen(t)]))) || strstr(t, "kuaw-html.localhost"))) t[0] = 0;
  return t;
}
static void on_state(KCef_load_handler *self, KCef_browser *b, int loading, int back, int fwd) {
  CfWv *w = wv_of(self);
  // “加载完成”放到这里报，不在 on_load_end 里报：那时能不能前进后退还是上一页的。
  // 标题也直接问当前页要：前进后退时网页从缓存里整个恢复，标题变化的通知比加载完成还晚
  if (w && !loading && w->ended) {
    KCef_browser_host *h = cf_host(w);
    KCef_navigation_entry *e = h ? h->get_visible_navigation_entry(h) : NULL;
    if (e) wvk_set(&w->title, cf_clean_title(w, kcef_take(e->get_title(e))));
    KDROP(e);
    KDROP(h);
  }
  if (w && !loading && w->nav) g_api->event(w->id, w->ended ? KUAW_WV_EV_LOAD : KUAW_WV_EV_NAV, w->url, w->title, back, fwd);
  if (w && !loading) w->ended = false;
  KDROP(b);
}
static void on_load_start(KCef_load_handler *self, KCef_browser *b, KCef_frame *f, int how) {
  (void)how;
  CfWv *w = wv_of(self);
  if (w && f->is_main(f)) w->nav++;
  KDROP(f);
  KDROP(b);
}
static void on_load_end(KCef_load_handler *self, KCef_browser *b, KCef_frame *f, int status) {
  (void)status; // 404 也算加载完，和系统内核一致
  CfWv *w = wv_of(self);
  if (w && f->is_main(f)) {
    wvk_set(&w->url, cf_public_url(kcef_take(f->get_url(f))));
    w->ended = !w->failed;
    w->failed = false;
    cf_fail_evals(w, w->nav, "页面在执行期间跳走了");
  }
  KDROP(f);
  KDROP(b);
}
static void on_load_error(KCef_load_handler *self, KCef_browser *b, KCef_frame *f, int code, const KCefStr *text, const KCefStr *url) {
  CfWv *w = wv_of(self);
  if (w && f->is_main(f) && code != KCEF_ERR_ABORTED) { // ABORTED：被下一次导航打断，不算出错
    w->failed = true;
    char *u = cf_public_url(kcef_dup8(url)), *t = kcef_dup8(text), m[256];
    snprintf(m, sizeof m, "%s（%d）", t && t[0] ? t : "网页加载失败", code);
    cf_event(w, KUAW_WV_EV_ERROR, u, m);
    free(u);
    free(t);
  }
  KDROP(f);
  KDROP(b);
}

static void on_address(KCef_display_handler *self, KCef_browser *b, KCef_frame *f, const KCefStr *url) {
  CfWv *w = wv_of(self);
  if (w && f->is_main(f)) {
    wvk_set(&w->url, cf_public_url(kcef_dup8(url))); // 标题别在这里清：新页面标题碰巧一样时 CEF 不会再报一次
  }
  KDROP(f);
  KDROP(b);
}
static void on_title(KCef_display_handler *self, KCef_browser *b, const KCefStr *title) {
  CfWv *w = wv_of(self);
  char *t = w ? cf_clean_title(w, kcef_dup8(title)) : NULL;
  if (t) {
    wvk_set(&w->title, t);
    if (w->title[0]) cf_event(w, KUAW_WV_EV_TITLE, w->url, w->title);
  }
  KDROP(b);
}
static int on_cursor(KCef_display_handler *self, KCef_browser *b, void *cursor, int type, const void *custom) {
  (void)cursor; (void)custom;
  CfWv *w = wv_of(self);
  if (w && w->v.surface && g_host->surface_cursor) {
    enum { CT_IBEAM = 3, CT_E = 6, CT_N = 7, CT_S = 10, CT_W = 13, CT_NS = 14, CT_EW = 15, CT_COL = 18, CT_ROW = 19 };
    uint32_t c = type == CT_IBEAM ? 1 : type == CT_E || type == CT_W || type == CT_EW || type == CT_COL ? 2 : type == CT_N || type == CT_S || type == CT_NS || type == CT_ROW ? 3 : 0;
    g_host->surface_cursor(w->v.surface, c);
  }
  KDROP(b);
  return w && w->v.surface;
}

// ---------- 离屏画面 ----------
static void get_view_rect(KCef_render_handler *self, KCef_browser *b, KCef_rect *r) {
  CfWv *w = wv_of(self);
  *r = (KCef_rect){0, 0, w && w->v.w >= 1.f ? (int)ceilf(w->v.w) : 1, w && w->v.h >= 1.f ? (int)ceilf(w->v.h) : 1};
  if (r->width > WVK_MAX_PX) r->width = WVK_MAX_PX;
  if (r->height > WVK_MAX_PX) r->height = WVK_MAX_PX;
  KDROP(b);
}
static int get_screen_info(KCef_render_handler *self, KCef_browser *b, KCef_screen_info *si) {
  CfWv *w = wv_of(self);
  si->device_scale_factor = w ? wvk_scale(&w->v) : 1.f;
  si->depth = 24;
  si->depth_per_component = 8;
  si->is_monochrome = 0;
  si->rect = si->available_rect = (KCef_rect){0, 0, w && w->v.w >= 1.f ? (int)ceilf(w->v.w) : 1, w && w->v.h >= 1.f ? (int)ceilf(w->v.h) : 1};
  KDROP(b);
  return 1;
}
static void on_popup_show(KCef_render_handler *self, KCef_browser *b, int show) {
  CfWv *w = wv_of(self);
  if (w) {
    w->pop_on = show != 0;
    if (!show) wvk_image_free(&w->pop);
    if (w->v.surface) g_host->surface_damage(w->v.surface, NULL);
  }
  KDROP(b);
}
static void on_popup_size(KCef_render_handler *self, KCef_browser *b, const KCef_rect *r) {
  CfWv *w = wv_of(self);
  if (w) w->pop_at = *r;
  KDROP(b);
}
static void on_paint(KCef_render_handler *self, KCef_browser *b, int type, size_t nr, const KCef_rect *rs, const void *buf, int pw, int ph) {
  CfWv *w = wv_of(self);
  WvkImage *m = w ? (type == KCEF_PET_POPUP ? &w->pop : &w->v.img) : NULL;
  bool fresh = m && !(m->px && m->w == (uint32_t)pw && m->h == (uint32_t)ph);
  if (m && buf && wvk_image_fit(m, pw, ph)) { // 尺寸越界时整帧丢掉，保留上一帧
    // CEF 给的是 BGRA、已经预乘过 alpha 的字节，小端机器上读成 uint32 正好是 0xAARRGGBB，原样拷。再乘一次 alpha，半透明的地方就会发黑
    const uint32_t *src = (const uint32_t *)buf;
    const KCef_rect all = {0, 0, pw, ph};
    if (fresh || !nr) rs = &all, nr = 1;
    for (size_t i = 0; i < nr; i++) {
      int x0 = rs[i].x > 0 ? rs[i].x : 0, y0 = rs[i].y > 0 ? rs[i].y : 0;
      int64_t x1 = (int64_t)rs[i].x + rs[i].width, y1 = (int64_t)rs[i].y + rs[i].height;
      if (x1 > pw) x1 = pw;
      if (y1 > ph) y1 = ph;
      if (x1 <= x0 || y1 <= y0) continue;
      for (int64_t y = y0; y < y1; y++) memcpy(m->px + (size_t)y * m->w + x0, src + (size_t)y * (size_t)pw + x0, (size_t)(x1 - x0) * 4u);
      if (type == KCEF_PET_VIEW) wvk_damage(&w->v, x0, y0, (int)(x1 - x0), (int)(y1 - y0));
    }
    if (type == KCEF_PET_POPUP && w->v.surface) g_host->surface_damage(w->v.surface, NULL);
  }
  KDROP(b);
}
static void on_ime_bounds(KCef_render_handler *self, KCef_browser *b, const KCef_range *sel, size_t n, const KCef_rect *r) {
  (void)sel;
  CfWv *w = wv_of(self);
  if (w && n) {
    const KCef_rect *e = &r[n - 1];
    w->caret[0] = (float)(e->x + e->width);
    w->caret[1] = (float)e->y;
    w->caret[2] = 1.f;
    w->caret[3] = (float)e->height;
  }
  KDROP(b);
}

// ---------- setHtml 的内容：IO 线程来取 ----------
typedef struct {
  KRef ref;
  KHANDLER(KCef_resource_handler) h;
  size_t len, at;
  char body[];
} CfRes;
static void res_free(KRef *r) {
  __atomic_sub_fetch(&g_objs, 1, __ATOMIC_ACQ_REL);
  free(r);
}
static CfRes *res_of(KCef_resource_handler *self) { return (CfRes *)(void *)kref_of(&self->base); }
static int res_open(KCef_resource_handler *self, KCef_request *rq, int *now, void *cb) {
  (void)self;
  *now = 1;
  KDROP(rq);
  if (cb) ((KCef_base_ref_counted *)cb)->release((KCef_base_ref_counted *)cb);
  return 1;
}
static void res_headers(KCef_resource_handler *self, KCef_response *rs, int64_t *len, KCefStr *redirect) {
  (void)redirect;
  KCefStr mime = kcef_str("text/html"), cs = kcef_str("utf-8");
  rs->set_status(rs, 200);
  rs->set_mime_type(rs, &mime);
  rs->set_charset(rs, &cs);
  C.clear16(&mime);
  C.clear16(&cs);
  *len = (int64_t)res_of(self)->len;
  KDROP(rs);
}
static int res_read(KCef_resource_handler *self, void *out, int want, int *got, void *cb) {
  CfRes *r = res_of(self);
  size_t left = r->len - r->at, n = want > 0 && (size_t)want < left ? (size_t)want : want > 0 ? left : 0;
  if (n) memcpy(out, r->body + r->at, n);
  r->at += n;
  *got = (int)n;
  if (cb) ((KCef_base_ref_counted *)cb)->release((KCef_base_ref_counted *)cb);
  return n > 0;
}

// 这个请求该不该由我们来答。armed：setHtml 刚发起的那一次；另外刷新、前进后退回到它时也要答。
// 用户点链接去同一个真实网址时不能答，那次应该真的联网
static CfDoc *doc_match(uint32_t wv, const char *url, int how, bool take) {
  bool again = (how & 0xff) == KCEF_TT_RELOAD || (how & KCEF_TT_FORWARD_BACK);
  size_t ul = strcspn(url, "#");
  for (CfDoc *d = g_docs; d; d = d->next) {
    size_t dl = strcspn(d->url, "#");
    while (dl && d->url[dl - 1] == '/') dl--; // Chromium 会给光秃秃的域名补上斜杠
    bool same = d->wv == wv && ul >= dl && !strncmp(d->url, url, dl) && (ul == dl || (url[dl] == '/' && ul == dl + 1));
    if (!same || !(d->armed || again || !strncmp(url, CF_HTML_HOST, sizeof CF_HTML_HOST - 1))) continue;
    if (take) d->armed = false;
    return d;
  }
  return NULL;
}
static KCef_resource_handler *get_resource(KCef_resource_request_handler *self, KCef_browser *b, KCef_frame *f, KCef_request *rq) {
  char *url = kcef_take(rq->get_url(rq));
  CfRes *r = NULL;
  ext_mu_lock(&g_doc_mu);
  CfDoc *d = url ? doc_match(client_of(self)->wv, url, rq->get_transition_type(rq), true) : NULL;
  if (d && (r = (CfRes *)calloc(1, sizeof *r + d->len + 1))) {
    r->len = d->len;
    memcpy(r->body, d->html, d->len);
  }
  ext_mu_unlock(&g_doc_mu);
  free(url);
  KDROP(rq);
  KDROP(f);
  KDROP(b);
  if (!r) return NULL;
  __atomic_add_fetch(&g_objs, 1, __ATOMIC_ACQ_REL);
  r->ref = (KRef){1, res_free};
  KINIT(r->h, &r->ref);
  r->h.h.open = res_open;
  r->h.h.get_response_headers = res_headers;
  r->h.h.read = res_read;
  return &r->h.h; // 初始的那个引用交给 CEF
}
static KCef_resource_request_handler *get_resource_handler(KCef_request_handler *self, KCef_browser *b, KCef_frame *f, KCef_request *rq, int is_nav, int is_dl, const KCefStr *from, int *no_default) {
  (void)is_dl; (void)from; (void)no_default;
  CfClient *c = client_of(self);
  bool mine = false;
  if (is_nav && f && f->is_main(f)) {
    char *url = kcef_take(rq->get_url(rq));
    ext_mu_lock(&g_doc_mu);
    mine = url && doc_match(c->wv, url, rq->get_transition_type(rq), false) != NULL;
    ext_mu_unlock(&g_doc_mu);
    free(url);
  }
  KDROP(rq);
  KDROP(f);
  KDROP(b);
  return mine ? KKEEP(&c->resource.h) : NULL;
}
static void on_crash(KCef_request_handler *self, KCef_browser *b, int status, int code, const KCefStr *text) {
  (void)text;
  CfWv *w = wv_of(self);
  if (w) {
    char m[160];
    snprintf(m, sizeof m, "网页进程退出了（状态 %d，代码 %d），调 reload() 可以重来", status, code);
    cf_fail_evals(w, UINT32_MAX, m);
    cf_event(w, KUAW_WV_EV_ERROR, w->url, m);
  }
  KDROP(b);
}
static void on_menu(KCef_context_menu_handler *self, KCef_browser *b, KCef_frame *f, void *params, KCef_menu_model *m) {
  (void)self;
  if (g_windowed == false) m->clear(m); // 离屏时没有窗口可以弹菜单。网页自己的 contextmenu 事件照常有
  if (params) ((KCef_base_ref_counted *)params)->release((KCef_base_ref_counted *)params);
  KDROP(m);
  KDROP(f);
  KDROP(b);
}

static int on_message(KCef_client *self, KCef_browser *b, KCef_frame *f, int source, KCef_process_message *m) {
  (void)source;
  CfWv *w = wv_of(self);
  char *name = kcef_take(m->get_name(m));
  bool post = name && !strcmp(name, "kuaw.msg"), ret = name && !strcmp(name, "kuaw.ret");
  if (w && (post || ret)) {
    KCef_list_value *a = m->get_argument_list(m);
    int id = a->get_int(a, 0), ok = a->get_int(a, 1);
    char *text = kcef_take(a->get_string(a, 2));
    KDROP(a);
    if (post) cf_event(w, KUAW_WV_EV_MESSAGE, text, NULL);
    for (uint32_t i = 0; ret && i < w->nev; i++)
      if (w->ev[i].id == id) {
        void *t = w->ev[i].token;
        w->ev[i] = w->ev[--w->nev];
        g_api->js_done(t, ok != 0, text);
        break;
      }
    free(text);
  }
  free(name);
  KDROP(m);
  KDROP(f);
  KDROP(b);
  return post || ret;
}

static void cf_go(CfWv *w, const char *url) {
  KCef_frame *f = w->br ? w->br->get_main_frame(w->br) : NULL;
  KCefStr u = kcef_str(url);
  if (f) f->load_url(f, &u);
  C.clear16(&u);
  KDROP(f);
}
static void cf_unhold(CfWv *w) {
  char *u = w->hold;
  w->hold = NULL;
  if (u) cf_go(w, u);
  free(u);
}
static void on_ua_set(KCef_dev_tools_message_observer *self, KCef_browser *b, int id, int ok, const void *result, size_t n) {
  (void)id; (void)ok; (void)result; (void)n; // 设置失败也得让页面打开
  CfWv *w = wv_of(self);
  if (w) cf_unhold(w);
  KDROP(b);
}

static KCef_client *client_new(uint32_t wv) {
  CfClient *c = (CfClient *)calloc(1, sizeof *c);
  if (!c) return NULL;
  __atomic_add_fetch(&g_objs, 1, __ATOMIC_ACQ_REL);
  c->ref = (KRef){1, client_free};
  c->wv = wv;
  KINIT(c->client, &c->ref);
  KINIT(c->life, &c->ref);
  KINIT(c->load, &c->ref);
  KINIT(c->display, &c->ref);
  KINIT(c->render, &c->ref);
  KINIT(c->request, &c->ref);
  KINIT(c->resource, &c->ref);
  KINIT(c->menu, &c->ref);
  KINIT(c->devtools, &c->ref);
  KCef_client *h = &c->client.h;
  h->get_life_span_handler = get_life;
  h->get_load_handler = get_load;
  h->get_display_handler = get_display;
  if (!g_windowed) h->get_render_handler = get_render;
  h->get_request_handler = get_request;
  h->get_context_menu_handler = get_menu;
  h->on_process_message_received = on_message;
  c->life.h.on_before_popup = on_before_popup;
  c->life.h.on_after_created = on_after_created;
  c->life.h.do_close = do_close;
  c->life.h.on_before_close = on_before_close;
  c->load.h.on_loading_state_change = on_state;
  c->load.h.on_load_start = on_load_start;
  c->load.h.on_load_end = on_load_end;
  c->load.h.on_load_error = on_load_error;
  c->display.h.on_address_change = on_address;
  c->display.h.on_title_change = on_title;
  c->display.h.on_cursor_change = on_cursor;
  c->render.h.get_view_rect = get_view_rect;
  c->render.h.get_screen_info = get_screen_info;
  c->render.h.on_popup_show = on_popup_show;
  c->render.h.on_popup_size = on_popup_size;
  c->render.h.on_paint = on_paint;
  c->render.h.on_ime_composition_range_changed = on_ime_bounds;
  c->request.h.get_resource_request_handler = get_resource_handler;
  c->request.h.on_render_process_terminated = on_crash;
  c->resource.h.get_resource_handler = get_resource;
  c->menu.h.on_before_context_menu = on_menu;
  c->devtools.h.on_dev_tools_method_result = on_ua_set;
  return h;
}

// ---------- 进程级：启动、消息循环、收尾 ----------
typedef struct {
  KRef ref;
  KHANDLER(KCef_app) app;
  KHANDLER(KCef_browser_process_handler) proc;
} CfApp;
static CfApp g_app; // 静态的：cef_shutdown 之后不会再有人用
static void app_free(KRef *r) { (void)r; }
static KCef_browser_process_handler *get_proc(KCef_app *self) { (void)self; return KKEEP(&g_app.proc.h); }

static void sw(KCef_command_line *cl, const char *name, const char *val) {
  KCefStr n = kcef_str(name), v = kcef_str(val);
  if (val) cl->append_switch_with_value(cl, &n, &v);
  else cl->append_switch(cl, &n);
  C.clear16(&n);
  C.clear16(&v);
}
static void on_command_line(KCef_app *self, const KCefStr *type, KCef_command_line *cl) {
  (void)self;
  if (!type || !type->length) { // 主进程
    const char *kc = getenv("KUAW_CEF_KEYCHAIN");
    if (!(kc && kc[0] == '1')) { // 默认不碰系统钥匙串，否则首次启动会弹框要密码。代价：磁盘上的 cookie 等于没加密
      sw(cl, "use-mock-keychain", NULL);
      sw(cl, "password-store", "basic");
    }
    // Chromium 自己会在后台连 Google：上报表单特征、查更新、对时间、问 AI 功能资格。嵌在别人应用里不该有这些，网页自己发的请求不受影响
    static const char *const QUIET[] = {"disable-component-update", "disable-background-networking", "disable-sync", "disable-domain-reliability", "disable-default-apps", "disable-extensions", "no-pings", "no-first-run"};
    for (size_t i = 0; i < sizeof QUIET / sizeof *QUIET; i++) sw(cl, QUIET[i], NULL);
    sw(cl, "component-updater", "url-source=http://127.0.0.1:9/"); // disable-component-update 管不住“用到时再下载”的那些组件，给它一个必然连不上的更新源
    sw(cl, "disable-features", "AutofillServerCommunication,NetworkTimeServiceQuerying,AimEnabled,AimServerEligibilityEnabled,OptimizationHints,OptimizationGuideModelDownloading,MediaRouter,Translate");
  }
  KDROP(cl);
}
static void on_child(KCef_browser_process_handler *self, KCef_command_line *cl) {
  (void)self;
  sw(cl, "kuaw-cef-dir", g_dir); // helper 靠它找 libcef。值来自我们自己的探测结果，不是网页给的
  KDROP(cl);
}
static const KuawWvSidecarBackendV1 CF_BACKEND;
static void cf_fire(void) { // 定时线程
  if (__atomic_exchange_n(&g_wake_posted, 1, __ATOMIC_ACQ_REL) == 0) g_api->wake(&CF_BACKEND); // 主线程忙的时候别把同一件事排上几百遍
}
static void on_schedule(KCef_browser_process_handler *self, int64_t delay_ms) { // 任何线程
  (void)self;
  tm_at_most(delay_ms);
}
static void cf_pump(void) {
  __atomic_store_n(&g_wake_posted, 0, __ATOMIC_RELEASE);
  if (!g_started) return;
  if (g_in_pump) { // 里面又转了一层消息循环（菜单、拖动）：CEF 不许重入，过会儿再来
    tm_at_most(10);
    return;
  }
  g_in_pump = true;
  nat_work();
  g_in_pump = false;
  bool busy = false;
  for (int i = 0; i < WVK_MAX; i++) busy = busy || (g_wv[i].id && g_wv[i].visible);
  for (int i = 0; i < WVK_MAX; i++)
    if (g_wv[i].hold && g_host->now_ns() > g_wv[i].hold_until) cf_unhold(&g_wv[i]);
  if (g_live) tm_at_most(busy ? 33 : 250); // CEF 偶尔漏通知，留个兜底；看不见时放慢，省电
}

#if defined(__linux__)
static bool cf_read1(const char *path, char want) { // 文件不存在算“没限制”
  FILE *f = fopen(path, "rb");
  int c = f ? fgetc(f) : want;
  if (f) fclose(f);
  return c == want;
}
#endif
#ifdef __linux__
#include <errno.h>
#include <sched.h>
#include <sys/wait.h>
/** 起一个子进程试试沙盒建不建得起来。helper = chrome-sandbox 的路径；NULL = 直接建命名空间 */
static bool cf_try_child(const char *helper) {
  pid_t pid = fork(); // 子进程里只能用异步信号安全的调用：别的线程可能正拿着 malloc 的锁
  if (pid == 0) {
    if (!helper) _exit(unshare(CLONE_NEWUSER | CLONE_NEWPID | CLONE_NEWNET) ? 1 : 0);
    int nul = open("/dev/null", O_RDWR);
    dup2(nul, 1);
    dup2(nul, 2);
    execl(helper, helper, "/bin/true", (char *)NULL);
    _exit(1);
  }
  int st = 1;
  while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
  return pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}
#endif
// 网页代码能不能关进系统沙盒。关不进时网页里的漏洞就直接落在用户权限上，所以能开就开，开不了说一声
static bool cf_sandbox_ok(void) {
#if defined(__APPLE__)
  // 沙盒里的子进程只准读“主包目录”：在 .app 里是整个 .app，否则是主程序所在的目录。libcef 不在这下面的话（开发时它在 node_modules 里），
  // 子进程连框架都打不开，所有网页白屏，只能关掉
  char p[1200], top[1024], real[PATH_MAX];
  if (!wvk_dir(false, top, sizeof top, NULL, 0) || !realpath(g_dir, real)) return false;
  size_t n = strlen(top);
  static const char IN_APP[] = "/Contents/MacOS";
  if (n > sizeof IN_APP - 1 && !strcmp(top + n - (sizeof IN_APP - 1), IN_APP)) top[n -= sizeof IN_APP - 1] = 0;
  snprintf(p, sizeof p, "%s/Chromium Embedded Framework.framework/Libraries/libcef_sandbox.dylib", g_dir);
  return !strncmp(real, top, n) && (real[n] == '/' || !real[n]) && kcef_file(p);
#elif defined(__linux__)
  char p[1200];
  struct stat st;
  snprintf(p, sizeof p, "%s/chrome-sandbox", g_dir);
  // 开了沙盒却建不起来，Chromium 会直接结束整个进程，所以不能只看系统开关，要真的试一次（容器里常见：开关是开的，但被 seccomp 拦了）
  if (geteuid() == 0) return false; // Chromium 不肯以 root 身份开沙盒
  if (stat(p, &st) == 0 && st.st_uid == 0 && (st.st_mode & S_ISUID) && cf_try_child(p)) return true;
  return cf_read1("/proc/sys/kernel/apparmor_restrict_unprivileged_userns", '0') && cf_try_child(NULL); // Ubuntu 24.04 起：能建，但里面没有权限，等于没建成
#else
  return false; // Windows 上 CEF 要求主程序由它的 bootstrap.exe 启动才有沙盒，和“主程序不动”冲突
#endif
}

static bool cf_start(char *why, size_t cap) {
  if (g_started) return true;
  if (g_gave_up || !cf_probe(0, true, why, cap)) return false;
  char leaf[256], dir[1024];
  if (!wvk_dir(false, dir, sizeof dir, leaf, sizeof leaf)) snprintf(leaf, sizeof leaf, "kuaw");
  char *dot = strrchr(leaf, '.');
  if (dot && !strcmp(dot, ".exe")) *dot = 0;
  if (!prof_open(leaf)) {
    snprintf(why, cap, "CEF 用不了：建不了资料目录");
    return false;
  }
  nat_prepare_app();
  g_sandbox = cf_sandbox_ok();
  g_app.ref = (KRef){1, app_free};
  KINIT(g_app.app, &g_app.ref);
  KINIT(g_app.proc, &g_app.ref);
  g_app.app.h.on_before_command_line_processing = on_command_line;
  g_app.app.h.get_browser_process_handler = get_proc;
  g_app.proc.h.on_before_child_process_launch = on_child;
  g_app.proc.h.on_schedule_message_pump_work = on_schedule;

  char tmp[1300];
  const char *logging = getenv("KUAW_CEF_LOG"), *ep = getenv("KUAW_WEBVIEW_EPHEMERAL");
  KCef_settings st;
  memset(&st, 0, sizeof st);
  st.size = sizeof st;
  st.no_sandbox = !g_sandbox;
  st.external_message_pump = 1;
  st.windowless_rendering_enabled = !g_windowed;
  st.command_line_args_disabled = 1; // 应用的命令行参数不许漏给 Chromium，否则谁都能加个 --disable-web-security
  st.disable_signal_handlers = 1;
  st.background_color = 0xffffffffu;
  st.log_severity = logging && logging[0] ? 2 : 99;
  st.browser_subprocess_path = kcef_str(g_helper);
  st.root_cache_path = kcef_str(g_prof.root);
  snprintf(tmp, sizeof tmp, "%s/Default", g_prof.root);
  if (!(ep && ep[0] == '1')) st.cache_path = kcef_str(tmp);
  snprintf(tmp, sizeof tmp, "%s/cef.log", g_prof.root);
  st.log_file = kcef_str(tmp);
#ifdef __APPLE__
  snprintf(tmp, sizeof tmp, "%s/Chromium Embedded Framework.framework", g_dir);
  st.framework_dir_path = kcef_str(tmp);
#else
  st.resources_dir_path = kcef_str(g_dir);
  snprintf(tmp, sizeof tmp, "%s/locales", g_dir);
  st.locales_dir_path = kcef_str(tmp);
#endif
#ifdef _WIN32
  KCef_main_args args = {(void *)GetModuleHandleW(NULL)};
#else
  char *argv[] = {leaf, NULL};
  KCef_main_args args = {1, argv};
#endif
  tm_start(cf_fire); // 初始化过程中就会来约时间
  g_app.app.h.base.add_ref(&g_app.app.h.base);
  g_started = C.initialize(&args, &st, &g_app.app.h, NULL) != 0;
  KCefStr *all[] = {&st.browser_subprocess_path, &st.root_cache_path, &st.cache_path, &st.log_file, &st.framework_dir_path, &st.resources_dir_path, &st.locales_dir_path};
  for (size_t i = 0; i < sizeof all / sizeof *all; i++) C.clear16(all[i]);
  if (!g_started) {
    tm_stop();
    prof_close();
    snprintf(g_why, sizeof g_why, "cef_initialize 失败。设 KUAW_CEF_LOG=1 再跑一次，看资料目录里的 cef.log");
    snprintf(why, cap, "CEF 用不了：%s", g_why);
    g_gave_up = true; // 一个进程里只能初始化一次
    return false;
  }
  if (!g_sandbox) g_host->log("CEF 的网页进程没有系统沙盒（原因见 @kuaw-ext/webview-cef 的说明），只加载你信得过的网页");
  tm_at_most(0);
  return true;
}

// ---------- 键盘、鼠标、输入法 ----------
static uint32_t cf_mods(uint32_t m) {
  return (m & KMOD_SHIFT ? 1u << 1 : 0) | (m & KMOD_CTRL ? 1u << 2 : 0) | (m & KMOD_ALT ? 1u << 3 : 0) | (m & KMOD_META ? 1u << 7 : 0);
}
static void cf_send_key(KCef_browser_host *h, int type, int vk, int native, uint32_t mods, KCefChar ch, KCefChar plain) {
  KCef_key_event e;
  memset(&e, 0, sizeof e);
  e.size = sizeof e;
  e.type = type;
  e.modifiers = mods;
  e.windows_key_code = type == KCEF_KEY_CHAR ? ch : vk;
  e.native_key_code = native;
  e.character = ch;
  e.unmodified_character = plain;
  h->send_key_event(h, &e);
}
// macOS 的方向键、功能键在系统事件里带的是私有区字符，Chromium 靠它认键
static KCefChar cf_mac_char(int vk, KCefChar plain) {
  switch (vk) {
  case 37: return 0xf702;
  case 38: return 0xf700;
  case 39: return 0xf703;
  case 40: return 0xf701;
  case 33: return 0xf72c;
  case 34: return 0xf72d;
  case 35: return 0xf72b;
  case 36: return 0xf729;
  case 46: return 0xf728;
  case 8: return 0x7f;
  case 9: case 13: case 27: case 32: return (KCefChar)vk;
  }
  return vk >= 112 && vk <= 123 ? (KCefChar)(0xf704 + vk - 112) : plain;
}
static CfWv *ud_wv(void *ud) { return cf_find((uint32_t)(uintptr_t)ud); }

static int surf_key(void *ud, const KKey *k) {
  CfWv *w = ud_wv(ud);
  KCef_browser_host *h = cf_host(w);
  if (!h) return SURF_KEY_APP;
  int vk = 0, mac = 0;
  char plain = 0;
  bool known = cf_key_codes(k->name, &vk, &mac, &plain);
#ifdef __APPLE__
  bool cmd = (k->mods & KMOD_META) != 0, chord = (k->mods & (KMOD_META | KMOD_CTRL)) != 0;
#else
  bool cmd = (k->mods & KMOD_CTRL) != 0, chord = cmd || (k->mods & (KMOD_META | KMOD_ALT)) != 0;
#endif
  int answer = k->text && k->text[0] && !chord && vk != 13 && vk != 9 && vk != 8 && vk != 27 ? SURF_KEY_TEXT : SURF_KEY_EATEN;
  if (k->up || !known) {
    KDROP(h);
    return k->up ? SURF_KEY_EATEN : answer;
  }
  uint32_t mods = cf_mods(k->mods) | (k->repeat ? 1u << 13 : 0);
  KCefChar ch = (KCefChar)(unsigned char)plain;
#ifdef __APPLE__
  ch = cf_mac_char(vk, ch);
#else
  mac = 0;
#endif
  cf_send_key(h, KCEF_KEY_RAWDOWN, vk, mac, mods, ch, ch);
  if (vk == 13) cf_send_key(h, KCEF_KEY_CHAR, 13, mac, mods, 13, 13);
  cf_send_key(h, KCEF_KEY_UP, vk, mac, mods, ch, ch); // 不是每个平台都告诉我们松开，统一在这里补
  KDROP(h);
  // 离屏时没有系统菜单替网页执行剪贴板命令，自己来
  KCef_frame *f = cmd && !(k->mods & KMOD_ALT) && plain ? w->br->get_main_frame(w->br) : NULL;
  if (f) {
    void (*op)(KCef_frame *) = plain == 'c' ? f->copy : plain == 'v' ? f->paste : plain == 'x' ? f->cut : plain == 'a' ? f->select_all
                             : plain == 'z' ? (k->mods & KMOD_SHIFT ? f->redo : f->undo) : plain == 'y' ? f->redo : NULL;
#ifndef __APPLE__
    op = NULL; // Windows、Linux 上 Chromium 自己认 Ctrl 组合键，再来一次就粘贴两遍
#endif
    if (op) op(f);
    KDROP(f);
  }
  return answer;
}
static void surf_text(void *ud, const char *s, uint32_t n) {
  CfWv *w = ud_wv(ud);
  KCef_browser_host *h = cf_host(w);
  if (!h || !n) {
    KDROP(h);
    return;
  }
  int vk = 0, mac = 0;
  char plain = 0, one[2] = {s[0], 0};
  if (n == 1 && !w->composing && (unsigned char)s[0] >= 0x20) { // 普通按键走字符事件，网页才收得到 keypress
    cf_key_codes(s[0] == ' ' ? "Space" : one, &vk, &mac, &plain);
    cf_send_key(h, KCEF_KEY_CHAR, vk, mac, 0, (KCefChar)s[0], (KCefChar)(plain ? plain : s[0]));
  } else {
    char *z = (char *)malloc((size_t)n + 1);
    if (z) {
      memcpy(z, s, n);
      z[n] = 0;
      KCefStr t = kcef_str(z);
      KCef_range none = {UINT32_MAX, UINT32_MAX};
      h->ime_commit_text(h, &t, &none, 0);
      C.clear16(&t);
      free(z);
    }
  }
  w->composing = false;
  KDROP(h);
}
static void surf_preedit(void *ud, const char *s, uint32_t n) {
  CfWv *w = ud_wv(ud);
  KCef_browser_host *h = cf_host(w);
  if (!h) return;
  char *z = n ? (char *)malloc((size_t)n + 1) : NULL;
  if (z) {
    memcpy(z, s, n);
    z[n] = 0;
    KCefStr t = kcef_str(z);
    uint32_t len = (uint32_t)t.length;
    KCef_composition_underline u;
    memset(&u, 0, sizeof u);
    u.size = sizeof u;
    u.range = (KCef_range){0, len};
    u.color = 0xff000000u;
    KCef_range none = {UINT32_MAX, UINT32_MAX}, sel = {len, len};
    h->ime_set_composition(h, &t, 1, &u, &none, &sel);
    C.clear16(&t);
    free(z);
    w->composing = true;
  } else if (w->composing) {
    h->ime_cancel_composition(h);
    w->composing = false;
  }
  KDROP(h);
}
static bool surf_caret(void *ud, float out[4]) {
  CfWv *w = ud_wv(ud);
  if (!w) return false;
  if (w->caret[3] <= 0.f) { // 还没开始组词，不知道光标在哪，先用刚才点的位置
    out[0] = w->press_x;
    out[1] = w->press_y - 10.f;
    out[2] = 1.f;
    out[3] = 20.f;
  } else memcpy(out, w->caret, sizeof w->caret);
  return true;
}
static bool surf_pointer(void *ud, uint32_t phase, uint32_t button, float x, float y, uint32_t mods) {
  CfWv *w = ud_wv(ud);
  KCef_browser_host *h = cf_host(w);
  if (!h) return false;
  if (phase == SURF_DRAG) button = 0;
  KCef_mouse_event e = {(int)floorf(x), (int)floorf(y), cf_mods(mods)};
  int which = button == 1 ? 2 : 0; // CEF：0 左、2 右
  if (phase == SURF_DOWN) {
    uint64_t now = g_host->now_ns();
    bool same = now - w->press_at < 400000000ull && fabsf(x - w->press_x) < 4.f && fabsf(y - w->press_y) < 4.f;
    w->clicks = same && w->clicks < 3 ? w->clicks + 1 : 1;
    w->press_at = now;
    w->press_x = x;
    w->press_y = y;
    w->caret[3] = 0.f;
    w->held = which == 0;
    h->send_mouse_move_event(h, &e, 0);
    h->send_mouse_click_event(h, &e, which, 0, w->clicks);
  } else if (phase == SURF_UP) {
    w->held = false;
    h->send_mouse_click_event(h, &e, which, 1, w->clicks > 0 ? w->clicks : 1);
  } else {
    if (w->held) e.modifiers |= 1u << 4;
    h->send_mouse_move_event(h, &e, 0);
  }
  KDROP(h);
  return phase != SURF_HOVER; // 悬停要不要重画由网页自己决定
}
static bool surf_wheel(void *ud, float x, float y, float dy, uint32_t mods) {
  KCef_browser_host *h = cf_host(ud_wv(ud));
  if (!h) return false;
  KCef_mouse_event e = {(int)floorf(x), (int)floorf(y), cf_mods(mods) | 1u << 14};
  bool side = (mods & KMOD_SHIFT) != 0; // 按住 Shift 横着滚
  int d = (int)lroundf(-dy);            // 宿主往下滚是正，CEF 往上滚是正
  h->send_mouse_wheel_event(h, &e, side ? d : 0, side ? 0 : d);
  KDROP(h);
  return true;
}
static void surf_focus(void *ud, bool on) {
  KCef_browser_host *h = cf_host(ud_wv(ud));
  if (h) h->set_focus(h, on);
  KDROP(h);
}
static void surf_resize(void *ud, float vw, float vh, float scale) {
  CfWv *w = ud_wv(ud);
  if (!w) return;
  scale = wvk_fit_scale(vw, vh, scale);
  bool rescaled = w->v.scale != scale;
  w->v.w = vw;
  w->v.h = vh;
  w->v.scale = scale;
  KCef_browser_host *h = cf_host(w);
  if (h) {
    if (rescaled) h->notify_screen_info_changed(h);
    h->was_resized(h);
  }
  KDROP(h);
}
static void surf_paint(void *ud, void *g, const float box[4], const float dirty[4], float alpha) {
  (void)dirty;
  CfWv *w = ud_wv(ud);
  if (!w) return;
  wvk_paint(&w->v, g, box, alpha);
  if (w->pop_on && w->pop.px) {
    WvkView p = {.scale = w->v.scale, .img = w->pop};
    const float at[4] = {box[0] + (float)w->pop_at.x, box[1] + (float)w->pop_at.y, 0, 0};
    wvk_paint(&p, g, at, alpha);
  }
}
static void surf_drop(void *ud) {
  CfWv *w = ud_wv(ud);
  if (w) w->v.surface = 0;
}
static const KSurfaceOps CF_SURF = {
  surf_paint, surf_resize, surf_key, surf_text, surf_preedit, surf_caret, surf_pointer, surf_wheel, surf_focus, surf_drop,
};

// ---------- 外挂内核协议 ----------
static void cf_place(uint32_t id, const KuawWvPlace *at) {
  CfWv *w = cf_find(id);
  if (!w) return;
  KCef_browser_host *h = NULL;
  if (g_windowed) {
    const KuawExtUiBridge *ui = g_host->get_ui_bridge();
    void *root = ui && ui->get_root_view ? ui->get_root_view() : NULL;
    w->v.w = at->geom.box[2];
    w->v.h = at->geom.box[3];
    w->v.scale = at->scale;
    h = cf_host(w);
    if (!w->parent && root) w->parent = nat_parent_new(root, w->v.w, w->v.h);
    if (w->parent && root) nat_place(root, w->parent, h ? h->get_window_handle(h) : NULL, &at->geom, at->scale);
  } else {
    wvk_bind(&w->v, at, &CF_SURF, (void *)(uintptr_t)id); // 绑上之后尺寸由 surf_resize 报
    if (!w->v.surface) surf_resize((void *)(uintptr_t)id, at->geom.box[2], at->geom.box[3], at->scale);
  }
  if (w->visible != at->geom.visible) {
    w->visible = at->geom.visible;
    if (!h) h = cf_host(w);
    if (h && !g_windowed) {
      h->was_hidden(h, !w->visible);
      if (w->visible) h->invalidate(h, KCEF_PET_VIEW);
    }
  }
  KDROP(h);
}

static void cf_create(uint32_t id, const KuawWvPlace *at, const char *ua, const char *init) {
  char why[1600];
  CfWv *w = NULL;
  for (int i = 0; i < WVK_MAX && !w; i++)
    if (!g_wv[i].id) w = &g_wv[i];
  if (!w) return;
  *w = (CfWv){.id = id, .ua = wvk_dup(ua), .init = wvk_dup(init), .url = wvk_dup(""), .title = wvk_dup("")};
  if (!cf_start(why, sizeof why)) {
    g_api->event(id, KUAW_WV_EV_ERROR, "", why, false, false);
    return; // 槽位留着，之后的 load、run_js 会各自报错
  }
  cf_place(id, at);
}

static bool cf_open(CfWv *w, const char *url) {
  if (w->br) return true;
  if (!g_started) return false;
  const KuawExtUiBridge *ui = g_host->get_ui_bridge();
  KCef_window_info wi;
  memset(&wi, 0, sizeof wi);
  wi.size = sizeof wi;
  wi.runtime_style = KCEF_STYLE_ALLOY; // 另一种（Chrome 风格）不支持离屏
  if (g_windowed) {
    float s = 1.f;
#ifdef _WIN32
    s = w->v.scale > 0.f ? w->v.scale : 1.f;
    wi.style = WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_TABSTOP;
#endif
    wi.parent = w->parent;
    wi.bounds = (KCef_rect){0, 0, (int)(w->v.w * s) > 0 ? (int)(w->v.w * s) : 1, (int)(w->v.h * s) > 0 ? (int)(w->v.h * s) : 1};
  } else {
    wi.windowless_rendering_enabled = 1;
    wi.parent = ui && ui->platform != KUAW_EXT_UI_LINUX && ui->platform != KUAW_EXT_UI_HEADLESS && ui->get_root_view ? ui->get_root_view() : NULL;
  }
  KCef_browser_settings bs;
  memset(&bs, 0, sizeof bs);
  bs.size = sizeof bs;
  bs.windowless_frame_rate = 60;
  bs.background_color = 0xffffffffu;
  KCef_client *cl = client_new(w->id);
  if (!cl) return false;
  KCef_dev_tools_message_observer *dt = &client_of(cl)->devtools.h;
  KCef_dictionary_value *extra = C.dict_create();
  if (extra) {
    KCefStr k = kcef_str("init"), v = kcef_str(w->init);
    extra->set_string(extra, &k, &v);
    C.clear16(&k);
    C.clear16(&v);
  }
  bool own_ua = w->ua && w->ua[0];
  if (own_ua) (void)KKEEP(dt); // cl 交给 CEF 之后就不归我们管了，先给回执接收器留一个引用
  uint32_t id = w->id;
  KCefStr u = kcef_str(own_ua ? "" : url);
  KCef_browser *b = C.create_browser(&wi, cl, &u, &bs, extra, NULL); // cl、extra 的引用都交出去了
  C.clear16(&u);
  w = cf_find(id); // 创建过程会跑回调，重新找一次
  if (!w) {
    if (own_ua) KDROP(dt);
    KDROP(b);
    return false;
  }
  if (b && !w->br) w->br = b;
  else KDROP(b);
  KCef_browser_host *h = cf_host(w);
  if (!h) {
    if (own_ua) KDROP(dt);
    return false;
  }
  if (own_ua) { // CEF 的 UA 是整个进程一个，按 WebView 分别设只能走 DevTools 协议。
    // 要等它回执了再打开页面：渲染进程还没收到就开始加载的话，第一个页面看到的还是原来的 UA
    w->hold = wvk_dup(url);
    w->hold_until = g_host->now_ns() + 2000000000ull;
    w->watch = h->add_dev_tools_message_observer(h, dt); // dt 的引用交出去了
    KCefStr m = kcef_str("Emulation.setUserAgentOverride"), k = kcef_str("userAgent"), v = kcef_str(w->ua);
    KCef_dictionary_value *p = C.dict_create();
    if (p) p->set_string(p, &k, &v);
    if (!p || !h->execute_dev_tools_method(h, 0, &m, p)) cf_unhold(w);
    C.clear16(&m);
    C.clear16(&k);
    C.clear16(&v);
  }
  if (!g_windowed) h->was_hidden(h, !w->visible);
  KDROP(h);
  return true;
}

static void doc_free(CfDoc *d) {
  free(d->url);
  free(d->html);
  free(d);
}
static void doc_drop(uint32_t wv, const char *url) { // url 为 NULL：这个 WebView 的全部
  ext_mu_lock(&g_doc_mu);
  for (CfDoc **pp = &g_docs; *pp;) {
    CfDoc *d = *pp;
    if (d->wv == wv && (!url || !strcmp(d->url, url))) {
      *pp = d->next;
      doc_free(d);
    } else pp = &d->next;
  }
  ext_mu_unlock(&g_doc_mu);
}
/** 存下内容，返回要导航去的网址（malloc） */
static char *doc_put(CfWv *w, const char *html, const char *base) {
  bool real = !strncmp(base, "http://", 7) || !strncmp(base, "https://", 8);
  ExtStr url = {0}, body = {0};
  if (real) {
    ext_str_add(&url, base);
    doc_drop(w->id, base);
  } else {
    char u[96];
    snprintf(u, sizeof u, CF_HTML_HOST "%u/%u", w->id, ++w->doc_seq);
    ext_str_add(&url, u);
    if (base[0] && strcmp(base, "about:blank")) { // Chromium 不认识的协议没法当来源，只能让相对路径按它算
      ext_str_add(&body, "<base href=\"");
      for (const char *p = base; *p; p++) {
        if (*p == '"') ext_str_add(&body, "&quot;");
        else if (*p == '&') ext_str_add(&body, "&amp;");
        else ext_str_add_ch(&body, *p);
      }
      ext_str_add(&body, "\">");
    }
  }
  ext_str_add(&body, html);
  CfDoc *d = (CfDoc *)calloc(1, sizeof *d);
  if (!d || !url.b) {
    free(d);
    ext_str_free(&url);
    ext_str_free(&body);
    return NULL;
  }
  *d = (CfDoc){.wv = w->id, .url = wvk_dup(url.b), .html = body.b ? body.b : wvk_dup(""), .len = body.len, .armed = true};
  int n = 0;
  ext_mu_lock(&g_doc_mu);
  d->next = g_docs;
  g_docs = d;
  for (CfDoc **pp = &g_docs; *pp;) { // 新的在前面，超过数的就是最老的
    CfDoc *o = *pp;
    if (o->wv == w->id && ++n > CF_DOCS_PER_VIEW) {
      *pp = o->next;
      doc_free(o);
    } else pp = &o->next;
  }
  ext_mu_unlock(&g_doc_mu);
  return url.b;
}

static void cf_load(uint32_t id, bool is_html, const char *src, const char *base) {
  CfWv *w = cf_find(id);
  if (!w || !g_started) return;
  char *url = is_html ? doc_put(w, src, base) : wvk_dup(src && src[0] ? src : "about:blank");
  if (!url) return;
  if (!is_html) doc_drop(id, url); // 明确要去这个网址，就该真的联网
  w->failed = false;
  if (!w->br) {
    if (!cf_open(w, url)) g_api->event(id, KUAW_WV_EV_ERROR, is_html ? "" : src, "CEF 没能创建网页", false, false);
  } else if (w->hold) wvk_set(&w->hold, wvk_dup(url)); // UA 还没设好，换个目的地接着等
  else cf_go(w, url);
  free(url);
  tm_at_most(0);
}

static void cf_command(uint32_t id, int op) {
  CfWv *w = cf_find(id);
  if (!w || !w->br) return;
  if (op == KUAW_WV_RELOAD) w->br->reload(w->br);
  else if (op == KUAW_WV_BACK) w->br->go_back(w->br);
  else if (op == KUAW_WV_FORWARD) w->br->go_forward(w->br);
}

static void cf_run_js(uint32_t id, const char *js, void *token) {
  CfWv *w = cf_find(id);
  KCef_frame *f = w && cf_open(w, "about:blank") && (w = cf_find(id)) && w->br ? w->br->get_main_frame(w->br) : NULL;
  if (token && f && w->nev == w->cap_ev) {
    uint32_t cap = w->cap_ev ? w->cap_ev * 2 : 8;
    CfEval *t = (CfEval *)realloc(w->ev, cap * sizeof *t);
    if (t) w->ev = t, w->cap_ev = cap;
  }
  if (!f || (token && w->nev == w->cap_ev)) {
    KDROP(f);
    if (token) g_api->js_done(token, false, g_started ? "WebView 实例不存在" : g_why);
    return;
  }
  int seq = 0;
  if (token) {
    seq = ++g_eval_seq > 0 ? g_eval_seq : (g_eval_seq = 1); // 0 表示不要结果
    w->ev[w->nev++] = (CfEval){seq, w->nav, token};
  }
  KCefStr n = kcef_str("kuaw.eval"), code = kcef_str(js);
  KCef_process_message *m = C.message_create(&n);
  KCef_list_value *a = m ? m->get_argument_list(m) : NULL;
  if (a) {
    a->set_size(a, 2);
    a->set_int(a, 0, seq);
    a->set_string(a, 1, &code);
    KDROP(a);
  }
  if (m) f->send_process_message(f, KCEF_PID_RENDERER, m);
  C.clear16(&n);
  C.clear16(&code);
  KDROP(f);
  tm_at_most(0);
}

static void cf_destroy(uint32_t id) {
  CfWv *w = cf_find(id);
  if (!w) return;
  cf_fail_evals(w, UINT32_MAX, "WebView 已销毁");
  void *pool = nat_pool();
  CfWv gone = *w;
  memset(w, 0, sizeof *w); // 先让所有回调都查不到它，再去关
  wvk_unbind(&gone.v);
  KDROP(gone.watch); // 注销回执
  if (gone.br) {
    KCef_browser_host *h = gone.br->get_host(gone.br);
    void *child = h && g_windowed ? h->get_window_handle(h) : NULL;
    if (h) h->close_browser(h, 1);
    nat_child_drop(child); // 子视图真正析构时 CEF 才算关完
    KDROP(h);
    KDROP(gone.br);
  }
  nat_parent_free(gone.parent);
  wvk_image_free(&gone.v.img);
  wvk_image_free(&gone.pop);
  free(gone.ev);
  free(gone.ua);
  free(gone.hold);
  free(gone.init);
  free(gone.url);
  free(gone.title);
  doc_drop(id, NULL);
  nat_unpool(pool);
  if (g_started) tm_at_most(0);
}

static const KuawWvSidecarBackendV1 CF_BACKEND = {
  KUAW_WV_SIDECAR_V1, sizeof(KuawWvSidecarBackendV1), "cef", 10,
  cf_probe, cf_needs_surface, cf_create, cf_place, cf_load, cf_command, cf_run_js, cf_destroy, cf_pump,
};

// ---------- 插件入口 ----------
static void m_info(KuawExtCall *call, KuawExtResult *res) {
  char why[1600] = "";
  const KuawExtUiBridge *ui = g_host->get_ui_bridge();
  bool ok = g_api && cf_probe(ui ? ui->platform : 0, false, why, sizeof why);
  if (!g_api) snprintf(why, sizeof why, "宿主没有带 webview 扩展，或者宿主版本太旧");
  ExtStr j = {0};
  ext_str_add(&j, "{\"available\":");
  ext_str_add(&j, ok ? "true" : "false");
  ext_str_add(&j, ",\"started\":");
  ext_str_add(&j, g_started ? "true" : "false");
  ext_str_add(&j, ",\"mode\":");
  ext_str_add(&j, g_windowed ? "\"windowed\"" : "\"offscreen\"");
  ext_str_add(&j, ",\"sandbox\":");
  ext_str_add(&j, g_started && g_sandbox ? "true" : "false");
  ext_str_add(&j, ",\"apiVersion\":");
  ext_str_add_i64(&j, KCEF_API_VERSION);
  ext_str_add(&j, ",\"dir\":");
  ext_str_add_json_str(&j, ok ? g_dir : "");
  ext_str_add(&j, ",\"helper\":");
  ext_str_add_json_str(&j, ok ? g_helper : "");
  ext_str_add(&j, ",\"reason\":");
  ext_str_add_json_str(&j, ok ? "" : why);
  ext_str_add_ch(&j, '}');
  kuaw_ext_ok_text(res, call->host, j.b, j.len);
  ext_str_free(&j);
}

static bool cf_on_init(const KuawExtHostApi *host, void **state) {
  (void)state;
  g_host = host;
  const char *win = getenv("KUAW_CEF_WINDOWED");
  g_windowed = win && win[0] == '1' && nat_windowed_ok();
  g_api = (const KuawWvSidecarApiV1 *)host->query_service(KUAW_WV_SIDECAR_SERVICE, KUAW_WV_SIDECAR_V1);
  if (!g_api || !g_api->register_backend(&CF_BACKEND)) {
    g_api = NULL;
    host->log("webview-cef：宿主没有带 webview 扩展，CEF 不会生效");
  }
  return true;
}

static void cf_on_cleanup(const KuawExtHostApi *host, void *state) {
  (void)state;
  if (g_api) g_api->unregister_backend(&CF_BACKEND); // 返回时所有 WebView 都已经进了 cf_destroy
  if (g_started) {
    nat_hide_windows();
    uint64_t t0 = host->now_ns(), end = t0 + 5000000000ull;
    while (g_live > 0 && host->now_ns() < end) { // 关浏览器是异步的，得把消息循环转到它们真的关完
      nat_work();
      nat_sleep_ms(5);
    }
    tm_stop();
    if (g_live > 0) { // 硬关会触发 Chromium 的断言。进程马上要退了，让系统回收；插件多加载一次，免得它的回调跳进卸载掉的代码（资料目录和锁也留到进程退出，不能在 Chromium 后台线程还活着时删文件）
      host->log("CEF 5 秒内没关完，跳过正常收尾");
#ifndef _WIN32
      Dl_info di;
      if (dladdr((void *)&g_host, &di) && di.dli_fname) (void)dlopen(di.dli_fname, RTLD_NOW);
#else
      HMODULE m;
      GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)(void *)&g_host, &m);
#endif
    } else {
      uint64_t t1 = host->now_ns();
      C.shutdown();
      prof_close();
      if (getenv("KUAW_CEF_LOG")) fprintf(stderr, "[webview-cef] 关网页 %llu ms，cef_shutdown %llu ms\n", (unsigned long long)(t1 - t0) / 1000000, (unsigned long long)(host->now_ns() - t1) / 1000000);
      int32_t left = __atomic_load_n(&g_objs, __ATOMIC_ACQUIRE);
      if (left) {
        char m[80];
        snprintf(m, sizeof m, "webview-cef：还有 %d 个处理器没释放，引用计数不平", left);
        host->log(m);
      }
    }
    g_started = false;
  }
  g_gave_up = true;
}

static const KuawExtMethod CF_METHODS[] = {{"info", m_info, KUAW_EXT_SYNC}};
static const KuawExtensionV1 CF_EXT = {KUAW_EXT_ABI_V1, "webview_cef", "1.0.0", cf_on_init, cf_on_cleanup, CF_METHODS, 1};
KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_entry(void) { return &CF_EXT; }
