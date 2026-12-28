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
  if (l) memcpy(f->s + f->len, s, l); // 空字符串时 f->s 可能还是 NULL，对它做加法就算未定义行为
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
static size_t fb_raw(Fb *f, uint8_t **out) { // 拼成原始二进制帧返回给调用方（用于 host_submit 异步投递测试）
  size_t n = 16 + f->n * 4 + f->len;
  uint32_t *b = (uint32_t *)malloc(n);
  b[0] = KUAW_MAGIC;
  b[1] = KUAW_VERSION << 24;
  b[2] = f->ops;
  b[3] = 16 + f->n * 4;
  if (f->n) memcpy(b + 4, f->w, f->n * 4);
  if (f->len) memcpy((char *)b + b[3], f->s, f->len);
  free(f->w);
  free(f->s);
  memset(f, 0, sizeof *f);
  *out = (uint8_t *)b;
  return n;
}
static const char *fb_apply(Fb *f) { // 拼成完整的一帧交给微内核，然后清空草稿
  uint8_t *b = NULL;
  size_t n = fb_raw(f, &b);
  FrameInfo fi;
  const char *e = core_apply(b, n, &fi);
  free(b);
  return e;
}
static void sc_text(Fb *f, uint32_t id, const char *t) {
  FB_OP(f, OP_TEXT, id);
  fb_s(f, t);
  fb_w(f, ACK_FORCE);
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
// 一段动画。v 按通道从低位到高位各一对 {from, to}；底色那对直接放 RGBA，其余用 sc_f 转
static void sc_anim(Fb *f, uint32_t id, uint32_t seq, uint32_t dur, uint32_t ease, uint32_t mask_flags, uint32_t delay, int n, const uint32_t *v) {
  f->ops++;
  fb_w(f, OP_ANIM);
  fb_w(f, id);
  fb_w(f, seq);
  fb_w(f, dur | ease << 16 | (mask_flags & KANIM_ALL) << 20 | (mask_flags & 0xf0000000u));
  fb_w(f, delay);
  for (int i = 0; i < n; i++) fb_w(f, v[i]);
}
#define SC_ANIM(f, id, seq, dur, ease, mask, delay, ...)                                                               \
  do {                                                                                                                 \
    const uint32_t v_[] = {__VA_ARGS__};                                                                               \
    sc_anim(f, id, seq, dur, ease, mask, delay, (int)(sizeof v_ / 4), v_);                                             \
  } while (0)
static void sc_hint(Fb *f, uint32_t id, const char *t) {
  FB_OP(f, OP_HINT, id);
  fb_s(f, t);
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
static const char *scene_table(void) { // 2 万行，数据全在 C 里；整行可点、可右键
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
  sc_node(&f, SC_LIST, K_VLIST, 5 | NF_CTX << 16, 200, NULL);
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
static int scene_theme_wrong(bool dark, float scale) {
  double h = (dark ? 3 : 2) * (double)scale;
  int bad = 0;
  for (uint32_t i = 0; i < SC_NTHEME; i++) {
    Node *n = &g_nodes[SC_THEME + 1 + i];
    float w = 10 + (float)i / 4;
    double top = floor(i * h + .501), bottom = floor((i + 1) * h + .501);
    bad += fabs(n->y * scale - top) > .02 || fabs((n->y + n->h) * scale - bottom) > .02 || n->w < w - .5f || n->w > w + .5f || style_of(n)->bg != (dark ? 0x102030ffu + (i << 8) : 0xf0e0d0ffu - (i << 8));
  }
  return bad;
}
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

// ---------- M2 桌面交互综合场景：Split + ScrollView + 三态 Input + 悬停样式 + 右键 ----------
enum {
  SC_M2_SPLIT = 400,
  SC_M2_LEFT = 401,
  SC_M2_BAR = 402,
  SC_M2_RIGHT = 403,
  SC_M2_IN_HINT = 410,
  SC_M2_IN_PASS = 411,
  SC_M2_IN_MULTI = 412,
  SC_M2_CARD = 420,
  SC_M2_CARD_TXT = 421,
  SC_M2_SCROLL = 430,
  SC_M2_ITEM0 = 440,
  SC_M2_NITEMS = 24
};
static const char *scene_m2(void) {
  Fb f;
  memset(&f, 0, sizeof f);
  sc_style(&f, 1, S_ROW | S_GROW, 0, 0, 8, 0, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 0, 0, 8, 8, 0xf6f7f9ffu, SC_INK);
  sc_style(&f, 3, 0, 5, 0, 0, 0, 0xd0d4daffu, SC_INK);                     // 分隔条默认
  sc_style(&f, 4, 0, 5, 0, 0, 0, 0x0a62c4ffu, SC_INK);                     // 分隔条悬停高亮
  sc_style(&f, 5, S_GROW, 0, 0, 0, 0, 0xfefefeffu, SC_INK);                // 右栏外壳
  sc_style(&f, 6, 1u << S_BORDER | 4u << S_RADIUS, 0, 28, 0, 0, SC_WHITE, SC_INK); // 单行/密码框
  sc_style(&f, 7, 1u << S_BORDER | 4u << S_RADIUS, 0, 68, 0, 0, SC_WHITE, SC_INK); // 多行框
  sc_style(&f, 8, 1u << S_BORDER | 6u << S_RADIUS, 0, 44, 8, 4, SC_WHITE, SC_INK); // 卡片常态
  sc_style(&f, 9, 1u << S_BORDER | 6u << S_RADIUS, 0, 44, 8, 4, 0xe8f1fcffu, 0x0a62c4ffu); // 卡片悬停态
  sc_style(&f, 10, 1u << S_BORDER, 0, 0, 8, 6, 0xf9fafbffu, SC_INK);       // ScrollView（带内边距与间距）
  sc_style(&f, 11, 4u << S_RADIUS, 0, 28, 6, 0, SC_WHITE, SC_INK);         // ScrollView 子项
  sc_style(&f, 12, 0, 0, 0, 0, 0, 0, SC_INK);

  sc_node(&f, SC_M2_SPLIT, K_SPLIT, 1, 1, NULL);
  FB_OP(&f, OP_SPLIT, SC_M2_SPLIT, sc_f(240), sc_f(140), sc_f(160));
  sc_node(&f, SC_M2_LEFT, K_BOX, 2, SC_M2_SPLIT, NULL);
  sc_node(&f, SC_M2_BAR, K_BOX, 3, SC_M2_SPLIT, NULL);
  FB_OP(&f, OP_HOVER, SC_M2_BAR, 4);
  sc_node(&f, SC_M2_RIGHT, K_BOX, 5, SC_M2_SPLIT, NULL);

  sc_node(&f, SC_M2_IN_HINT, K_INPUT, 6, SC_M2_LEFT, "");
  sc_hint(&f, SC_M2_IN_HINT, "请输入关键字…");
  sc_node(&f, SC_M2_IN_PASS, K_INPUT, 6 | NF_PASS << 16, SC_M2_LEFT, "密a1");
  sc_hint(&f, SC_M2_IN_PASS, "访问口令");
  sc_node(&f, SC_M2_IN_MULTI, K_INPUT, 7 | NF_MULTI << 16, SC_M2_LEFT, "第一行\n第二行");
  sc_hint(&f, SC_M2_IN_MULTI, "输入多行备注…");

  sc_node(&f, SC_M2_CARD, K_BOX, 8 | (NF_HOVER | NF_CTX) << 16, SC_M2_LEFT, NULL);
  FB_OP(&f, OP_HOVER, SC_M2_CARD, 9);
  sc_node(&f, SC_M2_CARD_TXT, K_TEXT, 12, SC_M2_CARD, "悬停与右键卡片");

  sc_node(&f, SC_M2_SCROLL, K_SCROLL, 10, SC_M2_RIGHT, NULL);
  for (int i = 0; i < SC_M2_NITEMS; i++) {
    char t[32];
    snprintf(t, sizeof t, "详情条目 #%d", i);
    sc_node(&f, SC_M2_ITEM0 + i, K_TEXT, 11, SC_M2_SCROLL, t);
  }
  return fb_apply(&f);
}

// ---------- M3 矢量图标与系统桌面服务场景 ----------
enum { SC_M3_ROW = 500, SC_M3_SVG_PATH = 510, SC_M3_SVG_DOC = 511, SC_M3_WIDE_TXT = 512 };
static void sc_svg(Fb *f, uint32_t id, uint32_t mode, float vw, float vh, float sw, const char *src) {
  FB_OP(f, OP_SVG, id, mode, sc_f(vw), sc_f(vh), sc_f(sw));
  fb_s(f, src);
}
static void sc_img(Fb *f, uint32_t id, uint32_t fit, float fbw, float fbh, const char *src) {
  FB_OP(f, OP_IMAGE, id, fit, sc_f(fbw), sc_f(fbh));
  fb_s(f, src);
}
// 4x2 纯蓝 (#2563eb) 标准 RGBA PNG（75 字节，CRC32 与 zlib Adler32 均严格合法，供全平台解码器零二进制入库自检）
#define SC_TINY_PNG_URI "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAQAAAACCAYAAAB/qH1jAAAAEklEQVR42mNQTX79HxkzoAsAAEBpE5FA8lD+AAAAAElFTkSuQmCC"
static void sc_cmd(Fb *f, uint32_t req, uint32_t cmd, uint32_t a, uint32_t b, const char *s) {
  FB_OP(f, OP_CMD, req, cmd, a, b);
  fb_s(f, s);
}
static void sc_aria(Fb *f, uint32_t id, uint32_t role, const char *label) {
  FB_OP(f, OP_ARIA, id, role);
  fb_s(f, label);
}
static const char *scene_m3(void) {
  Fb f;
  memset(&f, 0, sizeof f);
  sc_style(&f, 1, S_ROW | SC_CENTER, 180, 36, 8, 6, SC_WHITE, 0x2563ebffu);
  sc_style(&f, 2, 0, 0, 0, 0, 0, 0, 0x2563ebffu);         // 默认 16×16 图标且不被长文字挤扁
  sc_style(&f, 3, 0, 24, 24, 0, 0, 0, 0x15803dffu);       // 显式 24×24 <svg> 复合矢量图
  sc_style(&f, 4, S_ELLIPSIS, 0, 0, 0, 0, 0, SC_INK);
  sc_node(&f, SC_M3_ROW, K_BOX, 1, 1, NULL);
  sc_node(&f, SC_M3_SVG_PATH, K_SVG, 2, SC_M3_ROW, NULL);
  sc_svg(&f, SC_M3_SVG_PATH, SVG_STROKE, 24, 24, 2.f,
         "M11 19a8 8 0 1 0 0-16 8 8 0 0 0 0 16zM21 21l-4.35-4.35M4 12Q8 4 12 12T20 12");
  sc_node(&f, SC_M3_SVG_DOC, K_SVG, 3, SC_M3_ROW, NULL);
  sc_svg(&f, SC_M3_SVG_DOC, SVG_STROKE | SVG_FILL, 0, 0, 1.5f,
         "<svg viewBox=\"0 0 32 32\"><rect x=\"3\" y=\"3\" width=\"26\" height=\"26\" rx=\"5\"/><circle cx=\"16\" cy=\"16\" r=\"8\"/><polyline points=\"10,16 14,20 22,12\"/></svg>");
  sc_node(&f, SC_M3_WIDE_TXT, K_TEXT, 4, SC_M3_ROW, "一段很长很长的抓包接口路径文本，验证左侧矢量图标不会被 flexShrink 挤扁");
  return fb_apply(&f);
}

// ---------- M4 统一无障碍树场景：胶囊按钮文本合成、装饰/语义图标、密码脱敏、aria-hidden 子树屏蔽 ----------
enum {
  SC_M4_ROOT = 600,
  SC_M4_PILL = 601,
  SC_M4_PILL_ICO = 602,
  SC_M4_PILL_TXT = 603,
  SC_M4_SVG_DEC = 604,
  SC_M4_SVG_IMG = 605,
  SC_M4_SVG_BTN = 606,
  SC_M4_PASS = 607,
  SC_M4_HIDE_BOX = 608,
  SC_M4_GHOST_BTN = 609
};
static const char *scene_m4(void) {
  Fb f;
  memset(&f, 0, sizeof f);
  sc_style(&f, 1, S_GROW, 0, 0, 12, 8, SC_WHITE, SC_INK);
  sc_style(&f, 2, S_ROW | SC_CENTER | 1u << S_BORDER | 6u << S_RADIUS, 110, 28, 6, 4, 0xf1f5f9ffu, SC_INK);
  sc_style(&f, 3, 0, 16, 16, 0, 0, 0, 0x2563ebffu);
  sc_style(&f, 4, 1u << S_BORDER | 4u << S_RADIUS, 180, 28, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 5, 0, 0, 0, 0, 0, 0, SC_INK);

  sc_node(&f, SC_M4_ROOT, K_BOX, 1, 1, NULL);
  // 1. 可点击胶囊 <View @click>：含无标签装饰图标 + 文字，应自动合成为单个 AX_BUTTON "仅异常"，不重复暴露子文字
  sc_node(&f, SC_M4_PILL, K_BOX, 2 | NF_CLICK << 16, SC_M4_ROOT, NULL);
  sc_node(&f, SC_M4_PILL_ICO, K_SVG, 3, SC_M4_PILL, NULL);
  sc_svg(&f, SC_M4_PILL_ICO, SVG_STROKE, 24, 24, 2.f, "M22 3H2l8 9.46V19l4 2v-8.54L22 3z");
  sc_node(&f, SC_M4_PILL_TXT, K_TEXT, 5, SC_M4_PILL, "仅异常");

  // 2. 纯装饰图标（无 aria-label，不进读屏树）、语义图像图标（AX_IMAGE）、可点击图标按钮（AX_BUTTON）
  sc_node(&f, SC_M4_SVG_DEC, K_SVG, 3, SC_M4_ROOT, NULL);
  sc_svg(&f, SC_M4_SVG_DEC, SVG_STROKE, 24, 24, 2.f, "M12 2v20");
  sc_node(&f, SC_M4_SVG_IMG, K_SVG, 3, SC_M4_ROOT, NULL);
  sc_svg(&f, SC_M4_SVG_IMG, SVG_STROKE, 24, 24, 2.f, "M11 19a8 8 0 1 0 0-16 8 8 0 0 0 0 16z");
  sc_aria(&f, SC_M4_SVG_IMG, AX_AUTO, "搜索图标");
  sc_node(&f, SC_M4_SVG_BTN, K_SVG, 3 | NF_CLICK << 16, SC_M4_ROOT, NULL);
  sc_svg(&f, SC_M4_SVG_BTN, SVG_STROKE, 24, 24, 2.f, "M6 6l12 12M18 6L6 18");
  sc_aria(&f, SC_M4_SVG_BTN, AX_AUTO, "关闭详情");

  // 3. 密码输入框：带显式 aria-label 与 placeholder，读屏 value 必须严格掩码为 "•"
  sc_node(&f, SC_M4_PASS, K_INPUT, 4 | NF_PASS << 16, SC_M4_ROOT, "秘a1");
  sc_hint(&f, SC_M4_PASS, "访问口令");
  sc_aria(&f, SC_M4_PASS, AX_AUTO, "主密码");

  // 4. aria-hidden / AX_NONE 容器：自身与子树内的按钮全部从读屏树剔除
  sc_node(&f, SC_M4_HIDE_BOX, K_BOX, 2, SC_M4_ROOT, NULL);
  sc_aria(&f, SC_M4_HIDE_BOX, AX_NONE, "");
  sc_node(&f, SC_M4_GHOST_BTN, K_BUTTON, 2 | NF_CLICK << 16, SC_M4_HIDE_BOX, "幽灵按钮");
  return fb_apply(&f);
}
