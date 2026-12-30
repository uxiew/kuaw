// 模拟的 libservo：函数名和签名照 servo/servo 的 ffi/capi 抄。只给 tests/m32.mjs 用，不含 Servo 代码。
// 编两份：默认带上 0.9.0 之后才有的接口；-DMOCK_SERVO_090 只有 0.9.0 真正导出的那些。
// 发现下面这些就打一行 [mock-servo]，用例会当失败：不在创建它的线程上调、在回调里又调回来、传空指针、收尾时还有东西没释放。
#include "mock_dom.h"
#include <pthread.h>
#include <unistd.h>
#define API __attribute__((visibility("default")))
#define BAD(...) (fprintf(stderr, "[mock-servo] " __VA_ARGS__), fputc('\n', stderr))

typedef struct { void *ud; void (*status)(void *, int32_t, void *); void (*frame)(void *, void *); void (*input)(void *, uint64_t, uint32_t, void *); } Delegate;
typedef struct { void *ud; void (*want)(void *); int live; bool pending; } Refresh;
typedef struct { uint32_t w, h; Refresh *r; } Context;
typedef struct { bool multi; } Options;
typedef struct { char ua[128]; } Prefs;
typedef struct { void (*fn)(void); } Waker;
typedef void (*Proto)(const void *, void *, void *);
typedef struct { Options *o; Prefs *p; Waker w; char scheme[32]; Proto cb; void *cb_ud; } Builder;
typedef struct Servo Servo;
typedef void (*ShotCb)(const uint8_t *, uint32_t, uint32_t, int32_t, void *);
typedef struct View {
  struct View *next;
  Servo *s;
  Delegate d;
  Refresh *r;
  Page page;
  uint32_t w, h;
  float scale;
  char *url, *html;
  int step; // 0 空闲；1 刚开始；2 头解析完；3 加载完
  bool open, painted;
  ShotCb shot;
  void *shot_ud;
  struct { char *js; void *cb, *ud; } *ev;
  int nev, cev;
} View;
struct Servo { Builder *b; View *views; pthread_t ui, bg; bool in, quit; int32_t kick, ping; pthread_mutex_t mu; pthread_cond_t cv; };
typedef struct { View *v; char *url; } VB;
static int g_live; // builder、options、prefs、context、view、servo……都算
#define NEWT(T) (g_live++, (T *)calloc(1, sizeof(T)))
#define DEL(p) (g_live--, free(p))
static Servo *g_s;
static void at(const char *fn) {
  if (g_s && !pthread_equal(pthread_self(), g_s->ui)) BAD("%s 不在创建 Servo 的线程上调", fn);
  if (g_s && g_s->in) BAD("在回调里又调了 %s", fn);
}
static void kick(Servo *s) { __atomic_store_n(&s->kick, 1, __ATOMIC_RELEASE); pthread_cond_signal(&s->cv); }
static void *bg_main(void *ud) { // 内部线程：叫醒嵌入方、处理自定义协议
  Servo *s = ud;
  pthread_mutex_lock(&s->mu);
  while (!s->quit) {
    if (__atomic_exchange_n(&s->ping, 0, __ATOMIC_ACQ_REL) && s->b->cb) s->b->cb("req", (void *)"resp", s->b->cb_ud);
    if (__atomic_exchange_n(&s->kick, 0, __ATOMIC_ACQ_REL)) s->b->w.fn();
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    if ((ts.tv_nsec += 2000000) >= 1000000000) ts.tv_sec++, ts.tv_nsec -= 1000000000;
    pthread_cond_timedwait(&s->cv, &s->mu, &ts);
  }
  pthread_mutex_unlock(&s->mu);
  return NULL;
}

API Options *servo_options_create(void) { return NEWT(Options); }
API void servo_options_set_multiprocess(Options *o, bool v) { o->multi = v; }
API Prefs *servo_preferences_create(void) { return NEWT(Prefs); }
API void servo_preferences_set_string(Prefs *p, const char *k, const char *v) { if (strcmp(k, "user_agent")) BAD("没有这个选项：%s", k); snprintf(p->ua, sizeof p->ua, "%s", v); }
API Builder *servo_builder_create(void) { return NEWT(Builder); }
API void servo_builder_set_options(Builder *b, Options *o) { b->o = o; }
API void servo_builder_set_preferences(Builder *b, Prefs *p) { b->p = p; }
API void servo_builder_set_event_loop_waker(Builder *b, Waker w) { b->w = w; }
#ifndef MOCK_SERVO_090
API int32_t servo_builder_add_protocol_handler(Builder *b, const char *scheme, Proto cb, void *ud, bool fetchable) { if (!fetchable) BAD("协议要能 fetch"); snprintf(b->scheme, sizeof b->scheme, "%s:", scheme); b->cb = cb; b->cb_ud = ud; return 0; }
#endif
API Servo *servo_builder_build(Builder *b) {
  if (!b->w.fn || !b->o || b->o->multi) BAD("启动参数不对");
  Servo *s = NEWT(Servo);
  s->b = b;
  s->ui = pthread_self();
  pthread_mutex_init(&s->mu, NULL);
  pthread_cond_init(&s->cv, NULL);
  pthread_create(&s->bg, NULL, bg_main, s);
  return g_s = s;
}
API void servo_free(Servo *s) {
  at("servo_free");
  if (s->views) BAD("还有网页没释放就关 Servo");
  pthread_mutex_lock(&s->mu);
  s->quit = true;
  pthread_cond_signal(&s->cv);
  pthread_mutex_unlock(&s->mu);
  pthread_join(s->bg, NULL);
  DEL(s->b->o);
  if (s->b->p) DEL(s->b->p);
  DEL(s->b);
  DEL(s);
  g_s = NULL;
  if (g_live) BAD("收尾时还有 %d 个东西没释放", g_live);
  else fprintf(stderr, "[mock-servo-ok] 收尾干净\n");
}
API Refresh *servo_refresh_driver_create(void *ud, void (*want)(void *)) { Refresh *r = NEWT(Refresh); r->ud = ud; r->want = want; r->live = 1; return r; }
static void refresh_drop(Refresh *r) { if (--r->live == 0) DEL(r); }
API void servo_refresh_driver_free(Refresh *r) { refresh_drop(r); }
API void servo_refresh_driver_start_frame(Refresh *r) { at("start_frame"); r->pending = true; if (g_s) kick(g_s); }
API Context *servo_rendering_context_create_software_with_refresh_driver(uint32_t w, uint32_t h, Refresh *r) { if (!w || !h) return NULL; Context *c = NEWT(Context); *c = (Context){w, h, r}; r->live++; return c; }

static bool v_fetch(void *ud, const char *url) { View *v = ud; bool ok = v->s->b->cb && !strncmp(url, v->s->b->scheme, strlen(v->s->b->scheme)); if (ok) { __atomic_store_n(&v->s->ping, 1, __ATOMIC_RELEASE); pthread_cond_signal(&v->s->cv); } return ok; }
static bool set_url(View *v, const char *url) {
  char *h = strchr(url, ':') ? url_to_html(url) : NULL;
  if (!h) return false;
  free(v->url);
  free(v->html);
  v->url = strdup(url);
  v->html = h;
  v->step = 1;
  v->open = false;
  return true;
}
static void v_go(void *ud, const char *url) { View *v = ud; if (set_url(v, url)) kick(v->s); }
API VB *servo_webview_builder_create(Servo *s, Context *c) {
  VB *b = NEWT(VB);
  View *v = b->v = NEWT(View);
  *v = (View){.s = s, .r = c->r, .w = c->w, .h = c->h, .scale = 1.f};
  v->page = (Page){.ud = v, .go = v_go, .fetch = v_fetch};
  DEL(c);
  return b;
}
API int32_t servo_webview_builder_set_url(VB *b, const char *url) { return set_url(b->v, url) ? 0 : -1; }
API void servo_webview_builder_set_delegate(VB *b, Delegate d) { b->v->d = d; }
API View *servo_webview_builder_build(VB *b) { View *v = b->v; at("build"); DEL(b); v->next = v->s->views; v->s->views = v; kick(v->s); return v; }
API void servo_webview_free(View *v) {
  at("webview_free");
  for (View **p = &v->s->views; *p; p = &(*p)->next) if (*p == v) { *p = v->next; break; }
  for (int i = 0; i < v->nev; i++) free(v->ev[i].js); // 没跑完的回调直接丢掉，不会再调，和真的一样
  free(v->ev);
  page_close(&v->page);
  refresh_drop(v->r);
  free(v->url);
  free(v->html);
  DEL(v);
}
API int32_t servo_webview_load(View *v, const char *url) { at("webview_load"); if (!set_url(v, url)) return -1; kick(v->s); return 0; }
API void servo_webview_resize(View *v, uint32_t w, uint32_t h) { at("webview_resize"); if (!w || !h) BAD("尺寸为 0"); v->w = w; v->h = h; v->painted = false; v->r->pending = true; kick(v->s); }
API void servo_webview_set_hidpi_scale_factor(View *v, float s) { v->scale = s; }
API float servo_webview_get_hidpi_scale_factor(View *v) { return v->scale; }
API void servo_webview_paint(View *v) { at("webview_paint"); v->painted = true; }
API void servo_webview_take_screenshot(View *v, ShotCb cb, void *ud) { at("take_screenshot"); if (!v->painted) BAD("没画就截图"); v->shot = cb; v->shot_ud = ud; kick(v->s); }
#ifndef MOCK_SERVO_090
typedef void (*EvalCb)(const void *, int32_t, void *);
typedef struct { int kind; const char *s; } Value;
API int32_t servo_js_value_kind(const Value *v) { return v->kind; }
API const char *servo_js_value_string(const Value *v, size_t *n) { if (v->kind != 4) BAD("不是字符串"); *n = strlen(v->s); return v->s; }
API void servo_webview_evaluate_javascript(View *v, const char *js, EvalCb cb, void *ud) { at("evaluate_javascript"); if (v->nev == v->cev) v->ev = realloc(v->ev, (size_t)(v->cev = v->cev * 2 + 16) * sizeof *v->ev); v->ev[v->nev].js = strdup(js); v->ev[v->nev].cb = (void *)cb; v->ev[v->nev++].ud = ud; kick(v->s); }
static uint64_t note(View *v, const char *t) { char *q = js_quote(t), s[700]; snprintf(s, sizeof s, "__input.push(%s)", q); free(q); if (v->open) page_run(&v->page, s); return 1; }
API uint64_t servo_webview_notify_mouse_move(View *v, float x, float y) { at("mouse_move"); (void)v; (void)x; (void)y; return 1; }
API uint64_t servo_webview_notify_mouse_button(View *v, int a, int16_t b, float x, float y) { at("mouse_button"); char t[80]; snprintf(t, sizeof t, "click:%d:%d:%d:%d", b, a, (int)x, (int)y); return note(v, t); }
API uint64_t servo_webview_notify_wheel(View *v, double dx, double dy, double dz, int m, float x, float y) { at("wheel"); (void)dz; (void)x; (void)y; char t[80]; snprintf(t, sizeof t, "wheel:%d:%d:%d", (int)dx, (int)dy, m); return note(v, t); }
API uint64_t servo_webview_notify_keyboard(View *v, int st, const char *k, const char *c, uint32_t m) { at("keyboard"); char t[80]; snprintf(t, sizeof t, "key:%d:%s:%s:%u", st, k, c ? c : "-", m); return note(v, t); }
#endif
static void tell(View *v, int st) { v->s->in = true; if (v->d.status) v->d.status(v, st, v->d.ud); v->s->in = false; }
API void servo_spin_event_loop(Servo *s) {
  at("spin_event_loop");
  for (View *v = s->views, *nx; v; v = nx) {
    nx = v->next;
    if (v->step == 1) {
      tell(v, 0);
      page_close(&v->page);
      page_open(&v->page, v->url, s->b->p ? s->b->p->ua : "");
      v->open = true;
      page_html(&v->page, v->html);
      if (v->step != 1) { kick(s); continue; } // 脚本里又跳走了
      tell(v, 1);
      v->step = 2;
      kick(s);
      continue;
    }
    if (v->step == 2) {
      tell(v, 2);
      v->step = 0;
      s->in = true;
      v->r->want(v->r->ud); // 想要一帧：等嵌入方来 start_frame
      s->in = false;
    }
    if (v->r->pending) {
      v->r->pending = false;
      s->in = true;
      v->d.frame(v, v->d.ud);
      s->in = false;
    }
    if (v->shot) {
      ShotCb cb = v->shot;
      v->shot = NULL;
      uint8_t c[4], *px = malloc((size_t)v->w * v->h * 4);
      html_color(v->html, c);
      for (size_t i = 0; i < (size_t)v->w * v->h; i++) memcpy(px + i * 4, c, 4); // 没有预乘的 RGBA
      s->in = true;
      cb(px, v->w, v->h, 0, v->shot_ud);
      s->in = false;
      free(px);
    }
#ifndef MOCK_SERVO_090
    int n = v->nev;
    for (int i = 0; i < n && v->open; i++) {
      char *js = v->ev[0].js;
      EvalCb cb = (EvalCb)v->ev[0].cb;
      void *ud = v->ev[0].ud;
      memmove(v->ev, v->ev + 1, (size_t)(--v->nev) * sizeof *v->ev);
      bool ok;
      char *r = page_eval(&v->page, js, &ok);
      free(js);
      Value val = {r ? 4 : 1, r};
      s->in = true;
      cb(ok ? &val : NULL, ok ? 0 : 2, ud);
      s->in = false;
      free(r);
    }
#endif
  }
}
