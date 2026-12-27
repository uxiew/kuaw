// 官方可选系统原生 WebView 逃生舱扩展 ext-webview（kuaw_ext_v1）：
// - 默认不编译、不链接（默认应用与 kuaw-stub-* 体积 +0 B，0 新增微内核指令）；仅在 --ext webview 时按需挂载；
// - 通过 WvBackendOps 虚表将顶层生命周期/ABI 协议路由与各 OS 原生后端（webview_apple / webview_win32 / webview_linux / webview_headless）彻底解耦。
#include "webview_internal.h"
#if defined(__APPLE__)
#include "webview_apple.h"
#elif defined(_WIN32)
#include "webview_win32.h"
#elif defined(__linux__) && !defined(__ANDROID__) && !defined(KUAW_MOBILE_HOST)
#include "webview_linux.h"
#endif
#if defined(__ANDROID__) || defined(KUAW_MOBILE_HOST) || defined(KUAW_TEST)
#include "webview_android.h"
#endif
#include "webview_headless.h"

static const char *wv_platform_name(uint32_t p) {
  switch (p) {
  case KUAW_EXT_UI_MACOS: return "macos";
  case KUAW_EXT_UI_WINDOWS: return "windows";
  case KUAW_EXT_UI_LINUX: return "linux";
  case KUAW_EXT_UI_IOS: return "ios";
  case KUAW_EXT_UI_ANDROID: return "android";
  default: return "headless";
  }
}

static const WvBackendOps *wv_select_backend(uint32_t plat) {
#if defined(__APPLE__)
  if (plat == KUAW_EXT_UI_MACOS || plat == KUAW_EXT_UI_IOS) return &WV_APPLE_OPS;
#elif defined(_WIN32)
  if (plat == KUAW_EXT_UI_WINDOWS) return &WV_WIN32_OPS;
#elif defined(__linux__) && !defined(__ANDROID__) && !defined(KUAW_MOBILE_HOST)
  if (plat == KUAW_EXT_UI_LINUX) return &WV_LINUX_OPS;
#endif
#if defined(__ANDROID__) || defined(KUAW_MOBILE_HOST) || defined(KUAW_TEST)
  if (plat == KUAW_EXT_UI_ANDROID) return &WV_ANDROID_OPS;
#endif
  if (plat == KUAW_EXT_UI_HEADLESS) return &WV_HEADLESS_OPS;
  return NULL;
}

static const char *wv_backend_info(uint32_t p, bool *native_avail) {
  const WvBackendOps *ops = wv_select_backend(p);
  if (!ops) {
    *native_avail = false;
    return "unavailable";
  }
  *native_avail = ops->is_available ? ops->is_available(p) : false;
  return ops->name;
}

static void wv_destroy_slot_by_id(uint32_t wv_id) {
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  uint32_t plat = ui ? ui->platform : KUAW_EXT_UI_HEADLESS;
  void *n_clip = NULL, *n_wv = NULL, *n_aux = NULL;
  bool found = false;

  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    found = true;
    n_clip = s->native_clip;
    n_wv = s->native_wv;
    n_aux = s->native_aux;
    wv_free_fields_locked(s);
  }
  wv_mu_unlock(&g_wv_mu);
  if (!found) return;

  const WvBackendOps *ops = wv_select_backend(plat);
  if (ops && ops->destroy_handles) {
    ops->destroy_handles(ui, n_clip, n_wv, n_aux);
  }
}

static void wv_on_ui_sync(void) {
  if (!g_wv_lock_ready || g_wv_shutting_down) return;
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  uint32_t plat = ui ? ui->platform : KUAW_EXT_UI_HEADLESS;

  uint32_t ids[KUAW_WV_MAX];
  uint32_t nodes[KUAW_WV_MAX];
  uint32_t cnt = 0;
  wv_mu_lock(&g_wv_mu);
  for (int i = 0; i < KUAW_WV_MAX; i++) {
    if (g_wvs[i].used) {
      ids[cnt] = g_wvs[i].id;
      nodes[cnt] = g_wvs[i].node_id;
      cnt++;
    }
  }
  wv_mu_unlock(&g_wv_mu);
  if (!cnt) return;

  const WvBackendOps *ops = wv_select_backend(plat);
  if (ops && ops->sync_all) ops->sync_all(ui, ids, nodes, cnt);
}

static void wv_on_node_drop(uint32_t node_id) {
  if (!node_id || !g_wv_lock_ready) return;
  uint32_t drop_ids[KUAW_WV_MAX];
  uint32_t cnt = 0;
  wv_mu_lock(&g_wv_mu);
  for (int i = 0; i < KUAW_WV_MAX; i++) {
    if (g_wvs[i].used && g_wvs[i].node_id == node_id) {
      drop_ids[cnt++] = g_wvs[i].id;
    }
  }
  wv_mu_unlock(&g_wv_mu);
  for (uint32_t i = 0; i < cnt; i++) wv_destroy_slot_by_id(drop_ids[i]);
}

static bool wv_parse_id_line(KuawExtCall *call, uint32_t *id_out, const char **rest_out, size_t *rest_len_out, KuawExtResult *res) {
  const char *t = call->text ? call->text : "";
  size_t tl = call->text_len;
  const char *nl = (const char *)memchr(t, '\n', tl);
  size_t l1 = nl ? (size_t)(nl - t) : tl;
  if (!l1 || l1 > 20) {
    kuaw_ext_err(res, call->host, "缺少有效的 WebView 实例 ID");
    return false;
  }
  char ib[24];
  memcpy(ib, t, l1);
  ib[l1] = 0;
  uint32_t id = (uint32_t)strtoul(ib, NULL, 10);
  if (!id) {
    kuaw_ext_err(res, call->host, "WebView 实例 ID 非法");
    return false;
  }
  *id_out = id;
  if (rest_out) *rest_out = nl ? (nl + 1) : (t + tl);
  if (rest_len_out) *rest_len_out = nl ? (tl - l1 - 1u) : 0u;
  return true;
}

static void wv_method_info(KuawExtCall *call, KuawExtResult *res) {
  wv_ensure_lock();
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  uint32_t plat = ui ? ui->platform : KUAW_EXT_UI_HEADLESS;
  bool nat = false;
  const char *backend = wv_backend_info(plat, &nat);
  uint32_t active = 0;
  wv_mu_lock(&g_wv_mu);
  for (int i = 0; i < KUAW_WV_MAX; i++) if (g_wvs[i].used) active++;
  wv_mu_unlock(&g_wv_mu);
  char buf[256];
  snprintf(buf, sizeof buf, "{\"backend\":\"%s\",\"nativeAvailable\":%s,\"platform\":\"%s\",\"instances\":%u}",
           backend, nat ? "true" : "false", wv_platform_name(plat), active);
  kuaw_ext_ok_cstr(res, call->host, buf);
}

static void wv_method_create(KuawExtCall *call, KuawExtResult *res) {
  wv_ensure_lock();
  const char *t = call->text ? call->text : "";
  const char *end = t + call->text_len;
  const char *nl1 = (const char *)memchr(t, '\n', (size_t)(end - t));
  const char *l1_end = nl1 ? nl1 : end;
  const char *tab = (const char *)memchr(t, '\t', (size_t)(l1_end - t));
  size_t id_len = tab ? (size_t)(tab - t) : (size_t)(l1_end - t);
  if (!id_len || id_len > 20) {
    kuaw_ext_err(res, call->host, "WebView create 缺少宿主节点 ID");
    return;
  }
  char nb[24];
  memcpy(nb, t, id_len);
  nb[id_len] = 0;
  uint32_t node_id = (uint32_t)strtoul(nb, NULL, 10);
  if (!node_id || node_id == 1u) {
    kuaw_ext_err(res, call->host, "WebView 必须挂载在具体子容器节点上（nodeId > 1）");
    return;
  }
  char *ua = tab ? wv_dup_n(tab + 1, (size_t)(l1_end - (tab + 1))) : wv_dup("");
  const char *l2 = nl1 ? nl1 + 1 : end;
  const char *nl2 = (l2 < end) ? (const char *)memchr(l2, '\n', (size_t)(end - l2)) : NULL;
  const char *l2_end = nl2 ? nl2 : end;
  char *url = wv_dup_n(l2, (size_t)(l2_end - l2));

  const char *l3 = nl2 ? nl2 + 1 : end;
  const char *nl3 = (l3 < end) ? (const char *)memchr(l3, '\n', (size_t)(end - l3)) : NULL;
  const char *l3_end = nl3 ? nl3 : end;
  char *base_url = wv_dup_n(l3, (size_t)(l3_end - l3));

  const char *l4 = nl3 ? nl3 + 1 : end;
  char *init_js = wv_dup_n(l4, (size_t)(end - l4));
  bool has_html = call->input && call->input_len > 0;
  char *html = has_html ? wv_dup_n((const char *)call->input, call->input_len) : wv_dup("");

  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  uint32_t plat = ui ? ui->platform : KUAW_EXT_UI_HEADLESS;
  const WvBackendOps *ops = wv_select_backend(plat);
  if (!ops || (ops->is_available && !ops->is_available(plat))) {
    free(ua); free(url); free(base_url); free(init_js); free(html);
    kuaw_ext_err(res, call->host, "当前系统缺少原生 WebView 运行时组件");
    return;
  }

  uint32_t stale_id = 0;
  wv_mu_lock(&g_wv_mu);
  for (int i = 0; i < KUAW_WV_MAX; i++) {
    if (g_wvs[i].used && g_wvs[i].node_id == node_id) {
      stale_id = g_wvs[i].id;
      break;
    }
  }
  wv_mu_unlock(&g_wv_mu);
  if (stale_id) wv_destroy_slot_by_id(stale_id);

  uint32_t new_id = 0;
  bool has_initial_nav = has_html || (url && url[0]);
  wv_mu_lock(&g_wv_mu);
  for (int i = 0; i < KUAW_WV_MAX; i++) {
    if (!g_wvs[i].used) {
      WvSlot *s = &g_wvs[i];
      memset(s, 0, sizeof *s);
      s->used = true;
      s->id = g_wv_next_id++;
      if (!s->id) s->id = g_wv_next_id++;
      s->node_id = node_id;
      s->user_agent = ua;
      s->url = url;
      s->base_url = base_url;
      s->init_script = init_js;
      s->html = html;
      s->title = wv_dup("");
      s->hist_idx = -1;
      s->pending_is_html = has_html;
      s->pending_nav = has_initial_nav;
      new_id = s->id;
      break;
    }
  }
  wv_mu_unlock(&g_wv_mu);

  if (!new_id) {
    free(ua); free(url); free(base_url); free(init_js); free(html);
    kuaw_ext_err(res, call->host, "活跃 WebView 实例数已达上限 (32)");
    return;
  }

  if (ops->schedule_cmd) {
    ops->schedule_cmd(ui, new_id, WV_CMD_SYNC_OR_NAV);
  } else if (has_initial_nav) {
    hl_load_content(new_id, has_html, url, html, base_url, true);
  } else {
    wv_mu_lock(&g_wv_mu);
    WvSlot *s = wv_find_locked(new_id);
    if (s) s->realized = true;
    wv_mu_unlock(&g_wv_mu);
  }

  char out[24];
  snprintf(out, sizeof out, "%u", new_id);
  kuaw_ext_ok_cstr(res, call->host, out);
}

static void wv_method_destroy(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  if (!wv_parse_id_line(call, &id, NULL, NULL, res)) return;
  bool had = false;
  wv_mu_lock(&g_wv_mu);
  had = wv_find_locked(id) != NULL;
  wv_mu_unlock(&g_wv_mu);
  if (had) wv_destroy_slot_by_id(id);
  kuaw_ext_ok_cstr(res, call->host, had ? "1" : "0");
}

static void wv_method_navigate(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  const char *rest = NULL;
  size_t rlen = 0;
  if (!wv_parse_id_line(call, &id, &rest, &rlen, res)) return;
  char *u = wv_dup_n(rest, rlen);
  if (!u || !u[0]) {
    free(u);
    kuaw_ext_err(res, call->host, "navigate 需要非空 URL");
    return;
  }
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  uint32_t plat = ui ? ui->platform : KUAW_EXT_UI_HEADLESS;
  const WvBackendOps *ops = wv_select_backend(plat);

  bool ok = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s) {
    ok = true;
    wv_replace_str(&s->url, u);
    s->pending_is_html = false;
    s->pending_nav = true;
    s->loaded = false;
  }
  wv_mu_unlock(&g_wv_mu);
  if (!ok) {
    free(u);
    kuaw_ext_err(res, call->host, "WebView 实例不存在");
    return;
  }

  if (ops && ops->schedule_cmd) ops->schedule_cmd(ui, id, WV_CMD_SYNC_OR_NAV);
  else hl_load_content(id, false, u, NULL, NULL, true);

  free(u);
  kuaw_ext_ok_cstr(res, call->host, "1");
}

static void wv_method_set_html(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  const char *rest = NULL;
  size_t rlen = 0;
  if (!wv_parse_id_line(call, &id, &rest, &rlen, res)) return;
  const char *nl = (const char *)memchr(rest, '\n', rlen);
  char *base_url = nl ? wv_dup_n(rest, (size_t)(nl - rest)) : wv_dup_n(rest, rlen);
  char *html = (call->input && call->input_len > 0)
    ? wv_dup_n((const char *)call->input, call->input_len)
    : (nl ? wv_dup_n(nl + 1, rlen - (size_t)(nl - rest) - 1u) : wv_dup(""));

  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  uint32_t plat = ui ? ui->platform : KUAW_EXT_UI_HEADLESS;
  const WvBackendOps *ops = wv_select_backend(plat);

  bool ok = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s) {
    ok = true;
    wv_replace_str(&s->html, html ? html : "");
    wv_replace_str(&s->base_url, base_url ? base_url : "");
    s->pending_is_html = true;
    s->pending_nav = true;
    s->loaded = false;
  }
  wv_mu_unlock(&g_wv_mu);
  if (!ok) {
    free(base_url);
    free(html);
    kuaw_ext_err(res, call->host, "WebView 实例不存在");
    return;
  }

  if (ops && ops->schedule_cmd) ops->schedule_cmd(ui, id, WV_CMD_SYNC_OR_NAV);
  else hl_load_content(id, true, NULL, html, base_url, true);

  free(base_url);
  free(html);
  kuaw_ext_ok_cstr(res, call->host, "1");
}

static void wv_wait_and_respond(WvWaitTask *t, uint32_t timeout_ms, KuawExtCall *call, KuawExtResult *res) {
  wv_mu_lock(&t->mu);
  if (!t->done && !g_wv_shutting_down) {
    (void)wv_cv_wait_ms(&t->cv, &t->mu, timeout_ms);
  }
  bool done = t->done;
  bool ok = t->ok;
  char *out = done ? wv_dup(t->out_text ? t->out_text : "") : NULL;
  wv_mu_unlock(&t->mu);
  wv_wait_release(t);
  if (!done) {
    free(out);
    kuaw_ext_err(res, call->host, "WebView 主线程操作超时");
    return;
  }
  if (!ok) kuaw_ext_err(res, call->host, (out && out[0]) ? out : "WebView 执行错误");
  else kuaw_ext_ok_cstr(res, call->host, (out && out[0]) ? out : "null");
  free(out);
}

static void wv_method_eval(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  const char *rest = NULL;
  size_t rlen = 0;
  if (!wv_parse_id_line(call, &id, &rest, &rlen, res)) return;
  char *raw_code = wv_dup_n(rest, rlen);
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  uint32_t plat = ui ? ui->platform : KUAW_EXT_UI_HEADLESS;

  if (plat == KUAW_EXT_UI_HEADLESS) {
    hl_eval_expr(id, raw_code ? raw_code : "", call, res);
    free(raw_code);
    return;
  }

  if (ui && ui->is_main_thread && ui->is_main_thread()) {
    free(raw_code);
    kuaw_ext_err(res, call->host, "evaluateJavaScript 只能通过异步调用发起");
    return;
  }

  const WvBackendOps *ops = wv_select_backend(plat);
  if (!ops || !ops->eval_on_main || !ui || !ui->run_on_main) {
    free(raw_code);
    kuaw_ext_err(res, call->host, "当前平台未接入原生 WebView JS 引擎");
    return;
  }

  char *wrapped = wv_wrap_eval_js(raw_code ? raw_code : "");
  free(raw_code);
  WvWaitTask *t = wv_wait_new(id, wrapped ? wrapped : "null");
  free(wrapped);
  if (!t) {
    kuaw_ext_err(res, call->host, "无法分配 WebView JS 执行任务");
    return;
  }
  ui->run_on_main(ops->eval_on_main, t);
  wv_wait_and_respond(t, 8000u, call, res);
}

static void wv_method_post_msg(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  const char *rest = NULL;
  size_t rlen = 0;
  if (!wv_parse_id_line(call, &id, &rest, &rlen, res)) return;
  char *msg = wv_dup_n(rest, rlen);
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  uint32_t plat = ui ? ui->platform : KUAW_EXT_UI_HEADLESS;
  const WvBackendOps *ops = wv_select_backend(plat);

  bool ok = false, loaded = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s) {
    ok = true;
    loaded = s->loaded;
    wv_replace_str(&s->last_host_msg, msg ? msg : "");
    if (plat != KUAW_EXT_UI_HEADLESS) {
      if (s->msg_q_count < KUAW_WV_MSGQ_MAX) {
        s->msg_q[s->msg_q_count++] = wv_dup(msg ? msg : "");
      } else {
        free(s->msg_q[0]);
        memmove(&s->msg_q[0], &s->msg_q[1], (KUAW_WV_MSGQ_MAX - 1) * sizeof(char *));
        s->msg_q[KUAW_WV_MSGQ_MAX - 1] = wv_dup(msg ? msg : "");
      }
    }
  }
  wv_mu_unlock(&g_wv_mu);
  free(msg);
  if (!ok) {
    kuaw_ext_err(res, call->host, "WebView 实例不存在");
    return;
  }

  if (loaded && ops && ops->schedule_cmd) {
    ops->schedule_cmd(ui, id, WV_CMD_DELIVER_QUEUE);
  }
  kuaw_ext_ok_cstr(res, call->host, "1");
}

static void wv_method_reload(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  if (!wv_parse_id_line(call, &id, NULL, NULL, res)) return;
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  uint32_t plat = ui ? ui->platform : KUAW_EXT_UI_HEADLESS;
  const WvBackendOps *ops = wv_select_backend(plat);

  bool ok = false, is_html = false;
  char *u = NULL, *h = NULL, *b = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s) {
    ok = true;
    if (s->hist_idx >= 0 && s->hist_idx < s->hist_len) {
      is_html = s->hist[s->hist_idx].is_html;
      u = wv_dup(s->hist[s->hist_idx].url);
      h = wv_dup(s->hist[s->hist_idx].html);
      b = wv_dup(s->hist[s->hist_idx].base_url);
    } else {
      u = wv_dup(s->url);
      h = wv_dup(s->html);
      b = wv_dup(s->base_url);
    }
  }
  wv_mu_unlock(&g_wv_mu);
  if (!ok) {
    free(u); free(h); free(b);
    kuaw_ext_err(res, call->host, "WebView 实例不存在");
    return;
  }
  if (ops && ops->schedule_cmd) ops->schedule_cmd(ui, id, WV_CMD_RELOAD);
  else hl_load_content(id, is_html, u, h, b, false);
  free(u); free(h); free(b);
  kuaw_ext_ok_cstr(res, call->host, "1");
}

static void wv_method_hist_step(KuawExtCall *call, KuawExtResult *res, int delta) {
  uint32_t id = 0;
  if (!wv_parse_id_line(call, &id, NULL, NULL, res)) return;
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  uint32_t plat = ui ? ui->platform : KUAW_EXT_UI_HEADLESS;
  const WvBackendOps *ops = wv_select_backend(plat);

  if (plat != KUAW_EXT_UI_HEADLESS) {
    bool ok = false, can = false;
    wv_mu_lock(&g_wv_mu);
    WvSlot *s = wv_find_locked(id);
    if (s) {
      ok = true;
      can = delta < 0 ? s->can_back : s->can_fwd;
    }
    wv_mu_unlock(&g_wv_mu);
    if (!ok) {
      kuaw_ext_err(res, call->host, "WebView 实例不存在");
      return;
    }
    if (can && ops && ops->schedule_cmd) {
      ops->schedule_cmd(ui, id, delta < 0 ? WV_CMD_BACK : WV_CMD_FORWARD);
    }
    kuaw_ext_ok_cstr(res, call->host, can ? "1" : "0");
    return;
  }

  bool ok = false, moved = false, is_html = false;
  char *u = NULL, *h = NULL, *b = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s) {
    ok = true;
    int target = s->hist_idx + delta;
    if (target >= 0 && target < s->hist_len) {
      moved = true;
      s->hist_idx = target;
      s->can_back = target > 0;
      s->can_fwd = target + 1 < s->hist_len;
      is_html = s->hist[target].is_html;
      u = wv_dup(s->hist[target].url);
      h = wv_dup(s->hist[target].html);
      b = wv_dup(s->hist[target].base_url);
    }
  }
  wv_mu_unlock(&g_wv_mu);
  if (!ok) {
    kuaw_ext_err(res, call->host, "WebView 实例不存在");
    return;
  }
  if (moved) hl_load_content(id, is_html, u, h, b, false);
  free(u); free(h); free(b);
  kuaw_ext_ok_cstr(res, call->host, moved ? "1" : "0");
}

static void wv_method_back(KuawExtCall *call, KuawExtResult *res) { wv_method_hist_step(call, res, -1); }
static void wv_method_fwd(KuawExtCall *call, KuawExtResult *res) { wv_method_hist_step(call, res, +1); }

static void wv_method_sync(KuawExtCall *call, KuawExtResult *res) {
  wv_on_ui_sync();
  kuaw_ext_ok_cstr(res, call->host, "1");
}

static void wv_format_cached_inspect(uint32_t id, const char *backend, KuawExtCall *call, KuawExtResult *res) {
  uint32_t node_id = 0, load_count = 0;
  bool realized = false, visible = false, occluded = false, back = false, fwd = false;
  float box[4] = {0}, cl[4] = {0};
  char *url = NULL, *title = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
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
    url = wv_dup(s->url);
    title = wv_dup(s->title);
  }
  wv_mu_unlock(&g_wv_mu);
  if (!node_id) {
    free(url);
    free(title);
    kuaw_ext_err(res, call->host, "WebView 实例不存在");
    return;
  }
  WvStr j = {0};
  char buf[320];
  snprintf(buf, sizeof buf,
    "{\"id\":%u,\"nodeId\":%u,\"backend\":\"%s\",\"realized\":%s,\"mounted\":%s,\"visible\":%s,\"occludedByModal\":%s,"
    "\"x\":%.1f,\"y\":%.1f,\"w\":%.1f,\"h\":%.1f,\"clipX\":%.1f,\"clipY\":%.1f,\"clipW\":%.1f,\"clipH\":%.1f,\"url\":",
    id, node_id, backend, realized ? "true" : "false", realized ? "true" : "false",
    visible ? "true" : "false", occluded ? "true" : "false",
    box[0], box[1], box[2], box[3], cl[0], cl[1], cl[2], cl[3]);
  wvs_add(&j, buf);
  wvs_add_json_str(&j, url ? url : "");
  wvs_add(&j, ",\"title\":");
  wvs_add_json_str(&j, title ? title : "");
  snprintf(buf, sizeof buf, ",\"canGoBack\":%s,\"canGoForward\":%s,\"loadCount\":%u}",
    back ? "true" : "false", fwd ? "true" : "false", load_count);
  wvs_add(&j, buf);
  free(url);
  free(title);
  kuaw_ext_ok_cstr(res, call->host, j.b ? j.b : "{}");
  wvs_free(&j);
}

static void wv_method_inspect(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  if (!wv_parse_id_line(call, &id, NULL, NULL, res)) return;
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  uint32_t plat = ui ? ui->platform : KUAW_EXT_UI_HEADLESS;
  const WvBackendOps *ops = wv_select_backend(plat);

  if (ops && ops->inspect_on_main && ui && ui->run_on_main &&
      !(ui->is_main_thread && ui->is_main_thread())) {
    WvWaitTask *t = wv_wait_new(id, "");
    if (t) {
      ui->run_on_main(ops->inspect_on_main, t);
      wv_wait_and_respond(t, 5000u, call, res);
      return;
    }
  }
  bool nat = false;
  const char *backend = wv_backend_info(plat, &nat);
  wv_format_cached_inspect(id, backend, call, res);
}

static bool wv_on_init(const KuawExtHostApi *host, void **out_state) {
  wv_ensure_lock();
  g_wv_shutting_down = false;
  g_wv_host = host;
  if (out_state) *out_state = NULL;
  kuaw_ext_add_ui_hooks(wv_on_ui_sync, wv_on_node_drop);
  return true;
}

static void wv_on_cleanup(const KuawExtHostApi *host, void *state) {
  (void)host;
  (void)state;
  g_wv_shutting_down = true;
  uint32_t ids[KUAW_WV_MAX];
  uint32_t cnt = 0;
  if (g_wv_lock_ready) {
    wv_mu_lock(&g_wv_mu);
    for (int i = 0; i < KUAW_WV_MAX; i++) {
      if (g_wvs[i].used) ids[cnt++] = g_wvs[i].id;
    }
    wv_mu_unlock(&g_wv_mu);
  }
  for (uint32_t i = 0; i < cnt; i++) wv_destroy_slot_by_id(ids[i]);
  g_wv_host = NULL;
}

static const KuawExtMethod WEBVIEW_METHODS[] = {
  {"info", wv_method_info, KUAW_EXT_SYNC},
  {"create", wv_method_create, KUAW_EXT_ASYNC},
  {"destroy", wv_method_destroy, KUAW_EXT_ASYNC},
  {"navigate", wv_method_navigate, KUAW_EXT_ASYNC},
  {"setHtml", wv_method_set_html, KUAW_EXT_ASYNC},
  {"eval", wv_method_eval, KUAW_EXT_ASYNC},
  {"postMessage", wv_method_post_msg, KUAW_EXT_ASYNC},
  {"reload", wv_method_reload, KUAW_EXT_ASYNC},
  {"goBack", wv_method_back, KUAW_EXT_ASYNC},
  {"goForward", wv_method_fwd, KUAW_EXT_ASYNC},
  {"sync", wv_method_sync, KUAW_EXT_SYNC},
  {"inspect", wv_method_inspect, KUAW_EXT_ASYNC},
};

static const KuawExtensionV1 WEBVIEW_EXT = {
  KUAW_EXT_ABI_V1,
  "webview",
  "1.0.0",
  wv_on_init,
  wv_on_cleanup,
  WEBVIEW_METHODS,
  sizeof WEBVIEW_METHODS / sizeof *WEBVIEW_METHODS,
};

const KuawExtensionV1 *kuaw_ext_webview(void) { return &WEBVIEW_EXT; }
