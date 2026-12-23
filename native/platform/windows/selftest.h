// Windows 自检的"手和眼"。流程在 native/tests/selftest.h，和 macOS 共用。只被 win.cpp 包含。
static void win_ax_selftest();
#define KUAW_WIN_AX_SELF_TEST win_ax_selftest
#include "../../tests/selftest.h"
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
  st_out("  \"os\": \"Windows %lu.%lu.%lu\", \"scale\": %.2f, \"remote\": %d,\n  \"checks\": [", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber, g_scale, GetSystemMetrics(SM_REMOTESESSION));
  return st_run();
}
