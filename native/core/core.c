// 微内核主干：节点树、16 位动态样式驻留表、KUAW v1 二进制帧协议校验器、Yoga 增量布局与 C 主线程零白屏虚拟表。
// 交互物理引擎见 core/input.c，跨平台无障碍投影见 core/a11y.c，共享输入框状态机见 core/field.c。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "internal.h"
#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
#endif
#include <stdio.h>
#include <time.h>
#include <yoga/Yoga.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

Node *g_nodes;
KStyle *g_styles;
uint32_t g_cap, g_live, g_measured, g_nstyle, g_nbp;
static YGNodeRef *protos; // 每个样式编号留一个样板 Yoga 节点，建节点时整份拷样式
static bool *redo, redo_any; // 这一帧里被重新定义、还没同步到节点的样式
static uint32_t style_cap, g_modal_id;
static YGConfigRef cfg;
static float last_w, last_h, cur_scale = 2.f, safe_pad[4], vp_w = -1.f, vp_h = -1.f, vp_scale = -1.f, vp_pad[4];
#if KUAW_MOBILE_CAP
static float kb_pad, vp_kb;
static uint32_t g_life_state;
static bool kb_dirty;
#endif
typedef struct {
  uint32_t kind, parent, sf, slots, off, len;
} BpNode;
typedef struct {
  uint32_t n; // 0 = 没定义过
  BpNode *v;
  char *pool;
} Blueprint;
static Blueprint *bps;
static uint32_t bp_cap;

enum { DMG_SELF = 1, DMG_SUBTREE = 2 };
static float dmg_r[KDAMAGE_MAX][4]; // {x0, y0, x1, y1}，保持两两不相交
static uint32_t dmg_n, dmg_page_bg = 0xffffffffu, *dirty_ids, dirty_n, dirty_cap;
static bool dmg_full = true;
static void dmg_before(uint32_t id, uint8_t mode);
static void dmg_queue(uint32_t id, uint8_t mode);
static void dmg_node(uint32_t id, uint8_t mode);
static void dmg_add_clipped(const float box[4], const float clip[4]);

#ifdef _WIN32
uint64_t kuaw_now(void) {
  static LARGE_INTEGER f;
  LARGE_INTEGER c;
  if (!f.QuadPart) QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&c);
  uint64_t q = c.QuadPart, z = f.QuadPart;
  return q / z * 1000000000u + q % z * 1000000000u / z;
}
uint64_t kuaw_cpu(void) {
  FILETIME a, b, k, u;
  GetThreadTimes(GetCurrentThread(), &a, &b, &k, &u);
  return ((((uint64_t)k.dwHighDateTime << 32) + k.dwLowDateTime) + (((uint64_t)u.dwHighDateTime << 32) + u.dwLowDateTime)) * 100;
}
#elif defined(__APPLE__)
uint64_t kuaw_now(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); }
uint64_t kuaw_cpu(void) { return clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID); }
#else
uint64_t kuaw_now(void) {
  struct timespec ts = {0, 0};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
uint64_t kuaw_cpu(void) {
  struct timespec ts = {0, 0};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
#endif

static bool defined(uint32_t sid) { return sid < g_nstyle && protos[sid]; }
static bool bp_defined(uint32_t id) { return id < g_nbp && bps[id].n; }
static bool boxy(uint32_t id) {
  uint8_t k = g_nodes[id].kind;
  return k == K_BOX || k == K_VLIST || k == K_SCROLL || k == K_SPLIT;
}
static YGNodeRef parent_yg(const Node *p) { return p->sc ? (YGNodeRef)p->sc->yg : (YGNodeRef)p->yg; }

uint32_t core_modal_root(void) {
  if (!core_alive(g_modal_id)) return 0;
  for (uint32_t k = g_modal_id;; k = g_nodes[k].parent) {
    if (node_gone(&g_nodes[k])) return 0;
    if (!g_nodes[k].parent) return k == 1 ? g_modal_id : 0;
  }
}
static uint32_t root_child_of(uint32_t id) {
  while (id && g_nodes[id].parent && g_nodes[id].parent != 1) id = g_nodes[id].parent;
  return (id && g_nodes[id].parent == 1) ? id : 0;
}
bool core_in_modal_scope(uint32_t id) {
  uint32_t m = core_modal_root();
  if (!m) return true;
  if (!core_alive(id)) return false;
  for (uint32_t k = id; k; k = g_nodes[k].parent)
    if (k == m) return true;
  uint32_t m_top = root_child_of(m), id_top = root_child_of(id);
  if (m_top && id_top && (g_nodes[id_top].flags & NF_FLOAT)) {
    for (uint32_t c = g_nodes[m_top].next; c; c = g_nodes[c].next)
      if (c == id_top) return true;
  }
  return false;
}

// ---------- 文字尺寸与内联富文本分段 ----------
static bool u8_cont(uint8_t c) { return (c & 0xc0u) == 0x80u; }
static uint32_t u8_lead_len(uint8_t c) {
  if (c < 0x80u) return 1;
  if ((c & 0xe0u) == 0xc0u) return 2;
  if ((c & 0xf0u) == 0xe0u) return 3;
  if ((c & 0xf8u) == 0xf0u) return 4;
  return 1;
}
bool core_span_clip(const Node *n, const KSpan *sp, uint32_t *start_out, uint32_t *end_out) {
  if (!n || !sp || !n->text || !n->len || !sp->len || !sp->mask) return false;
  uint32_t st = sp->start;
  if (st >= n->len || u8_cont((uint8_t)n->text[st])) return false;
  uint64_t end64 = (uint64_t)st + (uint64_t)sp->len;
  if (end64 < n->len && u8_cont((uint8_t)n->text[(uint32_t)end64])) return false;
  uint32_t ed = end64 > n->len ? n->len : (uint32_t)end64;
  uint32_t back = ed;
  while (back > st && u8_cont((uint8_t)n->text[back - 1])) back--;
  if (back > st && back - 1 + u8_lead_len((uint8_t)n->text[back - 1]) > ed) ed = back - 1;
  if (ed <= st) return false;
  if (start_out) *start_out = st;
  if (end_out) *end_out = ed;
  return true;
}
void core_span_resolve(const Node *n, const KSpan *sp, uint32_t *fg, uint32_t *bg, bool *bold, bool *mono) {
  const KStyle *base = style_of(n);
  const KStyle *ss = (sp && sp->sid < g_nstyle) ? &g_styles[sp->sid] : base;
  uint8_t m = sp ? sp->mask : 0;
  if (fg) *fg = (m & KSPAN_FG) ? ss->fg : base->fg;
  if (bg) *bg = (m & KSPAN_BG) ? ss->bg : 0u;
  if (bold) *bold = (((m & KSPAN_BOLD) ? ss->flags : base->flags) & S_BOLD) != 0;
  if (mono) *mono = (((m & KSPAN_MONO) ? ss->flags : base->flags) & S_MONO) != 0;
}
uint32_t core_u8_advance_u16(const char *s, uint32_t n, uint32_t from_b, uint32_t to_b) {
  if (!s) return 0;
  if (to_b > n) to_b = n;
  if (from_b >= to_b) return 0;
  uint32_t i = from_b, u16 = 0;
  while (i < to_b) {
    uint8_t c = (uint8_t)s[i];
    if (c < 0x80u) { i += 1; u16 += 1; }
    else if ((c & 0xe0u) == 0xc0u) { i += (i + 2 <= to_b ? 2 : 1); u16 += 1; }
    else if ((c & 0xf0u) == 0xe0u) { i += (i + 3 <= to_b ? 3 : 1); u16 += 1; }
    else if ((c & 0xf8u) == 0xf0u) {
      if (i + 4 <= to_b) { i += 4; u16 += 2; }
      else { i += 1; u16 += 1; }
    } else { i += 1; u16 += 1; }
  }
  return u16;
}
uint32_t core_u8_snap(const char *s, uint32_t n, uint32_t off) {
  if (!s || !n) return 0;
  if (off >= n) return n;
  while (off > 0 && u8_cont((uint8_t)s[off])) off--;
  return off;
}
uint32_t core_u16_to_u8(const char *s, uint32_t n, uint32_t u16_off) {
  if (!s || !n || !u16_off) return 0;
  uint32_t i = 0, u16 = 0;
  while (i < n && u16 < u16_off) {
    uint8_t c = (uint8_t)s[i];
    uint32_t bl = 1, ul = 1;
    if (c < 0x80u) { bl = 1; ul = 1; }
    else if ((c & 0xe0u) == 0xc0u && i + 2 <= n) { bl = 2; ul = 1; }
    else if ((c & 0xf0u) == 0xe0u && i + 3 <= n) { bl = 3; ul = 1; }
    else if ((c & 0xf8u) == 0xf0u && i + 4 <= n) { bl = 4; ul = 2; }
    if (u16 + ul > u16_off) break;
    i += bl;
    u16 += ul;
  }
  return i;
}
static float line_h(const KStyle *s) {
  static float hs[2][2][128];
  int b = (s->flags & S_BOLD) != 0, m = (s->flags & S_MONO) != 0, f = font_of(s) < 127 ? (int)font_of(s) : 127;
  if (!hs[b][m][f]) {
    float w;
    if (g_styles && s >= g_styles && s < g_styles + g_nstyle) {
      Node tmp = {.used = 1, .kind = K_TEXT, .sid = (uint16_t)(s - g_styles), .text = "国", .len = 3};
      plat_measure_node(&tmp, 0, &w, &hs[b][m][f]);
    } else {
      plat_measure("国", 3, (float)f, b, 0, &w, &hs[b][m][f]);
    }
  }
  return hs[b][m][f];
}
bool core_single(const Node *n) {
  if (is_multi_input(n)) return false;
  if (n->kind != K_TEXT) return true;
  const KStyle *s = style_of(n);
  return (s->flags & S_ELLIPSIS) != 0 || (s->w > 0 && !(s->flags & S_WRAP));
}
static float button_pad(const Node *n, bool across) { return n->kind == K_BUTTON && !style_of(n)->pad ? (across ? 28 : 10) : 0; }
static YGSize measure(YGNodeConstRef y, float w, YGMeasureMode wm, float h, YGMeasureMode hm) {
  (void)h, (void)hm;
  Node *n = &g_nodes[(uintptr_t)YGNodeGetContext(y)];
  const KStyle *s = style_of(n);
  float ex = button_pad(n, true), ey = button_pad(n, false);
  if (!n->text) return (YGSize){ex, line_h(s) + ey};
  if (n->tw < 0) {
    plat_measure_node(n, 0, &n->tw, &n->th);
    g_measured++;
  }
  float nat = n->tw + ex;
  if (wm == YGMeasureModeUndefined) return (YGSize){nat, n->th + ey};
  if (nat <= w || core_single(n)) return (YGSize){wm == YGMeasureModeExactly || nat > w ? w : nat, n->th + ey};
  float rw, rh;
  plat_measure_node(n, w, &rw, &rh);
  g_measured++;
  return (YGSize){wm == YGMeasureModeExactly ? w : rw, rh};
}
static bool fixed_text(const Node *n) {
  static int all = -1;
  if (all < 0) all = getenv("KUAW_MEASURE_ALL") != NULL;
  return (n->kind == K_TEXT || n->kind == K_BUTTON) && style_of(n)->w > 0 && core_single(n) && !all;
}
void core_inner(const Node *n, float *x, float *y, float *w, float *h) {
  const KStyle *s = style_of(n);
  float b = border_of(s);
  float side = n->kind == K_INPUT && !s->pad ? 8 : 0;
  float vpad = is_multi_input(n) && !s->pad ? 6 : 0;
  *x = n->x + b + core_edge(s->pad, 0) + side;
  *y = n->y + b + core_edge(s->pad, 2) + vpad;
  *w = fmaxf(0, n->w - 2 * (b + side) - core_edge(s->pad, 0) - core_edge(s->pad, 1));
  *h = fmaxf(0, n->h - 2 * (b + vpad) - core_edge(s->pad, 2) - core_edge(s->pad, 3));
}

// ---------- 样式 ----------
void core_restyle(uint32_t id) {
  static const YGEdge E[4] = {YGEdgeLeft, YGEdgeRight, YGEdgeTop, YGEdgeBottom};
  Node *n = &g_nodes[id];
  YGNodeRef y = n->yg;
  uint16_t asid = active_sid(n);
  const KStyle *s = &g_styles[asid];
  bool leaf = n->kind == K_TEXT || n->kind == K_BUTTON, fixed = fixed_text(n);
  if (leaf) YGNodeSetMeasureFunc(y, fixed ? NULL : measure);
  YGNodeCopyStyle(y, protos[asid]);
  YGNodeStyleSetDisplay(y, n->flags & NF_HIDE ? YGDisplayNone : YGDisplayFlex);
  if (id == 1) {
    YGNodeStyleSetPadding(y, YGEdgeTop, safe_pad[0]);
    YGNodeStyleSetPadding(y, YGEdgeRight, safe_pad[1]);
    YGNodeStyleSetPadding(y, YGEdgeBottom, safe_pad[2]);
    YGNodeStyleSetPadding(y, YGEdgeLeft, safe_pad[3]);
  }
  if (leaf && !s->w) YGNodeStyleSetFlexShrink(y, 1);
  if (fixed && !s->h) YGNodeStyleSetHeight(y, line_h(s) + button_pad(n, false) + core_edge(s->pad, 2) + core_edge(s->pad, 3) + 2 * border_of(s));
  if (n->kind == K_INPUT && !s->h) YGNodeStyleSetHeight(y, (is_multi_input(n) ? line_h(s) * 3 + 12 : line_h(s) + 10) + 2 * border_of(s));
  if (n->kind == K_SVG) {
    YGNodeStyleSetFlexShrink(y, 0);
    if (!s->w) YGNodeStyleSetWidth(y, 16);
    if (!s->h) YGNodeStyleSetHeight(y, 16);
  }
  if (n->kind == K_IMAGE) {
    float iw = n->img ? (float)n->img->nat_w : 0.f, ih = n->img ? (float)n->img->nat_h : 0.f;
    YGNodeStyleSetFlexShrink(y, (s->flags & S_GROW) ? 1.f : 0.f);
    if (s->w > 0.f && !s->h) {
      float ew = (s->max_w > 0.f && s->max_w < s->w) ? s->max_w : s->w;
      YGNodeStyleSetHeight(y, (iw > 0.f && ih > 0.f) ? ew * (ih / iw) : 0.f);
    } else if (!s->w && s->h > 0.f) {
      float dw = (iw > 0.f && ih > 0.f) ? s->h * (iw / ih) : 0.f;
      if (s->max_w > 0.f && dw > s->max_w) dw = s->max_w;
      YGNodeStyleSetWidth(y, dw);
    } else if (!s->w && !s->h && !(s->flags & S_GROW)) {
      float dw = iw, dh = ih;
      if (s->max_w > 0.f && dw > s->max_w && iw > 0.f) {
        dh = ih * (s->max_w / iw);
        dw = s->max_w;
      }
      YGNodeStyleSetWidth(y, dw);
      YGNodeStyleSetHeight(y, dh);
    }
  }
  if ((n->kind == K_VLIST || n->kind == K_SCROLL) && !s->h) {
    YGNodeStyleSetFlexGrow(y, 1);
    YGNodeStyleSetFlexShrink(y, 1);
    YGNodeStyleSetFlexBasis(y, 0);
  }
  if (n->sc) {
    for (int i = 0; i < 4; i++) YGNodeStyleSetPadding(y, E[i], 0);
    YGNodeStyleSetGap(y, YGGutterAll, 0);
    YGNodeRef cy = n->sc->yg;
    YGNodeCopyStyle(cy, protos[asid]);
    YGNodeStyleSetDisplay(cy, YGDisplayFlex);
    YGNodeStyleSetWidthAuto(cy);
    YGNodeStyleSetHeightAuto(cy);
    YGNodeStyleSetMinWidth(cy, YGUndefined);
    YGNodeStyleSetMinHeight(cy, YGUndefined);
    YGNodeStyleSetMaxWidth(cy, YGUndefined);
    YGNodeStyleSetFlexGrow(cy, 0);
    YGNodeStyleSetFlexShrink(cy, 0);
    for (int i = 0; i < 4; i++) YGNodeStyleSetMargin(cy, E[i], 0);
    n->sc->last_w = -1;
  }
  if (n->sp) {
    n->sp->dirty = true;
    n->sp->actual = -1;
  }
  if (n->parent && g_nodes[n->parent].kind == K_SPLIT) {
    g_nodes[n->parent].sp->dirty = true;
    g_nodes[n->parent].sp->actual = -1;
  }
  if (n->parent && g_nodes[n->parent].kind == K_VLIST) {
    YGNodeStyleSetPositionType(y, YGPositionTypeAbsolute);
    YGNodeStyleSetPosition(y, YGEdgeLeft, 0);
    YGNodeStyleSetPosition(y, YGEdgeRight, 0);
    YGNodeStyleSetPosition(y, YGEdgeTop, n->idx * g_nodes[n->parent].vl->rowh);
  }
  if (n->flags & NF_FLOAT) {
    YGNodeStyleSetPositionType(y, YGPositionTypeAbsolute);
    YGNodeStyleSetPosition(y, YGEdgeLeft, (float)core_edge(s->margin, 0));
    YGNodeStyleSetPosition(y, YGEdgeTop, (float)core_edge(s->margin, 2));
    if (core_edge(s->margin, 0)) YGNodeStyleSetMargin(y, YGEdgeLeft, 0);
    if (core_edge(s->margin, 2)) YGNodeStyleSetMargin(y, YGEdgeTop, 0);
    if (!s->w) YGNodeStyleSetPosition(y, YGEdgeRight, 0);
    if (!s->h) YGNodeStyleSetPosition(y, YGEdgeBottom, 0);
  }
  if (n->anim) core_anim_sizes(id); // 动画途中换了样式：宽高还归动画管
  if (YGNodeHasMeasureFunc(y) && n->tw < 0) YGNodeMarkDirty(y);
}
static bool same_font(const KStyle *a, const KStyle *b) { return font_of(a) == font_of(b) && !((a->flags ^ b->flags) & (S_BOLD | S_MONO)); }
static bool same_layout(const KStyle *a, const KStyle *b) {
  return !((a->flags ^ b->flags) & ~(3u << S_TEXT_ALIGN)) && !memcmp(&a->w, &b->w, KSTYLE_LAYOUT_BYTES - 4);
}
void core_apply_visual_style(uint32_t id, uint16_t prev_asid) {
  Node *n = &g_nodes[id];
  uint16_t now_asid = active_sid(n);
  if (prev_asid == now_asid) return;
  if (!same_font(&g_styles[prev_asid], &g_styles[now_asid])) {
    n->tw = -1;
    if (YGNodeHasMeasureFunc(n->yg)) YGNodeMarkDirty(n->yg);
  }
  if (!same_layout(&g_styles[prev_asid], &g_styles[now_asid])) core_restyle(id);
  core_notify_damage(id);
}
static void set_style(uint32_t id, uint32_t sf) {
  Node *n = &g_nodes[id];
  uint16_t prev_asid = active_sid(n), old_sid = n->sid, next_sid = sf & 0xffff;
  uint16_t was = n->flags, next_flags = (uint16_t)((sf >> 16) & NF_ALL);
  uint16_t mode_diff = (was ^ next_flags) & (NF_HIDE | NF_MULTI | NF_PASS | NF_FLOAT);
  uint8_t dmg_mode = ((was ^ next_flags) & (NF_HIDE | NF_FLOAT)) ? DMG_SUBTREE : DMG_SELF;
  if (old_sid != next_sid || was != next_flags) dmg_before(id, dmg_mode);
  n->sid = next_sid;
  n->flags = next_flags;
  uint16_t now_asid = active_sid(n);
  if (!same_font(&g_styles[prev_asid], &g_styles[now_asid])) {
    n->tw = -1;
    if (YGNodeHasMeasureFunc(n->yg)) YGNodeMarkDirty(n->yg);
  }
  bool layout = prev_asid != now_asid && !same_layout(&g_styles[prev_asid], &g_styles[now_asid]);
  if (layout || mode_diff) core_restyle(id);
  if ((was ^ n->flags) & (NF_MULTI | NF_PASS)) field_hint(id);
  if ((was ^ n->flags) & (NF_HIDE | NF_SELECT)) core_validate_selection();
  if (old_sid != n->sid || prev_asid != now_asid || was != n->flags) {
    dmg_queue(id, dmg_mode);
    plat_damage(id);
  }
}
static bool grow_styles(uint32_t sid) {
  if (sid > 0xffff) return false;
  if (sid >= style_cap) {
    uint32_t c = style_cap ? style_cap : 256;
    while (c <= sid) c *= 2;
    g_styles = realloc(g_styles, c * sizeof *g_styles);
    protos = realloc(protos, c * sizeof *protos);
    redo = realloc(redo, c * sizeof *redo);
    memset(g_styles + style_cap, 0, (c - style_cap) * sizeof *g_styles);
    memset(protos + style_cap, 0, (c - style_cap) * sizeof *protos);
    memset(redo + style_cap, 0, (c - style_cap) * sizeof *redo);
    style_cap = c;
  }
  if (sid >= g_nstyle) g_nstyle = sid + 1;
  return true;
}
static void grow_bps(uint32_t id) {
  if (id >= bp_cap) {
    uint32_t c = bp_cap ? bp_cap : 64;
    while (c <= id) c *= 2;
    bps = realloc(bps, c * sizeof *bps);
    memset(bps + bp_cap, 0, (c - bp_cap) * sizeof *bps);
    bp_cap = c;
  }
  if (id >= g_nbp) g_nbp = id + 1;
}
static void define_style(uint32_t sid, const uint32_t *words) {
  static const YGJustify J[8] = {YGJustifyFlexStart, YGJustifyCenter, YGJustifyFlexEnd, YGJustifySpaceBetween, YGJustifySpaceAround, YGJustifySpaceEvenly};
  static const YGAlign A[8] = {YGAlignStretch, YGAlignFlexStart, YGAlignCenter, YGAlignFlexEnd};
  static const YGEdge E[4] = {YGEdgeLeft, YGEdgeRight, YGEdgeTop, YGEdgeBottom};
  KStyle *s = &g_styles[sid];
  memcpy(s, words, sizeof *s);
  YGNodeRef y = YGNodeNewWithConfig(cfg);
  uint32_t j = s->flags >> S_JUSTIFY & 7, a = s->flags >> S_ALIGN & 7;
  YGNodeStyleSetFlexDirection(y, s->flags & S_ROW ? YGFlexDirectionRow : YGFlexDirectionColumn);
  YGNodeStyleSetJustifyContent(y, j < 6 ? J[j] : YGJustifyFlexStart);
  YGNodeStyleSetAlignItems(y, a < 4 ? A[a] : YGAlignStretch);
  if (s->flags & S_WRAP) YGNodeStyleSetFlexWrap(y, YGWrapWrap);
  if (s->flags & S_GROW) {
    YGNodeStyleSetFlexGrow(y, 1);
    YGNodeStyleSetFlexShrink(y, 1);
  }
  if (s->w) YGNodeStyleSetWidth(y, s->w);
  if (s->h) YGNodeStyleSetHeight(y, s->h);
  if (s->min_w) YGNodeStyleSetMinWidth(y, s->min_w);
  if (s->min_h) YGNodeStyleSetMinHeight(y, s->min_h);
  if (s->max_w) YGNodeStyleSetMaxWidth(y, s->max_w);
  if (s->gap_font & 0xffff) YGNodeStyleSetGap(y, YGGutterAll, (float)(s->gap_font & 0xffff));
  if (border_of(s)) YGNodeStyleSetBorder(y, YGEdgeAll, border_of(s));
  for (int i = 0; i < 4; i++) {
    if (core_edge(s->pad, i)) YGNodeStyleSetPadding(y, E[i], (float)core_edge(s->pad, i));
    if (core_edge(s->margin, i)) YGNodeStyleSetMargin(y, E[i], (float)core_edge(s->margin, i));
  }
  if (protos[sid]) {
    YGNodeFree(protos[sid]);
    redo[sid] = redo_any = true;
  }
  protos[sid] = y;
}
static void flush_redo(void) {
  if (!redo_any) return;
  redo_any = false;
  for (uint32_t i = 1; i < g_cap; i++) {
    if (!g_nodes[i].used) continue;
    Node *n = &g_nodes[i];
    bool hit = redo[n->sid] || (n->hsid && redo[n->hsid]);
    if (!hit) {
      for (uint32_t k = 0; k < n->nspan; k++)
        if (n->spans[k].sid < style_cap && redo[n->spans[k].sid]) { hit = true; break; }
    }
    if (!hit) continue;
    n->tw = -1;
    core_restyle(i);
    core_notify_damage(i);
  }
  memset(redo, 0, style_cap * sizeof *redo);
}

// ---------- 节点树 ----------
static void set_text(uint32_t id, const char *s, uint32_t len, uint32_t ack) {
  Node *n = &g_nodes[id];
  if (n->kind == K_INPUT) {
    field_text(id, s, len, ack);
    return;
  }
  if (n->text && n->len == len && !memcmp(n->text, s, len)) return;
  core_clear_selection_on(id);
  char *t = malloc(len + 1);
  if (len) memcpy(t, s, len);
  t[len] = 0;
  free(n->text);
  n->text = t;
  n->len = len;
  n->tw = -1;
  if (YGNodeHasMeasureFunc(n->yg)) YGNodeMarkDirty(n->yg);
  core_notify_damage(id);
}
static void set_hint(uint32_t id, const char *s, uint32_t len) {
  Node *n = &g_nodes[id];
  if (n->hint && n->hlen == len && !memcmp(n->hint, s, len)) return;
  char *t = malloc(len + 1);
  if (len) memcpy(t, s, len);
  t[len] = 0;
  free(n->hint);
  n->hint = t;
  n->hlen = len;
  field_hint(id);
  core_notify_damage(id);
}
static void set_aria(uint32_t id, uint32_t role, const char *s, uint32_t len) {
  Node *n = &g_nodes[id];
  n->role = (uint8_t)role;
  if ((!n->aria && !len) || (n->aria && n->alen == len && !memcmp(n->aria, s, len))) return;
  char *t = NULL;
  if (len) {
    t = malloc(len + 1);
    memcpy(t, s, len);
    t[len] = 0;
  }
  free(n->aria);
  n->aria = t;
  n->alen = len;
}
static bool create(uint32_t id, uint32_t kind, uint32_t sf) {
  if (!id || id >= MAX_ID || kind > K_IMAGE || !defined(sf & 0xffff)) return false;
  if (id >= g_cap) {
    uint32_t c = g_cap ? g_cap : 256;
    while (c <= id) c *= 2;
    g_nodes = realloc(g_nodes, c * sizeof(Node));
    memset(g_nodes + g_cap, 0, (c - g_cap) * sizeof(Node));
    g_cap = c;
  }
  if (g_nodes[id].used) return false;
  Node *n = &g_nodes[id];
  *n = (Node){.used = 1, .kind = kind, .sid = sf & 0xffff, .flags = (sf >> 16) & NF_ALL, .tw = -1, .yg = YGNodeNewWithConfig(cfg)};
  YGNodeSetContext(n->yg, (void *)(uintptr_t)id);
  if (kind == K_VLIST) {
    n->vl = calloc(1, sizeof(VList));
    n->vl->rowh = 1;
  } else if (kind == K_SCROLL) {
    n->sc = calloc(1, sizeof(Scroll));
    n->sc->yg = YGNodeNewWithConfig(cfg);
    n->sc->last_w = -1;
  } else if (kind == K_SPLIT) {
    n->sp = calloc(1, sizeof(Split));
    n->sp->min_a = 48;
    n->sp->min_b = 48;
    n->sp->actual = -1;
    n->sp->dirty = true;
  }
  g_live++;
  core_restyle(id);
  return true;
}
static void unlink_node(uint32_t id) {
  Node *n = &g_nodes[id];
  if (!n->parent) return;
  Node *p = &g_nodes[n->parent];
  YGNodeRemoveChild(parent_yg(p), n->yg);
  if (p->sp) {
    p->sp->dirty = true;
    p->sp->actual = -1;
  }
  if (n->prev) g_nodes[n->prev].next = n->next;
  else p->first = n->next;
  if (n->next) g_nodes[n->next].prev = n->prev;
  else p->last = n->prev;
  n->parent = n->prev = n->next = 0;
}
static bool insert(uint32_t p, uint32_t c, uint32_t before) {
  for (uint32_t a = p; a; a = g_nodes[a].parent)
    if (a == c) return false;
  if (before && g_nodes[before].parent != p) return false;
  if (before == c) return true;
  if (!boxy(p)) return false;
  if (g_nodes[c].parent) dmg_before(c, DMG_SUBTREE);
  unlink_node(c);
  Node *P = &g_nodes[p], *C = &g_nodes[c];
  YGNodeRef py = parent_yg(P);
  size_t at = YGNodeGetChildCount(py);
  for (uint32_t k = before; k; k = g_nodes[k].next) at--;
  C->parent = p;
  C->next = before;
  C->prev = before ? g_nodes[before].prev : P->last;
  if (C->prev) g_nodes[C->prev].next = c;
  else P->first = c;
  if (before) g_nodes[before].prev = c;
  else P->last = c;
  YGNodeInsertChild(py, C->yg, at);
  if (P->sp) {
    P->sp->dirty = true;
    P->sp->actual = -1;
  }
  core_restyle(c);
  dmg_queue(c, DMG_SUBTREE);
  return true;
}
static void drop(uint32_t id) {
  Node *n = &g_nodes[id];
  if (n->sc) YGNodeRemoveAllChildren(n->sc->yg);
  if (n->yg) YGNodeRemoveAllChildren(n->yg);
  for (uint32_t c = n->first, nx; c; c = nx) {
    nx = g_nodes[c].next;
    drop(c);
  }
  if (id == g_field) field_leave(false);
  if (id == g_modal_id) g_modal_id = 0;
  core_forget_interaction(id);
  core_anim_drop(id);
  plat_destroy(id);
#ifdef KUAW_WITH_EXT
  kuaw_ext_ui_node_drop(id);
#endif
  free(n->text);
  free(n->hint);
  free(n->aria);
  free(n->spans);
  if (n->vl) {
    if (n->vl->row)
      for (uint32_t i = 0; i < n->vl->total; i++) free(n->vl->row[i]);
    free(n->vl->row);
    free(n->vl->held);
    free(n->vl);
  }
  if (n->sc) {
    YGNodeFree(n->sc->yg);
    free(n->sc);
  }
  if (n->sp) free(n->sp);
  if (n->svg) svg_free(n->svg);
  if (n->img) image_free(n->img);
  if (n->yg) YGNodeFree(n->yg);
  *n = (Node){0};
  g_live--;
}
static void remove_node(uint32_t id) {
  core_notify_subtree_damage(id);
  unlink_node(id);
  drop(id);
}
void core_reset(void) {
  if (!cfg) {
    cfg = YGConfigNew();
    YGConfigSetPointScaleFactor(cfg, 2);
  }
  for (uint32_t i = 1; i < g_cap; i++)
    if (g_nodes[i].used && !g_nodes[i].parent) remove_node(i);
  core_anim_reset();
  for (uint32_t i = 0; i < bp_cap; i++) {
    free(bps[i].v);
    free(bps[i].pool);
    bps[i] = (Blueprint){0};
  }
  g_nbp = 0;
  for (uint32_t i = 0; i < style_cap; i++) {
    if (protos[i]) YGNodeFree(protos[i]);
    protos[i] = NULL;
    redo[i] = false;
    g_styles[i] = (KStyle){0};
  }
  redo_any = false;
  g_nstyle = 0;
  g_modal_id = 0;
  core_reset_interaction();
  cur_scale = 2.f;
  YGConfigSetPointScaleFactor(cfg, cur_scale);
  last_w = last_h = vp_w = vp_h = vp_scale = -1.f;
  memset(safe_pad, 0, sizeof safe_pad);
  memset(vp_pad, 0, sizeof vp_pad);
#if KUAW_MOBILE_CAP
  kb_pad = 0.f;
  vp_kb = 0.f;
  g_life_state = 0;
  kb_dirty = false;
#endif
  dmg_full = true;
  dmg_n = 0;
  for (uint32_t i = 0; i < dirty_n; i++)
    if (dirty_ids[i] < g_cap) g_nodes[dirty_ids[i]].damaged = 0;
  dirty_n = 0;
  dmg_page_bg = 0xffffffffu;
  static const uint32_t none[KSTYLE_WORDS];
  grow_styles(0);
  define_style(0, none);
  create(1, K_BOX, 0);
}
void core_scale(float s) {
  cur_scale = s > 0.f ? s : 1.f;
  YGConfigSetPointScaleFactor(cfg, cur_scale);
  last_w = -1;
  core_damage_all();
  for (uint32_t i = 1; i < g_cap; i++) {
    if (!g_nodes[i].used) continue;
    if (g_nodes[i].sc) g_nodes[i].sc->last_w = -1;
    if (g_nodes[i].sp) {
      g_nodes[i].sp->dirty = true;
      g_nodes[i].sp->actual = -1;
    }
  }
}
void core_safe_insets(float top, float right, float bottom, float left) {
  float v[4] = {
    isfinite(top) ? fminf(fmaxf(top, 0.f), 1000.f) : 0.f,
    isfinite(right) ? fminf(fmaxf(right, 0.f), 1000.f) : 0.f,
    isfinite(bottom) ? fminf(fmaxf(bottom, 0.f), 1000.f) : 0.f,
    isfinite(left) ? fminf(fmaxf(left, 0.f), 1000.f) : 0.f,
  };
  bool diff = false;
  for (int i = 0; i < 4; i++) diff |= fabsf(safe_pad[i] - v[i]) > 0.01f;
  if (!diff) return;
  memcpy(safe_pad, v, sizeof safe_pad);
  core_damage_all();
  if (core_alive(1)) {
    YGNodeRef y = g_nodes[1].yg;
    YGNodeStyleSetPadding(y, YGEdgeTop, safe_pad[0]);
    YGNodeStyleSetPadding(y, YGEdgeRight, safe_pad[1]);
    YGNodeStyleSetPadding(y, YGEdgeBottom, safe_pad[2]);
    YGNodeStyleSetPadding(y, YGEdgeLeft, safe_pad[3]);
    last_w = -1.f;
  }
}
#if KUAW_MOBILE_CAP
static float scroll_max_of(const Node *n) {
  const Scroll *sc = n->sc;
  if (!sc) return 0.f;
  if (kb_pad > 0.05f && last_h > 0.f) {
    float box[4], clip[4];
    float top = core_rest_box((uint32_t)(n - g_nodes), box, clip) ? box[1] : n->y;
    float eff_h = fminf(n->h, fmaxf(32.f, (last_h - kb_pad - 16.f) - top));
    return fmaxf(0.f, sc->content_h - eff_h);
  }
  return fmaxf(0.f, sc->content_h - n->h);
}
void core_keyboard_inset(float kb_h) {
  float v = isfinite(kb_h) ? fminf(fmaxf(kb_h, 0.f), 2000.f) : 0.f;
  if (fabsf(kb_pad - v) <= 0.05f) return;
  kb_pad = v;
  kb_dirty = true;
}
float core_keyboard_height(void) { return kb_pad; }
bool core_ensure_field_visible(void) {
  if (kb_pad <= 0.05f || last_h <= 0.f || !core_alive(g_field)) return false;
  bool any = false;
  float kb_top = last_h - kb_pad;
  for (uint32_t p = g_nodes[g_field].parent; p; p = g_nodes[p].parent) {
    if (!g_nodes[p].sc) continue;
    float fbox[4], fclip[4], sbox[4], sclip[4];
    if (!core_rest_box(g_field, fbox, fclip) || !core_rest_box(p, sbox, sclip)) break;
    float vis_top = fmaxf(0.f, sbox[1] + 8.f);
    float vis_bot = fminf(sbox[1] + sbox[3] - 8.f, kb_top - 12.f);
    if (vis_bot <= vis_top) break;
    float delta = 0.f;
    if (fbox[1] + fbox[3] > vis_bot) delta = (fbox[1] + fbox[3]) - vis_bot;
    if (fbox[1] - delta < vis_top) delta = fbox[1] - vis_top;
    if (fabsf(delta) > 0.5f && core_scroll(p, g_nodes[p].sc->scroll + delta)) {
      core_emit_scroll(p);
      any = true;
    }
  }
  return any;
}
void core_lifecycle(uint32_t state) {
  const char *name = NULL;
  switch (state) {
  case LIFE_ACTIVE: name = "active"; break;
  case LIFE_INACTIVE: name = "inactive"; break;
  case LIFE_BACKGROUND:
    name = "background";
    core_touch_cancel();
    break;
  case LIFE_MEMORY_WARNING: name = "memory-warning"; break;
  default: return;
  }
  if (state != LIFE_MEMORY_WARNING) {
    if (g_life_state == state) return;
    g_life_state = state;
  }
  host_emit(EV_LIFECYCLE, 1, state, name, (uint32_t)strlen(name));
}
#endif

// ---------- 虚拟列表与通用滚动容器 ----------
static void park(VList *v, uint32_t s) {
  uint32_t node = v->base + s * bps[v->bp].n;
  v->held[s] = -1;
  if (!core_alive(node)) return;
  g_nodes[node].idx = PARKED;
  YGNodeStyleSetPosition(g_nodes[node].yg, YGEdgeTop, PARKED * v->rowh);
}
static bool add_slots(uint32_t list, uint32_t want) {
  VList *v = g_nodes[list].vl;
  uint32_t bn = bps[v->bp].n;
  if (want > v->maxslot) want = v->maxslot;
  if (want <= v->nslot) return true;
  v->held = realloc(v->held, want * sizeof *v->held);
  for (uint32_t s = v->nslot; s < want; s++) {
    for (uint32_t k = 0; k < bn; k++) {
      BpNode *t = &bps[v->bp].v[k];
      uint32_t id = v->base + s * bn + k;
      if (!create(id, t->kind, t->sf)) return false;
      if (t->slots & BP_STATIC) set_text(id, bps[v->bp].pool + t->off, t->len, ACK_FORCE);
      insert(k ? v->base + s * bn + t->parent : list, id, 0);
    }
    v->nslot = s + 1;
  }
  for (uint32_t s = 0; s < v->nslot; s++) park(v, s);
  return true;
}
static bool bind_rows(uint32_t list) {
  VList *v = g_nodes[list].vl;
  if (!v->row) return true;
  if (!add_slots(list, v->count)) return false;
  uint32_t bn = bps[v->bp].n;
  for (uint32_t s = 0; s < v->nslot; s++)
    if (v->held[s] >= (int32_t)v->total) park(v, s);
  for (uint32_t r = v->first; v->nslot && r < v->first + v->count && r < v->total; r++) {
    uint32_t s = r % v->nslot, node = v->base + s * bn;
    if (v->held[s] == (int32_t)r || !v->row[r] || !core_alive(node)) continue;
    v->held[s] = (int32_t)r;
    g_nodes[node].idx = r;
    YGNodeStyleSetPosition(g_nodes[node].yg, YGEdgeTop, r * v->rowh);
    const char *p = v->row[r];
    uint16_t sid;
    memcpy(&sid, p, 2);
    p += 2;
    for (uint32_t k = 0; k < bn; k++) {
      BpNode *t = &bps[v->bp].v[k];
      if (!k) set_style(node, (t->sf & 0xffff0000u) | (sid ? sid : t->sf & 0xffff));
      if (!(t->slots & BP_TEXT)) continue;
      uint32_t l;
      memcpy(&l, p, 4);
      memcpy(&sid, p + 4, 2);
      if (core_alive(node + k)) {
        if (k) set_style(node + k, (t->sf & 0xffff0000u) | (sid ? sid : t->sf & 0xffff));
        set_text(node + k, p + 6, l, ACK_FORCE);
      }
      p += 6 + l;
    }
  }
  return true;
}
static void visible(uint32_t id) {
  VList *v = g_nodes[id].vl;
  float h = g_nodes[id].h, max = fmaxf(0, v->total * v->rowh - h), was = v->scroll;
  v->scroll = fminf(fmaxf(0, v->scroll), max);
  if (v->scroll != was) dmg_node(id, DMG_SELF);
  uint32_t f = (uint32_t)(v->scroll / v->rowh), c = (uint32_t)ceilf(h / v->rowh) + 1;
  if (f + c > v->total) c = v->total > f ? v->total - f : 0;
  if (f == v->first && c == v->count) return;
  v->first = f;
  v->count = c;
  if (v->row) bind_rows(id);
  else {
    char s[16];
    host_emit(EV_RANGE, id, f, s, (uint32_t)snprintf(s, sizeof s, "%u", c));
  }
}
float core_scroll_pos(uint32_t id) {
  if (!core_alive(id)) return 0;
  if (g_nodes[id].vl) return g_nodes[id].vl->scroll;
  if (g_nodes[id].sc) return g_nodes[id].sc->scroll;
  return 0;
}
bool core_scroll(uint32_t id, float to) {
  if (!core_alive(id)) return false;
  VList *v = g_nodes[id].vl;
  if (v) {
    float was = v->scroll;
    v->scroll = to;
    visible(id);
    if (v->scroll != was) core_notify_damage(id);
    return v->scroll != was;
  }
  Scroll *sc = g_nodes[id].sc;
  if (sc) {
    Node *n = &g_nodes[id];
#if KUAW_MOBILE_CAP
    float max = scroll_max_of(n), was = sc->scroll;
#else
    float max = fmaxf(0, sc->content_h - n->h), was = sc->scroll;
#endif
    sc->scroll = fminf(fmaxf(0, to), max);
    if (sc->scroll != was) core_notify_damage(id);
    return sc->scroll != was;
  }
  return false;
}
void core_emit_scroll(uint32_t id) {
  if (core_alive(id) && g_nodes[id].sc) {
    char s[24];
    host_emit(EV_SCROLL, id, 0, s, (uint32_t)snprintf(s, sizeof s, "%.1f", g_nodes[id].sc->scroll));
  }
}
bool core_bar_geom(uint32_t id, float *total_h, float *view_h, float *scroll_y, float thumb[4], bool *active) {
  if (!core_alive(id)) return false;
  Node *n = &g_nodes[id];
  float bw = n->sc ? border_of(style_of(n)) : 0, all = 0, vh = 0, sc = 0, top = n->y + bw;
  if (n->vl) {
    all = n->vl->total * n->vl->rowh;
    vh = n->h;
    sc = n->vl->scroll;
  } else if (n->sc) {
    all = fmaxf(0, n->sc->content_h - 2 * bw);
    vh = fmaxf(0, n->h - 2 * bw);
    sc = n->sc->scroll;
  } else return false;
  if (vh <= 0 || all <= vh + 0.5f) return false;
  sc = fminf(fmaxf(0, sc), all - vh);
  bool act = core_bar_is_active(id);
  float th = fminf(vh, fmaxf(24.f, vh * vh / all));
  float ty = top + (vh - th) * sc / (all - vh);
  float tw = act ? 6.f : 4.f;
  if (total_h) *total_h = all;
  if (view_h) *view_h = vh;
  if (scroll_y) *scroll_y = sc;
  if (active) *active = act;
  if (thumb) {
    thumb[0] = n->x + n->w - bw - tw - (act ? 2.f : 3.f);
    thumb[1] = ty;
    thumb[2] = tw;
    thumb[3] = th;
  }
  return true;
}
int core_blank(uint32_t id) {
  VList *v = g_nodes[id].vl;
  int blank = 0;
  for (uint32_t r = v->first; r < v->first + v->count; r++) {
    bool ok = false;
    for (uint32_t c = g_nodes[id].first; c && !ok; c = g_nodes[c].next) ok = g_nodes[c].idx == r;
    blank += !ok;
  }
  return blank;
}
uint32_t core_row(uint32_t id, uint32_t *row) {
  for (uint32_t p; (p = g_nodes[id].parent); id = p) {
    if (!g_nodes[p].vl || !g_nodes[p].vl->row) continue;
    *row = g_nodes[id].idx;
    return *row < g_nodes[p].vl->total ? p : 0;
  }
  return 0;
}
static bool resize_table(VList *v, uint32_t total) {
  if (total > v->rowcap) {
    uint32_t c = v->rowcap ? v->rowcap : 256;
    while (c < total) c *= 2;
    v->row = realloc(v->row, c * sizeof *v->row);
    memset(v->row + v->rowcap, 0, (c - v->rowcap) * sizeof *v->row);
    v->rowcap = c;
  }
  for (uint32_t i = total; i < v->total; i++) {
    free(v->row[i]);
    v->row[i] = NULL;
  }
  v->total = total;
  return true;
}

// ---------- 协议 ----------
#define NEED(k)                                                                                                        \
  if ((uint64_t)(k) > (uint64_t)(end - p)) return "指令越过字符串池"
#define STR(o, l)                                                                                                      \
  if ((uint64_t)(o) + (l) > pn) return "字符串越界"
static bool valid_sf(uint32_t sf) { return defined(sf & 0xffff); }
static bool size_ok(uint32_t w) {
  float f;
  memcpy(&f, &w, 4);
  return f >= 0 && f <= 1e6f;
}
static const char *run_ops(const uint32_t *p, const uint32_t *end, uint32_t ops, const char *pool, uint32_t pn, FrameInfo *fi) {
  for (uint32_t i = 0; i < ops; i++) {
    NEED(1);
    uint32_t op = *p++;
    if (op != OP_DEFSTYLE) flush_redo();
    switch (op) {
    case OP_CREATE:
      NEED(3);
      if (!create(p[0], p[1], p[2])) return "建节点失败：编号重复、越界，或样式没定义";
      p += 3;
      break;
    case OP_STYLE:
      NEED(2);
      if (!core_alive(p[0]) || !valid_sf(p[1])) return "样式编号或节点不对";
      set_style(p[0], p[1]);
      p += 2;
      break;
    case OP_INSERT:
      NEED(3);
      if (!core_alive(p[0]) || !core_alive(p[1]) || (p[2] && !core_alive(p[2])) || p[1] == 1 || !insert(p[0], p[1], p[2])) return "挂载关系不对";
      p += 3;
      break;
    case OP_TEXT:
      NEED(4);
      if (!core_alive(p[0])) return "给不存在的节点设文字";
      STR(p[1], p[2]);
      set_text(p[0], pool + p[1], p[2], p[3]);
      p += 4;
      break;
    case OP_REMOVE:
      NEED(1);
      if (!core_alive(p[0]) || p[0] == 1) return "重复删除节点";
      remove_node(p[0]);
      p += 1;
      break;
    case OP_DEFSTYLE:
      NEED(1 + KSTYLE_WORDS);
      for (int k = 2; k <= 6; k++)
        if (!size_ok(p[k])) return "样式尺寸不合法";
      if (!grow_styles(p[0])) return "样式编号越界";
      define_style(p[0], p + 1);
      p += 1 + KSTYLE_WORDS;
      break;
    case OP_DEFBP: {
      NEED(2);
      uint32_t id = p[0], c = p[1], tot = 0;
      if (id > 0xffff || !c || c > 256 || bp_defined(id)) return "蓝图不合法或重复定义";
      p += 2;
      NEED(c * 6);
      for (uint32_t k = 0; k < c; k++) {
        const uint32_t *q = p + k * 6;
        if (q[0] > K_VLIST || !valid_sf(q[2]) || (k && (q[1] >= k || p[q[1] * 6] != K_BOX))) return "蓝图节点不合法";
        if (!(q[3] & BP_STATIC)) continue;
        STR(q[4], q[5]);
        if ((uint64_t)tot + q[5] > pn) return "蓝图静态文字过长";
        tot += q[5];
      }
      grow_bps(id); // 全部校验通过才扩容：被拒收的帧不能让表变大
      BpNode *v = bps[id].v = malloc(c * sizeof(BpNode));
      memcpy(v, p, c * sizeof(BpNode));
      char *s = bps[id].pool = malloc(tot + 1);
      bps[id].n = c;
      p += c * 6;
      for (uint32_t k = 0, o = 0; k < c; k++) {
        if (!(v[k].slots & BP_STATIC)) continue;
        memcpy(s + o, pool + v[k].off, v[k].len);
        v[k].off = o;
        o += v[k].len;
      }
      break;
    }
    case OP_INST: {
      NEED(4);
      uint32_t id = p[0], base = p[1], par = p[2], bef = p[3];
      if (!bp_defined(id) || !core_alive(par) || (bef && !core_alive(bef))) return "蓝图或父节点不存在";
      p += 4;
      for (uint32_t k = 0; k < bps[id].n; k++) {
        BpNode *t = &bps[id].v[k];
        uint32_t sf = t->sf;
        const uint32_t *tx = p;
        if (t->slots & BP_TEXT) {
          NEED(2);
          STR(p[0], p[1]);
          p += 2;
        }
        if (t->slots & BP_STYLE) {
          NEED(1);
          if (!valid_sf(p[0])) return "样式编号越界";
          sf = *p++;
        }
        if (!create(base + k, t->kind, sf)) return "蓝图展开时编号冲突";
        if (t->slots & BP_TEXT && tx[1]) set_text(base + k, pool + tx[0], tx[1], ACK_FORCE); // 空的不设：和单独建节点时一样，没有文字的节点按一行高占位
        else if (t->slots & BP_STATIC) set_text(base + k, bps[id].pool + t->off, t->len, ACK_FORCE);
        if (k && !insert(base + t->parent, base + k, 0)) return "蓝图展开失败";
      }
      if (!insert(par, base, bef)) return "挂载关系不对";
      break;
    }
    case OP_STAMP:
      NEED(4);
      fi->stamp = p[0] | (uint64_t)p[1] << 32;
      fi->cpu_ns = p[2];
      fi->wall_ns = p[3];
      p += 4;
      break;
    case OP_VLIST: {
      NEED(3);
      if (!core_alive(p[0]) || !g_nodes[p[0]].vl || p[1] > MAX_ROWS || !p[2] || p[2] > 4096) return "虚拟列表参数不对";
      VList *v = g_nodes[p[0]].vl;
      bool rh = v->rowh != p[2];
      v->rowh = p[2];
      if (v->row) resize_table(v, p[1]);
      else v->total = p[1];
      if (rh)
        for (uint32_t c = g_nodes[p[0]].first; c; c = g_nodes[c].next) core_restyle(c);
      core_notify_damage(p[0]);
      if (g_nodes[p[0]].h) {
        visible(p[0]);
        if (!bind_rows(p[0])) return "槽位编号冲突";
      }
      p += 3;
      break;
    }
    case OP_INDEX: {
      NEED(2);
      if (!core_alive(p[0]) || p[1] > PARKED) return "行号给了不存在的节点";
      Node *q = &g_nodes[p[0]];
      q->idx = p[1];
      if (q->parent && g_nodes[q->parent].kind == K_VLIST) YGNodeStyleSetPosition(q->yg, YGEdgeTop, q->idx * g_nodes[q->parent].vl->rowh);
      p += 2;
      break;
    }
    case OP_VDATA: {
      NEED(4);
      if (!core_alive(p[0]) || !g_nodes[p[0]].vl || g_nodes[p[0]].vl->row || !bp_defined(p[1]) || !p[3] || p[3] > 4096) return "数据表参数不对";
      if (p[2] < 2 || (uint64_t)p[2] + (uint64_t)p[3] * bps[p[1]].n > MAX_ID) return "数据表的节点编号超出范围";
      VList *v = g_nodes[p[0]].vl;
      uint32_t total = v->total;
      v->bp = p[1];
      v->base = p[2];
      v->maxslot = p[3];
      v->total = 0;
      resize_table(v, total ? total : 1);
      resize_table(v, total);
      for (uint32_t k = 0; k < bps[v->bp].n; k++) v->cols += (bps[v->bp].v[k].slots & BP_TEXT) != 0;
      v->first = v->count = 0;
      core_notify_damage(p[0]);
      if (g_nodes[p[0]].h) visible(p[0]);
      p += 4;
      break;
    }
    case OP_ROWS: {
      NEED(4);
      uint32_t id = p[0], f = p[1], c = p[2], cols = p[3];
      if (!core_alive(id) || !g_nodes[id].vl || !g_nodes[id].vl->row) return "没有数据表";
      VList *v = g_nodes[id].vl;
      if (cols != v->cols || (uint64_t)f + c > v->total) return "行范围不对";
      p += 4;
      NEED((uint64_t)c * (1 + 3ull * cols));
      for (uint32_t r = f; r < f + c; r++) {
        uint64_t tot = 2;
        if (!defined(p[0])) return "行样式没定义";
        for (uint32_t k = 0; k < cols; k++) {
          const uint32_t *q = p + 1 + k * 3;
          STR(q[0], q[1]);
          if (!defined(q[2])) return "单元格样式没定义";
          tot += 6 + (uint64_t)q[1];
        }
        if (tot > 1u << 24) return "一行文字太长";
        char *q = malloc(tot);
        free(v->row[r]);
        v->row[r] = q;
        uint16_t sid = (uint16_t)p[0];
        memcpy(q, &sid, 2);
        q += 2;
        p++;
        for (uint32_t k = 0; k < cols; k++, p += 3) {
          sid = (uint16_t)p[2];
          memcpy(q, &p[1], 4);
          memcpy(q + 4, &sid, 2);
          if (p[1]) memcpy(q + 6, pool + p[0], p[1]);
          q += 6 + p[1];
        }
        if (v->nslot && v->held[r % v->nslot] == (int32_t)r) v->held[r % v->nslot] = -1;
      }
      if (g_nodes[id].h && !bind_rows(id)) return "槽位编号冲突";
      break;
    }
    case OP_SCROLL: {
      NEED(2);
      float to;
      memcpy(&to, p + 1, 4);
      if (!core_alive(p[0]) || (!g_nodes[p[0]].vl && !g_nodes[p[0]].sc) || !(to >= 0)) return "滚动参数不对";
      core_scroll(p[0], fminf(to, 1e12f));
      p += 2;
      break;
    }
    case OP_HINT: {
      NEED(3);
      if (!core_alive(p[0]) || g_nodes[p[0]].kind != K_INPUT) return "只能给输入框设占位语";
      STR(p[1], p[2]);
      set_hint(p[0], pool + p[1], p[2]);
      p += 3;
      break;
    }
    case OP_HOVER: {
      NEED(2);
      if (!core_alive(p[0]) || (p[1] && !defined(p[1])) || p[1] > 0xffff) return "悬停样式编号或节点不对";
      Node *n = &g_nodes[p[0]];
      uint16_t prev = active_sid(n);
      n->hsid = (uint16_t)p[1];
      core_apply_visual_style(p[0], prev);
      p += 2;
      break;
    }
    case OP_SPLIT: {
      NEED(4);
      if (!core_alive(p[0]) || !g_nodes[p[0]].sp || !size_ok(p[1]) || !size_ok(p[2]) || !size_ok(p[3])) return "分栏参数不对";
      Split *sp = g_nodes[p[0]].sp;
      float sz, ma, mb;
      memcpy(&sz, p + 1, 4);
      memcpy(&ma, p + 2, 4);
      memcpy(&mb, p + 3, 4);
      if (sp->size != sz || sp->min_a != ma || sp->min_b != mb) {
        sp->size = sz;
        sp->min_a = ma;
        sp->min_b = mb;
        sp->dirty = true;
        sp->actual = -1;
        core_notify_damage(p[0]);
      }
      p += 4;
      break;
    }
    case OP_SVG: {
      NEED(7);
      if (!core_alive(p[0]) || g_nodes[p[0]].kind != K_SVG || (p[1] & ~7u) || !size_ok(p[2]) || !size_ok(p[3]) || !size_ok(p[4])) return "矢量图参数不对";
      STR(p[5], p[6]);
      float vw, vh, sw;
      memcpy(&vw, p + 2, 4);
      memcpy(&vh, p + 3, 4);
      memcpy(&sw, p + 4, 4);
      plat_destroy(p[0]);
      svg_free(g_nodes[p[0]].svg);
      g_nodes[p[0]].svg = svg_compile(pool + p[5], p[6], p[1], vw, vh, sw);
      core_notify_damage(p[0]);
      p += 7;
      break;
    }
    case OP_CMD: {
      NEED(6);
      if (!p[0] || !p[1] || p[1] >= CMD_MAX) return "系统桌面命令不合法";
#ifndef KUAW_WITH_EXT
      if (p[1] == 16) return "系统桌面命令不合法";
#endif
      if (p[1] == CMD_MENU && ((p[2] != 0xffffffffu && !size_ok(p[2])) || (p[3] != 0xffffffffu && !size_ok(p[3])))) return "菜单坐标不合法";
      if (p[1] == CMD_TRAY && (p[2] & ~(uint32_t)(TRAY_ENABLE | TRAY_CLOSE_HIDE))) return "托盘标记不合法";
      if (p[1] == CMD_GLOBAL_KEY && p[2] > GKEY_MAX_SLOTS) return "全局热键槽位越界";
      if (p[1] == CMD_WINDOW && (p[2] >= WIN_OP_MAX || (p[2] == WIN_OP_SET_BACKDROP && p[3] >= WIN_BACKDROP_MAX))) return "窗口控制动作不合法";
      STR(p[4], p[5]);
      if (p[1] == CMD_FOCUS) {
        bool ok = false;
        if (!p[2]) {
          field_leave(true);
          ok = true;
        } else if (core_alive(p[2]) && g_nodes[p[2]].kind == K_INPUT && !(g_nodes[p[2]].flags & NF_HIDE) && !core_inert(p[2]) && core_in_modal_scope(p[2])) {
          if ((g_nodes[p[2]].w <= 0.f || g_nodes[p[2]].h <= 0.f) && last_w > 0.f && last_h > 0.f) {
            core_layout(last_w, last_h);
          }
          field_enter(p[2]);
          ok = g_field == p[2];
        }
        host_emit(EV_REPLY, p[0], ok ? 1u : 0u, "", 0);
        p += 6;
        break;
      }
      if (p[1] == CMD_MODAL) {
        bool ok = false;
        if (!p[2]) {
          g_modal_id = 0;
          ok = true;
        } else if (core_alive(p[2]) && p[2] != 1) {
          g_modal_id = p[2];
          if (g_field && !core_in_modal_scope(g_field)) field_leave(true);
          core_validate_selection();
          ok = true;
        }
#ifdef KUAW_WITH_EXT
        if (ok) kuaw_ext_ui_sync();
#endif
        host_emit(EV_REPLY, p[0], ok ? 1u : 0u, "", 0);
        p += 6;
        break;
      }
      if (p[1] == CMD_RECT) {
        if (core_alive(p[2]) && (g_nodes[p[2]].w <= 0.f || g_nodes[p[2]].h <= 0.f) && last_w > 0.f && last_h > 0.f) {
          core_layout(last_w, last_h);
        }
        float b[4] = {0}, cl[4] = {0};
        char rect[80];
        bool ok = core_alive(p[2]) && core_rest_box(p[2], b, cl); // 弹层拿它来定位，动画途中也要给落定后的位置
        int rl = ok ? snprintf(rect, sizeof rect, "%.1f,%.1f,%.1f,%.1f", b[0], b[1], b[2], b[3]) : 0;
        host_emit(EV_REPLY, p[0], ok && rl > 0 ? 1u : 0u, ok && rl > 0 ? rect : "", ok && rl > 0 ? (uint32_t)rl : 0u);
        p += 6;
        break;
      }
      if (p[1] == CMD_SEL_GET) {
        uint32_t sl = 0;
        const char *st = core_selected_text(&sl, NULL);
        host_emit(EV_REPLY, p[0], sl > 0 ? 1u : 0u, st, sl);
        p += 6;
        break;
      }
#ifdef KUAW_WITH_EXT
      if (p[1] == CMD_EXT) {
        kuaw_ext_dispatch_wire(p[0], pool + p[4], p[5]);
        p += 6;
        break;
      }
#endif
      plat_cmd(p[0], p[1], p[2], p[3], pool + p[4], p[5]);
      p += 6;
      break;
    }
    case OP_ARIA: {
      NEED(4);
      if (!core_alive(p[0]) || p[1] >= AX_MAX) return "无障碍参数不对";
      STR(p[2], p[3]);
      set_aria(p[0], p[1], pool + p[2], p[3]);
      p += 4;
      break;
    }
    case OP_IMAGE: {
      NEED(6);
      if (!core_alive(p[0]) || g_nodes[p[0]].kind != K_IMAGE || p[1] > IMG_FIT_FILL || !size_ok(p[2]) || !size_ok(p[3])) return "图像参数不对";
      STR(p[4], p[5]);
      float fbw = 0.f, fbh = 0.f;
      memcpy(&fbw, p + 2, 4);
      memcpy(&fbh, p + 3, 4);
      Node *n = &g_nodes[p[0]];
      uint16_t old_w = n->img ? n->img->nat_w : 0, old_h = n->img ? n->img->nat_h : 0;
      uint32_t old_rev = n->img ? n->img->rev : 0;
      plat_destroy(p[0]);
      image_free(n->img);
      n->img = image_load(pool + p[4], p[5], (uint8_t)p[1], fbw, fbh, old_rev);
      uint16_t new_w = n->img ? n->img->nat_w : 0, new_h = n->img ? n->img->nat_h : 0;
      if (new_w != old_w || new_h != old_h || (!old_rev && n->img)) core_restyle(p[0]);
      core_notify_damage(p[0]);
      p += 6;
      break;
    }
    case OP_ANIM: {
      NEED(4);
      uint32_t id = p[0], cfg = p[2], mask = cfg >> 20 & KANIM_ALL, nv = 0;
      if (!core_alive(id) || (cfg & 0xffff) > 60000 || p[3] > 60000 || (cfg >> 16 & 15) >= KEASE_MAX || cfg & 1u << 27) return "动画参数不对";
      for (uint32_t m = mask; m; m &= m - 1) nv += 2;
      NEED(4 + nv);
      if (!core_anim_valid(mask, p + 4)) return "动画的起止值不合法";
      core_anim_start(id, p[1], cfg, p[3], p + 4);
      p += 4 + nv;
      break;
    }
    case OP_SPANS: {
      NEED(2);
      uint32_t id = p[0], c = p[1];
      if (!core_alive(id) || (g_nodes[id].kind != K_TEXT && g_nodes[id].kind != K_BUTTON)) return "只能给文字或按钮设分段";
      if (c > 65536) return "富文本分段过多";
      p += 2;
      NEED((uint64_t)c * 3);
      uint32_t prev_end = 0;
      for (uint32_t k = 0; k < c; k++) {
        uint32_t st = p[k * 3], ln = p[k * 3 + 1], sm = p[k * 3 + 2];
        uint32_t sid = sm & 0xffffu, mask = sm >> 16;
        if (!ln || (uint64_t)st + ln > 0x7fffffffu) return "富文本分段区间不合法";
        if (st < prev_end) return "富文本分段重叠或乱序";
        if (!mask || (mask & ~KSPAN_ALL) || !defined(sid)) return "富文本分段样式不合法";
        prev_end = st + ln;
      }
      Node *n = &g_nodes[id];
      KSpan *sp = NULL;
      if (c) {
        sp = malloc(c * sizeof(KSpan));
        for (uint32_t k = 0; k < c; k++) {
          uint32_t sm = p[k * 3 + 2];
          sp[k] = (KSpan){.start = p[k * 3], .len = p[k * 3 + 1], .sid = (uint16_t)(sm & 0xffffu), .mask = (uint8_t)(sm >> 16)};
        }
      }
      bool same = n->nspan == c && (!c || !memcmp(n->spans, sp, c * sizeof(KSpan)));
      free(n->spans);
      n->spans = sp;
      n->nspan = c;
      if (!same) {
        n->tw = -1;
        if (YGNodeHasMeasureFunc(n->yg)) YGNodeMarkDirty(n->yg);
        core_notify_damage(id);
      }
      p += c * 3;
      break;
    }
    default:
      return "不认识的指令";
    }
  }
  return NULL;
}
const char *core_apply(const uint8_t *b, size_t n, FrameInfo *fi) {
  const uint32_t *h = (const uint32_t *)b;
  if (n < 16 || h[0] != KUAW_MAGIC) return "帧头不对";
  if (h[1] >> 24 != KUAW_VERSION) {
    static char msg[80];
    snprintf(msg, sizeof msg, "协议版本不符：帧是 v%u，这个宿主只认 v%u", h[1] >> 24, KUAW_VERSION);
    return msg;
  }
  uint32_t so = h[3];
  if (so < 16 || so > n || so & 3) return "字符串池偏移不对";
  fi->ops = h[2];
  fi->bytes = (uint32_t)n;
  const char *e = run_ops(h + 4, (const uint32_t *)(b + so), h[2], (const char *)b + so, (uint32_t)(n - so), fi);
  flush_redo();
  return e;
}

// ---------- 布局与可见包围盒 ----------
static float num(float v) { return isfinite(v) ? v : 0; }
static bool node_draws_or_clips(const Node *n) {
  if (n->kind != K_BOX && n->kind != K_SPLIT) return true;
  if (n->vl || n->sc || n->anim || n->hsid) return true;
  const KStyle *s = style_of(n);
  return (s->bg & 0xffu) != 0 || (border_of(s) > 0.f && (s->border & 0xffu) != 0);
}
static void place(uint32_t id, float ox, float oy, bool moved) {
  Node *n = &g_nodes[id];
  if (!moved && !YGNodeGetHasNewLayout(n->yg)) return;
  YGNodeSetHasNewLayout(n->yg, false);
  float x = ox + num(YGNodeLayoutGetLeft(n->yg)), y = oy + num(YGNodeLayoutGetTop(n->yg));
  float nw = num(YGNodeLayoutGetWidth(n->yg)), nh = num(YGNodeLayoutGetHeight(n->yg));
  bool geo_diff = fabsf(x - n->x) > 0.01f || fabsf(y - n->y) > 0.01f || fabsf(nw - n->w) > 0.01f || fabsf(nh - n->h) > 0.01f;
  if (!dmg_full && id != 1 && geo_diff && node_draws_or_clips(n)) {
    uint8_t mode = n->anim ? DMG_SUBTREE : DMG_SELF;
    if (n->w > 0.f && n->h > 0.f) dmg_node(id, mode);
    dmg_queue(id, mode);
  }
  moved = moved || x != n->x || y != n->y;
  n->x = x;
  n->y = y;
  n->w = nw;
  n->h = nh;
  uint32_t first = n->first;
  for (uint32_t c = first; c; c = g_nodes[c].next) place(c, x, y, moved);
  if (g_nodes[id].kind == K_VLIST) visible(id);
}
static float split_avail(const Node *n) {
  const KStyle *s = style_of(n);
  bool row = (s->flags & S_ROW) != 0;
  float bw = border_of(s);
  float pad = row ? (float)(core_edge(s->pad, 0) + core_edge(s->pad, 1)) : (float)(core_edge(s->pad, 2) + core_edge(s->pad, 3));
  float inner = fmaxf(0.f, (row ? n->w : n->h) - 2 * bw - pad);
  uint32_t c1 = n->first, bar = c1 ? g_nodes[c1].next : 0, c2 = bar ? g_nodes[bar].next : 0;
  float bar_sz = bar && !(g_nodes[bar].flags & NF_HIDE) ? (row ? g_nodes[bar].w : g_nodes[bar].h) : 0.f;
  float gap = (float)(s->gap_font & 0xffff);
  float gaps = (c1 && bar ? gap : 0.f) + (bar && c2 ? gap : 0.f);
  return fmaxf(0.f, inner - bar_sz - gaps);
}
float core_split_clamp(const Node *n, float want) {
  float avail = split_avail(n);
  float w = want > 0.f ? want : roundf(avail * 0.5f);
  float hi = fmaxf(n->sp->min_a, avail - n->sp->min_b);
  return fminf(avail, fminf(fmaxf(w, n->sp->min_a), hi));
}
static bool sync_splits(uint32_t id) {
  if (g_nodes[id].flags & NF_HIDE) return false;
  bool changed = false;
  if (g_nodes[id].sp && g_nodes[id].first) {
    Node *n = &g_nodes[id];
    float target = core_split_clamp(n, n->sp->size);
    if (n->sp->dirty || fabsf(n->sp->actual - target) > 0.05f) {
      n->sp->actual = target;
      n->sp->dirty = false;
      bool row = (style_of(n)->flags & S_ROW) != 0;
      const KStyle *s1 = style_of(&g_nodes[n->first]);
      YGNodeRef y1 = g_nodes[n->first].yg;
      YGNodeStyleSetFlexGrow(y1, 0);
      YGNodeStyleSetFlexShrink(y1, 0);
      if (row) {
        YGNodeStyleSetWidth(y1, target);
        if (s1->h) YGNodeStyleSetHeight(y1, s1->h);
        else YGNodeStyleSetHeightAuto(y1);
      } else {
        YGNodeStyleSetHeight(y1, target);
        if (s1->w) YGNodeStyleSetWidth(y1, s1->w);
        else YGNodeStyleSetWidthAuto(y1);
      }
      changed = true;
    }
  }
  for (uint32_t c = g_nodes[id].first; c; c = g_nodes[c].next)
    if (sync_splits(c)) changed = true;
  return changed;
}
static bool sync_scrolls(uint32_t id) {
  if (g_nodes[id].flags & NF_HIDE) return false;
  bool changed = false;
  Scroll *sc = g_nodes[id].sc;
  if (sc) {
    Node *n = &g_nodes[id];
    float iw = n->w, nh = n->h, cx = n->x, cy = n->y;
    uint32_t first = n->first;
    if (YGNodeIsDirty(sc->yg) || fabsf(iw - sc->last_w) > 0.01f) {
      float old_ch = sc->content_h, old_sc = sc->scroll;
      YGNodeCalculateLayout(sc->yg, iw, YGUndefined, YGDirectionLTR);
      sc->last_w = iw;
      sc->content_h = num(YGNodeLayoutGetHeight(sc->yg));
#if KUAW_MOBILE_CAP
      float max_s = scroll_max_of(n);
#else
      float max_s = fmaxf(0.f, sc->content_h - nh);
#endif
      if (sc->scroll > max_s) sc->scroll = max_s;
      if (sc->scroll != old_sc) {
        dmg_node(id, DMG_SELF);
      } else if (fabsf(sc->content_h - old_ch) > 0.5f && (old_ch > nh + 0.5f || sc->content_h > nh + 0.5f)) {
        float box[4], clip[4];
        if (!dmg_full && core_box(id, box, clip)) {
          float strip[4] = {fmaxf(box[0], box[0] + box[2] - 12.f), box[1], fminf(12.f, box[2]), box[3]};
          dmg_add_clipped(strip, clip);
        }
      }
      for (uint32_t c = first; c; c = g_nodes[c].next) place(c, cx, cy, true);
      changed = true;
    }
#if KUAW_MOBILE_CAP
    else {
      float max_s = scroll_max_of(n);
      if (sc->scroll > max_s + 0.01f) {
        sc->scroll = max_s;
        dmg_node(id, DMG_SELF);
        core_emit_scroll(id);
        changed = true;
      }
    }
#endif
  }
  for (uint32_t c = g_nodes[id].first; c; c = g_nodes[c].next)
    if (sync_scrolls(c)) changed = true;
  return changed;
}
bool core_layout(float w, float h) {
  YGNodeRef r = g_nodes[1].yg;
  bool laid = false;
  for (int i = 0; i < 4; i++) {
    bool step = false;
    if (YGNodeIsDirty(r) || w != last_w || h != last_h) {
      if (w != last_w || h != last_h) core_damage_all();
      YGNodeStyleSetMinHeight(r, h);
      YGNodeStyleSetWidth(r, w);
      YGNodeCalculateLayout(r, w, YGUndefined, YGDirectionLTR);
      last_w = w;
      last_h = h;
      place(1, 0, 0, false);
      step = true;
    }
    if (sync_scrolls(1)) step = true;
    if (sync_splits(1)) step = true;
    if (!step) break;
    laid = true;
  }
#if KUAW_MOBILE_CAP
  if (kb_dirty) {
    kb_dirty = false;
    if (sync_scrolls(1)) laid = true;
  }
  if (core_ensure_field_visible()) laid = true;
  if (g_live > 1 && (fabsf(w - vp_w) > 0.05f || fabsf(h - vp_h) > 0.05f || fabsf(cur_scale - vp_scale) > 0.005f ||
                     fabsf(safe_pad[0] - vp_pad[0]) > 0.05f || fabsf(safe_pad[1] - vp_pad[1]) > 0.05f ||
                     fabsf(safe_pad[2] - vp_pad[2]) > 0.05f || fabsf(safe_pad[3] - vp_pad[3]) > 0.05f ||
                     fabsf(kb_pad - vp_kb) > 0.05f)) {
    vp_w = w;
    vp_h = h;
    vp_scale = cur_scale;
    vp_kb = kb_pad;
    memcpy(vp_pad, safe_pad, sizeof vp_pad);
    char vp[112];
    int n = kb_pad > 0.05f
      ? snprintf(vp, sizeof vp, "%.1f,%.1f,%.2f,%.1f,%.1f,%.1f,%.1f,%.1f",
                 w, h, cur_scale, safe_pad[0], safe_pad[1], safe_pad[2], safe_pad[3], kb_pad)
      : snprintf(vp, sizeof vp, "%.1f,%.1f,%.2f,%.1f,%.1f,%.1f,%.1f",
                 w, h, cur_scale, safe_pad[0], safe_pad[1], safe_pad[2], safe_pad[3]);
    if (n > 0) host_emit(EV_VIEWPORT, 1, 0, vp, (uint32_t)n);
  }
#else
  if (g_live > 1 && (fabsf(w - vp_w) > 0.05f || fabsf(h - vp_h) > 0.05f || fabsf(cur_scale - vp_scale) > 0.005f ||
                     fabsf(safe_pad[0] - vp_pad[0]) > 0.05f || fabsf(safe_pad[1] - vp_pad[1]) > 0.05f ||
                     fabsf(safe_pad[2] - vp_pad[2]) > 0.05f || fabsf(safe_pad[3] - vp_pad[3]) > 0.05f)) {
    vp_w = w;
    vp_h = h;
    vp_scale = cur_scale;
    memcpy(vp_pad, safe_pad, sizeof vp_pad);
    char vp[96];
    int n = snprintf(vp, sizeof vp, "%.1f,%.1f,%.2f,%.1f,%.1f,%.1f,%.1f", w, h, cur_scale, safe_pad[0], safe_pad[1], safe_pad[2], safe_pad[3]);
    if (n > 0) host_emit(EV_VIEWPORT, 1, 0, vp, (uint32_t)n);
  }
#endif
  return laid;
}

// 从节点往上走到根，把矩形 r、裁剪区 c（都是左、上、右、下）换算到窗口坐标
static bool climb(uint32_t id, float r[4], float c[4], bool anim) {
  c[0] = c[1] = -1e9f;
  c[2] = c[3] = 1e9f;
  for (uint32_t k = id;; k = g_nodes[k].parent) {
    if (g_nodes[k].flags & NF_HIDE) return false;
    float m[5];
    if (anim && core_anim_xform(&g_nodes[k], m))
      for (int i = 0; i < 4; i++) {
        r[i] = m[i & 1] + (r[i] - m[i & 1]) * m[4] + m[2 + (i & 1)];
        if (fabsf(c[i]) < 1e9f) c[i] = m[i & 1] + (c[i] - m[i & 1]) * m[4] + m[2 + (i & 1)];
      }
    if (!g_nodes[k].parent) return k == 1;
    Node *p = &g_nodes[g_nodes[k].parent];
    float s = 0;
    bool scr = core_has_scroll(p, &s);
    if (!scr && !anim_clips(p)) continue;
    float bw = p->sc ? border_of(style_of(p)) : 0;
    r[1] -= s;
    r[3] -= s;
    c[0] = fmaxf(c[0], p->x + bw);
    c[2] = fminf(c[2], p->x + p->w - bw);
    c[1] = fmaxf(c[1] - s, p->y + bw);
    c[3] = fminf(c[3] - s, p->y + p->h - bw);
  }
}
static bool boxed(uint32_t id, float r[4], float box[4], float clip[4], bool anim) {
  float c[4];
  if (!climb(id, r, c, anim)) return false;
  box[0] = r[0];
  box[1] = r[1];
  box[2] = r[2] - r[0];
  box[3] = r[3] - r[1];
  clip[0] = c[0];
  clip[1] = c[1];
  clip[2] = fmaxf(0.f, c[2] - c[0]);
  clip[3] = fmaxf(0.f, c[3] - c[1]);
  return g_nodes[id].w > 0 && g_nodes[id].h > 0;
}
bool core_box(uint32_t id, float box[4], float clip[4]) {
  const Node *n = &g_nodes[id];
  return boxed(id, (float[4]){n->x, n->y, n->x + n->w, n->y + n->h}, box, clip, true);
}
bool core_rest_box(uint32_t id, float box[4], float clip[4]) {
  const Node *n = &g_nodes[id];
  return boxed(id, (float[4]){n->x, n->y, n->x + n->w, n->y + n->h}, box, clip, false);
}
static void spread(uint32_t id, float r[4]) {
  const Node *n = &g_nodes[id];
  r[0] = fminf(r[0], n->x);
  r[1] = fminf(r[1], n->y);
  r[2] = fmaxf(r[2], n->x + n->w);
  r[3] = fmaxf(r[3], n->y + n->h);
  if (n->vl || n->sc || anim_clips(n)) return; // 裁掉了，里面的伸不出来
  for (uint32_t k = n->first; k; k = g_nodes[k].next) {
    if (g_nodes[k].flags & NF_HIDE) continue;
    float sub[4] = {1e9f, 1e9f, -1e9f, -1e9f}, m[5];
    spread(k, sub);
    if (sub[2] <= sub[0] || sub[3] <= sub[1]) continue;
    if (core_anim_xform(&g_nodes[k], m))
      for (int i = 0; i < 4; i++) sub[i] = m[i & 1] + (sub[i] - m[i & 1]) * m[4] + m[2 + (i & 1)];
    r[0] = fminf(r[0], sub[0]);
    r[1] = fminf(r[1], sub[1]);
    r[2] = fmaxf(r[2], sub[2]);
    r[3] = fmaxf(r[3], sub[3]);
  }
}
bool core_paint_box(uint32_t id, float box[4], float clip[4]) {
  if (!core_alive(id)) return false;
  float r[4] = {1e9f, 1e9f, -1e9f, -1e9f}, c[4];
  spread(id, r);
  if (!climb(id, r, c, true)) return false;
  box[0] = r[0];
  box[1] = r[1];
  box[2] = r[2] - r[0];
  box[3] = r[3] - r[1];
  clip[0] = c[0];
  clip[1] = c[1];
  clip[2] = fmaxf(0.f, c[2] - c[0]);
  clip[3] = fmaxf(0.f, c[3] - c[1]);
  return box[2] > 0.f && box[3] > 0.f;
}

// ---------- 细粒度脏矩形累加器（最多 KDAMAGE_MAX=4 个两两不相交物理整像素子矩形） ----------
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
static void dmg_add_clipped(const float box[4], const float clip[4]) {
  if (dmg_full) return;
  float x0 = fmaxf(box[0], clip[0]), y0 = fmaxf(box[1], clip[1]);
  float x1 = fminf(box[0] + box[2], clip[0] + clip[2]);
  float y1 = fminf(box[1] + box[3], clip[1] + clip[3]);
  if (!isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1) || x1 <= x0 || y1 <= y0) return;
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
  if (id == 1) {
    core_damage_all();
    return;
  }
  if (node_draws_or_clips(&g_nodes[id])) {
    float box[4], clip[4];
    if (core_paint_box(id, box, clip)) dmg_add_clipped(box, clip);
    return;
  }
  for (uint32_t c = g_nodes[id].first; c; c = g_nodes[c].next) dmg_subtree_walk(c);
}
static void dmg_node(uint32_t id, uint8_t mode) {
  if (dmg_full || !core_alive(id)) return;
  if (id == 1) {
    core_damage_all();
    return;
  }
  if (mode == DMG_SUBTREE) {
    dmg_subtree_walk(id);
    return;
  }
  float box[4], clip[4];
  if ((g_nodes[id].anim ? core_paint_box : core_box)(id, box, clip)) dmg_add_clipped(box, clip);
}
static void dmg_before(uint32_t id, uint8_t mode) {
  dmg_node(id, mode);
}
static void dmg_queue(uint32_t id, uint8_t mode) {
  if (dmg_full || !core_alive(id)) return;
  if (id == 1) {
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
static void dmg_flush_pending(void) {
  uint32_t bg = core_alive(1) ? bg_of(&g_nodes[1]) : 0u;
  for (uint32_t k = core_alive(1) ? g_nodes[1].first : 0; k && !(bg & 255u); k = g_nodes[k].next)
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
    if (!core_alive(id)) continue;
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
  dmg_before(id, DMG_SELF);
  dmg_queue(id, DMG_SELF);
}
void core_notify_damage(uint32_t id) {
  dmg_before(id, DMG_SELF);
  dmg_queue(id, DMG_SELF);
  plat_damage(id);
}
void core_notify_subtree_damage(uint32_t id) {
  dmg_before(id, DMG_SUBTREE);
  dmg_queue(id, DMG_SUBTREE);
  plat_damage(id);
}
void core_damage_paint_now(uint32_t id) {
  if (dmg_full || !core_alive(id)) return;
  if (id == 1) {
    core_damage_all();
    return;
  }
  float box[4], clip[4];
  if (core_paint_box(id, box, clip)) dmg_add_clipped(box, clip);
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
