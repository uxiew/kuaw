// macOS 平台层。文字、按钮、边框、滚动条都用 CoreText / CoreGraphics 自己画；
// 输入框用共享系统 NSTextField（单行/多行共用窗口 FieldEditor）与按需惰性创建的 NSSecureTextField，输入法、光标、撤销都归它管。
#import "mac.h"
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#include <ctype.h>
#include <dlfcn.h>
#include <objc/message.h>
#include <string.h>
#include "../ct_rich.h"
#import <IOSurface/IOSurfaceObjC.h>
static bool mac_should_close(NSWindow *sender);
static void mac_flush_damage(void);

NSWindow *g_win;
NSView *g_doc;
NSTextField *g_edit;
FrameInfo g_fi;
uint32_t g_frames, g_rejects, g_draws;
static NSSecureTextField *g_secure;
static NSView *g_clip; // 只露一半时把输入框裁掉
static NSScrollView *g_scroll;
static NSVisualEffectView *g_glass; // 毛玻璃，垫在 g_scroll 后面。没开就是 nil
static bool g_active_secure, g_switching;

static NSTextField *active_tf(void) { return g_active_secure && g_secure ? g_secure : g_edit; }
NSTextView *mac_editor(void) { return (NSTextView *)active_tf().currentEditor; }
NSView *mac_edit_box_view(void) { return active_tf(); }
bool mac_edit_visible(void) { return g_clip && !g_clip.hidden && g_clip.alphaValue > 0; }

// ---------- 文字 ----------
static CTFontRef font(float size, bool bold, bool mono) {
  static CTFontRef f[2][2][128];
  int i = MIN(127, MAX(1, (int)size));
  NSFontWeight w = bold ? NSFontWeightSemibold : NSFontWeightRegular;
  if (!f[bold][mono][i]) f[bold][mono][i] = (CTFontRef)CFBridgingRetain(mono ? [NSFont monospacedSystemFontOfSize:i weight:w] : [NSFont systemFontOfSize:i weight:w]);
  return f[bold][mono][i];
}
static CTFontRef font_for(const KStyle *s) { return font(font_of(s), (s->flags & S_BOLD) != 0, (s->flags & S_MONO) != 0); }
static CGColorRef color(uint32_t c) {
  static uint32_t key[64];
  static CGColorRef val[64];
  int i = (c * 2654435761u) >> 26;
  if (!val[i] || key[i] != c) {
    if (val[i]) CGColorRelease(val[i]);
    val[i] = CGColorCreateSRGB((c >> 24) / 255., (c >> 16 & 255) / 255., (c >> 8 & 255) / 255., (c & 255) / 255.);
    key[i] = c;
  }
  return val[i];
}
static NSString *str(const char *s, uint32_t n) { return [[NSString alloc] initWithBytes:s length:n encoding:NSUTF8StringEncoding] ?: @"\uFFFD"; }
static CFAttributedStringRef attr(const char *s, uint32_t n, CTFontRef fo, uint32_t c, int align) {
  CFStringRef t = CFStringCreateWithBytes(NULL, (const UInt8 *)(s ?: ""), (CFIndex)n, kCFStringEncodingUTF8, false);
  if (!t) t = CFRetain(CFSTR("\uFFFD"));
  CTParagraphStyleRef ps = NULL;
  const void *k[3] = {kCTFontAttributeName, kCTForegroundColorAttributeName, kCTParagraphStyleAttributeName};
  const void *v[3] = {fo, color(c), NULL};
  CFIndex cnt = 2;
  if (align == KTA_CENTER || align == KTA_RIGHT) {
    CTTextAlignment cta = align == KTA_CENTER ? kCTTextAlignmentCenter : kCTTextAlignmentRight;
    CTParagraphStyleSetting set = {kCTParagraphStyleSpecifierAlignment, sizeof(cta), &cta};
    ps = CTParagraphStyleCreate(&set, 1);
    v[cnt++] = ps;
  }
  CFDictionaryRef d = CFDictionaryCreate(NULL, k, v, cnt, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFAttributedStringRef a = CFAttributedStringCreate(NULL, t, d);
  if (ps) CFRelease(ps);
  CFRelease(d);
  CFRelease(t);
  return a;
}
static void measure_attr(CFAttributedStringRef a, bool one_line, float maxw, float *w, float *h) { // 量完就释放 a
  if (one_line) {
    CTLineRef l = CTLineCreateWithAttributedString(a);
    CGFloat u, d, g;
    *w = ceil(CTLineGetTypographicBounds(l, &u, &d, &g));
    *h = ceil(u + d + g);
    CFRelease(l);
  } else {
    CTFramesetterRef f = CTFramesetterCreateWithAttributedString(a);
    CGSize z = CTFramesetterSuggestFrameSizeWithConstraints(f, CFRangeMake(0, 0), NULL, CGSizeMake(maxw > 0 ? maxw : 1e6, CGFLOAT_MAX), NULL);
    *w = ceil(z.width);
    *h = ceil(z.height);
    CFRelease(f);
  }
  CFRelease(a);
}
void plat_measure(const char *s, uint32_t n, float size, bool bold, float maxw, float *w, float *h) {
  measure_attr(attr(s, n, font(size, bold, false), 255, KTA_LEFT), maxw <= 0 && !memchr(s, '\n', n), maxw, w, h);
}
void plat_measure_node(const Node *n, float maxw, float *w, float *h) {
  const KStyle *s = style_of(n);
  if (!n->nspan && !(s->flags & S_MONO)) {
    plat_measure(n->text, n->len, font_of(s), (s->flags & S_BOLD) != 0, maxw, w, h);
    return;
  }
  CFAttributedStringRef a = attr(n->text, n->len, font_for(s), 255, KTA_LEFT);
  if (n->nspan) a = ct_spans(n, a, font, 1, NULL, NULL);
  measure_attr(a, maxw <= 0 && !memchr(n->text, '\n', n->len), maxw, w, h);
}
uint32_t plat_text_hit(uint32_t id, float lx, float ly) {
  if (!id || id >= g_cap || !g_nodes[id].used) return 0;
  const Node *n = &g_nodes[id];
  if (!n->text || !n->len) return 0;
  const KStyle *s = style_of(n);
  float ix = 0.f, iy = 0.f, iw = 0.f, ih = 0.f;
  core_inner(n, &ix, &iy, &iw, &ih);
  int align = text_align_of(n, s);
  CFAttributedStringRef a = attr(n->text, n->len, font_for(s), 255, align);
  if (n->nspan) a = ct_spans(n, a, font, 1, NULL, NULL);
  return ct_hit_index(n, a, align, iw, ih, lx, ly);
}

// ---------- 绘制 ----------
static void fill(CGContextRef c, NSRect f, float rad, uint32_t bg, float bw, uint32_t line) {
  if (bw > 0) f = NSInsetRect(f, bw / 2, bw / 2); // 描边以线为中心，往里缩半条线宽才不会糊
  if (!(bg & 255) && !(bw > 0 && line & 255)) return;
  float r = MIN(rad, MIN(f.size.width, f.size.height) / 2);
  CGPathRef p = r > 0 ? CGPathCreateWithRoundedRect(f, r, r, NULL) : CGPathCreateWithRect(f, NULL);
  if (bg & 255) {
    CGContextSetFillColorWithColor(c, color(bg));
    CGContextAddPath(c, p);
    CGContextFillPath(c);
  }
  if (bw > 0 && line & 255) {
    CGContextSetStrokeColorWithColor(c, color(line));
    CGContextSetLineWidth(c, bw);
    CGContextAddPath(c, p);
    CGContextStrokePath(c);
  }
  CGPathRelease(p);
}
static void draw_str(CGContextRef c, Node *n, const char *s_ptr, uint32_t s_len, uint32_t fg, int align, float al) { // fg 已经乘过 al，al 只给分段的颜色用
  const KStyle *s = style_of(n);
  float x, y, w, h;
  core_inner(n, &x, &y, &w, &h);
  if (!s_ptr || !s_len || w <= 0 || h <= 0) return;
  CFAttributedStringRef a = attr(s_ptr, s_len, font_for(s), fg, align);
  CtBg *bgs = NULL, sel_bg;
  uint32_t nbg = 0;
  if (n->nspan) {
    bgs = malloc(n->nspan * sizeof *bgs);
    a = ct_spans(n, a, font, al, bgs, &nbg);
  }
  bool has_sel = ct_sel_bg(n, a, al, &sel_bg);
  CGContextSaveGState(c);
  CGContextClipToRect(c, NSMakeRect(x, y, w, h));
  CGContextSetTextMatrix(c, CGAffineTransformMakeScale(1, -1));
  CTLineRef l = NULL;
  CGFloat up = 0, down = 0, gap = 0, tw = 0;
  bool multi = false;
  if (!core_single(n)) {
    if (memchr(s_ptr, '\n', s_len) || (n->kind != K_INPUT && n->tw >= 0 && ceilf(n->tw) > w)) multi = true;
    else if (n->kind == K_INPUT || n->tw < 0) {
      l = CTLineCreateWithAttributedString(a);
      tw = CTLineGetTypographicBounds(l, &up, &down, &gap);
      multi = ceil(tw) > w;
    }
  }
  if (multi) { // 多行或显式换行：CoreText 坐标朝上，仅排版到当前可见裁剪底边，省去滚动区外数千行无效排版
    if (l) { CFRelease(l); l = NULL; }
    CGRect clip_box = CGContextGetClipBoundingBox(c);
    CGFloat vis_h = ceil(CGRectGetMaxY(clip_box) - (CGFloat)y) + 64.0;
    CGFloat fh = MIN((CGFloat)h + 4.0, MAX(64.0, vis_h));
    CTFramesetterRef fs = CTFramesetterCreateWithAttributedString(a);
    CGPathRef p = CGPathCreateWithRect(CGRectMake(0, 0, w, fh), NULL);
    CTFrameRef fr = CTFramesetterCreateFrame(fs, CFRangeMake(0, 0), p, NULL);
    CGContextSetTextMatrix(c, CGAffineTransformIdentity);
    CGContextTranslateCTM(c, x, y + fh);
    CGContextScaleCTM(c, 1, -1);
    ct_frame_bgs(c, fr, bgs, nbg);
    if (has_sel) ct_frame_bgs(c, fr, &sel_bg, 1);
    CTFrameDraw(fr, c);
    CFRelease(fr);
    CGPathRelease(p);
    CFRelease(fs);
  } else {
    if (!l) {
      l = CTLineCreateWithAttributedString(a);
      tw = CTLineGetTypographicBounds(l, &up, &down, &gap);
    }
    CFIndex shown = CFAttributedStringGetLength(a);
    if (s->flags & S_ELLIPSIS && ceil(tw) > w) {
      CFAttributedStringRef dots = attr("…", 3, font_for(s), fg, KTA_LEFT);
      CTLineRef d = CTLineCreateWithAttributedString(dots), cut = CTLineCreateTruncatedLine(l, w, kCTLineTruncationEnd, d);
      if (cut) {
        CFRelease(l);
        l = cut;
        shown = ct_cut(l);
        tw = CTLineGetTypographicBounds(l, &up, &down, &gap);
      }
      CFRelease(d);
      CFRelease(dots);
    }
    float line = ceil(up + down + gap);
    float top = (n->kind == K_TEXT || is_multi_input(n)) ? 0 : roundf((h - line) / 2);
    float dx = align == KTA_CENTER ? MAX(0.f, roundf((w - (float)tw) / 2.f))
             : align == KTA_RIGHT  ? MAX(0.f, roundf(w - (float)tw))
             : 0.f;
    ct_line_bgs(c, l, 0, shown, x + dx, y + top + up, false, bgs, nbg);
    if (has_sel) ct_line_bgs(c, l, 0, shown, x + dx, y + top + up, false, &sel_bg, 1);
    CGContextSetTextPosition(c, x + dx, y + top + up);
    CTLineDraw(l, c);
    CFRelease(l);
  }
  CFRelease(a);
  free(bgs);
  CGContextRestoreGState(c);
}
static void draw_node_text(CGContextRef c, uint32_t id, Node *n, float al) {
  const KStyle *s = style_of(n);
  if (n->kind == K_TEXT || n->kind == K_BUTTON) {
    draw_str(c, n, n->text, n->len, fade(s->fg, al), text_align_of(n, s), al);
    return;
  }
  if (n->kind != K_INPUT || field_native(id)) return;
  if (n->len > 0) {
    if (is_pass_input(n)) {
      uint32_t ml = 0;
      char *m = core_mask_alloc(n->text, n->len, "\xE2\x80\xA2", &ml);
      draw_str(c, n, m, ml, fade(s->fg, al), KTA_LEFT, al);
      free(m);
    } else draw_str(c, n, n->text, n->len, fade(s->fg, al), KTA_LEFT, al);
  } else if (n->hlen > 0) {
    draw_str(c, n, n->hint, n->hlen, fade(hint_color_of(s), al), KTA_LEFT, al);
  }
}
static void draw_svg(CGContextRef c, Node *n, float al) {
  Svg *sv = n->svg;
  const KStyle *s = style_of(n);
  if (!sv || !sv->ncmd || sv->vw <= 0 || sv->vh <= 0 || !(s->fg & 255)) return;
  float x, y, w, h;
  core_inner(n, &x, &y, &w, &h);
  if (w <= 0 || h <= 0) return;
  float sc = fminf(w / sv->vw, h / sv->vh);
  float ox = x + (w - sv->vw * sc) * 0.5f - sv->vx * sc;
  float oy = y + (h - sv->vh * sc) * 0.5f - sv->vy * sc;
  CGMutablePathRef path = CGPathCreateMutable();
  for (uint32_t i = 0; i < sv->ncmd; i++) {
    const SvgCmd *m = &sv->cmds[i];
    switch (m->op) {
    case SVG_M: CGPathMoveToPoint(path, NULL, ox + m->p[4] * sc, oy + m->p[5] * sc); break;
    case SVG_L: CGPathAddLineToPoint(path, NULL, ox + m->p[4] * sc, oy + m->p[5] * sc); break;
    case SVG_C:
      CGPathAddCurveToPoint(path, NULL, ox + m->p[0] * sc, oy + m->p[1] * sc,
                            ox + m->p[2] * sc, oy + m->p[3] * sc, ox + m->p[4] * sc, oy + m->p[5] * sc);
      break;
    case SVG_Z: CGPathCloseSubpath(path); break;
    }
  }
  CGContextSaveGState(c);
  CGColorRef col = color(fade(s->fg, al));
  if (sv->mode & SVG_FILL) {
    CGContextSetFillColorWithColor(c, col);
    CGContextAddPath(c, path);
    if (sv->mode & SVG_EVENODD) CGContextEOFillPath(c);
    else CGContextFillPath(c);
  }
  if (sv->mode & SVG_STROKE) {
    CGContextSetStrokeColorWithColor(c, col);
    CGContextSetLineWidth(c, fmaxf(0.75f, sv->sw * sc));
    CGContextSetLineCap(c, kCGLineCapRound);
    CGContextSetLineJoin(c, kCGLineJoinRound);
    CGContextAddPath(c, path);
    CGContextStrokePath(c);
  }
  CGContextRestoreGState(c);
  CGPathRelease(path);
}
typedef struct {
  CGImageRef cg;
  uint32_t rev;
} MacImgCache;
static CGImageRef mac_decode_image(Node *n) {
  Img *im = n->img;
  if (!im || !im->data || !im->size) return NULL;
  MacImgCache *c = (MacImgCache *)n->view;
  if (c && c->rev == im->rev) return c->cg;
  if (!c) n->view = c = calloc(1, sizeof *c);
  if (c->cg) { CGImageRelease(c->cg); c->cg = NULL; }
  c->rev = im->rev;
  CFDataRef df = CFDataCreateWithBytesNoCopy(NULL, im->data, (CFIndex)im->size, kCFAllocatorNull);
  if (!df) return NULL;
  CGImageSourceRef src = CGImageSourceCreateWithData(df, NULL);
  if (src) {
    c->cg = CGImageSourceCreateImageAtIndex(src, 0, NULL);
    CFRelease(src);
  }
  CFRelease(df);
  return c->cg;
}
static void draw_image(CGContextRef c, Node *n, float rad, float al) {
  CGImageRef cg = mac_decode_image(n);
  if (!cg) return;
  float x, y, w, h;
  core_inner(n, &x, &y, &w, &h);
  if (w <= 0 || h <= 0) return;
  float iw = (float)CGImageGetWidth(cg), ih = (float)CGImageGetHeight(cg);
  if (iw <= 0 || ih <= 0) return;
  float bw = border_of(style_of(n)), ir = fmaxf(0.f, rad - bw), dst[4];
  core_image_fit_rect(n->img->fit, w, h, iw, ih, dst);
  CGContextSaveGState(c);
  if (ir > 0 || n->img->fit == IMG_FIT_COVER) {
    float cr = fminf(ir, fminf(w, h) * 0.5f);
    CGPathRef cp = cr > 0 ? CGPathCreateWithRoundedRect(CGRectMake(x, y, w, h), cr, cr, NULL)
                          : CGPathCreateWithRect(CGRectMake(x, y, w, h), NULL);
    CGContextAddPath(c, cp);
    CGContextClip(c);
    CGPathRelease(cp);
  }
  CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
  if (al < 1) CGContextSetAlpha(c, al);
  CGContextTranslateCTM(c, x + dst[0], y + dst[1] + dst[3]);
  CGContextScaleCTM(c, 1, -1);
  CGContextDrawImage(c, CGRectMake(0, 0, dst[2], dst[3]), cg);
  CGContextRestoreGState(c);
}
// ---------- 自绘表面的画笔 ----------
static CTFontRef surface_font(float size, uint32_t flags) {
  static CTFontRef slant[2][128]; // 系统等宽字体没有斜体，用切变代替
  CTFontRef up = font(size, (flags & SURF_BOLD) != 0, true);
  if (!(flags & SURF_ITALIC)) return up;
  int b = (flags & SURF_BOLD) != 0, i = MIN(127, MAX(1, (int)size));
  CGAffineTransform m = CGAffineTransformMake(1, 0, .2, 1, 0, 0);
  if (!slant[b][i]) slant[b][i] = CTFontCreateCopyWithAttributes(up, 0, &m, NULL);
  return slant[b][i] ?: up;
}
/** 终端图标（Powerline、Nerd Font）用的是私有区码点，系统不会替它找后备字体，得自己从装了的字体里挑一个。没装返回 NULL */
static CTFontRef symbol_font(float size) {
  static NSString *family;
  static bool looked;
  static CTFontRef cache[128];
  if (!looked) {
    looked = true;
    NSArray<NSString *> *all = CFBridgingRelease(CTFontManagerCopyAvailableFontFamilyNames()); // 别用 NSFontManager 查：它会把所有字体载进来，多占 9 MB
    for (NSString *f in all) {
      if (![f containsString:@"Nerd Font"]) continue;
      if (!family || [f hasPrefix:@"Symbols"]) family = f; // 只含图标的那款优先
    }
  }
  int i = MIN(127, MAX(1, (int)size));
  if (family && !cache[i]) cache[i] = CTFontCreateWithName((__bridge CFStringRef)family, size, NULL);
  return cache[i];
}
void plat_surface_cell(float size, float *w, float *h) {
  CTFontRef f = font(size, false, true);
  UniChar m = 'M';
  CGGlyph g = 0;
  CGSize adv = {0, 0};
  CTFontGetGlyphsForCharacters(f, &m, &g, 1);
  CTFontGetAdvancesForGlyphs(f, kCTFontOrientationHorizontal, &g, &adv, 1);
  CGFloat k = g_win.backingScaleFactor > 0 ? g_win.backingScaleFactor : 2;
  *w = (float)(round(adv.width * k) / k); // 对齐到物理像素，否则每列的字清晰度不一样
  *h = (float)ceil(CTFontGetAscent(f) + CTFontGetDescent(f) + CTFontGetLeading(f));
}
void plat_frame(void) {
  if (g_doc) mac_render();
}
void plat_surface_fill(void *g, float x, float y, float w, float h, uint32_t rgba) {
  if (!(rgba & 255)) return;
  CGContextSetFillColorWithColor(g, color(rgba));
  CGContextFillRect(g, CGRectMake(x, y, w, h));
}
void plat_surface_text(void *g, float x, float y, const char *s, uint32_t n, float cell_w, float size, uint32_t flags, uint32_t rgba) {
  enum { BATCH = 256 };
  CGContextRef c = g;
  CTFontRef f = surface_font(size, flags);
  CGFloat base = y + ceil(CTFontGetAscent(f));
  CGContextSaveGState(c);
  CGContextSetTextMatrix(c, CGAffineTransformMakeScale(1, -1));
  CGContextSetFillColorWithColor(c, color(rgba));
  CGGlyph glyphs[BATCH];
  CGPoint at[BATCH];
  uint32_t ng = 0, col = 0;
  float right = x;
  for (uint32_t i = 0; i < n; col++) {
    uint32_t len = 1, cp = (uint8_t)s[i];
    if (cp >= 0xf0) len = 4, cp &= 7;
    else if (cp >= 0xe0) len = 3, cp &= 15;
    else if (cp >= 0xc0) len = 2, cp &= 31;
    if (i + len > n) break;
    for (uint32_t k = 1; k < len; k++) cp = cp << 6 | ((uint8_t)s[i + k] & 63);
    if (cell_w <= 0) len = n;
    float gx = x + (float)col * cell_w;
    UniChar u[2] = {(UniChar)cp, 0};
    CGGlyph gl[2] = {0, 0};
    CFIndex nu = 1;
    if (cp > 0xffff) {
      u[0] = (UniChar)(0xd800 + ((cp - 0x10000) >> 10));
      u[1] = (UniChar)(0xdc00 + ((cp - 0x10000) & 0x3ff));
      nu = 2;
    }
    if (cp == ' ' && cell_w > 0) {
    } else if (cell_w > 0 && CTFontGetGlyphsForCharacters(f, u, gl, nu) && gl[0]) {
      glyphs[ng] = gl[0];
      at[ng++] = CGPointMake(gx, -base); // 文字矩阵把 y 翻了过来
      if (ng == BATCH) {
        CTFontDrawGlyphs(f, glyphs, at, ng, c);
        ng = 0;
      }
    } else { // 等宽字体里没有这个字：交给 CoreText 找后备字体。它靠改文字矩阵来定位，所以攒着的要先画掉，画完再把矩阵改回来，否则后面的字全偏到屏幕外
      if (ng) CTFontDrawGlyphs(f, glyphs, at, ng, c);
      ng = 0;
      bool icon = (cp >= 0xe000 && cp <= 0xf8ff) || (cp >= 0xf0000 && cp <= 0x10ffff);
      CFAttributedStringRef a = attr(s + i, len, icon ? symbol_font(size) ?: f : f, rgba, KTA_LEFT);
      CTLineRef l = CTLineCreateWithAttributedString(a);
      CGContextSetTextPosition(c, gx, base);
      CTLineDraw(l, c);
      CGContextSetTextMatrix(c, CGAffineTransformMakeScale(1, -1));
      if (cell_w <= 0) right = gx + (float)CTLineGetTypographicBounds(l, NULL, NULL, NULL);
      CFRelease(l);
      CFRelease(a);
    }
    i += len;
  }
  if (ng) CTFontDrawGlyphs(f, glyphs, at, ng, c);
  CGContextRestoreGState(c);
  if (cell_w > 0) right = x + (float)col * cell_w;
  if (flags & SURF_UNDERLINE) plat_surface_fill(g, x, (float)base + 2, right - x, 1, rgba);
  if (flags & SURF_STRIKE) plat_surface_fill(g, x, (float)(base - CTFontGetXHeight(f) / 2), right - x, 1, rgba);
}

static void paint_in(CGContextRef c, uint32_t id, NSRect r, float al);
// al：祖先的不透明度乘到这里是多少，直接乘进每种颜色里，不开离屏图层
static void paint(CGContextRef c, uint32_t id, NSRect r, float al) {
  Node *n = &g_nodes[id];
  if (n->flags & NF_HIDE || (al *= alpha_of(n)) < .002f) return;
  float m[5];
  bool moved = core_anim_xform(n, m);
  if (moved) {
    if (m[4] < 1e-3f) return;
    float rot = core_anim_rot(n);
    CGContextSaveGState(c);
    CGContextTranslateCTM(c, m[0] + m[2], m[1] + m[3]);
    CGContextScaleCTM(c, m[4], m[4]);
    if (rot != 0.f) CGContextRotateCTM(c, rot);
    CGContextTranslateCTM(c, -m[0], -m[1]);
    r = rot != 0.f ? NSMakeRect(-1e6, -1e6, 2e6, 2e6)
                   : NSMakeRect(m[0] + (r.origin.x - m[0] - m[2]) / m[4], m[1] + (r.origin.y - m[1] - m[3]) / m[4], r.size.width / m[4], r.size.height / m[4]); // 可见区域换到变形前的坐标，下面照常比
  }
  paint_in(c, id, r, al);
  if (moved) CGContextRestoreGState(c);
}
static void paint_in(CGContextRef c, uint32_t id, NSRect r, float al) {
  Node *n = &g_nodes[id];
  NSRect f = NSMakeRect(n->x, n->y, n->w, n->h);
  bool scrollable = n->vl || n->sc, clip = !scrollable && anim_clips(n);
  bool self_vis = NSIntersectsRect(f, NSInsetRect(r, -2, -2)); // 留 2 DIP 抗锯齿余量
  if (!self_vis && (scrollable || clip || !n->first)) return;
  const KStyle *s = style_of(n);
  float bw = border_of(s), rad = radius_of(s);
  if (self_vis) {
    fill(c, f, rad, fade(bg_of(n), al), bw, fade(n->kind == K_INPUT && id == g_field ? 0x0067c0ff : s->border, al));
    if (n->kind == K_BUTTON && n->hot) {
      if (id == g_down_node) fill(c, f, rad, fade(0x00000024, al), 0, 0);
      else if (!n->hsid) fill(c, f, rad, fade(0x00000010, al), 0, 0);
    }
  }
  if (clip) {
    CGContextSaveGState(c);
    CGContextClipToRect(c, f);
  }
  if (self_vis) {
    draw_node_text(c, id, n, al);
    if (n->kind == K_SVG) draw_svg(c, n, al);
    if (n->kind == K_IMAGE) draw_image(c, n, rad, al);
    if (is_surface(n)) {
      CGContextSaveGState(c);
      CGContextClipToRect(c, f);
      core_surface_paint(id, c, (float[4]){(float)r.origin.x, (float)r.origin.y, (float)r.size.width, (float)r.size.height}, al);
      CGContextRestoreGState(c);
    }
  }
  if (scrollable) {
    float sc = n->vl ? n->vl->scroll : n->sc->scroll;
    float inset = n->sc ? bw : 0;
    NSRect cf = NSInsetRect(f, inset, inset), vis = NSIntersectionRect(r, cf);
    if (!NSIsEmptyRect(vis)) {
      CGContextSaveGState(c);
      CGContextClipToRect(c, cf);
      CGContextTranslateCTM(c, 0, -sc);
      NSRect cr = NSOffsetRect(vis, 0, sc);
      for (uint32_t k = n->first; k; k = g_nodes[k].next) paint(c, k, cr, al);
      CGContextRestoreGState(c);
    }
    float th[4];
    bool act = false;
    if (core_bar_geom(id, NULL, NULL, NULL, th, &act)) {
      fill(c, NSMakeRect(th[0], th[1], th[2], th[3]), th[2] / 2, fade(act ? 0x808080c8 : 0x80808080, al), 0, 0);
    }
    return;
  }
  for (uint32_t k = n->first; k; k = g_nodes[k].next) paint(c, k, r, al);
  if (clip) CGContextRestoreGState(c);
}

// ---------- 无障碍 ----------
@interface KAxNode : NSAccessibilityElement
@property uint32_t node;
@end
@implementation KAxNode
- (BOOL)accessibilityPerformPress {
  return core_ax_press(_node);
}
- (void)setAccessibilityFocused:(BOOL)on {
  if (on && _node < g_cap && g_nodes[_node].used && g_nodes[_node].kind == K_INPUT) field_enter(_node);
}
@end

static NSString *mac_drag_paths(id<NSDraggingInfo> sender) {
  NSArray<NSURL *> *urls = [sender.draggingPasteboard readObjectsForClasses:@[NSURL.class]
                                                                    options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
  if (!urls.count) return nil;
  NSMutableArray<NSString *> *ps = [NSMutableArray arrayWithCapacity:urls.count];
  for (NSURL *u in urls) {
    const char *fsr = u.fileSystemRepresentation;
    if (fsr && fsr[0]) [ps addObject:@(fsr)];
  }
  return ps.count ? [ps componentsJoinedByString:@"\n"] : nil;
}

// ---------- 画布 ----------
// 不用 NSView 自带的画布：只要发生过一次局部重画，CoreAnimation 就改用 GPU 搬旧画面，进程里会多出一份整窗 CPU 副本、
// 一张整窗 IOSurface 和 Metal 的管线缓存。1240×800 @2x 的窗口点一下按钮，峰值从 36 MB 涨到 80 MB。
// 这里自己拿着 IOSurface：画在没上屏的那张上，画完整张换上去，所以看不到半帧；停画 0.5 秒就只留屏幕上那一张。
// 画布和窗口一样大，不和内容一样高：整页滚动时重画可见部分，否则一万像素高的页面光画布就要 100 MB。
#define CANVAS_MAX 3 // 屏幕上一张、正在画一张；系统还没放手上一张时才会用到第三张
#define CANVAS_STALE 8
static void mac_clear_bg(CGContextRef ctx, NSRect r);
static NSView *g_canvas;
bool g_mac_capturing; // 正在截图：走 drawRect 按当前状态现画，不拿屏幕上那张
static IOSurface *cv_surf[CANVAS_MAX];
static CGContextRef cv_ctx[CANVAS_MAX];
static NSRect cv_stale[CANVAS_MAX][CANVAS_STALE]; // 这张画布落后于屏幕的区域，用之前要从屏幕那张补过来
static uint32_t cv_nstale[CANVAS_MAX];
static int cv_front = -1;
static size_t cv_w, cv_h;
static CGFloat cv_scale;
static NSPoint cv_org; // 文档原点在画布里的位置，整页滚动时会变
static CFRunLoopTimerRef cv_idle;

static void canvas_drop(int i) {
  if (cv_ctx[i]) CGContextRelease(cv_ctx[i]);
  cv_ctx[i] = NULL;
  cv_surf[i] = nil;
  cv_nstale[i] = 0;
}
static void on_canvas_idle(CFRunLoopTimerRef t, void *x) {
  for (int i = 0; i < CANVAS_MAX; i++)
    if (i != cv_front) canvas_drop(i);
}
static bool canvas_make(int i) {
  IOSurface *s = [[IOSurface alloc] initWithProperties:@{
    IOSurfacePropertyKeyWidth : @(cv_w),
    IOSurfacePropertyKeyHeight : @(cv_h),
    IOSurfacePropertyKeyBytesPerElement : @4,
    IOSurfacePropertyKeyPixelFormat : @((uint32_t)'BGRA')
  }];
  if (!s) return false;
  CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CFPropertyListRef tag = CGColorSpaceCopyPropertyList(cs);
  if (tag) { // 不标色彩空间，广色域屏幕上颜色会偏艳
    IOSurfaceSetValue((__bridge IOSurfaceRef)s, kIOSurfaceColorSpace, tag);
    CFRelease(tag);
  }
  CGContextRef c = CGBitmapContextCreate(s.baseAddress, cv_w, cv_h, 8, s.bytesPerRow, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
  CGColorSpaceRelease(cs);
  if (!c) return false;
  CGContextSetAllowsFontSmoothing(c, false);
  CGContextSetShouldSmoothFonts(c, false);
  CGContextTranslateCTM(c, 0, (CGFloat)cv_h);
  CGContextScaleCTM(c, cv_scale, -cv_scale);
  cv_surf[i] = s;
  cv_ctx[i] = c;
  cv_nstale[i] = 1;
  cv_stale[i][0] = NSMakeRect(0, 0, cv_w / cv_scale, cv_h / cv_scale);
  return true;
}
static void canvas_mark(int i, NSRect r) {
  uint32_t n = cv_nstale[i];
  if (n < CANVAS_STALE) cv_stale[i][cv_nstale[i]++] = r;
  else cv_stale[i][n - 1] = NSUnionRect(cv_stale[i][n - 1], r);
}
static void canvas_copy(int from, int to, NSRect r) {
  size_t x0 = (size_t)MAX(0., floor(NSMinX(r) * cv_scale)), y0 = (size_t)MAX(0., floor(NSMinY(r) * cv_scale));
  size_t x1 = MIN(cv_w, (size_t)MAX(0., ceil(NSMaxX(r) * cv_scale))), y1 = MIN(cv_h, (size_t)MAX(0., ceil(NSMaxY(r) * cv_scale)));
  if (x1 <= x0) return;
  size_t sb = (size_t)cv_surf[from].bytesPerRow, db = (size_t)cv_surf[to].bytesPerRow;
  const uint8_t *s = cv_surf[from].baseAddress;
  uint8_t *d = cv_surf[to].baseAddress;
  for (size_t y = y0; y < y1; y++) memcpy(d + y * db + x0 * 4, s + y * sb + x0 * 4, (x1 - x0) * 4);
}
static NSPoint canvas_origin(void) { return [g_canvas convertPoint:NSZeroPoint fromView:g_doc]; }
static bool canvas_outdated(void) { // 窗口大小、缩放、整页滚动位置变了，旧画面不能再局部修补
  NSSize z = g_canvas.bounds.size;
  CGFloat k = g_win.backingScaleFactor;
  return cv_front < 0 || k != cv_scale || (size_t)llround(z.width * k) != cv_w || (size_t)llround(z.height * k) != cv_h || !NSEqualPoints(canvas_origin(), cv_org);
}
static void canvas_present(const KDamage *dmg) {
  NSSize z = g_canvas.bounds.size;
  CGFloat k = g_win.backingScaleFactor;
  size_t pw = (size_t)llround(z.width * k), ph = (size_t)llround(z.height * k);
  if (!pw || !ph) return;
  bool full = dmg->full || canvas_outdated();
  if (pw != cv_w || ph != cv_h || k != cv_scale) {
    for (int i = 0; i < CANVAS_MAX; i++) canvas_drop(i); // 屏幕上那张由图层继续留着，换上新的才放
    cv_front = -1;
    cv_w = pw;
    cv_h = ph;
    cv_scale = k;
  }
  cv_org = canvas_origin();
  int to = -1;
  for (int i = 0; i < CANVAS_MAX && to < 0; i++)
    if (i != cv_front && cv_surf[i] && !cv_surf[i].inUse) to = i;
  for (int i = 0; i < CANVAS_MAX && to < 0; i++)
    if (i != cv_front && !cv_surf[i] && canvas_make(i)) to = i;
  if (to < 0) to = (cv_front + 1) % CANVAS_MAX;
  if (!cv_surf[to]) return;
  IOSurface *s = cv_surf[to];
  CGContextRef c = cv_ctx[to];
  [s lockWithOptions:0 seed:nil];
  if (!full && cv_nstale[to]) {
    IOSurface *was = cv_surf[cv_front];
    [was lockWithOptions:kIOSurfaceLockReadOnly seed:nil];
    for (uint32_t i = 0; i < cv_nstale[to]; i++) canvas_copy(cv_front, to, cv_stale[to][i]);
    [was unlockWithOptions:kIOSurfaceLockReadOnly seed:nil];
  }
  cv_nstale[to] = 0;
  NSRect whole = NSMakeRect(0, 0, z.width, z.height);
  for (uint32_t i = 0; i < (full ? 1u : dmg->count); i++) {
    NSRect r = full ? whole : NSIntersectionRect(whole, NSMakeRect(dmg->rects[i][0] + cv_org.x, dmg->rects[i][1] + cv_org.y, dmg->rects[i][2], dmg->rects[i][3]));
    if (NSIsEmptyRect(r)) continue;
    CGContextSaveGState(c);
    CGContextClipToRect(c, r);
    mac_clear_bg(c, r);
    CGContextTranslateCTM(c, cv_org.x, cv_org.y);
    if (g_cap) paint(c, 1, NSOffsetRect(r, -cv_org.x, -cv_org.y), 1);
    CGContextRestoreGState(c);
    for (int j = 0; j < CANVAS_MAX; j++)
      if (j != to && cv_surf[j]) canvas_mark(j, r);
  }
  [s unlockWithOptions:0 seed:nil];
  cv_front = to;
  g_canvas.layer.contentsScale = k;
  g_canvas.layer.contents = s;
  g_draws++;
  if (!cv_idle) {
    cv_idle = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 1e9, 1e9, 0, 0, on_canvas_idle, NULL);
    CFRunLoopAddTimer(CFRunLoopGetMain(), cv_idle, kCFRunLoopCommonModes);
  }
  CFRunLoopTimerSetNextFireDate(cv_idle, CFAbsoluteTimeGetCurrent() + .5);
}
@interface KCanvas : NSView
@end
@implementation KCanvas
- (BOOL)isFlipped { return YES; }
- (NSView *)hitTest:(NSPoint)p { return nil; }
- (BOOL)wantsUpdateLayer { return !g_mac_capturing; }
- (void)updateLayer {
  if (cv_front >= 0) self.layer.contents = cv_surf[cv_front];
}
- (void)drawRect:(NSRect)r {
  if (!g_cap) return;
  CGContextRef c = NSGraphicsContext.currentContext.CGContext;
  NSPoint o = canvas_origin();
  CGContextSaveGState(c);
  CGContextTranslateCTM(c, o.x, o.y);
  paint(c, 1, NSOffsetRect(r, -o.x, -o.y), 1);
  CGContextRestoreGState(c);
  g_draws++;
}
@end

#ifdef KUAW_WITH_EXT
static NSString *g_marked; // 自绘表面里正在组的拼音。输入框的归系统控件管，不在这里
static uint32_t g_marked_for;
@interface KView : NSView <NSTextFieldDelegate, NSWindowDelegate, NSDraggingDestination, NSTextInputClient> // 少了最后这个协议，系统就不会把输入法接过来
#else
@interface KView : NSView <NSTextFieldDelegate, NSWindowDelegate, NSDraggingDestination>
#endif
@end
@implementation KView {
  NSArray *_ax;
  NSTrackingArea *_track;
}
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }
// 这一层只收事件、挂输入框和 WebView，画面在下面的 g_canvas 上。不实现 drawRect，系统就不会给它再配一张画布
- (BOOL)wantsUpdateLayer { return YES; }
- (void)updateLayer {}
- (void)stale { _ax = nil; }
// 无障碍树只在有人来问时才建，内容变了就作废；底层由 core_ax_collect 统一产出，双端与无头宿主零分叉
- (NSArray *)accessibilityChildren {
  if (_ax) return _ax;
  NSMutableArray *a = [NSMutableArray array];
  AxItem *items = NULL;
  uint32_t count = core_ax_collect(&items);
  for (uint32_t k = 0; k < count; k++) {
    const AxItem *it = &items[k];
    if (it->id == g_field && it->role == AX_INPUT) {
      id tf = NSAccessibilityUnignoredDescendant(active_tf());
      if (tf) [a addObject:tf];
      continue;
    }
    NSAccessibilityRole role = NSAccessibilityStaticTextRole;
    switch (it->role) {
    case AX_BUTTON: role = NSAccessibilityButtonRole; break;
    case AX_INPUT: role = it->multi ? NSAccessibilityTextAreaRole : NSAccessibilityTextFieldRole; break;
    case AX_IMAGE: role = NSAccessibilityImageRole; break;
    case AX_SPLITTER: role = NSAccessibilitySplitterRole; break;
    default: role = NSAccessibilityStaticTextRole; break;
    }
    NSString *lbl = str(it->label ?: "", (uint32_t)strlen(it->label ?: ""));
    KAxNode *e = [KAxNode accessibilityElementWithRole:role frame:NSZeroRect label:nil parent:self];
    e.node = it->id;
    if (it->role == AX_BUTTON) {
      e.accessibilityTitle = lbl;
      e.accessibilityLabel = lbl;
    } else if (it->role == AX_INPUT) {
      if (lbl.length) e.accessibilityLabel = lbl;
      if (it->hint && it->hint[0]) e.accessibilityPlaceholderValue = str(it->hint, (uint32_t)strlen(it->hint));
      e.accessibilityValue = str(it->value ?: "", (uint32_t)strlen(it->value ?: ""));
      if (it->pass) e.accessibilitySubrole = NSAccessibilitySecureTextFieldSubrole;
    } else if (it->role == AX_IMAGE) {
      e.accessibilityLabel = lbl;
    } else if (it->role == AX_SPLITTER) {
      e.accessibilityLabel = lbl;
      e.accessibilityValue = str(it->value ?: "", (uint32_t)strlen(it->value ?: ""));
    } else {
      e.accessibilityValue = lbl;
    }
    NSRect r = NSMakeRect(it->x, it->y, it->w, it->h);
    r.origin.y = self.bounds.size.height - NSMaxY(r);
    e.accessibilityFrameInParentSpace = r;
    [a addObject:e];
  }
  core_ax_free(items, count);
  return _ax = a;
}
// ---------- 鼠标键盘 ----------
- (void)syncCursor:(NSPoint)p {
  switch (core_cursor(p.x, p.y)) {
  case CUR_IBEAM: [NSCursor.IBeamCursor set]; break;
  case CUR_COL_RESIZE: [NSCursor.resizeLeftRightCursor set]; break;
  case CUR_ROW_RESIZE: [NSCursor.resizeUpDownCursor set]; break;
  default: [NSCursor.arrowCursor set]; break;
  }
}
- (void)updateTrackingAreas {
  [super updateTrackingAreas];
  if (_track) [self removeTrackingArea:_track];
  _track = [[NSTrackingArea alloc] initWithRect:NSZeroRect options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect owner:self userInfo:nil];
  [self addTrackingArea:_track];
}
- (void)mouseMoved:(NSEvent *)e {
  NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
  bool nl = false;
  if (core_pointer_move(p.x, p.y, &nl) || nl) mac_render();
  [self syncCursor:p];
}
- (void)mouseDragged:(NSEvent *)e {
  NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
  bool nl = false;
  if (core_pointer_move(p.x, p.y, &nl) || nl) mac_render();
  [self syncCursor:p];
}
- (void)mouseExited:(NSEvent *)e {
  core_pointer_leave();
  mac_render();
  [NSCursor.arrowCursor set];
}
- (void)rightMouseDown:(NSEvent *)e {
  NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
  core_context(p.x, p.y);
}
static uint32_t mac_mods(NSEventModifierFlags f) {
  uint32_t m = 0;
  if (f & NSEventModifierFlagControl) m |= KMOD_CTRL;
  if (f & NSEventModifierFlagCommand) m |= KMOD_META | KMOD_PRIMARY;
  if (f & NSEventModifierFlagOption) m |= KMOD_ALT;
  if (f & NSEventModifierFlagShift) m |= KMOD_SHIFT;
  return m;
}
- (void)mouseDown:(NSEvent *)e {
  if (e.modifierFlags & NSEventModifierFlagControl) {
    [self rightMouseDown:e];
    return;
  }
  core_set_mods(mac_mods(e.modifierFlags));
  NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
  uint32_t id = 0;
  bool nl = false;
  int act = core_pointer_down(p.x, p.y, &id, &nl);
  if (act == DOWN_INPUT) {
    field_enter(id);
    mac_flush_damage();
    [g_win displayIfNeeded];
    if (g_field == id) [mac_editor() mouseDown:e];
    return;
  }
  mac_render();
  [self syncCursor:p];
}
- (void)mouseUp:(NSEvent *)e {
  core_set_mods(mac_mods(e.modifierFlags));
  NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
  core_pointer_up(p.x, p.y);
  core_set_mods(0);
  mac_render();
  [self syncCursor:p];
}
- (void)scrollWheel:(NSEvent *)e {
  NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
  float d = e.scrollingDeltaY * (e.hasPreciseScrollingDeltas ? 1 : 20);
  if (core_wheel(p.x, p.y, -d)) mac_render();
  else [super scrollWheel:e];
}
static const char *mac_key_name(NSEvent *e, char buf[16]) {
  switch (e.keyCode) {
  case 48: return "Tab";
  case 36: case 76: return "Enter";
  case 53: return "Escape";
  case 49: return "Space";
  case 51: return "Backspace";
  case 117: return "Delete";
  case 126: return "ArrowUp";
  case 125: return "ArrowDown";
  case 123: return "ArrowLeft";
  case 124: return "ArrowRight";
  case 116: return "PageUp";
  case 121: return "PageDown";
  case 115: return "Home";
  case 119: return "End";
  case 122: return "F1";
  case 120: return "F2";
  case 99: return "F3";
  case 118: return "F4";
  case 96: return "F5";
  case 97: return "F6";
  case 98: return "F7";
  case 100: return "F8";
  case 101: return "F9";
  case 109: return "F10";
  case 103: return "F11";
  case 111: return "F12";
  }
  NSString *s = e.charactersIgnoringModifiers.lowercaseString;
  if (s.length == 1) {
    unichar ch = [s characterAtIndex:0];
    if (ch > 0x20 && ch < 0x7f) {
      buf[0] = (char)ch;
      buf[1] = 0;
      return buf;
    }
  }
  return NULL;
}
- (BOOL)performKeyEquivalent:(NSEvent *)e {
  if (!(e.modifierFlags & NSEventModifierFlagCommand)) return [super performKeyEquivalent:e];
  char buf[16];
  const char *k = mac_key_name(e, buf);
  if (!k) return [super performKeyEquivalent:e];
  // 保留系统应用级菜单热键（⌘Q/⌘W/⌘H/⌘M），以及输入框获焦态下的系统编辑热键（⌘A/C/V/X/Z）
  if (k[1] == 0 && (k[0] == 'q' || k[0] == 'w' || k[0] == 'h' || k[0] == 'm')) return [super performKeyEquivalent:e];
  if (g_field && k[1] == 0 && (k[0] == 'a' || k[0] == 'c' || k[0] == 'v' || k[0] == 'x' || k[0] == 'z')) return [super performKeyEquivalent:e];
  if (core_key(k, mac_mods(e.modifierFlags))) {
    mac_render();
    return YES;
  }
  return [super performKeyEquivalent:e];
}
#ifdef KUAW_WITH_EXT
// ---------- 自绘表面的键盘与输入法 ----------
- (NSTextInputContext *)inputContext { return g_surface ? super.inputContext : nil; } // 没有表面拿着焦点时，别让系统以为这里能打字
- (void)surfaceKey:(NSEvent *)e {
  if (!g_marked.length) { // 正在组词时所有按键先归输入法：方向键是选词，回车是上屏
    char buf[16];
    NSString *t = e.characters ?: @"";
    unichar c0 = t.length ? [t characterAtIndex:0] : 0;
    bool typed = c0 >= 0x20 && c0 != 0x7f && !(c0 >= 0xf700 && c0 <= 0xf8ff); // 方向键、F1 这些，系统用私有区字符表示
    KKey k = {.name = mac_key_name(e, buf) ?: "", .text = typed ? t.UTF8String : "", .mods = mac_mods(e.modifierFlags), .repeat = e.isARepeat};
    if (core_surface_key(&k) != SURF_KEY_TEXT) return;
  }
  [self interpretKeyEvents:@[ e ]];
}
- (void)insertText:(id)s replacementRange:(NSRange)r {
  NSString *t = [s isKindOfClass:NSAttributedString.class] ? [s string] : s;
  if (g_marked) core_surface_preedit("", 0);
  g_marked = nil;
  const char *u = t.UTF8String ?: "";
  core_surface_text(u, (uint32_t)strlen(u));
}
- (void)setMarkedText:(id)s selectedRange:(NSRange)sel replacementRange:(NSRange)r {
  NSString *t = [s isKindOfClass:NSAttributedString.class] ? [s string] : s;
  g_marked = t.length ? [t copy] : nil;
  g_marked_for = g_surface;
  const char *u = t.UTF8String ?: "";
  core_surface_preedit(u, (uint32_t)strlen(u));
}
- (void)unmarkText {
  if (g_marked) core_surface_preedit("", 0);
  g_marked = nil;
}
- (BOOL)hasMarkedText { return g_marked.length > 0; }
- (NSRange)markedRange { return g_marked.length ? NSMakeRange(0, g_marked.length) : NSMakeRange(NSNotFound, 0); }
- (NSRange)selectedRange { return NSMakeRange(0, 0); }
- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)r actualRange:(NSRangePointer)a { return nil; }
- (NSArray<NSAttributedStringKey> *)validAttributesForMarkedText { return @[]; }
- (NSUInteger)characterIndexForPoint:(NSPoint)p { return 0; }
- (NSRect)firstRectForCharacterRange:(NSRange)r actualRange:(NSRangePointer)a {
  float b[4];
  if (!core_surface_caret(b)) return NSZeroRect;
  return [self.window convertRectToScreen:[self convertRect:NSMakeRect(b[0], b[1], b[2], b[3]) toView:nil]];
}
- (void)doCommandBySelector:(SEL)s {} // 默认实现会响提示音
#endif
- (void)paste:(id)sender {
  if (g_surface && core_key("v", KMOD_META | KMOD_PRIMARY)) mac_render();
}
- (void)keyDown:(NSEvent *)e {
#ifdef KUAW_WITH_EXT
  if (g_surface) {
    [self surfaceKey:e];
    mac_render();
    return;
  }
#endif
  char buf[16];
  const char *k = mac_key_name(e, buf);
  if (k && core_key(k, mac_mods(e.modifierFlags))) mac_render();
  // 未消费的按键不传给 super，避免 AppKit 触发系统提示音
}
- (void)copy:(id)sender {
  (void)sender;
  if (core_key("c", KMOD_META | KMOD_PRIMARY)) mac_render();
}
- (void)selectAll:(id)sender {
  (void)sender;
  if (core_key("a", KMOD_META | KMOD_PRIMARY)) mac_render();
}
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
  NSString *joined = mac_drag_paths(sender);
  if (!joined) return NSDragOperationNone;
  NSPoint p = [self convertPoint:sender.draggingLocation fromView:nil];
  const char *u = joined.UTF8String ?: "";
  core_file_drop(DROP_OVER, (float)p.x, (float)p.y, u, (uint32_t)strlen(u));
  return NSDragOperationCopy;
}
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender {
  NSString *joined = mac_drag_paths(sender);
  if (!joined) return NSDragOperationNone;
  NSPoint p = [self convertPoint:sender.draggingLocation fromView:nil];
  const char *u = joined.UTF8String ?: "";
  core_file_drop(DROP_OVER, (float)p.x, (float)p.y, u, (uint32_t)strlen(u));
  return NSDragOperationCopy;
}
- (void)draggingExited:(id<NSDraggingInfo>)sender {
  NSPoint p = sender ? [self convertPoint:sender.draggingLocation fromView:nil] : NSZeroPoint;
  core_file_drop(DROP_LEAVE, (float)p.x, (float)p.y, "", 0);
}
- (BOOL)performDraggingOperation:(id<NSDraggingInfo>)sender {
  NSString *joined = mac_drag_paths(sender);
  if (!joined) return NO;
  NSPoint p = [self convertPoint:sender.draggingLocation fromView:nil];
  const char *u = joined.UTF8String ?: "";
  core_file_drop(DROP_DROP, (float)p.x, (float)p.y, u, (uint32_t)strlen(u));
  return YES;
}
// ---------- 输入框代理 ----------
- (void)controlTextDidChange:(NSNotification *)x {
  field_changed();
  if (g_field_veiled) mac_flush_damage();
}
- (void)controlTextDidEndEditing:(NSNotification *)x {
  if (!g_switching) {
    field_leave(true);
    mac_flush_damage();
  }
}
- (BOOL)control:(NSControl *)c textView:(NSTextView *)t doCommandBySelector:(SEL)s {
  if (s == @selector(insertTab:) || s == @selector(insertBacktab:)) {
    if (core_key("Tab", s == @selector(insertBacktab:) ? KMOD_SHIFT : 0)) mac_render();
    return YES;
  }
  if (s == @selector(cancelOperation:)) {
    if (core_key("Escape", 0)) mac_render();
    return YES;
  }
  if (s == @selector(insertNewline:)) {
    if (g_field && is_multi_input(&g_nodes[g_field])) [t insertNewlineIgnoringFieldEditor:nil];
    else if (core_key("Enter", 0)) mac_render();
    return YES;
  }
  return NO;
}
- (void)windowDidResize:(NSNotification *)n { mac_render(); }
- (void)windowDidChangeBackingProperties:(NSNotification *)n {
  core_scale(g_win.backingScaleFactor);
  mac_render();
}
- (BOOL)windowShouldClose:(NSWindow *)sender { return mac_should_close(sender) ? YES : NO; }
- (void)windowWillClose:(NSNotification *)n { [NSApp terminate:nil]; }
@end

static void setup_tf(NSTextField *tf, id<NSTextFieldDelegate> del) {
  tf.bordered = NO;
  tf.drawsBackground = NO;
  tf.focusRingType = NSFocusRingTypeNone;
  tf.usesSingleLineMode = YES;
  tf.cell.scrollable = YES;
  tf.delegate = del;
}
static NSSecureTextField *ensure_secure(void) {
  if (!g_secure) {
    g_secure = [NSSecureTextField textFieldWithString:@""];
    setup_tf(g_secure, (KView *)g_doc);
    g_secure.hidden = YES;
    [g_clip addSubview:g_secure];
  }
  return g_secure;
}
bool plat_edit_composing(void) { return mac_editor().hasMarkedText; }
void plat_edit_end_composition(bool commit) {
  NSTextView *e = mac_editor();
  if (!e) return;
  if (!commit) [e setMarkedText:@"" selectedRange:NSMakeRange(0, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
  [e unmarkText];
  [e.inputContext discardMarkedText];
}
char *plat_edit_get(uint32_t *n) {
  NSTextField *tf = active_tf();
  NSTextView *e = (NSTextView *)tf.currentEditor;
  const char *s = (e ? e.string : tf.stringValue).UTF8String;
  *n = (uint32_t)strlen(s);
  return strdup(s);
}
void plat_edit_set(const char *s, uint32_t n) { // 光标尽量留在原位
  NSString *t = str(s, n);
  NSTextField *tf = active_tf();
  NSTextView *e = (NSTextView *)tf.currentEditor;
  NSRange r = e ? e.selectedRange : NSMakeRange(0, 0);
  tf.stringValue = t;
  e = (NSTextView *)tf.currentEditor;
  if (!e) return;
  r.location = MIN(r.location, t.length);
  r.length = MIN(r.length, t.length - r.location);
  e.selectedRange = r;
  [e.undoManager removeAllActions]; // 别让撤销串到上一个输入框
}
bool plat_edit_show(uint32_t id, const float box[4], const float clip[4], bool restyle) {
  Node *n = &g_nodes[id];
  const KStyle *s = style_of(n);
  NSRect c = NSIntersectionRect(NSMakeRect(box[0], box[1], box[2], box[3]), NSMakeRect(clip[0], clip[1], clip[2], clip[3]));
  if (NSIsEmptyRect(NSIntersectionRect(c, g_doc.visibleRect))) return false;
  bool multi = is_multi_input(n), pass = is_pass_input(n);
  static bool was_multi;
  if (pass) ensure_secure();
  if (pass != g_active_secure || multi != was_multi) {
    g_switching = true;
    if (mac_editor()) [g_win makeFirstResponder:g_doc];
    g_switching = false;
    g_active_secure = pass;
    was_multi = multi;
    g_edit.hidden = pass;
    if (g_secure) g_secure.hidden = !pass;
    if (!pass) {
      g_edit.usesSingleLineMode = !multi;
      g_edit.cell.scrollable = !multi;
      g_edit.cell.wraps = multi;
    }
    restyle = true;
  } else {
    g_edit.hidden = pass;
    if (g_secure) g_secure.hidden = !pass;
  }
  NSTextField *tf = active_tf();
  if (restyle) {
    tf.font = (__bridge NSFont *)font_for(s);
    tf.textColor = [NSColor colorWithCGColor:color(s->fg)];
    if (n->hlen) {
      CFAttributedStringRef ph = attr(n->hint, n->hlen, font_for(s), hint_color_of(s), KTA_LEFT);
      tf.placeholderAttributedString = (__bridge NSAttributedString *)ph;
      CFRelease(ph);
    } else tf.placeholderString = @"";
  }
  float x, y, w, h, line = ceilf(tf.font.ascender - tf.font.descender + tf.font.leading);
  core_inner(n, &x, &y, &w, &h);
  if (!NSEqualRects(g_clip.frame, c)) g_clip.frame = c;
  // 系统文本框左右各自留 2，往外扩 2，和自己画的文字才重合
  NSRect f = multi ? NSMakeRect(x - 2, box[1] + (y - n->y), w + 4, h) : NSMakeRect(x - 2, box[1] + (y - n->y) + roundf((h - line) / 2), w + 4, line);
  f = NSOffsetRect(f, -c.origin.x, -c.origin.y);
  if (!NSEqualRects(tf.frame, f)) tf.frame = f;
  g_clip.hidden = NO;
  if (g_clip.alphaValue < 1) g_clip.alphaValue = 1;
  if (!tf.currentEditor) {
    tf.stringValue = str(n->text ?: "", n->len);
    [g_win makeFirstResponder:tf];
    ((NSTextView *)tf.currentEditor).selectedRange = NSMakeRange(tf.stringValue.length, 0);
  }
  ((NSTextView *)tf.currentEditor).insertionPointColor = tf.textColor;
  return true;
}
void plat_edit_hide(void) {
  if (g_field) { // 只是遮一下。设 hidden 会让 AppKit 把焦点收走，半截拼音就没了
    g_clip.alphaValue = 0;
    return;
  }
  if (mac_editor()) [g_win makeFirstResponder:g_doc];
  g_clip.hidden = YES;
}
void plat_destroy(uint32_t id) {
  MacImgCache *c = (MacImgCache *)g_nodes[id].view;
  if (!c) return;
  if (c->cg) CGImageRelease(c->cg);
  free(c);
  g_nodes[id].view = NULL;
}
void plat_damage(uint32_t id) { (void)id; }

// ---------- 原生桌面能力（剪贴板 / 弹出菜单 / 文件选择框 / 状态栏托盘 / 全局热键 / 窗口控制）----------
extern bool st_spy;
static NSString *g_mock_menu, *g_mock_dialog, *g_last_menu, *g_mem_clip, *g_last_tray;
static NSStatusItem *g_status_item;
static NSSound *g_active_sound;
static uint32_t g_tray_flags, g_mac_titlebar;
static bool g_force_quit, g_logical_vis = true, g_logical_max, g_logical_full, g_has_logical_pos, g_logical_topmost;
static float g_logical_x = 120.f, g_logical_y = 80.f, g_mac_min_w = 320.f, g_mac_min_h = 200.f;
static bool headless_mode(void) { return st_spy || getenv("KUAW_REPL") != NULL || getenv("KUAW_HIDDEN") != NULL; }
static NSMenu *menu(void);

@interface KMenuTarget : NSObject
@property(copy) NSString *picked;
- (void)pick:(NSMenuItem *)sender;
@end
@implementation KMenuTarget
- (void)pick:(NSMenuItem *)sender { _picked = sender.representedObject; }
@end

@interface KTrayTarget : NSObject
- (void)activateTray:(id)sender;
- (void)pickTray:(NSMenuItem *)sender;
@end
@implementation KTrayTarget
- (void)activateTray:(id)sender {
  (void)sender;
  host_emit(EV_TRAY, 0, TRAY_EV_ACTIVATE, "", 0);
}
- (void)pickTray:(NSMenuItem *)sender {
  NSString *itemId = sender.representedObject ?: @"";
  const char *u = itemId.UTF8String ?: "";
  host_emit(EV_TRAY, 0, TRAY_EV_MENU, u, (uint32_t)strlen(u));
}
@end
static KTrayTarget *g_tray_target;

@interface KAppMenuTarget : NSObject
- (void)pickAppMenu:(NSMenuItem *)sender;
@end
@implementation KAppMenuTarget
- (void)pickAppMenu:(NSMenuItem *)sender {
  NSString *itemId = sender.representedObject ?: @"";
  const char *u = itemId.UTF8String ?: "";
  host_emit(EV_APP_MENU, 0, 1, u, (uint32_t)strlen(u));
}
@end
static KAppMenuTarget *g_app_menu_target;

static void mac_apply_shortcut(NSMenuItem *it, NSString *sc) {
  if (!sc.length) return;
  NSEventModifierFlags mask = 0;
  NSString *key = @"";
  for (NSString *raw in [sc componentsSeparatedByString:@"+"]) {
    NSString *p = [raw stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
    NSString *low = p.lowercaseString;
    if ([low isEqualToString:@"mod"] || [low isEqualToString:@"cmd"] || [low isEqualToString:@"meta"] || [low isEqualToString:@"command"]) mask |= NSEventModifierFlagCommand;
    else if ([low isEqualToString:@"shift"]) mask |= NSEventModifierFlagShift;
    else if ([low isEqualToString:@"alt"] || [low isEqualToString:@"opt"] || [low isEqualToString:@"option"]) mask |= NSEventModifierFlagOption;
    else if ([low isEqualToString:@"ctrl"] || [low isEqualToString:@"control"]) mask |= NSEventModifierFlagControl;
    else if ([low isEqualToString:@"enter"] || [low isEqualToString:@"return"]) key = @"\r";
    else if ([low isEqualToString:@"backspace"]) key = [NSString stringWithFormat:@"%C", (unichar)NSBackspaceCharacter];
    else if (p.length == 1) key = p.lowercaseString;
  }
  if (key.length) {
    it.keyEquivalent = key;
    it.keyEquivalentModifierMask = mask;
  }
}
static NSMenu *mac_build_menu_from_spec(NSString *spec) {
  if (!spec.length) return menu();
  if (!g_app_menu_target) g_app_menu_target = [KAppMenuTarget new];
  NSMenu *bar = [NSMenu new];
  NSMutableArray<NSString *> *order = [NSMutableArray array];
  NSMutableDictionary<NSString *, NSMenu *> *subs = [NSMutableDictionary dictionary];
  for (NSString *line in [spec componentsSeparatedByString:@"\n"]) {
    if (!line.length) continue;
    NSArray<NSString *> *parts = [line componentsSeparatedByString:@"\t"];
    if (parts.count < 4) continue;
    NSString *sec = parts[0].length ? parts[0] : @"App";
    NSMenu *sub = subs[sec];
    if (!sub) {
      sub = [[NSMenu alloc] initWithTitle:sec];
      sub.autoenablesItems = NO;
      subs[sec] = sub;
      [order addObject:sec];
    }
    int fl = parts[2].intValue;
    if (fl & MENU_SEP) {
      [sub addItem:[NSMenuItem separatorItem]];
      continue;
    }
    NSString *itemId = parts[1];
    NSString *lbl = parts[3];
    NSString *sc = parts.count >= 5 ? parts[4] : @"";
    SEL roleSel = nil;
    if ([itemId isEqualToString:@"@role:hide"]) roleSel = @selector(hide:);
    else if ([itemId isEqualToString:@"@role:quit"]) roleSel = @selector(terminate:);
    else if ([itemId isEqualToString:@"@role:undo"]) roleSel = NSSelectorFromString(@"undo:");
    else if ([itemId isEqualToString:@"@role:redo"]) roleSel = NSSelectorFromString(@"redo:");
    else if ([itemId isEqualToString:@"@role:cut"]) roleSel = @selector(cut:);
    else if ([itemId isEqualToString:@"@role:copy"]) roleSel = @selector(copy:);
    else if ([itemId isEqualToString:@"@role:paste"]) roleSel = @selector(paste:);
    else if ([itemId isEqualToString:@"@role:selectAll"]) roleSel = @selector(selectAll:);
    else if ([itemId isEqualToString:@"@role:minimize"]) roleSel = @selector(performMiniaturize:);
    else if ([itemId isEqualToString:@"@role:close"]) roleSel = @selector(performClose:);
    NSMenuItem *it = [[NSMenuItem alloc] initWithTitle:lbl action:(roleSel ?: @selector(pickAppMenu:)) keyEquivalent:@""];
    if (!roleSel) {
      it.representedObject = itemId;
      it.target = g_app_menu_target;
    }
    it.enabled = !(fl & MENU_DISABLED);
    if (fl & MENU_CHECKED) it.state = NSControlStateValueOn;
    mac_apply_shortcut(it, sc);
    [sub addItem:it];
  }
  if (!order.count) return menu();
  for (NSString *sec in order) {
    NSMenuItem *top = [[NSMenuItem alloc] initWithTitle:sec action:nil keyEquivalent:@""];
    top.submenu = subs[sec];
    [bar addItem:top];
  }
  return bar;
}
typedef struct { uint32_t eventClass, eventKind; } MacEventTypeSpec;
typedef struct { uint32_t signature, id; } MacEventHotKeyID;
typedef void *(*FnGetDisp)(void);
typedef int32_t (*FnInstHdr)(void *, int32_t (*)(void *, void *, void *), uint32_t, const MacEventTypeSpec *, void *, void **);
typedef int32_t (*FnRegHK)(uint32_t, uint32_t, MacEventHotKeyID, void *, uint32_t, void **);
typedef int32_t (*FnUnregHK)(void *);
typedef int32_t (*FnGetEvParam)(void *, uint32_t, uint32_t, uint32_t *, uint32_t, uint32_t *, void *);
typedef struct { bool active; uint32_t mods; char key[24]; void *ref; } MacGlobalKey;
static MacGlobalKey g_mac_gkeys[GKEY_MAX_SLOTS + 1];
static FnGetDisp fn_get_disp;
static FnInstHdr fn_inst_hdr;
static FnRegHK fn_reg_hk;
static FnUnregHK fn_unreg_hk;
static FnGetEvParam fn_get_ev_param;
static bool g_carbon_inited, g_carbon_ok;

static int32_t on_carbon_hotkey(void *next, void *ev, void *ud) {
  (void)next; (void)ud;
  if (!fn_get_ev_param) return -9874;
  MacEventHotKeyID hkid = {0, 0};
  if (fn_get_ev_param(ev, 0x2d2d2d2du, 0x686b6964u, NULL, (uint32_t)sizeof hkid, NULL, &hkid) == 0 &&
      hkid.signature == 0x4b554157u && hkid.id >= 1 && hkid.id <= GKEY_MAX_SLOTS && g_mac_gkeys[hkid.id].active) {
    const MacGlobalKey *gk = &g_mac_gkeys[hkid.id];
    host_emit(EV_GLOBAL_KEY, hkid.id, gk->mods, gk->key, (uint32_t)strlen(gk->key));
    return 0;
  }
  return -9874;
}
static bool ensure_carbon_hotkey(void) {
  if (g_carbon_inited) return g_carbon_ok;
  g_carbon_inited = true;
  void *lib = dlopen("/System/Library/Frameworks/Carbon.framework/Carbon", RTLD_LAZY | RTLD_LOCAL);
  if (!lib) return false;
  fn_get_disp = (FnGetDisp)dlsym(lib, "GetEventDispatcherTarget");
  fn_inst_hdr = (FnInstHdr)dlsym(lib, "InstallEventHandler");
  fn_reg_hk = (FnRegHK)dlsym(lib, "RegisterEventHotKey");
  fn_unreg_hk = (FnUnregHK)dlsym(lib, "UnregisterEventHotKey");
  fn_get_ev_param = (FnGetEvParam)dlsym(lib, "GetEventParameter");
  if (!fn_get_disp || !fn_inst_hdr || !fn_reg_hk || !fn_unreg_hk || !fn_get_ev_param) return false;
  void *disp = fn_get_disp();
  if (!disp) return false;
  MacEventTypeSpec spec = {0x6b657962u, 5u};
  void *hdr_ref = NULL;
  g_carbon_ok = fn_inst_hdr(disp, on_carbon_hotkey, 1u, &spec, NULL, &hdr_ref) == 0;
  return g_carbon_ok;
}
static bool mac_vk_for_name(const char *k, uint32_t *vk) {
  if (!k || !k[0]) return false;
  static const uint8_t alpha_vk[26] = {
    0x00, 0x0B, 0x08, 0x02, 0x0E, 0x03, 0x05, 0x04, 0x22, 0x26, 0x28, 0x25, 0x2E,
    0x2D, 0x1F, 0x23, 0x0C, 0x0F, 0x01, 0x11, 0x20, 0x09, 0x0D, 0x07, 0x10, 0x06
  };
  static const uint8_t digit_vk[10] = {0x1D, 0x12, 0x13, 0x14, 0x15, 0x17, 0x16, 0x1A, 0x1C, 0x19};
  if (k[1] == 0) {
    char c = (char)tolower((uint8_t)k[0]);
    if (c >= 'a' && c <= 'z') { *vk = alpha_vk[c - 'a']; return true; }
    if (c >= '0' && c <= '9') { *vk = digit_vk[c - '0']; return true; }
    if (c == '/') { *vk = 0x2C; return true; }
    if (c == '.') { *vk = 0x2F; return true; }
    if (c == ',') { *vk = 0x2B; return true; }
    if (c == '-') { *vk = 0x1B; return true; }
    if (c == '=') { *vk = 0x18; return true; }
  }
  if (!strcasecmp(k, "Space")) { *vk = 0x31; return true; }
  if (!strcasecmp(k, "Enter")) { *vk = 0x24; return true; }
  if (!strcasecmp(k, "Tab")) { *vk = 0x30; return true; }
  if (!strcasecmp(k, "Escape")) { *vk = 0x35; return true; }
  if (!strcasecmp(k, "Backspace")) { *vk = 0x33; return true; }
  if (!strcasecmp(k, "Delete")) { *vk = 0x75; return true; }
  if (!strcasecmp(k, "ArrowUp")) { *vk = 0x7E; return true; }
  if (!strcasecmp(k, "ArrowDown")) { *vk = 0x7D; return true; }
  if (!strcasecmp(k, "ArrowLeft")) { *vk = 0x7B; return true; }
  if (!strcasecmp(k, "ArrowRight")) { *vk = 0x7C; return true; }
  if (!strcasecmp(k, "PageUp")) { *vk = 0x74; return true; }
  if (!strcasecmp(k, "PageDown")) { *vk = 0x79; return true; }
  if (!strcasecmp(k, "Home")) { *vk = 0x73; return true; }
  if (!strcasecmp(k, "End")) { *vk = 0x77; return true; }
  if ((k[0] == 'F' || k[0] == 'f') && isdigit((uint8_t)k[1])) {
    static const uint8_t f_vk[12] = {122, 120, 99, 118, 96, 97, 98, 100, 101, 109, 103, 111};
    int fn = atoi(k + 1);
    if (fn >= 1 && fn <= 12) { *vk = f_vk[fn - 1]; return true; }
  }
  return false;
}
static uint32_t mac_carbon_mods(uint32_t m) {
  uint32_t cm = 0;
  if (m & (KMOD_META | KMOD_PRIMARY)) cm |= (1u << 8);
  if (m & KMOD_SHIFT) cm |= (1u << 9);
  if (m & KMOD_ALT) cm |= (1u << 11);
  if (m & KMOD_CTRL) cm |= (1u << 12);
  return cm;
}
static bool mac_should_close(NSWindow *sender) {
  if (!g_force_quit && (g_tray_flags & (TRAY_ENABLE | TRAY_CLOSE_HIDE)) == (TRAY_ENABLE | TRAY_CLOSE_HIDE)) {
    g_logical_vis = false;
    if (!headless_mode()) [sender orderOut:nil];
    host_emit(EV_TRAY, 0, TRAY_EV_CLOSE_HIDE, "", 0);
    return false;
  }
  return true;
}
static int mac_format_bounds_ex(char buf[96], bool ext) {
  NSSize cs = g_win ? g_scroll.contentSize : NSMakeSize(960, 640);
  float tx = g_logical_x, ty = g_logical_y;
  bool is_max = g_logical_max;
  bool is_full = g_logical_full;
  if (g_win && (!headless_mode() || !g_has_logical_pos)) {
    NSRect wf = g_win.frame;
    NSScreen *sc = g_win.screen ?: NSScreen.mainScreen ?: NSScreen.screens.firstObject;
    CGFloat sh = sc ? NSMaxY(sc.frame) : 900.0;
    tx = (float)wf.origin.x;
    ty = (float)(sh - NSMaxY(wf));
    if (!headless_mode()) {
      is_max = g_win.isZoomed;
      is_full = (g_win.styleMask & NSWindowStyleMaskFullScreen) != 0;
    }
  }
  bool vis = headless_mode() ? g_logical_vis : (g_win ? g_win.isVisible : false);
  return ext ? snprintf(buf, 96, "%.0f,%.0f,%.0f,%.0f,%d,%d,%d,%u", tx, ty, (float)cs.width, (float)cs.height, vis ? 1 : 0, is_max ? 1 : 0, is_full ? 1 : 0, g_mac_titlebar)
             : snprintf(buf, 96, "%.0f,%.0f,%.0f,%.0f,%d,%d", tx, ty, (float)cs.width, (float)cs.height, vis ? 1 : 0, is_max ? 1 : 0);
}
static int mac_format_bounds(char buf[96]) { return mac_format_bounds_ex(buf, false); }

void mac_mock_menu(const char *pick) { g_mock_menu = pick ? @(pick) : nil; }
void mac_mock_dialog(const char *path) { g_mock_dialog = path ? @(path) : nil; }
const char *mac_last_menu(void) { return (g_last_menu ?: @"").UTF8String; }
const char *mac_clip_peek(void) {
  if (g_mem_clip) return g_mem_clip.UTF8String;
  NSString *s = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];
  return (s ?: @"").UTF8String;
}
uint32_t mac_tray_flags(void) { return g_tray_flags; }
const char *mac_tray_spec(void) { return (g_last_tray ?: @"").UTF8String; }
uint32_t mac_global_key_count(void) {
  uint32_t n = 0;
  for (uint32_t i = 1; i <= GKEY_MAX_SLOTS; i++) if (g_mac_gkeys[i].active) n++;
  return n;
}
bool mac_win_logical_visible(void) { return headless_mode() ? g_logical_vis : (g_win ? g_win.isVisible : false); }
bool mac_sim_tray_click(const char *id) {
  if (!(g_tray_flags & TRAY_ENABLE)) return false;
  if (!id || !id[0]) {
    host_emit(EV_TRAY, 0, TRAY_EV_ACTIVATE, "", 0);
    return true;
  }
  NSString *want = @(id);
  NSArray<NSString *> *lines = [(g_last_tray ?: @"") componentsSeparatedByString:@"\n"];
  for (NSUInteger i = 1; i < lines.count; i++) {
    NSArray<NSString *> *parts = [lines[i] componentsSeparatedByString:@"\t"];
    if (parts.count >= 3 && [parts[0] isEqualToString:want]) {
      int fl = parts[1].intValue;
      if (fl & (MENU_DISABLED | MENU_SEP)) return false;
      host_emit(EV_TRAY, 0, TRAY_EV_MENU, id, (uint32_t)strlen(id));
      return true;
    }
  }
  return false;
}
bool mac_sim_win_close(void) {
  if (!mac_should_close(g_win)) return true;
  g_logical_vis = false;
  return false;
}
uint32_t mac_sim_global_key(const char *q) {
  if (!q) return 0;
  while (*q == ' ') q++;
  if (!*q) return 0;
  bool digits = true;
  for (const char *p = q; *p; p++) if (!isdigit((uint8_t)*p)) digits = false;
  if (digits) {
    uint32_t sl = (uint32_t)atoi(q);
    if (sl >= 1 && sl <= GKEY_MAX_SLOTS && g_mac_gkeys[sl].active) {
      host_emit(EV_GLOBAL_KEY, sl, g_mac_gkeys[sl].mods, g_mac_gkeys[sl].key, (uint32_t)strlen(g_mac_gkeys[sl].key));
      return sl;
    }
    return 0;
  }
  uint32_t mods = 0;
  const char *p = q;
  for (;;) {
    const char *plus = strchr(p, '+');
    if (!plus || plus == p) break;
    size_t ml = (size_t)(plus - p);
    char mb[16] = {0};
    if (ml >= sizeof mb) break;
    for (size_t k = 0; k < ml; k++) mb[k] = (char)tolower((uint8_t)p[k]);
    if (!strcmp(mb, "mod") || !strcmp(mb, "primary") || !strcmp(mb, "cmd") || !strcmp(mb, "meta")) mods |= KMOD_META | KMOD_PRIMARY;
    else if (!strcmp(mb, "ctrl") || !strcmp(mb, "control")) mods |= KMOD_CTRL;
    else if (!strcmp(mb, "alt") || !strcmp(mb, "opt")) mods |= KMOD_ALT;
    else if (!strcmp(mb, "shift")) mods |= KMOD_SHIFT;
    else break;
    p = plus + 1;
  }
  for (uint32_t sl = 1; sl <= GKEY_MAX_SLOTS; sl++) {
    if (!g_mac_gkeys[sl].active || strcasecmp(g_mac_gkeys[sl].key, p) != 0) continue;
    uint32_t sm = g_mac_gkeys[sl].mods;
    bool ok = (sm == mods) || ((sm & KMOD_PRIMARY) && (mods & KMOD_PRIMARY) && ((sm & (KMOD_ALT | KMOD_SHIFT | KMOD_CTRL)) == (mods & (KMOD_ALT | KMOD_SHIFT | KMOD_CTRL))));
    if (ok) {
      host_emit(EV_GLOBAL_KEY, sl, sm, g_mac_gkeys[sl].key, (uint32_t)strlen(g_mac_gkeys[sl].key));
      return sl;
    }
  }
  return 0;
}
static int g_dark = -1; // 上一次按页面底色判断出来的深浅；-1 = 还没判断过，或者要重新刷一遍
static void match_theme(void);
static void mac_backdrop(uint32_t kind) {
  static const NSVisualEffectMaterial M[WIN_BACKDROP_MAX] = {0, NSVisualEffectMaterialUnderWindowBackground, NSVisualEffectMaterialHUDWindow, NSVisualEffectMaterialHeaderView};
  if (!g_win) return;
  if (kind && !g_glass) {
    NSView *box = g_win.contentView;
    g_glass = [[NSVisualEffectView alloc] initWithFrame:box.bounds];
    g_glass.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    g_glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    g_glass.state = NSVisualEffectStateFollowsWindowActiveState;
    [box addSubview:g_glass positioned:NSWindowBelow relativeTo:g_canvas]; // 垫在画布后面，不动滚动视图的父子关系：重新挂一次会丢输入焦点
  }
  if (kind) g_glass.material = M[kind];
  else {
    [g_glass removeFromSuperview];
    g_glass = nil;
  }
  g_win.opaque = !kind;
  g_win.backgroundColor = kind ? NSColor.clearColor : NSColor.windowBackgroundColor;
  g_dark = -1;
  core_damage_all();
  match_theme();
  mac_flush_damage();
}
void plat_cmd(uint32_t req_id, uint32_t cmd, uint32_t a, uint32_t b, const char *s, uint32_t len) {
  NSString *payload = str(s ?: "", len);
  if (cmd == CMD_TITLE) {
    if (!st_spy) {
      if (NSThread.isMainThread) g_win.title = payload;
      else dispatch_async(dispatch_get_main_queue(), ^{ g_win.title = payload; });
    }
    host_emit(EV_REPLY, req_id, 1, "", 0);
    return;
  }
  if (cmd == CMD_CLIP_SET) {
    g_mem_clip = payload;
    if (!headless_mode()) {
      [NSPasteboard.generalPasteboard clearContents];
      [NSPasteboard.generalPasteboard setString:payload forType:NSPasteboardTypeString];
    }
    if (req_id) host_emit(EV_REPLY, req_id, 1, "", 0);
    return;
  }
  if (cmd == CMD_CLIP_GET) {
    NSString *val = headless_mode() ? (g_mem_clip ?: @"") : ([NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString] ?: g_mem_clip ?: @"");
    const char *u = val.UTF8String ?: "";
    host_emit(EV_REPLY, req_id, val.length > 0, u, (uint32_t)strlen(u));
    return;
  }
  if (cmd == CMD_MENU) {
    g_last_menu = payload;
    if (g_mock_menu) {
      NSString *m = g_mock_menu;
      g_mock_menu = nil;
      const char *u = m.UTF8String ?: "";
      host_emit(EV_REPLY, req_id, m.length > 0, u, (uint32_t)strlen(u));
      return;
    }
    if (headless_mode()) {
      host_emit(EV_REPLY, req_id, 0, "", 0);
      return;
    }
    float fx = -1.f, fy = -1.f;
    if (a != 0xffffffffu) memcpy(&fx, &a, 4);
    if (b != 0xffffffffu) memcpy(&fy, &b, 4);
    dispatch_async(dispatch_get_main_queue(), ^{
      KMenuTarget *tgt = [KMenuTarget new];
      NSMenu *m = [[NSMenu alloc] initWithTitle:@""];
      m.autoenablesItems = NO;
      for (NSString *line in [payload componentsSeparatedByString:@"\n"]) {
        if (!line.length) continue;
        NSArray<NSString *> *parts = [line componentsSeparatedByString:@"\t"];
        if (parts.count < 3) continue;
        int fl = parts[1].intValue;
        if (fl & MENU_SEP) {
          [m addItem:[NSMenuItem separatorItem]];
          continue;
        }
        NSMenuItem *it = [[NSMenuItem alloc] initWithTitle:parts[2] action:@selector(pick:) keyEquivalent:@""];
        it.representedObject = parts[0];
        it.enabled = !(fl & MENU_DISABLED);
        if (it.enabled) it.target = tgt;
        if (fl & MENU_CHECKED) it.state = NSControlStateValueOn;
        [m addItem:it];
      }
      NSPoint pt = (fx >= 0 && fy >= 0) ? NSMakePoint(fx, fy) : [g_doc convertPoint:g_win.mouseLocationOutsideOfEventStream fromView:nil];
      [m popUpMenuPositioningItem:nil atLocation:pt inView:g_doc];
      const char *u = (tgt.picked ?: @"").UTF8String;
      host_emit(EV_REPLY, req_id, tgt.picked != nil, u, (uint32_t)strlen(u));
    });
    return;
  }
  if (cmd == CMD_OPEN_FILE || cmd == CMD_SAVE_FILE) {
    if (g_mock_dialog) {
      NSString *p = g_mock_dialog;
      g_mock_dialog = nil;
      const char *u = p.UTF8String ?: "";
      host_emit(EV_REPLY, req_id, p.length > 0, u, (uint32_t)strlen(u));
      return;
    }
    if (headless_mode()) {
      host_emit(EV_REPLY, req_id, 0, "", 0);
      return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      NSArray<NSString *> *lines = [payload componentsSeparatedByString:@"\n"];
      NSSavePanel *panel = cmd == CMD_OPEN_FILE ? [NSOpenPanel openPanel] : [NSSavePanel savePanel];
      panel.canCreateDirectories = YES;
      if (lines.count > 0 && lines[0].length) panel.title = lines[0];
      if (lines.count > 1 && lines[1].length) panel.nameFieldStringValue = lines[1];
      if (lines.count > 2 && lines[2].length) {
        Class utCls = NSClassFromString(@"UTType");
        SEL sel = NSSelectorFromString(@"typeWithFilenameExtension:");
        if (utCls && [utCls respondsToSelector:sel]) {
          id (*fn)(id, SEL, NSString *) = (id (*)(id, SEL, NSString *))[utCls methodForSelector:sel];
          NSMutableArray *uts = [NSMutableArray array];
          for (NSString *ext in [lines[2] componentsSeparatedByString:@","]) {
            id ut = ext.length ? fn(utCls, sel, ext) : nil;
            if (ut) [uts addObject:ut];
          }
          if (uts.count) [panel setValue:uts forKey:@"allowedContentTypes"];
        }
      }
      if (cmd == CMD_OPEN_FILE) {
        NSOpenPanel *op = (NSOpenPanel *)panel;
        op.allowsMultipleSelection = (a & 1) != 0;
        op.canChooseDirectories = (a & 2) != 0;
        op.canChooseFiles = (a & 2) == 0;
      }
      NSModalResponse res = [panel runModal];
      if (res != NSModalResponseOK) {
        host_emit(EV_REPLY, req_id, 0, "", 0);
        return;
      }
      NSString *out = @"";
      if (cmd == CMD_OPEN_FILE && (a & 1)) {
        NSMutableArray<NSString *> *ps = [NSMutableArray array];
        for (NSURL *u in ((NSOpenPanel *)panel).URLs) if (u.path) [ps addObject:u.path];
        out = [ps componentsJoinedByString:@"\n"];
      } else out = panel.URL.path ?: @"";
      const char *u = out.UTF8String ?: "";
      host_emit(EV_REPLY, req_id, out.length > 0, u, (uint32_t)strlen(u));
    });
    return;
  }
  if (cmd == CMD_HTTP_STREAM) {
    if (st_spy) {
      const char *em = "自检模式已拦截网络请求";
      host_emit(EV_HTTP_STREAM, req_id, 0, em, (uint32_t)strlen(em));
    } else {
      kuaw_http_stream(req_id, a, s, len);
    }
    return;
  }
  if (cmd == CMD_HTTP_ABORT) {
    bool ok = !st_spy && kuaw_http_abort(a);
    host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
    return;
  }
  if (cmd == CMD_HTTP) {
    if (st_spy) {
      host_emit(EV_REPLY, req_id, 0, "自检模式已拦截网络请求", (uint32_t)strlen("自检模式已拦截网络请求"));
      return;
    }
    const char *nl0 = s ? memchr(s, '\n', len) : NULL;
    const char *sp0 = (s && nl0) ? memchr(s, ' ', (size_t)(nl0 - s)) : NULL;
    NSURL *nsu = nil;
    NSString *meth = nil;
    if (sp0 && sp0 > s) {
      meth = str(s, (uint32_t)(sp0 - s));
      const char *up = sp0 + 1;
      while (up < nl0 && *up == ' ') up++;
      size_t ul = (size_t)(nl0 - up);
      if (ul && up[ul - 1] == '\r') ul--;
      nsu = ul ? [NSURL URLWithString:str(up, (uint32_t)ul)] : nil;
    }
    if (!nsu || !meth.length) {
      const char *em = "HTTP 请求 URL 非法";
      host_emit(EV_REPLY, req_id, 0, em, (uint32_t)strlen(em));
      return;
    }
    NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:nsu cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:(a > 0 ? (double)a / 1000.0 : 30.0)];
    req.HTTPMethod = meth;
    const char *p = nl0 + 1, *end = s + len;
    while (p < end) {
      const char *ls = p;
      const char *nl = memchr(p, '\n', (size_t)(end - p));
      const char *le = nl ? nl : end;
      size_t ll = (size_t)(le - ls);
      if (ll && ls[ll - 1] == '\r') ll--;
      p = nl ? nl + 1 : end;
      if (!ll) break;
      const char *col = memchr(ls, ':', ll);
      if (col && col > ls) {
        const char *vp = col + 1;
        while (vp < ls + ll && *vp == ' ') vp++;
        [req setValue:str(vp, (uint32_t)((ls + ll) - vp)) forHTTPHeaderField:str(ls, (uint32_t)(col - ls))];
      }
    }
    if (p < end) req.HTTPBody = [NSData dataWithBytes:p length:(NSUInteger)(end - p)];
    [[NSURLSession.sharedSession dataTaskWithRequest:req completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
      if (err || !resp) {
        const char *em = (err.localizedDescription ?: @"网络请求失败").UTF8String ?: "网络请求失败";
        host_emit(EV_REPLY, req_id, 0, em, (uint32_t)strlen(em));
        return;
      }
      NSHTTPURLResponse *hr = [resp isKindOfClass:NSHTTPURLResponse.class] ? (NSHTTPURLResponse *)resp : nil;
      uint32_t code = hr && hr.statusCode > 0 ? (uint32_t)hr.statusCode : 200u;
      NSMutableData *env = [NSMutableData data];
      if (hr) {
        for (NSString *k in hr.allHeaderFields) {
          NSString *line = [NSString stringWithFormat:@"%@: %@\n", k, hr.allHeaderFields[k]];
          NSData *ld = [line dataUsingEncoding:NSUTF8StringEncoding];
          if (ld) [env appendData:ld];
        }
      }
      [env appendBytes:"\n" length:1];
      if (data.length) [env appendData:data];
      host_emit(EV_REPLY, req_id, code, (const char *)env.bytes, (uint32_t)env.length);
    }] resume];
    return;
  }
  if (cmd == CMD_TRAY) {
    if (a & TRAY_ENABLE) {
      g_tray_flags = a & (TRAY_ENABLE | TRAY_CLOSE_HIDE);
      g_last_tray = payload;
    } else {
      g_tray_flags = 0;
      g_last_tray = @"";
    }
    if (headless_mode()) {
      host_emit(EV_REPLY, req_id, 1, "", 0);
      return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!(a & TRAY_ENABLE)) {
        if (g_status_item) {
          [NSStatusBar.systemStatusBar removeStatusItem:g_status_item];
          g_status_item = nil;
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (!g_tray_target) g_tray_target = [KTrayTarget new];
      if (!g_status_item) g_status_item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
      NSArray<NSString *> *lines = [payload componentsSeparatedByString:@"\n"];
      NSString *hdr = lines.count ? lines[0] : @"";
      NSArray<NSString *> *hp = [hdr componentsSeparatedByString:@"\t"];
      NSString *tt = hp.count ? hp[0] : @"";
      g_status_item.button.title = tt.length ? tt : @"kuaw";
      g_status_item.button.toolTip = hp.count > 1 ? hp[1] : @"";
      NSMenu *m = [[NSMenu alloc] initWithTitle:@""];
      m.autoenablesItems = NO;
      NSUInteger added = 0;
      for (NSUInteger li = 1; li < lines.count; li++) {
        NSString *ln = lines[li];
        if (!ln.length) continue;
        NSArray<NSString *> *parts = [ln componentsSeparatedByString:@"\t"];
        if (parts.count < 3) continue;
        int fl = parts[1].intValue;
        if (fl & MENU_SEP) {
          [m addItem:[NSMenuItem separatorItem]];
          added++;
          continue;
        }
        NSMenuItem *it = [[NSMenuItem alloc] initWithTitle:parts[2] action:@selector(pickTray:) keyEquivalent:@""];
        it.representedObject = parts[0];
        it.enabled = !(fl & MENU_DISABLED);
        if (it.enabled) it.target = g_tray_target;
        if (fl & MENU_CHECKED) it.state = NSControlStateValueOn;
        [m addItem:it];
        added++;
      }
      if (added > 0) {
        g_status_item.menu = m;
        g_status_item.button.target = nil;
        g_status_item.button.action = nil;
      } else {
        g_status_item.menu = nil;
        g_status_item.button.target = g_tray_target;
        g_status_item.button.action = @selector(activateTray:);
      }
      host_emit(EV_REPLY, req_id, 1, "", 0);
    });
    return;
  }
  if (cmd == CMD_GLOBAL_KEY) {
    uint32_t vk = 0;
    char kbuf[24] = {0};
    snprintf(kbuf, sizeof kbuf, "%.*s", (int)len, s ? s : "");
    bool want_reg = (b & GKEY_REG_BIT) != 0 && len > 0;
    if (a > GKEY_MAX_SLOTS || (a > 0 && want_reg && !mac_vk_for_name(kbuf, &vk))) {
      host_emit(EV_REPLY, req_id, 0, "", 0);
      return;
    }
    void (^applyHk)(void) = ^{
      if (a == 0) {
        for (uint32_t i = 1; i <= GKEY_MAX_SLOTS; i++) {
          if (g_mac_gkeys[i].ref && fn_unreg_hk) fn_unreg_hk(g_mac_gkeys[i].ref);
          memset(&g_mac_gkeys[i], 0, sizeof g_mac_gkeys[i]);
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (g_mac_gkeys[a].ref && fn_unreg_hk) fn_unreg_hk(g_mac_gkeys[a].ref);
      memset(&g_mac_gkeys[a], 0, sizeof g_mac_gkeys[a]);
      if (!want_reg) {
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      g_mac_gkeys[a].mods = b & ~GKEY_REG_BIT;
      snprintf(g_mac_gkeys[a].key, sizeof g_mac_gkeys[a].key, "%s", payload.UTF8String ?: "");
      if (headless_mode()) {
        g_mac_gkeys[a].active = true;
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      bool ok = ensure_carbon_hotkey();
      if (ok) {
        MacEventHotKeyID hkid = {0x4b554157u, a};
        void *ref = NULL;
        ok = fn_reg_hk(vk, mac_carbon_mods(g_mac_gkeys[a].mods), hkid, fn_get_disp(), 0u, &ref) == 0 && ref != NULL;
        g_mac_gkeys[a].ref = ref;
        g_mac_gkeys[a].active = ok;
      }
      host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
    };
    if (NSThread.isMainThread) applyHk();
    else dispatch_async(dispatch_get_main_queue(), applyHk);
    return;
  }
  if (cmd == CMD_WINDOW) {
    void (^applyWin)(void) = ^{
      char wbuf[96];
      if (a == WIN_OP_GET) {
        int n = mac_format_bounds_ex(wbuf, b != 0);
        host_emit(EV_REPLY, req_id, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
        return;
      }
      if (a == WIN_OP_SET_BOUNDS) {
        float to[4] = {NAN, NAN, 960.f, 640.f};
        if (g_win) {
          NSSize cs0 = g_scroll.contentSize;
          to[2] = (float)cs0.width;
          to[3] = (float)cs0.height;
        }
        kuaw_parse_nums(payload.UTF8String, to, 4);
        float fx = to[0], fy = to[1], fw = to[2], fh = to[3];
        if (!isfinite(fw) || fw < g_mac_min_w) fw = g_mac_min_w;
        if (!isfinite(fh) || fh < g_mac_min_h) fh = g_mac_min_h;
        if (g_win) [g_win setContentSize:NSMakeSize(fw, fh)];
        if (isfinite(fx) && isfinite(fy) && fx > -1e8f && fy > -1e8f) {
          g_logical_x = fx;
          g_logical_y = fy;
          g_has_logical_pos = true;
          if (g_win && !headless_mode()) {
            NSScreen *sc = g_win.screen ?: NSScreen.mainScreen ?: NSScreen.screens.firstObject;
            NSRect sf = sc ? sc.visibleFrame : NSMakeRect(0, 0, 1440, 900);
            CGFloat sh = sc ? NSMaxY(sc.frame) : 900.0;
            NSRect wf = g_win.frame;
            CGFloat ox = MAX(NSMinX(sf), MIN((CGFloat)fx, NSMaxX(sf) - MIN(wf.size.width, 120.0)));
            CGFloat oy = sh - (CGFloat)fy - wf.size.height;
            oy = MAX(NSMinY(sf) - wf.size.height + 60.0, MIN(oy, NSMaxY(sf) - 28.0));
            [g_win setFrameOrigin:NSMakePoint(ox, oy)];
          }
        }
        if (g_win) mac_render();
        int n = mac_format_bounds(wbuf);
        host_emit(EV_REPLY, req_id, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
        return;
      }
      if (a == WIN_OP_SHOW) {
        g_logical_vis = true;
        if (g_win && !headless_mode()) {
          if (g_win.isMiniaturized) [g_win deminiaturize:nil];
          [g_win makeKeyAndOrderFront:nil];
          [NSApp activateIgnoringOtherApps:YES];
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == WIN_OP_HIDE) {
        g_logical_vis = false;
        if (g_win && !headless_mode()) [g_win orderOut:nil];
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == WIN_OP_MINIMIZE) {
        if (g_win && !headless_mode()) [g_win miniaturize:nil];
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == WIN_OP_MAXIMIZE) {
        g_logical_max = true;
        if (g_win && !headless_mode() && !g_win.isZoomed) [g_win zoom:nil];
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == WIN_OP_RESTORE) {
        g_logical_max = false;
        if (g_win && !headless_mode()) {
          if (g_win.isMiniaturized) [g_win deminiaturize:nil];
          else if (g_win.isZoomed) [g_win zoom:nil];
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == WIN_OP_SET_BACKDROP) {
        mac_backdrop(b);
        host_emit(EV_REPLY, req_id, g_win != nil, "", 0);
        return;
      }
      if (a == WIN_OP_CENTER) {
        NSSize cs = g_win ? g_scroll.contentSize : NSMakeSize(960, 640);
        g_logical_x = roundf((float)(1440.0 - cs.width) * 0.5f);
        g_logical_y = roundf((float)(900.0 - cs.height) * 0.5f);
        g_has_logical_pos = true;
        if (g_win && !headless_mode()) {
          [g_win center];
          g_has_logical_pos = false;
        }
        int n = mac_format_bounds(wbuf);
        host_emit(EV_REPLY, req_id, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
        return;
      }
      if (a == WIN_OP_ALWAYS_ON_TOP) {
        g_logical_topmost = b != 0;
        if (g_win && !headless_mode()) g_win.level = b ? NSFloatingWindowLevel : NSNormalWindowLevel;
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == WIN_OP_MIN_SIZE) {
        float m[2];
        if (kuaw_parse_nums(payload.UTF8String, m, 2) == 2 && isfinite(m[0]) && isfinite(m[1])) {
          g_mac_min_w = fmaxf(120.f, m[0]);
          g_mac_min_h = fmaxf(80.f, m[1]);
          if (g_win) {
            g_win.contentMinSize = NSMakeSize(g_mac_min_w, g_mac_min_h);
            NSSize cs = g_scroll.contentSize;
            if (cs.width < g_mac_min_w || cs.height < g_mac_min_h) {
              [g_win setContentSize:NSMakeSize(MAX(cs.width, (CGFloat)g_mac_min_w), MAX(cs.height, (CGFloat)g_mac_min_h))];
              mac_render();
            }
          }
          host_emit(EV_REPLY, req_id, 1, "", 0);
        } else host_emit(EV_REPLY, req_id, 0, "", 0);
        return;
      }
      if (a == WIN_OP_TITLEBAR) {
        g_mac_titlebar = b;
        if (g_win && !headless_mode()) {
          NSSize keep = g_scroll.contentSize;
          NSWindowStyleMask sm = g_win.styleMask;
          if (b == WIN_TITLEBAR_HIDDEN_INSET || b == WIN_TITLEBAR_FRAMELESS) {
            g_win.styleMask = sm | NSWindowStyleMaskFullSizeContentView;
            g_win.titlebarAppearsTransparent = YES;
            g_win.titleVisibility = NSWindowTitleHidden;
          } else {
            g_win.styleMask = sm & ~NSWindowStyleMaskFullSizeContentView;
            g_win.titlebarAppearsTransparent = NO;
            g_win.titleVisibility = NSWindowTitleVisible;
          }
          BOOL hideBtns = (b == WIN_TITLEBAR_FRAMELESS);
          [g_win standardWindowButton:NSWindowCloseButton].hidden = hideBtns;
          [g_win standardWindowButton:NSWindowMiniaturizeButton].hidden = hideBtns;
          [g_win standardWindowButton:NSWindowZoomButton].hidden = hideBtns;
          [g_win setContentSize:keep];
          mac_render();
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == WIN_OP_FULLSCREEN) {
        bool cur = headless_mode() ? g_logical_full : (g_win && (g_win.styleMask & NSWindowStyleMaskFullScreen) != 0);
        bool want = (b == 2u) ? !cur : (b == 1u);
        g_logical_full = want;
        if (g_win && !headless_mode() && want != cur) [g_win toggleFullScreen:nil];
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == WIN_OP_START_DRAG) {
        if (g_win && !headless_mode() && NSApp.currentEvent) {
          [g_win performWindowDragWithEvent:NSApp.currentEvent];
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == WIN_OP_QUIT) {
        g_force_quit = true;
        if (g_status_item) {
          [NSStatusBar.systemStatusBar removeStatusItem:g_status_item];
          g_status_item = nil;
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
        if (!headless_mode()) [NSApp terminate:nil];
        return;
      }
      host_emit(EV_REPLY, req_id, 0, "", 0);
    };
    if (NSThread.isMainThread) applyWin();
    else dispatch_async(dispatch_get_main_queue(), applyWin);
    return;
  }
  if (cmd == CMD_SHELL) {
    if (a == SHELL_OPEN_URL) {
      if (!kuaw_safe_ext_url(s, len)) { host_emit(EV_REPLY, req_id, 0, "", 0); return; }
      if (headless_mode()) { host_emit(EV_REPLY, req_id, 1, "", 0); return; }
      dispatch_async(dispatch_get_main_queue(), ^{
        NSURL *u = [NSURL URLWithString:payload];
        BOOL ok = u != nil && [NSWorkspace.sharedWorkspace openURL:u];
        host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
      });
      return;
    }
    if (a == SHELL_OPEN_PATH || a == SHELL_REVEAL_PATH) {
      if (!len || ![NSFileManager.defaultManager fileExistsAtPath:payload]) {
        host_emit(EV_REPLY, req_id, 0, "", 0);
        return;
      }
      if (headless_mode()) { host_emit(EV_REPLY, req_id, 1, "", 0); return; }
      dispatch_async(dispatch_get_main_queue(), ^{
        NSURL *fu = [NSURL fileURLWithPath:payload];
        BOOL ok = NO;
        if (fu) {
          if (a == SHELL_OPEN_PATH) ok = [NSWorkspace.sharedWorkspace openURL:fu];
          else { [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[fu]]; ok = YES; }
        }
        host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
      });
      return;
    }
    host_emit(EV_REPLY, req_id, 0, "", 0);
    return;
  }
  if (cmd == CMD_ALERT) {
    const char *p0 = s ? s : "";
    const char *end = p0 + len;
    const char *n0 = memchr(p0, '\n', (size_t)(end - p0));
    const char *n1 = n0 ? memchr(n0 + 1, '\n', (size_t)(end - (n0 + 1))) : NULL;
    const char *n2 = n1 ? memchr(n1 + 1, '\n', (size_t)(end - (n1 + 1))) : NULL;
    NSString *title = n0 ? str(p0, (uint32_t)(n0 - p0)) : payload;
    NSString *okLbl = (n0 && n1) ? str(n0 + 1, (uint32_t)(n1 - (n0 + 1))) : @"";
    NSString *cancelLbl = (n1 && n2) ? str(n1 + 1, (uint32_t)(n2 - (n1 + 1))) : @"";
    NSString *msg = n2 ? str(n2 + 1, (uint32_t)(end - (n2 + 1))) : @"";
    if (headless_mode()) {
      host_emit(EV_REPLY, req_id, 1, "", 0);
      return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      if (a == ALERT_NOTIFY) {
        BOOL sent = NO;
        if (NSBundle.mainBundle.bundleIdentifier.length > 0) {
          Class noteCls = NSClassFromString(@"NSUserNotification");
          Class ctrCls = NSClassFromString(@"NSUserNotificationCenter");
          SEL defSel = NSSelectorFromString(@"defaultUserNotificationCenter");
          SEL delivSel = NSSelectorFromString(@"deliverNotification:");
          if (noteCls && ctrCls && [ctrCls respondsToSelector:defSel]) {
            id note = [noteCls new];
            [note setValue:(title.length ? title : (g_win.title ?: @"kuaw")) forKey:@"title"];
            if (cancelLbl.length) [note setValue:cancelLbl forKey:@"subtitle"];
            if (msg.length) [note setValue:msg forKey:@"informativeText"];
            id ctr = ((id (*)(id, SEL))objc_msgSend)(ctrCls, defSel);
            if (ctr && [ctr respondsToSelector:delivSel]) {
              ((void (*)(id, SEL, id))objc_msgSend)(ctr, delivSel, note);
              sent = YES;
            }
          }
        }
        host_emit(EV_REPLY, req_id, sent ? 1u : 0u, "", 0);
        return;
      }
      NSAlert *al = [NSAlert new];
      al.alertStyle = b == ALERT_ERROR ? NSAlertStyleCritical : b == ALERT_WARN ? NSAlertStyleWarning : NSAlertStyleInformational;
      al.messageText = title.length ? title : (g_win.title ?: @"kuaw");
      al.informativeText = msg;
      [al addButtonWithTitle:(okLbl.length ? okLbl : @"确定")];
      if (cancelLbl.length) [al addButtonWithTitle:cancelLbl];
      NSModalResponse r = [al runModal];
      host_emit(EV_REPLY, req_id, r == NSAlertFirstButtonReturn ? 1u : 0u, "", 0);
    });
    return;
  }
  if (cmd == CMD_APP) {
    dispatch_async(dispatch_get_main_queue(), ^{
      if (a == APP_OP_BADGE) {
        if (!headless_mode()) {
          NSApp.dockTile.badgeLabel = payload.length ? payload : nil;
          [NSApp.dockTile display];
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == APP_OP_ATTENTION) {
        if (!headless_mode()) {
          [NSApp requestUserAttention:b ? NSCriticalRequest : NSInformationalRequest];
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == APP_OP_ICON) {
        if (!len) {
          if (!headless_mode()) NSApp.applicationIconImage = nil;
          host_emit(EV_REPLY, req_id, 1, "", 0);
          return;
        }
        Img *im = image_load(s, len, IMG_FIT_CONTAIN, 0.f, 0.f, 0);
        BOOL ok = im && im->fmt != IMG_FMT_NONE && im->size > 0;
        if (ok && !headless_mode()) {
          NSData *d = [NSData dataWithBytes:im->data length:im->size];
          NSImage *nsi = [[NSImage alloc] initWithData:d];
          if (nsi) NSApp.applicationIconImage = nsi;
          else ok = NO;
        }
        image_free(im);
        host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
        return;
      }
      if (a == APP_OP_SOUND) {
        NSData *wav = nil;
        static const char pfx[] = "data:audio/wav;base64,";
        if (len > sizeof(pfx) - 1 && !strncmp(s, pfx, sizeof(pfx) - 1)) {
          uint8_t *raw = NULL;
          uint32_t rlen = 0;
          if (kuaw_base64_decode(s + sizeof(pfx) - 1, len - (sizeof(pfx) - 1), &raw, &rlen) && rlen >= 44) {
            wav = [NSData dataWithBytesNoCopy:raw length:rlen freeWhenDone:YES];
          } else free(raw);
        } else if (payload.length) {
          wav = [NSData dataWithContentsOfFile:payload];
        }
        BOOL ok = wav.length >= 44 && !memcmp(wav.bytes, "RIFF", 4) && !memcmp((const char *)wav.bytes + 8, "WAVE", 4);
        if (ok && !headless_mode()) {
          NSSound *snd = [[NSSound alloc] initWithData:wav];
          if (snd) {
            snd.volume = fminf(1.f, fmaxf(0.f, (float)b / 100.f));
            g_active_sound = snd;
            [snd play];
          } else ok = NO;
        }
        host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
        return;
      }
      if (a == APP_OP_MENU) {
        if (!headless_mode()) {
          NSApp.mainMenu = mac_build_menu_from_spec(payload);
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      host_emit(EV_REPLY, req_id, 0, "", 0);
    });
    return;
  }
  host_emit(EV_REPLY, req_id, 0, "", 0);
}

// ---------- 窗口 ----------
@interface KClip : NSView
@end
@implementation KClip
- (BOOL)isFlipped { return YES; }
- (BOOL)clipsToBounds { return YES; }
@end
static NSMenu *menu(void) {
  NSMenu *bar = [NSMenu new];
  NSDictionary *items = @{
    @"0" : @[ @[ @"隐藏", @"hide:", @"h" ], @[ @"退出", @"terminate:", @"q" ] ],
    @"1编辑" : @[ @[ @"撤销", @"undo:", @"z" ], @[ @"重做", @"redo:", @"Z" ], @[ @"剪切", @"cut:", @"x" ], @[ @"拷贝", @"copy:", @"c" ], @[ @"粘贴", @"paste:", @"v" ], @[ @"全选", @"selectAll:", @"a" ] ],
    @"2窗口" : @[ @[ @"最小化", @"performMiniaturize:", @"m" ], @[ @"关闭", @"performClose:", @"w" ] ]
  };
  for (NSString *k in [items.allKeys sortedArrayUsingSelector:@selector(compare:)]) {
    NSMenu *m = [[NSMenu alloc] initWithTitle:[k substringFromIndex:1]];
    for (NSArray *i in items[k]) [m addItemWithTitle:i[0] action:NSSelectorFromString(i[1]) keyEquivalent:i[2]];
    [bar addItemWithTitle:@"" action:nil keyEquivalent:@""].submenu = m;
  }
  return bar;
}
@interface KWindow : NSWindow
@end
@implementation KWindow
- (NSRect)constrainFrameRect:(NSRect)r toScreen:(NSScreen *)s { return s ? [super constrainFrameRect:r toScreen:s] : r; }
@end
void mac_open(const char *title, int w, int h, bool visible) {
  [NSApplication sharedApplication];
  NSApp.activationPolicy = visible ? NSApplicationActivationPolicyRegular : NSApplicationActivationPolicyAccessory;
  NSApp.mainMenu = menu();
  NSRect at = NSMakeRect(200, 200, w, h);
  g_win = [[KWindow alloc] initWithContentRect:at styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable backing:NSBackingStoreBuffered defer:NO];
  g_win.title = @(title);
  g_win.releasedWhenClosed = NO;
  g_win.contentMinSize = NSMakeSize(320, 200);
  g_win.colorSpace = NSColorSpace.sRGBColorSpace;
  g_win.depthLimit = NSWindowDepthTwentyfourBitRGB;
  if (visible) [g_win center];
  else {
    g_win.alphaValue = 0;
    g_win.ignoresMouseEvents = YES;
  }
  NSScrollView *s = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, w, h)];
  s.hasVerticalScroller = YES;
  s.autohidesScrollers = YES;
  s.drawsBackground = NO;
  KView *doc = [[KView alloc] initWithFrame:NSMakeRect(0, 0, w, h)];
  [doc registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
  g_doc = doc;
  s.documentView = doc;
  s.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  g_scroll = s;
  NSView *box = [[NSView alloc] initWithFrame:s.frame]; // 多垫一层，毛玻璃才有地方插到滚动视图后面
  g_canvas = [[KCanvas alloc] initWithFrame:box.bounds];
  g_canvas.wantsLayer = YES;
  g_canvas.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  g_canvas.layerContentsPlacement = NSViewLayerContentsPlacementTopLeft; // 拖窗口时新画面到之前，旧画面贴左上角，不拉伸
  [box addSubview:g_canvas];
  [box addSubview:s];
  s.contentView.postsBoundsChangedNotifications = YES; // 整页滚动：画布不跟着内容走，要重画
  [NSNotificationCenter.defaultCenter addObserverForName:NSViewBoundsDidChangeNotification object:s.contentView queue:nil usingBlock:^(NSNotification *x) { mac_flush_damage(); }];
  g_win.contentView = box;
  [g_win setContentSize:NSMakeSize(w, h)];
  g_win.delegate = doc;
  g_clip = [KClip new];
  g_clip.hidden = YES;
  g_edit = [NSTextField textFieldWithString:@""];
  setup_tf(g_edit, doc);
  [g_clip addSubview:g_edit];
  [doc addSubview:g_clip];
  core_reset();
  core_scale(g_win.backingScaleFactor);
  core_set_reduce_motion(NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion);
  [NSWorkspace.sharedWorkspace.notificationCenter addObserverForName:NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *x) {
    core_set_reduce_motion(NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion);
  }];
  [g_win makeFirstResponder:doc];
  if (visible) {
    [g_win makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
  } else [g_win orderFrontRegardless];
}
static uint32_t g_bg_rgba;
static uint32_t mac_page_bg(void) {
  uint32_t c = g_cap > 1 && g_nodes[1].used ? bg_of(&g_nodes[1]) : 0u;
  for (uint32_t k = g_cap > 1 && g_nodes[1].used ? g_nodes[1].first : 0; k && !(c & 255u); k = g_nodes[k].next)
    if (!(g_nodes[k].flags & NF_HIDE)) c = bg_of(&g_nodes[k]);
  return (c & 255u) ? (c | 255u) : 0xffffffffu;
}
static void match_theme(void) {
  if (g_dark < 0) g_bg_rgba = 0;
  uint32_t c = g_cap > 1 && g_nodes[1].used ? bg_of(&g_nodes[1]) : 0u;
  for (uint32_t k = g_cap > 1 && g_nodes[1].used ? g_nodes[1].first : 0; k && !(c & 255); k = g_nodes[k].next)
    if (!(g_nodes[k].flags & NF_HIDE)) c = bg_of(&g_nodes[k]);
  if (!(c & 255)) return;
  int dark = (c >> 24) * 3 + (c >> 16 & 255) * 6 + (c >> 8 & 255) < 1280;
  if (dark != g_dark) {
    g_dark = dark;
    g_win.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
  }
  if (!g_glass && c != g_bg_rgba) {
    g_bg_rgba = c;
    g_win.backgroundColor = [NSColor colorWithCGColor:color(c)]; // 开着毛玻璃时窗口要一直透明，深浅由 appearance 带着材质一起变
  }
}

static MacDamageStats g_dmg_stats;
static CGFloat g_last_doc_w = -1, g_last_doc_h = -1;
static bool g_inc_on;
static CGContextRef g_inc_ctx;
static uint8_t *g_inc_px;
static size_t g_inc_pw, g_inc_ph;
static CGFloat g_inc_scale;

static CGContextRef mac_make_srgb_ctx(size_t pw, size_t ph, CGFloat scale, uint8_t **out_px) {
  uint8_t *px = calloc(pw * ph, 4);
  if (!px) return NULL;
  CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGContextRef ctx = CGBitmapContextCreate(px, pw, ph, 8, pw * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
  CGColorSpaceRelease(cs);
  if (!ctx) { free(px); return NULL; }
  CGContextSetAllowsAntialiasing(ctx, true);
  CGContextSetShouldAntialias(ctx, true);
  CGContextSetAllowsFontSmoothing(ctx, false);
  CGContextSetShouldSmoothFonts(ctx, false);
  CGContextTranslateCTM(ctx, 0, (CGFloat)ph);
  CGContextScaleCTM(ctx, scale, -scale);
  *out_px = px;
  return ctx;
}
static void mac_clear_bg(CGContextRef ctx, NSRect r) {
  CGContextClearRect(ctx, r);
  if (!g_glass) fill(ctx, r, 0, mac_page_bg(), 0, 0);
}
static bool mac_inc_ensure(size_t pw, size_t ph, CGFloat scale, CGFloat dw, CGFloat dh) {
  if (g_inc_ctx && g_inc_pw == pw && g_inc_ph == ph && fabs(g_inc_scale - scale) < 0.001) return false;
  if (g_inc_ctx) { CGContextRelease(g_inc_ctx); g_inc_ctx = NULL; }
  free(g_inc_px); g_inc_px = NULL;
  g_inc_ctx = mac_make_srgb_ctx(pw, ph, scale, &g_inc_px);
  g_inc_pw = pw; g_inc_ph = ph; g_inc_scale = scale;
  if (g_inc_ctx) {
    NSRect full = NSMakeRect(0, 0, dw, dh);
    mac_clear_bg(g_inc_ctx, full);
    if (g_cap) paint(g_inc_ctx, 1, full, 1.f);
  }
  return true;
}
static void mac_inc_apply(const KDamage *dmg, CGFloat dw, CGFloat dh) {
  CGFloat scale = g_win && g_win.backingScaleFactor > 0 ? g_win.backingScaleFactor : 2.0;
  size_t pw = MAX((size_t)1, (size_t)llround(dw * scale)), ph = MAX((size_t)1, (size_t)llround(dh * scale));
  if (mac_inc_ensure(pw, ph, scale, dw, dh) || !g_inc_ctx) return;
  if (dmg->full) {
    NSRect full = NSMakeRect(0, 0, dw, dh);
    mac_clear_bg(g_inc_ctx, full);
    if (g_cap) paint(g_inc_ctx, 1, full, 1.f);
    return;
  }
  for (uint32_t i = 0; i < dmg->count; i++) {
    NSRect r = NSMakeRect(dmg->rects[i][0], dmg->rects[i][1], dmg->rects[i][2], dmg->rects[i][3]);
    if (NSIsEmptyRect(r)) continue;
    CGContextSaveGState(g_inc_ctx);
    CGContextClipToRect(g_inc_ctx, r);
    mac_clear_bg(g_inc_ctx, r);
    if (g_cap) paint(g_inc_ctx, 1, r, 1.f);
    CGContextRestoreGState(g_inc_ctx);
  }
}
static void mac_flush_damage(void) {
  if (!g_doc) return;
  NSSize ds = g_doc.bounds.size;
  if (ds.width <= 0 || ds.height <= 0) return;
  if (fabs(ds.width - g_last_doc_w) > 0.01 || fabs(ds.height - g_last_doc_h) > 0.01) {
    g_last_doc_w = ds.width;
    g_last_doc_h = ds.height;
    core_damage_all();
  }
  if (cv_front >= 0 && canvas_outdated()) core_damage_all();
  KDamage dmg;
  if (!core_take_damage((float)ds.width, (float)ds.height, &dmg)) return;
  g_dmg_stats.last = dmg;
  g_dmg_stats.batches++;
  if (dmg.full) g_dmg_stats.full_batches++;
  double area = 0.0;
  for (uint32_t i = 0; i < dmg.count; i++) area += (double)dmg.rects[i][2] * dmg.rects[i][3];
  g_dmg_stats.area_sum += area;
  g_dmg_stats.vp_sum += (double)ds.width * ds.height;
  if (g_inc_on) mac_inc_apply(&dmg, ds.width, ds.height);
  @autoreleasepool {
    canvas_present(&dmg);
  }
}
void mac_damage_stats(MacDamageStats *out, bool reset) {
  mac_flush_damage();
  if (reset) memset(&g_dmg_stats, 0, sizeof g_dmg_stats);
  if (out) *out = g_dmg_stats;
}
void mac_pixdiff_enable(bool on) {
  mac_flush_damage();
  g_inc_on = on;
  if (!on) {
    if (g_inc_ctx) { CGContextRelease(g_inc_ctx); g_inc_ctx = NULL; }
    free(g_inc_px); g_inc_px = NULL;
    g_inc_pw = g_inc_ph = 0;
  } else if (g_doc) {
    NSSize ds = g_doc.bounds.size;
    CGFloat scale = g_win && g_win.backingScaleFactor > 0 ? g_win.backingScaleFactor : 2.0;
    if (ds.width > 0 && ds.height > 0) {
      if (g_inc_ctx) { CGContextRelease(g_inc_ctx); g_inc_ctx = NULL; }
      free(g_inc_px); g_inc_px = NULL;
      mac_inc_ensure(MAX((size_t)1, (size_t)llround(ds.width * scale)), MAX((size_t)1, (size_t)llround(ds.height * scale)), scale, ds.width, ds.height);
    }
  }
}
bool mac_pixdiff_check(MacPixDiff *out) {
  if (out) memset(out, 0, sizeof *out);
  if (!g_doc) return false;
  if (!g_inc_on) mac_pixdiff_enable(true);
  else mac_flush_damage();
  NSSize ds = g_doc.bounds.size;
  if (ds.width <= 0 || ds.height <= 0) return false;
  CGFloat scale = g_win && g_win.backingScaleFactor > 0 ? g_win.backingScaleFactor : 2.0;
  size_t pw = MAX((size_t)1, (size_t)llround(ds.width * scale)), ph = MAX((size_t)1, (size_t)llround(ds.height * scale));
  mac_inc_ensure(pw, ph, scale, ds.width, ds.height);
  uint8_t *ref_px = NULL;
  CGContextRef ref_ctx = mac_make_srgb_ctx(pw, ph, scale, &ref_px);
  if (!ref_ctx || !g_inc_px) { if (ref_ctx) CGContextRelease(ref_ctx); free(ref_px); return false; }
  NSRect full = NSMakeRect(0, 0, ds.width, ds.height);
  mac_clear_bg(ref_ctx, full);
  if (g_cap) paint(ref_ctx, 1, full, 1.f);
  uint32_t exact = 0, over1 = 0, max_d = 0, fx = 0, fy = 0;
  for (size_t y = 0; y < ph; y++) {
    const uint8_t *a = g_inc_px + y * pw * 4, *b = ref_px + y * pw * 4;
    for (size_t x = 0; x < pw; x++, a += 4, b += 4) {
      uint32_t d0 = (uint32_t)abs((int)a[0] - (int)b[0]), d1 = (uint32_t)abs((int)a[1] - (int)b[1]);
      uint32_t d2 = (uint32_t)abs((int)a[2] - (int)b[2]), d3 = (uint32_t)abs((int)a[3] - (int)b[3]);
      uint32_t md = MAX(MAX(d0, d1), MAX(d2, d3));
      if (md) {
        if (!exact) { fx = (uint32_t)x; fy = (uint32_t)y; }
        exact++;
        if (md > 1) over1++;
        if (md > max_d) max_d = md;
      }
    }
  }
  uint32_t cv_over = UINT32_MAX;
  if (cv_front >= 0 && cv_w == pw && cv_h == ph) { // 画布是 BGRA，参照是 RGBA
    IOSurface *s = cv_surf[cv_front];
    cv_over = 0;
    [s lockWithOptions:kIOSurfaceLockReadOnly seed:nil];
    for (size_t y = 0; y < ph; y++) {
      const uint8_t *a = (const uint8_t *)s.baseAddress + y * (size_t)s.bytesPerRow, *b = ref_px + y * pw * 4;
      for (size_t x = 0; x < pw; x++, a += 4, b += 4)
        cv_over += abs((int)a[2] - (int)b[0]) > 1 || abs((int)a[1] - (int)b[1]) > 1 || abs((int)a[0] - (int)b[2]) > 1 || abs((int)a[3] - (int)b[3]) > 1;
    }
    [s unlockWithOptions:kIOSurfaceLockReadOnly seed:nil];
  }
  CGContextRelease(ref_ctx);
  free(ref_px);
  if (out) {
    out->canvas_over1 = cv_over;
    out->pw = (uint32_t)pw; out->ph = (uint32_t)ph;
    out->diff_exact = exact; out->diff_over1 = over1; out->max_diff = max_d;
    out->first_x = fx; out->first_y = fy; out->scale = (double)scale;
  }
  return true;
}
bool mac_golden_region(float x, float y, float w, float h, int corrupt_dx, MacGoldenRegion *out) {
  if (out) memset(out, 0, sizeof *out);
  if (!g_doc || w <= 0.f || h <= 0.f) return false;
  mac_flush_damage();
  NSSize ds = g_doc.bounds.size;
  CGFloat scale = g_win && g_win.backingScaleFactor > 0 ? g_win.backingScaleFactor : 2.0;
  size_t pw = MAX((size_t)1, (size_t)llround(ds.width * scale)), ph = MAX((size_t)1, (size_t)llround(ds.height * scale));
  uint8_t *px = NULL;
  CGContextRef ctx = mac_make_srgb_ctx(pw, ph, scale, &px);
  if (!ctx) return false;
  uint32_t saved_f = g_field;
  g_field = 0;
  NSRect full = NSMakeRect(0, 0, ds.width, ds.height);
  mac_clear_bg(ctx, full);
  if (g_cap) paint(ctx, 1, full, 1.f);
  g_field = saved_f;
  size_t x0 = MIN(pw, (size_t)MAX(0L, llround(x * scale))), y0 = MIN(ph, (size_t)MAX(0L, llround(y * scale)));
  size_t x1 = MIN(pw, (size_t)MAX(0L, llround((x + w) * scale))), y1 = MIN(ph, (size_t)MAX(0L, llround((y + h) * scale)));
  if (x1 <= x0 || y1 <= y0) { CGContextRelease(ctx); free(px); return false; }
  const uint8_t *bg0 = px + (y0 * pw + x0) * 4;
  double sr = 0, sg = 0, sb = 0, sa = 0, eg = 0;
  size_t cnt = 0, ink = 0, epairs = 0;
  uint32_t fnv = 2166136261u;
  for (size_t py = y0; py < y1; py++) {
    for (size_t px_i = x0; px_i < x1; px_i++) {
      long sx = (long)px_i + corrupt_dx;
      size_t cx = sx < 0 ? 0 : ((size_t)sx >= pw ? pw - 1 : (size_t)sx);
      const uint8_t *p = px + (py * pw + cx) * 4;
      sr += p[0]; sg += p[1]; sb += p[2]; sa += p[3];
      if (abs((int)p[0] - (int)bg0[0]) + abs((int)p[1] - (int)bg0[1]) + abs((int)p[2] - (int)bg0[2]) > 24) ink++;
      for (int k = 0; k < 4; k++) fnv = (fnv ^ p[k]) * 16777619u;
      if (px_i + 1 < x1) {
        long sx2 = (long)(px_i + 1) + corrupt_dx;
        size_t cx2 = sx2 < 0 ? 0 : ((size_t)sx2 >= pw ? pw - 1 : (size_t)sx2);
        const uint8_t *q = px + (py * pw + cx2) * 4;
        eg += (abs((int)p[0] - (int)q[0]) + abs((int)p[1] - (int)q[1]) + abs((int)p[2] - (int)q[2])) / 3.0;
        epairs++;
      }
      if (py + 1 < y1) {
        const uint8_t *q = px + ((py + 1) * pw + cx) * 4;
        eg += (abs((int)p[0] - (int)q[0]) + abs((int)p[1] - (int)q[1]) + abs((int)p[2] - (int)q[2])) / 3.0;
        epairs++;
      }
      cnt++;
    }
  }
  CGContextRelease(ctx);
  free(px);
  if (out && cnt) {
    out->mean_r = sr / cnt; out->mean_g = sg / cnt; out->mean_b = sb / cnt; out->mean_a = sa / cnt;
    out->ink_ratio = (double)ink / cnt;
    out->edge_energy = epairs ? eg / epairs : 0.0;
    out->width_px = (uint32_t)(x1 - x0); out->height_px = (uint32_t)(y1 - y0);
    out->fnv1a = fnv;
  }
  return cnt > 0;
}

static double ms(uint64_t a) { return (kuaw_now() - a) / 1e6; }
void mac_render(void) {
  NSSize v = g_scroll.contentSize;
  uint64_t t = kuaw_now();
  g_measured = 0;
  g_fi.laid = core_layout(v.width, v.height);
  g_fi.measured = g_measured;
  if (g_fi.laid) {
    [g_doc setFrameSize:NSMakeSize(v.width, MAX(v.height, g_nodes[1].h))];
  }
  field_sync();
#ifdef KUAW_WITH_EXT
  if (g_marked && g_marked_for != g_surface) { // 组到一半焦点走了：半截拼音作废，不能带到别处去
    g_marked = nil;
    [NSTextInputContext.currentInputContext discardMarkedText];
  }
#endif
  match_theme();
  g_fi.layout_ms = ms(t);
  t = kuaw_now();
  mac_flush_damage();
  [(KView *)g_doc stale];
  @autoreleasepool {
    [g_win displayIfNeeded];
  }
  g_fi.draw_ms = ms(t);
}
// ---------- 动画时钟：有动画才走，播完就停，平时一次都不唤醒 ----------
static id g_link; // CADisplayLink，macOS 14 起窗口才给
static CFRunLoopTimerRef g_link_timer;
static uint32_t g_anim_steps;
static double g_anim_ms, g_anim_max;
uint32_t mac_anim_steps(bool *running, bool *vsync, double *total_ms, double *max_ms) {
  *total_ms = g_anim_ms;
  *max_ms = g_anim_max;
  *running = g_link_timer != NULL;
  *vsync = g_link != nil;
  return g_anim_steps;
}
uint32_t mac_glass(void) { return !g_glass ? 0 : !g_win.opaque && g_win.backgroundColor.alphaComponent == 0 ? 1 : 2; }
static void anim_step(void) {
  uint64_t t = kuaw_now();
  bool nl = false, on = core_anim_tick(t, &nl);
  g_anim_steps++;
  if (nl || !on) mac_render();
  else { // 只有合成通道在动：不用重排，挪一下输入框、重画动过的地方就行
    field_sync();
    mac_flush_damage();
    @autoreleasepool {
      [g_win displayIfNeeded];
    }
  }
  g_anim_ms += ms(t);
  g_anim_max = MAX(g_anim_max, ms(t));
  if (!on) mac_anim_clock();
}
@interface KTicker : NSObject
@end
@implementation KTicker
- (void)tick:(id)link {
  if (g_link_timer) CFRunLoopTimerSetNextFireDate(g_link_timer, CFAbsoluteTimeGetCurrent() + .04);
  anim_step();
}
@end
static void on_link_timer(CFRunLoopTimerRef t, void *x) { anim_step(); }
void mac_anim_clock(void) {
  bool want = core_animating();
  if (want == (g_link_timer != NULL)) return;
  if (!want) {
    CFRunLoopTimerInvalidate(g_link_timer);
    CFRelease(g_link_timer);
    g_link_timer = NULL;
    ((void (*)(id, SEL))objc_msgSend)(g_link, NSSelectorFromString(@"invalidate"));
    g_link = nil;
    return;
  }
  SEL make = NSSelectorFromString(@"displayLinkWithTarget:selector:");
  if ([g_win respondsToSelector:make]) {
    g_link = ((id (*)(id, SEL, id, SEL))objc_msgSend)(g_win, make, [KTicker new], @selector(tick:));
    ((void (*)(id, SEL, id, id))objc_msgSend)(g_link, NSSelectorFromString(@"addToRunLoop:forMode:"), NSRunLoop.mainRunLoop, NSRunLoopCommonModes);
  }
  // 显示器时钟正常走时每次都会把定时器往后推 40 ms，不会重踩；窗口隐藏、被完全挡住或息屏停摆时以 60Hz 接管把动画播完
  double every = g_link ? 1 / 60. : 1 / 120., first = g_link ? .04 : every;
  g_link_timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + first, every, 0, 0, on_link_timer, NULL);
  CFRunLoopAddTimer(CFRunLoopGetMain(), g_link_timer, kCFRunLoopCommonModes);
}
void mac_apply(const uint8_t *b, size_t n) {
  FrameInfo f = {0};
  uint64_t t = kuaw_now();
  const char *e = core_apply(b, n, &f);
  f.decode_ms = ms(t);
  g_fi = f;
  g_frames++;
  if (e) {
    fprintf(stderr, "拒收一帧: %s\n", e);
    g_rejects++;
  }
}

#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
extern void mac_drain_pending(void);
typedef struct {
  void (*fn)(void *);
  void *ud;
} MacExtMainCall;
static void mac_ext_invoke_main(void *ctx) {
  MacExtMainCall *c = (MacExtMainCall *)ctx;
  if (!c) return;
  if (g_doc != nil) mac_drain_pending();
  if (c->fn) c->fn(c->ud);
  free(c);
}
static void *mac_ext_root_view(void) { return (__bridge void *)g_doc; }
static float mac_ext_scale(void) {
  CGFloat s = g_win ? g_win.backingScaleFactor : NSScreen.mainScreen.backingScaleFactor;
  return s > 0 ? (float)s : 2.0f;
}
static float mac_ext_page_scroll(void) { return 0.f; }
static bool mac_ext_is_main(void) { return NSThread.isMainThread; }
static void mac_ext_run_main(void (*fn)(void *), void *ud) {
  if (!fn) return;
  if (NSThread.isMainThread && g_doc != nil) {
    mac_drain_pending();
    fn(ud);
    return;
  }
  MacExtMainCall *c = (MacExtMainCall *)malloc(sizeof(MacExtMainCall));
  if (!c) return;
  c->fn = fn;
  c->ud = ud;
  dispatch_async_f(dispatch_get_main_queue(), c, mac_ext_invoke_main);
}
__attribute__((constructor)) static void mac_ext_register_ui_bridge(void) {
  static const KuawExtUiBridge b = {
    KUAW_EXT_UI_MACOS,
    mac_ext_root_view,
    mac_ext_scale,
    mac_ext_page_scroll,
    mac_ext_is_main,
    mac_ext_run_main,
    NULL,
  };
  kuaw_ext_set_ui_bridge(&b);
}
#endif
