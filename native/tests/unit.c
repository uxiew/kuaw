// 微内核单元测试：M1 历史遗留项 + M2 新增原语（Split / ScrollView / 可拖拽滚动条 / Input 三态 / 悬停与右键）、100%~150% 像素对齐。
#include "stubs.h"
#include <yoga/Yoga.h>
#include "../ext/pty/vt_engine.h"
#include "kuaw_ext.h"
#include "../platform/windows/shim.h"
#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
static int bad, cnt;
static void ok(const char *name, bool pass) {
  printf("%s %s\n", pass ? "通过" : "失败", name);
  bad += !pass;
  cnt++;
}
static const char *raw(uint32_t magic, uint32_t ver) {
  uint32_t b[4] = {magic, ver, 0, 16};
  FrameInfo fi;
  return core_apply((uint8_t *)b, 16, &fi);
}
static void type(const char *s) { // 用户打字
  char *t = strdup(s);
  free(ed_text);
  ed_text = t;
  field_changed();
}
static const char *style1(uint32_t sid, float w) {
  Fb f = {0};
  sc_style(&f, sid, 0, w, 0, 0, 0, 0, SC_INK);
  return fb_apply(&f);
}

static void protocol(void) {
  core_reset();
  ok("版本 1 的空帧被接受", !raw(KUAW_MAGIC, 1u << 24 | 7));
  const char *e = raw(KUAW_MAGIC, 2u << 24);
  ok("版本 2 的帧被明确拒收，说得清原因", e && strstr(e, "v2") && strstr(e, "v1"));
  ok("版本 0（PoC 旧帧）被拒收", raw(KUAW_MAGIC, 0) != NULL);
  ok("魔数不对被拒收", raw(0x12345678, 1u << 24) != NULL);
  Fb f = {0};
  sc_node(&f, 10, K_BOX, 77, 1, NULL);
  ok("用没定义过的样式建节点被拒收", fb_apply(&f) != NULL);
  sc_style(&f, 1, 0, 0, 0, 0, 0, 0, 0);
  sc_node(&f, 10, K_TEXT, 1, 1, "甲");
  sc_node(&f, 11, K_TEXT, 1, 10, "乙");
  ok("文字节点下面挂子节点被拒收（要由业务侧拼好）", fb_apply(&f) != NULL);
  sc_style(&f, 1, 0, 0, 0, 0, 0, 0, 0);
  sc_node(&f, 12, K_BOX, 1, 1, NULL);
  sc_hint(&f, 12, "非法占位");
  ok("给非输入框节点发 OP_HINT 被拒收", fb_apply(&f) != NULL);
  sc_style(&f, 1, 0, 0, 0, 0, 0, 0, 0);
  sc_node(&f, 13, K_BOX, 1, 1, NULL);
  FB_OP(&f, OP_HOVER, 13, 999);
  ok("用未定义样式发 OP_HOVER 被拒收", fb_apply(&f) != NULL);
  sc_style(&f, 1, 0, 0, 0, 0, 0, 0, 0);
  sc_node(&f, 14, K_BOX, 1, 1, NULL);
  FB_OP(&f, OP_SPLIT, 14, sc_f(100), sc_f(50), sc_f(50));
  ok("给非 Split 节点发 OP_SPLIT 被拒收", fb_apply(&f) != NULL);
  core_reset();
}
static void hidden(void) {
  uint32_t l;
  ok("场景被接受", !scene_stack());
  core_layout(640, 480);
  ok("没隐藏时点中上面那层", core_hit(10, 10, &l) == SC_OVER);
  scene_hide(true);
  ok("刚隐藏、还没重排：点不到它", core_hit(10, 10, &l) == SC_UNDER);
  core_layout(640, 480);
  ok("重排之后：还是点不到它", core_hit(10, 10, &l) == SC_UNDER);
  scene_hide(false);
  core_layout(640, 480);
  ok("重新显示后又能点中", core_hit(10, 10, &l) == SC_OVER);
  core_reset();
}
static void styles(void) {
  ok("1000 个不同样式被接受", !scene_theme(false));
  core_layout(1000, 480);
  ok("样式表跨过 256 自动扩容", g_nstyle == 2000);
  ok("1000 个盒子的宽高、位置、颜色全对", !scene_theme_wrong(false, 2));
  ok("整批换主题被接受", !scene_theme(true));
  bool laid = core_layout(1000, 480);
  ok("换主题后重排了，1000 个盒子全部跟着变", laid && !scene_theme_wrong(true, 2));
  static const float zoom[] = {1, 1.25f, 1.5f}; // 除了 100%，换主题后的高度都不是整像素
  for (int i = 0; i < 3; i++) {
    char t[96];
    core_scale(zoom[i]);
    scene_theme(false);
    core_layout(1000, 480);
    int light = scene_theme_wrong(false, zoom[i]);
    scene_theme(true);
    core_layout(1000, 480);
    snprintf(t, sizeof t, "%.0f%% 缩放下换主题，1000 个盒子都对齐到该在的整像素", zoom[i] * 100);
    ok(t, !light && !scene_theme_wrong(true, zoom[i]));
  }
  core_scale(2);
  ok("最大编号 65535 能用", !style1(65535, 50));
  ok("编号 65536 被拒收", style1(65536, 50) != NULL);
  ok("中间没定义过的编号不能用", ({ Fb f = {0}; sc_node(&f, 9000, K_BOX, 40000, 1, NULL); fb_apply(&f) != NULL; }));
  core_reset();
  // 只改颜色不该重排
  Fb f = {0};
  sc_style(&f, 1, 0, 50, 20, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 50, 20, 0, 0, 0xff0000ff, SC_INK);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  fb_apply(&f);
  core_layout(640, 480);
  FB_OP(&f, OP_STYLE, 10, 2);
  fb_apply(&f);
  ok("两个样式只差颜色时，切换不触发重排", !core_layout(640, 480));
  // 固定宽文字 ↔ 自适应文字来回切：测量函数要跟着装卸，否则 Yoga 会 abort
  sc_style(&f, 3, 0, 0, 0, 0, 0, 0, SC_INK);
  sc_node(&f, 11, K_TEXT, 1, 1, "一段文字");
  fb_apply(&f);
  core_layout(640, 480);
  for (int i = 0; i < 6; i++) {
    sc_style(&f, 1, 0, i % 2 ? 50 : 0, i % 3 ? 20 : 0, 0, 0, SC_WHITE, SC_INK);
    fb_apply(&f);
    core_layout(640, 480);
  }
  ok("重定义在用的文字样式，宽度跟着变", g_nodes[11].w == 50);
  core_reset();
}
static void layout_fields(void) { // KStyle 每个布局字段都要真的起作用
  Fb f = {0};
  FB_OP(&f, OP_DEFSTYLE, 1, S_ROW | 3u << S_JUSTIFY | 2u << S_ALIGN | 2u << S_BORDER, sc_f(400), sc_f(100), 0, 0, 0, 10 | 20 << 8 | 5 << 16 | 7 << 24, 0, 13 << 16, 0, 0, 0);
  FB_OP(&f, OP_DEFSTYLE, 2, 0, sc_f(50), sc_f(20), 0, 0, 0, 0, 0, 13 << 16, 0, 0, 0);
  FB_OP(&f, OP_DEFSTYLE, 3, 0, sc_f(10), sc_f(20), sc_f(60), sc_f(30), 0, 0, 3 | 4 << 16, 13 << 16, 0, 0, 0);
  FB_OP(&f, OP_DEFSTYLE, 4, S_ROW | S_WRAP, sc_f(100), 0, 0, 0, 0, 0, 0, 5 | 13 << 16, 0, 0, 0);
  FB_OP(&f, OP_DEFSTYLE, 5, S_ELLIPSIS, 0, 0, 0, 0, sc_f(80), 0, 0, 13 << 16, 0, 0, 0);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  sc_node(&f, 11, K_BOX, 2, 10, NULL);
  sc_node(&f, 12, K_BOX, 3, 10, NULL);
  sc_node(&f, 20, K_BOX, 4, 1, NULL);
  for (uint32_t i = 0; i < 3; i++) sc_node(&f, 21 + i, K_BOX, 2, 20, NULL);
  sc_node(&f, 30, K_BOX, 0, 1, NULL);
  sc_node(&f, 31, K_TEXT, 5, 30, "一段比八十宽得多的文字，只能排一行，放不下就截断");
  const char *e = fb_apply(&f);
  core_layout(640, 480);
  Node *n = g_nodes;
  ok("场景被接受", !e);
  ok("两端对齐 + 边框 + 左右内边距", n[11].x == 12 && n[12].x + n[12].w == 400 - 22);
  ok("交叉轴居中 + 上下内边距", n[11].y == 2 + 5 + (100 - 4 - 12 - 20) / 2);
  ok("最小宽高 + 外边距", n[12].w == 60 && n[12].h == 30);
  ok("换行 + 间距", n[21].y == n[20].y && n[22].y == n[20].y + 25 && n[23].y == n[20].y + 50);
  ok("最大宽 + 单行省略", n[31].w == 80 && n[31].h == 16);
  core_reset();
}
static void input(void) {
  scene_wrap();
  core_layout(640, 480);
  field_enter(SC_INPUT);
  ok("点中后系统输入框出现，内容是节点的文字", g_field == SC_INPUT && ed_visible && !strcmp(ed_text, "输入框"));
  ev_n = 0;
  type("ab");
  ok("打字上报一次，带新版本号", ev_n == 1 && ev_last[0] == EV_INPUT && ev_last[2] == 1 && !strcmp(ev_text, "ab"));
  field_text(SC_INPUT, "旧", 3, 0);
  ok("业务按旧版本写回的值被丢弃", !strcmp(ed_text, "ab"));
  ev_n = 0;
  field_text(SC_INPUT, "AB", 2, 1);
  ok("按最新版本写回的值生效，而且不会当成用户输入再上报", !strcmp(ed_text, "AB") && ev_n == 0);
  ed_composing = true;
  type("ABni");
  field_text(SC_INPUT, "XX", 2, 1);
  ok("半截拼音不外传、不被覆盖", ev_n == 0 && !strcmp(ed_text, "ABni"));
  ed_composing = false;
  type("AB你");
  ok("上屏后上报最终文字", ev_n == 1 && !strcmp(ev_text, "AB你"));
  scene_detach(true);
  core_layout(640, 480);
  field_sync();
  ok("所在的盒子被挪到树外：输入框收起", !g_field && !ed_visible);
  scene_detach(false);
  core_layout(640, 480);
  field_enter(SC_INPUT);
  ev_n = 0;
  core_reset();
  ok("节点被删：输入框收起，不再往外发事件", !g_field && !ed_visible && ev_n == 0);
}
typedef struct {
  int answer, focus, blur, down, drag, up, wheel, text, drop, resize;
  float w, h, x, y, scale;
  uint32_t win; // 收到 resize 时内核停在哪个窗口
  uint32_t button;
  char key[16];
} SurfLog;
static void us_resize(void *ud, float w, float h, float s) { SurfLog *l = ud; l->resize++, l->w = w, l->h = h, l->scale = s, l->win = core_win(); }
static int us_key(void *ud, const KKey *k) { SurfLog *l = ud; snprintf(l->key, sizeof l->key, "%s", k->name); return l->answer; }
static void us_text(void *ud, const char *s, uint32_t n) { ((SurfLog *)ud)->text += (int)n; }
static void us_focus(void *ud, bool on) { SurfLog *l = ud; if (on) l->focus++; else l->blur++; }
static void us_drop(void *ud) { ((SurfLog *)ud)->drop++; }
static bool us_wheel(void *ud, float x, float y, float dy, uint32_t m) { ((SurfLog *)ud)->wheel++; return true; }
static bool us_pointer(void *ud, uint32_t phase, uint32_t button, float x, float y, uint32_t m) {
  SurfLog *l = ud;
  if (phase == SURF_HOVER) return false;
  l->x = x, l->y = y, l->button = button;
  if (phase == SURF_DOWN) l->down++;
  else if (phase == SURF_DRAG) l->drag++;
  else l->up++;
  return button == 0;
}
static void surface(void) {
  static const KSurfaceOps OPS = {.resize = us_resize, .key = us_key, .text = us_text, .focus = us_focus, .drop = us_drop, .wheel = us_wheel, .pointer = us_pointer};
  enum { SURF = 2, FIELD = 3 };
  SurfLog l = {0};
  Fb f = {0};
  core_reset();
  KStyle pad10 = {.flags = 1u << S_BORDER, .pad = 10u * 0x01010101u}, field = {.h = 30};
  uint32_t a[13] = {1};
  memcpy(a + 1, &pad10, sizeof pad10);
  fb_op(&f, OP_DEFSTYLE, 13, a);
  a[0] = 2;
  memcpy(a + 1, &field, sizeof field);
  fb_op(&f, OP_DEFSTYLE, 13, a);
  FB_OP(&f, OP_CREATE, SURF, K_SURFACE, 1);
  FB_OP(&f, OP_CREATE, FIELD, K_INPUT, 2);
  FB_OP(&f, OP_INSERT, 1, SURF, 0);
  FB_OP(&f, OP_INSERT, 1, FIELD, 0);
  const char *e = fb_apply(&f);
  core_layout(400, 300);
  field_sync();
  Node *n = &g_nodes[SURF];
  bool wrong = core_surface_bind(FIELD, &OPS, &l), bound = core_surface_bind(SURF, &OPS, &l);
  ok("自绘表面：只有表面节点能绑，绑上就告诉扩展内容区多大（扣掉边框和内边距）",
     !e && !wrong && bound && l.resize == 1 && l.w == n->w - 22 && l.h == n->h - 22 && n->h > 200);
  core_layout(500, 300);
  field_sync();
  field_sync();
  ok("自绘表面：尺寸变了通知一次，没变不重复通知", l.resize == 2 && l.w == n->w - 22);

  uint32_t id = 0;
  bool nl = false;
  int act = core_pointer_down(n->x + 31, n->y + 41, &id, &nl);
  ok("自绘表面：点中就拿到键盘焦点，坐标以内容区左上角为原点",
     act == DOWN_SURFACE && id == SURF && g_surface == SURF && l.focus == 1 && l.down == 1 && l.x == 20 && l.y == 30 && ev_last[0] == EV_SURFACE && ev_last[2] == 1);
  core_pointer_move(n->x - 9, n->y + 41, &nl);
  float dragged = l.x;
  core_pointer_up(n->x - 9, n->y + 41);
  ok("自绘表面：按住拖到外面照样收到移动和松开", l.drag == 1 && dragged == -20 && l.up == 1 && !core_dragging());

  l.answer = SURF_KEY_EATEN;
  ev_n = 0;
  bool eaten = core_key("Tab", 0) && !strcmp(l.key, "Tab") && ev_n == 0 && !g_field;
  l.answer = SURF_KEY_APP;
  bool app = core_key("b", KMOD_CTRL) && ev_n == 1 && ev_last[0] == EV_KEY && ev_last[1] == SURF && !strcmp(ev_text, "b");
  l.answer = SURF_KEY_TEXT;
  ev_n = 0;
  bool typed = !core_key("a", 0) && ev_n == 0;
  core_surface_text("中", 3);
  ok("自绘表面：按键三种答复——吃掉（Tab 也不跳焦点）、还给应用、交给输入法", eaten && app && typed && l.text == 3);
  ok("自绘表面：滚轮归它，右键它不要就放行", core_wheel(n->x + 50, n->y + 50, 10) && l.wheel == 1 && !core_context(n->x + 50, n->y + 50) && l.button == 1);

  field_enter(FIELD);
  bool to_field = g_field == FIELD && !g_surface && l.blur == 1;
  core_surface_focus(SURF);
  ok("自绘表面：键盘只有一个主人，和输入框互相让出", to_field && !g_field && g_surface == SURF && !ed_visible && l.focus == 2);

  AxItem *ax = NULL;
  uint32_t axn = core_ax_collect(&ax);
  bool silent = axn == 1 && ax[0].id == FIELD;
  core_ax_free(ax, axn);
  FB_OP(&f, OP_ARIA, SURF, AX_AUTO);
  fb_s(&f, "终端 1");
  e = fb_apply(&f);
  axn = core_ax_collect(&ax);
  bool named = !e && axn == 2 && ax[0].id == SURF && ax[0].role == AX_INPUT && ax[0].focused && ax[0].multi && !strcmp(ax[0].label, "终端 1");
  core_ax_free(ax, axn);
  field_enter(FIELD);
  bool press = core_ax_press(SURF) && g_surface == SURF && !g_field;
  l.focus = 2;
  l.blur = 1;
  ok("自绘表面：有标签才报给读屏，角色是多行文本框；读屏激活它就拿到键盘", silent && named && press);

  KDamage d;
  core_take_damage(500, 300, &d);
  core_surface_damage(SURF, (float[4]){0, 0, 8, 16});
  bool part = core_take_damage(500, 300, &d) && !d.full && d.count == 1 && d.rects[0][2] < 16 && d.rects[0][3] < 24 && fabsf(d.rects[0][0] - (n->x + 11)) <= 3;
  ok("自绘表面：只重画说的那一小块", part);

  FB_OP(&f, OP_STYLE, SURF, 1 | NF_HIDE << 16);
  e = fb_apply(&f);
  core_layout(500, 300);
  field_sync();
  bool hidden_ok = !e && !g_surface && l.blur == 2;
  FB_OP(&f, OP_REMOVE, SURF);
  e = fb_apply(&f);
  ev_n = 0;
  core_surface_focus(SURF);
  core_surface_text("x", 1);
  ok("自绘表面：藏起来自动交出焦点；删掉只通知一次，之后不再有任何回调", hidden_ok && !e && l.drop == 1 && !g_surface && l.text == 3 && ev_n == 0 && !core_surface_bind(SURF, &OPS, &l));
  core_reset();
}
static void table(void) {
  ok("2 万行被接受", !scene_table());
  core_layout(640, 480);
  int blank = 0, wrong = 0;
  for (int i = 0; i <= 120; i++) {
    core_scroll(SC_LIST, i * 260.f);
    core_layout(640, 480);
    blank += core_blank(SC_LIST);
    wrong += scene_wrong_rows();
  }
  ok("滚 120 步：白 0 行、错位 0 行、单元格样式全对", !blank && !wrong);
  uint32_t n = g_live, l;
  ok("只建了视口那么多行的节点", n < 3 + SC_SLOTS * 5 + 1);
  uint32_t hit = core_hit(30, 20 + 26 * 3, &l), row = 0;
  ok("点中的是第几行说得对", hit && core_row(hit, &row) == SC_LIST && row == g_nodes[SC_LIST].vl->first + 3);
  ev_n = 0;
  bool rctx = core_context(30, 20 + 26 * 3);
  ok("右键表格某一行：准确上报 EV_ROW_CTX 与行号", rctx && ev_n == 1 && ev_last[0] == EV_ROW_CTX && ev_last[1] == SC_LIST && ev_last[2] == g_nodes[SC_LIST].vl->first + 3);
  Fb f = {0};
  FB_OP(&f, OP_VLIST, SC_LIST, 30000, 26);
  FB_OP(&f, OP_ROWS, SC_LIST, 29999, 1, 4);
  fb_w(&f, 0);
  for (int i = 0; i < 4; i++) fb_s(&f, "尾"), fb_w(&f, 0);
  FB_OP(&f, OP_SCROLL, SC_LIST, sc_f(1e9f));
  const char *e = fb_apply(&f);
  core_layout(640, 480);
  VList *v = g_nodes[SC_LIST].vl;
  ok("追加到 3 万行并滚到底，最后一行看得见", !e && v->first + v->count == 30000 && !strcmp(g_nodes[SC_BASE + 29999 % v->nslot * 5 + 1].text, "尾"));
  FB_OP(&f, OP_VLIST, SC_LIST, 3, 26);
  e = fb_apply(&f);
  core_layout(640, 480);
  ok("缩到 3 行：滚动位置归零，多余的行收走", !e && v->scroll == 0 && v->count == 3 && core_blank(SC_LIST) == 0);
  core_reset();
}

static bool aligned_all(float s) {
  for (uint32_t i = 1; i < g_cap; i++) {
    if (!g_nodes[i].used || (g_nodes[i].flags & NF_HIDE)) continue;
    uint32_t p = i;
    while (g_nodes[p].parent) p = g_nodes[p].parent;
    if (p != 1) continue;
    float x = g_nodes[i].x * s, y = g_nodes[i].y * s, w = g_nodes[i].w * s, h = g_nodes[i].h * s;
    if (fabsf(x - roundf(x)) > .025f || fabsf(y - roundf(y)) > .025f || fabsf(w - roundf(w)) > .025f || fabsf(h - roundf(h)) > .025f) return false;
  }
  return true;
}

// 0~1 的 size 是占比：窗口变大小两栏一起变，嵌套几层都要在一次布局里算准，拖过之后仍是占比
static void split_ratio(void) {
  core_reset();
  Fb f = {0};
  sc_style(&f, 1, 0, 0, 0, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 3, S_GROW, 0, 0, 0, 0, 0, SC_INK);
  sc_style(&f, 4, 0, 1, 0, 0, 0, SC_INK, SC_INK);
  sc_style(&f, 5, S_ROW | S_GROW, 0, 0, 0, 0, 0, SC_INK);
  // 第 i 层：分栏 10i，左 10i+1，分隔条 10i+2，右 10i+3；下一层放在右栏里
  for (uint32_t i = 1, up = 1; i <= 5; up = 10 * i++ + 3) {
    sc_node(&f, 10 * i, K_SPLIT, 5, up, NULL);
    FB_OP(&f, OP_SPLIT, 10 * i, sc_f(i == 1 ? .25f : .5f), sc_f(20), sc_f(20));
    sc_node(&f, 10 * i + 1, K_BOX, 1, 10 * i, NULL);
    sc_node(&f, 10 * i + 2, K_BOX, 4, 10 * i, NULL);
    sc_node(&f, 10 * i + 3, K_BOX, i == 5 ? 3 : 5, 10 * i, NULL);
  }
  const char *e = fb_apply(&f);
  ok(e ? e : "嵌套五层的占比分栏被接受", !e);
  bool fits = true;
  for (int k = 0; k < 3; k++) {
    float w = k == 0 ? 1601.f : k == 1 ? 1201.f : 1601.f, left = w;
    core_layout(w, 300);
    for (uint32_t i = 1; i <= 5; i++) {
      float want = roundf((left - 1.f) * (i == 1 ? .25f : .5f));
      if (fabsf(g_nodes[10 * i + 1].w - want) > 1.f) fits = false;
      left -= 1.f + g_nodes[10 * i + 1].w;
    }
  }
  ok("占比分栏：嵌套五层，窗口缩小再放大，每一层都一次算准", fits);
  uint32_t hit = 0;
  bool nl = false;
  core_pointer_down(g_nodes[12].x, 100, &hit, &nl);
  core_pointer_move(g_nodes[12].x + 400.f, 100, &nl);
  bool told = ev_last[0] == EV_SPLIT && ev_last[1] == 10;
  core_pointer_up(g_nodes[12].x + 400.f, 100);
  core_layout(1601, 300);
  float dragged = g_nodes[11].w;
  core_layout(801, 300);
  ok("占比分栏：拖到一半之后报的还是占比，窗口缩一半它也缩一半", told && fabsf(dragged - 800.f) < 1.5f && fabsf(g_nodes[11].w - 400.f) < 1.5f);
}
static void m2_primitives(void) {
  core_reset();
  ok("M2 综合交互场景被接受", !scene_m2());
  core_layout(640, 320);

  // 1. Split 布局、双向夹紧、热区光标与主线程拖拽
  ok("Split 初始按 240 px 分配左栏，右栏自动填满剩余宽度", fabsf(g_nodes[SC_M2_LEFT].w - 240.f) < .5f && fabsf(g_nodes[SC_M2_BAR].w - 5.f) < .5f && fabsf(g_nodes[SC_M2_RIGHT].w - (640 - 16 - 240 - 5)) < 1.f);
  float bx = g_nodes[SC_M2_BAR].x + 2.f, by = g_nodes[SC_M2_BAR].y + 40.f;
  ok("鼠标在分隔条及 ±3 px 扩宽热区显示左右拖拽光标", core_cursor(bx, by) == CUR_COL_RESIZE && core_cursor(g_nodes[SC_M2_BAR].x - 3.f, by) == CUR_COL_RESIZE);
  uint32_t hit_id = 0;
  bool nl = false;
  ev_n = 0;
  float x0 = g_nodes[SC_M2_BAR].x - 2.f;
  int act = core_pointer_down(x0, by, &hit_id, &nl);
  ok("按下分隔条热区进入 C 端拖拽状态", act == DOWN_DRAG && hit_id == SC_M2_SPLIT && core_dragging());
  core_pointer_move(x0 + 80.f, by, &nl);
  core_layout(640, 320);
  ok("向右拖 80 px：左栏同步变宽为 320 px 并向 JS 发 EV_SPLIT", nl && fabsf(g_nodes[SC_M2_LEFT].w - 320.f) < 1.f && ev_last[0] == EV_SPLIT && ev_last[1] == SC_M2_SPLIT);
  core_pointer_move(10.f, by, &nl); // 拖过最小下限
  core_layout(640, 320);
  ok("向左猛拖越界：被 min_a=140 严密夹紧", fabsf(g_nodes[SC_M2_LEFT].w - 140.f) < 1.f);
  core_pointer_move(630.f, by, &nl); // 拖过最大上限
  core_layout(640, 320);
  ok("向右猛拖越界：保留右栏至少 min_b=160", fabsf(g_nodes[SC_M2_RIGHT].w - 160.f) < 1.f);
  core_pointer_up(630.f, by);
  ok("松开鼠标后退出拖拽态", !core_dragging());

  // 窗口缩小时自动夹紧，以及 100% / 125% / 150% DPI 整像素对齐
  static const float zooms[] = {1.f, 1.25f, 1.5f};
  for (int i = 0; i < 3; i++) {
    char msg[96];
    core_scale(zooms[i]);
    core_layout(520, 320);
    snprintf(msg, sizeof msg, "M2 全原语在 %.0f%% 缩放下坐标与宽高全部严格对齐物理整像素", zooms[i] * 100);
    ok(msg, aligned_all(zooms[i]) && g_nodes[SC_M2_RIGHT].w >= 159.f);
  }
  core_scale(2.f);
  core_layout(640, 320);

  // 2. ScrollView 不压缩子项、滚轮滚动与滚动条拖拽/点击轨道跳转
  Node *sv = &g_nodes[SC_M2_SCROLL];
  ok("ScrollView 内部 24 个子项不被压缩，总内容高度 > 视口 2 倍", g_nodes[SC_M2_ITEM0].h == 28 && sv->sc->content_h > sv->h * 2);
  float all = 0, vh = 0, sc = 0, th[4] = {0}, sbox[4] = {0}, sclip[4] = {0};
  core_box(SC_M2_SCROLL, sbox, sclip);
  ok("ScrollView 自动算出右侧可拖拽滚动条几何", core_bar_geom(SC_M2_SCROLL, &all, &vh, &sc, th, NULL) && th[3] >= 24.f && sc == 0);
  ev_n = 0;
  bool wh = core_wheel(sbox[0] + 30.f, sbox[1] + 40.f, 120.f);
  ok("滚轮滚动 ScrollView：偏移准确增加 120 px 并上报 EV_SCROLL", wh && fabsf(core_scroll_pos(SC_M2_SCROLL) - 120.f) < .5f && ev_last[0] == EV_SCROLL);
  // 点击轨道底部空白处直接跳转，再往上拖滑块
  float bar_x = sbox[0] + sbox[2] - 4.f;
  act = core_pointer_down(bar_x, sbox[1] + sbox[3] - 6.f, &hit_id, &nl);
  ok("点击 ScrollView 滚动条轨道底部：滑块直接跳到底部并进入拖拽", act == DOWN_DRAG && hit_id == SC_M2_SCROLL && core_scroll_pos(SC_M2_SCROLL) > all - vh - 20.f);
  core_pointer_move(bar_x, sbox[1] + 10.f, &nl);
  core_pointer_up(bar_x, sbox[1] + 10.f);
  ok("按住滑块拖回顶部：偏移归零", core_scroll_pos(SC_M2_SCROLL) < 1.f);

  // 嵌套 ScrollView 滚轮冒泡测试（挂到外层 ScrollView 顶部可见区）
  Fb nf = {0};
  sc_style(&nf, 30, 1u << S_BORDER, 0, 80, 4, 4, SC_WHITE, SC_INK);
  FB_OP(&nf, OP_CREATE, 490, K_SCROLL, 30);
  FB_OP(&nf, OP_INSERT, SC_M2_SCROLL, 490, SC_M2_ITEM0);
  for (int i = 0; i < 6; i++) sc_node(&nf, 491 + i, K_TEXT, 11, 490, "内层子项");
  fb_apply(&nf);
  core_layout(640, 320);
  float ibox[4], iclip[4];
  core_box(490, ibox, iclip);
  core_wheel(ibox[0] + 10.f, ibox[1] + 10.f, 50.f);
  bool inner_first = core_scroll_pos(490) > 0 && core_scroll_pos(SC_M2_SCROLL) == 0;
  core_wheel(ibox[0] + 10.f, ibox[1] + 10.f, 5000.f); // 把内层滚到底
  core_wheel(ibox[0] + 10.f, ibox[1] + 10.f, 60.f);   // 再滚一下：自动冒泡滚外层
  ok("嵌套 ScrollView：先滚内层，内层到底后自动向外层冒泡滚动", inner_first && core_scroll_pos(SC_M2_SCROLL) >= 59.f);

  // 3. Input 占位符、多行与 UTF-8 密码掩码
  ok("Input 占位提示语写入成功", g_nodes[SC_M2_IN_HINT].hlen > 0 && !strcmp(g_nodes[SC_M2_IN_HINT].hint, "请输入关键字…"));
  uint32_t mlen = 0;
  char *masked = core_mask_alloc("密a🚀", (uint32_t)strlen("密a🚀"), "•", &mlen);
  ok("密码掩码按 UTF-8 真实码点数（而非字节数）生成圆点", !strcmp(masked, "•••") && mlen == 9);
  free(masked);
  ok("多行 Input 允许多行折行且默认高于单行框", !core_single(&g_nodes[SC_M2_IN_MULTI]) && is_multi_input(&g_nodes[SC_M2_IN_MULTI]) && !is_multi_input(&g_nodes[SC_M2_IN_PASS]));

  // 4. 悬停样式（OP_HOVER）零延迟切换 + 子节点移动不抖动 EV_ENTER/EV_LEAVE + 右键冒泡
  float cbox[4], cclip[4], tbox[4], tclip[4];
  core_box(SC_M2_CARD, cbox, cclip);
  core_box(SC_M2_CARD_TXT, tbox, tclip);
  ev_n = 0;
  core_pointer_move(cbox[0] + 2.f, cbox[1] + 2.f, &nl);
  bool entered_once = ev_n == 1 && ev_last[0] == EV_ENTER && ev_last[1] == SC_M2_CARD && active_sid(&g_nodes[SC_M2_CARD]) == 9;
  core_pointer_move(tbox[0] + 4.f, tbox[1] + 4.f, &nl); // 从父卡片移入内部子文字
  bool no_jitter = ev_n == 1 && active_sid(&g_nodes[SC_M2_CARD]) == 9;
  core_pointer_leave();
  bool left_clean = ev_n == 2 && ev_last[0] == EV_LEAVE && ev_last[1] == SC_M2_CARD && active_sid(&g_nodes[SC_M2_CARD]) == 8;
  ok("悬停：进卡片秒切 hover_sid 并触发 1 次 EV_ENTER，移入子文字零抖动，移出恢复原样式并触发 EV_LEAVE", entered_once && no_jitter && left_clean);

  ev_n = 0;
  bool ctx_ok = core_context(tbox[0] + 4.f, tbox[1] + 4.f);
  ok("在子文字上点右键：准确向父卡片冒泡触发 EV_CONTEXT 并携带坐标", ctx_ok && ev_n == 1 && ev_last[0] == EV_CONTEXT && ev_last[1] == SC_M2_CARD && strchr(ev_text, ',') != NULL);
  core_reset();
}

// ---------- Windows 的 node 垫片解析：纯逻辑，用假的文件系统和假的"运行一下" ----------
static const char *const *fs_files;
static const char *fs_answer;
static char fs_ran[512];
static bool fs_exists(const wchar_t *p) {
  char u[512];
  wcstombs(u, p, sizeof u);
  for (const char *const *f = fs_files; *f; f++)
    if (!strcasecmp(*f, u)) return true;
  return false;
}
static bool fs_run(const wchar_t *cmd, wchar_t *out, size_t cap) {
  wcstombs(fs_ran, cmd, sizeof fs_ran);
  if (!fs_answer) return false;
  mbstowcs(out, fs_answer, cap);
  return true;
}
static bool resolves(const char *name, const char *const *files, const char *answer, const char *want) {
  wchar_t w[512], out[SHIM_MAX];
  char got[SHIM_MAX];
  fs_files = files;
  fs_answer = answer;
  fs_ran[0] = 0;
  mbstowcs(w, name, 512);
  bool r = shim_resolve(w, L"C:\\shims;C:\\Program Files\\nodejs", fs_exists, fs_run, out);
  if (!want) return !r;
  wcstombs(got, out, sizeof got);
  return r && !strcmp(got, want);
}
static void shims(void) {
  const char *real = "C:\\mise\\installs\\node\\24.9.0\\node.exe";
  ok("mise 的 node.cmd → 真实 node.exe", resolves("node", (const char *const[]){"C:\\shims\\node.cmd", real, NULL}, "C:\\mise\\installs\\node\\24.9.0\\node.exe\r\n", real));
  ok("确实是经 cmd.exe 问出来的", strstr(fs_ran, "cmd.exe /d /s /c \"\"C:\\shims\\node.cmd\" -p process.execPath\"") != NULL);
  ok("直接写 node.cmd 也一样", resolves("node.cmd", (const char *const[]){"C:\\shims\\node.cmd", real, NULL}, "C:\\mise\\installs\\node\\24.9.0\\node.exe\n", real));
  ok("给绝对路径的 .bat", resolves("C:\\shims\\node.bat", (const char *const[]){"C:\\shims\\node.bat", real, NULL}, "C:\\mise\\installs\\node\\24.9.0\\node.exe", real));
  ok("路径有空格的 node.exe（官方安装包）", resolves("node", (const char *const[]){"C:\\Program Files\\nodejs\\node.exe", NULL}, "C:\\Program Files\\nodejs\\node.exe\n", "C:\\Program Files\\nodejs\\node.exe"));
  ok(".exe 形式的垫片（volta、scoop）也会问出真身", resolves("node", (const char *const[]){"C:\\shims\\node.exe", real, NULL}, "C:\\mise\\installs\\node\\24.9.0\\node.exe\n", real));
  ok("绝对路径的 .exe 直接用，不多跑一次", resolves(real, (const char *const[]){real, NULL}, NULL, real) && !fs_ran[0]);
  ok("垫片打印了多余的行，取最后那个真实存在的路径", resolves("node", (const char *const[]){"C:\\shims\\node.cmd", real, NULL}, "mise 正在切换版本…\r\nC:\\mise\\installs\\node\\24.9.0\\node.exe\r\n\r\n", real));
  ok("垫片问不出结果：明确失败，不拿 .cmd 硬启动", resolves("node", (const char *const[]){"C:\\shims\\node.cmd", NULL}, NULL, NULL));
  ok("别的程序的 .cmd：明确失败", resolves("tsx", (const char *const[]){"C:\\shims\\tsx.cmd", NULL}, "x", NULL) && !fs_ran[0]);
  ok("找不到：明确失败", resolves("node", (const char *const[]){NULL}, NULL, NULL));
}
static void m3_svg_and_cmd(void) {
  core_reset();
  // 1. 协议非法参数拒收校验
  Fb badf = {0};
  sc_style(&badf, 1, 0, 0, 0, 0, 0, 0, SC_INK);
  sc_node(&badf, 10, K_BOX, 1, 1, NULL);
  sc_svg(&badf, 10, SVG_STROKE, 24, 24, 2.f, "M0 0L10 10");
  ok("给非 K_SVG 节点发 OP_SVG 被拒收", fb_apply(&badf) != NULL);
  sc_cmd(&badf, 0, CMD_CLIP_GET, 0, 0, "");
  ok("req_id 为 0 的 OP_CMD 被拒收", fb_apply(&badf) != NULL);
  sc_cmd(&badf, 1, 99, 0, 0, "");
  ok("未知命令号的 OP_CMD 被拒收", fb_apply(&badf) != NULL);
  sc_cmd(&badf, 2, CMD_MENU, 0x7fc00000u, 0, "a\t0\t菜单");
  ok("带 NaN 坐标的 CMD_MENU 被拒收", fb_apply(&badf) != NULL);

  // 2. W3C SVG Path（含椭圆弧 A、二次曲线 Q/T、紧贴负号/小数点压缩数字）与 <svg> 复合元素编译
  core_reset();
  ok("M3 矢量与长文字混排场景被接受", !scene_m3());
  core_layout(640, 320);
  Svg *sv1 = g_nodes[SC_M3_SVG_PATH].svg, *sv2 = g_nodes[SC_M3_SVG_DOC].svg;
  ok("W3C 椭圆弧与二次贝塞尔路径成功升阶为三次贝塞尔指令流", sv1 && sv1->ncmd >= 8 && sv1->vw == 24.f && sv1->vh == 24.f);
  ok("完整 <svg viewBox> 自动提取 32×32 视口并编译圆角矩形、圆与折线", sv2 && sv2->vw == 32.f && sv2->vh == 32.f && sv2->ncmd >= 12);
  Svg *compact = svg_compile("M10-5.5.25-1.5h4v-3c1-2 3-4 5-6s2 1 4 3z", 39, SVG_FILL | SVG_EVENODD, 16, 16, 0);
  ok("SVG 紧贴负号与双小数点压缩路径解析无误", compact && compact->ncmd == 6 && (compact->mode & SVG_EVENODD));
  svg_free(compact);

  // 3. K_SVG 默认 16×16 尺寸且 flexShrink=0 防挤压 + 100%/125%/150% DPI 物理整像素对齐
  ok("K_SVG 默认占 16×16 且在窄行长文字旁不被挤压变形", g_nodes[SC_M3_SVG_PATH].w == 16.f && g_nodes[SC_M3_SVG_PATH].h == 16.f && g_nodes[SC_M3_SVG_DOC].w == 24.f);
  static const float zooms[] = {1.f, 1.25f, 1.5f};
  bool all_dpi = true;
  for (int i = 0; i < 3; i++) {
    core_scale(zooms[i]);
    core_layout(360, 200);
    all_dpi &= aligned_all(zooms[i]);
  }
  core_scale(2.f);
  ok("K_SVG 在 100% / 125% / 150% 缩放下全部严格对齐物理整像素", all_dpi);

  // 4. OP_CMD 剪贴板读写 UTF-8 + Emoji 异步 EV_REPLY 往返
  ev_n = 0;
  Fb cf = {0};
  sc_cmd(&cf, 42, CMD_CLIP_SET, 0, 0, "curl -X POST '中文报文🚀'");
  sc_cmd(&cf, 43, CMD_CLIP_GET, 0, 0, "");
  const char *ce = fb_apply(&cf);
  ok("OP_CMD 剪贴板 UTF-8 读写往返并通过 EV_REPLY 准确回传", !ce && ev_n == 2 && ev_last[0] == EV_REPLY && ev_last[1] == 43 && ev_last[2] == 1 && !strcmp(ev_text, "curl -X POST '中文报文🚀'"));
  core_reset();
}

static void m4_accessibility(void) {
  core_reset();
  Fb badf = {0};
  sc_style(&badf, 1, 0, 0, 0, 0, 0, 0, SC_INK);
  sc_node(&badf, 10, K_BOX, 1, 1, NULL);
  FB_OP(&badf, OP_ARIA, 10, AX_MAX);
  fb_s(&badf, "越界角色");
  ok("role >= AX_MAX 的非法 OP_ARIA 被拒收", fb_apply(&badf) != NULL);
  FB_OP(&badf, OP_ARIA, 9999, AX_BUTTON);
  fb_s(&badf, "不存在节点");
  ok("指向不存在节点的 OP_ARIA 被拒收", fb_apply(&badf) != NULL);

  core_reset();
  ok("M4 统一无障碍场景被接受", !scene_m4());
  core_layout(640, 320);
  AxItem *ax = NULL;
  uint32_t n = core_ax_collect(&ax);
  ok("无障碍收集自动过滤纯装饰图标与 aria-hidden 子树，精确产出 4 个语义节点", n == 4);
  ok("可点击容器 <View @click> 自动合成子文字为单个 AX_BUTTON，不重复暴露内部文字",
     n >= 1 && ax[0].id == SC_M4_PILL && ax[0].role == AX_BUTTON && !strcmp(ax[0].label, "仅异常"));
  ok("带 aria-label 的静态 <Svg> 映射为 AX_IMAGE，可点击 <Svg @click> 映射为 AX_BUTTON",
     n >= 3 && ax[1].id == SC_M4_SVG_IMG && ax[1].role == AX_IMAGE && !strcmp(ax[1].label, "搜索图标") &&
     ax[2].id == SC_M4_SVG_BTN && ax[2].role == AX_BUTTON && !strcmp(ax[2].label, "关闭详情"));
  ok("密码输入框在无障碍树中携带显式标签与占位语，value 严格掩码为圆点绝不泄露明文",
     n >= 4 && ax[3].id == SC_M4_PASS && ax[3].role == AX_INPUT && ax[3].pass &&
     !strcmp(ax[3].label, "主密码") && !strcmp(ax[3].hint, "访问口令") && !strcmp(ax[3].value, "•" "•" "•"));
  core_ax_free(ax, n);

  ev_n = 0;
  bool p1 = core_ax_press(SC_M4_PILL);
  ok("core_ax_press 触发可点击容器的 EV_PRESS", p1 && ev_n == 1 && ev_last[0] == EV_PRESS && ev_last[1] == SC_M4_PILL);
  bool p2 = core_ax_press(SC_M4_PASS);
  ok("core_ax_press 触发输入框焦点切入 field_enter", p2 && g_field == SC_M4_PASS);
  ok("core_ax_press 拒绝执行被 aria-hidden 屏蔽节点的动作", !core_ax_press(SC_M4_GHOST_BTN));

  // 验证 Split 分栏器在无障碍树中的独立分隔条包围盒与双栏穿透
  core_reset();
  scene_m2();
  core_layout(640, 320);
  ax = NULL;
  n = core_ax_collect(&ax);
  bool found_split = false, found_left_in = false, found_right_txt = false;
  for (uint32_t i = 0; i < n; i++) {
    if (ax[i].id == SC_M2_SPLIT && ax[i].role == AX_SPLITTER) {
      found_split = fabsf(ax[i].x - (g_nodes[SC_M2_BAR].x - 4.f)) < 0.5f && fabsf(ax[i].w - 13.f) < 0.5f && !strcmp(ax[i].value, "240");
    }
    if (ax[i].id == SC_M2_IN_HINT && ax[i].role == AX_INPUT) found_left_in = true;
    if (ax[i].id == SC_M2_ITEM0 && ax[i].role == AX_TEXT) found_right_txt = true;
  }
  core_ax_free(ax, n);
  ok("Split 容器在无障碍树中定位到分隔条热区且不遮挡左右两栏子控件", found_split && found_left_in && found_right_txt);
  core_reset();
}

static void m5_mobile_touch_and_insets(void) {
  // 1. 灵动岛 / 刘海 / 底部手势条安全区内边距（零业务代码改动）+ 移动端 2.75x / 3.0x 整像素对齐
  core_reset();
  scene_m2();
  core_scale(3.0f);
  core_safe_insets(59.f, 0.f, 34.f, 0.f);
  core_layout(390, 844);
  uint32_t root_child = g_nodes[1].first;
  ok("移动端灵动岛/底部手势条安全区（59/0/34/0）自动作用于根容器，零业务代码改动避让顶底区域",
     root_child && fabsf(g_nodes[root_child].y - 59.f) < 0.5f && g_nodes[root_child].y + g_nodes[root_child].h <= 844.f - 34.f + 0.5f);
  bool dpi_3x = aligned_all(3.0f);
  core_scale(2.75f);
  core_layout(390, 844);
  bool dpi_275x = aligned_all(2.75f);
  ok("移动端 275% (Android QHD) 与 300% (iOS 3x Retina) 缩放下全树严格对齐物理整像素", dpi_275x && dpi_3x);
  core_safe_insets(0.f, 0.f, 0.f, 0.f);
  core_scale(2.0f);
  core_layout(640, 320);

  // 2. 触屏 ±12 DIP 宽热区拖拽 Split 分栏条
  float bar_right_edge = g_nodes[SC_M2_BAR].x + g_nodes[SC_M2_BAR].w;
  uint32_t tid = 0;
  bool nl = false;
  uint64_t t0 = 1000000000ull;
  int tact = core_touch_down(bar_right_edge + 10.f, g_nodes[SC_M2_BAR].y + 30.f, t0, &tid);
  core_touch_move(bar_right_edge + 70.f, g_nodes[SC_M2_BAR].y + 30.f, t0 + 16000000ull, &nl);
  core_layout(640, 320);
  core_touch_up(bar_right_edge + 70.f, g_nodes[SC_M2_BAR].y + 30.f, t0 + 32000000ull);
  ok("触屏手指在分隔条外 +10 DIP 宽热区即可精准抓住并拖动 Split 分栏",
     tact == DOWN_DRAG && tid == SC_M2_SPLIT && fabsf(g_nodes[SC_M2_LEFT].w - 300.f) < 1.5f);

  // 3. 触屏轻点 vs 滑动防误触 + 嵌套 ScrollView 触屏冒泡
  Fb nf = {0};
  sc_style(&nf, 30, 1u << S_BORDER, 0, 80, 4, 4, SC_WHITE, SC_INK);
  FB_OP(&nf, OP_CREATE, 490, K_SCROLL, 30);
  FB_OP(&nf, OP_INSERT, SC_M2_SCROLL, 490, SC_M2_ITEM0);
  for (int i = 0; i < 6; i++) sc_node(&nf, 491 + i, K_TEXT, 11, 490, "触屏内层项");
  sc_style(&nf, 31, 0, 120, 32, 4, 0, 0x2563ebff, SC_WHITE);
  FB_OP(&nf, OP_CREATE, 498, K_BUTTON, 31 | (NF_CLICK << 16));
  FB_OP(&nf, OP_INSERT, SC_M2_SCROLL, 498, SC_M2_ITEM0);
  sc_text(&nf, 498, "列表内按钮");
  fb_apply(&nf);
  core_layout(640, 320);

  float bbox[4], bclip[4];
  core_box(498, bbox, bclip);
  ev_n = 0;
  core_touch_down(bbox[0] + 20.f, bbox[1] + 10.f, t0, NULL);
  core_touch_move(bbox[0] + 20.f, bbox[1] - 38.f, t0 + 80000000ull, &nl);
  core_touch_up(bbox[0] + 20.f, bbox[1] - 38.f, t0 + 260000000ull);
  bool pan_no_false_click = core_scroll_pos(SC_M2_SCROLL) >= 39.f && ev_last[0] != EV_PRESS;
  core_scroll(SC_M2_SCROLL, 0.f);
  core_layout(640, 320);
  core_box(498, bbox, bclip);
  ev_n = 0;
  core_touch_down(bbox[0] + 20.f, bbox[1] + 10.f, t0, NULL);
  core_touch_move(bbox[0] + 22.f, bbox[1] + 12.f, t0 + 16000000ull, &nl);
  core_touch_up(bbox[0] + 22.f, bbox[1] + 12.f, t0 + 32000000ull);
  bool tap_clicks = ev_n == 1 && ev_last[0] == EV_PRESS && ev_last[1] == 498;
  ok("触屏 8 DIP 阈值分流：手指划过按钮转入跟手滚动零误触，原位轻点精准触发 EV_PRESS", pan_no_false_click && tap_clicks);

  float ibox[4], iclip[4];
  core_box(490, ibox, iclip);
  core_touch_down(ibox[0] + 15.f, ibox[1] + 60.f, t0, NULL);
  core_touch_move(ibox[0] + 15.f, ibox[1] + 12.f, t0 + 20000000ull, &nl);
  bool inner_scrolled = core_scroll_pos(490) > 30.f && core_scroll_pos(SC_M2_SCROLL) < 1.f;
  core_touch_move(ibox[0] + 15.f, ibox[1] - 240.f, t0 + 60000000ull, &nl);
  core_touch_cancel();
  ok("嵌套 ScrollView 触屏跟手冒泡：先滚内层，触底后无缝带动外层容器继续滚动", inner_scrolled && core_scroll_pos(SC_M2_SCROLL) > 50.f);

  // 4. 2 万行虚拟表 60Hz vs 120Hz 帧率无关指数衰减惯性物理 + 0 白屏 + 滑行中途轻点急停防误触
  core_reset();
  scene_table();
  core_layout(390, 844);
  float dist_hz[2] = {0.f, 0.f};
  int blanks = 0;
  for (int m = 0; m < 2; m++) {
    uint64_t dt_ns = m == 0 ? 16666667ull : 8333333ull;
    core_scroll(SC_LIST, 0.f);
    core_layout(390, 844);
    uint64_t ts = 2000000000ull;
    core_touch_down(180.f, 500.f, ts, NULL);
    for (int k = 1; k <= 6; k++) {
      uint64_t tk = ts + (uint64_t)k * 8333333ull;
      core_touch_move(180.f, 500.f - (float)k * 20.f, tk, &nl);
      core_layout(390, 844);
    }
    uint64_t tup = ts + 6ull * 8333333ull;
    bool fl = core_touch_up(180.f, 380.f, tup);
    for (int step = 1; fl && step < 400; step++) {
      fl = core_fling_tick(tup + (uint64_t)step * dt_ns);
      core_layout(390, 844);
      blanks += core_blank(SC_LIST);
    }
    dist_hz[m] = core_scroll_pos(SC_LIST);
  }
  ok("2 万行表惯性滑行 0 白屏，且 60Hz 与 120Hz 帧率无关指数积分终点误差 < 1 DIP",
     blanks == 0 && dist_hz[1] > 500.f && fabsf(dist_hz[0] - dist_hz[1]) < 1.0f);

  core_scroll(SC_LIST, 0.f);
  core_layout(390, 844);
  uint64_t ts = 5000000000ull;
  core_touch_down(180.f, 500.f, ts, NULL);
  for (int k = 1; k <= 5; k++) core_touch_move(180.f, 500.f - (float)k * 25.f, ts + (uint64_t)k * 8000000ull, &nl);
  bool fl = core_touch_up(180.f, 375.f, ts + 40000000ull);
  core_fling_tick(ts + 56000000ull);
  core_layout(390, 844);
  ev_n = 0;
  core_touch_down(180.f, 300.f, ts + 64000000ull, NULL);
  bool caught = !core_flinging();
  core_touch_up(180.f, 300.f, ts + 80000000ull);
  ok("惯性滑行中途手指轻触：立即急停（Catch-to-Stop）且绝不误触底下的数据行点击事件", fl && caught && ev_n == 0);

  // 5. EV_VIEWPORT 跨平台视口/缩放/安全区变化单点上报与 Split 横纵方向动态切换交叉轴归位
  core_reset();
  scene_m2();
  ev_n = 0;
  core_scale(3.0f);
  core_safe_insets(59.f, 0.f, 34.f, 0.f);
  core_layout(390, 844);
  bool vp_initial = ev_n == 1 && ev_last[0] == EV_VIEWPORT && ev_last[1] == 1 && !strcmp(ev_text, "390.0,844.0,3.00,59.0,0.0,34.0,0.0");
  ev_n = 0;
  core_layout(390, 844);
  bool vp_dedup = ev_n == 0;
  core_layout(844, 390);
  bool vp_rotate = ev_n == 1 && ev_last[0] == EV_VIEWPORT && !strcmp(ev_text, "844.0,390.0,3.00,59.0,0.0,34.0,0.0");
  ok("EV_VIEWPORT 在视口尺寸、DPI 缩放或安全区变化时精准上报且未变化重排零重复发送", vp_initial && vp_dedup && vp_rotate);

  core_safe_insets(0.f, 0.f, 0.f, 0.f);
  core_scale(2.0f);
  core_layout(390, 844);
  Fb sf = {0};
  sc_style(&sf, 70, S_GROW, 0, 0, 0, 0, 0, SC_INK);
  sc_style(&sf, 71, 0, 0, 5, 0, 0, 0x94a3b8ffu, SC_INK);
  FB_OP(&sf, OP_STYLE, SC_M2_SPLIT, 70);
  FB_OP(&sf, OP_STYLE, SC_M2_BAR, 71);
  FB_OP(&sf, OP_SPLIT, SC_M2_SPLIT, sc_f(300.f), sc_f(120.f), sc_f(120.f));
  fb_apply(&sf);
  core_layout(390, 844);
  bool vert_ok = fabsf(g_nodes[SC_M2_LEFT].h - 300.f) < 1.f && g_nodes[SC_M2_LEFT].w >= 370.f;
  sc_style(&sf, 72, S_ROW | S_GROW, 0, 0, 0, 0, 0, SC_INK);
  sc_style(&sf, 73, 0, 5, 0, 0, 0, 0x94a3b8ffu, SC_INK);
  FB_OP(&sf, OP_STYLE, SC_M2_SPLIT, 72);
  FB_OP(&sf, OP_STYLE, SC_M2_BAR, 73);
  FB_OP(&sf, OP_SPLIT, SC_M2_SPLIT, sc_f(500.f), sc_f(140.f), sc_f(160.f));
  fb_apply(&sf);
  core_layout(960, 640);
  bool horiz_back_ok = fabsf(g_nodes[SC_M2_LEFT].w - 500.f) < 1.f && g_nodes[SC_M2_LEFT].h >= 600.f;
  ok("Split 在桌面横向与移动竖向间动态切换时交叉轴自动归位、零残留尺寸", vert_ok && horiz_back_ok);

  // 6. HTTP/1.1 原始响应流解析 + RFC 9112 chunked 分块传输解码与 CMD_HTTP 协议参数校验
  const char *wire = "HTTP/1.1 201 Created\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\nX-Trace: k1\r\n\r\n"
                     "a;ext=1\r\n跨端平\xE5\r\n7\r\n\x8F\xB0 🚀\r\n0\r\n\r\n";
  uint32_t w_status = 0;
  char *w_env = NULL;
  size_t w_len = 0;
  bool wire_ok = kuaw_http_parse_wire(wire, strlen(wire), &w_status, &w_env, &w_len) &&
                 w_status == 201 && w_env && strstr(w_env, "X-Trace: k1\n\n跨端平台 🚀") != NULL;
  free(w_env);
  char *bad_dec = NULL;
  size_t bad_n = 0;
  bool chk_reject = !kuaw_http_decode_chunked("99\r\nshort", 9, &bad_dec, &bad_n) &&
                    !kuaw_http_parse_wire("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n99\r\nshort", 56, &w_status, &bad_dec, &bad_n);
  Fb hf = {0};
  sc_cmd(&hf, 88, CMD_HTTP, 5000, 0, "GET /v1/health\n\n");
  bool hcmd_ok = !fb_apply(&hf) && cmd_last[0] == 88 && cmd_last[1] == CMD_HTTP && cmd_last[2] == 5000;
  ok("HTTP/1.1 响应头与 RFC 9112 chunked 跨块 UTF-8 解码（截断流严密拒收）及 CMD_HTTP 协议放行", wire_ok && chk_reject && hcmd_ok);

  // 7. 跨平台键盘焦点环、拼音预编辑回车保护、编程式 CMD_FOCUS 与快捷键/工作台导航派发
  core_reset();
  scene_m2();
  core_layout(640, 320);
  ev_n = 0;
  Fb ff = {0};
  sc_cmd(&ff, 91, CMD_FOCUS, SC_M2_IN_HINT, 0, "");
  bool focus_cmd_ok = !fb_apply(&ff) && g_field == SC_M2_IN_HINT && ev_last[0] == EV_REPLY && ev_last[1] == 91 && ev_last[2] == 1;
  ed_composing = true;
  ev_n = 0;
  bool ime_guards = !core_key("Enter", 0) && !core_key("Escape", 0) && !core_key("Tab", 0) && g_field == SC_M2_IN_HINT && ev_n == 0;
  ed_composing = false;
  type("查询词");
  ev_n = 0;
  bool enter_single = core_key("Enter", 0) && ev_n == 1 && ev_last[0] == EV_KEY && ev_last[1] == SC_M2_IN_HINT && !strcmp(ev_text, "Enter");
  bool native_clip_kept = !core_key("c", KMOD_PRIMARY | KMOD_META) && !core_key("v", KMOD_PRIMARY | KMOD_CTRL);
  ev_n = 0;
  bool chord_in_input = core_key("k", KMOD_PRIMARY | KMOD_META) && ev_n == 1 && ev_last[0] == EV_KEY && ev_last[1] == SC_M2_IN_HINT && (ev_last[2] & KMOD_PRIMARY) && !strcmp(ev_text, "k");
  bool tab_next = core_key("Tab", 0) && g_field == SC_M2_IN_PASS;
  bool tab_multi = core_key("Tab", 0) && g_field == SC_M2_IN_MULTI && !core_key("Enter", 0); // 多行输入框单按 Enter 留给原生换行
  ev_n = 0;
  bool esc_blurs = core_key("Escape", 0) && g_field == 0 && ev_n == 1 && ev_last[0] == EV_KEY && ev_last[1] == SC_M2_IN_MULTI && !strcmp(ev_text, "Escape");
  ev_n = 0;
  bool nav_unfocused = core_key("ArrowDown", 0) && ev_n == 1 && ev_last[0] == EV_KEY && ev_last[1] == 0 && !strcmp(ev_text, "ArrowDown");
  ok("core_key 与 CMD_FOCUS：编程式获焦、拼音组词期禁抢键、单/多行回车分流、原生复制粘贴放行与导航键派发全准确",
     focus_cmd_ok && ime_guards && enter_single && native_clip_kept && chord_in_input && tab_next && tab_multi && esc_blurs && nav_unfocused);

  // 8. S_TEXT_ALIGN 跨平台文本对齐位编码（不污染 KStyle 尺寸、单纯切对齐不触发重排）与 CMD_TITLE 动态窗口标题
  core_reset();
  Fb tf = {0};
  sc_style(&tf, 1, 0, 120, 28, 0, 0, SC_WHITE, SC_INK);
  sc_style(&tf, 2, (uint32_t)KTA_RIGHT << S_TEXT_ALIGN, 120, 28, 0, 0, SC_WHITE, SC_INK);
  sc_style(&tf, 3, (uint32_t)KTA_CENTER << S_TEXT_ALIGN, 120, 28, 0, 0, SC_WHITE, SC_INK);
  sc_style(&tf, 4, (uint32_t)KTA_LEFT << S_TEXT_ALIGN, 120, 28, 0, 0, SC_WHITE, SC_INK);
  sc_node(&tf, 10, K_TEXT, 1, 1, "1,280.50");
  sc_node(&tf, 11, K_BUTTON, 1, 1, "默认按钮");
  sc_node(&tf, 12, K_INPUT, 2, 1, "输入框恒靠左");
  fb_apply(&tf);
  core_layout(640, 320);
  bool def_align = text_align_of(&g_nodes[10], style_of(&g_nodes[10])) == KTA_LEFT &&
                   text_align_of(&g_nodes[11], style_of(&g_nodes[11])) == KTA_CENTER &&
                   text_align_of(&g_nodes[12], style_of(&g_nodes[12])) == KTA_LEFT;
  FB_OP(&tf, OP_STYLE, 10, 2);
  FB_OP(&tf, OP_STYLE, 11, 4);
  fb_apply(&tf);
  bool no_relayout = !core_layout(640, 320);
  bool switched_align = text_align_of(&g_nodes[10], style_of(&g_nodes[10])) == KTA_RIGHT &&
                        text_align_of(&g_nodes[11], style_of(&g_nodes[11])) == KTA_LEFT;
  FB_OP(&tf, OP_STYLE, 10, 3);
  fb_apply(&tf);
  bool center_align = !core_layout(640, 320) && text_align_of(&g_nodes[10], style_of(&g_nodes[10])) == KTA_CENTER;
  ok("S_TEXT_ALIGN 左/中/右编码准确、按钮支持显式覆盖且单纯切换文本对齐不触发 Yoga 重排",
     def_align && no_relayout && switched_align && center_align);

  ev_n = 0;
  title_text[0] = 0;
  Fb ttl = {0};
  sc_cmd(&ttl, 95, CMD_TITLE, 0, 0, "kuaw 跨端工作台 · 20,000 条报文");
  bool ttl_ok = !fb_apply(&ttl) && !strcmp(title_text, "kuaw 跨端工作台 · 20,000 条报文") &&
                ev_n == 1 && ev_last[0] == EV_REPLY && ev_last[1] == 95 && ev_last[2] == 1;
  ok("CMD_TITLE 动态更新 UTF-8 窗口标题并通过 EV_REPLY 回执", ttl_ok);
  core_reset();
}

static char g_ut_stream_acc[128];
static size_t g_ut_stream_len;
static int g_ut_stream_calls;
static void on_ut_stream_piece(const char *d, size_t n, void *u) {
  (void)u;
  if (g_ut_stream_len + n < sizeof g_ut_stream_acc) {
    memcpy(g_ut_stream_acc + g_ut_stream_len, d, n);
    g_ut_stream_len += n;
    g_ut_stream_acc[g_ut_stream_len] = 0;
  }
  g_ut_stream_calls++;
}

static void m6_float_drag_and_rect(void) {
  core_reset();
  scene_m2();
  core_layout(640, 320);
  float split_y0 = g_nodes[SC_M2_SPLIT].y, split_h0 = g_nodes[SC_M2_SPLIT].h;
  float bar_x = g_nodes[SC_M2_BAR].x + 2.f, bar_y = g_nodes[SC_M2_BAR].y + 40.f;

  // 1. CMD_RECT：返回经过父级 ScrollView 滚动修正后的真实屏幕包围盒；隐藏或不存在节点返回 seq=0
  core_scroll(SC_M2_SCROLL, 56.f);
  core_layout(640, 320);
  float expect_b[4] = {0}, expect_c[4] = {0};
  core_box(SC_M2_ITEM0 + 3, expect_b, expect_c);
  ev_n = 0;
  Fb rf = {0};
  sc_cmd(&rf, 101, CMD_RECT, SC_M2_ITEM0 + 3, 0, "");
  bool rect_ok = !fb_apply(&rf) && ev_n == 1 && ev_last[0] == EV_REPLY && ev_last[1] == 101 && ev_last[2] == 1;
  float rx = 0, ry = 0, rw = 0, rh = 0;
  rect_ok = rect_ok && sscanf(ev_text, "%f,%f,%f,%f", &rx, &ry, &rw, &rh) == 4 &&
            fabsf(rx - expect_b[0]) < 0.2f && fabsf(ry - expect_b[1]) < 0.2f && fabsf(rw - expect_b[2]) < 0.2f && fabsf(rh - expect_b[3]) < 0.2f;
  ev_n = 0;
  Fb rbad = {0};
  sc_cmd(&rbad, 102, CMD_RECT, 99999, 0, "");
  bool rect_bad_ok = !fb_apply(&rbad) && ev_n == 1 && ev_last[0] == EV_REPLY && ev_last[1] == 102 && ev_last[2] == 0;
  ok("CMD_RECT 准确回传滚动偏移修正后的节点视口包围盒，且非法/隐藏节点安全回执 seq=0", rect_ok && rect_bad_ok);

  // 2. NF_FLOAT 顶层浮动层：零常规流挤压、透明空白区点击穿透、卡片区精准命中且遮挡下方 Split 分隔条防误拖
  Fb fl = {0};
  sc_style(&fl, 80, 0, 0, 0, 0, 0, 0, SC_INK); // 透明全屏浮动承载层
  sc_style(&fl, 81, 0, 0, 20, 0, 0, 0, SC_INK); // top spacer
  sc_style(&fl, 82, S_ROW, 0, 0, 0, 0, 0, SC_INK);
  sc_style(&fl, 83, 0, bar_x - 30.f, 1, 0, 0, 0, SC_INK); // left spacer 让弹出卡恰好盖在 Split 分隔条正上方
  sc_style(&fl, 84, 1u << S_BORDER, 120, 90, 6, 0, SC_WHITE, SC_INK);
  FB_OP(&fl, OP_CREATE, 600, K_BOX, 80 | (NF_FLOAT << 16));
  FB_OP(&fl, OP_INSERT, 1, 600, 0);
  sc_node(&fl, 601, K_BOX, 81, 600, NULL);
  sc_node(&fl, 602, K_BOX, 82, 600, NULL);
  sc_node(&fl, 603, K_BOX, 83, 602, NULL);
  FB_OP(&fl, OP_CREATE, 604, K_BUTTON, 84 | (NF_CLICK << 16));
  FB_OP(&fl, OP_INSERT, 602, 604, 0);
  sc_text(&fl, 604, "浮动菜单项");
  const char *fe = fb_apply(&fl);
  core_layout(640, 320);
  bool zero_flow_shift = !fe && fabsf(g_nodes[SC_M2_SPLIT].y - split_y0) < 0.01f && fabsf(g_nodes[SC_M2_SPLIT].h - split_h0) < 0.01f &&
                         fabsf(g_nodes[600].w - 640.f) < 0.5f && fabsf(g_nodes[600].h - 320.f) < 0.5f;
  uint32_t hl = 0;
  bool hit_popup_over_split = core_hit(bar_x, bar_y, &hl) == 604 && core_cursor(bar_x, bar_y) == CUR_ARROW;
  uint32_t down_id = 0;
  bool nl = false;
  int d_act = core_pointer_down(bar_x, bar_y, &down_id, &nl);
  core_pointer_up(bar_x, bar_y);
  bool pass_through_outside = core_hit(g_nodes[SC_M2_IN_HINT].x + 10.f, g_nodes[SC_M2_IN_HINT].y + 8.f, &hl) == SC_M2_IN_HINT &&
                              core_cursor(bar_x, 260.f) == CUR_COL_RESIZE;
  ok("NF_FLOAT 顶层浮动层零常规流位移、卡片覆盖区阻断下方 Split 误拖且透明空白区无缝点击穿透", zero_flow_shift && hit_popup_over_split && d_act == DOWN_PRESS && down_id == 604 && pass_through_outside);

  // 3. NF_DRAG 可拖拽手柄：显示左右拖拽光标并连续上报 EV_DRAG (phase 0 -> 1 -> 2)
  Fb df = {0};
  sc_style(&df, 85, 0, 10, 28, 0, 0, 0x94a3b8ffu, SC_INK);
  FB_OP(&df, OP_CREATE, 610, K_BOX, 85 | (NF_DRAG << 16));
  FB_OP(&df, OP_INSERT, 602, 610, 0);
  fb_apply(&df);
  core_layout(640, 320);
  float gx = g_nodes[610].x + 4.f, gy = g_nodes[610].y + 10.f;
  bool drag_cur = core_cursor(gx, gy) == CUR_COL_RESIZE;
  ev_n = 0;
  int g_act = core_pointer_down(gx, gy, &down_id, &nl);
  bool p0_ok = g_act == DOWN_DRAG && down_id == 610 && ev_n == 1 && ev_last[0] == EV_DRAG && ev_last[1] == 610 && ev_last[2] == 0;
  core_pointer_move(gx + 42.f, gy, &nl);
  float dx = 0, dy = 0;
  bool p1_ok = ev_last[0] == EV_DRAG && ev_last[1] == 610 && ev_last[2] == 1 && sscanf(ev_text, "%f,%f", &dx, &dy) == 2 && fabsf(dx - 42.f) < 0.2f;
  core_pointer_up(gx + 42.f, gy);
  bool p2_ok = ev_last[0] == EV_DRAG && ev_last[1] == 610 && ev_last[2] == 2 && !core_dragging();
  ok("NF_DRAG 可拖拽手柄光标切换与 EV_DRAG 按下/移动/松开三阶段位移派发准确", drag_cur && p0_ok && p1_ok && p2_ok);

  // 3b. NF_LAZY：又能点又能拖
  Fb lz = {0};
  FB_OP(&lz, OP_STYLE, 610, 85 | ((NF_DRAG | NF_LAZY | NF_CLICK) << 16));
  fb_apply(&lz);
  ev_n = 0;
  int l_act = core_pointer_down(gx, gy, &down_id, &nl);
  core_pointer_move(gx + 4.f, gy, &nl);
  bool quiet = l_act == DOWN_PRESS && ev_n == 0 && core_dragging();
  core_pointer_up(gx + 4.f, gy);
  bool click_ok = ev_n == 1 && ev_last[0] == EV_PRESS && ev_last[1] == 610 && core_cursor(gx, gy) == CUR_ARROW;
  ev_n = 0;
  core_pointer_down(gx, gy, &down_id, &nl);
  core_pointer_move(gx + 4.f, gy + 4.f, &nl); // 斜着走 5.7，超过 5
  bool lz1 = ev_n == 2 && ev_last[0] == EV_DRAG && ev_last[2] == 1 && sscanf(ev_text, "%f,%f", &dx, &dy) == 2 && fabsf(dx - 4.f) < 0.2f && fabsf(dy - 4.f) < 0.2f;
  core_pointer_up(gx + 4.f, gy + 4.f);
  ok("NF_LAZY：没移过 5 像素就是点击，移过了才是拖，拖完不会再触发点击", quiet && click_ok && lz1 && ev_n == 3 && ev_last[0] == EV_DRAG && ev_last[2] == 2 && !core_dragging());
  ev_n = 0;
  core_pointer_down(gx, gy, &down_id, &nl);
  core_pointer_move(gx + 30.f, gy, &nl);
  bool esc = core_key("Escape", 0) && ev_last[0] == EV_DRAG && ev_last[2] == 3 && !core_dragging();
  uint32_t after_esc = ev_n;
  core_pointer_up(gx + 30.f, gy);
  esc = esc && ev_n == after_esc;
  core_pointer_down(gx, gy, &down_id, &nl);
  core_pointer_move(gx + 30.f, gy, &nl);
  core_pointer_up(-1e9f, -1e9f);
  bool lost = ev_last[0] == EV_DRAG && ev_last[2] == 3 && !core_dragging();
  core_pointer_down(gx, gy, &down_id, &nl);
  Fb rm = {0};
  FB_OP(&rm, OP_REMOVE, 610); // 按着的时候节点被删了
  fb_apply(&rm);
  ev_n = 0;
  core_pointer_move(gx + 30.f, gy, &nl);
  core_pointer_up(gx + 30.f, gy);
  ok("NF_LAZY：按 Esc、鼠标被系统收走都算取消，按着的节点没了就什么也不发", esc && lost && ev_n == 0 && !core_dragging());

  // 4. RFC 9112 增量流式 chunked 解码器（1 字节碎片喂入、终结块前即刻吐块、Trailer 闭合）与 Base64 编码
  g_ut_stream_len = 0;
  g_ut_stream_calls = 0;
  g_ut_stream_acc[0] = 0;
  const char *cstream = "6;id=1\r\n流" "\xE5\xBC\x8F\r\nb\r\n推送 🚀\r\n0\r\nX-End: ok\r\n\r\n";
  size_t cslen = strlen(cstream);
  KuawChunkDecoder dec;
  kuaw_http_chunk_init(&dec);
  bool feed_ok = true, early_emit = false;
  for (size_t i = 0; i < cslen; i++) {
    feed_ok = feed_ok && kuaw_http_chunk_feed(&dec, cstream + i, 1, on_ut_stream_piece, NULL);
    if (i == 13 && g_ut_stream_len == 6 && !memcmp(g_ut_stream_acc, "流式", 6) && !kuaw_http_chunk_done(&dec)) {
      early_emit = true;
    }
  }
  KuawChunkDecoder bad_dec;
  kuaw_http_chunk_init(&bad_dec);
  bool bad_rejected = !kuaw_http_chunk_feed(&bad_dec, "2\r\nokBAD\n", 9, NULL, NULL);
  char b64_0[8] = {0}, b64_1[8] = {0}, b64_2[8] = {0}, b64_3[12] = {0};
  const uint8_t raw_bin[3] = {0x00, 0xff, 0xa5};
  bool b64_ok = kuaw_base64_encode((const uint8_t *)"", 0, b64_0) == 0 && !strcmp(b64_0, "") &&
                kuaw_base64_encode((const uint8_t *)"f", 1, b64_1) == 4 && !strcmp(b64_1, "Zg==") &&
                kuaw_base64_encode((const uint8_t *)"fo", 2, b64_2) == 4 && !strcmp(b64_2, "Zm8=") &&
                kuaw_base64_encode(raw_bin, 3, b64_3) == 4 && !strcmp(b64_3, "AP+l");
  ok("RFC 9112 逐字节流式 chunked 状态机（终结块前零等待即刻吐块 + Trailer 闭合 + 坏块拒收）与 Base64 编码全准确",
     feed_ok && early_emit && kuaw_http_chunk_done(&dec) && !strcmp(g_ut_stream_acc, "流式推送 🚀") && g_ut_stream_calls == 17 && bad_rejected && b64_ok);

  // 5. CMD_HTTP_STREAM / CMD_HTTP_ABORT 协议透传、kuaw_http_abort 预中止登记与点击修饰键（Shift/Mod）随 EV_ROW/EV_PRESS 上报
  Fb hsf = {0};
  sc_cmd(&hsf, 201, CMD_HTTP_STREAM, 15000, 0, "GET /v1/events\naccept: text/event-stream\n\n");
  bool hs_cmd_ok = !fb_apply(&hsf) && cmd_last[0] == 201 && cmd_last[1] == CMD_HTTP_STREAM && cmd_last[2] == 15000;
  Fb haf = {0};
  sc_cmd(&haf, 202, CMD_HTTP_ABORT, 201, 0, "");
  bool ha_cmd_ok = !fb_apply(&haf) && cmd_last[0] == 202 && cmd_last[1] == CMD_HTTP_ABORT && cmd_last[2] == 201 && kuaw_http_abort(999991);

  core_reset();
  scene_table();
  core_layout(640, 480);
  uint32_t row_cell = core_hit(30.f, 20.f + 26.f * 2.f, &hl);
  ev_n = 0;
  core_set_mods(KMOD_SHIFT);
  core_press(row_cell);
  bool shift_row_ok = ev_n == 1 && ev_last[0] == EV_ROW && ev_last[1] == SC_LIST && ev_last[2] == 2 && atoi(ev_text) == KMOD_SHIFT;
  ev_n = 0;
  core_set_mods(0);
  core_press(row_cell);
  bool plain_row_ok = ev_n == 1 && ev_last[0] == EV_ROW && ev_text[0] == 0;
  ok("CMD_HTTP_STREAM / CMD_HTTP_ABORT 协议派发与表格行 Shift/Mod 点击修饰键透传准确",
     hs_cmd_ok && ha_cmd_ok && shift_row_ok && plain_row_ok);
  core_reset();
}

static void m7_image_and_modal(void) {
  core_reset();
  // 1. OP_IMAGE 协议校验：非 K_IMAGE 拒收、非法 fit 拒收、NaN 回退宽高拒收、K_IMAGE 叶子节点禁挂子节点
  Fb badf = {0};
  sc_style(&badf, 1, 0, 40, 20, 0, 0, SC_WHITE, SC_INK);
  sc_node(&badf, 10, K_BOX, 1, 1, NULL);
  sc_img(&badf, 10, IMG_FIT_CONTAIN, 0, 0, SC_TINY_PNG_URI);
  ok("给非 K_IMAGE 节点发 OP_IMAGE 被拒收", fb_apply(&badf) != NULL);
  sc_node(&badf, 11, K_IMAGE, 1, 1, NULL);
  sc_img(&badf, 11, 9, 0, 0, SC_TINY_PNG_URI);
  ok("fit > IMG_FIT_FILL 的非法 OP_IMAGE 被拒收", fb_apply(&badf) != NULL);
  sc_node(&badf, 12, K_IMAGE, 1, 1, NULL);
  FB_OP(&badf, OP_IMAGE, 12, IMG_FIT_CONTAIN, 0x7fc00000u, 0);
  fb_s(&badf, SC_TINY_PNG_URI);
  ok("带 NaN 回退尺寸的 OP_IMAGE 被拒收", fb_apply(&badf) != NULL);
  core_reset();
  sc_style(&badf, 1, 0, 40, 20, 0, 0, SC_WHITE, SC_INK);
  sc_node(&badf, 11, K_IMAGE, 1, 1, NULL);
  sc_node(&badf, 12, K_TEXT, 1, 11, "子节点");
  ok("往 K_IMAGE 叶子节点下挂子节点被拒收", fb_apply(&badf) != NULL);
  core_reset();

  // 2. 六大图像格式头部固有尺寸嗅探（PNG / GIF / JPEG / WebP VP8+VP8L+VP8X / BMP / ICO）
  uint16_t sw = 0, sh = 0;
  uint8_t *png_raw = NULL;
  uint32_t png_len = 0;
  bool b64_png_ok = kuaw_base64_decode(&SC_TINY_PNG_URI[22], strlen(&SC_TINY_PNG_URI[22]), &png_raw, &png_len);
  bool sniff_png = b64_png_ok && kuaw_image_sniff(png_raw, png_len, &sw, &sh) == IMG_FMT_PNG && sw == 4 && sh == 2;
  const uint8_t gif_hdr[10] = {'G', 'I', 'F', '8', '9', 'a', 16, 0, 9, 0};
  bool sniff_gif = kuaw_image_sniff(gif_hdr, sizeof gif_hdr, &sw, &sh) == IMG_FMT_GIF && sw == 16 && sh == 9;
  const uint8_t jpg_hdr[] = {
    0xff, 0xd8, 0xff, 0xe0, 0x00, 0x04, 0x12, 0x34,
    0xff, 0xc0, 0x00, 0x0b, 0x08, 0x00, 0xb4, 0x01, 0x40, 0x01, 0x01, 0x11, 0x00
  };
  bool sniff_jpg = kuaw_image_sniff(jpg_hdr, sizeof jpg_hdr, &sw, &sh) == IMG_FMT_JPEG && sw == 320 && sh == 180;
  const uint8_t webp_vp8[30] = {
    'R', 'I', 'F', 'F', 22, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', ' ',
    10, 0, 0, 0, 0, 0, 0, 0x9d, 0x01, 0x2a, 64, 0, 48, 0
  };
  uint32_t vp8l_bits = (127u) | (95u << 14);
  uint8_t webp_vp8l[25] = {'R', 'I', 'F', 'F', 17, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', 'L', 5, 0, 0, 0, 0x2f, 0, 0, 0, 0};
  webp_vp8l[21] = (uint8_t)(vp8l_bits & 0xffu);
  webp_vp8l[22] = (uint8_t)((vp8l_bits >> 8) & 0xffu);
  webp_vp8l[23] = (uint8_t)((vp8l_bits >> 16) & 0xffu);
  webp_vp8l[24] = (uint8_t)((vp8l_bits >> 24) & 0xffu);
  const uint8_t webp_vp8x[30] = {
    'R', 'I', 'F', 'F', 22, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', 'X',
    10, 0, 0, 0, 0, 0, 0, 0, 255, 0, 0, 143, 0, 0
  };
  bool sniff_webp = kuaw_image_sniff(webp_vp8, sizeof webp_vp8, &sw, &sh) == IMG_FMT_WEBP && sw == 64 && sh == 48 &&
                    kuaw_image_sniff(webp_vp8l, sizeof webp_vp8l, &sw, &sh) == IMG_FMT_WEBP && sw == 128 && sh == 96 &&
                    kuaw_image_sniff(webp_vp8x, sizeof webp_vp8x, &sw, &sh) == IMG_FMT_WEBP && sw == 256 && sh == 144;
  uint8_t bmp_hdr[26] = {'B', 'M'};
  bmp_hdr[14] = 40;
  bmp_hdr[18] = 40;
  int32_t neg_h = -30;
  memcpy(bmp_hdr + 22, &neg_h, 4);
  bool sniff_bmp = kuaw_image_sniff(bmp_hdr, sizeof bmp_hdr, &sw, &sh) == IMG_FMT_BMP && sw == 40 && sh == 30;
  uint8_t ico_hdr[22] = {0, 0, 1, 0, 1, 0, 0, 0};
  bool sniff_ico = kuaw_image_sniff(ico_hdr, sizeof ico_hdr, &sw, &sh) == IMG_FMT_ICO && sw == 256 && sh == 256;
  ok("纯 C11 图像头嗅探精准识别 PNG / GIF / JPEG / WebP(VP8·VP8L·VP8X) / BMP(含负高) / ICO 固有尺寸",
     sniff_png && sniff_gif && sniff_jpg && sniff_webp && sniff_bmp && sniff_ico);

  // 3. 本地文件路径加载 + Yoga 固有纵横比推导 + contain/cover/fill 绘制矩形与无障碍语义映射
  const char *tmp_png = "/tmp/kuaw-ut-m7-probe.png";
  FILE *fp = fopen(tmp_png, "wb");
  if (fp && png_raw) { fwrite(png_raw, 1, png_len, fp); fclose(fp); }
  free(png_raw);

  Fb imf = {0};
  sc_style(&imf, 1, 0, 0, 0, 8, 6, SC_WHITE, SC_INK);
  sc_style(&imf, 2, 0, 80, 0, 0, 0, 0, SC_INK);  // 定宽 80 -> 按 4:2 自动推导高 40
  sc_style(&imf, 3, 0, 0, 30, 0, 0, 0, SC_INK);  // 定高 30 -> 按 4:2 自动推导宽 60
  sc_style(&imf, 4, 0, 0, 0, 0, 0, 0, SC_INK);   // 宽高均未设 -> 固有像素 4×2
  FB_OP(&imf, OP_DEFSTYLE, 5, 0, 0, 0, 0, 0, sc_f(2.f), 0, 0, 13 << 16, 0, 0, 0); // max_w=2 -> 缩至 2×1
  sc_node(&imf, 20, K_BOX, 1, 1, NULL);
  sc_node(&imf, 21, K_IMAGE, 2, 20, NULL);
  sc_img(&imf, 21, IMG_FIT_CONTAIN, 0, 0, SC_TINY_PNG_URI);
  sc_aria(&imf, 21, AX_AUTO, "应用徽标");
  sc_node(&imf, 22, K_IMAGE, 3, 20, NULL);
  sc_img(&imf, 22, IMG_FIT_COVER, 0, 0, tmp_png); // 纯装饰图（无 aria-label）
  sc_node(&imf, 23, K_IMAGE, 4, 20, NULL);
  sc_img(&imf, 23, IMG_FIT_FILL, 0, 0, SC_TINY_PNG_URI);
  sc_node(&imf, 24, K_IMAGE, 5, 20, NULL);
  sc_img(&imf, 24, IMG_FIT_CONTAIN, 0, 0, SC_TINY_PNG_URI);
  const char *ime = fb_apply(&imf);
  remove(tmp_png);
  core_layout(400, 300);
  bool ratio_ok = !ime &&
                  fabsf(g_nodes[21].w - 80.f) < 0.1f && fabsf(g_nodes[21].h - 40.f) < 0.1f &&
                  g_nodes[22].img && g_nodes[22].img->fmt == IMG_FMT_PNG && g_nodes[22].img->size == png_len &&
                  fabsf(g_nodes[22].w - 60.f) < 0.1f && fabsf(g_nodes[22].h - 30.f) < 0.1f &&
                  fabsf(g_nodes[23].w - 4.f) < 0.1f && fabsf(g_nodes[23].h - 2.f) < 0.1f &&
                  fabsf(g_nodes[24].w - 2.f) < 0.1f && fabsf(g_nodes[24].h - 1.f) < 0.1f;
  float r_contain[4] = {0}, r_cover[4] = {0}, r_fill[4] = {0};
  core_image_fit_rect(IMG_FIT_CONTAIN, 100.f, 100.f, 200.f, 100.f, r_contain);
  core_image_fit_rect(IMG_FIT_COVER, 100.f, 100.f, 200.f, 100.f, r_cover);
  core_image_fit_rect(IMG_FIT_FILL, 100.f, 100.f, 200.f, 100.f, r_fill);
  bool fit_ok = fabsf(r_contain[0]) < 0.1f && fabsf(r_contain[1] - 25.f) < 0.1f && fabsf(r_contain[2] - 100.f) < 0.1f && fabsf(r_contain[3] - 50.f) < 0.1f &&
                fabsf(r_cover[0] - (-50.f)) < 0.1f && fabsf(r_cover[1]) < 0.1f && fabsf(r_cover[2] - 200.f) < 0.1f && fabsf(r_cover[3] - 100.f) < 0.1f &&
                fabsf(r_fill[2] - 100.f) < 0.1f && fabsf(r_fill[3] - 100.f) < 0.1f;
  AxItem *ax = NULL;
  uint32_t axn = core_ax_collect(&ax);
  bool img_ax_ok = axn == 1 && ax[0].id == 21 && ax[0].role == AX_IMAGE && !strcmp(ax[0].label, "应用徽标");
  core_ax_free(ax, axn);
  ok("K_IMAGE 本地文件与 Data URI 装载、Yoga 纵横比自动推导、contain/cover/fill 几何与读屏语义全准确", ratio_ok && fit_ok && img_ax_ok);

  // 4. CMD_MODAL 模态键盘焦点陷阱（Tab/Shift+Tab 严锁对话框内）与读屏树隔离（含模态内上层 NF_FLOAT 下拉浮层透出）
  core_reset();
  Fb mf = {0};
  sc_style(&mf, 1, S_GROW, 0, 0, 8, 6, SC_WHITE, SC_INK);
  sc_style(&mf, 2, 1u << S_BORDER, 180, 28, 4, 0, SC_WHITE, SC_INK);
  sc_style(&mf, 3, 0, 0, 0, 0, 0, 0x00000066u, SC_INK);
  sc_style(&mf, 4, 1u << S_BORDER | 8u << S_RADIUS, 320, 200, 12, 8, SC_WHITE, SC_INK);
  sc_node(&mf, 100, K_BOX, 1, 1, NULL);
  sc_node(&mf, 101, K_INPUT, 2, 100, "背景搜索框");
  sc_node(&mf, 102, K_BUTTON, 2 | (NF_CLICK << 16), 100, "背景清空按钮");
  // 挂载模态遮罩 + 模态对话框平面 (id=200 NF_FLOAT, 对话框卡片 id=201 含两个输入框 202 / 203)
  FB_OP(&mf, OP_CREATE, 199, K_BOX, 3 | (NF_FLOAT << 16));
  FB_OP(&mf, OP_INSERT, 1, 199, 0);
  sc_aria(&mf, 199, AX_NONE, "");
  FB_OP(&mf, OP_CREATE, 200, K_BOX, 3 | (NF_FLOAT << 16));
  FB_OP(&mf, OP_INSERT, 1, 200, 0);
  sc_node(&mf, 201, K_BOX, 4, 200, NULL);
  sc_node(&mf, 202, K_INPUT, 2, 201, "端点地址");
  sc_node(&mf, 203, K_INPUT, 2, 201, "请求头");
  sc_node(&mf, 204, K_BUTTON, 2 | (NF_CLICK << 16), 201, "确认提交");
  // 再在模态之后挂载一个顶层 NF_FLOAT 下拉菜单（如对话框内的 <Select> 弹层 id=300 -> 按钮 301）
  FB_OP(&mf, OP_CREATE, 300, K_BOX, 3 | (NF_FLOAT << 16));
  FB_OP(&mf, OP_INSERT, 1, 300, 0);
  sc_node(&mf, 301, K_BUTTON, 2 | (NF_CLICK << 16), 300, "POST 选项");
  fb_apply(&mf);
  core_layout(640, 480);

  field_enter(101); // 先让背景输入框获焦
  Fb lockf = {0};
  sc_cmd(&lockf, 301, CMD_MODAL, 201, 0, "");
  bool lock_ok = !fb_apply(&lockf) && core_modal_root() == 201 && g_field == 0; // 背景焦点自动收起
  // 尝试用 CMD_FOCUS 强行聚焦背景输入框 101 -> 必须被拒绝
  Fb bg_focus = {0};
  sc_cmd(&bg_focus, 302, CMD_FOCUS, 101, 0, "");
  fb_apply(&bg_focus);
  bool bg_focus_blocked = g_field == 0 && ev_last[0] == EV_REPLY && ev_last[1] == 302 && ev_last[2] == 0;
  // 按 Tab / Shift+Tab 只能在 202 <-> 203 之间循环，绝不逃逸到 101
  bool t1 = core_key("Tab", 0) && g_field == 202;
  bool t2 = core_key("Tab", 0) && g_field == 203;
  bool t3 = core_key("Tab", 0) && g_field == 202;
  bool t4 = core_key("Tab", KMOD_SHIFT) && g_field == 203;

  // 读屏隔离：101 / 102 背景控件完全屏蔽，202 / 203 / 204 模态控件与模态之上的 301 浮层选项完整可见
  ax = NULL;
  axn = core_ax_collect(&ax);
  bool saw_bg = false, saw_modal_btn = false, saw_top_pop = false;
  for (uint32_t i = 0; i < axn; i++) {
    if (ax[i].id == 101 || ax[i].id == 102) saw_bg = true;
    if (ax[i].id == 204) saw_modal_btn = true;
    if (ax[i].id == 301) saw_top_pop = true;
  }
  core_ax_free(ax, axn);
  bool ax_isolated = !saw_bg && saw_modal_btn && saw_top_pop && !core_ax_press(102) && core_ax_press(204);

  // 删除模态节点后自动解除模态锁定，背景 Tab 焦点环立即恢复
  Fb rmf = {0};
  FB_OP(&rmf, OP_REMOVE, 200);
  FB_OP(&rmf, OP_REMOVE, 199);
  FB_OP(&rmf, OP_REMOVE, 300);
  fb_apply(&rmf);
  core_layout(640, 480);
  bool auto_unlock = core_modal_root() == 0 && core_key("Tab", 0) && g_field == 101;
  ok("CMD_MODAL 模态键盘 Tab 焦点陷阱、背景焦点拦截、读屏隔离（兼容内部浮层）与卸载自动解锁全准确",
     lock_ok && bg_focus_blocked && t1 && t2 && t3 && t4 && ax_isolated && auto_unlock);

  // 5. CMD_TRAY / CMD_GLOBAL_KEY / CMD_WINDOW 协议边界拦截与参数透传校验
  Fb bad_m7p2 = {0};
  sc_cmd(&bad_m7p2, 401, CMD_TRAY, 4u, 0, "kuaw\t状态栏");
  ok("带未知标记位的 CMD_TRAY 被微内核严密拒收", fb_apply(&bad_m7p2) != NULL);
  sc_cmd(&bad_m7p2, 402, CMD_GLOBAL_KEY, GKEY_MAX_SLOTS + 1, GKEY_REG_BIT | KMOD_PRIMARY, "k");
  ok("槽位超过 GKEY_MAX_SLOTS(64) 的 CMD_GLOBAL_KEY 被拒收", fb_apply(&bad_m7p2) != NULL);
  sc_cmd(&bad_m7p2, 403, CMD_WINDOW, WIN_OP_MAX, 0, "");
  ok("动作号 >= WIN_OP_MAX 的 CMD_WINDOW 被拒收", fb_apply(&bad_m7p2) != NULL);

  Fb ok_m7p2 = {0};
  sc_cmd(&ok_m7p2, 411, CMD_TRAY, TRAY_ENABLE | TRAY_CLOSE_HIDE, 0, "kuaw\t后台常驻\nshow\t0\t显示主窗口");
  bool tray_ok = !fb_apply(&ok_m7p2) && cmd_last[0] == 411 && cmd_last[1] == CMD_TRAY &&
                 cmd_last[2] == (TRAY_ENABLE | TRAY_CLOSE_HIDE) && strstr(cmd_text, "显示主窗口") != NULL;
  Fb gk_f = {0};
  sc_cmd(&gk_f, 412, CMD_GLOBAL_KEY, GKEY_MAX_SLOTS, GKEY_REG_BIT | KMOD_PRIMARY | KMOD_SHIFT, "k");
  bool gk_ok = !fb_apply(&gk_f) && cmd_last[0] == 412 && cmd_last[1] == CMD_GLOBAL_KEY &&
               cmd_last[2] == GKEY_MAX_SLOTS && cmd_last[3] == (GKEY_REG_BIT | KMOD_PRIMARY | KMOD_SHIFT) && !strcmp(cmd_text, "k");
  Fb win_f = {0};
  sc_cmd(&win_f, 413, CMD_WINDOW, WIN_OP_SET_BOUNDS, 0, "160,120,1080,720");
  bool win_ok = !fb_apply(&win_f) && cmd_last[0] == 413 && cmd_last[1] == CMD_WINDOW &&
                cmd_last[2] == WIN_OP_SET_BOUNDS && !strcmp(cmd_text, "160,120,1080,720");
  ok("CMD_TRAY / CMD_GLOBAL_KEY / CMD_WINDOW 合法帧校验与平台层透传全准确", tray_ok && gk_ok && win_ok);
  core_reset();
}

// ---------- M8 原生 C 扩展插件 ABI (kuaw_ext_v1)、双线程串行/并发调度器与 SQLite / Keychain 引擎单测 ----------
static int g_ut_cleanup_order[4], g_ut_cleanup_n;
static bool ut_fail_init(const KuawExtHostApi *h, void **st) { (void)h; (void)st; return false; }
static bool ut_ok_init_a(const KuawExtHostApi *h, void **st) { *st = h->alloc(4); *(int *)(*st) = 11; return true; }
static bool ut_ok_init_b(const KuawExtHostApi *h, void **st) { *st = h->alloc(4); *(int *)(*st) = 22; return true; }
static void ut_cleanup_a(const KuawExtHostApi *h, void *st) {
  g_ut_cleanup_order[g_ut_cleanup_n++] = st ? *(int *)st : -1;
  if (st) h->free_mem(st);
}
static void ut_cleanup_b(const KuawExtHostApi *h, void *st) {
  g_ut_cleanup_order[g_ut_cleanup_n++] = st ? *(int *)st : -1;
  if (st) h->free_mem(st);
}

static pthread_mutex_t g_ut_ext_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_ut_ext_cv = PTHREAD_COND_INITIALIZER;
static int g_ut_serial_log[8], g_ut_serial_n, g_ut_done_cnt, g_ut_evt_cnt;
static char g_ut_evt_buf[128];
static KuawExtResult g_ut_last_res;

static void ut_on_ext_event(const char *ext, const char *ev, const char *json, size_t jlen) {
  pthread_mutex_lock(&g_ut_ext_mu);
  g_ut_evt_cnt++;
  snprintf(g_ut_evt_buf, sizeof g_ut_evt_buf, "%s:%s:%.*s", ext, ev, (int)jlen, json);
  pthread_mutex_unlock(&g_ut_ext_mu);
}

static void ut_m_serial(KuawExtCall *call, KuawExtResult *res) {
  int step = atoi(call->text);
  if (step == 1) usleep(12000); // 故意让第 1 个任务耗时更久，验证 KUAW_EXT_SERIAL 仍严格保序 1->2->3->4
  pthread_mutex_lock(&g_ut_ext_mu);
  if (g_ut_serial_n < 8) g_ut_serial_log[g_ut_serial_n++] = step;
  pthread_mutex_unlock(&g_ut_ext_mu);
  kuaw_ext_ok_cstr(res, call->host, call->text);
}

static void ut_m_xor(KuawExtCall *call, KuawExtResult *res) {
  call->host->emit_event("probe", "xor_done", "{\"n\":4}", 7);
  uint8_t *out = kuaw_ext_ok_alloc_buf(res, call->host, call->input_len);
  if (!out) return;
  for (size_t i = 0; i < call->input_len; i++) out[i] = call->input[i] ^ 0x5au;
}

static void ut_async_collect_cb(uint32_t req_id, KuawExtResult *res, void *ud) {
  (void)req_id;
  bool keep = ud != NULL;
  pthread_mutex_lock(&g_ut_ext_mu);
  if (keep) {
    kuaw_ext_result_dispose(&g_ut_last_res);
    g_ut_last_res = *res;
    memset(res, 0, sizeof *res);
  } else {
    kuaw_ext_result_dispose(res);
  }
  g_ut_done_cnt++;
  pthread_cond_broadcast(&g_ut_ext_cv);
  pthread_mutex_unlock(&g_ut_ext_mu);
}

static void ut_wait_done(int want) {
  pthread_mutex_lock(&g_ut_ext_mu);
  while (g_ut_done_cnt < want) pthread_cond_wait(&g_ut_ext_cv, &g_ut_ext_mu);
  pthread_mutex_unlock(&g_ut_ext_mu);
}

static bool ut_call_async_once(const char *ext, const char *method, const char *text, const uint8_t *in, size_t in_len, KuawExtResult *out) {
  pthread_mutex_lock(&g_ut_ext_mu);
  int target = g_ut_done_cnt + 1;
  pthread_mutex_unlock(&g_ut_ext_mu);
  if (!kuaw_ext_call_async((uint32_t)target, ext, method, text, text ? strlen(text) : 0u, in, in_len, ut_async_collect_cb, (void *)1)) {
    return false;
  }
  ut_wait_done(target);
  pthread_mutex_lock(&g_ut_ext_mu);
  *out = g_ut_last_res;
  memset(&g_ut_last_res, 0, sizeof g_ut_last_res);
  pthread_mutex_unlock(&g_ut_ext_mu);
  return out->ok;
}

static void m8_ext_abi_and_plugins(void) {
  kuaw_ext_shutdown();

  // 1. ABI 版本门禁、非法描述符拦截、重复名拒收与 LIFO 逆序确定性清理
  static const KuawExtensionV1 bad_ver = {99u, "bad_v", "1.0.0", NULL, NULL, NULL, 0};
  static const KuawExtensionV1 bad_name = {KUAW_EXT_ABI_V1, "", "1.0.0", NULL, NULL, NULL, 0};
  static const KuawExtensionV1 bad_methods = {KUAW_EXT_ABI_V1, "bad_m", "1.0.0", NULL, NULL, NULL, 2};
  static const KuawExtensionV1 bad_init = {KUAW_EXT_ABI_V1, "bad_i", "1.0.0", ut_fail_init, NULL, NULL, 0};
  bool reject_bad = !kuaw_ext_register(NULL) && !kuaw_ext_register(&bad_ver) &&
                    !kuaw_ext_register(&bad_name) && !kuaw_ext_register(&bad_methods) &&
                    !kuaw_ext_register(&bad_init);

  g_ut_cleanup_n = 0;
  static const KuawExtensionV1 ext_a = {KUAW_EXT_ABI_V1, "alpha", "1.0.0", ut_ok_init_a, ut_cleanup_a, NULL, 0};
  static const KuawExtensionV1 ext_b = {KUAW_EXT_ABI_V1, "beta", "2.1.0", ut_ok_init_b, ut_cleanup_b, NULL, 0};
  bool reg_ab = kuaw_ext_register(&ext_a) && kuaw_ext_register(&ext_b) && !kuaw_ext_register(&ext_a);
  char list_json[512] = {0};
  kuaw_ext_list_json(list_json, sizeof list_json);
  bool meta_ok = kuaw_ext_count() == 2 && kuaw_ext_has("alpha") && kuaw_ext_has("beta") &&
                 strstr(list_json, "\"name\":\"alpha\"") && strstr(list_json, "\"version\":\"2.1.0\"");
  kuaw_ext_shutdown();
  bool lifo_ok = g_ut_cleanup_n == 2 && g_ut_cleanup_order[0] == 22 && g_ut_cleanup_order[1] == 11 && kuaw_ext_count() == 0;
  ok("kuaw_ext_v1 ABI 门禁：非法版本/空名/重名严密拒收，生命周期按 LIFO 逆序确定性清理", reject_bad && reg_ab && meta_ok && lifo_ok);

  // 2. 双线程后台池 KUAW_EXT_SERIAL 插件级 FIFO 串行保序、零拷贝二进制返回与异步事件回调
  static const KuawExtMethod probe_methods[] = {
    {"serial", ut_m_serial, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
    {"xor", ut_m_xor, KUAW_EXT_ASYNC},
  };
  static const KuawExtensionV1 probe_ext = {
    KUAW_EXT_ABI_V1, "probe", "1.0.0", NULL, NULL, probe_methods, 2
  };
  g_ut_serial_n = 0;
  g_ut_done_cnt = 0;
  g_ut_evt_cnt = 0;
  g_ut_evt_buf[0] = 0;
  kuaw_ext_set_event_sink(ut_on_ext_event);
  kuaw_ext_register(&probe_ext);
  kuaw_ext_call_async(1, "probe", "serial", "1", 1, NULL, 0, ut_async_collect_cb, NULL);
  kuaw_ext_call_async(2, "probe", "serial", "2", 1, NULL, 0, ut_async_collect_cb, NULL);
  kuaw_ext_call_async(3, "probe", "serial", "3", 1, NULL, 0, ut_async_collect_cb, NULL);
  kuaw_ext_call_async(4, "probe", "serial", "4", 1, NULL, 0, ut_async_collect_cb, NULL);
  ut_wait_done(4);
  bool fifo_ok = g_ut_serial_n == 4 &&
                 g_ut_serial_log[0] == 1 && g_ut_serial_log[1] == 2 &&
                 g_ut_serial_log[2] == 3 && g_ut_serial_log[3] == 4;

  const uint8_t raw_in[4] = {0x00, 0x5a, 0xff, 0xa5};
  KuawExtResult xor_res = {0};
  bool xor_ok = ut_call_async_once("probe", "xor", "", raw_in, 4, &xor_res) &&
                xor_res.output.present && xor_res.output.len == 4 &&
                xor_res.output.data[0] == 0x5a && xor_res.output.data[1] == 0x00 &&
                xor_res.output.data[2] == 0xa5 && xor_res.output.data[3] == 0xff &&
                g_ut_evt_cnt == 1 && !strcmp(g_ut_evt_buf, "probe:xor_done:{\"n\":4}");
  kuaw_ext_result_dispose(&xor_res);
  kuaw_ext_set_event_sink(NULL);
  ok("后台 C 工作池：KUAW_EXT_SERIAL 在双线程池下严格保序 FIFO，零拷贝二进制缓冲与 emit_event 投递无误", fifo_ok && xor_ok);

  // 3. 官方可选插件 ext-sqlite：3.55.0 同步版本查询、FTS5 + JSON1 + KSQLP 参数批量事务与 KSQL 零拷贝二进制结果帧
  bool sql_reg = kuaw_ext_register(kuaw_ext_sqlite());
  KuawExtResult vr = {0};
  bool ver_ok = sql_reg && kuaw_ext_call_sync("sqlite", "version", "", 0, NULL, 0, &vr) &&
                vr.text && !strncmp(vr.text, "3.55.", 5);
  kuaw_ext_result_dispose(&vr);

  KuawExtResult open_r = {0};
  bool open_ok = ut_call_async_once("sqlite", "open", "2\t:memory:", NULL, 0, &open_r) &&
                 open_r.text && strstr(open_r.text, "\"dbId\":1") != NULL;
  kuaw_ext_result_dispose(&open_r);

  KuawExtResult ddl_r = {0};
  bool ddl_ok = ut_call_async_once(
    "sqlite", "exec",
    "1\nCREATE TABLE items(id INTEGER PRIMARY KEY, score REAL, meta TEXT, raw BLOB);"
    "CREATE VIRTUAL TABLE docs_fts USING fts5(title, body);"
    "INSERT INTO docs_fts(title, body) VALUES('kuaw kernel', 'zero copy native extension bridge');",
    NULL, 0, &ddl_r);
  kuaw_ext_result_dispose(&ddl_r);

  // 构造 1 行 4 列 KSQLP 参数包：[id=42 (i64), score=3.5 (f64), meta='{"tag":"快"}' (text), raw={0x00,0xfe,0x88} (blob)]
  uint8_t sqlp[128];
  size_t sp = 0;
  uint32_t pmagic = 0x504c5153u, prows = 1u, pcols = 4u;
  memcpy(sqlp + sp, &pmagic, 4); sp += 4;
  memcpy(sqlp + sp, &prows, 4); sp += 4;
  memcpy(sqlp + sp, &pcols, 4); sp += 4;
  sqlp[sp++] = 1; int64_t iv = 42; memcpy(sqlp + sp, &iv, 8); sp += 8;
  sqlp[sp++] = 2; double fv = 3.5; memcpy(sqlp + sp, &fv, 8); sp += 8;
  const char *jmeta = "{\"tag\":\"快\"}";
  uint32_t jlen = (uint32_t)strlen(jmeta);
  sqlp[sp++] = 3; memcpy(sqlp + sp, &jlen, 4); sp += 4; memcpy(sqlp + sp, jmeta, jlen); sp += jlen;
  const uint8_t blob3[3] = {0x00, 0xfe, 0x88};
  uint32_t blen = 3u;
  sqlp[sp++] = 4; memcpy(sqlp + sp, &blen, 4); sp += 4; memcpy(sqlp + sp, blob3, 3); sp += 3;

  KuawExtResult batch_r = {0};
  bool batch_ok = ut_call_async_once("sqlite", "batch", "1\nINSERT INTO items(id, score, meta, raw) VALUES(?1, ?2, ?3, ?4)", sqlp, sp, &batch_r) &&
                  batch_r.text && strstr(batch_r.text, "\"changes\":1") != NULL;
  kuaw_ext_result_dispose(&batch_r);

  KuawExtResult qjson_r = {0};
  bool fts_json_ok = ut_call_async_once(
    "sqlite", "query",
    "1\nSELECT json_extract(i.meta, '$.tag') AS tag, f.title FROM items i, docs_fts f WHERE docs_fts MATCH 'native AND bridge'",
    NULL, 0, &qjson_r) &&
    qjson_r.text && strstr(qjson_r.text, "[\"快\",\"kuaw kernel\"]") != NULL;
  kuaw_ext_result_dispose(&qjson_r);

  KuawExtResult de_r = {0};
  setlocale(LC_NUMERIC, "de_DE.UTF-8");
  bool de_ok = ut_call_async_once("sqlite", "query", "1\nSELECT 1.5, 0.1, -2e-7, 1e300", NULL, 0, &de_r) && de_r.text && strstr(de_r.text, "[1.5,0.1,-2.0e-07,1.0e+300]") != NULL;
  setlocale(LC_NUMERIC, "en_US.UTF-8");
  if (!de_ok) printf("  得到 %s\n", de_r.text ? de_r.text : "(无)");
  ok("系统区域是德语时，SQLite 查出来的小数仍然是合法的 JSON", de_ok);
  kuaw_ext_result_dispose(&de_r);

  KuawExtResult qbin_r = {0};
  bool qbin_ok = ut_call_async_once("sqlite", "queryBinary", "1\nSELECT id, raw, NULL AS nil FROM items WHERE id = 42", NULL, 0, &qbin_r);
  if (qbin_ok && qbin_r.output.present && qbin_r.output.len > 24) {
    uint32_t km = 0, kr = 0, kc = 0;
    memcpy(&km, qbin_r.output.data, 4);
    memcpy(&kr, qbin_r.output.data + 4, 4);
    memcpy(&kc, qbin_r.output.data + 8, 4);
    qbin_ok = (km == 0x4c51534bu && kr == 1u && kc == 3u);
    size_t e = qbin_r.output.len;
    qbin_ok = qbin_ok && qbin_r.output.data[e - 1] == 0u &&
              qbin_r.output.data[e - 4] == 0x00u && qbin_r.output.data[e - 3] == 0xfeu && qbin_r.output.data[e - 2] == 0x88u;
  } else qbin_ok = false;
  kuaw_ext_result_dispose(&qbin_r);
  ok("ext-sqlite C 插件：SQLite 3.55.0 绑定、FTS5 全文检索、JSON1 提取与 KSQL 零拷贝 BLOB 结果帧全准确",
     ver_ok && open_ok && ddl_ok && batch_ok && fts_json_ok && qbin_ok);

  // 4. 官方可选插件 ext-keychain：KVLT1 256-bit CSPRNG + HMAC-SHA256 认证加密存取与单比特篡改拒收
  char vdir[256];
  snprintf(vdir, sizeof vdir, "/tmp/kuaw-ut-kvlt-%d", (int)getpid());
  setenv("KUAW_KEYCHAIN_DIR", vdir, 1);
  bool kc_reg = kuaw_ext_register(kuaw_ext_keychain());
  KuawExtResult kc_inf = {0};
  bool kc_info_ok = kc_reg && kuaw_ext_call_sync("keychain", "info", "", 0, NULL, 0, &kc_inf) &&
                    kc_inf.text && strstr(kc_inf.text, "\"backend\":\"encrypted-vault\"") && strstr(kc_inf.text, "\"isolated\":true");
  kuaw_ext_result_dispose(&kc_inf);

  const uint8_t bin_sec[5] = {0x00, 0xde, 0xad, 0xff, 0x42};
  KuawExtResult s1 = {0}, g1 = {0}, s2 = {0}, gb = {0};
  bool set_txt_ok = ut_call_async_once("keychain", "set", "kuaw.ut\tapi-token\nsk-中文密钥🚀", NULL, 0, &s1);
  bool get_txt_ok = ut_call_async_once("keychain", "get", "kuaw.ut\tapi-token", NULL, 0, &g1) &&
                    g1.text && !strcmp(g1.text, "1\nsk-中文密钥🚀");
  bool set_bin_ok = ut_call_async_once("keychain", "set", "kuaw.ut\traw-key", bin_sec, sizeof bin_sec, &s2);
  bool get_bin_ok = ut_call_async_once("keychain", "getBytes", "kuaw.ut\traw-key", NULL, 0, &gb) &&
                    gb.output.present && gb.output.len == 5 && !memcmp(gb.output.data, bin_sec, 5);
  kuaw_ext_result_dispose(&s1);
  kuaw_ext_result_dispose(&g1);
  kuaw_ext_result_dispose(&s2);
  kuaw_ext_result_dispose(&gb);

  // 在磁盘上定位 .kvlt 密文文件并翻转密文区 1 个比特（offset 24），验证 HMAC-SHA256 认证立即拒收！
  bool tampered_file = false;
  DIR *dp = opendir(vdir);
  if (dp) {
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
      if (strstr(de->d_name, ".kvlt")) {
        char fp[512];
        snprintf(fp, sizeof fp, "%s/%s", vdir, de->d_name);
        FILE *f = fopen(fp, "r+b");
        if (f) {
          if (fseek(f, 24, SEEK_SET) == 0) {
            int ch = fgetc(f);
            if (ch != EOF && fseek(f, 24, SEEK_SET) == 0) {
              uint8_t flipped = (uint8_t)ch ^ 0x01u;
              if (fwrite(&flipped, 1, 1, f) == 1) tampered_file = true;
            }
          }
          fclose(f);
        }
      }
    }
    closedir(dp);
  }
  KuawExtResult bad_g1 = {0}, bad_g2 = {0};
  bool tamper_rejected = tampered_file &&
                         !ut_call_async_once("keychain", "get", "kuaw.ut\tapi-token", NULL, 0, &bad_g1) &&
                         !ut_call_async_once("keychain", "getBytes", "kuaw.ut\traw-key", NULL, 0, &bad_g2);
  kuaw_ext_result_dispose(&bad_g1);
  kuaw_ext_result_dispose(&bad_g2);

  dp = opendir(vdir);
  if (dp) {
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
      if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
      char fp[512];
      snprintf(fp, sizeof fp, "%s/%s", vdir, de->d_name);
      unlink(fp);
    }
    closedir(dp);
  }
  rmdir(vdir);
  unsetenv("KUAW_KEYCHAIN_DIR");
  kuaw_ext_shutdown();
  ok("ext-keychain C 插件：UTF-8/含零字节二进制凭据加密往返准确，且磁盘密文篡改 1 比特立即被 HMAC-SHA256 拒收",
     kc_info_ok && set_txt_ok && get_txt_ok && set_bin_ok && get_bin_ok && tamper_rejected);
}

// ---------- M9：蓝图表动态扩容 + 静态文字 / 动态文字混合槽 ----------
static void bp_card(Fb *f, uint32_t id, const char *label) { // 盒子 > [固定标签, 动态数值]
  FB_OP(f, OP_DEFBP, id, 3, K_BOX, 0, 1, 0, 0, 0, K_TEXT, 0, 2, BP_STATIC);
  fb_s(f, label);
  const uint32_t tail[] = {K_TEXT, 0, 2, BP_TEXT, 0, 0};
  for (int i = 0; i < 6; i++) fb_w(f, tail[i]);
}
static void bp_inst(Fb *f, uint32_t id, uint32_t base, uint32_t before, const char *value) {
  FB_OP(f, OP_INST, id, base, 1, before);
  fb_s(f, value);
}
static void m9_blueprints(void) {
  core_reset();
  Fb f = {0};
  sc_style(&f, 1, S_ROW, 0, 20, 0, 4, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 0, 0, 0, 0, 0, SC_INK);
  char t[32];
  for (uint32_t i = 0; i < 400; i++) {
    snprintf(t, sizeof t, "标签%u", i);
    bp_card(&f, i, t);
  }
  ok("一口气定义 400 个蓝图（旧上限 256）", !fb_apply(&f) && g_nbp == 400);
  bp_inst(&f, 399, 1000, 0, "值甲");
  bp_inst(&f, 300, 2000, 1000, "值乙");
  bool made = !fb_apply(&f);
  core_layout(640, 480);
  Node *n = g_nodes;
  ok("256 以上的蓝图展开正确：固定文字来自蓝图，动态文字来自指令，按 before 插到前面",
     made && n[1].first == 2000 && n[2000].next == 1000 && !strcmp(n[1001].text, "标签399") && !strcmp(n[1002].text, "值甲") &&
       !strcmp(n[2001].text, "标签300") && !strcmp(n[2002].text, "值乙") && n[1002].x == n[1001].w + 4 && n[1000].y == 20);
  sc_text(&f, 1002, "值改长了");
  float was = n[1002].w;
  bool patched = !fb_apply(&f);
  core_layout(640, 480);
  ok("只改动态槽那一个节点：文字和宽度变，旁边的固定文字不动", patched && g_nodes[1002].w > was && !strcmp(g_nodes[1001].text, "标签399"));
  bp_inst(&f, 7, 5000, 0, "");
  ok("动态槽给空文字：节点没有文字，照样占一行高", !fb_apply(&f) && !g_nodes[5002].text && (core_layout(640, 480), g_nodes[5002].h > 0));
  uint32_t live = g_live;
  FB_OP(&f, OP_REMOVE, 1000);
  bool gone = !fb_apply(&f) && g_live == live - 3 && !g_nodes[1001].used && !g_nodes[1002].used;
  bp_inst(&f, 5, 1000, 0, "复用");
  ok("删根节点连带整段编号一起释放，同一段编号能马上展开别的蓝图", gone && !fb_apply(&f) && !strcmp(g_nodes[1001].text, "标签5"));
  bp_card(&f, 399, "重复");
  ok("重复定义被拒收，原来的蓝图不受影响", fb_apply(&f) != NULL && g_nbp == 400);
  bp_card(&f, 65535, "最大");
  bp_inst(&f, 65535, 3000, 0, "到顶");
  ok("最大编号 65535 能用", !fb_apply(&f) && g_nbp == 65536 && !strcmp(g_nodes[3001].text, "最大"));
  bp_card(&f, 65536, "越界");
  ok("编号 65536 被拒收", fb_apply(&f) != NULL);
  bp_inst(&f, 40000, 4000, 0, "空");
  ok("中间没定义过的编号不能展开", fb_apply(&f) != NULL);
  core_reset();
  ok("重置后蓝图全部清空", g_nbp == 0 && g_live == 1);
  sc_style(&f, 1, 0, 0, 0, 0, 0, 0, 0);
  sc_style(&f, 2, 0, 0, 0, 0, 0, 0, 0);
  bp_card(&f, 399, "新的");
  bp_inst(&f, 399, 1000, 0, "值");
  ok("重置后同一个编号可以重新定义", !fb_apply(&f) && !strcmp(g_nodes[1001].text, "新的"));
  FB_OP(&f, OP_DEFBP, 60000, 1, K_BOX, 0, 777, 0, 0, 0);
  ok("定义被拒收时表不扩容", fb_apply(&f) != NULL && g_nbp == 400);
  core_reset();
}

uint64_t pack_pe_end(const uint8_t *head, size_t n, uint64_t file_size); // core/pack.c 内部函数
static void m9_signed_pe(void) { // 签名后的 PE：载荷要在证书前面找
  uint8_t h[512] = {'M', 'Z'};
  const uint32_t pe = 0x80, dir = pe + 24 + 112 + 32;
  uint32_t cert[2] = {90000, 5000};
  memcpy(h + 60, &pe, 4);
  h[pe + 24] = 0x0b, h[pe + 25] = 0x02;
  ok("没签名的 PE：终点就是文件末尾", pack_pe_end(h, sizeof h, 95000) == 95000);
  memcpy(h + dir, cert, 8);
  ok("签过名的 PE：终点是证书开头", pack_pe_end(h, sizeof h, 95000) == 90000);
  ok("证书范围超出文件：当没签名处理", pack_pe_end(h, sizeof h, 94000) == 94000);
  uint32_t far_pe = 0xfffffff0u;
  memcpy(h + 60, &far_pe, 4);
  ok("PE 头位置离谱、文件头太短、不是 PE：都不越界", pack_pe_end(h, sizeof h, 95000) == 95000 && pack_pe_end(h, 63, 95000) == 95000 && pack_pe_end((const uint8_t *)"\x7f" "ELF", 4, 10) == 10);
}

static const uint64_t MS = 1000000ull;
static bool near_(float a, float b) { return fabsf(a - b) < .01f; }
// 根 > [10 面板 200×100（里面 11 文字、12 输入框、13 按钮）, 20 后面的盒子]
static const char *m10_scene(void) {
  core_reset();
  core_set_reduce_motion(false);
  Fb f = {0};
  sc_style(&f, 1, 0, 200, 0, 10, 0, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 100, 20, 0, 0, 0x112233ff, SC_INK);
  sc_style(&f, 3, 0, 0, 0, 0, 0, 0, SC_INK);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  sc_node(&f, 11, K_TEXT, 2, 10, "文字");
  sc_node(&f, 12, K_INPUT, 2, 10, "输入");
  sc_node(&f, 13, K_BUTTON, 2 | NF_CLICK << 16, 10, "按钮");
  sc_node(&f, 14, K_TEXT, 3, 10, "没写高度的文字");
  sc_node(&f, 20, K_BOX, 2, 1, NULL);
  const char *e = fb_apply(&f);
  core_layout(640, 480);
  return e;
}
static bool m10_step(uint64_t ms, bool *nl) { return core_anim_tick(1000 * MS + ms * MS, nl); }
static uint32_t m10_ax(uint32_t id) { // 读屏树里有没有这个节点
  AxItem *v = NULL;
  uint32_t n = core_ax_collect(&v), hit = 0;
  for (uint32_t i = 0; i < n; i++) hit |= v[i].id == id;
  core_ax_free(v, n);
  return hit;
}
static void m10_anim_and_backdrop(void) {
  static const float half[KEASE_MAX] = {.5f, .875f, .125f, .5f, .98f};
  bool curve = true;
  for (uint32_t k = 0; k < KEASE_MAX; k++) {
    curve &= core_ease(k, 0) == 0.f && core_ease(k, 1) == 1.f && core_ease(k, 2) == 1.f && core_ease(k, -1) == 0.f && fabsf(core_ease(k, .5f) - half[k]) < .01f;
    for (float u = 0; u < 1; u += .01f) curve &= fabsf(core_ease(k, u + .01f) - core_ease(k, u)) < .06f && core_ease(k, u) < 1.02f;
  }
  ok("5 种缓动：起点正好 0、终点正好 1、中点对得上，中间没有跳变，弹簧冲过头不超过 2%", curve);

  Fb f = {0};
  Node *n;
  m10_scene();
  SC_ANIM(&f, 10, 0, 100, KEASE_SPRING, KANIM_OPACITY | KANIM_TX, 0, sc_f(0), sc_f(1), sc_f(-100), sc_f(0));
  bool sent0 = !fb_apply(&f), nl0 = false;
  float peak = 0, op = 0;
  m10_step(0, &nl0);
  for (uint32_t t = 1; t < 100; t++) m10_step(t, &nl0), peak = fmaxf(peak, g_nodes[10].anim->cur[1].f), op = fmaxf(op, alpha_of(&g_nodes[10]));
  ok("弹簧落到节点上真的会冲过头：位移过冲约 1%，不透明度不超过 1", sent0 && peak > .5f && peak < 2.f && op == 1.f);
  ok("动画场景被接受，没有动画的节点不带动画状态", !m10_scene() && !g_nodes[10].anim && !core_animating());
  SC_ANIM(&f, 10, 7, 100, KEASE_LINEAR, KANIM_OPACITY | KANIM_TX | KANIM_SCALE | KANIM_BG, 0, sc_f(0), sc_f(1), sc_f(-40), sc_f(0), sc_f(.5f), sc_f(1), 0x000000ff, 0xc8640a01);
  bool nl = false, sent = !fb_apply(&f), laid = core_layout(640, 480);
  n = g_nodes;
  ok("刚发出去：停在起点，还没开始计时", sent && core_animating() && n[10].anim && alpha_of(&n[10]) == 0.f && bg_of(&n[10]) == 0x000000ff);
  uint32_t ev0 = ev_n;
  m10_step(0, &nl);
  bool on = m10_step(50, &nl);
  float a, tx, sc, m[5], b[4], c[4], r[4];
  core_node_visual_state(11, &a, &tx, NULL, &sc);
  laid |= core_layout(640, 480);
  ok("走到一半：不透明度、位移、缩放、底色都在中间，子节点跟着算", on && near_(a, .5f) && near_(tx, -20) && near_(sc, .75f) && bg_of(&n[10]) == 0x64320580);
  ok("合成通道一次重排都没有，节点的位置和尺寸不变", !laid && !nl && n[10].x == 0 && n[10].w == 200);
  core_box(10, b, c);
  core_rest_box(10, r, c);
  ok("core_box 给此刻画在哪，core_rest_box 给落定后在哪", near_(b[0], 5) && near_(b[2], 150) && r[0] == 0 && r[2] == 200 && core_anim_xform(&n[10], m) && !core_anim_xform(&n[11], m));
  uint32_t list;
  core_box(13, b, c);
  ok("动画途中点按钮：按画出来的位置算", core_hit(b[0] + b[2] - 2, b[1] + b[3] - 2, &list) == 13 && core_hit(b[0] + b[2] + 2, b[1] + 5, &list) != 13);
  on = m10_step(100, &nl);
  ok("播完：回一条 EV_ANIM_DONE，动画状态整个释放", !on && !core_animating() && !n[10].anim && ev_n == ev0 + 1 && ev_last[0] == EV_ANIM_DONE && ev_last[1] == 10 && ev_last[2] == 7);
  m10_step(150, &nl);
  ok("播完之后再走也不会重复通知", ev_n == ev0 + 1);

  SC_ANIM(&f, 10, 0, 100, KEASE_LINEAR, KANIM_BG, 0, 0xfde047ff, 0);
  fb_apply(&f);
  m10_step(160, &nl), m10_step(210, &nl);
  ok("高亮褪到没有底色：中途还是那个颜色，只是变淡", bg_of(&n[10]) == 0xfde04780);
  m10_step(260, &nl);

  // 折叠面板
  float full = n[10].h, below = n[20].y, text_h = n[14].h, shrink = YGNodeStyleGetFlexShrink(n[14].yg);
  SC_ANIM(&f, 10, 8, 100, KEASE_LINEAR, KANIM_H | KANIM_FROM_CUR, 0, sc_f(1), sc_f(0));
  sent = !fb_apply(&f);
  ok("高度从当前值开始收，忽略帧里的起点", sent && (core_layout(640, 480), n[10].h == full) && n[20].y == below);
  nl = false;
  m10_step(200, &nl), m10_step(250, &nl);
  ok("收拢时内容不被压扁：没写高度的文字还是原来那么高", core_layout(640, 480) && n[14].h == text_h);
  ok("收到一半：要求重排，后面的盒子跟着上来", nl && near_(n[10].h, full / 2) && near_(n[20].y, below - full / 2));
  core_box(13, b, c);
  ok("收拢时子节点被面板裁掉", c[1] + c[3] <= full / 2 + .01f && !core_hit(50, full - 15, &list));
  m10_step(298, &nl), core_layout(640, 480);
  ok("内边距跟着压缩，能一直收到底，不会卡在内边距的高度", n[10].h < 5);
  m10_step(300, &nl), core_layout(640, 480);
  ok("没说停住：播完宽高还给样式，里面的内容也恢复能压缩", !n[10].anim && n[10].h == full && n[20].y == below && n[14].h == text_h && shrink > 0 && YGNodeStyleGetFlexShrink(n[14].yg) == shrink);

  // 中途反向
  SC_ANIM(&f, 10, 9, 100, KEASE_LINEAR, KANIM_OPACITY | KANIM_TY, 0, sc_f(1), sc_f(0), sc_f(0), sc_f(80));
  fb_apply(&f);
  m10_step(400, &nl), m10_step(430, &nl);
  float o0 = alpha_of(&n[10]), y0 = n[10].anim->cur[2].f;
  ev0 = ev_n;
  SC_ANIM(&f, 10, 10, 100, KEASE_LINEAR, KANIM_OPACITY | KANIM_TY | KANIM_FROM_CUR, 0, sc_f(0), sc_f(1), sc_f(80), sc_f(0));
  fb_apply(&f);
  ok("中途反向：从此刻的值接着走，一点不跳", near_(o0, .7f) && alpha_of(&n[10]) == o0 && n[10].anim->cur[2].f == y0);
  m10_step(440, &nl), m10_step(490, &nl);
  ok("被换掉的那段不会再通知", ev_n == ev0 && near_(alpha_of(&n[10]), .85f));
  m10_step(540, &nl);
  ok("只通知新的那段", ev_n == ev0 + 1 && ev_last[2] == 10);

  // 离场
  field_enter(12);
  bool editing = g_field == 12;
  FB_OP(&f, OP_CMD, 501, CMD_MODAL, 10, 0, 0, 0);
  fb_apply(&f);
  ev0 = ev_n;
  SC_ANIM(&f, 10, 11, 100, KEASE_EASE_OUT, KANIM_OPACITY | KANIM_HOLD_END | KANIM_INERT, 0, sc_f(1), sc_f(0));
  fb_apply(&f);
  ok("开始退场的那一刻：正在编辑的输入框收起来，不外发事件", editing && !g_field && ev_n == ev0 && !ed_visible);
  ok("开始退场的那一刻：点击、Tab、读屏、模态全都当它不在了", core_hit(50, 60, &list) != 13 && !core_next_field(0, false) && !m10_ax(11) && !m10_ax(13) && !core_modal_root() && core_inert(13) && !core_ax_press(13));
  FB_OP(&f, OP_CMD, 502, CMD_FOCUS, 12, 0, 0, 0);
  fb_apply(&f);
  ok("业务也不能把焦点放回正在退场的输入框", !g_field && ev_last[1] == 502 && ev_last[2] == 0);
  m10_step(600, &nl), m10_step(700, &nl);
  ok("退场播完：停在全透明，不闪回来，帧时钟可以停了", !core_animating() && n[10].anim && alpha_of(&n[10]) == 0.f && ev_last[0] == EV_ANIM_DONE && ev_last[2] == 11 && node_inert(&n[10]));
  FB_OP(&f, OP_REMOVE, 10);
  uint32_t live = g_live;
  ok("业务删掉它：状态一起释放", !fb_apply(&f) && g_live == live - 5 && !core_animating());

  // 减弱动态效果
  m10_scene();
  n = g_nodes;
  core_set_reduce_motion(true);
  ev0 = ev_n;
  SC_ANIM(&f, 10, 12, 60000, KEASE_LINEAR, KANIM_OPACITY | KANIM_HOLD_END, 60000, sc_f(1), sc_f(.25f));
  fb_apply(&f);
  ok("减弱动态效果：直接到终点，当场通知，不用帧时钟", !core_animating() && alpha_of(&n[10]) == .25f && ev_n == ev0 + 1 && ev_last[2] == 12);
  SC_ANIM(&f, 10, 13, 100, KEASE_LINEAR, KANIM_OPACITY | KANIM_FORCE, 0, sc_f(0), sc_f(1));
  fb_apply(&f);
  ok("带 KANIM_FORCE 照播", core_animating() && alpha_of(&n[10]) == 0.f);
  core_set_reduce_motion(false);
  sc_anim(&f, 10, 0, 0, 0, 0, 0, 0, NULL);
  fb_apply(&f);
  ok("时长和通道都是 0：取消，回到样式本来的样子", !core_animating() && !n[10].anim);

  // 延迟、多段并存、中途删除
  SC_ANIM(&f, 10, 14, 100, KEASE_LINEAR, KANIM_OPACITY, 50, sc_f(0), sc_f(1));
  SC_ANIM(&f, 11, 15, 100, KEASE_LINEAR, KANIM_OPACITY, 0, sc_f(0), sc_f(1));
  SC_ANIM(&f, 20, 16, 100, KEASE_LINEAR, KANIM_W, 0, sc_f(0), sc_f(300));
  fb_apply(&f);
  m10_step(800, &nl), m10_step(840, &nl), core_layout(640, 480);
  core_node_visual_state(11, &a, NULL, NULL, NULL);
  ok("延迟期间停在起点；三段各走各的，不透明度和祖先的相乘", alpha_of(&n[10]) == 0.f && near_(alpha_of(&n[11]), .4f) && a == 0.f && near_(n[20].w, 120));
  FB_OP(&f, OP_REMOVE, 10);
  fb_apply(&f);
  ev0 = ev_n;
  m10_step(900, &nl);
  ok("删掉两段，剩下那段照常播完，只来它自己的通知", !core_animating() && ev_n == ev0 + 1 && ev_last[2] == 16);

  // 乱序取消：在播的那张表靠末尾补位，补过位的再取消时不能删错别人
  m10_scene();
  n = g_nodes;
  static const uint32_t four[4] = {10, 11, 20, 13};
  for (int i = 0; i < 4; i++) SC_ANIM(&f, four[i], 21 + (uint32_t)i, 100, KEASE_LINEAR, KANIM_OPACITY, 0, sc_f(0), sc_f(1));
  sc_anim(&f, 11, 0, 0, 0, 0, 0, 0, NULL);
  sc_anim(&f, 13, 0, 0, 0, 0, 0, 0, NULL);
  fb_apply(&f);
  ev0 = ev_n;
  m10_step(910, &nl), m10_step(960, &nl);
  bool half2 = near_(alpha_of(&n[10]), .5f) && near_(alpha_of(&n[20]), .5f);
  m10_step(1010, &nl);
  ok("四段里先后取消两段：剩下两段照常走完，各通知一次", half2 && ev_n == ev0 + 2 && !core_animating() && !n[10].anim && !n[20].anim);

  // 弹窗的样子：透明的整窗浮层，里面的卡片在动
  sc_node(&f, 30, K_BOX, 3 | NF_FLOAT << 16, 1, NULL);
  sc_node(&f, 31, K_BUTTON, 2 | NF_CLICK << 16, 30, "卡片");
  SC_ANIM(&f, 31, 0, 1, KEASE_LINEAR, KANIM_TX | KANIM_TY | KANIM_HOLD_END, 0, sc_f(0), sc_f(300), sc_f(0), sc_f(200));
  fb_apply(&f), core_layout(640, 480);
  m10_step(1020, &nl), m10_step(1030, &nl);
  core_box(31, b, c);
  ok("浮层里的卡片挪开了：点它现在的位置算点中，点原来的位置落到底下", core_hit(b[0] + 5, b[1] + 5, &list) == 31 && b[0] == n[31].x + 300 && core_hit(n[31].x + 5, n[31].y + 5, &list) != 31);

  // 动画途中量位置：给落定后的。弹层定位靠它，给画出来的位置会贴歪
  core_box(31, b, c);
  core_rest_box(31, r, c);
  sc_cmd(&f, 601, CMD_RECT, 31, 0, "");
  fb_apply(&f);
  float q[2] = {-1, -1};
  ok("CMD_RECT 量的是落定后的位置，不是画到一半的位置", ev_last[1] == 601 && sscanf(ev_text, "%f,%f", &q[0], &q[1]) == 2 && near_(q[0], r[0]) && near_(q[1], r[1]) && fabsf(b[0] - r[0]) > 200);

  // 一行里只有一段在退场：读屏给这一行拼名字时不念它
  sc_node(&f, 40, K_BOX, 1 | NF_CLICK << 16, 1, NULL);
  sc_node(&f, 41, K_TEXT, 3, 40, "留下");
  sc_node(&f, 42, K_TEXT, 3, 40, "退场");
  SC_ANIM(&f, 42, 0, 100, KEASE_LINEAR, KANIM_OPACITY | KANIM_HOLD_END | KANIM_INERT, 0, sc_f(1), sc_f(0));
  fb_apply(&f), core_layout(640, 480);
  AxItem *ax = NULL;
  uint32_t axn = core_ax_collect(&ax);
  bool named = false;
  for (uint32_t i = 0; i < axn; i++) named |= ax[i].id == 40 && ax[i].label && !strcmp(ax[i].label, "留下");
  core_ax_free(ax, axn);
  ok("一行里有一段正在退场：读屏念这一行的名字时不带它", named);
  sc_anim(&f, 42, 0, 0, 0, 0, 0, 0, NULL);
  fb_apply(&f);

  // 输入框在弹窗里跟着淡入
  m10_scene();
  n = g_nodes;
  SC_ANIM(&f, 10, 0, 100, KEASE_LINEAR, KANIM_OPACITY | KANIM_SCALE, 0, sc_f(0), sc_f(1), sc_f(.9f), sc_f(1));
  fb_apply(&f);
  field_enter(12);
  bool veiled = g_field == 12 && g_field_veiled && !ed_visible && !field_native(12);
  m10_step(1000, &nl), m10_step(1050, &nl), field_sync();
  type("输入字");
  ok("弹窗还在淡入：系统输入框遮着，焦点在，敲的字照收", veiled && g_field == 12 && !ed_visible && !strcmp(n[12].text, "输入字"));
  m10_step(1100, &nl), field_sync();
  ok("落定那一刻系统输入框露出来", g_field == 12 && !g_field_veiled && ed_visible && field_native(12));
  SC_ANIM(&f, 10, 0, 100, KEASE_LINEAR, KANIM_TX, 0, sc_f(-900), sc_f(0));
  fb_apply(&f);
  m10_step(1200, &nl), m10_step(1201, &nl), field_sync();
  ok("只有位移：输入框不丢焦点，跟着走", g_field == 12);
  m10_step(1300, &nl);
  field_leave(true);

  // 途中换样式
  float w0 = n[20].w;
  SC_ANIM(&f, 20, 0, 100, KEASE_LINEAR, KANIM_W | KANIM_HOLD_END, 0, sc_f(10), sc_f(50));
  fb_apply(&f);
  m10_step(1400, &nl), m10_step(1450, &nl);
  FB_OP(&f, OP_STYLE, 20, 1);
  fb_apply(&f), core_layout(640, 480);
  ok("动画途中换样式：宽还归动画管", w0 == 100 && near_(n[20].w, 30));
  SC_ANIM(&f, 20, 0, 100, KEASE_LINEAR, KANIM_OPACITY, 0, sc_f(0), sc_f(1));
  fb_apply(&f), core_layout(640, 480);
  ok("新的一段不管宽了：当场还给样式", n[20].w == 200);

  // 坏帧
  m10_scene();
  n = g_nodes;
  struct { uint32_t id, dur, ease, mask, delay, v0, v1; } bad_[] = {
    {99, 100, 0, KANIM_TX, 0, 0, 0}, {10, 60001, 0, KANIM_TX, 0, 0, 0}, {10, 100, 5, KANIM_TX, 0, 0, 0}, {10, 100, 0, KANIM_TX, 60001, 0, 0},
    {10, 100, 0, KANIM_TX, 0, 0x7fc00000, 0}, {10, 100, 0, KANIM_OPACITY, 0, 0, 0x7f800000}, {10, 100, 0, KANIM_TY, 0, 0, sc_f(2e5f)},
    {10, 100, 0, KANIM_SCALE, 0, sc_f(-1), 0}, {10, 100, 0, KANIM_SCALE, 0, 0, sc_f(101)}, {10, 100, 0, KANIM_W, 0, sc_f(-1), 0}, {10, 100, 0, KANIM_H, 0, 0, sc_f(2e6f)},
  };
  bool all_bad = true;
  for (size_t i = 0; i < sizeof bad_ / sizeof *bad_; i++) {
    SC_ANIM(&f, bad_[i].id, 1, bad_[i].dur, bad_[i].ease, bad_[i].mask, bad_[i].delay, bad_[i].v0, bad_[i].v1);
    all_bad &= fb_apply(&f) != NULL;
  }
  SC_ANIM(&f, 10, 1, 100, 0, KANIM_TX | KANIM_TY, 0, 0, 0); // 少一对
  all_bad &= fb_apply(&f) != NULL;
  FB_OP(&f, OP_ANIM, 10, 1, 1u << 27, 0);
  all_bad &= fb_apply(&f) != NULL;
  ok("NaN、无穷大、越界、参数不够、没定义的标记位：13 种坏帧全部拒收，节点上什么都没留下", all_bad && !n[10].anim && !core_animating());

  // 一万个静止节点
  uint64_t cost[2] = {UINT64_MAX, UINT64_MAX};
  for (int k = 0; k < 2; k++) {
    core_reset();
    sc_style(&f, 1, 0, 10, 0, 0, 0, 0, SC_INK);
    for (uint32_t i = 0; i < (k ? 10000u : 10u); i++) sc_node(&f, 100 + i, K_BOX, 1, 1, NULL);
    fb_apply(&f);
    for (int rep = 0; rep < 5; rep++) {
      SC_ANIM(&f, 100, 0, 60000, KEASE_LINEAR, KANIM_OPACITY, 0, sc_f(0), sc_f(1));
      fb_apply(&f);
      uint64_t t = kuaw_now();
      for (int i = 0; i < 20000; i++) m10_step(rep * 65536 + i, NULL);
      uint64_t dt = kuaw_now() - t;
      if (dt < cost[k]) cost[k] = dt;
    }
  }
  printf("   动画走一步：10 个节点时 %.0f 纳秒，1 万个静止节点时 %.0f 纳秒（ASan 版）\n", (double)cost[0] / 20000, (double)cost[1] / 20000);
  ok("1 万个静止节点 + 1 个动画：每一步的开销和只有 10 个节点时一样", cost[1] < cost[0] * 6 + 5 * MS);
  core_reset();
  ok("重置后没有残留的动画", !core_animating());

  // 毛玻璃
  FB_OP(&f, OP_CMD, 601, CMD_WINDOW, WIN_OP_SET_BACKDROP, WIN_BACKDROP_TABBED, 0, 0);
  bool pass = !fb_apply(&f) && cmd_last[1] == CMD_WINDOW && cmd_last[2] == WIN_OP_SET_BACKDROP && cmd_last[3] == WIN_BACKDROP_TABBED;
  FB_OP(&f, OP_CMD, 602, CMD_WINDOW, WIN_OP_SET_BACKDROP, WIN_BACKDROP_MAX, 0, 0);
  ok("毛玻璃材质编号原样交给平台，没定义的编号拒收", pass && fb_apply(&f) != NULL);
  core_reset();
}

static void m11_rich_spans(void) {
  core_reset();
  Fb f = {0};
  sc_style(&f, 1, 1u << S_ALIGN, 320, 200, 0, 0, SC_WHITE, SC_INK); // items-start，让文字节点按自身测量宽度排版
  sc_style(&f, 2, 0, 0, 0, 0, 14, 0, 0x112233ff);                 // 外层普通文字
  sc_style(&f, 3, S_BOLD, 0, 0, 0, 14, 0xfde047ff, 0xef4444ff);   // 红字 + 黄底 + 粗体
  sc_style(&f, 4, S_MONO, 0, 0, 0, 14, 0, 0x2563ebff);            // 蓝字 + 等宽
  sc_style(&f, 5, S_BOLD | S_MONO, 0, 0, 0, 14, 0, 0x10b981ff);   // 绿字 + 粗体等宽
  // "🚀 状态 OK 🎉" = 4(🚀) + 1( ) + 6(状态) + 1( ) + 2(OK) + 1( ) + 4(🎉) = 19 字节
  const char *msg = "\xF0\x9F\x9A\x80 \xE7\x8A\xB6\xE6\x80\x81 OK \xF0\x9F\x8E\x89";
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  sc_node(&f, 11, K_TEXT, 2, 10, msg);
  sc_node(&f, 12, K_INPUT, 2, 10, "abc");
  ok("M11 富文本基础场景创建成功", !fb_apply(&f));
  core_layout(320, 200);
  float w_plain = g_nodes[11].w;

  // UTF-8 → UTF-16 码元增量：4 字节 Emoji 记 2，3 字节汉字记 1，ASCII 记 1
  ok("UTF-8 转 UTF-16 码元增量：4 字节 Emoji 计 2，汉字与 ASCII 计 1",
     core_u8_advance_u16(msg, 19, 0, 4) == 2 &&
     core_u8_advance_u16(msg, 19, 4, 11) == 3 &&
     core_u8_advance_u16(msg, 19, 0, 19) == 11);

  // 合法分段：状态(5..11, 6B) 用 sid=3(FG|BG|BOLD)，OK(12..14, 2B) 用 sid=4(FG|MONO)
  FB_OP(&f, OP_SPANS, 11, 2,
        5, 6, 3 | ((KSPAN_FG | KSPAN_BG | KSPAN_BOLD) << 16),
        12, 2, 4 | ((KSPAN_FG | KSPAN_MONO) << 16));
  ok("合法递增不重叠 OP_SPANS 被接受", !fb_apply(&f) && g_nodes[11].nspan == 2);
  core_layout(320, 200);
  ok("套上粗体与等宽分段后自动触发重测，宽度更新", g_nodes[11].w != w_plain);

  uint32_t fg = 0, bg = 0;
  bool bold = false, mono = false;
  core_span_resolve(&g_nodes[11], &g_nodes[11].spans[0], &fg, &bg, &bold, &mono);
  ok("第 1 段解析：红字 + 黄底 + 粗体，继承外层非等宽", fg == 0xef4444ff && bg == 0xfde047ff && bold && !mono);
  core_span_resolve(&g_nodes[11], &g_nodes[11].spans[1], &fg, &bg, &bold, &mono);
  ok("第 2 段解析：蓝字 + 透明底（未设 KSPAN_BG 不误取盒子底色）+ 等宽，继承外层非粗体", fg == 0x2563ebff && bg == 0 && !bold && mono);

  // 坏帧原子拒收，且原节点已有的 2 段 spans 完好无损
  FB_OP(&f, OP_SPANS, 10, 0); // K_BOX 不允许
  bool r_box = fb_apply(&f) != NULL;
  FB_OP(&f, OP_SPANS, 12, 0); // K_INPUT 不允许
  bool r_inp = fb_apply(&f) != NULL;
  FB_OP(&f, OP_SPANS, 11, 2, 5, 6, 3 | (KSPAN_FG << 16), 10, 2, 4 | (KSPAN_FG << 16)); // 重叠 (10 < 11)
  bool r_ov = fb_apply(&f) != NULL;
  FB_OP(&f, OP_SPANS, 11, 1, 5, 0, 3 | (KSPAN_FG << 16)); // 零长度
  bool r_zero = fb_apply(&f) != NULL;
  FB_OP(&f, OP_SPANS, 11, 1, 5, 2, 999 | (KSPAN_FG << 16)); // 未定义 sid
  bool r_sid = fb_apply(&f) != NULL;
  FB_OP(&f, OP_SPANS, 11, 1, 5, 2, 3 | (0x20u << 16)); // 非法 mask 位
  bool r_mask = fb_apply(&f) != NULL;
  FB_OP(&f, OP_SPANS, 11, 1, 5, 2, 3); // mask == 0
  bool r_m0 = fb_apply(&f) != NULL;
  ok("非文本节点、重叠乱序、零长、未定义 sid、非法 mask 全部拒收且原分段不被破坏",
     r_box && r_inp && r_ov && r_zero && r_sid && r_mask && r_m0 && g_nodes[11].nspan == 2);

  // 主题热切：原地 OP_DEFSTYLE 改 sid=3 的颜色，flush_redo 必须找到只通过 spans 引用 sid=3 的节点 11
  last_damaged = 0;
  sc_style(&f, 3, S_BOLD, 0, 0, 0, 14, 0x334155ff, 0x60a5faff);
  ok("重定义分段引用的 sid（模拟换主题）被接受并标脏宿主节点", !fb_apply(&f) && last_damaged == 11);
  core_span_resolve(&g_nodes[11], &g_nodes[11].spans[0], &fg, &bg, &bold, &mono);
  ok("换主题后无需重发 OP_SPANS，分段前景色与底色即刻同步新值", fg == 0x60a5faff && bg == 0x334155ff);

  // UTF-8 续字节防护与文本缩短裁剪
  uint32_t st = 0, ed = 0;
  KSpan bad_cont = {.start = 1, .len = 3, .sid = 3, .mask = KSPAN_FG}; // 落在 🚀 的第 2 个续字节
  KSpan bad_end = {.start = 0, .len = 2, .sid = 3, .mask = KSPAN_FG};  // 结束在 🚀 中间
  KSpan over_len = {.start = 12, .len = 999, .sid = 4, .mask = KSPAN_FG}; // 超过末尾应安全裁到 19
  ok("core_span_clip 拒绝劈开 UTF-8 多字节字符，并安全裁剪超长尾部",
     !core_span_clip(&g_nodes[11], &bad_cont, &st, &ed) &&
     !core_span_clip(&g_nodes[11], &bad_end, &st, &ed) &&
     core_span_clip(&g_nodes[11], &over_len, &st, &ed) && st == 12 && ed == 19);

  // 外层切换 S_MONO 必须触发 Yoga dirty 重新测量（尽管 Yoga 自身样式表无字体字段）
  sc_node(&f, 13, K_TEXT, 2, 10, "iiiiiiii");
  fb_apply(&f);
  core_layout(320, 200);
  float wi_sans = g_nodes[13].w;
  FB_OP(&f, OP_STYLE, 13, 4); // 切到 S_MONO
  fb_apply(&f);
  core_layout(320, 200);
  float wi_mono = g_nodes[13].w;
  ok("仅切换 S_MONO 等宽标志也会触发 Yoga 重新测量宽度", wi_mono != wi_sans);

  // count = 0 清空分段
  FB_OP(&f, OP_SPANS, 11, 0);
  ok("OP_SPANS count=0 清空分段并触发恢复测量", !fb_apply(&f) && g_nodes[11].nspan == 0 && g_nodes[11].spans == NULL);
  core_layout(320, 200);
  ok("清空分段后宽度恢复为纯文本宽度", near_(g_nodes[11].w, w_plain));
  core_reset();
}

static float dmg_sum_area(const KDamage *d) {
  float a = 0.f;
  for (uint32_t i = 0; i < d->count; i++) a += d->rects[i][2] * d->rects[i][3];
  return a;
}
static bool dmg_disjoint_and_aligned(const KDamage *d, float s, float w, float h) {
  for (uint32_t i = 0; i < d->count; i++) {
    const float *a = d->rects[i];
    if (!(a[2] > 0.f && a[3] > 0.f && a[0] >= -0.001f && a[1] >= -0.001f && a[0] + a[2] <= w + 0.001f && a[1] + a[3] <= h + 0.001f)) return false;
    if (!d->full) {
      float px0 = a[0] * s, py0 = a[1] * s, px1 = (a[0] + a[2]) * s, py1 = (a[1] + a[3]) * s;
      if ((a[0] > 0.f && fabsf(px0 - roundf(px0)) > 0.02f) || (a[1] > 0.f && fabsf(py0 - roundf(py0)) > 0.02f) ||
          (a[0] + a[2] < w && fabsf(px1 - roundf(px1)) > 0.02f) || (a[1] + a[3] < h && fabsf(py1 - roundf(py1)) > 0.02f)) return false;
    }
    for (uint32_t j = i + 1; j < d->count; j++) {
      const float *b = d->rects[j];
      if (a[0] < b[0] + b[2] - 0.001f && a[0] + a[2] > b[0] + 0.001f &&
          a[1] < b[1] + b[3] - 0.001f && a[1] + a[3] > b[1] + 0.001f) return false;
    }
  }
  return true;
}
static bool dmg_covers_rect(const KDamage *d, float x, float y, float w, float h) {
  if (d->full) return true;
  const float pts[5][2] = {{x + 0.5f, y + 0.5f}, {x + w - 0.5f, y + 0.5f}, {x + 0.5f, y + h - 0.5f}, {x + w - 0.5f, y + h - 0.5f}, {x + w * 0.5f, y + h * 0.5f}};
  for (int p = 0; p < 5; p++) {
    bool hit = false;
    for (uint32_t i = 0; i < d->count; i++) {
      const float *r = d->rects[i];
      if (pts[p][0] >= r[0] && pts[p][0] <= r[0] + r[2] && pts[p][1] >= r[1] && pts[p][1] <= r[1] + r[3]) { hit = true; break; }
    }
    if (!hit) return false;
  }
  return true;
}

static void m12_damage_rects(void) {
  const float W = 3840.f, H = 2160.f, VP = W * H;
  core_reset();
  core_scale(1.5f);
  Fb f = {0};
  sc_style(&f, 1, S_GROW, 0, 0, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 0, 0, 0, 0, 0, SC_INK);
  sc_style(&f, 3, 0, 96, 28, 4, 0, 0x2563ebff, SC_WHITE);
  sc_style(&f, 4, 0, 140, 44, 6, 0, 0x0f172aff, SC_WHITE);
  FB_OP(&f, OP_STYLE, 1, 1);
  static const struct { uint32_t wrap, sp_y, row, sp_x, card; int x, y; } spots[5] = {
    {100, 101, 102, 103, 104, 24, 20},
    {110, 111, 112, 113, 114, 140, 20},
    {120, 121, 122, 123, 124, 3680, 24},
    {130, 131, 132, 133, 134, 24, 2080},
    {140, 141, 142, 143, 144, 3680, 2080},
  };
  for (int i = 0; i < 5; i++) {
    uint32_t sy = 20 + (uint32_t)i * 2, sx = 21 + (uint32_t)i * 2;
    sc_style(&f, sy, 0, 0, (float)spots[i].y, 0, 0, 0, SC_INK);
    sc_style(&f, sx, 0, (float)spots[i].x, 1, 0, 0, 0, SC_INK);
    FB_OP(&f, OP_CREATE, spots[i].wrap, K_BOX, 2 | (NF_FLOAT << 16));
    FB_OP(&f, OP_INSERT, 1, spots[i].wrap, 0);
    sc_node(&f, spots[i].sp_y, K_BOX, sy, spots[i].wrap, NULL);
    sc_node(&f, spots[i].row, K_BOX, 2, spots[i].wrap, NULL);
    sc_style(&f, 40 + (uint32_t)i, S_ROW, 0, 0, 0, 0, 0, SC_INK);
    FB_OP(&f, OP_STYLE, spots[i].row, 40 + (uint32_t)i);
    sc_node(&f, spots[i].sp_x, K_BOX, sx, spots[i].row, NULL);
    sc_node(&f, spots[i].card, K_TEXT, 3, spots[i].row, "00:01");
  }
  ok("M12 4K 多角落脏区场景创建成功", !fb_apply(&f));
  core_layout(W, H);

  KDamage d = {0};
  bool init_full = core_take_damage(W, H, &d) && d.full && d.count == 1 && d.rects[0][2] == W && d.rects[0][3] == H;
  bool idle_empty = !core_take_damage(W, H, &d) && d.count == 0;
  ok("首帧标记整窗重绘，取出后静止帧零脏区", init_full && idle_empty);

  sc_text(&f, 104, "00:02");
  fb_apply(&f);
  core_layout(W, H);
  bool one_ok = core_take_damage(W, H, &d) && !d.full && d.count == 1 &&
                dmg_disjoint_and_aligned(&d, 1.5f, W, H) &&
                dmg_covers_rect(&d, g_nodes[104].x, g_nodes[104].y, g_nodes[104].w, g_nodes[104].h) &&
                dmg_sum_area(&d) < VP * 0.001f;
  ok("4K 视口单处角标更新：仅产出 1 个对齐物理像素网格的小脏矩形，重绘面积 < 0.1%", one_ok);

  sc_text(&f, 104, "00:03");
  sc_text(&f, 144, "99.9%");
  fb_apply(&f);
  core_layout(W, H);
  bool two_corners = core_take_damage(W, H, &d) && !d.full && d.count == 2 &&
                     dmg_disjoint_and_aligned(&d, 1.5f, W, H) &&
                     dmg_covers_rect(&d, g_nodes[104].x, g_nodes[104].y, g_nodes[104].w, g_nodes[104].h) &&
                     dmg_covers_rect(&d, g_nodes[144].x, g_nodes[144].y, g_nodes[144].w, g_nodes[144].h) &&
                     dmg_sum_area(&d) < VP * 0.002f && d.bounds[2] > 3500.f;
  ok("左上 + 右下对角同时更新：保持 2 个互不重叠小脏矩形，实际重绘面积 < 0.2%（拒绝对角外包膨胀）", two_corners);

  for (int i = 0; i < 5; i++) sc_text(&f, spots[i].card, "NEW");
  fb_apply(&f);
  core_layout(W, H);
  bool five_merged = core_take_damage(W, H, &d) && !d.full && d.count == 4 &&
                     dmg_disjoint_and_aligned(&d, 1.5f, W, H) &&
                     dmg_sum_area(&d) < VP * 0.005f;
  for (int i = 0; i < 5; i++)
    five_merged &= dmg_covers_rect(&d, g_nodes[spots[i].card].x, g_nodes[spots[i].card].y, g_nodes[spots[i].card].w, g_nodes[spots[i].card].h);
  ok("5 处并发更新自动按最小空白膨胀归并为 4 个两两不相交脏矩形，总重绘面积 < 0.5%", five_merged);

  sc_style(&f, 50, 0, 0, 600, 0, 0, 0, SC_INK);
  sc_style(&f, 51, S_ROW, 0, 0, 0, 0, 0, SC_INK);
  sc_style(&f, 52, 0, 800, 1, 0, 0, 0, SC_INK);
  FB_OP(&f, OP_CREATE, 500, K_BOX, 2 | (NF_FLOAT << 16));
  FB_OP(&f, OP_INSERT, 1, 500, 0);
  sc_node(&f, 501, K_BOX, 50, 500, NULL);
  sc_node(&f, 502, K_BOX, 51, 500, NULL);
  sc_node(&f, 503, K_BOX, 52, 502, NULL);
  sc_node(&f, 504, K_BOX, 4, 502, NULL);
  sc_node(&f, 505, K_TEXT, 2, 504, "气泡提示");
  fb_apply(&f);
  core_layout(W, H);
  float tx = g_nodes[504].x, ty = g_nodes[504].y, tw = g_nodes[504].w, th = g_nodes[504].h;
  bool tip_mount = fabsf(g_nodes[500].w - W) < 1.f && fabsf(g_nodes[500].h - H) < 1.f &&
                   core_take_damage(W, H, &d) && !d.full && d.count == 1 &&
                   dmg_covers_rect(&d, tx, ty, tw, th) && dmg_sum_area(&d) < VP * 0.002f;
  FB_OP(&f, OP_STYLE, 504, 4 | (NF_HIDE << 16));
  fb_apply(&f);
  core_layout(W, H);
  bool tip_hide = core_take_damage(W, H, &d) && !d.full && d.count == 1 &&
                  dmg_covers_rect(&d, tx, ty, tw, th) && dmg_sum_area(&d) < VP * 0.002f;
  FB_OP(&f, OP_STYLE, 504, 4);
  fb_apply(&f);
  core_layout(W, H);
  core_take_damage(W, H, &d);
  FB_OP(&f, OP_REMOVE, 500);
  fb_apply(&f);
  core_layout(W, H);
  bool tip_rm = core_take_damage(W, H, &d) && !d.full && d.count == 1 &&
                dmg_covers_rect(&d, tx, ty, tw, th) && dmg_sum_area(&d) < VP * 0.002f;
  ok("4K 透明 NF_FLOAT 浮层挂载、NF_HIDE 隐藏与 OP_REMOVE 卸载均精准覆盖气泡卡新旧区且面积 < 0.2%", tip_mount && tip_hide && tip_rm);

  float c0x = g_nodes[104].x, c0y = g_nodes[104].y, c0w = g_nodes[104].w, c0h = g_nodes[104].h;
  SC_ANIM(&f, 104, 0, 100, KEASE_LINEAR, KANIM_TX | KANIM_SCALE, 0, sc_f(180.f), sc_f(0.f), sc_f(0.5f), sc_f(1.f));
  bool anim_ok = !fb_apply(&f);
  bool anim_f0 = anim_ok && core_take_damage(W, H, &d) && !d.full &&
                 dmg_covers_rect(&d, c0x, c0y, c0w, c0h) &&
                 dmg_covers_rect(&d, c0x + c0w * 0.25f + 180.f, c0y + c0h * 0.25f, c0w * 0.5f, c0h * 0.5f) &&
                 dmg_sum_area(&d) < VP * 0.005f;
  bool nl = false;
  m10_step(0, &nl);
  core_take_damage(W, H, &d);
  float pre_b[4], pre_c[4], post_b[4];
  core_box(104, pre_b, pre_c);
  m10_step(50, &nl);
  core_box(104, post_b, pre_c);
  bool anim_mid = core_take_damage(W, H, &d) && !d.full &&
                  dmg_covers_rect(&d, pre_b[0], pre_b[1], pre_b[2], pre_b[3]) &&
                  dmg_covers_rect(&d, post_b[0], post_b[1], post_b[2], post_b[3]);
  float pb[4], pc[4];
  bool nested_pbox = core_paint_box(100, pb, pc) && pb[0] <= post_b[0] + 0.01f && pb[0] + pb[2] >= post_b[0] + post_b[2] - 0.01f;
  m10_step(100, &nl);
  core_take_damage(W, H, &d);
  ok("OP_ANIM 帧 0 原位残影覆盖、步进新旧双框合并与父级 core_paint_box 嵌套变形传播全准确", anim_f0 && anim_mid && nested_pbox);

  sc_style(&f, 1, S_GROW, 0, 0, 0, 0, 0x0b1120ffu, SC_WHITE);
  fb_apply(&f);
  core_layout(W, H);
  bool theme_full = core_take_damage(W, H, &d) && d.full && d.count == 1;
  ok("根节点页面底色切换（换主题）自动升级为整窗脏区", theme_full);

  // 重复发送相同参数的 OP_SPLIT 不得污染整块分栏容器脏区
  core_reset();
  scene_m2();
  core_layout(640, 320);
  core_take_damage(640, 320, &d);
  Fb sp_same = {0};
  FB_OP(&sp_same, OP_SPLIT, SC_M2_SPLIT, sc_f(240.f), sc_f(140.f), sc_f(160.f));
  bool sp_noop = !fb_apply(&sp_same) && !core_layout(640, 320) && !core_take_damage(640, 320, &d);
  ok("重复发送相同参数的 OP_SPLIT 幂等零脏区（不误触发整块分栏重绘）", sp_noop);

  // ScrollView 内部带 padding 子节点内容增高越过视口高度时，自动标脏右侧 12 DIP 自绘滚动条窄带（防增量画布漏画新滚动条滑块）
  core_reset();
  Fb fs = {0};
  sc_style(&fs, 1, 0, 1000, 600, 0, 0, SC_WHITE, SC_INK);
  sc_style(&fs, 2, 0, 400, 200, 12, 0, SC_WHITE, SC_INK);
  sc_style(&fs, 3, 0, 360, 40, 0, 0, 0xeeeeeeffu, SC_INK);
  sc_style(&fs, 4, 0, 360, 600, 0, 0, 0xeeeeeeffu, SC_INK);
  sc_node(&fs, 10, K_SCROLL, 2, 1, NULL);
  sc_node(&fs, 11, K_BOX, 3, 10, NULL);
  fb_apply(&fs);
  core_layout(1000, 600);
  core_take_damage(1000, 600, &d);
  FB_OP(&fs, OP_STYLE, 11, 4);
  fb_apply(&fs);
  core_layout(1000, 600);
  bool sb_dmg = core_take_damage(1000, 600, &d) && !d.full && dmg_covers_rect(&d, 392.f, 4.f, 5.f, 40.f);
  ok("ScrollView 子内容高度越过视口触发滚动条现身时，右侧滚动条窄带自动纳入局部脏矩形", sb_dmg);
  core_reset();
}

static void m13_selection_and_drop(void) {
#if UINTPTR_MAX == 0xffffffffffffffffULL
  ok("M13 节点结构体零字节膨胀（64 位下 sizeof(Node) 恒为 184 B，较 M12 零新增字段）", sizeof(Node) == 184);
#endif
  core_reset();
  core_scale(1.0f);

  // 1. UTF-8 码点对齐与 UTF-16 代理对反查（含 4 字节 Emoji 与 3 字节汉字）
  const char *u8 = "A\xF0\x9F\x9A\x80\xE4\xB8\xADZ"; // A(0..1) 🚀(1..5, u16 1..3) 中(5..8, u16 3..4) Z(8..9, u16 4..5)
  uint32_t ulen = (uint32_t)strlen(u8);
  bool snap_ok = core_u8_snap(u8, ulen, 0) == 0 &&
                 core_u8_snap(u8, ulen, 1) == 1 &&
                 core_u8_snap(u8, ulen, 2) == 1 &&
                 core_u8_snap(u8, ulen, 4) == 1 &&
                 core_u8_snap(u8, ulen, 5) == 5 &&
                 core_u8_snap(u8, ulen, 7) == 5 &&
                 core_u8_snap(u8, ulen, 99) == ulen;
  bool u16_ok = core_u16_to_u8(u8, ulen, 0) == 0 &&
                core_u16_to_u8(u8, ulen, 1) == 1 &&
                core_u16_to_u8(u8, ulen, 2) == 1 && // 落在代理对中间自动对齐码点起点
                core_u16_to_u8(u8, ulen, 3) == 5 &&
                core_u16_to_u8(u8, ulen, 4) == 8 &&
                core_u16_to_u8(u8, ulen, 5) == 9;
  ok("core_u8_snap 与 core_u16_to_u8 在 ASCII / 汉字 / Emoji 代理对边界上零劈裂对齐", snap_ok && u16_ok);

  // 2. NF_SELECT 祖先继承（含蓝图实例子树）、NF_CLICK 按钮优先级、CUR_IBEAM 光标与拖选/双击/三击/Shift+Click
  Fb f = {0};
  sc_style(&f, 1, 0, 480, 320, 10, 8, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 360, 0, 0, 6, SC_WHITE, SC_INK);
  sc_style(&f, 3, 0, 120, 28, 4, 0, 0x2563ebffu, SC_WHITE);
  sc_style(&f, 4, 1u << S_BORDER, 200, 28, 4, 0, SC_WHITE, SC_INK);
  FB_OP(&f, OP_CREATE, 10, K_BOX, 1 | (NF_SELECT << 16));
  FB_OP(&f, OP_INSERT, 1, 10, 0);
  sc_node(&f, 11, K_TEXT, 2, 10, "host_api 200 中文选词 OK");
  FB_OP(&f, OP_CREATE, 12, K_BUTTON, 3 | (NF_CLICK << 16));
  FB_OP(&f, OP_INSERT, 10, 12, 0);
  sc_text(&f, 12, "操作按钮");
  sc_node(&f, 13, K_INPUT, 4, 10, "可编辑框");
  sc_node(&f, 20, K_TEXT, 2, 1, "普通不可选文本");
  bp_card(&f, 1, "蓝图标签");
  FB_OP(&f, OP_INST, 1, 30, 10, 0);
  fb_s(&f, "蓝图值_42");
  ok("M13 文本选区与蓝图继承场景创建成功", !fb_apply(&f));
  core_layout(480, 320);

  bool inherit_ok = core_is_selectable(11) && core_is_selectable(31) && core_is_selectable(32) &&
                    !core_is_selectable(12) && !core_is_selectable(13) && !core_is_selectable(20);
  bool cursor_ok = core_cursor(g_nodes[11].x + 8.f, g_nodes[11].y + 6.f) == CUR_IBEAM &&
                   core_cursor(g_nodes[31].x + 4.f, g_nodes[31].y + 4.f) == CUR_IBEAM &&
                   core_cursor(g_nodes[12].x + 8.f, g_nodes[12].y + 8.f) == CUR_ARROW &&
                   core_cursor(g_nodes[20].x + 8.f, g_nodes[20].y + 6.f) == CUR_ARROW;
  ok("NF_SELECT 支持跨容器与蓝图子树继承，且按钮/输入框优先保留自身交互与光标", inherit_ok && cursor_ok);

  // 按下拖拽选区 + Shift+Click 扩选 + Mod+C 静默写剪贴板 + CMD_SEL_GET 查询（默认 13px 字号在 stubs.h 中每字节宽 6.5px）
  KDamage d = {0};
  core_take_damage(480, 320, &d);
  uint32_t hid = 0;
  bool nl = false;
  float ty = g_nodes[11].y + 6.f;
  int act = core_pointer_down(g_nodes[11].x + 1.f, ty, &hid, &nl);
  core_pointer_move(g_nodes[11].x + 52.f, ty, &nl); // 8 个 ASCII 字符（8 * 6.5px = 52px -> "host_api"）
  core_pointer_up(g_nodes[11].x + 52.f, ty);
  uint32_t sl = 0, sh = 0, sn = 0, slen = 0;
  const char *stxt = core_selected_text(&slen, &sn);
  bool drag_sel_ok = act == DOWN_SELECT && hid == 11 && core_selection_range(11, &sl, &sh) &&
                     sn == 11 && slen == 8 && sl == 0 && sh == 8 && stxt && !strncmp(stxt, "host_api", 8);
  bool partial_dmg = core_take_damage(480, 320, &d) && !d.full && d.count == 1;

  // 右键不清空选区，方便业务弹出复制菜单读取 CMD_SEL_GET
  core_context(g_nodes[11].x + 16.f, ty);
  Fb sg = {0};
  ev_n = 0;
  sc_cmd(&sg, 701, CMD_SEL_GET, 0, 0, "");
  bool sel_get_ok = !fb_apply(&sg) && ev_n == 1 && ev_last[0] == EV_REPLY && ev_last[1] == 701 &&
                    ev_last[2] == 1 && !strcmp(ev_text, "host_api");

  // Mod+C 静默直写系统剪贴板（0 条 EV_REPLY 事件干扰业务）
  ev_n = 0;
  bool copy_ok = core_key("c", KMOD_PRIMARY) && ev_n == 0 && clip_text && !strcmp(clip_text, "host_api");

  // Shift+Click 扩选到 "host_api 200"（12 字节 * 6.5px = 78px）
  core_set_mods(KMOD_SHIFT);
  core_pointer_down(g_nodes[11].x + 78.f, ty, &hid, &nl);
  core_pointer_up(g_nodes[11].x + 78.f, ty);
  core_set_mods(0);
  bool shift_ext_ok = core_selection_range(11, &sl, &sh) && sl == 0 && sh == 12;
  ok("拖选字符级命中、局部脏矩形标脏、右键保留选区、CMD_SEL_GET 与 Mod+C 静默复制全准确",
     drag_sel_ok && partial_dmg && sel_get_ok && copy_ok && shift_ext_ok);

  // 双击选词（ASCII 标识符 & 连续汉字词组）与三击全选、Mod+A、Escape、输入框互斥
  core_clear_selection();
  usleep(460000); // 重置多击计时窗
  float cjk_x = g_nodes[11].x + 18.f * 6.5f; // 落在 "中文选词" 内部（字节 13..25）
  core_pointer_down(cjk_x, ty, &hid, &nl);
  core_pointer_up(cjk_x, ty);
  core_pointer_down(cjk_x, ty, &hid, &nl);
  core_pointer_up(cjk_x, ty);
  bool dbl_cjk_ok = core_selection_range(11, &sl, &sh) && sl == 13 && sh == 25;
  core_pointer_down(cjk_x, ty, &hid, &nl);
  core_pointer_up(cjk_x, ty);
  bool tri_all_ok = core_selection_range(11, &sl, &sh) && sl == 0 && sh == g_nodes[11].len;
  bool esc_clr_ok = core_key("Escape", 0) && core_selected_text(&slen, &sn)[0] == 0 && slen == 0 && sn == 0;
  core_select_range(11, 0, 4);
  // 点击普通动作按钮（如工具栏"智能复制"）时不提前抹掉静态文本选区，点击空白背景才清空选区
  core_pointer_down(g_nodes[12].x + 8.f, g_nodes[12].y + 8.f, &hid, &nl);
  core_pointer_up(g_nodes[12].x + 8.f, g_nodes[12].y + 8.f);
  bool btn_keeps_sel = core_selection_range(11, &sl, &sh) && sl == 0 && sh == 4;
  core_pointer_down(470.f, 310.f, &hid, &nl);
  core_pointer_up(470.f, 310.f);
  bool blank_clears_sel = core_selected_text(&slen, &sn)[0] == 0 && sn == 0;
  core_select_range(11, 0, 4);
  bool moda_ok = core_key("a", KMOD_PRIMARY) && core_selection_range(11, &sl, &sh) && sl == 0 && sh == g_nodes[11].len;
  field_enter(13);
  bool input_clears_sel = g_field == 13 && core_selected_text(&slen, &sn)[0] == 0 && sn == 0;
  field_leave(true);
  core_select_range(11, 0, 8);
  sc_text(&f, 11, "更新后文本自动清空旧选区");
  fb_apply(&f);
  bool text_mut_clears = core_selected_text(&slen, &sn)[0] == 0 && sn == 0;
  ok("双击选词（中日韩/ASCII 分段）、三击整段、按钮点击保留选区、空白点击/Esc/输入框获焦/文本更新清理全准确",
     dbl_cjk_ok && tri_all_ok && esc_clr_ok && btn_keeps_sel && blank_clears_sel && moda_ok && input_clears_sel && text_mut_clears);

  // 3. EV_DROP 外部文件拖放命中、多路径拼接与 CMD_MODAL 模态隔离防穿透
  ev_n = 0;
  const char *paths = "/tmp/a.json\n/tmp/目录 b/抓包.json";
  bool drop_hit_ok = core_file_drop(DROP_DROP, g_nodes[11].x + 10.f, g_nodes[11].y + 4.f, paths, (uint32_t)strlen(paths)) &&
                     ev_n == 1 && ev_last[0] == EV_DROP && ev_last[1] == 11 && ev_last[2] == DROP_DROP &&
                     strstr(ev_text, "\n/tmp/a.json\n/tmp/目录 b/抓包.json") != NULL;
  bool drop_bad_rejected = !core_file_drop(0, 10.f, 10.f, paths, 5) && !core_file_drop(DROP_DROP, 10.f, 10.f, "", 0);

  // 开启模态对话框后，拖到背景节点上的文件不得穿透给背景节点，必须钳制到模态根
  FB_OP(&f, OP_CREATE, 90, K_BOX, 1 | (NF_FLOAT << 16));
  FB_OP(&f, OP_INSERT, 1, 90, 0);
  sc_node(&f, 91, K_BOX, 3, 90, NULL);
  sc_cmd(&f, 702, CMD_MODAL, 91, 0, "");
  fb_apply(&f);
  core_layout(480, 320);
  ev_n = 0;
  bool modal_clamped = core_file_drop(DROP_OVER, g_nodes[11].x + 10.f, g_nodes[11].y + 4.f, "", 0) &&
                       ev_n == 1 && ev_last[0] == EV_DROP && ev_last[1] == 91 && ev_last[2] == DROP_OVER;
  ok("core_file_drop 精准命中可见节点、保留多文件 UTF-8 路径并在模态锁定期严密防背景穿透",
     drop_hit_ok && drop_bad_rejected && modal_clamped);
  core_reset();
}

static int g_ut_wv_msg_n, g_ut_wv_load_n, g_ut_wv_err_n;
static char g_ut_wv_last_msg[256];
static void ut_on_wv_event(const char *ext, const char *ev, const char *json, size_t jlen) {
  if (!ext || strcmp(ext, "webview") != 0) return;
  if (ev && !strcmp(ev, "message")) {
    g_ut_wv_msg_n++;
    size_t cp = jlen < sizeof g_ut_wv_last_msg - 1 ? jlen : sizeof g_ut_wv_last_msg - 1;
    if (cp && json) memcpy(g_ut_wv_last_msg, json, cp);
    g_ut_wv_last_msg[cp] = 0;
  } else if (ev && !strcmp(ev, "load")) {
    g_ut_wv_load_n++;
  } else if (ev && !strcmp(ev, "error")) {
    g_ut_wv_err_n++;
  }
}

static void m16_webview_ext(void) {
  kuaw_ext_shutdown();
  core_reset();
  g_ut_done_cnt = 0;
  g_ut_wv_msg_n = g_ut_wv_load_n = g_ut_wv_err_n = 0;
  g_ut_wv_last_msg[0] = 0;
  kuaw_ext_set_event_sink(ut_on_wv_event);

  bool reg_ok = kuaw_ext_register(kuaw_ext_webview());
  KuawExtResult ir = {0};
  bool info_ok = reg_ok && kuaw_ext_call_sync("webview", "info", "", 0, NULL, 0, &ir) &&
                 ir.text && strstr(ir.text, "\"backend\":\"headless\"") != NULL &&
                 strstr(ir.text, "\"instances\":0") != NULL;
  kuaw_ext_result_dispose(&ir);

  // 禁止直接挂在根节点 1 上
  KuawExtResult bad_root = {0};
  bool reject_root = !ut_call_async_once("webview", "create", "1\t\nabout:blank\n\n", NULL, 0, &bad_root);
  kuaw_ext_result_dispose(&bad_root);
  ok("M16 ext-webview 注册、后端探测与根节点护栏校验通过", info_ok && reject_root);

  // 构造可滚动裁剪区（高度 120）承载高度 200 的 WebView 节点 22，外加模态层节点 90 -> 91 承载弹窗内 WebView 节点 92
  Fb f = {0};
  sc_style(&f, 1, 0, 640, 400, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 400, 120, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 3, 0, 360, 200, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 4, 0, 300, 180, 0, 0, SC_WHITE, SC_INK);
  sc_node(&f, 20, K_BOX, 1, 1, NULL);
  sc_node(&f, 21, K_SCROLL, 2, 20, NULL);
  sc_node(&f, 22, K_BOX, 3, 21, NULL);
  FB_OP(&f, OP_CREATE, 90, K_BOX, 1 | (NF_FLOAT << 16));
  FB_OP(&f, OP_INSERT, 1, 90, 0);
  sc_node(&f, 91, K_BOX, 4, 90, NULL);
  sc_node(&f, 92, K_BOX, 4, 91, NULL);
  fb_apply(&f);
  core_layout(640, 400);

  const char *init_html = "<!doctype html><html><head><title>OAuth 登录页</title></head><body>授权确认<script>window.kuaw.postMessage('ready-1')</script></body></html>";
  KuawExtResult cr1 = {0};
  bool c1_ok = ut_call_async_once("webview", "create", "22\tKuawTestUA/2.3\n\n\nwindow.__boot=1;",
                                  (const uint8_t *)init_html, strlen(init_html), &cr1) &&
               cr1.text && atoi(cr1.text) > 0;
  int wv1 = c1_ok ? atoi(cr1.text) : 0;
  kuaw_ext_result_dispose(&cr1);
  field_sync();

  char cmd_buf[256];
  snprintf(cmd_buf, sizeof cmd_buf, "%d\ndocument.title", wv1);
  KuawExtResult er_tit = {0};
  bool tit_ok = ut_call_async_once("webview", "eval", cmd_buf, NULL, 0, &er_tit) &&
                er_tit.text && !strcmp(er_tit.text, "\"OAuth 登录页\"");
  kuaw_ext_result_dispose(&er_tit);

  setlocale(LC_NUMERIC, "de_DE.UTF-8");
  snprintf(cmd_buf, sizeof cmd_buf, "%d\n1.5 + 2.25", wv1);
  KuawExtResult er_num = {0};
  ok("M16 德语区域下网页算出来的小数还是合法 JSON", ut_call_async_once("webview", "eval", cmd_buf, NULL, 0, &er_num) && er_num.text && !strcmp(er_num.text, "3.75"));
  kuaw_ext_result_dispose(&er_num);
  setlocale(LC_NUMERIC, "en_US.UTF-8");

  snprintf(cmd_buf, sizeof cmd_buf, "%d\nnavigator.userAgent", wv1);
  KuawExtResult er_ua = {0};
  bool ua_ok = ut_call_async_once("webview", "eval", cmd_buf, NULL, 0, &er_ua) &&
               er_ua.text && !strcmp(er_ua.text, "\"KuawTestUA/2.3\"");
  kuaw_ext_result_dispose(&er_ua);

  // 宿主 -> 页面 postMessage + 页面 -> 宿主 postMessage + data:text/html;base64 导航与历史栈前进后退
  snprintf(cmd_buf, sizeof cmd_buf, "%d\n{\"token\":\"abc\"}", wv1);
  KuawExtResult pm_r = {0};
  bool pm_ok = ut_call_async_once("webview", "postMessage", cmd_buf, NULL, 0, &pm_r);
  kuaw_ext_result_dispose(&pm_r);

  snprintf(cmd_buf, sizeof cmd_buf, "%d\nwindow.__lastHostMessage", wv1);
  KuawExtResult er_hm = {0};
  bool hm_ok = ut_call_async_once("webview", "eval", cmd_buf, NULL, 0, &er_hm) &&
               er_hm.text && strstr(er_hm.text, "token") != NULL;
  kuaw_ext_result_dispose(&er_hm);

  const char *page2 = "<html><head><title>回调完成</title></head><body>ok</body></html>";
  char b64[256];
  kuaw_base64_encode((const uint8_t *)page2, strlen(page2), b64);
  char nav_arg[384];
  snprintf(nav_arg, sizeof nav_arg, "%d\ndata:text/html;base64,%s", wv1, b64);
  KuawExtResult nr = {0};
  bool nav_ok = ut_call_async_once("webview", "navigate", nav_arg, NULL, 0, &nr);
  kuaw_ext_result_dispose(&nr);

  snprintf(cmd_buf, sizeof cmd_buf, "%d", wv1);
  KuawExtResult bk_r = {0}, fw_r = {0};
  bool back_ok = ut_call_async_once("webview", "goBack", cmd_buf, NULL, 0, &bk_r) && bk_r.text && !strcmp(bk_r.text, "1");
  kuaw_ext_result_dispose(&bk_r);
  bool fwd_ok = ut_call_async_once("webview", "goForward", cmd_buf, NULL, 0, &fw_r) && fw_r.text && !strcmp(fw_r.text, "1");
  kuaw_ext_result_dispose(&fw_r);

  // 非法协议触发 error 事件，JS throw 异常返回失败状态
  char bad_nav[64];
  snprintf(bad_nav, sizeof bad_nav, "%d\nftp:bad", wv1);
  KuawExtResult bnr = {0};
  (void)ut_call_async_once("webview", "navigate", bad_nav, NULL, 0, &bnr);
  kuaw_ext_result_dispose(&bnr);

  snprintf(cmd_buf, sizeof cmd_buf, "%d\nthrow new Error('denied')", wv1);
  KuawExtResult thr = {0};
  bool throw_caught = !ut_call_async_once("webview", "eval", cmd_buf, NULL, 0, &thr) &&
                      thr.text && strstr(thr.text, "denied") != NULL;
  kuaw_ext_result_dispose(&thr);

  ok("M16 HTML/data-base64 导航、标题与 UA 读取、双向 postMessage、前进后退历史栈及异常捕获全准确",
     c1_ok && tit_ok && ua_ok && pm_ok && hm_ok && nav_ok && back_ok && fwd_ok &&
     g_ut_wv_msg_n >= 1 && strstr(g_ut_wv_last_msg, "ready-1") != NULL && g_ut_wv_load_n >= 3 && g_ut_wv_err_n == 1 && throw_caught);

  // ScrollView 裁剪与 CMD_MODAL 模态遮挡：背景 WebView(22) 被自动隐藏，弹窗内 WebView(92) 保持可见
  core_scroll(21, 50.f);
  field_sync();
  snprintf(cmd_buf, sizeof cmd_buf, "%d", wv1);
  KuawExtResult ins1 = {0};
  bool clip_ok = ut_call_async_once("webview", "inspect", cmd_buf, NULL, 0, &ins1) &&
                 ins1.text && strstr(ins1.text, "\"clipH\":120.0") != NULL &&
                 strstr(ins1.text, "\"visible\":true") != NULL;
  kuaw_ext_result_dispose(&ins1);

  KuawExtResult cr2 = {0};
  bool c2_ok = ut_call_async_once("webview", "create", "92\t\nabout:blank\n\n", NULL, 0, &cr2) && cr2.text;
  int wv2 = c2_ok ? atoi(cr2.text) : 0;
  kuaw_ext_result_dispose(&cr2);

  Fb mf = {0};
  sc_cmd(&mf, 801, CMD_MODAL, 91, 0, "");
  fb_apply(&mf);

  KuawExtResult ins_bg = {0}, ins_fg = {0};
  snprintf(cmd_buf, sizeof cmd_buf, "%d", wv1);
  bool bg_hidden = ut_call_async_once("webview", "inspect", cmd_buf, NULL, 0, &ins_bg) &&
                   ins_bg.text && strstr(ins_bg.text, "\"occludedByModal\":true") != NULL &&
                   strstr(ins_bg.text, "\"visible\":false") != NULL;
  kuaw_ext_result_dispose(&ins_bg);

  snprintf(cmd_buf, sizeof cmd_buf, "%d", wv2);
  bool fg_shown = ut_call_async_once("webview", "inspect", cmd_buf, NULL, 0, &ins_fg) &&
                  ins_fg.text && strstr(ins_fg.text, "\"occludedByModal\":false") != NULL &&
                  strstr(ins_fg.text, "\"visible\":true") != NULL;
  kuaw_ext_result_dispose(&ins_fg);

  // 解除模态后背景 WebView 立即恢复可见；移除宿主子树节点 20 时自动回收关联 WebView 实例
  Fb uf = {0};
  sc_cmd(&uf, 802, CMD_MODAL, 0, 0, "");
  fb_apply(&uf);
  KuawExtResult ins_res = {0};
  snprintf(cmd_buf, sizeof cmd_buf, "%d", wv1);
  bool bg_restored = ut_call_async_once("webview", "inspect", cmd_buf, NULL, 0, &ins_res) &&
                     ins_res.text && strstr(ins_res.text, "\"visible\":true") != NULL;
  kuaw_ext_result_dispose(&ins_res);

  Fb rf = {0};
  FB_OP(&rf, OP_REMOVE, 20);
  FB_OP(&rf, OP_REMOVE, 90);
  fb_apply(&rf);

  KuawExtResult ir_after = {0};
  bool auto_dropped = kuaw_ext_call_sync("webview", "info", "", 0, NULL, 0, &ir_after) &&
                      ir_after.text && strstr(ir_after.text, "\"instances\":0") != NULL;
  kuaw_ext_result_dispose(&ir_after);

  ok("M16 ScrollView 裁剪几何同步、CMD_MODAL 背景遮挡隐藏与弹窗内放行、OP_REMOVE 自动析构零残留",
     clip_ok && c2_ok && bg_hidden && fg_shown && bg_restored && auto_dropped);

  kuaw_ext_set_event_sink(NULL);
  kuaw_ext_shutdown();
  core_reset();
}

static void m17_mobile_keyboard_lifecycle_share(void) {
  core_reset();
  // 1. 短表单 ScrollView（内容总高 620 < 容器高 740）：软键盘展开 320 DIP 后，底部输入框自动上滚至键盘上方 12 DIP，收起键盘后自动夹回 0
  Fb f = {0};
  sc_style(&f, 1, 0, 390, 844, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 390, 44, 0, 0, 0xf1f5f9ffu, SC_INK);
  sc_style(&f, 3, 0, 390, 740, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 4, 0, 358, 510, 0, 0, 0xf8fafcffu, SC_INK);
  sc_style(&f, 5, (1u << S_BORDER) | (6u << S_RADIUS), 358, 44, 8, 6, SC_WHITE, SC_INK);
  sc_node(&f, 20, K_BOX, 1, 1, NULL);
  sc_node(&f, 21, K_BOX, 2, 20, NULL);
  sc_node(&f, 22, K_SCROLL, 3, 20, NULL);
  sc_node(&f, 23, K_INPUT, 5, 22, "顶部账号");
  sc_node(&f, 24, K_BOX, 4, 22, NULL);
  sc_node(&f, 25, K_INPUT, 5, 22, "底部备注");
  fb_apply(&f);
  core_layout(390, 844);

  float b0[4] = {0}, cl0[4] = {0};
  bool pre_ok = core_rest_box(25, b0, cl0) && core_scroll_pos(22) == 0.f && b0[1] > 580.f;
  field_enter(25);
  ev_n = 0;
  core_keyboard_inset(320.f);
  core_layout(390, 844);
  field_sync();
  float b1[4] = {0}, cl1[4] = {0};
  bool kb_open_ok = core_keyboard_height() == 320.f && core_scroll_pos(22) > 100.f &&
                    core_rest_box(25, b1, cl1) && (b1[1] + b1[3]) <= (844.f - 320.f - 11.5f) &&
                    ev_last[0] == EV_VIEWPORT && strstr(ev_text, ",320.0") != NULL;

  // 软键盘已展开状态下切换焦点至顶部输入框 23，再切回底部输入框 25：field_enter 即刻驱动双向自动避让
  field_enter(23);
  float bt[4] = {0}, clt[4] = {0}, sb[4] = {0}, scl[4] = {0};
  bool switch_top_ok = core_scroll_pos(22) == 0.f && core_rest_box(23, bt, clt) && core_rest_box(22, sb, scl) &&
                       bt[1] >= sb[1] - 0.1f && (bt[1] + bt[3]) <= (844.f - 320.f - 11.5f);
  field_enter(25);
  float bb[4] = {0}, clb[4] = {0};
  bool switch_bot_ok = core_rest_box(25, bb, clb) && (bb[1] + bb[3]) <= (844.f - 320.f - 11.5f);

  // 收起软键盘：短表单额外避让余量消除，ScrollView 自动归位 0.0 且视口恢复 7 字段无键盘态
  ev_n = 0;
  core_keyboard_inset(0.f);
  core_layout(390, 844);
  field_sync();
  bool kb_close_ok = core_keyboard_height() == 0.f && core_scroll_pos(22) == 0.f &&
                     ev_n >= 1 && ev_last[0] == EV_VIEWPORT && strstr(ev_text, ",320.0") == NULL;
  ok("M17 软键盘高度上报与短表单 ScrollView 聚焦输入框双向自动避让/收起归位全准确",
     pre_ok && kb_open_ok && switch_top_ok && switch_bot_ok && kb_close_ok);

  // 2. EV_LIFECYCLE 前后台状态机：进后台自动取消未闭合触屏按下态，连续同态去重，memory-warning 不去重
  FB_OP(&f, OP_CREATE, 26, K_BUTTON, 2 | (NF_CLICK << 16));
  FB_OP(&f, OP_INSERT, 20, 26, 22);
  sc_text(&f, 26, "提交");
  fb_apply(&f);
  core_layout(390, 844);
  uint32_t out_id = 0;
  core_touch_down(g_nodes[26].x + 20.f, g_nodes[26].y + 16.f, 1000000ull, &out_id);
  bool was_down = out_id == 26;
  ev_n = 0;
  core_lifecycle(LIFE_BACKGROUND);
  bool bg_ok = ev_n == 1 && ev_last[0] == EV_LIFECYCLE && ev_last[2] == LIFE_BACKGROUND &&
               !strcmp(ev_text, "background") && g_down_node == 0;
  core_lifecycle(LIFE_BACKGROUND);
  bool dedup_ok = ev_n == 1;
  core_lifecycle(LIFE_MEMORY_WARNING);
  core_lifecycle(LIFE_MEMORY_WARNING);
  bool mem_warn_ok = ev_n == 3 && ev_last[2] == LIFE_MEMORY_WARNING && !strcmp(ev_text, "memory-warning");
  core_lifecycle(LIFE_ACTIVE);
  bool fg_ok = ev_n == 4 && ev_last[2] == LIFE_ACTIVE && !strcmp(ev_text, "active");
  ok("M17 EV_LIFECYCLE 进后台自动打断触屏手势、连续同态去重与内存告警即时派发通过",
     was_down && bg_ok && dedup_ok && mem_warn_ok && fg_ok);

  // 3. CMD_SHARE 原生系统分享面板指令载荷透传
  const char *share_wire = "导出报表\n/share/report\n/tmp/a.csv\t/tmp/b.png\n第一行摘要\n第二行详情";
  sc_cmd(&f, 917, CMD_SHARE, 0xffffffffu, 0xffffffffu, share_wire);
  fb_apply(&f);
  bool share_ok = cmd_last[0] == 917 && cmd_last[1] == CMD_SHARE &&
                  !strcmp(cmd_text, share_wire) &&
                  ev_last[0] == EV_REPLY && ev_last[1] == 917 && ev_last[2] == 1 &&
                  !strcmp(ev_text, "stub.share");
  ok("M17 CMD_SHARE 系统分享多行 UTF-8 与多文件载荷二进制帧透传准确", share_ok);
  core_reset();
}

static void m21_m23_system_and_pty_ext(void) {
  core_reset();
  // 1. M21 C 边界 URL 白名单、CMD_SHELL / CMD_ALERT / WIN_OP_* 协议防篡改与合法帧透传
  bool url_guard = kuaw_safe_ext_url("https://github.com/uxiew/kuaw", 29) &&
                   kuaw_safe_ext_url("mailto:dev@example.com", 22) &&
                   !kuaw_safe_ext_url("javascript:alert(1)", 19) &&
                   !kuaw_safe_ext_url("file:///etc/passwd", 18) &&
                   !kuaw_safe_ext_url("data:text/html,<h1>x</h1>", 25) &&
                   !kuaw_safe_ext_url("https://a.com/\"inject", 21);
  Fb bad_sh = {0};
  sc_cmd(&bad_sh, 921, CMD_SHELL, SHELL_OPEN_URL, 0, "javascript:evil()");
  bool rej_js = fb_apply(&bad_sh) != NULL;
  sc_cmd(&bad_sh, 922, CMD_SHELL, SHELL_OPEN_URL, 0, "file:///etc/hosts");
  bool rej_file = fb_apply(&bad_sh) != NULL;
  sc_cmd(&bad_sh, 923, CMD_SHELL, 99u, 0, "/tmp");
  bool rej_op = fb_apply(&bad_sh) != NULL;
  sc_cmd(&bad_sh, 924, CMD_ALERT, 99u, 0, "x");
  bool rej_al = fb_apply(&bad_sh) != NULL;

  Fb ok_m21 = {0};
  sc_cmd(&ok_m21, 925, CMD_SHELL, SHELL_OPEN_URL, 0, "https://github.com/uxiew/kuaw");
  bool sh_pass = !fb_apply(&ok_m21) && cmd_last[0] == 925 && cmd_last[1] == CMD_SHELL && cmd_last[2] == SHELL_OPEN_URL;
  sc_cmd(&ok_m21, 926, CMD_ALERT, ALERT_MODAL, ALERT_WARN, "确认\n确定\n取消\n是否继续？");
  bool al_pass = !fb_apply(&ok_m21) && cmd_last[0] == 926 && cmd_last[1] == CMD_ALERT && cmd_last[3] == ALERT_WARN;
  sc_cmd(&ok_m21, 927, CMD_WINDOW, WIN_OP_MIN_SIZE, 0, "640,420");
  bool min_pass = !fb_apply(&ok_m21) && cmd_last[1] == CMD_WINDOW && cmd_last[2] == WIN_OP_MIN_SIZE && !strcmp(cmd_text, "640,420");
  sc_cmd(&ok_m21, 928, CMD_WINDOW, WIN_OP_ALWAYS_ON_TOP, 1, "");
  bool top_pass = !fb_apply(&ok_m21) && cmd_last[2] == WIN_OP_ALWAYS_ON_TOP && cmd_last[3] == 1;
  sc_cmd(&ok_m21, 929, CMD_WINDOW, WIN_OP_CENTER, 0, "");
  bool cen_pass = !fb_apply(&ok_m21) && cmd_last[2] == WIN_OP_CENTER;
  ok("M21 CMD_SHELL C 协议层 URL 白名单拦截（阻断 javascript:/file:/data:）及 CMD_ALERT / WIN_OP_* 透传全准确",
     url_guard && rej_js && rej_file && rej_op && rej_al && sh_pass && al_pass && min_pass && top_pass && cen_pass);

  // 2. M23 ext-pty C11 引擎单测：真实 PTY 窗格生命周期、中日韩双宽右边界折行、24-bit 真彩 RLE、?1049h/l 主备屏与 OSC 7501
  kuaw_ext_shutdown();
  g_ut_done_cnt = 0;
  char nex_dir[256];
  snprintf(nex_dir, sizeof nex_dir, "/tmp/kuaw-ut-nex-%d", (int)getpid());
  setenv("KUAW_NEX_HOME", nex_dir, 1);

  bool pty_reg = kuaw_ext_register(kuaw_ext_pty());
  KuawExtResult p_inf = {0};
  bool pty_inf_ok = pty_reg && kuaw_ext_call_sync("pty", "info", "", 0, NULL, 0, &p_inf) &&
                    p_inf.text && strstr(p_inf.text, "\"backend\":\"posix-pty\"") != NULL;
  kuaw_ext_result_dispose(&p_inf);

  KuawExtResult sp_r = {0};
  bool sp_ok = ut_call_async_once(
    "pty", "spawn",
    "{\"cols\":10,\"rows\":4,\"scrollback\":120,\"shell\":\"/bin/sh\",\"cmd\":\"cat\",\"sessionId\":\"ut\"}",
    NULL, 0, &sp_r) && sp_r.text && strstr(sp_r.text, "\"id\":1") != NULL;
  kuaw_ext_result_dispose(&sp_r);

  // 10 列宽：9 个 ASCII 'A' + 双宽汉字"中"（第 10 列放不下双宽字符，自动在下一行首列落位）+ 24-bit 真彩 + OSC 7501
  const char *vt_seq = "\x1b[2J\x1b[H"
                       "AAAAAAAAA\x1b[1;38;2;16;185;129m中文\x1b[0m"
                       "\x1b]7501;state=blocked:kind=question:app=codex:msg=VW5pdCBjaGVjaw==\x07";
  KuawExtResult fd_r = {0};
  bool fd_ok = ut_call_async_once("pty", "feedSynthetic", "{\"paneId\":1}",
                                  (const uint8_t *)vt_seq, strlen(vt_seq), &fd_r);
  kuaw_ext_result_dispose(&fd_r);

  KuawExtResult sn_r = {0};
  bool sn_ok = ut_call_async_once("pty", "snapshot", "{\"paneId\":1,\"scrollOffset\":0,\"focused\":true}", NULL, 0, &sn_r) &&
               sn_r.text &&
               strstr(sn_r.text, "\"text\":\"AAAAAAAAA\"") != NULL &&
               strstr(sn_r.text, "\"text\":\"中文 \"") != NULL &&
               strstr(sn_r.text, "\"#10b981\"") != NULL &&
               strstr(sn_r.text, "\"agentName\":\"codex\"") != NULL &&
               strstr(sn_r.text, "\"agentState\":\"blocked\"") != NULL && strstr(sn_r.text, "\"agentSummary\":\"Unit check\"") != NULL;
  kuaw_ext_result_dispose(&sn_r);

  // ?1049h 进备用屏 -> ?1049l 退回主屏保持原内容
  const char *alt_in = "\x1b[?1049h\x1b[HTUI_ALT";
  KuawExtResult a1_r = {0}, s_alt = {0}, a2_r = {0}, s_back = {0}, cl_r = {0};
  (void)ut_call_async_once("pty", "feedSynthetic", "{\"paneId\":1}", (const uint8_t *)alt_in, strlen(alt_in), &a1_r);
  bool alt_ok = ut_call_async_once("pty", "snapshot", "{\"paneId\":1}", NULL, 0, &s_alt) &&
                s_alt.text && strstr(s_alt.text, "\"altScreen\":true") != NULL && strstr(s_alt.text, "TUI_ALT") != NULL;
  const char *alt_out = "\x1b[?1049l";
  (void)ut_call_async_once("pty", "feedSynthetic", "{\"paneId\":1}", (const uint8_t *)alt_out, strlen(alt_out), &a2_r);
  bool back_ok = ut_call_async_once("pty", "snapshot", "{\"paneId\":1}", NULL, 0, &s_back) &&
                 s_back.text && strstr(s_back.text, "\"altScreen\":false") != NULL && strstr(s_back.text, "AAAAAAAAA") != NULL;

  // 带 < > 前缀的 CSI 不能当普通指令执行：以前 CSI > 1 u 会把光标拉回 (0,0)，CSI > 4 ; 2 m 会打开下划线
  const char *pfx_in = "\x1b[2J\x1b[H\x1b[0mab\x1b[>1u\x1b[<u\x1b[>4;2mcd";
  KuawExtResult x1 = {0}, x2 = {0}, x3 = {0}, x4 = {0}, x5 = {0}, x6 = {0}, x7 = {0}, x8 = {0};
  (void)ut_call_async_once("pty", "feedSynthetic", "{\"paneId\":1}", (const uint8_t *)pfx_in, strlen(pfx_in), &x1);
  bool pfx_ok = ut_call_async_once("pty", "snapshot", "{\"paneId\":1,\"focused\":false}", NULL, 0, &x2) &&
                x2.text && strstr(x2.text, "{\"text\":\"abcd\",\"spans\":[]}") != NULL;
  // 冒号子参数：38:2::r:g:b 多一个色彩空间字段；4:3 只是下划线；4:0 取消
  const char *sub_in = "\x1b[2J\x1b[H\x1b[38:2::16:185:129mg\x1b[0;4:3mu\x1b[4:0mn\x1b[?1002h\x1b[?1006h\x1b[5 q";
  (void)ut_call_async_once("pty", "feedSynthetic", "{\"paneId\":1}", (const uint8_t *)sub_in, strlen(sub_in), &x3);
  bool sub_ok = ut_call_async_once("pty", "snapshot", "{\"paneId\":1,\"focused\":false}", NULL, 0, &x4) && x4.text &&
                strstr(x4.text, "{\"text\":\"gun\",\"spans\":[[0,1,\"#10b981\",\"\",0],[1,2,\"\",\"\",4]]}") != NULL &&
                strstr(x4.text, "\"mouseMode\":2") != NULL && strstr(x4.text, "\"cursorStyle\":5") != NULL;
  // 抓取：空行不能丢；不去空白时保留程序自己打印的行尾空格（q3 后面两个），去空白时不要
  const char *sb_in = "\x1b[?1002l\x1b[0m\x1b[2J\x1b[Hq1\r\n\r\nq3  \r\nq4\r\nq5\r\nq6";
  (void)ut_call_async_once("pty", "feedSynthetic", "{\"paneId\":1}", (const uint8_t *)sb_in, strlen(sb_in), &x5);
  bool sb_ok = ut_call_async_once("pty", "capture", "{\"paneId\":1,\"trim\":true}", NULL, 0, &x6) && x6.text &&
               strstr(x6.text, "q1\n\nq3\nq4\nq5\nq6") != NULL &&
               ut_call_async_once("pty", "capture", "{\"paneId\":1,\"trim\":false}", NULL, 0, &x7) && x7.text &&
               strstr(x7.text, "q1\n\nq3  \nq4\n") != NULL &&
               ut_call_async_once("pty", "search", "{\"paneId\":1,\"query\":\"q1\"}", NULL, 0, &x8) && x8.text &&
               strstr(x8.text, "\"count\":1") != NULL;
  if (!sn_ok) printf("  首屏快照不对\n");
  if (!pfx_ok) printf("  前缀序列快照：%s\n", x2.text ? x2.text : "(无)");
  if (!sub_ok) printf("  子参数快照：%s\n", x4.text ? x4.text : "(无)");
  if (!sb_ok) printf("  回滚抓取：[%s] / [%s] / %s\n", x6.text ? x6.text : "", x7.text ? x7.text : "", x8.text ? x8.text : "");
  KuawExtResult *xs[] = {&x1, &x2, &x3, &x4, &x5, &x6, &x7, &x8};
  for (size_t i = 0; i < sizeof xs / sizeof *xs; i++) kuaw_ext_result_dispose(xs[i]);

  bool close_ok = ut_call_async_once("pty", "close", "{\"paneId\":1}", NULL, 0, &cl_r);
  // 关窗格时子进程先写几句再自己退出，而这时已经没人读它的输出：以前会永远卡在 waitpid
  KuawExtResult b1 = {0}, b2 = {0};
  bool bye_ok = ut_call_async_once("pty", "spawn", "{\"cols\":80,\"rows\":10,\"shell\":\"/bin/sh\",\"cmd\":\"trap 'echo bye bye bye; exit 0' HUP; while :; do sleep 0.02; done\"}", NULL, 0, &b1);
  usleep(250000);
  uint64_t bye_t0 = kuaw_now();
  bye_ok = bye_ok && ut_call_async_once("pty", "close", "{\"paneId\":2}", NULL, 0, &b2) && b2.text && strstr(b2.text, "true");
  double bye_ms = (double)(kuaw_now() - bye_t0) / 1e6;
  bye_ok = bye_ok && bye_ms < 1000;
  if (!bye_ok) printf("  关闭用了 %.0f ms：%s\n", bye_ms, b2.text ? b2.text : "(无)");
  kuaw_ext_result_dispose(&b1);
  kuaw_ext_result_dispose(&b2);

  kuaw_ext_result_dispose(&a1_r);
  kuaw_ext_result_dispose(&s_alt);
  kuaw_ext_result_dispose(&a2_r);
  kuaw_ext_result_dispose(&s_back);
  kuaw_ext_result_dispose(&cl_r);

  kuaw_ext_shutdown();
  char p1[300];
  snprintf(p1, sizeof p1, "%s/bin/kex", nex_dir); unlink(p1);
  snprintf(p1, sizeof p1, "%s/bin/rex", nex_dir); unlink(p1);
  snprintf(p1, sizeof p1, "%s/bin", nex_dir); rmdir(p1);
  snprintf(p1, sizeof p1, "%s/server.json", nex_dir); unlink(p1);
  rmdir(nex_dir);
  unsetenv("KUAW_NEX_HOME");

  ok("M23 ext-pty C11 引擎：VT100 真彩 RLE、中日韩双宽右边界自动折行、?1049h/l 主备屏与 OSC 7501 状态机全通过",
     pty_inf_ok && sp_ok && fd_ok && sn_ok && alt_ok && back_ok && close_ok);
  ok("ext-pty：子进程临退出还在输出时关窗格，不会挂死", bye_ok);
  ok("ext-pty：带 < > 前缀的 CSI（kitty 键盘协议、modifyOtherKeys）不影响光标和样式", pfx_ok);
  ok("ext-pty：SGR 冒号子参数、鼠标上报模式与光标形状解析正确", sub_ok);
  ok("ext-pty：抓取屏幕和回滚（去空白 / 保留行尾空格）与检索正确", sb_ok);
  core_reset();
}

// ---------- 终端引擎（libghostty-vt 之上的那层） ----------
static PtyPane g_vtp;
static int g_vt_bad; // 下面两个检查函数累计的失败数
static uint64_t ut_vt_now(void) { return kuaw_now(); }
static KuawExtHostApi g_vt_host = {.now_ns = ut_vt_now};
static void vt_ut_open(int cols, int rows) {
  memset(&g_vtp, 0, sizeof g_vtp);
  g_vtp.id = 1;
  g_vtp.host = &g_vt_host;
  snprintf(g_vtp.agent_state, sizeof g_vtp.agent_state, "idle");
  if (!vt_init(&g_vtp, cols, rows, 200)) printf("  vt_init 失败\n");
}
static int vt_ut_feed(const char *s) { return vt_feed(&g_vtp, (const uint8_t *)s, strlen(s)); }
static void vt_ut_key(const char *name, const char *want) {
  char out[64], hex[200] = "";
  size_t n = vt_encode_key(&g_vtp, name, out, sizeof out);
  if (n == strlen(want) && !memcmp(out, want, n)) return;
  for (size_t i = 0; i < n; i++) snprintf(hex + strlen(hex), sizeof hex - strlen(hex), "%02x ", (uint8_t)out[i]);
  printf("  按键 %s 编成了 %s\n", name, hex);
  g_vt_bad++;
}
static void vt_ut_snap(const char *what, int scroll, const char *want) {
  PtyBuf b;
  pty_buf_init(&b, 256);
  vt_snapshot_json(&g_vtp, scroll, false, &b);
  if (!b.data || !strstr(b.data, want)) {
    g_vt_bad++;
    printf("  %s：找不到 %s，快照是 %.1500s\n", what, want, b.data ? strstr(b.data, "\"promptRows\"") : "");
  }
  pty_buf_free(&b);
}

#ifndef _WIN32
/** 按规范算出一条 OSC 7577 报告的 mac */
static void ut_mac(const char *body, const char *token, char out[65]) {
  uint8_t d[32];
  ExtSha256 h;
  ext_sha256_init(&h);
  ext_sha256_update(&h, body, strlen(body));
  ext_sha256_update(&h, ":", 1);
  ext_sha256_update(&h, token, strlen(token));
  ext_sha256_final(&h, d);
  for (int i = 0; i < 32; i++) snprintf(out + i * 2, 3, "%02x", d[i]);
}
/** 报一条，看之后存着的恢复命令是不是 want（空串 = 没有）。body 里的 $P 换成本进程号，$T 换成现在 */
static void ut_report(const char *what, const char *body, const char *want) {
  char b[4096] = "", mac[65], seq[4300];
  for (const char *s = body; *s; s++) {
    size_t n = strlen(b);
    if (*s != '$') { b[n] = *s; b[n + 1] = 0; continue; }
    if (*++s == 'P') snprintf(b + n, sizeof b - n, "%d", (int)getpid());
    else snprintf(b + n, sizeof b - n, "%lld", (long long)time(NULL));
  }
  ut_mac(b, g_vtp.osc7577_token, mac);
  snprintf(seq, sizeof seq, "\x1b]7577;%s:mac=%s\x1b\\", b, mac);
  vt_ut_feed(seq);
  const char *got = g_vtp.resume.len ? g_vtp.resume.data : "";
  if (!strcmp(got, want)) return;
  printf("  %s：存着的是 %s\n", what, got);
  g_vt_bad++;
}
static void vt_resume_unit(void) {
#define UT_NVIM "{\"argv\":[\"nvim\"]}"
  char mac[65];
  g_vt_bad = 0;
  // 规范里给的两条例子，令牌是 dummy-token-replace-me：先保证测试自己算得对
  ut_mac("pid=74877:time=1795543200:clear=1", "dummy-token-replace-me", mac);
  bool vec = !strcmp(mac, "c30603369f98fef581a4098be889175b0c74f0641e49f8b25f4326cb38f97c93");
  ut_mac("pid=74877:time=1795543200:argv=bGF6eWdpdA==:cwd=L2hvbWUvdXNlci9zcmMvcHJvamVjdA==", "dummy-token-replace-me", mac);
  vec = vec && !strcmp(mac, "35cb909805c380336efd3689a125acc774a9dec8422a1d21492ebec06ca758e1");
  vt_ut_open(20, 5);
  snprintf(g_vtp.osc7577_token, sizeof g_vtp.osc7577_token, "dummy-token-replace-me");
  g_vtp.fg_pid = getpid(); // 假装本进程就是前台程序
  if (geteuid() == 0) { // Docker 里常是 root：规范要求一律不收
    ut_report("root", "pid=$P:time=$T:argv=bnZpbQ==", "");
    vt_free(&g_vtp);
    ok("恢复协议：以 root 运行时不收", vec && g_vt_bad == 0);
    return;
  }

  // 不是本窗格的程序发的：完全当没看见，已有的记录也不能动
  char seq[400];
  snprintf(seq, sizeof seq, "\x1b]7577;pid=%d:time=%lld:argv=bnZpbQ==\x07", (int)getpid(), (long long)time(NULL));
  vt_ut_feed(seq);
  bool forged = !g_vtp.resume.len;
  ut_report("正常", "pid=$P:time=$T:argv=bnZpbQ==", UT_NVIM);
  snprintf(seq, sizeof seq, "\x1b]7577;pid=%d:time=%lld:clear=1:mac=%064d\x07", (int)getpid(), (long long)time(NULL), 0);
  vt_ut_feed(seq);
  ut_report("一小时前录下来的", "pid=$P:time=1795543200:clear=1", UT_NVIM);
  ut_report("别的进程想删", "pid=1:time=$T:clear=1", UT_NVIM);
  ut_report("带 ? 的保留写法", "?", UT_NVIM);

  // 自己发的但不合格：以前报的也作废，免得拿旧命令去恢复
  static const char *const bad[][2] = {
    {"参数不是 Base64", "argv=n*im"}, {"= 的个数不对", "argv=bnZpbQ="}, {"又报又清", "argv=bnZpbQ==:clear=1"}, {"什么都没有", "x=1"},
    {"键重复", "argv=bnZpbQ==:argv=bnZpbQ=="}, {"需要没实现的键", "need=argv,env:argv=bnZpbQ=="}, {"程序名是空的", "argv=,LVM="},
    {"程序名是选项", "argv=LXg="}, {"相对路径", "argv=Li9udmlt"}, {"参数里有换行", "argv=bnZpbQ==,YQpi"}, {"参数里有 C1 控制字符", "argv=bnZpbQ==,wps="},
    {"参数不是 UTF-8", "argv=bnZpbQ==,/w=="}, {"目录是相对路径", "argv=bnZpbQ==:cwd=c3Jj"}, {"多一个冒号", "argv=bnZpbQ==:"},
  };
  for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
    char body[128];
    ut_report("先放一条好的", "pid=$P:time=$T:argv=bnZpbQ==", UT_NVIM);
    snprintf(body, sizeof body, "pid=$P:time=$T:%s", bad[i][1]);
    ut_report(bad[i][0], body, "");
  }

  ut_report("空参数、引号、中文、目录、不认识的键", "time=$T:new=1:pid=$P:argv=bnZpbQ,,YSdiOyQoaWQp,5Lit:cwd=L3RtcC9hIGI=", "{\"argv\":[\"nvim\",\"\",\"a'b;$(id)\",\"中\"],\"cwd\":\"/tmp/a b\"}");
  ut_report("清除", "pid=$P:time=$T:clear=1", "");
  g_vtp.fg_pid = 1;
  ut_report("不是前台程序", "pid=$P:time=$T:argv=bnZpbQ==", "");
  if (!vec || !forged) printf("  官方例子 %d，没签名的 %d\n", vec, forged);
  vt_free(&g_vtp);
  ok("恢复协议：没令牌、过期、伪造的报告一律无效；不合格的报告会让旧命令作废", vec && forged && g_vt_bad == 0);
}
#endif

static void vt_engine_unit(void) {
#ifndef _WIN32
  vt_resume_unit();
#endif
  vt_ut_open(20, 5);
  static const char *const keys[][2] = {
    {"Ctrl+C", "\x03"}, {"C-d", "\x04"}, {"Enter", "\r"}, {"Esc", "\x1b"}, {"Tab", "\t"},
    {"Shift+Tab", "\x1b[Z"}, {"BackTab", "\x1b[Z"}, {"Backspace", "\x7f"}, {"Space", " "}, {"Up", "\x1b[A"},
    {"Ctrl+ArrowRight", "\x1b[1;5C"}, {"Alt+b", "\x1b""b"}, {"F5", "\x1b[15~"}, {"PageDown", "\x1b[6~"}, {"a", "a"},
    {"你", "你"}, {"没有这个键", ""},
  };
  g_vt_bad = 0;
  for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) vt_ut_key(keys[i][0], keys[i][1]);
  vt_ut_feed("\x1b[?1h");
  vt_ut_key("Up", "\x1bOA");
  vt_ut_feed("\x1b[?1l\x1b[>1u"); // kitty 键盘协议：Esc 和 Ctrl+字母要能和别的序列区分开
  vt_ut_key("Esc", "\x1b[27u");
  vt_ut_key("Ctrl+C", "\x1b[99;5u");
  vt_ut_key("Enter", "\r");
  vt_free(&g_vtp);
  ok("终端引擎：按键按程序当前的键盘协议编码（普通、应用光标键、kitty）", g_vt_bad == 0);

  vt_ut_open(20, 5);
  PtyBuf a, b, c;
  pty_buf_init(&a, 8); pty_buf_init(&b, 8); pty_buf_init(&c, 8);
  vt_encode_paste(&g_vtp, "x\ny", 3, true, &a);
  vt_encode_paste(&g_vtp, "\x03x\n", 3, false, &b);
  vt_ut_feed("\x1b[?2004h");
  vt_encode_paste(&g_vtp, "a\x1b[201~rm", 9, true, &c);
  bool paste = !strcmp(a.data, "x\ry") && !strcmp(b.data, "\x03x\n") && !strncmp(c.data, "\x1b[200~a", 7) && strstr(c.data + 6, "\x1b[201~") == c.data + c.len - 6;
  if (!paste) printf("  粘贴：[%s] [%s] [%s]\n", a.data, b.data, c.data + 1);
  pty_buf_free(&a); pty_buf_free(&b); pty_buf_free(&c);
  vt_free(&g_vtp);
  ok("终端引擎：粘贴内容里藏的结束标记被滤掉，不会提前结束粘贴", paste);

  vt_ut_open(20, 5);
  int ev = vt_ut_feed("\x1b]7;file://host/tmp/a%20b/%E4%B8%AD\x1b\\\x1b]2;me@pc:/tmp/claude-1\x07");
  bool meta = !strcmp(g_vtp.cwd, "/tmp/a b/中") && !strcmp(g_vtp.title, "me@pc:/tmp/claude-1") && !g_vtp.agent_name[0] && (ev & (VT_EV_CWD | VT_EV_TITLE)) == (VT_EV_CWD | VT_EV_TITLE);
  vt_ut_feed("\x1b]0;\xe2\x9c\xb3 Claude Code\x07");
  meta = meta && !strcmp(g_vtp.agent_name, "claude");
  ev = vt_ut_feed("\x1b]777;notify;Build;done\x07\x07");
  meta = meta && !strcmp(g_vtp.last_alert, "Build: done") && !strcmp(g_vtp.agent_state, "attention") && (ev & VT_EV_ALERT) && (ev & VT_EV_BELL);
  vt_ut_feed("\x1b]9;4;1;42\x07\x1b]7501;state=blocked:app=claude\x07"); // 状态报告没带进度，不能把另一个来源的进度条清掉
  meta = meta && g_vtp.progress_state == 1 && g_vtp.progress_pct == 42;
  if (!meta) printf("  目录 %s，标题 %s，智能体 %s，通知 %s，状态 %s，进度 %d/%d\n", g_vtp.cwd, g_vtp.title, g_vtp.agent_name, g_vtp.last_alert, g_vtp.agent_state, g_vtp.progress_state, g_vtp.progress_pct);
  ok("终端引擎：目录、标题、通知、进度；目录名里带 claude 不会被当成智能体", meta);

  // 5000 字节的剪贴板：以前只有 2 KB 的缓冲，超出的部分直接丢了
  static char osc[7000];
  size_t n = (size_t)snprintf(osc, sizeof osc, "\x1b]52;c;");
  for (int i = 0; i < 5000 / 3; i++) { memcpy(osc + n, "YWJj", 4); n += 4; }
  osc[n++] = 7;
  bool clip = (vt_feed(&g_vtp, (const uint8_t *)osc, n) & VT_EV_CLIP) && g_vtp.clip && strlen(g_vtp.clip) == 5000 / 3 * 3 && !strncmp(g_vtp.clip, "abcabc", 6);
  if (!clip) printf("  剪贴板 %zu 字节\n", g_vtp.clip ? strlen(g_vtp.clip) : 0);
  ok("终端引擎：大段剪贴板不截断", clip);

  // 子记录的状态：清掉上级才会连带清掉它，清别的不影响
  vt_ut_feed("\x1b]7501;state=working:id=build/test:app=ci:progress=30\x07");
  bool rec = !strcmp(g_vtp.agent_state, "working") && !strcmp(g_vtp.agent_name, "ci") && g_vtp.progress_pct == 30;
  vt_ut_feed("\x1b]7501;state=clear:id=deploy\x07");
  rec = rec && !strcmp(g_vtp.agent_state, "working");
  vt_ut_feed("\x1b]7501;state=clear:id=build\x07");
  rec = rec && !strcmp(g_vtp.agent_state, "idle") && !g_vtp.agent_id[0];
  ev = vt_ut_feed("\x1b[?2026h");
  bool hold = g_vtp.held_since != 0;
  vt_ut_feed("\x1b[?2026l");
  hold = hold && g_vtp.held_since == 0;
  vt_ut_feed("\x1b]7501;?\x1b\\");
  bool ask = g_vtp.reply.len > 8 && strstr(g_vtp.reply.data, "\x1b]7501;?");
  if (!rec || !hold || !ask) printf("  状态 %s，应答 %s\n", g_vtp.agent_state, g_vtp.reply.data ? g_vtp.reply.data + 1 : "(无)");
  vt_free(&g_vtp);
  ok("终端引擎：状态记录按上下级清除，画一帧期间不刷新，状态协议的探测有应答", rec && hold && ask);

  // 提示符跟着内容走：改窄后上面的长行折成两行，记录的行号要跟着加；只有底色的格子、组合 emoji 都要如实给前端
  vt_ut_open(20, 5);
  vt_ut_feed("0123456789abcdef\r\n\x1b]133;A\x07$ \x1b[44m\x1b[K\x1b[0m\r\n\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbbz");
  g_vt_bad = 0;
  vt_ut_snap("改窄前", 0, "\"promptRows\":[1]");
  vt_ut_snap("底色", 0, "{\"text\":\"$                   \",\"spans\":[[2,20,\"\",\"@4\",0]]}");
  vt_ut_snap("emoji", 0, "\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbbz\"");
  vt_resize(&g_vtp, 10, 5);
  vt_ut_snap("改窄后", 0, "\"promptRows\":[2]");
  vt_ut_snap("折行", 0, "{\"text\":\"0123456789\",\"spans\":[]},{\"text\":\"abcdef\"");
  for (int i = 0; i < 40; i++) vt_ut_feed("line\r\n");
  vt_ut_snap("翻到最上面", 1000, "\"lines\":[{\"text\":\"0123456789\"");
  vt_free(&g_vtp);
  ok("终端引擎：改窗口宽度时内容重新折行，提示符位置跟着走；底色和组合 emoji 如实输出", g_vt_bad == 0);
}

// ---------- 终端直接画到界面上：按键 → PTY → 程序 → 画出来，整条链路 ----------
static struct { void (*fn)(void *); void *ud; } g_ut_posted[256];
static int g_ut_nposted;
static pthread_mutex_t g_ut_post_mu = PTHREAD_MUTEX_INITIALIZER;
static void ut_post_main(void (*fn)(void *), void *ud) { // 读线程、工作线程投递来的，和真宿主一样留到主线程跑
  pthread_mutex_lock(&g_ut_post_mu);
  if (g_ut_nposted < 256) { g_ut_posted[g_ut_nposted].fn = fn; g_ut_posted[g_ut_nposted++].ud = ud; }
  pthread_mutex_unlock(&g_ut_post_mu);
}
static void ut_run_main(void) {
  for (;;) {
    pthread_mutex_lock(&g_ut_post_mu);
    if (!g_ut_nposted) { pthread_mutex_unlock(&g_ut_post_mu); return; }
    void (*fn)(void *) = g_ut_posted[0].fn;
    void *ud = g_ut_posted[0].ud;
    memmove(&g_ut_posted[0], &g_ut_posted[1], (size_t)--g_ut_nposted * sizeof g_ut_posted[0]);
    pthread_mutex_unlock(&g_ut_post_mu);
    fn(ud);
  }
}
static bool ut_pty(const char *method, const char *json, const char *in, const char *want) {
  KuawExtResult r = {0};
  bool hit = ut_call_async_once("pty", method, json, (const uint8_t *)in, in ? strlen(in) : 0, &r) && (!want || (r.text && strstr(r.text, want)));
  if (!hit) printf("  %s %s：要 %s，得到 %.400s\n", method, json, want ? want : "成功", r.text ? r.text : "(无)");
  kuaw_ext_result_dispose(&r);
  ut_run_main();
  return hit;
}
/** 灌一段程序输出并等它传到界面：连续输出时唤醒有节流，欠着的那次由读线程稍后补上 */
static void ut_out(const char *text) {
  ut_pty("feedSynthetic", "{\"paneId\":1}", text, NULL);
  usleep(45000);
  ut_run_main();
}
/** 等屏幕上出现某段文字，最多 2 秒 */
static bool ut_pty_wait(const char *want) {
  KuawExtResult r = {0};
  for (int i = 0; i < 100; i++) {
    (void)ut_call_async_once("pty", "capture", "{\"paneId\":1}", NULL, 0, &r);
    bool hit = r.text && strstr(r.text, want);
    if (i == 99 && !hit) printf("  等不到 %s，屏幕是 %.300s\n", want, r.text ? r.text : "");
    kuaw_ext_result_dispose(&r);
    ut_run_main();
    if (hit) return true;
    usleep(20000);
  }
  return false;
}
static bool ut_painted(const char *want) {
  surf_log[0] = 0;
  core_surface_paint(2, NULL, (float[4]){0, 0, 400, 300}, 1.f);
  bool hit = strstr(surf_log, want) != NULL;
  if (!hit) printf("  没画出 %s，画了：\n%.1200s", want, surf_log);
  return hit;
}
static int ut_key(const char *name, const char *text, uint32_t mods) { return core_surface_key(&(KKey){.name = name, .text = text, .mods = mods}); }

static void pty_surface_unit(void) {
  core_reset();
  kuaw_ext_shutdown();
  char home[256];
  snprintf(home, sizeof home, "/tmp/kuaw-ut-surf-%d", (int)getpid());
  setenv("KUAW_NEX_HOME", home, 1);
  static const KuawExtUiBridge bridge = {.platform = KUAW_EXT_UI_MACOS, .run_on_main = ut_post_main};
  kuaw_ext_set_ui_bridge(&bridge);
  kuaw_ext_register(kuaw_ext_pty());
  Fb f = {0};
  FB_OP(&f, OP_CREATE, 2, K_SURFACE, 0);
  FB_OP(&f, OP_INSERT, 1, 2, 0);
  const char *e = fb_apply(&f);
  core_layout(400, 300);

  // cat -v 会把收到的控制字符显示成 ^C、^[ 这样，正好看按键编得对不对
  bool up = !e && ut_pty("spawn", "{\"cols\":20,\"rows\":5,\"shell\":\"/bin/sh\",\"cmd\":\"stty raw -echo; echo ready; exec cat -v\"}", NULL, "\"id\":1") && ut_pty_wait("ready");
#define UT_ATTACH "\"paneId\":1,\"padding\":0,\"fg\":\"#ffffff\",\"bg\":\"#000000\",\"cursor\":\"#00ff00\",\"selection\":\"#0000ff\",\"leader\":\"Ctrl+B\"," \
  "\"palette\":\"000000,ff0000,00ff00,ffff00,0000ff,ff00ff,00ffff,ffffff,111111,222222,333333,444444,555555,666666,777777,888888\""
  up = up && ut_pty("attach", "{\"node\":2,\"fontSize\":10," UT_ATTACH "}", NULL, "true") && ut_pty("snapshot", "{\"paneId\":1}", NULL, "\"cols\":80,\"rows\":30");
  ut_out("\x1b[2J\x1b[Hab \x1b[31mcd\x1b[0m\xe4\xb8\xad" "e\r\n\x1b[44mxy\x1b[0mz");
  bool drew = up && ut_painted("ab@0,0#ffffffff\n") && ut_painted("cd@15,0#ff0000ff\n") && ut_painted("\xe4\xb8\xad@25,0整#ffffffff\n") && ut_painted("e@35,0#ffffffff\n") &&
              ut_painted("块:0,10,10,10#0000ffff\n") && ut_painted("xyz@0,10#ffffffff\n") && ut_painted("块:15,10,5,1#00ff00ff\n");
  ok("终端表面：按节点大小定行列数，按格画字、底色、双宽字，没焦点时光标是空心框", drew);

  core_surface_focus(2);
  int typed = ut_key("h", "h", 0), eaten = ut_key("c", "", KMOD_CTRL);
  core_surface_text("hi", 2);
  eaten += ut_key("ArrowUp", "", 0) * 10 + ut_key("Enter", "", 0) * 100;
  bool keys = typed == SURF_KEY_TEXT && eaten == 111 && ut_pty_wait("^Chi^[[A^M");
  int lead = ut_key("b", "", KMOD_CTRL), next = ut_key("c", "c", 0);
  ut_pty("holdKeys", "{\"paneId\":1,\"on\":false}", NULL, NULL);
  keys = keys && lead == SURF_KEY_APP && next == SURF_KEY_APP && ut_key("c", "c", 0) == SURF_KEY_TEXT && ut_key("t", "", KMOD_META | KMOD_PRIMARY) == SURF_KEY_APP;
  ok("终端表面：打字走输入法，控制键编码后直达程序；前缀键和 ⌘ 组合还给应用", keys);
  bool owned = ut_pty("attach", "{\"node\":2,\"fontSize\":10,\"appKeys\":\"Ctrl+, F11 Ctrl+-\"," UT_ATTACH "}", NULL, "true") && ut_key("F11", "", 0) == SURF_KEY_APP && ut_key(",", "", KMOD_CTRL) == SURF_KEY_APP &&
               ut_key("-", "", KMOD_CTRL) == SURF_KEY_APP && ut_key("F1", "", 0) == SURF_KEY_EATEN && ut_key("F11", "", KMOD_CTRL) == SURF_KEY_EATEN;
  ut_pty("attach", "{\"node\":2,\"fontSize\":10," UT_ATTACH "}", NULL, "true");
  ok("终端表面：appKeys 里的组合键还给应用，差一个修饰键就不算；不给了就恢复发给程序", owned && ut_key("F11", "", 0) == SURF_KEY_EATEN);

  ut_out("\x1b[2J\x1b[Hone two https://a.b/c, end\r\n");
  float px = 22, py = 5; // 第 5 列，落在 two 上
  uint32_t id = 0;
  bool nl = false;
  for (int i = 0; i < 2; i++) { core_pointer_down(px, py, &id, &nl); core_pointer_up(px, py); }
  bool sel = ut_pty("selection", "{\"paneId\":1}", NULL, "two") && ut_painted("块:20,0,15,10#0000ffff\n");
  core_pointer_down(1, py, &id, &nl);
  core_pointer_move(17, py, &nl);
  core_pointer_up(17, py);
  sel = sel && ut_pty("selection", "{\"paneId\":1}", NULL, "one");
  g_ut_evt_buf[0] = 0;
  kuaw_ext_set_event_sink(ut_on_ext_event);
  core_set_mods(KMOD_META | KMOD_PRIMARY);
  core_pointer_down(70, py, &id, &nl);
  core_pointer_up(70, py);
  core_set_mods(0);
  sel = sel && strstr(g_ut_evt_buf, "\"url\":\"https://a.b/c\"");
  if (!sel) printf("  链接事件：%s\n", g_ut_evt_buf);
  ok("终端表面：双击选词、拖动选字、按住 ⌘ 点网址", sel);

  static char many[4000];
  size_t n = 0;
  for (int i = 1; i <= 200; i++) n += (size_t)snprintf(many + n, sizeof many - n, "L%d.\r\n", i);
  ut_out(many);
  bool scroll = ut_painted("L200.@0,280") && core_wheel(10, 10, -300) && ut_painted("L142.@0,0") && ut_painted("块:394,") && !strstr(surf_log, "L200.@") && ut_pty("list", "{}", NULL, "\"scrollOffset\":30,"); // 往回翻 30 行
  scroll = scroll && ut_pty("find", "{\"paneId\":1,\"query\":\"50.\"}", NULL, "{\"count\":2,\"index\":1}") && ut_pty("find", "{\"paneId\":1,\"query\":\"50.\",\"step\":1}", NULL, "\"index\":2") && ut_painted("L50.@");
  core_surface_text("q", 1); // 一打字就回到最底下
  scroll = scroll && ut_painted("L200.@0,280") && ut_pty("list", "{}", NULL, "\"scrollOffset\":0,");
  ok("终端表面：滚轮翻历史、查找跳转、一打字就回到底部", scroll);

  ut_out("\x1b[2J\x1b[H\x1b[?1000h\x1b[?1006h");
  core_pointer_down(12, 25, &id, &nl);
  core_pointer_up(12, 25);
  bool mouse = ut_pty_wait("^[[<0;3;3M^[[<0;3;3m");
  core_wheel(12, 25, 10);
  mouse = mouse && ut_pty_wait("^[[<65;3;3M");
  ok("终端表面：程序要鼠标时，点击和滚轮按它要的格式发过去", mouse);

  // 连按着灌 1 MB 输入而程序不读：主线程一下都不能等
  ut_pty("spawn", "{\"cols\":20,\"rows\":5,\"shell\":\"/bin/sh\",\"cmd\":\"stty raw -echo; sleep 3\"}", NULL, "\"id\":2");
  usleep(100000);
  static char big[1 << 20];
  memset(big, 'x', sizeof big);
  f = (Fb){0};
  FB_OP(&f, OP_CREATE, 3, K_SURFACE, 0);
  FB_OP(&f, OP_INSERT, 1, 3, 0);
  e = fb_apply(&f);
  core_layout(400, 300);
  ut_pty("attach", "{\"node\":3,\"paneId\":2,\"fontSize\":10}", NULL, "true");
  core_surface_focus(3);
  uint64_t t0 = kuaw_now();
  core_surface_text(big, sizeof big);
  double took = (double)(kuaw_now() - t0) / 1e6;
  bool nowait = !e && g_surface == 3 && took < 500; // 程序 3 秒不读，真等了会是秒级；定太紧的话机器一忙就误报
  if (!nowait) printf("  写 1 MB 用了 %.1f ms\n", took);

  // 节点删了、窗格还在往外输出；窗格关了、节点还在：都不能崩
  f = (Fb){0};
  FB_OP(&f, OP_REMOVE, 2);
  e = fb_apply(&f);
  ut_out("still here");
  ut_pty("close", "{\"paneId\":2}", NULL, NULL);
  surf_log[0] = 0;
  core_surface_paint(3, NULL, (float[4]){0, 0, 400, 300}, 1.f);
  (void)ut_key("c", "", KMOD_CTRL);
  core_surface_text("z", 1);
  ok("终端表面：程序不读输入时界面不等；节点先没或窗格先关都不出错", nowait && !e && ut_pty("capture", "{\"paneId\":1}", NULL, "still here"));
  kuaw_ext_shutdown();
  ut_run_main();
  kuaw_ext_set_ui_bridge(NULL);
  char p1[300];
  static const char *const left[] = {"bin/kex", "bin/rex", "server.json"};
  for (int i = 0; i < 3; i++) { snprintf(p1, sizeof p1, "%s/%s", home, left[i]); unlink(p1); }
  snprintf(p1, sizeof p1, "%s/bin", home); rmdir(p1);
  rmdir(home);
  unsetenv("KUAW_NEX_HOME");
  core_reset();
}

static void m24_native_app_and_motion_loops(void) {
  core_reset();
  // 1. M24 CMD_APP (Badge / Attention / Icon / Sound / Menu) 与 WIN_OP_TITLEBAR / FULLSCREEN / START_DRAG 协议校验
  Fb bad = {0};
  sc_cmd(&bad, 940, CMD_APP, APP_OP_MAX, 0, "x");
  bool rej_app_op = fb_apply(&bad) != NULL;
  sc_cmd(&bad, 941, CMD_WINDOW, WIN_OP_TITLEBAR, WIN_TITLEBAR_MAX, "");
  bool rej_tb = fb_apply(&bad) != NULL;
  sc_cmd(&bad, 942, CMD_WINDOW, WIN_OP_FULLSCREEN, 9u, "");
  bool rej_fs = fb_apply(&bad) != NULL;
  sc_cmd(&bad, 9421, CMD_APP, APP_OP_SOUND, 650u, "data:audio/wav;base64,UklGRg==");
  bool rej_vol = fb_apply(&bad) != NULL;

  Fb okf = {0};
  sc_cmd(&okf, 943, CMD_APP, APP_OP_BADGE, 0, "7");
  bool ok_badge = !fb_apply(&okf) && cmd_last[1] == CMD_APP && cmd_last[2] == APP_OP_BADGE && !strcmp(cmd_text, "7");
  sc_cmd(&okf, 944, CMD_APP, APP_OP_ATTENTION, 1, "");
  bool ok_attn = !fb_apply(&okf) && cmd_last[2] == APP_OP_ATTENTION && cmd_last[3] == 1;
  sc_cmd(&okf, 945, CMD_APP, APP_OP_ICON, 0, SC_TINY_PNG_URI);
  bool ok_icon = !fb_apply(&okf) && cmd_last[2] == APP_OP_ICON;
  sc_cmd(&okf, 946, CMD_APP, APP_OP_SOUND, 65, "data:audio/wav;base64,UklGRg==");
  bool ok_snd = !fb_apply(&okf) && cmd_last[2] == APP_OP_SOUND && cmd_last[3] == 65;
  sc_cmd(&okf, 947, CMD_APP, APP_OP_MENU, 0, "section\tNex\nitem\tm.new\t新建\tMod+T\t");
  bool ok_menu = !fb_apply(&okf) && cmd_last[2] == APP_OP_MENU;
  sc_cmd(&okf, 948, CMD_WINDOW, WIN_OP_TITLEBAR, WIN_TITLEBAR_HIDDEN_INSET, "");
  bool ok_tb = !fb_apply(&okf) && cmd_last[1] == CMD_WINDOW && cmd_last[2] == WIN_OP_TITLEBAR && cmd_last[3] == WIN_TITLEBAR_HIDDEN_INSET;
  sc_cmd(&okf, 949, CMD_WINDOW, WIN_OP_FULLSCREEN, 2, "");
  bool ok_fs = !fb_apply(&okf) && cmd_last[2] == WIN_OP_FULLSCREEN && cmd_last[3] == 2;
  sc_cmd(&okf, 950, CMD_WINDOW, WIN_OP_START_DRAG, 0, "");
  bool ok_drag = !fb_apply(&okf) && cmd_last[2] == WIN_OP_START_DRAG;
  ok("M24 CMD_APP 五大原生动作与 WIN_OP_TITLEBAR / FULLSCREEN / START_DRAG 边界拒收及合法透传全准确",
     rej_app_op && rej_tb && rej_fs && rej_vol && ok_badge && ok_attn && ok_icon && ok_snd && ok_menu && ok_tb && ok_fs && ok_drag);

  // 2. M24 KANIM_ROTATE 合成通道（绕中心旋转 AABB + 逆变换命中测试）与 LOOP / PINGPONG C11 无限循环
  m10_scene();
  // m10_scene 中面板 10 为 200x99，中心 (100, 49.5)；内部按钮 13 在 [10, 50, 100, 20]，按钮中心 (60, 60)
  float orig_w = g_nodes[10].w, orig_h = g_nodes[10].h;
  float cx = orig_w * 0.5f, cy = orig_h * 0.5f;
  float btn_cx = g_nodes[13].x + g_nodes[13].w * 0.5f, btn_cy = g_nodes[13].y + g_nodes[13].h * 0.5f;
  // 顺时针旋转 90 度后，按钮 13 的屏幕中心变换至 (cx - (btn_cy - cy), cy + (btn_cx - cx))
  float rot_btn_x = cx - (btn_cy - cy), rot_btn_y = cy + (btn_cx - cx);
  Fb af = {0};
  SC_ANIM(&af, 10, 41, 100, KEASE_LINEAR, KANIM_ROTATE | KANIM_HOLD_END, KANIM_DLY_LOOP, sc_f(0.f), sc_f(360.f));
  bool rot_sent = !fb_apply(&af), nl = false;
  uint32_t ev0 = ev_n;
  m10_step(0, &nl);
  bool rot_on = m10_step(25, &nl); // 25/100 -> 90 度（宽高在新 AABB 中完全互换）
  float box90[4] = {0}, clip90[4] = {0};
  core_box(10, box90, clip90);
  uint32_t hl = 0;
  uint32_t hit_in_rot = core_hit(rot_btn_x, rot_btn_y, &hl);
  uint32_t hit_out_rot = core_hit(btn_cx, btn_cy, &hl);
  // 继续推进到 150ms（跨过第 1 周期进入第 2 周期 50% = 180 度 = pi 弧度）：LOOP 不触发 EV_ANIM_DONE 且持续活跃
  bool loop_alive = m10_step(150, &nl) && core_animating() && ev_n == ev0 && near_(core_anim_rot(&g_nodes[10]), 3.14159f);

  // PINGPONG 往返呼吸：0..100ms 从 0 -> 1，100..200ms 从 1 -> 0；在 175ms 处应精确回落到 0.25
  SC_ANIM(&af, 20, 42, 100, KEASE_LINEAR, KANIM_OPACITY, KANIM_DLY_LOOP | KANIM_DLY_PINGPONG, sc_f(0.f), sc_f(1.f));
  fb_apply(&af);
  m10_step(200, &nl); // start_ns = 200ms
  bool pp_on = m10_step(375, &nl); // elapsed = 175ms -> 第 1 反向周期 75% -> u = 0.25
  bool pp_ok = pp_on && near_(alpha_of(&g_nodes[20]), 0.25f);

  // 开启系统减弱动态效果（Reduce Motion）时，未标记 KANIM_FORCE 的无限循环立即收敛到终点，不挂死 VSync
  core_set_reduce_motion(true);
  SC_ANIM(&af, 20, 43, 100, KEASE_LINEAR, KANIM_OPACITY, KANIM_DLY_LOOP | KANIM_DLY_PINGPONG, sc_f(0.2f), sc_f(0.9f));
  fb_apply(&af);
  m10_step(400, &nl);
  bool rm_stops_nonforce = !g_nodes[20].anim && near_(alpha_of(&g_nodes[20]), 1.f);
  core_set_reduce_motion(false);

  ok("M24 C11 动效引擎：KANIM_ROTATE 旋转 AABB/逆变换命中测试、LOOP/PINGPONG 零 JS 唤醒循环与减弱动态效果收敛全准确",
     rot_sent && rot_on && near_(box90[2], orig_h) && near_(box90[3], orig_w) &&
     hit_in_rot == 13 && hit_out_rot != 13 && loop_alive && pp_ok && rm_stops_nonforce);

  // 3. M24 OSC 7501 rev 0.4（冒号键值 + Base64 title/msg + blocked/kind）+ OSC 133;A 自动清理/存活规则 + OSC 52
  kuaw_ext_shutdown();
  g_ut_done_cnt = 0;
  char nex_dir[256];
  snprintf(nex_dir, sizeof nex_dir, "/tmp/kuaw-ut-m24-%d", (int)getpid());
  setenv("KUAW_NEX_HOME", nex_dir, 1);
  kuaw_ext_register(kuaw_ext_pty());

  KuawExtResult sp = {0}, f1 = {0}, s1 = {0}, f2 = {0}, s2 = {0}, f3 = {0}, s3 = {0}, cl = {0};
  (void)ut_call_async_once("pty", "spawn", "{\"cols\":40,\"rows\":6,\"shell\":\"/bin/sh\",\"cmd\":\"cat\"}", NULL, 0, &sp);
  // Base64("Bash Tool") = "QmFzaCBUb29s", Base64("Approve rm") = "QXBwcm92ZSBybQ==", Base64("CLIP_OK") = "Q0xJUF9PSw=="
  const char *osc_rev4 =
    "\x1b]133;A\x07"
    "\r\ncmd1\r\n\x1b]133;A\x07"
    "\x1b]52;c;Q0xJUF9PSw==\x07"
    "\x1b]7501;state=blocked:kind=permission:id=claude/t1:app=claude:progress=55:title=QmFzaCBUb29s:msg=QXBwcm92ZSBybQ==\x07";
  (void)ut_call_async_once("pty", "feedSynthetic", "{\"paneId\":1}", (const uint8_t *)osc_rev4, strlen(osc_rev4), &f1);
  bool rev4_ok = ut_call_async_once("pty", "snapshot", "{\"paneId\":1}", NULL, 0, &s1) && s1.text &&
                 strstr(s1.text, "\"agentState\":\"blocked\"") != NULL &&
                 strstr(s1.text, "\"agentKind\":\"permission\"") != NULL &&
                 strstr(s1.text, "\"agentTitle\":\"Bash Tool\"") != NULL &&
                 strstr(s1.text, "\"agentSummary\":\"Approve rm\"") != NULL &&
                 strstr(s1.text, "\"progressPct\":55") != NULL &&
                 strstr(s1.text, "\"promptRows\":[0,2]") != NULL;
  // OSC 133;A 必须自动清理 blocked -> idle，而 done 状态跨过 OSC 133;A 必须存活！
  const char *osc_prompt = "\r\n\x1b]133;A\x07";
  (void)ut_call_async_once("pty", "feedSynthetic", "{\"paneId\":1}", (const uint8_t *)osc_prompt, strlen(osc_prompt), &f2);
  bool clear_blocked_ok = ut_call_async_once("pty", "snapshot", "{\"paneId\":1}", NULL, 0, &s2) && s2.text &&
                          strstr(s2.text, "\"agentState\":\"idle\"") != NULL &&
                          strstr(s2.text, "\"agentKind\":\"\"") != NULL;
  const char *osc_done_survive = "\x1b]7501;state=done:app=claude:msg=RG9uZQ==\x07\r\n\x1b]133;A\x07";
  (void)ut_call_async_once("pty", "feedSynthetic", "{\"paneId\":1}", (const uint8_t *)osc_done_survive, strlen(osc_done_survive), &f3);
  bool done_survives_ok = ut_call_async_once("pty", "snapshot", "{\"paneId\":1}", NULL, 0, &s3) && s3.text &&
                          strstr(s3.text, "\"agentState\":\"done\"") != NULL &&
                          strstr(s3.text, "\"agentSummary\":\"Done\"") != NULL;
  (void)ut_call_async_once("pty", "close", "{\"paneId\":1}", NULL, 0, &cl);
  kuaw_ext_result_dispose(&sp); kuaw_ext_result_dispose(&f1); kuaw_ext_result_dispose(&s1);
  kuaw_ext_result_dispose(&f2); kuaw_ext_result_dispose(&s2); kuaw_ext_result_dispose(&f3);
  kuaw_ext_result_dispose(&s3); kuaw_ext_result_dispose(&cl);
  kuaw_ext_shutdown();
  char p1[300];
  snprintf(p1, sizeof p1, "%s/bin/kex", nex_dir); unlink(p1);
  snprintf(p1, sizeof p1, "%s/bin/rex", nex_dir); unlink(p1);
  snprintf(p1, sizeof p1, "%s/bin", nex_dir); rmdir(p1);
  snprintf(p1, sizeof p1, "%s/server.json", nex_dir); unlink(p1);
  rmdir(nex_dir);
  unsetenv("KUAW_NEX_HOME");
  ok("M24 OSC 7501 rev 0.4 冒号键值 + Base64 解码、OSC 133;A 提示符记录与 blocked 自动复位/done 跨提示符存活全通过",
     rev4_ok && clear_blocked_ok && done_survives_ok);
  core_reset();
}

// 收发坐标的文本格式不能跟着系统区域走（为什么见 core/num.c）
static void numbers(void) {
  static const char *pat[] = {"0", "1", "2", "4"}, *pf[] = {"%.0f", "%.1f", "%.2f", "%.4f"};
  uint32_t s = 2463534242u, off = 0;
  char a[64], b[64];
  for (uint32_t i = 0; i < 200000; i++) {
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    float v = (float)(int32_t)s / (float)(1u << (s % 32)); // 从零点几到二十亿，正负都有；不少正好落在 .5 上，专查舍入
    uint32_t n = kuaw_fmt_nums(a, sizeof a, pat[i & 3], &v);
    snprintf(b, sizeof b, pf[i & 3], v);
    if (n != strlen(a) || strcmp(a, b)) { if (!off++) printf("  %.9g 写成 %s，printf 是 %s\n", v, a, b); }
  }
  ok("写数字：20 万个随机数和 printf 一字不差", !off);
  float odd[3] = {NAN, INFINITY, -0.04f}, got[4] = {7, 7, 7, 7};
  ok("写数字：nan、无穷大、放不下都不会出乱子", kuaw_fmt_nums(a, sizeof a, "0,0;1", odd) == strlen("nan,900000000000000;-0.0") && !strcmp(a, "nan,900000000000000;-0.0") && !kuaw_fmt_nums(a, 5, "1,1", odd) && !a[0]);
  ok("读数字：nan 算一个，缺的那几项保持原样", kuaw_parse_nums("nan,-1.25e1,", got, 4) == 2 && isnan(got[0]) && got[1] == -12.5f && got[2] == 7 && !kuaw_parse_nums("", got, 4) && !kuaw_parse_nums(NULL, got, 4));

  bool de = setlocale(LC_NUMERIC, "de_DE.UTF-8") != NULL;
  snprintf(b, sizeof b, "%.1f", 1.5);
  ok("（前提）切到了小数点是逗号的区域", de && !strcmp(b, "1,5"));
  core_reset();
  scene_m2();
  core_safe_insets(0, 0, 0, 0);
  ev_n = 0;
  core_layout(640.5f, 320.25f);
  bool vp = ev_n >= 1 && ev_last[0] == EV_VIEWPORT && !strncmp(ev_text, "640.5,320.2,", 12);
  Fb rf = {0};
  sc_cmd(&rf, 101, CMD_RECT, SC_M2_LEFT, 0, "");
  bool rect = !fb_apply(&rf) && ev_last[0] == EV_REPLY && kuaw_parse_nums(ev_text, got, 4) == 4 && fabsf(got[2] - g_nodes[SC_M2_LEFT].w) < .06f;
  Svg *sv = svg_compile("M1.5 2.25L3.75 4", 16, SVG_FILL, 16, 16, 0);
  bool path = sv && sv->ncmd == 2 && sv->cmds[0].p[0] == 1.5f && sv->cmds[0].p[1] == 2.25f && sv->cmds[1].p[0] == 3.75f;
  svg_free(sv);
  char *end;
  ok("德语区域下：视口、控件位置、图标路径、JSON 里的小数都照样对", vp && rect && path && kuaw_strtod("0.1}", &end) == 0.1 && *end == '}');
  setlocale(LC_NUMERIC, "en_US.UTF-8");
  core_reset();
}

// 共用绘制：不落笔，只记下画笔被叫了什么
static char pl[8192];
static uint32_t pl_n, pl_deep, pl_top;
static void pl_add(const char *f, ...) {
  va_list v;
  va_start(v, f);
  int k = vsnprintf(pl + pl_n, sizeof pl - pl_n, f, v);
  va_end(v);
  if (k > 0 && pl_n + (uint32_t)k < sizeof pl) pl_n += (uint32_t)k;
}
static void pl_push(void) { if (++pl_top > pl_deep) pl_deep = pl_top; }
static void pl_box(void *g, const KBox *b) { (void)g; pl_add("框%g,%g,%g,%g#%08x/%08x ", b->x, b->y, b->w, b->h, b->bg, b->line); }
static void pl_text(void *g, uint32_t id, const float in[4], const char *t, uint32_t n, uint32_t fg, int al, float a) { (void)g; (void)in; (void)al; (void)a; pl_add("字%u:%.*s#%08x ", id, (int)n, t, fg); }
static void pl_svg(void *g, uint32_t id, float x, float y, float k, float w, uint32_t c) { (void)g; (void)x; (void)y; (void)w; (void)c; pl_add("图标%u*%g ", id, k); }
static void pl_image(void *g, uint32_t id, const float in[4], float r, float a) { (void)g; (void)in; (void)r; (void)a; pl_add("图片%u ", id); }
static void pl_path(void *g, const SvgCmd *c, uint32_t n, uint32_t rgba) { (void)g; pl_add("路径%u@%g,%g#%08x ", n, c[0].p[4], c[0].p[5], rgba); }
static void pl_clip(void *g, const float r[4], float sc, bool sr) { (void)g; pl_push(); pl_add("裁%g,%g,%g,%g%s%g( ", r[0], r[1], r[2], r[3], sr ? "滚" : "", sc); }
static void pl_unclip(void *g) { (void)g; pl_top--; pl_add(") "); }
static void pl_xform(void *g, const float m[5], float rot) { (void)g; pl_push(); pl_add("变%g转%.1f[ ", m[4], rot); }
static void pl_unxform(void *g, float rot) { (void)g; (void)rot; pl_top--; pl_add("] "); }
static const char *paint_log(bool touch, float x0, float y0, float x1, float y1, uint32_t editing) {
  KPaintOps o = {pl_box, pl_text, pl_svg, pl_image, pl_path, pl_clip, pl_unclip, pl_xform, pl_unxform, touch};
  pl_n = pl_deep = pl_top = 0;
  pl[0] = 0;
  core_paint(&o, NULL, (const float[4]){x0, y0, x1, y1}, editing);
  return pl;
}
static void paint_walk(void) {
  core_reset();
  core_scale(1);
  Fb f = {0};
  sc_style(&f, 1, 0, 0, 0, 0, 0, 0, SC_INK);
  sc_style(&f, 2, 0, 60, 20, 0, 0, 0xff0000ffu, SC_INK);
  sc_style(&f, 3, 0, 150, 90, 0, 0, 0x00ff0080u, SC_INK);
  sc_style(&f, 4, 0, 80, 30, 0, 0, 0xffffffffu, 0x112233ffu);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  sc_node(&f, 11, K_BOX, 2, 10, NULL);   // 小父框
  sc_node(&f, 12, K_BOX, 3, 11, NULL);   // 比父框大，伸出去
  sc_node(&f, 13, K_BUTTON, 4, 10, "按钮");
  sc_node(&f, 14, K_INPUT, 4, 10, "abc");
  ok("共用绘制：场景建成", !fb_apply(&f));
  core_layout(400, 300);
  float cy = g_nodes[12].y, by = g_nodes[13].y + 5;
  bool spill = !strstr(paint_log(false, 0, cy + 60, 400, cy + 70, 0), "#ff0000ff") && strstr(pl, "#00ff0080");
  if (!spill) printf("  %s\n", pl);
  ok("父框不在要画的范围里，伸出去的子元素照样画（以前安卓上会整个消失）", spill);

  g_down_node = 13;
  bool desk = !strstr(paint_log(false, 0, 0, 400, 300, 0), "#00000024"), touch = strstr(paint_log(true, 0, 0, 400, 300, 0), "#00000024") != NULL;
  g_down_node = 0;
  g_nodes[13].hot = 1;
  bool hover = strstr(paint_log(false, 0, by, 400, by + 1, 0), "#00000010") != NULL;
  g_nodes[13].hot = 0;
  ok("按下的颜色：触屏按下就变；桌面上鼠标拖出按钮就不算按着；悬停是浅一档", desk && touch && hover);

  bool shown = strstr(paint_log(false, 0, 0, 400, 300, 0), "字14:abc") != NULL;
  bool native = !strstr(paint_log(false, 0, 0, 400, 300, 14), "字14:") && strstr(pl, "/0067c0ff") != NULL;
  g_field_veiled = true;
  bool veiled = strstr(paint_log(false, 0, 0, 400, 300, 14), "字14:abc") != NULL;
  g_field_veiled = false;
  ok("正在编辑的输入框：边框换强调色，字交给系统控件；系统控件被遮住时又要自己画", shown && native && veiled);

  Fb h = {0};
  SC_ANIM(&h, 12, 1, 50, 0, KANIM_OPACITY | KANIM_FORCE | KANIM_HOLD_END, 0, sc_f(1), sc_f(.5f));
  SC_ANIM(&h, 13, 2, 50, 0, KANIM_SCALE | KANIM_FORCE | KANIM_HOLD_END, 0, sc_f(1), sc_f(2));
  const char *e = fb_apply(&h);
  bool nl = false;
  core_anim_tick(kuaw_now(), &nl);
  core_anim_tick(kuaw_now() + 1000000000ull, &nl);
  paint_log(false, 0, 0, 400, 300, 0);
  bool faded = strstr(pl, "#00ff0040") && strstr(pl, "变2转0.0[ "); // 透明度乘进颜色，放大走变形
  if (e || pl_top || !faded) printf("  %s %s\n", e ? e : "", pl);
  ok("动画：半透明直接乘进颜色，放大套一层变形，进出配平", !e && !pl_top && faded);

  core_reset(); // 几百层滚动区套在一起
  Fb d = {0};
  sc_style(&d, 1, 0, 200, 100, 0, 0, SC_WHITE, SC_INK);
  uint32_t up = 1;
  for (uint32_t i = 0; i < 600; i++) {
    sc_node(&d, 10 + i, K_SCROLL, 1, up, NULL);
    up = 10 + i;
  }
  e = fb_apply(&d);
  core_layout(400, 300);
  paint_log(false, 0, 0, 400, 300, 0);
  ok("套 600 层滚动区：画笔最多进 256 层，不会写越界", !e && !pl_top && pl_deep > 100 && pl_deep <= KPAINT_MAX_PUSH);
  core_reset();
}

// 附加样式（OP_STYLE_MORE）：12 个字放不下的那些
static uint32_t count_of(const char *s, const char *what) {
  uint32_t n = 0;
  for (const char *p = s; (p = strstr(p, what)); p += strlen(what)) n++;
  return n;
}
extern uint32_t core_z_styles; // internal.h 里的，测试不引它
void core_notify_damage(uint32_t id);
static void more_styles(void) {
  core_reset();
  core_scale(1);
  Fb f = {0};
  sc_style(&f, 1, 1u << S_ALIGN, 0, 0, 0, 0, 0, SC_INK);              // 不拉伸的父框
  sc_style(&f, 2, 0, 100, 300, 0, 0, 0xffffffffu, SC_INK);            // max-h-80
  FB_OP(&f, OP_STYLE_MORE, 2, KX_MAXH, sc_f(80));
  sc_style(&f, 3, 0, 90, 0, 0, 0, 0xffffffffu, SC_INK);               // aspect-1.5
  FB_OP(&f, OP_STYLE_MORE, 3, KX_ASPECT, sc_f(1.5f));
  sc_style(&f, 4, 0, 50, 20, 0, 0, 0xffffffffu, SC_INK);              // -mt-10，底边 3 像素
  FB_OP(&f, OP_STYLE_MORE, 4, KX_BORDER | KX_MARGIN, 0, 0, 0, sc_f(3), 0, 0, sc_f(-10), 0);
  sc_style(&f, 5, 0, 400, 0, 0, 0, 0, SC_INK);                        // pt-300
  FB_OP(&f, OP_STYLE_MORE, 5, KX_PAD, 0, 0, sc_f(300), 0);
  sc_style(&f, 6, 0, 30, 30, 0, 0, 0xff0000ffu, SC_INK);              // absolute right-5 bottom-7
  FB_OP(&f, OP_STYLE_MORE, 6, KX_POS | KX_ABS, sc_f(NAN), sc_f(5), sc_f(NAN), sc_f(7));
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  sc_node(&f, 12, K_BOX, 2, 10, NULL);
  sc_node(&f, 13, K_BOX, 3, 10, NULL);
  sc_node(&f, 14, K_BOX, 4, 10, NULL);
  sc_node(&f, 15, K_BOX, 5, 10, NULL);
  sc_node(&f, 16, K_BOX, 6, 15, NULL);
  const char *e = fb_apply(&f);
  if (e) printf("  %s\n", e);
  core_layout(500, 900);
  const Node *N = g_nodes;
  ok("附加样式：最大高度、宽高比、负外边距、超过 255 的内边距都生效",
     !e && N[12].h == 80 && N[13].h == 60 && N[14].y == N[13].y + 60 - 10 && N[15].h == 300);
  ok("附加样式：绝对定位按父框的右下角摆，不占位置", N[16].x == N[15].x + 400 - 5 - 30 && N[16].y == N[15].y + 300 - 7 - 30 && N[16].w == 30);
  float x, y, w, h;
  core_inner(&N[14], &x, &y, &w, &h);
  ok("附加样式：内容区只让出有边框的那一边", w == 50 && h == 17 && y == N[14].y);
  char want[96];
  snprintf(want, sizeof want, "框%g,%g,50,3#ccccccff", N[14].x, N[14].y + 17);
  ok("单边边框：直接画一条，不走路径", strstr(paint_log(false, 0, 0, 500, 900, 0), want) && !strstr(pl, "路径"));

  Fb t = {0}; // 换主题就是对在用的编号重发一遍
  sc_style(&t, 4, 0, 50, 20, 0, 0, 0x111111ffu, SC_INK);
  FB_OP(&t, OP_STYLE_MORE, 4, KX_BORDER | KX_MARGIN, 0, 0, 0, sc_f(3), 0, 0, sc_f(-10), 0);
  sc_style(&t, 6, 0, 30, 30, 0, 0, 0x222222ffu, SC_INK);
  FB_OP(&t, OP_STYLE_MORE, 6, KX_POS | KX_ABS, sc_f(NAN), sc_f(5), sc_f(NAN), sc_f(7));
  bool again = !fb_apply(&t);
  core_layout(500, 900);
  ok("换主题之后，附加样式里管排版的那些还在", again && N[14].y == N[13].y + 60 - 10 && N[16].x == N[15].x + 400 - 5 - 30);

  Fb g = {0};
  sc_style(&g, 2, 1u << S_BORDER, 100, 60, 0, 0, 0xffffffffu, SC_INK); // 四角不同 + 阴影
  FB_OP(&g, OP_STYLE_MORE, 2, KX_SHADOW | KX_RADIUS, 0, sc_f(4), sc_f(12), 0x00000080u, sc_f(20), sc_f(0), sc_f(6), sc_f(0));
  bool shot = !fb_apply(&g);
  core_layout(500, 900);
  KDamage d;
  core_take_damage(500, 900, &d);
  paint_log(false, 0, 0, 500, 900, 0);
  uint32_t layers = count_of(pl, "#000000");
  if (layers < 6 || layers > 64 || !strstr(pl, "路径9@")) printf("  %s\n", pl);
  ok("阴影分层叠出来，四角圆角的底色和边框各一条路径", shot && layers >= 6 && layers <= 64 && strstr(pl, "路径9@") && strstr(pl, "#ffffffff") && strstr(pl, "#ccccccff"));
  ok("只重画阴影那一圈时也会画到它", count_of(paint_log(false, 0, N[12].y + 60 + 10, 500, N[12].y + 60 + 12, 0), "#000000") >= 1);
  core_notify_damage(12);
  bool some = core_take_damage(500, 900, &d) && !d.full;
  ok("脏区包住阴影：框下面多出 模糊 + 下移", some && d.bounds[1] + d.bounds[3] >= N[12].y + 60 + 12 + 4);

  core_reset(); // 三个叠在一起的方块，z 分别是 5、无、-1
  Fb z = {0};
  sc_style(&z, 1, 0, 100, 100, 0, 0, 0, SC_INK);
  static const uint32_t col[3] = {0xff0000ffu, 0x00ff00ffu, 0x0000ffffu};
  for (uint32_t i = 0; i < 3; i++) {
    sc_style(&z, 10 + i, 0, 50, 50, 0, 0, col[i], SC_INK);
    if (i == 1) FB_OP(&z, OP_STYLE_MORE, 11, KX_POS | KX_ABS, 0, sc_f(NAN), 0, sc_f(NAN));
    else FB_OP(&z, OP_STYLE_MORE, 10 + i, KX_Z | KX_POS | KX_ABS, (uint32_t)(i ? -1 : 5), 0, sc_f(NAN), 0, sc_f(NAN));
  }
  sc_node(&z, 20, K_BOX, 1, 1, NULL);
  for (uint32_t i = 0; i < 3; i++) {
    FB_OP(&z, OP_CREATE, 21 + i, K_BOX, (10 + i) | (NF_CLICK << 16));
    FB_OP(&z, OP_INSERT, 20, 21 + i, 0);
  }
  e = fb_apply(&z);
  if (e) printf("  %s\n", e);
  core_layout(200, 200);
  const char *q = paint_log(false, 0, 0, 200, 200, 0), *r1 = strstr(q, "#0000ffff"), *r2 = strstr(q, "#00ff00ff"), *r3 = strstr(q, "#ff0000ff");
  ok("z-index：小的先画，大的后画盖在上面", !e && r1 && r2 && r3 && r1 < r2 && r2 < r3);
  ok("z-index：点下去命中的是看得见的那个", core_hit(10, 10, NULL) == 21);
  Fb z2 = {0};
  sc_style(&z2, 10, 0, 50, 50, 0, 0, col[0], SC_INK); // 重发 DEFSTYLE，附加的那份要跟着清掉
  fb_apply(&z2);
  ok("重新定义样式会清掉附加的那一份", !g_mores[10] && core_z_styles == 1);

  static const uint32_t bad[][7] = {
    {3, 12, 1u << 20, 0}, {3, 999, KX_MAXH, 0}, {4, 12, KX_MAXH, 0xbf800000u}, {4, 12, KX_ASPECT, 0x7fc00000u}, {4, 12, KX_Z, 40000}, {3, 12, KX_BORDER}, {7, 12, KX_SHADOW, 0, 0, 0x44000000u, 0},
  };
  uint32_t kept = 0;
  for (uint32_t i = 0; i < sizeof bad / sizeof *bad; i++) {
    Fb b = {0};
    fb_op(&b, OP_STYLE_MORE, (int)bad[i][0] - 1, bad[i] + 1);
    if (!fb_apply(&b)) { kept++; printf("  第 %u 个坏样式没被拒收\n", i); }
  }
  ok("附加样式：不认识的位、没定义的编号、负数、NaN、缺字段都拒收", !kept);
  core_reset();
}

// 画到自己框外面的东西：旧阴影要擦干净，伸出去的子元素要点得中
static void sc_abs(Fb *f, uint32_t sid, uint32_t w, uint32_t h, uint32_t bg, float l, float t) {
  sc_style(f, sid, 0, w, h, 0, 0, bg, SC_INK);
  FB_OP(f, OP_STYLE_MORE, sid, KX_POS | KX_ABS, sc_f(l), sc_f(NAN), sc_f(t), sc_f(NAN));
}
static void sc_glow(Fb *f, uint32_t sid) { // 100,100 处的方块，阴影模糊 20
  sc_style(f, sid, 0, 100, 100, 0, 0, 0xeeeeeeffu, SC_INK);
  FB_OP(f, OP_STYLE_MORE, sid, KX_SHADOW | KX_POS | KX_ABS, 0, 0, sc_f(20), 0x000000ffu, sc_f(100), sc_f(NAN), sc_f(100), sc_f(NAN));
}
static bool dirty_ring(void) { // 这一帧的脏区盖不盖得住 100,100,100,100 外面 20 像素那一圈，又不是整窗重画
  KDamage d;
  core_layout(500, 500);
  return core_take_damage(500, 500, &d) && !d.full && d.bounds[0] <= 80 && d.bounds[1] <= 80 && d.bounds[0] + d.bounds[2] >= 220 && d.bounds[1] + d.bounds[3] >= 220;
}
static void reach_out(void) {
  core_reset();
  core_scale(1);
  KDamage d;
  bool nl;
  Fb f = {0};
  sc_style(&f, 1, 0, 500, 500, 0, 0, SC_WHITE, SC_INK);
  sc_glow(&f, 2);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  sc_node(&f, 12, K_BOX, 2, 10, NULL);
  bool ready = !fb_apply(&f);
  core_layout(500, 500);
  core_take_damage(500, 500, &d);
  Fb g = {0};
  sc_abs(&g, 2, 100, 100, 0xeeeeeeffu, 100, 100);
  ok("同一个样式编号重新定义、去掉了阴影：旧阴影那一圈也重画", ready && !fb_apply(&g) && dirty_ring());

  Fb h = {0};
  sc_glow(&h, 3);
  FB_OP(&h, OP_HOVER, 12, 3);
  fb_apply(&h);
  core_layout(500, 500);
  core_take_damage(500, 500, &d);
  core_pointer_move(150, 150, &nl);
  bool on = g_nodes[12].hot && dirty_ring();
  core_pointer_move(400, 400, &nl);
  ok("悬停才有的阴影：移上去画出来，移开擦干净", on && !g_nodes[12].hot && dirty_ring());
  core_pointer_leave();

  core_reset();
  Fb s = {0};
  sc_style(&s, 1, 0, 500, 500, 0, 0, SC_WHITE, SC_INK);
  sc_abs(&s, 2, 100, 100, 0xeeeeeeffu, 100, 100); // 父框，占 100～200
  sc_abs(&s, 3, 40, 40, 0xff0000ffu, 80, -20);    // 角标，占 180～220、80～120
  sc_abs(&s, 4, 40, 40, 0, -40, 0);               // 什么都没画的框，伸到左边
  sc_abs(&s, 5, 40, 40, 0x00ff00ffu, 60, 100);    // 兄弟，正好在上面那个空框底下
  sc_abs(&s, 6, 10, 10, 0, 0, 0);                 // 小空框，它的子元素伸得很远
  sc_abs(&s, 7, 20, 20, 0x0000ffffu, 0, 150);
  sc_abs(&s, 8, 100, 100, 0, 300, 100);           // 滚动区，占 300～400
  sc_abs(&s, 9, 20, 20, 0x00ffffffu, 10, 10);
  static const uint32_t node[][4] = {{10, K_BOX, 1, 1}, {15, K_BOX, 5 | NF_CLICK << 16, 10}, {12, K_BOX, 2 | NF_CLICK << 16, 10}, {13, K_BOX, 3 | NF_CLICK << 16, 12}, {14, K_BOX, 4, 12},
                                     {16, K_BOX, 6, 12}, {17, K_BOX, 7 | NF_CLICK << 16, 16}, {18, K_SCROLL, 8, 10}, {19, K_BOX, 3 | NF_CLICK << 16, 18}, {20, K_BOX, 9 | NF_CLICK << 16, 12}};
  for (uint32_t i = 0; i < sizeof node / sizeof *node; i++) sc_node(&s, node[i][0], node[i][1], node[i][2], node[i][3], NULL);
  const char *e = fb_apply(&s);
  if (e) printf("  %s\n", e);
  core_layout(500, 500);
  ok("角标伸到父框外面的那一半也点得中，再往外就点不中", !e && core_hit(190, 110, NULL) == 13 && core_hit(215, 90, NULL) == 13 && core_hit(225, 90, NULL) == 0 && core_hit(150, 150, NULL) == 12);
  ok("隔着两层伸出去的也点得中", core_hit(110, 260, NULL) == 17);
  ok("伸出去的部分什么都没画：不挡旁边的兄弟", core_hit(70, 110, NULL) == 15);
  ok("滚动区里伸出去的被裁掉了，点不中", core_hit(390, 110, NULL) == 19 && core_hit(410, 110, NULL) == 0);
  core_pointer_move(215, 90, &nl);
  ok("鼠标在伸出去的角标上：角标和父框都算悬停，和网页一样", g_nodes[13].hot && g_nodes[12].hot);
  Fb m = {0};
  SC_ANIM(&m, 20, 0, 1, KEASE_LINEAR, KANIM_TY | KANIM_HOLD_END, 0, sc_f(0), sc_f(-60));
  fb_apply(&m), core_layout(500, 500);
  m10_step(1020, &nl), m10_step(1030, &nl);
  ok("动画把它挪出了父框：点画出来的位置算点中", core_hit(120, 60, NULL) == 20 && core_hit(120, 120, NULL) == 12);
  Fb v = {0};
  FB_OP(&v, OP_STYLE, 12, 2 | (NF_CLICK | NF_HIDE) << 16);
  fb_apply(&v), core_layout(500, 500);
  ok("父框藏起来之后，伸出去的也点不中了", core_hit(215, 90, NULL) == 0 && core_hit(110, 260, NULL) == 0);
  core_reset();
}

// 多窗口：一个节点池、一张样式表，每个窗口各排各的
static void mw_grid(Fb *f, uint32_t base, uint32_t up) { // 三个平分宽度的格子，除不尽，专看对齐到哪种像素
  sc_node(f, base, K_BOX, 3, up, NULL);
  for (uint32_t i = 1; i <= 3; i++) sc_node(f, base + i, K_BOX, 4 | NF_CLICK << 16, base, NULL);
}
static bool on_pixels(uint32_t base, float scale) {
  for (uint32_t i = 1; i <= 3; i++) {
    const Node *n = &g_nodes[base + i];
    float a = n->x * scale, b = (n->x + n->w) * scale;
    if (fabsf(a - roundf(a)) > .002f || fabsf(b - roundf(b)) > .002f) return false;
  }
  return true;
}
static void windows(void) {
  static const KSurfaceOps OPS = {.resize = us_resize, .focus = us_focus, .drop = us_drop};
  enum { WIN = 50, HALL = 60, TERM = 74, FLD = 20, FLD2 = 58 };
  core_reset();
  core_scale(2);
  win_log[0] = 0;
  Fb f = {0};
  sc_style(&f, 1, 0, 0, 0, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 0, 24, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 3, S_ROW, 0, 40, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 4, S_GROW, 0, 0, 0, 0, 0xff0000ffu, SC_INK);
  sc_style(&f, 5, 0, 0, 80, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 6, 0, 0, 300, 0, 0, 0x00ff00ffu, SC_INK);
  mw_grid(&f, 10, 1);
  sc_node(&f, FLD, K_INPUT, 2, 1, "主");
  FB_OP(&f, OP_CREATE, WIN, K_WINDOW, 1);
  FB_OP(&f, OP_WINDOW, WIN, sc_f(200), sc_f(100), 0, 0);
  fb_s(&f, "日志");
  mw_grid(&f, 51, WIN);
  sc_node(&f, FLD2, K_INPUT, 2, WIN, "副");
  bool quiet = !win_log[0];
  FB_OP(&f, OP_INSERT, 1, WIN, 0);
  const char *e = fb_apply(&f);
  if (e) printf("  %s\n", e);
  KWin *w = core_win_at(1);
  ok("建窗口节点就开一个系统窗口，标题和大小带得过去；一帧收完才开", !e && quiet && !strcmp(win_log, "开1(日志) ") && g_win_n == 2 && w && w->root == WIN && w->want_w == 200 && w->want_h == 100);

  core_layout(400, 300);
  ev_n = 0;
  ok("切到第二个窗口", core_win_use(1) && core_win() == 1 && !core_win_use(2) && core_win() == 1);
  core_scale(1.5f);
  core_layout(200, 100);
  bool vp = ev_last[0] == EV_VIEWPORT && ev_last[1] == WIN && !strncmp(ev_text, "200.0,100.0,1.50,", 17);
  ok("两个窗口各排各的：大小不同，互不影响，也没跑进对方的内容里", vp && g_nodes[WIN].w == 200 && g_nodes[10].w == 400 && g_nodes[51].w == 200 && g_nodes[51].y == 0 && g_nodes[FLD].y == 40 && g_nodes[1].h == 300);
  ok("缩放不同：一个对齐 1.5 倍的像素，一个对齐 2 倍的", on_pixels(51, 1.5f) && !on_pixels(51, 2) && on_pixels(10, 2) && !on_pixels(10, 1.5f));
  ok("点击只落在当前窗口里", core_hit(10, 10, NULL) == 52 && core_win_use(0) && core_hit(10, 10, NULL) == 11);

  KDamage d;
  core_take_damage(400, 300, &d);
  core_win_use(1), core_take_damage(200, 100, &d);
  Fb g = {0};
  FB_OP(&g, OP_STYLE, 52, 3 | NF_CLICK << 16);
  core_win_use(0);
  fb_apply(&g);
  bool main_clean = core_win() == 0 && !core_take_damage(400, 300, &d);
  core_win_use(1);
  ok("副窗口里改颜色：只有副窗口要重画，而且只画那一块", main_clean && core_take_damage(200, 100, &d) && !d.full && d.bounds[2] < 80);
  Fb th = {0};
  sc_style(&th, 4, S_GROW, 0, 0, 0, 0, 0x0000ffffu, SC_INK);
  fb_apply(&th);
  bool both = core_take_damage(200, 100, &d);
  core_win_use(0);
  ok("换主题（重发样式）：两个窗口都要重画", both && core_take_damage(400, 300, &d));
  bool only = strstr(paint_log(false, 0, 0, 400, 300, 0), "#0000ffff") && !strstr(pl, "副") && strstr(pl, "主");
  core_win_use(1);
  ok("画哪个窗口就只画它自己的内容", only && strstr(paint_log(false, 0, 0, 200, 100, 0), "副") && !strstr(pl, "主"));

  core_win_use(0);
  field_enter(FLD);
  core_win_use(1);
  bool sep = !g_field;
  field_enter(FLD2);
  sep = sep && g_field == FLD2 && core_next_field(FLD2, false) == FLD2;
  core_win_use(0);
  ok("输入框各管各的：副窗口开始打字，主窗口那个还开着；Tab 不会跳到别的窗口", sep && g_field == FLD && core_next_field(FLD, false) == FLD);
  AxItem *ax = NULL;
  uint32_t an = core_ax_collect(&ax), in_win = 0;
  for (uint32_t i = 0; i < an; i++) in_win += ax[i].id >= WIN;
  core_ax_free(ax, an);
  ok("读屏只报当前窗口的内容", an && !in_win);

  Fb m = {0};
  sc_node(&m, 57, K_BOX, 2, WIN, NULL);
  sc_cmd(&m, 900, CMD_MODAL, 57, 0, "");
  fb_apply(&m);
  bool shut = core_in_modal_scope(11) && !core_in_modal_scope(52) && core_in_modal_scope(57) && !core_modal_root();
  core_win_use(1);
  shut = shut && core_modal_root() == 57;
  Fb un = {0};
  sc_cmd(&un, 901, CMD_MODAL, 0, WIN, "");
  fb_apply(&un);
  ok("副窗口里弹对话框：只挡副窗口，主窗口照样能点；关掉时说明是哪个窗口", shut && !core_modal_root() && core_in_modal_scope(52));

  field_leave(true);
  ev_n = 0;
  core_key("F5", 0);
  ok("副窗口里没有输入框时按快捷键：带上窗口编号", ev_last[0] == EV_KEY && ev_last[1] == WIN);
  bool nl;
  core_pointer_move(10, 10, &nl);
  core_win_use(0);
  core_pointer_leave();
  bool kept = g_nodes[52].hot;
  core_pointer_move(10, 10, &nl);
  ok("鼠标移到另一个窗口：原来那个晚到的“移出”不会清掉新窗口的悬停；移回来两边都对", kept && !g_nodes[52].hot && g_nodes[11].hot);

  // 带着终端的面板从主窗口搬到副窗口
  SurfLog l = {0};
  Fb p = {0};
  sc_node(&p, HALL, K_BOX, 1, 1, NULL);
  mw_grid(&p, 61, HALL);
  sc_node(&p, 70, K_SCROLL, 5, HALL, NULL);
  sc_node(&p, 71, K_BOX, 6, 70, NULL);
  sc_node(&p, TERM, K_SURFACE, 5, HALL, NULL);
  e = fb_apply(&p);
  core_surface_bind(TERM, &OPS, &l);
  core_layout(400, 300);
  core_surface_sync();
  core_scroll(70, 33);
  core_surface_focus(TERM);
  core_take_damage(400, 300, &d);
  core_win_use(1), core_take_damage(200, 100, &d), core_win_use(0);
  bool lit = !e && l.focus == 1 && !l.blur && g_surface == TERM && l.w == 400;
  destroyed = 0;
  Fb mv = {0};
  FB_OP(&mv, OP_INSERT, WIN, HALL, 0);
  e = fb_apply(&mv);
  ok("面板搬到另一个窗口：终端没被解绑，滚动位置还在，绑在旧画布上的缓存全清了", lit && !e && !l.drop && core_scroll_pos(70) == 33 && destroyed == 8 && core_win_of(TERM) == 1);
  bool here = core_take_damage(400, 300, &d);
  core_layout(400, 300);
  int told = l.resize;
  core_surface_sync(); // 轮到主窗口时新窗口还没排版，这时报出去的是旧宽度配新缩放
  bool early = l.resize != told;
  core_win_use(1);
  core_layout(200, 100);
  core_surface_sync();
  ok("搬到缩放不同的窗口：终端只收到一次新尺寸，而且是在新窗口里收到的，量字宽才用对缩放", !early && l.resize == told + 1 && l.win == 1 && l.scale == g_kw->scale && core_win() == 1);
  ok("搬完两个窗口都要重画；面板按新窗口的宽度和像素重新排", here && core_take_damage(200, 100, &d) && l.w == 200 && on_pixels(61, 1.5f) && !on_pixels(61, 2));
  bool carried = g_surface == TERM && l.blur == 1 && l.focus == 1;
  ev_n = 0;
  core_win_active(1);
  ok("键盘焦点跟着终端走：新窗口一激活就能接着打字", carried && l.focus == 2 && ev_last[0] == EV_WINDOW && ev_last[1] == WIN && ev_last[2] == WINEV_FOCUS && ev_n == 4 - 1 && core_win_use(0) && !g_surface);

  // 摘下来放着（KeepAlive），窗口关了，再挂回主窗口
  Fb k = {0};
  FB_OP(&k, OP_CREATE, 80, K_BOX, 1);
  FB_OP(&k, OP_INSERT, 80, HALL, 0);
  FB_OP(&k, OP_REMOVE, WIN);
  core_win_use(1);
  e = fb_apply(&k);
  bool closed = !e && strstr(win_log, "关1(日志)") && g_win_n == 1 && core_win() == 0 && !core_win_at(1) && !g_nodes[52].used;
  Fb b = {0};
  FB_OP(&b, OP_INSERT, 1, HALL, 0);
  fb_apply(&b);
  core_layout(400, 300);
  core_scale(1.5f);
  core_layout(400, 300);
  ok("窗口关了：当前窗口退回主窗口；之前搬出来的面板还能接着用", closed && !l.drop && on_pixels(61, 1.5f) && core_box(TERM, (float[4]){0}, (float[4]){0}));

  Fb bad1 = {0}, bad2 = {0}, bad3 = {0}, gone = {0};
  FB_OP(&bad1, OP_CREATE, 90, K_WINDOW, 1);
  FB_OP(&bad1, OP_INSERT, HALL, 90, 0);
  bool no1 = fb_apply(&bad1) != NULL;
  FB_OP(&bad2, OP_WINDOW, HALL, 0, 0, 0, 0);
  fb_s(&bad2, "");
  bool no2 = fb_apply(&bad2) != NULL;
  FB_OP(&bad3, OP_WINDOW, 90, 0x7fc00000u, 0, 0, 0);
  fb_s(&bad3, "");
  bool no3 = fb_apply(&bad3) != NULL;
  sc_cmd(&gone, 902, CMD_WINDOW, WIN_OP_GET | WIN << 8, 0, "");
  bool no4 = !fb_apply(&gone) && ev_last[0] == EV_REPLY && ev_last[1] == 902 && !ev_last[2];
  ok("窗口只能插在根下；不是窗口的节点、NaN 大小拒收；命令发给刚关掉的窗口只回失败，不拒收整帧", no1 && no2 && no3 && no4);
  win_log[0] = 0;
  core_reset();
  ok("重置：没打开过的窗口直接回收，不去关系统窗口", g_win_n == 1 && !win_log[0]);
}

typedef struct { // 和 zlib.h 的 z_stream 一样，免得为了测试多一个依赖
  const uint8_t *next_in; uint32_t avail_in; unsigned long total_in;
  uint8_t *next_out; uint32_t avail_out; unsigned long total_out;
  const char *msg; void *state, *zalloc, *zfree, *opaque;
  int data_type; unsigned long adler, reserved;
} z_stream_;
// 解 deflate。压缩数据现场用系统的 zlib 压，三种块（原样存、固定码表、动态码表）都走到
static void inflate_js(void) {
  void *z = dlopen("/usr/lib/libz.dylib", RTLD_NOW);
  int (*init)(z_stream_ *, int, int, int, int, int, const char *, int) = z ? (int (*)(z_stream_ *, int, int, int, int, int, const char *, int))dlsym(z, "deflateInit2_") : NULL;
  int (*run)(z_stream_ *, int) = z ? (int (*)(z_stream_ *, int))dlsym(z, "deflate") : NULL;
  int (*end)(z_stream_ *) = z ? (int (*)(z_stream_ *))dlsym(z, "deflateEnd") : NULL;
  if (!init || !run || !end) { ok("（前提）找到系统的 zlib", false); return; }
  enum { N = 70000 };
  uint8_t *src = malloc(N), *cmp = malloc(N * 2), *out = malloc(N);
  uint32_t s = 7, wrong = 0, crash = 0;
  for (int round = 0; round < 60; round++) {
    size_t n = round < 3 ? (size_t)round : 1 + (s * 2654435761u >> 8) % N;
    for (size_t i = 0; i < n; i++) { // 轮流来：几乎不能压的、很好压的、像代码的
      s ^= s << 13; s ^= s >> 17; s ^= s << 5;
      src[i] = round % 3 == 0 ? (uint8_t)s : round % 3 == 1 ? (uint8_t)(i / 700) : (uint8_t)"const x = (a, b) => a + b;\n"[(s >> 7) % 5 ? i % 27 : s % 27];
    }
    z_stream_ st = {0};
    init(&st, round % 4 == 3 ? 0 : 9, 8, -15, 8, round % 4 == 2 ? 4 : 0, "1.2.11", (int)sizeof st); // 0 级 = 原样存；策略 4 = 只用固定码表
    st.next_in = src, st.avail_in = (uint32_t)n, st.next_out = cmp, st.avail_out = N * 2;
    run(&st, 4);
    size_t zn = N * 2 - st.avail_out;
    end(&st);
    uint8_t *tight = malloc(zn + 1); // 多读一个字节 ASan 就会叫
    memcpy(tight, cmp, zn);
    if (!kuaw_inflate(tight, zn, out, n) || memcmp(out, src, n)) wrong++;
    if (n && kuaw_inflate(tight, zn, out, n - 1)) wrong++;             // 装不下
    if (zn > 2 && kuaw_inflate(tight, zn - 2, out, n)) wrong++;        // 没下载完
    for (int k = 0; k < 40 && zn; k++) {                               // 改坏一个字节：解不开或解出别的都行，就是不能越界
      s ^= s << 13; s ^= s >> 17; s ^= s << 5;
      uint8_t *b = &tight[s % zn], was = *b;
      *b ^= (uint8_t)(1u << (s >> 29));
      crash += kuaw_inflate(tight, zn, out, n) && !memcmp(out, src, n) && n > 8;
      *b = was;
    }
    free(tight);
  }
  ok("解压 JS：60 份数据和 zlib 对得上；放不下、没下载完都会报错", !wrong);
  ok("解压 JS：改坏任意一个字节都不会越界", crash < 60); // 改在末尾的填充位上，解出来还是对的，这是正常的
  size_t len = 0;
  ok("解压 JS：没压缩的、空的不会被当成压缩的", !kuaw_unpack_js((const uint8_t *)"export {};", 10, &len) && !kuaw_unpack_js((const uint8_t *)"\1", 1, &len));
  free(src), free(cmp), free(out);
}

static void m29_dylib_ext(void) {
  kuaw_ext_shutdown();
  g_ut_done_cnt = 0;

  char err[256] = {0};
  bool rej_empty = !kuaw_ext_load_dylib("", err, sizeof err) && err[0] != 0;
  bool rej_missing = !kuaw_ext_load_dylib("/tmp/kuaw-ut-no-such-plugin-999999.dylib", err, sizeof err) && err[0] != 0;
  bool rej_nosym = !kuaw_ext_load_dylib("/usr/lib/libz.dylib:kuaw_no_such_entry_sym", err, sizeof err) &&
                   strstr(err, "kuaw_no_such_entry_sym") != NULL;

  int pid = (int)getpid();
  char c_path[256], so_path[256], log_path[256], cmd[1024];
  snprintf(c_path, sizeof c_path, "/tmp/kuaw-ut-dyn-%d.c", pid);
  snprintf(so_path, sizeof so_path, "/tmp/kuaw-ut-dyn-%d.dylib", pid);
  snprintf(log_path, sizeof log_path, "/tmp/kuaw-ut-dyn-%d.log", pid);
  unlink(log_path);

  FILE *cf = fopen(c_path, "wb");
  if (cf) {
    fprintf(cf,
      "#include <stdbool.h>\n"
      "#include <stddef.h>\n"
      "#include <stdint.h>\n"
      "#include <stdio.h>\n"
      "#include <string.h>\n"
      "typedef void (*FreeFn)(void *, size_t, void *);\n"
      "typedef struct { uint8_t *data; size_t len; FreeFn free_fn; void *opaque; bool present; } Buf;\n"
      "typedef struct {\n"
      "  uint32_t abi; void *(*alloc)(size_t); void (*free_mem)(void *); uint64_t (*now_ns)(void);\n"
      "  size_t (*data_dir)(const char *, char *, size_t); void (*log)(const char *);\n"
      "  void (*emit_event)(const char *, const char *, const char *, size_t);\n"
      "  const void *(*get_ui_bridge)(void); void (*add_ui_hooks)(void (*)(void), void (*)(uint32_t));\n"
      "  bool (*surface_bind)(uint32_t, const void *, void *); void (*surface_focus)(uint32_t); void (*surface_damage)(uint32_t, const float *);\n"
      "} Host;\n"
      "typedef struct { const Host *host; void *state; const char *text; size_t text_len; const uint8_t *in; size_t in_len; } Call;\n"
      "typedef struct { bool ok; char *text; size_t text_len; FreeFn text_free; void *text_op; Buf out; } Res;\n"
      "typedef struct { const char *name; void (*fn)(Call *, Res *); uint32_t flags; } Method;\n"
      "typedef struct { uint32_t abi; const char *name; const char *ver; bool (*init)(const Host *, void **); void (*clean)(const Host *, void *); const Method *m; size_t mc; } Ext;\n"
      "static void free_cb(void *p, size_t n, void *op) { (void)n; ((const Host *)op)->free_mem(p); }\n"
      "static void append_tag(const char *p, const char *tag) { FILE *f = fopen(p, \"ab\"); if (f) { fputs(tag, f); fclose(f); } }\n"
      "static bool dyn_init_a(const Host *h, void **st) { char *p = (char *)h->alloc(256); p[0] = 0; *st = p; return h->get_ui_bridge != NULL && h->surface_bind != NULL; }\n"
      "static void dyn_clean_a(const Host *h, void *st) { char *p = (char *)st; if (p && p[0]) append_tag(p, \"clean_a;\"); if (p) h->free_mem(p); }\n"
      "static bool dyn_init_b(const Host *h, void **st) { char *p = (char *)h->alloc(256); p[0] = 0; *st = p; return true; }\n"
      "static void dyn_clean_b(const Host *h, void *st) { char *p = (char *)st; if (p && p[0]) append_tag(p, \"clean_b;\"); if (p) h->free_mem(p); }\n"
      "static void m_bind(Call *c, Res *r) {\n"
      "  char *p = (char *)c->state; snprintf(p, 256, \"%%s\", c->text);\n"
      "  char *msg = (char *)c->host->alloc(3); memcpy(msg, \"ok\", 3);\n"
      "  r->ok = true; r->text = msg; r->text_len = 2; r->text_free = free_cb; r->text_op = (void *)c->host;\n"
      "}\n"
      "static void m_inv(Call *c, Res *r) {\n"
      "  uint8_t *b = (uint8_t *)c->host->alloc(c->in_len ? c->in_len : 1);\n"
      "  for (size_t i = 0; i < c->in_len; i++) b[i] = (uint8_t)(~c->in[i]);\n"
      "  r->ok = true; r->out = (Buf){b, c->in_len, free_cb, (void *)c->host, true};\n"
      "}\n"
      "static const Method MA[] = {{\"bindLog\", m_bind, 1u}, {\"invert\", m_inv, 0u}};\n"
      "static const Method MB[] = {{\"bindLog\", m_bind, 1u}};\n"
      "static const Ext EX_BAD = {99u, \"dyn_bad\", \"1.0.0\", NULL, NULL, NULL, 0};\n"
      "static const Ext EX_A = {1u, \"dyn_a\", \"1.2.0\", dyn_init_a, dyn_clean_a, MA, 2};\n"
      "static const Ext EX_B = {1u, \"dyn_b\", \"1.0.0\", dyn_init_b, dyn_clean_b, MB, 1};\n"
      "__attribute__((visibility(\"default\"))) const Ext *ut_bad_abi_entry(void) { return &EX_BAD; }\n"
      "__attribute__((visibility(\"default\"))) const Ext *kuaw_ext_entry(void) { return &EX_A; }\n"
      "__attribute__((visibility(\"default\"))) const Ext *ut_second_entry(void) { return &EX_B; }\n");
    fclose(cf);
  }
  snprintf(cmd, sizeof cmd, "cc -shared -fPIC -O2 '%s' -o '%s'", c_path, so_path);
  bool built = system(cmd) == 0;

  char spec_bad[320], spec_b[320];
  snprintf(spec_bad, sizeof spec_bad, "%s:ut_bad_abi_entry", so_path);
  snprintf(spec_b, sizeof spec_b, "%s:ut_second_entry", so_path);

  bool rej_abi = built && !kuaw_ext_load_dylib(spec_bad, err, sizeof err) && strstr(err, "ABI") != NULL;
  bool load_a = built && kuaw_ext_load_dylib(so_path, err, sizeof err) &&
                kuaw_ext_load_dylib(so_path, err, sizeof err); // 同一 spec 幂等去重
  bool load_b = built && kuaw_ext_load_dylib(spec_b, err, sizeof err);

  KuawExtResult r1 = {0}, r2 = {0}, r3 = {0};
  bool sync_ok = load_a && load_b &&
                 kuaw_ext_call_sync("dyn_a", "bindLog", log_path, strlen(log_path), NULL, 0, &r1) &&
                 kuaw_ext_call_sync("dyn_b", "bindLog", log_path, strlen(log_path), NULL, 0, &r2);
  kuaw_ext_result_dispose(&r1);
  kuaw_ext_result_dispose(&r2);

  const uint8_t raw3[3] = {0x00, 0x55, 0xff};
  bool async_ok = sync_ok && ut_call_async_once("dyn_a", "invert", "", raw3, 3, &r3) &&
                  r3.output.present && r3.output.len == 3 &&
                  r3.output.data[0] == 0xff && r3.output.data[1] == 0xaa && r3.output.data[2] == 0x00;
  kuaw_ext_result_dispose(&r3);

  // 关闭时必须先按 LIFO 执行 dyn_b -> dyn_a 的 on_cleanup，再 dlclose 动态库句柄（ASan 零 UAF）
  kuaw_ext_shutdown();

  char clean_buf[64] = {0};
  FILE *lf = fopen(log_path, "rb");
  if (lf) {
    size_t n = fread(clean_buf, 1, sizeof clean_buf - 1, lf);
    clean_buf[n] = 0;
    fclose(lf);
  }
  unlink(c_path);
  unlink(so_path);
  unlink(log_path);

  ok("M29 kuaw_ext_load_dylib：缺文件/缺符号/错 ABI 严密拒收，dlopen 幂等挂载、零拷贝异步调用与 dlclose 前 LIFO 清理全准确",
     rej_empty && rej_missing && rej_nosym && rej_abi && async_ok && !strcmp(clean_buf, "clean_b;clean_a;"));
}

static void m30_wasm_ext(void) {
  kuaw_ext_shutdown();
  g_ut_done_cnt = 0;
  bool reg_ok = kuaw_ext_register(kuaw_ext_wasm());

  KuawExtResult ir = {0};
  bool info_ok = reg_ok && kuaw_ext_call_sync("wasm", "info", "", 0, NULL, 0, &ir) &&
                 ir.text && strstr(ir.text, "\"engine\":\"wamr\"") != NULL &&
                 strstr(ir.text, "\"version\":\"2.4.6\"") != NULL &&
                 strstr(ir.text, "\"fastInterp\":true") != NULL;
  kuaw_ext_result_dispose(&ir);

  const uint8_t bad_wasm[12] = {0x00, 0x61, 0x73, 0x6d, 0x99, 0x99, 0x99, 0x99, 0, 0, 0, 0};
  KuawExtResult bad_r = {0};
  bool rej_bad = !kuaw_ext_call_sync("wasm", "load", "", 0, bad_wasm, sizeof bad_wasm, &bad_r);
  kuaw_ext_result_dispose(&bad_r);
  ok("M30 ext-wasm 注册、WAMR 2.4.6 元数据探测与损坏字节码拒收通过", info_ok && rej_bad);

  char c_path[256], wasm_path[256], cmd[768];
  int pid = (int)getpid();
  mkdir("/tmp/kuaw-build", 0755);
  mkdir("/tmp/kuaw-build/test", 0755);
  snprintf(c_path, sizeof c_path, "/tmp/kuaw-build/test/ut_m30_%d.c", pid);
  snprintf(wasm_path, sizeof wasm_path, "/tmp/kuaw-build/test/ut_m30_%d.wasm", pid);
  FILE *cf = fopen(c_path, "wb");
  if (cf) {
    fputs(
      "#include <stdint.h>\n"
      "#define EXP(n) __attribute__((export_name(n)))\n"
      "EXP(\"add_i32\") int32_t add_i32(int32_t a, int32_t b) { return a + b; }\n"
      "EXP(\"mul_i64\") int64_t mul_i64(int64_t a, int64_t b) { return a * b; }\n"
      "EXP(\"mix_f64\") double mix_f64(double a, double b) { return a * 2.5 + b; }\n"
      "EXP(\"trap_div0\") int32_t trap_div0(int32_t a, int32_t b) { return a / b; }\n"
      "EXP(\"xor_buf\") uint32_t xor_buf(uint32_t in_off, uint32_t in_len, uint32_t out_off, uint32_t out_cap, int32_t key) {\n"
      "  if (in_len > out_cap) in_len = out_cap;\n"
      "  const uint8_t *s = (const uint8_t *)(uintptr_t)in_off;\n"
      "  uint8_t *d = (uint8_t *)(uintptr_t)out_off;\n"
      "  uint8_t k = (uint8_t)(key & 0xff);\n"
      "  for (uint32_t i = 0; i < in_len; i++) d[i] = s[i] ^ k;\n"
      "  return in_len;\n"
      "}\n",
      cf);
    fclose(cf);
  }
  snprintf(cmd, sizeof cmd,
           "ZIG_GLOBAL_CACHE_DIR=/tmp/kuaw-build/zig-cache ZIG_LOCAL_CACHE_DIR=/tmp/kuaw-build/zig-cache "
           "zig cc -target wasm32-freestanding -O2 -nostdlib -Wl,--no-entry -Wl,--export-dynamic -Wl,-z,stack-size=32768 -Wl,--initial-memory=131072 -Wl,--max-memory=268435456 "
           "'%s' -o '%s'",
           c_path, wasm_path);
  bool compiled = system(cmd) == 0;
  uint8_t *wbytes = NULL;
  size_t wlen = 0;
  if (compiled) {
    FILE *wf = fopen(wasm_path, "rb");
    if (wf) {
      fseek(wf, 0, SEEK_END);
      long sz = ftell(wf);
      fseek(wf, 0, SEEK_SET);
      if (sz > 0) {
        wbytes = (uint8_t *)malloc((size_t)sz);
        if (wbytes) wlen = fread(wbytes, 1, (size_t)sz, wf);
      }
      fclose(wf);
    }
  }
  unlink(c_path);
  unlink(wasm_path);

  KuawExtResult lr = {0};
  bool load_ok = wbytes && wlen > 8 && kuaw_ext_call_sync("wasm", "load", "131072\t0\t64", 11, wbytes, wlen, &lr) &&
                 lr.text && strstr(lr.text, "\"id\":1") != NULL &&
                 strstr(lr.text, "\"name\":\"xor_buf\"") != NULL;
  free(wbytes);
  kuaw_ext_result_dispose(&lr);

  // 1. i32 / i64 / f64 二进制槽位同步与后台 Worker 异步调用 + Trap 隔离恢复
  uint8_t args_i32[16] = {0};
  int32_t a32 = 19, b32 = 23, got32 = 0;
  memcpy(args_i32, &a32, 4);
  memcpy(args_i32 + 8, &b32, 4);
  KuawExtResult cr32 = {0};
  bool c32_ok = load_ok && kuaw_ext_call_sync("wasm", "call", "1\tadd_i32", 9, args_i32, 16, &cr32) &&
                cr32.output.present && cr32.output.len == 9;
  if (c32_ok) memcpy(&got32, cr32.output.data + 1, 4);
  kuaw_ext_result_dispose(&cr32);

  uint8_t args_i64[16] = {0};
  int64_t a64 = 1000000007LL, b64 = 9LL, got64 = 0;
  memcpy(args_i64, &a64, 8);
  memcpy(args_i64 + 8, &b64, 8);
  KuawExtResult cr64 = {0};
  bool c64_ok = load_ok && ut_call_async_once("wasm", "call", "1\tmul_i64", args_i64, 16, &cr64) &&
                cr64.output.present && cr64.output.len == 9;
  if (c64_ok) memcpy(&got64, cr64.output.data + 1, 8);
  kuaw_ext_result_dispose(&cr64);

  uint8_t args_f64[16] = {0};
  double af = 3.0, bf = 0.75, gotf = 0.0;
  memcpy(args_f64, &af, 8);
  memcpy(args_f64 + 8, &bf, 8);
  KuawExtResult crf = {0};
  bool cf_ok = load_ok && kuaw_ext_call_sync("wasm", "call", "1\tmix_f64", 9, args_f64, 16, &crf) &&
               crf.output.present && crf.output.len == 9;
  if (cf_ok) memcpy(&gotf, crf.output.data + 1, 8);
  kuaw_ext_result_dispose(&crf);

  uint8_t args_trap[16] = {0};
  int32_t t1 = 10, t0 = 0;
  memcpy(args_trap, &t1, 4);
  memcpy(args_trap + 8, &t0, 4);
  KuawExtResult crt = {0};
  bool trap_caught = load_ok && !kuaw_ext_call_sync("wasm", "call", "1\ttrap_div0", 11, args_trap, 16, &crt);
  kuaw_ext_result_dispose(&crt);

  // Trap 后同一实例仍可继续正常调用
  KuawExtResult cr_after = {0};
  int32_t after32 = 0;
  bool recover_ok = trap_caught && kuaw_ext_call_sync("wasm", "call", "1\tadd_i32", 9, args_i32, 16, &cr_after) &&
                    cr_after.output.present && cr_after.output.len == 9;
  if (recover_ok) memcpy(&after32, cr_after.output.data + 1, 4);
  kuaw_ext_result_dispose(&cr_after);
  ok("M30 WAMR i32/i64/f64 二进制槽位同步与 Worker 异步直调、除零 Trap 捕获及实例无损恢复全准确",
     got32 == 42 && got64 == 9000000063LL && gotf == 8.25 && after32 == 42);

  // 2. call_buf 跨多页自动扩容（192 KB 输入 + 192 KB 输出 > 初始 128 KB 线性内存）与后台 Worker 零拷贝返回
  const size_t big_n = 192 * 1024;
  uint8_t *big_in = (uint8_t *)malloc(big_n);
  for (size_t i = 0; i < big_n; i++) big_in[i] = (uint8_t)(i & 0xff);
  char cb_arg[128];
  snprintf(cb_arg, sizeof cb_arg, "1\txor_buf\t%zu\t65536\t1\t90", big_n);
  KuawExtResult cbr = {0};
  bool cb_ok = load_ok && ut_call_async_once("wasm", "call_buf", cb_arg, big_in, big_n, &cbr) &&
               cbr.output.present && cbr.output.len == big_n &&
               cbr.text && (size_t)strtoull(cbr.text, NULL, 10) == big_n;
  if (cb_ok) {
    for (size_t i = 0; i < big_n; i += 4093) {
      if (cbr.output.data[i] != (uint8_t)((i & 0xff) ^ 90)) { cb_ok = false; break; }
    }
  }
  free(big_in);
  kuaw_ext_result_dispose(&cbr);

  // 3. 线性内存读写、越界拦截与模块卸载
  const uint8_t poke[4] = {0xde, 0xad, 0xbe, 0xef};
  KuawExtResult mw = {0}, mr = {0}, moob = {0}, mul = {0}, mdead = {0};
  bool mem_ok = cb_ok &&
                kuaw_ext_call_sync("wasm", "mem_write", "1\t1024", 6, poke, 4, &mw) &&
                kuaw_ext_call_sync("wasm", "mem_read", "1\t1024\t4", 8, NULL, 0, &mr) &&
                mr.output.present && mr.output.len == 4 && !memcmp(mr.output.data, poke, 4) &&
                !kuaw_ext_call_sync("wasm", "mem_read", "1\t99999999\t16", 13, NULL, 0, &moob) &&
                kuaw_ext_call_sync("wasm", "unload", "1", 1, NULL, 0, &mul) &&
                mul.text && !strcmp(mul.text, "1") &&
                !kuaw_ext_call_sync("wasm", "call", "1\tadd_i32", 9, args_i32, 16, &mdead);
  kuaw_ext_result_dispose(&mw);
  kuaw_ext_result_dispose(&mr);
  kuaw_ext_result_dispose(&moob);
  kuaw_ext_result_dispose(&mul);
  kuaw_ext_result_dispose(&mdead);
  kuaw_ext_shutdown();
  ok("M30 WAMR call_buf 跨页自动扩容零拷贝批处理、线性内存越界护栏、模块卸载与 ASan 零泄漏清理通过", mem_ok);
}

// ---------- 外挂浏览器内核（Sidecar） ----------
#include "../include/kuaw_webview_sidecar.h"
static struct { int probe, create, place, load, js, destroy, pump, cmd; uint32_t last; void *held[8]; int nheld; bool fail, live[64]; char js_text[64]; } g_sc;
static const KuawWvSidecarApiV1 *g_sc_api;
static bool sct_probe(uint32_t p, bool load, char *why, size_t cap) { (void)p; (void)load; g_sc.probe++; if (g_sc.fail) snprintf(why, cap, "缺文件"); return !g_sc.fail; }
static bool sct_surface(void) { return true; }
static void sct_create(uint32_t id, const KuawWvPlace *at, const char *ua, const char *init) { (void)at; (void)ua; (void)init; g_sc.create++; g_sc.last = id; g_sc.live[id % 64] = true; }
static void sct_place(uint32_t id, const KuawWvPlace *at) { (void)id; (void)at; g_sc.place++; }
static void sct_load(uint32_t id, bool html, const char *s, const char *b) { (void)html; (void)b; g_sc.load++; g_sc_api->event(id, KUAW_WV_EV_LOAD, s, "页", false, false); }
static void sct_cmd(uint32_t id, int op) { (void)id; g_sc.cmd = op; }
static void sct_js(uint32_t id, const char *js, void *token) {
  (void)id;
  g_sc.js++;
  snprintf(g_sc.js_text, sizeof g_sc.js_text, "%s", js);
  if (token && strstr(js, "hold") && g_sc.nheld < 8) g_sc.held[g_sc.nheld++] = token; // 装作脚本一直没跑完
  else if (token) g_sc_api->js_done(token, true, "\"好\"");
}
static void sct_destroy(uint32_t id) {
  if (!g_sc.live[id % 64]) return;
  g_sc.live[id % 64] = false;
  g_sc.destroy++;
  KuawExtResult r = {0}; // 持着锁调进来的话，这一句会死锁
  kuaw_ext_call_sync("webview", "info", "", 0, NULL, 0, &r);
  kuaw_ext_result_dispose(&r);
  while (g_sc.nheld) g_sc_api->js_done(g_sc.held[--g_sc.nheld], false, "已销毁");
}
static void sct_pump(void) { g_sc.pump++; }
static const KuawWvSidecarBackendV1 SCT = {KUAW_WV_SIDECAR_V1, sizeof(KuawWvSidecarBackendV1), "fake", 5, sct_probe, sct_surface, sct_create, sct_place, sct_load, sct_cmd, sct_js, sct_destroy, sct_pump};
static int g_sc_v2_tag = 2;
static bool sct_on_init(const KuawExtHostApi *host, void **st) {
  (void)st;
  kuaw_ext_provide_service("", 1, &g_sc_v2_tag);
  kuaw_ext_provide_service(KUAW_WV_SIDECAR_SERVICE, 2, &g_sc_v2_tag); // 同名 v2 不得覆盖 v1
  if (host->query_service("", 1) != NULL || host->query_service(KUAW_WV_SIDECAR_SERVICE, 2) != &g_sc_v2_tag) return false;
  g_sc_api = (const KuawWvSidecarApiV1 *)host->query_service(KUAW_WV_SIDECAR_SERVICE, KUAW_WV_SIDECAR_V1);
  return g_sc_api != NULL;
}
static void sct_on_cleanup(const KuawExtHostApi *host, void *st) { (void)host; (void)st; if (g_sc_api) g_sc_api->unregister_backend(&SCT); }
static const KuawExtMethod SCT_M[] = {{"noop", NULL, KUAW_EXT_ASYNC}};
static const KuawExtensionV1 SCT_EXT = {KUAW_EXT_ABI_V1, "sidecar_test", "1.0.0", sct_on_init, sct_on_cleanup, SCT_M, 0};
/** 发一个异步调用，等它时照样跑主线程任务 */
static bool sct_call(const char *method, const char *text, KuawExtResult *out) {
  memset(out, 0, sizeof *out);
  pthread_mutex_lock(&g_ut_ext_mu);
  int target = g_ut_done_cnt + 1;
  pthread_mutex_unlock(&g_ut_ext_mu);
  if (!kuaw_ext_call_async((uint32_t)target, "webview", method, text, strlen(text), NULL, 0, ut_async_collect_cb, (void *)1)) return false;
  for (int i = 0; i < 4000; i++) {
    ut_run_main();
    pthread_mutex_lock(&g_ut_ext_mu);
    bool done = g_ut_done_cnt >= target;
    if (done) { *out = g_ut_last_res; memset(&g_ut_last_res, 0, sizeof g_ut_last_res); }
    pthread_mutex_unlock(&g_ut_ext_mu);
    if (done) return out->ok;
    usleep(1000);
  }
  return false;
}
static bool sct_is(const char *method, const char *text, bool want_ok, const char *part) {
  KuawExtResult r;
  bool good = sct_call(method, text, &r) == want_ok && (!part || (r.text && strstr(r.text, part)));
  if (!good) printf("  %s %s → %d %s\n", method, text, r.ok, r.text ? r.text : "(空)");
  kuaw_ext_result_dispose(&r);
  return good;
}

static int g_ra_calls, g_ra_mid;
static void ra_on_drop(uint32_t id) { (void)id; g_ra_calls++; g_ra_mid += core_applying(); }
/** 扩展在“节点没了”的回调里调 run_on_main 时，宿主靠 core_applying 知道这一帧还没执行完，不能接着执行下一帧 */
static void m32_no_reentrant_frames(void) {
  core_reset();
  kuaw_ext_add_ui_hooks(NULL, ra_on_drop);
  Fb f = {0};
  FB_OP(&f, OP_CREATE, 2, K_BOX, 0); FB_OP(&f, OP_INSERT, 1, 2, 0); FB_OP(&f, OP_CREATE, 3, K_SURFACE, 0); FB_OP(&f, OP_INSERT, 2, 3, 0);
  bool good = !fb_apply(&f) && !core_applying();
  g_ra_calls = g_ra_mid = 0;
  f = (Fb){0};
  FB_OP(&f, OP_REMOVE, 2);
  good = good && !fb_apply(&f) && g_ra_calls == 2 && g_ra_mid == 2 && !core_applying();
  f = (Fb){0};
  FB_OP(&f, OP_REMOVE, 2); // 拒收的帧也要把标记放下，否则以后再也收不到帧
  ok("删节点的回调里能看出“这一帧还没执行完”；执行完或被拒收之后标记都会放下", good && fb_apply(&f) != NULL && !core_applying());
  core_reset();
}

static void m32_webview_sidecar(void) {
  static KuawExtUiBridge ui = {.platform = KUAW_EXT_UI_MACOS, .run_on_main = ut_post_main};
  kuaw_ext_shutdown();
  core_reset();
  memset(&g_sc, 0, sizeof g_sc);
  g_ut_done_cnt = 0;
  kuaw_ext_set_ui_bridge(&ui);
  kuaw_ext_register(kuaw_ext_webview());
  kuaw_ext_register(&SCT_EXT);
  Fb f = {0};
  for (uint32_t n = 2; n < 6; n++) { FB_OP(&f, OP_CREATE, n, K_BOX, 0); FB_OP(&f, OP_INSERT, 1, n, 0); }
  bool up = !fb_apply(&f) && g_sc_api != NULL;
  core_layout(400, 300);

  // 登记时就把不合规矩的挡在外面
  KuawWvSidecarBackendV1 bad = SCT;
  bool refuse = up && !g_sc_api->register_backend(NULL);
  bad.abi_version = 99; refuse = refuse && !g_sc_api->register_backend(&bad);
  bad = SCT; bad.struct_size = 8; refuse = refuse && !g_sc_api->register_backend(&bad);
  bad = SCT; bad.name = ""; refuse = refuse && !g_sc_api->register_backend(&bad);
  bad.name = "a-name-that-is-too-long"; refuse = refuse && !g_sc_api->register_backend(&bad);
  ok("Sidecar：版本不对、结构体太小、没名字、名字太长的一律不收", refuse);

  // iOS 只许用系统 WebKit（App Store 审核条款 2.5.6）
  bool lock = true;
  static const uint32_t MOBILE[] = {KUAW_EXT_UI_IOS, KUAW_EXT_UI_ANDROID};
  for (int i = 0; i < 2; i++) {
    ui.platform = MOBILE[i];
    kuaw_ext_set_ui_bridge(&ui);
    lock = lock && !g_sc_api->register_backend(&SCT);
  }
  ui.platform = KUAW_EXT_UI_MACOS;
  kuaw_ext_set_ui_bridge(&ui);
  lock = lock && g_sc_api->register_backend(&SCT) && !g_sc_api->register_backend(&SCT); // 重名的也不收
  ui.platform = KUAW_EXT_UI_IOS; // 就算已经登记进来了，在 iOS 上也选不到它
  kuaw_ext_set_ui_bridge(&ui);
  char why[64];
  static const char *const WANT[] = {"", "auto", "fake", "cef", "servo", "system"};
  for (int i = 0; i < 6; i++) {
    KuawExtResult r;
    char req[40];
    snprintf(req, sizeof req, "2\t\t%s\nabout:blank\n\n", WANT[i]);
    bool made = sct_call("create", req, &r); // 能不能真建出来看这台机器有没有 WebKit，只要不是外挂的就对
    lock = lock && !(made && r.text && strchr(r.text, '\t'));
    kuaw_ext_result_dispose(&r);
  }
  KuawExtResult ir = {0};
  lock = lock && g_sc.probe == 0 && g_sc.create == 0 && kuaw_ext_call_sync("webview", "info", "", 0, NULL, 0, &ir) && strstr(ir.text, "\"backend\":\"wkwebview\"");
  if (!lock) printf("  probe %d create %d %s\n", g_sc.probe, g_sc.create, ir.text ? ir.text : "");
  kuaw_ext_result_dispose(&ir);
  sct_is("destroy", "0", false, NULL);
  ok("Sidecar：iOS、Android 拒绝登记；iOS 上点名要 cef / servo 也锁死在系统 WebKit，外挂内核一次都没被碰到", lock);

  ui.platform = KUAW_EXT_UI_MACOS;
  kuaw_ext_set_ui_bridge(&ui);
  ut_run_main();
  bool route = sct_is("create", "3\t\t\nabout:blank\n\n", true, "\tfake\t1") && sct_is("create", "4\t\tevil\nabout:blank\n\n", false, "没有安装 evil");
  ut_run_main();
  char id[80], id2[80];
  snprintf(id, sizeof id, "%u\n1", g_sc.last);
  route = route && g_sc.create == 1 && g_sc.load == 1 && sct_is("eval", id, true, "\"好\"");
  g_sc.fail = true;
  bool named = sct_is("create", "5\t\tfake\nabout:blank\n\n", false, "缺文件"); // 点名要的用不了就报错，不悄悄换一个
  g_sc.fail = false;
  ok("Sidecar：auto 选中排名高的外挂内核并告诉前端要 surface；点名的用不了时报出原因", route && named);

  // 连发：主线程一直没空也不能丢、不能乱
  bool flow = true;
  g_sc.js = 0;
  for (int i = 0; i < 300 && flow; i++) {
    KuawExtResult r = {0};
    snprintf(id2, sizeof id2, "%u\n第%d条", g_sc.last, i);
    flow = ut_call_async_once("webview", "postMessage", id2, NULL, 0, &r); // 这个不跑主线程
    kuaw_ext_result_dispose(&r);
  }
  ut_run_main();
  flow = flow && g_sc.js == 300;
  int sent = 0;
  KuawExtResult full = {0};
  for (; sent < 5000; sent++) {
    snprintf(id2, sizeof id2, "%u\nx", g_sc.last);
    bool sok = ut_call_async_once("webview", "postMessage", id2, NULL, 0, &full);
    if (!sok) break;
    kuaw_ext_result_dispose(&full);
  }
  flow = flow && sent == 4096 && full.text && strstr(full.text, "积压");
  kuaw_ext_result_dispose(&full);
  ut_run_main();
  if (!flow) printf("  收到 %d，积压到 %d\n", g_sc.js, sent);
  ok("Sidecar：主线程没空时连发 300 条一条不丢；积压到 4096 条才报错，不悄悄扔", flow && g_sc.js == 300 + 4096);

  // 逆序卸载：先把活着的网页关掉、没跑完的脚本给个交代，再注销；之后的唤醒和事件都不能再跳进它的代码
  snprintf(why, sizeof why, "%u\nhold", g_sc.last);
  pthread_mutex_lock(&g_ut_ext_mu);
  int target = g_ut_done_cnt + 1;
  pthread_mutex_unlock(&g_ut_ext_mu);
  kuaw_ext_call_async((uint32_t)target, "webview", "eval", why, strlen(why), NULL, 0, ut_async_collect_cb, (void *)1);
  for (int i = 0; i < 2000 && !g_sc.nheld; i++) { ut_run_main(); usleep(1000); }
  bool held = g_sc.nheld == 1;
  uint32_t gone = g_sc.last;
  g_sc_api->wake(&SCT); // 注销前投递、注销后才轮到
  g_sc_api->unregister_backend(&SCT);
  ut_wait_done(target);
  int pumps = g_sc.pump, js = g_sc.js;
  ut_run_main();
  g_sc_api->wake(&SCT);
  g_sc_api->event(gone, KUAW_WV_EV_MESSAGE, "晚到的", NULL, false, false);
  ut_run_main();
  bool clean = held && g_sc.destroy == 1 && g_sc.nheld == 0 && g_ut_last_res.text && !g_ut_last_res.ok && strstr(g_ut_last_res.text, "已销毁") && g_sc.pump == pumps && g_sc.js == js;
  if (!clean) printf("  held %d destroy %d pump %d/%d %s\n", held, g_sc.destroy, pumps, g_sc.pump, g_ut_last_res.text ? g_ut_last_res.text : "(空)");
  kuaw_ext_result_dispose(&g_ut_last_res);
  memset(&g_ut_last_res, 0, sizeof g_ut_last_res);
  ok("Sidecar：注销时同步关掉活着的网页，挂着的脚本有结果；之后的唤醒和事件都不再进它的代码", clean);

  kuaw_ext_shutdown();
  ut_run_main();
  kuaw_ext_set_ui_bridge(NULL);
  core_reset();
}

static void hover_active_smooth_transitions(void) {
  core_reset();
  core_set_reduce_motion(false);
  ok("微内核默认悬停/按压色彩过渡时长为 120ms 且 sizeof(Node) 恒为 184B", core_trans_ms() == 120 && sizeof(Node) == 184);

  Fb f = {0};
  // sid 1: base (bg=0x102030ff, fg=0xa0b0c0ff, border=0x304050ff)
  FB_OP(&f, OP_DEFSTYLE, 1, 1u << S_BORDER, sc_f(120), sc_f(36), 0, 0, 0, 0, 0, 13 << 16, 0x102030ffu, 0xa0b0c0ffu, 0x304050ffu);
  // sid 2: hover (bg=0x306090ff, fg=0xffffffff, border=0x60a0e0ff)
  FB_OP(&f, OP_DEFSTYLE, 2, 1u << S_BORDER, sc_f(120), sc_f(36), 0, 0, 0, 0, 0, 13 << 16, 0x306090ffu, 0xffffffffu, 0x60a0e0ffu);
  // sid 3: press/active (bg=0x5090d0ff, fg=0xfef08aff, border=0x90d0ffff)
  FB_OP(&f, OP_DEFSTYLE, 3, 1u << S_BORDER, sc_f(120), sc_f(36), 0, 0, 0, 0, 0, 13 << 16, 0x5090d0ffu, 0xfef08affu, 0x90d0ffffu);
  sc_node(&f, 10, K_BUTTON, 1 | (NF_CLICK << 16), 1, "丝滑按钮");
  FB_OP(&f, OP_HOVER, 10, 2u | (3u << 16));
  const char *e = fb_apply(&f);
  core_layout(640, 480);
  ok("OP_HOVER 正确解包 hsid | (psid << 16) 且初始无过渡态", !e && g_nodes[10].hsid == 2 && g_nodes[10].psid == 3 && !core_animating());

  // 非法未定义 psid 拒收校验
  Fb bad_f = {0};
  FB_OP(&bad_f, OP_HOVER, 10, 2u | (99u << 16));
  ok("OP_HOVER 引用未定义的 psid 时安全拒收该帧", fb_apply(&bad_f) != NULL);

  bool nl = false;
  core_pointer_move(20.f, 10.f, &nl);
  uint32_t bg0 = 0, fg0 = 0, bd0 = 0;
  core_paint_colors(&g_nodes[10], style_of(&g_nodes[10]), &bg0, &fg0, &bd0);
  ok("悬停进入第 0 帧：目标样式已切至 hsid，绘制色锚定在旧底色等待 VSync 插值", active_sid(&g_nodes[10]) == 2 && core_animating() && bg0 == 0x102030ffu && fg0 == 0xa0b0c0ffu && bd0 == 0x304050ffu);

  core_anim_tick(1000 * MS, &nl);
  core_anim_tick(1060 * MS, &nl);
  uint32_t bg60 = 0, fg60 = 0, bd60 = 0;
  core_paint_colors(&g_nodes[10], style_of(&g_nodes[10]), &bg60, &fg60, &bd60);
  ok("悬停推进 60ms（半程 ease-out）：底色、文字色、边框色同步平滑插值且 0 重排", core_animating() && !nl && bg60 != 0x102030ffu && bg60 != 0x306090ffu && fg60 != 0xa0b0c0ffu && fg60 != 0xffffffffu && bd60 != 0x304050ffu && bd60 != 0x60a0e0ffu);

  // 中途反向折返（60ms 时移出按钮）：起点必须无缝衔接到 bg60，绝不跳变
  core_pointer_leave();
  uint32_t bg_rev0 = 0;
  core_paint_colors(&g_nodes[10], style_of(&g_nodes[10]), &bg_rev0, NULL, NULL);
  core_anim_tick(1060 * MS, &nl);
  core_anim_tick(1100 * MS, &nl);
  uint32_t bg_rev40 = 0;
  core_paint_colors(&g_nodes[10], style_of(&g_nodes[10]), &bg_rev40, NULL, NULL);
  core_anim_tick(1180 * MS, &nl);
  uint32_t bg_end = 0;
  core_paint_colors(&g_nodes[10], style_of(&g_nodes[10]), &bg_end, NULL, NULL);
  ok("悬停半途移出折返：从当前插值色无缝反向平滑回落，120ms 落定后自动停表", bg_rev0 == bg60 && bg_rev40 != bg60 && bg_rev40 != 0x102030ffu && bg_end == 0x102030ffu && !core_animating());

  // 按压态 psid（activeClass）平滑切入与松手回落到悬停态 hsid
  uint32_t down_id = 0;
  core_pointer_move(20.f, 10.f, &nl);
  core_anim_tick(2000 * MS, &nl);
  core_anim_tick(2120 * MS, &nl);
  core_pointer_down(20.f, 10.f, &down_id, &nl);
  bool down_psid_ok = active_sid(&g_nodes[10]) == 3 && core_animating();
  core_anim_tick(2200 * MS, &nl);
  core_anim_tick(2260 * MS, &nl);
  uint32_t bg_press_mid = 0;
  core_paint_colors(&g_nodes[10], style_of(&g_nodes[10]), &bg_press_mid, NULL, NULL);
  core_anim_tick(2320 * MS, &nl);
  uint32_t bg_press_end = 0;
  core_paint_colors(&g_nodes[10], style_of(&g_nodes[10]), &bg_press_end, NULL, NULL);
  core_pointer_up(20.f, 10.f);
  bool up_hsid_ok = active_sid(&g_nodes[10]) == 2 && core_animating();
  core_anim_tick(2400 * MS, &nl);
  core_anim_tick(2520 * MS, &nl);
  uint32_t bg_release_end = 0;
  core_paint_colors(&g_nodes[10], style_of(&g_nodes[10]), &bg_release_end, NULL, NULL);
  ok("activeClass 按压与松手：按下平滑切入 psid，松手平滑回落至 hsid 并停表", down_psid_ok && bg_press_mid != 0x306090ffu && bg_press_mid != 0x5090d0ffu && bg_press_end == 0x5090d0ffu && up_hsid_ok && bg_release_end == 0x306090ffu && !core_animating());

  // APP_OP_MOTION (setMotionProfile('off')) 与减弱动态效果即刻切换
  core_pointer_leave();
  core_anim_tick(3000 * MS, &nl);
  core_anim_tick(3120 * MS, &nl);
  Fb mf = {0};
  FB_OP(&mf, OP_CMD, 0xffffffffu, CMD_APP, APP_OP_MOTION, 0, 0, 0);
  const char *me = fb_apply(&mf);
  core_pointer_move(20.f, 10.f, &nl);
  uint32_t bg_snap = 0;
  core_paint_colors(&g_nodes[10], style_of(&g_nodes[10]), &bg_snap, NULL, NULL);
  ok("APP_OP_MOTION 设为 0ms 时悬停立即到位、不启动帧时钟", !me && core_trans_ms() == 0 && !core_animating() && bg_snap == 0x306090ffu);

  core_reset();
}

static void default_interaction_and_window_drag(void) {
  core_reset();
  Fb f = {0};
  sc_style(&f, 1, 0, 400, 300, 0, 0, 0x0b101bffu, 0xe2e8f0ffu);
  sc_style(&f, 2, S_ROW, 400, 42, 0, 0, 0x111827ffu, 0xe2e8f0ffu);
  sc_style(&f, 3, S_ROW, 110, 30, 0, 0, 0x1f2937ffu, 0xe2e8f0ffu);
  sc_style(&f, 4, S_ROW, 160, 20, 0, 0, 0x00000000u, 0xe2e8f0ffu);
  sc_style(&f, 5, 0, 6, 120, 0, 0, 0x00000000u, 0xe2e8f0ffu);
  sc_style(&f, 6, 0, 120, 6, 0, 0, 0x00000000u, 0xe2e8f0ffu);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  sc_node(&f, 11, K_BOX, 2, 10, NULL); // 沉浸顶栏空白背景
  FB_OP(&f, OP_CREATE, 12, K_BUTTON, 3 | (NF_CLICK << 16));
  FB_OP(&f, OP_INSERT, 11, 12, 0);
  sc_text(&f, 12, "标签按钮");
  // 纯 draggable 窗格标题胶囊（外层容器带 onClick 聚焦，内层胶囊仅 NF_DRAG | NF_LAZY）
  FB_OP(&f, OP_CREATE, 20, K_BOX, 2 | (NF_CLICK << 16));
  FB_OP(&f, OP_INSERT, 10, 20, 0);
  FB_OP(&f, OP_CREATE, 21, K_BOX, 4 | ((NF_DRAG | NF_LAZY) << 16));
  FB_OP(&f, OP_INSERT, 20, 21, 0);
  sc_node(&f, 22, K_TEXT, 4, 21, "bing@mbp:~/kex");
  // 显式 AX_SPLITTER 纵横分栏器
  FB_OP(&f, OP_CREATE, 30, K_BOX, 5 | (NF_DRAG << 16));
  FB_OP(&f, OP_INSERT, 10, 30, 0);
  FB_OP(&f, OP_ARIA, 30, AX_SPLITTER, 0, 0);
  FB_OP(&f, OP_CREATE, 31, K_BOX, 6 | (NF_DRAG << 16));
  FB_OP(&f, OP_INSERT, 10, 31, 0);
  FB_OP(&f, OP_ARIA, 31, AX_SPLITTER, 0, 0);
  ok("默认交互与顶栏拖拽判定：场景建成", !fb_apply(&f));
  core_layout(400, 300);

  // 1. 顶栏空白区允许原生窗口拖拽，按钮/标签与拖拽胶囊上严禁误判为窗口拖拽
  float empty_x = g_nodes[11].x + 300.f, empty_y = g_nodes[11].y + 16.f;
  float btn_x = g_nodes[12].x + 12.f, btn_y = g_nodes[12].y + 12.f;
  float cap_x = g_nodes[21].x + 16.f, cap_y = g_nodes[21].y + 8.f;
  ok("core_can_window_drag：顶栏空白区返回 true，按钮与拖拽胶囊返回 false",
     core_can_window_drag(empty_x, empty_y) && !core_can_window_drag(btn_x, btn_y) && !core_can_window_drag(cap_x, cap_y));

  // 2. 纯 draggable 标题胶囊悬停 CUR_GRAB、按下即 CUR_GRABBING（小抓手）、拖移全程 CUR_GRABBING、松手恢复 CUR_GRAB
  bool hover_grab = core_cursor(cap_x, cap_y) == CUR_GRAB;
  uint32_t down_id = 0;
  bool nl = false;
  core_pointer_down(cap_x, cap_y, &down_id, &nl);
  bool press_grabbing = core_cursor(cap_x, cap_y) == CUR_GRABBING;
  core_pointer_move(cap_x + 12.f, cap_y, &nl);
  bool move_grabbing = core_cursor(cap_x + 12.f, cap_y) == CUR_GRABBING;
  core_pointer_up(cap_x + 12.f, cap_y);
  bool up_grab = core_cursor(cap_x, cap_y) == CUR_GRAB;
  ok("窗格标题胶囊光标：悬停张开手 CUR_GRAB，按下与拖动即刻切换小抓手 CUR_GRABBING",
     hover_grab && press_grabbing && move_grabbing && up_grab);

  // 3. AX_SPLITTER 纵横分栏器方向光标精准区分
  bool split_cur_ok = core_cursor(g_nodes[30].x + 2.f, g_nodes[30].y + 10.f) == CUR_COL_RESIZE &&
                      core_cursor(g_nodes[31].x + 10.f, g_nodes[31].y + 2.f) == CUR_ROW_RESIZE;
  ok("AX_SPLITTER 分栏器按几何朝向自动显示左右/上下调整光标", split_cur_ok);

  // 4. 暗色主题下按钮默认悬停采用浅白半透叠色 (#ffffff12)，关闭 APP_OP_INTERACT 后光标与默认叠色同步退回极简态
  g_nodes[12].hot = 1;
  bool dark_hover_ok = strstr(paint_log(false, 0, 0, 400, 60, 0), "#ffffff12") != NULL;
  Fb off = {0};
  FB_OP(&off, OP_CMD, 0xffffffffu, CMD_APP, APP_OP_INTERACT, 0, 0, 0);
  const char *oe = fb_apply(&off);
  bool off_ok = !oe && core_interact() == 0 && core_cursor(cap_x, cap_y) == CUR_ARROW &&
                strstr(paint_log(false, 0, 0, 400, 60, 0), "#ffffff12") == NULL;
  g_nodes[12].hot = 0;
  ok("暗色按钮默认浅白悬停反馈与 APP_OP_INTERACT 用户一键关闭开关生效", dark_hover_ok && off_ok);
  core_reset();
}

int main(void) {
  setlocale(LC_ALL, "en_US.UTF-8");
  numbers();
  inflate_js();
  protocol();
  hidden();
  styles();
  layout_fields();
  input();
  surface();
  table();
  split_ratio();
  m2_primitives();
  m3_svg_and_cmd();
  m4_accessibility();
  m5_mobile_touch_and_insets();
  m6_float_drag_and_rect();
  m7_image_and_modal();
  m8_ext_abi_and_plugins();
  m9_blueprints();
  m9_signed_pe();
  m10_anim_and_backdrop();
  m11_rich_spans();
  m12_damage_rects();
  paint_walk();
  more_styles();
  reach_out();
  windows();
  m13_selection_and_drop();
  m16_webview_ext();
  m17_mobile_keyboard_lifecycle_share();
  m21_m23_system_and_pty_ext();
  vt_engine_unit();
  pty_surface_unit();
  m24_native_app_and_motion_loops();
  m29_dylib_ext();
  m30_wasm_ext();
  m32_no_reentrant_frames();
  m32_webview_sidecar();
  hover_active_smooth_transitions();
  default_interaction_and_window_drag();
  shims();
  free(ed_text);
  free(clip_text);
  ed_text = clip_text = NULL;
  printf("单元测试：%d 项，失败 %d\n", cnt, bad);
  return bad ? 1 : 0;
}
