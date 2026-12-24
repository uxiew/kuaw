// macOS 平台层。文字、按钮、边框、滚动条都用 CoreText / CoreGraphics 自己画；
// 输入框用共享系统 NSTextField（单行/多行共用窗口 FieldEditor）与按需惰性创建的 NSSecureTextField，输入法、光标、撤销都归它管。
#import "mac.h"
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#include <string.h>

NSWindow *g_win;
NSView *g_doc;
NSTextField *g_edit;
FrameInfo g_fi;
uint32_t g_frames, g_rejects, g_draws;
static NSSecureTextField *g_secure;
static NSView *g_clip; // 只露一半时把输入框裁掉
static bool g_active_secure, g_switching;

static NSTextField *active_tf(void) { return g_active_secure && g_secure ? g_secure : g_edit; }
NSTextView *mac_editor(void) { return (NSTextView *)active_tf().currentEditor; }
NSView *mac_edit_box_view(void) { return active_tf(); }
bool mac_edit_visible(void) { return g_clip && !g_clip.hidden; }

// ---------- 文字 ----------
static CTFontRef font(float size, bool bold) {
  static CTFontRef f[2][128];
  int i = MIN(127, MAX(1, (int)size));
  if (!f[bold][i]) f[bold][i] = (CTFontRef)CFBridgingRetain([NSFont systemFontOfSize:i weight:bold ? NSFontWeightSemibold : NSFontWeightRegular]);
  return f[bold][i];
}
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
static CFAttributedStringRef attr(const char *s, uint32_t n, float size, bool bold, uint32_t c, int align) {
  CFStringRef t = (__bridge_retained CFStringRef)str(s, n);
  CTParagraphStyleRef ps = NULL;
  const void *k[3] = {kCTFontAttributeName, kCTForegroundColorAttributeName, kCTParagraphStyleAttributeName};
  const void *v[3] = {font(size, bold), color(c), NULL};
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
void plat_measure(const char *s, uint32_t n, float size, bool bold, float maxw, float *w, float *h) {
  CFAttributedStringRef a = attr(s, n, size, bold, 255, KTA_LEFT);
  if (maxw <= 0 && !memchr(s, '\n', n)) {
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
static void draw_str(CGContextRef c, Node *n, const char *s_ptr, uint32_t s_len, uint32_t fg, int align) {
  const KStyle *s = style_of(n);
  float x, y, w, h;
  core_inner(n, &x, &y, &w, &h);
  if (!s_ptr || !s_len || w <= 0 || h <= 0) return;
  CFAttributedStringRef a = attr(s_ptr, s_len, font_of(s), (s->flags & S_BOLD) != 0, fg, align);
  CGContextSaveGState(c);
  CGContextClipToRect(c, NSMakeRect(x, y, w, h));
  CGContextSetTextMatrix(c, CGAffineTransformMakeScale(1, -1));
  CTLineRef l = CTLineCreateWithAttributedString(a);
  CGFloat up, down, gap, tw = CTLineGetTypographicBounds(l, &up, &down, &gap);
  if (!core_single(n) && (ceil(tw) > w || memchr(s_ptr, '\n', s_len))) { // 多行或显式换行：CoreText 坐标朝上，翻过来画
    CTFramesetterRef fs = CTFramesetterCreateWithAttributedString(a);
    CGPathRef p = CGPathCreateWithRect(CGRectMake(0, 0, w, h + 4), NULL);
    CTFrameRef fr = CTFramesetterCreateFrame(fs, CFRangeMake(0, 0), p, NULL);
    CGContextSetTextMatrix(c, CGAffineTransformIdentity);
    CGContextTranslateCTM(c, x, y + h + 4);
    CGContextScaleCTM(c, 1, -1);
    CTFrameDraw(fr, c);
    CFRelease(fr);
    CGPathRelease(p);
    CFRelease(fs);
  } else {
    if (s->flags & S_ELLIPSIS && ceil(tw) > w) {
      CFAttributedStringRef dots = attr("…", 3, font_of(s), (s->flags & S_BOLD) != 0, fg, KTA_LEFT);
      CTLineRef d = CTLineCreateWithAttributedString(dots), cut = CTLineCreateTruncatedLine(l, w, kCTLineTruncationEnd, d);
      if (cut) {
        CFRelease(l);
        l = cut;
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
    CGContextSetTextPosition(c, x + dx, y + top + up);
    CTLineDraw(l, c);
  }
  CFRelease(l);
  CFRelease(a);
  CGContextRestoreGState(c);
}
static void draw_node_text(CGContextRef c, uint32_t id, Node *n) {
  const KStyle *s = style_of(n);
  if (n->kind == K_TEXT || n->kind == K_BUTTON) {
    draw_str(c, n, n->text, n->len, s->fg, text_align_of(n, s));
    return;
  }
  if (n->kind != K_INPUT || id == g_field) return;
  if (n->len > 0) {
    if (is_pass_input(n)) {
      uint32_t ml = 0;
      char *m = core_mask_alloc(n->text, n->len, "\xE2\x80\xA2", &ml);
      draw_str(c, n, m, ml, s->fg, KTA_LEFT);
      free(m);
    } else draw_str(c, n, n->text, n->len, s->fg, KTA_LEFT);
  } else if (n->hlen > 0) {
    draw_str(c, n, n->hint, n->hlen, hint_color_of(s), KTA_LEFT);
  }
}
static void draw_svg(CGContextRef c, Node *n) {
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
  CGColorRef col = color(s->fg);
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
static void draw_image(CGContextRef c, Node *n, float rad) {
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
  CGContextTranslateCTM(c, x + dst[0], y + dst[1] + dst[3]);
  CGContextScaleCTM(c, 1, -1);
  CGContextDrawImage(c, CGRectMake(0, 0, dst[2], dst[3]), cg);
  CGContextRestoreGState(c);
}
static void paint(CGContextRef c, uint32_t id, NSRect r) {
  Node *n = &g_nodes[id];
  NSRect f = NSMakeRect(n->x, n->y, n->w, n->h);
  if (n->flags & NF_HIDE || !NSIntersectsRect(f, r)) return; // 看不见的整棵跳过
  const KStyle *s = style_of(n);
  float bw = border_of(s), rad = radius_of(s);
  fill(c, f, rad, s->bg, bw, n->kind == K_INPUT && id == g_field ? 0x0067c0ff : s->border);
  if (n->kind == K_BUTTON && n->hot) {
    if (id == g_down_node) fill(c, f, rad, 0x00000024, 0, 0);
    else if (!n->hsid) fill(c, f, rad, 0x00000010, 0, 0);
  }
  draw_node_text(c, id, n);
  if (n->kind == K_SVG) draw_svg(c, n);
  if (n->kind == K_IMAGE) draw_image(c, n, rad);
  bool scrollable = n->vl || n->sc;
  if (scrollable) {
    float sc = n->vl ? n->vl->scroll : n->sc->scroll;
    float inset = n->sc ? bw : 0;
    NSRect cf = NSInsetRect(f, inset, inset);
    CGContextSaveGState(c);
    CGContextClipToRect(c, cf);
    CGContextTranslateCTM(c, 0, -sc);
    r = NSOffsetRect(NSIntersectionRect(r, cf), 0, sc);
  }
  for (uint32_t k = n->first; k; k = g_nodes[k].next) paint(c, k, r);
  if (!scrollable) return;
  CGContextRestoreGState(c);
  float th[4];
  bool act = false;
  if (core_bar_geom(id, NULL, NULL, NULL, th, &act)) {
    fill(c, NSMakeRect(th[0], th[1], th[2], th[3]), th[2] / 2, act ? 0x808080c8 : 0x80808080, 0, 0);
  }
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

@interface KView : NSView <NSTextFieldDelegate, NSWindowDelegate>
@end
@implementation KView {
  NSArray *_ax;
  NSTrackingArea *_track;
}
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }
- (void)drawRect:(NSRect)r {
  if (!g_cap) return;
  paint(NSGraphicsContext.currentContext.CGContext, 1, r);
  g_draws++;
}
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
- (void)keyDown:(NSEvent *)e {
  char buf[16];
  const char *k = mac_key_name(e, buf);
  if (k && core_key(k, mac_mods(e.modifierFlags))) mac_render();
  // 未消费的按键不传给 super，避免 AppKit 触发系统提示音
}
// ---------- 输入框代理 ----------
- (void)controlTextDidChange:(NSNotification *)x { field_changed(); }
- (void)controlTextDidEndEditing:(NSNotification *)x { if (!g_switching) field_leave(true); }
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
    tf.font = (__bridge NSFont *)font(font_of(s), (s->flags & S_BOLD) != 0);
    tf.textColor = [NSColor colorWithCGColor:color(s->fg)];
    if (n->hlen) {
      CFAttributedStringRef ph = attr(n->hint, n->hlen, font_of(s), (s->flags & S_BOLD) != 0, hint_color_of(s), KTA_LEFT);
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
  if (!tf.currentEditor) {
    tf.stringValue = str(n->text ?: "", n->len);
    [g_win makeFirstResponder:tf];
    ((NSTextView *)tf.currentEditor).selectedRange = NSMakeRange(tf.stringValue.length, 0);
  }
  ((NSTextView *)tf.currentEditor).insertionPointColor = tf.textColor;
  return true;
}
void plat_edit_hide(void) {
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
void plat_damage(uint32_t id) {
  float b[4], c[4];
  if (!g_doc || !core_box(id, b, c)) return;
  NSRect r = NSIntersectionRect(NSMakeRect(b[0], b[1], b[2], b[3]), NSMakeRect(c[0], c[1], c[2], c[3]));
  if (!NSIsEmptyRect(r)) [g_doc setNeedsDisplayInRect:r];
}

// ---------- 原生桌面能力（剪贴板 / 弹出菜单 / 文件选择框）----------
extern bool st_spy;
static NSString *g_mock_menu, *g_mock_dialog, *g_last_menu, *g_mem_clip;
void mac_mock_menu(const char *pick) { g_mock_menu = pick ? @(pick) : nil; }
void mac_mock_dialog(const char *path) { g_mock_dialog = path ? @(path) : nil; }
const char *mac_last_menu(void) { return (g_last_menu ?: @"").UTF8String; }
const char *mac_clip_peek(void) {
  if (g_mem_clip) return g_mem_clip.UTF8String;
  NSString *s = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];
  return (s ?: @"").UTF8String;
}
@interface KMenuTarget : NSObject
@property(copy) NSString *picked;
- (void)pick:(NSMenuItem *)sender;
@end
@implementation KMenuTarget
- (void)pick:(NSMenuItem *)sender { _picked = sender.representedObject; }
@end
static bool headless_mode(void) { return st_spy || getenv("KUAW_REPL") != NULL || getenv("KUAW_HIDDEN") != NULL; }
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
    host_emit(EV_REPLY, req_id, 1, "", 0);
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
  }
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
  g_doc = doc;
  s.documentView = doc;
  g_win.contentView = s;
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
  [g_win makeFirstResponder:doc];
  if (visible) {
    [g_win makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
  } else [g_win orderFrontRegardless];
}
static void match_theme(void) {
  static int was = -1;
  uint32_t c = 0;
  for (uint32_t k = g_nodes[1].first; k && !(c & 255); k = g_nodes[k].next) c = style_of(&g_nodes[k])->bg;
  if (!(c & 255)) return;
  int dark = (c >> 24) * 3 + (c >> 16 & 255) * 6 + (c >> 8 & 255) < 1280;
  if (dark == was) return;
  was = dark;
  g_win.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
  g_win.backgroundColor = [NSColor colorWithCGColor:color(c)];
}
static double ms(uint64_t a) { return (kuaw_now() - a) / 1e6; }
void mac_render(void) {
  NSSize v = ((NSScrollView *)g_win.contentView).contentSize;
  uint64_t t = kuaw_now();
  g_measured = 0;
  g_fi.laid = core_layout(v.width, v.height);
  g_fi.measured = g_measured;
  if (g_fi.laid) {
    [g_doc setFrameSize:NSMakeSize(v.width, MAX(v.height, g_nodes[1].h))];
    g_doc.needsDisplay = YES;
  }
  field_sync();
  match_theme();
  g_fi.layout_ms = ms(t);
  t = kuaw_now();
  [(KView *)g_doc stale];
  [g_win displayIfNeeded];
  [CATransaction flush];
  g_fi.draw_ms = ms(t);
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
