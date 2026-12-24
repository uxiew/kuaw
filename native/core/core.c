// 微内核：节点树、动态样式表、Yoga 增量布局、虚拟列表、通用滚动容器、可拖拽分栏与滚动条、触屏惯性物理、悬停与右键状态机、无障碍树、协议校验。
// 只用 C11 和 Yoga 的 C 接口。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "kuaw.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <yoga/Yoga.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#define PARKED (1u << 23) // 停在视口外的槽位用的行号，任何真实行号都到不了
#define MAX_ID (1u << 20)
#define MAX_ROWS (1u << 22)
#define MAX_DEPTH 128

Node *g_nodes;
KStyle *g_styles;
uint32_t g_cap, g_live, g_measured, g_nstyle, g_hot_leaf, g_down_node;
static YGNodeRef *protos; // 每个样式编号留一个样板 Yoga 节点，建节点时整份拷样式，比逐项设快
static bool *redo, redo_any; // 这一帧里被重新定义、还没同步到节点的样式
static uint32_t style_cap;
static YGConfigRef cfg;
static float last_w, last_h, cur_scale = 2.f, safe_pad[4], vp_w = -1.f, vp_h = -1.f, vp_scale = -1.f, vp_pad[4];
typedef struct {
  uint32_t kind, parent, sf, slots, off, len;
} BpNode;
static struct {
  uint32_t n;
  BpNode *v;
  char *pool;
} bps[256];

// 指针与触屏交互状态机（桌面鼠标与移动端触屏/惯性滑行共用）
enum { DRAG_NONE = 0, DRAG_BAR = 1, DRAG_SPLIT = 2 };
enum { TOUCH_IDLE = 0, TOUCH_PENDING = 1, TOUCH_PAN = 2, TOUCH_SPLIT = 3 };
static int drag_kind, touch_mode, touch_hn;
static uint32_t drag_id, hot_bar, hot_split, touch_deep, touch_click, touch_pan_id, fling_id;
static float drag_p0, drag_v0, touch_x0, touch_y0, touch_last_y, fling_v;
static uint64_t fling_t;
static bool touch_stopped_fling;
static struct {
  float y;
  uint64_t t;
} touch_hist[8];
static uint32_t hot_chain[MAX_DEPTH];
static int hot_depth;

#ifdef _WIN32
uint64_t kuaw_now(void) {
  static LARGE_INTEGER f;
  LARGE_INTEGER c;
  if (!f.QuadPart) QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&c);
  uint64_t q = c.QuadPart, z = f.QuadPart;
  return q / z * 1000000000u + q % z * 1000000000u / z; // 分两段乘，否则开机几小时后就溢出
}
uint64_t kuaw_cpu(void) { // 系统约 15.6 ms 才记一次账，单帧的数没有意义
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

static bool alive(uint32_t id) { return id && id < g_cap && g_nodes[id].used; }
static bool defined(uint32_t sid) { return sid < g_nstyle && protos[sid]; }
static bool boxy(uint32_t id) {
  uint8_t k = g_nodes[id].kind;
  return k == K_BOX || k == K_VLIST || k == K_SCROLL || k == K_SPLIT;
}
static uint32_t edge(uint32_t v, int i) { return v >> (i * 8) & 255; }
static YGNodeRef parent_yg(const Node *p) { return p->sc ? (YGNodeRef)p->sc->yg : (YGNodeRef)p->yg; }
static bool has_scroll(const Node *n, float *s) {
  if (n->vl) {
    *s = n->vl->scroll;
    return true;
  }
  if (n->sc) {
    *s = n->sc->scroll;
    return true;
  }
  return false;
}

// ---------- 密码掩码 ----------
char *core_mask_alloc(const char *s, uint32_t len, const char *glyph, uint32_t *out_len) {
  uint32_t cps = 0, gl = (uint32_t)strlen(glyph);
  for (uint32_t i = 0; i < len; i++)
    if (((uint8_t)s[i] & 0xc0u) != 0x80u) cps++;
  uint32_t tot = cps * gl;
  char *buf = malloc(tot + 1);
  for (uint32_t i = 0; i < cps; i++) memcpy(buf + i * gl, glyph, gl);
  buf[tot] = 0;
  if (out_len) *out_len = tot;
  return buf;
}

// ---------- 文字尺寸 ----------
static float line_h(const KStyle *s) {
  static float hs[2][128];
  int b = (s->flags & S_BOLD) != 0, f = font_of(s) < 127 ? (int)font_of(s) : 127;
  if (!hs[b][f]) {
    float w;
    plat_measure("国", 3, (float)f, b, 0, &w, &hs[b][f]);
  }
  return hs[b][f];
}
bool core_single(const Node *n) {
  if (is_multi_input(n)) return false;
  if (n->kind != K_TEXT) return true;
  const KStyle *s = style_of(n);
  return (s->flags & S_ELLIPSIS) != 0 || (s->w > 0 && !(s->flags & S_WRAP));
}
// 按钮没写内边距时，自己留一圈
static float button_pad(const Node *n, bool across) { return n->kind == K_BUTTON && !style_of(n)->pad ? (across ? 28 : 10) : 0; }
static YGSize measure(YGNodeConstRef y, float w, YGMeasureMode wm, float h, YGMeasureMode hm) {
  (void)h, (void)hm;
  Node *n = &g_nodes[(uintptr_t)YGNodeGetContext(y)];
  const KStyle *s = style_of(n);
  float ex = button_pad(n, true), ey = button_pad(n, false), size = font_of(s);
  bool bold = (s->flags & S_BOLD) != 0;
  if (!n->text) return (YGSize){ex, line_h(s) + ey};
  if (n->tw < 0) {
    plat_measure(n->text, n->len, size, bold, 0, &n->tw, &n->th);
    g_measured++;
  }
  float nat = n->tw + ex;
  if (wm == YGMeasureModeUndefined) return (YGSize){nat, n->th + ey};
  if (nat <= w || core_single(n)) return (YGSize){wm == YGMeasureModeExactly || nat > w ? w : nat, n->th + ey};
  float rw, rh;
  plat_measure(n->text, n->len, size, bold, w, &rw, &rh); // 一行放不下，问系统折行后多高
  g_measured++;
  return (YGSize){wm == YGMeasureModeExactly ? w : rw, rh};
}
// 宽度写死、又只排一行的文字不挂测量函数：换文字不会触发测字，也不会触发重排。KUAW_MEASURE_ALL=1 关掉它做对照
static bool fixed_text(const Node *n) {
  static int all = -1;
  if (all < 0) all = getenv("KUAW_MEASURE_ALL") != NULL;
  return (n->kind == K_TEXT || n->kind == K_BUTTON) && style_of(n)->w > 0 && core_single(n) && !all;
}
void core_inner(const Node *n, float *x, float *y, float *w, float *h) {
  const KStyle *s = style_of(n);
  float b = border_of(s);
  float side = n->kind == K_INPUT && !s->pad ? 8 : 0; // 输入框没写内边距时，左右各留 8
  float vpad = is_multi_input(n) && !s->pad ? 6 : 0;  // 多行输入框没写内边距时，上下各留 6
  *x = n->x + b + edge(s->pad, 0) + side;
  *y = n->y + b + edge(s->pad, 2) + vpad;
  *w = fmaxf(0, n->w - 2 * (b + side) - edge(s->pad, 0) - edge(s->pad, 1));
  *h = fmaxf(0, n->h - 2 * (b + vpad) - edge(s->pad, 2) - edge(s->pad, 3));
}

// ---------- 样式 ----------
static void restyle(uint32_t id) {
  static const YGEdge E[4] = {YGEdgeLeft, YGEdgeRight, YGEdgeTop, YGEdgeBottom};
  Node *n = &g_nodes[id];
  YGNodeRef y = n->yg;
  uint16_t asid = active_sid(n);
  const KStyle *s = &g_styles[asid];
  bool leaf = n->kind == K_TEXT || n->kind == K_BUTTON, fixed = fixed_text(n);
  if (leaf) YGNodeSetMeasureFunc(y, fixed ? NULL : measure); // 挂了测量函数，Yoga 对齐像素时宽度就只进不舍，150% 缩放下不会多折一行
  YGNodeCopyStyle(y, protos[asid]); // 能挂到节点上的样式一定定义过，见 defined()
  YGNodeStyleSetDisplay(y, n->flags & NF_HIDE ? YGDisplayNone : YGDisplayFlex);
  if (id == 1) {
    YGNodeStyleSetPadding(y, YGEdgeTop, safe_pad[0]);
    YGNodeStyleSetPadding(y, YGEdgeRight, safe_pad[1]);
    YGNodeStyleSetPadding(y, YGEdgeBottom, safe_pad[2]);
    YGNodeStyleSetPadding(y, YGEdgeLeft, safe_pad[3]);
  }
  if (leaf && !s->w) YGNodeStyleSetFlexShrink(y, 1);
  if (fixed && !s->h) YGNodeStyleSetHeight(y, line_h(s) + button_pad(n, false) + edge(s->pad, 2) + edge(s->pad, 3) + 2 * border_of(s));
  if (n->kind == K_INPUT && !s->h) YGNodeStyleSetHeight(y, (is_multi_input(n) ? line_h(s) * 3 + 12 : line_h(s) + 10) + 2 * border_of(s));
  if (n->kind == K_SVG) {
    YGNodeStyleSetFlexShrink(y, 0);
    if (!s->w) YGNodeStyleSetWidth(y, 16);
    if (!s->h) YGNodeStyleSetHeight(y, 16);
  }
  if ((n->kind == K_VLIST || n->kind == K_SCROLL) && !s->h) {
    YGNodeStyleSetFlexGrow(y, 1);
    YGNodeStyleSetFlexShrink(y, 1);
    YGNodeStyleSetFlexBasis(y, 0);
  }
  if (n->sc) {
    // 外框管视口尺寸与外边距；边框、内边距、间距和排向留在 sc->yg 由 Yoga 按当前 DPI 统一对齐物理整像素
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
}
static bool same_font(const KStyle *a, const KStyle *b) { return font_of(a) == font_of(b) && !((a->flags ^ b->flags) & S_BOLD); }
static bool same_layout(const KStyle *a, const KStyle *b) {
  return !((a->flags ^ b->flags) & ~(3u << S_TEXT_ALIGN)) && !memcmp(&a->w, &b->w, KSTYLE_LAYOUT_BYTES - 4);
}
static void apply_visual_style(uint32_t id, uint16_t prev_asid) {
  Node *n = &g_nodes[id];
  uint16_t now_asid = active_sid(n);
  if (prev_asid == now_asid) return;
  if (!same_font(&g_styles[prev_asid], &g_styles[now_asid])) n->tw = -1;
  if (!same_layout(&g_styles[prev_asid], &g_styles[now_asid])) restyle(id);
  plat_damage(id);
}
static void set_style(uint32_t id, uint32_t sf) {
  Node *n = &g_nodes[id];
  uint16_t prev_asid = active_sid(n), old_sid = n->sid;
  uint8_t was = n->flags;
  n->sid = sf & 0xffff;
  n->flags = (sf >> 16) & NF_ALL;
  uint16_t now_asid = active_sid(n);
  if (!same_font(&g_styles[prev_asid], &g_styles[now_asid])) n->tw = -1;
  bool layout = prev_asid != now_asid && !same_layout(&g_styles[prev_asid], &g_styles[now_asid]);
  bool mode_diff = (was ^ n->flags) & (NF_HIDE | NF_MULTI | NF_PASS);
  if (layout || mode_diff) restyle(id);
  if ((was ^ n->flags) & (NF_MULTI | NF_PASS)) field_hint(id);
  if (old_sid != n->sid || prev_asid != now_asid || was != n->flags) plat_damage(id);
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
    if (edge(s->pad, i)) YGNodeStyleSetPadding(y, E[i], (float)edge(s->pad, i));
    if (edge(s->margin, i)) YGNodeStyleSetMargin(y, E[i], (float)edge(s->margin, i));
  }
  if (protos[sid]) {
    YGNodeFree(protos[sid]);
    redo[sid] = redo_any = true;
  }
  protos[sid] = y;
}
// 改了正在用的样式，用到它的节点都要跟着变；否则测量函数和样式对不上，Yoga 会直接 abort。
// 换主题一次改几百个样式，所以攒着，遇到第一条别的指令前统一扫一遍节点。
static void flush_redo(void) {
  if (!redo_any) return;
  redo_any = false;
  for (uint32_t i = 1; i < g_cap; i++) {
    if (!g_nodes[i].used) continue;
    if (!redo[g_nodes[i].sid] && !(g_nodes[i].hsid && redo[g_nodes[i].hsid])) continue;
    g_nodes[i].tw = -1;
    restyle(i);
    plat_damage(i);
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
  char *t = malloc(len + 1);
  if (len) memcpy(t, s, len);
  t[len] = 0;
  free(n->text);
  n->text = t;
  n->len = len;
  n->tw = -1;
  if (YGNodeHasMeasureFunc(n->yg)) YGNodeMarkDirty(n->yg);
  plat_damage(id);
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
  plat_damage(id);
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
  if (!id || id >= MAX_ID || kind > K_SVG || !defined(sf & 0xffff)) return false;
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
  restyle(id);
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
    if (a == c) return false; // 挂到自己的后代上会成环，后面递归会死循环
  if (before && g_nodes[before].parent != p) return false;
  if (before == c) return true;
  if (!boxy(p)) return false; // 文字、按钮和输入框不能有子节点，片段由业务侧拼好再发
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
  restyle(c); // 虚拟列表里的行是绝对定位，进出列表都要换
  return true;
}
static void forget_ptr(uint32_t id) {
  if (id == g_hot_leaf) g_hot_leaf = 0;
  if (id == g_down_node) g_down_node = 0;
  if (id == hot_bar) hot_bar = 0;
  if (id == hot_split) hot_split = 0;
  if (id == drag_id) drag_kind = DRAG_NONE, drag_id = 0;
  if (id == touch_deep) touch_deep = 0;
  if (id == touch_click) touch_click = 0;
  if (id == touch_pan_id) touch_pan_id = 0;
  if (id == fling_id) fling_id = 0, fling_v = 0;
  for (int i = 0; i < hot_depth; i++)
    if (hot_chain[i] == id) hot_chain[i] = 0;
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
  forget_ptr(id);
  plat_destroy(id);
  free(n->text);
  free(n->hint);
  free(n->aria);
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
  if (n->yg) YGNodeFree(n->yg);
  *n = (Node){0};
  g_live--;
}
static void remove_node(uint32_t id) {
  plat_damage(id);
  unlink_node(id);
  drop(id);
}
void core_reset(void) {
  if (!cfg) {
    cfg = YGConfigNew();
    YGConfigSetPointScaleFactor(cfg, 2);
  }
  for (uint32_t i = 1; i < g_cap; i++)
    if (g_nodes[i].used && !g_nodes[i].parent) remove_node(i); // 不只是根：KeepAlive 存在树外的也要清，否则重启后编号冲突
  for (int i = 0; i < 256; i++) {
    free(bps[i].v);
    free(bps[i].pool);
    bps[i].v = NULL;
    bps[i].pool = NULL;
    bps[i].n = 0;
  }
  for (uint32_t i = 0; i < style_cap; i++) {
    if (protos[i]) YGNodeFree(protos[i]);
    protos[i] = NULL;
    redo[i] = false;
    g_styles[i] = (KStyle){0};
  }
  redo_any = false;
  g_nstyle = 0;
  g_hot_leaf = g_down_node = hot_bar = hot_split = drag_id = 0;
  touch_deep = touch_click = touch_pan_id = fling_id = 0;
  drag_kind = DRAG_NONE;
  touch_mode = TOUCH_IDLE;
  touch_hn = 0;
  fling_v = 0;
  touch_stopped_fling = false;
  cur_scale = 2.f;
  YGConfigSetPointScaleFactor(cfg, cur_scale);
  last_w = last_h = vp_w = vp_h = vp_scale = -1.f;
  memset(safe_pad, 0, sizeof safe_pad);
  memset(vp_pad, 0, sizeof vp_pad);
  hot_depth = 0;
  static const uint32_t none[KSTYLE_WORDS];
  grow_styles(0);
  define_style(0, none); // 0 号永远可用
  create(1, K_BOX, 0);
}
void core_scale(float s) {
  cur_scale = s > 0.f ? s : 1.f;
  YGConfigSetPointScaleFactor(cfg, cur_scale);
  last_w = -1; // 换了缩放比例，下次一定重排（包括各 ScrollView 的独立布局树）
  for (uint32_t i = 1; i < g_cap; i++) {
    if (!g_nodes[i].used) continue;
    if (g_nodes[i].sc) g_nodes[i].sc->last_w = -1;
    if (g_nodes[i].sp) {
      g_nodes[i].sp->dirty = true;
      g_nodes[i].sp->actual = -1;
    }
  }
}

// ---------- 虚拟列表与通用滚动容器 ----------
static void park(VList *v, uint32_t s) {
  uint32_t node = v->base + s * bps[v->bp].n;
  v->held[s] = -1;
  if (!alive(node)) return;
  g_nodes[node].idx = PARKED;
  YGNodeStyleSetPosition(g_nodes[node].yg, YGEdgeTop, PARKED * v->rowh);
}
static bool add_slots(uint32_t list, uint32_t want) { // 窗口拉高了，槽位要跟着加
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
  for (uint32_t s = 0; s < v->nslot; s++) park(v, s); // 行号对槽位数取余，数量一变全部重新对应
  return true;
}
static bool bind_rows(uint32_t list) { // 滚到哪，主线程当场把槽位换成那一行，不等业务
  VList *v = g_nodes[list].vl;
  if (!v->row) return true;
  if (!add_slots(list, v->count)) return false;
  uint32_t bn = bps[v->bp].n;
  for (uint32_t s = 0; s < v->nslot; s++)
    if (v->held[s] >= (int32_t)v->total) park(v, s); // 行数变少了
  for (uint32_t r = v->first; v->nslot && r < v->first + v->count && r < v->total; r++) {
    uint32_t s = r % v->nslot, node = v->base + s * bn;
    if (v->held[s] == (int32_t)r || !v->row[r] || !alive(node)) continue;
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
      if (alive(node + k)) { // 对方可能把槽位里的某个节点单独删了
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
  float h = g_nodes[id].h, max = fmaxf(0, v->total * v->rowh - h);
  v->scroll = fminf(fmaxf(0, v->scroll), max);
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
  if (!alive(id)) return 0;
  if (g_nodes[id].vl) return g_nodes[id].vl->scroll;
  if (g_nodes[id].sc) return g_nodes[id].sc->scroll;
  return 0;
}
bool core_scroll(uint32_t id, float to) {
  if (!alive(id)) return false;
  VList *v = g_nodes[id].vl;
  if (v) {
    float was = v->scroll;
    v->scroll = to;
    visible(id); // 可能扩容 g_nodes，下面不能再用旧的 &g_nodes[id]
    if (v->scroll != was) plat_damage(id);
    return v->scroll != was;
  }
  Scroll *sc = g_nodes[id].sc;
  if (sc) {
    Node *n = &g_nodes[id];
    float max = fmaxf(0, sc->content_h - n->h), was = sc->scroll;
    sc->scroll = fminf(fmaxf(0, to), max);
    if (sc->scroll != was) plat_damage(id);
    return sc->scroll != was;
  }
  return false;
}
static void emit_scroll(uint32_t id) {
  if (alive(id) && g_nodes[id].sc) {
    char s[24];
    host_emit(EV_SCROLL, id, 0, s, (uint32_t)snprintf(s, sizeof s, "%.1f", g_nodes[id].sc->scroll));
  }
}
bool core_bar_geom(uint32_t id, float *total_h, float *view_h, float *scroll_y, float thumb[4], bool *active) {
  if (!alive(id)) return false;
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
  bool act = id == hot_bar || (drag_kind == DRAG_BAR && drag_id == id);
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
// 每个下标、长度都要查：帧来自另一个进程时，对方的 bug 不能变成渲染进程的内存越界。
#define NEED(k)                                                                                                        \
  if ((uint64_t)(k) > (uint64_t)(end - p)) return "指令越过字符串池"
#define STR(o, l)                                                                                                      \
  if ((uint64_t)(o) + (l) > pn) return "字符串越界"
static bool valid_sf(uint32_t sf) { return defined(sf & 0xffff); }
static bool size_ok(uint32_t w) { // 顺带挡掉 NaN 和无穷：混进布局后，换算行号就是未定义行为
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
      if (!alive(p[0]) || !valid_sf(p[1])) return "样式编号或节点不对";
      set_style(p[0], p[1]);
      p += 2;
      break;
    case OP_INSERT:
      NEED(3);
      if (!alive(p[0]) || !alive(p[1]) || (p[2] && !alive(p[2])) || p[1] == 1 || !insert(p[0], p[1], p[2])) return "挂载关系不对";
      p += 3;
      break;
    case OP_TEXT:
      NEED(4);
      if (!alive(p[0])) return "给不存在的节点设文字";
      STR(p[1], p[2]);
      set_text(p[0], pool + p[1], p[2], p[3]);
      p += 4;
      break;
    case OP_REMOVE:
      NEED(1);
      if (!alive(p[0]) || p[0] == 1) return "重复删除节点";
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
      if (id > 255 || !c || c > 256 || bps[id].n) return "蓝图不合法或重复定义";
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
      if (id > 255 || !bps[id].n || !alive(par) || (bef && !alive(bef))) return "蓝图或父节点不存在";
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
        if (t->slots & BP_TEXT) set_text(base + k, pool + tx[0], tx[1], ACK_FORCE);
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
      if (!alive(p[0]) || !g_nodes[p[0]].vl || p[1] > MAX_ROWS || !p[2] || p[2] > 4096) return "虚拟列表参数不对";
      VList *v = g_nodes[p[0]].vl;
      bool rh = v->rowh != p[2];
      v->rowh = p[2];
      if (v->row) resize_table(v, p[1]);
      else v->total = p[1];
      if (rh)
        for (uint32_t c = g_nodes[p[0]].first; c; c = g_nodes[c].next) restyle(c);
      plat_damage(p[0]);
      if (g_nodes[p[0]].h) {
        visible(p[0]);
        if (!bind_rows(p[0])) return "槽位编号冲突";
      }
      p += 3;
      break;
    }
    case OP_INDEX: {
      NEED(2);
      if (!alive(p[0]) || p[1] > PARKED) return "行号给了不存在的节点";
      Node *q = &g_nodes[p[0]];
      q->idx = p[1];
      if (q->parent && g_nodes[q->parent].kind == K_VLIST) YGNodeStyleSetPosition(q->yg, YGEdgeTop, q->idx * g_nodes[q->parent].vl->rowh);
      p += 2;
      break;
    }
    case OP_VDATA: {
      NEED(4);
      if (!alive(p[0]) || !g_nodes[p[0]].vl || g_nodes[p[0]].vl->row || p[1] > 255 || !bps[p[1]].n || !p[3] || p[3] > 4096) return "数据表参数不对";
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
      if (g_nodes[p[0]].h) visible(p[0]);
      p += 4;
      break;
    }
    case OP_ROWS: {
      NEED(4);
      uint32_t id = p[0], f = p[1], c = p[2], cols = p[3];
      if (!alive(id) || !g_nodes[id].vl || !g_nodes[id].vl->row) return "没有数据表";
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
        if (v->nslot && v->held[r % v->nslot] == (int32_t)r) v->held[r % v->nslot] = -1; // 正显示着，要重新填
      }
      if (g_nodes[id].h && !bind_rows(id)) return "槽位编号冲突";
      break;
    }
    case OP_SCROLL: {
      NEED(2);
      float to;
      memcpy(&to, p + 1, 4);
      if (!alive(p[0]) || (!g_nodes[p[0]].vl && !g_nodes[p[0]].sc) || !(to >= 0)) return "滚动参数不对";
      core_scroll(p[0], fminf(to, 1e12f));
      p += 2;
      break;
    }
    case OP_HINT: {
      NEED(3);
      if (!alive(p[0]) || g_nodes[p[0]].kind != K_INPUT) return "只能给输入框设占位语";
      STR(p[1], p[2]);
      set_hint(p[0], pool + p[1], p[2]);
      p += 3;
      break;
    }
    case OP_HOVER: {
      NEED(2);
      if (!alive(p[0]) || (p[1] && !defined(p[1])) || p[1] > 0xffff) return "悬停样式编号或节点不对";
      Node *n = &g_nodes[p[0]];
      uint16_t prev = active_sid(n);
      n->hsid = (uint16_t)p[1];
      apply_visual_style(p[0], prev);
      p += 2;
      break;
    }
    case OP_SPLIT: {
      NEED(4);
      if (!alive(p[0]) || !g_nodes[p[0]].sp || !size_ok(p[1]) || !size_ok(p[2]) || !size_ok(p[3])) return "分栏参数不对";
      Split *sp = g_nodes[p[0]].sp;
      memcpy(&sp->size, p + 1, 4);
      memcpy(&sp->min_a, p + 2, 4);
      memcpy(&sp->min_b, p + 3, 4);
      sp->dirty = true;
      sp->actual = -1;
      plat_damage(p[0]);
      p += 4;
      break;
    }
    case OP_SVG: {
      NEED(7);
      if (!alive(p[0]) || g_nodes[p[0]].kind != K_SVG || (p[1] & ~7u) || !size_ok(p[2]) || !size_ok(p[3]) || !size_ok(p[4])) return "矢量图参数不对";
      STR(p[5], p[6]);
      float vw, vh, sw;
      memcpy(&vw, p + 2, 4);
      memcpy(&vh, p + 3, 4);
      memcpy(&sw, p + 4, 4);
      plat_destroy(p[0]);
      svg_free(g_nodes[p[0]].svg);
      g_nodes[p[0]].svg = svg_compile(pool + p[5], p[6], p[1], vw, vh, sw);
      plat_damage(p[0]);
      p += 7;
      break;
    }
    case OP_CMD: {
      NEED(6);
      if (!p[0] || !p[1] || p[1] >= CMD_MAX) return "系统桌面命令不合法";
      if (p[1] == CMD_MENU && ((p[2] != 0xffffffffu && !size_ok(p[2])) || (p[3] != 0xffffffffu && !size_ok(p[3])))) return "菜单坐标不合法";
      STR(p[4], p[5]);
      if (p[1] == CMD_FOCUS) {
        bool ok = false;
        if (!p[2]) {
          field_leave(true);
          ok = true;
        } else if (alive(p[2]) && g_nodes[p[2]].kind == K_INPUT && !(g_nodes[p[2]].flags & NF_HIDE)) {
          field_enter(p[2]);
          ok = g_field == p[2];
        }
        host_emit(EV_REPLY, p[0], ok ? 1u : 0u, "", 0);
        p += 6;
        break;
      }
      plat_cmd(p[0], p[1], p[2], p[3], pool + p[4], p[5]);
      p += 6;
      break;
    }
    case OP_ARIA: {
      NEED(4);
      if (!alive(p[0]) || p[1] >= AX_MAX) return "无障碍参数不对";
      STR(p[2], p[3]);
      set_aria(p[0], p[1], pool + p[2], p[3]);
      p += 4;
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
  flush_redo(); // 出错提前返回时也要扫，不能留下没同步的样式
  return e;
}

// ---------- 布局 ----------
static float num(float v) { return isfinite(v) ? v : 0; } // 尺寸极端时 Yoga 会算出 NaN，别让它流进后面的换算
static void place(uint32_t id, float ox, float oy, bool moved) {
  Node *n = &g_nodes[id];
  if (!moved && !YGNodeGetHasNewLayout(n->yg)) return; // 没变的子树整棵跳过
  YGNodeSetHasNewLayout(n->yg, false);
  float x = ox + num(YGNodeLayoutGetLeft(n->yg)), y = oy + num(YGNodeLayoutGetTop(n->yg));
  moved = moved || x != n->x || y != n->y;
  n->x = x;
  n->y = y;
  n->w = num(YGNodeLayoutGetWidth(n->yg));
  n->h = num(YGNodeLayoutGetHeight(n->yg));
  uint32_t first = n->first;
  for (uint32_t c = first; c; c = g_nodes[c].next) place(c, x, y, moved);
  if (g_nodes[id].kind == K_VLIST) visible(id); // 可能会加槽位、挪动 g_nodes，之后不能再用 n
}
static float split_avail(const Node *n) {
  const KStyle *s = style_of(n);
  bool row = (s->flags & S_ROW) != 0;
  float bw = border_of(s);
  float pad = row ? (float)(edge(s->pad, 0) + edge(s->pad, 1)) : (float)(edge(s->pad, 2) + edge(s->pad, 3));
  float inner = fmaxf(0.f, (row ? n->w : n->h) - 2 * bw - pad);
  uint32_t c1 = n->first, bar = c1 ? g_nodes[c1].next : 0, c2 = bar ? g_nodes[bar].next : 0;
  float bar_sz = bar && !(g_nodes[bar].flags & NF_HIDE) ? (row ? g_nodes[bar].w : g_nodes[bar].h) : 0.f;
  float gap = (float)(s->gap_font & 0xffff);
  float gaps = (c1 && bar ? gap : 0.f) + (bar && c2 ? gap : 0.f);
  return fmaxf(0.f, inner - bar_sz - gaps);
}
static float split_clamp(const Node *n, float want) {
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
    float target = split_clamp(n, n->sp->size);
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
      YGNodeCalculateLayout(sc->yg, iw, YGUndefined, YGDirectionLTR);
      sc->last_w = iw;
      sc->content_h = num(YGNodeLayoutGetHeight(sc->yg));
      float max_s = fmaxf(0.f, sc->content_h - nh);
      if (sc->scroll > max_s) sc->scroll = max_s;
      for (uint32_t c = first; c; c = g_nodes[c].next) place(c, cx, cy, true);
      changed = true;
    }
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
  return laid;
}

// ---------- 命中、定位与指针交互状态机 ----------
static bool in_rect(float x, float y, const float r[4]) { return r[2] > 0 && r[3] > 0 && x >= r[0] && x < r[0] + r[2] && y >= r[1] && y < r[1] + r[3]; }
// 单次下钻：同时找出最深可见节点 deep、最内层可点节点 click_out、最内层滚动容器 scroll_out
static uint32_t walk_at(float x, float y, uint32_t *click_out, uint32_t *scroll_out) {
  uint32_t click = 0, scr = 0, deep = 0, id = 1;
  if (g_nodes[1].flags & NF_HIDE) {
    if (click_out) *click_out = 0;
    if (scroll_out) *scroll_out = 0;
    return 0;
  }
  while (id) {
    Node *n = &g_nodes[id];
    deep = id;
    if (n->flags & NF_CLICK || n->kind == K_INPUT) click = id;
    float s;
    if (has_scroll(n, &s)) {
      scr = id;
      y += s;
    }
    uint32_t k = n->last;
    for (; k; k = g_nodes[k].prev) {
      Node *c = &g_nodes[k];
      if (!(c->flags & NF_HIDE) && x >= c->x && x < c->x + c->w && y >= c->y && y < c->y + c->h) break;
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
  uint32_t row, table = core_row(id, &row);
  if (table) host_emit(EV_ROW, table, row, "", 0); // 表格里的节点是 C 自己建的，业务不认识，只告诉它第几行
  else host_emit(EV_PRESS, id, 0, "", 0);
}
bool core_box(uint32_t id, float box[4], float clip[4]) {
  Node *n = &g_nodes[id];
  float dy = 0, x0 = -1e9f, y0 = -1e9f, x1 = 1e9f, y1 = 1e9f;
  for (uint32_t k = id;; k = g_nodes[k].parent) {
    if (g_nodes[k].flags & NF_HIDE) return false;
    if (!g_nodes[k].parent) {
      if (k != 1) return false; // 在树外（KeepAlive）
      break;
    }
    Node *p = &g_nodes[g_nodes[k].parent];
    float s;
    if (!has_scroll(p, &s)) continue;
    float bw = p->sc ? border_of(style_of(p)) : 0;
    dy -= s;
    x0 = fmaxf(x0, p->x + bw);
    x1 = fminf(x1, p->x + p->w - bw);
    y0 = fmaxf(y0 - s, p->y + bw);
    y1 = fminf(y1 - s, p->y + p->h - bw);
  }
  box[0] = n->x;
  box[1] = n->y + dy;
  box[2] = n->w;
  box[3] = n->h;
  clip[0] = x0;
  clip[1] = y0;
  clip[2] = fmaxf(0.f, x1 - x0);
  clip[3] = fmaxf(0.f, y1 - y0);
  return n->w > 0 && n->h > 0;
}

// 检查 (x,y) 是否落在某个可见滚动容器的右侧滚动条热区（11px 宽）
static uint32_t find_bar_at(float x, float y, uint32_t deep, bool *on_thumb, float *thumb_y, float *thumb_h, float *track_y, float *track_h) {
  for (uint32_t id = deep; id; id = g_nodes[id].parent) {
    float all, vh, sc, th[4], box[4], clip[4];
    if (!core_bar_geom(id, &all, &vh, &sc, th, NULL) || !core_box(id, box, clip)) continue;
    if (!in_rect(x, y, clip) || !in_rect(x, y, box)) continue;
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
  if (n->flags & NF_HIDE) return 0;
  for (uint32_t c = n->last; c; c = g_nodes[c].prev) {
    uint32_t sub = find_split_pad(c, x, y, pad, bar_out);
    if (sub) return sub;
  }
  if (!n->sp || !n->first) return 0;
  uint32_t bar = g_nodes[n->first].next;
  float b[4], clip[4];
  if (!bar || !core_box(bar, b, clip) || !in_rect(x, y, clip)) return 0;
  bool row = (style_of(n)->flags & S_ROW) != 0;
  float gx[4] = {row ? b[0] - pad : b[0], row ? b[1] : b[1] - pad, row ? b[2] + 2.f * pad : b[2], row ? b[3] : b[3] + 2.f * pad};
  if (!in_rect(x, y, gx)) return 0;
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
  // 翻成从根（1）到叶子的顺序，方便找公共祖先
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
    if (!alive(id)) continue;
    uint16_t prev = active_sid(&g_nodes[id]);
    g_nodes[id].hot = 0;
    apply_visual_style(id, prev);
    if (g_nodes[id].kind == K_BUTTON || g_nodes[id].hsid) {
      plat_damage(id);
      dirty = true;
    }
    if (g_nodes[id].flags & NF_HOVER) host_emit(EV_LEAVE, id, 0, "", 0);
  }
  for (int i = lca; i < nd; i++) {
    uint32_t id = next[i];
    if (!alive(id)) continue;
    uint16_t prev = active_sid(&g_nodes[id]);
    g_nodes[id].hot = 1;
    apply_visual_style(id, prev);
    if (g_nodes[id].kind == K_BUTTON || g_nodes[id].hsid) {
      plat_damage(id);
      dirty = true;
    }
    if (g_nodes[id].flags & NF_HOVER) host_emit(EV_ENTER, id, 0, "", 0);
  }
  memcpy(hot_chain, next, nd * sizeof(uint32_t));
  hot_depth = nd;
  g_hot_leaf = leaf;
  return dirty;
}

bool core_dragging(void) { return drag_kind != DRAG_NONE; }

int core_cursor(float x, float y) {
  if (drag_kind == DRAG_SPLIT && alive(drag_id)) return (style_of(&g_nodes[drag_id])->flags & S_ROW) ? CUR_COL_RESIZE : CUR_ROW_RESIZE;
  if (drag_kind == DRAG_BAR) return CUR_ARROW;
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  if (find_bar_at(x, y, deep, NULL, NULL, NULL, NULL, NULL)) return CUR_ARROW;
  uint32_t sp = find_split_at(1, x, y, NULL);
  if (sp) return (style_of(&g_nodes[sp])->flags & S_ROW) ? CUR_COL_RESIZE : CUR_ROW_RESIZE;
  if (click && g_nodes[click].kind == K_INPUT) return CUR_IBEAM;
  return CUR_ARROW;
}

bool core_pointer_move(float x, float y, bool *need_layout) {
  if (need_layout) *need_layout = false;
  if (drag_kind == DRAG_BAR) {
    if (!alive(drag_id)) {
      drag_kind = DRAG_NONE;
      return false;
    }
    float all, vh, sc, th[4];
    if (!core_bar_geom(drag_id, &all, &vh, &sc, th, NULL)) return false;
    float travel = fmaxf(1.f, vh - th[3]);
    float to = drag_v0 + (y - drag_p0) * (all - vh) / travel;
    if (!core_scroll(drag_id, to)) return false;
    field_sync();
    emit_scroll(drag_id);
    return true;
  }
  if (drag_kind == DRAG_SPLIT) {
    if (!alive(drag_id) || !g_nodes[drag_id].sp) {
      drag_kind = DRAG_NONE;
      return false;
    }
    Node *n = &g_nodes[drag_id];
    bool row = (style_of(n)->flags & S_ROW) != 0;
    float next = split_clamp(n, drag_v0 + ((row ? x : y) - drag_p0));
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
  uint32_t bar_node = 0, ns = nb ? 0 : find_split_at(1, x, y, &bar_node);
  bool dirty = false;
  if (nb != hot_bar) {
    if (alive(hot_bar)) plat_damage(hot_bar);
    if (alive(nb)) plat_damage(nb);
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
    if (!on_thumb) { // 点轨道空白处：滑块中心直接跳过来，然后接着可拖
      float ratio = fminf(1.f, fmaxf(0.f, (y - tr_y - th * 0.5f) / fmaxf(1.f, tr_h - th)));
      if (core_scroll(bar_owner, ratio * (all - vh))) {
        field_sync();
        emit_scroll(bar_owner);
      }
      sc = core_scroll_pos(bar_owner);
    }
    drag_kind = DRAG_BAR;
    drag_id = bar_owner;
    drag_p0 = y;
    drag_v0 = sc;
    plat_damage(bar_owner);
    if (out_id) *out_id = bar_owner;
    return DOWN_DRAG;
  }
  uint32_t sp_bar = 0, sp = find_split_at(1, x, y, &sp_bar);
  if (sp) {
    Node *n = &g_nodes[sp];
    bool row = (style_of(n)->flags & S_ROW) != 0;
    drag_kind = DRAG_SPLIT;
    drag_id = sp;
    drag_p0 = row ? x : y;
    drag_v0 = n->sp->actual > 0 ? n->sp->actual : split_clamp(n, n->sp->size);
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
    plat_damage(click);
    if (out_id) *out_id = click;
    return DOWN_PRESS;
  }
  return DOWN_NONE;
}

void core_pointer_up(float x, float y) {
  if (drag_kind != DRAG_NONE) {
    uint32_t id = drag_id;
    drag_kind = DRAG_NONE;
    drag_id = 0;
    if (alive(id)) plat_damage(id);
    bool nl = false;
    core_pointer_move(x, y, &nl);
    return;
  }
  uint32_t was = g_down_node;
  g_down_node = 0;
  if (!alive(was)) return;
  plat_damage(was);
  uint32_t list, now = core_hit(x, y, &list);
  if (now == was) core_press(was);
}

void core_pointer_leave(void) {
  if (drag_kind != DRAG_NONE) return; // 按住拖出窗外期间保持抓取
  if (alive(hot_bar)) plat_damage(hot_bar);
  hot_bar = hot_split = 0;
  update_hover_chain(0, 0);
}

bool core_wheel(float x, float y, float dy) {
  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  for (uint32_t id = deep; id; id = g_nodes[id].parent) {
    float s;
    if (!has_scroll(&g_nodes[id], &s)) continue;
    if (core_scroll(id, s + dy)) {
      field_sync();
      emit_scroll(id);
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

// ---------- M5 移动端安全区、触屏手势与 120Hz 帧率无关指数衰减惯性滑行 ----------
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
  if (alive(1)) {
    YGNodeRef y = g_nodes[1].yg;
    YGNodeStyleSetPadding(y, YGEdgeTop, safe_pad[0]);
    YGNodeStyleSetPadding(y, YGEdgeRight, safe_pad[1]);
    YGNodeStyleSetPadding(y, YGEdgeBottom, safe_pad[2]);
    YGNodeStyleSetPadding(y, YGEdgeLeft, safe_pad[3]);
    last_w = -1.f;
  }
}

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
    if (alive(id) && has_scroll(&g_nodes[id], &s)) return id;
  return 0;
}

static bool pan_scroll_chain(uint32_t start, float dy, uint32_t *active_out) {
  bool any = false;
  float rem = dy;
  for (uint32_t id = start; id && fabsf(rem) > 0.05f; id = g_nodes[id].parent) {
    float before = 0;
    if (!alive(id) || !has_scroll(&g_nodes[id], &before)) continue;
    if (core_scroll(id, before + rem)) {
      float after = core_scroll_pos(id);
      rem -= (after - before);
      field_sync();
      emit_scroll(id);
      if (active_out && !any) *active_out = id;
      any = true;
    }
  }
  return any;
}

bool core_flinging(void) { return alive(fling_id) && fabsf(fling_v) >= 18.f; }

int core_touch_down(float x, float y, uint64_t t_ns, uint32_t *out_id) {
  if (out_id) *out_id = 0;
  touch_stopped_fling = core_flinging();
  fling_id = 0;
  fling_v = 0.f;
  touch_hn = 0;
  record_touch_sample(y, t_ns);
  touch_x0 = x;
  touch_y0 = touch_last_y = y;

  uint32_t sp_bar = 0, sp = find_split_pad(1, x, y, 12.f, &sp_bar);
  if (sp) {
    Node *n = &g_nodes[sp];
    bool row = (style_of(n)->flags & S_ROW) != 0;
    touch_mode = TOUCH_SPLIT;
    drag_kind = DRAG_SPLIT;
    drag_id = sp;
    drag_p0 = row ? x : y;
    drag_v0 = n->sp->actual > 0 ? n->sp->actual : split_clamp(n, n->sp->size);
    if (out_id) *out_id = sp;
    return DOWN_DRAG;
  }

  uint32_t click = 0, scr = 0, deep = walk_at(x, y, &click, &scr);
  touch_deep = deep;
  touch_click = click;
  touch_pan_id = nearest_scrollable(deep);
  touch_mode = TOUCH_PENDING;
  if (!touch_stopped_fling && click && g_nodes[click].kind != K_INPUT) {
    g_down_node = click;
    plat_damage(click);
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
      if (alive(was)) plat_damage(was);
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
    float step = touch_last_y - y; // 手指上滑（y 减小）-> 内容下滚（scroll 增大）
    touch_last_y = y;
    if (fabsf(step) < 0.1f) return false;
    uint32_t active = 0;
    bool moved = pan_scroll_chain(alive(touch_deep) ? touch_deep : touch_pan_id, step, &active);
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
    if (alive(was)) plat_damage(was);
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
    if (!alive(touch_pan_id) || touch_hn < 2) return false;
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
  if (alive(was)) plat_damage(was);
  touch_mode = TOUCH_IDLE;
  touch_hn = 0;
  fling_id = 0;
  fling_v = 0.f;
}

bool core_fling_tick(uint64_t t_ns) {
  if (!alive(fling_id) || fabsf(fling_v) < 18.f) {
    fling_id = 0;
    fling_v = 0.f;
    return false;
  }
  double dt = t_ns > fling_t ? (double)(t_ns - fling_t) / 1e9 : 0.0;
  fling_t = t_ns;
  if (dt <= 0.0) return true;
  if (dt > 0.1) dt = 0.1;
  // 精确积分 v(t) = v0 * exp(-t / 0.325)，60Hz / 90Hz / 120Hz 下总滑行距离严格一致
  float decay = expf(-(float)dt / 0.325f);
  float ds = fling_v * 0.325f * (1.f - decay);
  fling_v *= decay;
  if (!core_scroll(fling_id, core_scroll_pos(fling_id) + ds) || fabsf(fling_v) < 18.f) {
    field_sync();
    emit_scroll(fling_id);
    fling_id = 0;
    fling_v = 0.f;
    return false;
  }
  field_sync();
  emit_scroll(fling_id);
  return true;
}

uint32_t core_next_field(uint32_t from, bool back) {
  uint32_t first = 0, last = 0, prev = 0, next = 0, id = 1;
  bool seen = false;
  while (id) {
    Node *n = &g_nodes[id];
    bool hide = (n->flags & NF_HIDE) != 0;
    if (n->kind == K_INPUT && !hide) {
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
  if (g_field && plat_edit_composing()) return false; // 拼音预编辑期间绝不抢夺回车/Esc/Tab/候选键
  if (!strcmp(key, "Tab") && !(mods & (KMOD_CTRL | KMOD_META | KMOD_ALT))) {
    uint32_t n = core_next_field(g_field, (mods & KMOD_SHIFT) != 0);
    if (n) field_enter(n);
    return n != 0;
  }
  if (g_field && alive(g_field)) {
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
    if (is_native_edit_chord(key, mods)) return false; // 获焦输入框内的全选/复制/粘贴/撤销交还系统原生控件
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

// ---------- 跨平台统一无障碍树 ----------
static char *ax_dup(const char *s, uint32_t len) {
  char *r = malloc(len + 1);
  if (len && s) memcpy(r, s, len);
  r[len] = 0;
  return r;
}
static bool ax_has_interactive_child(uint32_t root) {
  for (uint32_t c = g_nodes[root].first; c; c = g_nodes[c].next) {
    Node *n = &g_nodes[c];
    if ((n->flags & NF_HIDE) || n->role == AX_NONE) continue;
    if (n->kind == K_INPUT || n->kind == K_BUTTON || n->kind == K_VLIST || n->kind == K_SPLIT || (n->flags & NF_CLICK) || n->role >= AX_BUTTON) return true;
    if (ax_has_interactive_child(c)) return true;
  }
  return false;
}
typedef struct {
  char *s;
  uint32_t len, cap;
} AxStr;
static void ax_str_add(AxStr *b, const char *s, uint32_t n) {
  if (!s || !n) return;
  uint32_t sep = b->len > 0 ? 1 : 0;
  if (b->len + sep + n + 1 > b->cap) {
    uint32_t c = b->cap ? b->cap * 2 : 64;
    while (c < b->len + sep + n + 1) c *= 2;
    b->s = realloc(b->s, c);
    b->cap = c;
  }
  if (sep) b->s[b->len++] = ' ';
  memcpy(b->s + b->len, s, n);
  b->len += n;
  b->s[b->len] = 0;
}
static void ax_gather_text(uint32_t id, AxStr *b) {
  Node *n = &g_nodes[id];
  if ((n->flags & NF_HIDE) || n->role == AX_NONE) return;
  if (n->alen) ax_str_add(b, n->aria, n->alen);
  else if ((n->kind == K_TEXT || n->kind == K_BUTTON) && n->len) ax_str_add(b, n->text, n->len);
  for (uint32_t c = n->first; c; c = g_nodes[c].next) ax_gather_text(c, b);
}
typedef struct {
  AxItem *v;
  uint32_t n, cap;
} AxVec;
static void ax_walk(uint32_t id, AxVec *out) {
  Node *n = &g_nodes[id];
  if (!n->used || (n->flags & NF_HIDE) || n->role == AX_NONE) return;
  if (n->parent && g_nodes[n->parent].kind == K_VLIST && n->idx >= PARKED) return;
  uint32_t role = n->role, row = 0;
  bool in_table = core_row(id, &row) != 0;
  if (role == AX_AUTO) {
    if (n->kind == K_INPUT) role = AX_INPUT;
    else if (n->kind == K_BUTTON) role = AX_BUTTON;
    else if ((n->flags & NF_CLICK) && !in_table) role = AX_BUTTON;
    else if (n->kind == K_TEXT) role = AX_TEXT;
    else if (n->kind == K_SVG && n->alen > 0) role = AX_IMAGE;
    else if (n->kind == K_SPLIT) role = AX_SPLITTER;
  }
  bool skip_children = false;
  if (role >= AX_TEXT) {
    float box[4], clip[4];
    bool ok = core_box(id, box, clip);
    if (ok && role == AX_SPLITTER && n->first && g_nodes[n->first].next) {
      uint32_t bar = g_nodes[n->first].next;
      float bb[4], bc[4];
      if (core_box(bar, bb, bc)) {
        bool is_row = (style_of(n)->flags & S_ROW) != 0;
        box[0] = is_row ? bb[0] - 4.f : bb[0];
        box[1] = is_row ? bb[1] : bb[1] - 4.f;
        box[2] = is_row ? fmaxf(bb[2], 1.f) + 8.f : bb[2];
        box[3] = is_row ? bb[3] : fmaxf(bb[3], 1.f) + 8.f;
        memcpy(clip, bc, sizeof clip);
      }
    }
    if (ok) {
      float ix0 = fmaxf(box[0], clip[0]), iy0 = fmaxf(box[1], clip[1]);
      float ix1 = fminf(box[0] + box[2], clip[0] + clip[2]);
      float iy1 = fminf(box[1] + box[3], clip[1] + clip[3]);
      if (ix1 > ix0 && iy1 > iy0) {
        char *label = NULL, *value = NULL, *hint = NULL;
        bool leaf_btn = (role == AX_BUTTON && n->kind != K_BUTTON && !ax_has_interactive_child(id));
        if (role == AX_INPUT) {
          label = n->alen ? ax_dup(n->aria, n->alen) : (n->hlen ? ax_dup(n->hint, n->hlen) : ax_dup("", 0));
          hint = n->hlen ? ax_dup(n->hint, n->hlen) : ax_dup("", 0);
          if (is_pass_input(n)) value = core_mask_alloc(n->text ? n->text : "", n->len, "\xE2\x80\xA2", NULL);
          else value = ax_dup(n->text, n->len);
        } else if (role == AX_SPLITTER) {
          const char *def = (style_of(n)->flags & S_ROW) ? "左右分栏器" : "上下分栏器";
          label = n->alen ? ax_dup(n->aria, n->alen) : ax_dup(def, (uint32_t)strlen(def));
          char vb[24];
          float sz = n->sp ? (n->sp->actual >= 0 ? n->sp->actual : n->sp->size) : 0.f;
          int vl = snprintf(vb, sizeof vb, "%.0f", sz);
          value = ax_dup(vb, vl > 0 ? (uint32_t)vl : 0);
          hint = ax_dup("", 0);
        } else {
          if (n->alen) label = ax_dup(n->aria, n->alen);
          else if (n->kind == K_TEXT || n->kind == K_BUTTON) label = ax_dup(n->text, n->len);
          else if (leaf_btn || n->role >= AX_TEXT) {
            AxStr s = {0};
            ax_gather_text(id, &s);
            label = s.s ? s.s : ax_dup("", 0);
          } else label = ax_dup("", 0);
          value = ax_dup("", 0);
          hint = ax_dup("", 0);
        }
        if (leaf_btn) skip_children = true;
        bool keep = role == AX_INPUT || role == AX_SPLITTER || (label && label[0] != 0) || (role == AX_BUTTON && n->kind == K_BUTTON);
        if (keep) {
          if (out->n == out->cap) {
            out->cap = out->cap ? out->cap * 2 : 64;
            out->v = realloc(out->v, out->cap * sizeof(AxItem));
          }
          out->v[out->n++] = (AxItem){
            .id = id,
            .role = role,
            .focused = id == g_field,
            .pass = is_pass_input(n),
            .multi = is_multi_input(n),
            .x = ix0,
            .y = iy0,
            .w = ix1 - ix0,
            .h = iy1 - iy0,
            .label = label,
            .value = value,
            .hint = hint,
          };
        } else {
          free(label);
          free(value);
          free(hint);
          skip_children = false;
        }
      }
    }
  }
  if (skip_children) return;
  for (uint32_t c = n->first; c; c = g_nodes[c].next) ax_walk(c, out);
}
uint32_t core_ax_collect(AxItem **out) {
  AxVec v = {0};
  if (alive(1)) ax_walk(1, &v);
  *out = v.v;
  return v.n;
}
void core_ax_free(AxItem *items, uint32_t n) {
  if (!items) return;
  for (uint32_t i = 0; i < n; i++) {
    free(items[i].label);
    free(items[i].value);
    free(items[i].hint);
  }
  free(items);
}
bool core_ax_press(uint32_t id) {
  float b[4], c[4];
  if (!alive(id) || !core_box(id, b, c)) return false;
  for (uint32_t k = id; k; k = g_nodes[k].parent)
    if ((g_nodes[k].flags & NF_HIDE) || g_nodes[k].role == AX_NONE) return false;
  float ix0 = fmaxf(b[0], c[0]), iy0 = fmaxf(b[1], c[1]);
  float ix1 = fminf(b[0] + b[2], c[0] + c[2]), iy1 = fminf(b[1] + b[3], c[1] + c[3]);
  if (ix1 <= ix0 || iy1 <= iy0) return false;
  if (g_nodes[id].kind == K_INPUT) field_enter(id);
  else core_press(id);
  return true;
}
