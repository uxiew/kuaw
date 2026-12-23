// 微内核：节点树、动态样式表、Yoga 增量布局、虚拟列表、协议校验。只用 C11 和 Yoga 的 C 接口。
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

Node *g_nodes;
KStyle *g_styles;
uint32_t g_cap, g_live, g_measured, g_nstyle;
static YGNodeRef *protos; // 每个样式编号留一个样板 Yoga 节点，建节点时整份拷样式，比逐项设快
static bool *redo, redo_any; // 这一帧里被重新定义、还没同步到节点的样式
static uint32_t style_cap;
static YGConfigRef cfg;
static float last_w, last_h;
typedef struct {
  uint32_t kind, parent, sf, slots, off, len;
} BpNode;
static struct {
  uint32_t n;
  BpNode *v;
  char *pool;
} bps[256];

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
#else
uint64_t kuaw_now(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); }
uint64_t kuaw_cpu(void) { return clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID); }
#endif

static bool alive(uint32_t id) { return id && id < g_cap && g_nodes[id].used; }
static bool defined(uint32_t sid) { return sid < g_nstyle && protos[sid]; }
static bool boxy(uint32_t id) { return g_nodes[id].kind == K_BOX || g_nodes[id].kind == K_VLIST; }
static uint32_t edge(uint32_t v, int i) { return v >> (i * 8) & 255; }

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
  const KStyle *s = style_of(n);
  return n->kind != K_TEXT || s->flags & S_ELLIPSIS || (s->w > 0 && !(s->flags & S_WRAP));
}
// 按钮没写内边距时，自己留一圈
static float button_pad(const Node *n, bool across) { return n->kind == K_BUTTON && !style_of(n)->pad ? (across ? 28 : 10) : 0; }
static YGSize measure(YGNodeConstRef y, float w, YGMeasureMode wm, float h, YGMeasureMode hm) {
  (void)h, (void)hm;
  Node *n = &g_nodes[(uintptr_t)YGNodeGetContext(y)];
  const KStyle *s = style_of(n);
  float ex = button_pad(n, true), ey = button_pad(n, false), size = font_of(s);
  bool bold = s->flags & S_BOLD;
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
  float b = border_of(s), side = n->kind == K_INPUT && !s->pad ? 8 : 0; // 输入框没写内边距时，左右各留 8
  *x = n->x + b + edge(s->pad, 0) + side;
  *y = n->y + b + edge(s->pad, 2);
  *w = fmaxf(0, n->w - 2 * (b + side) - edge(s->pad, 0) - edge(s->pad, 1));
  *h = fmaxf(0, n->h - 2 * b - edge(s->pad, 2) - edge(s->pad, 3));
}

// ---------- 样式 ----------
static void restyle(uint32_t id) {
  Node *n = &g_nodes[id];
  YGNodeRef y = n->yg;
  const KStyle *s = style_of(n);
  bool leaf = n->kind == K_TEXT || n->kind == K_BUTTON, fixed = fixed_text(n);
  if (leaf) YGNodeSetMeasureFunc(y, fixed ? NULL : measure); // 挂了测量函数，Yoga 对齐像素时宽度就只进不舍，150% 缩放下不会多折一行
  YGNodeCopyStyle(y, protos[n->sid]); // 能挂到节点上的样式一定定义过，见 defined()
  YGNodeStyleSetDisplay(y, n->flags & NF_HIDE ? YGDisplayNone : YGDisplayFlex);
  if (leaf && !s->w) YGNodeStyleSetFlexShrink(y, 1);
  if (fixed && !s->h) YGNodeStyleSetHeight(y, line_h(s) + button_pad(n, false) + edge(s->pad, 2) + edge(s->pad, 3) + 2 * border_of(s));
  if (n->kind == K_INPUT && !s->h) YGNodeStyleSetHeight(y, line_h(s) + 10 + 2 * border_of(s));
  if (n->kind == K_VLIST && !s->h) {
    YGNodeStyleSetFlexGrow(y, 1);
    YGNodeStyleSetFlexShrink(y, 1);
    YGNodeStyleSetFlexBasis(y, 0);
  }
  if (n->parent && g_nodes[n->parent].kind == K_VLIST) {
    YGNodeStyleSetPositionType(y, YGPositionTypeAbsolute);
    YGNodeStyleSetPosition(y, YGEdgeLeft, 0);
    YGNodeStyleSetPosition(y, YGEdgeRight, 0);
    YGNodeStyleSetPosition(y, YGEdgeTop, n->idx * g_nodes[n->parent].vl->rowh);
  }
}
static bool same_font(const KStyle *a, const KStyle *b) { return font_of(a) == font_of(b) && !((a->flags ^ b->flags) & S_BOLD); }
static void set_style(uint32_t id, uint32_t sf) {
  Node *n = &g_nodes[id];
  uint16_t old = n->sid;
  uint8_t was = n->flags;
  n->sid = sf & 0xffff;
  n->flags = sf >> 16;
  if (!same_font(&g_styles[old], style_of(n))) n->tw = -1;
  bool layout = old != n->sid && memcmp(&g_styles[old], style_of(n), KSTYLE_LAYOUT_BYTES); // 前 9 个字管布局，后 3 个只管颜色
  if (layout || (was ^ n->flags) & NF_HIDE) restyle(id);
  if (old != n->sid || was != n->flags) plat_damage(id);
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
    if (!g_nodes[i].used || !redo[g_nodes[i].sid]) continue;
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
static bool create(uint32_t id, uint32_t kind, uint32_t sf) {
  if (!id || id >= MAX_ID || kind > K_VLIST || !defined(sf & 0xffff)) return false;
  if (id >= g_cap) {
    uint32_t c = g_cap ? g_cap : 256;
    while (c <= id) c *= 2;
    g_nodes = realloc(g_nodes, c * sizeof(Node));
    memset(g_nodes + g_cap, 0, (c - g_cap) * sizeof(Node));
    g_cap = c;
  }
  if (g_nodes[id].used) return false;
  Node *n = &g_nodes[id];
  *n = (Node){.used = 1, .kind = kind, .sid = sf & 0xffff, .flags = sf >> 16, .tw = -1, .yg = YGNodeNewWithConfig(cfg)};
  YGNodeSetContext(n->yg, (void *)(uintptr_t)id);
  if (kind == K_VLIST) {
    n->vl = calloc(1, sizeof(VList));
    n->vl->rowh = 1;
  }
  g_live++;
  restyle(id);
  return true;
}
static void unlink_node(uint32_t id) {
  Node *n = &g_nodes[id];
  if (!n->parent) return;
  Node *p = &g_nodes[n->parent];
  YGNodeRemoveChild(p->yg, n->yg);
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
  if (!boxy(p)) return false; // 文字和按钮不能有子节点，片段由业务侧拼好再发
  unlink_node(c);
  Node *P = &g_nodes[p], *C = &g_nodes[c];
  size_t at = YGNodeGetChildCount(P->yg);
  for (uint32_t k = before; k; k = g_nodes[k].next) at--;
  C->parent = p;
  C->next = before;
  C->prev = before ? g_nodes[before].prev : P->last;
  if (C->prev) g_nodes[C->prev].next = c;
  else P->first = c;
  if (before) g_nodes[before].prev = c;
  else P->last = c;
  YGNodeInsertChild(P->yg, C->yg, at);
  restyle(c); // 虚拟列表里的行是绝对定位，进出列表都要换
  return true;
}
static void drop(uint32_t id) {
  Node *n = &g_nodes[id];
  for (uint32_t c = n->first, nx; c; c = nx) {
    nx = g_nodes[c].next;
    drop(c);
  }
  if (id == g_field) field_leave(false);
  plat_destroy(id);
  free(n->text);
  if (n->vl) {
    if (n->vl->row)
      for (uint32_t i = 0; i < n->vl->total; i++) free(n->vl->row[i]);
    free(n->vl->row);
    free(n->vl->held);
    free(n->vl);
  }
  *n = (Node){0};
  g_live--;
}
static void remove_node(uint32_t id) {
  plat_damage(id);
  unlink_node(id);
  YGNodeRef y = g_nodes[id].yg;
  drop(id);
  YGNodeFreeRecursive(y);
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
  static const uint32_t none[KSTYLE_WORDS];
  grow_styles(0);
  define_style(0, none); // 0 号永远可用
  create(1, K_BOX, 0);
}
void core_scale(float s) {
  YGConfigSetPointScaleFactor(cfg, s);
  last_w = -1; // 换了缩放比例，下次一定重排
}

// ---------- 虚拟列表 ----------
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
bool core_scroll(uint32_t id, float to) {
  VList *v = g_nodes[id].vl;
  float was = v->scroll;
  v->scroll = to;
  visible(id);
  if (v->scroll != was) plat_damage(id);
  return v->scroll != was;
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
      if (!alive(p[0]) || !g_nodes[p[0]].vl || !(to >= 0)) return "滚动参数不对";
      core_scroll(p[0], fminf(to, 1e12f));
      p += 2;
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
  for (uint32_t c = n->first; c; c = g_nodes[c].next) place(c, x, y, moved);
  if (g_nodes[id].kind == K_VLIST) visible(id); // 可能会加槽位、挪动 g_nodes，之后不能再用 n
}
bool core_layout(float w, float h) {
  YGNodeRef r = g_nodes[1].yg;
  bool laid = false;
  // 最多三遍：第一遍算出列表多高，才知道要绑哪几行；绑完行号变了（可能还加了槽位），再排一次
  for (int i = 0; i < 3 && (YGNodeIsDirty(r) || w != last_w || h != last_h); i++) {
    YGNodeStyleSetMinHeight(r, h);
    YGNodeStyleSetWidth(r, w);
    YGNodeCalculateLayout(r, w, YGUndefined, YGDirectionLTR);
    last_w = w;
    last_h = h;
    place(1, 0, 0, false);
    laid = true;
  }
  return laid;
}

// ---------- 命中与定位 ----------
void core_press(uint32_t id) {
  uint32_t row, table = core_row(id, &row);
  if (table) host_emit(EV_ROW, table, row, "", 0); // 表格里的节点是 C 自己建的，业务不认识，只告诉它第几行
  else host_emit(EV_PRESS, id, 0, "", 0);
}
uint32_t core_hit(float x, float y, uint32_t *list) {
  uint32_t hit = 0, id = 1;
  *list = 0;
  while (id) {
    Node *n = &g_nodes[id];
    if (n->flags & NF_CLICK || n->kind == K_INPUT) hit = id;
    if (n->vl) {
      *list = id;
      y += n->vl->scroll;
    }
    uint32_t k = n->last;
    for (; k; k = g_nodes[k].prev) {
      Node *c = &g_nodes[k];
      // 隐藏的节点在重排之前还留着旧坐标，不滤掉就会挡住后面的
      if (!(c->flags & NF_HIDE) && x >= c->x && x < c->x + c->w && y >= c->y && y < c->y + c->h) break;
    }
    id = k;
  }
  return hit;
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
    if (!p->vl) continue;
    float s = p->vl->scroll;
    dy -= s;
    x0 = fmaxf(x0, p->x);
    x1 = fminf(x1, p->x + p->w);
    y0 = fmaxf(y0 - s, p->y);
    y1 = fminf(y1 - s, p->y + p->h);
  }
  box[0] = n->x;
  box[1] = n->y + dy;
  box[2] = n->w;
  box[3] = n->h;
  clip[0] = x0;
  clip[1] = y0;
  clip[2] = x1 - x0;
  clip[3] = y1 - y0;
  return n->w > 0 && n->h > 0;
}
uint32_t core_next_field(uint32_t from, bool back) {
  uint32_t first = 0, last = 0, prev = 0, next = 0, id = 1;
  bool seen = false;
  while (id) {
    Node *n = &g_nodes[id];
    bool hide = n->flags & NF_HIDE;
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
