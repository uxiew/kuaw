// 微内核单元测试：M1 要求的历史遗留项、样式表扩容、换主题、协议版本、输入框规则。
#include "stubs.h"
#include "../platform/windows/shim.h"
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
int main(void) {
  setlocale(LC_ALL, "en_US.UTF-8");
  protocol();
  hidden();
  styles();
  layout_fields();
  input();
  table();
  shims();
  free(ed_text);
  ed_text = NULL;
  printf("单元测试：%d 项，失败 %d\n", cnt, bad);
  return bad ? 1 : 0;
}
