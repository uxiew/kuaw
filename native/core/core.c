// 微内核主干：场景节点树、16 位动态样式驻留表、KUAW v1 二进制帧协议校验器与 Yoga 增量布局。
// 脏矩形代数见 core/damage.c，虚拟列表引擎见 core/vlist.c，交互物理引擎见 core/input.c，无障碍投影见 core/a11y.c，输入框状态机见 core/field.c。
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
KStyleMore **g_mores;
uint32_t core_z_styles;
Blueprint *g_core_bps;
uint32_t g_cap, g_live, g_measured, g_nstyle, g_nbp;
static YGNodeRef *protos; // 每个样式编号留一个样板 Yoga 节点，建节点时整份拷样式
static bool *redo, redo_any; // 这一帧里被重新定义、还没同步到节点的样式
static uint32_t style_cap, bp_cap;
#if KUAW_MOBILE_CAP
static float kb_pad, vp_kb;
static uint32_t g_life_state;
static bool kb_dirty;
#endif

float core_cur_scale(void) { return g_kw->scale; }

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

// ---------- 窗口 ----------
static KWin main_win = {.root = 1, .scale = 2.f, .w = -1.f, .h = -1.f, .vp = {-1.f, -1.f, -1.f}, .dmg_bg = 0xffffffffu, .dmg_full = true};
KWin *g_kw = &main_win;
uint32_t g_win_n = 1;
void (*g_before_relaunch)(void);
static KWin *wins[KWIN_MAX] = {&main_win};
static bool wins_dirty; // 这一帧里有窗口要开、改、关

KWin *core_win_at(uint32_t win) { return win < KWIN_MAX ? wins[win] : NULL; }
uint32_t core_win(void) {
  for (uint32_t i = 0; i < KWIN_MAX; i++)
    if (wins[i] == g_kw) return i;
  return 0;
}
bool core_win_use(uint32_t win) {
  KWin *w = core_win_at(win);
  if (!w || !w->root) return false;
  g_kw = w;
  return true;
}
uint32_t core_win_of(uint32_t id) {
  if (!core_alive(id)) return KWIN_NONE;
  while (g_nodes[id].parent) id = g_nodes[id].parent;
  return id == 1 ? 0 : g_nodes[id].kind == K_WINDOW ? g_nodes[id].idx : KWIN_NONE;
}
KWin *core_goto(uint32_t id) {
  KWin *was = g_kw, *w = g_win_n > 1 ? core_win_at(core_win_of(id)) : NULL; // 只有一个窗口时不用一路找上去
  if (w) g_kw = w;
  return was;
}
static KWin *active = &main_win; // 系统把键盘给了哪个窗口
void core_win_active(uint32_t win) {
  KWin *w = core_win_at(win), *was = g_kw, *old = active;
  if (!w || !w->root || w == old) return;
  active = w;
  if (old && old->root) {
    g_kw = old;
    core_surface_tell(false);
    host_emit(EV_WINDOW, old->root, WINEV_BLUR, "", 0);
  }
  g_kw = w;
  core_surface_tell(true);
  host_emit(EV_WINDOW, w->root, WINEV_FOCUS, "", 0);
  g_kw = was;
}
bool core_win_is_active(void) { return g_kw == active; }
static bool win_new(uint32_t id) { // 建节点时就占好位子：子节点要用它的缩放来对齐像素
  uint32_t i = 1;
  while (i < KWIN_MAX && wins[i]) i++;
  KWin *w = i < KWIN_MAX ? calloc(1, sizeof *w) : NULL;
  if (!w) return false;
  w->root = id;
  w->scale = main_win.scale; // 先按主窗口的，平台开好窗口后再告诉实际的
  w->w = w->h = w->vp[0] = w->vp[1] = w->vp[2] = -1.f;
  w->dmg_bg = 0xffffffffu;
  w->dmg_full = true;
  w->cfg = YGConfigNew();
  YGConfigSetPointScaleFactor(w->cfg, w->scale);
  wins[i] = w;
  g_nodes[id].idx = i;
  g_win_n++;
  return true;
}
static void wins_flush(void) { // 一帧收完、节点都到位了再动系统窗口：开窗口会当场发回一堆消息
  if (!wins_dirty) return;
  wins_dirty = false;
  KWin *was = g_kw;
#ifdef KUAW_WITH_EXT
  for (uint32_t i = 1; i < KWIN_MAX; i++)
    if (wins[i] && !wins[i]->root) { // 要关窗口了：先让搬出去的 WebView 换好父窗口，不然 Windows、GTK 会把它跟着旧窗口一起销毁
      kuaw_ext_ui_sync();
      break;
    }
#endif
  for (uint32_t i = 1; i < KWIN_MAX; i++) {
    KWin *w = g_kw = wins[i];
    if (!w) continue;
    if (!w->root) {
      if (w->opened) plat_win_close(i);
      if (active == w) active = NULL; // 等系统说键盘给了谁
      if (was == w) was = &main_win;
      wins[i] = NULL;
      g_win_n--;
      YGConfigFree(w->cfg);
      free(w->dirty);
      free(w->title);
      free(w);
    } else if (w->attached && !w->opened) {
      w->opened = true;
      w->changed = false;
      plat_win_open(i);
      w->resize = false;
    } else if (w->opened && w->changed) {
      w->changed = false;
      plat_win_change(i);
      w->resize = false;
    }
  }
  g_kw = was;
}

static bool defined(uint32_t sid) { return sid < g_nstyle && protos[sid]; }
static bool bp_defined(uint32_t id) { return id < g_nbp && g_core_bps[id].n; }
static bool boxy(uint32_t id) {
  uint8_t k = g_nodes[id].kind;
  return k == K_BOX || k == K_VLIST || k == K_SCROLL || k == K_SPLIT || k == K_WINDOW;
}
static YGNodeRef parent_yg(const Node *p) { return p->sc ? (YGNodeRef)p->sc->yg : (YGNodeRef)p->yg; }

uint32_t core_modal_root(void) {
  uint32_t m = g_kw->modal;
  if (!core_alive(m)) return 0;
  for (uint32_t k = m;; k = g_nodes[k].parent) {
    if (node_gone(&g_nodes[k])) return 0;
    if (!g_nodes[k].parent) return k == g_kw->root ? m : 0;
  }
}
static uint32_t root_child_of(uint32_t id) {
  while (id && g_nodes[id].parent && !core_is_root(g_nodes[id].parent)) id = g_nodes[id].parent;
  return (id && g_nodes[id].parent) ? id : 0;
}
static bool in_modal_scope(uint32_t id) {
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
bool core_in_modal_scope(uint32_t id) { // 弹窗只挡它自己那个窗口
  KWin *was = core_goto(id);
  bool in = in_modal_scope(id);
  g_kw = was;
  return in;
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
  float side = n->kind == K_INPUT && !s->pad ? 8 : 0;
  float vpad = is_multi_input(n) && !s->pad ? 6 : 0;
  float l = bw_of(n, 0) + pad_of(n, 0) + side, t = bw_of(n, 2) + pad_of(n, 2) + vpad;
  *x = n->x + l;
  *y = n->y + t;
  *w = fmaxf(0, n->w - l - bw_of(n, 1) - pad_of(n, 1) - side);
  *h = fmaxf(0, n->h - t - bw_of(n, 3) - pad_of(n, 3) - vpad);
}

// ---------- 样式 ----------
static void pad_root(const KWin *w) { // 根的内边距留给刘海、手势条
  static const YGEdge E[4] = {YGEdgeTop, YGEdgeRight, YGEdgeBottom, YGEdgeLeft};
  for (int i = 0; i < 4; i++) YGNodeStyleSetPadding(g_nodes[w->root].yg, E[i], w->pad[i]);
}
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
  if (id == 1) pad_root(&main_win);
  if (leaf && !s->w) YGNodeStyleSetFlexShrink(y, 1);
  if (fixed && !s->h) YGNodeStyleSetHeight(y, line_h(s) + button_pad(n, false) + pad_of(n, 2) + pad_of(n, 3) + bw_of(n, 2) + bw_of(n, 3));
  if (n->kind == K_INPUT && !s->h) YGNodeStyleSetHeight(y, (is_multi_input(n) ? line_h(s) * 3 + 12 : line_h(s) + 10) + bw_of(n, 2) + bw_of(n, 3));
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
  if ((n->kind == K_VLIST || n->kind == K_SCROLL || is_surface(n)) && !s->h) {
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
    if (g_mores[asid]) { // 这几样只管外框，里面的内容该多高多高
      YGNodeStyleSetMaxHeight(cy, YGUndefined);
      YGNodeStyleSetAspectRatio(cy, YGUndefined);
      YGNodeStyleSetPositionType(cy, YGPositionTypeRelative);
      for (int i = 0; i < 4; i++) YGNodeStyleSetPosition(cy, E[i], YGUndefined);
    }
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
    YGNodeStyleSetPosition(y, YGEdgeLeft, margin_of(n, 0));
    YGNodeStyleSetPosition(y, YGEdgeTop, margin_of(n, 2));
    if (margin_of(n, 0) != 0.f) YGNodeStyleSetMargin(y, YGEdgeLeft, 0);
    if (margin_of(n, 2) != 0.f) YGNodeStyleSetMargin(y, YGEdgeTop, 0);
    if (!s->w) YGNodeStyleSetPosition(y, YGEdgeRight, 0);
    if (!s->h) YGNodeStyleSetPosition(y, YGEdgeBottom, 0);
  }
  if (n->anim) core_anim_sizes(id); // 动画途中换了样式：宽高还归动画管
  if (YGNodeHasMeasureFunc(y) && n->tw < 0) YGNodeMarkDirty(y);
}
static bool same_font(const KStyle *a, const KStyle *b) { return font_of(a) == font_of(b) && !((a->flags ^ b->flags) & (S_BOLD | S_MONO)); }
static bool same_layout(uint32_t sa, uint32_t sb) {
  const KStyle *a = &g_styles[sa], *b = &g_styles[sb];
  return !g_mores[sa] && !g_mores[sb] && !((a->flags ^ b->flags) & ~(3u << S_TEXT_ALIGN)) && !memcmp(&a->w, &b->w, KSTYLE_LAYOUT_BYTES - 4);
}
// 样式 sid 画得到框外面去（阴影，或者换层级时伸出去的子元素）。换掉它之前要按旧样子报一次脏，不然外面那圈旧阴影擦不掉
static bool reaches_out(uint32_t sid) { return !core_dmg_is_full() && g_mores[sid] && g_mores[sid]->mask & (KX_SHADOW | KX_Z); }

void core_apply_visual_style(uint32_t id, uint16_t prev_asid) {
  Node *n = &g_nodes[id];
  uint16_t now_asid = active_sid(n);
  if (prev_asid == now_asid) return;
  if (reaches_out(prev_asid)) {
    uint16_t sid = n->sid, hsid = n->hsid, psid = n->psid;
    n->sid = prev_asid; // 调用方已经换好了，临时换回去量一下
    n->hsid = n->psid = 0;
    core_dmg_node(id, DMG_SELF);
    n->sid = sid;
    n->hsid = hsid;
    n->psid = psid;
  }
  if (!same_font(&g_styles[prev_asid], &g_styles[now_asid])) {
    n->tw = -1;
    if (YGNodeHasMeasureFunc(n->yg)) YGNodeMarkDirty(n->yg);
  }
  if (!same_layout(prev_asid, now_asid)) core_restyle(id);
  core_trans_style_change(id, prev_asid, now_asid);
  core_notify_damage(id);
}
void core_set_style(uint32_t id, uint32_t sf) {
  Node *n = &g_nodes[id];
  uint16_t prev_asid = active_sid(n), old_sid = n->sid, next_sid = sf & 0xffff;
  uint16_t was = n->flags, next_flags = (uint16_t)((sf >> 16) & NF_ALL);
  uint16_t mode_diff = (was ^ next_flags) & (NF_HIDE | NF_MULTI | NF_PASS | NF_FLOAT);
  uint8_t dmg_mode = ((was ^ next_flags) & (NF_HIDE | NF_FLOAT)) ? DMG_SUBTREE : DMG_SELF;
  if (old_sid != next_sid || was != next_flags) core_dmg_before(id, dmg_mode);
  n->sid = next_sid;
  n->flags = next_flags;
  uint16_t now_asid = active_sid(n);
  if (old_sid != next_sid && now_asid == next_sid) core_trans_drop(id);
  if (!same_font(&g_styles[prev_asid], &g_styles[now_asid])) {
    n->tw = -1;
    if (YGNodeHasMeasureFunc(n->yg)) YGNodeMarkDirty(n->yg);
  }
  bool layout = prev_asid != now_asid && !same_layout(prev_asid, now_asid);
  if (layout || mode_diff) core_restyle(id);
  if ((was ^ n->flags) & (NF_MULTI | NF_PASS)) field_hint(id);
  if ((was ^ n->flags) & (NF_HIDE | NF_SELECT)) core_validate_selection();
  if (old_sid != n->sid || prev_asid != now_asid || was != n->flags) {
    core_dmg_queue(id, dmg_mode);
    plat_damage(id);
  }
}
static bool grow_styles(uint32_t sid) {
  if (sid > 0xffff) return false;
  if (sid >= style_cap) {
    uint32_t c = style_cap ? style_cap : 256;
    while (c <= sid) c *= 2;
    g_styles = realloc(g_styles, c * sizeof *g_styles);
    g_mores = realloc(g_mores, c * sizeof *g_mores);
    protos = realloc(protos, c * sizeof *protos);
    redo = realloc(redo, c * sizeof *redo);
    memset(g_styles + style_cap, 0, (c - style_cap) * sizeof *g_styles);
    memset(g_mores + style_cap, 0, (c - style_cap) * sizeof *g_mores);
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
    g_core_bps = realloc(g_core_bps, c * sizeof *g_core_bps);
    memset(g_core_bps + bp_cap, 0, (c - bp_cap) * sizeof *g_core_bps);
    bp_cap = c;
  }
  if (id >= g_nbp) g_nbp = id + 1;
}
static void drop_more(uint32_t sid) {
  if (!g_mores[sid]) return;
  if (g_mores[sid]->z) core_z_styles--;
  free(g_mores[sid]);
  g_mores[sid] = NULL;
}
static uint32_t more_words(uint32_t mask) { // 掩码后面跟几个字
  uint32_t n = 0;
  for (uint32_t i = 0; i < 9; i++)
    if (mask >> i & 1) n += i < 3 ? 1 : 4;
  return n;
}
// 刚定义好的样式再加上不常用的那些。返回错误说明，NULL = 没问题
static const char *define_more(uint32_t sid, uint32_t mask, const uint32_t *w) {
  static const YGEdge E[4] = {YGEdgeLeft, YGEdgeRight, YGEdgeTop, YGEdgeBottom};
  const KStyle *s = &g_styles[sid];
  KStyleMore e = {.mask = mask};
  float v[4];
  for (int i = 0; i < 4; i++) {
    e.bw[i] = border_of(s);
    e.rad[i] = radius_of(s);
    e.pad[i] = (float)core_edge(s->pad, i);
    e.margin[i] = (float)core_edge(s->margin, i);
    e.pos[i] = NAN;
  }
  for (uint32_t b = 0; b < 9; b++) {
    if (!(mask >> b & 1)) continue;
    uint32_t bit = 1u << b, n = b < 3 ? 1 : 4;
    memcpy(v, w, n * 4);
    for (uint32_t i = 0; i < n; i++) {
      if (bit == KX_Z || (bit == KX_SHADOW && i == 3) || (bit == KX_POS && isnan(v[i]))) continue;
      if (!(fabsf(v[i]) <= 1e6f) || (v[i] < 0.f && bit != KX_MARGIN && bit != KX_POS && !(bit == KX_SHADOW && i < 2))) return "附加样式的数值不合法";
    }
    if (bit == KX_MAXH) e.max_h = v[0];
    else if (bit == KX_ASPECT) e.aspect = v[0];
    else if (bit == KX_Z) memcpy(&e.z, w, 4);
    else if (bit == KX_SHADOW) memcpy(e.shadow, v, 12), e.shadow_color = w[3];
    else memcpy(bit == KX_BORDER ? e.bw : bit == KX_RADIUS ? e.rad : bit == KX_PAD ? e.pad : bit == KX_MARGIN ? e.margin : e.pos, v, 16);
    w += n;
  }
  if (e.z < -32768 || e.z > 32767 || e.shadow[2] > 256.f) return "附加样式的数值不合法";
  drop_more(sid);
  g_mores[sid] = malloc(sizeof e);
  *g_mores[sid] = e;
  if (e.z) core_z_styles++;
  YGNodeRef y = protos[sid];
  if (mask & KX_MAXH) YGNodeStyleSetMaxHeight(y, e.max_h);
  if (mask & KX_ASPECT && e.aspect > 0.f) YGNodeStyleSetAspectRatio(y, e.aspect);
  if (mask & KX_ABS) YGNodeStyleSetPositionType(y, YGPositionTypeAbsolute);
  for (int i = 0; i < 4; i++) {
    if (mask & KX_BORDER) YGNodeStyleSetBorder(y, E[i], e.bw[i]);
    if (mask & KX_PAD) YGNodeStyleSetPadding(y, E[i], e.pad[i]);
    if (mask & KX_MARGIN) YGNodeStyleSetMargin(y, E[i], e.margin[i]);
    if (mask & KX_POS && !isnan(e.pos[i])) YGNodeStyleSetPosition(y, E[i], e.pos[i]);
  }
  return NULL;
}
static void define_style(uint32_t sid, const uint32_t *words) {
  static const YGJustify J[8] = {YGJustifyFlexStart, YGJustifyCenter, YGJustifyFlexEnd, YGJustifySpaceBetween, YGJustifySpaceAround, YGJustifySpaceEvenly};
  static const YGAlign A[8] = {YGAlignStretch, YGAlignFlexStart, YGAlignCenter, YGAlignFlexEnd};
  static const YGEdge E[4] = {YGEdgeLeft, YGEdgeRight, YGEdgeTop, YGEdgeBottom};
  KStyle *s = &g_styles[sid];
  if (reaches_out(sid))
    for (uint32_t i = 1; i < g_cap; i++)
      if (g_nodes[i].used && active_sid(&g_nodes[i]) == sid) core_dmg_node(i, DMG_SELF);
  memcpy(s, words, sizeof *s);
  drop_more(sid);
  YGNodeRef y = YGNodeNewWithConfig(main_win.cfg);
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
    bool hit = redo[n->sid] || (n->hsid && redo[n->hsid]) || (n->psid && redo[n->psid]);
    if (!hit) {
      for (uint32_t k = 0; k < n->nspan; k++)
        if (n->spans[k].sid < style_cap && redo[n->spans[k].sid]) { hit = true; break; }
    }
    if (!hit) continue;
    core_trans_drop(i);
    n->tw = -1;
    core_restyle(i);
    core_notify_damage(i);
  }
  memset(redo, 0, style_cap * sizeof *redo);
}

// ---------- 节点树 ----------
void core_set_text(uint32_t id, const char *s, uint32_t len, uint32_t ack) {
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
bool core_create_node(uint32_t id, uint32_t kind, uint32_t sf) {
  if (!id || id >= MAX_ID || kind > K_WINDOW || !defined(sf & 0xffff)) return false;
  if (id >= g_cap) {
    uint32_t c = g_cap ? g_cap : 256;
    while (c <= id) c *= 2;
    g_nodes = realloc(g_nodes, c * sizeof(Node));
    memset(g_nodes + g_cap, 0, (c - g_cap) * sizeof(Node));
    g_cap = c;
  }
  if (g_nodes[id].used) return false;
  Node *n = &g_nodes[id];
  *n = (Node){.used = 1, .kind = kind, .sid = sf & 0xffff, .flags = (sf >> 16) & NF_ALL, .tw = -1};
  if (kind == K_WINDOW && !win_new(id)) {
    n->used = 0;
    return false;
  }
  YGConfigRef cfg = kind == K_WINDOW ? wins[n->idx]->cfg : main_win.cfg; // 别的节点挂进窗口时再换成那个窗口的
  n->yg = YGNodeNewWithConfig(cfg);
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
static bool under(uint32_t id, uint32_t top) {
  while (id && id != top) id = g_nodes[id].parent;
  return id != 0;
}
static void rehome(uint32_t id, const KWin *to) { // 整棵子树换到另一个窗口的格子和画布上。节点、文字、滚动位置、绑着的终端都不动
  Node *n = &g_nodes[id];
  plat_destroy(id); // 位图、排好的字都绑在旧窗口的画布上，带过去 Direct2D 会报 D2DERR_WRONG_RESOURCE_DOMAIN，什么都画不出来
  n->damaged = 0;
  YGNodeSetConfig(n->yg, to->cfg);
  if (n->sc) {
    YGNodeSetConfig(n->sc->yg, to->cfg);
    n->sc->last_w = -1;
  }
  if (n->sp) {
    n->sp->dirty = true;
    n->sp->actual = -1;
  }
  for (uint32_t c = n->first; c; c = g_nodes[c].next) rehome(c, to);
}
bool core_insert_node(uint32_t p, uint32_t c, uint32_t before) {
  if (g_nodes[c].kind == K_WINDOW) { // 它自己就是一棵树的顶，不进 1 号根的子节点链表：排版、绘制、点击从根往下走时就碰不到别的窗口
    if (p != 1) return false;
    wins[g_nodes[c].idx]->attached = wins_dirty = true;
    return true;
  }
  for (uint32_t a = p; a; a = g_nodes[a].parent)
    if (a == c) return false;
  if (before && g_nodes[before].parent != p) return false;
  if (before == c) return true;
  if (!boxy(p)) return false;
  KWin *from = NULL, *to = NULL, *was = g_kw;
  if (g_win_n > 1) {
    from = core_win_at(core_win_of(c));
    to = core_win_at(core_win_of(p));
  }
  if (g_nodes[c].parent) core_dmg_before(c, DMG_SUBTREE);
  bool moved = from != to;
  if (from && moved) {
    g_kw = from;
    if (under(g_field, c)) field_leave(true);
    if (under(from->modal, c)) from->modal = 0;
    if (under(g_surface, c)) core_surface_moved(to);
    g_kw = was;
  }
  unlink_node(c);
  // 还没挂上的节点一律用主窗口的格子。摘下来放着的也要换回去，不然原来的窗口一关，它手里的配置就是野指针
  if (moved && (from ? from : &main_win) != (to ? to : &main_win)) rehome(c, to ? to : &main_win);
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
  core_dmg_queue(c, DMG_SUBTREE);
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
  if (id == g_kw->modal) g_kw->modal = 0;
  if (n->kind == K_WINDOW) {
    wins[n->idx]->root = 0;
    wins_dirty = true;
  }
  if (is_surface(n)) core_surface_drop(id);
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
  KWin *was = core_goto(id); // 摘下来之后就找不到它在哪个窗口了
  core_notify_subtree_damage(id);
  unlink_node(id);
  drop(id);
  g_kw = was;
}
void core_reset(void) {
  if (!main_win.cfg) main_win.cfg = YGConfigNew();
  g_kw = &main_win;
  for (uint32_t i = 1; i < g_cap; i++)
    if (g_nodes[i].used && !g_nodes[i].parent) remove_node(i);
  core_anim_reset();
  for (uint32_t i = 0; i < bp_cap; i++) {
    free(g_core_bps[i].v);
    free(g_core_bps[i].pool);
    g_core_bps[i] = (Blueprint){0};
  }
  g_nbp = 0;
  for (uint32_t i = 0; i < style_cap; i++) {
    if (protos[i]) YGNodeFree(protos[i]);
    protos[i] = NULL;
    drop_more(i);
    redo[i] = false;
    g_styles[i] = (KStyle){0};
  }
  redo_any = false;
  g_nstyle = 0;
  wins_flush();
  core_reset_interaction();
  main_win.modal = 0;
  main_win.scale = 2.f;
  YGConfigSetPointScaleFactor(main_win.cfg, 2.f);
  main_win.w = main_win.h = -1.f;
  memset(main_win.pad, 0, sizeof main_win.pad);
  for (int i = 0; i < 7; i++) main_win.vp[i] = i < 3 ? -1.f : 0.f;
#if KUAW_MOBILE_CAP
  kb_pad = 0.f;
  vp_kb = 0.f;
  g_life_state = 0;
  kb_dirty = false;
#endif
  core_dmg_reset();
  static const uint32_t none[KSTYLE_WORDS];
  grow_styles(0);
  define_style(0, none);
  core_create_node(1, K_BOX, 0);
}
void core_scale(float s) {
  g_kw->scale = s > 0.f ? s : 1.f;
  YGConfigSetPointScaleFactor(g_kw->cfg, g_kw->scale);
  g_kw->w = -1;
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
  for (int i = 0; i < 4; i++) diff |= fabsf(g_kw->pad[i] - v[i]) > 0.01f;
  if (!diff) return;
  memcpy(g_kw->pad, v, sizeof v);
  core_damage_all();
  if (core_alive(g_kw->root)) {
    pad_root(g_kw);
    g_kw->w = -1.f;
  }
}
#if KUAW_MOBILE_CAP
float core_scroll_max_of(const Node *n) {
  const Scroll *sc = n->sc;
  if (!sc) return 0.f;
  if (kb_pad > 0.05f && g_kw->h > 0.f) {
    float box[4], clip[4];
    float top = core_rest_box((uint32_t)(n - g_nodes), box, clip) ? box[1] : n->y;
    float eff_h = fminf(n->h, fmaxf(32.f, (g_kw->h - kb_pad - 16.f) - top));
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
  if (kb_pad <= 0.05f || g_kw->h <= 0.f || !core_alive(g_field)) return false;
  bool any = false;
  float kb_top = g_kw->h - kb_pad;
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
  KWin *home = g_kw; // 右键菜单、对话框这类没指明窗口的命令，用在最近收到事件的那个窗口上
  for (uint32_t i = 0; i < ops; i++) {
    NEED(1);
    uint32_t op = *p++;
    if (op != OP_DEFSTYLE && op != OP_STYLE_MORE) flush_redo(); // 附加样式紧跟在 DEFSTYLE 后面，中间刷新的话节点拿到的是半份样式
    if (g_win_n > 1) { // 指令的第一个参数是节点的，先切到它的窗口
      KWin *w = op != OP_CMD && op != OP_CREATE && op != OP_INST && p < end ? core_win_at(core_win_of(p[0])) : NULL;
      g_kw = w ? w : op == OP_CMD ? home : &main_win;
    }
    switch (op) {
    case OP_CREATE:
      NEED(3);
      if (!core_create_node(p[0], p[1], p[2])) return "建节点失败：编号重复、越界，或样式没定义";
      p += 3;
      break;
    case OP_STYLE:
      NEED(2);
      if (!core_alive(p[0]) || !valid_sf(p[1])) return "样式编号或节点不对";
      core_set_style(p[0], p[1]);
      p += 2;
      break;
    case OP_INSERT:
      NEED(3);
      if (!core_alive(p[0]) || !core_alive(p[1]) || (p[2] && !core_alive(p[2])) || p[1] == 1 || !core_insert_node(p[0], p[1], p[2])) return "挂载关系不对";
      p += 3;
      break;
    case OP_TEXT:
      NEED(4);
      if (!core_alive(p[0])) return "给不存在的节点设文字";
      STR(p[1], p[2]);
      core_set_text(p[0], pool + p[1], p[2], p[3]);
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
    case OP_STYLE_MORE: {
      NEED(2);
      if (!defined(p[0]) || p[1] & ~(uint32_t)KX_ALL) return "附加样式：编号没定义过，或有不认识的项";
      uint32_t nw = more_words(p[1]);
      NEED(2 + nw);
      const char *bad = define_more(p[0], p[1], p + 2);
      if (bad) return bad;
      p += 2 + nw;
      break;
    }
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
      BpNode *v = g_core_bps[id].v = malloc(c * sizeof(BpNode));
      memcpy(v, p, c * sizeof(BpNode));
      char *s = g_core_bps[id].pool = malloc(tot + 1);
      g_core_bps[id].n = c;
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
      for (uint32_t k = 0; k < g_core_bps[id].n; k++) {
        BpNode *t = &g_core_bps[id].v[k];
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
        if (!core_create_node(base + k, t->kind, sf)) return "蓝图展开时编号冲突";
        if (t->slots & BP_TEXT && tx[1]) core_set_text(base + k, pool + tx[0], tx[1], ACK_FORCE); // 空的不设：和单独建节点时一样，没有文字的节点按一行高占位
        else if (t->slots & BP_STATIC) core_set_text(base + k, g_core_bps[id].pool + t->off, t->len, ACK_FORCE);
        if (k && !core_insert_node(base + t->parent, base + k, 0)) return "蓝图展开失败";
      }
      if (!core_insert_node(par, base, bef)) return "挂载关系不对";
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
      if (v->row) core_vlist_resize_table(v, p[1]);
      else v->total = p[1];
      if (rh)
        for (uint32_t c = g_nodes[p[0]].first; c; c = g_nodes[c].next) core_restyle(c);
      core_notify_damage(p[0]);
      if (g_nodes[p[0]].h) {
        core_vlist_visible(p[0]);
        if (!core_vlist_bind_rows(p[0])) return "槽位编号冲突";
      }
      p += 3;
      break;
    }
    case OP_INDEX: {
      NEED(2);
      if (!core_alive(p[0]) || g_nodes[p[0]].kind == K_WINDOW || p[1] > PARKED) return "行号给了不存在的节点，或者给了窗口"; // 窗口的 idx 记着它是第几个窗口
      Node *q = &g_nodes[p[0]];
      q->idx = p[1];
      if (q->parent && g_nodes[q->parent].kind == K_VLIST) YGNodeStyleSetPosition(q->yg, YGEdgeTop, q->idx * g_nodes[q->parent].vl->rowh);
      p += 2;
      break;
    }
    case OP_VDATA: {
      NEED(4);
      if (!core_alive(p[0]) || !g_nodes[p[0]].vl || g_nodes[p[0]].vl->row || !bp_defined(p[1]) || !p[3] || p[3] > 4096) return "数据表参数不对";
      if (p[2] < 2 || (uint64_t)p[2] + (uint64_t)p[3] * g_core_bps[p[1]].n > MAX_ID) return "数据表的节点编号超出范围";
      VList *v = g_nodes[p[0]].vl;
      uint32_t total = v->total;
      v->bp = p[1];
      v->base = p[2];
      v->maxslot = p[3];
      v->total = 0;
      core_vlist_resize_table(v, total ? total : 1);
      core_vlist_resize_table(v, total);
      for (uint32_t k = 0; k < g_core_bps[v->bp].n; k++) v->cols += (g_core_bps[v->bp].v[k].slots & BP_TEXT) != 0;
      v->first = v->count = 0;
      core_notify_damage(p[0]);
      if (g_nodes[p[0]].h) core_vlist_visible(p[0]);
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
      if (g_nodes[id].h && !core_vlist_bind_rows(id)) return "槽位编号冲突";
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
      uint16_t hs = (uint16_t)(p[1] & 0xffffu), ps = (uint16_t)(p[1] >> 16);
      if (!core_alive(p[0]) || (hs && !defined(hs)) || (ps && !defined(ps))) return "悬停样式编号或节点不对";
      Node *n = &g_nodes[p[0]];
      uint16_t prev = active_sid(n);
      n->hsid = hs;
      n->psid = ps;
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
      uint32_t arg = p[2], aim = 0; // aim：命令要用在哪个窗口上，给的是那个窗口里的任意一个节点，0 = 主窗口
      if (p[1] == CMD_WINDOW) {
        arg = p[2] & 255u; // 高 24 位是 K_WINDOW 编号
        aim = p[2] >> 8;
        if (arg >= WIN_OP_MAX || (arg == WIN_OP_SET_BACKDROP && p[3] >= WIN_BACKDROP_MAX) || (arg == WIN_OP_TITLEBAR && p[3] >= WIN_TITLEBAR_MAX) || (arg == WIN_OP_FULLSCREEN && p[3] > 2)) return "窗口控制动作不合法";
      } else if (p[1] == CMD_TITLE) aim = p[2];
      else if (p[1] == CMD_RECT) aim = p[2];
      else if (p[1] == CMD_FOCUS || p[1] == CMD_MODAL) aim = p[2] ? p[2] : p[3]; // 取消焦点、取消弹窗时，第二个参数说是哪个窗口
      KWin *target = core_win_at(aim ? core_win_of(aim) : 0);
      if (!target && p[1] != CMD_WINDOW && p[1] != CMD_TITLE) target = &main_win; // 节点不在了，下面各自会回失败
      if (!target) { // 窗口刚关掉，业务还不知道
        host_emit(EV_REPLY, p[0], 0, "", 0);
        p += 6;
        break;
      }
      if (p[1] == CMD_WINDOW || p[1] == CMD_TITLE || p[1] == CMD_RECT || p[1] == CMD_FOCUS || p[1] == CMD_MODAL) g_kw = target;
      if (p[1] == CMD_SHELL && p[2] > SHELL_REVEAL_PATH) return "系统打开动作不合法";
      if (p[1] == CMD_ALERT && (p[2] > ALERT_NOTIFY || p[3] > ALERT_ERROR)) return "对话框动作不合法";
      if (p[1] == CMD_APP && (p[2] >= APP_OP_MAX || (p[2] == APP_OP_ATTENTION && p[3] > 1) || (p[2] == APP_OP_SOUND && p[3] > 100) || (p[2] == APP_OP_INTERACT && (p[3] & ~INTERACT_ALL)))) return "应用集成动作不合法";
      STR(p[4], p[5]);
      if (p[1] == CMD_APP && p[2] == APP_OP_MOTION) {
        core_set_trans_ms((uint16_t)(p[3] > 60000u ? 60000u : p[3]));
        if (p[0] != 0xffffffffu) host_emit(EV_REPLY, p[0], 1u, "", 0);
        p += 6;
        break;
      }
      if (p[1] == CMD_APP && p[2] == APP_OP_INTERACT) {
        core_set_interact(p[3] & INTERACT_ALL);
        if (p[0] != 0xffffffffu) host_emit(EV_REPLY, p[0], 1u, "", 0);
        p += 6;
        break;
      }
      if (p[1] == CMD_SHELL && p[2] == SHELL_OPEN_URL && !kuaw_safe_ext_url(pool + p[4], p[5])) return "外链协议不在安全白名单";
      if (p[1] == CMD_FOCUS) {
        bool ok = false;
        if (!p[2]) {
          field_leave(true);
          core_surface_focus(0);
          ok = true;
        } else if (core_is_surface(p[2]) && !(g_nodes[p[2]].flags & NF_HIDE) && !core_inert(p[2]) && core_in_modal_scope(p[2])) {
          core_surface_focus(p[2]);
          ok = true;
        } else if (core_alive(p[2]) && g_nodes[p[2]].kind == K_INPUT && !(g_nodes[p[2]].flags & NF_HIDE) && !core_inert(p[2]) && core_in_modal_scope(p[2])) {
          if ((g_nodes[p[2]].w <= 0.f || g_nodes[p[2]].h <= 0.f) && g_kw->w > 0.f && g_kw->h > 0.f) {
            core_layout(g_kw->w, g_kw->h);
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
          g_kw->modal = 0;
          ok = true;
        } else if (core_alive(p[2]) && !core_is_root(p[2])) {
          g_kw->modal = p[2];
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
        if (core_alive(p[2]) && (g_nodes[p[2]].w <= 0.f || g_nodes[p[2]].h <= 0.f) && g_kw->w > 0.f && g_kw->h > 0.f) {
          core_layout(g_kw->w, g_kw->h);
        }
        float b[4] = {0}, cl[4] = {0};
        char rect[80];
        bool ok = core_alive(p[2]) && core_rest_box(p[2], b, cl); // 弹层拿它来定位，动画途中也要给落定后的位置
        uint32_t rl = ok ? kuaw_fmt_nums(rect, sizeof rect, "1,1,1,1", b) : 0;
        host_emit(EV_REPLY, p[0], rl ? 1u : 0u, rl ? rect : "", rl);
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
      plat_cmd(p[0], p[1], arg, p[3], pool + p[4], p[5]);
      p += 6;
      break;
    }
    case OP_WINDOW: {
      NEED(7);
      if (!core_alive(p[0]) || g_nodes[p[0]].kind != K_WINDOW) return "不是窗口节点";
      for (int i = 1; i < 5; i++)
        if (!size_ok(p[i])) return "窗口大小不合法";
      STR(p[5], p[6]);
      KWin *w = wins[g_nodes[p[0]].idx];
      w->resize |= memcmp(&w->want_w, p + 1, 8) != 0;
      memcpy(&w->want_w, p + 1, 16); // 宽、高、最小宽、最小高，四个挨着
      char *t = malloc((size_t)p[6] + 1);
      memcpy(t, pool + p[5], p[6]);
      t[p[6]] = 0;
      free(w->title);
      w->title = t;
      w->changed = wins_dirty = true;
      p += 7;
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
      uint32_t dly_flags = p[3] & (KANIM_DLY_LOOP | KANIM_DLY_PINGPONG), dly_ms = p[3] & ~(KANIM_DLY_LOOP | KANIM_DLY_PINGPONG);
      if (!core_alive(id) || (cfg & 0xffff) > 60000 || dly_ms > 60000 || (dly_flags && !(cfg & 0xffff)) || ((dly_flags & KANIM_DLY_PINGPONG) && !(dly_flags & KANIM_DLY_LOOP)) || (cfg >> 16 & 15) >= KEASE_MAX) return "动画参数不对";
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
#ifdef KUAW_WITH_EXT
static bool g_applying;
bool core_applying(void) { return g_applying; }
#endif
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
  KWin *was = g_kw;
#ifdef KUAW_WITH_EXT
  g_applying = true;
#endif
  const char *e = run_ops(h + 4, (const uint32_t *)(b + so), h[2], (const char *)b + so, (uint32_t)(n - so), fi);
  g_kw = was;
  flush_redo();
  wins_flush();
#ifdef KUAW_WITH_EXT
  g_applying = false;
#endif
  return e;
}

// ---------- 布局与可见包围盒 ----------
static float num(float v) { return isfinite(v) ? v : 0; }
bool core_node_draws_or_clips(const Node *n) {
  if (n->kind != K_BOX && n->kind != K_SPLIT) return true;
  if (n->vl || n->sc || n->anim || n->hsid || n->psid) return true;
  const KStyle *s = style_of(n);
  const KStyleMore *e = more_of(n);
  return (s->bg & 0xffu) != 0 || (has_border(n) && (s->border & 0xffu) != 0) || (e && e->mask & KX_SHADOW);
}
static void place(uint32_t id, float ox, float oy, bool moved) {
  Node *n = &g_nodes[id];
  if (!moved && !YGNodeGetHasNewLayout(n->yg)) return;
  YGNodeSetHasNewLayout(n->yg, false);
  float x = ox + num(YGNodeLayoutGetLeft(n->yg)), y = oy + num(YGNodeLayoutGetTop(n->yg));
  float nw = num(YGNodeLayoutGetWidth(n->yg)), nh = num(YGNodeLayoutGetHeight(n->yg));
  bool geo_diff = fabsf(x - n->x) > 0.01f || fabsf(y - n->y) > 0.01f || fabsf(nw - n->w) > 0.01f || fabsf(nh - n->h) > 0.01f;
  if (!core_dmg_is_full() && !core_is_root(id) && geo_diff && core_node_draws_or_clips(n)) {
    uint8_t mode = n->anim ? DMG_SUBTREE : DMG_SELF;
    if (n->w > 0.f && n->h > 0.f) core_dmg_node(id, mode);
    core_dmg_queue(id, mode);
  }
  moved = moved || x != n->x || y != n->y;
  n->x = x;
  n->y = y;
  n->w = nw;
  n->h = nh;
  uint8_t out = 0;
  for (uint32_t c = n->first; c; c = g_nodes[c].next) {
    place(c, x, y, moved);
    const Node *k = &g_nodes[c];
    out |= k->out || k->anim || k->x < x - .01f || k->y < y - .01f || k->x + k->w > x + nw + .01f || k->y + k->h > y + nh + .01f;
  }
  g_nodes[id].out = out && !g_nodes[id].vl && !g_nodes[id].sc; // 滚动区会裁掉外面的
  if (g_nodes[id].kind == K_VLIST) core_vlist_visible(id);
}
static float split_avail(const Node *n) {
  const KStyle *s = style_of(n);
  bool row = (s->flags & S_ROW) != 0;
  int a = row ? 0 : 2;
  float inner = fmaxf(0.f, (row ? n->w : n->h) - bw_of(n, a) - bw_of(n, a + 1) - pad_of(n, a) - pad_of(n, a + 1));
  uint32_t c1 = n->first, bar = c1 ? g_nodes[c1].next : 0, c2 = bar ? g_nodes[bar].next : 0;
  float bar_sz = bar && !(g_nodes[bar].flags & NF_HIDE) ? (row ? g_nodes[bar].w : g_nodes[bar].h) : 0.f;
  float gap = (float)(s->gap_font & 0xffff);
  float gaps = (c1 && bar ? gap : 0.f) + (bar && c2 ? gap : 0.f);
  return fmaxf(0.f, inner - bar_sz - gaps);
}
// 拖到 px 像素之后该记成多少。原来是占比就还记占比，否则拖过一次之后窗口再变大小，它就不跟着变了
float core_split_size(const Node *n, float px) {
  float avail = split_avail(n);
  if (n->sp->size <= 0.f || n->sp->size >= 1.f || avail < 1.f) return fmaxf(1.f, px); // 不到 1 会被当成占比，0 会被当成对半
  return fmaxf(1e-4f, fminf(.9999f, roundf(px / avail * 1e4f) / 1e4f));
}
float core_split_clamp(const Node *n, float want) {
  float avail = split_avail(n);
  float w = want >= 1.f ? want : roundf(avail * (want > 0.f ? want : .5f));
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
      float max_s = core_scroll_max_of(n);
#else
      float max_s = fmaxf(0.f, sc->content_h - nh);
#endif
      if (sc->scroll > max_s) sc->scroll = max_s;
      if (sc->scroll != old_sc) {
        core_dmg_node(id, DMG_SELF);
      } else if (fabsf(sc->content_h - old_ch) > 0.5f && (old_ch > nh + 0.5f || sc->content_h > nh + 0.5f)) {
        float box[4], clip[4];
        if (!core_dmg_is_full() && core_box(id, box, clip)) {
          float strip[4] = {fmaxf(box[0], box[0] + box[2] - 12.f), box[1], fminf(12.f, box[2]), box[3]};
          core_dmg_add_clipped(strip, clip);
        }
      }
      for (uint32_t c = first; c; c = g_nodes[c].next) place(c, cx, cy, true);
      changed = true;
    }
#if KUAW_MOBILE_CAP
    else {
      float max_s = core_scroll_max_of(n);
      if (sc->scroll > max_s + 0.01f) {
        sc->scroll = max_s;
        core_dmg_node(id, DMG_SELF);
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
static bool viewport_moved(float w, float h) {
  const KWin *k = g_kw;
  bool diff = fabsf(w - k->vp[0]) > 0.05f || fabsf(h - k->vp[1]) > 0.05f || fabsf(k->scale - k->vp[2]) > 0.005f;
  for (int i = 0; i < 4; i++) diff |= fabsf(k->pad[i] - k->vp[3 + i]) > 0.05f;
  return diff;
}
static void tell_viewport(float w, float h, const char *pat, float kb) {
  KWin *k = g_kw;
  const float v[] = {w, h, k->scale, k->pad[0], k->pad[1], k->pad[2], k->pad[3], kb};
  memcpy(k->vp, v, sizeof k->vp);
  char vp[112];
  uint32_t n = kuaw_fmt_nums(vp, sizeof vp, pat, v);
  if (n) host_emit(EV_VIEWPORT, k->root, 0, vp, n);
}
bool core_layout(float w, float h) {
  KWin *k = g_kw;
  uint32_t top = k->root;
  if (!core_alive(top)) return false;
  YGNodeRef r = g_nodes[top].yg;
  bool laid = false;
  for (int i = 0; i < 12; i++) { // 按占比嵌套的分栏，里层要等外层定下来才算得准，一层一轮；没变化就提前停
    bool step = false;
    if (YGNodeIsDirty(r) || w != k->w || h != k->h) {
      if (w != k->w || h != k->h) core_damage_all();
      YGNodeStyleSetMinHeight(r, h);
      YGNodeStyleSetWidth(r, w);
      YGNodeCalculateLayout(r, w, YGUndefined, YGDirectionLTR);
      k->w = w;
      k->h = h;
      place(top, 0, 0, false);
      step = true;
    }
    if (sync_scrolls(top)) step = true;
    if (sync_splits(top)) step = true;
    if (!step) break;
    laid = true;
  }
#if KUAW_MOBILE_CAP
  if (kb_dirty) {
    kb_dirty = false;
    if (sync_scrolls(top)) laid = true;
  }
  if (core_ensure_field_visible()) laid = true;
  if (g_live > 1 && (viewport_moved(w, h) || fabsf(kb_pad - vp_kb) > 0.05f)) {
    vp_kb = kb_pad;
    tell_viewport(w, h, kb_pad > 0.05f ? "1,1,2,1,1,1,1,1" : "1,1,2,1,1,1,1", kb_pad);
  }
#else
  if (g_live > 1 && viewport_moved(w, h)) tell_viewport(w, h, "1,1,2,1,1,1,1", 0.f);
#endif
  return laid;
}

static void xform_rect_aabb(float r[4], const float m[5], float rot) {
  if (rot == 0.f) {
    for (int i = 0; i < 4; i++) r[i] = m[i & 1] + (r[i] - m[i & 1]) * m[4] + m[2 + (i & 1)];
    return;
  }
  float cs = cosf(rot) * m[4], sn = sinf(rot) * m[4];
  float xs[2] = {r[0] - m[0], r[2] - m[0]}, ys[2] = {r[1] - m[1], r[3] - m[1]};
  float nx0 = 1e9f, ny0 = 1e9f, nx1 = -1e9f, ny1 = -1e9f;
  for (int ix = 0; ix < 2; ix++) {
    for (int iy = 0; iy < 2; iy++) {
      float px = m[0] + m[2] + xs[ix] * cs - ys[iy] * sn;
      float py = m[1] + m[3] + xs[ix] * sn + ys[iy] * cs;
      nx0 = fminf(nx0, px); ny0 = fminf(ny0, py);
      nx1 = fmaxf(nx1, px); ny1 = fmaxf(ny1, py);
    }
  }
  r[0] = nx0; r[1] = ny0; r[2] = nx1; r[3] = ny1;
}
// 从节点往上走到根，把矩形 r、裁剪区 c（都是左、上、右、下）换算到窗口坐标
static bool climb(uint32_t id, float r[4], float c[4], bool anim) {
  c[0] = c[1] = -1e9f;
  c[2] = c[3] = 1e9f;
  for (uint32_t k = id;; k = g_nodes[k].parent) {
    if (g_nodes[k].flags & NF_HIDE) return false;
    float m[5];
    if (anim && core_anim_xform(&g_nodes[k], m)) {
      float rot = core_anim_rot(&g_nodes[k]);
      xform_rect_aabb(r, m, rot);
      for (int i = 0; i < 4; i++)
        if (fabsf(c[i]) < 1e9f) c[i] = m[i & 1] + (c[i] - m[i & 1]) * m[4] + m[2 + (i & 1)];
    }
    if (!g_nodes[k].parent) return core_is_root(k);
    Node *p = &g_nodes[g_nodes[k].parent];
    float s = 0;
    bool scr = core_has_scroll(p, &s);
    if (!scr && !anim_clips(p)) continue;
    bool in = p->sc != NULL; // 滚动区裁到边框里面
    r[1] -= s;
    r[3] -= s;
    c[0] = fmaxf(c[0], p->x + (in ? bw_of(p, 0) : 0.f));
    c[2] = fminf(c[2], p->x + p->w - (in ? bw_of(p, 1) : 0.f));
    c[1] = fmaxf(c[1] - s, p->y + (in ? bw_of(p, 2) : 0.f));
    c[3] = fminf(c[3] - s, p->y + p->h - (in ? bw_of(p, 3) : 0.f));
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
  float o[4];
  core_shadow_out(n, o);
  r[0] = fminf(r[0], n->x - o[0]);
  r[1] = fminf(r[1], n->y - o[2]);
  r[2] = fmaxf(r[2], n->x + n->w + o[1]);
  r[3] = fmaxf(r[3], n->y + n->h + o[3]);
  if (n->vl || n->sc || anim_clips(n)) return; // 裁掉了，里面的伸不出来
  for (uint32_t k = n->first; k; k = g_nodes[k].next) {
    if (g_nodes[k].flags & NF_HIDE) continue;
    float sub[4] = {1e9f, 1e9f, -1e9f, -1e9f}, m[5];
    spread(k, sub);
    if (sub[2] <= sub[0] || sub[3] <= sub[1]) continue;
    if (core_anim_xform(&g_nodes[k], m)) xform_rect_aabb(sub, m, core_anim_rot(&g_nodes[k]));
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
