// 自检用的界面，直接写指令、不经过 JS。单元测试、模糊测试、两个平台的 --self-test 用的是同一份，
// 所以真机自检失败时，可以排除"自检自己写错了"。
#pragma once
#include "kuaw.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { // 一帧的草稿：指令 + 字符串池
  uint32_t *w, n, cap;
  char *s;
  uint32_t len, scap, ops;
} Fb;
static void fb_w(Fb *f, uint32_t v) {
  if (f->n == f->cap) {
    f->cap = f->cap ? f->cap * 2 : 1024;
    f->w = (uint32_t *)realloc(f->w, f->cap * 4);
  }
  f->w[f->n++] = v;
}
static void fb_s(Fb *f, const char *s) {
  uint32_t l = (uint32_t)strlen(s);
  while (f->len + l > f->scap) {
    f->scap = f->scap ? f->scap * 2 : 4096;
    f->s = (char *)realloc(f->s, f->scap);
  }
  memcpy(f->s + f->len, s, l);
  fb_w(f, f->len);
  fb_w(f, l);
  f->len += l;
}
static void fb_op(Fb *f, uint32_t op, int n, const uint32_t *a) {
  f->ops++;
  fb_w(f, op);
  for (int i = 0; i < n; i++) fb_w(f, a[i]);
}
#define FB_OP(f, op, ...)                                                                                              \
  do {                                                                                                                 \
    const uint32_t a_[] = {__VA_ARGS__};                                                                               \
    fb_op(f, op, (int)(sizeof a_ / 4), a_);                                                                            \
  } while (0)
static const char *fb_apply(Fb *f) { // 拼成完整的一帧交给微内核，然后清空草稿
  size_t n = 16 + f->n * 4 + f->len;
  uint32_t *b = (uint32_t *)malloc(n);
  b[0] = KUAW_MAGIC;
  b[1] = KUAW_VERSION << 24;
  b[2] = f->ops;
  b[3] = 16 + f->n * 4;
  if (f->n) memcpy(b + 4, f->w, f->n * 4);
  if (f->len) memcpy((char *)b + b[3], f->s, f->len);
  FrameInfo fi;
  const char *e = core_apply((const uint8_t *)b, n, &fi);
  free(b);
  free(f->w);
  free(f->s);
  memset(f, 0, sizeof *f);
  return e;
}
static uint32_t sc_f(float v) {
  uint32_t u;
  memcpy(&u, &v, 4);
  return u;
}
static void sc_style(Fb *f, uint32_t sid, uint32_t flags, float w, float h, uint32_t pad, uint32_t gap, uint32_t bg, uint32_t fg) {
  FB_OP(f, OP_DEFSTYLE, sid, flags, sc_f(w), sc_f(h), 0, 0, 0, pad * 0x01010101u, 0, gap | 13u << 16, bg, fg, 0xccccccff);
}
static void sc_node(Fb *f, uint32_t id, uint32_t kind, uint32_t sf, uint32_t parent, const char *t) {
  FB_OP(f, OP_CREATE, id, kind, sf);
  if (t) {
    FB_OP(f, OP_TEXT, id);
    fb_s(f, t);
    fb_w(f, ACK_FORCE);
  }
  if (parent) FB_OP(f, OP_INSERT, parent, id, 0);
}

static const char *const SC_NAME[4] = {"纯中文", "中英混排", "超长网址", "短句"};
static const char *const SC_TEXT[4] = {
    "纯中文段落没有空格，所以按空格断词的排版引擎会把整段话当成一个超长的单词来处理，结果就是冲出容器。",
    "请求 https://api.example.com 返回 200，耗时 37 ms，但是正文里混着中文和 English words 一起折行。",
    "https://api.example.com/v1/averyveryverylongpathwithoutanyspaces/0123456789/0123456789/0123456789", "短句"};
enum { SC_PARA = 110, SC_BOX = 120, SC_INPUT = 121, SC_ROOM = 130, SC_LIST = 201, SC_ROWS = 20000, SC_SLOTS = 48, SC_BASE = 1000 };
enum { SC_WHITE = 0xffffffffu, SC_INK = 0x222222ffu };
#define SC_CENTER (2u << S_ALIGN)

static const char *scene_wrap(void) { // 折行 + 一个可以摘下来的输入框
  Fb f;
  memset(&f, 0, sizeof f);
  sc_style(&f, 1, S_GROW, 0, 0, 12, 8, SC_WHITE, SC_INK);
  sc_style(&f, 2, 6u << S_RADIUS, 220, 0, 8, 6, 0xf5f5f5ff, SC_INK);
  sc_style(&f, 3, 0, 0, 0, 0, 0, 0, SC_INK);
  sc_style(&f, 4, 1u << S_BORDER | 4u << S_RADIUS, 300, 28, 0, 0, SC_WHITE, SC_INK);
  sc_node(&f, 100, K_BOX, 1, 1, NULL);
  sc_node(&f, SC_BOX, K_BOX, 3, 100, NULL);
  sc_node(&f, SC_INPUT, K_INPUT, 4, SC_BOX, "输入框");
  sc_node(&f, 101, K_BOX, 2, 100, NULL);
  for (int i = 0; i < 4; i++) sc_node(&f, SC_PARA + i, K_TEXT, 3, 101, SC_TEXT[i]);
  return fb_apply(&f);
}
static const char *scene_detach(bool out) { // KeepAlive：把输入框所在的盒子挪到树外，或者挪回来
  Fb f;
  memset(&f, 0, sizeof f);
  if (out && (SC_ROOM >= g_cap || !g_nodes[SC_ROOM].used)) FB_OP(&f, OP_CREATE, SC_ROOM, K_BOX, 0);
  FB_OP(&f, OP_INSERT, out ? SC_ROOM : 100u, SC_BOX, 0);
  return fb_apply(&f);
}
static const char *scene_table(void) { // 2 万行，数据全在 C 里；整行可点
  static const char *const HOST[3] = {"接口.example.com", "cdn.example.com", "图片.example.com"};
  static const float W[4] = {50, 330, 40, 70};
  Fb f;
  char u[96], m[24];
  memset(&f, 0, sizeof f);
  sc_style(&f, 1, S_GROW, 0, 0, 12, 8, SC_WHITE, SC_INK);
  sc_style(&f, 5, S_GROW, 0, 0, 0, 0, 0xfafafaff, SC_INK);
  sc_style(&f, 6, S_ROW | SC_CENTER, 0, 26, 0, 8, 0, SC_INK);
  for (uint32_t i = 0; i < 4; i++) sc_style(&f, 7 + i, 0, W[i], 0, 0, 0, 0, i ? SC_INK : 0x1565c0ffu);
  sc_style(&f, 11, 0, W[2], 0, 0, 0, 0, 0xc62828ffu); // 出错的状态码用红字，走"单元格自带样式"
  sc_node(&f, 200, K_BOX, 1, 1, NULL);
  sc_node(&f, SC_LIST, K_VLIST, 5, 200, NULL);
  FB_OP(&f, OP_DEFBP, 0, 5, K_BOX, 0, 6 | NF_CLICK << 16, 0, 0, 0);
  for (uint32_t i = 0; i < 4; i++) {
    const uint32_t t[6] = {K_TEXT, 0, 7 + i, BP_TEXT, 0, 0};
    for (int k = 0; k < 6; k++) fb_w(&f, t[k]);
  }
  FB_OP(&f, OP_VLIST, SC_LIST, SC_ROWS, 26);
  FB_OP(&f, OP_VDATA, SC_LIST, 0, SC_BASE, SC_SLOTS);
  FB_OP(&f, OP_ROWS, SC_LIST, 0, SC_ROWS, 4);
  for (int i = 0; i < SC_ROWS; i++) {
    snprintf(u, sizeof u, "%s/v1/items/%d", HOST[i % 3], i);
    snprintf(m, sizeof m, "%d ms", i * 37 % 900);
    const char *cell[4] = {i % 5 ? "GET" : "POST", u, i % 17 ? "200" : "404", m};
    fb_w(&f, 0);
    for (int k = 0; k < 4; k++) {
      fb_s(&f, cell[k]);
      fb_w(&f, k == 2 && i % 17 == 0 ? 11 : 0);
    }
  }
  return fb_apply(&f);
}
// 视口里每一行显示的网址，编号必须正好是那一行，出错的行必须是红字；返回对不上的行数
static int scene_wrong_rows(void) {
  VList *v = g_nodes[SC_LIST].vl;
  int bad = 0;
  for (uint32_t r = v->first; r < v->first + v->count; r++) {
    char t[24];
    snprintf(t, sizeof t, "/items/%u", r);
    Node *n = &g_nodes[SC_BASE + r % v->nslot * 5 + 2];
    size_t l = strlen(t);
    bad += !n->text || n->len < l || strcmp(n->text + n->len - l, t) != 0 || (n[1].sid == 11) != (r % 17 == 0);
  }
  return bad;
}
// 深浅色热切：先建 1000 个不同样式的盒子，再把这 1000 个样式整批换色、换高度
enum { SC_THEME = 3000, SC_NTHEME = 1000 };
static const char *scene_theme(bool dark) {
  Fb f;
  memset(&f, 0, sizeof f);
  bool fresh = SC_THEME >= g_cap || !g_nodes[SC_THEME].used;
  sc_style(&f, 1, S_GROW, 0, 0, 0, 0, dark ? 0x111111ffu : SC_WHITE, SC_INK);
  for (uint32_t i = 0; i < SC_NTHEME; i++) sc_style(&f, 1000 + i, 0, 10 + (float)i / 4, dark ? 3 : 2, 0, 0, dark ? 0x102030ffu + (i << 8) : 0xf0e0d0ffu - (i << 8), SC_INK);
  if (fresh) sc_node(&f, SC_THEME, K_BOX, 1, 1, NULL);
  for (uint32_t i = 0; fresh && i < SC_NTHEME; i++) sc_node(&f, SC_THEME + 1 + i, K_BOX, 1000 + i, SC_THEME, NULL);
  return fb_apply(&f);
}
// 每个盒子的宽、高、纵向位置、颜色都要对。scale：1 个布局单位等于几个物理像素。
// Yoga 把上边、下边各自对齐到整像素，所以高度不能直接和 3 比：150% 下 3 是 4.5 像素，盒子会一个高 5、一个高 4。
// 也不能放宽成"差不到 1 像素就算对"：100% 下浅色的 2 和深色的 3 正好差 1 像素，换主题没生效也会放过
static int scene_theme_wrong(bool dark, float scale) {
  double h = (dark ? 3 : 2) * (double)scale;
  int bad = 0;
  for (uint32_t i = 0; i < SC_NTHEME; i++) {
    Node *n = &g_nodes[SC_THEME + 1 + i];
    float w = 10 + (float)i / 4;
    double top = floor(i * h + .501), bottom = floor((i + 1) * h + .501); // 四舍五入；多加的 .001 是防止正好半个像素时被浮点误差带成舍去
    bad += fabs(n->y * scale - top) > .02 || fabs((n->y + n->h) * scale - bottom) > .02 || n->w < w - .5f || n->w > w + .5f || style_of(n)->bg != (dark ? 0x102030ffu + (i << 8) : 0xf0e0d0ffu - (i << 8));
  }
  return bad;
}
// v-show：两个叠在同一处的可点盒子，上面那个被隐藏
enum { SC_UNDER = 140, SC_OVER = 141 };
static const char *scene_stack(void) {
  Fb f;
  memset(&f, 0, sizeof f);
  sc_style(&f, 1, 0, 200, 100, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 200, 40, 0, 0, 0xffeeeeff, SC_INK);
  sc_node(&f, SC_UNDER, K_BOX, 1 | NF_CLICK << 16, 1, NULL);
  sc_node(&f, SC_OVER, K_BOX, 2 | NF_CLICK << 16, SC_UNDER, NULL);
  return fb_apply(&f);
}
static const char *scene_hide(bool hide) {
  Fb f;
  memset(&f, 0, sizeof f);
  FB_OP(&f, OP_STYLE, SC_OVER, 2u | (NF_CLICK | (hide ? NF_HIDE : 0)) << 16);
  return fb_apply(&f);
}
