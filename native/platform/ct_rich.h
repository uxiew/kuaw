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
// 当前节点处于活跃静态文本选区时，生成单段 UTF-16 选区高亮块（铺在分段底色之上、文字字形之下）
static bool ct_sel_bg(const Node *n, CFAttributedStringRef a, float al, CtBg *out) {
  if (!n || !g_nodes || n < g_nodes || n >= g_nodes + g_cap || n->kind != K_TEXT) return false;
  uint32_t id = (uint32_t)(n - g_nodes), lo = 0, hi = 0;
  if (!core_selection_range(id, &lo, &hi)) return false;
  CFIndex all = CFAttributedStringGetLength(a);
  CFIndex st = (CFIndex)core_u8_advance_u16(n->text, n->len, 0, lo);
  CFIndex ed = st + (CFIndex)core_u8_advance_u16(n->text, n->len, lo, hi);
  if (ed > all) ed = all;
  if (st >= ed) return false;
  *out = (CtBg){st, ed, fade(KSEL_BG, al)};
  return (out->c & 255u) != 0;
}
// 复用 CoreText 单行/多行排版反查局部内容坐标 (lx, ly) 对应的 UTF-8 码点字节偏移；a 由本函数释放
static uint32_t ct_hit_index(const Node *n, CFAttributedStringRef a, int align, float w, float h, float lx, float ly) {
  if (!n || !n->text || !n->len || w <= 0.f || h <= 0.f) {
    if (a) CFRelease(a);
    return 0;
  }
  if (ly < -6.f) { CFRelease(a); return 0; }
  if (ly > h + 6.f) { CFRelease(a); return n->len; }
  CFIndex all = CFAttributedStringGetLength(a), u16 = 0;
  CTLineRef l = NULL;
  CGFloat up = 0, down = 0, gap = 0, tw = 0;
  bool multi = false;
  if (!core_single(n)) {
    if (memchr(n->text, '\n', n->len) || (n->kind != K_INPUT && n->tw >= 0 && ceilf(n->tw) > w)) multi = true;
    else if (n->kind == K_INPUT || n->tw < 0) {
      l = CTLineCreateWithAttributedString(a);
      tw = CTLineGetTypographicBounds(l, &up, &down, &gap);
      multi = ceil(tw) > w;
    }
  }
  if (multi) {
    if (l) { CFRelease(l); l = NULL; }
    CGFloat fh = MIN((CGFloat)h + 4.0, MAX(64.0, ceil((CGFloat)ly) + 64.0));
    CTFramesetterRef fs = CTFramesetterCreateWithAttributedString(a);
    CGPathRef p = CGPathCreateWithRect(CGRectMake(0, 0, w, fh), NULL);
    CTFrameRef fr = CTFramesetterCreateFrame(fs, CFRangeMake(0, 0), p, NULL);
    CFArrayRef lines = CTFrameGetLines(fr);
    CFIndex cnt = CFArrayGetCount(lines);
    if (cnt > 0) {
      CGPoint *o = malloc((size_t)cnt * sizeof *o);
      CTFrameGetLineOrigins(fr, CFRangeMake(0, 0), o);
      CFIndex pick = cnt - 1;
      for (CFIndex i = 0; i < cnt; i++) {
        CTLineRef li = (CTLineRef)CFArrayGetValueAtIndex(lines, i);
        CGFloat ai = 0, di = 0, gi = 0;
        CTLineGetTypographicBounds(li, &ai, &di, &gi);
        CGFloat bot = fh - (o[i].y - di - gi);
        if (ly <= bot || i == cnt - 1) { pick = i; break; }
      }
      CTLineRef pl = (CTLineRef)CFArrayGetValueAtIndex(lines, pick);
      CFRange lr = CTLineGetStringRange(pl);
      CGFloat plw = CTLineGetTypographicBounds(pl, NULL, NULL, NULL);
      CGFloat rx = lx - o[pick].x;
      if (rx <= 0.0) u16 = lr.location;
      else if (rx >= plw) {
        CFIndex end_i = lr.location + lr.length;
        if (pick + 1 < cnt && end_i > lr.location) {
          CFStringRef sref = CFAttributedStringGetString(a);
          UniChar last_ch = CFStringGetCharacterAtIndex(sref, end_i - 1);
          if (last_ch == '\n' || last_ch == '\r') end_i--;
        }
        u16 = end_i;
      } else {
        CFIndex idx = CTLineGetStringIndexForPosition(pl, CGPointMake(rx, 0));
        u16 = idx == kCFNotFound ? lr.location : idx;
      }
      free(o);
    }
    CFRelease(fr);
    CGPathRelease(p);
    CFRelease(fs);
  } else {
    if (!l) {
      l = CTLineCreateWithAttributedString(a);
      tw = CTLineGetTypographicBounds(l, &up, &down, &gap);
    }
    float dx = align == KTA_CENTER ? (float)MAX(0.f, roundf((w - (float)tw) * 0.5f))
             : align == KTA_RIGHT  ? (float)MAX(0.f, roundf(w - (float)tw))
             : 0.f;
    CGFloat rx = lx - dx;
    if (rx <= 0.0) u16 = 0;
    else if (rx >= tw) u16 = all;
    else {
      CFIndex idx = CTLineGetStringIndexForPosition(l, CGPointMake(rx, 0));
      u16 = idx == kCFNotFound ? 0 : idx;
    }
    CFRelease(l);
  }
  if (u16 < 0) u16 = 0;
  if (u16 > all) u16 = all;
  CFRelease(a);
  return core_u16_to_u8(n->text, n->len, (uint32_t)u16);
}

