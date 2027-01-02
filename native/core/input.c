// 跨平台交互引擎：命中检测、LCA 零抖动悬停链、滚动条/分栏条拖拽、滚轮/右键冒泡、8-DIP 触屏防误触、120Hz 指数衰减惯性与拼音安全键盘引擎。
#include "internal.h"
#include <stdio.h>

enum { DRAG_NONE = 0, DRAG_BAR = 1, DRAG_SPLIT = 2, DRAG_NODE = 3, DRAG_SEL = 4, DRAG_SURF = 5 };
enum { TOUCH_IDLE = 0, TOUCH_PENDING = 1, TOUCH_PAN = 2, TOUCH_SPLIT = 3 };

uint32_t g_hot_leaf, g_down_node;
bool g_touch_press;
static int drag_kind, touch_mode, touch_hn, hot_depth;
static uint32_t drag_id, hot_bar, hot_split, touch_deep, touch_click, touch_pan_id, fling_id, g_ptr_mods;
static uint32_t grab_id, grab_sc; // grab_id：按在一个 NF_LAZY 上，还没移够距离；grab_sc：它在哪个滚动容器里
static bool grab_pure;
static uint32_t g_interact = INTERACT_ALL;
static float grab_s0;
static float drag_p0, drag_v0, touch_x0, touch_y0, touch_last_y, fling_v;
static uint64_t fling_t;
static bool touch_stopped_fling;
static struct {
  float y;
  uint64_t t;
} touch_hist[8];
static uint32_t hot_chain[MAX_DEPTH];
static struct {
  uint32_t id, anchor, focus, word_lo, word_hi, click_id;
  uint8_t gran, clicks;
  float click_x, click_y;
  uint64_t click_t;
} g_sel;

bool core_bar_is_active(uint32_t id) {
  return id == hot_bar || (drag_kind == DRAG_BAR && drag_id == id);
}

static void set_down_node(uint32_t next, bool touch) {
  uint32_t was = g_down_node;
  bool next_tp = next ? touch : false;
  if (was == next && g_touch_press == next_tp) return;
  uint16_t prev_was = core_alive(was) ? active_sid(&g_nodes[was]) : 0;
  uint16_t prev_next = core_alive(next) ? active_sid(&g_nodes[next]) : 0;
  g_down_node = next;
  g_touch_press = next_tp;
  if (core_alive(was)) {
    core_apply_visual_style(was, prev_was);
    core_notify_damage(was);
  }
  if (core_alive(next) && next != was) {
    core_apply_visual_style(next, prev_next);
    core_notify_damage(next);
  }
}

void core_forget_interaction(uint32_t id) {
  if (id == g_hot_leaf) g_hot_leaf = 0;
  if (id == g_down_node) g_down_node = 0, g_touch_press = false;
  if (id == hot_bar) hot_bar = 0;
  if (id == hot_split) hot_split = 0;
  if (id == drag_id) drag_kind = DRAG_NONE, drag_id = 0;
  if (id == grab_id) grab_id = 0, grab_pure = false;
  if (id == grab_sc) grab_sc = 0;
  if (id == g_sel.id) g_sel.id = g_sel.anchor = g_sel.focus = 0, g_sel.gran = 0;
  if (id == g_sel.click_id) g_sel.click_id = 0, g_sel.clicks = 0;
  if (id == touch_deep) touch_deep = 0;
  if (id == touch_click) touch_click = 0;
  if (id == touch_pan_id) touch_pan_id = 0;
  if (id == fling_id) fling_id = 0, fling_v = 0.f;
  for (int i = 0; i < hot_depth; i++)
    if (hot_chain[i] == id) hot_chain[i] = 0;
}

void core_reset_interaction(void) {
  g_hot_leaf = g_down_node = hot_bar = hot_split = drag_id = g_ptr_mods = 0;
  g_touch_press = false;
  touch_deep = touch_click = touch_pan_id = fling_id = 0;
  grab_id = grab_sc = 0;
  grab_pure = false;
  g_interact = INTERACT_ALL;
  drag_kind = DRAG_NONE;
  touch_mode = TOUCH_IDLE;
  touch_hn = 0;
  fling_v = 0.f;
  touch_stopped_fling = false;
  hot_depth = 0;
  memset(&g_sel, 0, sizeof g_sel);
}

void core_set_interact(uint32_t mask) {
  uint32_t next = mask & INTERACT_ALL;
  uint32_t diff = g_interact ^ next;
  g_interact = next;
  if (diff & INTERACT_HOVER) core_damage_all();
}
uint32_t core_interact(void) { return g_interact; }

void core_set_mods(uint32_t mods) { g_ptr_mods = mods; }
uint32_t core_mods(void) { return g_ptr_mods; }

static bool node_captures_point(const Node *n) {
  const KStyle *s = style_of(n);
  return n->kind != K_BOX || (n->flags & (NF_CLICK | NF_HOVER | NF_CTX | NF_DRAG)) != 0 ||
         s->bg != 0 || has_border(n);
}

static bool in_node(const Node *n, float x, float y) { return x >= n->x && x < n->x + n->w && y >= n->y && y < n->y + n->h; }

// 这棵子树里有没有接得住鼠标的东西在这一点上。伸到框外面的也算：看得见就该点得中；滚动区、正在收拢的面板会裁掉外面的，不算
static bool subtree_hits(uint32_t id, float x, float y, int depth) {
  if (depth > MAX_DEPTH) return false;
  const Node *n = &g_nodes[id];
  if (node_gone(n) || !core_anim_unmap(n, &x, &y)) return false;
  if (in_node(n, x, y)) {
    if (node_captures_point(n)) return true;
  } else if (!n->out || anim_clips(n)) return false;
  float s = 0.f;
  if (core_has_scroll(n, &s)) y += s;
  for (uint32_t c = n->last; c; c = g_nodes[c].prev)
    if (subtree_hits(c, x, y, depth + 1)) return true;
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
  uint32_t n = kuaw_fmt_nums(buf, sizeof buf, "1,1,1,1", (float[]){dx, dy, x, y});
  if (n) host_emit(EV_DRAG, id, phase, buf, n);
}
static bool is_lazy(uint32_t id) { return (g_nodes[id].flags & NF_LAZY) != 0; }
// 拖着的时候滚了滚轮：内容走了多远，位移就补多少，业务拿到的才是相对列表的位移，不是相对窗口的
static void say_drag(uint32_t id, uint32_t phase, float x, float y) {
  emit_drag(id, phase, x - drag_p0, y - drag_v0 + (core_alive(grab_sc) ? core_scroll_pos(grab_sc) - grab_s0 : 0.f), x, y);
}
bool core_drag_cancel(void) {
  if (drag_kind != DRAG_NODE || !core_alive(drag_id) || !is_lazy(drag_id)) return false;
  uint32_t id = drag_id;
  drag_kind = DRAG_NONE;
  drag_id = 0;
  emit_drag(id, 3, 0.f, 0.f, drag_p0, drag_v0);
  return true;
}

// 单次下钻：同时找出最深可见节点 deep、最内层可点节点 click_out、最内层滚动容器 scroll_out
static uint32_t walk_at(float x, float y, uint32_t *click_out, uint32_t *scroll_out) {
  uint32_t click = 0, scr = 0, deep = 0, id = g_kw->root;
  if (!core_alive(id) || node_gone(&g_nodes[id]) || !core_anim_unmap(&g_nodes[id], &x, &y)) {
    if (click_out) *click_out = 0;
    if (scroll_out) *scroll_out = 0;
    return 0;
  }
  bool in = true; // 点在不在 id 自己的框里
  while (id) {
    Node *n = &g_nodes[id];
    deep = id;
    if ((n->flags & NF_CLICK) || n->kind == K_INPUT) click = id;
    float s;
    if (core_has_scroll(n, &s)) {
      scr = id;
      y += s;
    }
    uint32_t k = core_next_below(n, 0);
    for (; k; k = core_next_below(n, k)) {
      Node *c = &g_nodes[k];
      float cx = x, cy = y;
      if (node_gone(c) || !core_anim_unmap(c, &cx, &cy)) continue;
      bool cin = in_node(c, cx, cy);
      if (!cin && !c->out) continue;
      // 框里的空白也算这个框的；框外面只有真画了东西、能点的地方才算，不然会挡住旁边的
      if ((!in || !cin || (c->flags & NF_FLOAT)) && !subtree_hits(k, x, y, 0)) continue;
      x = cx, y = cy, in = cin;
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
    bool in = g_nodes[id].sc != NULL;
    float right = box[0] + box[2] - (in ? bw_of(&g_nodes[id], 1) : 0.f);
    if (x < right - 11.f || x >= right) continue;
    float dy = box[1] - g_nodes[id].y, ty = th[1] + dy;
    if (on_thumb) *on_thumb = y >= ty && y <= ty + th[3];
    if (thumb_y) *thumb_y = ty;
    if (thumb_h) *thumb_h = th[3];
    if (track_y) *track_y = box[1] + (in ? bw_of(&g_nodes[id], 2) : 0.f);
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
    if (core_auto_tint_node(&g_nodes[id]) || g_nodes[id].hsid || g_nodes[id].psid) {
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
    if (core_auto_tint_node(&g_nodes[id]) || g_nodes[id].hsid || g_nodes[id].psid) {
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

// ---------- 静态文本零控件鼠标划词选区与外部文件拖放 ----------
bool core_is_selectable(uint32_t id) {
  if (!core_alive(id) || g_nodes[id].kind != K_TEXT || !core_in_modal_scope(id)) return false;
  bool has_flag = false;
  for (uint32_t k = id; k; k = g_nodes[k].parent) {
    if (node_gone(&g_nodes[k])) return false;
    if (g_nodes[k].flags & NF_SELECT) has_flag = true;
  }
  return has_flag;
}

bool core_selection_range(uint32_t id, uint32_t *lo_out, uint32_t *hi_out) {
  if (!id || g_sel.id != id || !core_is_selectable(id)) return false;
  const Node *n = &g_nodes[id];
  if (!n->text || !n->len) return false;
  uint32_t a = core_u8_snap(n->text, n->len, g_sel.anchor);
  uint32_t b = core_u8_snap(n->text, n->len, g_sel.focus);
  uint32_t lo = a < b ? a : b, hi = a < b ? b : a;
  if (lo >= hi) return false;
  if (lo_out) *lo_out = lo;
  if (hi_out) *hi_out = hi;
  return true;
}

const char *core_selected_text(uint32_t *len_out, uint32_t *id_out) {
  uint32_t lo = 0, hi = 0;
  if (g_sel.id && core_selection_range(g_sel.id, &lo, &hi)) {
    if (len_out) *len_out = hi - lo;
    if (id_out) *id_out = g_sel.id;
    return g_nodes[g_sel.id].text + lo;
  }
  if (len_out) *len_out = 0;
  if (id_out) *id_out = 0;
  return "";
}

void core_clear_selection(void) {
  uint32_t was_id = g_sel.id;
  bool had_paint = was_id && g_sel.anchor != g_sel.focus && core_alive(was_id);
  g_sel.id = g_sel.anchor = g_sel.focus = g_sel.word_lo = g_sel.word_hi = 0;
  g_sel.gran = 0;
  if (drag_kind == DRAG_SEL) drag_kind = DRAG_NONE, drag_id = 0;
  if (had_paint) core_notify_damage(was_id);
}

void core_clear_selection_on(uint32_t id) {
  if (id && g_sel.id == id) core_clear_selection();
}

void core_validate_selection(void) {
  if (g_sel.id && !core_is_selectable(g_sel.id)) core_clear_selection();
}

bool core_select_range(uint32_t id, uint32_t anchor, uint32_t focus) {
  if (!core_is_selectable(id)) return false;
  const Node *n = &g_nodes[id];
  uint32_t a = n->text ? core_u8_snap(n->text, n->len, anchor) : 0;
  uint32_t b = n->text ? core_u8_snap(n->text, n->len, focus) : 0;
  if (g_sel.id && g_sel.id != id) core_clear_selection();
  bool changed = g_sel.id != id || g_sel.anchor != a || g_sel.focus != b;
  g_sel.id = id;
  g_sel.anchor = a;
  g_sel.focus = b;
  g_sel.gran = 0;
  if (changed) core_notify_damage(id);
  return true;
}

bool core_select_all(uint32_t id) {
  if (!core_is_selectable(id) || !g_nodes[id].len) return false;
  return core_select_range(id, 0, g_nodes[id].len);
}

static uint32_t u8_decode_cp(const char *s, uint32_t n, uint32_t i, uint32_t *next_i) {
  uint8_t c = (uint8_t)s[i];
  if (c < 0x80u) { *next_i = i + 1; return c; }
  if ((c & 0xe0u) == 0xc0u && i + 2 <= n) {
    *next_i = i + 2;
    return ((uint32_t)(c & 0x1fu) << 6) | ((uint8_t)s[i + 1] & 0x3fu);
  }
  if ((c & 0xf0u) == 0xe0u && i + 3 <= n) {
    *next_i = i + 3;
    return ((uint32_t)(c & 0x0fu) << 12) | (((uint32_t)((uint8_t)s[i + 1] & 0x3fu)) << 6) | ((uint8_t)s[i + 2] & 0x3fu);
  }
  if ((c & 0xf8u) == 0xf0u && i + 4 <= n) {
    *next_i = i + 4;
    return ((uint32_t)(c & 0x07u) << 18) | (((uint32_t)((uint8_t)s[i + 1] & 0x3fu)) << 12) |
           (((uint32_t)((uint8_t)s[i + 2] & 0x3fu)) << 6) | ((uint8_t)s[i + 3] & 0x3fu);
  }
  *next_i = i + 1;
  return c;
}

static int cp_word_class(uint32_t cp) {
  if (cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' || cp == 0x3000u) return 3;
  if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9') || cp == '_' ||
      (cp >= 0x00C0u && cp <= 0x02AFu && cp != 0x00D7u && cp != 0x00F7u))
    return 1;
  if ((cp >= 0x4E00u && cp <= 0x9FFFu) || (cp >= 0x3400u && cp <= 0x4DBFu) ||
      (cp >= 0x3040u && cp <= 0x30FFu) || (cp >= 0xAC00u && cp <= 0xD7AFu))
    return 2;
  return 4;
}

static void sel_word_bounds(const char *s, uint32_t n, uint32_t off, uint32_t *lo_out, uint32_t *hi_out) {
  if (!s || !n) { *lo_out = *hi_out = 0; return; }
  off = core_u8_snap(s, n, off);
  // 扫描全串码点起止表以 O(N) 双向定界，避免 UTF-8 反向回扫歧义
  uint32_t cur = 0, prev_st = 0, prev_ed = 0;
  int prev_cls = 0;
  bool have_prev = false;
  uint32_t pick_st = 0, pick_ed = 0;
  int pick_cls = 0;
  while (cur < n) {
    uint32_t nxt = cur, cp = u8_decode_cp(s, n, cur, &nxt);
    int cls = cp_word_class(cp);
    if (cur == off) {
      if (have_prev && (cls == 3 || cls == 4) && (prev_cls == 1 || prev_cls == 2)) {
        pick_st = prev_st; pick_ed = prev_ed; pick_cls = prev_cls;
      } else {
        pick_st = cur; pick_ed = nxt; pick_cls = cls;
      }
      break;
    }
    prev_st = cur; prev_ed = nxt; prev_cls = cls; have_prev = true;
    cur = nxt;
  }
  if (!pick_cls) {
    if (!have_prev) { *lo_out = *hi_out = 0; return; }
    pick_st = prev_st; pick_ed = prev_ed; pick_cls = prev_cls;
  }
  if (pick_cls == 4) {
    // 标点/Emoji：仅吃掉紧跟其后的变体选择符或零宽连接合并码点
    uint32_t ed = pick_ed;
    while (ed < n) {
      uint32_t nxt = ed, cp = u8_decode_cp(s, n, ed, &nxt);
      if (cp == 0xFE0Fu || cp == 0xFE0Eu || (cp >= 0x0300u && cp <= 0x036Fu)) ed = nxt;
      else break;
    }
    *lo_out = pick_st;
    *hi_out = ed;
    return;
  }
  uint32_t run_st = 0, run_ed = 0;
  bool in_run = false;
  cur = 0;
  while (cur < n) {
    uint32_t nxt = cur, cp = u8_decode_cp(s, n, cur, &nxt);
    int cls = cp_word_class(cp);
    if (cls == pick_cls) {
      if (!in_run) { run_st = cur; in_run = true; }
      run_ed = nxt;
    } else {
      if (in_run && pick_st >= run_st && pick_ed <= run_ed) break;
      in_run = false;
    }
    cur = nxt;
  }
  *lo_out = in_run ? run_st : pick_st;
  *hi_out = in_run ? run_ed : pick_ed;
}

bool core_node_local(uint32_t id, float wx, float wy, float *lx_out, float *ly_out) {
  uint32_t chain[MAX_DEPTH];
  int d = 0;
  for (uint32_t k = id; k && d < MAX_DEPTH; k = g_nodes[k].parent) chain[d++] = k;
  if (!d || !core_is_root(chain[d - 1])) return false;
  float x = wx, y = wy;
  for (int i = d - 1; i >= 0; i--) {
    const Node *n = &g_nodes[chain[i]];
    if (!core_anim_unmap(n, &x, &y)) return false;
    if (i > 0) {
      float s = 0.f;
      if (core_has_scroll(n, &s)) y += s;
    }
  }
  float ix = 0.f, iy = 0.f, iw = 0.f, ih = 0.f;
  core_inner(&g_nodes[id], &ix, &iy, &iw, &ih);
  *lx_out = x - ix;
  *ly_out = y - iy;
  return true;
}

static uint32_t hit_node_text(uint32_t id, float wx, float wy) {
  const Node *n = &g_nodes[id];
  if (!n->text || !n->len) return 0;
  float lx = 0.f, ly = 0.f;
  if (!core_node_local(id, wx, wy, &lx, &ly)) return 0;
  return core_u8_snap(n->text, n->len, plat_text_hit(id, lx, ly));
}

uint32_t core_file_drop(uint32_t phase, float x, float y, const char *paths, uint32_t len) {
  if (phase < DROP_OVER || phase > DROP_DROP) return 0;
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  if (!deep || !core_in_modal_scope(deep)) {
    uint32_t m = core_modal_root();
    deep = m ? m : g_kw->root;
  }
  if (!paths) len = 0;
  while (len > 0 && (paths[len - 1] == '\n' || paths[len - 1] == '\r')) len--;
  if (phase == DROP_DROP && len == 0) return 0;
  char *buf = malloc((size_t)len + 48);
  if (!buf) return 0;
  uint32_t h = kuaw_fmt_nums(buf, 48, "1,1\n", (float[]){x, y});
  if (len) memcpy(buf + h, paths, len);
  host_emit(EV_DROP, deep, phase, buf, h + len);
  free(buf);
  return deep;
}

bool core_dragging(void) { return drag_kind != DRAG_NONE || grab_id; }

static bool is_sub_of(uint32_t id, uint32_t anc) {
  for (uint32_t k = id; k; k = g_nodes[k].parent)
    if (k == anc) return true;
  return false;
}

static int splitter_cursor(uint32_t id) {
  return g_nodes[id].w > g_nodes[id].h ? CUR_ROW_RESIZE : CUR_COL_RESIZE;
}

bool core_can_window_drag(float x, float y) {
  if (core_dragging() || g_field || g_kw->modal) return false;
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  if (!deep || click || !core_in_modal_scope(deep)) return false;
  if (find_bar_at(x, y, deep, NULL, NULL, NULL, NULL, NULL)) return false;
  if (find_drag_node(deep) || find_split_at(g_kw->root, x, y, NULL)) return false;
  if (core_is_surface(deep) || core_is_selectable(deep)) return false;
  for (uint32_t k = deep; k; k = g_nodes[k].parent) {
    uint8_t kd = g_nodes[k].kind, rl = g_nodes[k].role;
    if (kd == K_BUTTON || kd == K_INPUT || rl == AX_BUTTON || rl == AX_INPUT || rl == AX_SPLITTER) return false;
  }
  return true;
}

int core_cursor(float x, float y) {
  if (drag_kind == DRAG_SEL && core_alive(drag_id)) return CUR_IBEAM;
  if (drag_kind == DRAG_NODE && core_alive(drag_id)) {
    if (g_nodes[drag_id].role == AX_SPLITTER) return splitter_cursor(drag_id);
    if (is_lazy(drag_id)) return (g_interact & INTERACT_CURSOR) ? CUR_GRABBING : CUR_ARROW;
    return CUR_COL_RESIZE;
  }
  if (drag_kind == DRAG_SPLIT && core_alive(drag_id)) return (style_of(&g_nodes[drag_id])->flags & S_ROW) ? CUR_COL_RESIZE : CUR_ROW_RESIZE;
  if (drag_kind == DRAG_BAR) return CUR_ARROW;
  if (drag_kind == DRAG_SURF) return core_surface_cursor(drag_id);
  if (grab_id && grab_pure && core_alive(grab_id) && (g_interact & INTERACT_CURSOR)) return CUR_GRABBING;
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  if (find_bar_at(x, y, deep, NULL, NULL, NULL, NULL, NULL)) return CUR_ARROW;
  uint32_t dn = find_drag_node(deep);
  if (dn && g_nodes[dn].role == AX_SPLITTER) return splitter_cursor(dn);
  if (dn && !is_lazy(dn)) return CUR_COL_RESIZE;
  if (dn && is_lazy(dn) && !(click && is_sub_of(click, dn)) && (g_interact & INTERACT_CURSOR)) return CUR_GRAB;
  uint32_t sp = find_split_at(g_kw->root, x, y, NULL);
  if (sp && nearest_float(sp) == nearest_float(deep)) return (style_of(&g_nodes[sp])->flags & S_ROW) ? CUR_COL_RESIZE : CUR_ROW_RESIZE;
  if (core_is_surface(deep)) return core_surface_cursor(deep);
  if (click && g_nodes[click].kind == K_INPUT) return CUR_IBEAM;
  if (!click && !dn && core_is_selectable(deep)) return CUR_IBEAM;
  return CUR_ARROW;
}

bool core_pointer_move(float x, float y, bool *need_layout) {
  if (need_layout) *need_layout = false;
  if (grab_id && hypotf(x - drag_p0, y - drag_v0) > 5.f) { // 移够了，从点击改成拖：松手时不能再触发点击
    drag_kind = DRAG_NODE;
    drag_id = grab_id;
    grab_id = 0;
    grab_pure = false;
    set_down_node(0, false);
    emit_drag(drag_id, 0, 0.f, 0.f, drag_p0, drag_v0);
  }
  if (drag_kind == DRAG_SURF) return core_surface_pointer(drag_id, SURF_DRAG, 0, x, y); // 拖出边界也照发：选区要能边拖边滚
  if (drag_kind == DRAG_SEL) {
    if (!core_is_selectable(drag_id)) {
      drag_kind = DRAG_NONE;
      drag_id = 0;
      return false;
    }
    if (g_sel.gran == 2) return false;
    uint32_t off = hit_node_text(drag_id, x, y), na = g_sel.anchor, nf = off;
    if (g_sel.gran == 1) {
      uint32_t w0 = 0, w1 = 0;
      sel_word_bounds(g_nodes[drag_id].text, g_nodes[drag_id].len, off, &w0, &w1);
      if (w0 < g_sel.word_lo) { na = g_sel.word_hi; nf = w0; }
      else { na = g_sel.word_lo; nf = w1; }
    }
    if (na == g_sel.anchor && nf == g_sel.focus) return false;
    g_sel.anchor = na;
    g_sel.focus = nf;
    core_notify_damage(drag_id);
    return true;
  }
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
    say_drag(drag_id, 1, x, y);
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
    float size = core_split_size(n, next);
    if (fabsf(next - n->sp->actual) < 0.2f && fabsf(size - n->sp->size) < (size < 1.f ? 1e-4f : 0.2f)) return false;
    n->sp->size = size;
    n->sp->dirty = true;
    char buf[24];
    host_emit(EV_SPLIT, drag_id, 0, buf, kuaw_fmt_nums(buf, sizeof buf, size < 1.f ? "4" : "1", &size));
    if (need_layout) *need_layout = true;
    return true;
  }
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  uint32_t nb = find_bar_at(x, y, deep, NULL, NULL, NULL, NULL, NULL);
  uint32_t dn = nb ? 0 : find_drag_node(deep);
  if (dn && is_lazy(dn)) dn = 0;
  uint32_t bar_node = 0, ns = (nb || dn) ? 0 : find_split_at(g_kw->root, x, y, &bar_node);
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
  if (!nb && !dn && !ns && core_is_surface(deep) && core_surface_pointer(deep, SURF_HOVER, 0, x, y)) dirty = true;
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
  grab_id = grab_sc = 0;
  grab_pure = false;
  if (dn && !is_lazy(dn)) {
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
  uint32_t sp_bar = 0, sp = find_split_at(g_kw->root, x, y, &sp_bar);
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
  if (core_is_surface(deep)) { // 点到表面才换焦点；点按钮、标签这些不会让终端丢焦点
    core_surface_focus(deep);
    set_down_node(0, false);
    update_hover_chain(deep, 0);
    core_surface_pointer(deep, SURF_DOWN, 0, x, y);
    drag_kind = DRAG_SURF;
    drag_id = deep;
    if (out_id) *out_id = deep;
    return DOWN_SURFACE;
  }
  if (click && g_nodes[click].kind == K_INPUT) {
    core_clear_selection();
    if (out_id) *out_id = click;
    return DOWN_INPUT;
  }
  field_leave(true);
  if (dn) {
    grab_id = dn;
    grab_pure = !(click && is_sub_of(click, dn));
    grab_sc = scr;
    grab_s0 = scr ? core_scroll_pos(scr) : 0.f;
    drag_p0 = x;
    drag_v0 = y;
  } else if (!click && core_is_selectable(deep)) {
    uint64_t now = kuaw_now();
    bool multi = !(g_ptr_mods & KMOD_SHIFT) && g_sel.click_id == deep && g_sel.click_t &&
                 now >= g_sel.click_t && (now - g_sel.click_t) <= 450000000ull &&
                 fabsf(x - g_sel.click_x) <= 6.f && fabsf(y - g_sel.click_y) <= 6.f;
    uint8_t cnt = multi ? (uint8_t)((g_sel.clicks % 3u) + 1u) : 1u;
    g_sel.click_id = deep;
    g_sel.click_t = now;
    g_sel.click_x = x;
    g_sel.click_y = y;
    g_sel.clicks = cnt;
    uint32_t off = hit_node_text(deep, x, y);
    if ((g_ptr_mods & KMOD_SHIFT) && g_sel.id == deep) {
      bool changed = g_sel.focus != off;
      g_sel.focus = off;
      g_sel.gran = 0;
      if (changed) core_notify_damage(deep);
    } else if (cnt == 2 && g_nodes[deep].len > 0) {
      uint32_t w0 = 0, w1 = 0;
      sel_word_bounds(g_nodes[deep].text, g_nodes[deep].len, off, &w0, &w1);
      if (g_sel.id && g_sel.id != deep) core_clear_selection();
      bool changed = g_sel.id != deep || g_sel.anchor != w0 || g_sel.focus != w1;
      g_sel.id = deep;
      g_sel.anchor = g_sel.word_lo = w0;
      g_sel.focus = g_sel.word_hi = w1;
      g_sel.gran = 1;
      if (changed) core_notify_damage(deep);
    } else if (cnt >= 3 && g_nodes[deep].len > 0) {
      if (g_sel.id && g_sel.id != deep) core_clear_selection();
      bool changed = g_sel.id != deep || g_sel.anchor != 0 || g_sel.focus != g_nodes[deep].len;
      g_sel.id = deep;
      g_sel.anchor = 0;
      g_sel.focus = g_nodes[deep].len;
      g_sel.gran = 2;
      if (changed) core_notify_damage(deep);
    } else {
      core_clear_selection();
      g_sel.id = deep;
      g_sel.anchor = g_sel.focus = off;
      g_sel.gran = 0;
    }
    set_down_node(0, false);
    drag_kind = DRAG_SEL;
    drag_id = deep;
    update_hover_chain(deep, 0);
    if (out_id) *out_id = deep;
    return DOWN_SELECT;
  }
  update_hover_chain(deep, 0);
  set_down_node(click, false);
  if (click) {
    uint32_t row_tmp = 0;
    if (core_row(click, &row_tmp)) core_clear_selection();
    core_notify_damage(click);
    if (out_id) *out_id = click;
    return DOWN_PRESS;
  }
  core_clear_selection();
  if (grab_id && out_id) *out_id = grab_id;
  return grab_id ? DOWN_DRAG : DOWN_NONE;
}

void core_pointer_up(float x, float y) {
  grab_id = 0;
  if (x < -1e8f && core_drag_cancel()) return; // 鼠标被系统收走了（弹出别的窗口、锁屏），不算松手
  if (drag_kind != DRAG_NONE) {
    int was_kind = drag_kind;
    uint32_t id = drag_id;
    drag_kind = DRAG_NONE;
    drag_id = 0;
    if (was_kind == DRAG_NODE && core_alive(id)) say_drag(id, 2, x, y);
    if (was_kind == DRAG_SURF) core_surface_pointer(id, SURF_UP, 0, x, y); // 要重画哪里由表面自己说
    else if (was_kind != DRAG_SEL && core_alive(id)) core_notify_damage(id);
    bool nl = false;
    core_pointer_move(x, y, &nl);
    return;
  }
  uint32_t was = g_down_node;
  set_down_node(0, false);
  if (!core_alive(was)) return;
  uint32_t list, now = core_hit(x, y, &list);
  if (now == was) core_press(was);
}

void core_pointer_leave(void) {
  if (drag_kind != DRAG_NONE) return;
  if (g_win_n > 1 && g_hot_leaf && core_win_at(core_win_of(g_hot_leaf)) != g_kw) return; // 已经移进别的窗口了，那边的悬停不能清
  if (core_alive(hot_bar)) core_notify_damage(hot_bar);
  hot_bar = hot_split = 0;
  update_hover_chain(0, 0);
}

bool core_wheel(float x, float y, float dy) {
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  if (core_is_surface(deep) && core_surface_wheel(deep, x, y, dy)) return true;
  for (uint32_t id = deep; id; id = g_nodes[id].parent) {
    float s;
    if (!core_has_scroll(&g_nodes[id], &s)) continue;
    if (core_scroll(id, s + dy)) {
      field_sync();
      core_emit_scroll(id);
      if (drag_kind == DRAG_NODE && id == grab_sc) say_drag(drag_id, 1, x, y);
      return true;
    }
  }
  return false;
}

bool core_context(float x, float y) {
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  if (!deep) return false;
  if (core_is_surface(deep) && core_surface_pointer(deep, SURF_DOWN, 1, x, y)) { // 终端里的程序自己要右键（开了鼠标上报），就不弹菜单
    core_surface_pointer(deep, SURF_UP, 1, x, y);
    return true;
  }
  char pos[32];
  uint32_t plen = kuaw_fmt_nums(pos, sizeof pos, "1,1", (float[]){x, y});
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
  grab_id = grab_sc = 0;
  if (dn && !is_lazy(dn)) {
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
  uint32_t sp_bar = 0, sp = find_split_pad(g_kw->root, x, y, 12.f, &sp_bar);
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
    set_down_node(click, true);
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
    if (g_down_node) set_down_node(0, false);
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
    set_down_node(0, false);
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
  set_down_node(0, false);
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
  uint32_t first = 0, last = 0, prev = 0, next = 0, id = g_kw->root;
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
  if (!strcmp(key, "Escape") && core_drag_cancel()) return true;
  if (g_surface && !(mods & KMOD_BACK)) return core_surface_key(&(KKey){.name = key, .text = "", .mods = mods}) != SURF_KEY_TEXT; // Tab、回车、方向键都归它，不做焦点跳转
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
  if (g_sel.id && core_is_selectable(g_sel.id)) {
    uint32_t lo = 0, hi = 0;
    bool has_range = core_selection_range(g_sel.id, &lo, &hi);
    if ((mods & KMOD_PRIMARY) && !(mods & (KMOD_ALT | KMOD_SHIFT)) && key[0] == 'c' && key[1] == 0 && has_range) {
      plat_cmd(0, CMD_CLIP_SET, 0, 0, g_nodes[g_sel.id].text + lo, hi - lo);
      return true;
    }
    if ((mods & KMOD_PRIMARY) && !(mods & (KMOD_ALT | KMOD_SHIFT)) && key[0] == 'a' && key[1] == 0 && g_nodes[g_sel.id].len > 0) {
      core_select_all(g_sel.id);
      return true;
    }
    if (!strcmp(key, "Escape") && !(mods & (KMOD_CTRL | KMOD_META | KMOD_ALT)) && has_range) {
      core_clear_selection();
      return true;
    }
  }
  host_emit(EV_KEY, g_kw->root == 1 ? 0 : g_kw->root, mods, key, klen); // 别的窗口报窗口编号，业务才知道是在哪个窗口按的
  return true;
}
