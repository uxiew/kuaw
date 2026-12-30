// 外挂内核（Sidecar）的宿主侧适配层：把 include/kuaw_webview_sidecar.h 的协议接到 WvBackendOps 上，槽位、历史、消息队列仍由宿主管。
// 这个文件编进标准基底，体积有上限（m32 会查，4 KB 以内）。复杂的事都放到插件那边做。
#pragma once
#include "webview_internal.h"

#define WV_SC_MAX 4
enum { WV_CMD_DESTROY = 7 }; // 接在 WV_CMD_* 后面，和它们挤在 3 个比特里

static const KuawWvSidecarBackendV1 *g_wv_sc[WV_SC_MAX]; // 受 g_wv_mu 保护

// 投到主线程的任务只带“实例号 + 动作”，不带内核指针。轮到它跑时实例或内核可能已经没了，到时候现查
static void *sc_pack(uint32_t id, int op) { return (void *)(((uintptr_t)id << 3) | (uintptr_t)op); }

static void sc_deliver(uint32_t id, const KuawWvSidecarBackendV1 *sc) {
  uint32_t n = 0;
  char **q = wv_take_msgs(id, &n);
  for (uint32_t i = 0; i < n; i++) {
    char *js = wv_wrap_deliver_js(q[i]);
    if (js) sc->run_js(id, js, NULL);
    free(js);
    free(q[i]);
  }
  free(q);
}

static void sc_on_main(void *ud) {
  uint32_t id = (uint32_t)((uintptr_t)ud >> 3);
  int op = (int)((uintptr_t)ud & 7u);
  if (op == WV_CMD_DESTROY) { // 槽位已经清掉了，不知道原来归谁，挨个问；不是自己的会忽略
    const KuawWvSidecarBackendV1 *all[WV_SC_MAX];
    wv_mu_lock(&g_wv_mu);
    memcpy(all, g_wv_sc, sizeof all);
    wv_mu_unlock(&g_wv_mu);
    for (int i = 0; i < WV_SC_MAX; i++)
      if (all[i]) all[i]->destroy(id);
    return;
  }
  const KuawWvSidecarBackendV1 *sc = NULL;
  KuawWvPlace at;
  memset(&at, 0, sizeof at);
  bool fresh = false, nav = false, html = false;
  char *ua = NULL, *init = NULL, *src = NULL, *base = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s && s->sc) {
    sc = s->sc;
    at.node_id = s->node_id;
    at.surface_id = s->surface_id;
    fresh = !s->realized;
    if (fresh) {
      s->realized = true;
      ua = wv_dup(s->user_agent);
      init = wv_dup(s->init_script);
    }
    nav = s->pending_nav;
    if (nav) {
      html = s->pending_is_html;
      src = wv_dup(html ? s->html : s->url);
      base = wv_dup(s->base_url);
      s->pending_nav = false;
      s->loaded = false;
    }
  }
  wv_mu_unlock(&g_wv_mu);
  if (sc) {
    KWin *was = core_goto(at.node_id);
    const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
    at.geom = wv_calc_geom_main(at.node_id);
    at.scale = ui && ui->get_scale ? ui->get_scale() : 1.f;
    wv_mu_lock(&g_wv_mu);
    s = wv_find_locked(id);
    if (s) {
      memcpy(s->box, at.geom.box, sizeof s->box);
      memcpy(s->clip, at.geom.inter, sizeof s->clip);
      s->visible = at.geom.visible;
      s->occluded = at.geom.occluded;
    }
    wv_mu_unlock(&g_wv_mu);
    if (fresh) sc->create(id, &at, ua ? ua : "", init ? init : "");
    else sc->place(id, &at);
    if (nav && src) sc->load(id, html, src, base ? base : "");
    if (op == WV_CMD_DELIVER_QUEUE) sc_deliver(id, sc);
    else if (op != WV_CMD_SYNC_OR_NAV) sc->command(id, op);
    g_kw = was;
  }
  free(ua);
  free(init);
  free(src);
  free(base);
}

static void sc_schedule_cmd(const KuawExtUiBridge *ui, uint32_t id, int op) {
  if (ui && ui->run_on_main) ui->run_on_main(sc_on_main, sc_pack(id, op));
}
static void sc_sync_all(const KuawExtUiBridge *ui, const uint32_t *ids, const uint32_t *nodes, uint32_t n) {
  (void)nodes;
  for (uint32_t i = 0; i < n; i++) sc_schedule_cmd(ui, ids[i], WV_CMD_SYNC_OR_NAV);
}
static void sc_destroy_handles(const KuawExtUiBridge *ui, void *clip, void *wv, void *aux) {
  (void)clip;
  (void)wv;
  sc_schedule_cmd(ui, (uint32_t)(uintptr_t)aux, WV_CMD_DESTROY);
}
static void sc_eval_on_main(void *ud) {
  WvWaitTask *t = (WvWaitTask *)ud;
  sc_on_main(sc_pack(t->wv_id, WV_CMD_SYNC_OR_NAV));
  const KuawWvSidecarBackendV1 *sc = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(t->wv_id);
  if (s) sc = s->sc;
  wv_mu_unlock(&g_wv_mu);
  if (sc) sc->run_js(t->wv_id, t->in_text, t);
  else wv_wait_complete(t, false, "WebView 实例不存在");
}
static void sc_inspect_on_main(void *ud) { // 只负责把几何刷新到最新，内容由 wv_format_cached_inspect 统一拼
  WvWaitTask *t = (WvWaitTask *)ud;
  sc_on_main(sc_pack(t->wv_id, WV_CMD_SYNC_OR_NAV));
  wv_wait_complete(t, true, "");
}

static const WvBackendOps WV_SIDECAR_OPS = {
  "sidecar", NULL, sc_schedule_cmd, sc_sync_all, sc_destroy_handles, sc_eval_on_main, sc_inspect_on_main,
};

// ---------- 交给 Sidecar 的接口表 ----------
static bool sc_platform_ok(uint32_t p) { return p == KUAW_EXT_UI_MACOS || p == KUAW_EXT_UI_WINDOWS || p == KUAW_EXT_UI_LINUX || p == KUAW_EXT_UI_HEADLESS; }

static bool sc_register(const KuawWvSidecarBackendV1 *b) {
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  if (!b || b->abi_version != KUAW_WV_SIDECAR_V1 || b->struct_size < sizeof *b || !b->name || !b->name[0] || strlen(b->name) > 15) return false;
  if (!sc_platform_ok(ui ? ui->platform : KUAW_EXT_UI_HEADLESS)) return false;
  int at = -1;
  wv_mu_lock(&g_wv_mu);
  for (int i = WV_SC_MAX - 1; i >= 0; i--) {
    if (!g_wv_sc[i]) at = at == -2 ? at : i;
    else if (!strcmp(g_wv_sc[i]->name, b->name)) at = -2;
  }
  if (at >= 0) g_wv_sc[at] = b;
  wv_mu_unlock(&g_wv_mu);
  return at >= 0;
}

static void sc_unregister(const KuawWvSidecarBackendV1 *b) {
  uint32_t ids[KUAW_WV_MAX], n = 0;
  bool had = false;
  wv_mu_lock(&g_wv_mu); // 先在锁里把槽位和登记一起摘掉：之后谁也查不到它，排在主线程上的任务会自己落空
  for (int i = 0; i < WV_SC_MAX; i++)
    if (b && g_wv_sc[i] == b) g_wv_sc[i] = NULL, had = true;
  for (int i = 0; had && i < KUAW_WV_MAX; i++)
    if (g_wvs[i].used && g_wvs[i].sc == b) {
      ids[n++] = g_wvs[i].id;
      wv_free_fields_locked(&g_wvs[i]);
    }
  wv_mu_unlock(&g_wv_mu);
  for (uint32_t i = 0; i < n; i++) b->destroy(ids[i]); // 出了锁再调进插件，否则它在里面调回来就死锁
}

static void sc_pump_on_main(void *ud) {
  bool alive = false;
  wv_mu_lock(&g_wv_mu);
  for (int i = 0; i < WV_SC_MAX; i++) alive = alive || g_wv_sc[i] == ud;
  wv_mu_unlock(&g_wv_mu);
  if (alive && ud) ((const KuawWvSidecarBackendV1 *)ud)->pump();
}
static void sc_wake(const KuawWvSidecarBackendV1 *b) {
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  if (ui && ui->run_on_main) ui->run_on_main(sc_pump_on_main, (void *)(uintptr_t)b);
}

static void sc_event(uint32_t id, int kind, const char *a, const char *b, bool back, bool fwd) {
  uint32_t node = 0;
  bool retitled = false;
  const KuawWvSidecarBackendV1 *sc = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(id);
  if (s) {
    node = s->node_id;
    sc = s->sc;
    if (kind != KUAW_WV_EV_MESSAGE && kind != KUAW_WV_EV_ERROR) {
      if (a && a[0]) wv_replace_str(&s->url, a);
      if (b && b[0]) {
        retitled = strcmp(s->title ? s->title : "", b) != 0;
        wv_replace_str(&s->title, b);
      }
      s->can_back = back;
      s->can_fwd = fwd;
    }
    if (kind == KUAW_WV_EV_LOAD) {
      s->loaded = true;
      s->load_count++;
    }
  }
  wv_mu_unlock(&g_wv_mu);
  if (!node) return;
  if (kind == KUAW_WV_EV_LOAD && sc) sc_deliver(id, sc);
  if (retitled) wv_emit_title(id, node, b, a);
  if (kind == KUAW_WV_EV_LOAD) wv_emit_load(id, node, a, b, back, fwd);
  else if (kind == KUAW_WV_EV_MESSAGE) wv_emit_message(id, node, a);
  else if (kind == KUAW_WV_EV_ERROR) wv_emit_error(id, node, a, b);
}

static void sc_js_done(void *token, bool ok, const char *text) {
  const char *t = text && text[0] ? text : "null";
  if (ok && !strncmp(t, KUAW_WV_ERR_PREFIX, KUAW_WV_ERR_PREFIX_LEN)) ok = false, t += KUAW_WV_ERR_PREFIX_LEN;
  wv_wait_complete((WvWaitTask *)token, ok, t);
}

static const KuawWvSidecarApiV1 WV_SIDECAR_API = {
  KUAW_WV_SIDECAR_V1, sizeof(KuawWvSidecarApiV1), sc_register, sc_unregister, sc_wake, sc_event, sc_js_done,
};
