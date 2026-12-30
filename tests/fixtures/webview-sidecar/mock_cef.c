// 模拟的 libcef：导出和真 libcef 同名同签名的 C 接口，结构布局用同一份 cef_abi.h。只给 tests/m32.mjs 用，不需要下载 CEF。
// 尽量按真的来：主进程和渲染进程分开（真的去拉起 kuaw-cef-helper）、资源请求在另一个线程、消息都是异步的、引用计数照 CEF 的规矩走。
// 发现下面这些就往 stderr 打一行 [mock-cef]，用例会当失败：结构 size 不对、不在主线程上调、收尾时还有对象没释放。
//   MOCK_CEF_OLD=1 装成不支持我们 API 版本的 libcef；MOCK_CEF_INIT_FAIL=1 初始化失败；MOCK_CEF_LOG=<文件> 记下启动参数
#include "../../../native/ext/webview_cef/cef_common.h"
#include "mock_dom.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <sys/socket.h>
#include <sys/wait.h>

#define API __attribute__((visibility("default")))
#define BAD(...) (fprintf(stderr, "[mock-cef] " __VA_ARGS__), fputc('\n', stderr))
#define SIZED(p, T) do { if ((p) && (p)->base.size != sizeof(T)) BAD(#T " 的 size 是 %zu，应为 %zu", (p)->base.size, sizeof(T)); } while (0)
extern char **environ;

static int32_t g_objs, g_strs;
static pthread_t g_ui;
static bool g_up;
static void on_ui(const char *what) { if (g_up && !pthread_equal(pthread_self(), g_ui)) BAD("%s 不在界面主线程上调", what); }

// ---------- 字符串 ----------
static void free16(KCefChar *p) { free(p); }
static void free8(char *p) { free(p); }
API int cef_string_utf8_to_utf16(const char *s, size_t n, KCefStr *o) {
  KCefChar *w = malloc((n + 1) * 2), *q = w;
  for (size_t i = 0; i < n;) {
    uint8_t c = (uint8_t)s[i];
    int k = c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
    uint32_t u = k == 1 ? c : c & (0xffu >> (k + 1));
    for (int j = 1; j < k && i + (size_t)j < n; j++) u = u << 6 | ((uint8_t)s[i + (size_t)j] & 63);
    i += (size_t)k;
    if (u >= 0x10000) *q++ = (KCefChar)(0xd800 + ((u - 0x10000) >> 10)), *q++ = (KCefChar)(0xdc00 + (u & 0x3ff));
    else *q++ = (KCefChar)u;
  }
  *q = 0;
  if (o->dtor) o->dtor(o->str);
  *o = (KCefStr){w, (size_t)(q - w), free16};
  return 1;
}
API int cef_string_utf16_to_utf8(const KCefChar *s, size_t n, KCefStr8 *o) {
  char *b = malloc(n * 3 + 1), *q = b;
  for (size_t i = 0; i < n; i++) {
    uint32_t u = s[i];
    if (u >= 0xd800 && u < 0xdc00 && i + 1 < n) u = 0x10000 + ((u - 0xd800) << 10) + (s[++i] - 0xdc00u);
    if (u < 0x80) *q++ = (char)u;
    else if (u < 0x800) *q++ = (char)(0xc0 | u >> 6), *q++ = (char)(0x80 | (u & 63));
    else if (u < 0x10000) *q++ = (char)(0xe0 | u >> 12), *q++ = (char)(0x80 | (u >> 6 & 63)), *q++ = (char)(0x80 | (u & 63));
    else *q++ = (char)(0xf0 | u >> 18), *q++ = (char)(0x80 | (u >> 12 & 63)), *q++ = (char)(0x80 | (u >> 6 & 63)), *q++ = (char)(0x80 | (u & 63));
  }
  *q = 0;
  *o = (KCefStr8){b, (size_t)(q - b), free8};
  return 1;
}
API void cef_string_utf16_clear(KCefStr *s) { if (s->dtor) s->dtor(s->str); *s = (KCefStr){0}; }
API void cef_string_utf8_clear(KCefStr8 *s) { if (s->dtor) s->dtor(s->str); *s = (KCefStr8){0}; }
API void cef_string_userfree_utf16_free(KCefStr *s) {
  if (!s) return;
  __atomic_sub_fetch(&g_strs, 1, __ATOMIC_RELAXED);
  cef_string_utf16_clear(s);
  free(s);
}
static KCefStr *userfree(const char *u8) { // 空串返回 NULL，和真的一样
  if (!u8 || !u8[0]) return NULL;
  KCefStr *s = calloc(1, sizeof *s);
  __atomic_add_fetch(&g_strs, 1, __ATOMIC_RELAXED);
  cef_string_utf8_to_utf16(u8, strlen(u8), s);
  return s;
}
static char *u8(const KCefStr *s) {
  KCefStr8 o = {0};
  if (s && s->str) cef_string_utf16_to_utf8(s->str, s->length, &o);
  return o.str ? o.str : strdup("");
}
static KCefStr u16(const char *s) { KCefStr o = {0}; if (s && s[0]) cef_string_utf8_to_utf16(s, strlen(s), &o); return o; }

// ---------- 对象 ----------
#define NEW(T, freefn) ({ T *o_ = calloc(1, sizeof(T)); o_->ref = (KRef){1, freefn}; __atomic_add_fetch(&g_objs, 1, __ATOMIC_RELAXED); o_; })
#define OWNER(T, self) ((T *)(void *)kref_of(&(self)->base))
static void gone(void *o) { __atomic_sub_fetch(&g_objs, 1, __ATOMIC_RELAXED); free(o); }

typedef struct { KRef ref; KHANDLER(KCef_process_message) m; KHANDLER(KCef_list_value) l; char *name; int n; char *v[8]; } Msg; // v：'i' + 数字，或 's' + 文字
static void msg_free(KRef *r) { Msg *m = (Msg *)r; free(m->name); for (int i = 0; i < 8; i++) free(m->v[i]); gone(m); }
static KCefStr *msg_name(KCef_process_message *s) { return userfree(OWNER(Msg, s)->name); }
static KCef_list_value *msg_args(KCef_process_message *s) { return KKEEP(&OWNER(Msg, s)->l.h); }
static int lst_size(KCef_list_value *s, size_t n) { OWNER(Msg, s)->n = (int)n; return 1; }
static int lst_put(KCef_list_value *s, size_t i, char *v) { Msg *m = OWNER(Msg, s); if (i >= 8) return 0; free(m->v[i]); m->v[i] = v; if ((int)i >= m->n) m->n = (int)i + 1; return 1; }
static int lst_set_int(KCef_list_value *s, size_t i, int x) { char b[24]; snprintf(b, sizeof b, "i%d", x); return lst_put(s, i, strdup(b)); }
static int lst_set_str(KCef_list_value *s, size_t i, const KCefStr *x) { char *t = u8(x), *v = malloc(strlen(t) + 2); v[0] = 's'; strcpy(v + 1, t); free(t); return lst_put(s, i, v); }
static int lst_get_int(KCef_list_value *s, size_t i) { Msg *m = OWNER(Msg, s); return i < 8 && m->v[i] && m->v[i][0] == 'i' ? atoi(m->v[i] + 1) : 0; }
static KCefStr *lst_get_str(KCef_list_value *s, size_t i) { Msg *m = OWNER(Msg, s); return i < 8 && m->v[i] && m->v[i][0] == 's' ? userfree(m->v[i] + 1) : NULL; }
static Msg *msg_new(const char *name) {
  Msg *m = NEW(Msg, msg_free);
  KINIT(m->m, &m->ref);
  KINIT(m->l, &m->ref);
  m->name = strdup(name);
  m->m.h.get_name = msg_name;
  m->m.h.get_argument_list = msg_args;
  m->l.h.set_size = lst_size;
  m->l.h.set_int = lst_set_int;
  m->l.h.set_string = lst_set_str;
  m->l.h.get_int = lst_get_int;
  m->l.h.get_string = lst_get_str;
  return m;
}
API KCef_process_message *cef_process_message_create(const KCefStr *name) { char *n = u8(name); Msg *m = msg_new(n); free(n); return &m->m.h; }

typedef struct { KRef ref; KHANDLER(KCef_dictionary_value) h; char *k[4], *v[4]; } Dict;
static void dict_free(KRef *r) { Dict *d = (Dict *)r; for (int i = 0; i < 4; i++) free(d->k[i]), free(d->v[i]); gone(d); }
static int dict_set(KCef_dictionary_value *s, const KCefStr *k, const KCefStr *v) { Dict *d = OWNER(Dict, s); for (int i = 0; i < 4; i++) if (!d->k[i]) { d->k[i] = u8(k); d->v[i] = u8(v); return 1; } return 0; }
static const char *dict_peek(Dict *d, const char *k) { for (int i = 0; i < 4; i++) if (d->k[i] && !strcmp(d->k[i], k)) return d->v[i]; return ""; }
static KCefStr *dict_get(KCef_dictionary_value *s, const KCefStr *k) { char *n = u8(k); KCefStr *r = userfree(dict_peek(OWNER(Dict, s), n)); free(n); return r; }
API KCef_dictionary_value *cef_dictionary_value_create(void) { Dict *d = NEW(Dict, dict_free); KINIT(d->h, &d->ref); d->h.h.set_string = dict_set; d->h.h.get_string = dict_get; return &d->h.h; }

typedef struct { KRef ref; KHANDLER(KCef_command_line) h; int n; char *a[32]; } Cmd;
static void cmd_free(KRef *r) { Cmd *c = (Cmd *)r; for (int i = 0; i < c->n; i++) free(c->a[i]); gone(c); }
static void cmd_kv(KCef_command_line *s, const KCefStr *k, const KCefStr *v) { Cmd *c = OWNER(Cmd, s); char *n = u8(k), *x = v ? u8(v) : NULL, *o = malloc(strlen(n) + (x ? strlen(x) : 0) + 4); sprintf(o, "--%s%s%s", n, x ? "=" : "", x ? x : ""); if (c->n < 30) c->a[c->n++] = o; free(n); free(x); }
static void cmd_k(KCef_command_line *s, const KCefStr *k) { cmd_kv(s, k, NULL); }
static Cmd *cmd_new(void) { Cmd *c = NEW(Cmd, cmd_free); KINIT(c->h, &c->ref); c->h.h.append_switch = cmd_k; c->h.h.append_switch_with_value = cmd_kv; return c; }

typedef struct { KRef ref; KHANDLER(KCef_request) h; char *url; int how; } Req;
static void req_free(KRef *r) { free(((Req *)r)->url); gone(r); }
static KCefStr *req_url(KCef_request *s) { return userfree(OWNER(Req, s)->url); }
static int req_how(KCef_request *s) { return OWNER(Req, s)->how; }
static Req *req_new(const char *url, int how) { Req *r = NEW(Req, req_free); KINIT(r->h, &r->ref); r->url = strdup(url); r->how = how; r->h.h.get_url = req_url; r->h.h.get_transition_type = req_how; return r; }

typedef struct { KRef ref; KHANDLER(KCef_response) h; int status; char *mime, *cs; } Res;
static void rsp_free(KRef *r) { free(((Res *)r)->mime); free(((Res *)r)->cs); gone(r); }
static void rsp_status(KCef_response *s, int v) { OWNER(Res, s)->status = v; }
static void rsp_mime(KCef_response *s, const KCefStr *v) { OWNER(Res, s)->mime = u8(v); }
static void rsp_cs(KCef_response *s, const KCefStr *v) { OWNER(Res, s)->cs = u8(v); }

typedef struct { KRef ref; KHANDLER(KCef_navigation_entry) h; char *title; } Entry;
static void ent_free(KRef *r) { free(((Entry *)r)->title); gone(r); }
static KCefStr *ent_title(KCef_navigation_entry *s) { return userfree(OWNER(Entry, s)->title); }

// ---------- 浏览器：主进程和渲染进程共用一个结构 ----------
typedef struct Browser {
  KRef ref;
  KHANDLER(KCef_browser) b;
  KHANDLER(KCef_browser_host) h;
  KHANDLER(KCef_frame) f;
  int id, fd;
  bool renderer, closing, hidden;
  // 主进程
  KCef_client *client;
  KCef_dev_tools_message_observer *obs;
  pid_t pid;
  pthread_t reader;
  char *ua, *title, *html;
  char *hist[64];
  int nhist, at;
  uint32_t nav;
  // 渲染进程
  Page page;
  KCef_render_process_handler *rh;
} Browser;
static void browser_free(KRef *r) {
  Browser *b = (Browser *)r;
  if (b->client) KDROP(b->client); // 和真的一样：路上的导航还可能用到它，活到浏览器对象销毁
  for (int i = 0; i < b->nhist; i++) free(b->hist[i]);
  free(b->ua);
  free(b->title);
  free(b->html);
  gone(b);
}
#define BR(self) OWNER(Browser, self)
static KCef_browser *keep(Browser *b) { return KKEEP(&b->b.h); }
static KCef_frame *keepf(Browser *b) { return KKEEP(&b->f.h); }
static const char *cur(Browser *b) { return b->nhist ? b->hist[b->at] : ""; }

// ---------- 主线程任务队列 ----------
typedef struct Task { struct Task *next; void (*fn)(void *); void *ud; } Task;
static Task *g_th, **g_tt = &g_th;
static pthread_mutex_t g_tm_mu = PTHREAD_MUTEX_INITIALIZER;
static KCef_app *g_capp;
static KCef_browser_process_handler *g_proc;
static char *g_sub;
static void post(void (*fn)(void *), void *ud) {
  Task *t = malloc(sizeof *t);
  *t = (Task){NULL, fn, ud};
  pthread_mutex_lock(&g_tm_mu);
  *g_tt = t;
  g_tt = &t->next;
  pthread_mutex_unlock(&g_tm_mu);
  if (g_proc && g_proc->on_schedule_message_pump_work) g_proc->on_schedule_message_pump_work(g_proc, 0);
}
API void cef_do_message_loop_work(void) {
  on_ui("cef_do_message_loop_work");
  static bool in;
  if (in) BAD("cef_do_message_loop_work 重入");
  in = true;
  for (;;) {
    pthread_mutex_lock(&g_tm_mu);
    Task *t = g_th;
    if (t && !(g_th = t->next)) g_tt = &g_th;
    pthread_mutex_unlock(&g_tm_mu);
    if (!t) break;
    t->fn(t->ud);
    free(t);
  }
  in = false;
}

// ---------- 进程间：4 字节长度 + 1 字节种类 + 内容 ----------
static void put(int fd, char kind, const char *data, uint32_t n) {
  char *b = malloc(n + 5);
  memcpy(b, &n, 4);
  b[4] = kind;
  if (n) memcpy(b + 5, data, n);
  for (size_t at = 0; at < n + 5u;) {
    ssize_t w = write(fd, b + at, n + 5u - at);
    if (w <= 0) break;
    at += (size_t)w;
  }
  free(b);
}
static bool get(int fd, char *kind, char **data, uint32_t *n) {
  char h[5];
  for (size_t at = 0; at < 5;) { ssize_t r = read(fd, h + at, 5 - at); if (r <= 0) return false; at += (size_t)r; }
  memcpy(n, h, 4);
  *kind = h[4];
  *data = malloc(*n + 1u);
  for (size_t at = 0; at < *n;) { ssize_t r = read(fd, *data + at, *n - at); if (r <= 0) { free(*data); return false; } at += (size_t)r; }
  (*data)[*n] = 0;
  return true;
}
static void send_msg(int fd, KCef_process_message *pm) {
  Msg *m = OWNER(Msg, pm);
  ExtStr s = {0};
  ext_str_add_n(&s, m->name, strlen(m->name) + 1);
  for (int i = 0; i < m->n; i++) ext_str_add_n(&s, m->v[i] ? m->v[i] : "s", strlen(m->v[i] ? m->v[i] : "s") + 1);
  put(fd, 'M', s.b, (uint32_t)s.len);
  ext_str_free(&s);
  KDROP(pm);
}
static Msg *read_msg(const char *d, uint32_t n) {
  Msg *m = msg_new(d);
  for (const char *p = d + strlen(d) + 1; p < d + n && m->n < 8; p += strlen(p) + 1) m->v[m->n++] = strdup(p);
  return m;
}
static void frame_send(KCef_frame *f, int target, KCef_process_message *m) {
  Browser *b = BR(f);
  if (target != (b->renderer ? KCEF_PID_BROWSER : KCEF_PID_RENDERER)) BAD("消息发错了进程");
  if (b->closing) KDROP(m);
  else send_msg(b->fd, m);
}
static int is_main(KCef_frame *f) { (void)f; return 1; }
static int get_id(KCef_browser *b) { return BR(b)->id; }

// ---------- 主进程：导航 ----------
typedef struct { Browser *b; char *url, *html; int how, to; uint32_t nav; } Nav;
static KCef_load_handler *load_of(Browser *b) { return b->client->get_load_handler(b->client); }
static void state(Browser *b, int loading) {
  KCef_load_handler *l = load_of(b);
  l->on_loading_state_change(l, keep(b), loading, b->at > 0, b->at + 1 < b->nhist);
  KDROP(l);
}
static void paint(void *ud) {
  Browser *b = ud;
  KCef_render_handler *r = !b->closing && !b->hidden && b->client->get_render_handler ? b->client->get_render_handler(b->client) : NULL;
  if (r) {
    SIZED(r, KCef_render_handler);
    KCef_rect v = {0};
    KCef_screen_info si = {.size = sizeof si};
    r->get_view_rect(r, keep(b), &v);
    r->get_screen_info(r, keep(b), &si);
    int w = (int)((float)v.width * si.device_scale_factor), h = (int)((float)v.height * si.device_scale_factor);
    if (v.width < 1 || v.height < 1 || w > 8192 || h > 8192) BAD("视口 %dx%d @%.2f 不对", v.width, v.height, (double)si.device_scale_factor);
    uint8_t c[4];
    html_color(b->html ? b->html : "", c);
    uint8_t *px = malloc((size_t)w * (size_t)h * 4);
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) px[i * 4] = (uint8_t)(c[2] * c[3] / 255), px[i * 4 + 1] = (uint8_t)(c[1] * c[3] / 255), px[i * 4 + 2] = (uint8_t)(c[0] * c[3] / 255), px[i * 4 + 3] = c[3];
    KCef_rect d[2] = {{0, 0, w, h}, {w - 5, h - 5, 50, 50}}; // 第二块故意越界，插件要自己裁
    r->on_paint(r, keep(b), KCEF_PET_VIEW, 2, d, px, w, h);
    if (b->html && strstr(b->html, "<huge>")) r->on_paint(r, keep(b), KCEF_PET_VIEW, 1, d, px, 100000, 100000); // 尺寸离谱的一帧，必须整个丢掉
    free(px); // 回调返回之后缓冲区就没了，插件要是没拷贝就会读到野内存
    KDROP(r);
  }
  KDROP(&b->b.h);
}
static void repaint(Browser *b) { (void)keep(b); post(paint, b); }

static void commit(void *ud) {
  Nav *n = ud;
  Browser *b = n->b;
  KCef_load_handler *l = load_of(b);
  SIZED(l, KCef_load_handler);
  KCefStr u = u16(n->url);
  if (!b->closing && n->nav != b->nav) {
    KCefStr t = u16("ERR_ABORTED");
    l->on_load_error(l, keep(b), keepf(b), KCEF_ERR_ABORTED, &t, &u);
    cef_string_utf16_clear(&t);
  } else if (!b->closing && !n->html) {
    KCefStr t = u16("ERR_CONNECTION_REFUSED");
    l->on_load_error(l, keep(b), keepf(b), -102, &t, &u);
    cef_string_utf16_clear(&t);
    state(b, 0);
  } else if (!b->closing) {
    if (n->to >= 0) b->at = n->to;
    else {
      while (b->nhist > b->at + 1) free(b->hist[--b->nhist]);
      b->hist[b->nhist] = strdup(n->url);
      b->at = b->nhist++;
    }
    KCef_display_handler *d = b->client->get_display_handler(b->client);
    SIZED(d, KCef_display_handler);
    d->on_address_change(d, keep(b), keepf(b), &u);
    KDROP(d);
    l->on_load_start(l, keep(b), keepf(b), n->how);
    free(b->html);
    b->html = strdup(n->html);
    ExtStr s = {0};
    ext_str_add_n(&s, n->url, strlen(n->url) + 1);
    const char *ua = b->ua ? b->ua : "";
    ext_str_add_n(&s, ua, strlen(ua) + 1);
    ext_str_add_n(&s, n->html, strlen(n->html) + 1);
    put(b->fd, 'N', s.b, (uint32_t)s.len);
    ext_str_free(&s);
  }
  cef_string_utf16_clear(&u);
  KDROP(l);
  free(n->url);
  free(n->html);
  KDROP(&b->b.h);
  free(n);
}
static void *io_main(void *ud) { // 真 CEF 在 IO 线程上问资源
  Nav *n = ud;
  Browser *b = n->b;
  KCef_request_handler *rh = b->client->get_request_handler(b->client);
  SIZED(rh, KCef_request_handler);
  Req *q = req_new(n->url, n->how);
  int nodef = 0;
  KCef_resource_request_handler *rr = rh->get_resource_request_handler(rh, keep(b), keepf(b), KKEEP(&q->h.h), 1, 0, NULL, &nodef);
  KCef_resource_handler *h = rr ? rr->get_resource_handler(rr, keep(b), keepf(b), KKEEP(&q->h.h)) : NULL;
  SIZED(rr, KCef_resource_request_handler);
  SIZED(h, KCef_resource_handler);
  if (h) {
    int now = 0;
    if (!h->open(h, KKEEP(&q->h.h), &now, NULL) || !now) BAD("资源处理器没有立刻应答");
    Res *r = NEW(Res, rsp_free);
    KINIT(r->h, &r->ref);
    r->h.h.set_status = rsp_status;
    r->h.h.set_mime_type = rsp_mime;
    r->h.h.set_charset = rsp_cs;
    int64_t len = -1;
    KCefStr redir = {0};
    h->get_response_headers(h, KKEEP(&r->h.h), &len, &redir);
    if (r->status != 200 || !r->mime || strcmp(r->mime, "text/html") || !r->cs || strcmp(r->cs, "utf-8")) BAD("响应头不对");
    KDROP(&r->h.h);
    ExtStr s = {0};
    char buf[61]; // 故意切得很碎，读的一方要记得住读到哪了
    for (int got = 0; h->read(h, buf, (int)sizeof buf, &got, NULL) && got > 0;) ext_str_add_n(&s, buf, (size_t)got);
    if ((int64_t)s.len != len) BAD("说好 %lld 字节，读到 %zu", (long long)len, s.len);
    n->html = s.b ? s.b : strdup("");
  } else if (!strncmp(n->url, "http://kuaw-html.localhost/", 27)) BAD("setHtml 的内容没有拦到，真 CEF 这里会真的去连");
  else n->html = url_to_html(n->url);
  KDROP(h);
  KDROP(rr);
  KDROP(rh);
  KDROP(&q->h.h);
  post(commit, n);
  return NULL;
}
static void go(Browser *b, const char *url, int how, int to) {
  Nav *n = calloc(1, sizeof *n);
  *n = (Nav){b, strdup(url), NULL, how, to, ++b->nav};
  (void)keep(b);
  state(b, 1);
  pthread_t t;
  pthread_create(&t, NULL, io_main, n);
  pthread_detach(t);
}
static void f_load(KCef_frame *f, const KCefStr *u) { on_ui("load_url"); char *s = u8(u); go(BR(f), s, 1, -1); free(s); }
static KCefStr *f_url(KCef_frame *f) { return userfree(cur(BR(f))); }
static KCef_browser_host *b_host(KCef_browser *b) { return KKEEP(&BR(b)->h.h); }
static KCef_frame *b_frame(KCef_browser *b) { return keepf(BR(b)); }
static int b_cb(KCef_browser *b) { return BR(b)->at > 0; }
static int b_cf(KCef_browser *b) { return BR(b)->at + 1 < BR(b)->nhist; }
static void b_back(KCef_browser *b) { Browser *x = BR(b); if (x->at > 0) go(x, x->hist[x->at - 1], KCEF_TT_FORWARD_BACK, x->at - 1); }
static void b_fwd(KCef_browser *b) { Browser *x = BR(b); if (x->at + 1 < x->nhist) go(x, x->hist[x->at + 1], KCEF_TT_FORWARD_BACK, x->at + 1); }
static void b_reload(KCef_browser *b) { Browser *x = BR(b); if (x->nhist) go(x, x->hist[x->at], KCEF_TT_RELOAD, x->at); }

typedef struct { Browser *b; char kind, *d; uint32_t n; } In;
static void incoming(void *ud) { // 渲染进程发来的，已经回到主线程
  In *in = ud;
  Browser *b = in->b;
  if (!b->closing && in->kind == 'M') {
    Msg *m = read_msg(in->d, in->n);
    b->client->on_process_message_received(b->client, keep(b), keepf(b), KCEF_PID_RENDERER, &m->m.h);
  } else if (!b->closing && in->kind == 'G') go(b, in->d, 0, -1);
  else if (!b->closing && in->kind == 'L') {
    free(b->title);
    b->title = strdup(in->d[0] ? in->d : strstr(cur(b), "://") ? strstr(cur(b), "://") + 3 : cur(b)); // 没标题时拿网址顶上，和真的一样
    KCef_load_handler *l = load_of(b);
    l->on_load_end(l, keep(b), keepf(b), 200);
    KDROP(l);
    state(b, 0);
    KCef_display_handler *d = b->client->get_display_handler(b->client); // 标题通知故意放在加载完成之后：真 CEF 前进后退时就是这个顺序
    KCefStr t = u16(b->title);
    d->on_title_change(d, keep(b), &t);
    cef_string_utf16_clear(&t);
    KDROP(d);
    repaint(b);
  }
  free(in->d);
  KDROP(&b->b.h);
  free(in);
}
static void *reader(void *ud) {
  Browser *b = ud;
  In in = {.b = b};
  while (get(b->fd, &in.kind, &in.d, &in.n)) {
    In *c = malloc(sizeof *c);
    *c = in;
    (void)keep(b);
    post(incoming, c);
  }
  return NULL;
}
static void closed(void *ud) {
  Browser *b = ud;
  put(b->fd, 'Q', NULL, 0);
  int st = 0;
  waitpid(b->pid, &st, 0);
  if (!WIFEXITED(st) || WEXITSTATUS(st)) BAD("渲染进程退出状态 %d", st);
  pthread_join(b->reader, NULL);
  close(b->fd);
  KCef_life_span_handler *l = b->client->get_life_span_handler(b->client);
  if (l->do_close) l->do_close(l, keep(b));
  l->on_before_close(l, keep(b));
  KDROP(l);
  KDROP(&b->b.h);
}
static void h_close(KCef_browser_host *h, int force) { on_ui("close_browser"); Browser *b = BR(h); if (!force) BAD("要强制关闭，否则网页能拦住"); if (b->closing) return; b->closing = true; post(closed, b); }
static void h_resized(KCef_browser_host *h) { repaint(BR(h)); }
static void h_inval(KCef_browser_host *h, int t) { (void)t; repaint(BR(h)); }
static void say(Browser *b, const char *fmt, ...) { // 把收到的输入记到网页的 __input 里，用例再用 evaluateJavaScript 读出来
  char t[400], *q, s[1200];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(t, sizeof t, fmt, ap);
  va_end(ap);
  q = js_quote(t);
  snprintf(s, sizeof s, "__input.push(%s)", q);
  free(q);
  if (!b->closing) put(b->fd, 'I', s, (uint32_t)strlen(s));
}
static void h_hidden(KCef_browser_host *h, int v) { Browser *b = BR(h); if (b->hidden != (v != 0)) say(b, "hidden:%d", v); b->hidden = v != 0; }
static void h_info(KCef_browser_host *h) { (void)h; }
static void h_focus(KCef_browser_host *h, int v) { say(BR(h), "focus:%d", v); }
static void h_key(KCef_browser_host *h, const KCef_key_event *e) { if (e->size != sizeof *e) BAD("key_event 的 size 不对"); say(BR(h), "key:%d:%d:%d:%u", e->type, e->windows_key_code, e->character, e->modifiers); }
static void h_click(KCef_browser_host *h, const KCef_mouse_event *e, int which, int up, int n) { say(BR(h), "click:%d:%d:%d:%d:%d", which, up, e->x, e->y, n); }
static void h_move(KCef_browser_host *h, const KCef_mouse_event *e, int leave) { (void)h; (void)e; (void)leave; }
static void h_wheel(KCef_browser_host *h, const KCef_mouse_event *e, int dx, int dy) { (void)e; say(BR(h), "wheel:%d:%d", dx, dy); }
static void h_ime(KCef_browser_host *h, const KCefStr *t, size_t n, const KCef_composition_underline *u, const KCef_range *a, const KCef_range *s) { (void)a; if (n && u->size != sizeof *u) BAD("composition_underline 的 size 不对"); char *x = u8(t); say(BR(h), "compose:%s:%u", x, s->to); free(x); }
static void h_commit(KCef_browser_host *h, const KCefStr *t, const KCef_range *r, int c) { (void)r; (void)c; char *x = u8(t); say(BR(h), "commit:%s", x); free(x); }
static void h_imecancel(KCef_browser_host *h) { say(BR(h), "imecancel"); }
static KCef_navigation_entry *h_entry(KCef_browser_host *h) { Entry *e = NEW(Entry, ent_free); KINIT(e->h, &e->ref); e->title = strdup(BR(h)->title ? BR(h)->title : ""); e->h.h.get_title = ent_title; return &e->h.h; }
typedef struct { KRef ref; KHANDLER(KCef_registration) h; Browser *b; } Reg;
static void reg_free(KRef *r) { Browser *b = ((Reg *)r)->b; KCef_dev_tools_message_observer *o = b->obs; b->obs = NULL; KDROP(o); KDROP(&b->b.h); gone(r); }
static KCef_registration *h_observe(KCef_browser_host *h, KCef_dev_tools_message_observer *o) { Reg *r = NEW(Reg, reg_free); KINIT(r->h, &r->ref); r->b = BR(h); (void)keep(r->b); SIZED(o, KCef_dev_tools_message_observer); r->b->obs = o; return &r->h.h; }
static void ua_done(void *ud) { Browser *b = ud; if (b->obs) b->obs->on_dev_tools_method_result(b->obs, keep(b), 1, 1, "{}", 2); KDROP(&b->b.h); }
static int h_devtools(KCef_browser_host *h, int id, const KCefStr *m, KCef_dictionary_value *p) {
  (void)id;
  Browser *b = BR(h);
  char *n = u8(m);
  if (!strcmp(n, "Emulation.setUserAgentOverride")) free(b->ua), b->ua = strdup(dict_peek(OWNER(Dict, p), "userAgent"));
  free(n);
  KDROP(p);
  (void)keep(b);
  post(ua_done, b);
  return 1;
}
static Browser *browser_new(int id, int fd, bool renderer) {
  Browser *b = NEW(Browser, browser_free);
  KINIT(b->b, &b->ref);
  KINIT(b->h, &b->ref);
  KINIT(b->f, &b->ref);
  b->id = id;
  b->fd = fd;
  b->renderer = renderer;
  b->b.h.get_identifier = get_id;
  b->f.h.is_main = is_main;
  b->f.h.send_process_message = frame_send;
  return b;
}
API KCef_browser *cef_browser_host_create_browser_sync(const KCef_window_info *wi, KCef_client *client, const KCefStr *url, const KCef_browser_settings *bs, KCef_dictionary_value *extra, void *rc) {
  (void)rc;
  static int ids;
  on_ui("create_browser_sync");
  if (wi->size != sizeof *wi || bs->size != sizeof *bs) BAD("window_info / browser_settings 的 size 不对");
  if (!wi->windowless_rendering_enabled || wi->runtime_style != KCEF_STYLE_ALLOY) BAD("应该是 Alloy 离屏");
  SIZED(client, KCef_client);
  int sv[2];
  socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
  fcntl(sv[0], F_SETFD, FD_CLOEXEC);
  Browser *b = browser_new(++ids, sv[0], false);
  b->client = client;
  b->b.h.get_host = b_host;
  b->b.h.get_main_frame = b_frame;
  b->b.h.can_go_back = b_cb;
  b->b.h.can_go_forward = b_cf;
  b->b.h.go_back = b_back;
  b->b.h.go_forward = b_fwd;
  b->b.h.reload = b_reload;
  b->f.h.load_url = f_load;
  b->f.h.get_url = f_url;
  KCef_browser_host *h = &b->h.h;
  h->close_browser = h_close;
  h->was_resized = h_resized;
  h->was_hidden = h_hidden;
  h->notify_screen_info_changed = h_info;
  h->invalidate = h_inval;
  h->set_focus = h_focus;
  h->send_key_event = h_key;
  h->send_mouse_click_event = h_click;
  h->send_mouse_move_event = h_move;
  h->send_mouse_wheel_event = h_wheel;
  h->ime_set_composition = h_ime;
  h->ime_commit_text = h_commit;
  h->ime_cancel_composition = h_imecancel;
  h->get_visible_navigation_entry = h_entry;
  h->add_dev_tools_message_observer = h_observe;
  h->execute_dev_tools_method = h_devtools;
  // 拉起真的 kuaw-cef-helper 当渲染进程
  Cmd *c = cmd_new();
  g_proc->on_before_child_process_launch(g_proc, KKEEP(&c->h.h));
  char *argv[40] = {g_sub, "--type=renderer"};
  for (int i = 0; i < c->n; i++) argv[2 + i] = c->a[i];
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, sv[1], 3);
  int e = posix_spawn(&b->pid, g_sub, &fa, NULL, argv, environ);
  if (e) BAD("拉不起子进程 %s：%s", g_sub, strerror(e));
  posix_spawn_file_actions_destroy(&fa);
  close(sv[1]);
  KDROP(&c->h.h);
  const char *init = dict_peek(OWNER(Dict, extra), "init");
  char *cbuf = malloc(strlen(init) + 32);
  int cn = sprintf(cbuf, "%d", b->id) + 1;
  strcpy(cbuf + cn, init);
  put(b->fd, 'C', cbuf, (uint32_t)(cn + (int)strlen(init) + 1));
  free(cbuf);
  KDROP(extra);
  pthread_create(&b->reader, NULL, reader, b);
  KCef_life_span_handler *l = client->get_life_span_handler(client);
  SIZED(l, KCef_life_span_handler);
  l->on_after_created(l, keep(b));
  KDROP(l);
  char *u = u8(url);
  if (u[0]) go(b, u, 1, -1);
  free(u);
  return keep(b); // 另一个引用留给自己，closed 里还
}

// ---------- 主进程：启动和收尾 ----------
API const char *cef_api_hash(int version, int entry) {
  (void)entry;
  const char *old = getenv("MOCK_CEF_OLD");
  return version == KCEF_API_VERSION && !(old && old[0] == '1') ? KCEF_API_HASH : NULL;
}
API int cef_initialize(const KCef_main_args *a, const KCef_settings *st, KCef_app *app, void *sb) {
  (void)a; (void)sb;
  const char *fail = getenv("MOCK_CEF_INIT_FAIL"), *log = getenv("MOCK_CEF_LOG");
  if (st->size != sizeof *st) BAD("settings 的 size 不对");
  SIZED(app, KCef_app);
  if (!st->external_message_pump || !st->command_line_args_disabled || !st->disable_signal_handlers) BAD("settings 的几个开关不对");
  g_ui = pthread_self();
  g_up = true;
  Cmd *c = cmd_new();
  app->on_before_command_line_processing(app, NULL, KKEEP(&c->h.h));
  FILE *f = log ? fopen(log, "a") : NULL;
  if (f) {
    char *root = u8(&st->root_cache_path), *cache = u8(&st->cache_path);
    fprintf(f, "root=%s\ncache=%s\n", root, cache);
    for (int i = 0; i < c->n; i++) fprintf(f, "%s\n", c->a[i]);
    fclose(f);
    free(root);
    free(cache);
  }
  KDROP(&c->h.h);
  if (fail && fail[0] == '1') {
    KDROP(app);
    return 0;
  }
  g_sub = u8(&st->browser_subprocess_path);
  if (g_sub[0] != '/' || access(g_sub, X_OK)) BAD("子进程路径 %s 不是能执行的绝对路径", g_sub);
  g_capp = app;
  g_proc = app->get_browser_process_handler(app);
  SIZED(g_proc, KCef_browser_process_handler);
  signal(SIGPIPE, SIG_IGN);
  return 1;
}
API void cef_shutdown(void) {
  on_ui("cef_shutdown");
  cef_do_message_loop_work();
  usleep(20000); // 等分离的 IO 线程走完
  cef_do_message_loop_work();
  KDROP(g_proc);
  g_proc = NULL;
  KDROP(g_capp);
  g_capp = NULL;
  free(g_sub);
  if (g_objs || g_strs) BAD("收尾时还有 %d 个对象、%d 个字符串没释放", g_objs, g_strs);
  else fprintf(stderr, "[mock-cef-ok] 收尾干净\n");
}

// ---------- 渲染进程 ----------
typedef struct { KRef ref; KHANDLER(KCef_v8_context) h; Browser *b; } Ctx;
typedef struct { KRef ref; KHANDLER(KCef_v8_value) h; JSContext *cx; JSValue v; } Val;
typedef struct { KRef ref; KHANDLER(KCef_v8_exception) h; char *msg; } Exc;
static Browser *g_rb;
static KCef_v8_handler *g_fn; // 只支持一个原生函数，够用
static char *g_fn_name;
static void val_free(KRef *r) { JS_FreeValue(((Val *)r)->cx, ((Val *)r)->v); gone(r); }
static void ctx_free(KRef *r) { KDROP(&((Ctx *)r)->b->b.h); gone(r); }
static void exc_free(KRef *r) { free(((Exc *)r)->msg); gone(r); }
static int v_isstr(KCef_v8_value *s) { return JS_IsString(OWNER(Val, s)->v); }
static KCefStr *v_str(KCef_v8_value *s) { Val *v = OWNER(Val, s); const char *t = JS_ToCString(v->cx, v->v); KCefStr *r = userfree(t); JS_FreeCString(v->cx, t); return r; }
static KCef_v8_value *val_new(JSContext *cx, JSValue v);
static int v_set(KCef_v8_value *s, const KCefStr *k, KCef_v8_value *x, int at) { (void)at; Val *v = OWNER(Val, s); char *n = u8(k); JS_SetPropertyStr(v->cx, v->v, n, JS_DupValue(v->cx, OWNER(Val, x)->v)); free(n); KDROP(x); return 1; }
static KCef_v8_value *val_new(JSContext *cx, JSValue v) { Val *o = NEW(Val, val_free); KINIT(o->h, &o->ref); o->cx = cx; o->v = v; o->h.h.is_string = v_isstr; o->h.h.get_string_value = v_str; o->h.h.set_value_bykey = v_set; return &o->h.h; }
static JSValue fn_call(JSContext *cx, JSValueConst self, int n, JSValueConst *a) {
  KCef_v8_value *args[8], *ret = NULL, *obj = val_new(cx, JS_DupValue(cx, self));
  if (n > 8) n = 8;
  for (int i = 0; i < n; i++) args[i] = val_new(cx, JS_DupValue(cx, a[i]));
  KCefStr name = u16(g_fn_name), ex = {0};
  g_fn->execute(g_fn, &name, obj, (size_t)n, args, &ret, &ex);
  cef_string_utf16_clear(&name);
  cef_string_utf16_clear(&ex);
  KDROP(ret);
  return JS_UNDEFINED;
}
API KCef_v8_value *cef_v8_value_create_function(const KCefStr *name, KCef_v8_handler *h) {
  SIZED(h, KCef_v8_handler);
  if (g_fn) KDROP(g_fn);
  g_fn = h;
  free(g_fn_name);
  g_fn_name = u8(name);
  return val_new(g_rb->page.cx, JS_NewCFunction(g_rb->page.cx, fn_call, "native", 1));
}
static KCef_v8_value *c_global(KCef_v8_context *s) { JSContext *cx = OWNER(Ctx, s)->b->page.cx; return val_new(cx, JS_GetGlobalObject(cx)); }
static KCef_frame *c_frame(KCef_v8_context *s) { return keepf(OWNER(Ctx, s)->b); }
static int c_enter(KCef_v8_context *s) { (void)s; return 1; }
static KCefStr *x_msg(KCef_v8_exception *s) { return userfree(OWNER(Exc, s)->msg); }
static int c_eval(KCef_v8_context *s, const KCefStr *code, const KCefStr *url, int line, KCef_v8_value **ret, KCef_v8_exception **ex) {
  (void)url; (void)line;
  Browser *b = OWNER(Ctx, s)->b;
  char *c = u8(code);
  bool ok;
  char *r = page_eval(&b->page, c, &ok);
  free(c);
  if (ok) *ret = val_new(b->page.cx, r ? JS_NewString(b->page.cx, r) : JS_UNDEFINED);
  else {
    Exc *x = NEW(Exc, exc_free);
    KINIT(x->h, &x->ref);
    x->msg = strdup(r);
    x->h.h.get_message = x_msg;
    *ex = &x->h.h;
  }
  free(r);
  return ok;
}
static KCef_v8_context *ctx_new(Browser *b) { Ctx *c = NEW(Ctx, ctx_free); KINIT(c->h, &c->ref); c->b = b; (void)keep(b); c->h.h.get_global = c_global; c->h.h.get_frame = c_frame; c->h.h.enter = c_enter; c->h.h.exit = c_enter; c->h.h.eval = c_eval; return &c->h.h; }
API KCef_v8_context *cef_v8_context_get_current_context(void) { return g_rb && g_rb->page.cx ? ctx_new(g_rb) : NULL; }
static KCef_v8_context *f_ctx(KCef_frame *f) { return BR(f)->page.cx ? ctx_new(BR(f)) : NULL; }
static void page_go(void *ud, const char *url) { put(((Browser *)ud)->fd, 'G', url, (uint32_t)strlen(url)); }

API int cef_execute_process(const KCef_main_args *a, KCef_app *app, void *sb) {
  (void)sb;
  bool mine = false;
  for (int i = 1; i < a->argc; i++) mine = mine || !strcmp(a->argv[i], "--type=renderer");
  if (!mine) return -1;
  SIZED(app, KCef_app);
  KCef_render_process_handler *rh = app->get_render_process_handler(app);
  SIZED(rh, KCef_render_process_handler);
  char kind, *d;
  uint32_t n;
  while (get(3, &kind, &d, &n)) {
    if (kind == 'C') {
      g_rb = browser_new(atoi(d), 3, true);
      g_rb->page = (Page){.ud = g_rb, .go = page_go};
      g_rb->f.h.get_v8_context = f_ctx;
      KCef_dictionary_value *x = cef_dictionary_value_create();
      KCefStr k = u16("init"), v = u16(d + strlen(d) + 1);
      x->set_string(x, &k, &v);
      cef_string_utf16_clear(&k);
      cef_string_utf16_clear(&v);
      rh->on_browser_created(rh, keep(g_rb), x);
    } else if (kind == 'N') {
      const char *ua = d + strlen(d) + 1, *html = ua + strlen(ua) + 1;
      page_close(&g_rb->page);
      page_open(&g_rb->page, d, ua);
      rh->on_context_created(rh, keep(g_rb), keepf(g_rb), ctx_new(g_rb));
      page_html(&g_rb->page, html);
      bool ok;
      char *t = page_eval(&g_rb->page, "document.title", &ok);
      put(3, 'L', t ? t : "", t ? (uint32_t)strlen(t) : 0);
      free(t);
    } else if (kind == 'M') {
      Msg *m = read_msg(d, n);
      rh->on_process_message_received(rh, keep(g_rb), keepf(g_rb), KCEF_PID_BROWSER, &m->m.h);
    } else if (kind == 'I') {
      if (g_rb->page.cx) page_run(&g_rb->page, d);
    } else if (kind == 'Q') {
      free(d);
      break;
    }
    free(d);
  }
  if (g_rb) {
    rh->on_browser_destroyed(rh, keep(g_rb));
    page_close(&g_rb->page);
    KDROP(&g_rb->b.h);
  }
  if (g_fn) KDROP(g_fn);
  KDROP(rh);
  if (g_objs || g_strs) BAD("渲染进程退出时还有 %d 个对象、%d 个字符串没释放", g_objs, g_strs);
  return 0;
}
