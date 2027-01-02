// Android 系统原生 android.webkit.WebView 后端（零 AndroidX 依赖、零 <jni.h> 直接耦合）：
// - 通过 KuawExtUiBridge.get_aux_api() 暴露的 KuawAndroidWvHostApi 与 android_jni.c / KuawView.kt 解耦通信；
// - 所有视图增删、裁剪框（FrameLayout clipChildren）与 <Dialog> 模态遮挡隐藏统一投递至 Android UI Looper 主线程执行；
// - evaluateJavaScript 返回值经 wv_unwrap_json_str 还原 Chromium JSON 字符串（含 Emoji UTF-16 代理对）并透传 JS 异常。
#pragma once
#include "webview_internal.h"

#define KUAW_AND_EVAL_MAX 64

typedef struct {
  uint32_t eval_id;
  uint32_t wv_id;
  WvWaitTask *task;
} AndEvalSlot;

static AndEvalSlot g_and_evals[KUAW_AND_EVAL_MAX];
static uint32_t g_and_next_eval_id = 1;
static const KuawAndroidWvHostApi *g_and_bound_api;

static const KuawAndroidWvHostApi *and_wv_api(void) {
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  if (!ui || ui->platform != KUAW_EXT_UI_ANDROID || !ui->get_aux_api) return NULL;
  return (const KuawAndroidWvHostApi *)ui->get_aux_api();
}

static void and_deliver_queued_on_main(const KuawAndroidWvHostApi *api, uint32_t wv_id) {
  if (!api || !api->op) return;
  uint32_t cnt = 0;
  char **items = wv_take_msgs(wv_id, &cnt);
  for (uint32_t i = 0; i < cnt; i++) {
    char *js = wv_wrap_deliver_js(items[i]);
    if (js) {
      free(api->op(WV_OP_EVAL, wv_id, 0u, js, NULL, NULL));
      free(js);
    }
    free(items[i]);
  }
  free(items);
}

static void and_wv_on_host_event(
    uint32_t wv_id, int ev_kind, const char *s1, const char *s2, bool can_back, bool can_fwd) {
  if (ev_kind == WV_HOST_REPLACED) { // 标成没创建过，下一帧同步时会在新窗里重建，回到当时的网址。网页里没提交的内容保不住
    WvWaitTask *waiting[KUAW_AND_EVAL_MAX];
    int n = 0;
    wv_mu_lock(&g_wv_mu);
    for (int i = 0; i < KUAW_WV_MAX; i++) {
      WvSlot *s = &g_wvs[i];
      if (!s->used || !s->realized || s->sc) continue;
      s->realized = s->loaded = s->can_back = s->can_fwd = false;
      s->native_wv = NULL;
      s->pending_nav = (s->url && s->url[0]) || s->pending_is_html;
    }
    for (int i = 0; i < KUAW_AND_EVAL_MAX; i++) {
      if (g_and_evals[i].task) waiting[n++] = g_and_evals[i].task;
      memset(&g_and_evals[i], 0, sizeof g_and_evals[i]);
    }
    wv_mu_unlock(&g_wv_mu);
    for (int i = 0; i < n; i++) wv_wait_complete(waiting[i], false, "界面重建了，网页组件也重新加载了");
    return;
  }
  if (!wv_id || g_wv_shutting_down) return;
  if (ev_kind == WV_EV_MESSAGE) {
    uint32_t node_id = 0;
    wv_mu_lock(&g_wv_mu);
    WvSlot *s = wv_find_locked(wv_id);
    if (s) node_id = s->node_id;
    wv_mu_unlock(&g_wv_mu);
    if (node_id) wv_emit_message(wv_id, node_id, s1 ? s1 : "");
    return;
  }
  if (ev_kind == WV_EV_TITLE) {
    uint32_t node_id = 0;
    bool changed = false;
    char *url_copy = NULL;
    wv_mu_lock(&g_wv_mu);
    WvSlot *s = wv_find_locked(wv_id);
    if (s) {
      node_id = s->node_id;
      if (s2 && s2[0]) wv_replace_str(&s->url, s2);
      url_copy = wv_dup(s->url ? s->url : "");
      changed = (s1 && s1[0]) && (!s->title || strcmp(s->title, s1) != 0);
      if (s1 && s1[0]) wv_replace_str(&s->title, s1);
    }
    wv_mu_unlock(&g_wv_mu);
    if (node_id && changed) wv_emit_title(wv_id, node_id, s1 ? s1 : "", url_copy ? url_copy : "");
    free(url_copy);
    return;
  }
  if (ev_kind == WV_EV_LOAD) {
    uint32_t node_id = 0;
    bool title_changed = false;
    char *u_copy = NULL, *t_copy = NULL;
    wv_mu_lock(&g_wv_mu);
    WvSlot *s = wv_find_locked(wv_id);
    if (s) {
      node_id = s->node_id;
      if (s1 && s1[0]) wv_replace_str(&s->url, s1);
      title_changed = (s2 && s2[0]) && (!s->title || strcmp(s->title, s2) != 0);
      if (s2 && s2[0]) wv_replace_str(&s->title, s2);
      s->can_back = can_back;
      s->can_fwd = can_fwd;
      s->loaded = true;
      s->load_count++;
      u_copy = wv_dup(s->url ? s->url : "");
      t_copy = wv_dup(s->title ? s->title : "");
    }
    wv_mu_unlock(&g_wv_mu);
    const KuawAndroidWvHostApi *api = and_wv_api();
    if (api) and_deliver_queued_on_main(api, wv_id);
    if (node_id) {
      if (title_changed) wv_emit_title(wv_id, node_id, t_copy ? t_copy : "", u_copy ? u_copy : "");
      wv_emit_load(wv_id, node_id, u_copy ? u_copy : "", t_copy ? t_copy : "", can_back, can_fwd);
    }
    free(u_copy);
    free(t_copy);
    return;
  }
  if (ev_kind == WV_EV_ERROR) {
    uint32_t node_id = 0;
    char *u_copy = NULL;
    wv_mu_lock(&g_wv_mu);
    WvSlot *s = wv_find_locked(wv_id);
    if (s) {
      node_id = s->node_id;
      u_copy = wv_dup((s1 && s1[0]) ? s1 : (s->url ? s->url : ""));
    }
    wv_mu_unlock(&g_wv_mu);
    if (node_id) {
      wv_emit_error(wv_id, node_id, u_copy ? u_copy : "", (s2 && s2[0]) ? s2 : "Android WebView 导航失败");
    }
    free(u_copy);
  }
}

static void and_wv_on_host_eval_done(uint32_t eval_id, bool ok, const char *json_or_err) {
  if (!eval_id) return;
  WvWaitTask *t = NULL;
  wv_mu_lock(&g_wv_mu);
  for (int i = 0; i < KUAW_AND_EVAL_MAX; i++) {
    if (g_and_evals[i].eval_id == eval_id) {
      t = g_and_evals[i].task;
      memset(&g_and_evals[i], 0, sizeof g_and_evals[i]);
      break;
    }
  }
  wv_mu_unlock(&g_wv_mu);
  if (!t) return;
  if (!ok) {
    wv_wait_complete(t, false, (json_or_err && json_or_err[0]) ? json_or_err : "Android WebView JS 执行失败");
    return;
  }
  char *unwrapped = wv_unwrap_json_str(json_or_err);
  if (!strncmp(unwrapped, KUAW_WV_ERR_PREFIX, KUAW_WV_ERR_PREFIX_LEN)) {
    wv_wait_complete(t, false, unwrapped + KUAW_WV_ERR_PREFIX_LEN);
  } else {
    wv_wait_complete(t, true, unwrapped[0] ? unwrapped : "null");
  }
  free(unwrapped);
}

static void and_ensure_callbacks(const KuawAndroidWvHostApi *api) {
  if (!api || !api->set_callbacks) return;
  wv_mu_lock(&g_wv_load_mu);
  if (g_and_bound_api != api) {
    api->set_callbacks(and_wv_on_host_event, and_wv_on_host_eval_done);
    g_and_bound_api = api;
  }
  wv_mu_unlock(&g_wv_load_mu);
}

static bool and_wv_is_avail(uint32_t platform) {
  if (platform != KUAW_EXT_UI_ANDROID) return false;
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  if (!ui || !ui->get_root_view || !ui->get_root_view()) return false;
  const KuawAndroidWvHostApi *api = and_wv_api();
  if (!api || !api->op) return false;
  and_ensure_callbacks(api);
  return true;
}

static void and_realize_or_sync_slot_on_main(uint32_t wv_id) {
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  const KuawAndroidWvHostApi *api = and_wv_api();
  if (!ui || !ui->get_root_view || !ui->get_root_view() || !api || !api->op) return;
  and_ensure_callbacks(api);

  uint32_t node_id = 0;
  bool need_create = false, do_nav = false, is_html = false, realized = false;
  char *ua = NULL, *init_js = NULL, *url = NULL, *html = NULL, *base_url = NULL;

  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    node_id = s->node_id;
    realized = s->realized;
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

  if (need_create) {
    char *cr = api->op(WV_OP_CREATE, wv_id, 0u, ua ? ua : "", init_js ? init_js : "", NULL);
    bool created = cr && cr[0] == '1';
    free(cr);
    if (!created) {
      wv_emit_error(wv_id, node_id, url ? url : "", "当前 Android 设备缺少系统 WebView 组件");
      goto cleanup_strs;
    }
    bool still_alive = false;
    wv_mu_lock(&g_wv_mu);
    s = wv_find_locked(wv_id);
    if (s) {
      still_alive = true;
      s->realized = true;
      s->native_wv = (void *)(uintptr_t)wv_id;
      realized = true;
    }
    wv_mu_unlock(&g_wv_mu);
    if (!still_alive) {
      free(api->op(WV_OP_DESTROY, wv_id, 0u, NULL, NULL, NULL));
      goto cleanup_strs;
    }
  }

  if (realized) {
    float g8[8] = {
      geom.box[0], geom.box[1], geom.box[2], geom.box[3],
      geom.inter[0], geom.inter[1], geom.inter[2], geom.inter[3],
    };
    free(api->op(WV_OP_GEOM, wv_id, geom.visible ? 1u : 0u, NULL, NULL, g8));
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
      if (is_html) {
        free(api->op(WV_OP_LOAD_HTML, wv_id, 0u, html ? html : "", base_url ? base_url : "", NULL));
      } else if (url && url[0]) {
        free(api->op(WV_OP_LOAD_URL, wv_id, 0u, url, NULL, NULL));
      }
    }
  }

cleanup_strs:
  free(ua);
  free(init_js);
  free(url);
  free(html);
  free(base_url);
}

typedef struct {
  uint32_t wv_id;
  int op;
} AndSimpleCmd;

static void and_simple_on_main(void *ud) {
  AndSimpleCmd *c = (AndSimpleCmd *)ud;
  if (!c) return;
  and_realize_or_sync_slot_on_main(c->wv_id);
  const KuawAndroidWvHostApi *api = and_wv_api();
  bool realized = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(c->wv_id);
  if (s) realized = s->realized;
  wv_mu_unlock(&g_wv_mu);
  if (realized && api && api->op) {
    if (c->op == WV_CMD_RELOAD) free(api->op(WV_OP_RELOAD, c->wv_id, 0u, NULL, NULL, NULL));
    else if (c->op == WV_CMD_BACK) free(api->op(WV_OP_BACK, c->wv_id, 0u, NULL, NULL, NULL));
    else if (c->op == WV_CMD_FORWARD) free(api->op(WV_OP_FORWARD, c->wv_id, 0u, NULL, NULL, NULL));
    else if (c->op == WV_CMD_DELIVER_QUEUE) and_deliver_queued_on_main(api, c->wv_id);
  }
  free(c);
}

static void and_schedule_cmd(const KuawExtUiBridge *ui, uint32_t wv_id, int op) {
  if (!ui || !ui->run_on_main) return;
  AndSimpleCmd *c = (AndSimpleCmd *)malloc(sizeof(AndSimpleCmd));
  if (!c) return;
  c->wv_id = wv_id;
  c->op = op;
  ui->run_on_main(and_simple_on_main, c);
}

static void and_sync_all(const KuawExtUiBridge *ui, const uint32_t *ids, const uint32_t *nodes, uint32_t count) {
  (void)nodes;
  if (ui && ui->is_main_thread && ui->is_main_thread()) {
    for (uint32_t i = 0; i < count; i++) and_realize_or_sync_slot_on_main(ids[i]);
  } else {
    for (uint32_t i = 0; i < count; i++) and_schedule_cmd(ui, ids[i], WV_CMD_SYNC_OR_NAV);
  }
}

static void and_destroy_on_main(void *ud) {
  uint32_t wv_id = (uint32_t)(uintptr_t)ud;
  if (!wv_id) return;
  const KuawAndroidWvHostApi *api = and_wv_api();
  if (api && api->op) free(api->op(WV_OP_DESTROY, wv_id, 0u, NULL, NULL, NULL));
}

static void and_destroy_handles(const KuawExtUiBridge *ui, void *native_clip, void *native_wv, void *native_aux) {
  (void)native_clip;
  (void)native_aux;
  uint32_t wv_id = (uint32_t)(uintptr_t)native_wv;
  if (!wv_id) return;
  WvWaitTask *aborted[KUAW_AND_EVAL_MAX];
  int aborted_n = 0;
  wv_mu_lock(&g_wv_mu);
  for (int i = 0; i < KUAW_AND_EVAL_MAX; i++) {
    if (g_and_evals[i].wv_id == wv_id && g_and_evals[i].task) {
      aborted[aborted_n++] = g_and_evals[i].task;
      memset(&g_and_evals[i], 0, sizeof g_and_evals[i]);
    }
  }
  wv_mu_unlock(&g_wv_mu);
  for (int i = 0; i < aborted_n; i++) {
    wv_wait_complete(aborted[i], false, "WebView 实例已卸载");
  }
  if (ui && ui->run_on_main) ui->run_on_main(and_destroy_on_main, (void *)(uintptr_t)wv_id);
}

static void and_eval_on_main(void *ud) {
  WvWaitTask *t = (WvWaitTask *)ud;
  if (!t) return;
  and_realize_or_sync_slot_on_main(t->wv_id);
  const KuawAndroidWvHostApi *api = and_wv_api();
  bool realized = false;
  uint32_t eval_id = 0;
  int slot_idx = -1;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(t->wv_id);
  if (s && s->realized) {
    realized = true;
    for (int i = 0; i < KUAW_AND_EVAL_MAX; i++) {
      if (!g_and_evals[i].eval_id) {
        eval_id = g_and_next_eval_id++;
        if (!eval_id) eval_id = g_and_next_eval_id++;
        g_and_evals[i].eval_id = eval_id;
        g_and_evals[i].wv_id = t->wv_id;
        g_and_evals[i].task = t;
        slot_idx = i;
        break;
      }
    }
  }
  wv_mu_unlock(&g_wv_mu);

  if (!realized || !api || !api->op) {
    wv_wait_complete(t, false, "Android WebView 尚未挂载到原生视图");
    return;
  }
  if (slot_idx < 0 || !eval_id) {
    wv_wait_complete(t, false, "Android WebView 并发 JS 求值队列已满");
    return;
  }
  char *dispatched = api->op(WV_OP_EVAL, t->wv_id, eval_id, t->in_text ? t->in_text : "null", NULL, NULL);
  bool ok = dispatched && dispatched[0] == '1';
  free(dispatched);
  if (!ok) {
    WvWaitTask *reclaim = NULL;
    wv_mu_lock(&g_wv_mu);
    if (g_and_evals[slot_idx].eval_id == eval_id) {
      reclaim = g_and_evals[slot_idx].task;
      memset(&g_and_evals[slot_idx], 0, sizeof g_and_evals[slot_idx]);
    }
    wv_mu_unlock(&g_wv_mu);
    if (reclaim) wv_wait_complete(reclaim, false, "Android WebView evaluateJavascript 调用失败");
  }
}

static void and_inspect_on_main(void *ud) {
  WvWaitTask *t = (WvWaitTask *)ud;
  if (!t) return;
  and_realize_or_sync_slot_on_main(t->wv_id);

  uint32_t node_id = 0, load_count = 0;
  bool realized = false, mounted = false, visible = false, occluded = false, back = false, fwd = false;
  float box[4] = {0}, cl[4] = {0};
  char *url = NULL, *title = NULL;

  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(t->wv_id);
  if (s) {
    node_id = s->node_id;
    realized = s->realized;
    mounted = s->realized;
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
    wv_wait_complete(t, false, "WebView 实例不存在");
    return;
  }

  const KuawAndroidWvHostApi *api = and_wv_api();
  if (realized && api && api->op) {
    char *live = api->op(WV_OP_INSPECT, t->wv_id, 0u, NULL, NULL, NULL);
    if (live) {
      const char *nl1 = strchr(live, '\n');
      const char *nl2 = nl1 ? strchr(nl1 + 1, '\n') : NULL;
      float v[8]; // 挂上没有、可见、能后退、能前进，再加裁剪框
      if (kuaw_parse_nums(live, v, 8) == 8) {
        mounted = v[0] != 0.f;
        memcpy(cl, v + 4, 4 * sizeof *v);
        back = v[2] != 0.f;
        fwd = v[3] != 0.f;
        visible = mounted && v[1] != 0.f && !occluded && cl[2] > 0.5f && cl[3] > 0.5f;
      }
      if (nl1) {
        size_t ul = nl2 ? (size_t)(nl2 - (nl1 + 1)) : strlen(nl1 + 1);
        if (ul > 0) {
          free(url);
          url = wv_dup_n(nl1 + 1, ul);
        }
      }
      if (nl2 && nl2[1]) {
        free(title);
        title = wv_dup(nl2 + 1);
      }
      free(live);
    }
  }

  WvStr j = {0};
  char buf[320];
  snprintf(buf, sizeof buf,
    "{\"id\":%u,\"nodeId\":%u,\"backend\":\"android-webview\",\"realized\":%s,\"mounted\":%s,\"visible\":%s,\"occludedByModal\":%s,",
    t->wv_id, node_id, realized ? "true" : "false", mounted ? "true" : "false",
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

static const WvBackendOps WV_ANDROID_OPS = {
  "android-webview",
  and_wv_is_avail,
  and_schedule_cmd,
  and_sync_all,
  and_destroy_handles,
  and_eval_on_main,
  and_inspect_on_main,
};
