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
#include "webview_sidecar.h"

// 这个文件编进每个标准基底。头文件里的内联函数在三十来个地方各展开一份要多 1 KB 多，所以包成真函数
__attribute__((noinline)) static void wv_ok(KuawExtCall *call, KuawExtResult *res, const char *s) { kuaw_ext_ok_cstr(res, call->host, s); }
__attribute__((noinline)) static void wv_fail(KuawExtCall *call, KuawExtResult *res, const char *why) { kuaw_ext_err(res, call->host, why); }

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

static bool wv_word(const char *w, size_t n, const char *lit) { return n == strlen(lit) && !memcmp(w, lit, n); }

// 按 <WebView backend="…"> 选内核：auto 是“桌面上装了能用的外挂内核就用它，否则用系统的”，点名的必须能用，不能用就把原因写进 why 并返回 NULL。
// iOS、Android 不看 want，永远用系统内核：App Store 审核条款 2.5.6 不许 iOS 应用自带浏览器内核
static const WvBackendOps *wv_route(uint32_t plat, const char *want, size_t n, bool load, const KuawWvSidecarBackendV1 **sc, char *why, size_t cap) {
  const WvBackendOps *sys = wv_select_backend(plat);
  const KuawWvSidecarBackendV1 *all[WV_SC_MAX], *best = NULL;
  bool any = !n || wv_word(want, n, "auto");
  *sc = NULL;
  why[0] = 0;
  if (!sc_platform_ok(plat) || wv_word(want, n, "system") || (any && plat == KUAW_EXT_UI_HEADLESS)) return sys;
  wv_mu_lock(&g_wv_mu);
  memcpy(all, g_wv_sc, sizeof all);
  wv_mu_unlock(&g_wv_mu);
  for (int i = 0; i < WV_SC_MAX; i++) {
    const KuawWvSidecarBackendV1 *b = all[i];
    if (!b || (any ? b->auto_rank <= (best ? best->auto_rank : 0) : !wv_word(want, n, b->name))) continue;
    if (b->probe(plat, load, why, cap)) best = b;
  }
  *sc = best;
  if (best) return &WV_SIDECAR_OPS;
  if (any) return sys;
  if (!why[0]) snprintf(why, cap, "没有安装 %.*s 内核：先 pnpm add @kuaw-ext/webview-%.*s", (int)(n < 16 ? n : 16), want, (int)(n < 16 ? n : 16), want);
  return NULL;
}

static const WvBackendOps *wv_ops_of(uint32_t id) {
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  const WvBackendOps *ops = s ? s->ops : NULL;
  wv_mu_unlock(&g_wv_mu);
  return ops;
}

static void wv_destroy_slot_by_id(uint32_t wv_id) {
  void *n_clip = NULL, *n_wv = NULL, *n_aux = NULL;
  const WvBackendOps *ops = NULL;

  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    ops = s->ops;
    n_clip = s->native_clip;
    n_wv = s->native_wv;
    n_aux = s->native_aux;
    wv_free_fields_locked(s);
  }
  wv_mu_unlock(&g_wv_mu);
  if (ops && ops->destroy_handles) ops->destroy_handles(kuaw_ext_get_ui_bridge(), n_clip, n_wv, n_aux);
}

static void wv_on_ui_sync(void) {
  if (!g_wv_lock_ready || g_wv_shutting_down) return;
  uint32_t ids[KUAW_WV_MAX];
  uint32_t nodes[KUAW_WV_MAX];
  const WvBackendOps *ops[KUAW_WV_MAX];
  uint32_t cnt = 0;
  wv_mu_lock(&g_wv_mu);
  for (int i = 0; i < KUAW_WV_MAX; i++) {
    if (g_wvs[i].used) {
      ids[cnt] = g_wvs[i].id;
      nodes[cnt] = g_wvs[i].node_id;
      ops[cnt++] = g_wvs[i].ops;
    }
  }
  wv_mu_unlock(&g_wv_mu);
  for (uint32_t i = 0; i < cnt; i++)
    if (ops[i] && ops[i]->sync_all) ops[i]->sync_all(kuaw_ext_get_ui_bridge(), &ids[i], &nodes[i], 1);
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
    wv_fail(call, res, "缺少有效的 WebView 实例 ID");
    return false;
  }
  char ib[24];
  memcpy(ib, t, l1);
  ib[l1] = 0;
  uint32_t id = (uint32_t)strtoul(ib, NULL, 10);
  if (!id) {
    wv_fail(call, res, "WebView 实例 ID 非法");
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
  char why[8];
  const KuawWvSidecarBackendV1 *sc = NULL;
  const WvBackendOps *ops = wv_route(plat, "", 0, false, &sc, why, sizeof why);
  const char *backend = sc ? sc->name : ops ? ops->name : "unavailable";
  bool nat = sc || (ops && ops->is_available && ops->is_available(plat));
  uint32_t active = 0;
  wv_mu_lock(&g_wv_mu);
  for (int i = 0; i < KUAW_WV_MAX; i++) if (g_wvs[i].used) active++;
  wv_mu_unlock(&g_wv_mu);
  char buf[256];
  snprintf(buf, sizeof buf, "{\"backend\":\"%s\",\"nativeAvailable\":%s,\"platform\":\"%s\",\"instances\":%u}",
           backend, nat ? "true" : "false", wv_platform_name(plat), active);
  wv_ok(call, res, buf);
}

static void wv_fence_on_main(void *ud) { wv_wait_complete((WvWaitTask *)ud, true, ""); }
/** 等主线程把已经提交的帧执行完。节点编号会马上复用：新 WebView 用的可能就是上一个刚还回来的号，
 *  不等的话主线程稍后才执行到“删旧节点”，按编号一找，删掉的是新的这个 */
static void wv_fence(const KuawExtUiBridge *ui) {
  WvWaitTask *t = ui && ui->run_on_main ? wv_wait_new(0, "") : NULL;
  if (!t) return;
  ui->run_on_main(wv_fence_on_main, t);
  wv_mu_lock(&t->mu);
  if (!t->done && !g_wv_shutting_down) (void)wv_cv_wait_ms(&t->cv, &t->mu, 2000u);
  wv_mu_unlock(&t->mu);
  wv_wait_release(t);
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
    wv_fail(call, res, "WebView create 缺少宿主节点 ID");
    return;
  }
  char nb[24];
  memcpy(nb, t, id_len);
  nb[id_len] = 0;
  uint32_t node_id = (uint32_t)strtoul(nb, NULL, 10);
  if (!node_id || node_id == 1u) {
    wv_fail(call, res, "WebView 必须挂载在具体子容器节点上（nodeId > 1）");
    return;
  }
  const char *ua0 = tab ? tab + 1 : l1_end; // 第一行：节点号 \t UA \t 内核名
  const char *tab2 = (const char *)memchr(ua0, '\t', (size_t)(l1_end - ua0));
  char *ua = wv_dup_n(ua0, (size_t)((tab2 ? tab2 : l1_end) - ua0));
  const char *want = tab2 ? tab2 + 1 : l1_end;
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
  char why[400];
  const KuawWvSidecarBackendV1 *sc = NULL;
  const WvBackendOps *ops = wv_route(plat, want, (size_t)(l1_end - want), true, &sc, why, sizeof why);
  if (!ops || (ops->is_available && !ops->is_available(plat))) {
    free(ua); free(url); free(base_url); free(init_js); free(html);
    wv_fail(call, res, why[0] ? why : "当前系统缺少原生 WebView 运行时组件");
    return;
  }
  static bool told;
  if (why[0] && !told) told = true, call->host->log(why); // auto 退回了系统内核，说一次为什么

  wv_fence(ui);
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
      s->ops = ops;
      s->sc = sc;
      if (sc) s->native_aux = (void *)(uintptr_t)s->id;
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
    wv_fail(call, res, "活跃 WebView 实例数已达上限 (32)");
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

  char out[48]; // 外挂内核多回两项：名字、要不要 <surface>
  if (sc) snprintf(out, sizeof out, "%u\t%s\t%d", new_id, sc->name, sc->needs_surface());
  else snprintf(out, sizeof out, "%u", new_id);
  wv_ok(call, res, out);
}

static void wv_method_destroy(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  if (!wv_parse_id_line(call, &id, NULL, NULL, res)) return;
  bool had = false;
  wv_mu_lock(&g_wv_mu);
  had = wv_find_locked(id) != NULL;
  wv_mu_unlock(&g_wv_mu);
  if (had) wv_destroy_slot_by_id(id);
  wv_ok(call, res, had ? "1" : "0");
}

static void wv_method_navigate(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  const char *rest = NULL;
  size_t rlen = 0;
  if (!wv_parse_id_line(call, &id, &rest, &rlen, res)) return;
  char *u = wv_dup_n(rest, rlen);
  if (!u || !u[0]) {
    free(u);
    wv_fail(call, res, "navigate 需要非空 URL");
    return;
  }
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  const WvBackendOps *ops = NULL;

  bool ok = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s) {
    ok = true;
    ops = s->ops;
    wv_replace_str(&s->url, u);
    s->pending_is_html = false;
    s->pending_nav = true;
    s->loaded = false;
  }
  wv_mu_unlock(&g_wv_mu);
  if (!ok) {
    free(u);
    wv_fail(call, res, "WebView 实例不存在");
    return;
  }

  if (ops && ops->schedule_cmd) ops->schedule_cmd(ui, id, WV_CMD_SYNC_OR_NAV);
  else hl_load_content(id, false, u, NULL, NULL, true);

  free(u);
  wv_ok(call, res, "1");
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
  const WvBackendOps *ops = NULL;

  bool ok = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s) {
    ok = true;
    ops = s->ops;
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
    wv_fail(call, res, "WebView 实例不存在");
    return;
  }

  if (ops && ops->schedule_cmd) ops->schedule_cmd(ui, id, WV_CMD_SYNC_OR_NAV);
  else hl_load_content(id, true, NULL, html, base_url, true);

  free(base_url);
  free(html);
  wv_ok(call, res, "1");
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
    wv_fail(call, res, "WebView 主线程操作超时");
    return;
  }
  if (!ok) wv_fail(call, res, (out && out[0]) ? out : "WebView 执行错误");
  else wv_ok(call, res, (out && out[0]) ? out : "null");
  free(out);
}

static void wv_method_eval(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  const char *rest = NULL;
  size_t rlen = 0;
  if (!wv_parse_id_line(call, &id, &rest, &rlen, res)) return;
  char *raw_code = wv_dup_n(rest, rlen);
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  const WvBackendOps *ops = wv_ops_of(id);

  if (!ops || ops == &WV_HEADLESS_OPS) { // 实例不存在也走这里，它会报出来
    hl_eval_expr(id, raw_code ? raw_code : "", call, res);
    free(raw_code);
    return;
  }

  if (ui && ui->is_main_thread && ui->is_main_thread()) {
    free(raw_code);
    wv_fail(call, res, "evaluateJavaScript 只能通过异步调用发起");
    return;
  }

  if (!ops->eval_on_main || !ui || !ui->run_on_main) {
    free(raw_code);
    wv_fail(call, res, "当前平台未接入原生 WebView JS 引擎");
    return;
  }

  char *wrapped = wv_wrap_eval_js(raw_code ? raw_code : "");
  free(raw_code);
  WvWaitTask *t = wv_wait_new(id, wrapped ? wrapped : "null");
  free(wrapped);
  if (!t) {
    wv_fail(call, res, "无法分配 WebView JS 执行任务");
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
  const WvBackendOps *ops = NULL;

  bool ok = false, loaded = false, full = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s) {
    ok = true;
    ops = s->ops;
    loaded = s->loaded;
    wv_replace_str(&s->last_host_msg, msg ? msg : "");
    if (ops != &WV_HEADLESS_OPS) {
      full = !wv_push_msg_locked(s, msg);
      if (!full) msg = NULL;
    }
  }
  wv_mu_unlock(&g_wv_mu);
  free(msg);
  if (!ok || full) {
    wv_fail(call, res, ok ? "网页来不及收，积压的消息太多" : "WebView 实例不存在");
    return;
  }

  if (loaded && ops && ops->schedule_cmd) {
    ops->schedule_cmd(ui, id, WV_CMD_DELIVER_QUEUE);
  }
  wv_ok(call, res, "1");
}

static void wv_method_reload(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  if (!wv_parse_id_line(call, &id, NULL, NULL, res)) return;
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  const WvBackendOps *ops = NULL;

  bool ok = false, is_html = false;
  char *u = NULL, *h = NULL, *b = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s) {
    ok = true;
    ops = s->ops;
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
    wv_fail(call, res, "WebView 实例不存在");
    return;
  }
  if (ops && ops->schedule_cmd) ops->schedule_cmd(ui, id, WV_CMD_RELOAD);
  else hl_load_content(id, is_html, u, h, b, false);
  free(u); free(h); free(b);
  wv_ok(call, res, "1");
}

static void wv_method_hist_step(KuawExtCall *call, KuawExtResult *res, int delta) {
  uint32_t id = 0;
  if (!wv_parse_id_line(call, &id, NULL, NULL, res)) return;
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  const WvBackendOps *ops = wv_ops_of(id);

  if (ops != &WV_HEADLESS_OPS) {
    bool ok = false, can = false;
    wv_mu_lock(&g_wv_mu);
    WvSlot *s = wv_find_locked(id);
    if (s) {
      ok = true;
      can = delta < 0 ? s->can_back : s->can_fwd;
    }
    wv_mu_unlock(&g_wv_mu);
    if (!ok) {
      wv_fail(call, res, "WebView 实例不存在");
      return;
    }
    if (can && ops && ops->schedule_cmd) {
      ops->schedule_cmd(ui, id, delta < 0 ? WV_CMD_BACK : WV_CMD_FORWARD);
    }
    wv_ok(call, res, can ? "1" : "0");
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
    wv_fail(call, res, "WebView 实例不存在");
    return;
  }
  if (moved) hl_load_content(id, is_html, u, h, b, false);
  free(u); free(h); free(b);
  wv_ok(call, res, moved ? "1" : "0");
}

static void wv_method_back(KuawExtCall *call, KuawExtResult *res) { wv_method_hist_step(call, res, -1); }
static void wv_method_fwd(KuawExtCall *call, KuawExtResult *res) { wv_method_hist_step(call, res, +1); }

// 外挂内核没有原生视图，画面贴在 <WebView> 组件里的一个 <surface> 上。节点是创建之后才加的，所以单独告诉它
static void wv_method_attach(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  const char *rest = NULL;
  if (!wv_parse_id_line(call, &id, &rest, NULL, res)) return;
  const WvBackendOps *ops = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s && s->sc) {
    s->surface_id = (uint32_t)strtoul(rest, NULL, 10);
    ops = s->ops;
  }
  wv_mu_unlock(&g_wv_mu);
  if (ops) ops->schedule_cmd(kuaw_ext_get_ui_bridge(), id, WV_CMD_SYNC_OR_NAV);
  wv_ok(call, res, ops ? "1" : "0");
}

static void wv_method_sync(KuawExtCall *call, KuawExtResult *res) {
  wv_on_ui_sync();
  wv_ok(call, res, "1");
}

static void wv_format_cached_inspect(uint32_t id, KuawExtCall *call, KuawExtResult *res) {
  const char *backend = "";
  uint32_t node_id = 0, load_count = 0;
  bool realized = false, visible = false, occluded = false, back = false, fwd = false;
  float box[4] = {0}, cl[4] = {0};
  char *url = NULL, *title = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s) {
    node_id = s->node_id;
    backend = s->sc ? s->sc->name : s->ops->name;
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
    wv_fail(call, res, "WebView 实例不存在");
    return;
  }
  WvStr j = {0};
  char buf[320];
  snprintf(buf, sizeof buf,
    "{\"id\":%u,\"nodeId\":%u,\"backend\":\"%s\",\"realized\":%s,\"mounted\":%s,\"visible\":%s,\"occludedByModal\":%s,",
    id, node_id, backend, realized ? "true" : "false", realized ? "true" : "false",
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
  wv_ok(call, res, j.b ? j.b : "{}");
  wvs_free(&j);
}

static void wv_method_inspect(KuawExtCall *call, KuawExtResult *res) {
  uint32_t id = 0;
  if (!wv_parse_id_line(call, &id, NULL, NULL, res)) return;
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  const WvBackendOps *ops = wv_ops_of(id);

  if (ops && ops->inspect_on_main && ui && ui->run_on_main &&
      !(ui->is_main_thread && ui->is_main_thread())) {
    WvWaitTask *t = wv_wait_new(id, "");
    if (t) {
      ui->run_on_main(ops->inspect_on_main, t);
      wv_wait_and_respond(t, 5000u, call, res);
      if (ops != &WV_SIDECAR_OPS || !res->ok) return;
    }
  }
  wv_format_cached_inspect(id, call, res);
}

static bool wv_on_init(const KuawExtHostApi *host, void **out_state) {
  wv_ensure_lock();
  g_wv_shutting_down = false;
  g_wv_host = host;
  if (out_state) *out_state = NULL;
  kuaw_ext_add_ui_hooks(wv_on_ui_sync, wv_on_node_drop);
  kuaw_ext_provide_service(KUAW_WV_SIDECAR_SERVICE, KUAW_WV_SIDECAR_V1, &WV_SIDECAR_API);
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
  wv_mu_lock(&g_wv_mu);
  memset(g_wv_sc, 0, sizeof g_wv_sc); // 正常是空的：动态插件比内置扩展先清理
  wv_mu_unlock(&g_wv_mu);
  g_wv_host = NULL;
}

static const KuawExtMethod WEBVIEW_METHODS[] = {
  {"info", wv_method_info, KUAW_EXT_SYNC},
  {"create", wv_method_create, KUAW_EXT_ASYNC},
  {"destroy", wv_method_destroy, KUAW_EXT_ASYNC},
  {"navigate", wv_method_navigate, KUAW_EXT_SERIAL}, // 这几个只登记不等待。串行是为了先调的先生效，否则两个工作线程抢着跑，连发的消息会乱序
  {"setHtml", wv_method_set_html, KUAW_EXT_SERIAL},
  {"eval", wv_method_eval, KUAW_EXT_ASYNC},
  {"postMessage", wv_method_post_msg, KUAW_EXT_SERIAL},
  {"reload", wv_method_reload, KUAW_EXT_SERIAL},
  {"goBack", wv_method_back, KUAW_EXT_SERIAL},
  {"goForward", wv_method_fwd, KUAW_EXT_SERIAL},
  {"attach", wv_method_attach, KUAW_EXT_ASYNC},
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
