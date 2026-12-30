// 苹果两端（macOS、iOS）共用的文字和画笔：CoreText 量字排字，CoreGraphics 落笔。画什么由 core/paint.c 决定。
// 用之前先定义 static CTFontRef font(float size, bool bold, bool mono)（取系统字体的接口两端不一样）和 CG_PEN_TOUCH（是不是触屏）。
#pragma once
#include <CoreText/CoreText.h>
#include <ImageIO/ImageIO.h>
#include "ct_rich.h"

// ---------- 文字 ----------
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

// ---------- 画笔 ----------
static void fill(CGContextRef c, CGRect f, float rad, uint32_t bg, float bw, uint32_t line) {
  if (bw > 0) f = CGRectInset(f, bw / 2, bw / 2); // 描边以线为中心，往里缩半条线宽才不会糊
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
static void pen_text(void *g, uint32_t id, const float in[4], const char *s_ptr, uint32_t s_len, uint32_t fg, int align, float al) {
  CGContextRef c = g;
  Node *n = &g_nodes[id];
  const KStyle *s = style_of(n);
  float x = in[0], y = in[1], w = in[2], h = in[3];
  CFAttributedStringRef a = attr(s_ptr, s_len, font_for(s), fg, align);
  CtBg *bgs = NULL, sel_bg;
  uint32_t nbg = 0;
  if (n->nspan) {
    bgs = malloc(n->nspan * sizeof *bgs);
    a = ct_spans(n, a, font, al, bgs, &nbg);
  }
  bool has_sel = ct_sel_bg(n, a, al, &sel_bg);
  CGContextSaveGState(c);
  CGContextClipToRect(c, CGRectMake(x, y, w, h));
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
static void pen_box(void *g, const KBox *b) { fill(g, CGRectMake(b->x, b->y, b->w, b->h), b->rad, b->bg, b->bw, b->line); }
static CGPathRef cg_path(const SvgCmd *cmd, uint32_t n, float ox, float oy, float k) {
  CGMutablePathRef path = CGPathCreateMutable();
  for (uint32_t i = 0; i < n; i++) {
    float p[6];
    for (int j = 0; j < 6; j++) p[j] = (j & 1 ? oy : ox) + cmd[i].p[j] * k;
    switch (cmd[i].op) {
    case SVG_M: CGPathMoveToPoint(path, NULL, p[4], p[5]); break;
    case SVG_L: CGPathAddLineToPoint(path, NULL, p[4], p[5]); break;
    case SVG_C: CGPathAddCurveToPoint(path, NULL, p[0], p[1], p[2], p[3], p[4], p[5]); break;
    case SVG_Z: CGPathCloseSubpath(path); break;
    }
  }
  return path;
}
static void pen_path(void *g, const SvgCmd *cmd, uint32_t n, uint32_t rgba) {
  CGPathRef path = cg_path(cmd, n, 0, 0, 1);
  CGContextSetFillColorWithColor(g, color(rgba));
  CGContextAddPath(g, path);
  CGContextEOFillPath(g);
  CGPathRelease(path);
}
static void pen_svg(void *g, uint32_t id, float ox, float oy, float k, float lw, uint32_t rgba) {
  CGContextRef c = g;
  const Svg *sv = g_nodes[id].svg;
  CGPathRef path = cg_path(sv->cmds, sv->ncmd, ox, oy, k);
  CGContextSaveGState(c);
  if (sv->mode & SVG_FILL) {
    CGContextSetFillColorWithColor(c, color(rgba));
    CGContextAddPath(c, path);
    if (sv->mode & SVG_EVENODD) CGContextEOFillPath(c);
    else CGContextFillPath(c);
  }
  if (sv->mode & SVG_STROKE) {
    CGContextSetStrokeColorWithColor(c, color(rgba));
    CGContextSetLineWidth(c, lw);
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
} ImgCache;
static CGImageRef decode_image(Node *n) {
  Img *im = n->img;
  if (!im || !im->data || !im->size) return NULL;
  ImgCache *c = (ImgCache *)n->view;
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
void plat_destroy(uint32_t id) {
  ImgCache *c = (ImgCache *)g_nodes[id].view;
  if (!c) return;
  if (c->cg) CGImageRelease(c->cg);
  free(c);
  g_nodes[id].view = NULL;
}
void plat_damage(uint32_t id) { (void)id; }

#ifdef KUAW_WITH_EXT
static inline void cg_surface_blit(void *g, float x, float y, float w, float h, const uint32_t *argb_premul, uint32_t px_w, uint32_t px_h, uint32_t stride_px, float alpha) {
  if (!g || !argb_premul || !px_w || !px_h || px_w > 16384u || px_h > 16384u || stride_px > 65536u || w <= 0.f || h <= 0.f || alpha <= 0.f) return;
  uint32_t row_px = stride_px >= px_w ? stride_px : px_w;
  size_t row_bytes = (size_t)row_px * 4u;
  CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, argb_premul, row_bytes * (size_t)px_h, NULL);
  if (cs && dp) {
    CGImageRef cg = CGImageCreate(
      px_w, px_h, 8, 32, row_bytes, cs,
      (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | (CGBitmapInfo)kCGBitmapByteOrder32Little,
      dp, NULL, true, kCGRenderingIntentDefault
    );
    if (cg) {
      CGContextRef c = (CGContextRef)g;
      CGContextSaveGState(c);
      CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
      if (alpha < 1.f) CGContextSetAlpha(c, alpha);
      CGContextTranslateCTM(c, x, y + h);
      CGContextScaleCTM(c, 1, -1);
      CGContextDrawImage(c, CGRectMake(0, 0, w, h), cg);
      CGContextRestoreGState(c);
      CGImageRelease(cg);
    }
  }
  if (dp) CGDataProviderRelease(dp);
  if (cs) CGColorSpaceRelease(cs);
}
#endif

static void pen_image(void *g, uint32_t id, const float in[4], float rad, float al) {
  CGContextRef c = g;
  Node *n = &g_nodes[id];
  CGImageRef cg = decode_image(n);
  if (!cg) return;
  float iw = (float)CGImageGetWidth(cg), ih = (float)CGImageGetHeight(cg), dst[4];
  if (iw <= 0 || ih <= 0) return;
  core_image_fit_rect(n->img->fit, in[2], in[3], iw, ih, dst);
  CGContextSaveGState(c);
  if (rad > 0 || n->img->fit == IMG_FIT_COVER) {
    CGRect r = CGRectMake(in[0], in[1], in[2], in[3]);
    CGPathRef cp = rad > 0 ? CGPathCreateWithRoundedRect(r, rad, rad, NULL) : CGPathCreateWithRect(r, NULL);
    CGContextAddPath(c, cp);
    CGContextClip(c);
    CGPathRelease(cp);
  }
  CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
  if (al < 1) CGContextSetAlpha(c, al);
  CGContextTranslateCTM(c, in[0] + dst[0], in[1] + dst[1] + dst[3]);
  CGContextScaleCTM(c, 1, -1);
  CGContextDrawImage(c, CGRectMake(0, 0, dst[2], dst[3]), cg);
  CGContextRestoreGState(c);
}
static void pen_clip(void *g, const float r[4], float scroll, bool scroller) {
  (void)scroller;
  CGContextSaveGState(g);
  CGContextClipToRect(g, CGRectMake(r[0], r[1], r[2], r[3]));
  if (scroll != 0) CGContextTranslateCTM(g, 0, -scroll);
}
static void pen_xform(void *g, const float m[5], float rot) {
  CGContextSaveGState(g);
  CGContextTranslateCTM(g, m[0] + m[2], m[1] + m[3]);
  CGContextScaleCTM(g, m[4], m[4]);
  if (rot != 0) CGContextRotateCTM(g, rot);
  CGContextTranslateCTM(g, -m[0], -m[1]);
}
static void pen_pop(void *g) { CGContextRestoreGState(g); }
static void pen_unxform(void *g, float rot) { (void)rot; CGContextRestoreGState(g); }
static void paint(CGContextRef c, CGRect r) { // r：要画的范围，布局坐标
  static const KPaintOps ops = {pen_box, pen_text, pen_svg, pen_image, pen_path, pen_clip, pen_pop, pen_xform, pen_unxform, CG_PEN_TOUCH};
  core_paint(&ops, c, (const float[4]){(float)CGRectGetMinX(r), (float)CGRectGetMinY(r), (float)CGRectGetMaxX(r), (float)CGRectGetMaxY(r)}, g_field);
}
