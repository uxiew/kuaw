// 细粒度脏矩形代数累加器：维护最多 KDAMAGE_MAX=4 个两两不相交的物理整像素子矩形与延迟求值脏节点队列。
#include "internal.h"

// 都在当前窗口里：换了窗口，这几个名字指的就是另一份
#define dmg_r (g_kw->dmg)
#define dmg_n (g_kw->dmg_n)
#define dmg_page_bg (g_kw->dmg_bg)
#define dirty_ids (g_kw->dirty)
#define dirty_n (g_kw->dirty_n)
#define dirty_cap (g_kw->dirty_cap)
#define dmg_full (g_kw->dmg_full)

bool core_dmg_is_full(void) { return dmg_full; }

void core_dmg_reset(void) {
  dmg_full = true;
  dmg_n = 0;
  for (uint32_t i = 0; i < dirty_n; i++)
    if (dirty_ids[i] < g_cap) g_nodes[dirty_ids[i]].damaged = 0;
  dirty_n = 0;
  dmg_page_bg = 0xffffffffu;
}

static float rect_area(const float r[4]) { return fmaxf(0.f, r[2] - r[0]) * fmaxf(0.f, r[3] - r[1]); }
static void rect_union(const float a[4], const float b[4], float out[4]) {
  out[0] = fminf(a[0], b[0]);
  out[1] = fminf(a[1], b[1]);
  out[2] = fmaxf(a[2], b[2]);
  out[3] = fmaxf(a[3], b[3]);
}
static bool rect_overlaps(const float a[4], const float b[4]) {
  return a[0] < b[2] && a[2] > b[0] && a[1] < b[3] && a[3] > b[1];
}
static bool rect_contains(const float a[4], const float b[4]) {
  return a[0] <= b[0] && a[1] <= b[1] && a[2] >= b[2] && a[3] >= b[3];
}

static void dmg_insert(float a[4]) {
  if (dmg_full || a[2] <= a[0] || a[3] <= a[1]) return;
restart:
  for (uint32_t i = 0; i < dmg_n; i++) {
    float *b = dmg_r[i];
    if (rect_contains(b, a)) return;
    if (rect_contains(a, b)) {
      memcpy(b, dmg_r[--dmg_n], sizeof(float[4]));
      goto restart;
    }
    if (!rect_overlaps(a, b)) continue;
    // 单边三侧被 b 覆盖时直接削掉重叠条，避免 L/T 形交叉膨胀为整窗外包框
    if (a[0] >= b[0] && a[2] <= b[2]) {
      if (a[1] < b[1] && a[3] <= b[3]) { a[3] = b[1]; if (a[3] <= a[1]) return; goto restart; }
      if (a[1] >= b[1] && a[3] > b[3]) { a[1] = b[3]; if (a[3] <= a[1]) return; goto restart; }
    }
    if (a[1] >= b[1] && a[3] <= b[3]) {
      if (a[0] < b[0] && a[2] <= b[2]) { a[2] = b[0]; if (a[2] <= a[0]) return; goto restart; }
      if (a[0] >= b[0] && a[2] > b[2]) { a[0] = b[2]; if (a[2] <= a[0]) return; goto restart; }
    }
    float u[4];
    rect_union(a, b, u);
    memcpy(a, u, sizeof(float[4]));
    memcpy(b, dmg_r[--dmg_n], sizeof(float[4]));
    goto restart;
  }
  if (dmg_n < KDAMAGE_MAX) {
    memcpy(dmg_r[dmg_n++], a, sizeof(float[4]));
    return;
  }
  // 已有 4 个互不重叠槽位且新来第 5 个：挑选合并后新增空白面积最小的一对做并集，再重新走不相交归并
  float cand[KDAMAGE_MAX + 1][4];
  for (uint32_t i = 0; i < KDAMAGE_MAX; i++) memcpy(cand[i], dmg_r[i], sizeof(float[4]));
  memcpy(cand[KDAMAGE_MAX], a, sizeof(float[4]));
  uint32_t best_p = 0, best_q = 1;
  float best_waste = 1e30f;
  for (uint32_t p = 0; p < KDAMAGE_MAX + 1; p++) {
    float ap = rect_area(cand[p]);
    for (uint32_t q = p + 1; q < KDAMAGE_MAX + 1; q++) {
      float u[4];
      rect_union(cand[p], cand[q], u);
      float waste = rect_area(u) - ap - rect_area(cand[q]);
      if (waste < best_waste) {
        best_waste = waste;
        best_p = p;
        best_q = q;
      }
    }
  }
  float merged[4];
  rect_union(cand[best_p], cand[best_q], merged);
  dmg_n = 0;
  for (uint32_t i = 0; i < KDAMAGE_MAX + 1; i++) {
    if (i == best_p || i == best_q) continue;
    memcpy(dmg_r[dmg_n++], cand[i], sizeof(float[4]));
  }
  memcpy(a, merged, sizeof(float[4]));
  goto restart;
}

void core_dmg_add_clipped(const float box[4], const float clip[4]) {
  if (dmg_full) return;
  float x0 = fmaxf(box[0], clip[0]), y0 = fmaxf(box[1], clip[1]);
  float x1 = fminf(box[0] + box[2], clip[0] + clip[2]);
  float y1 = fminf(box[1] + box[3], clip[1] + clip[3]);
  if (!isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1) || x1 <= x0 || y1 <= y0) return;
  float cur_scale = core_cur_scale();
  float s = cur_scale > 0.f ? cur_scale : 1.f;
  float a[4] = {
    floorf((x0 - 2.f) * s) / s,
    floorf((y0 - 2.f) * s) / s,
    ceilf((x1 + 2.f) * s) / s,
    ceilf((y1 + 2.f) * s) / s,
  };
  dmg_insert(a);
}

static void dmg_subtree_walk(uint32_t id) {
  if (dmg_full || !core_alive(id) || (g_nodes[id].flags & NF_HIDE)) return;
  if (core_is_root(id)) {
    core_damage_all();
    return;
  }
  if (core_node_draws_or_clips(&g_nodes[id])) {
    float box[4], clip[4];
    if (core_paint_box(id, box, clip)) core_dmg_add_clipped(box, clip);
    return;
  }
  for (uint32_t c = g_nodes[id].first; c; c = g_nodes[c].next) dmg_subtree_walk(c);
}

static void dmg_node(uint32_t id, uint8_t mode) {
  if (dmg_full || !core_alive(id)) return;
  if (core_is_root(id)) {
    core_damage_all();
    return;
  }
  if (mode == DMG_SUBTREE) {
    dmg_subtree_walk(id);
    return;
  }
  float box[4], clip[4];
  const KStyleMore *e = more_of(&g_nodes[id]);
  bool wide = g_nodes[id].anim || (e && e->mask & (KX_SHADOW | KX_Z)); // 阴影在框外面；换层级时伸出去的子元素也要重画
  if ((wide ? core_paint_box : core_box)(id, box, clip)) core_dmg_add_clipped(box, clip);
}

// 下面这些按节点报脏，节点不一定在当前窗口里（比如鼠标从一个窗口移到另一个，两边的悬停都要变）
void core_dmg_node(uint32_t id, uint8_t mode) {
  KWin *was = core_goto(id);
  dmg_node(id, mode);
  g_kw = was;
}
void core_dmg_before(uint32_t id, uint8_t mode) { core_dmg_node(id, mode); }

static void dmg_queue(uint32_t id, uint8_t mode) {
  if (dmg_full || !core_alive(id)) return;
  if (core_is_root(id)) {
    core_damage_all();
    return;
  }
  Node *n = &g_nodes[id];
  if (n->damaged >= mode) return;
  if (!n->damaged) {
    if (dirty_n == dirty_cap) {
      dirty_cap = dirty_cap ? dirty_cap * 2 : 64;
      dirty_ids = realloc(dirty_ids, dirty_cap * sizeof *dirty_ids);
    }
    dirty_ids[dirty_n++] = id;
  }
  n->damaged = mode;
}

void core_dmg_queue(uint32_t id, uint8_t mode) {
  KWin *was = core_goto(id);
  dmg_queue(id, mode);
  g_kw = was;
}

static void dmg_flush_pending(void) {
  uint32_t top = g_kw->root, bg = core_alive(top) ? bg_of(&g_nodes[top]) : 0u;
  for (uint32_t k = core_alive(top) ? g_nodes[top].first : 0; k && !(bg & 255u); k = g_nodes[k].next)
    if (!(g_nodes[k].flags & NF_HIDE)) bg = bg_of(&g_nodes[k]);
  if (bg != dmg_page_bg) {
    dmg_page_bg = bg;
    if (!dmg_full) core_damage_all();
  }
  if (dmg_full) {
    for (uint32_t i = 0; i < dirty_n; i++)
      if (dirty_ids[i] < g_cap) g_nodes[dirty_ids[i]].damaged = 0;
    dirty_n = 0;
    dmg_n = 0;
    return;
  }
  for (uint32_t i = 0; i < dirty_n; i++) {
    uint32_t id = dirty_ids[i];
    if (!core_alive(id) || (g_win_n > 1 && core_win_at(core_win_of(id)) != g_kw)) continue; // 搬去别的窗口了，归那边管
    uint8_t m = g_nodes[id].damaged;
    g_nodes[id].damaged = 0;
    if (m) dmg_node(id, m);
  }
  dirty_n = 0;
}

void core_damage_all(void) {
  dmg_full = true;
  dmg_n = 0;
  for (uint32_t i = 0; i < dirty_n; i++)
    if (dirty_ids[i] < g_cap) g_nodes[dirty_ids[i]].damaged = 0;
  dirty_n = 0;
}

void core_damage_node(uint32_t id) {
  core_dmg_before(id, DMG_SELF);
  core_dmg_queue(id, DMG_SELF);
}

void core_notify_damage(uint32_t id) {
  core_dmg_before(id, DMG_SELF);
  core_dmg_queue(id, DMG_SELF);
  plat_damage(id);
}

void core_notify_subtree_damage(uint32_t id) {
  core_dmg_before(id, DMG_SUBTREE);
  core_dmg_queue(id, DMG_SUBTREE);
  plat_damage(id);
}

static void paint_now(uint32_t id) {
  if (dmg_full || !core_alive(id)) return;
  if (core_is_root(id)) {
    core_damage_all();
    return;
  }
  float box[4], clip[4];
  if (core_paint_box(id, box, clip)) core_dmg_add_clipped(box, clip);
}

void core_damage_paint_now(uint32_t id) {
  KWin *was = core_goto(id);
  paint_now(id);
  g_kw = was;
}

bool core_peek_damage(float w, float h, KDamage *out) {
  if (out) memset(out, 0, sizeof *out);
  if (!(w > 0.f && h > 0.f)) return false;
  dmg_flush_pending();
  if (dmg_full) {
    if (out) {
      out->full = true;
      out->count = 1;
      out->rects[0][2] = out->bounds[2] = w;
      out->rects[0][3] = out->bounds[3] = h;
    }
    return true;
  }
  float cur_scale = core_cur_scale();
  float s = cur_scale > 0.f ? cur_scale : 1.f;
  float bx0 = 1e9f, by0 = 1e9f, bx1 = -1e9f, by1 = -1e9f, area = 0.f;
  uint32_t n = 0;
  for (uint32_t i = 0; i < dmg_n; i++) {
    float x0 = fmaxf(0.f, floorf(dmg_r[i][0] * s) / s);
    float y0 = fmaxf(0.f, floorf(dmg_r[i][1] * s) / s);
    float x1 = fminf(w, ceilf(dmg_r[i][2] * s) / s);
    float y1 = fminf(h, ceilf(dmg_r[i][3] * s) / s);
    if (x1 <= x0 || y1 <= y0) continue;
    if (out) {
      out->rects[n][0] = x0;
      out->rects[n][1] = y0;
      out->rects[n][2] = x1 - x0;
      out->rects[n][3] = y1 - y0;
    }
    bx0 = fminf(bx0, x0);
    by0 = fminf(by0, y0);
    bx1 = fmaxf(bx1, x1);
    by1 = fmaxf(by1, y1);
    area += (x1 - x0) * (y1 - y0);
    n++;
  }
  if (!n) return false;
  if (area >= w * h * 0.85f) {
    if (out) {
      memset(out, 0, sizeof *out);
      out->full = true;
      out->count = 1;
      out->rects[0][2] = out->bounds[2] = w;
      out->rects[0][3] = out->bounds[3] = h;
    }
    return true;
  }
  if (out) {
    out->full = false;
    out->count = n;
    out->bounds[0] = bx0;
    out->bounds[1] = by0;
    out->bounds[2] = bx1 - bx0;
    out->bounds[3] = by1 - by0;
  }
  return true;
}

bool core_take_damage(float w, float h, KDamage *out) {
  bool any = core_peek_damage(w, h, out);
  dmg_full = false;
  dmg_n = 0;
  return any;
}
