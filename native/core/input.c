// 跨平台交互引擎：命中检测、LCA 零抖动悬停链、滚动条/分栏条拖拽、滚轮/右键冒泡、8-DIP 触屏防误触、120Hz 指数衰减惯性与拼音安全键盘引擎。
#include "internal.h"
#include <stdio.h>

enum { DRAG_NONE = 0, DRAG_BAR = 1, DRAG_SPLIT = 2, DRAG_NODE = 3 };
enum { TOUCH_IDLE = 0, TOUCH_PENDING = 1, TOUCH_PAN = 2, TOUCH_SPLIT = 3 };

uint32_t g_hot_leaf, g_down_node;
static int drag_kind, touch_mode, touch_hn, hot_depth;
static uint32_t drag_id, hot_bar, hot_split, touch_deep, touch_click, touch_pan_id, fling_id, g_ptr_mods;
static float drag_p0, drag_v0, touch_x0, touch_y0, touch_last_y, fling_v;
static uint64_t fling_t;
static bool touch_stopped_fling;
static struct {
  float y;
  uint64_t t;
} touch_hist[8];
static uint32_t hot_chain[MAX_DEPTH];

bool core_bar_is_active(uint32_t id) {
  return id == hot_bar || (drag_kind == DRAG_BAR && drag_id == id);
}

void core_forget_interaction(uint32_t id) {
  if (id == g_hot_leaf) g_hot_leaf = 0;
  if (id == g_down_node) g_down_node = 0;
  if (id == hot_bar) hot_bar = 0;
  if (id == hot_split) hot_split = 0;
  if (id == drag_id) drag_kind = DRAG_NONE, drag_id = 0;
  if (id == touch_deep) touch_deep = 0;
  if (id == touch_click) touch_click = 0;
  if (id == touch_pan_id) touch_pan_id = 0;
  if (id == fling_id) fling_id = 0, fling_v = 0.f;
  for (int i = 0; i < hot_depth; i++)
    if (hot_chain[i] == id) hot_chain[i] = 0;
}

void core_reset_interaction(void) {
  g_hot_leaf = g_down_node = hot_bar = hot_split = drag_id = g_ptr_mods = 0;
  touch_deep = touch_click = touch_pan_id = fling_id = 0;
  drag_kind = DRAG_NONE;
  touch_mode = TOUCH_IDLE;
  touch_hn = 0;
  fling_v = 0.f;
  touch_stopped_fling = false;
  hot_depth = 0;
}

void core_set_mods(uint32_t mods) { g_ptr_mods = mods; }
uint32_t core_mods(void) { return g_ptr_mods; }

static bool node_captures_point(const Node *n) {
  const KStyle *s = style_of(n);
  return n->kind != K_BOX || (n->flags & (NF_CLICK | NF_HOVER | NF_CTX | NF_DRAG)) != 0 ||
         s->bg != 0 || border_of(s) > 0.f;
}

static bool float_subtree_hits(uint32_t id, float x, float y, int depth) {
  if (depth > MAX_DEPTH) return false;
  const Node *n = &g_nodes[id];
  if (node_gone(n) || !core_anim_unmap(n, &x, &y) || x < n->x || x >= n->x + n->w || y < n->y || y >= n->y + n->h) return false;
  if (node_captures_point(n)) return true;
  float s = 0.f;
  if (core_has_scroll(n, &s)) y += s;
  for (uint32_t c = n->last; c; c = g_nodes[c].prev)
    if (float_subtree_hits(c, x, y, depth + 1)) return true;
  return false;
}

static uint32_t nearest_float(uint32_t id) {
  for (; id; id = g_nodes[id].parent)
    if (g_nodes[id].flags & NF_FLOAT) return id;
  return 0;
}

static uint32_t find_drag_node(uint32_t deep) {
  for (uint32_t id = deep; id; id = g_nodes[id].parent)
    if (g_nodes[id].flags & NF_DRAG) return id;
  return 0;
}

static void emit_drag(uint32_t id, uint32_t phase, float dx, float dy, float x, float y) {
  char buf[64];
  int n = snprintf(buf, sizeof buf, "%.1f,%.1f,%.1f,%.1f", dx, dy, x, y);
  if (n > 0) host_emit(EV_DRAG, id, phase, buf, (uint32_t)n);
}

// 单次下钻：同时找出最深可见节点 deep、最内层可点节点 click_out、最内层滚动容器 scroll_out
static uint32_t walk_at(float x, float y, uint32_t *click_out, uint32_t *scroll_out) {
  uint32_t click = 0, scr = 0, deep = 0, id = 1;
  if (node_gone(&g_nodes[1]) || !core_anim_unmap(&g_nodes[1], &x, &y)) {
    if (click_out) *click_out = 0;
    if (scroll_out) *scroll_out = 0;
    return 0;
  }
  while (id) {
    Node *n = &g_nodes[id];
    deep = id;
    if ((n->flags & NF_CLICK) || n->kind == K_INPUT) click = id;
    float s;
    if (core_has_scroll(n, &s)) {
      scr = id;
      y += s;
    }
    uint32_t k = n->last;
    for (; k; k = g_nodes[k].prev) {
      Node *c = &g_nodes[k];
      float cx = x, cy = y;
      if (node_gone(c) || !core_anim_unmap(c, &cx, &cy) || cx < c->x || cx >= c->x + c->w || cy < c->y || cy >= c->y + c->h) continue;
      if ((c->flags & NF_FLOAT) && !node_captures_point(c) && !float_subtree_hits(k, x, y, 0)) continue;
      x = cx, y = cy;
      break;
    }
    id = k;
  }
  if (click_out) *click_out = click;
  if (scroll_out) *scroll_out = scr;
  return deep;
}

uint32_t core_hit(float x, float y, uint32_t *list) {
  uint32_t click = 0, scr = 0;
  walk_at(x, y, &click, &scr);
  if (list) *list = scr;
  return click;
}

void core_press(uint32_t id) {
  char mbuf[16];
  uint32_t ml = g_ptr_mods ? (uint32_t)snprintf(mbuf, sizeof mbuf, "%u", g_ptr_mods) : 0u;
  const char *mp = ml ? mbuf : "";
  uint32_t row, table = core_row(id, &row);
  if (table) host_emit(EV_ROW, table, row, mp, ml);
  else host_emit(EV_PRESS, id, 0, mp, ml);
}

// 检查 (x,y) 是否落在某个可见滚动容器的右侧滚动条热区（11px 宽）
static uint32_t find_bar_at(float x, float y, uint32_t deep, bool *on_thumb, float *thumb_y, float *thumb_h, float *track_y, float *track_h) {
  for (uint32_t id = deep; id; id = g_nodes[id].parent) {
    float all, vh, sc, th[4], box[4], clip[4];
    if (!core_bar_geom(id, &all, &vh, &sc, th, NULL) || !core_box(id, box, clip)) continue;
    if (!core_in_rect(x, y, clip) || !core_in_rect(x, y, box)) continue;
    float bw = g_nodes[id].sc ? border_of(style_of(&g_nodes[id])) : 0;
    if (x < box[0] + box[2] - bw - 11.f || x >= box[0] + box[2] - bw) continue;
    float dy = box[1] - g_nodes[id].y, ty = th[1] + dy;
    if (on_thumb) *on_thumb = y >= ty && y <= ty + th[3];
    if (thumb_y) *thumb_y = ty;
    if (thumb_h) *thumb_h = th[3];
    if (track_y) *track_y = box[1] + bw;
    if (track_h) *track_h = vh;
    return id;
  }
  return 0;
}

// 检查 (x,y) 是否落在某个 K_SPLIT 分隔条 ±pad 抓取热区（桌面鼠标 ±4px，触屏手指 ±12px）
static uint32_t find_split_pad(uint32_t id, float x, float y, float pad, uint32_t *bar_out) {
  Node *n = &g_nodes[id];
  if (node_gone(n)) return 0;
  for (uint32_t c = n->last; c; c = g_nodes[c].prev) {
    uint32_t sub = find_split_pad(c, x, y, pad, bar_out);
    if (sub) return sub;
  }
  if (!n->sp || !n->first) return 0;
  uint32_t bar = g_nodes[n->first].next;
  float b[4], clip[4];
  if (!bar || !core_box(bar, b, clip) || !core_in_rect(x, y, clip)) return 0;
  bool row = (style_of(n)->flags & S_ROW) != 0;
  float gx[4] = {row ? b[0] - pad : b[0], row ? b[1] : b[1] - pad, row ? b[2] + 2.f * pad : b[2], row ? b[3] : b[3] + 2.f * pad};
  if (!core_in_rect(x, y, gx)) return 0;
  if (bar_out) *bar_out = bar;
  return id;
}

static uint32_t find_split_at(uint32_t id, float x, float y, uint32_t *bar_out) {
  return find_split_pad(id, x, y, 4.f, bar_out);
}

static bool update_hover_chain(uint32_t leaf, uint32_t extra_hot) {
  uint32_t next[MAX_DEPTH];
  int nd = 0;
  for (uint32_t k = leaf; k && nd < MAX_DEPTH; k = g_nodes[k].parent) next[nd++] = k;
  for (int i = 0; i < nd / 2; i++) {
    uint32_t t = next[i];
    next[i] = next[nd - 1 - i];
    next[nd - 1 - i] = t;
  }
  if (extra_hot && (nd == 0 || next[nd - 1] != extra_hot) && nd < MAX_DEPTH) {
    bool present = false;
    for (int i = 0; i < nd; i++) present |= next[i] == extra_hot;
    if (!present) next[nd++] = extra_hot;
  }
  int lca = 0;
  while (lca < hot_depth && lca < nd && hot_chain[lca] == next[lca]) lca++;
  bool dirty = false;
  for (int i = hot_depth - 1; i >= lca; i--) {
    uint32_t id = hot_chain[i];
    if (!core_alive(id)) continue;
    uint16_t prev = active_sid(&g_nodes[id]);
    g_nodes[id].hot = 0;
    core_apply_visual_style(id, prev);
    if (g_nodes[id].kind == K_BUTTON || g_nodes[id].hsid) {
      core_notify_damage(id);
      dirty = true;
    }
    if (g_nodes[id].flags & NF_HOVER) host_emit(EV_LEAVE, id, 0, "", 0);
  }
  for (int i = lca; i < nd; i++) {
    uint32_t id = next[i];
    if (!core_alive(id)) continue;
    uint16_t prev = active_sid(&g_nodes[id]);
    g_nodes[id].hot = 1;
    core_apply_visual_style(id, prev);
    if (g_nodes[id].kind == K_BUTTON || g_nodes[id].hsid) {
      core_notify_damage(id);
      dirty = true;
    }
    if (g_nodes[id].flags & NF_HOVER) host_emit(EV_ENTER, id, 0, "", 0);
  }
  memcpy(hot_chain, next, (size_t)nd * sizeof(uint32_t));
  hot_depth = nd;
  g_hot_leaf = leaf;
  return dirty;
}

bool core_dragging(void) { return drag_kind != DRAG_NONE; }

int core_cursor(float x, float y) {
  if (drag_kind == DRAG_NODE && core_alive(drag_id)) return CUR_COL_RESIZE;
  if (drag_kind == DRAG_SPLIT && core_alive(drag_id)) return (style_of(&g_nodes[drag_id])->flags & S_ROW) ? CUR_COL_RESIZE : CUR_ROW_RESIZE;
  if (drag_kind == DRAG_BAR) return CUR_ARROW;
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  if (find_bar_at(x, y, deep, NULL, NULL, NULL, NULL, NULL)) return CUR_ARROW;
  if (find_drag_node(deep)) return CUR_COL_RESIZE;
  uint32_t sp = find_split_at(1, x, y, NULL);
  if (sp && nearest_float(sp) == nearest_float(deep)) return (style_of(&g_nodes[sp])->flags & S_ROW) ? CUR_COL_RESIZE : CUR_ROW_RESIZE;
  if (click && g_nodes[click].kind == K_INPUT) return CUR_IBEAM;
  return CUR_ARROW;
}

bool core_pointer_move(float x, float y, bool *need_layout) {
  if (need_layout) *need_layout = false;
  if (drag_kind == DRAG_BAR) {
    if (!core_alive(drag_id)) {
      drag_kind = DRAG_NONE;
      return false;
    }
    float all, vh, sc, th[4];
    if (!core_bar_geom(drag_id, &all, &vh, &sc, th, NULL)) return false;
    float travel = fmaxf(1.f, vh - th[3]);
    float to = drag_v0 + (y - drag_p0) * (all - vh) / travel;
    if (!core_scroll(drag_id, to)) return false;
    field_sync();
    core_emit_scroll(drag_id);
    return true;
  }
  if (drag_kind == DRAG_NODE) {
    if (!core_alive(drag_id)) {
      drag_kind = DRAG_NONE;
      return false;
    }
    emit_drag(drag_id, 1, x - drag_p0, y - drag_v0, x, y);
    return true;
  }
  if (drag_kind == DRAG_SPLIT) {
    if (!core_alive(drag_id) || !g_nodes[drag_id].sp) {
      drag_kind = DRAG_NONE;
      return false;
    }
    Node *n = &g_nodes[drag_id];
    bool row = (style_of(n)->flags & S_ROW) != 0;
    float next = core_split_clamp(n, drag_v0 + ((row ? x : y) - drag_p0));
    if (fabsf(next - n->sp->actual) < 0.2f && fabsf(next - n->sp->size) < 0.2f) return false;
    n->sp->size = next;
    n->sp->dirty = true;
    char buf[24];
    host_emit(EV_SPLIT, drag_id, 0, buf, (uint32_t)snprintf(buf, sizeof buf, "%.1f", next));
    if (need_layout) *need_layout = true;
    return true;
  }
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  uint32_t nb = find_bar_at(x, y, deep, NULL, NULL, NULL, NULL, NULL);
  uint32_t dn = nb ? 0 : find_drag_node(deep);
  uint32_t bar_node = 0, ns = (nb || dn) ? 0 : find_split_at(1, x, y, &bar_node);
  if (ns && nearest_float(ns) != nearest_float(deep)) ns = bar_node = 0;
  bool dirty = false;
  if (nb != hot_bar) {
    if (core_alive(hot_bar)) core_notify_damage(hot_bar);
    if (core_alive(nb)) core_notify_damage(nb);
    hot_bar = nb;
    dirty = true;
  }
  hot_split = ns;
  if (update_hover_chain(nb ? nb : deep, bar_node)) dirty = true;
  return dirty;
}

int core_pointer_down(float x, float y, uint32_t *out_id, bool *need_layout) {
  if (out_id) *out_id = 0;
  if (need_layout) *need_layout = false;
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  bool on_thumb = false;
  float ty = 0, th = 0, tr_y = 0, tr_h = 0;
  uint32_t bar_owner = find_bar_at(x, y, deep, &on_thumb, &ty, &th, &tr_y, &tr_h);
  if (bar_owner) {
    float all, vh, sc, g[4];
    core_bar_geom(bar_owner, &all, &vh, &sc, g, NULL);
    if (!on_thumb) {
      float ratio = fminf(1.f, fmaxf(0.f, (y - tr_y - th * 0.5f) / fmaxf(1.f, tr_h - th)));
      if (core_scroll(bar_owner, ratio * (all - vh))) {
        field_sync();
        core_emit_scroll(bar_owner);
      }
      sc = core_scroll_pos(bar_owner);
    }
    drag_kind = DRAG_BAR;
    drag_id = bar_owner;
    drag_p0 = y;
    drag_v0 = sc;
    core_notify_damage(bar_owner);
    if (out_id) *out_id = bar_owner;
    return DOWN_DRAG;
  }
  uint32_t dn = find_drag_node(deep);
  if (dn) {
    field_leave(true);
    drag_kind = DRAG_NODE;
    drag_id = dn;
    drag_p0 = x;
    drag_v0 = y;
    update_hover_chain(deep, dn);
    emit_drag(dn, 0, 0.f, 0.f, x, y);
    if (out_id) *out_id = dn;
    return DOWN_DRAG;
  }
  uint32_t sp_bar = 0, sp = find_split_at(1, x, y, &sp_bar);
  if (sp && nearest_float(sp) == nearest_float(deep)) {
    Node *n = &g_nodes[sp];
    bool row = (style_of(n)->flags & S_ROW) != 0;
    drag_kind = DRAG_SPLIT;
    drag_id = sp;
    drag_p0 = row ? x : y;
    drag_v0 = n->sp->actual > 0 ? n->sp->actual : core_split_clamp(n, n->sp->size);
    update_hover_chain(sp_bar ? sp_bar : sp, sp_bar);
    if (out_id) *out_id = sp;
    return DOWN_DRAG;
  }
  if (click && g_nodes[click].kind == K_INPUT) {
    if (out_id) *out_id = click;
    return DOWN_INPUT;
  }
  field_leave(true);
  g_down_node = click;
  update_hover_chain(deep, 0);
  if (click) {
    core_notify_damage(click);
    if (out_id) *out_id = click;
    return DOWN_PRESS;
  }
  return DOWN_NONE;
}

void core_pointer_up(float x, float y) {
  if (drag_kind != DRAG_NONE) {
    int was_kind = drag_kind;
    uint32_t id = drag_id;
    drag_kind = DRAG_NONE;
    drag_id = 0;
    if (was_kind == DRAG_NODE && core_alive(id)) emit_drag(id, 2, x - drag_p0, y - drag_v0, x, y);
    if (core_alive(id)) core_notify_damage(id);
    bool nl = false;
    core_pointer_move(x, y, &nl);
    return;
  }
  uint32_t was = g_down_node;
  g_down_node = 0;
  if (!core_alive(was)) return;
  core_notify_damage(was);
  uint32_t list, now = core_hit(x, y, &list);
  if (now == was) core_press(was);
}

void core_pointer_leave(void) {
  if (drag_kind != DRAG_NONE) return;
  if (core_alive(hot_bar)) core_notify_damage(hot_bar);
  hot_bar = hot_split = 0;
  update_hover_chain(0, 0);
}

bool core_wheel(float x, float y, float dy) {
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  for (uint32_t id = deep; id; id = g_nodes[id].parent) {
    float s;
    if (!core_has_scroll(&g_nodes[id], &s)) continue;
    if (core_scroll(id, s + dy)) {
      field_sync();
      core_emit_scroll(id);
      return true;
    }
  }
  return false;
}

bool core_context(float x, float y) {
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  if (!deep) return false;
  char pos[32];
  uint32_t plen = (uint32_t)snprintf(pos, sizeof pos, "%.1f,%.1f", x, y);
  uint32_t row = 0, table = core_row(deep, &row);
  if (table && (g_nodes[table].flags & NF_CTX)) {
    host_emit(EV_ROW_CTX, table, row, pos, plen);
    return true;
  }
  for (uint32_t id = deep; id; id = g_nodes[id].parent) {
    if (g_nodes[id].flags & NF_CTX) {
      host_emit(EV_CONTEXT, id, 0, pos, plen);
      return true;
    }
  }
  return false;
}

// ---------- 移动端触屏手势与 120Hz 帧率无关指数衰减惯性滑行 ----------
static void record_touch_sample(float y, uint64_t t_ns) {
  if (touch_hn < 8) {
    touch_hist[touch_hn].y = y;
    touch_hist[touch_hn].t = t_ns;
    touch_hn++;
  } else {
    memmove(touch_hist, touch_hist + 1, 7 * sizeof touch_hist[0]);
    touch_hist[7].y = y;
    touch_hist[7].t = t_ns;
  }
}

static uint32_t nearest_scrollable(uint32_t id) {
  float s = 0;
  for (; id; id = g_nodes[id].parent)
    if (core_alive(id) && core_has_scroll(&g_nodes[id], &s)) return id;
  return 0;
}

static bool pan_scroll_chain(uint32_t start, float dy, uint32_t *active_out) {
  bool any = false;
  float rem = dy;
  for (uint32_t id = start; id && fabsf(rem) > 0.05f; id = g_nodes[id].parent) {
    float before = 0;
    if (!core_alive(id) || !core_has_scroll(&g_nodes[id], &before)) continue;
    if (core_scroll(id, before + rem)) {
      float after = core_scroll_pos(id);
      rem -= (after - before);
      field_sync();
      core_emit_scroll(id);
      if (active_out && !any) *active_out = id;
      any = true;
    }
  }
  return any;
}

bool core_flinging(void) { return core_alive(fling_id) && fabsf(fling_v) >= 18.f; }

int core_touch_down(float x, float y, uint64_t t_ns, uint32_t *out_id) {
  if (out_id) *out_id = 0;
  touch_stopped_fling = core_flinging();
  fling_id = 0;
  fling_v = 0.f;
  touch_hn = 0;
  record_touch_sample(y, t_ns);
  touch_x0 = x;
  touch_y0 = touch_last_y = y;

  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  uint32_t dn = find_drag_node(deep);
  if (dn) {
    field_leave(true);
    touch_mode = TOUCH_SPLIT;
    drag_kind = DRAG_NODE;
    drag_id = dn;
    drag_p0 = x;
    drag_v0 = y;
    emit_drag(dn, 0, 0.f, 0.f, x, y);
    if (out_id) *out_id = dn;
    return DOWN_DRAG;
  }
  uint32_t sp_bar = 0, sp = find_split_pad(1, x, y, 12.f, &sp_bar);
  if (sp && nearest_float(sp) == nearest_float(deep)) {
    Node *n = &g_nodes[sp];
    bool row = (style_of(n)->flags & S_ROW) != 0;
    touch_mode = TOUCH_SPLIT;
    drag_kind = DRAG_SPLIT;
    drag_id = sp;
    drag_p0 = row ? x : y;
    drag_v0 = n->sp->actual > 0 ? n->sp->actual : core_split_clamp(n, n->sp->size);
    if (out_id) *out_id = sp;
    return DOWN_DRAG;
  }

  touch_deep = deep;
  touch_click = click;
  touch_pan_id = nearest_scrollable(deep);
  touch_mode = TOUCH_PENDING;
  if (!touch_stopped_fling && click && g_nodes[click].kind != K_INPUT) {
    g_down_node = click;
    core_notify_damage(click);
  }
  if (out_id) *out_id = click ? click : touch_pan_id;
  return click && g_nodes[click].kind == K_INPUT ? DOWN_INPUT : click ? DOWN_PRESS : DOWN_NONE;
}

bool core_touch_move(float x, float y, uint64_t t_ns, bool *need_layout) {
  if (need_layout) *need_layout = false;
  if (touch_mode == TOUCH_IDLE) return false;
  if (touch_mode == TOUCH_SPLIT) return core_pointer_move(x, y, need_layout);

  record_touch_sample(y, t_ns);
  float dx = x - touch_x0, dy = y - touch_y0;
  if (touch_mode == TOUCH_PENDING) {
    if (fabsf(dx) < 8.f && fabsf(dy) < 8.f) return false;
    if (g_down_node) {
      uint32_t was = g_down_node;
      g_down_node = 0;
      if (core_alive(was)) core_notify_damage(was);
    }
    if (!touch_pan_id) {
      touch_mode = TOUCH_IDLE;
      return false;
    }
    field_leave(true);
    touch_mode = TOUCH_PAN;
    touch_last_y = fabsf(dy) >= 8.f ? touch_y0 + (dy > 0.f ? 8.f : -8.f) : y;
  }
  if (touch_mode == TOUCH_PAN) {
    float step = touch_last_y - y;
    touch_last_y = y;
    if (fabsf(step) < 0.1f) return false;
    uint32_t active = 0;
    bool moved = pan_scroll_chain(core_alive(touch_deep) ? touch_deep : touch_pan_id, step, &active);
    if (active) touch_pan_id = active;
    return moved;
  }
  return false;
}

bool core_touch_up(float x, float y, uint64_t t_ns) {
  if (touch_mode == TOUCH_SPLIT) {
    core_pointer_up(x, y);
    touch_mode = TOUCH_IDLE;
    return false;
  }
  if (touch_mode == TOUCH_PENDING) {
    touch_mode = TOUCH_IDLE;
    uint32_t was = g_down_node;
    g_down_node = 0;
    if (core_alive(was)) core_notify_damage(was);
    if (touch_stopped_fling) {
      touch_stopped_fling = false;
      return false;
    }
    uint32_t list = 0, now = core_hit(x, y, &list);
    if (now && now == touch_click) {
      if (g_nodes[now].kind == K_INPUT) field_enter(now);
      else {
        field_leave(true);
        core_press(now);
      }
    } else field_leave(true);
    return false;
  }
  if (touch_mode == TOUCH_PAN) {
    touch_mode = TOUCH_IDLE;
    record_touch_sample(y, t_ns);
    if (!core_alive(touch_pan_id) || touch_hn < 2) return false;
    int pick = 0;
    for (int i = touch_hn - 2; i >= 0; i--) {
      uint64_t dt = t_ns > touch_hist[i].t ? t_ns - touch_hist[i].t : 0;
      pick = i;
      if (dt >= 25000000ull && dt <= 110000000ull) break;
    }
    uint64_t dt_ns = t_ns > touch_hist[pick].t ? t_ns - touch_hist[pick].t : 0;
    if (dt_ns < 2000000ull || dt_ns > 180000000ull) return false;
    float vy_finger = (y - touch_hist[pick].y) / ((float)dt_ns / 1e9f);
    float sv = fminf(8000.f, fmaxf(-8000.f, -vy_finger));
    if (fabsf(sv) < 120.f) return false;
    fling_id = touch_pan_id;
    fling_v = sv;
    fling_t = t_ns;
    return true;
  }
  touch_mode = TOUCH_IDLE;
  return false;
}

void core_touch_cancel(void) {
  if (touch_mode == TOUCH_SPLIT) {
    drag_kind = DRAG_NONE;
    drag_id = 0;
  }
  uint32_t was = g_down_node;
  g_down_node = 0;
  if (core_alive(was)) core_notify_damage(was);
  touch_mode = TOUCH_IDLE;
  touch_hn = 0;
  fling_id = 0;
  fling_v = 0.f;
}

bool core_fling_tick(uint64_t t_ns) {
  if (!core_alive(fling_id) || fabsf(fling_v) < 18.f) {
    fling_id = 0;
    fling_v = 0.f;
    return false;
  }
  double dt = t_ns > fling_t ? (double)(t_ns - fling_t) / 1e9 : 0.0;
  fling_t = t_ns;
  if (dt <= 0.0) return true;
  if (dt > 0.1) dt = 0.1;
  float decay = expf(-(float)dt / 0.325f);
  float ds = fling_v * 0.325f * (1.f - decay);
  fling_v *= decay;
  if (!core_scroll(fling_id, core_scroll_pos(fling_id) + ds) || fabsf(fling_v) < 18.f) {
    field_sync();
    core_emit_scroll(fling_id);
    fling_id = 0;
    fling_v = 0.f;
    return false;
  }
  field_sync();
  core_emit_scroll(fling_id);
  return true;
}

// ---------- 跨平台键盘焦点环、拼音预编辑回车保护与快捷键派发 ----------
uint32_t core_next_field(uint32_t from, bool back) {
  uint32_t first = 0, last = 0, prev = 0, next = 0, id = 1;
  bool seen = false;
  while (id) {
    Node *n = &g_nodes[id];
    bool hide = node_gone(n);
    if (n->kind == K_INPUT && !hide && core_in_modal_scope(id)) {
      if (!first) first = id;
      if (id == from) seen = true;
      else if (!seen) prev = id;
      else if (!next) next = id;
      last = id;
    }
    if (n->first && !hide) {
      id = n->first;
      continue;
    }
    while (id && !g_nodes[id].next) id = g_nodes[id].parent;
    if (id) id = g_nodes[id].next;
  }
  return back ? (prev ? prev : last) : (next ? next : first);
}

static bool is_native_edit_chord(const char *key, uint32_t mods) {
  if (!(mods & KMOD_PRIMARY) || (mods & KMOD_ALT) || !key || key[1] != 0) return false;
  char c = key[0];
  return c == 'a' || c == 'c' || c == 'v' || c == 'x' || c == 'z' || c == 'y';
}

bool core_key(const char *key, uint32_t mods) {
  if (!key || !key[0]) return false;
  uint32_t klen = (uint32_t)strlen(key);
  if (g_field && plat_edit_composing()) return false;
  if (!strcmp(key, "Tab") && !(mods & (KMOD_CTRL | KMOD_META | KMOD_ALT))) {
    uint32_t n = core_next_field(g_field, (mods & KMOD_SHIFT) != 0);
    if (n) field_enter(n);
    return n != 0 || core_modal_root() != 0;
  }
  if (g_field && core_alive(g_field)) {
    if (!strcmp(key, "Escape") && !(mods & (KMOD_CTRL | KMOD_META | KMOD_ALT))) {
      uint32_t was = g_field;
      field_leave(true);
      host_emit(EV_KEY, was, mods, "Escape", 6);
      return true;
    }
    if (!strcmp(key, "Enter") && !(mods & (KMOD_CTRL | KMOD_META | KMOD_ALT))) {
      if (is_multi_input(&g_nodes[g_field])) return false;
      field_changed();
      host_emit(EV_KEY, g_field, mods, "Enter", 5);
      return true;
    }
    if (is_native_edit_chord(key, mods)) return false;
    bool is_fn = key[0] == 'F' && key[1] >= '1' && key[1] <= '9' && (key[2] == 0 || (key[2] >= '0' && key[2] <= '2' && key[3] == 0));
    if ((mods & (KMOD_PRIMARY | KMOD_CTRL | KMOD_META | KMOD_ALT)) || is_fn) {
      field_changed();
      host_emit(EV_KEY, g_field, mods, key, klen);
      return true;
    }
    return false;
  }
  host_emit(EV_KEY, 0, mods, key, klen);
  return true;
}
