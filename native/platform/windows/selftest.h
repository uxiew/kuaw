// Windows 自检的"手和眼"。流程在 native/tests/selftest.h，和 macOS 共用。只被 win.cpp 包含。
static void win_ax_selftest();
static void win_m12_selftest();
static void win_m13_selftest();
static void win_m25_selftest();
#define KUAW_WIN_AX_SELF_TEST win_ax_selftest
#define KUAW_PLAT_M12_SELF_TEST win_m12_selftest
#define KUAW_PLAT_M13_SELF_TEST win_m13_selftest
#define KUAW_PLAT_M25_SELF_TEST win_m25_selftest
#include "../../tests/selftest.h"
static uint32_t win_compare_buf_vs_full() {
  UpdateWindow(g_win);
  RECT r;
  GetClientRect(g_win, &r);
  int w = r.right, h = r.bottom;
  if (w <= 0 || h <= 0 || !g_buf_px || g_buf_w != w || g_buf_h != h) return 0xffffffffu;
  BITMAPINFO bi;
  memset(&bi, 0, sizeof bi);
  bi.bmiHeader.biSize = sizeof bi.bmiHeader;
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = -h;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  uint32_t *ref_px = nullptr;
  HDC dc = CreateCompatibleDC(nullptr);
  HBITMAP bm = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&ref_px, nullptr, 0) : nullptr;
  if (!bm) { if (dc) DeleteDC(dc); return 0xffffffffu; }
  HGDIOBJ was = SelectObject(dc, bm);
  bool ok = paint_dc(dc, g_field);
  GdiFlush();
  uint32_t diff = ok ? 0u : 0xffffffffu;
  if (ok) {
    size_t tot = (size_t)w * (size_t)h;
    for (size_t i = 0; i < tot; i++)
      if ((g_buf_px[i] & 0x00ffffffu) != (ref_px[i] & 0x00ffffffu)) diff++;
  }
  SelectObject(dc, was);
  DeleteObject(bm);
  DeleteDC(dc);
  return diff;
}
static void win_m12_selftest() {
  st_reset();
  Fb f = Fb();
  sc_style(&f, 1, 0, 960, 640, 20, 14, 0xf8fafcffu, SC_INK);
  sc_style(&f, 2, (1u << S_BORDER) | (10u << S_RADIUS), 420, 110, 14, 8, SC_WHITE, SC_INK);
  sc_style(&f, 3, S_BOLD | (6u << S_RADIUS), 108, 28, 8, 0, 0x2563ebffu, SC_WHITE);
  sc_style(&f, 4, S_WRAP, 380, 0, 0, 0, 0, SC_INK);
  sc_style(&f, 5, S_BOLD, 0, 0, 0, 0, 0xfef08affu, 0xb91c1cffu);
  sc_style(&f, 6, 0, 28, 28, 0, 0, 0, 0x059669ffu);
  sc_node(&f, 10, K_BOX, 1, 1, nullptr);
  sc_node(&f, 11, K_BOX, 2, 10, nullptr);
  sc_node(&f, 12, K_TEXT, 3, 11, "在线 12");
  sc_node(&f, 13, K_TEXT, 4, 11, "主干网关稳定运行 延迟 3.8ms");
  FB_OP(&f, OP_SPANS, 13, 1, 25, 5, 5 | ((KSPAN_FG | KSPAN_BG | KSPAN_BOLD) << 16));
  FB_OP(&f, OP_CREATE, 14, K_SVG, 6);
  FB_OP(&f, OP_INSERT, 10, 14, 0);
  sc_svg(&f, 14, SVG_STROKE, 24.f, 24.f, 2.f, "M4 12L10 18L20 6");
  sc_node(&f, 15, K_BOX, 2, 10, nullptr);
  sc_node(&f, 16, K_TEXT, 3, 15, "同步就绪");
  const char *e = fb_apply(&f);
  st_relayout();
  uint32_t d0 = win_compare_buf_vs_full();

  sc_text(&f, 12, "在线 19");
  e = e ? e : fb_apply(&f);
  float cw = 960.f, ch = 640.f;
  client(&cw, &ch);
  core_layout(cw, ch);
  KDamage kd1 = KDamage();
  core_peek_damage(cw, ch, &kd1);
  bool partial1 = !kd1.full && kd1.count == 1 && (kd1.bounds[2] * kd1.bounds[3]) < cw * ch * 0.05f;
  st_relayout();
  uint32_t d1 = win_compare_buf_vs_full();

  sc_text(&f, 12, "在线 42");
  sc_text(&f, 16, "已刷新");
  e = e ? e : fb_apply(&f);
  core_layout(cw, ch);
  KDamage kd2 = KDamage();
  core_peek_damage(cw, ch, &kd2);
  bool partial2 = !kd2.full && kd2.count == 2;
  st_relayout();
  uint32_t d2 = win_compare_buf_vs_full();

  FB_OP(&f, OP_STYLE, 14, 6 | (NF_HIDE << 16));
  e = e ? e : fb_apply(&f);
  st_relayout();
  uint32_t d3 = win_compare_buf_vs_full();

  bool ok = !e && partial1 && partial2 && d0 == 0 && d1 == 0 && d2 == 0 && d3 == 0;
  st_check("M12 Direct2D 子矩形增量重绘与全帧零像素误差", ok, "单徽章局部%d 双角不相交%d 像素差异 %u/%u/%u/%u", partial1, partial2, d0, d1, d2, d3);
}
static void win_m13_selftest() {
  st_reset();
  Fb f = Fb();
  sc_style(&f, 1, 0, 960, 640, 20, 12, SC_WHITE, SC_INK);
  sc_style(&f, 2, S_WRAP, 360, 0, 8, 0, SC_WHITE, SC_INK);
  sc_node(&f, 10, K_BOX, 1, 1, nullptr);
  FB_OP(&f, OP_CREATE, 11, K_TEXT, 2 | (NF_SELECT << 16));
  FB_OP(&f, OP_INSERT, 10, 11, 0);
  sc_text(&f, 11, "kuaw DirectWrite 选区复制 OK");
  const char *e = fb_apply(&f);
  st_relayout();
  uint32_t h0 = plat_text_hit(11, 0.f, 4.f);
  uint32_t h1 = plat_text_hit(11, 320.f, 4.f);
  bool sel_ok = core_select_range(11, 5, 16);
  st_relayout();
  uint32_t d_sel = win_compare_buf_vs_full();
  bool copy_ok = core_key("c", KMOD_PRIMARY) && g_win_clip && !strcmp(g_win_clip, "DirectWrite");
  core_clear_selection();
  st_relayout();
  uint32_t d_clr = win_compare_buf_vs_full();

  // 构造标准 Win32 HDROP（DROPFILES 20 字节头 + 双 NUL 结尾 UTF-16 路径）检验 WM_DROPFILES 全路径
  struct WinDropHdr { DWORD pFiles; POINT pt; BOOL fNC; BOOL fWide; };
  const wchar_t *wfiles = L"C:\\kuaw\\capture.json\0";
  size_t wbytes = (wcslen(wfiles) + 2) * sizeof(wchar_t);
  HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(WinDropHdr) + wbytes);
  bool drop_ok = false;
  if (hg) {
    uint8_t *mem = (uint8_t *)GlobalLock(hg);
    if (mem) {
      WinDropHdr *dh = (WinDropHdr *)mem;
      dh->pFiles = sizeof(WinDropHdr);
      dh->pt.x = (LONG)lroundf(28.f * g_scale);
      dh->pt.y = (LONG)lroundf(28.f * g_scale);
      dh->fNC = FALSE;
      dh->fWide = TRUE;
      memcpy(mem + sizeof(WinDropHdr), wfiles, wbytes);
      GlobalUnlock(hg);
      memset(st_ev, 0, sizeof st_ev);
      SendMessageW(g_win, WM_DROPFILES, (WPARAM)hg, 0); // DragFinish 内部释放 hg
      drop_ok = st_ev[0] == 1 && st_ev[1] == EV_DROP && st_ev[2] == 11 && st_ev[3] == DROP_DROP;
    } else GlobalFree(hg);
  }

  // 检验 VSync 时钟在无动画静止期 0 唤醒
  anim_clock();
  LONG w0 = InterlockedCompareExchange(&g_vsync_wakeups, 0, 0);
  st_pump(80);
  LONG w1 = InterlockedCompareExchange(&g_vsync_wakeups, 0, 0);
  bool idle_ok = !core_animating() && (w1 - w0) == 0;
  bool all_ok = !e && h0 == 0 && h1 == g_nodes[11].len && sel_ok && copy_ok && d_sel == 0 && d_clr == 0 && drop_ok && idle_ok;
  st_check("M13 文本选区复制、WM_DROPFILES 拖放与 VSync 静止零唤醒", all_ok, "命中 %u..%u 复制%d 像素差异 %u/%u 拖放%d 静止唤醒 %ld", h0, h1, copy_ok, d_sel, d_clr, drop_ok, (long)(w1 - w0));
}
static bool st_text_is(uint32_t id, const char *s) { return g_nodes[id].len == strlen(s) && !memcmp(g_nodes[id].text, s, g_nodes[id].len); }
static void win_m25_selftest() { // 多窗口：真的开第二个系统窗口，带图片和输入框的面板在两个窗口之间搬
  st_reset();
  Fb f = Fb();
  sc_style(&f, 1, 0, 960, 640, 20, 12, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 200, 30, 4, 0, 0xe2e8f0ffu, SC_INK);
  sc_style(&f, 3, 0, 260, 120, 8, 6, 0xfef3c7ffu, SC_INK);
  sc_style(&f, 4, 0, 24, 24, 0, 0, 0, SC_INK);
  sc_node(&f, 10, K_BOX, 1, 1, nullptr);
  sc_node(&f, 11, K_INPUT, 2, 10, "");
  sc_style(&f, 5, 0, 0, 0, 20, 12, SC_WHITE, SC_INK); // 不写死高度，内容就和窗口一样高
  sc_node(&f, 20, K_WINDOW, 5, 1, nullptr);
  sc_node(&f, 21, K_INPUT, 2, 20, "");
  sc_node(&f, 22, K_BOX, 3, 20, nullptr);
  FB_OP(&f, OP_CREATE, 23, K_TEXT, NF_SELECT << 16);
  FB_OP(&f, OP_INSERT, 22, 23, 0);
  sc_text(&f, 23, "会搬家的面板");
  sc_node(&f, 24, K_IMAGE, 4, 22, nullptr);
  sc_img(&f, 24, IMG_FIT_FILL, 24, 24, SC_TINY_PNG_URI);
  FB_OP(&f, OP_WINDOW, 20, sc_f(420), sc_f(300), 0, 0);
  fb_s(&f, "第二个窗口");
  const char *e = fb_apply(&f);
  relayout();
  paint_now();
  bool two = !e && g_win_n == 2 && core_win_use(1) && g_win && g_win != g_main_ws.win && IsWindowVisible(g_win);
  if (!two) {
    st_check("开第二个系统窗口", false, "%s 窗口数 %u", e ? e : "", g_win_n);
    core_win_use(0);
    return;
  }
  HWND second = g_win;
  float cw = 0, ch = 0;
  client(&cw, &ch);
  wchar_t title[32] = {0};
  GetWindowTextW(second, title, 31);
  uint32_t d0 = win_compare_buf_vs_full();
  st_check("开第二个系统窗口", fabsf(cw - 420) < 1.f && fabsf(ch - 300) < 1.f && !wcscmp(title, L"第二个窗口") && !d0 && !st_draw_error(), "内容区 %.0f×%.0f 标题%s 和整窗重画差 %u 像素 %s", cw, ch, wcscmp(title, L"第二个窗口") ? "不对" : "对", d0, st_draw_error() ? st_draw_error() : "没有报错");

  uint32_t bar = 0; // 右边 10 像素宽的一条里，和右下角颜色不一样的点
  for (int y = 0; g_buf_px && y < g_buf_h; y++)
    for (int x = g_buf_w - (int)(10 * g_scale); x < g_buf_w; x++) bar += (g_buf_px[y * g_buf_w + x] ^ g_buf_px[g_buf_h * g_buf_w - 1]) << 8 != 0;
  st_check("比主窗口矮的窗口，右边没有多出来的滚动条", g_buf_px && !bar, "多画了 %u 个点", bar);

  core_select_range(23, 0, 9);
  st_relayout();
  paint_now();
  bool lit = core_selection_range(23, nullptr, nullptr), calm = !GetUpdateRect(second, nullptr, FALSE);
  SendMessageW(g_main_ws.win, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((int)(500 * g_scale), (int)(400 * g_scale)));
  bool redraw = GetUpdateRect(second, nullptr, FALSE);
  SendMessageW(g_main_ws.win, WM_LBUTTONUP, 0, MAKELPARAM((int)(500 * g_scale), (int)(400 * g_scale)));
  st_check("在主窗口点一下，第二个窗口里选中的文字马上取消、马上重画", lit && calm && redraw && !core_selection_range(23, nullptr, nullptr), "选中%d 点之前没有待画%d 点完要重画%d 选区清了%d", lit, calm, redraw, !core_selection_range(23, nullptr, nullptr));
  core_win_use(1);

  st_press(21);
  st_type("乙");
  core_win_use(0);
  st_press(11);
  st_type("甲");
  st_check("两个窗口的输入框各打各的字", st_text_is(11, "甲") && st_text_is(21, "乙"), "主窗口%s 第二个窗口%s", st_text_is(11, "甲") ? "对" : "不对", st_text_is(21, "乙") ? "对" : "不对");
  field_leave(true);

  uint32_t diff[4];
  for (int i = 0; i < 2; i++) { // 搬到主窗口，再搬回去
    FB_OP(&f, OP_INSERT, i ? 20u : 10u, 22, 0);
    e = e ? e : fb_apply(&f);
    relayout();
    paint_now();
    for (uint32_t w = 0; w < 2; w++) {
      core_win_use(w);
      diff[i * 2 + w] = win_compare_buf_vs_full();
    }
  }
  st_check("带图片的面板跨窗口搬家：两边都画对", !e && !diff[0] && !diff[1] && !diff[2] && !diff[3] && !st_draw_error(), "搬过去差 %u/%u 像素，搬回来差 %u/%u 像素，%s", diff[0], diff[1], diff[2], diff[3], e ? e : st_draw_error() ? st_draw_error() : "没有报错");

  core_win_use(1);
  IAccessible *acc = nullptr;
  LRESULT lr = SendMessageW(second, WM_GETOBJECT, 0, (LPARAM)OBJID_CLIENT);
  long cnt = 0;
  if (lr) ObjectFromLresult(lr, IID_IAccessible, 0, (void **)&acc);
  core_win_use(0); // 读屏软件来问的时候，当前窗口多半是别的
  if (acc) acc->get_accChildCount(&cnt);
  memset(st_ev, 0, sizeof st_ev);
  SendMessageW(second, WM_CLOSE, 0, 0);
  bool asked = st_ev[1] == EV_WINDOW && st_ev[2] == 20 && st_ev[3] == WINEV_CLOSE && IsWindow(second) && g_win_n == 2;
  FB_OP(&f, OP_REMOVE, 20);
  e = e ? e : fb_apply(&f);
  st_pump(30);
  long after = 0;
  bool cut = acc && FAILED(acc->get_accChildCount(&after));
  drop(acc);
  relayout();
  paint_now();
  uint32_t d1 = win_compare_buf_vs_full();
  st_check("点关闭只通知业务，删了节点才真关；读屏手里的旧对象随之失效", !e && asked && cnt >= 2 && cut && !IsWindow(second) && g_win_n == 1 && !core_win() && !d1, "通知%d 读屏子节点 %ld 失效%d 窗口还剩 %u 个 主窗口差 %u 像素", asked, cnt, cut, g_win_n, d1);
}
static void win_ax_selftest() {
  LRESULT lr = SendMessageW(g_win, WM_GETOBJECT, 0, (LPARAM)OBJID_CLIENT);
  IAccessible *acc = nullptr;
  HRESULT hr = lr ? ObjectFromLresult(lr, IID_IAccessible, 0, (void **)&acc) : E_FAIL;
  long cnt = 0;
  if (SUCCEEDED(hr) && acc) acc->get_accChildCount(&cnt);
  VARIANT v1, v4, r1, s4;
  VariantInit(&v1); VariantInit(&v4); VariantInit(&r1); VariantInit(&s4);
  v1.vt = VT_I4; v1.lVal = 1;
  v4.vt = VT_I4; v4.lVal = 4;
  BSTR bname = nullptr, bval = nullptr;
  if (acc && cnt == 4) {
    acc->get_accName(v1, &bname);
    acc->get_accRole(v1, &r1);
    acc->get_accState(v4, &s4);
    acc->get_accValue(v4, &bval);
  }
  bool ok = acc && cnt == 4 && bname && !wcscmp(bname, L"仅异常") && r1.vt == VT_I4 && r1.lVal == ROLE_SYSTEM_PUSHBUTTON &&
            s4.vt == VT_I4 && (s4.lVal & STATE_SYSTEM_PROTECTED) && bval && !wcscmp(bval, L"\x2022\x2022\x2022");
  memset(st_ev, 0, sizeof st_ev);
  bool act_ok = acc && SUCCEEDED(acc->accDoDefaultAction(v1)) && st_ev[0] == 1 && st_ev[1] == EV_PRESS && st_ev[2] == SC_M4_PILL;
  SysFreeString(bname);
  SysFreeString(bval);
  drop(acc);
  st_check("Windows WM_GETOBJECT COM IAccessible / UIA 读屏桥接往返", ok && act_ok, "子节点 %ld 角色/密码保护%d 默认动作%d", cnt, ok, act_ok);
}
static wchar_t st_dir[MAX_PATH];
static FILE *st_open(const char *name) {
  wchar_t p[MAX_PATH + 64];
  swprintf(p, MAX_PATH + 64, L"%ls%hs", st_dir, name);
  return _wfopen(p, L"wb");
}
static LONG WINAPI st_crash(EXCEPTION_POINTERS *e) { // 留下相对地址，拿同一份 exe 就能查到是哪一行
  char *base = (char *)GetModuleHandleW(nullptr);
  void *s[32];
  int n = RtlCaptureStackBackTrace(0, 32, s, nullptr);
  FILE *f = st_open("selftest-crash.txt");
  if (!f) f = stdout;
  fprintf(f, "崩溃 代码 %08lx 位置 +%llx（已完成 %d 项）\n调用栈:", e->ExceptionRecord->ExceptionCode, (unsigned long long)((char *)e->ExceptionRecord->ExceptionAddress - base), st_cnt);
  for (int i = 0; i < n; i++) fprintf(f, " +%llx", (unsigned long long)((char *)s[i] - base));
  fprintf(f, "\n");
  fflush(f);
  printf("自检崩溃，请把 selftest-crash.txt 发回来\n");
  fflush(stdout);
  st_finish("crashed");
  TerminateProcess(GetCurrentProcess(), 9);
  return EXCEPTION_EXECUTE_HANDLER;
}
static unsigned __stdcall st_watchdog(void *) {
  Sleep(90000);
  printf("自检 90 秒没跑完，卡在第 %d 项之后\n", st_cnt);
  fflush(stdout);
  st_finish("timeout");
  TerminateProcess(GetCurrentProcess(), 8);
  return 0;
}
static void st_pump(int ms) {
  for (uint64_t end = kuaw_now() + ms * 1000000ull;;) {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&m);
      DispatchMessageW(&m);
    }
    uint64_t t = kuaw_now();
    if (t >= end) return;
    MsgWaitForMultipleObjectsEx(0, nullptr, (DWORD)((end - t) / 1000000 + 1), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
  }
}
static void st_click(float x, float y) { // 传进来的坐标已经扣过祖先列表的滚动量，这里再扣整页的
  LPARAM l = MAKELPARAM((int)(x * g_scale), (int)((y - g_scroll) * g_scale));
  SendMessageW(g_win, WM_LBUTTONDOWN, MK_LBUTTON, l);
  SendMessageW(g_win, WM_LBUTTONUP, 0, l);
}
static void st_type(const char *s) {
  Wide w(s, (uint32_t)strlen(s));
  for (int i = 0; i < w.n; i++) SendMessageW(g_edit, WM_CHAR, w.s[i], 1);
}
static void st_clear(void) {
  SendMessageW(g_edit, EM_SETSEL, 0, -1);
  SendMessageW(g_edit, EM_REPLACESEL, TRUE, (LPARAM)L"");
}
static void st_compose(const char *s) { // 用标志模拟：真输入法没法在自检里自动操作
  if (s) {
    g_comp = true;
    Wide w(s, (uint32_t)strlen(s));
    SendMessageW(g_edit, EM_REPLACESEL, TRUE, (LPARAM)w.s);
  } else {
    g_comp = false;
    field_changed();
  }
}
static bool st_edit_box(float b[4]) {
  if (!IsWindowVisible(g_edit)) return false;
  RECT r;
  GetWindowRect(g_edit, &r);
  MapWindowPoints(nullptr, g_win, (POINT *)&r, 2);
  b[0] = r.left / g_scale;
  b[1] = r.top / g_scale + g_scroll;
  b[2] = (r.right - r.left) / g_scale;
  b[3] = (r.bottom - r.top) / g_scale;
  return true;
}
static void st_relayout(void) {
  relayout();
  UpdateWindow(g_win);
}
static void st_scale(float s) {
  static UINT was;
  if (s) was = (UINT)lroundf(g_scale * 96);
  UINT dpi = s ? (UINT)lroundf(s * 96) : was;
  RECT r;
  GetWindowRect(g_win, &r);
  SendMessageW(g_win, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), (LPARAM)&r);
}
static float st_ratio(void) { return g_scale; }
static const char *st_draw_error(void) {
  static char t[48];
  if (SUCCEEDED(g_hr)) return nullptr;
  snprintf(t, sizeof t, "Direct2D 错误 %08lx", (unsigned long)g_hr);
  return t;
}
// 把系统输入框叠到截图上，px 是这张 32 位位图（从下往上存）。返回 false 表示没拍到字。
// 为什么自己叠：PrintWindow 带 PW_RENDERFULLCONTENT 在 Win11（26200 真机）上只拍到 RichEdit，自绘层全白；
// 不带的话要靠控件响应 WM_PRINT，社区反馈 RichEdit 拍出来是空白。所以直接从它的窗口 DC 里搬画面
static bool st_add_edit(HDC dc, const uint8_t *px, int w, int h) {
  if (!IsWindowVisible(g_edit)) return true;
  RECT r, all = {0, 0, w, h};
  GetClientRect(g_edit, &r);
  MapWindowPoints(g_edit, g_win, (POINT *)&r, 2);
  RedrawWindow(g_edit, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
  HDC from = GetDC(g_edit);
  BOOL ok = BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, from, 0, 0, SRCCOPY);
  ReleaseDC(g_edit, from);
  GdiFlush();
  if (!ok || !IntersectRect(&r, &r, &all)) return false;
  // 输入框空白时，整图对比只差 1 格，看不出来，所以单独数笔画。光标是一竖条，约等于框高，要比它多得多才算有字
  int ink = 0, back = -1;
  for (int y = r.top; y < r.bottom; y++)
    for (int x = r.left; x < r.right; x++) {
      const uint8_t *p = px + ((size_t)(h - 1 - y) * w + x) * 4;
      int v = (p[0] + p[1] * 2 + p[2]) / 4;
      if (back < 0) back = v; // 左上角没有字，当底色
      ink += abs(v - back) > 80;
    }
  return ink > 2 * (r.bottom - r.top);
}
static bool st_shot(const char *name, bool own, StLook *look) {
  RECT r;
  GetClientRect(g_win, &r);
  int w = r.right, h = r.bottom;
  BITMAPINFO bi;
  memset(&bi, 0, sizeof bi);
  bi.bmiHeader.biSize = sizeof bi.bmiHeader;
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = h;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  void *px = nullptr;
  HDC dc = CreateCompatibleDC(nullptr);
  HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &px, nullptr, 0);
  if (!bm) return false;
  HGDIOBJ was = SelectObject(dc, bm);
  // own：当作没在编辑，自绘文字会画出来，正好和整窗截图里的 RichEdit 对比。
  // 整窗：自绘层走 WM_PRINTCLIENT，再叠上 RichEdit
  bool ok;
  if (own) ok = paint_dc(dc, 0);
  else {
    SendMessageW(g_win, WM_PRINTCLIENT, (WPARAM)dc, PRF_CLIENT);
    ok = st_add_edit(dc, (const uint8_t *)px, w, h);
  }
  GdiFlush();
  FILE *f = st_open(name); // 没拍好也存下来，好查原因
  if (f) {
    DWORD n = w * h * 4;
    uint16_t fh[7] = {0x4D42, (uint16_t)(54 + n), (uint16_t)((54 + n) >> 16), 0, 0, 54, 0};
    fwrite(fh, 14, 1, f);
    fwrite(&bi.bmiHeader, 40, 1, f);
    fwrite(px, n, 1, f);
    fclose(f);
    st_look((const uint8_t *)px, w * 4, 4, w, h, look);
  }
  SelectObject(dc, was);
  DeleteObject(bm);
  DeleteDC(dc);
  return ok && f;
}
static int self_test() {
  GetModuleFileNameW(nullptr, st_dir, MAX_PATH);
  wchar_t *cut = wcsrchr(st_dir, L'\\');
  if (cut) cut[1] = 0;
  FILE *probe = st_open("selftest.json");
  if (probe) fclose(probe);
  else {
    GetTempPathW(MAX_PATH, st_dir);
    printf("exe 所在目录写不了，结果改写到临时目录 %%TEMP%%\n");
  }
  _beginthreadex(nullptr, 0, st_watchdog, nullptr, 0, nullptr);
  OSVERSIONINFOW v;
  memset(&v, 0, sizeof v);
  v.dwOSVersionInfoSize = sizeof v;
  auto ver = (LONG(WINAPI *)(OSVERSIONINFOW *))(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
  if (ver) ver(&v);
  st_out("  \"os\": \"Windows %lu.%lu.%lu\", \"scale\": %s, \"remote\": %d,\n  \"checks\": [", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber, st_num2(g_scale), GetSystemMetrics(SM_REMOTESESSION));
  return st_run();
}
