// 内联富文本的 CoreText 部分，macOS 和 iOS 共用：给属性串套上分段样式，再按行铺底色块。
// CTLineDraw / CTFrameDraw 画不出圆角底色，得自己算出每一行的位置，先铺色块再盖字。
#pragma once
#include <CoreText/CoreText.h>
#include "kuaw.h"

typedef CTFontRef (*CtFont)(float size, bool bold, bool mono);
typedef struct {
  CFIndex st, ed; // UTF-16 下标，按先后排好、互不重叠
  uint32_t c;
} CtBg;

// base 是挂好整段字体、颜色、对齐的属性串，归这里释放；返回套上分段的新串，归调用方释放。
// bgs 要能放下 n->nspan 个，不需要底色（只是测量）就给 NULL
static CFAttributedStringRef ct_spans(const Node *n, CFAttributedStringRef base, CtFont font, float al, CtBg *bgs, uint32_t *nbg) {
  CFMutableAttributedStringRef a = CFAttributedStringCreateMutableCopy(NULL, 0, base);
  CFIndex all = CFAttributedStringGetLength(a), at = 0;
  uint32_t b = 0, st, ed, fg, bg;
  bool bold, mono;
  CFAttributedStringBeginEditing(a);
  for (uint32_t i = 0; i < n->nspan; i++) {
    const KSpan *sp = &n->spans[i];
    if (!core_span_clip(n, sp, &st, &ed)) continue;
    core_span_resolve(n, sp, &fg, &bg, &bold, &mono);
    CFIndex from = at + core_u8_advance_u16(n->text, n->len, b, st);
    at = from + core_u8_advance_u16(n->text, n->len, st, ed);
    b = ed;
    CFIndex to = MIN(at, all); // 文字不是合法 UTF-8 时整段换成了一个 U+FFFD，比按字节算的短，不夹住会越界崩溃
    if (from >= to) continue;
    CFRange r = CFRangeMake(from, to - from);
    if (sp->mask & (KSPAN_BOLD | KSPAN_MONO)) CFAttributedStringSetAttribute(a, r, kCTFontAttributeName, font(font_of(style_of(n)), bold, mono));
    if (sp->mask & KSPAN_FG) {
      fg = fade(fg, al);
      CGColorRef c = CGColorCreateSRGB((fg >> 24) / 255., (fg >> 16 & 255) / 255., (fg >> 8 & 255) / 255., (fg & 255) / 255.);
      CFAttributedStringSetAttribute(a, r, kCTForegroundColorAttributeName, c);
      CGColorRelease(c);
    }
    if (bgs && (bg = fade(bg, al)) & 255) bgs[(*nbg)++] = (CtBg){from, to, bg};
  }
  CFAttributedStringEndEditing(a);
  CFRelease(base);
  return a;
}
// 省略号从哪个下标开始。CTLineGetStringRange 对截断过的行仍然返回整串，截断点之后的 offset 又全是 0，都不能用；
// 省略号自己那个 run 的起点才是准的，而且一定是所有 run 里最大的
static CFIndex ct_cut(CTLineRef l) {
  CFIndex cut = 0;
  CFArrayRef runs = CTLineGetGlyphRuns(l);
  for (CFIndex i = 0; i < CFArrayGetCount(runs); i++) cut = MAX(cut, CTRunGetStringRange((CTRunRef)CFArrayGetValueAtIndex(runs, i)).location);
  return cut;
}
// 铺一行里 [lo, hi) 这一段文字的底色。(x, y) 是这一行的基线起点；up = 当前坐标系 y 轴朝上
static void ct_line_bgs(CGContextRef c, CTLineRef l, CFIndex lo, CFIndex hi, CGFloat x, CGFloat y, bool up, const CtBg *bgs, uint32_t nbg) {
  if (!nbg) return; // 普通文字每次画都会走到这里
  CGFloat asc, des;
  CTLineGetTypographicBounds(l, &asc, &des, NULL);
  for (uint32_t i = 0; i < nbg && bgs[i].st < hi; i++) {
    CFIndex from = MAX(bgs[i].st, lo), to = MIN(bgs[i].ed, hi);
    if (from >= to) continue;
    CGFloat p = CTLineGetOffsetForStringIndex(l, from, NULL), q = CTLineGetOffsetForStringIndex(l, to, NULL);
    CGRect r = CGRectMake(x + MIN(p, q), up ? y - des : y - asc, fabs(q - p), asc + des); // 从右往左的文字，终点在起点左边
    if (r.size.width <= 0 || r.size.height <= 0) continue;
    CGFloat rad = MIN(2., MIN(r.size.width, r.size.height) / 2); // 圆角比半宽还大时 CoreGraphics 直接断言退出
    CGPathRef path = CGPathCreateWithRoundedRect(r, rad, rad, NULL);
    uint32_t k = bgs[i].c;
    CGContextSetRGBFillColor(c, (k >> 24) / 255., (k >> 16 & 255) / 255., (k >> 8 & 255) / 255., (k & 255) / 255.);
    CGContextAddPath(c, path);
    CGContextFillPath(c);
    CGPathRelease(path);
  }
}
// 折成多行的：同一段跨几行就在每一行各铺一块。坐标系是 CTFrameDraw 用的那个，y 轴朝上
static void ct_frame_bgs(CGContextRef c, CTFrameRef fr, const CtBg *bgs, uint32_t nbg) {
  CFArrayRef lines = CTFrameGetLines(fr);
  CFIndex cnt = CFArrayGetCount(lines);
  if (!nbg || !cnt) return;
  CGPoint *o = malloc((size_t)cnt * sizeof *o);
  CTFrameGetLineOrigins(fr, CFRangeMake(0, 0), o);
  for (CFIndex i = 0; i < cnt; i++) {
    CTLineRef l = (CTLineRef)CFArrayGetValueAtIndex(lines, i);
    CFRange r = CTLineGetStringRange(l);
    while (nbg && bgs->ed <= r.location) bgs++, nbg--; // 前面几行已经铺完的不再看
    ct_line_bgs(c, l, r.location, r.location + r.length, o[i].x, o[i].y, true, bgs, nbg);
  }
  free(o);
}
