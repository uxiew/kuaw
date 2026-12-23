// Windows 平台层和宿主。整个界面只有一个顶层窗口：文字、按钮、列表都用 Direct2D 自己画；
// 输入框只有一个系统 RichEdit，谁被点中就挪到谁那里（FieldEditor 模式），输入法、光标、撤销都归它管。
//
//   kuaw.exe [--title 标题] [--size 宽x高]      业务内嵌在程序里（QuickJS-NG）
//   kuaw.exe … --child <程序> [参数…]          业务在独立子进程（管道：fd 0 收事件，fd 3 交帧），可配 node --inspect
//   kuaw.exe --self-test                       自动验收，结果写到 exe 旁边的 selftest.json 和 selftest*.bmp
//
// 注意：mingw 头文件里"按值返回结构体"的 COM 方法（GetSize、GetPixelSize、GetPixelFormat…）和微软 ABI 约定不同，
// 编译能过，运行会崩。这里一律不用，尺寸都从窗口取。
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define UNICODE
#include <windows.h>
#include <windowsx.h>
#include <ole2.h>
#include <shellapi.h>
#include <imm.h>
#include <richedit.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <io.h>
#include <math.h>
#include <process.h>
#include <stdio.h>
#include "kuaw.h"
#include "shim.h"
#ifdef KUAW_CONFIG
#include KUAW_CONFIG
#else
#define KUAW_TITLE "kuaw"
#define KUAW_W 960
#define KUAW_H 640
#endif

// 结构体大小一错，消息就静默失败，编译器不会报；数值是微软 x64 ABI 的
static_assert(sizeof(CHARFORMAT2W) == 116 && sizeof(CHARRANGE) == 8 && sizeof(STARTUPINFOW) == 104);
static_assert(sizeof(TRACKMOUSEEVENT) == 24 && sizeof(D2D1_HWND_RENDER_TARGET_PROPERTIES) == 24 && sizeof(DWRITE_TEXT_METRICS) == 36);
#define WM_FRAMES (WM_APP + 1)
#define WM_CHILD_GONE (WM_APP + 2)
#define FACE L"Microsoft YaHei UI" // 中英文都有，自绘和 RichEdit 用同一套，切换焦点时字形不跳
template <class T> static void drop(T *&p) {
  if (p) p->Release();
  p = nullptr;
}
template <class T> static T lo(T a, T b) { return a < b ? a : b; }
template <class T> static T hi(T a, T b) { return a > b ? a : b; }

uint32_t g_frames, g_rejects, g_draws;
bool st_spy; // 自检时打开：事件不发给业务，只记下来；业务交来的帧也不要了
uint32_t st_ev[4];
static HWND g_win, g_edit;
static float g_scale = 1, g_scroll;
static FrameInfo g_fi;
static HRESULT g_hr;
static ID2D1Factory *g_d2d;
static IDWriteFactory *g_dw;
static ID2D1HwndRenderTarget *g_rt;
static ID2D1SolidColorBrush *g_brush;
static uint32_t g_hot, g_down; // 鼠标悬停的、按下的
static bool g_comp;            // 正在拼音预编辑

// ---------- 文字 ----------
struct Wide {
  wchar_t *s;
  int n;
  Wide(const char *u, uint32_t len) {
    n = len ? MultiByteToWideChar(CP_UTF8, 0, u, (int)len, nullptr, 0) : 0;
    s = (wchar_t *)malloc((n + 1) * 2);
    if (n) MultiByteToWideChar(CP_UTF8, 0, u, (int)len, s, n);
    s[n] = 0;
  }
  ~Wide() { free(s); }
};
static char *utf8(const wchar_t *w, int len, uint32_t *n) {
  int k = len ? WideCharToMultiByte(CP_UTF8, 0, w, len, nullptr, 0, nullptr, nullptr) : 0;
  char *s = (char *)malloc(k + 1);
  if (k) WideCharToMultiByte(CP_UTF8, 0, w, len, s, k, nullptr, nullptr);
  s[k] = 0;
  if (n) *n = k;
  return s;
}
static IDWriteTextFormat *format(float size, bool bold) {
  static IDWriteTextFormat *f[2][128];
  int i = lo(127, hi(1, (int)size));
  if (!f[bold][i]) g_dw->CreateTextFormat(FACE, nullptr, bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, (float)i, L"zh-cn", &f[bold][i]);
  return f[bold][i];
}
static IDWriteTextLayout *make_layout(const char *s, uint32_t n, float size, bool bold, float w, float h, bool wrap) {
  Wide t(s, n);
  IDWriteTextLayout *l = nullptr;
  IDWriteTextFormat *f = format(size, bold);
  if (!f || FAILED(g_dw->CreateTextLayout(t.s, t.n, f, w, h, &l))) return nullptr;
  l->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
  return l;
}
void plat_measure(const char *s, uint32_t n, float size, bool bold, float maxw, float *w, float *h) {
  DWRITE_TEXT_METRICS m = DWRITE_TEXT_METRICS();
  IDWriteTextLayout *l = make_layout(s, n, size, bold, maxw > 0 ? maxw : 1e6f, 1e6f, maxw > 0);
  if (l) l->GetMetrics(&m);
  drop(l);
  *w = ceilf(m.widthIncludingTrailingWhitespace);
  *h = ceilf(m.height);
}
// 排好的文字挂在节点上，内容没变就不重排；节点文字、样式一变，core 都会调 plat_damage，在那里作废
struct Cache {
  IDWriteTextLayout *l;
  float w, h;
};
static IDWriteTextLayout *cached(Node *n, float w, float h) {
  if (!n->view) n->view = calloc(1, sizeof(Cache));
  Cache *c = (Cache *)n->view;
  if (c->l && c->w == w && c->h == h) return c->l;
  drop(c->l);
  const KStyle *s = style_of(n);
  bool wrap = !core_single(n) && n->tw > w + .5f;
  c->l = make_layout(n->text ? n->text : "", n->len, font_of(s), s->flags & S_BOLD, w, h, wrap);
  c->w = w;
  c->h = h;
  if (!c->l) return nullptr;
  if (n->kind == K_BUTTON) c->l->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
  if (n->kind != K_TEXT) c->l->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  if (s->flags & S_ELLIPSIS) {
    DWRITE_TRIMMING t = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    IDWriteInlineObject *dots = nullptr;
    g_dw->CreateEllipsisTrimmingSign(format(font_of(s), s->flags & S_BOLD), &dots);
    c->l->SetTrimming(&t, dots);
    drop(dots);
  }
  return c->l;
}
void plat_destroy(uint32_t id) {
  if (id == g_hot) g_hot = 0;
  if (id == g_down) g_down = 0;
  Cache *c = (Cache *)g_nodes[id].view;
  if (!c) return;
  drop(c->l);
  free(c);
  g_nodes[id].view = nullptr;
}
void plat_damage(uint32_t id) {
  Cache *c = (Cache *)g_nodes[id].view;
  if (c) drop(c->l);
  if (g_win) InvalidateRect(g_win, nullptr, FALSE);
}

// ---------- 唯一的原生输入框。什么时候进、出、上报、丢弃旧值由 core/field.c 决定，这里只管控件本身 ----------
static wchar_t *edit_text(int *n) {
  *n = GetWindowTextLengthW(g_edit);
  wchar_t *w = (wchar_t *)malloc((*n + 1) * 2);
  *n = GetWindowTextW(g_edit, w, *n + 1);
  return w;
}
char *plat_edit_get(uint32_t *n) {
  int k;
  wchar_t *w = edit_text(&k);
  char *s = utf8(w, k, n);
  free(w);
  return s;
}
// 开始/结束消息可能因输入法不同而缺一个，所以再问一遍系统"现在有没有半截拼音"
bool plat_edit_composing(void) {
  if (g_comp) return true;
  HIMC c = ImmGetContext(g_edit);
  if (!c) return false;
  LONG n = ImmGetCompositionStringW(c, GCS_COMPSTR, nullptr, 0);
  ImmReleaseContext(g_edit, c);
  return n > 0;
}
void plat_edit_end_composition(bool commit) {
  HIMC c = ImmGetContext(g_edit);
  if (c) {
    ImmNotifyIME(c, NI_COMPOSITIONSTR, commit ? CPS_COMPLETE : CPS_CANCEL, 0);
    ImmReleaseContext(g_edit, c);
  }
  g_comp = false;
}
void plat_edit_set(const char *s, uint32_t n) { // 光标尽量留在原位
  Wide t(s, n);
  CHARRANGE r;
  SendMessageW(g_edit, EM_EXGETSEL, 0, (LPARAM)&r);
  SetWindowTextW(g_edit, t.s);
  r.cpMin = lo(r.cpMin, (LONG)t.n);
  r.cpMax = lo(r.cpMax, (LONG)t.n);
  SendMessageW(g_edit, EM_EXSETSEL, 0, (LPARAM)&r);
  SendMessageW(g_edit, EM_EMPTYUNDOBUFFER, 0, 0); // 别让撤销串到上一个输入框
}
static COLORREF rgb(uint32_t c) { return RGB(c >> 24, c >> 16 & 255, c >> 8 & 255); }
// RichEdit 自己不能透明：往上找第一个不透明的底色给它
static uint32_t backdrop(uint32_t id) {
  for (; id; id = g_nodes[id].parent)
    if ((style_of(&g_nodes[id])->bg & 255) == 255) return style_of(&g_nodes[id])->bg;
  return 0xffffffff;
}
static int g_edit_h; // RichEdit 一行多高（物理像素）
static void dress_edit(uint32_t id) { // 字号用像素给，避开 RichEdit 自己按哪个 DPI 换算的问题
  static HFONT font;
  const KStyle *s = style_of(&g_nodes[id]);
  HFONT old = font;
  font = CreateFontW(-(int)lroundf(font_of(s) * g_scale), 0, 0, 0, s->flags & S_BOLD ? FW_BOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, FACE);
  SendMessageW(g_edit, WM_SETFONT, (WPARAM)font, FALSE);
  CHARFORMAT2W f;
  memset(&f, 0, sizeof f);
  f.cbSize = sizeof f;
  f.dwMask = CFM_COLOR;
  f.crTextColor = rgb(s->fg);
  SendMessageW(g_edit, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&f);
  SendMessageW(g_edit, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&f);
  SendMessageW(g_edit, EM_SETBKGNDCOLOR, 0, rgb(backdrop(id)));
  if (old) DeleteObject(old);
  HDC dc = GetDC(g_edit);
  HGDIOBJ was = SelectObject(dc, font);
  TEXTMETRICW m;
  GetTextMetricsW(dc, &m);
  g_edit_h = m.tmHeight;
  SelectObject(dc, was);
  ReleaseDC(g_edit, dc);
}
static void client(float *w, float *h) {
  RECT r;
  GetClientRect(g_win, &r);
  *w = r.right / g_scale;
  *h = r.bottom / g_scale;
}
bool plat_edit_show(uint32_t id, const float box[4], const float clip[4], bool restyle) {
  static float scale;
  if (restyle || scale != g_scale) dress_edit(id);
  scale = g_scale;
  Node *n = &g_nodes[id];
  float x, y, w, h, cw, ch, dy = box[1] - n->y - g_scroll;
  core_inner(n, &x, &y, &w, &h);
  client(&cw, &ch);
  int hpx = (int)lroundf(h * g_scale), top = (int)lroundf((y + dy) * g_scale) + (hpx - g_edit_h) / 2;
  RECT b = {(LONG)lroundf(x * g_scale), top, (LONG)lroundf((x + w) * g_scale), top + g_edit_h}, v;
  RECT c = {(LONG)(hi(clip[0], 0.f) * g_scale), (LONG)(hi(clip[1] - g_scroll, 0.f) * g_scale), (LONG)(lo(clip[0] + clip[2], cw) * g_scale), (LONG)(lo(clip[1] + clip[3] - g_scroll, ch) * g_scale)};
  if (!IntersectRect(&v, &b, &c)) return false;
  SetWindowPos(g_edit, nullptr, b.left, b.top, b.right - b.left, b.bottom - b.top, SWP_NOZORDER | SWP_NOACTIVATE);
  static bool cut;
  bool part = !EqualRect(&b, &v);
  if (part) SetWindowRgn(g_edit, CreateRectRgn(v.left - b.left, v.top - b.top, v.right - b.left, v.bottom - b.top), TRUE); // 只露一半时裁成矩形；圆角裁不了
  else if (cut) SetWindowRgn(g_edit, nullptr, TRUE);
  cut = part;
  if (!IsWindowVisible(g_edit)) ShowWindow(g_edit, SW_SHOWNA);
  return true;
}
void plat_edit_hide(void) {
  g_comp = false;
  if (GetFocus() == g_edit) SetFocus(g_win);
  ShowWindow(g_edit, SW_HIDE);
}
static void enter(uint32_t id, const POINT *at) { // at：点击位置，光标落在那里；没有就落在末尾
  field_enter(id);
  if (g_field != id) return;
  SetFocus(g_edit);
  CHARRANGE r = {0, 0};
  if (at) {
    POINT p = *at;
    MapWindowPoints(g_win, g_edit, &p, 1);
    POINTL q = {p.x, p.y};
    r.cpMin = r.cpMax = (LONG)SendMessageW(g_edit, EM_CHARFROMPOS, 0, (LPARAM)&q);
  } else r.cpMin = r.cpMax = GetWindowTextLengthW(g_edit);
  SendMessageW(g_edit, EM_EXSETSEL, 0, (LPARAM)&r);
}
static WNDPROC g_edit_proc;
static LRESULT CALLBACK edit_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
  case WM_IME_STARTCOMPOSITION: g_comp = true; break;
  case WM_IME_ENDCOMPOSITION: { // 有的输入法先插字再结束，有的反过来；两边都会走到 field_changed
    LRESULT r = CallWindowProcW(g_edit_proc, h, m, w, l);
    g_comp = false;
    field_changed();
    return r;
  }
  case WM_KEYDOWN:
    if (w == VK_TAB) {
      uint32_t n = core_next_field(g_field, GetKeyState(VK_SHIFT) < 0);
      if (n) enter(n, nullptr);
      return 0;
    }
    if (w == VK_RETURN) return 0;
    if (w == VK_ESCAPE) {
      field_leave(true);
      return 0;
    }
    break;
  case WM_CHAR:
    if (w == '\t' || w == '\r' || w == '\n' || w == 27) return 0; // 单行框收到回车会响一声
    break;
  case WM_MOUSEWHEEL: return SendMessageW(g_win, m, w, l);
  }
  return CallWindowProcW(g_edit_proc, h, m, w, l);
}

// ---------- 绘制 ----------
static D2D1_COLOR_F color(uint32_t c) { return D2D1::ColorF((c >> 24) / 255.f, (c >> 16 & 255) / 255.f, (c >> 8 & 255) / 255.f, (c & 255) / 255.f); }
static ID2D1SolidColorBrush *ink(ID2D1SolidColorBrush *b, uint32_t c) {
  D2D1_COLOR_F v = color(c);
  b->SetColor(&v);
  return b;
}
static void fill(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *b, D2D1_RECT_F r, float rad, uint32_t bg, float bw, uint32_t line) {
  if (bw > 0) { // 边框对齐到整像素；描边以线为中心，往里缩半条线宽才不会糊
    bw = hi(1.f, roundf(bw * g_scale)) / g_scale;
    r = D2D1::RectF(r.left + bw / 2, r.top + bw / 2, r.right - bw / 2, r.bottom - bw / 2);
  }
  rad = lo(rad, lo(r.right - r.left, r.bottom - r.top) / 2);
  D2D1_ROUNDED_RECT rr = {r, rad, rad};
  if (bg & 255) {
    ink(b, bg);
    if (rad > 0) rt->FillRoundedRectangle(&rr, b);
    else rt->FillRectangle(&r, b);
  }
  if (bw > 0 && line & 255) rt->DrawRoundedRectangle(&rr, ink(b, line), bw);
}
static void paint(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *b, uint32_t id, float top, float bot, uint32_t editing) { // top/bot：当前坐标系里看得见的上下边界
  Node *n = &g_nodes[id];
  if (n->flags & NF_HIDE || n->y >= bot || n->y + n->h <= top) return; // 看不见的整棵跳过
  const KStyle *s = style_of(n);
  D2D1_RECT_F f = D2D1::RectF(n->x, n->y, n->x + n->w, n->y + n->h);
  float rad = radius_of(s);
  fill(rt, b, f, rad, s->bg, border_of(s), n->kind == K_INPUT && id == editing ? 0x0067c0ff : s->border);
  if (n->kind == K_BUTTON && id == g_hot) fill(rt, b, f, rad, id == g_down ? 0x00000024 : 0x00000010, 0, 0); // 悬停、按下：在自己的颜色上压暗一点
  if (n->text && n->len && id != editing) { // 正在编辑的由 RichEdit 显示
    float x, y, w, h;
    core_inner(n, &x, &y, &w, &h);
    IDWriteTextLayout *l = w > 0 && h > 0 ? cached(n, w, h) : nullptr;
    if (l) rt->DrawTextLayout(D2D1::Point2F(x, y), l, ink(b, s->fg), (D2D1_DRAW_TEXT_OPTIONS)(D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT));
  }
  if (!n->vl) {
    for (uint32_t k = n->first; k; k = g_nodes[k].next) paint(rt, b, k, top, bot, editing);
    return;
  }
  float sc = roundf(n->vl->scroll * g_scale) / g_scale;
  D2D1_MATRIX_3X2_F was;
  rt->GetTransform(&was);
  D2D1_MATRIX_3X2_F now = D2D1::Matrix3x2F::Translation(0, -sc) * *D2D1::Matrix3x2F::ReinterpretBaseType(&was);
  rt->PushAxisAlignedClip(&f, D2D1_ANTIALIAS_MODE_ALIASED);
  rt->SetTransform(&now);
  for (uint32_t k = n->first; k; k = g_nodes[k].next) paint(rt, b, k, hi(top, n->y) + sc, lo(bot, n->y + n->h) + sc, editing);
  rt->SetTransform(&was);
  float all = n->vl->total * n->vl->rowh;
  if (all > n->h) { // 位置提示条，还不能拖
    float th = hi(24.f, n->h * n->h / all), ty = n->y + (n->h - th) * sc / (all - n->h);
    fill(rt, b, D2D1::RectF(f.right - 7, ty, f.right - 3, ty + th), 2, 0x80808080, 0, 0);
  }
  rt->PopAxisAlignedClip();
}
static uint32_t page_color(void) { // 标题栏、窗口底色跟着页面走
  uint32_t c = 0;
  for (uint32_t k = g_nodes[1].first; k && !(c & 255); k = g_nodes[k].next) c = style_of(&g_nodes[k])->bg;
  return c & 255 ? c | 255 : 0xffffffff;
}
static void paint_all(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *b, uint32_t editing) {
  float w, h;
  client(&w, &h);
  float sc = roundf(g_scroll * g_scale) / g_scale, all = g_nodes[1].h;
  D2D1_COLOR_F back = color(page_color());
  rt->Clear(&back);
  D2D1_MATRIX_3X2_F m = D2D1::Matrix3x2F::Translation(0, -sc);
  rt->SetTransform(&m);
  paint(rt, b, 1, sc, sc + h, editing);
  m = D2D1::Matrix3x2F::Identity();
  rt->SetTransform(&m);
  if (all <= h + 1) return;
  float th = hi(24.f, h * h / all), ty = (h - th) * sc / (all - h);
  fill(rt, b, D2D1::RectF(w - 7, ty, w - 3, ty + th), 2, 0x80808080, 0, 0);
}
// 画到任意 HDC：响应 WM_PRINTCLIENT，以及自检截图。
// 别指望它能管住所有截图软件：Win11 上带 PW_RENDERFULLCONTENT 的 PrintWindow 不走这里，拍到的自绘部分是白的（26200 真机）。
// 从屏幕上抓的截图不受影响
static bool paint_dc(HDC dc, uint32_t editing) {
  RECT r;
  GetClientRect(g_win, &r);
  D2D1_RENDER_TARGET_PROPERTIES p = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
  ID2D1DCRenderTarget *rt = nullptr;
  ID2D1SolidColorBrush *b = nullptr;
  D2D1_COLOR_F c = color(255);
  bool ok = r.right > 0 && r.bottom > 0 && SUCCEEDED(g_d2d->CreateDCRenderTarget(&p, &rt)) && SUCCEEDED(rt->BindDC(dc, &r)) && SUCCEEDED(rt->CreateSolidColorBrush(&c, nullptr, &b));
  if (ok) {
    rt->SetDpi(96 * g_scale, 96 * g_scale);
    rt->BeginDraw();
    paint_all(rt, b, editing);
    ok = SUCCEEDED(rt->EndDraw());
  }
  drop(b);
  drop(rt);
  return ok;
}
static void drop_target() {
  drop(g_brush);
  drop(g_rt);
}
static void render_failed(HRESULT hr) { // Direct2D 用不了时说清楚，不能给用户一个黑窗口
  if (g_hr != hr) fprintf(stderr, "Direct2D 绘制失败: %08lx\n", (unsigned long)hr);
  g_hr = hr;
  wchar_t t[96];
  int n = swprintf(t, 96, L"无法绘制界面：Direct2D 错误 %08lX", (unsigned long)hr);
  HDC dc = GetDC(g_win);
  RECT r;
  GetClientRect(g_win, &r);
  FillRect(dc, &r, (HBRUSH)(COLOR_WINDOW + 1));
  TextOutW(dc, 16, r.bottom / 2, t, n);
  ReleaseDC(g_win, dc);
}
static void render() {
  RECT r;
  GetClientRect(g_win, &r);
  if (r.right <= 0 || r.bottom <= 0) return;
  uint64_t t = kuaw_now();
  D2D1_SIZE_U px = D2D1::SizeU(r.right, r.bottom);
  static D2D1_SIZE_U was;
  if (!g_rt) { // IMMEDIATELY：不等垂直同步。合成由系统做，不会撕裂；等的话每画一次主线程最多停 16 ms
    D2D1_RENDER_TARGET_PROPERTIES p = D2D1::RenderTargetProperties();
    D2D1_HWND_RENDER_TARGET_PROPERTIES q = D2D1::HwndRenderTargetProperties(g_win, px, D2D1_PRESENT_OPTIONS_IMMEDIATELY);
    D2D1_COLOR_F c = color(255);
    HRESULT hr = g_d2d->CreateHwndRenderTarget(&p, &q, &g_rt);
    if (SUCCEEDED(hr)) hr = g_rt->CreateSolidColorBrush(&c, nullptr, &g_brush);
    else g_rt = nullptr;
    if (FAILED(hr)) {
      drop_target();
      render_failed(hr);
      return;
    }
    was = px;
  }
  if (px.width != was.width || px.height != was.height) g_rt->Resize(&px);
  was = px;
  g_rt->SetDpi(96 * g_scale, 96 * g_scale);
  g_rt->BeginDraw();
  paint_all(g_rt, g_brush, g_field);
  HRESULT hr = g_rt->EndDraw();
  if (SUCCEEDED(hr)) {
    g_hr = hr;
    g_draws++;
  } else {
    drop_target();
    if (hr == (HRESULT)D2DERR_RECREATE_TARGET) InvalidateRect(g_win, nullptr, FALSE); // 显卡重置、远程桌面切换时画布会丢，下次重建
    else render_failed(hr);
  }
  g_fi.draw_ms = (kuaw_now() - t) / 1e6;
}
static void match_theme() { // 深色页面配深色标题栏。dwmapi 按需加载，老系统没有这些属性，设置会失败，不影响别的
  static COLORREF was = 0xFFFFFFFF; // DWMWA_COLOR_DEFAULT：交给系统定，新窗口就是这样
  uint32_t c = page_color();
  BOOL dark = (c >> 24) * 3 + (c >> 16 & 255) * 6 + (c >> 8 & 255) < 1280;
  COLORREF bar = dark ? rgb(c) : 0xFFFFFFFF;
  if (bar == was) return;
  was = bar;
  static auto set = (HRESULT(WINAPI *)(HWND, DWORD, LPCVOID, DWORD))(void *)GetProcAddress(LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), "DwmSetWindowAttribute");
  if (!set) return;
  set(g_win, 20, &dark, sizeof dark); // DWMWA_USE_IMMERSIVE_DARK_MODE：标题文字和按钮变浅色
  set(g_win, 35, &bar, sizeof bar);   // DWMWA_CAPTION_COLOR，Win11 起有。只设上面那个不够：系统打开"标题栏显示强调色"时，标题栏还是强调色
}
static void relayout() {
  float w, h;
  client(&w, &h);
  if (w < 1 || h < 1) return;
  uint64_t t = kuaw_now();
  g_measured = 0;
  g_fi.laid = core_layout(w, h);
  g_fi.measured = g_measured;
  g_fi.layout_ms = (kuaw_now() - t) / 1e6;
  g_scroll = hi(0.f, lo(g_scroll, g_nodes[1].h - h));
  field_sync();
  match_theme();
  InvalidateRect(g_win, nullptr, FALSE);
}
static void set_scale(UINT dpi) {
  g_scale = dpi / 96.f;
  core_scale(g_scale);
}

// ---------- 业务线程 / 子进程 ----------
struct Q {
  Q *next;
  size_t n;
  uint8_t b[1];
};
static Q *g_qh, **g_qt = &g_qh;
static SRWLOCK g_ql = SRWLOCK_INIT;
static bool g_posted;
void host_submit(const uint8_t *b, size_t n) {
  Q *q = (Q *)malloc(sizeof(Q) + n);
  q->next = nullptr;
  q->n = n;
  memcpy(q->b, b, n);
  AcquireSRWLockExclusive(&g_ql);
  *g_qt = q;
  g_qt = &q->next;
  bool post = !g_posted;
  g_posted = true;
  ReleaseSRWLockExclusive(&g_ql);
  if (post) PostMessageW(g_win, WM_FRAMES, 0, 0); // 攒着的只叫醒一次：系统消息队列有 1 万条上限
}
static void drain() {
  AcquireSRWLockExclusive(&g_ql);
  Q *q = g_qh;
  g_qh = nullptr;
  g_qt = &g_qh;
  g_posted = false;
  ReleaseSRWLockExclusive(&g_ql);
  if (!q) return;
  for (Q *nx; q; q = nx) {
    nx = q->next;
    if (!st_spy) {
      FrameInfo f = FrameInfo();
      uint64_t t = kuaw_now();
      const char *e = core_apply(q->b, q->n, &f);
      f.decode_ms = (kuaw_now() - t) / 1e6;
      if (e) {
        g_rejects++;
        fprintf(stderr, "拒收一帧: %s\n", e);
      }
      g_fi = f;
      g_frames++;
    }
    free(q);
  }
  relayout();
  UpdateWindow(g_win); // 直接画，不等空闲：业务连着发帧时 WM_PAINT 会一直排不上
}
// 子进程：每个方向一个线程。写事件也放到线程里，对方停在断点上时主线程不能等
struct Ev {
  Ev *next;
  uint32_t h[4];
  char s[1];
};
static bool g_child;
static HANDLE g_evw, g_frr, g_proc;
static Ev *g_eh, **g_et = &g_eh;
static SRWLOCK g_el = SRWLOCK_INIT;
static CONDITION_VARIABLE g_ec = CONDITION_VARIABLE_INIT;
static int g_evn, g_dropped;
void host_emit(uint32_t k, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  if (st_spy) {
    st_ev[0]++;
    st_ev[1] = k;
    st_ev[2] = node;
    st_ev[3] = seq;
    return;
  }
#ifdef KUAW_BUNDLE
  if (!g_child) {
    js_event(k, node, seq, s, n);
    return;
  }
#endif
  if (!g_child) return;
  Ev *e = (Ev *)malloc(sizeof(Ev) + n);
  e->next = nullptr;
  e->h[0] = k, e->h[1] = node, e->h[2] = seq, e->h[3] = n;
  if (n) memcpy(e->s, s, n);
  AcquireSRWLockExclusive(&g_el);
  if (g_evn >= 65536) {
    g_dropped++;
    free(e);
  } else {
    *g_et = e;
    g_et = &e->next;
    g_evn++;
  }
  ReleaseSRWLockExclusive(&g_el);
  WakeConditionVariable(&g_ec);
}
static bool write_all(HANDLE h, const void *p, uint32_t n) {
  for (DWORD w; n; p = (const char *)p + w, n -= w)
    if (!WriteFile(h, p, n, &w, nullptr) || !w) return false;
  return true;
}
static bool read_all(HANDLE h, void *p, uint32_t n) {
  for (DWORD r; n; p = (char *)p + r, n -= r)
    if (!ReadFile(h, p, n, &r, nullptr) || !r) return false;
  return true;
}
static unsigned __stdcall ev_writer(void *) {
  for (;;) {
    AcquireSRWLockExclusive(&g_el);
    while (!g_eh) SleepConditionVariableSRW(&g_ec, &g_el, INFINITE, 0);
    Ev *e = g_eh;
    if (!(g_eh = e->next)) g_et = &g_eh;
    g_evn--;
    ReleaseSRWLockExclusive(&g_el);
    bool ok = write_all(g_evw, e->h, 16) && write_all(g_evw, e->s, e->h[3]);
    free(e);
    if (!ok) return 0;
  }
}
static unsigned __stdcall fr_reader(void *) {
  uint32_t n;
  while (read_all(g_frr, &n, 4)) {
    if (n > 64u << 20) {
      fprintf(stderr, "拒收: 一帧 %u 字节，超过上限\n", n);
      break;
    }
    uint8_t *b = (uint8_t *)malloc(n + 1);
    bool ok = read_all(g_frr, b, n);
    if (ok) host_submit(b, n);
    free(b);
    if (!ok) break;
  }
  PostMessageW(g_win, WM_CHILD_GONE, 0, 0);
  return 0;
}
static bool file_exists(const wchar_t *p) {
  DWORD a = GetFileAttributesW(p);
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool run_capture(const wchar_t *cmd, wchar_t *out, size_t cap) { // 跑一条命令，拿它的标准输出，最多等 10 秒
  SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
  HANDLE r, w;
  if (!CreatePipe(&r, &w, &sa, 0)) return false;
  SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si;
  memset(&si, 0, sizeof si);
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = w;
  PROCESS_INFORMATION pi;
  wchar_t *line = _wcsdup(cmd);
  BOOL ok = CreateProcessW(nullptr, line, nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  free(line);
  CloseHandle(w);
  if (!ok) {
    CloseHandle(r);
    return false;
  }
  char buf[4096];
  DWORD n = 0, got = 0;
  for (uint64_t end = kuaw_now() + 10000000000ull; n < sizeof buf && kuaw_now() < end;) {
    DWORD ready = 0;
    if (!PeekNamedPipe(r, nullptr, 0, nullptr, &ready, nullptr)) break; // 对方关了管道，说完了
    if (!ready) Sleep(5);
    else if (ReadFile(r, buf + n, sizeof buf - n, &got, nullptr)) n += got;
  }
  if (WaitForSingleObject(pi.hProcess, 2000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
  CloseHandle(r);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  int k = n ? MultiByteToWideChar(CP_UTF8, 0, buf, (int)n, out, (int)cap - 1) : 0;
  out[k] = 0;
  return k > 0;
}
static bool spawn_child(int ac, wchar_t **av) {
  static wchar_t path[32768], exe[SHIM_MAX];
  GetEnvironmentVariableW(L"PATH", path, 32768);
  if (!shim_resolve(av[0], path, file_exists, run_capture, exe)) {
    char *u = utf8(av[0], (int)wcslen(av[0]), nullptr);
    fprintf(stderr, "启动不了 %s：找不到对应的 .exe。.cmd、.bat 传不了第 3 号管道，请写真实的 node.exe 路径（node -p process.execPath 会告诉你）\n", u);
    free(u);
    return false;
  }
  // 命令行按 CommandLineToArgvW 的规则重新加引号：反斜杠只有在引号前面才要翻倍
  size_t cap = wcslen(exe) + 4;
  for (int i = 1; i < ac; i++) cap += wcslen(av[i]) * 2 + 4;
  wchar_t *cmd = (wchar_t *)malloc(cap * 2), *p = cmd;
  for (int i = 0; i < ac; i++) {
    const wchar_t *s = i ? av[i] : exe;
    if (i) *p++ = L' ';
    *p++ = L'"';
    for (int slash = 0;; s++) {
      if (*s == L'\\') slash++;
      else {
        if (!*s || *s == L'"')
          for (int k = 0; k < slash + (*s == L'"'); k++) *p++ = L'\\';
        slash = 0;
      }
      if (!*s) break;
      *p++ = *s;
    }
    *p++ = L'"';
  }
  *p = 0;
  SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
  HANDLE er, fw;
  if (!CreatePipe(&er, &g_evw, &sa, 0) || !CreatePipe(&g_frr, &fw, &sa, 1 << 20)) return false;
  SetHandleInformation(g_evw, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(g_frr, HANDLE_FLAG_INHERIT, 0);
  HANDLE err = GetStdHandle(STD_ERROR_HANDLE), nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
  if (!err || err == INVALID_HANDLE_VALUE) err = nul;
  else SetHandleInformation(err, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  // Windows 没有"把某个句柄变成 fd 3"的接口；C 运行库约定用 lpReserved2 传一张 fd 表，Node 自己开子进程也是这么做的。
  // 表的格式：int 个数，每个 fd 一字节标记（1=打开，8=管道，0x40=设备），然后是各个句柄
  HANDLE hs[4] = {er, err, err, fw};
  uint8_t tab[4 + 4 + sizeof hs];
  int cnt = 4;
  memcpy(tab, &cnt, 4);
  for (int i = 0; i < 4; i++) {
    DWORD t = GetFileType(hs[i]);
    tab[4 + i] = (uint8_t)(1 | (t == FILE_TYPE_PIPE ? 8 : t == FILE_TYPE_CHAR ? 0x40 : 0));
  }
  memcpy(tab + 8, hs, sizeof hs);
  STARTUPINFOW si;
  memset(&si, 0, sizeof si);
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = er;
  si.hStdOutput = err;
  si.hStdError = err;
  si.cbReserved2 = sizeof tab;
  si.lpReserved2 = tab;
  PROCESS_INFORMATION pi;
  BOOL ok = CreateProcessW(exe, cmd, nullptr, nullptr, TRUE, CREATE_SUSPENDED | (GetConsoleWindow() ? 0 : CREATE_NO_WINDOW), nullptr, nullptr, &si, &pi);
  free(cmd);
  CloseHandle(er);
  CloseHandle(fw);
  CloseHandle(nul);
  if (!ok) {
    fprintf(stderr, "启动子进程失败: %lu\n", GetLastError());
    return false;
  }
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
  memset(&li, 0, sizeof li);
  li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
  AssignProcessToJobObject(job, pi.hProcess); // 界面进程没了，子进程跟着退
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  g_proc = pi.hProcess;
  g_child = true;
  _beginthreadex(nullptr, 0, ev_writer, nullptr, 0, nullptr);
  _beginthreadex(nullptr, 0, fr_reader, nullptr, 0, nullptr);
  return true;
}

// ---------- 窗口 ----------
static uint32_t hit_at(LPARAM l, uint32_t *list) { return core_hit(GET_X_LPARAM(l) / g_scale, GET_Y_LPARAM(l) / g_scale + g_scroll, list); }
static bool is_button(uint32_t id) { return id && g_nodes[id].used && g_nodes[id].kind == K_BUTTON; }
static LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  uint32_t list;
  switch (m) {
  case WM_FRAMES: drain(); return 0;
  case WM_CHILD_GONE: { // 业务进程没了，窗口留着也是死的
    DWORD code = 1;
    WaitForSingleObject(g_proc, 2000);
    GetExitCodeProcess(g_proc, &code);
    PostQuitMessage(code == STILL_ACTIVE ? 1 : (int)code);
    return 0;
  }
  case WM_PAINT: {
    PAINTSTRUCT p;
    BeginPaint(h, &p);
    render();
    EndPaint(h, &p);
    return 0;
  }
  case WM_PRINTCLIENT: paint_dc((HDC)w, g_field); return 0;
  case WM_ERASEBKGND: return 1;
  case WM_SIZE: // 拖边框时系统在自己的消息循环里转，每一步都会发 WM_SIZE，当场排、当场画
    if (g_cap && w != SIZE_MINIMIZED) {
      relayout();
      UpdateWindow(h);
    }
    return 0;
  case WM_GETMINMAXINFO: ((MINMAXINFO *)l)->ptMinTrackSize = POINT{(LONG)(320 * g_scale), (LONG)(200 * g_scale)}; return 0;
  case WM_DPICHANGED: {
    RECT *r = (RECT *)l;
    set_scale(HIWORD(w));
    SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
    relayout();
    UpdateWindow(h);
    return 0;
  }
  case WM_COMMAND:
    if ((HWND)l == g_edit && HIWORD(w) == EN_CHANGE) {
      field_changed();
      return 0;
    }
    break;
  case WM_SETFOCUS: // 切走再切回来，光标还在原来的输入框
    if (g_field) SetFocus(g_edit);
    return 0;
  case WM_LBUTTONDOWN: {
    uint32_t id = hit_at(l, &list);
    if (id && g_nodes[id].kind == K_INPUT) {
      POINT p = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
      enter(id, &p);
      return 0;
    }
    field_leave(true);
    SetFocus(h);
    g_down = g_hot = id;
    if (id) {
      SetCapture(h);
      InvalidateRect(h, nullptr, FALSE);
    }
    return 0;
  }
  case WM_LBUTTONUP: {
    uint32_t id = hit_at(l, &list), was = g_down;
    g_down = 0;
    if (GetCapture() == h) ReleaseCapture();
    if (!was) return 0;
    InvalidateRect(h, nullptr, FALSE);
    if (id == was) core_press(id);
    return 0;
  }
  case WM_CAPTURECHANGED:
    if ((HWND)l != h) g_down = 0;
    return 0;
  case WM_MOUSEMOVE: {
    uint32_t id = hit_at(l, &list);
    if (id == g_hot) return 0;
    if (is_button(g_hot) || is_button(id)) InvalidateRect(h, nullptr, FALSE); // 只有按钮有悬停效果
    g_hot = id;
    TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, h, 0};
    TrackMouseEvent(&t);
    return 0;
  }
  case WM_MOUSELEAVE:
    if (g_hot) InvalidateRect(h, nullptr, FALSE);
    g_hot = 0;
    return 0;
  case WM_SETCURSOR:
    if (LOWORD(l) != HTCLIENT) break;
    SetCursor(LoadCursorW(nullptr, g_hot && g_nodes[g_hot].kind == K_INPUT ? IDC_IBEAM : IDC_ARROW));
    return TRUE;
  case WM_MOUSEWHEEL: { // 坐标是屏幕的，要换算。先滚鼠标下的列表，滚到头了再滚整页
    POINT p = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    ScreenToClient(h, &p);
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    float d = -GET_WHEEL_DELTA_WPARAM(w) / 120.f * lo(lines, (UINT)20) * 20;
    hit_at(MAKELPARAM(p.x, p.y), &list);
    if (!(list && core_scroll(list, g_nodes[list].vl->scroll + d))) g_scroll += d;
    relayout();
    return 0;
  }
  case WM_KEYDOWN:
    if (w == VK_TAB) {
      uint32_t n = core_next_field(0, GetKeyState(VK_SHIFT) < 0);
      if (n) enter(n, nullptr);
      return 0;
    }
    break;
  case WM_DESTROY: PostQuitMessage(0); return 0;
  }
  return DefWindowProcW(h, m, w, l);
}
static bool open_window(const wchar_t *title, int width, int height) {
  if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, (void **)&g_d2d)) || FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown **)&g_dw))) {
    fprintf(stderr, "Direct2D / DirectWrite 不可用\n");
    return false;
  }
  WNDCLASSEXW c;
  memset(&c, 0, sizeof c);
  c.cbSize = sizeof c;
  c.lpfnWndProc = wnd_proc;
  c.hInstance = GetModuleHandleW(nullptr);
  c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  c.lpszClassName = L"kuaw";
  RegisterClassExW(&c);
  // 先建空窗口再问它在哪块屏幕、缩放多少，然后按缩放定大小
  g_win = CreateWindowExW(0, L"kuaw", title, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, width, height, nullptr, nullptr, c.hInstance, nullptr);
  if (!g_win) return false;
  core_reset();
  UINT dpi = GetDpiForWindow(g_win);
  if (!dpi) dpi = 96;
  set_scale(dpi);
  RECT r = {0, 0, (LONG)(width * g_scale), (LONG)(height * g_scale)};
  AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
  SetWindowPos(g_win, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  if (!LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) { // 只从系统目录找，防止被同目录的假 DLL 顶替
    fprintf(stderr, "缺 Msftedit.dll\n");
    return false;
  }
  OleInitialize(nullptr); // RichEdit 的复制粘贴和拖放走 OLE
  g_edit = CreateWindowExW(0, MSFTEDIT_CLASS, L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, g_win, nullptr, c.hInstance, nullptr);
  if (!g_edit) return false;
  SendMessageW(g_edit, EM_SETTEXTMODE, TM_PLAINTEXT | TM_MULTILEVELUNDO, 0); // 纯文本：粘贴不带格式，也不会把 "{\rtf" 开头的内容当成富文本解析
  SendMessageW(g_edit, EM_SETEDITSTYLE, 0, SES_USECTF);
  SendMessageW(g_edit, EM_SETLANGOPTIONS, 0, SendMessageW(g_edit, EM_GETLANGOPTIONS, 0, 0) | IMF_UIFONTS);
  SendMessageW(g_edit, EM_EXLIMITTEXT, 0, 1 << 20);
  SendMessageW(g_edit, EM_SETEVENTMASK, 0, ENM_CHANGE);
  SendMessageW(g_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
  g_edit_proc = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC, (LONG_PTR)edit_proc);
  return true;
}
#include "selftest.h"

// 窗口程序默认没有控制台。从命令行启动时接上父进程的控制台，已经重定向的就不动
static UINT g_oldcp;
static void console() {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  if ((!o || o == INVALID_HANDLE_VALUE || GetFileType(o) == FILE_TYPE_UNKNOWN) && AttachConsole(ATTACH_PARENT_PROCESS)) {
    freopen("CONOUT$", "w", stdout);
    freopen("CONOUT$", "w", stderr);
    SetStdHandle(STD_ERROR_HANDLE, CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
  }
  if ((g_oldcp = GetConsoleOutputCP())) {
    SetConsoleOutputCP(CP_UTF8);
    atexit([] { SetConsoleOutputCP(g_oldcp); });
  }
  setvbuf(stderr, nullptr, _IONBF, 0);
}
int main() {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  console();
  int n, w = KUAW_W, h = KUAW_H, kid = 0;
  wchar_t **a = CommandLineToArgvW(GetCommandLineW(), &n), *file = nullptr;
  Wide def(KUAW_TITLE, sizeof KUAW_TITLE - 1);
  const wchar_t *title = def.s;
  bool test = false;
  for (int i = 1; i < n && !kid; i++) {
    if (!wcscmp(a[i], L"--self-test")) test = true;
    else if (!wcscmp(a[i], L"--title") && i + 1 < n) title = a[++i];
    else if (!wcscmp(a[i], L"--size") && i + 1 < n) swscanf(a[++i], L"%dx%d", &w, &h);
    else if (!wcscmp(a[i], L"--child") && i + 1 < n) kid = i + 1;
#ifdef KUAW_TEST
    else if (a[i][0] != L'-') file = a[i]; // 只有测试版能直接加载外部脚本
#endif
  }
  if (test) SetUnhandledExceptionFilter(st_crash);
  if (!open_window(title, w, h)) return 1;
  if (kid && !spawn_child(n - kid, a + kid)) return 1;
  if (!kid) {
#ifdef KUAW_BUNDLE
    js_start(file ? utf8(file, (int)wcslen(file), nullptr) : nullptr);
#else
    (void)file;
    fprintf(stderr, "这个版本不带 JS 引擎，用法: kuaw-host --child <程序> [参数…]\n");
    return 2;
#endif
  }
  ShowWindow(g_win, test ? SW_SHOWNA : SW_SHOWDEFAULT);
  if (test) return self_test();
  MSG m;
  while (GetMessageW(&m, nullptr, 0, 0) > 0) {
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
  return (int)m.wParam;
}
