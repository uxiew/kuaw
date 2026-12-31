// kuaw-cef-helper：CEF 的子进程程序。渲染、GPU、网络等子进程都是它，由 cef_settings_t.browser_subprocess_path 指过来，主程序的 main 不用动。
// 渲染进程里还负责两件事：在每个页面最前面装上 window.kuaw，以及执行主进程发来的 evaluateJavaScript。
#include "cef_common.h"
#include "../../include/kuaw_webview_sidecar.h"

typedef struct Page { // 一个渲染进程可能同时伺候几个 WebView
  struct Page *next;
  int browser_id;
  char *init_script;
} Page;
static Page *g_pages; // 只在渲染进程的主线程上用

typedef struct {
  KRef ref;
  KHANDLER(KCef_app) app;
  KHANDLER(KCef_render_process_handler) render;
  KHANDLER(KCef_v8_handler) post;
} Helper;
static Helper g_h; // 活到进程结束，计数永远不会到 0
static void helper_free(KRef *r) { (void)r; }

static void send_to_browser(KCef_frame *f, const char *name, int id, bool ok, const KCefStr *text) {
  KCefStr n = kcef_str(name);
  KCef_process_message *m = C.message_create(&n);
  C.clear16(&n);
  KCef_list_value *a = m ? m->get_argument_list(m) : NULL;
  if (a) {
    a->set_size(a, 3);
    a->set_int(a, 0, id);
    a->set_int(a, 1, ok);
    a->set_string(a, 2, text);
    KDROP(a);
  }
  if (m) f->send_process_message(f, KCEF_PID_BROWSER, m); // m 的引用交出去了
}

static int on_post(KCef_v8_handler *self, const KCefStr *name, KCef_v8_value *object, size_t n, KCef_v8_value *const *args, KCef_v8_value **ret, KCefStr *exception) {
  (void)self; (void)name; (void)ret; (void)exception;
  if (n == 1 && args[0]->is_string(args[0])) {
    KCef_v8_context *ctx = C.v8_current();
    KCef_frame *f = ctx ? ctx->get_frame(ctx) : NULL;
    KCefStr *s = args[0]->get_string_value(args[0]); // 空串时是 NULL
    KCefStr none = {0};
    if (f) send_to_browser(f, "kuaw.msg", 0, true, s ? s : &none);
    if (s) C.userfree16(s);
    KDROP(f);
    KDROP(ctx);
  }
  for (size_t i = 0; i < n; i++) KDROP(args[i]);
  KDROP(object);
  return 1;
}

static void run(KCef_v8_context *ctx, const char *js, char **out, char **err) {
  KCefStr code = kcef_str(js), url = {0};
  KCef_v8_value *v = NULL;
  KCef_v8_exception *ex = NULL;
  if (ctx->eval(ctx, &code, &url, 1, &v, &ex)) {
    if (out && v && v->is_string(v)) *out = kcef_take(v->get_string_value(v));
  } else if (err) *err = ex ? kcef_take(ex->get_message(ex)) : NULL;
  KDROP(v);
  KDROP(ex);
  C.clear16(&code);
}

static void on_browser_created(KCef_render_process_handler *self, KCef_browser *b, KCef_dictionary_value *extra) {
  (void)self;
  KCefStr k = kcef_str("init");
  Page *p = (Page *)calloc(1, sizeof *p);
  if (p) {
    p->browser_id = b->get_identifier(b);
    p->init_script = extra ? kcef_take(extra->get_string(extra, &k)) : NULL;
    p->next = g_pages;
    g_pages = p;
  }
  C.clear16(&k);
  KDROP(extra);
  KDROP(b);
}
static void on_browser_destroyed(KCef_render_process_handler *self, KCef_browser *b) {
  (void)self;
  int id = b->get_identifier(b);
  for (Page **pp = &g_pages; *pp; pp = &(*pp)->next)
    if ((*pp)->browser_id == id) {
      Page *p = *pp;
      *pp = p->next;
      free(p->init_script);
      free(p);
      break;
    }
  KDROP(b);
}

static void on_context_created(KCef_render_process_handler *self, KCef_browser *b, KCef_frame *f, KCef_v8_context *ctx) {
  (void)self;
  KCef_v8_value *g = ctx->get_global(ctx);
  KCefStr key = kcef_str("__kuaw_post");
  if (g) {
    g_h.post.h.base.add_ref(&g_h.post.h.base);
    KCef_v8_value *fn = C.v8_function(&key, &g_h.post.h);
    if (fn) g->set_value_bykey(g, &key, fn, 0); // fn 的引用交出去了
  }
  // 桥把原生函数收进闭包，随后就从 window 上删掉：页面只看得到 window.kuaw
  run(ctx, "(function(){var post=window.__kuaw_post;delete window.__kuaw_post;" KUAW_WV_BRIDGE_JS("post(s===undefined?'null':s);") "})()", NULL, NULL);
  int id = b->get_identifier(b);
  if (f->is_main(f))
    for (Page *p = g_pages; p; p = p->next)
      if (p->browser_id == id && p->init_script && p->init_script[0]) run(ctx, p->init_script, NULL, NULL);
  C.clear16(&key);
  KDROP(g);
  KDROP(ctx);
  KDROP(f);
  KDROP(b);
}

static int on_message(KCef_render_process_handler *self, KCef_browser *b, KCef_frame *f, int source, KCef_process_message *m) {
  (void)self; (void)source;
  char *name = kcef_take(m->get_name(m));
  bool mine = name && !strcmp(name, "kuaw.eval");
  if (mine) {
    KCef_list_value *a = m->get_argument_list(m);
    int id = a->get_int(a, 0);
    char *js = kcef_take(a->get_string(a, 1)), *out = NULL, *err = NULL;
    KCef_v8_context *ctx = f->get_v8_context(f);
    if (ctx && ctx->enter(ctx)) {
      run(ctx, js ? js : "", &out, &err);
      ctx->exit(ctx);
    } else err = strdup("页面还没有可用的 JS 环境");
    if (id) {
      KCefStr t = kcef_str(out ? out : err ? err : "null");
      send_to_browser(f, "kuaw.ret", id, out != NULL || !err, &t);
      C.clear16(&t);
    }
    free(js);
    free(out);
    free(err);
    KDROP(ctx);
    KDROP(a);
  }
  free(name);
  KDROP(m);
  KDROP(f);
  KDROP(b);
  return mine;
}

static KCef_render_process_handler *get_render(KCef_app *self) {
  (void)self;
  return KKEEP(&g_h.render.h);
}

// 主进程用 --kuaw-cef-dir= 告诉我们 libcef 在哪个目录；没有这个参数（比如 .app 里被系统直接拉起）就按包里的固定位置找
static bool find_dir(int argc, char **argv, char *out, size_t cap) {
  static const char KEY[] = "--kuaw-cef-dir=";
  for (int i = 1; i < argc; i++)
    if (!strncmp(argv[i], KEY, sizeof KEY - 1)) {
      snprintf(out, cap, "%s", argv[i] + sizeof KEY - 1);
      return kcef_abs(out);
    }
#ifdef _WIN32
  wchar_t w[1024];
  DWORD n = GetModuleFileNameW(NULL, w, 1024);
  if (!n || n >= 1024 || !WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL)) return false;
  char *sl = strrchr(out, '\\');
#else
  if (!realpath(argv[0], out)) return false;
  char *sl = strrchr(out, '/');
#endif
  if (sl) *sl = 0;
#ifdef __APPLE__
  char *up = sl ? strstr(out, " Helper") : NULL; // …/Contents/Frameworks/X Helper (GPU).app/Contents/MacOS → …/Contents/Frameworks
  while (up && up > out && *up != '/') up--;
  if (up && up > out) *up = 0;
#endif
  return sl != NULL;
}

static int helper_main(int argc, char **argv) {
  char dir[1024], why[1400];
  if (!find_dir(argc, argv, dir, sizeof dir)) return 64;
#ifdef __APPLE__
  // 沙盒要在加载框架之前开。官方包把它单独放在一个小库里；没有这个库说明是裁剪过的包，主进程那边会同步关掉沙盒
  char sp[1200];
  snprintf(sp, sizeof sp, "%s/Chromium Embedded Framework.framework/Libraries/libcef_sandbox.dylib", dir);
  void *sb = kcef_file(sp) ? dlopen(sp, RTLD_NOW | RTLD_LOCAL) : NULL, *raw = sb ? dlsym(sb, "cef_sandbox_initialize") : NULL;
  void *(*sandbox_init)(int, char **) = NULL;
  memcpy(&sandbox_init, &raw, sizeof raw);
  if (sandbox_init) sandbox_init(argc, argv);
#endif
  if (!kcef_load(dir, why, sizeof why)) {
    fprintf(stderr, "kuaw-cef-helper：%s\n", why);
    return 65;
  }
  g_h.ref = (KRef){1, helper_free};
  KINIT(g_h.app, &g_h.ref);
  KINIT(g_h.render, &g_h.ref);
  KINIT(g_h.post, &g_h.ref);
  g_h.app.h.get_render_process_handler = get_render;
  g_h.render.h.on_browser_created = on_browser_created;
  g_h.render.h.on_browser_destroyed = on_browser_destroyed;
  g_h.render.h.on_context_created = on_context_created;
  g_h.render.h.on_process_message_received = on_message;
  g_h.post.h.execute = on_post;
#ifdef _WIN32
  KCef_main_args args = {(void *)GetModuleHandleW(NULL)};
#else
  KCef_main_args args = {argc, argv};
#endif
  int code = C.execute_process(&args, &g_h.app.h, NULL);
  if (code >= 0) return code;
  fputs("kuaw-cef-helper 是 CEF 的子进程程序，由应用自己拉起，不能单独运行\n", stderr);
  return 64;
}

#ifdef _WIN32
#include <shellapi.h>
int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show) {
  (void)inst; (void)prev; (void)cmd; (void)show;
  int n = 0;
  wchar_t **w = CommandLineToArgvW(GetCommandLineW(), &n);
  char **a = w ? (char **)calloc((size_t)n + 1, sizeof *a) : NULL;
  for (int i = 0; a && i < n; i++) {
    int len = WideCharToMultiByte(CP_UTF8, 0, w[i], -1, NULL, 0, NULL, NULL);
    a[i] = (char *)calloc((size_t)(len > 0 ? len : 1), 1);
    if (a[i] && len > 0) WideCharToMultiByte(CP_UTF8, 0, w[i], -1, a[i], len, NULL, NULL);
  }
  return a ? helper_main(n, a) : 64;
}
#else
int main(int argc, char **argv) { return helper_main(argc, argv); }
#endif
