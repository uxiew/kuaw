// macOS 平台层。文字、按钮、边框都用 CoreText / CoreGraphics 自己画；
// 输入框只有一个系统 NSTextField，谁被点中就挪到谁那里，输入法、光标、撤销都归它管。
#import "mac.h"
#import <CoreText/CoreText.h>
#import <QuartzCore/QuartzCore.h>

NSWindow *g_win;
NSView *g_doc;
NSTextField *g_edit;
FrameInfo g_fi;
uint32_t g_frames, g_rejects, g_draws;
static NSView *g_clip; // 只露一半时把输入框裁掉
static uint32_t g_hot, g_down;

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
static CFAttributedStringRef attr(const char *s, uint32_t n, float size, bool bold, uint32_t c) {
  CFStringRef t = (__bridge_retained CFStringRef)str(s, n);
  const void *k[] = {kCTFontAttributeName, kCTForegroundColorAttributeName}, *v[] = {font(size, bold), color(c)};
  CFDictionaryRef d = CFDictionaryCreate(NULL, k, v, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFAttributedStringRef a = CFAttributedStringCreate(NULL, t, d);
  CFRelease(d);
  CFRelease(t);
  return a;
}
void plat_measure(const char *s, uint32_t n, float size, bool bold, float maxw, float *w, float *h) {
  CFAttributedStringRef a = attr(s, n, size, bold, 255);
  if (maxw <= 0) {
    CTLineRef l = CTLineCreateWithAttributedString(a);
    CGFloat u, d, g;
    *w = ceil(CTLineGetTypographicBounds(l, &u, &d, &g));
    *h = ceil(u + d + g);
    CFRelease(l);
  } else {
    CTFramesetterRef f = CTFramesetterCreateWithAttributedString(a);
    CGSize z = CTFramesetterSuggestFrameSizeWithConstraints(f, CFRangeMake(0, 0), NULL, CGSizeMake(maxw, CGFLOAT_MAX), NULL);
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
static void draw_text(CGContextRef c, Node *n, bool center) {
  const KStyle *s = style_of(n);
  float x, y, w, h;
  core_inner(n, &x, &y, &w, &h);
  if (!n->text || !n->len || w <= 0 || h <= 0) return;
  CFAttributedStringRef a = attr(n->text, n->len, font_of(s), s->flags & S_BOLD, s->fg);
  CGContextSaveGState(c);
  CGContextClipToRect(c, NSMakeRect(x, y, w, h));
  CGContextSetTextMatrix(c, CGAffineTransformMakeScale(1, -1));
  CTLineRef l = CTLineCreateWithAttributedString(a);
  CGFloat up, down, gap, tw = CTLineGetTypographicBounds(l, &up, &down, &gap);
  if (!core_single(n) && ceil(tw) > w) { // 多行：CoreText 的坐标朝上，翻过来画
    CTFramesetterRef fs = CTFramesetterCreateWithAttributedString(a);
    CGPathRef p = CGPathCreateWithRect(CGRectMake(0, 0, w, h + 2), NULL);
    CTFrameRef fr = CTFramesetterCreateFrame(fs, CFRangeMake(0, 0), p, NULL);
    CGContextSetTextMatrix(c, CGAffineTransformIdentity);
    CGContextTranslateCTM(c, x, y + h + 2);
    CGContextScaleCTM(c, 1, -1);
    CTFrameDraw(fr, c);
    CFRelease(fr);
    CGPathRelease(p);
    CFRelease(fs);
  } else {
    if (s->flags & S_ELLIPSIS && ceil(tw) > w) {
      CFAttributedStringRef dots = attr("…", 3, font_of(s), s->flags & S_BOLD, s->fg);
      CTLineRef d = CTLineCreateWithAttributedString(dots), cut = CTLineCreateTruncatedLine(l, w, kCTLineTruncationEnd, d);
      if (cut) {
        CFRelease(l);
        l = cut;
      }
      CFRelease(d);
      CFRelease(dots);
    }
    float line = ceil(up + down + gap), top = n->kind == K_TEXT ? 0 : roundf((h - line) / 2);
    CGContextSetTextPosition(c, center ? x + MAX(0, roundf((w - tw) / 2)) : x, y + top + up);
    CTLineDraw(l, c);
  }
  CFRelease(l);
  CFRelease(a);
  CGContextRestoreGState(c);
}
static void paint(CGContextRef c, uint32_t id, NSRect r) {
  Node *n = &g_nodes[id];
  NSRect f = NSMakeRect(n->x, n->y, n->w, n->h);
  if (n->flags & NF_HIDE || !NSIntersectsRect(f, r)) return; // 看不见的整棵跳过
  const KStyle *s = style_of(n);
  float bw = border_of(s), rad = radius_of(s);
  fill(c, f, rad, s->bg, bw, n->kind == K_INPUT && id == g_field ? 0x0067c0ff : s->border);
  if (n->kind == K_BUTTON && id == g_hot) fill(c, f, rad, id == g_down ? 0x00000024 : 0x00000010, 0, 0); // 悬停、按下：在自己的颜色上压暗一点
  if (n->kind == K_TEXT || n->kind == K_BUTTON || (n->kind == K_INPUT && id != g_field)) draw_text(c, n, n->kind == K_BUTTON); // 正在编辑的由系统控件显示
  if (n->vl) {
    CGContextSaveGState(c);
    CGContextClipToRect(c, f);
    CGContextTranslateCTM(c, 0, -n->vl->scroll);
    r = NSOffsetRect(NSIntersectionRect(r, f), 0, n->vl->scroll);
  }
  for (uint32_t k = n->first; k; k = g_nodes[k].next) paint(c, k, r);
  if (!n->vl) return;
  CGContextRestoreGState(c);
  float all = n->vl->total * n->vl->rowh;
  if (all <= n->h) return;
  float th = MAX(24, n->h * n->h / all), ty = n->y + (n->h - th) * n->vl->scroll / (all - n->h);
  fill(c, NSMakeRect(NSMaxX(f) - 7, ty, 4, th), 2, 0x80808080, 0, 0); // 位置提示条，还不能拖
}

// ---------- 无障碍 ----------
@interface KAxNode : NSAccessibilityElement
@property uint32_t node;
@end
@implementation KAxNode
- (BOOL)accessibilityPerformPress {
  if (g_nodes[_node].used) core_press(_node);
  return YES;
}
- (void)setAccessibilityFocused:(BOOL)on {
  if (on && g_nodes[_node].used) field_enter(_node);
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
// 无障碍树只在有人来问时才建，内容变了就作废
- (NSArray *)accessibilityChildren {
  if (_ax) return _ax;
  NSMutableArray *a = [NSMutableArray array];
  static NSAccessibilityRole const *roles[] = {[K_TEXT] = &NSAccessibilityStaticTextRole, [K_BUTTON] = &NSAccessibilityButtonRole, [K_INPUT] = &NSAccessibilityTextFieldRole};
  for (uint32_t i = 1; i < g_cap; i++) {
    Node *n = &g_nodes[i];
    float box[4], clip[4];
    if (!n->used || n->kind == K_BOX || n->kind == K_VLIST || !core_box(i, box, clip)) continue;
    NSRect r = NSMakeRect(box[0], box[1], box[2], box[3]);
    if (!NSIntersectsRect(r, NSMakeRect(clip[0], clip[1], clip[2], clip[3]))) continue;
    if (i == g_field) {
      [a addObject:NSAccessibilityUnignoredDescendant(g_edit)];
      continue;
    }
    KAxNode *e = [KAxNode accessibilityElementWithRole:*roles[n->kind] frame:NSZeroRect label:nil parent:self];
    e.node = i;
    NSString *t = str(n->text ?: "", n->len);
    if (n->kind == K_BUTTON) e.accessibilityTitle = t;
    else e.accessibilityValue = t;
    r.origin.y = self.bounds.size.height - NSMaxY(r);
    e.accessibilityFrameInParentSpace = r;
    [a addObject:e];
  }
  return _ax = a;
}
// ---------- 鼠标键盘 ----------
- (uint32_t)hit:(NSEvent *)e list:(uint32_t *)l {
  NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
  return core_hit(p.x, p.y, l);
}
- (void)hover:(uint32_t)id {
  if (id == g_hot) return;
  uint32_t was = g_hot;
  g_hot = id;
  if (g_nodes[was].used && g_nodes[was].kind == K_BUTTON) plat_damage(was);
  if (id && g_nodes[id].kind == K_BUTTON) plat_damage(id);
}
- (void)updateTrackingAreas {
  [super updateTrackingAreas];
  if (_track) [self removeTrackingArea:_track];
  _track = [[NSTrackingArea alloc] initWithRect:NSZeroRect options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect owner:self userInfo:nil];
  [self addTrackingArea:_track];
}
- (void)mouseMoved:(NSEvent *)e {
  uint32_t l, id = [self hit:e list:&l];
  [self hover:id];
  [id && g_nodes[id].kind == K_INPUT ? NSCursor.IBeamCursor : NSCursor.arrowCursor set];
}
- (void)mouseExited:(NSEvent *)e { [self hover:0]; }
- (void)mouseDown:(NSEvent *)e {
  uint32_t l, id = [self hit:e list:&l];
  if (id && g_nodes[id].kind == K_INPUT) {
    field_enter(id);
    [g_win displayIfNeeded];
    if (g_field == id) [g_edit.currentEditor mouseDown:e]; // 光标落在点的位置，按住拖动能选中
    return;
  }
  field_leave(true);
  g_down = id;
  [self hover:id];
  if (id) plat_damage(id);
}
- (void)mouseUp:(NSEvent *)e {
  uint32_t l, id = [self hit:e list:&l], was = g_down;
  g_down = 0;
  if (!was || !g_nodes[was].used) return;
  plat_damage(was);
  if (id == was) core_press(id);
}
- (void)scrollWheel:(NSEvent *)e {
  uint32_t l;
  [self hit:e list:&l];
  float d = e.scrollingDeltaY * (e.hasPreciseScrollingDeltas ? 1 : 20); // 普通鼠标滚轮给的是"几格"
  if (l && core_scroll(l, g_nodes[l].vl->scroll - d)) mac_render();
  else [super scrollWheel:e];
}
- (void)keyDown:(NSEvent *)e {
  if (e.keyCode != 48) return; // 只管 Tab；其余按键不传下去，否则系统会响一声
  uint32_t n = core_next_field(0, e.modifierFlags & NSEventModifierFlagShift);
  if (n) field_enter(n);
}
// ---------- 输入框 ----------
- (void)controlTextDidChange:(NSNotification *)x { field_changed(); }
- (void)controlTextDidEndEditing:(NSNotification *)x { field_leave(true); }
- (BOOL)control:(NSControl *)c textView:(NSTextView *)t doCommandBySelector:(SEL)s {
  if (s == @selector(insertTab:) || s == @selector(insertBacktab:)) {
    uint32_t n = core_next_field(g_field, s == @selector(insertBacktab:));
    if (n) field_enter(n);
    return YES;
  }
  if (s == @selector(cancelOperation:)) field_leave(true);
  return s == @selector(cancelOperation:) || s == @selector(insertNewline:);
}
- (void)windowDidResize:(NSNotification *)n { mac_render(); }
- (void)windowDidChangeBackingProperties:(NSNotification *)n {
  core_scale(g_win.backingScaleFactor);
  mac_render();
}
- (void)windowWillClose:(NSNotification *)n { [NSApp terminate:nil]; }
@end

static NSTextView *editor(void) { return (NSTextView *)g_edit.currentEditor; }
bool plat_edit_composing(void) { return editor().hasMarkedText; }
void plat_edit_end_composition(bool commit) {
  NSTextView *e = editor();
  if (!commit) [e setMarkedText:@"" selectedRange:NSMakeRange(0, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
  [e unmarkText];
  [e.inputContext discardMarkedText];
}
char *plat_edit_get(uint32_t *n) {
  NSTextView *e = editor();
  const char *s = (e ? e.string : g_edit.stringValue).UTF8String;
  *n = (uint32_t)strlen(s);
  return strdup(s);
}
void plat_edit_set(const char *s, uint32_t n) { // 光标尽量留在原位
  NSString *t = str(s, n);
  NSRange r = editor().selectedRange;
  g_edit.stringValue = t;
  if (!editor()) return;
  r.location = MIN(r.location, t.length);
  r.length = MIN(r.length, t.length - r.location);
  editor().selectedRange = r;
  [editor().undoManager removeAllActions]; // 别让撤销串到上一个输入框
}
bool plat_edit_show(uint32_t id, const float box[4], const float clip[4], bool restyle) {
  Node *n = &g_nodes[id];
  const KStyle *s = style_of(n);
  NSRect c = NSIntersectionRect(NSMakeRect(box[0], box[1], box[2], box[3]), NSMakeRect(clip[0], clip[1], clip[2], clip[3]));
  if (NSIsEmptyRect(NSIntersectionRect(c, g_doc.visibleRect))) return false;
  if (restyle) {
    g_edit.font = (__bridge NSFont *)font(font_of(s), s->flags & S_BOLD);
    g_edit.textColor = [NSColor colorWithCGColor:color(s->fg)];
  }
  float x, y, w, h, line = ceilf(g_edit.font.ascender - g_edit.font.descender + g_edit.font.leading);
  core_inner(n, &x, &y, &w, &h);
  // 系统文本框左右各自留 2，往外扩 2，和自己画的文字才重合
  NSRect f = NSMakeRect(x - 2, box[1] + (y - n->y) + roundf((h - line) / 2), w + 4, line);
  if (!NSEqualRects(g_clip.frame, c)) g_clip.frame = c;
  f = NSOffsetRect(f, -c.origin.x, -c.origin.y);
  if (!NSEqualRects(g_edit.frame, f)) g_edit.frame = f;
  g_clip.hidden = NO;
  if (!editor()) {
    [g_win makeFirstResponder:g_edit];
    editor().selectedRange = NSMakeRange(g_edit.stringValue.length, 0);
  }
  editor().insertionPointColor = g_edit.textColor;
  return true;
}
void plat_edit_hide(void) {
  if (editor()) [g_win makeFirstResponder:g_doc];
  g_clip.hidden = YES;
}
void plat_destroy(uint32_t id) {
  if (id == g_hot) g_hot = 0;
  if (id == g_down) g_down = 0;
}
void plat_damage(uint32_t id) {
  float b[4], c[4];
  if (!g_doc || !core_box(id, b, c)) return;
  NSRect r = NSIntersectionRect(NSMakeRect(b[0], b[1], b[2], b[3]), NSMakeRect(c[0], c[1], c[2], c[3]));
  if (!NSIsEmptyRect(r)) [g_doc setNeedsDisplayInRect:r];
}

// ---------- 窗口 ----------
@interface KClip : NSView
@end
@implementation KClip
- (BOOL)isFlipped { return YES; }
- (BOOL)clipsToBounds { return YES; }
@end
static NSMenu *menu(void) { // 没有"编辑"菜单，⌘C ⌘V ⌘Z 就不起作用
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
void mac_open(const char *title, int w, int h, bool visible) {
  [NSApplication sharedApplication];
  NSApp.activationPolicy = visible ? NSApplicationActivationPolicyRegular : NSApplicationActivationPolicyAccessory;
  NSApp.mainMenu = menu();
  NSRect at = NSMakeRect(200, 200, w, h);
  g_win = [[NSWindow alloc] initWithContentRect:at styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable backing:NSBackingStoreBuffered defer:NO];
  g_win.title = @(title);
  g_win.releasedWhenClosed = NO;
  g_win.contentMinSize = NSMakeSize(320, 200);
  // 不设这两项，广色域屏上系统每像素给 8 字节，960×640 的窗口一块画布 19 MB、滚动时要三块；我们只用 sRGB，4 字节够了
  g_win.colorSpace = NSColorSpace.sRGBColorSpace;
  g_win.depthLimit = NSWindowDepthTwentyfourBitRGB;
  if (visible) [g_win center];
  else { // 自动化测试用：窗口真的在，但看不见、不抢鼠标
    g_win.alphaValue = 0;
    g_win.ignoresMouseEvents = YES;
  }
  NSScrollView *s = [NSScrollView new];
  s.hasVerticalScroller = YES;
  s.autohidesScrollers = YES; // 页面不比窗口高就不留滚动条的位置
  s.drawsBackground = NO;
  KView *doc = [[KView alloc] initWithFrame:g_win.contentView.bounds];
  g_doc = doc;
  s.documentView = doc;
  g_win.contentView = s;
  g_win.delegate = doc;
  g_clip = [KClip new];
  g_clip.hidden = YES;
  g_edit = [NSTextField textFieldWithString:@""];
  g_edit.bordered = NO;
  g_edit.drawsBackground = NO;
  g_edit.focusRingType = NSFocusRingTypeNone;
  g_edit.usesSingleLineMode = YES;
  g_edit.cell.scrollable = YES;
  g_edit.delegate = doc;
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
static void match_theme(void) { // 标题栏、滚动条跟着页面底色走：深色页面配深色标题栏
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
  if (g_fi.laid) { // 没重排就只重画脏的那几块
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
