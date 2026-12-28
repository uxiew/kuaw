// Linux 系统原生 WebKitGTK 6.0 后端：
// 纯 dlopen libwebkitgtk-6.0.so.4（或 .so）动态挂载至 GTK4 GtkFixed（0 非 glibc ELF 导入）；
// 同时订阅 notify::title 与 load-changed，保证常规导航与 SPA 动态标题更新均实时派发 @title-change。
#pragma once
#include "webview_internal.h"

#if defined(__linux__) && !defined(__ANDROID__)
typedef struct {
  bool tried, ok;
  void *lib;
  void *(*web_view_new)(void);
  void *(*get_ucm)(void *wv);
  void *(*user_script_new)(const char *src, int frames, int time, const char *const *allow, const char *const *block);
  void (*user_script_unref)(void *us);
  void (*ucm_add_script)(void *ucm, void *us);
  int (*ucm_reg_handler)(void *ucm, const char *name, const char *world);
  void (*load_uri)(void *wv, const char *uri);
  void (*load_html)(void *wv, const char *html, const char *base_uri);
  void (*reload)(void *wv);
  int (*can_go_back)(void *wv);
  void (*go_back)(void *wv);
  int (*can_go_forward)(void *wv);
  void (*go_forward)(void *wv);
  const char *(*get_uri)(void *wv);
  const char *(*get_title)(void *wv);
  void *(*get_settings)(void *wv);
  void (*set_user_agent)(void *settings, const char *ua);
  void (*eval_js)(void *wv, const char *js, ptrdiff_t len, const char *world, const char *uri, void *cancel, GAsyncReadyCallback cb, void *ud);
  void *(*eval_js_finish)(void *wv, void *res, void **err);
  char *(*jsc_to_string)(void *jsc_val);
  void (*fixed_remove)(void *fixed, void *widget);
  void *(*get_parent)(void *widget);
  void *(*object_ref)(void *);
  void (*object_unref)(void *);
} LinuxWkApi;

static LinuxWkApi g_lwk;

static bool lx_wk_load(uint32_t platform) {
  (void)platform;
  wv_ensure_lock();
  wv_mu_lock(&g_wv_load_mu);
  if (g_lwk.tried) {
    bool ok = g_lwk.ok;
    wv_mu_unlock(&g_wv_load_mu);
    return ok;
  }
  g_lwk.tried = true;
  const char *names[2] = {"libwebkitgtk-6.0.so.4", "libwebkitgtk-6.0.so"};
  for (int i = 0; i < 2 && !g_lwk.lib; i++) g_lwk.lib = dlopen(names[i], RTLD_LAZY | RTLD_GLOBAL);
  if (!g_lwk.lib) {
    wv_mu_unlock(&g_wv_load_mu);
    return false;
  }
  g_lwk.web_view_new = (void *(*)(void))dlsym(g_lwk.lib, "webkit_web_view_new");
  g_lwk.get_ucm = (void *(*)(void *))dlsym(g_lwk.lib, "webkit_web_view_get_user_content_manager");
  g_lwk.user_script_new = (void *(*)(const char *, int, int, const char *const *, const char *const *))dlsym(g_lwk.lib, "webkit_user_script_new");
  g_lwk.user_script_unref = (void (*)(void *))dlsym(g_lwk.lib, "webkit_user_script_unref");
  g_lwk.ucm_add_script = (void (*)(void *, void *))dlsym(g_lwk.lib, "webkit_user_content_manager_add_script");
  g_lwk.ucm_reg_handler = (int (*)(void *, const char *, const char *))dlsym(g_lwk.lib, "webkit_user_content_manager_register_script_message_handler");
  g_lwk.load_uri = (void (*)(void *, const char *))dlsym(g_lwk.lib, "webkit_web_view_load_uri");
  g_lwk.load_html = (void (*)(void *, const char *, const char *))dlsym(g_lwk.lib, "webkit_web_view_load_html");
  g_lwk.reload = (void (*)(void *))dlsym(g_lwk.lib, "webkit_web_view_reload");
  g_lwk.can_go_back = (int (*)(void *))dlsym(g_lwk.lib, "webkit_web_view_can_go_back");
  g_lwk.go_back = (void (*)(void *))dlsym(g_lwk.lib, "webkit_web_view_go_back");
  g_lwk.can_go_forward = (int (*)(void *))dlsym(g_lwk.lib, "webkit_web_view_can_go_forward");
  g_lwk.go_forward = (void (*)(void *))dlsym(g_lwk.lib, "webkit_web_view_go_forward");
  g_lwk.get_uri = (const char *(*)(void *))dlsym(g_lwk.lib, "webkit_web_view_get_uri");
  g_lwk.get_title = (const char *(*)(void *))dlsym(g_lwk.lib, "webkit_web_view_get_title");
  g_lwk.get_settings = (void *(*)(void *))dlsym(g_lwk.lib, "webkit_web_view_get_settings");
  g_lwk.set_user_agent = (void (*)(void *, const char *))dlsym(g_lwk.lib, "webkit_settings_set_user_agent");
  g_lwk.eval_js = (void (*)(void *, const char *, ptrdiff_t, const char *, const char *, void *, GAsyncReadyCallback, void *))dlsym(g_lwk.lib, "webkit_web_view_evaluate_javascript");
  g_lwk.eval_js_finish = (void *(*)(void *, void *, void **))dlsym(g_lwk.lib, "webkit_web_view_evaluate_javascript_finish");
  g_lwk.jsc_to_string = (char *(*)(void *))dlsym(RTLD_DEFAULT, "jsc_value_to_string");
  g_lwk.fixed_remove = (void (*)(void *, void *))dlsym(RTLD_DEFAULT, "gtk_fixed_remove");
  g_lwk.get_parent = (void *(*)(void *))dlsym(RTLD_DEFAULT, "gtk_widget_get_parent");
  g_lwk.object_ref = (void *(*)(void *))dlsym(RTLD_DEFAULT, "g_object_ref");
  g_lwk.object_unref = (void (*)(void *))dlsym(RTLD_DEFAULT, "g_object_unref");
  g_lwk.ok = g_lwk.web_view_new && g_lwk.get_ucm && g_lwk.user_script_new && g_lwk.ucm_add_script &&
             g_lwk.ucm_reg_handler && g_lwk.load_uri && g_lwk.load_html && g_lwk.reload &&
             g_lwk.eval_js && g_lwk.eval_js_finish && g_lwk.jsc_to_string;
  wv_mu_unlock(&g_wv_load_mu);
  return g_lwk.ok;
}

static void lwk_deliver_queued_on_main(uint32_t wv_id, void *wk);

static void lwk_on_script_msg(void *ucm, void *jsc_val, void *ud) {
  (void)ucm;
  uint32_t wv_id = (uint32_t)(uintptr_t)ud;
  if (!wv_id || !jsc_val || !g_lwk.jsc_to_string) return;
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  Gtk4Api *G = ui && ui->get_aux_api ? (Gtk4Api *)ui->get_aux_api() : NULL;
  char *str = g_lwk.jsc_to_string(jsc_val);
  uint32_t node_id = 0;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) node_id = s->node_id;
  wv_mu_unlock(&g_wv_mu);
  if (node_id && str) wv_emit_message(wv_id, node_id, str);
  if (str && G && G->g_free) G->g_free(str);
}

static void lwk_on_title_notify(void *wk, void *pspec, void *ud) {
  (void)pspec;
  uint32_t wv_id = (uint32_t)(uintptr_t)ud;
  if (!wv_id || !wk) return;
  const char *t = g_lwk.get_title ? g_lwk.get_title(wk) : "";
  const char *u = g_lwk.get_uri ? g_lwk.get_uri(wk) : "";
  uint32_t node_id = 0;
  bool changed = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    node_id = s->node_id;
    if (u && u[0]) wv_replace_str(&s->url, u);
    changed = (t && t[0]) && (!s->title || strcmp(s->title, t) != 0);
    if (t) wv_replace_str(&s->title, t);
  }
  wv_mu_unlock(&g_wv_mu);
  if (node_id && changed) wv_emit_title(wv_id, node_id, t, u ? u : "");
}

static void lwk_on_load_changed(void *wk, int load_event, void *ud) {
  if (load_event != 3 /* WEBKIT_LOAD_FINISHED */) return;
  uint32_t wv_id = (uint32_t)(uintptr_t)ud;
  const char *u = g_lwk.get_uri ? g_lwk.get_uri(wk) : "";
  const char *t = g_lwk.get_title ? g_lwk.get_title(wk) : "";
  bool back = g_lwk.can_go_back && g_lwk.can_go_back(wk);
  bool fwd = g_lwk.can_go_forward && g_lwk.can_go_forward(wk);
  uint32_t node_id = 0;
  bool title_changed = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    node_id = s->node_id;
    if (u && u[0]) wv_replace_str(&s->url, u);
    title_changed = (t && t[0]) && (!s->title || strcmp(s->title, t) != 0);
    if (t && t[0]) wv_replace_str(&s->title, t);
    s->can_back = back;
    s->can_fwd = fwd;
    s->loaded = true;
    s->load_count++;
  }
  wv_mu_unlock(&g_wv_mu);
  lwk_deliver_queued_on_main(wv_id, wk);
  if (node_id) {
    if (title_changed) wv_emit_title(wv_id, node_id, t, u ? u : "");
    wv_emit_load(wv_id, node_id, u ? u : "", t ? t : "", back, fwd);
  }
}

static int lwk_on_load_failed(void *wk, int load_event, const char *uri, void *gerr, void *ud) {
  (void)wk; (void)load_event;
  uint32_t wv_id = (uint32_t)(uintptr_t)ud;
  typedef struct { uint32_t dom; int code; const char *msg; } LwGErr;
  const LwGErr *e = (const LwGErr *)gerr;
  uint32_t node_id = 0;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) node_id = s->node_id;
  wv_mu_unlock(&g_wv_mu);
  if (node_id) wv_emit_error(wv_id, node_id, uri ? uri : "", (e && e->msg) ? e->msg : "WebKitGTK 导航失败");
  return 0;
}

static void lwk_noop_eval_cb(void *src, void *res, void *ud) {
  (void)ud;
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  Gtk4Api *G = ui && ui->get_aux_api ? (Gtk4Api *)ui->get_aux_api() : NULL;
  void *err = NULL;
  void *val = g_lwk.eval_js_finish(src, res, &err);
  if (val && G && G->g_object_unref) G->g_object_unref(val);
}

static void lwk_deliver_queued_on_main(uint32_t wv_id, void *wk) {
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
      g_lwk.eval_js(wk, js, -1, NULL, NULL, NULL, lwk_noop_eval_cb, NULL);
      free(js);
    }
    free(items[i]);
  }
}

static void lwk_sync_slot_here(uint32_t wv_id) {
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  Gtk4Api *G = (ui && ui->get_aux_api) ? (Gtk4Api *)ui->get_aux_api() : NULL;
  void *fixed = (ui && ui->get_root_view) ? ui->get_root_view() : NULL;
  if (!G || !fixed || !lx_wk_load(KUAW_EXT_UI_LINUX)) return;

  uint32_t node_id = 0;
  void *wk = NULL;
  bool need_create = false, do_nav = false, is_html = false;
  char *ua = NULL, *init_js = NULL, *url = NULL, *html = NULL, *base_url = NULL;

  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    node_id = s->node_id;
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
  if (!node_id) goto out;

  if (need_create) {
    wk = g_lwk.web_view_new();
    if (wk) {
      void *ucm = g_lwk.get_ucm(wk);
      if (ucm) {
        void *us = g_lwk.user_script_new(KUAW_BRIDGE_JS_WEBKIT, 0, 0, NULL, NULL);
        if (us) {
          g_lwk.ucm_add_script(ucm, us);
          if (g_lwk.user_script_unref) g_lwk.user_script_unref(us);
        }
        if (init_js && init_js[0]) {
          void *us2 = g_lwk.user_script_new(init_js, 1, 0, NULL, NULL);
          if (us2) {
            g_lwk.ucm_add_script(ucm, us2);
            if (g_lwk.user_script_unref) g_lwk.user_script_unref(us2);
          }
        }
        g_lwk.ucm_reg_handler(ucm, "kuaw", NULL);
        G->g_signal_connect_data(ucm, "script-message-received::kuaw", (GCallback)lwk_on_script_msg, (void *)(uintptr_t)wv_id, NULL, 0);
      }
      if (ua && ua[0] && g_lwk.get_settings && g_lwk.set_user_agent) {
        void *st = g_lwk.get_settings(wk);
        if (st) g_lwk.set_user_agent(st, ua);
      }
      G->g_signal_connect_data(wk, "notify::title", (GCallback)lwk_on_title_notify, (void *)(uintptr_t)wv_id, NULL, 0);
      G->g_signal_connect_data(wk, "load-changed", (GCallback)lwk_on_load_changed, (void *)(uintptr_t)wv_id, NULL, 0);
      G->g_signal_connect_data(wk, "load-failed", (GCallback)lwk_on_load_failed, (void *)(uintptr_t)wv_id, NULL, 0);
      G->gtk_fixed_put(fixed, wk, 0.0, 0.0);

      wv_mu_lock(&g_wv_mu);
      s = wv_find_locked(wv_id);
      if (s) {
        s->native_wv = wk;
        s->realized = true;
      }
      wv_mu_unlock(&g_wv_mu);
    }
  }

  WvGeom geom = wv_calc_geom_main(node_id);
  void *held = wk && g_lwk.get_parent ? g_lwk.get_parent(wk) : fixed;
  if (wk && held && held != fixed && g_lwk.fixed_remove && g_lwk.object_ref && g_lwk.object_unref) { // 面板搬到别的窗口了：网页原样挪过去，不重新加载
    g_lwk.object_ref(wk); // 摘下来那一刻没人拿着它，不多留一份引用就被销毁了
    g_lwk.fixed_remove(held, wk);
    G->gtk_fixed_put(fixed, wk, 0.0, 0.0);
    g_lwk.object_unref(wk);
  }
  if (wk) {
    if (!geom.visible) {
      G->gtk_widget_set_visible(wk, 0);
    } else {
      G->gtk_widget_set_size_request(wk, (int)ceilf(geom.inter[2]), (int)ceilf(geom.inter[3]));
      G->gtk_fixed_move(fixed, wk, (double)geom.inter[0], (double)geom.inter[1]);
      G->gtk_widget_set_visible(wk, 1);
    }
    wv_mu_lock(&g_wv_mu);
    s = wv_find_locked(wv_id);
    if (s) {
      memcpy(s->box, geom.box, sizeof geom.box);
      memcpy(s->clip, geom.inter, sizeof geom.inter);
      s->visible = geom.visible;
      s->occluded = geom.occluded;
    }
    wv_mu_unlock(&g_wv_mu);

    if (do_nav) {
      if (is_html) g_lwk.load_html(wk, html ? html : "", (base_url && base_url[0]) ? base_url : NULL);
      else if (url && url[0]) g_lwk.load_uri(wk, url);
    }
  }

out:
  free(ua);
  free(init_js);
  free(url);
  free(html);
  free(base_url);
}
static void lwk_sync_slot_on_main(uint32_t wv_id) {
  KWin *was = wv_goto(wv_id);
  lwk_sync_slot_here(wv_id);
  g_kw = was;
}

static void lwk_destroy_on_main(void *wk) {
  if (!wk) return;
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  Gtk4Api *G = (ui && ui->get_aux_api) ? (Gtk4Api *)ui->get_aux_api() : NULL;
  void *fixed = g_lwk.get_parent ? g_lwk.get_parent(wk) : (ui && ui->get_root_view) ? ui->get_root_view() : NULL;
  if (fixed && g_lwk.fixed_remove) g_lwk.fixed_remove(fixed, wk);
  else if (G && G->gtk_widget_unparent) G->gtk_widget_unparent(wk);
}

static void lwk_destroy_handles(const KuawExtUiBridge *ui, void *native_clip, void *native_wv, void *native_aux) {
  (void)native_clip;
  (void)native_aux;
  if (native_wv && ui && ui->run_on_main) ui->run_on_main(lwk_destroy_on_main, native_wv);
}

static void lwk_eval_done_cb(void *src, void *res, void *ud) {
  WvWaitTask *t = (WvWaitTask *)ud;
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  Gtk4Api *G = (ui && ui->get_aux_api) ? (Gtk4Api *)ui->get_aux_api() : NULL;
  typedef struct { uint32_t dom; int code; const char *msg; } LwGErr;
  void *err = NULL;
  void *val = g_lwk.eval_js_finish(src, res, &err);
  if (err || !val) {
    const LwGErr *ge = (const LwGErr *)err;
    wv_wait_complete(t, false, (ge && ge->msg) ? ge->msg : "WebKitGTK JS 执行失败");
    return;
  }
  char *str = g_lwk.jsc_to_string(val);
  if (G && G->g_object_unref) G->g_object_unref(val);
  const char *s = str ? str : "null";
  if (!strncmp(s, KUAW_WV_ERR_PREFIX, KUAW_WV_ERR_PREFIX_LEN)) wv_wait_complete(t, false, s + KUAW_WV_ERR_PREFIX_LEN);
  else wv_wait_complete(t, true, s[0] ? s : "null");
  if (str && G && G->g_free) G->g_free(str);
}

static void lwk_eval_on_main(void *ud) {
  WvWaitTask *t = (WvWaitTask *)ud;
  if (!t) return;
  lwk_sync_slot_on_main(t->wv_id);
  void *wk = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(t->wv_id);
  if (s) wk = s->native_wv;
  wv_mu_unlock(&g_wv_mu);
  if (!wk || !g_lwk.ok) {
    wv_wait_complete(t, false, "WebKitGTK 尚未挂载");
    return;
  }
  g_lwk.eval_js(wk, t->in_text, -1, NULL, NULL, NULL, lwk_eval_done_cb, t);
}

typedef struct {
  uint32_t wv_id;
  int op;
} LinuxSimpleCmd;

static void lwk_simple_on_main(void *ud) {
  LinuxSimpleCmd *c = (LinuxSimpleCmd *)ud;
  if (!c) return;
  lwk_sync_slot_on_main(c->wv_id);
  void *wk = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(c->wv_id);
  if (s) wk = s->native_wv;
  wv_mu_unlock(&g_wv_mu);
  if (wk && g_lwk.ok) {
    if (c->op == WV_CMD_RELOAD) g_lwk.reload(wk);
    else if (c->op == WV_CMD_BACK && g_lwk.go_back) g_lwk.go_back(wk);
    else if (c->op == WV_CMD_FORWARD && g_lwk.go_forward) g_lwk.go_forward(wk);
    else if (c->op == WV_CMD_DELIVER_QUEUE) lwk_deliver_queued_on_main(c->wv_id, wk);
  }
  free(c);
}

static void lwk_schedule_cmd(const KuawExtUiBridge *ui, uint32_t wv_id, int op) {
  if (!ui || !ui->run_on_main) return;
  LinuxSimpleCmd *c = (LinuxSimpleCmd *)malloc(sizeof(LinuxSimpleCmd));
  if (!c) return;
  c->wv_id = wv_id;
  c->op = op;
  ui->run_on_main(lwk_simple_on_main, c);
}

static void lwk_sync_all(const KuawExtUiBridge *ui, const uint32_t *ids, const uint32_t *nodes, uint32_t count) {
  (void)nodes;
  if (ui && ui->is_main_thread && ui->is_main_thread()) {
    for (uint32_t i = 0; i < count; i++) lwk_sync_slot_on_main(ids[i]);
  } else {
    for (uint32_t i = 0; i < count; i++) lwk_schedule_cmd(ui, ids[i], WV_CMD_SYNC_OR_NAV);
  }
}

static const WvBackendOps WV_LINUX_OPS = {
  "webkitgtk",
  lx_wk_load,
  lwk_schedule_cmd,
  lwk_sync_all,
  lwk_destroy_handles,
  lwk_eval_on_main,
  NULL,
};
#endif // __linux__ && !__ANDROID__
