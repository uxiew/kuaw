// iOS 原生宿主（native/platform/ios/ios.m）ASan + UBSan 真 CoreGraphics/CoreText 光栅化与手势/VoiceOver 冒烟测试
#import "ios_uikit_stub.h"
#import "../platform/ios/ios.h"
#include "scenes.h"
#include <stdio.h>
#include <string.h>

static CGContextRef g_test_cg;
CGContextRef UIGraphicsGetCurrentContext(void) { return g_test_cg; }
void KuawIOSSetTestContext(CGContextRef ctx) { g_test_cg = ctx; }

@implementation UIColor {
  CGColorRef _cg;
}
+ (instancetype)colorWithRed:(CGFloat)r green:(CGFloat)g blue:(CGFloat)b alpha:(CGFloat)a {
  UIColor *c = [UIColor new];
  CGFloat comp[4] = {r, g, b, a};
  CGColorSpaceRef sp = CGColorSpaceCreateDeviceRGB();
  c->_cg = CGColorCreate(sp, comp);
  CGColorSpaceRelease(sp);
  return c;
}
+ (UIColor *)clearColor { return [self colorWithRed:0 green:0 blue:0 alpha:0]; }
- (CGColorRef)CGColor { return _cg; }
- (void)dealloc { if (_cg) CGColorRelease(_cg); }
@end

@implementation UIFont
+ (UIFont *)systemFontOfSize:(CGFloat)size weight:(UIFontWeight)weight {
  (void)weight;
  CTFontRef ct = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, size, NULL);
  if (!ct) ct = CTFontCreateWithName(CFSTR("Helvetica"), size, NULL);
  return (__bridge_transfer UIFont *)ct;
}
+ (UIFont *)monospacedSystemFontOfSize:(CGFloat)size weight:(UIFontWeight)weight {
  (void)weight;
  return (__bridge_transfer UIFont *)CTFontCreateWithName(CFSTR("Menlo"), size, NULL);
}
@end

@implementation UIScreen
+ (UIScreen *)mainScreen {
  static UIScreen *s;
  if (!s) {
    s = [UIScreen new];
    s.bounds = CGRectMake(0, 0, 390, 844);
    s.scale = 3.0;
  }
  return s;
}
@end

@implementation UIWindow
@end

@implementation UIApplication
+ (UIApplication *)sharedApplication {
  static UIApplication *app;
  if (!app) app = [UIApplication new];
  return app;
}
- (void)openURL:(NSURL *)url options:(NSDictionary *)options completionHandler:(void (^)(BOOL success))completion {
  (void)options;
  if (completion) completion(url != nil);
}
@end

@implementation NSValue (KuawUIKitStub)
+ (NSValue *)valueWithCGRect:(CGRect)rect {
  return [NSValue valueWithBytes:&rect objCType:@encode(CGRect)];
}
- (CGRect)CGRectValue {
  CGRect r = CGRectZero;
  [self getValue:&r];
  return r;
}
@end

@implementation UITouch
- (CGPoint)locationInView:(UIView *)view { (void)view; return _pt; }
@end

@implementation UIEvent
@end

@implementation UIGestureRecognizer
- (instancetype)initWithTarget:(id)target action:(SEL)action {
  if ((self = [super init])) { _target = target; _action = action; }
  return self;
}
- (CGPoint)locationInView:(UIView *)view { (void)view; return _mockPoint; }
@end

@implementation UILongPressGestureRecognizer
@end

@implementation KuawStubDisplayLink
+ (instancetype)displayLinkWithTarget:(id)target selector:(SEL)sel {
  KuawStubDisplayLink *l = [KuawStubDisplayLink new];
  l.target = target;
  l.selector = sel;
  return l;
}
- (void)addToRunLoop:(NSRunLoop *)runloop forMode:(NSRunLoopMode)mode { (void)runloop; (void)mode; }
@end

@implementation UIView
- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super init])) {
    _frame = frame;
    _bounds = CGRectMake(0, 0, frame.size.width, frame.size.height);
    _contentScaleFactor = 1.0;
    _subviews = [NSMutableArray array];
    _gestureRecognizers = [NSMutableArray array];
  }
  return self;
}
- (void)setFrame:(CGRect)frame {
  _frame = frame;
  _bounds = CGRectMake(0, 0, frame.size.width, frame.size.height);
}
static bool g_stub_full_dirty;
static CGRect g_stub_dirty_rects[16];
static int g_stub_dirty_n;
static void stub_reset_dirty(void) {
  g_stub_full_dirty = false;
  g_stub_dirty_n = 0;
}

- (void)addSubview:(UIView *)view { if (view) [_subviews addObject:view]; }
- (void)addGestureRecognizer:(UIGestureRecognizer *)gr { if (gr) [_gestureRecognizers addObject:gr]; }
- (void)setNeedsDisplay {
  g_stub_full_dirty = true;
  g_stub_dirty_n = 0;
}
- (void)setNeedsDisplayInRect:(CGRect)rect {
  if (g_stub_full_dirty || CGRectIsEmpty(rect)) return;
  if (g_stub_dirty_n < 16) g_stub_dirty_rects[g_stub_dirty_n++] = rect;
  else g_stub_full_dirty = true;
}
- (void)layoutSubviews {}
- (void)safeAreaInsetsDidChange {}
- (void)drawRect:(CGRect)rect { (void)rect; }
- (CGRect)convertRect:(CGRect)rect fromView:(UIView *)view {
  (void)view;
  return rect;
}
- (BOOL)becomeFirstResponder { _isFirstResponder = YES; return YES; }
- (BOOL)endEditing:(BOOL)force {
  (void)force;
  _isFirstResponder = NO;
  for (UIView *sub in _subviews) [sub endEditing:force];
  return YES;
}
- (void)touchesBegan:(NSSet<UITouch *> *)t withEvent:(UIEvent *)e { (void)t; (void)e; }
- (void)touchesMoved:(NSSet<UITouch *> *)t withEvent:(UIEvent *)e { (void)t; (void)e; }
- (void)touchesEnded:(NSSet<UITouch *> *)t withEvent:(UIEvent *)e { (void)t; (void)e; }
- (void)touchesCancelled:(NSSet<UITouch *> *)t withEvent:(UIEvent *)e { (void)t; (void)e; }
- (NSArray *)accessibilityElements { return nil; }
@end

@implementation UITextRange
@end

@implementation UITextField {
  __weak id _chgTarget;
  SEL _chgSel;
}
- (void)addTarget:(id)target action:(SEL)action forControlEvents:(UIControlEvents)controlEvents {
  if (controlEvents & UIControlEventEditingChanged) {
    _chgTarget = target;
    _chgSel = action;
  }
}
- (void)unmarkText { _markedTextRange = nil; }
@end

@implementation KuawStubTextContainer
@end

@implementation UITextView
- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) _textContainer = [KuawStubTextContainer new];
  return self;
}
- (void)unmarkText { _markedTextRange = nil; }
@end

@implementation UIPasteboard
+ (UIPasteboard *)generalPasteboard {
  static UIPasteboard *p;
  if (!p) p = [UIPasteboard new];
  return p;
}
@end

@implementation UIPopoverPresentationController
@end

@implementation UIAlertAction
+ (instancetype)actionWithTitle:(NSString *)title style:(UIAlertActionStyle)style handler:(void (^)(UIAlertAction *))handler {
  UIAlertAction *a = [UIAlertAction new];
  a.title = title;
  a.style = style;
  a.enabled = YES;
  a.handler = handler;
  return a;
}
@end

@implementation UIAlertController
+ (instancetype)alertControllerWithTitle:(NSString *)title message:(NSString *)msg preferredStyle:(UIAlertControllerStyle)style {
  (void)title; (void)msg; (void)style;
  UIAlertController *c = [UIAlertController new];
  c->_actions = [NSMutableArray array];
  c.popoverPresentationController = [UIPopoverPresentationController new];
  return c;
}
- (void)addAction:(UIAlertAction *)action { if (action) [_actions addObject:action]; }
@end

@implementation UIActivityViewController
- (instancetype)initWithActivityItems:(NSArray *)activityItems applicationActivities:(NSArray *)applicationActivities {
  (void)applicationActivities;
  if ((self = [super init])) {
    _activityItems = [activityItems copy];
    _popoverPresentationController = [UIPopoverPresentationController new];
  }
  return self;
}
@end

@implementation UIViewController
- (void)loadView { _view = [[UIView alloc] initWithFrame:UIScreen.mainScreen.bounds]; }
- (void)viewDidLoad {}
- (void)presentViewController:(id)vc animated:(BOOL)flag completion:(void (^)(void))comp {
  (void)flag;
  _presentedVC = vc;
  if (comp) comp();
}
@end

@implementation UIAccessibilityElement
- (instancetype)initWithAccessibilityContainer:(id)container {
  if ((self = [super init])) _accessibilityContainer = container;
  return self;
}
- (BOOL)accessibilityActivate { return NO; }
@end

static uint32_t g_ios_ev[4];
static char g_ios_payload[256];
static int g_ios_ev_n;

typedef struct {
  uint32_t kind, node, seq, len;
  char payload[256];
} IosRecordedEv;
static IosRecordedEv g_ios_ring[32];
static uint32_t g_ios_ring_n;

@interface KuawMockURLProtocol : NSURLProtocol
@property(atomic, assign) BOOL stopped;
@end
@implementation KuawMockURLProtocol
+ (BOOL)canInitWithRequest:(NSURLRequest *)request {
  return [request.URL.host isEqualToString:@"kuaw.mock"];
}
+ (NSURLRequest *)canonicalRequestForRequest:(NSURLRequest *)request { return request; }
- (void)startLoading {
  NSURL *u = self.request.URL;
  NSString *path = u.path ?: @"/";
  if ([path isEqualToString:@"/echo"]) {
    NSData *reqBody = self.request.HTTPBody;
    if (!reqBody && self.request.HTTPBodyStream) {
      NSInputStream *is = self.request.HTTPBodyStream;
      [is open];
      NSMutableData *acc = [NSMutableData data];
      uint8_t tmp[512];
      NSInteger r = 0;
      while ((r = [is read:tmp maxLength:sizeof tmp]) > 0) [acc appendBytes:tmp length:(NSUInteger)r];
      [is close];
      reqBody = acc;
    }
    NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:u
                                                          statusCode:201
                                                         HTTPVersion:@"HTTP/1.1"
                                                        headerFields:@{@"X-Mock": @"ios-urlsession"}];
    [self.client URLProtocol:self didReceiveResponse:resp cacheStoragePolicy:NSURLCacheStorageNotAllowed];
    if (reqBody.length) [self.client URLProtocol:self didLoadData:reqBody];
    [self.client URLProtocolDidFinishLoading:self];
    return;
  }
  if ([path isEqualToString:@"/stream"]) {
    NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:u
                                                          statusCode:200
                                                         HTTPVersion:@"HTTP/1.1"
                                                        headerFields:@{@"Content-Type": @"text/event-stream"}];
    [self.client URLProtocol:self didReceiveResponse:resp cacheStoragePolicy:NSURLCacheStorageNotAllowed];
    NSData *c1 = [@"data: alpha\n" dataUsingEncoding:NSUTF8StringEncoding];
    NSData *c2 = [@"data: 🚀-beta\n" dataUsingEncoding:NSUTF8StringEncoding];
    [self.client URLProtocol:self didLoadData:c1];
    [self.client URLProtocol:self didLoadData:c2];
    [self.client URLProtocolDidFinishLoading:self];
    return;
  }
  if ([path isEqualToString:@"/hang"]) {
    NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:u
                                                          statusCode:200
                                                         HTTPVersion:@"HTTP/1.1"
                                                        headerFields:@{@"Content-Type": @"text/plain"}];
    [self.client URLProtocol:self didReceiveResponse:resp cacheStoragePolicy:NSURLCacheStorageNotAllowed];
    return;
  }
  NSError *err = [NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorFileDoesNotExist userInfo:nil];
  [self.client URLProtocol:self didFailWithError:err];
}
- (void)stopLoading {
  self.stopped = YES;
}
@end

void js_start(const char *path) { (void)path; }
void js_event(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  g_ios_ev[0] = kind; g_ios_ev[1] = node; g_ios_ev[2] = seq; g_ios_ev[3] = n;
  uint32_t c = n < sizeof g_ios_payload - 1 ? n : (uint32_t)sizeof g_ios_payload - 1;
  if (c && s) memcpy(g_ios_payload, s, c);
  g_ios_payload[c] = 0;
  g_ios_ev_n++;
  IosRecordedEv *slot = &g_ios_ring[g_ios_ring_n % 32];
  slot->kind = kind; slot->node = node; slot->seq = seq; slot->len = n;
  if (c && s) memcpy(slot->payload, s, c);
  slot->payload[c] = 0;
  g_ios_ring_n++;
}

static void pump_main_queue(void) {
  [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.015]];
}

int main(void) {
  @autoreleasepool {
    kuaw_ios_register_url_protocol(KuawMockURLProtocol.class);
    unsetenv("KUAW_DATA_DIR");
    KuawIOSViewController *vc = kuaw_ios_make_root_controller("kuaw iOS ProMotion", NULL);
    const char *ios_dd = getenv("KUAW_DATA_DIR");
    BOOL is_dir = NO;
    if (!ios_dd || !ios_dd[0] || ![NSFileManager.defaultManager fileExistsAtPath:@(ios_dd) isDirectory:&is_dir] || !is_dir) {
      fprintf(stderr, "iOS KUAW_DATA_DIR 自动初始化失败: %s\n", ios_dd ? ios_dd : "(null)");
      return 29;
    }
    [vc loadView];
    [vc viewDidLoad];
    KuawIOSView *view = vc.kuawView;
    view.safeAreaInsets = UIEdgeInsetsMake(59, 0, 34, 0); // iPhone 16 Pro 灵动岛 + 底部手势条
    [view layoutSubviews];

    // 1. 构建含中日韩文本、圆角按钮、输入框、SVG 图标与 300 行虚拟列表的帧，并在真实 CoreGraphics 位图上光栅化
    Fb f = {0};
    sc_style(&f, 1, 0, 390, 844, 12, 8, 0xf8fafcffu, SC_INK);
    sc_style(&f, 2, S_BOLD | (8u << S_RADIUS), 160, 38, 10, 8, 0x2563ebffu, SC_WHITE);
    sc_style(&f, 3, (1u << S_BORDER) | (6u << S_RADIUS), 260, 36, 8, 6, SC_WHITE, SC_INK);
    sc_style(&f, 4, 0, 24, 24, 0, 0, 0, 0x0f172affu);
    sc_style(&f, 5, 0, 366, 360, 0, 0, SC_WHITE, SC_INK);
    sc_node(&f, 10, K_BOX, 1, 1, NULL);
    FB_OP(&f, OP_CREATE, 11, K_BUTTON, 2 | (NF_CLICK << 16));
    FB_OP(&f, OP_INSERT, 10, 11, 0);
    sc_text(&f, 11, "开始抓包");
    FB_OP(&f, OP_CREATE, 12, K_INPUT, 3);
    FB_OP(&f, OP_INSERT, 10, 12, 0);
    sc_text(&f, 12, "api");
    sc_hint(&f, 12, "过滤域名…");
    FB_OP(&f, OP_CREATE, 13, K_SVG, 4);
    FB_OP(&f, OP_INSERT, 10, 13, 0);
    sc_svg(&f, 13, SVG_STROKE | SVG_FILL, 24.f, 24.f, 2.f, "M4 12L10 18L20 6");
    FB_OP(&f, OP_ARIA, 13, AX_IMAGE);
    fb_s(&f, "校验通过图标");
    FB_OP(&f, OP_CREATE, 15, K_IMAGE, 4);
    FB_OP(&f, OP_INSERT, 10, 15, 0);
    sc_img(&f, 15, IMG_FIT_COVER, 0.f, 0.f, SC_TINY_PNG_URI);
    FB_OP(&f, OP_ARIA, 15, AX_AUTO);
    fb_s(&f, "状态徽章图");
    FB_OP(&f, OP_CREATE, 14, K_VLIST, 5);
    FB_OP(&f, OP_INSERT, 10, 14, 0);
    FB_OP(&f, OP_VLIST, 14, 300, 32);
    for (uint32_t r = 0; r < 14; r++) {
      sc_node(&f, 100 + r, K_TEXT, 3, 14, "GET /v1/metrics/realtime 200 OK 9.8ms");
      FB_OP(&f, OP_INDEX, 100 + r, r);
    }

    uint8_t *raw = NULL;
    size_t raw_len = fb_raw(&f, &raw);
    host_submit(raw, raw_len);
    free(raw);
    pump_main_queue();

    // 验证灵动岛安全区内边距生效
    if (g_nodes[10].y < 58.5f) {
      fprintf(stderr, "iOS 灵动岛 top safeAreaInset 未生效: y=%.2f\n", g_nodes[10].y);
      return 1;
    }

    // 在真实 CoreGraphics RGBA 位图上下文执行 drawRect，验证真实像素光栅化非空
    int pw = 390, ph = 844;
    uint8_t *pixels = calloc((size_t)(pw * ph * 4), 1);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(pixels, (size_t)pw, (size_t)ph, 8, (size_t)(pw * 4), cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(cs);
    CGContextTranslateCTM(cg, 0, ph);
    CGContextScaleCTM(cg, 1, -1);
    KuawIOSSetTestContext(cg);
    [view drawRect:CGRectMake(0, 0, 390, 844)];
    KuawIOSSetTestContext(NULL);

    size_t painted_px = 0;
    for (int i = 0; i < pw * ph * 4; i += 4) {
      if (pixels[i] < 245 || pixels[i + 2] > 200) painted_px++;
    }
    CGContextRelease(cg);
    free(pixels);
    if (painted_px < 500) {
      fprintf(stderr, "iOS CoreGraphics 位图未绘制出预期元素: painted=%zu\n", painted_px);
      return 2;
    }

    // 2. UITextField markedTextRange 中文拼音预编辑保护
    field_enter(12);
    [view renderNow];
    UITextField *tf = (UITextField *)view.subviews.firstObject.subviews.firstObject;
    g_ios_ev_n = 0;
    tf.markedTextRange = [UITextRange new];
    tf.text = @"api_pin";
    field_changed();
    if (!plat_edit_composing() || g_ios_ev_n != 0) return 3;
    [tf unmarkText];
    tf.text = @"api_拼音";
    field_changed();
    if (plat_edit_composing() || g_ios_ev_n != 1 || g_ios_ev[0] != EV_INPUT || strcmp(g_ios_payload, "api_拼音") != 0) return 4;
    field_leave(true);

    // 3. 触屏快划触发 120Hz CADisplayLink 惯性滑行
    UITouch *touch = [UITouch new];
    NSSet *tset = [NSSet setWithObject:touch];
    touch.pt = CGPointMake(180, 520);
    touch.timestamp = 10.0;
    [view touchesBegan:tset withEvent:nil];
    for (int i = 1; i <= 5; i++) {
      touch.pt = CGPointMake(180, 520 - i * 24);
      touch.timestamp = 10.0 + i * (1.0 / 120.0);
      [view touchesMoved:tset withEvent:nil];
    }
    touch.pt = CGPointMake(180, 400);
    touch.timestamp = 10.0 + 6.0 / 120.0;
    [view touchesEnded:tset withEvent:nil];
    if (!core_flinging() || core_scroll_pos(14) <= 100.f) return 5;
    for (int step = 1; core_flinging() && step < 180; step++) {
      core_fling_tick((uint64_t)((10.05 + step * (1.0 / 120.0)) * 1e9));
      [view renderNow];
    }
    if (core_scroll_pos(14) <= 300.f) return 6;

    // 3.5 动画：真像素。按钮底色 #2563eb 半透明叠在浅底上、整体右移 100，播完停在原位
    core_scroll(14, 0);
    float *bb = (float[]){g_nodes[11].x, g_nodes[11].y, g_nodes[11].w, g_nodes[11].h};
    SC_ANIM(&f, 11, 88, 100, KEASE_LINEAR, KANIM_OPACITY | KANIM_TX, 0, sc_f(0), sc_f(1), sc_f(200), sc_f(0));
    raw_len = fb_raw(&f, &raw);
    host_submit(raw, raw_len);
    free(raw);
    pump_main_queue();
    if (!core_animating()) return 10;
    CADisplayLink *lk = [CADisplayLink new];
    uint32_t px3[3];
    for (int k = 0; k < 3; k++) {
      lk.timestamp = 100.0 + k * .05;
      [view performSelector:@selector(onDisplayLink:) withObject:lk];
      uint8_t *px = calloc((size_t)(pw * ph * 4), 1);
      CGColorSpaceRef sp = CGColorSpaceCreateDeviceRGB();
      CGContextRef g = CGBitmapContextCreate(px, (size_t)pw, (size_t)ph, 8, (size_t)(pw * 4), sp, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
      CGColorSpaceRelease(sp);
      CGContextTranslateCTM(g, 0, ph);
      CGContextScaleCTM(g, 1, -1);
      KuawIOSSetTestContext(g);
      [view drawRect:CGRectMake(0, 0, 390, 844)];
      KuawIOSSetTestContext(NULL);
      int X = (int)(bb[0] + bb[2] - 6) + (k == 1 ? 100 : 0), Y = (int)(bb[1] + bb[3] / 2); // 右边缘内侧，避开文字
      px3[k] = px[(Y * pw + X) * 4]; // 红色分量：按钮 0x25，底 0xf8
      CGContextRelease(g);
      free(px);
    }
    if (px3[0] < 0xf0 || px3[1] < 0x80 || px3[1] > 0x9c || px3[2] > 0x30 || core_animating() || g_ios_ev[0] != EV_ANIM_DONE || g_ios_ev[2] != 88) {
      fprintf(stderr, "iOS 动画像素不对：起点 %02x 中途 %02x 终点 %02x\n", px3[0], px3[1], px3[2]);
      return 11;
    }

    // 4. VoiceOver UIAccessibility 元素树与默认激活
    NSArray *ax = [view accessibilityElements];
    if (ax.count < 3) return 7;
    UIAccessibilityElement *btnEl = ax.firstObject;
    g_ios_ev_n = 0;
    if (![btnEl accessibilityActivate] || g_ios_ev_n != 1 || g_ios_ev[0] != EV_PRESS || g_ios_ev[1] != 11) return 8;

    // 5. UIPasteboard 剪贴板异步读写
    plat_cmd(801, CMD_CLIP_SET, 0, 0, "iOS剪贴板测试", (uint32_t)strlen("iOS剪贴板测试"));
    pump_main_queue();
    plat_cmd(802, CMD_CLIP_GET, 0, 0, "", 0);
    pump_main_queue();
    if (g_ios_ev[0] != EV_REPLY || g_ios_ev[1] != 802 || strcmp(g_ios_payload, "iOS剪贴板测试") != 0) return 9;

    // 6. 内联富文本：分段和等宽都要算进测量；底色铺在每一行字的下面，截断的那行不能糊到省略号上
    const size_t ax_count = ax.count;
    core_reset();
    sc_style(&f, 1, 1u << S_ALIGN, 390, 844, 0, 8, SC_WHITE, SC_INK);
    sc_style(&f, 2, S_WRAP, 100, 0, 0, 0, 0, SC_INK);
    sc_style(&f, 3, 0, 0, 0, 0, 0, 0xfde047ffu, 0xef4444ffu);
    sc_style(&f, 4, S_ELLIPSIS, 100, 0, 0, 0, 0, SC_INK);
    sc_style(&f, 5, S_MONO, 0, 0, 0, 0, 0, SC_INK);
    sc_style(&f, 6, 0, 0, 0, 0, 0, 0, SC_INK);
    sc_style(&f, 7, S_MONO | (1u << S_BORDER), 200, 30, 4, 0, SC_WHITE, SC_INK);
    sc_node(&f, 10, K_BOX, 1, 1, NULL);
    sc_node(&f, 11, K_TEXT, 2, 10, "延迟偏高请检查上游网关连接池"); // 14 个字，每行放得下 7 个
    FB_OP(&f, OP_SPANS, 11, 1, 0, 42, 3 | ((KSPAN_FG | KSPAN_BG) << 16));
    sc_node(&f, 12, K_TEXT, 4, 10, "延迟偏高请检查上游网关连接池");
    FB_OP(&f, OP_SPANS, 12, 1, 6, 36, 3 | (KSPAN_BG << 16)); // 从第 3 个字开始，一直盖过截断点
    sc_node(&f, 13, K_TEXT, 5, 10, "iiiiiiii");
    sc_node(&f, 14, K_TEXT, 5, 10, "mmmmmmmm");
    sc_node(&f, 15, K_TEXT, 6, 10, "iiiiiiii");
    sc_node(&f, 16, K_TEXT, 6, 10, "iiiiiiii");
    FB_OP(&f, OP_SPANS, 16, 1, 0, 8, 5 | (KSPAN_MONO << 16));
    sc_node(&f, 17, K_INPUT, 7, 10, "abc");
    if (fb_apply(&f)) return 12;
    core_layout(390, 844);
    float mw, mh, sw, sh;
    plat_measure_node(&g_nodes[13], 0, &mw, &mh);
    plat_measure_node(&g_nodes[15], 0, &sw, &sh);
    if (g_nodes[13].w != g_nodes[14].w || mw <= sw * 1.5f || g_nodes[16].w != g_nodes[13].w || mh <= 0) {
      fprintf(stderr, "iOS 等宽测量不对：i=%.1f m=%.1f 常规 i=%.1f 分段 i=%.1f\n", g_nodes[13].w, g_nodes[14].w, g_nodes[15].w, g_nodes[16].w);
      return 13;
    }
    uint8_t *px = calloc((size_t)(pw * ph * 4), 1);
    CGColorSpaceRef sp = CGColorSpaceCreateDeviceRGB();
    CGContextRef g = CGBitmapContextCreate(px, (size_t)pw, (size_t)ph, 8, (size_t)(pw * 4), sp, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(sp);
    CGContextTranslateCTM(g, 0, ph);
    CGContextScaleCTM(g, 1, -1);
    KuawIOSSetTestContext(g);
    [view drawRect:CGRectMake(0, 0, 390, 844)];
    KuawIOSSetTestContext(NULL);
    int yellow[4] = {0}, red = 0, last = 0; // 第一行、第二行、截断行的底色像素；截断行底色最右到哪
    for (int i = 11; i <= 12; i++) {
      Node *nd = &g_nodes[i];
      for (int y = (int)nd->y; y < (int)(nd->y + nd->h); y++)
        for (int x = 0; x < 110; x++) {
          const uint8_t *q = px + (y * pw + x) * 4;
          bool ye = abs(q[0] - 0xfd) < 12 && abs(q[1] - 0xe0) < 12 && abs(q[2] - 0x47) < 24;
          if (i == 11) yellow[y >= nd->y + nd->h / 2] += ye, red += q[0] > 0xd0 && q[1] < 0x90 && q[2] < 0x70;
          else if (ye) yellow[2]++, last = x > last ? x : last;
        }
    }
    CGContextRelease(g);
    free(px);
    if (yellow[0] < 200 || yellow[1] < 200 || red < 20 || yellow[2] < 100 || last < 60 || last > 88) {
      fprintf(stderr, "iOS 分段绘制不对：两行底色 %d / %d，红字 %d，截断行底色 %d 右边到 %d\n", yellow[0], yellow[1], red, yellow[2], last);
      return 14;
    }
    field_enter(17);
    CTFontRef ef = (__bridge CTFontRef)((UITextField *)view.subviews.firstObject.subviews.firstObject).font;
    if (!ef || !(CTFontGetSymbolicTraits(ef) & kCTFontTraitMonoSpace)) return 15; // 点进去之后系统输入框也得是等宽的，不然字会跳
    field_leave(true);

    // 7. M12 细粒度脏矩形增量光栅化 vs 全帧重绘零像素误差（390×844 @3x Retina = 1170×2532）
    core_reset();
    core_scale(3.0f);
    view.safeAreaInsets = UIEdgeInsetsZero;
    int rpw = pw * 3, rph = ph * 3;
    size_t rbytes = (size_t)rpw * (size_t)rph * 4u;
    uint8_t *inc_px = calloc(rbytes, 1), *ref_px = calloc(rbytes, 1);
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef inc_cg = CGBitmapContextCreate(inc_px, (size_t)rpw, (size_t)rph, 8, (size_t)(rpw * 4), srgb, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGContextRef ref_cg = CGBitmapContextCreate(ref_px, (size_t)rpw, (size_t)rph, 8, (size_t)(rpw * 4), srgb, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(srgb);
    CGContextTranslateCTM(inc_cg, 0, rph);
    CGContextScaleCTM(inc_cg, 3.0, -3.0);
    CGContextTranslateCTM(ref_cg, 0, rph);
    CGContextScaleCTM(ref_cg, 3.0, -3.0);

    sc_style(&f, 1, 0, 390, 844, 16, 12, 0xf8fafcffu, SC_INK);
    sc_style(&f, 2, (1u << S_BORDER) | (10u << S_RADIUS), 358, 120, 12, 8, SC_WHITE, SC_INK);
    sc_style(&f, 3, S_BOLD | (6u << S_RADIUS), 96, 28, 8, 0, 0x2563ebffu, SC_WHITE);
    sc_style(&f, 4, S_WRAP, 320, 0, 0, 0, 0, SC_INK);
    sc_style(&f, 5, S_BOLD, 0, 0, 0, 0, 0xfef08affu, 0xb91c1cffu);
    sc_style(&f, 6, 0, 28, 28, 0, 0, 0, 0x059669ffu);
    sc_style(&f, 7, S_BOLD | (8u << S_RADIUS), 180, 40, 12, 0, 0x0f172affu, SC_WHITE);
    sc_node(&f, 10, K_BOX, 1, 1, NULL);
    sc_node(&f, 11, K_BOX, 2, 10, NULL);
    sc_node(&f, 12, K_TEXT, 3, 11, "在线 12");
    sc_node(&f, 13, K_TEXT, 4, 11, "网关状态正常 🚀 延迟 4.2ms");
    FB_OP(&f, OP_SPANS, 13, 1, 21, 5, 5 | ((KSPAN_FG | KSPAN_BG | KSPAN_BOLD) << 16));
    FB_OP(&f, OP_CREATE, 14, K_SVG, 6);
    FB_OP(&f, OP_INSERT, 10, 14, 0);
    sc_svg(&f, 14, SVG_STROKE, 24.f, 24.f, 2.f, "M4 12L10 18L20 6");
    sc_node(&f, 15, K_BOX, 2, 10, NULL);
    FB_OP(&f, OP_CREATE, 16, K_BUTTON, 7 | (NF_CLICK << 16));
    FB_OP(&f, OP_INSERT, 15, 16, 0);
    sc_text(&f, 16, "刷新视图");
    if (fb_apply(&f)) return 16;

    #define IOS_VERIFY_PIXDIFF(stage_tag, max_ratio, want_rects) do { \
      stub_reset_dirty(); \
      [view renderNow]; \
      double d_area = 0.0; \
      int d_cnt = g_stub_full_dirty ? 1 : g_stub_dirty_n; \
      KuawIOSSetTestContext(inc_cg); \
      if (g_stub_full_dirty) { \
        d_area = 390.0 * 844.0; \
        [view drawRect:CGRectMake(0, 0, 390, 844)]; \
      } else { \
        for (int di = 0; di < g_stub_dirty_n; di++) { \
          CGRect dr = g_stub_dirty_rects[di]; \
          d_area += dr.size.width * dr.size.height; \
          [view drawRect:dr]; \
        } \
      } \
      memset(ref_px, 0, rbytes); \
      KuawIOSSetTestContext(ref_cg); \
      [view drawRect:CGRectMake(0, 0, 390, 844)]; \
      KuawIOSSetTestContext(NULL); \
      if ((want_rects) > 0 && (g_stub_full_dirty || d_cnt < 1 || d_cnt > (want_rects))) { \
        fprintf(stderr, "iOS M12 [%s] 脏矩形数量不符: full=%d cnt=%d max_want=%d\n", (stage_tag), g_stub_full_dirty, d_cnt, (want_rects)); \
        return 17; \
      } \
      double ratio = d_area / (390.0 * 844.0); \
      if (ratio > (max_ratio)) { \
        fprintf(stderr, "iOS M12 [%s] 脏区面积占比超限: %.4f > %.4f\n", (stage_tag), ratio, (max_ratio)); \
        return 18; \
      } \
      if (memcmp(inc_px, ref_px, rbytes) != 0) { \
        size_t diff_n = 0; \
        for (size_t pi = 0; pi < rbytes; pi += 4) \
          if (memcmp(inc_px + pi, ref_px + pi, 4) != 0) diff_n++; \
        fprintf(stderr, "iOS M12 [%s] 增量重绘与全帧重绘像素不一致: diff=%zu / %d\n", (stage_tag), diff_n, rpw * rph); \
        return 19; \
      } \
    } while (0)

    IOS_VERIFY_PIXDIFF("init", 1.01, 0);
    sc_text(&f, 12, "在线 13");
    if (fb_apply(&f)) return 16;
    IOS_VERIFY_PIXDIFF("single-badge", 0.03, 1);

    sc_text(&f, 12, "在线 99");
    sc_text(&f, 16, "立即同步");
    if (fb_apply(&f)) return 16;
    IOS_VERIFY_PIXDIFF("dual-disjoint", 0.08, 2);

    SC_ANIM(&f, 15, 0, 100, KEASE_LINEAR, KANIM_OPACITY | KANIM_SCALE | KANIM_TX, 0, sc_f(1.f), sc_f(0.45f), sc_f(24.f), sc_f(0.f), sc_f(0.85f), sc_f(1.f));
    if (fb_apply(&f)) return 16;
    bool nl_ios = false;
    core_anim_tick(1000000000ull, &nl_ios);
    core_anim_tick(1050000000ull, &nl_ios);
    IOS_VERIFY_PIXDIFF("anim-mid", 0.25, 1);
    core_anim_tick(1120000000ull, &nl_ios);
    IOS_VERIFY_PIXDIFF("anim-done", 0.25, 1);

    FB_OP(&f, OP_STYLE, 14, 6 | (NF_HIDE << 16));
    if (fb_apply(&f)) return 16;
    IOS_VERIFY_PIXDIFF("hide-svg", 0.30, 2);
    FB_OP(&f, OP_STYLE, 14, 6);
    if (fb_apply(&f)) return 16;
    IOS_VERIFY_PIXDIFF("show-svg", 0.30, 2);
    FB_OP(&f, OP_STYLE, 13, 4 | (NF_SELECT << 16));
    if (fb_apply(&f)) return 16;
    IOS_VERIFY_PIXDIFF("m13-sel-ready", 0.25, 1);
    if (plat_text_hit(13, 0.f, 4.f) != 0 || plat_text_hit(13, 310.f, 4.f) == 0) return 20;
    if (!core_select_range(13, 0, 18)) return 21;
    IOS_VERIFY_PIXDIFF("m13-sel-on", 0.20, 1);
    core_clear_selection();
    IOS_VERIFY_PIXDIFF("m13-sel-off", 0.20, 1);
    #undef IOS_VERIFY_PIXDIFF

    // M17：iOS 软键盘通知避让、前后台生命周期与 UIActivityViewController（含 iPad Popover 锚点防崩溃）验证
    g_ios_ev_n = 0;
    [NSNotificationCenter.defaultCenter postNotificationName:UIKeyboardWillChangeFrameNotification
                                                      object:nil
                                                    userInfo:@{UIKeyboardFrameEndUserInfoKey: [NSValue valueWithCGRect:CGRectMake(0, 508, 390, 336)]}];
    if (fabsf(core_keyboard_height() - 336.f) > 0.1f || g_ios_ev[0] != EV_VIEWPORT || !strstr(g_ios_payload, ",336.0")) {
      fprintf(stderr, "iOS M17 软键盘高度同步失败: kb=%.1f ev=%u payload=%s\n", core_keyboard_height(), g_ios_ev[0], g_ios_payload);
      return 22;
    }
    [NSNotificationCenter.defaultCenter postNotificationName:UIKeyboardWillHideNotification object:nil];
    if (core_keyboard_height() != 0.f || g_ios_ev[0] != EV_VIEWPORT || strstr(g_ios_payload, ",336.0") != NULL) return 23;

    [NSNotificationCenter.defaultCenter postNotificationName:UIApplicationDidEnterBackgroundNotification object:nil];
    if (g_ios_ev[0] != EV_LIFECYCLE || g_ios_ev[2] != LIFE_BACKGROUND || strcmp(g_ios_payload, "background") != 0) return 24;
    [NSNotificationCenter.defaultCenter postNotificationName:UIApplicationDidReceiveMemoryWarningNotification object:nil];
    if (g_ios_ev[0] != EV_LIFECYCLE || g_ios_ev[2] != LIFE_MEMORY_WARNING || strcmp(g_ios_payload, "memory-warning") != 0) return 25;
    [NSNotificationCenter.defaultCenter postNotificationName:UIApplicationDidBecomeActiveNotification object:nil];
    if (g_ios_ev[0] != EV_LIFECYCLE || g_ios_ev[2] != LIFE_ACTIVE || strcmp(g_ios_payload, "active") != 0) return 26;

    const char *ios_share = "诊断快照\n\n/tmp/snap.json\n内存峰值 18.2 MB\n零异常";
    plat_cmd(717, CMD_SHARE, 0xffffffffu, 0xffffffffu, ios_share, (uint32_t)strlen(ios_share));
    pump_main_queue();
    UIActivityViewController *avc = [vc.presentedVC isKindOfClass:UIActivityViewController.class] ? (UIActivityViewController *)vc.presentedVC : nil;
    if (!avc || avc.activityItems.count != 2 || ![avc.subject isEqualToString:@"诊断快照"] ||
        avc.popoverPresentationController.sourceView != view || !avc.completionWithItemsHandler) {
      fprintf(stderr, "iOS M17 UIActivityViewController 或 iPad Popover 锚点缺失\n");
      return 27;
    }
    avc.completionWithItemsHandler(@"com.apple.UIKit.activity.AirDrop", YES, nil, nil);
    if (g_ios_ev[0] != EV_REPLY || g_ios_ev[1] != 717 || g_ios_ev[2] != 1 ||
        strcmp(g_ios_payload, "com.apple.UIKit.activity.AirDrop") != 0) return 28;

    // 8. iOS 原生 NSURLSession 整包 POST（空请求头）、分块流式 CMD_HTTP_STREAM 与 CMD_HTTP_ABORT 即时取消验证
    g_ios_ring_n = 0;
    const char *post_env = "POST https://kuaw.mock/echo\n\n{\"ping\":\"ios\"}";
    plat_cmd(910, CMD_HTTP, 5000, 0, post_env, (uint32_t)strlen(post_env));
    for (int w = 0; w < 40 && g_ios_ring_n == 0; w++) pump_main_queue();
    if (g_ios_ring_n < 1 || g_ios_ring[0].kind != EV_REPLY || g_ios_ring[0].node != 910 ||
        g_ios_ring[0].seq != 201 || !strstr(g_ios_ring[0].payload, "{\"ping\":\"ios\"}")) {
      fprintf(stderr, "iOS NSURLSession CMD_HTTP 空头 POST 失败: n=%u seq=%u payload=%s\n",
              g_ios_ring_n, g_ios_ring[0].seq, g_ios_ring[0].payload);
      return 30;
    }

    g_ios_ring_n = 0;
    const char *stream_env = "GET https://kuaw.mock/stream\n\n";
    plat_cmd(911, CMD_HTTP_STREAM, 0, 0, stream_env, (uint32_t)strlen(stream_env));
    for (int w = 0; w < 40; w++) {
      pump_main_queue();
      bool done = false;
      for (uint32_t k = 0; k < g_ios_ring_n && k < 32; k++) {
        if (g_ios_ring[k].kind == EV_HTTP_STREAM && g_ios_ring[k].node == 911 && g_ios_ring[k].seq == 2) done = true;
      }
      if (done) break;
    }
    bool saw_hdr = false, saw_eof = false;
    char decoded_stream[128] = {0};
    size_t dec_off = 0;
    for (uint32_t k = 0; k < g_ios_ring_n && k < 32; k++) {
      const IosRecordedEv *ev = &g_ios_ring[k];
      if (ev->kind != EV_HTTP_STREAM || ev->node != 911) continue;
      if (ev->seq == 200) saw_hdr = true;
      else if (ev->seq == 1) {
        uint8_t *chunk = NULL;
        uint32_t out_n = 0;
        if (kuaw_base64_decode(ev->payload, strlen(ev->payload), &chunk, &out_n) && chunk && dec_off + out_n < sizeof decoded_stream) {
          memcpy(decoded_stream + dec_off, chunk, out_n);
          dec_off += out_n;
        }
        free(chunk);
      } else if (ev->seq == 2) saw_eof = true;
    }
    if (!saw_hdr || !saw_eof || strcmp(decoded_stream, "data: alpha\ndata: 🚀-beta\n") != 0) {
      fprintf(stderr, "iOS NSURLSession CMD_HTTP_STREAM 流式解码不符: hdr=%d eof=%d body=%s\n",
              saw_hdr, saw_eof, decoded_stream);
      return 31;
    }

    g_ios_ring_n = 0;
    const char *hang_env = "GET https://kuaw.mock/hang\n\n";
    plat_cmd(912, CMD_HTTP_STREAM, 0, 0, hang_env, (uint32_t)strlen(hang_env));
    for (int w = 0; w < 20 && g_ios_ring_n == 0; w++) pump_main_queue();
    plat_cmd(913, CMD_HTTP_ABORT, 912, 0, "", 0);
    bool saw_aborted = false;
    for (int w = 0; w < 40 && !saw_aborted; w++) {
      pump_main_queue();
      for (uint32_t k = 0; k < g_ios_ring_n && k < 32; k++) {
        if (g_ios_ring[k].kind == EV_HTTP_STREAM && g_ios_ring[k].node == 912 &&
            g_ios_ring[k].seq == 0 && strcmp(g_ios_ring[k].payload, "ABORTED") == 0) {
          saw_aborted = true;
        }
      }
    }
    if (!saw_aborted) {
      fprintf(stderr, "iOS NSURLSession CMD_HTTP_ABORT 未收到 ABORTED 回传\n");
      return 32;
    }

    CGContextRelease(inc_cg);
    CGContextRelease(ref_cg);
    free(inc_px);
    free(ref_px);
    core_reset();
    printf("iOS UIKit/CoreText/CoreGraphics/NSURLSession 宿主 ASan+UBSan 全路径自检通过（光栅化像素=%zu, VoiceOver 节点=%lu, M12 Retina 增量像素误差=0）\n",
           painted_px, (unsigned long)ax_count);
  }
  return 0;
}
