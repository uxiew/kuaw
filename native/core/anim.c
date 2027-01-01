// 属性动画引擎：业务只在开始时发一条 OP_ANIM，之后每一帧由宿主按垂直同步调 core_anim_tick，不再经过业务线程，
// 所以业务卡住时动画照样是顺的。
//
// 两类通道要分清：
// - 合成通道（不透明度、位移、缩放、底色）只影响"怎么画"，不改 n->x/y/w/h，一次重排都不会有；
// - 几何通道（宽、高）会真的改 Yoga 的尺寸，旁边的内容跟着让位，用来做折叠面板。
#include "internal.h"
#include <yoga/Yoga.h>

enum { C_OPACITY, C_TX, C_TY, C_SCALE, C_BG, C_W, C_H, C_ROTATE };
typedef struct {
  uint64_t t0;
  uint32_t id, from_bg, to_bg, cur_bg, from_fg, to_fg, cur_fg, from_bd, to_bd, cur_bd;
  uint16_t dur_ms;
} KTrans;
// 还在动的节点编号，紧挨着存。每帧只走这一张表：界面上有几万个静止节点时，一个动画的代价也不会变大
static uint32_t *run, run_n, run_cap;
static KTrans *trs;
static uint32_t tr_n, tr_cap;
static uint16_t g_trans_ms = 120;
static bool g_reduce;

static void clear_all_trans(void) {
  while (tr_n > 0) {
    uint32_t id = trs[tr_n - 1u].id;
    core_trans_drop(id);
    if (core_alive(id)) {
      core_damage_paint_now(id);
      plat_damage(id);
    }
  }
}
void core_set_reduce_motion(bool on) {
  g_reduce = on;
  if (on) clear_all_trans();
}
bool core_reduce_motion(void) {
  static int env = -1; // KUAW_REDUCE_MOTION=1/0 盖过系统设置，测试和排查用
  if (env < 0) {
    const char *s = getenv("KUAW_REDUCE_MOTION");
    env = !s || !*s ? 2 : *s != '0';
  }
  return env == 2 ? g_reduce : env == 1;
}
void core_set_trans_ms(uint16_t ms) {
  g_trans_ms = ms;
  if (!ms) clear_all_trans();
}
uint16_t core_trans_ms(void) { return g_trans_ms; }
bool core_animating(void) { return run_n > 0 || tr_n > 0; }

float core_ease(uint32_t kind, float u) {
  if (!(u > 0.f)) return 0.f;
  if (u >= 1.f) return 1.f; // 终点必须正好是 1，否则停下时差一点点，几何通道会看到最后一跳
  switch (kind) {
  case KEASE_EASE_OUT: return 1.f - (1.f - u) * (1.f - u) * (1.f - u);
  case KEASE_EASE_IN: return u * u * u;
  case KEASE_EASE_IN_OUT: return u < .5f ? 4.f * u * u * u : 1.f - 4.f * (1.f - u) * (1.f - u) * (1.f - u);
  case KEASE_SPRING: { // 欠阻尼弹簧的解析解：阻尼比 0.82，冲过头约 1%。固有频率取 7.93，到 u=1 时余震已经小于 0.3%
    const float wn = 7.93f, z = .82f, wd = wn * .57236f;
    return 1.f - expf(-z * wn * u) * (cosf(wd * u) + z * wn / wd * sinf(wd * u));
  }
  default: return u;
  }
}
static uint32_t mix_rgba(uint32_t a, uint32_t b, float t) {
  if (t == 1.f) return b;
  // 一头是"没有底色"（0，也就是透明的黑）：只让透明度变。照着黑色混的话，高亮褪掉的中途会发脏发黑
  if (!(a & 255)) a = b & ~255u;
  if (!(b & 255)) b = a & ~255u;
  uint32_t out = 0;
  for (int i = 0; i < 32; i += 8) {
    float x = (float)(a >> i & 255), y = (float)(b >> i & 255);
    out |= (uint32_t)(fminf(255.f, fmaxf(0.f, x + (y - x) * t)) + .5f) << i;
  }
  return out;
}

bool core_anim_valid(uint32_t mask, const uint32_t *v) {
  for (int c = 0; c < KANIM_CHANNELS; c++) {
    if (!(mask >> c & 1)) continue;
    for (int k = 0; k < 2; k++, v++) {
      float f;
      memcpy(&f, v, 4);
      if (c == C_BG) continue;
      if (!isfinite(f)) return false;
      if (c == C_TX || c == C_TY ? fabsf(f) > 1e5f : c == C_ROTATE ? fabsf(f) > 36000.f : c == C_SCALE ? f < 0.f || f > 100.f : c == C_OPACITY ? false : f < 0.f || f > 1e6f) return false;
    }
  }
  return true;
}

/** 把当前宽高写进 Yoga。样式里的最小尺寸、弹性伸缩、内边距都会顶住不让它收到 0，所以一起压下去；restyle 会整份恢复 */
void core_anim_sizes(uint32_t id) {
  static const YGEdge V[2] = {YGEdgeTop, YGEdgeBottom};
  Node *n = &g_nodes[id];
  const KAnim *a = n->anim;
  if (!a || !(a->mask & KANIM_GEO)) return;
  const KStyle *s = style_of(n);
  YGNodeRef y = n->yg;
  bool row = n->parent && (style_of(&g_nodes[n->parent])->flags & S_ROW);
  if (a->mask & (row ? KANIM_W : KANIM_H)) {
    YGNodeStyleSetFlexGrow(y, 0);
    YGNodeStyleSetFlexShrink(y, 0);
    YGNodeStyleSetFlexBasisAuto(y);
  }
  if (a->mask & KANIM_W) {
    YGNodeStyleSetMinWidth(y, 0);
    YGNodeStyleSetWidth(y, a->cur[C_W].f);
  }
  if (a->mask & KANIM_H) {
    YGNodeStyleSetMinHeight(y, 0);
    YGNodeStyleSetHeight(y, a->cur[C_H].f);
    float all = pad_of(n, 2) + pad_of(n, 3) + bw_of(n, 2) + bw_of(n, 3);
    if (all > 0.f && !n->sc && id != 1) {
      float k = fminf(1.f, a->cur[C_H].f / all);
      for (int i = 0; i < 2; i++) {
        YGNodeStyleSetPadding(y, V[i], pad_of(n, 2 + i) * k);
        YGNodeStyleSetBorder(y, V[i], bw_of(n, 2 + i) * k);
      }
    }
  }
  if (!n->sc && !n->vl && a->mask & (s->flags & S_ROW ? KANIM_W : KANIM_H)) // 内容保持原来的大小，多出来的裁掉。不拦着的话 Yoga 会先去压扁里面的文字
    for (uint32_t c = n->first; c; c = g_nodes[c].next) YGNodeStyleSetFlexShrink(g_nodes[c].yg, 0);
}
static void own_sizes(uint32_t id) { // 宽高还给样式，连同上面动过的子节点
  core_restyle(id);
  if (!g_nodes[id].sc && !g_nodes[id].vl)
    for (uint32_t c = g_nodes[id].first; c; c = g_nodes[c].next) core_restyle(c);
}

static void leave_run(KAnim *a) {
  if (!a->active) return;
  a->active = false;
  uint32_t last = run[--run_n];
  if (a->at < run_n) {
    run[a->at] = last;
    g_nodes[last].anim->at = a->at;
  }
}
void core_trans_drop(uint32_t id) {
  if (!id || id >= g_cap || !g_nodes[id].tr) return;
  uint32_t slot = (uint32_t)g_nodes[id].tr - 1u;
  g_nodes[id].tr = 0;
  if (slot >= tr_n) return;
  KTrans moved = trs[--tr_n];
  if (slot < tr_n) {
    trs[slot] = moved;
    if (core_alive(moved.id)) g_nodes[moved.id].tr = (uint16_t)(slot + 1u);
  }
}
void core_trans_style_change(uint32_t id, uint16_t prev_asid, uint16_t now_asid) {
  if (!core_alive(id) || core_reduce_motion() || !g_trans_ms) {
    core_trans_drop(id);
    return;
  }
  Node *n = &g_nodes[id];
  const KStyle *from_s = &g_styles[prev_asid], *to_s = &g_styles[now_asid];
  uint32_t fbg = from_s->bg, ffg = from_s->fg, fbd = from_s->border;
  if (n->tr && (uint32_t)n->tr <= tr_n) {
    const KTrans *cur = &trs[n->tr - 1u];
    fbg = cur->cur_bg;
    ffg = cur->cur_fg;
    fbd = cur->cur_bd;
  }
  if (fbg == to_s->bg && ffg == to_s->fg && fbd == to_s->border) {
    core_trans_drop(id);
    return;
  }
  uint32_t slot;
  if (n->tr && (uint32_t)n->tr <= tr_n) {
    slot = (uint32_t)n->tr - 1u;
  } else {
    if (tr_n >= 0xfffeu) return;
    if (tr_n == tr_cap) trs = realloc(trs, (tr_cap = tr_cap ? tr_cap * 2u : 16u) * sizeof *trs);
    slot = tr_n++;
    n->tr = (uint16_t)(slot + 1u);
  }
  trs[slot] = (KTrans){
    .t0 = 0,
    .id = id,
    .from_bg = fbg, .to_bg = to_s->bg, .cur_bg = fbg,
    .from_fg = ffg, .to_fg = to_s->fg, .cur_fg = ffg,
    .from_bd = fbd, .to_bd = to_s->border, .cur_bd = fbd,
    .dur_ms = g_trans_ms,
  };
}
void core_paint_colors(const Node *n, const KStyle *s, uint32_t *bg, uint32_t *fg, uint32_t *bd) {
  const KTrans *tr = (n && n->tr && (uint32_t)n->tr <= tr_n) ? &trs[n->tr - 1u] : NULL;
  uint32_t c_bg = (n && n->anim && (n->anim->mask & KANIM_BG)) ? n->anim->cur[C_BG].u : (tr ? tr->cur_bg : s->bg);
  uint32_t c_fg = tr ? tr->cur_fg : s->fg;
  uint32_t c_bd = tr ? tr->cur_bd : s->border;
  if (bg) *bg = c_bg;
  if (fg) *fg = c_fg;
  if (bd) *bd = c_bd;
}
void core_anim_drop(uint32_t id) {
  core_trans_drop(id);
  KAnim *a = g_nodes[id].anim;
  if (!a) return;
  leave_run(a);
  free(a);
  g_nodes[id].anim = NULL;
}
void core_anim_reset(void) { // 节点都删完了才调
  free(run);
  run = NULL;
  run_n = run_cap = 0;
  free(trs);
  trs = NULL;
  tr_n = tr_cap = 0;
  g_trans_ms = 120;
}
static void release(uint32_t id) { // 回到样式本来的样子
  bool geo = g_nodes[id].anim->mask & KANIM_GEO;
  core_damage_paint_now(id);
  plat_damage(id);
  core_anim_drop(id);
  if (geo) {
    own_sizes(id);
    core_notify_subtree_damage(id);
  } else {
    core_damage_paint_now(id);
    plat_damage(id);
  }
}
static void step_to(uint32_t id, float t) {
  KAnim *a = g_nodes[id].anim;
  bool moves = (a->mask & (KANIM_TX | KANIM_TY | KANIM_SCALE | KANIM_ROTATE | KANIM_GEO)) != 0;
  if (moves) core_damage_paint_now(id);
  plat_damage(id); // 挪动之前、之后占的地方都要重画
  for (int c = 0; c < KANIM_CHANNELS; c++) {
    if (!(a->mask >> c & 1)) continue;
    if (c == C_BG) {
      a->cur[c].u = mix_rgba(a->from[c].u, a->to[c].u, t);
      continue;
    }
    // 只有正好等于 1 才直接取终点：弹簧中途会超过 1，写成 >= 就把冲过头那一下夹没了
    float v = t == 1.f ? a->to[c].f : a->from[c].f + (a->to[c].f - a->from[c].f) * t;
    if (c == C_OPACITY) v = fminf(1.f, fmaxf(0.f, v));
    else if (c >= C_SCALE && c != C_ROTATE) v = fmaxf(0.f, v); // 弹簧会冲过头，宽高和缩放不能变成负数
    a->cur[c].f = v;
  }
  if (a->mask & KANIM_GEO) {
    core_anim_sizes(id);
    core_notify_subtree_damage(id);
  } else {
    core_damage_paint_now(id);
    if (moves) plat_damage(id);
  }
}
static void finish(uint32_t id) {
  KAnim *a = g_nodes[id].anim;
  uint32_t seq = a->seq;
  step_to(id, 1.f);
  leave_run(a);
  a->seq = 0;
  if (!a->hold) release(id);
  if (seq) host_emit(EV_ANIM_DONE, id, seq, "", 0);
}

void core_anim_start(uint32_t id, uint32_t seq, uint32_t cfg, uint32_t delay_ms, const uint32_t *v) {
  Node *n = &g_nodes[id];
  uint32_t mask = cfg >> 20 & KANIM_ALL, was = n->anim ? n->anim->mask : 0;
  bool loop = (delay_ms & KANIM_DLY_LOOP) != 0, pingpong = (delay_ms & KANIM_DLY_PINGPONG) != 0;
  delay_ms &= ~(KANIM_DLY_LOOP | KANIM_DLY_PINGPONG);
  if (!mask && !(cfg & 0xffff)) {
    if (n->anim) release(id);
    return;
  }
  core_damage_paint_now(id);
  KAnim *a = n->anim;
  if (!a) a = n->anim = calloc(1, sizeof *a);
  for (uint32_t p = n->parent; p && !g_nodes[p].out && !g_nodes[p].vl && !g_nodes[p].sc; p = g_nodes[p].parent) g_nodes[p].out = 1; // 动画会把它挪出父框，不经过排版
  for (int c = 0; c < KANIM_CHANNELS; c++) {
    if (!(mask >> c & 1)) continue;
    KAnimVal from, to;
    from.u = *v++;
    to.u = *v++;
    if (cfg & KANIM_FROM_CUR) {
      if (was >> c & 1) from = a->cur[c];
      else if (c == C_W) from.f = n->w;
      else if (c == C_H) from.f = n->h;
      else if (c == C_BG) from.u = style_of(n)->bg;
    }
    if (c == C_OPACITY) {
      from.f = fminf(1.f, fmaxf(0.f, from.f));
      to.f = fminf(1.f, fmaxf(0.f, to.f));
    }
    a->from[c] = from;
    a->to[c] = to;
  }
  a->t0 = 0;
  a->seq = seq;
  a->dur_ms = (uint16_t)(cfg & 0xffff);
  a->delay_ms = delay_ms;
  a->ease = (uint8_t)(cfg >> 16 & 15);
  a->mask = (uint8_t)mask;
  a->hold = (cfg & KANIM_HOLD_END) != 0;
  a->inert = (cfg & KANIM_INERT) != 0;
  a->loop = loop;
  a->pingpong = pingpong;
  if (was & ~mask & KANIM_GEO) own_sizes(id); // 上一段管着宽高、这一段不管了：还给样式
  if (a->inert && g_field) // 正在编辑的输入框跟着退场：和被删掉时一样收起来，不再往外发事件
    for (uint32_t k = g_field; k; k = g_nodes[k].parent)
      if (k == id) {
        field_leave(false);
        break;
      }
  step_to(id, 0.f);
  if ((core_reduce_motion() && !(cfg & KANIM_FORCE)) || (!a->dur_ms && !delay_ms)) {
    a->loop = false;
    a->pingpong = false;
    finish(id);
    return;
  }
  if (a->active) return;
  if (run_n == run_cap) run = realloc(run, (run_cap = run_cap ? run_cap * 2 : 16) * sizeof *run);
  a->active = true;
  a->at = run_n;
  run[run_n++] = id;
}

bool core_anim_tick(uint64_t now_ns, bool *need_layout) {
  for (uint32_t i = 0; i < run_n;) {
    uint32_t id = run[i];
    KAnim *a = g_nodes[id].anim;
    if (!a->t0) a->t0 = now_ns ? now_ns : 1; // 从第一次步进开始计时：各端的帧时钟起点不同，也保证起始状态真的画出来过
    double ms = now_ns > a->t0 ? (double)(now_ns - a->t0) / 1e6 - a->delay_ms : -(double)a->delay_ms;
    if (need_layout && (a->mask & KANIM_GEO)) *need_layout = true;
    if (ms >= a->dur_ms) {
      if (a->loop && a->dur_ms > 0) {
        uint64_t cyc = (uint64_t)(ms / (double)a->dur_ms);
        float u = (float)(fmod(ms, (double)a->dur_ms) / (double)a->dur_ms);
        if (a->pingpong && (cyc & 1u)) u = 1.f - u;
        step_to(id, core_ease(a->ease, u));
        i++;
        continue;
      }
      finish(id); // 从表里拿掉了，末尾那个换到了 i 这一格
      continue;
    }
    if (ms > 0) step_to(id, core_ease(a->ease, (float)(ms / a->dur_ms)));
    i++;
  }
  for (uint32_t i = 0; i < tr_n;) {
    KTrans *tr = &trs[i];
    if (!core_alive(tr->id)) {
      KTrans moved = trs[--tr_n];
      if (i < tr_n) {
        trs[i] = moved;
        if (core_alive(moved.id)) g_nodes[moved.id].tr = (uint16_t)(i + 1u);
      }
      continue;
    }
    if (!tr->t0) tr->t0 = now_ns ? now_ns : 1;
    double ms = now_ns > tr->t0 ? (double)(now_ns - tr->t0) / 1e6 : 0.0;
    if (ms >= (double)tr->dur_ms || tr->dur_ms == 0) {
      uint32_t id = tr->id;
      core_trans_drop(id);
      core_damage_paint_now(id);
      plat_damage(id);
      continue;
    }
    if (ms > 0.0) {
      float t = core_ease(KEASE_EASE_OUT, (float)(ms / (double)tr->dur_ms));
      uint32_t nbg = mix_rgba(tr->from_bg, tr->to_bg, t);
      uint32_t nfg = mix_rgba(tr->from_fg, tr->to_fg, t);
      uint32_t nbd = mix_rgba(tr->from_bd, tr->to_bd, t);
      if (nbg != tr->cur_bg || nfg != tr->cur_fg || nbd != tr->cur_bd) {
        tr->cur_bg = nbg;
        tr->cur_fg = nfg;
        tr->cur_bd = nbd;
        core_damage_paint_now(tr->id);
        plat_damage(tr->id);
      }
    }
    i++;
  }
  return run_n > 0 || tr_n > 0;
}

// ---------- 给绘制、命中、输入框用的查询 ----------
float core_anim_rot(const Node *n) {
  const KAnim *a = n->anim;
  if (!a || !(a->mask & KANIM_ROTATE)) return 0.f;
  return a->cur[C_ROTATE].f * 0.01745329252f;
}
bool core_anim_xform(const Node *n, float m[5]) {
  const KAnim *a = n->anim;
  if (!a || !(a->mask & (KANIM_TX | KANIM_TY | KANIM_SCALE | KANIM_ROTATE))) return false;
  m[0] = n->x + n->w * .5f;
  m[1] = n->y + n->h * .5f;
  m[2] = a->mask & KANIM_TX ? a->cur[C_TX].f : 0.f;
  m[3] = a->mask & KANIM_TY ? a->cur[C_TY].f : 0.f;
  m[4] = a->mask & KANIM_SCALE ? a->cur[C_SCALE].f : 1.f;
  return m[2] != 0.f || m[3] != 0.f || m[4] != 1.f || core_anim_rot(n) != 0.f;
}
bool core_anim_unmap(const Node *n, float *x, float *y) {
  float m[5];
  if (!core_anim_xform(n, m)) return true;
  if (m[4] < 1e-3f) return false;
  float dx = (*x - m[0] - m[2]) / m[4];
  float dy = (*y - m[1] - m[3]) / m[4];
  float rot = core_anim_rot(n);
  if (rot != 0.f) {
    float c = cosf(rot), s = sinf(rot);
    float rx = dx * c + dy * s, ry = -dx * s + dy * c;
    dx = rx;
    dy = ry;
  }
  *x = m[0] + dx;
  *y = m[1] + dy;
  return true;
}
bool core_node_visual_state(uint32_t id, float *alpha, float *tx, float *ty, float *scale) {
  float a = 1.f, x = 0.f, y = 0.f, s = 1.f, m[5];
  bool any = false;
  for (; id; id = g_nodes[id].parent) {
    const Node *n = &g_nodes[id];
    if (!n->anim) continue;
    any = true;
    a *= alpha_of(n);
    if (!core_anim_xform(n, m)) continue;
    x += m[2], y += m[3], s *= m[4];
  }
  if (alpha) *alpha = a;
  if (tx) *tx = x;
  if (ty) *ty = y;
  if (scale) *scale = s;
  return any;
}
bool core_inert(uint32_t id) {
  for (; id; id = g_nodes[id].parent)
    if (node_inert(&g_nodes[id])) return true;
  return false;
}
