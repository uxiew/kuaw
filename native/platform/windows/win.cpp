// Windows 平台层和宿主。整个界面只有一个顶层窗口：文字、按钮、列表、滚动条都用 Direct2D 自己画；
// 输入框按模式（单行 / 多行 / 密码）共享三个隐藏的系统 RichEdit，谁被点中就挪到谁那里（FieldEditor 模式），输入法、光标、撤销都归它管。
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
#include <oleacc.h>
#include <new>
#include <shellapi.h>
#include <shobjidl.h>
#include <imm.h>
#include <richedit.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <dwrite_1.h>
#include <wincodec.h>
#include <io.h>
#include <math.h>
#include <process.h>
#include <stdio.h>
#include <string.h>
#include "kuaw.h"
#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
#endif
#include "shim.h"
#ifdef KUAW_CONFIG
#include KUAW_CONFIG
#else
#define KUAW_TITLE "kuaw"
#define KUAW_W 960
#define KUAW_H 640
#endif
#ifndef KUAW_META
#define KUAW_META ""
#endif

// 结构体大小一错，消息就静默失败，编译器不会报；数值是微软 x64 ABI 的
static_assert(sizeof(CHARFORMAT2W) == 116 && sizeof(CHARRANGE) == 8 && sizeof(STARTUPINFOW) == 104);
static_assert(sizeof(TRACKMOUSEEVENT) == 24 && sizeof(D2D1_HWND_RENDER_TARGET_PROPERTIES) == 24 && sizeof(DWRITE_TEXT_METRICS) == 36);
#define WM_FRAMES (WM_APP + 1)
#define WM_CHILD_GONE (WM_APP + 2)
#define WM_RUN_CMD (WM_APP + 3)
#define WM_TRAY (WM_APP + 4)
#define WM_ANIM_TICK (WM_APP + 5)
#ifdef KUAW_WITH_EXT
#define WM_EXT_MAIN (WM_APP + 6)
struct WinExtMainCall {
  void (*fn)(void *);
  void *ud;
};
static DWORD g_win_main_tid;
#endif
#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif
#define FACE L"Microsoft YaHei UI" // 中英文都有，自绘和 RichEdit 用同一套，切换焦点时字形不跳
#define FACE_MONO L"Consolas" // 系统自带；里面没有的字（中文、Emoji）由系统回退到别的字体
template <class T> static void drop(T *&p) {
  if (p) p->Release();
  p = nullptr;
}
template <class T> static T lo(T a, T b) { return a < b ? a : b; }
template <class T> static T hi(T a, T b) { return a > b ? a : b; }

uint32_t g_frames, g_rejects, g_draws;
bool st_spy; // 自检时打开：事件不发给业务，只记下来；业务交来的帧也不要了
uint32_t st_ev[4];
// 每个窗口一份，挂在 KWin.plat 上。下面的 g_win、g_scale 这些名字说的都是当前窗口（g_kw）的。
// 别的线程（业务线程、帧时钟）不能用它们：“当前窗口”随时在变。那边只认主窗口 g_main_ws.win
struct KuawAcc;
struct WinState {
  HWND win = nullptr, edit = nullptr, edit_single = nullptr, edit_multi = nullptr, edit_secure = nullptr;
  HFONT edit_font = nullptr;
  float scale = 1, scroll = 0, min_w = 320.f, min_h = 200.f, edit_scale = 0; // edit_scale：输入框的字号是按哪个缩放算的
  HDC buf_dc = nullptr;
  HBITMAP buf_bm = nullptr;
  HGDIOBJ buf_old = nullptr;
  uint32_t *buf_px = nullptr;
  int buf_w = 0, buf_h = 0, edit_h = 0; // edit_h：RichEdit 一行多高（物理像素）
  bool buf_fresh = true, comp = false, fullscreen = false; // comp：正在拼音预编辑
  uint32_t backdrop = 0, titlebar = 0, edit_bg = 0;        // backdrop：开着的毛玻璃材质 WIN_BACKDROP_*
  COLORREF bar = 0xFFFFFFFF; // 标题栏颜色。DWMWA_COLOR_DEFAULT：交给系统定，新窗口就是这样
  BOOL dark = FALSE;
  HICON icons[2] = {nullptr, nullptr}; // [小, 大] 图标，跟着所在显示器的缩放比换
  WINDOWPLACEMENT saved_wp = {};
  KuawAcc *acc = nullptr;
};
static WinState g_main_ws;
static WinState *cur_ws() { return g_kw->plat ? (WinState *)g_kw->plat : &g_main_ws; }
#define g_win (cur_ws()->win)
#define g_edit (cur_ws()->edit)
#define g_edit_single (cur_ws()->edit_single)
#define g_edit_multi (cur_ws()->edit_multi)
#define g_edit_secure (cur_ws()->edit_secure)
#define g_edit_font (cur_ws()->edit_font)
#define g_edit_bg (cur_ws()->edit_bg)
#define g_edit_h (cur_ws()->edit_h)
#define g_scale (cur_ws()->scale)
#define g_scroll (cur_ws()->scroll)
#define g_min_w (cur_ws()->min_w)
#define g_min_h (cur_ws()->min_h)
#define g_buf_dc (cur_ws()->buf_dc)
#define g_buf_bm (cur_ws()->buf_bm)
#define g_buf_old (cur_ws()->buf_old)
#define g_buf_px (cur_ws()->buf_px)
#define g_buf_w (cur_ws()->buf_w)
#define g_buf_h (cur_ws()->buf_h)
#define g_buf_fresh (cur_ws()->buf_fresh)
#define g_comp (cur_ws()->comp)
#define g_backdrop (cur_ws()->backdrop)
#define g_win_fullscreen (cur_ws()->fullscreen)
#define g_win_titlebar (cur_ws()->titlebar)
#define g_saved_wp (cur_ws()->saved_wp)
#define g_win_icons (cur_ws()->icons)
#define g_acc (cur_ws()->acc)
static FrameInfo g_fi;
static HRESULT g_hr;
static ID2D1Factory *g_d2d;
static IDWriteFactory *g_dw;
// 画布整个程序共用，画之前再绑到各窗口自己的内存位图上：图片缓存跟着画布走，每个窗口一张的话，面板搬家后旧缓存一用就报 D2DERR_WRONG_RESOURCE_DOMAIN。
// 分两张：开了毛玻璃的窗口要带透明通道，没开的不要
static ID2D1DCRenderTarget *g_rts[2];
static ID2D1SolidColorBrush *g_brushes[2];
static bool g_glass_ok; // 第二张真的带透明通道
#define RT_SLOT (g_backdrop != WIN_BACKDROP_NONE ? 1 : 0)
#define g_rt (g_rts[RT_SLOT])
#define g_brush (g_brushes[RT_SLOT])
#define g_rt_glass (RT_SLOT && g_glass_ok)
static HDC g_ed_dc;
static HBITMAP g_ed_bm;
static HGDIOBJ g_ed_old;
static uint32_t *g_ed_px;
static int g_ed_w, g_ed_h;
static bool ensure_buf(int w, int h);
static void flush_damage(void);
static ID2D1StrokeStyle *g_svg_stroke;
static IWICImagingFactory *g_wic;

// ---------- 消息归哪个窗口 ----------
// 编号 + 1 存在窗口的附加数据里。0：正在建，这时当前窗口就是它；KWIN_NONE：正在拆，它的消息都不用管
static uint32_t win_at(HWND top) {
  LONG_PTR i = GetWindowLongPtrW(top, GWLP_USERDATA);
  return i ? (uint32_t)(i - 1) : core_win();
}
/** 键盘鼠标的消息切过去就停在那儿：右键菜单、对话框这类没指明窗口的命令，用在最后收到事件的窗口上。其余消息处理完切回来 */
struct WinScope {
  uint32_t was;
  bool stay;
  WinScope(uint32_t at, UINT m) : was(core_win()), stay((m >= WM_KEYFIRST && m <= WM_KEYLAST) || (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST)) { core_win_use(at); }
  ~WinScope() { if (!stay) core_win_back(&was); }
};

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
static bool is_bold(const KStyle *s) { return (s->flags & S_BOLD) != 0; }
static bool is_mono(const KStyle *s) { return (s->flags & S_MONO) != 0; }
static IDWriteTextFormat *format(float size, bool bold, bool mono) {
  static IDWriteTextFormat *f[2][2][128];
  int i = lo(127, hi(1, (int)size));
  if (!f[bold][mono][i]) g_dw->CreateTextFormat(mono ? FACE_MONO : FACE, nullptr, bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, (float)i, L"zh-cn", &f[bold][mono][i]);
  return f[bold][mono][i];
}
static IDWriteTextLayout *make_layout(const char *s, uint32_t n, float size, bool bold, bool mono, float w, float h, bool wrap, uint32_t *u16_out = nullptr) {
  Wide t(s, n);
  if (u16_out) *u16_out = (uint32_t)t.n;
  IDWriteTextLayout *l = nullptr;
  IDWriteTextFormat *f = format(size, bold, mono);
  if (!f || FAILED(g_dw->CreateTextLayout(t.s, t.n, f, w, h, &l))) return nullptr;
  l->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
  return l;
}
struct Spans { // 逐个走节点上的富文本分段，把 UTF-8 字节区间换成 DirectWrite 要的 UTF-16 区间
  const Node *n;
  const KSpan *sp;
  DWRITE_TEXT_RANGE r;
  uint32_t i, b, u, lim;
  explicit Spans(const Node *node, uint32_t u16_lim = 0xffffffffu) : n(node), sp(nullptr), r(), i(0), b(0), u(0), lim(u16_lim) {}
  bool next() {
    for (uint32_t st, ed; i < n->nspan;) {
      sp = &n->spans[i++];
      if (!core_span_clip(n, sp, &st, &ed)) continue;
      uint32_t from = u + core_u8_advance_u16(n->text, n->len, b, st);
      uint32_t adv = core_u8_advance_u16(n->text, n->len, st, ed);
      b = ed;
      u = from + adv;
      if (from >= lim) return false;
      r.startPosition = from;
      r.length = lo(u, lim) - from;
      if (r.length) return true;
    }
    return false;
  }
};
static void span_fonts(const Node *n, IDWriteTextLayout *l, uint32_t u16_len) { // 只有字重和字体影响排版，存进布局；颜色画的时候再套，见 draw_text
  for (Spans it(n, u16_len); it.next();) {
    bool bold, mono;
    core_span_resolve(n, it.sp, nullptr, nullptr, &bold, &mono);
    if (it.sp->mask & KSPAN_BOLD) l->SetFontWeight(bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, it.r);
    if (it.sp->mask & KSPAN_MONO) l->SetFontFamilyName(mono ? FACE_MONO : FACE, it.r);
  }
}
static void measure(IDWriteTextLayout *l, float *w, float *h) { // 量完就释放 l
  DWRITE_TEXT_METRICS m = DWRITE_TEXT_METRICS();
  if (l) l->GetMetrics(&m);
  drop(l);
  *w = ceilf(m.widthIncludingTrailingWhitespace);
  *h = ceilf(m.height);
}
void plat_measure(const char *s, uint32_t n, float size, bool bold, float maxw, float *w, float *h) {
  measure(make_layout(s, n, size, bold, false, maxw > 0 ? maxw : 1e6f, 1e6f, maxw > 0), w, h);
}
void plat_measure_node(const Node *n, float maxw, float *w, float *h) {
  const KStyle *s = style_of(n);
  uint32_t u16 = 0;
  IDWriteTextLayout *l = make_layout(n->text, n->len, font_of(s), is_bold(s), is_mono(s), maxw > 0 ? maxw : 1e6f, 1e6f, maxw > 0, &u16);
  if (l) span_fonts(n, l, u16);
  measure(l, w, h);
}
// 排好的文字挂在节点上，内容没变就不重排；节点文字、占位符、样式、富文本分段（含分段引用的样式）一变，core 都会调 plat_damage，在那里作废
struct Cache {
  IDWriteTextLayout *l;
  ID2D1PathGeometry *g;
  ID2D1Bitmap *bmp;
  ID2D1RenderTarget *bmp_rt;
  uint32_t img_rev, u16_len;
  float w, h, bmp_w, bmp_h, dots_w;
  bool hint;
};
static IDWriteTextLayout *cached(Node *n, float w, float h, bool *is_hint) {
  bool show_hint = n->kind == K_INPUT && n->len == 0 && n->hlen > 0;
  if (is_hint) *is_hint = show_hint;
  if (!show_hint && (!n->text || !n->len)) return nullptr;
  if (!n->view) n->view = calloc(1, sizeof(Cache));
  Cache *c = (Cache *)n->view;
  if (c->l && c->w == w && c->h == h && c->hint == show_hint) return c->l;
  drop(c->l);
  const KStyle *s = style_of(n);
  const char *raw = show_hint ? n->hint : n->text;
  uint32_t len = show_hint ? n->hlen : n->len;
  char *masked = nullptr;
  if (!show_hint && is_pass_input(n)) {
    masked = core_mask_alloc(raw, len, "\xE2\x97\x8F", &len);
    raw = masked;
  }
  bool wrap = !core_single(n) && (n->kind == K_INPUT || n->tw > w + .5f || memchr(raw, '\n', len));
  c->l = make_layout(raw ? raw : "", len, font_of(s), is_bold(s), is_mono(s), w, h, wrap, &c->u16_len);
  free(masked);
  c->w = w;
  c->h = h;
  c->hint = show_hint;
  if (!c->l) return nullptr;
  span_fonts(n, c->l, c->u16_len);
  int ta = text_align_of(n, s);
  if (ta == KTA_CENTER) c->l->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
  else if (ta == KTA_RIGHT) c->l->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
  if (n->kind != K_TEXT && !is_multi_input(n)) c->l->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  c->dots_w = 0.f;
  if ((s->flags & S_ELLIPSIS) || (n->kind == K_INPUT && !is_multi_input(n))) {
    DWRITE_TRIMMING t = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    IDWriteInlineObject *dots = nullptr;
    if (s->flags & S_ELLIPSIS) {
      g_dw->CreateEllipsisTrimmingSign(format(font_of(s), is_bold(s), is_mono(s)), &dots);
      DWRITE_INLINE_OBJECT_METRICS im = DWRITE_INLINE_OBJECT_METRICS();
      if (dots && SUCCEEDED(dots->GetMetrics(&im))) c->dots_w = im.width;
    }
    c->l->SetTrimming(&t, dots);
    drop(dots);
  }
  return c->l;
}
uint32_t plat_text_hit(uint32_t id, float lx, float ly) {
  if (!id || id >= g_cap || !g_nodes[id].used) return 0;
  Node *n = &g_nodes[id];
  if (!n->text || !n->len) return 0;
  float ix, iy, iw, ih;
  core_inner(n, &ix, &iy, &iw, &ih);
  if (iw <= 0.f || ih <= 0.f) return lx <= 0.f ? 0 : n->len;
  if (ly < -6.f) return 0;
  if (ly > ih + 6.f) return n->len;
  IDWriteTextLayout *l = cached(n, iw, ih, nullptr);
  if (!l) return 0;
  BOOL trailing = FALSE, inside = FALSE;
  DWRITE_HIT_TEST_METRICS htm = {};
  float cy = lo(hi(0.f, ly), hi(0.f, ih - 0.5f));
  if (FAILED(l->HitTestPoint(lx, cy, &trailing, &inside, &htm))) return 0;
  uint32_t u16 = htm.textPosition + (trailing ? htm.length : 0);
  return core_u16_to_u8(n->text, n->len, u16);
}
static ID2D1PathGeometry *path_geom(const SvgCmd *cmd, uint32_t n, bool evenodd) { // 用完要 drop
  ID2D1PathGeometry *g = nullptr;
  ID2D1GeometrySink *sk = nullptr;
  if (FAILED(g_d2d->CreatePathGeometry(&g)) || FAILED(g->Open(&sk))) {
    drop(g);
    return nullptr;
  }
  sk->SetFillMode(evenodd ? D2D1_FILL_MODE_ALTERNATE : D2D1_FILL_MODE_WINDING);
  bool in_fig = false;
  for (uint32_t i = 0; i < n; i++) {
    const SvgCmd *m = &cmd[i];
    switch (m->op) {
    case SVG_M:
      if (in_fig) sk->EndFigure(D2D1_FIGURE_END_OPEN);
      sk->BeginFigure(D2D1::Point2F(m->p[4], m->p[5]), D2D1_FIGURE_BEGIN_FILLED);
      in_fig = true;
      break;
    case SVG_L:
      if (!in_fig) {
        sk->BeginFigure(D2D1::Point2F(0, 0), D2D1_FIGURE_BEGIN_FILLED);
        in_fig = true;
      }
      sk->AddLine(D2D1::Point2F(m->p[4], m->p[5]));
      break;
    case SVG_C:
      if (!in_fig) {
        sk->BeginFigure(D2D1::Point2F(0, 0), D2D1_FIGURE_BEGIN_FILLED);
        in_fig = true;
      }
      sk->AddBezier(D2D1::BezierSegment(D2D1::Point2F(m->p[0], m->p[1]), D2D1::Point2F(m->p[2], m->p[3]), D2D1::Point2F(m->p[4], m->p[5])));
      break;
    case SVG_Z:
      if (in_fig) {
        sk->EndFigure(D2D1_FIGURE_END_CLOSED);
        in_fig = false;
      }
      break;
    }
  }
  if (in_fig) sk->EndFigure(D2D1_FIGURE_END_OPEN);
  HRESULT hr = sk->Close();
  drop(sk);
  if (FAILED(hr)) drop(g);
  return g;
}
static ID2D1PathGeometry *svg_geom(Node *n) { // 图标不常变，按节点存着
  Svg *sv = n->svg;
  if (!sv || !sv->ncmd) return nullptr;
  if (!n->view) n->view = calloc(1, sizeof(Cache));
  Cache *c = (Cache *)n->view;
  if (!c->g) c->g = path_geom(sv->cmds, sv->ncmd, (sv->mode & SVG_EVENODD) != 0);
  return c->g;
}
static IWICImagingFactory *ensure_wic() {
  if (g_wic) return g_wic;
  static const GUID kClsidWic2 = {0x317d06e8, 0x5f24, 0x433d, {0xbd, 0xf7, 0x79, 0xce, 0x68, 0xd8, 0xab, 0xc2}};
  static const GUID kClsidWic1 = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
  static const GUID kIidWic = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
  if (FAILED(CoCreateInstance(kClsidWic2, nullptr, CLSCTX_INPROC_SERVER, kIidWic, (void **)&g_wic)))
    CoCreateInstance(kClsidWic1, nullptr, CLSCTX_INPROC_SERVER, kIidWic, (void **)&g_wic);
  return g_wic;
}
static ID2D1Bitmap *wic_bitmap(ID2D1RenderTarget *rt, Node *n, float *out_w, float *out_h) {
  Img *im = n->img;
  if (!im || !im->data || !im->size) return nullptr;
  if (!n->view) n->view = calloc(1, sizeof(Cache));
  Cache *c = (Cache *)n->view;
  if (c->img_rev == im->rev && c->bmp_rt == rt) {
    *out_w = c->bmp_w;
    *out_h = c->bmp_h;
    return c->bmp;
  }
  drop(c->bmp);
  c->bmp_rt = rt;
  c->img_rev = im->rev;
  c->bmp_w = c->bmp_h = 0.f;
  IWICImagingFactory *wic = ensure_wic();
  if (!wic) return nullptr;
  HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, im->size);
  if (!hg) return nullptr;
  void *mem = GlobalLock(hg);
  if (!mem) { GlobalFree(hg); return nullptr; }
  memcpy(mem, im->data, im->size);
  GlobalUnlock(hg);
  IStream *stm = nullptr;
  if (FAILED(CreateStreamOnHGlobal(hg, TRUE, &stm)) || !stm) { GlobalFree(hg); return nullptr; }
  IWICBitmapDecoder *dec = nullptr;
  IWICBitmapFrameDecode *frame = nullptr;
  IWICFormatConverter *conv = nullptr;
  static const GUID kFmt32PBGRA = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x10}};
  UINT pw = 0, ph = 0;
  if (SUCCEEDED(wic->CreateDecoderFromStream(stm, nullptr, WICDecodeMetadataCacheOnDemand, &dec)) && dec &&
      SUCCEEDED(dec->GetFrame(0, &frame)) && frame &&
      SUCCEEDED(wic->CreateFormatConverter(&conv)) && conv &&
      SUCCEEDED(conv->Initialize(frame, kFmt32PBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)) &&
      SUCCEEDED(conv->GetSize(&pw, &ph)) && pw > 0 && ph > 0 &&
      SUCCEEDED(rt->CreateBitmapFromWicBitmap(conv, nullptr, &c->bmp))) {
    c->bmp_w = (float)pw;
    c->bmp_h = (float)ph;
  }
  drop(conv);
  drop(frame);
  drop(dec);
  drop(stm);
  *out_w = c->bmp_w;
  *out_h = c->bmp_h;
  return c->bmp;
}
void plat_destroy(uint32_t id) {
  Cache *c = (Cache *)g_nodes[id].view;
  if (!c) return;
  drop(c->l);
  drop(c->g);
  drop(c->bmp);
  free(c);
  g_nodes[id].view = nullptr;
}
void plat_damage(uint32_t id) {
  Cache *c = (Cache *)g_nodes[id].view;
  if (c) drop(c->l);
}

// ---------- 共享原生输入框（单行 / 多行 / 密码）。进出与版本号由 core/field.c 统一决定 ----------
static wchar_t *edit_text(int *n) {
  *n = GetWindowTextLengthW(g_edit);
  wchar_t *w = (wchar_t *)malloc((*n + 1) * 2);
  *n = GetWindowTextW(g_edit, w, *n + 1);
  return w;
}
char *plat_edit_get(uint32_t *n) {
  int k;
  wchar_t *w = edit_text(&k);
  uint32_t raw_n = 0;
  char *s = utf8(w, k, &raw_n);
  free(w);
  // RichEdit 换行是 \r\n 或 \r，统一规范化为 \n，保证双端业务拿到的字符串完全一致
  uint32_t o = 0;
  for (uint32_t i = 0; i < raw_n; i++) {
    if (s[i] == '\r') {
      if (i + 1 < raw_n && s[i + 1] == '\n') continue;
      s[o++] = '\n';
    } else s[o++] = s[i];
  }
  s[o] = 0;
  if (n) *n = o;
  return s;
}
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
  // 多行框写入时把单 \n 展成 \r\n，RichEdit 分段才准确
  char *norm = nullptr;
  if (g_edit == g_edit_multi && memchr(s, '\n', n)) {
    norm = (char *)malloc(n * 2 + 1);
    uint32_t o = 0;
    for (uint32_t i = 0; i < n; i++) {
      if (s[i] == '\n' && (!i || s[i - 1] != '\r')) norm[o++] = '\r';
      norm[o++] = s[i];
    }
    norm[o] = 0;
    s = norm;
    n = o;
  }
  Wide t(s, n);
  free(norm);
  CHARRANGE r;
  SendMessageW(g_edit, EM_EXGETSEL, 0, (LPARAM)&r);
  SetWindowTextW(g_edit, t.s);
  r.cpMin = lo(r.cpMin, (LONG)t.n);
  r.cpMax = lo(r.cpMax, (LONG)t.n);
  SendMessageW(g_edit, EM_EXSETSEL, 0, (LPARAM)&r);
  SendMessageW(g_edit, EM_EMPTYUNDOBUFFER, 0, 0); // 别让撤销串到上一个输入框
  InvalidateRect(g_edit, nullptr, FALSE);
}
static COLORREF rgb(uint32_t c) { return RGB(c >> 24, c >> 16 & 255, c >> 8 & 255); }
// RichEdit 自己不能透明：以页面底色打底，把从根到当前输入框沿途的半透明底色顺次叠算成实色
static uint32_t edit_bg(uint32_t id) {
  uint32_t path[132];
  int m = 0;
  for (uint32_t k = id; k && m < 132; k = g_nodes[k].parent) path[m++] = k;
  uint32_t base = core_page_bg();
  uint32_t r = base >> 24, g = (base >> 16) & 255u, b = (base >> 8) & 255u;
  float al = 1.f;
  for (int i = m - 1; i >= 0; i--) {
    const Node *n = &g_nodes[path[i]];
    al *= alpha_of(n);
    uint32_t c = fade(bg_of(n), al), a = c & 255u;
    if (!a) continue;
    uint32_t ia = 255u - a;
    r = ((c >> 24) * a + r * ia + 127u) / 255u;
    g = (((c >> 16) & 255u) * a + g * ia + 127u) / 255u;
    b = (((c >> 8) & 255u) * a + b * ia + 127u) / 255u;
  }
  return (r << 24) | (g << 16) | (b << 8) | 255u;
}
static void dress_edit(uint32_t id) { // 字号用像素给，避开 RichEdit 自己按哪个 DPI 换算的问题
  const KStyle *s = style_of(&g_nodes[id]);
  HFONT old = g_edit_font;
  g_edit_font = CreateFontW(-(int)lroundf(font_of(s) * g_scale), 0, 0, 0, s->flags & S_BOLD ? FW_BOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, is_mono(s) ? FACE_MONO : FACE);
  SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_edit_font, FALSE);
  CHARFORMAT2W f;
  memset(&f, 0, sizeof f);
  f.cbSize = sizeof f;
  f.dwMask = CFM_COLOR | CFM_FACE | CFM_BOLD; // RichEdit 输入中文回退字体后会记住旧字族，必须连同字族与粗细一并刷回
  f.dwEffects = (s->flags & S_BOLD) ? CFE_BOLD : 0;
  f.crTextColor = rgb(s->fg);
  wcsncpy(f.szFaceName, is_mono(s) ? FACE_MONO : FACE, LF_FACESIZE - 1);
  SendMessageW(g_edit, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&f);
  SendMessageW(g_edit, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&f);
  SendMessageW(g_edit, EM_SETBKGNDCOLOR, 0, rgb(g_edit_bg = edit_bg(id)));
  if (old) DeleteObject(old);
  HDC dc = GetDC(g_edit);
  HGDIOBJ was = SelectObject(dc, g_edit_font);
  TEXTMETRICW m;
  GetTextMetricsW(dc, &m);
  g_edit_h = m.tmHeight;
  SelectObject(dc, was);
  ReleaseDC(g_edit, dc);
  InvalidateRect(g_edit, nullptr, FALSE);
}
static void client(float *w, float *h) {
  RECT r;
  GetClientRect(g_win, &r);
  *w = r.right / g_scale;
  *h = r.bottom / g_scale;
}
bool plat_edit_show(uint32_t id, const float box[4], const float clip[4], bool restyle) {
  Node *n = &g_nodes[id];
  HWND want = is_pass_input(n) ? g_edit_secure : is_multi_input(n) ? g_edit_multi : g_edit_single;
  if (want != g_edit) {
    bool had_focus = GetFocus() == g_edit;
    if (g_edit && IsWindowVisible(g_edit)) ShowWindow(g_edit, SW_HIDE);
    g_edit = want;
    restyle = true;
    if (had_focus) SetFocus(g_edit);
  }
  if (restyle || cur_ws()->edit_scale != g_scale) dress_edit(id);
  else if (edit_bg(id) != g_edit_bg) SendMessageW(g_edit, EM_SETBKGNDCOLOR, 0, rgb(g_edit_bg = edit_bg(id))); // 后面的底色正在渐变：跟着换，不然输入框是一块旧颜色
  cur_ws()->edit_scale = g_scale;
  float x, y, w, h, cw, ch, dy = box[1] - n->y - g_scroll;
  core_inner(n, &x, &y, &w, &h);
  client(&cw, &ch);
  int hpx = (int)lroundf(h * g_scale);
  int top = is_multi_input(n) ? (int)lroundf((y + dy) * g_scale) : (int)lroundf((y + dy) * g_scale) + (hpx - g_edit_h) / 2;
  int bot = is_multi_input(n) ? top + hpx : top + g_edit_h;
  RECT b = {(LONG)lroundf(x * g_scale), top, (LONG)lroundf((x + w) * g_scale), bot}, v;
  RECT c = {(LONG)(hi(clip[0], 0.f) * g_scale), (LONG)(hi(clip[1] - g_scroll, 0.f) * g_scale), (LONG)(lo(clip[0] + clip[2], cw) * g_scale), (LONG)(lo(clip[1] + clip[3] - g_scroll, ch) * g_scale)};
  if (!IntersectRect(&v, &b, &c)) return false;
  SetWindowPos(g_edit, nullptr, b.left, b.top, b.right - b.left, b.bottom - b.top, SWP_NOZORDER | SWP_NOACTIVATE);
  bool part = !EqualRect(&b, &v);
  SetWindowRgn(g_edit, part ? CreateRectRgn(v.left - b.left, v.top - b.top, v.right - b.left, v.bottom - b.top) : nullptr, TRUE);
  if (!IsWindowVisible(g_edit)) {
    ShowWindow(g_edit, SW_SHOWNA);
    // SetFocus 会顺手把整个窗口激活到前台。用户正在别的窗口里打字时不能抢，等这个窗口被激活了 WM_SETFOCUS 会补上
    if (GetFocus() != g_edit && (g_win_n == 1 || GetActiveWindow() == g_win)) SetFocus(g_edit);
  }
  return true;
}
void plat_edit_hide(void) {
  if (g_field) { // 只是遮一下：挪到窗口外面。真的隐藏会丢焦点，动画途中敲的字就没了
    SetWindowPos(g_edit, nullptr, -32000, -32000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    return;
  }
  g_comp = false;
  if (GetFocus() == g_edit) SetFocus(g_win);
  if (g_edit) ShowWindow(g_edit, SW_HIDE);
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
static uint32_t win_mods(void) {
  uint32_t m = 0;
  if (GetKeyState(VK_CONTROL) < 0) m |= KMOD_CTRL | KMOD_PRIMARY;
  if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) m |= KMOD_META;
  if (GetKeyState(VK_MENU) < 0) m |= KMOD_ALT;
  if (GetKeyState(VK_SHIFT) < 0) m |= KMOD_SHIFT;
  return m;
}
static const char *win_vk_name(WPARAM w, char buf[16]) {
  switch (w) {
  case VK_TAB: return "Tab";
  case VK_RETURN: return "Enter";
  case VK_ESCAPE: return "Escape";
  case VK_SPACE: return "Space";
  case VK_BACK: return "Backspace";
  case VK_DELETE: return "Delete";
  case VK_UP: return "ArrowUp";
  case VK_DOWN: return "ArrowDown";
  case VK_LEFT: return "ArrowLeft";
  case VK_RIGHT: return "ArrowRight";
  case VK_PRIOR: return "PageUp";
  case VK_NEXT: return "PageDown";
  case VK_HOME: return "Home";
  case VK_END: return "End";
  case VK_OEM_2: case VK_DIVIDE: return "/";
  case VK_OEM_PERIOD: case VK_DECIMAL: return ".";
  case VK_OEM_COMMA: return ",";
  case VK_OEM_MINUS: case VK_SUBTRACT: return "-";
  case VK_OEM_PLUS: case VK_ADD: return "=";
  }
  if (w >= VK_F1 && w <= VK_F12) {
    snprintf(buf, 16, "F%u", (unsigned)(w - VK_F1 + 1));
    return buf;
  }
  if (w >= 'A' && w <= 'Z') { buf[0] = (char)(w - 'A' + 'a'); buf[1] = 0; return buf; }
  if (w >= '0' && w <= '9') { buf[0] = (char)w; buf[1] = 0; return buf; }
  return nullptr;
}
static void relayout(void);
static bool g_surf_mute; // 这次按键表面已经处理了，系统随后补来的 WM_CHAR 不要再当打字
static void surface_key(WPARAM w, LPARAM l) {
  g_surf_mute = false;
  if (w == VK_PROCESSKEY) return; // 输入法在用
  char kb[16], text[2] = {0, 0};
  const char *kn = win_vk_name(w, kb);
  uint32_t mods = win_mods();
  if (GetKeyState(VK_RMENU) < 0 && (mods & KMOD_CTRL)) mods &= ~(uint32_t)(KMOD_CTRL | KMOD_ALT | KMOD_PRIMARY); // 欧洲键盘的 AltGr 报成 Ctrl+Alt，其实是在打字
  UINT ch = MapVirtualKeyW((UINT)w, MAPVK_VK_TO_CHAR) & 0x7fffffff;
  if (ch >= 0x20 && ch != 0x7f && !(mods & KMOD_CTRL)) text[0] = ch < 0x7f ? (char)ch : '?'; // 只用来说明"这是打字"，真正的字由 WM_CHAR 给
  if (!kn && !text[0]) return;
  KKey k = {kn ? kn : "", text, mods, (l & (1 << 30)) != 0, false};
  g_surf_mute = core_surface_key(&k) != SURF_KEY_TEXT;
  relayout();
}
static void surface_ime_place(HWND h) { // 候选窗跟着终端光标走
  float r[4];
  HIMC c = core_surface_caret(r) ? ImmGetContext(h) : nullptr;
  if (!c) return;
  POINT at = {(LONG)(r[0] * g_scale), (LONG)((r[1] - g_scroll) * g_scale)};
  CANDIDATEFORM cf = {0, CFS_EXCLUDE, at, {at.x, at.y, at.x + (LONG)(r[2] * g_scale), at.y + (LONG)(r[3] * g_scale)}};
  ImmSetCandidateWindow(c, &cf);
  COMPOSITIONFORM pf = {CFS_POINT, at, {0, 0, 0, 0}};
  ImmSetCompositionWindow(c, &pf);
  ImmReleaseContext(h, c);
}
// 开着云母/亚克力时客户区按预乘 Alpha 交给 DWM，而 RichEdit 走 GDI 画出来的像素 Alpha 全是 0，
// 会把底下材质叠进输入框（深色泛白，浅色黑字直接隐身）；画完把 Alpha 刷回 255，RGB 一位不动
static bool ensure_ed_buf(int w, int h) {
  if (g_ed_dc && w <= g_ed_w && h <= g_ed_h) return true;
  int nw = hi(g_ed_w, hi(w, 64)), nh = hi(g_ed_h, hi(h, 32));
  if (g_ed_dc) {
    if (g_ed_old) SelectObject(g_ed_dc, g_ed_old);
    DeleteDC(g_ed_dc);
  }
  if (g_ed_bm) DeleteObject(g_ed_bm);
  g_ed_dc = nullptr; g_ed_bm = nullptr; g_ed_old = nullptr; g_ed_px = nullptr; g_ed_w = g_ed_h = 0;
  BITMAPINFO bi;
  memset(&bi, 0, sizeof bi);
  bi.bmiHeader.biSize = sizeof bi.bmiHeader;
  bi.bmiHeader.biWidth = nw;
  bi.bmiHeader.biHeight = -nh;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  g_ed_dc = CreateCompatibleDC(nullptr);
  g_ed_bm = g_ed_dc ? CreateDIBSection(g_ed_dc, &bi, DIB_RGB_COLORS, (void **)&g_ed_px, nullptr, 0) : nullptr;
  if (!g_ed_bm) {
    if (g_ed_dc) DeleteDC(g_ed_dc);
    g_ed_dc = nullptr;
    return false;
  }
  g_ed_old = SelectObject(g_ed_dc, g_ed_bm);
  g_ed_w = nw;
  g_ed_h = nh;
  return true;
}
static void opaque_edit(HWND h) {
  if (g_backdrop == WIN_BACKDROP_NONE || !IsWindowVisible(h)) return;
  RECT rc;
  GetClientRect(h, &rc);
  int ew = rc.right, eh = rc.bottom;
  if (ew <= 0 || eh <= 0 || !ensure_ed_buf(ew, eh)) return;
  HDC dc = GetDC(h);
  if (!dc) return;
  GdiFlush();
  if (BitBlt(g_ed_dc, 0, 0, ew, eh, dc, 0, 0, SRCCOPY)) {
    GdiFlush();
    for (int y = 0; y < eh; y++) {
      uint32_t *row = g_ed_px + (size_t)y * g_ed_w;
      for (int x = 0; x < ew; x++) row[x] |= 0xff000000u;
    }
    BitBlt(dc, 0, 0, ew, eh, g_ed_dc, 0, 0, SRCCOPY);
  }
  ReleaseDC(h, dc);
}
static WNDPROC g_edit_proc;
static bool g_swallow_char;
static LRESULT CALLBACK edit_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  uint32_t win = win_at(GetParent(h));
  if (win == KWIN_NONE) return CallWindowProcW(g_edit_proc, h, m, w, l);
  WinScope here(win, m);
  switch (m) {
  case WM_IME_STARTCOMPOSITION:
    g_comp = true;
    if (g_field && g_nodes[g_field].hlen) InvalidateRect(h, nullptr, FALSE);
    break;
  case WM_IME_ENDCOMPOSITION: { // 有的输入法先插字再结束，有的反过来；两边都会走到 field_changed
    LRESULT r = CallWindowProcW(g_edit_proc, h, m, w, l);
    g_comp = false;
    field_changed();
    if (g_field_veiled) flush_damage();
    if (g_field && g_nodes[g_field].hlen) InvalidateRect(h, nullptr, FALSE);
    opaque_edit(h);
    return r;
  }
  case WM_KEYDOWN: {
    g_swallow_char = false;
    char kb[16];
    const char *kn = win_vk_name(w, kb);
    uint32_t mods = win_mods();
    if (kn && core_key(kn, mods)) {
      g_swallow_char = true;
      relayout();
      return 0;
    }
    if (w == VK_RETURN && h != g_edit_multi) return 0;
    break;
  }
  case WM_CHAR:
    if (g_swallow_char) { g_swallow_char = false; return 0; }
    if (w == '\t' || w == 27) return 0;
    if ((w == '\r' || w == '\n') && h != g_edit_multi) return 0; // 单行框收到回车会响一声；多行框放行换行
    break;
  case WM_PAINT: {
    LRESULT r = CallWindowProcW(g_edit_proc, h, m, w, l);
    if (g_field && h == g_edit && g_nodes[g_field].hlen && !GetWindowTextLengthW(h) && !plat_edit_composing()) {
      Node *fn = &g_nodes[g_field];
      const KStyle *s = style_of(fn);
      uint32_t bg = edit_bg(g_field), fg = s->fg, a = ((fg & 255u) * 115u) / 255u;
      uint32_t mr = ((fg >> 24) * a + (bg >> 24) * (255u - a)) / 255u;
      uint32_t mg = (((fg >> 16) & 255u) * a + ((bg >> 16) & 255u) * (255u - a)) / 255u;
      uint32_t mb = (((fg >> 8) & 255u) * a + ((bg >> 8) & 255u) * (255u - a)) / 255u;
      HDC dc = GetDC(h);
      RECT rc;
      GetClientRect(h, &rc);
      HGDIOBJ oldf = SelectObject(dc, g_edit_font);
      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, RGB(mr, mg, mb));
      Wide ph(fn->hint, fn->hlen);
      UINT fmt = is_multi_input(fn) ? (DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX) : (DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
      DrawTextW(dc, ph.s, ph.n, &rc, fmt);
      SelectObject(dc, oldf);
      ReleaseDC(h, dc);
    }
    opaque_edit(h);
    return r;
  }
  case WM_MOUSEWHEEL: return SendMessageW(g_win, m, w, l);
  }
  LRESULT r = CallWindowProcW(g_edit_proc, h, m, w, l);
  if (g_backdrop != WIN_BACKDROP_NONE && (m == 0x0118 || m == WM_TIMER || m == WM_KEYDOWN || m == WM_KEYUP || m == WM_CHAR || m == WM_IME_COMPOSITION || m == WM_SETFOCUS || m == WM_KILLFOCUS || m == WM_LBUTTONDOWN || m == WM_LBUTTONDBLCLK || m == WM_LBUTTONUP || (m == WM_MOUSEMOVE && (w & MK_LBUTTON)) || m == WM_PASTE || m == WM_CUT || m == WM_CLEAR || m == WM_UNDO || m == EM_SETSEL || m == EM_EXSETSEL || m == EM_REPLACESEL))
    opaque_edit(h);
  return r;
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
// 分段的颜色每次画的时候现套、画完就摘：画刷只能用在建它的那块画布上，而同一份布局既画到窗口也画到截图用的 DC，
// 留在布局里换块画布就报 D2DERR_WRONG_RESOURCE_DOMAIN；动画里不透明度每帧也都在变
static void draw_text(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *b, const Node *n, IDWriteTextLayout *l, float x, float y, float w, float h, uint32_t fg, float al) {
  const Cache *cc = (const Cache *)n->view;
  uint32_t u16_lim = cc ? cc->u16_len : 0xffffffffu;
  uint32_t sel_lo = 0, sel_hi = 0;
  bool has_sel = n->kind == K_TEXT && core_selection_range((uint32_t)(n - g_nodes), &sel_lo, &sel_hi);
  float bg_max_x = x + w;
  if ((n->nspan || has_sel) && cc && cc->dots_w > 0.f) {
    DWRITE_LINE_METRICS lm = DWRITE_LINE_METRICS();
    UINT32 nline = 0;
    if (SUCCEEDED(l->GetLineMetrics(&lm, 1, &nline)) && nline == 1 && lm.isTrimmed) {
      DWRITE_TEXT_METRICS tm = DWRITE_TEXT_METRICS();
      if (SUCCEEDED(l->GetMetrics(&tm))) bg_max_x = lo(bg_max_x, x + tm.left + tm.width - cc->dots_w);
    }
  }
  DWRITE_HIT_TEST_METRICS few[8], *m = few;
  UINT32 cap = 8, cnt = 0;
  for (Spans it(n, u16_lim); it.next();) { // 底色先铺。折成几行就返回几块
    uint32_t bg;
    core_span_resolve(n, it.sp, nullptr, &bg, nullptr, nullptr);
    if (!((bg = fade(bg, al)) & 255)) continue;
    HRESULT hr = l->HitTestTextRange(it.r.startPosition, it.r.length, x, y, m, cap, &cnt);
    if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)) {
      if (m != few) free(m);
      m = (DWRITE_HIT_TEST_METRICS *)malloc((cap = cnt) * sizeof *m);
      hr = l->HitTestTextRange(it.r.startPosition, it.r.length, x, y, m, cap, &cnt);
    }
    for (UINT32 k = 0; SUCCEEDED(hr) && k < cnt; k++) {
      if (m[k].isTrimmed || !m[k].isText) continue; // 被省略号代替的部分与省略号内联对象本身都不铺底色
      D2D1_RECT_F r = D2D1::RectF(m[k].left, m[k].top, lo(m[k].left + m[k].width, bg_max_x), lo(m[k].top + m[k].height, y + h));
      if (r.right > r.left && r.bottom > r.top) fill(rt, b, r, 2, bg, 0, 0);
    }
  }
  if (has_sel) { // 选区高亮：盖在富文本分段底色之上、字形之下，并在单行省略号前截断
    uint32_t u0 = lo(core_u8_advance_u16(n->text, n->len, 0, sel_lo), u16_lim);
    uint32_t u1 = lo(u0 + core_u8_advance_u16(n->text, n->len, sel_lo, sel_hi), u16_lim);
    uint32_t sbg = fade(KSEL_BG, al);
    if (u1 > u0 && (sbg & 255)) {
      HRESULT hr = l->HitTestTextRange(u0, u1 - u0, x, y, m, cap, &cnt);
      if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)) {
        if (m != few) free(m);
        m = (DWRITE_HIT_TEST_METRICS *)malloc((cap = cnt) * sizeof *m);
        hr = l->HitTestTextRange(u0, u1 - u0, x, y, m, cap, &cnt);
      }
      for (UINT32 k = 0; SUCCEEDED(hr) && k < cnt; k++) {
        if (m[k].isTrimmed || !m[k].isText) continue;
        D2D1_RECT_F r = D2D1::RectF(m[k].left, m[k].top, lo(m[k].left + m[k].width, bg_max_x), lo(m[k].top + m[k].height, y + h));
        if (r.right > r.left && r.bottom > r.top) fill(rt, b, r, 2, sbg, 0, 0);
      }
    }
  }
  if (m != few) free(m);
  struct { uint32_t c; ID2D1SolidColorBrush *b; } pen[8] = {}; // 一段代码几百个分段，颜色也就几种，同色的共用一支
  uint32_t turn = 0;
  DWRITE_TEXT_RANGE dyed = {0, 0};
  for (Spans it(n, u16_lim); it.next();) {
    if (!(it.sp->mask & KSPAN_FG)) continue;
    uint32_t c, k = 0;
    core_span_resolve(n, it.sp, &c, nullptr, nullptr, nullptr);
    c = fade(c, al);
    while (k < 8 && pen[k].b && pen[k].c != c) k++;
    if (k == 8) drop(pen[k = turn++ & 7].b); // 布局自己还握着一份引用，这里放手不影响已经套上的
    if (!pen[k].b) {
      D2D1_COLOR_F v = color(pen[k].c = c);
      if (FAILED(rt->CreateSolidColorBrush(&v, nullptr, &pen[k].b))) {
        pen[k].b = nullptr;
        continue;
      }
    }
    l->SetDrawingEffect(pen[k].b, it.r);
    dyed.length = it.r.startPosition + it.r.length;
  }
  rt->DrawTextLayout(D2D1::Point2F(x, y), l, ink(b, fg), (D2D1_DRAW_TEXT_OPTIONS)(D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT));
  if (dyed.length) l->SetDrawingEffect(nullptr, dyed);
  for (auto &p : pen) drop(p.b);
}
// ---------- 画笔。画什么由 core/paint.c 决定 ----------
struct Pen {
  ID2D1RenderTarget *rt;
  ID2D1SolidColorBrush *b;
  uint32_t top;
  D2D1_MATRIX_3X2_F was[KPAINT_MAX_PUSH]; // Direct2D 不管变换的保存和恢复，自己记着
};
// ---------- 自绘表面的画笔 ----------
void plat_surface_fill(void *g, float x, float y, float w, float h, uint32_t rgba) {
  Pen *p = (Pen *)g;
  if (rgba & 255) fill(p->rt, p->b, D2D1::RectF(x, y, x + w, y + h), 0, rgba, 0, 0);
}
#ifdef KUAW_WITH_EXT
static char g_surf_family_u8[128];
static wchar_t g_surf_family_w[64];
static uint32_t g_surf_font_gen = 1;
void plat_surface_set_font(const char *family) {
  const char *f = family ? family : "";
  if (!strncmp(g_surf_family_u8, f, sizeof g_surf_family_u8 - 1) && strlen(f) < sizeof g_surf_family_u8) return;
  snprintf(g_surf_family_u8, sizeof g_surf_family_u8, "%s", f);
  g_surf_family_w[0] = 0;
  if (g_surf_family_u8[0]) {
    IDWriteFontCollection *col = nullptr;
    if (g_dw) g_dw->GetSystemFontCollection(&col, FALSE);
    const char *p = g_surf_family_u8;
    while (*p) {
      while (*p == ' ' || *p == '\t' || *p == '"' || *p == '\'' || *p == ',') p++;
      const char *st = p;
      while (*p && *p != ',') p++;
      const char *ed = p;
      while (ed > st && (ed[-1] == ' ' || ed[-1] == '\t' || ed[-1] == '"' || ed[-1] == '\'')) ed--;
      if (ed > st) {
        Wide cand(st, (uint32_t)(ed - st));
        UINT32 idx = 0;
        BOOL exists = FALSE;
        if (cand.n > 0 && cand.n < 63 && (!col || (SUCCEEDED(col->FindFamilyName(cand.s, &idx, &exists)) && exists))) {
          memcpy(g_surf_family_w, cand.s, (size_t)(cand.n + 1) * sizeof(wchar_t));
          break;
        }
      }
    }
    drop(col);
  }
  g_surf_font_gen++;
}
static IDWriteTextLayout *make_surf_layout(const char *s, uint32_t n, float size, bool bold) {
  static IDWriteTextFormat *fmt[2][128];
  static uint32_t fmt_gen;
  if (!g_surf_family_w[0]) return make_layout(s, n, size, bold, true, 1e4f, 1e4f, false);
  if (fmt_gen != g_surf_font_gen) {
    for (int b = 0; b < 2; b++)
      for (int k = 0; k < 128; k++) drop(fmt[b][k]);
    fmt_gen = g_surf_font_gen;
  }
  int i = lo(127, hi(1, (int)size));
  if (!fmt[bold][i] && g_dw)
    g_dw->CreateTextFormat(g_surf_family_w, nullptr, bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, (float)i, L"zh-cn", &fmt[bold][i]);
  if (!fmt[bold][i]) return make_layout(s, n, size, bold, true, 1e4f, 1e4f, false);
  Wide t(s, n);
  IDWriteTextLayout *l = nullptr;
  if (FAILED(g_dw->CreateTextLayout(t.s, t.n, fmt[bold][i], 1e4f, 1e4f, &l))) return nullptr;
  l->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  return l;
}
void plat_surface_blit(void *g, float x, float y, float w, float h, const uint32_t *argb_premul, uint32_t px_w, uint32_t px_h, uint32_t stride_px, float alpha) {
  if (!g || !argb_premul || !px_w || !px_h || px_w > 16384u || px_h > 16384u || stride_px > 65536u || w <= 0.f || h <= 0.f || alpha <= 0.f) return;
  ID2D1RenderTarget *rt = ((Pen *)g)->rt;
  uint32_t pitch = (stride_px >= px_w ? stride_px : px_w) * 4u;
  D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
  ID2D1Bitmap *bmp = nullptr;
  if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(px_w, px_h), argb_premul, pitch, &props, &bmp)) && bmp) {
    D2D1_RECT_F dr = D2D1::RectF(x, y, x + w, y + h);
    rt->DrawBitmap(bmp, &dr, alpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, nullptr);
  }
  drop(bmp);
}
#endif
struct SurfFont { float size, adv, h, base; }; // 等宽字体自己的字宽、行高、基线
static const SurfFont &surf_font(float size) {
  static SurfFont f; // 同一字号只量一次，否则每画一段字都要多建一个排版对象
#ifdef KUAW_WITH_EXT
  static uint32_t f_gen;
  if (f_gen != g_surf_font_gen) { f.size = 0; f_gen = g_surf_font_gen; }
#endif
  if (f.size == size) return f;
  DWRITE_TEXT_METRICS m = DWRITE_TEXT_METRICS();
  DWRITE_LINE_METRICS lm = DWRITE_LINE_METRICS();
  UINT32 nl = 0;
#ifdef KUAW_WITH_EXT
  IDWriteTextLayout *l = make_surf_layout("M", 1, size, false);
#else
  IDWriteTextLayout *l = make_layout("M", 1, size, false, true, 1e4f, 1e4f, false);
#endif
  if (!l) return f;
  l->GetMetrics(&m);
  l->GetLineMetrics(&lm, 1, &nl);
  drop(l);
  f = {size, m.widthIncludingTrailingWhitespace, m.height, lm.baseline};
  return f;
}
void plat_surface_cell(float size, float *w, float *h) {
  float k = g_scale > 0 ? g_scale : 1;
  const SurfFont &f = surf_font(size);
  *w = roundf(f.adv * k) / k; // 对齐到物理像素，否则每列的字清晰度不一样
  *h = ceilf(f.h);
}
void plat_surface_text(void *g, float x, float y, const char *s, uint32_t n, float cell_w, float size, uint32_t flags, uint32_t rgba) {
  Pen *p = (Pen *)g;
  const SurfFont &sf = surf_font(size);
  float right = x, base = sf.base, col = 0, gap = cell_w > 0 ? cell_w - sf.adv : 0;
  for (uint32_t i = 0; i < n;) {
    uint32_t from = i, cols = 1;
    if (cell_w <= 0) i = n;
    else if ((uint8_t)s[i] < 0x80) { // 英文数字整段排，字宽和格宽的零头用字距补上
      while (i < n && (uint8_t)s[i] < 0x80) i++;
      cols = i - from;
    } else { // 其他字可能来自后备字体，宽度说不准，逐个钉在自己的格子里
      for (i++; i < n && ((uint8_t)s[i] & 0xC0) == 0x80;) i++;
    }
#ifdef KUAW_WITH_EXT
    IDWriteTextLayout *l = make_surf_layout(s + from, i - from, size, (flags & SURF_BOLD) != 0);
#else
    IDWriteTextLayout *l = make_layout(s + from, i - from, size, (flags & SURF_BOLD) != 0, true, 1e4f, 1e4f, false);
#endif
    if (!l) return;
    DWRITE_TEXT_RANGE all = {0, 0xffffffffu};
    if (flags & SURF_ITALIC) l->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, all);
    if (sf.h > 0) l->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, sf.h, sf.base); // 后备字体（中文、emoji）的上沿不一样高，不定死基线的话中文会比英文低几像素
    IDWriteTextLayout1 *l1 = nullptr;
    if (cols > 1 && fabsf(gap) > .001f && SUCCEEDED(l->QueryInterface(__uuidof(IDWriteTextLayout1), (void **)&l1))) l1->SetCharacterSpacing(0, gap, 0, all);
    drop(l1);
    p->rt->DrawTextLayout(D2D1::Point2F(x + col * cell_w, y), l, ink(p->b, rgba), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    if (cell_w <= 0) {
      DWRITE_TEXT_METRICS tm = DWRITE_TEXT_METRICS();
      l->GetMetrics(&tm);
      right = x + tm.widthIncludingTrailingWhitespace;
    }
    drop(l);
    col += (float)cols;
  }
  if (cell_w > 0) right = x + col * cell_w;
  if (flags & SURF_UNDERLINE) plat_surface_fill(g, x, y + base + 2, right - x, 1, rgba);
  if (flags & SURF_STRIKE) plat_surface_fill(g, x, y + base - size * .3f, right - x, 1, rgba);
}
void plat_frame(void) {
  if (g_win) relayout();
}

static void pen_box(void *g, const KBox *b) {
  Pen *p = (Pen *)g;
  fill(p->rt, p->b, D2D1::RectF(b->x, b->y, b->x + b->w, b->y + b->h), b->rad, b->bg, b->bw, b->line);
}
static void pen_text(void *g, uint32_t id, const float in[4], const char *, uint32_t, uint32_t fg, int, float al) { // 排版结果按节点缓存，内容和对齐缓存里都有
  Pen *p = (Pen *)g;
  Node *n = &g_nodes[id];
  bool hint;
  if (IDWriteTextLayout *l = cached(n, in[2], in[3], &hint)) draw_text(p->rt, p->b, n, l, in[0], in[1], in[2], in[3], fg, al);
}
static void pen_move(Pen *p, const D2D1_MATRIX_3X2_F &m) { // 记下现在的变换，再套上一层
  D2D1_MATRIX_3X2_F *was = &p->was[p->top++];
  p->rt->GetTransform(was);
  D2D1_MATRIX_3X2_F now = *D2D1::Matrix3x2F::ReinterpretBaseType(&m) * *D2D1::Matrix3x2F::ReinterpretBaseType(was);
  p->rt->SetTransform(&now);
}
static void pen_svg(void *g, uint32_t id, float ox, float oy, float k, float lw, uint32_t rgba) {
  Pen *p = (Pen *)g;
  Node *n = &g_nodes[id];
  ID2D1PathGeometry *geo = k > 0 ? svg_geom(n) : nullptr;
  if (!geo) return;
  pen_move(p, D2D1::Matrix3x2F::Scale(k, k) * D2D1::Matrix3x2F::Translation(ox, oy));
  if (n->svg->mode & SVG_FILL) p->rt->FillGeometry(geo, ink(p->b, rgba));
  if (n->svg->mode & SVG_STROKE) p->rt->DrawGeometry(geo, ink(p->b, rgba), lw / k, g_svg_stroke); // 线宽也会跟着放大，先除回去
  p->rt->SetTransform(&p->was[--p->top]);
}
static void pen_path(void *g, const SvgCmd *cmd, uint32_t n, uint32_t rgba) {
  Pen *p = (Pen *)g;
  ID2D1PathGeometry *geo = path_geom(cmd, n, true);
  if (geo) p->rt->FillGeometry(geo, ink(p->b, rgba));
  drop(geo);
}
static void pen_image(void *g, uint32_t id, const float in[4], float rad, float al) {
  ID2D1RenderTarget *rt = ((Pen *)g)->rt;
  Node *n = &g_nodes[id];
  float iw = 0.f, ih = 0.f, dst[4];
  ID2D1Bitmap *bmp = wic_bitmap(rt, n, &iw, &ih);
  if (!bmp || iw <= 0.f || ih <= 0.f) return;
  core_image_fit_rect(n->img->fit, in[2], in[3], iw, ih, dst);
  D2D1_RECT_F dr = D2D1::RectF(in[0] + dst[0], in[1] + dst[1], in[0] + dst[0] + dst[2], in[1] + dst[1] + dst[3]);
  D2D1_RECT_F cr = D2D1::RectF(in[0], in[1], in[0] + in[2], in[1] + in[3]);
  if (rad > 0.f) {
    D2D1_ROUNDED_RECT rr = {cr, rad, rad};
    ID2D1RoundedRectangleGeometry *rg = nullptr;
    ID2D1Layer *ly = nullptr;
    if (SUCCEEDED(g_d2d->CreateRoundedRectangleGeometry(&rr, &rg)) && rg && SUCCEEDED(rt->CreateLayer(nullptr, &ly)) && ly) {
      D2D1_LAYER_PARAMETERS lp = D2D1::LayerParameters(cr, rg);
      rt->PushLayer(&lp, ly);
      rt->DrawBitmap(bmp, &dr, al, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, nullptr);
      rt->PopLayer();
    }
    drop(ly);
    drop(rg);
    return;
  }
  bool cover = n->img->fit == IMG_FIT_COVER;
  if (cover) rt->PushAxisAlignedClip(&cr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  rt->DrawBitmap(bmp, &dr, al, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, nullptr);
  if (cover) rt->PopAxisAlignedClip();
}
static void pen_clip(void *g, const float r[4], float scroll, bool scroller) {
  Pen *p = (Pen *)g;
  D2D1_RECT_F c = D2D1::RectF(r[0], r[1], r[0] + r[2], r[1] + r[3]);
  p->rt->PushAxisAlignedClip(&c, scroller ? D2D1_ANTIALIAS_MODE_ALIASED : D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  pen_move(p, D2D1::Matrix3x2F::Translation(0, -roundf(scroll * g_scale) / g_scale)); // 滚动量对齐到物理像素，不然字会糊
}
static void pen_unclip(void *g) {
  Pen *p = (Pen *)g;
  p->rt->SetTransform(&p->was[--p->top]);
  p->rt->PopAxisAlignedClip();
}
static void pen_xform(void *g, const float m[5], float rot) {
  pen_move((Pen *)g, D2D1::Matrix3x2F::Translation(-m[0], -m[1]) * D2D1::Matrix3x2F::Scale(m[4], m[4]) *
                       D2D1::Matrix3x2F::Rotation(rot * 57.2957795f, D2D1::Point2F(0.f, 0.f)) * D2D1::Matrix3x2F::Translation(m[0] + m[2], m[1] + m[3]));
}
static void pen_unxform(void *g, float) {
  Pen *p = (Pen *)g;
  p->rt->SetTransform(&p->was[--p->top]);
}
static void paint_region(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *b, float ox, float oy, float rx0, float ry0, float rx1, float ry1, uint32_t editing, bool glass) {
  float w, h;
  client(&w, &h);
  float sc = roundf(g_scroll * g_scale) / g_scale, all = g_nodes[g_kw->root].h;
  D2D1_COLOR_F back = color(glass ? 0 : core_page_bg());
  rt->SetTextAntialiasMode(glass ? D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE : D2D1_TEXT_ANTIALIAS_MODE_DEFAULT); // ClearType 要求底下不透明，否则字边缘是花的
  rt->Clear(&back);
  D2D1_MATRIX_3X2_F m = D2D1::Matrix3x2F::Translation(-ox, -oy - sc);
  rt->SetTransform(&m);
  static const KPaintOps ops = {pen_box, pen_text, pen_svg, pen_image, pen_path, pen_clip, pen_unclip, pen_xform, pen_unxform, false};
  const float seen[4] = {rx0, ry0 + sc, rx1, ry1 + sc};
  Pen pen;
  pen.rt = rt, pen.b = b, pen.top = 0;
  core_paint(&ops, &pen, seen, editing);
  if (all <= h + 1) {
    m = D2D1::Matrix3x2F::Identity();
    rt->SetTransform(&m);
    return;
  }
  m = D2D1::Matrix3x2F::Translation(-ox, -oy);
  rt->SetTransform(&m);
  float th = hi(24.f, h * h / all), ty = (h - th) * sc / (all - h);
  if (rx1 > w - 9.f && ry1 > ty - 2.f && ry0 < ty + th + 2.f)
    fill(rt, b, D2D1::RectF(w - 7, ty, w - 3, ty + th), 2, 0x80808080, 0, 0);
  m = D2D1::Matrix3x2F::Identity();
  rt->SetTransform(&m);
}
static void paint_all(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *b, uint32_t editing, bool glass) {
  float w, h;
  client(&w, &h);
  paint_region(rt, b, 0.f, 0.f, 0.f, 0.f, w, h, editing, glass);
}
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
    paint_all(rt, b, editing, false); // 自检截图：没有系统合成器在后面，一律按不透明画
    ok = SUCCEEDED(rt->EndDraw());
  }
  for (uint32_t i = 1; i < g_cap; i++) {
    Cache *cc = g_nodes[i].used ? (Cache *)g_nodes[i].view : nullptr;
    if (cc && cc->bmp_rt == rt) { drop(cc->bmp); cc->bmp_rt = nullptr; cc->img_rev = 0; }
  }
  drop(b);
  drop(rt);
  return ok;
}
static void drop_buf(WinState *m) {
  if (m->buf_dc) {
    if (m->buf_old) SelectObject(m->buf_dc, m->buf_old);
    DeleteDC(m->buf_dc);
  }
  if (m->buf_bm) DeleteObject(m->buf_bm);
  m->buf_dc = nullptr;
  m->buf_bm = nullptr;
  m->buf_old = nullptr;
  m->buf_px = nullptr;
  m->buf_w = m->buf_h = 0;
  m->buf_fresh = true;
}
static bool ensure_buf(int w, int h) {
  if (g_buf_dc && g_buf_w == w && g_buf_h == h) return true;
  drop_buf(cur_ws());
  BITMAPINFO bi;
  memset(&bi, 0, sizeof bi);
  bi.bmiHeader.biSize = sizeof bi.bmiHeader;
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = -h;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  g_buf_dc = CreateCompatibleDC(nullptr);
  g_buf_bm = g_buf_dc ? CreateDIBSection(g_buf_dc, &bi, DIB_RGB_COLORS, (void **)&g_buf_px, nullptr, 0) : nullptr;
  if (!g_buf_bm) {
    drop_buf(cur_ws());
    return false;
  }
  g_buf_old = SelectObject(g_buf_dc, g_buf_bm);
  g_buf_w = w;
  g_buf_h = h;
  g_buf_fresh = true;
  return true;
}
static void drop_rt(int slot) {
  for (uint32_t i = 1; g_rts[slot] && i < g_cap; i++) {
    Cache *cc = g_nodes[i].used ? (Cache *)g_nodes[i].view : nullptr;
    if (cc && cc->bmp_rt == g_rts[slot]) { drop(cc->bmp); cc->bmp_rt = nullptr; cc->img_rev = 0; }
  }
  drop(g_brushes[slot]);
  drop(g_rts[slot]);
}
static void drop_target() { // 别的窗口也在用同一张的话，下次画的时候会重建；它们已经画好的内容在各自的内存位图里，不受影响
  drop_rt(RT_SLOT);
  g_buf_fresh = true;
}
static void render_failed(HDC out_dc, HRESULT hr) { // Direct2D 用不了时说清楚，不能给用户一个黑窗口
  if (g_hr != hr) fprintf(stderr, "Direct2D 绘制失败: %08lx\n", (unsigned long)hr);
  g_hr = hr;
  wchar_t t[96];
  int n = swprintf(t, 96, L"无法绘制界面：Direct2D 错误 %08lX", (unsigned long)hr);
  RECT r;
  GetClientRect(g_win, &r);
  FillRect(out_dc, &r, (HBRUSH)(COLOR_WINDOW + 1));
  TextOutW(out_dc, 16, r.bottom / 2, t, n);
}
static RECT snap_dirty_rect(RECT rc, float scale, LONG max_w, LONG max_h) {
  // 向外对齐 4 DIP 网格：100%/125%/150%/175%/200%/250%/300% 下物理像素均为精确整数，子矩形平移零浮点尾数误差
  float s = scale > 0.f ? scale : 1.f;
  float lx0 = floorf((rc.left / s) * 0.25f) * 4.f;
  float ly0 = floorf((rc.top / s) * 0.25f) * 4.f;
  float lx1 = ceilf((rc.right / s) * 0.25f) * 4.f;
  float ly1 = ceilf((rc.bottom / s) * 0.25f) * 4.f;
  RECT out = {
    hi(0L, (LONG)lroundf(lx0 * s)),
    hi(0L, (LONG)lroundf(ly0 * s)),
    lo(max_w, (LONG)lroundf(lx1 * s)),
    lo(max_h, (LONG)lroundf(ly1 * s)),
  };
  return out;
}
// 用 ID2D1DCRenderTarget + 32 位预乘 DIB 双缓冲：ID2D1HwndRenderTarget 一是不支持 PREMULTIPLIED 透明通道（云母材质透不出来），
// 二是在多显卡 + 虚拟显示器（IddCx）上跨适配器呈现会整窗泛白；按脏子矩形 BindDC + BitBlt 既避免整窗过度绘制，又零像素残影
static void render(HDC out_dc, const RECT *dirty, int ndirty) {
  RECT r;
  GetClientRect(g_win, &r);
  if (r.right <= 0 || r.bottom <= 0 || !ensure_buf(r.right, r.bottom)) return;
  uint64_t t = kuaw_now();
  KDamage rem;
  if (core_take_damage(r.right / g_scale, r.bottom / g_scale, &rem)) g_buf_fresh = true;
  if (!g_rt) {
    D2D1_COLOR_F c = color(255);
    bool glass = RT_SLOT != 0;
    D2D1_RENDER_TARGET_PROPERTIES p = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_DEFAULT,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, glass ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE));
    HRESULT hr = g_d2d->CreateDCRenderTarget(&p, &g_rt);
    if (FAILED(hr) && glass) {
      glass = false;
      p.pixelFormat.alphaMode = D2D1_ALPHA_MODE_IGNORE;
      hr = g_d2d->CreateDCRenderTarget(&p, &g_rt);
    }
    if (RT_SLOT) g_glass_ok = glass;
    if (SUCCEEDED(hr)) hr = g_rt->CreateSolidColorBrush(&c, nullptr, &g_brush);
    else g_rt = nullptr;
    if (FAILED(hr)) {
      drop_target();
      render_failed(out_dc, hr);
      return;
    }
    g_buf_fresh = true;
  }
  RECT boxes[8];
  int nbox = 0;
  if (!g_buf_fresh && dirty && ndirty > 0 && ndirty <= 8) {
    long long area = 0, full_area = (long long)r.right * (long long)r.bottom;
    for (int i = 0; i < ndirty; i++) {
      RECT rc = snap_dirty_rect(dirty[i], g_scale, r.right, r.bottom);
      if (rc.right <= rc.left || rc.bottom <= rc.top) continue;
      boxes[nbox++] = rc;
      area += (long long)(rc.right - rc.left) * (long long)(rc.bottom - rc.top);
    }
    if (!nbox || area >= full_area * 85 / 100) nbox = 0;
  }
  if (!nbox) {
    boxes[0] = r;
    nbox = 1;
  }
  g_rt->SetDpi(96 * g_scale, 96 * g_scale);
  HRESULT hr = S_OK;
  for (int i = 0; i < nbox && SUCCEEDED(hr); i++) {
    RECT rc = boxes[i];
    hr = g_rt->BindDC(g_buf_dc, &rc);
    if (SUCCEEDED(hr)) {
      float ox = rc.left / g_scale, oy = rc.top / g_scale;
      float rx1 = rc.right / g_scale, ry1 = rc.bottom / g_scale;
      g_rt->BeginDraw();
      paint_region(g_rt, g_brush, ox, oy, ox, oy, rx1, ry1, g_field, g_rt_glass);
      hr = g_rt->EndDraw();
    }
  }
  if (SUCCEEDED(hr)) {
    g_buf_fresh = false;
    for (int i = 0; i < nbox; i++) {
      const RECT &rc = boxes[i];
      BitBlt(out_dc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, g_buf_dc, rc.left, rc.top, SRCCOPY);
    }
    g_hr = hr;
    g_draws++;
  } else {
    drop_target();
    if (hr == (HRESULT)D2DERR_RECREATE_TARGET) InvalidateRect(g_win, nullptr, FALSE);
    else render_failed(out_dc, hr);
  }
  g_fi.draw_ms = (kuaw_now() - t) / 1e6;
}
static void flush_damage(void) {
  if (!g_win) return;
  float cw, ch;
  client(&cw, &ch);
  if (cw < 1.f || ch < 1.f) return;
  KDamage dmg;
  if (!core_take_damage(cw, ch, &dmg)) return;
  if (dmg.full) {
    g_buf_fresh = true;
    InvalidateRect(g_win, nullptr, FALSE);
    return;
  }
  RECT cli;
  GetClientRect(g_win, &cli);
  for (uint32_t i = 0; i < dmg.count; i++) {
    const float *d = dmg.rects[i];
    RECT rc = {
      hi(0L, (LONG)floorf(d[0] * g_scale)),
      hi(0L, (LONG)floorf((d[1] - g_scroll) * g_scale)),
      lo(cli.right, (LONG)ceilf((d[0] + d[2]) * g_scale)),
      lo(cli.bottom, (LONG)ceilf((d[1] + d[3] - g_scroll) * g_scale)),
    };
    if (rc.right > rc.left && rc.bottom > rc.top) InvalidateRect(g_win, &rc, FALSE);
  }
}
static void anim_clock();
static void flush_all() { // 在一个窗口里按下、移动，可能要重画另一个：清掉那边选中的文字、取消那边的悬停
  IN_WIN(core_win());
  EACH_WIN(i) flush_damage();
  anim_clock();
}
static void *dwm(const char *name) { return (void *)GetProcAddress(LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), name); } // 按需加载：老系统没有的函数和属性会失败，不影响别的
static bool dwm_set(DWORD attr, const void *v, DWORD n) {
  static auto set = (HRESULT(WINAPI *)(HWND, DWORD, LPCVOID, DWORD))dwm("DwmSetWindowAttribute");
  return set && SUCCEEDED(set(g_win, attr, v, n));
}
static void match_theme() { // 深色页面配深色标题栏
  WinState *m = cur_ws();
  uint32_t c = core_page_bg();
  BOOL dark = (c >> 24) * 3 + (c >> 16 & 255) * 6 + (c >> 8 & 255) < 1280;
  COLORREF bar = dark && !g_backdrop ? rgb(c) : 0xFFFFFFFF; // 开着毛玻璃时标题栏不能自己上色，会把材质盖住
  if (bar == m->bar && dark == m->dark) return;
  m->bar = bar;
  m->dark = dark;
  dwm_set(20, &dark, sizeof dark); // DWMWA_USE_IMMERSIVE_DARK_MODE：标题文字和按钮变浅色，材质也跟着变深
  dwm_set(35, &bar, sizeof bar);   // DWMWA_CAPTION_COLOR，Win11 起有
}
static bool set_backdrop(uint32_t kind) { // 返回 false = 这个系统没有（要 Windows 11 22H2）
  DWORD v = kind + 1; // DWMWA_SYSTEMBACKDROP_TYPE：1 无，2 云母，3 亚克力，4 标签页
  bool ok = dwm_set(38, &v, sizeof v);
  if (!ok) kind = WIN_BACKDROP_NONE;
  if (kind != g_backdrop) {
    static auto extend = (HRESULT(WINAPI *)(HWND, const int *))dwm("DwmExtendFrameIntoClientArea");
    int m[4] = {0, 0, 0, 0}; // MARGINS。全是 -1：材质铺满整个客户区，不只是标题栏
    if (kind) m[0] = m[1] = m[2] = m[3] = -1;
    if (extend) extend(g_win, m);
    if (!kind != !g_backdrop) drop_target(); // 画布要不要透明通道变了，下次画的时候重建
    g_backdrop = kind;
  }
  g_buf_fresh = true;
  match_theme();
  if (g_field && g_edit) InvalidateRect(g_edit, nullptr, FALSE);
  InvalidateRect(g_win, nullptr, FALSE);
  return ok;
}
static void relayout() {
  uint64_t t = kuaw_now();
  g_measured = 0;
  bool laid = false, any = false;
  IN_WIN(core_win());
  EACH_WIN(i) {
    if (!g_win) continue; // 正在建，尺寸还没定
    float w, h;
    client(&w, &h);
    if (w < 1 || h < 1) continue;
    any = true;
    if (core_layout(w, h)) laid = true;
    float prev_scroll = g_scroll;
    g_scroll = hi(0.f, lo(g_scroll, g_nodes[g_kw->root].h - h));
    if (fabsf(g_scroll - prev_scroll) > 0.01f) core_damage_all();
    field_sync();
    match_theme();
    flush_damage();
  }
  if (!any) return;
  g_fi.laid = laid;
  g_fi.measured = g_measured;
  g_fi.layout_ms = (kuaw_now() - t) / 1e6;
  anim_clock();
}
static void paint_now() { // 直接画，不等空闲：业务连着发帧时 WM_PAINT 会一直排不上
  IN_WIN(core_win());
  EACH_WIN(i) if (g_win) UpdateWindow(g_win);
}
// 按需 VSync 帧时钟线程：静止时阻塞在条件变量上（0% CPU、0 唤醒）；有动画/惯性滚动时优先对齐 DwmFlush 桌面合成器刷新率
//（120Hz / 144Hz / 165Hz / 240Hz），无 DWM 或远程无节流环境自动回退高精度 WaitableTimer（8ms）
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
static SRWLOCK g_vsync_mu = SRWLOCK_INIT;
static CONDITION_VARIABLE g_vsync_cv = CONDITION_VARIABLE_INIT;
static HANDLE g_vsync_thread;
static bool g_vsync_want, g_vsync_quit;
static volatile LONG g_vsync_queued, g_vsync_wakeups;
static void wait_hires_100ns(HANDLE timer, LONGLONG ns100) {
  if (timer) {
    LARGE_INTEGER due;
    due.QuadPart = -ns100;
    if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
      WaitForSingleObject(timer, 25);
      return;
    }
  }
  Sleep((DWORD)hi(1LL, ns100 / 10000));
}
static unsigned __stdcall vsync_worker(void *) {
  auto fn_flush = (HRESULT(WINAPI *)(void))dwm("DwmFlush");
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
  int fast_spins = 0;
  for (;;) {
    AcquireSRWLockExclusive(&g_vsync_mu);
    while (!g_vsync_want && !g_vsync_quit)
      SleepConditionVariableSRW(&g_vsync_cv, &g_vsync_mu, INFINITE, 0);
    bool quit = g_vsync_quit;
    ReleaseSRWLockExclusive(&g_vsync_mu);
    if (quit) break;
    uint64_t t0 = kuaw_now();
    bool flushed = fn_flush && SUCCEEDED(fn_flush());
    uint64_t dt = kuaw_now() - t0;
    if (!flushed) {
      wait_hires_100ns(timer, 80000);
      fast_spins = 0;
    } else if (dt < 1000000ull) {
      if (++fast_spins >= 2) wait_hires_100ns(timer, 80000);
    } else {
      fast_spins = 0;
    }
    AcquireSRWLockExclusive(&g_vsync_mu);
    bool active = g_vsync_want && !g_vsync_quit;
    ReleaseSRWLockExclusive(&g_vsync_mu);
    if (!active) continue;
    InterlockedIncrement(&g_vsync_wakeups);
    HWND w = g_main_ws.win;
    if (w && InterlockedCompareExchange(&g_vsync_queued, 1, 0) == 0)
      PostMessageW(w, WM_ANIM_TICK, 0, 0);
  }
  if (timer) CloseHandle(timer);
  return 0;
}
static void anim_clock() {
  bool want = !g_vsync_quit && g_main_ws.win != nullptr && (core_animating() || core_flinging());
  AcquireSRWLockExclusive(&g_vsync_mu);
  if (want && !g_vsync_thread && !g_vsync_quit)
    g_vsync_thread = (HANDLE)_beginthreadex(nullptr, 0, vsync_worker, nullptr, 0, nullptr);
  bool wake = want && !g_vsync_want;
  g_vsync_want = want;
  ReleaseSRWLockExclusive(&g_vsync_mu);
  if (wake) WakeConditionVariable(&g_vsync_cv);
}
static void stop_vsync_clock() {
  HANDLE th = nullptr;
  AcquireSRWLockExclusive(&g_vsync_mu);
  g_vsync_want = false;
  g_vsync_quit = true;
  th = g_vsync_thread;
  g_vsync_thread = nullptr;
  ReleaseSRWLockExclusive(&g_vsync_mu);
  WakeAllConditionVariable(&g_vsync_cv);
  if (th) {
    WaitForSingleObject(th, 500);
    CloseHandle(th);
  }
  InterlockedExchange(&g_vsync_queued, 0);
}
static void anim_step() {
  bool nl = false, more = core_anim_tick(kuaw_now(), &nl);
  nl |= core_flinging() && core_fling_tick(kuaw_now());
  if (nl || !more) relayout();
  else { // 只有合成通道在动：不用重排
    IN_WIN(core_win());
    EACH_WIN(i) {
      if (!g_win) continue;
      field_sync();
      flush_damage();
    }
  }
  paint_now();
  anim_clock();
}
static void set_scale(UINT dpi) {
  g_scale = dpi / 96.f;
  core_scale(g_scale);
}

// ---------- Windows UIA / MSAA IAccessible 无障碍桥接（零第三方库，系统 UIAutomationCore 自动映射为完整 UIA 树）----------
static BSTR bstr_utf8(const char *u) {
  if (!u || !u[0]) return SysAllocStringLen(L"", 0);
  Wide w(u, (uint32_t)strlen(u));
  return SysAllocStringLen(w.s, (UINT)w.n);
}
// 读屏软件随时会来问，那时当前窗口多半是别的；窗口关了它手里还可能留着旧对象
#define ACC_HERE IN_WIN(win); if (core_win() != win) return CO_E_OBJNOTCONNECTED
struct KuawAcc final : public IAccessible {
  LONG refs = 1;
  uint32_t win = core_win(); // 是第几个窗口的
  AxItem *items = nullptr;
  uint32_t count = 0, snap_frames = 0xffffffffu, snap_draws = 0xffffffffu, snap_field = 0xffffffffu;
  float snap_scroll = -1.f;
  void sync() {
    if (items && snap_frames == g_frames && snap_draws == g_draws && snap_field == g_field && snap_scroll == g_scroll) return;
    core_ax_free(items, count);
    items = nullptr;
    count = core_ax_collect(&items);
    snap_frames = g_frames;
    snap_draws = g_draws;
    snap_field = g_field;
    snap_scroll = g_scroll;
  }
  const AxItem *at(VARIANT v) {
    sync();
    return (v.vt == VT_I4 && v.lVal >= 1 && (uint32_t)v.lVal <= count) ? &items[v.lVal - 1] : nullptr;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDispatch) || IsEqualIID(riid, IID_IAccessible)) {
      *ppv = static_cast<IAccessible *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&refs); }
  ULONG STDMETHODCALLTYPE Release() override {
    LONG r = InterlockedDecrement(&refs);
    if (!r) {
      core_ax_free(items, count);
      free(this);
    }
    return (ULONG)r;
  }
  HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT *pct) override {
    if (!pct) return E_POINTER;
    *pct = 0;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo **pp) override {
    if (pp) *pp = nullptr;
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR *, UINT, LCID, DISPID *) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS *, VARIANT *, EXCEPINFO *, UINT *) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE get_accParent(IDispatch **pp) override {
    ACC_HERE;
    if (!pp) return E_POINTER;
    if (g_win) return AccessibleObjectFromWindow(g_win, (DWORD)OBJID_WINDOW, IID_IDispatch, (void **)pp);
    *pp = nullptr;
    return S_FALSE;
  }
  HRESULT STDMETHODCALLTYPE get_accChildCount(long *pc) override {
    ACC_HERE;
    if (!pc) return E_POINTER;
    sync();
    *pc = (long)count;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_accChild(VARIANT v, IDispatch **pp) override {
    ACC_HERE;
    if (!pp) return E_POINTER;
    *pp = nullptr;
    sync();
    return (v.vt == VT_I4 && v.lVal >= 0 && (uint32_t)v.lVal <= count) ? S_FALSE : E_INVALIDARG;
  }
  HRESULT STDMETHODCALLTYPE get_accName(VARIANT v, BSTR *ps) override {
    ACC_HERE;
    if (!ps) return E_POINTER;
    if (v.vt == VT_I4 && v.lVal == CHILDID_SELF) {
      wchar_t wt[256] = {0};
      int n = g_win ? GetWindowTextW(g_win, wt, 255) : 0;
      *ps = SysAllocStringLen(wt, (UINT)hi(0, n));
      return S_OK;
    }
    const AxItem *it = at(v);
    if (!it) { *ps = nullptr; return E_INVALIDARG; }
    *ps = bstr_utf8(it->label);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_accValue(VARIANT v, BSTR *ps) override {
    ACC_HERE;
    if (!ps) return E_POINTER;
    if (v.vt == VT_I4 && v.lVal == CHILDID_SELF) { *ps = nullptr; return S_FALSE; }
    const AxItem *it = at(v);
    if (!it) { *ps = nullptr; return E_INVALIDARG; }
    if (it->role == AX_INPUT || it->role == AX_SPLITTER) {
      *ps = bstr_utf8(it->value);
      return S_OK;
    }
    *ps = nullptr;
    return S_FALSE;
  }
  HRESULT STDMETHODCALLTYPE get_accDescription(VARIANT v, BSTR *ps) override {
    ACC_HERE;
    if (!ps) return E_POINTER;
    const AxItem *it = at(v);
    if (it && it->hint && it->hint[0]) {
      *ps = bstr_utf8(it->hint);
      return S_OK;
    }
    *ps = nullptr;
    return S_FALSE;
  }
  HRESULT STDMETHODCALLTYPE get_accRole(VARIANT v, VARIANT *pr) override {
    ACC_HERE;
    if (!pr) return E_POINTER;
    VariantInit(pr);
    if (v.vt == VT_I4 && v.lVal == CHILDID_SELF) {
      pr->vt = VT_I4;
      pr->lVal = ROLE_SYSTEM_CLIENT;
      return S_OK;
    }
    const AxItem *it = at(v);
    if (!it) return E_INVALIDARG;
    pr->vt = VT_I4;
    switch (it->role) {
    case AX_BUTTON: pr->lVal = ROLE_SYSTEM_PUSHBUTTON; break;
    case AX_INPUT: pr->lVal = ROLE_SYSTEM_TEXT; break;
    case AX_IMAGE: pr->lVal = ROLE_SYSTEM_GRAPHIC; break;
    case AX_SPLITTER: pr->lVal = ROLE_SYSTEM_SEPARATOR; break;
    default: pr->lVal = ROLE_SYSTEM_STATICTEXT; break;
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_accState(VARIANT v, VARIANT *ps) override {
    ACC_HERE;
    if (!ps) return E_POINTER;
    VariantInit(ps);
    if (v.vt == VT_I4 && v.lVal == CHILDID_SELF) {
      ps->vt = VT_I4;
      ps->lVal = 0;
      return S_OK;
    }
    const AxItem *it = at(v);
    if (!it) return E_INVALIDARG;
    LONG st = 0;
    if (it->role == AX_INPUT || it->role == AX_BUTTON) st |= STATE_SYSTEM_FOCUSABLE;
    if (it->focused) st |= STATE_SYSTEM_FOCUSED;
    if (it->pass) st |= STATE_SYSTEM_PROTECTED;
    if (it->role == AX_TEXT) st |= STATE_SYSTEM_READONLY;
    ps->vt = VT_I4;
    ps->lVal = st;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_accHelp(VARIANT, BSTR *ps) override { if (ps) *ps = nullptr; return S_FALSE; }
  HRESULT STDMETHODCALLTYPE get_accHelpTopic(BSTR *ps, VARIANT, long *id) override { if (ps) *ps = nullptr; if (id) *id = 0; return S_FALSE; }
  HRESULT STDMETHODCALLTYPE get_accKeyboardShortcut(VARIANT, BSTR *ps) override { if (ps) *ps = nullptr; return S_FALSE; }
  HRESULT STDMETHODCALLTYPE get_accFocus(VARIANT *pv) override {
    ACC_HERE;
    if (!pv) return E_POINTER;
    VariantInit(pv);
    sync();
    if (g_field) {
      for (uint32_t k = 0; k < count; k++) {
        if (items[k].id == g_field) {
          pv->vt = VT_I4;
          pv->lVal = (LONG)(k + 1);
          return S_OK;
        }
      }
    }
    if (GetFocus() == g_win) {
      pv->vt = VT_I4;
      pv->lVal = CHILDID_SELF;
      return S_OK;
    }
    return S_FALSE;
  }
  HRESULT STDMETHODCALLTYPE get_accSelection(VARIANT *pv) override { if (pv) VariantInit(pv); return S_FALSE; }
  HRESULT STDMETHODCALLTYPE get_accDefaultAction(VARIANT v, BSTR *ps) override {
    ACC_HERE;
    if (!ps) return E_POINTER;
    const AxItem *it = at(v);
    if (it && it->role == AX_BUTTON) { *ps = SysAllocString(L"Press"); return S_OK; }
    if (it && it->role == AX_INPUT) { *ps = SysAllocString(L"Activate"); return S_OK; }
    *ps = nullptr;
    return S_FALSE;
  }
  HRESULT STDMETHODCALLTYPE accSelect(long flags, VARIANT v) override {
    ACC_HERE;
    const AxItem *it = at(v);
    if (it && (flags & SELFLAG_TAKEFOCUS) && it->role == AX_INPUT) {
      enter(it->id, nullptr);
      flush_damage();
      return S_OK;
    }
    return S_FALSE;
  }
  HRESULT STDMETHODCALLTYPE accLocation(long *px, long *py, long *pw, long *ph, VARIANT v) override {
    ACC_HERE;
    if (!px || !py || !pw || !ph) return E_POINTER;
    if (v.vt == VT_I4 && v.lVal == CHILDID_SELF) {
      RECT rc = {0, 0, 0, 0};
      if (g_win) GetClientRect(g_win, &rc);
      POINT pt = {0, 0};
      if (g_win) ClientToScreen(g_win, &pt);
      *px = pt.x; *py = pt.y; *pw = rc.right; *ph = rc.bottom;
      return S_OK;
    }
    const AxItem *it = at(v);
    if (!it) return E_INVALIDARG;
    POINT p0 = {(LONG)lroundf(it->x * g_scale), (LONG)lroundf((it->y - g_scroll) * g_scale)};
    if (g_win) ClientToScreen(g_win, &p0);
    *px = p0.x;
    *py = p0.y;
    *pw = (long)lroundf(it->w * g_scale);
    *ph = (long)lroundf(it->h * g_scale);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE accNavigate(long dir, VARIANT v, VARIANT * out) override {
    ACC_HERE;
    if (!out) return E_POINTER;
    VariantInit(out);
    sync();
    if (v.vt != VT_I4) return E_INVALIDARG;
    if (v.lVal == CHILDID_SELF) {
      if (!count) return S_FALSE;
      if (dir == NAVDIR_FIRSTCHILD) { out->vt = VT_I4; out->lVal = 1; return S_OK; }
      if (dir == NAVDIR_LASTCHILD) { out->vt = VT_I4; out->lVal = (LONG)count; return S_OK; }
      return S_FALSE;
    }
    if (v.lVal >= 1 && (uint32_t)v.lVal <= count) {
      if (dir == NAVDIR_NEXT && (uint32_t)v.lVal < count) { out->vt = VT_I4; out->lVal = v.lVal + 1; return S_OK; }
      if (dir == NAVDIR_PREVIOUS && v.lVal > 1) { out->vt = VT_I4; out->lVal = v.lVal - 1; return S_OK; }
    }
    return S_FALSE;
  }
  HRESULT STDMETHODCALLTYPE accHitTest(long sx, long sy, VARIANT *out) override {
    ACC_HERE;
    if (!out) return E_POINTER;
    VariantInit(out);
    if (!g_win) return S_FALSE;
    POINT pt = {sx, sy};
    ScreenToClient(g_win, &pt);
    RECT rc;
    GetClientRect(g_win, &rc);
    if (pt.x < 0 || pt.y < 0 || pt.x >= rc.right || pt.y >= rc.bottom) return S_FALSE;
    float fx = pt.x / g_scale, fy = pt.y / g_scale + g_scroll;
    sync();
    for (uint32_t k = count; k > 0; k--) {
      const AxItem *it = &items[k - 1];
      if (fx >= it->x && fx < it->x + it->w && fy >= it->y && fy < it->y + it->h) {
        out->vt = VT_I4;
        out->lVal = (LONG)k;
        return S_OK;
      }
    }
    out->vt = VT_I4;
    out->lVal = CHILDID_SELF;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE accDoDefaultAction(VARIANT v) override {
    ACC_HERE;
    const AxItem *it = at(v);
    if (!it) return E_INVALIDARG;
    if (it->role == AX_INPUT) {
      enter(it->id, nullptr);
      flush_damage();
      return S_OK;
    }
    uint32_t id = it->id;
    bool ok = core_ax_press(id);
    flush_damage();
    return ok ? S_OK : S_FALSE;
  }
  HRESULT STDMETHODCALLTYPE put_accName(VARIANT, BSTR) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE put_accValue(VARIANT, BSTR) override { return E_NOTIMPL; }
};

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
  if (post) PostMessageW(g_main_ws.win, WM_FRAMES, 0, 0); // 攒着的只叫醒一次：系统消息队列有 1 万条上限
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
  anim_clock();
  paint_now();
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
  PostMessageW(g_main_ws.win, WM_CHILD_GONE, 0, 0);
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
    if (!PeekNamedPipe(r, nullptr, 0, nullptr, &ready, nullptr)) break;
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
  AssignProcessToJobObject(job, pi.hProcess);
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  g_proc = pi.hProcess;
  g_child = true;
  _beginthreadex(nullptr, 0, ev_writer, nullptr, 0, nullptr);
  _beginthreadex(nullptr, 0, fr_reader, nullptr, 0, nullptr);
  return true;
}

// ---------- 窗口 ----------
static void sync_cursor(float x, float y) {
  LPCWSTR id = IDC_ARROW;
  switch (core_cursor(x, y)) {
  case CUR_IBEAM: id = IDC_IBEAM; break;
  case CUR_COL_RESIZE: id = IDC_SIZEWE; break;
  case CUR_ROW_RESIZE: id = IDC_SIZENS; break;
  case CUR_POINTER:
  case CUR_GRAB:
  case CUR_GRABBING: id = IDC_HAND; break;
  }
  SetCursor(LoadCursorW(nullptr, id));
}
struct CmdMsg {
  uint32_t win; // 给哪个窗口的。排队期间当前窗口可能已经换了
  uint32_t req, cmd, a, b, len;
  char s[1];
};
struct WinGlobalKey {
  bool active;
  uint32_t mods;
  char key[24];
};
static WinGlobalKey g_win_gkeys[GKEY_MAX_SLOTS + 1];
static NOTIFYICONDATAW g_nid;
static HICON g_small_icon;     // 主显示器缩放比下的小图标，窗口类和托盘共用，进程活着就一直留着
// kuaw release 把应用图标写成 1 号资源，里面有 16～256 六档；按实际要显示的像素取，系统才会挑最接近的一档，不然标题栏和托盘里发糊。
// kuaw pack / build 的产物没有这个资源，返回空，沿用系统默认图标。
// 不能加 LR_SHARED：它按资源名缓存、不看尺寸，先取过 32 再取 16，拿到的还是 32。所以句柄归调用方管
static HICON load_icon(int cx, int cy) { return (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR); }
static void sync_window_icons(HWND h, UINT dpi) {
  static const int cx[2] = {SM_CXSMICON, SM_CXICON}, cy[2] = {SM_CYSMICON, SM_CYICON};
  for (int i = ICON_SMALL; i <= ICON_BIG; i++) {
    HICON now = load_icon(GetSystemMetricsForDpi(cx[i], dpi), GetSystemMetricsForDpi(cy[i], dpi));
    if (!now) continue;
    SendMessageW(h, WM_SETICON, (WPARAM)i, (LPARAM)now);
    if (g_win_icons[i]) DestroyIcon(g_win_icons[i]); // 先换上新的再释放旧的，中间窗口不会指着一个已经销毁的图标
    g_win_icons[i] = now;
  }
}
static bool g_tray_added, g_force_quit;
static uint32_t g_tray_flags;
static char *g_tray_menu_spec;
static HMENU g_app_menubar;
static char **g_app_menu_ids;
static int g_app_menu_cnt;
static uint8_t *g_active_wav;

static void free_win_app_menu_ids(void) {
  for (int i = 0; i < g_app_menu_cnt; i++) free(g_app_menu_ids[i]);
  free(g_app_menu_ids);
  g_app_menu_ids = nullptr;
  g_app_menu_cnt = 0;
}
static void rebuild_win_app_menu(HWND h, const char *spec, uint32_t len) {
  if (g_app_menubar) {
    SetMenu(h, nullptr);
    DestroyMenu(g_app_menubar);
    g_app_menubar = nullptr;
  }
  free_win_app_menu_ids();
  if (!spec || !len) {
    DrawMenuBar(h);
    return;
  }
  HMENU bar = CreateMenu();
  int cap = 32, cnt = 0;
  char **ids = (char **)malloc(cap * sizeof(char *));
  int sec_cap = 16, sec_cnt = 0;
  char **sec_names = (char **)malloc(sec_cap * sizeof(char *));
  HMENU *sec_menus = (HMENU *)malloc(sec_cap * sizeof(HMENU));
  const char *p = spec, *end = spec + len;
  while (p < end) {
    const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
    const char *le = nl ? nl : end;
    const char *t0 = (const char *)memchr(p, '\t', (size_t)(le - p));
    const char *t1 = t0 ? (const char *)memchr(t0 + 1, '\t', (size_t)(le - (t0 + 1))) : nullptr;
    const char *t2 = t1 ? (const char *)memchr(t1 + 1, '\t', (size_t)(le - (t1 + 1))) : nullptr;
    if (t0 && t1 && t2) {
      uint32_t slen = (uint32_t)(t0 - p);
      HMENU sub = nullptr;
      for (int s = 0; s < sec_cnt; s++) {
        if (strlen(sec_names[s]) == slen && !memcmp(sec_names[s], p, slen)) { sub = sec_menus[s]; break; }
      }
      if (!sub) {
        if (sec_cnt == sec_cap) {
          sec_cap *= 2;
          sec_names = (char **)realloc(sec_names, sec_cap * sizeof(char *));
          sec_menus = (HMENU *)realloc(sec_menus, sec_cap * sizeof(HMENU));
        }
        sec_names[sec_cnt] = (char *)malloc(slen + 1);
        memcpy(sec_names[sec_cnt], p, slen);
        sec_names[sec_cnt][slen] = 0;
        sub = CreatePopupMenu();
        sec_menus[sec_cnt] = sub;
        Wide ws(sec_names[sec_cnt], slen);
        AppendMenuW(bar, MF_POPUP, (UINT_PTR)sub, ws.s);
        sec_cnt++;
      }
      int fl = atoi(t1 + 1);
      if (fl & MENU_SEP) AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
      else {
        const char *t3 = (const char *)memchr(t2 + 1, '\t', (size_t)(le - (t2 + 1)));
        uint32_t ll = (uint32_t)((t3 ? t3 : le) - (t2 + 1));
        uint32_t kl = t3 ? (uint32_t)(le - (t3 + 1)) : 0;
        char *disp = (char *)malloc(ll + kl + 2);
        memcpy(disp, t2 + 1, ll);
        if (kl) { disp[ll] = '\t'; memcpy(disp + ll + 1, t3 + 1, kl); disp[ll + 1 + kl] = 0; }
        else disp[ll] = 0;
        Wide wl(disp, (uint32_t)strlen(disp));
        free(disp);
        if (cnt == cap) ids = (char **)realloc(ids, (cap *= 2) * sizeof(char *));
        uint32_t il = (uint32_t)(t1 - (t0 + 1));
        ids[cnt] = (char *)malloc(il + 1);
        memcpy(ids[cnt], t0 + 1, il);
        ids[cnt][il] = 0;
        UINT mf = MF_STRING | ((fl & MENU_DISABLED) ? MF_GRAYED : 0) | ((fl & MENU_CHECKED) ? MF_CHECKED : 0);
        AppendMenuW(sub, mf, (UINT_PTR)(40001 + cnt), wl.s);
        cnt++;
      }
    }
    p = nl ? nl + 1 : end;
  }
  for (int s = 0; s < sec_cnt; s++) free(sec_names[s]);
  free(sec_names);
  free(sec_menus);
  if (sec_cnt > 0) {
    g_app_menubar = bar;
    g_app_menu_ids = ids;
    g_app_menu_cnt = cnt;
    SetMenu(h, bar);
  } else {
    DestroyMenu(bar);
    free(ids);
  }
  DrawMenuBar(h);
}

static int str_ieq(const char *a, const char *b) {
  for (; *a && *b; a++, b++) {
    char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
    char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b - 'A' + 'a') : *b;
    if (ca != cb) return 0;
  }
  return *a == *b;
}
static bool win_vk_for_name(const char *k, UINT *vk) {
  if (!k || !k[0]) return false;
  if (k[1] == 0) {
    char c = k[0];
    if (c >= 'a' && c <= 'z') { *vk = (UINT)(c - 'a' + 'A'); return true; }
    if (c >= 'A' && c <= 'Z') { *vk = (UINT)c; return true; }
    if (c >= '0' && c <= '9') { *vk = (UINT)c; return true; }
    if (c == '/') { *vk = VK_OEM_2; return true; }
    if (c == '.') { *vk = VK_OEM_PERIOD; return true; }
    if (c == ',') { *vk = VK_OEM_COMMA; return true; }
    if (c == '-') { *vk = VK_OEM_MINUS; return true; }
    if (c == '=') { *vk = VK_OEM_PLUS; return true; }
  }
  if (str_ieq(k, "Space")) { *vk = VK_SPACE; return true; }
  if (str_ieq(k, "Enter")) { *vk = VK_RETURN; return true; }
  if (str_ieq(k, "Tab")) { *vk = VK_TAB; return true; }
  if (str_ieq(k, "Escape")) { *vk = VK_ESCAPE; return true; }
  if (str_ieq(k, "Backspace")) { *vk = VK_BACK; return true; }
  if (str_ieq(k, "Delete")) { *vk = VK_DELETE; return true; }
  if (str_ieq(k, "ArrowUp")) { *vk = VK_UP; return true; }
  if (str_ieq(k, "ArrowDown")) { *vk = VK_DOWN; return true; }
  if (str_ieq(k, "ArrowLeft")) { *vk = VK_LEFT; return true; }
  if (str_ieq(k, "ArrowRight")) { *vk = VK_RIGHT; return true; }
  if (str_ieq(k, "PageUp")) { *vk = VK_PRIOR; return true; }
  if (str_ieq(k, "PageDown")) { *vk = VK_NEXT; return true; }
  if (str_ieq(k, "Home")) { *vk = VK_HOME; return true; }
  if (str_ieq(k, "End")) { *vk = VK_END; return true; }
  if ((k[0] == 'F' || k[0] == 'f') && k[1] >= '1' && k[1] <= '9') {
    int fn = atoi(k + 1);
    if (fn >= 1 && fn <= 12) { *vk = (UINT)(VK_F1 + fn - 1); return true; }
  }
  return false;
}
static HMENU build_win_menu(const char *p, const char *end, char ***out_ids, int *out_cnt) {
  HMENU m = CreatePopupMenu();
  int cap = 32, cnt = 0;
  char **ids = (char **)malloc(cap * sizeof(char *));
  while (p < end) {
    const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
    const char *le = nl ? nl : end;
    const char *t1 = (const char *)memchr(p, '\t', (size_t)(le - p));
    const char *t2 = t1 ? (const char *)memchr(t1 + 1, '\t', (size_t)(le - (t1 + 1))) : nullptr;
    if (t1 && t2) {
      int fl = atoi(t1 + 1);
      if (fl & MENU_SEP) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
      else {
        const char *t3 = (const char *)memchr(t2 + 1, '\t', (size_t)(le - (t2 + 1)));
        uint32_t ll = (uint32_t)((t3 ? t3 : le) - (t2 + 1));
        uint32_t sl = t3 ? (uint32_t)(le - (t3 + 1)) : 0;
        char *disp = (char *)malloc(ll + sl + 2);
        memcpy(disp, t2 + 1, ll);
        if (sl) {
          disp[ll] = '\t';
          memcpy(disp + ll + 1, t3 + 1, sl);
          disp[ll + 1 + sl] = 0;
        } else disp[ll] = 0;
        Wide wl(disp, (uint32_t)strlen(disp));
        free(disp);
        if (cnt == cap) ids = (char **)realloc(ids, (cap *= 2) * sizeof(char *));
        uint32_t il = (uint32_t)(t1 - p);
        ids[cnt] = (char *)malloc(il + 1);
        memcpy(ids[cnt], p, il);
        ids[cnt][il] = 0;
        UINT mf = MF_STRING | ((fl & MENU_DISABLED) ? MF_GRAYED : 0) | ((fl & MENU_CHECKED) ? MF_CHECKED : 0);
        AppendMenuW(m, mf, (UINT_PTR)(cnt + 1), wl.s);
        cnt++;
      }
    }
    p = nl ? nl + 1 : end;
  }
  *out_ids = ids;
  *out_cnt = cnt;
  return m;
}
static int win_format_bounds_ex(char buf[96], bool ext) {
  RECT wr = {0, 0, 0, 0};
  if (g_win) GetWindowRect(g_win, &wr);
  float cw = 960.f, ch = 640.f;
  if (g_win) client(&cw, &ch);
  float tx = wr.left / g_scale, ty = wr.top / g_scale;
  int vis = (g_win && IsWindowVisible(g_win)) ? 1 : 0;
  int mx = (g_win && IsZoomed(g_win)) ? 1 : 0;
  return ext ? snprintf(buf, 96, "%.0f,%.0f,%.0f,%.0f,%d,%d,%d,%u", tx, ty, cw, ch, vis, mx, g_win_fullscreen ? 1 : 0, g_win_titlebar)
             : snprintf(buf, 96, "%.0f,%.0f,%.0f,%.0f,%d,%d", tx, ty, cw, ch, vis, mx);
}
static int win_format_bounds(char buf[96]) { return win_format_bounds_ex(buf, false); }
static void exec_async_cmd(CmdMsg *cm) {
  if (cm->cmd == CMD_MENU) {
    HMENU m = CreatePopupMenu();
    int cap = 32, cnt = 0;
    char **ids = (char **)malloc(cap * sizeof(char *));
    const char *p = cm->s, *end = cm->s + cm->len;
    while (p < end) {
      const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
      const char *le = nl ? nl : end;
      const char *t1 = (const char *)memchr(p, '\t', (size_t)(le - p));
      const char *t2 = t1 ? (const char *)memchr(t1 + 1, '\t', (size_t)(le - (t1 + 1))) : nullptr;
      if (t1 && t2) {
        int fl = atoi(t1 + 1);
        if (fl & MENU_SEP) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        else {
          const char *t3 = (const char *)memchr(t2 + 1, '\t', (size_t)(le - (t2 + 1)));
          uint32_t ll = (uint32_t)((t3 ? t3 : le) - (t2 + 1));
          uint32_t sl = t3 ? (uint32_t)(le - (t3 + 1)) : 0;
          char *disp = (char *)malloc(ll + sl + 2);
          memcpy(disp, t2 + 1, ll);
          if (sl) {
            disp[ll] = '\t';
            memcpy(disp + ll + 1, t3 + 1, sl);
            disp[ll + 1 + sl] = 0;
          } else disp[ll] = 0;
          Wide wl(disp, (uint32_t)strlen(disp));
          free(disp);
          if (cnt == cap) ids = (char **)realloc(ids, (cap *= 2) * sizeof(char *));
          uint32_t il = (uint32_t)(t1 - p);
          ids[cnt] = (char *)malloc(il + 1);
          memcpy(ids[cnt], p, il);
          ids[cnt][il] = 0;
          UINT mf = MF_STRING | ((fl & MENU_DISABLED) ? MF_GRAYED : 0) | ((fl & MENU_CHECKED) ? MF_CHECKED : 0);
          AppendMenuW(m, mf, (UINT_PTR)(cnt + 1), wl.s);
          cnt++;
        }
      }
      p = nl ? nl + 1 : end;
    }
    POINT pt;
    float fx = -1.f, fy = -1.f;
    if (cm->a != 0xffffffffu) memcpy(&fx, &cm->a, 4);
    if (cm->b != 0xffffffffu) memcpy(&fy, &cm->b, 4);
    if (fx >= 0 && fy >= 0) {
      pt.x = (LONG)lroundf(fx * g_scale);
      pt.y = (LONG)lroundf((fy - g_scroll) * g_scale);
      ClientToScreen(g_win, &pt);
    } else GetCursorPos(&pt);
    int pick = (int)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, g_win, nullptr);
    DestroyMenu(m);
    const char *res = (pick >= 1 && pick <= cnt) ? ids[pick - 1] : "";
    host_emit(EV_REPLY, cm->req, pick >= 1 && pick <= cnt, res, (uint32_t)strlen(res));
    for (int i = 0; i < cnt; i++) free(ids[i]);
    free(ids);
  } else if (cm->cmd == CMD_OPEN_FILE || cm->cmd == CMD_SAVE_FILE) {
    static const GUID kClsidOpen = {0xdc1c5a9c, 0xe88a, 0x4dde, {0xa5, 0xa1, 0x60, 0xf8, 0x2a, 0x20, 0xae, 0xf7}};
    static const GUID kClsidSave = {0xc0b4e2f3, 0xba21, 0x4773, {0x8d, 0xba, 0x33, 0x5e, 0xc9, 0x46, 0xeb, 0x8b}};
    const char *l0 = cm->s, *end = cm->s + cm->len;
    const char *n0 = (const char *)memchr(l0, '\n', (size_t)(end - l0));
    const char *l1 = n0 ? n0 + 1 : end;
    const char *n1 = l1 < end ? (const char *)memchr(l1, '\n', (size_t)(end - l1)) : nullptr;
    const char *l2 = n1 ? n1 + 1 : end;
    IFileDialog *dlg = nullptr;
    HRESULT hr = cm->cmd == CMD_OPEN_FILE
      ? CoCreateInstance(kClsidOpen, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IFileOpenDialog), (void **)&dlg)
      : CoCreateInstance(kClsidSave, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IFileSaveDialog), (void **)&dlg);
    if (FAILED(hr) || !dlg) {
      host_emit(EV_REPLY, cm->req, 0, "", 0);
      return;
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    opts |= FOS_FORCEFILESYSTEM;
    if (cm->cmd == CMD_OPEN_FILE) {
      if (cm->a & 1) opts |= FOS_ALLOWMULTISELECT;
      if (cm->a & 2) opts |= FOS_PICKFOLDERS;
    } else opts |= FOS_OVERWRITEPROMPT;
    dlg->SetOptions(opts);
    uint32_t tl = (uint32_t)((n0 ? n0 : end) - l0), dl = (uint32_t)((n1 ? n1 : end) - l1), el = (uint32_t)(end - l2);
    if (tl) { Wide wt(l0, tl); dlg->SetTitle(wt.s); }
    if (dl) { Wide wd(l1, dl); dlg->SetFileName(wd.s); }
    if (el) {
      char spec[256];
      uint32_t o = 0;
      spec[o++] = '*'; spec[o++] = '.';
      for (uint32_t i = 0; i < el && o + 4 < sizeof spec; i++) {
        if (l2[i] == ',') { spec[o++] = ';'; spec[o++] = '*'; spec[o++] = '.'; }
        else spec[o++] = l2[i];
      }
      spec[o] = 0;
      Wide ws(spec, o);
      COMDLG_FILTERSPEC fs[2] = {{ws.s, ws.s}, {L"*.*", L"*.*"}};
      dlg->SetFileTypes(2, fs);
    }
    hr = dlg->Show(g_win);
    if (SUCCEEDED(hr) && cm->cmd == CMD_OPEN_FILE && (cm->a & 1)) {
      IShellItemArray *arr = nullptr;
      DWORD cnt = 0;
      if (SUCCEEDED(((IFileOpenDialog *)dlg)->GetResults(&arr)) && arr && SUCCEEDED(arr->GetCount(&cnt)) && cnt > 0) {
        size_t cap = 512, tot = 0;
        char *joined = (char *)malloc(cap);
        joined[0] = 0;
        for (DWORD i = 0; i < cnt; i++) {
          IShellItem *it = nullptr;
          LPWSTR wp = nullptr;
          if (SUCCEEDED(arr->GetItemAt(i, &it)) && it && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &wp)) && wp) {
            uint32_t ul = 0;
            char *u = utf8(wp, (int)wcslen(wp), &ul);
            CoTaskMemFree(wp);
            while (tot + ul + 2 > cap) joined = (char *)realloc(joined, cap *= 2);
            if (tot) joined[tot++] = '\n';
            memcpy(joined + tot, u, ul);
            tot += ul;
            joined[tot] = 0;
            free(u);
          }
          drop(it);
        }
        host_emit(EV_REPLY, cm->req, tot > 0, joined, (uint32_t)tot);
        free(joined);
      } else host_emit(EV_REPLY, cm->req, 0, "", 0);
      drop(arr);
    } else {
      IShellItem *item = nullptr;
      LPWSTR wpath = nullptr;
      if (SUCCEEDED(hr) && SUCCEEDED(dlg->GetResult(&item)) && item && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &wpath)) && wpath) {
        uint32_t ul = 0;
        char *u = utf8(wpath, (int)wcslen(wpath), &ul);
        CoTaskMemFree(wpath);
        host_emit(EV_REPLY, cm->req, 1, u, ul);
        free(u);
      } else host_emit(EV_REPLY, cm->req, 0, "", 0);
      drop(item);
    }
    drop(dlg);
  } else if (cm->cmd == CMD_TITLE) {
    if (g_win) {
      Wide wt(cm->s, cm->len);
      SetWindowTextW(g_win, wt.s);
    }
    host_emit(EV_REPLY, cm->req, 1, "", 0);
  } else if (cm->cmd == CMD_TRAY) {
    free(g_tray_menu_spec);
    g_tray_menu_spec = nullptr;
    if (!(cm->a & TRAY_ENABLE)) {
      g_tray_flags = 0;
      if (g_tray_added) {
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        g_tray_added = false;
      }
      host_emit(EV_REPLY, cm->req, 1, "", 0);
      return;
    }
    g_tray_flags = cm->a & (TRAY_ENABLE | TRAY_CLOSE_HIDE);
    const char *p0 = cm->s, *end = cm->s + cm->len;
    const char *nl0 = (const char *)memchr(p0, '\n', (size_t)(end - p0));
    const char *le0 = nl0 ? nl0 : end;
    const char *tb = (const char *)memchr(p0, '\t', (size_t)(le0 - p0));
    const char *tip_s = tb ? tb + 1 : p0;
    uint32_t tip_n = (uint32_t)(tb ? (le0 - (tb + 1)) : (le0 - p0));
    if (nl0 && nl0 + 1 < end) {
      size_t ml = (size_t)(end - (nl0 + 1));
      g_tray_menu_spec = (char *)malloc(ml + 1);
      memcpy(g_tray_menu_spec, nl0 + 1, ml);
      g_tray_menu_spec[ml] = 0;
    }
    memset(&g_nid, 0, sizeof g_nid);
    g_nid.cbSize = sizeof g_nid;
    g_nid.hWnd = g_main_ws.win;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = g_small_icon ? g_small_icon : LoadIconW(nullptr, IDI_APPLICATION);
    Wide wtip(tip_s, tip_n);
    wcsncpy(g_nid.szTip, wtip.s, (sizeof g_nid.szTip / sizeof(wchar_t)) - 1);
    BOOL ok = Shell_NotifyIconW(g_tray_added ? NIM_MODIFY : NIM_ADD, &g_nid);
    if (ok) g_tray_added = true;
    host_emit(EV_REPLY, cm->req, ok ? 1u : 0u, "", 0);
  } else if (cm->cmd == CMD_GLOBAL_KEY) {
    if (cm->a == 0) {
      for (uint32_t i = 1; i <= GKEY_MAX_SLOTS; i++) {
        if (g_win_gkeys[i].active) UnregisterHotKey(g_main_ws.win, (int)i);
        memset(&g_win_gkeys[i], 0, sizeof g_win_gkeys[i]);
      }
      host_emit(EV_REPLY, cm->req, 1, "", 0);
      return;
    }
    if (cm->a > GKEY_MAX_SLOTS) {
      host_emit(EV_REPLY, cm->req, 0, "", 0);
      return;
    }
    if (g_win_gkeys[cm->a].active) UnregisterHotKey(g_main_ws.win, (int)cm->a);
    memset(&g_win_gkeys[cm->a], 0, sizeof g_win_gkeys[cm->a]);
    if (!(cm->b & GKEY_REG_BIT) || !cm->len) {
      host_emit(EV_REPLY, cm->req, 1, "", 0);
      return;
    }
    UINT vk = 0, wm = MOD_NOREPEAT;
    uint32_t km = cm->b & ~GKEY_REG_BIT;
    if (km & (KMOD_CTRL | KMOD_PRIMARY)) wm |= MOD_CONTROL;
    if (km & KMOD_META) wm |= MOD_WIN;
    if (km & KMOD_ALT) wm |= MOD_ALT;
    if (km & KMOD_SHIFT) wm |= MOD_SHIFT;
    BOOL ok = win_vk_for_name(cm->s, &vk) && RegisterHotKey(g_main_ws.win, (int)cm->a, wm, vk);
    if (ok) {
      g_win_gkeys[cm->a].active = true;
      g_win_gkeys[cm->a].mods = km;
      snprintf(g_win_gkeys[cm->a].key, sizeof g_win_gkeys[cm->a].key, "%.*s", (int)cm->len, cm->s);
    }
    host_emit(EV_REPLY, cm->req, ok ? 1u : 0u, "", 0);
  } else if (cm->cmd == CMD_WINDOW) {
    char wbuf[96];
    if (cm->a == WIN_OP_GET) {
      int n = win_format_bounds_ex(wbuf, cm->b != 0);
      host_emit(EV_REPLY, cm->req, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
    } else if (cm->a == WIN_OP_SET_BOUNDS) {
      float to[4] = {NAN, NAN, NAN, NAN}, cw = 960.f, ch = 640.f; // 没给的那几项传过来是 nan，保持原样
      if (g_win) client(&cw, &ch);
      kuaw_parse_nums(cm->s, to, 4);
      float fx = to[0], fy = to[1];
      float fw = hi(g_min_w, isfinite(to[2]) ? to[2] : cw);
      float fh = hi(g_min_h, isfinite(to[3]) ? to[3] : ch);
      UINT dpi = g_win ? GetDpiForWindow(g_win) : 96;
      RECT r = {0, 0, (LONG)lroundf(fw * g_scale), (LONG)lroundf(fh * g_scale)};
      AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi ? dpi : 96);
      int ow = r.right - r.left, oh = r.bottom - r.top;
      if (isfinite(fx) && isfinite(fy) && fx > -1e8f && fy > -1e8f) {
        int px = (int)lroundf(fx * g_scale), py = (int)lroundf(fy * g_scale);
        RECT tr = {px, py, px + ow, py + oh};
        HMONITOR mon = MonitorFromRect(&tr, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi;
        memset(&mi, 0, sizeof mi);
        mi.cbSize = sizeof mi;
        if (mon && GetMonitorInfoW(mon, &mi)) {
          px = hi((int)mi.rcWork.left, lo(px, (int)mi.rcWork.right - lo(ow, 120)));
          py = hi((int)mi.rcWork.top, lo(py, (int)mi.rcWork.bottom - 36));
        }
        SetWindowPos(g_win, nullptr, px, py, ow, oh, SWP_NOZORDER | SWP_NOACTIVATE);
      } else {
        SetWindowPos(g_win, nullptr, 0, 0, ow, oh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
      }
      relayout();
      int n = win_format_bounds(wbuf);
      host_emit(EV_REPLY, cm->req, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
    } else if (cm->a == WIN_OP_SHOW) {
      ShowWindow(g_win, IsIconic(g_win) ? SW_RESTORE : SW_SHOW);
      SetForegroundWindow(g_win);
      host_emit(EV_REPLY, cm->req, 1, "", 0);
    } else if (cm->a == WIN_OP_HIDE) {
      ShowWindow(g_win, SW_HIDE);
      host_emit(EV_REPLY, cm->req, 1, "", 0);
    } else if (cm->a == WIN_OP_MINIMIZE) {
      ShowWindow(g_win, SW_MINIMIZE);
      host_emit(EV_REPLY, cm->req, 1, "", 0);
    } else if (cm->a == WIN_OP_MAXIMIZE) {
      ShowWindow(g_win, SW_MAXIMIZE);
      host_emit(EV_REPLY, cm->req, 1, "", 0);
    } else if (cm->a == WIN_OP_RESTORE) {
      ShowWindow(g_win, SW_RESTORE);
      host_emit(EV_REPLY, cm->req, 1, "", 0);
    } else if (cm->a == WIN_OP_SET_BACKDROP) {
      host_emit(EV_REPLY, cm->req, set_backdrop(cm->b) ? 1u : 0u, "", 0);
    } else if (cm->a == WIN_OP_CENTER) {
      RECT wr = {0, 0, 0, 0};
      GetWindowRect(g_win, &wr);
      int ow = wr.right - wr.left, oh = wr.bottom - wr.top;
      HMONITOR mon = MonitorFromWindow(g_win, MONITOR_DEFAULTTONEAREST);
      MONITORINFO mi; memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
      if (mon && GetMonitorInfoW(mon, &mi)) {
        int px = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - ow) / 2;
        int py = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - oh) / 2;
        SetWindowPos(g_win, nullptr, px, py, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      }
      int n = win_format_bounds(wbuf);
      host_emit(EV_REPLY, cm->req, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
    } else if (cm->a == WIN_OP_ALWAYS_ON_TOP) {
      SetWindowPos(g_win, cm->b ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
      host_emit(EV_REPLY, cm->req, 1, "", 0);
    } else if (cm->a == WIN_OP_MIN_SIZE) {
      float m[2];
      if (kuaw_parse_nums(cm->s, m, 2) == 2 && isfinite(m[0]) && isfinite(m[1])) {
        g_min_w = hi(120.f, m[0]);
        g_min_h = hi(80.f, m[1]);
        float cw = 0.f, ch = 0.f;
        client(&cw, &ch);
        if (cw < g_min_w || ch < g_min_h) {
          UINT dpi = GetDpiForWindow(g_win);
          RECT r = {0, 0, (LONG)lroundf(hi(cw, g_min_w) * g_scale), (LONG)lroundf(hi(ch, g_min_h) * g_scale)};
          AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi ? dpi : 96);
          SetWindowPos(g_win, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
          relayout();
        }
        host_emit(EV_REPLY, cm->req, 1, "", 0);
      } else host_emit(EV_REPLY, cm->req, 0, "", 0);
    } else if (cm->a == WIN_OP_TITLEBAR) {
      g_win_titlebar = cm->b;
      if (g_win && !g_win_fullscreen) {
        LONG_PTR st = GetWindowLongPtrW(g_win, GWL_STYLE);
        if (cm->b == WIN_TITLEBAR_DEFAULT) st = (st | WS_OVERLAPPEDWINDOW);
        else st = (st & ~WS_CAPTION) | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
        SetWindowLongPtrW(g_win, GWL_STYLE, st);
        SetWindowPos(g_win, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        relayout();
      }
      host_emit(EV_REPLY, cm->req, 1, "", 0);
    } else if (cm->a == WIN_OP_FULLSCREEN) {
      bool want = (cm->b == 2u) ? !g_win_fullscreen : (cm->b == 1u);
      if (g_win && want != g_win_fullscreen) {
        LONG_PTR st = GetWindowLongPtrW(g_win, GWL_STYLE);
        if (want) {
          memset(&g_saved_wp, 0, sizeof g_saved_wp);
          g_saved_wp.length = sizeof g_saved_wp;
          GetWindowPlacement(g_win, &g_saved_wp);
          HMONITOR mon = MonitorFromWindow(g_win, MONITOR_DEFAULTTONEAREST);
          MONITORINFO mi; memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
          if (mon && GetMonitorInfoW(mon, &mi)) {
            SetWindowLongPtrW(g_win, GWL_STYLE, st & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(g_win, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
          }
        } else {
          LONG_PTR base = g_win_titlebar == WIN_TITLEBAR_DEFAULT
                            ? WS_OVERLAPPEDWINDOW
                            : ((WS_OVERLAPPEDWINDOW & ~WS_CAPTION) | WS_THICKFRAME);
          SetWindowLongPtrW(g_win, GWL_STYLE, (st | base));
          SetWindowPlacement(g_win, &g_saved_wp);
          SetWindowPos(g_win, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
        g_win_fullscreen = want;
        relayout();
      } else g_win_fullscreen = want;
      host_emit(EV_REPLY, cm->req, 1, "", 0);
    } else if (cm->a == WIN_OP_START_DRAG) {
      if (g_win) {
        ReleaseCapture();
        SendMessageW(g_win, WM_NCLBUTTONDOWN, HTCAPTION, 0);
      }
      host_emit(EV_REPLY, cm->req, 1, "", 0);
    } else if (cm->a == WIN_OP_QUIT) {
      g_force_quit = true;
      if (g_tray_added) { Shell_NotifyIconW(NIM_DELETE, &g_nid); g_tray_added = false; }
      launch_release();
      host_emit(EV_REPLY, cm->req, 1, "", 0);
      DestroyWindow(g_main_ws.win);
    } else {
      host_emit(EV_REPLY, cm->req, 0, "", 0);
    }
  } else if (cm->cmd == CMD_SHELL) {
    if (cm->a == SHELL_OPEN_URL) {
      if (!kuaw_safe_ext_url(cm->s, cm->len)) { host_emit(EV_REPLY, cm->req, 0, "", 0); return; }
      Wide wu(cm->s, cm->len);
      INT_PTR r = (INT_PTR)ShellExecuteW(g_win, L"open", wu.s, nullptr, nullptr, SW_SHOWNORMAL);
      host_emit(EV_REPLY, cm->req, r > 32 ? 1u : 0u, "", 0);
      return;
    }
    if (cm->a == SHELL_OPEN_PATH || cm->a == SHELL_REVEAL_PATH) {
      if (!cm->len) { host_emit(EV_REPLY, cm->req, 0, "", 0); return; }
      Wide wp(cm->s, cm->len);
      for (int i = 0; i < wp.n; i++) if (wp.s[i] == L'/') wp.s[i] = L'\\';
      if (GetFileAttributesW(wp.s) == INVALID_FILE_ATTRIBUTES) { host_emit(EV_REPLY, cm->req, 0, "", 0); return; }
      INT_PTR r = 0;
      if (cm->a == SHELL_OPEN_PATH) {
        r = (INT_PTR)ShellExecuteW(g_win, L"open", wp.s, nullptr, nullptr, SW_SHOWNORMAL);
      } else {
        size_t al = (size_t)wp.n + 16;
        wchar_t *arg = (wchar_t *)malloc(al * sizeof(wchar_t));
        swprintf(arg, al, L"/select,\"%ls\"", wp.s);
        r = (INT_PTR)ShellExecuteW(g_win, L"open", L"explorer.exe", arg, nullptr, SW_SHOWNORMAL);
        free(arg);
      }
      host_emit(EV_REPLY, cm->req, r > 32 ? 1u : 0u, "", 0);
      return;
    }
    host_emit(EV_REPLY, cm->req, 0, "", 0);
  } else if (cm->cmd == CMD_ALERT) {
    const char *p0 = cm->s, *end = cm->s + cm->len;
    const char *n0 = (const char *)memchr(p0, '\n', (size_t)(end - p0));
    const char *n1 = n0 ? (const char *)memchr(n0 + 1, '\n', (size_t)(end - (n0 + 1))) : nullptr;
    const char *n2 = n1 ? (const char *)memchr(n1 + 1, '\n', (size_t)(end - (n1 + 1))) : nullptr;
    uint32_t tl = (uint32_t)((n0 ? n0 : end) - p0);
    uint32_t cl = (n1 && n2) ? (uint32_t)(n2 - (n1 + 1)) : 0u;
    const char *ms = n2 ? n2 + 1 : "";
    uint32_t ml = n2 ? (uint32_t)(end - (n2 + 1)) : 0u;
    Wide wt(tl ? p0 : KUAW_TITLE, tl ? tl : (uint32_t)strlen(KUAW_TITLE));
    Wide wm(ms, ml);
    if (cm->a == ALERT_NOTIFY) {
      NOTIFYICONDATAW nid;
      memset(&nid, 0, sizeof nid);
      nid.cbSize = sizeof nid;
      nid.hWnd = g_main_ws.win;
      nid.uID = g_tray_added ? 1u : 2u;
      nid.uFlags = NIF_INFO | (g_tray_added ? 0u : NIF_ICON);
      if (!g_tray_added) nid.hIcon = g_small_icon ? g_small_icon : LoadIconW(nullptr, IDI_APPLICATION);
      nid.dwInfoFlags = cm->b == ALERT_ERROR ? NIIF_ERROR : cm->b == ALERT_WARN ? NIIF_WARNING : NIIF_INFO;
      wcsncpy(nid.szInfoTitle, wt.s, (sizeof nid.szInfoTitle / sizeof(wchar_t)) - 1);
      wcsncpy(nid.szInfo, wm.s[0] ? wm.s : wt.s, (sizeof nid.szInfo / sizeof(wchar_t)) - 1);
      BOOL ok = Shell_NotifyIconW(g_tray_added ? NIM_MODIFY : NIM_ADD, &nid);
      host_emit(EV_REPLY, cm->req, ok ? 1u : 0u, "", 0);
      return;
    }
    UINT flags = (cl > 0 ? MB_OKCANCEL : MB_OK) | (cm->b == ALERT_ERROR ? MB_ICONERROR : cm->b == ALERT_WARN ? MB_ICONWARNING : MB_ICONINFORMATION);
    int r = MessageBoxW(g_win, wm.s, wt.s, flags);
    host_emit(EV_REPLY, cm->req, (r == IDOK || r == IDYES) ? 1u : 0u, "", 0);
  } else if (cm->cmd == CMD_APP) {
    if (cm->a == APP_OP_AUTO) {
      char why[256] = "";
      int r = launch_auto((int)cm->b, why, sizeof why);
      host_emit(EV_REPLY, cm->req, (uint32_t)r, why, (uint32_t)strlen(why));
    } else if (cm->a == APP_OP_BADGE) {
      host_emit(EV_REPLY, cm->req, 1, "", 0);
    } else if (cm->a == APP_OP_ATTENTION) {
      if (g_win) {
        FLASHWINFO fi = {sizeof fi, g_win, FLASHW_TRAY | FLASHW_TIMERNOFG, cm->b ? 5u : 1u, 0};
        FlashWindowEx(&fi);
      }
      host_emit(EV_REPLY, cm->req, 1, "", 0);
    } else if (cm->a == APP_OP_ICON) {
      if (!cm->len) {
        if (g_win) sync_window_icons(g_win, GetDpiForWindow(g_win));
        host_emit(EV_REPLY, cm->req, 1, "", 0);
        return;
      }
      Img *im = image_load(cm->s, cm->len, IMG_FIT_CONTAIN, 0.f, 0.f, 0);
      bool ok = im && im->fmt != IMG_FMT_NONE && im->size > 0;
      if (ok && g_win) {
        UINT dpi = GetDpiForWindow(g_win);
        static const int cx[2] = {SM_CXSMICON, SM_CXICON}, cy[2] = {SM_CYSMICON, SM_CYICON};
        bool any_ic = false;
        for (int i = ICON_SMALL; i <= ICON_BIG; i++) {
          int w = GetSystemMetricsForDpi(cx[i], dpi), h = GetSystemMetricsForDpi(cy[i], dpi);
          HICON ic = CreateIconFromResourceEx((PBYTE)im->data, (DWORD)im->size, TRUE, 0x00030000, w, h, LR_DEFAULTCOLOR);
          if (!ic) continue;
          SendMessageW(g_win, WM_SETICON, (WPARAM)i, (LPARAM)ic);
          if (g_win_icons[i]) DestroyIcon(g_win_icons[i]);
          g_win_icons[i] = ic;
          any_ic = true;
        }
        ok = any_ic;
      }
      image_free(im);
      host_emit(EV_REPLY, cm->req, ok ? 1u : 0u, "", 0);
    } else if (cm->a == APP_OP_SOUND) {
      typedef BOOL(WINAPI *FnPlaySoundW)(LPCWSTR, HMODULE, DWORD);
      static FnPlaySoundW fn_play;
      static bool tried_mm;
      if (!tried_mm) {
        tried_mm = true;
        HMODULE mm = LoadLibraryExW(L"winmm.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (mm) fn_play = (FnPlaySoundW)(void *)GetProcAddress(mm, "PlaySoundW");
      }
      bool ok = false;
      static const char pfx[] = "data:audio/wav;base64,";
      if (cm->len > sizeof(pfx) - 1 && !strncmp(cm->s, pfx, sizeof(pfx) - 1)) {
        uint8_t *raw = nullptr;
        uint32_t rlen = 0;
        if (kuaw_base64_decode(cm->s + sizeof(pfx) - 1, cm->len - (sizeof(pfx) - 1), &raw, &rlen) &&
            rlen >= 44 && !memcmp(raw, "RIFF", 4) && !memcmp(raw + 8, "WAVE", 4)) {
          if (cm->b < 100 && raw[20] == 1 && raw[22] <= 2 && raw[34] == 16) {
            float gain = (float)cm->b / 100.f;
            int16_t *pcm = (int16_t *)(raw + 44);
            uint32_t nsamp = (rlen - 44) / 2;
            for (uint32_t i = 0; i < nsamp; i++) pcm[i] = (int16_t)lroundf((float)pcm[i] * gain);
          }
          if (fn_play) fn_play(nullptr, nullptr, 0);
          free(g_active_wav);
          g_active_wav = raw;
          ok = fn_play ? (fn_play((LPCWSTR)g_active_wav, nullptr, 0x0004u | 0x0001u | 0x0002u) != FALSE) : true;
        } else free(raw);
      } else if (cm->len > 0) {
        Wide wf(cm->s, cm->len);
        if (GetFileAttributesW(wf.s) != INVALID_FILE_ATTRIBUTES) {
          ok = fn_play ? (fn_play(wf.s, nullptr, 0x00020000u | 0x0001u | 0x0002u) != FALSE) : true;
        }
      }
      host_emit(EV_REPLY, cm->req, ok ? 1u : 0u, "", 0);
    } else if (cm->a == APP_OP_MENU) {
      if (g_main_ws.win) rebuild_win_app_menu(g_main_ws.win, cm->s, cm->len);
      host_emit(EV_REPLY, cm->req, 1, "", 0);
    } else {
      host_emit(EV_REPLY, cm->req, 0, "", 0);
    }
  }
}
static char *g_win_clip;
#ifdef KUAW_WITH_EXT
static uint8_t *g_win_clip_png;
static uint32_t g_win_clip_png_len;
static SRWLOCK g_win_clip_png_mu = SRWLOCK_INIT;
uint8_t *plat_clipboard_png(uint32_t *out_len) {
  if (out_len) *out_len = 0;
  static const uint8_t magic[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
  if (!st_spy && OpenClipboard(nullptr)) {
    UINT cf = RegisterClipboardFormatW(L"PNG");
    HANDLE h = cf ? GetClipboardData(cf) : nullptr;
    SIZE_T sz = h ? GlobalSize(h) : 0;
    const uint8_t *src = (h && sz >= 8 && sz <= (64u << 20)) ? (const uint8_t *)GlobalLock(h) : nullptr;
    uint8_t *out = nullptr;
    if (src && memcmp(src, magic, 8) == 0) {
      out = (uint8_t *)malloc((size_t)sz);
      if (out) {
        memcpy(out, src, (size_t)sz);
        if (out_len) *out_len = (uint32_t)sz;
      }
    }
    if (src) GlobalUnlock(h);
    CloseClipboard();
    if (out) return out;
  }
  AcquireSRWLockExclusive(&g_win_clip_png_mu);
  uint8_t *cp = nullptr;
  if (g_win_clip_png && g_win_clip_png_len > 0) {
    cp = (uint8_t *)malloc(g_win_clip_png_len);
    if (cp) {
      memcpy(cp, g_win_clip_png, g_win_clip_png_len);
      if (out_len) *out_len = g_win_clip_png_len;
    }
  }
  ReleaseSRWLockExclusive(&g_win_clip_png_mu);
  return cp;
}
bool plat_clipboard_set_png(const uint8_t *png, uint32_t len) {
  AcquireSRWLockExclusive(&g_win_clip_png_mu);
  free(g_win_clip_png);
  g_win_clip_png = nullptr;
  g_win_clip_png_len = 0;
  if (png && len > 0) {
    g_win_clip_png = (uint8_t *)malloc(len);
    if (g_win_clip_png) {
      memcpy(g_win_clip_png, png, len);
      g_win_clip_png_len = len;
    }
  }
  ReleaseSRWLockExclusive(&g_win_clip_png_mu);
  if (!st_spy && OpenClipboard(g_win)) {
    EmptyClipboard();
    if (png && len > 0) {
      UINT cf = RegisterClipboardFormatW(L"PNG");
      HGLOBAL hg = cf ? GlobalAlloc(GMEM_MOVEABLE, len) : nullptr;
      if (hg) {
        void *dst = GlobalLock(hg);
        if (dst) {
          memcpy(dst, png, len);
          GlobalUnlock(hg);
          SetClipboardData(cf, hg);
        } else GlobalFree(hg);
      }
    }
    CloseClipboard();
  }
  return true;
}
#endif
void plat_cmd(uint32_t req_id, uint32_t cmd, uint32_t a, uint32_t b, const char *s, uint32_t len) {
  if (cmd == CMD_WS) {
    if (st_spy) host_emit(EV_WS, a, WSEV_CLOSE, "1006\t0\t", 7);
    else kuaw_ws_cmd(a, b, s, len);
    return;
  }
  if (cmd == CMD_HTTP) {
    if (st_spy) host_emit(EV_REPLY, req_id, 0, "", 0);
    else kuaw_http_async(req_id, a, s, len);
    return;
  }
  if (cmd == CMD_HTTP_STREAM) {
    if (st_spy) host_emit(EV_HTTP_STREAM, req_id, 0, "", 0);
    else kuaw_http_stream(req_id, a, s, len);
    return;
  }
  if (cmd == CMD_HTTP_ABORT) {
    bool ok = !st_spy && kuaw_http_abort(a);
    host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
    return;
  }
  if (cmd == CMD_CLIP_SET) {
#ifdef KUAW_WITH_EXT
    AcquireSRWLockExclusive(&g_win_clip_png_mu);
    free(g_win_clip_png);
    g_win_clip_png = nullptr;
    g_win_clip_png_len = 0;
    ReleaseSRWLockExclusive(&g_win_clip_png_mu);
#endif
    free(g_win_clip);
    g_win_clip = (char *)malloc(len + 1);
    if (len) memcpy(g_win_clip, s, len);
    g_win_clip[len] = 0;
    if (!st_spy && OpenClipboard(g_win)) {
      EmptyClipboard();
      Wide w(s, len);
      HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, (w.n + 1) * sizeof(wchar_t));
      if (hg) {
        void *dst = GlobalLock(hg);
        if (dst) {
          memcpy(dst, w.s, (w.n + 1) * sizeof(wchar_t));
          GlobalUnlock(hg);
          SetClipboardData(CF_UNICODETEXT, hg);
        } else GlobalFree(hg);
      }
      CloseClipboard();
    }
    if (req_id) host_emit(EV_REPLY, req_id, 1, "", 0);
    return;
  }
  if (cmd == CMD_CLIP_GET) {
    if (!st_spy && OpenClipboard(g_win)) {
      HANDLE hd = GetClipboardData(CF_UNICODETEXT);
      const wchar_t *ws = hd ? (const wchar_t *)GlobalLock(hd) : nullptr;
      if (ws) {
        uint32_t ul = 0;
        char *u = utf8(ws, (int)wcslen(ws), &ul);
        GlobalUnlock(hd);
        CloseClipboard();
        host_emit(EV_REPLY, req_id, ul > 0, u, ul);
        free(u);
        return;
      }
      CloseClipboard();
    }
    const char *c = g_win_clip ? g_win_clip : "";
    host_emit(EV_REPLY, req_id, g_win_clip != nullptr, c, (uint32_t)strlen(c));
    return;
  }
  if (st_spy) {
    host_emit(EV_REPLY, req_id, 0, "", 0);
    return;
  }
  CmdMsg *cm = (CmdMsg *)malloc(sizeof(CmdMsg) + len);
  cm->req = req_id, cm->cmd = cmd, cm->a = a, cm->b = b, cm->len = len;
  if (len) memcpy(cm->s, s, len);
  cm->s[len] = 0;
  cm->win = core_win();
  PostMessageW(g_main_ws.win, WM_RUN_CMD, 0, (LPARAM)cm);
}
static void read_reduce_motion() { // 设置 → 辅助功能 → 视觉效果 → 动画效果
  BOOL on = TRUE;
  if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0)) core_set_reduce_motion(!on);
}
static LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  uint32_t at = win_at(h);
  if (at == KWIN_NONE) return DefWindowProcW(h, m, w, l);
  WinScope here(at, m);
  switch (m) {
  case WM_GETOBJECT:
    if ((DWORD)l == (DWORD)OBJID_CLIENT) {
      if (!g_acc) g_acc = new (malloc(sizeof(KuawAcc))) KuawAcc();
      return LresultFromObject(IID_IAccessible, w, static_cast<IAccessible *>(g_acc));
    }
    break;
  case WM_FRAMES: drain(); return 0;
  case WM_RUN_CMD: {
    CmdMsg *cm = (CmdMsg *)l;
    IN_WIN(cm->win);
    if (core_win() != cm->win && (cm->cmd == CMD_TITLE || cm->cmd == CMD_WINDOW)) host_emit(EV_REPLY, cm->req, 0, "", 0); // 排队期间窗口关了：不能改到别的窗口头上
    else exec_async_cmd(cm);
    free(cm);
    return 0;
  }
#ifdef KUAW_WITH_EXT
  case WM_EXT_MAIN: {
    drain();
    WinExtMainCall *ec = (WinExtMainCall *)l;
    if (ec) {
      if (ec->fn) ec->fn(ec->ud);
      free(ec);
    }
    return 0;
  }
#endif
  case WM_CHILD_GONE: {
    DWORD code = 1;
    WaitForSingleObject(g_proc, 2000);
    GetExitCodeProcess(g_proc, &code);
    PostQuitMessage(code == STILL_ACTIVE ? 1 : (int)code);
    return 0;
  }
  case WM_PAINT: {
    RECT rects[8];
    int nrect = 0;
    HRGN rgn = CreateRectRgn(0, 0, 0, 0);
    if (rgn) {
      int rt = GetUpdateRgn(h, rgn, FALSE);
      if (rt == SIMPLEREGION) {
        if (GetRgnBox(rgn, &rects[0]) != NULLREGION && rects[0].right > rects[0].left && rects[0].bottom > rects[0].top) nrect = 1;
      } else if (rt == COMPLEXREGION) {
        DWORD bytes = GetRegionData(rgn, 0, nullptr);
        if (bytes > 0 && bytes <= 4096) {
          RGNDATA *rd = (RGNDATA *)malloc(bytes);
          if (rd && GetRegionData(rgn, bytes, rd) == bytes && rd->rdh.nCount > 0 && rd->rdh.nCount <= 8) {
            const RECT *src = (const RECT *)rd->Buffer;
            for (DWORD i = 0; i < rd->rdh.nCount; i++)
              if (src[i].right > src[i].left && src[i].bottom > src[i].top) rects[nrect++] = src[i];
          }
          free(rd);
        }
      }
      DeleteObject(rgn);
    }
    PAINTSTRUCT p;
    BeginPaint(h, &p);
    if (!nrect && p.rcPaint.right > p.rcPaint.left && p.rcPaint.bottom > p.rcPaint.top) {
      rects[0] = p.rcPaint;
      nrect = 1;
    }
    render(p.hdc, rects, nrect);
    EndPaint(h, &p);
    return 0;
  }
  case WM_PRINTCLIENT: {
    UpdateWindow(h);
    RECT cr;
    GetClientRect(h, &cr);
    if (!g_buf_fresh && g_buf_dc && !g_rt_glass && cr.right == g_buf_w && cr.bottom == g_buf_h)
      BitBlt((HDC)w, 0, 0, cr.right, cr.bottom, g_buf_dc, 0, 0, SRCCOPY);
    else paint_dc((HDC)w, g_field);
    return 0;
  }
  case WM_ANIM_TICK:
    InterlockedExchange(&g_vsync_queued, 0);
    anim_step();
    return 0;
  case WM_TIMER:
    if (w != 1) break;
    anim_step();
    return 0;
  case WM_SETTINGCHANGE: read_reduce_motion(); break;
  case WM_ERASEBKGND: return 1;
  case WM_SIZE:
    if (g_cap && w != SIZE_MINIMIZED) {
      relayout();
      UpdateWindow(h);
    }
    return 0;
  case WM_GETMINMAXINFO: {
    UINT dpi = h ? GetDpiForWindow(h) : 96;
    RECT mr = {0, 0, (LONG)lroundf(g_min_w * g_scale), (LONG)lroundf(g_min_h * g_scale)};
    AdjustWindowRectExForDpi(&mr, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi ? dpi : 96);
    ((MINMAXINFO *)l)->ptMinTrackSize = POINT{mr.right - mr.left, mr.bottom - mr.top};
    return 0;
  }
  case WM_DPICHANGED: {
    RECT *r = (RECT *)l;
    set_scale(HIWORD(w));
    sync_window_icons(h, HIWORD(w));
    SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
    relayout();
    UpdateWindow(h);
    return 0;
  }
  case WM_COMMAND:
    if ((HWND)l == g_edit && HIWORD(w) == EN_CHANGE) {
      field_changed();
      if (g_field_veiled) flush_damage();
      if (g_field && g_nodes[g_field].hlen) InvalidateRect(g_edit, nullptr, FALSE);
      return 0;
    }
    if (l == 0 && LOWORD(w) >= 40001 && LOWORD(w) < 40001 + g_app_menu_cnt) {
      const char *id = g_app_menu_ids[LOWORD(w) - 40001];
      if (!strcmp(id, "@role:quit")) PostMessageW(h, WM_CLOSE, 0, 0);
      else if (!strcmp(id, "@role:minimize")) ShowWindow(h, SW_MINIMIZE);
      else if (!strcmp(id, "@role:close")) PostMessageW(h, WM_CLOSE, 0, 0);
      else host_emit(EV_APP_MENU, 0, 1, id, (uint32_t)strlen(id));
      return 0;
    }
    break;
  case WM_ACTIVATE:
    if (LOWORD(w) != WA_INACTIVE) {
      core_win_active(at);
      if (g_win_n > 1) relayout(); // 换窗口时终端光标一个变空心、一个变实心，两边都要重画
    }
    break;
  case WM_SETFOCUS:
    if (g_field) SetFocus(g_edit);
    return 0;
  case WM_LBUTTONDOWN: {
    core_set_mods(win_mods());
    float x = GET_X_LPARAM(l) / g_scale, y = GET_Y_LPARAM(l) / g_scale + g_scroll;
    uint32_t id = 0;
    bool nl = false;
    int act = core_pointer_down(x, y, &id, &nl);
    if (act == DOWN_INPUT) {
      POINT p = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
      enter(id, &p);
      flush_all();
      return 0;
    }
    SetFocus(h);
    if (act == DOWN_DRAG || act == DOWN_PRESS || act == DOWN_SELECT) SetCapture(h);
    if (nl) relayout();
    else flush_all();
    UpdateWindow(h);
    sync_cursor(x, y);
    return 0;
  }
  case WM_LBUTTONUP: {
    core_set_mods(win_mods());
    float x = GET_X_LPARAM(l) / g_scale, y = GET_Y_LPARAM(l) / g_scale + g_scroll;
    core_pointer_up(x, y);
    core_set_mods(0);
    if (GetCapture() == h) ReleaseCapture();
    flush_all();
    sync_cursor(x, y);
    return 0;
  }
  case WM_RBUTTONUP: {
    float x = GET_X_LPARAM(l) / g_scale, y = GET_Y_LPARAM(l) / g_scale + g_scroll;
    core_context(x, y);
    return 0;
  }
  case WM_CAPTURECHANGED:
    if ((HWND)l != h && (g_down_node || core_dragging())) {
      core_pointer_up(-1e9f, -1e9f);
      flush_all();
    }
    return 0;
  case WM_MOUSEMOVE: {
    float x = GET_X_LPARAM(l) / g_scale, y = GET_Y_LPARAM(l) / g_scale + g_scroll;
    bool nl = false;
    bool dirty = core_pointer_move(x, y, &nl);
    if (nl) {
      relayout();
      UpdateWindow(h);
    } else if (dirty) {
      flush_all();
      UpdateWindow(h);
    }
    TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, h, 0};
    TrackMouseEvent(&t);
    sync_cursor(x, y);
    return 0;
  }
  case WM_MOUSELEAVE:
    core_pointer_leave();
    flush_all();
    return 0;
  case WM_SETCURSOR: {
    if (LOWORD(l) != HTCLIENT) break;
    POINT p;
    GetCursorPos(&p);
    ScreenToClient(h, &p);
    sync_cursor(p.x / g_scale, p.y / g_scale + g_scroll);
    return TRUE;
  }
  case WM_MOUSEWHEEL: { // 坐标是屏幕的，要换算。先滚最内层可滚容器，滚到头了自动向父容器冒泡，最后滚整页
    POINT p = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    ScreenToClient(h, &p);
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    float d = -GET_WHEEL_DELTA_WPARAM(w) / 120.f * lo(lines, (UINT)20) * 20;
    if (!core_wheel(p.x / g_scale, p.y / g_scale + g_scroll, d)) g_scroll += d;
    relayout();
    return 0;
  }
  case WM_DROPFILES: {
    HDROP hd = (HDROP)w;
    POINT pt = {0, 0};
    DragQueryPoint(hd, &pt);
    float fx = pt.x / g_scale, fy = pt.y / g_scale + g_scroll;
    UINT cnt = DragQueryFileW(hd, 0xFFFFFFFFu, nullptr, 0);
    size_t cap = 512, tot = 0;
    char *joined = (char *)malloc(cap);
    joined[0] = 0;
    for (UINT i = 0; i < cnt; i++) {
      UINT wlen = DragQueryFileW(hd, i, nullptr, 0);
      if (!wlen) continue;
      wchar_t *wp = (wchar_t *)malloc((wlen + 1) * sizeof(wchar_t));
      if (DragQueryFileW(hd, i, wp, wlen + 1)) {
        uint32_t ul = 0;
        char *u = utf8(wp, (int)wcslen(wp), &ul);
        if (ul) {
          while (tot + ul + 2 > cap) joined = (char *)realloc(joined, cap *= 2);
          if (tot) joined[tot++] = '\n';
          memcpy(joined + tot, u, ul);
          tot += ul;
          joined[tot] = 0;
        }
        free(u);
      }
      free(wp);
    }
    DragFinish(hd);
    if (tot > 0) core_file_drop(DROP_DROP, fx, fy, joined, (uint32_t)tot);
    free(joined);
    return 0;
  }
  case WM_KEYDOWN: {
    if (g_surface) {
      surface_key(w, l);
      return 0;
    }
    char kb[16];
    const char *kn = win_vk_name(w, kb);
    if (kn && core_key(kn, win_mods())) {
      relayout();
      return 0;
    }
    break;
  }
  case WM_SYSKEYDOWN: // Alt 组合。Alt+F4、Alt+空格 是系统的，不拦
    if (g_surface && w != VK_F4 && w != VK_SPACE && w != VK_MENU) {
      surface_key(w, l);
      return 0;
    }
    break;
  case WM_SYSCHAR:
    if (g_surface && w != ' ') return 0; // 不接的话系统会"叮"一声
    break;
  case WM_CHAR: {
    static wchar_t high; // 一个 emoji 分两条消息来
    if (!g_surface) break;
    if (g_surf_mute || w < 0x20 || w == 0x7f) return 0; // 这一下已经当按键处理过了
    wchar_t c = (wchar_t)w, pair[2] = {high, c};
    if (c >= 0xD800 && c < 0xDC00) { high = c; return 0; }
    bool two = high && c >= 0xDC00 && c < 0xE000;
    high = 0;
    uint32_t n = 0;
    char *u = two ? utf8(pair, 2, &n) : utf8(&c, 1, &n);
    core_surface_text(u, n);
    free(u);
    relayout();
    return 0;
  }
  case WM_IME_STARTCOMPOSITION:
    if (!g_surface) break;
    surface_ime_place(h);
    return 0; // 组字中的内容自己画，不要系统那个小白窗
  case WM_IME_COMPOSITION: {
    HIMC c = g_surface ? ImmGetContext(h) : nullptr;
    if (!c) break;
    for (int done = 1; done >= 0; done--) { // 先收上屏的字，再更新还在组的
      DWORD what = done ? GCS_RESULTSTR : GCS_COMPSTR;
      if (!(l & what)) continue;
      LONG bytes = ImmGetCompositionStringW(c, what, nullptr, 0);
      wchar_t *t = bytes > 0 ? (wchar_t *)malloc((size_t)bytes) : nullptr;
      if (t) ImmGetCompositionStringW(c, what, t, (DWORD)bytes);
      uint32_t n = 0;
      char *u = t ? utf8(t, (int)(bytes / 2), &n) : nullptr;
      if (done) core_surface_text(u, n);
      core_surface_preedit(done ? "" : u, done ? 0 : n);
      free(u);
      free(t);
    }
    ImmReleaseContext(h, c);
    surface_ime_place(h);
    relayout();
    return 0;
  }
  case WM_IME_ENDCOMPOSITION:
    if (!g_surface) break;
    core_surface_preedit("", 0);
    relayout();
    return 0;
  case WM_HOTKEY:
    if (w >= 1 && w <= GKEY_MAX_SLOTS && g_win_gkeys[w].active) {
      host_emit(EV_GLOBAL_KEY, (uint32_t)w, g_win_gkeys[w].mods, g_win_gkeys[w].key, (uint32_t)strlen(g_win_gkeys[w].key));
      return 0;
    }
    break;
  case WM_TRAY: {
    UINT ev = LOWORD(l);
    if (ev == WM_LBUTTONUP || ev == WM_LBUTTONDBLCLK) {
      host_emit(EV_TRAY, 0, TRAY_EV_ACTIVATE, "", 0);
      return 0;
    }
    if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
      if (g_tray_menu_spec && g_tray_menu_spec[0]) {
        char **ids = nullptr;
        int cnt = 0;
        HMENU m2 = build_win_menu(g_tray_menu_spec, g_tray_menu_spec + strlen(g_tray_menu_spec), &ids, &cnt);
        POINT pt;
        GetCursorPos(&pt);
        SetForegroundWindow(h);
        int pick = (int)TrackPopupMenuEx(m2, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, h, nullptr);
        PostMessageW(h, WM_NULL, 0, 0);
        DestroyMenu(m2);
        if (pick >= 1 && pick <= cnt) {
          const char *res = ids[pick - 1];
          host_emit(EV_TRAY, 0, TRAY_EV_MENU, res, (uint32_t)strlen(res));
        }
        for (int i = 0; i < cnt; i++) free(ids[i]);
        free(ids);
      } else {
        host_emit(EV_TRAY, 0, TRAY_EV_ACTIVATE, "", 0);
      }
      return 0;
    }
    return 0;
  }
  case WM_CLOSE:
    if (at) { // 子窗口不自己关：告诉业务，业务把节点删了才真关
      host_emit(EV_WINDOW, g_kw->root, WINEV_CLOSE, "", 0);
      return 0;
    }
    if (!g_force_quit && (g_tray_flags & (TRAY_ENABLE | TRAY_CLOSE_HIDE)) == (TRAY_ENABLE | TRAY_CLOSE_HIDE)) {
      ShowWindow(h, SW_HIDE);
      host_emit(EV_TRAY, 0, TRAY_EV_CLOSE_HIDE, "", 0);
      return 0;
    }
    break;
  case WM_DESTROY: // 只有主窗口会走到这里：子窗口拆之前已经标成不用管了
    stop_vsync_clock();
#ifdef KUAW_WITH_EXT
    kuaw_ext_shutdown();
    AcquireSRWLockExclusive(&g_win_clip_png_mu);
    free(g_win_clip_png);
    g_win_clip_png = nullptr;
    g_win_clip_png_len = 0;
    ReleaseSRWLockExclusive(&g_win_clip_png_mu);
#endif
    if (g_tray_added) { Shell_NotifyIconW(NIM_DELETE, &g_nid); g_tray_added = false; }
    for (uint32_t i = 1; i <= GKEY_MAX_SLOTS; i++) {
      if (g_win_gkeys[i].active) { UnregisterHotKey(h, (int)i); g_win_gkeys[i].active = false; }
    }
    free(g_tray_menu_spec);
    g_tray_menu_spec = nullptr;
    drop_rt(0);
    drop_rt(1);
    drop_buf(&g_main_ws);
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(h, m, w, l);
}
static HWND make_richedit(HINSTANCE inst, DWORD extra) {
  HWND ed = CreateWindowExW(0, MSFTEDIT_CLASS, L"", WS_CHILD | extra, 0, 0, 10, 10, g_win, nullptr, inst, nullptr);
  if (!ed) return nullptr;
  SendMessageW(ed, EM_SETTEXTMODE, TM_PLAINTEXT | TM_MULTILEVELUNDO, 0);
  SendMessageW(ed, EM_SETEDITSTYLE, 0, SES_USECTF);
  SendMessageW(ed, EM_SETLANGOPTIONS, 0, SendMessageW(ed, EM_GETLANGOPTIONS, 0, 0) | IMF_UIFONTS);
  SendMessageW(ed, EM_EXLIMITTEXT, 0, 1 << 20);
  SendMessageW(ed, EM_SETEVENTMASK, 0, ENM_CHANGE);
  SendMessageW(ed, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
  if (extra & ES_PASSWORD) SendMessageW(ed, EM_SETPASSWORDCHAR, (WPARAM)L'\x25CF', 0);
  WNDPROC prev = (WNDPROC)SetWindowLongPtrW(ed, GWLP_WNDPROC, (LONG_PTR)edit_proc);
  if (!g_edit_proc) g_edit_proc = prev;
  return ed;
}
static void size_client(float w, float h) { // 让内容区变成 w×h（逻辑像素），标题栏和边框另算
  UINT dpi = GetDpiForWindow(g_win);
  RECT r = {0, 0, (LONG)(w * g_scale), (LONG)(h * g_scale)};
  AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi ? dpi : 96);
  SetWindowPos(g_win, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}
// 给当前窗口建系统窗口
static bool make_window(const wchar_t *title, int width, int height) {
  g_win = CreateWindowExW(0, L"kuaw", title, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!g_win) return false;
  SetWindowLongPtrW(g_win, GWLP_USERDATA, (LONG_PTR)core_win() + 1);
  DragAcceptFiles(g_win, TRUE);
  if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
    auto allow_msg = (BOOL(WINAPI *)(HWND, UINT, DWORD, PVOID))(void *)GetProcAddress(u32, "ChangeWindowMessageFilterEx");
    if (allow_msg) {
      allow_msg(g_win, WM_DROPFILES, 1, nullptr);
      allow_msg(g_win, WM_COPYDATA, 1, nullptr);
      allow_msg(g_win, 0x0049, 1, nullptr);
    }
  }
  return true;
}
static void fit_window(float w, float h) {
  UINT dpi = GetDpiForWindow(g_win);
  if (!dpi) dpi = 96;
  set_scale(dpi);
  sync_window_icons(g_win, dpi);
  size_client(w, h);
}
static bool make_edits() {
  HINSTANCE inst = GetModuleHandleW(nullptr);
  g_edit_single = make_richedit(inst, ES_AUTOHSCROLL);
  g_edit_multi = make_richedit(inst, ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN);
  g_edit_secure = make_richedit(inst, ES_AUTOHSCROLL | ES_PASSWORD);
  g_edit = g_edit_single;
  return g_edit_single && g_edit_multi && g_edit_secure;
}
static bool open_window(const wchar_t *title, int width, int height) {
#ifdef KUAW_WITH_EXT
  g_win_main_tid = GetCurrentThreadId();
#endif
  if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, (void **)&g_d2d)) || FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown **)&g_dw))) {
    fprintf(stderr, "Direct2D / DirectWrite 不可用\n");
    return false;
  }
  D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND, 10.f, D2D1_DASH_STYLE_SOLID, 0.f);
  g_d2d->CreateStrokeStyle(&sp, nullptr, 0, &g_svg_stroke);
  WNDCLASSEXW c;
  memset(&c, 0, sizeof c);
  c.cbSize = sizeof c;
  c.lpfnWndProc = wnd_proc;
  c.hInstance = GetModuleHandleW(nullptr);
  c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  c.hIcon = load_icon(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
  c.hIconSm = g_small_icon = load_icon(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
  c.lpszClassName = L"kuaw";
  RegisterClassExW(&c);
  if (!make_window(title, width, height)) return false;
  g_vsync_quit = false;
  g_vsync_want = false;
  InterlockedExchange(&g_vsync_queued, 0);
  core_reset();
  read_reduce_motion();
  fit_window((float)width, (float)height);
  if (!LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
    fprintf(stderr, "缺 Msftedit.dll\n");
    return false;
  }
  OleInitialize(nullptr);
  return make_edits();
}
void plat_win_open(uint32_t win) {
  KWin *k = core_win_at(win);
  WinState *m = new (malloc(sizeof(WinState))) WinState();
  k->plat = m;
  m->min_w = hi(k->min_w, 160.f);
  m->min_h = hi(k->min_h, 100.f);
  if (!g_main_ws.win) return;
  float w = k->want_w > 0 ? k->want_w : 640.f, h = k->want_h > 0 ? k->want_h : 480.f;
  Wide t(k->title ? k->title : "", k->title ? (uint32_t)strlen(k->title) : 0);
  if (!make_window(t.s, (int)w, (int)h)) return;
  fit_window(w, h);
  make_edits();
  ShowWindow(m->win, SW_SHOW);
}
void plat_win_change(uint32_t win) {
  KWin *k = core_win_at(win);
  if (!g_win) return;
  Wide t(k->title ? k->title : "", k->title ? (uint32_t)strlen(k->title) : 0);
  SetWindowTextW(g_win, t.s);
  g_min_w = hi(k->min_w, 160.f);
  g_min_h = hi(k->min_h, 100.f);
  if (k->resize && k->want_w > 0 && k->want_h > 0) size_client(hi(k->want_w, g_min_w), hi(k->want_h, g_min_h));
}
void plat_win_close(uint32_t win) {
  KWin *k = core_win_at(win);
  WinState *m = (WinState *)k->plat; // 拆的时候系统会发消息给别的窗口，当前窗口会变，所以下面都不用 g_ 开头的名字
  if (!m) return;
  if (m->win) {
    SetWindowLongPtrW(m->win, GWLP_USERDATA, (LONG_PTR)KWIN_NONE + 1);
    DestroyWindow(m->win); // 里面的输入框跟着一起没
  }
  if (m->acc) {
    m->acc->win = KWIN_NONE;
    m->acc->Release();
  }
  for (HICON i : m->icons) if (i) DestroyIcon(i);
  if (m->edit_font) DeleteObject(m->edit_font);
  drop_buf(m);
  k->plat = nullptr;
  free(m);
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
static void launch_front(const char *) {
  IN_WIN(0);
  if (!g_win) return;
  ShowWindow(g_win, IsIconic(g_win) ? SW_RESTORE : SW_SHOW);
  SetForegroundWindow(g_win);
}
int main() {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  console();
  const PackInfo *pk = pack_load();
  int n, w = pk ? pk->width : KUAW_W, h = pk ? pk->height : KUAW_H, kid = 0;
  wchar_t **a = CommandLineToArgvW(GetCommandLineW(), &n), *file = nullptr;
  const char *raw_title = pk ? pk->title : KUAW_TITLE;
  Wide def(raw_title, (uint32_t)strlen(raw_title));
  const wchar_t *title = def.s;
  bool test = false;
  for (int i = 1; i < n && !kid && wcscmp(a[i], L"--"); i++) { // -- 后面是给应用的，不能当成我们的参数
    if (!wcscmp(a[i], L"--self-test")) test = true;
    else if (!wcscmp(a[i], L"--title") && i + 1 < n) title = a[++i];
    else if (!wcscmp(a[i], L"--size") && i + 1 < n) swscanf(a[++i], L"%dx%d", &w, &h);
    else if (!wcscmp(a[i], L"--child") && i + 1 < n) kid = i + 1;
#ifdef KUAW_TEST
    else if (a[i][0] != L'-') file = a[i]; // 只有测试版能直接加载外部脚本
#endif
  }
  if (test) SetUnhandledExceptionFilter(st_crash);
  if (!kid && !test) {
    char **u = (char **)calloc((size_t)n + 1, sizeof *u);
    for (int i = 0; i < n; i++) u[i] = utf8(a[i], (int)wcslen(a[i]), nullptr);
    if (!launch_begin(pk ? pk->meta : KUAW_META, n, u, launch_front)) return 0;
    for (int i = 0; i < n; i++) free(u[i]);
    free(u);
  }
  if (!open_window(title, w, h)) return 1;
#ifdef KUAW_WITH_EXT
  if (kid) kuaw_ext_init_all();
#endif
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
  launch_ready(false);
  MSG m;
  while (GetMessageW(&m, nullptr, 0, 0) > 0) {
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
  return (int)m.wParam;
}

#ifdef KUAW_WITH_EXT
static void *win_ext_root_view(void) { return (void *)g_win; } // 当前窗口的。WebView 调之前会先切到自己所在的窗口
static float win_ext_scale(void) { return g_scale > 0.f ? g_scale : 1.f; }
static float win_ext_page_scroll(void) { return g_scroll; }
static bool win_ext_is_main(void) { return g_win_main_tid && GetCurrentThreadId() == g_win_main_tid; }
static void win_ext_run_main(void (*fn)(void *), void *ud) {
  if (!fn) return;
  if (win_ext_is_main() && g_main_ws.win) {
    if (!core_applying()) drain();
    fn(ud);
    return;
  }
  if (!g_main_ws.win) return;
  WinExtMainCall *ec = (WinExtMainCall *)malloc(sizeof(WinExtMainCall));
  if (!ec) return;
  ec->fn = fn;
  ec->ud = ud;
  if (!PostMessageW(g_main_ws.win, WM_EXT_MAIN, 0, (LPARAM)ec)) free(ec);
}
struct WinExtBridgeInit {
  WinExtBridgeInit() {
    g_win_main_tid = GetCurrentThreadId();
    static const KuawExtUiBridge b = {
      KUAW_EXT_UI_WINDOWS,
      win_ext_root_view,
      win_ext_scale,
      win_ext_page_scroll,
      win_ext_is_main,
      win_ext_run_main,
      nullptr,
      nullptr,
    };
    kuaw_ext_set_ui_bridge(&b);
  }
};
static WinExtBridgeInit g_win_ext_bridge_init;
#endif
