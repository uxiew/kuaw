// macOS & iOS 系统原生 WKWebView 后端：
// 纯 dlopen Objective-C 运行时 + WebKit.framework 动态装配（0 编译期新增链接框架、0 非系统动态库）；
// 同时通过 KVO 观察 WKWebView.title，保证首屏导航完成与 SPA 动态修改 document.title 均实时推送 @title-change。
#pragma once
#include "webview_internal.h"

#if defined(__APPLE__)
typedef struct {
  struct { double x, y; } origin;
  struct { double w, h; } size;
} WkRect;

struct WkBlockDesc {
  unsigned long reserved;
  unsigned long size;
};

struct WkEvalBlock {
  void *isa;
  int flags;
  int reserved;
  void (*invoke)(struct WkEvalBlock *blk, void *val_obj, void *err_obj);
  const struct WkBlockDesc *desc;
  WvWaitTask *task;
};

typedef struct {
  bool tried, ok;
  void *objc_lib;
  void *wk_lib;
  void *stack_block_isa;
  void *(*objc_getClass)(const char *name);
  void *(*sel_registerName)(const char *str);
  void *objc_msgSend_fn;
#if defined(__x86_64__)
  void *objc_msgSend_stret_fn;
#endif
  void *(*objc_allocateClassPair)(void *supercls, const char *name, size_t extra);
  void (*objc_registerClassPair)(void *cls);
  unsigned char (*class_addMethod)(void *cls, void *sel, void *imp, const char *types);
  void *cls_NSString;
  void *cls_NSURL;
  void *cls_NSURLRequest;
  void *cls_WKWebView;
  void *cls_WKWebViewConfig;
  void *cls_WKWebsiteDataStore;
  void *cls_WKUserContentController;
  void *cls_WKUserScript;
  void *cls_ClipView;
  void *cls_BridgeTarget;
  void *sel_alloc;
  void *sel_init;
  void *sel_release;
  void *sel_utf8;
  void *sel_strWithUtf8;
  void *sel_urlWithStr;
  void *sel_reqWithUrl;
  void *sel_desc;
  void *sel_locDesc;
} AppleWkApi;

static AppleWkApi g_awk;

typedef struct {
  void *target;
  void *wk;
  uint32_t wv_id;
  bool kvo_title;
} AppleTargetMap;
static AppleTargetMap g_apple_targets[KUAW_WV_MAX];

static void *awk_sel(const char *s) { return g_awk.sel_registerName(s); }
static void *awk_nsstr(const char *utf8) {
  if (!g_awk.cls_NSString) return NULL;
  return ((void *(*)(void *, void *, const char *))g_awk.objc_msgSend_fn)(
    g_awk.cls_NSString, g_awk.sel_strWithUtf8, utf8 ? utf8 : "");
}
static const char *awk_cstr(void *nsstr) {
  if (!nsstr) return "";
  const char *s = ((const char *(*)(void *, void *))g_awk.objc_msgSend_fn)(nsstr, g_awk.sel_utf8);
  return s ? s : "";
}

static uint32_t awk_lookup_id_by_target(void *target) {
  if (!target) return 0;
  for (int i = 0; i < KUAW_WV_MAX; i++) {
    if (g_apple_targets[i].target == target) return g_apple_targets[i].wv_id;
  }
  return 0;
}

static signed char awk_clip_is_flipped(void *self, void *cmd) {
  (void)self;
  (void)cmd;
  return 1; // YES：与 mac.m g_doc 左上角原点对齐
}

static void awk_deliver_queued_on_main(uint32_t wv_id, void *wk);

static void awk_on_script_msg(void *self, void *cmd, void *ucc, void *msg) {
  (void)cmd;
  (void)ucc;
  uint32_t wv_id = awk_lookup_id_by_target(self);
  if (!wv_id || !msg) return;
  void *body = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(msg, awk_sel("body"));
  void *str_obj = NULL;
  if (body) {
    signed char is_str = ((signed char (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(
      body, awk_sel("isKindOfClass:"), g_awk.cls_NSString);
    str_obj = is_str ? body : ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(body, g_awk.sel_desc);
  }
  char *copy = wv_dup(awk_cstr(str_obj));
  uint32_t node_id = 0;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) node_id = s->node_id;
  wv_mu_unlock(&g_wv_mu);
  if (node_id && copy) wv_emit_message(wv_id, node_id, copy);
  free(copy);
}

static void awk_on_kvo(void *self, void *cmd, void *key_path, void *obj, void *change, void *context) {
  (void)cmd;
  (void)change;
  (void)context;
  uint32_t wv_id = awk_lookup_id_by_target(self);
  if (!wv_id || !obj || !key_path) return;
  const char *kp = awk_cstr(key_path);
  if (strcmp(kp, "title") != 0) return;
  void *tit_str = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(obj, awk_sel("title"));
  void *url_obj = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(obj, awk_sel("URL"));
  void *abs_str = url_obj ? ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(url_obj, awk_sel("absoluteString")) : NULL;
  char *t = wv_dup(awk_cstr(tit_str));
  char *u = wv_dup(awk_cstr(abs_str));
  uint32_t node_id = 0;
  bool changed = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    node_id = s->node_id;
    if (u && u[0]) wv_replace_str(&s->url, u);
    else if (s->url) { free(u); u = wv_dup(s->url); }
    changed = (t && t[0]) && (!s->title || strcmp(s->title, t) != 0);
    if (t) wv_replace_str(&s->title, t);
  }
  wv_mu_unlock(&g_wv_mu);
  if (node_id && changed) wv_emit_title(wv_id, node_id, t, u ? u : "");
  free(t);
  free(u);
}

static void awk_on_did_finish(void *self, void *cmd, void *wk, void *nav) {
  (void)cmd;
  (void)nav;
  uint32_t wv_id = awk_lookup_id_by_target(self);
  if (!wv_id || !wk) return;
  void *url_obj = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("URL"));
  void *abs_str = url_obj ? ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(url_obj, awk_sel("absoluteString")) : NULL;
  void *tit_str = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("title"));
  signed char back = ((signed char (*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("canGoBack"));
  signed char fwd = ((signed char (*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("canGoForward"));
  char *u = wv_dup(awk_cstr(abs_str));
  char *t = wv_dup(awk_cstr(tit_str));
  uint32_t node_id = 0;
  bool title_changed = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    node_id = s->node_id;
    if (u && u[0]) wv_replace_str(&s->url, u);
    title_changed = (t && t[0]) && (!s->title || strcmp(s->title, t) != 0);
    if (t && t[0]) wv_replace_str(&s->title, t);
    s->can_back = back != 0;
    s->can_fwd = fwd != 0;
    s->loaded = true;
    s->load_count++;
  }
  wv_mu_unlock(&g_wv_mu);
  awk_deliver_queued_on_main(wv_id, wk);
  if (node_id) {
    if (title_changed) wv_emit_title(wv_id, node_id, t, u ? u : "");
    wv_emit_load(wv_id, node_id, u ? u : "", t ? t : "", back != 0, fwd != 0);
  }
  free(u);
  free(t);
}

static void awk_on_did_fail(void *self, void *cmd, void *wk, void *nav, void *err) {
  (void)cmd;
  (void)nav;
  uint32_t wv_id = awk_lookup_id_by_target(self);
  if (!wv_id) return;
  if (err) {
    long code = ((long (*)(void *, void *))g_awk.objc_msgSend_fn)(err, awk_sel("code"));
    if (code == -999) return; // NSURLErrorCancelled
  }
  void *url_obj = wk ? ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("URL")) : NULL;
  void *abs_str = url_obj ? ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(url_obj, awk_sel("absoluteString")) : NULL;
  void *ed = err ? ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(err, g_awk.sel_locDesc) : NULL;
  char *u = wv_dup(awk_cstr(abs_str));
  char *em = wv_dup(ed ? awk_cstr(ed) : "WKWebView 导航失败");
  uint32_t node_id = 0;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    node_id = s->node_id;
    if ((!u || !u[0]) && s->url) {
      free(u);
      u = wv_dup(s->url);
    }
  }
  wv_mu_unlock(&g_wv_mu);
  if (node_id) wv_emit_error(wv_id, node_id, u ? u : "", em ? em : "WKWebView 导航失败");
  free(u);
  free(em);
}

static bool apple_wk_load(uint32_t platform) {
  wv_ensure_lock();
  wv_mu_lock(&g_wv_load_mu);
  if (g_awk.tried) {
    bool ok = g_awk.ok;
    wv_mu_unlock(&g_wv_load_mu);
    return ok;
  }
  g_awk.tried = true;
  if (platform != KUAW_EXT_UI_MACOS && platform != KUAW_EXT_UI_IOS) {
    wv_mu_unlock(&g_wv_load_mu);
    return false;
  }
  g_awk.objc_lib = dlopen("/usr/lib/libobjc.A.dylib", RTLD_LAZY | RTLD_GLOBAL);
  (void)dlopen("/System/Library/Frameworks/Foundation.framework/Foundation", RTLD_LAZY | RTLD_GLOBAL);
  g_awk.wk_lib = dlopen("/System/Library/Frameworks/WebKit.framework/WebKit", RTLD_LAZY | RTLD_GLOBAL);
  if (!g_awk.objc_lib || !g_awk.wk_lib) goto out;
  g_awk.stack_block_isa = dlsym(RTLD_DEFAULT, "_NSConcreteStackBlock");
  g_awk.objc_getClass = (void *(*)(const char *))dlsym(g_awk.objc_lib, "objc_getClass");
  g_awk.sel_registerName = (void *(*)(const char *))dlsym(g_awk.objc_lib, "sel_registerName");
  g_awk.objc_msgSend_fn = dlsym(g_awk.objc_lib, "objc_msgSend");
#if defined(__x86_64__)
  g_awk.objc_msgSend_stret_fn = dlsym(g_awk.objc_lib, "objc_msgSend_stret");
#endif
  g_awk.objc_allocateClassPair = (void *(*)(void *, const char *, size_t))dlsym(g_awk.objc_lib, "objc_allocateClassPair");
  g_awk.objc_registerClassPair = (void (*)(void *))dlsym(g_awk.objc_lib, "objc_registerClassPair");
  g_awk.class_addMethod = (unsigned char (*)(void *, void *, void *, const char *))dlsym(g_awk.objc_lib, "class_addMethod");
  if (!g_awk.stack_block_isa || !g_awk.objc_getClass || !g_awk.sel_registerName || !g_awk.objc_msgSend_fn ||
      !g_awk.objc_allocateClassPair || !g_awk.objc_registerClassPair || !g_awk.class_addMethod) {
    goto out;
  }
  g_awk.cls_NSString = g_awk.objc_getClass("NSString");
  g_awk.cls_NSURL = g_awk.objc_getClass("NSURL");
  g_awk.cls_NSURLRequest = g_awk.objc_getClass("NSURLRequest");
  g_awk.cls_WKWebView = g_awk.objc_getClass("WKWebView");
  g_awk.cls_WKWebViewConfig = g_awk.objc_getClass("WKWebViewConfiguration");
  g_awk.cls_WKWebsiteDataStore = g_awk.objc_getClass("WKWebsiteDataStore");
  g_awk.cls_WKUserContentController = g_awk.objc_getClass("WKUserContentController");
  g_awk.cls_WKUserScript = g_awk.objc_getClass("WKUserScript");
  if (!g_awk.cls_NSString || !g_awk.cls_NSURL || !g_awk.cls_NSURLRequest ||
      !g_awk.cls_WKWebView || !g_awk.cls_WKWebViewConfig || !g_awk.cls_WKUserContentController || !g_awk.cls_WKUserScript) {
    goto out;
  }
  g_awk.sel_alloc = awk_sel("alloc");
  g_awk.sel_init = awk_sel("init");
  g_awk.sel_release = awk_sel("release");
  g_awk.sel_utf8 = awk_sel("UTF8String");
  g_awk.sel_strWithUtf8 = awk_sel("stringWithUTF8String:");
  g_awk.sel_urlWithStr = awk_sel("URLWithString:");
  g_awk.sel_reqWithUrl = awk_sel("requestWithURL:");
  g_awk.sel_desc = awk_sel("description");
  g_awk.sel_locDesc = awk_sel("localizedDescription");

  void *view_super = g_awk.objc_getClass(platform == KUAW_EXT_UI_IOS ? "UIView" : "NSView");
  void *obj_super = g_awk.objc_getClass("NSObject");
  if (!view_super || !obj_super) goto out;

  g_awk.cls_ClipView = g_awk.objc_getClass("KuawWKClipView");
  if (!g_awk.cls_ClipView) {
    g_awk.cls_ClipView = g_awk.objc_allocateClassPair(view_super, "KuawWKClipView", 0);
    if (!g_awk.cls_ClipView) goto out;
    if (platform == KUAW_EXT_UI_MACOS) {
      g_awk.class_addMethod(g_awk.cls_ClipView, awk_sel("isFlipped"), (void *)awk_clip_is_flipped, "c@:");
    }
    g_awk.objc_registerClassPair(g_awk.cls_ClipView);
  }

  g_awk.cls_BridgeTarget = g_awk.objc_getClass("KuawWKBridgeTarget");
  if (!g_awk.cls_BridgeTarget) {
    g_awk.cls_BridgeTarget = g_awk.objc_allocateClassPair(obj_super, "KuawWKBridgeTarget", 0);
    if (!g_awk.cls_BridgeTarget) goto out;
    g_awk.class_addMethod(g_awk.cls_BridgeTarget, awk_sel("userContentController:didReceiveScriptMessage:"), (void *)awk_on_script_msg, "v@:@@");
    g_awk.class_addMethod(g_awk.cls_BridgeTarget, awk_sel("webView:didFinishNavigation:"), (void *)awk_on_did_finish, "v@:@@");
    g_awk.class_addMethod(g_awk.cls_BridgeTarget, awk_sel("webView:didFailNavigation:withError:"), (void *)awk_on_did_fail, "v@:@@@");
    g_awk.class_addMethod(g_awk.cls_BridgeTarget, awk_sel("webView:didFailProvisionalNavigation:withError:"), (void *)awk_on_did_fail, "v@:@@@");
    g_awk.class_addMethod(g_awk.cls_BridgeTarget, awk_sel("observeValueForKeyPath:ofObject:change:context:"), (void *)awk_on_kvo, "v@:@@@^v");
    g_awk.objc_registerClassPair(g_awk.cls_BridgeTarget);
  }
  g_awk.ok = true;
out:
  wv_mu_unlock(&g_wv_load_mu);
  return g_awk.ok;
}

static void awk_noop_eval_invoke(struct WkEvalBlock *blk, void *val_obj, void *err_obj) {
  (void)blk; (void)val_obj; (void)err_obj;
}

// 当显式设置 KUAW_WEBVIEW_EPHEMERAL=1 或受限沙盒下 ~/Library 不可写时，自动降级至内存级 nonPersistentDataStore，
// 避免 WebKit 因无法在只读容器创建持久缓存目录而中止页面加载。
static bool awk_should_use_ephemeral_store(void) {
  const char *ep = getenv("KUAW_WEBVIEW_EPHEMERAL");
  if (ep && ep[0] == '1') return true;
  const char *home = getenv("HOME");
  if (!home || !home[0]) return true;
  char path[1024];
  snprintf(path, sizeof path, "%s/Library", home);
  if (access(path, W_OK) != 0) return true;
  snprintf(path, sizeof path, "%s/Library/WebKit", home);
  if (access(path, F_OK) == 0 && access(path, W_OK) != 0) return true;
  return false;
}

static const struct WkBlockDesc KUAW_WK_BLOCK_DESC = {0, sizeof(struct WkEvalBlock)};

static void awk_fire_js_no_wait_on_main(void *wk, const char *js) {
  if (!wk || !js || !js[0]) return;
  void *ns_js = awk_nsstr(js);
  if (!ns_js) return;
  struct WkEvalBlock blk = {g_awk.stack_block_isa, 0, 0, awk_noop_eval_invoke, &KUAW_WK_BLOCK_DESC, NULL};
  ((void (*)(void *, void *, void *, void *))g_awk.objc_msgSend_fn)(
    wk, awk_sel("evaluateJavaScript:completionHandler:"), ns_js, &blk);
}

static void awk_deliver_queued_on_main(uint32_t wv_id, void *wk) {
  char *items[KUAW_WV_MSGQ_MAX];
  uint32_t cnt = 0;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s && s->loaded && s->msg_q_count > 0) {
    cnt = s->msg_q_count;
    for (uint32_t i = 0; i < cnt; i++) {
      items[i] = s->msg_q[i];
      s->msg_q[i] = NULL;
    }
    s->msg_q_count = 0;
  }
  wv_mu_unlock(&g_wv_mu);
  for (uint32_t i = 0; i < cnt; i++) {
    char *js = wv_wrap_deliver_js(items[i]);
    if (js) {
      awk_fire_js_no_wait_on_main(wk, js);
      free(js);
    }
    free(items[i]);
  }
}

static void awk_nav_slot_on_main(void *wk, bool is_html, const char *url, const char *html, const char *base_url) {
  if (!wk) return;
  if (is_html) {
    void *ns_html = awk_nsstr(html ? html : "");
    void *ns_base = (base_url && base_url[0])
      ? ((void *(*)(void *, void *, void *))g_awk.objc_msgSend_fn)(g_awk.cls_NSURL, g_awk.sel_urlWithStr, awk_nsstr(base_url))
      : NULL;
    ((void *(*)(void *, void *, void *, void *))g_awk.objc_msgSend_fn)(
      wk, awk_sel("loadHTMLString:baseURL:"), ns_html, ns_base);
  } else if (url && url[0]) {
    void *ns_u = ((void *(*)(void *, void *, void *))g_awk.objc_msgSend_fn)(g_awk.cls_NSURL, g_awk.sel_urlWithStr, awk_nsstr(url));
    if (!ns_u) return;
    void *req = ((void *(*)(void *, void *, void *))g_awk.objc_msgSend_fn)(g_awk.cls_NSURLRequest, g_awk.sel_reqWithUrl, ns_u);
    if (req) {
      ((void *(*)(void *, void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("loadRequest:"), req);
    }
  }
}

static void awk_apply_geom_on_main(void *clip, void *wk, const WvGeom *g) {
  if (!clip || !wk) return;
  if (!g->visible) {
    ((void (*)(void *, void *, signed char))g_awk.objc_msgSend_fn)(clip, awk_sel("setHidden:"), 1);
    return;
  }
  WkRect cr = {{(double)g->inter[0], (double)g->inter[1]}, {(double)g->inter[2], (double)g->inter[3]}};
  WkRect wr = {{(double)(g->box[0] - g->inter[0]), (double)(g->box[1] - g->inter[1])}, {(double)g->box[2], (double)g->box[3]}};
  ((void (*)(void *, void *, WkRect))g_awk.objc_msgSend_fn)(clip, awk_sel("setFrame:"), cr);
  ((void (*)(void *, void *, WkRect))g_awk.objc_msgSend_fn)(wk, awk_sel("setFrame:"), wr);
  ((void (*)(void *, void *, signed char))g_awk.objc_msgSend_fn)(clip, awk_sel("setHidden:"), 0);
}

static void awk_realize_or_sync_slot_here(uint32_t wv_id) {
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  if (!ui || !ui->get_root_view || !apple_wk_load(ui->platform)) return;
  void *root = ui->get_root_view();
  if (!root) return;

  uint32_t node_id = 0;
  bool need_create = false, do_nav = false, is_html = false;
  char *ua = NULL, *init_js = NULL, *url = NULL, *html = NULL, *base_url = NULL;
  void *clip = NULL, *wk = NULL;

  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    node_id = s->node_id;
    clip = s->native_clip;
    wk = s->native_wv;
    if (!s->realized) {
      need_create = true;
      ua = wv_dup(s->user_agent);
      init_js = wv_dup(s->init_script);
    }
    if (s->pending_nav) {
      do_nav = true;
      is_html = s->pending_is_html;
      url = wv_dup(s->url);
      html = wv_dup(s->html);
      base_url = wv_dup(s->base_url);
      s->pending_nav = false;
      s->loaded = false;
    }
  }
  wv_mu_unlock(&g_wv_mu);
  if (!node_id) goto cleanup_strs;

  WvGeom geom = wv_calc_geom_main(node_id);
  if (!need_create && clip && ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(clip, awk_sel("superview")) != root) // 面板搬到别的窗口了：网页原样挪过去，不重新加载
    ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(root, awk_sel("addSubview:"), clip);

  if (need_create) {
    void *cfg = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(
      ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(g_awk.cls_WKWebViewConfig, g_awk.sel_alloc), g_awk.sel_init);
    if (cfg && g_awk.cls_WKWebsiteDataStore && awk_should_use_ephemeral_store()) {
      void *sel_np = awk_sel("nonPersistentDataStore");
      void *sel_set_ds = awk_sel("setWebsiteDataStore:");
      if (((signed char (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(
            g_awk.cls_WKWebsiteDataStore, awk_sel("respondsToSelector:"), sel_np) &&
          ((signed char (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(
            cfg, awk_sel("respondsToSelector:"), sel_set_ds)) {
        void *ds = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(g_awk.cls_WKWebsiteDataStore, sel_np);
        if (ds) ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(cfg, sel_set_ds, ds);
      }
    }
    void *ucc = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(
      ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(g_awk.cls_WKUserContentController, g_awk.sel_alloc), g_awk.sel_init);

    void *bridge_src = awk_nsstr(KUAW_BRIDGE_JS_WEBKIT);
    void *us_bridge = ((void *(*)(void *, void *, void *, long, signed char))g_awk.objc_msgSend_fn)(
      ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(g_awk.cls_WKUserScript, g_awk.sel_alloc),
      awk_sel("initWithSource:injectionTime:forMainFrameOnly:"), bridge_src, 0L, (signed char)0);
    if (us_bridge) {
      ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(ucc, awk_sel("addUserScript:"), us_bridge);
      ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(us_bridge, g_awk.sel_release);
    }
    if (init_js && init_js[0]) {
      void *us_custom = ((void *(*)(void *, void *, void *, long, signed char))g_awk.objc_msgSend_fn)(
        ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(g_awk.cls_WKUserScript, g_awk.sel_alloc),
        awk_sel("initWithSource:injectionTime:forMainFrameOnly:"), awk_nsstr(init_js), 0L, (signed char)1);
      if (us_custom) {
        ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(ucc, awk_sel("addUserScript:"), us_custom);
        ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(us_custom, g_awk.sel_release);
      }
    }

    void *target = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(
      ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(g_awk.cls_BridgeTarget, g_awk.sel_alloc), g_awk.sel_init);
    ((void (*)(void *, void *, void *, void *))g_awk.objc_msgSend_fn)(
      ucc, awk_sel("addScriptMessageHandler:name:"), target, awk_nsstr("kuaw"));
    ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(cfg, awk_sel("setUserContentController:"), ucc);

    WkRect init_r = {{0.0, 0.0}, {geom.box[2] > 1.f ? (double)geom.box[2] : 100.0, geom.box[3] > 1.f ? (double)geom.box[3] : 80.0}};
    clip = ((void *(*)(void *, void *, WkRect))g_awk.objc_msgSend_fn)(
      ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(g_awk.cls_ClipView, g_awk.sel_alloc),
      awk_sel("initWithFrame:"), init_r);
    if (ui->platform == KUAW_EXT_UI_MACOS) {
      void *sel_ctb = awk_sel("setClipsToBounds:");
      if (((signed char (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(clip, awk_sel("respondsToSelector:"), sel_ctb)) {
        ((void (*)(void *, void *, signed char))g_awk.objc_msgSend_fn)(clip, sel_ctb, 1);
      }
      ((void (*)(void *, void *, signed char))g_awk.objc_msgSend_fn)(clip, awk_sel("setWantsLayer:"), 1);
      void *layer = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(clip, awk_sel("layer"));
      if (layer) ((void (*)(void *, void *, signed char))g_awk.objc_msgSend_fn)(layer, awk_sel("setMasksToBounds:"), 1);
    } else {
      ((void (*)(void *, void *, signed char))g_awk.objc_msgSend_fn)(clip, awk_sel("setClipsToBounds:"), 1);
    }

    wk = ((void *(*)(void *, void *, WkRect, void *))g_awk.objc_msgSend_fn)(
      ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(g_awk.cls_WKWebView, g_awk.sel_alloc),
      awk_sel("initWithFrame:configuration:"), init_r, cfg);
    ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("setNavigationDelegate:"), target);
    if (ua && ua[0]) {
      ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("setCustomUserAgent:"), awk_nsstr(ua));
    }
    ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(clip, awk_sel("addSubview:"), wk);
    ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(root, awk_sel("addSubview:"), clip);

    ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(ucc, g_awk.sel_release);
    ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(cfg, g_awk.sel_release);

    int map_idx = -1;
    for (int i = 0; i < KUAW_WV_MAX; i++) {
      if (!g_apple_targets[i].target) {
        g_apple_targets[i].target = target;
        g_apple_targets[i].wk = wk;
        g_apple_targets[i].wv_id = wv_id;
        g_apple_targets[i].kvo_title = true;
        map_idx = i;
        break;
      }
    }
    if (map_idx >= 0) {
      ((void (*)(void *, void *, void *, void *, unsigned long, void *))g_awk.objc_msgSend_fn)(
        wk, awk_sel("addObserver:forKeyPath:options:context:"), target, awk_nsstr("title"), 1UL /* NSKeyValueObservingOptionNew */, NULL);
    }

    bool still_alive = false;
    wv_mu_lock(&g_wv_mu);
    s = wv_find_locked(wv_id);
    if (s) {
      still_alive = true;
      s->realized = true;
      s->native_clip = clip;
      s->native_wv = wk;
      s->native_aux = target;
    }
    wv_mu_unlock(&g_wv_mu);

    if (!still_alive) {
      if (map_idx >= 0 && g_apple_targets[map_idx].kvo_title) {
        ((void (*)(void *, void *, void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("removeObserver:forKeyPath:"), target, awk_nsstr("title"));
        memset(&g_apple_targets[map_idx], 0, sizeof g_apple_targets[map_idx]);
      }
      void *c_obj = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("configuration"));
      void *u_obj = c_obj ? ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(c_obj, awk_sel("userContentController")) : NULL;
      if (u_obj) ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(u_obj, awk_sel("removeScriptMessageHandlerForName:"), awk_nsstr("kuaw"));
      ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("setNavigationDelegate:"), NULL);
      ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(clip, awk_sel("removeFromSuperview"));
      ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(wk, g_awk.sel_release);
      ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(clip, g_awk.sel_release);
      ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(target, g_awk.sel_release);
      goto cleanup_strs;
    }
  }

  if (clip && wk) {
    awk_apply_geom_on_main(clip, wk, &geom);
    wv_mu_lock(&g_wv_mu);
    s = wv_find_locked(wv_id);
    if (s) {
      memcpy(s->box, geom.box, sizeof geom.box);
      memcpy(s->clip, geom.inter, sizeof geom.inter);
      s->visible = geom.visible;
      s->occluded = geom.occluded;
    }
    wv_mu_unlock(&g_wv_mu);
    if (do_nav) awk_nav_slot_on_main(wk, is_html, url, html, base_url);
  }

cleanup_strs:
  free(ua);
  free(init_js);
  free(url);
  free(html);
  free(base_url);
}
static void awk_realize_or_sync_slot_on_main(uint32_t wv_id) {
  KWin *was = wv_goto(wv_id);
  awk_realize_or_sync_slot_here(wv_id);
  g_kw = was;
}

typedef struct {
  void *clip;
  void *wk;
  void *target;
} AppleDestroyPack;

static void awk_destroy_handles_on_main(void *ud) {
  AppleDestroyPack *p = (AppleDestroyPack *)ud;
  if (!p) return;
  if (g_awk.ok) {
    bool had_kvo = false;
    for (int i = 0; i < KUAW_WV_MAX; i++) {
      if (g_apple_targets[i].target == p->target || g_apple_targets[i].wk == p->wk) {
        if (g_apple_targets[i].kvo_title) had_kvo = true;
        memset(&g_apple_targets[i], 0, sizeof g_apple_targets[i]);
      }
    }
    if (p->wk) {
      if (had_kvo && p->target) {
        ((void (*)(void *, void *, void *, void *))g_awk.objc_msgSend_fn)(
          p->wk, awk_sel("removeObserver:forKeyPath:"), p->target, awk_nsstr("title"));
      }
      ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(p->wk, awk_sel("stopLoading"));
      ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(p->wk, awk_sel("setNavigationDelegate:"), NULL);
      void *c_obj = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(p->wk, awk_sel("configuration"));
      void *u_obj = c_obj ? ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(c_obj, awk_sel("userContentController")) : NULL;
      if (u_obj) {
        ((void (*)(void *, void *, void *))g_awk.objc_msgSend_fn)(u_obj, awk_sel("removeScriptMessageHandlerForName:"), awk_nsstr("kuaw"));
      }
      ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(p->wk, awk_sel("removeFromSuperview"));
    }
    if (p->clip) {
      ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(p->clip, awk_sel("removeFromSuperview"));
    }
    if (p->wk) ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(p->wk, g_awk.sel_release);
    if (p->clip) ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(p->clip, g_awk.sel_release);
    if (p->target) ((void (*)(void *, void *))g_awk.objc_msgSend_fn)(p->target, g_awk.sel_release);
  }
  free(p);
}

static void awk_destroy_handles(const KuawExtUiBridge *ui, void *native_clip, void *native_wv, void *native_aux) {
  if (!native_clip && !native_wv && !native_aux) return;
  AppleDestroyPack *p = (AppleDestroyPack *)malloc(sizeof(AppleDestroyPack));
  if (!p) return;
  p->clip = native_clip;
  p->wk = native_wv;
  p->target = native_aux;
  if (ui && ui->run_on_main) ui->run_on_main(awk_destroy_handles_on_main, p);
  else free(p);
}

static void awk_eval_block_invoke(struct WkEvalBlock *blk, void *val_obj, void *err_obj) {
  WvWaitTask *t = blk ? blk->task : NULL;
  if (!t) return;
  if (err_obj) {
    void *ui_dict = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(err_obj, awk_sel("userInfo"));
    void *js_msg = ui_dict ? ((void *(*)(void *, void *, void *))g_awk.objc_msgSend_fn)(
      ui_dict, awk_sel("objectForKey:"), awk_nsstr("WKJavaScriptExceptionMessage")) : NULL;
    void *ed = js_msg ? js_msg : ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(err_obj, g_awk.sel_locDesc);
    wv_wait_complete(t, false, ed ? awk_cstr(ed) : "WKWebView JS 执行异常");
    return;
  }
  const char *s = val_obj ? awk_cstr(val_obj) : "null";
  if (!strncmp(s, KUAW_WV_ERR_PREFIX, KUAW_WV_ERR_PREFIX_LEN)) {
    wv_wait_complete(t, false, s + KUAW_WV_ERR_PREFIX_LEN);
  } else {
    wv_wait_complete(t, true, s[0] ? s : "null");
  }
}

static void awk_eval_on_main(void *ud) {
  WvWaitTask *t = (WvWaitTask *)ud;
  if (!t) return;
  void *wk = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(t->wv_id);
  if (s) wk = s->native_wv;
  wv_mu_unlock(&g_wv_mu);
  if (!wk) {
    awk_realize_or_sync_slot_on_main(t->wv_id);
    wv_mu_lock(&g_wv_mu);
    s = wv_find_locked(t->wv_id);
    if (s) wk = s->native_wv;
    wv_mu_unlock(&g_wv_mu);
  }
  if (!wk || !g_awk.ok) {
    wv_wait_complete(t, false, "WKWebView 尚未挂载到原生视图");
    return;
  }
  void *ns_js = awk_nsstr(t->in_text);
  struct WkEvalBlock blk = {g_awk.stack_block_isa, 0, 0, awk_eval_block_invoke, &KUAW_WK_BLOCK_DESC, t};
  ((void (*)(void *, void *, void *, void *))g_awk.objc_msgSend_fn)(
    wk, awk_sel("evaluateJavaScript:completionHandler:"), ns_js, &blk);
}

static void awk_inspect_on_main(void *ud) {
  WvWaitTask *t = (WvWaitTask *)ud;
  if (!t) return;
  awk_realize_or_sync_slot_on_main(t->wv_id);

  void *clip = NULL, *wk = NULL;
  uint32_t node_id = 0, load_count = 0;
  bool realized = false, visible = false, occluded = false, back = false, fwd = false;
  float box[4] = {0}, cl[4] = {0};
  char *url = NULL, *title = NULL;

  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(t->wv_id);
  if (s) {
    node_id = s->node_id;
    realized = s->realized;
    visible = s->visible;
    occluded = s->occluded;
    back = s->can_back;
    fwd = s->can_fwd;
    load_count = s->load_count;
    memcpy(box, s->box, sizeof box);
    memcpy(cl, s->clip, sizeof cl);
    clip = s->native_clip;
    wk = s->native_wv;
    url = wv_dup(s->url);
    title = wv_dup(s->title);
  }
  wv_mu_unlock(&g_wv_mu);

  if (!node_id) {
    free(url);
    free(title);
    wv_wait_complete(t, false, "WebView 实例不存在");
    return;
  }

  bool has_super = false, native_hidden = true;
  if (clip && wk && g_awk.ok) {
    void *sv = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(clip, awk_sel("superview"));
    has_super = sv != NULL;
    native_hidden = ((signed char (*)(void *, void *))g_awk.objc_msgSend_fn)(clip, awk_sel("isHidden")) != 0;
#if defined(__aarch64__)
    WkRect cf = ((WkRect (*)(void *, void *))g_awk.objc_msgSend_fn)(clip, awk_sel("frame"));
    cl[0] = (float)cf.origin.x;
    cl[1] = (float)cf.origin.y;
    cl[2] = (float)cf.size.w;
    cl[3] = (float)cf.size.h;
#elif defined(__x86_64__)
    if (g_awk.objc_msgSend_stret_fn) {
      WkRect cf = {{0, 0}, {0, 0}};
      ((void (*)(WkRect *, void *, void *))g_awk.objc_msgSend_stret_fn)(&cf, clip, awk_sel("frame"));
      cl[0] = (float)cf.origin.x;
      cl[1] = (float)cf.origin.y;
      cl[2] = (float)cf.size.w;
      cl[3] = (float)cf.size.h;
    }
#endif
    void *u_obj = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("URL"));
    void *abs_s = u_obj ? ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(u_obj, awk_sel("absoluteString")) : NULL;
    const char *live_u = awk_cstr(abs_s);
    if (live_u && live_u[0]) {
      free(url);
      url = wv_dup(live_u);
    }
    void *tit_s = ((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("title"));
    const char *live_t = awk_cstr(tit_s);
    if (live_t && live_t[0]) {
      free(title);
      title = wv_dup(live_t);
    }
    back = ((signed char (*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("canGoBack")) != 0;
    fwd = ((signed char (*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("canGoForward")) != 0;
    visible = has_super && !native_hidden && cl[2] > 0.5f && cl[3] > 0.5f;
  }

  WvStr j = {0};
  char buf[320];
  snprintf(buf, sizeof buf,
    "{\"id\":%u,\"nodeId\":%u,\"backend\":\"wkwebview\",\"realized\":%s,\"mounted\":%s,\"visible\":%s,\"occludedByModal\":%s,",
    t->wv_id, node_id, realized ? "true" : "false", has_super ? "true" : "false",
    visible ? "true" : "false", occluded ? "true" : "false");
  wvs_add(&j, buf);
  wvs_add_geom(&j, box, cl);
  wvs_add(&j, "\"url\":");
  wvs_add_json_str(&j, url ? url : "");
  wvs_add(&j, ",\"title\":");
  wvs_add_json_str(&j, title ? title : "");
  snprintf(buf, sizeof buf, ",\"canGoBack\":%s,\"canGoForward\":%s,\"loadCount\":%u}",
    back ? "true" : "false", fwd ? "true" : "false", load_count);
  wvs_add(&j, buf);
  free(url);
  free(title);
  wv_wait_complete(t, true, j.b ? j.b : "{}");
  wvs_free(&j);
}

typedef struct {
  uint32_t wv_id;
  int op;
} AppleSimpleCmd;

static void awk_simple_on_main(void *ud) {
  AppleSimpleCmd *c = (AppleSimpleCmd *)ud;
  if (!c) return;
  awk_realize_or_sync_slot_on_main(c->wv_id);
  void *wk = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(c->wv_id);
  if (s) wk = s->native_wv;
  wv_mu_unlock(&g_wv_mu);
  if (wk && g_awk.ok) {
    if (c->op == WV_CMD_RELOAD) (void)((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("reload"));
    else if (c->op == WV_CMD_BACK) (void)((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("goBack"));
    else if (c->op == WV_CMD_FORWARD) (void)((void *(*)(void *, void *))g_awk.objc_msgSend_fn)(wk, awk_sel("goForward"));
    else if (c->op == WV_CMD_DELIVER_QUEUE) awk_deliver_queued_on_main(c->wv_id, wk);
  }
  free(c);
}

static void awk_schedule_cmd(const KuawExtUiBridge *ui, uint32_t wv_id, int op) {
  if (!ui || !ui->run_on_main) return;
  AppleSimpleCmd *c = (AppleSimpleCmd *)malloc(sizeof(AppleSimpleCmd));
  if (!c) return;
  c->wv_id = wv_id;
  c->op = op;
  ui->run_on_main(awk_simple_on_main, c);
}

static void awk_sync_all(const KuawExtUiBridge *ui, const uint32_t *ids, const uint32_t *nodes, uint32_t count) {
  (void)nodes;
  if (ui && ui->is_main_thread && ui->is_main_thread()) {
    for (uint32_t i = 0; i < count; i++) awk_realize_or_sync_slot_on_main(ids[i]);
  } else {
    for (uint32_t i = 0; i < count; i++) awk_schedule_cmd(ui, ids[i], WV_CMD_SYNC_OR_NAV);
  }
}

static const WvBackendOps WV_APPLE_OPS = {
  "wkwebview",
  apple_wk_load,
  awk_schedule_cmd,
  awk_sync_all,
  awk_destroy_handles,
  awk_eval_on_main,
  awk_inspect_on_main,
};
#endif // __APPLE__
