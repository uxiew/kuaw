// kuaw --self-test 的公共流程，两个平台共用；各平台只提供 st_* 这几个"手和眼"。
// 在真窗口里把关键行为走一遍，结果写成 JSON 和 bmp。耗时都是这台机器当场量的。
#pragma once
#include "scenes.h"
#include <math.h>
#include <stdarg.h>
typedef struct StLook { // 一张截图的样子：切成 64×48 格，每格平均亮度；ink 是和底色反差大的像素（文字）占千分之几
  uint8_t cell[48][64];
  int ink;
} StLook;
static void st_look(const uint8_t *px, int stride, int bpp, int w, int h, StLook *l) {
  static uint32_t sum[48][64], num[48][64], hist[256];
  memset(sum, 0, sizeof sum), memset(num, 0, sizeof num), memset(hist, 0, sizeof hist);
  for (int pass = 0, back = 0, ink = 0; pass < 2; pass++) {
    for (int y = 0; y < h; y++)
      for (int x = 0; x < w; x++) {
        const uint8_t *p = px + (size_t)y * stride + x * bpp;
        int v = (p[0] + p[1] * 2 + p[2]) / 4;
        if (pass) ink += abs(v - back) > 80;
        else sum[y * 48 / h][x * 64 / w] += v, num[y * 48 / h][x * 64 / w]++, hist[v]++;
      }
    for (int i = 0; !pass && i < 256; i++)
      if (hist[i] > hist[back]) back = i;
    l->ink = (int)(ink * 1000ll / (w * (long long)h));
  }
  for (int y = 0; y < 48; y++)
    for (int x = 0; x < 64; x++) l->cell[y][x] = num[y][x] ? sum[y][x] / num[y][x] : 0;
}
static int st_differ(const StLook *a, const StLook *b) { // 平均亮度差得明显的格子数
  int n = 0;
  for (int y = 0; y < 48; y++)
    for (int x = 0; x < 64; x++) n += abs(a->cell[y][x] - b->cell[y][x]) > 24;
  return n;
}
static void st_pump(int ms);                    // 处理窗口消息，最多等这么久
static void st_click(float x, float y);         // 在布局坐标处按下再松开鼠标
static void st_type(const char *s);             // 往输入框打字
static void st_clear(void);                     // 清空输入框，算用户操作
static void st_compose(const char *s);          // 开始（或 NULL 结束并上屏）一段预编辑
static bool st_edit_box(float b[4]);            // 系统输入框现在的位置（布局坐标）；false = 收起了
static bool st_shot(const char *name, bool own, struct StLook *look); // 截图存盘并算出 look。own：自己画到内存；否则让系统印整个窗口
static void st_relayout(void);                  // 排版并立刻画出来
static void st_scale(float s);                  // 切缩放比例，0 = 恢复
static float st_ratio(void);                    // 窗口现在的缩放比例
static void st_reset(void) { core_reset(); core_scale(st_ratio()); }
static const char *st_draw_error(void);         // 绘图接口有没有报错
static FILE *st_open(const char *name);         // 在结果目录里建文件
extern bool st_spy;                             // 打开后事件不发给业务，只记下来
extern uint32_t st_ev[4];                       // 次数、种类、节点、序号

static char st_json[49152];
static int st_n, st_bad, st_cnt, st_skip;
static void st_out(const char *f, ...) {
  va_list a;
  va_start(a, f);
  int k = vsnprintf(st_json + st_n, sizeof st_json - st_n, f, a);
  va_end(a);
  if (k > 0) st_n = st_n + k < (int)sizeof st_json ? st_n + k : (int)sizeof st_json - 1;
}
static void st_check(const char *name, bool ok, const char *f, ...) { // detail 里不能有双引号和反斜杠，会直接进 JSON
  char d[512];
  va_list a;
  va_start(a, f);
  vsnprintf(d, sizeof d, f, a);
  va_end(a);
  printf("%s %s：%s\n", ok ? "通过" : "失败", name, d);
  fflush(stdout);
  st_out("%s\n    {\"name\": \"%s\", \"ok\": %s, \"detail\": \"%s\"}", st_cnt++ ? "," : "", name, ok ? "true" : "false", d);
  st_bad += !ok;
}
static void st_finish(const char *state) {
  FILE *f = st_open("selftest.json");
  if (!f) return;
  fprintf(f, "{\n  \"state\": \"%s\", \"passed\": %d, \"failed\": %d, \"skipped\": %d,\n%s\n  ]\n}\n", state, st_cnt - st_bad, st_bad, st_skip, st_json);
  fclose(f);
}
static const char *st_num2(float s) { // 报告是 JSON，不能用 %.2f：小数点是逗号的系统上会写成 1,50
  static char b[16];
  kuaw_fmt_nums(b, sizeof b, "2", &s);
  return b;
}
#define ST_UNTIL(cond, ms) ({ uint64_t end_ = kuaw_now() + (ms) * 1000000ull; bool ok_; while (!(ok_ = (cond)) && kuaw_now() < end_) st_pump(5); ok_; })
static bool st_live(uint32_t i) {
  if (!g_nodes[i].used || core_inert(i)) return false; // 正在退场的不算
  while (g_nodes[i].parent) i = g_nodes[i].parent;
  return i == g_kw->root;
}
static uint32_t st_find(const char *s, bool part) {
  for (uint32_t i = 1; i < g_cap; i++)
    if (g_nodes[i].used && g_nodes[i].text && (part ? strstr(g_nodes[i].text, s) != NULL : !strcmp(g_nodes[i].text, s)) && st_live(i)) return i;
  return 0;
}
static uint32_t st_kind(int k) {
  for (uint32_t i = 1; i < g_cap; i++)
    if (st_live(i) && g_nodes[i].kind == k) return i;
  return 0;
}
static bool st_press(uint32_t id) { // core_box 已经算上了所有祖先列表的滚动量
  float b[4], c[4];
  if (!id || !core_box(id, b, c)) return false;
  st_click(b[0] + fminf(b[2], 20) / 2, b[1] + b[3] / 2);
  return true;
}
static bool st_is(const char *s) {
  uint32_t n;
  char *t = plat_edit_get(&n);
  bool ok = !strcmp(t, s);
  free(t);
  return ok;
}
static bool st_hidden(void) {
  float b[4];
  return !g_field && !st_edit_box(b);
}
static void st_write(uint32_t id, const char *s, uint32_t ack) { field_text(id, s, (uint32_t)strlen(s), ack); }

static void st_field(uint32_t in) { // 输入框的几条规矩，不需要业务配合
  float b[4] = {0};
  Node *n = &g_nodes[in];
  st_press(in);
  float at[4], clip[4];
  core_box(in, at, clip);
  bool up = st_edit_box(b);
  st_check("点输入框唤出系统输入框", g_field == in && up && b[0] >= at[0] - .5f && b[1] >= at[1] - 1 && b[0] + b[2] <= at[0] + at[2] + .5f && b[1] + b[3] <= at[1] + at[3] + 1, "系统控件 %.1f,%.1f 宽 %.1f 高 %.1f；输入框 %.1f,%.1f 宽 %.1f 高 %.1f", b[0], b[1], b[2], b[3], at[0], at[1], at[2], at[3]);
  st_clear();
  st_type("图片");
  uint32_t seq = n->seq;
  st_write(in, "旧值", seq - 1);
  bool stale = st_is("图片");
  st_write(in, "新值", seq);
  bool fresh = st_is("新值");
  st_check("过期回写被丢弃、最新回写生效", stale && fresh && n->seq == seq, "过期%s 最新%s", stale ? "已丢弃" : "把输入覆盖了", fresh ? "已写入" : "没写进去");
  st_compose("ni");
  st_write(in, "覆盖", seq);
  uint32_t mid = n->seq;
  bool held = !st_is("覆盖");
  st_compose(NULL);
  st_check("预编辑期间不外传、不被覆盖（模拟，不是真输入法）", mid == seq && held && n->seq > seq, "期间 seq %u→%u 结束后 %u", seq, mid, n->seq);
}
static void st_app(void) { // 前半段：真的业务在跑
  extern uint32_t g_frames, g_rejects, g_draws;
  bool up = ST_UNTIL(g_frames > 0 && g_live > 1 && g_draws > 0, 15000);
  st_pump(200);
  const char *e = st_draw_error();
  st_check("真的画出来了", up && g_draws > 0 && !e, "画了 %u 次 %s", g_draws, e ? e : "没有报错");
  st_check("业务首帧", up && !g_rejects && g_live > 1, "节点 %u 拒收 %u 帧", g_live, g_rejects);
  uint32_t b = st_find("暂停", false), in = st_kind(K_INPUT);
  if (!b || !in || !st_find("/ 共 20000 条", true)) { // 下面几项认的是 examples/inspector 的界面
    st_skip += 4;
    printf("跳过 4 项：这个应用不是 examples/inspector\n");
    return;
  }
  st_press(b);
  bool ok = ST_UNTIL(st_find("继续", false), 3000);
  st_check("点按钮往返", ok, "按钮文字%s", ok ? "变成了 继续" : "没变");
  st_press(st_find("继续", false));
  ST_UNTIL(st_find("暂停", false), 3000);
  st_press(in);
  st_clear();
  st_type("图片");
  ok = ST_UNTIL(st_find("已匹配 6666 / 共 20000 条", false), 3000);
  st_check("打中文后过滤 2 万行", ok, "界面%s显示 已匹配 6666 / 共 20000 条", ok ? "" : "没有");
  st_clear();
  host_emit(EV_BLOCK, 0, 200, "", 0);
  for (const char *p = "abcdef"; *p; p++) {
    char one[2] = {*p, 0};
    st_type(one);
    st_pump(10);
  }
  bool live = st_is("abcdef");
  ok = ST_UNTIL(st_find("已匹配 0 / 共 20000 条", false), 3000);
  st_check("业务卡 200 ms 时连打 6 个字母", live && ok && st_is("abcdef"), "卡住时%s 恢复后%s", live ? "一个不少" : "丢字", ok ? "业务收到最终文字" : "业务没跟上");
  st_clear();
  st_type("接口");
  ST_UNTIL(st_find("已匹配 6667 / 共 20000 条", false), 3000);
  st_pump(50);
  static StLook own, win;
  bool shot = st_shot("selftest.bmp", true, &own) && st_shot("selftest-window.bmp", false, &win);
  int diff = shot ? st_differ(&own, &win) : -1;
  st_check("整个窗口截图和自绘内容对得上", shot && own.ink > 5 && diff < 30, "3072 格里有 %d 格不同，-1 是没截成；文字占千分之 %d（自绘）、%d（整窗）", diff, own.ink, win.ink);
}
static void st_wrap(const char *when) { // 折行：以平台自己的排版为准，看布局给的高度对不对、有没有冲出容器
  for (int i = 0; i < 4; i++) {
    Node *n = &g_nodes[SC_PARA + i];
    float nw, nh, w, h;
    char t[96];
    plat_measure(n->text, n->len, 13, false, 0, &nw, &nh);
    plat_measure(n->text, n->len, 13, false, n->w, &w, &h);
    int lines = (int)(h / nh + .5f);
    snprintf(t, sizeof t, "折行 %s %s", SC_NAME[i], when);
    st_check(t, w <= n->w + 1 && n->w <= 204.1f && fabsf(n->h - h) < 1.01f && (i == 3 ? lines == 1 : lines > 1), "自然宽 %.1f 容器 204 排成 %d 行 最宽一行 %.1f 高 %.1f 期望 %.1f", nw, lines, w, n->h, h);
  }
}
static bool st_aligned(float s) {
  for (uint32_t i = 1; i < g_cap; i++) {
    if (!st_live(i) || (g_nodes[i].flags & NF_HIDE)) continue;
    float x = g_nodes[i].x * s, y = g_nodes[i].y * s, w = g_nodes[i].w * s, h = g_nodes[i].h * s;
    if (fabsf(x - roundf(x)) > .025f || fabsf(y - roundf(y)) > .025f || fabsf(w - roundf(w)) > .025f || fabsf(h - roundf(h)) > .025f) return false;
  }
  return true;
}
static void st_m2(void) { // M2 新原语双端真窗口 + 150% DPI 对齐验收
  st_reset();
  const char *e = scene_m2();
  st_relayout();
  st_check("M2 综合交互场景被接受并画出", !e && !st_draw_error(), "%s", e ? e : "正常");
  if (e) return;

  // 1. Split 主线程拖拽 + 最小宽度夹紧
  float bx = g_nodes[SC_M2_BAR].x + 2.f, by = g_nodes[SC_M2_BAR].y + 40.f;
  uint32_t hid = 0;
  bool nl = false;
  memset(st_ev, 0, sizeof st_ev);
  int act = core_pointer_down(bx, by, &hid, &nl);
  core_pointer_move(bx + 60.f, by, &nl);
  st_relayout();
  core_pointer_up(bx + 60.f, by);
  st_relayout();
  st_check("Split 分隔条拖拽与事件同步", act == DOWN_DRAG && fabsf(g_nodes[SC_M2_LEFT].w - 300.f) < 1.5f && st_ev[1] == EV_SPLIT, "左栏宽 %.1f（期望 300）事件 %u", g_nodes[SC_M2_LEFT].w, st_ev[1]);

  // 2. ScrollView 滚轮与滚动条拖拽
  float sbox[4], sclip[4], th[4];
  core_box(SC_M2_SCROLL, sbox, sclip);
  bool has_bar = core_bar_geom(SC_M2_SCROLL, NULL, NULL, NULL, th, NULL);
  core_wheel(sbox[0] + 20.f, sbox[1] + 20.f, 90.f);
  st_relayout();
  float after_wheel = core_scroll_pos(SC_M2_SCROLL);
  float bar_x = sbox[0] + sbox[2] - 4.f;
  act = core_pointer_down(bar_x, sbox[1] + sbox[3] - 8.f, &hid, &nl);
  st_relayout();
  float after_jump = core_scroll_pos(SC_M2_SCROLL);
  core_pointer_move(bar_x, sbox[1] + 8.f, &nl);
  core_pointer_up(bar_x, sbox[1] + 8.f);
  st_relayout();
  st_check("ScrollView 滚轮与可拖拽滚动条", has_bar && fabsf(after_wheel - 90.f) < 1.f && act == DOWN_DRAG && after_jump > after_wheel && core_scroll_pos(SC_M2_SCROLL) < 2.f, "滚轮 %.1f 跳底 %.1f 拖回顶 %.1f", after_wheel, after_jump, core_scroll_pos(SC_M2_SCROLL));

  // 3. 三态系统输入框（占位符 / 密码框 / 多行换行框）真控件切换与读写
  st_press(SC_M2_IN_HINT);
  float eb[4] = {0};
  bool hint_up = st_edit_box(eb) && st_is("");
  st_press(SC_M2_IN_PASS);
  bool pass_up = g_field == SC_M2_IN_PASS && st_edit_box(eb) && st_is("密a1");
  st_press(SC_M2_IN_MULTI);
  bool multi_init = g_field == SC_M2_IN_MULTI && st_edit_box(eb) && st_is("第一行\n第二行");
  st_write(SC_M2_IN_MULTI, "甲\n乙\n丙", g_nodes[SC_M2_IN_MULTI].seq);
  bool multi_norm = st_is("甲\n乙\n丙");
  field_leave(true);
  st_relayout();
  st_check("单行占位框、密码框、多行框真控件切换与换行规范化", hint_up && pass_up && multi_init && multi_norm && st_hidden(), "占位框%d 密码框%d 多行初值%d 多行三行%d", hint_up, pass_up, multi_init, multi_norm);

  // 4. 悬停样式与右键菜单事件
  float tbox[4], tclip[4];
  core_box(SC_M2_CARD_TXT, tbox, tclip);
  memset(st_ev, 0, sizeof st_ev);
  core_pointer_move(tbox[0] + 4.f, tbox[1] + 4.f, &nl);
  st_relayout();
  bool hot_ok = active_sid(&g_nodes[SC_M2_CARD]) == 9 && st_ev[0] == 1 && st_ev[1] == EV_ENTER;
  memset(st_ev, 0, sizeof st_ev);
  core_context(tbox[0] + 4.f, tbox[1] + 4.f);
  bool ctx_ok = st_ev[0] == 1 && st_ev[1] == EV_CONTEXT && st_ev[2] == SC_M2_CARD;
  core_pointer_leave();
  st_relayout();
  st_check("悬停样式切换与右键冒泡事件", hot_ok && ctx_ok && active_sid(&g_nodes[SC_M2_CARD]) == 8, "悬停%d 右键%d 恢复%d", hot_ok, ctx_ok, active_sid(&g_nodes[SC_M2_CARD]) == 8);

  // 5. M2 场景在 150% DPI 下的全节点物理整像素对齐
  st_scale(1.5f);
  bool ok150 = st_aligned(1.5f);
  st_check("M2 全原语在 150% 缩放下像素级对齐", ok150, "全部节点坐标与宽高%s落在整物理像素上", ok150 ? "都" : "未");
  st_scale(0);
}
static void st_scenes(void) { // 后半段：不经过业务的自检界面
  st_spy = true;
  st_reset();
  st_check("节点被删时系统输入框跟着收起", st_hidden(), "焦点节点 %u", g_field);
  const char *e = scene_wrap();
  st_relayout();
  st_check("折行场景被接受", !e, "%s", e ? e : "是");
  if (e) return;
  st_wrap("当前缩放");
  st_field(SC_INPUT);
  bool ok = !st_hidden();
  e = scene_detach(true);
  st_relayout();
  st_check("输入框离树（KeepAlive）后没有幽灵输入框", ok && !e && st_hidden(), "离树前%s 离树后%s", ok ? "显示" : "没显示", st_hidden() ? "已收起" : "还在");
  scene_detach(false);
  st_relayout();
  st_scale(1.5f);
  ok = st_aligned(1.5f);
  st_check("切到 150% 缩放（模拟）", ok, "节点%s落在整像素上", ok ? "都" : "没有");
  st_wrap("150%");
  st_scale(0);

  st_reset();
  scene_stack();
  st_relayout();
  uint32_t l, before = core_hit(10, 10, &l);
  scene_hide(true);
  uint32_t early = core_hit(10, 10, &l);
  st_relayout();
  uint32_t late = core_hit(10, 10, &l);
  st_check("v-show 隐藏的节点点不到", before == SC_OVER && early == SC_UNDER && late == SC_UNDER, "隐藏前点中 %u，隐藏后重排前 %u、重排后 %u（%u 是下面那层）", before, early, late, SC_UNDER);

  st_reset();
  e = scene_theme(false);
  st_relayout();
  int bad = e ? -1 : scene_theme_wrong(false, st_ratio());
  uint64_t t = kuaw_now();
  if (!e) e = scene_theme(true);
  st_relayout();
  double d = (kuaw_now() - t) / 1e6;
  int bad2 = e ? -1 : scene_theme_wrong(true, st_ratio());
  st_check("1000 个样式 + 换主题", !bad && !bad2, "%s 换之前错 %d 个 换之后错 %d 个 整批换完并画好 %.2f ms", e ? e : "", bad, bad2, d);

  st_reset();
  e = scene_table();
  st_relayout();
  int blank = e ? -1 : core_blank(SC_LIST), wrong = e ? -1 : scene_wrong_rows();
  double sum = 0, mx = 0;
  for (int i = 1; !e && i <= 120; i++) {
    t = kuaw_now();
    core_scroll(SC_LIST, i * 260.f);
    st_relayout();
    d = (kuaw_now() - t) / 1e6;
    sum += d;
    mx = d > mx ? d : mx;
    blank += core_blank(SC_LIST);
    wrong += scene_wrong_rows();
    st_pump(2);
  }
  st_check("2 万行快速滚动不白屏", !e && !blank && !wrong, "%s 白 %d 行 错位 %d 行 每步平均 %.2f 最长 %.2f ms（布局加绘制）", e ? e : "120 步每步 10 行", blank, wrong, sum / 120, mx);
  memset(st_ev, 0, sizeof st_ev);
  st_press(SC_BASE + 1203 % g_nodes[SC_LIST].vl->nslot * 5 + 2); // 滚了 31200 像素之后点第 1203 行
  st_check("滚动之后点中的是眼前那一行", st_ev[0] == 1 && st_ev[1] == EV_ROW && st_ev[2] == SC_LIST && st_ev[3] == 1203, "事件 %u 次 种类 %u 行号 %u，应该是 1203", st_ev[0], st_ev[1], st_ev[3]);

  st_m2();

  st_reset();
  e = scene_m3();
  st_relayout();
  Svg *sv1 = g_nodes[SC_M3_SVG_PATH].svg, *sv2 = g_nodes[SC_M3_SVG_DOC].svg;
  st_check("M3 SVG 路径与复合图形编译并硬件绘制", !e && !st_draw_error() && sv1 && sv1->ncmd >= 6 && sv2 && sv2->vw == 32.f && sv2->ncmd >= 10 && g_nodes[SC_M3_SVG_PATH].w == 16.f, "路径指令 %u 复合图指令 %u 图标宽 %.1f", sv1 ? sv1->ncmd : 0, sv2 ? sv2->ncmd : 0, g_nodes[SC_M3_SVG_PATH].w);
  st_scale(1.5f);
  bool m3_150 = st_aligned(1.5f);
  st_check("M3 矢量节点在 150% 缩放下像素级对齐", m3_150, "全部矢量与文字节点%s对齐物理整像素", m3_150 ? "都" : "未");
  st_scale(0);
  memset(st_ev, 0, sizeof st_ev);
  {
    Fb cf;
    memset(&cf, 0, sizeof cf);
    sc_cmd(&cf, 77, CMD_CLIP_SET, 0, 0, "kuaw-m3-clip");
    sc_cmd(&cf, 78, CMD_CLIP_GET, 0, 0, "");
    e = fb_apply(&cf);
  }
  st_check("M3 原生桌面服务协议 OP_CMD 往返", !e && st_ev[0] == 2 && st_ev[1] == EV_REPLY && st_ev[2] == 78 && st_ev[3] == 1, "回调次数 %u 状态 %u", st_ev[0], st_ev[3]);

  st_reset();
  e = scene_m4();
  st_relayout();
  AxItem *ax = NULL;
  uint32_t axn = e ? 0 : core_ax_collect(&ax);
  bool ax_ok = axn == 4 &&
               ax[0].id == SC_M4_PILL && ax[0].role == AX_BUTTON && !strcmp(ax[0].label, "仅异常") &&
               ax[1].id == SC_M4_SVG_IMG && ax[1].role == AX_IMAGE && !strcmp(ax[1].label, "搜索图标") &&
               ax[2].id == SC_M4_SVG_BTN && ax[2].role == AX_BUTTON && !strcmp(ax[2].label, "关闭详情") &&
               ax[3].id == SC_M4_PASS && ax[3].role == AX_INPUT && ax[3].pass && !strcmp(ax[3].label, "主密码") && !strcmp(ax[3].value, "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2");
  core_ax_free(ax, axn);
  memset(st_ev, 0, sizeof st_ev);
  bool press_ok = core_ax_press(SC_M4_PILL) && st_ev[0] == 1 && st_ev[1] == EV_PRESS && st_ev[2] == SC_M4_PILL && !core_ax_press(SC_M4_GHOST_BTN);
  st_check("M4 统一无障碍树投影、密码脱敏、aria-hidden 屏蔽与默认动作", !e && ax_ok && press_ok, "节点数 %u 投影%d 动作%d", axn, ax_ok, press_ok);
#ifdef KUAW_WIN_AX_SELF_TEST
  KUAW_WIN_AX_SELF_TEST();
#endif
#ifdef KUAW_PLAT_M12_SELF_TEST
  KUAW_PLAT_M12_SELF_TEST();
#endif
#ifdef KUAW_PLAT_M13_SELF_TEST
  KUAW_PLAT_M13_SELF_TEST();
#endif
#ifdef KUAW_PLAT_M25_SELF_TEST
  KUAW_PLAT_M25_SELF_TEST();
#endif
}
static int st_run(void) {
  st_app();
  st_scenes();
  st_finish("done");
  printf("合计：通过 %d，失败 %d，跳过 %d。结果在 selftest.json 和 selftest*.bmp\n", st_cnt - st_bad, st_bad, st_skip);
  fflush(stdout);
  return st_bad ? 1 : 0;
}
