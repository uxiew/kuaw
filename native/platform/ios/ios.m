// iOS 平台层与宿主（UIKit + CoreText + CoreGraphics + CADisplayLink + UIAccessibility + NSURLSession 流式）：
// - 文字测量、折行、圆角边框与 <Svg>/<Icon> 三次贝塞尔矢量全部由 CoreText / CoreGraphics 光栅化（在 CPU 上算）；
// - 三态共享系统输入控件（UITextField / secureTextEntry UITextField / UITextView），通过 markedTextRange 严密保护中文拼音组词；
// - 触屏按下/滑动/抬起接入微内核 core_touch_*，松手后由 CADisplayLink（60~120Hz ProMotion）驱动帧率无关指数衰减惯性滑行；
// - 整包与实时流式 fetch() 统一走系统原生 NSURLSessionDataDelegate（免 libcurl，支持 HTTPS 系统证书与 AbortController 即时取消）。
#import "ios.h"
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#ifdef KUAW_CONFIG
#include KUAW_CONFIG
#else
#define KUAW_TITLE "kuaw"
#endif

static __weak KuawIOSView *g_ios_view;
static __weak UIViewController *g_ios_vc;
static UIView *g_ios_clip;
static UITextField *g_tf_plain, *g_tf_pass;
static UITextView *g_tv_multi;
static bool g_ios_use_multi, g_ios_use_pass;
static FrameInfo g_fi;
static uint32_t g_frames, g_rejects, g_draws;
static NSString *g_ios_mem_clip;
static NSMutableArray *g_ios_obs;

// ---------- CoreText 文字与 CoreGraphics 矢量绘制 ----------
static CTFontRef font(float size, bool bold, bool mono) {
  static CTFontRef cache[2][2][128];
  int i = MIN(127, MAX(1, (int)size));
  UIFontWeight w = bold ? UIFontWeightSemibold : UIFontWeightRegular;
  if (!cache[bold][mono][i]) cache[bold][mono][i] = (CTFontRef)CFBridgingRetain(mono ? [UIFont monospacedSystemFontOfSize:i weight:w] : [UIFont systemFontOfSize:i weight:w]);
  return cache[bold][mono][i];
}
static UIColor *ios_uicolor(uint32_t c) {
  return [UIColor colorWithRed:(c >> 24) / 255.0 green:((c >> 16) & 255) / 255.0 blue:((c >> 8) & 255) / 255.0 alpha:(c & 255) / 255.0];
}
#define CG_PEN_TOUCH true
#include "../cg_pen.h"
#include "../apple_ws.h"

#ifdef KUAW_WITH_EXT
void plat_frame(void) {
  if (g_ios_view != nil) [g_ios_view setNeedsDisplay];
}
void plat_surface_cell(float size, float *w, float *h) {
  CTFontRef f = font(size, false, true);
  UniChar m = 'M';
  CGGlyph gl = 0;
  CGSize adv = {0, 0};
  CTFontGetGlyphsForCharacters(f, &m, &gl, 1);
  CTFontGetAdvancesForGlyphs(f, kCTFontOrientationHorizontal, &gl, &adv, 1);
  CGFloat k = UIScreen.mainScreen.scale > 0 ? UIScreen.mainScreen.scale : 3.0;
  *w = (float)(round(adv.width * k) / k);
  *h = (float)ceil(CTFontGetAscent(f) + CTFontGetDescent(f) + CTFontGetLeading(f));
}
void plat_surface_fill(void *g, float x, float y, float w, float h, uint32_t rgba) {
  if (!g || !(rgba & 255)) return;
  CGContextSetFillColorWithColor((CGContextRef)g, color(rgba));
  CGContextFillRect((CGContextRef)g, CGRectMake(x, y, w, h));
}
void plat_surface_text(void *g, float x, float y, const char *s, uint32_t n, float cell_w, float size, uint32_t flags, uint32_t rgba) {
  if (!g || !s || !n || !(rgba & 255)) return;
  CGContextRef c = (CGContextRef)g;
  CTFontRef f = font(size, (flags & SURF_BOLD) != 0, cell_w > 0.f);
  CGFloat base = y + ceil(CTFontGetAscent(f));
  CFAttributedStringRef a = attr(s, n, f, rgba, KTA_LEFT);
  CTLineRef l = CTLineCreateWithAttributedString(a);
  CGContextSaveGState(c);
  CGContextSetTextMatrix(c, CGAffineTransformMakeScale(1, -1));
  CGContextSetTextPosition(c, x, base);
  CTLineDraw(l, c);
  float right = x + (float)CTLineGetTypographicBounds(l, NULL, NULL, NULL);
  CGContextRestoreGState(c);
  CFRelease(l);
  CFRelease(a);
  if (flags & SURF_UNDERLINE) plat_surface_fill(g, x, (float)base + 2.f, right - x, 1.f, rgba);
  if (flags & SURF_STRIKE) plat_surface_fill(g, x, (float)(base - CTFontGetXHeight(f) * 0.5), right - x, 1.f, rgba);
}
void plat_surface_blit(void *g, float x, float y, float w, float h, const uint32_t *argb_premul, uint32_t px_w, uint32_t px_h, uint32_t stride_px, float alpha) {
  cg_surface_blit(g, x, y, w, h, argb_premul, px_w, px_h, stride_px, alpha);
}
void plat_surface_set_font(const char *family) { (void)family; }
uint8_t *plat_clipboard_png(uint32_t *out_len) { if (out_len) *out_len = 0; return NULL; }
bool plat_clipboard_set_png(const uint8_t *png, uint32_t len) { (void)png; (void)len; return false; }
#endif

// ---------- 三态原生输入与 UIAccessibility ----------
@interface KIOSAxElement : UIAccessibilityElement
@property uint32_t node;
@end
@implementation KIOSAxElement
- (BOOL)accessibilityActivate {
  BOOL ok = core_ax_press(_node);
  [g_ios_view renderNow];
  return ok;
}
@end

bool plat_edit_composing(void) {
  if (g_ios_use_multi) return g_tv_multi && g_tv_multi.markedTextRange != nil;
  UITextField *tf = g_ios_use_pass ? g_tf_pass : g_tf_plain;
  return tf && tf.markedTextRange != nil;
}
// 手机上只有一个窗口
void plat_win_open(uint32_t win) { (void)win; }
void plat_win_change(uint32_t win) { (void)win; }
void plat_win_close(uint32_t win) { (void)win; }
void plat_edit_end_composition(bool commit) {
  (void)commit;
  if (g_ios_use_multi) [g_tv_multi unmarkText];
  else [(g_ios_use_pass ? g_tf_pass : g_tf_plain) unmarkText];
}
char *plat_edit_get(uint32_t *n) {
  NSString *t = g_ios_use_multi ? (g_tv_multi.text ?: @"") : ((g_ios_use_pass ? g_tf_pass : g_tf_plain).text ?: @"");
  const char *u = t.UTF8String ?: "";
  *n = (uint32_t)strlen(u);
  return strdup(u);
}
void plat_edit_set(const char *s, uint32_t n) {
  NSString *t = str(s, n);
  if (g_ios_use_multi) g_tv_multi.text = t;
  else (g_ios_use_pass ? g_tf_pass : g_tf_plain).text = t;
}
bool plat_edit_show(uint32_t id, const float box[4], const float clip[4], bool restyle) {
  KuawIOSView *v = g_ios_view;
  if (!v || !g_ios_clip) return false;
  CGRect c = CGRectIntersection(CGRectMake(box[0], box[1], box[2], box[3]), CGRectMake(clip[0], clip[1], clip[2], clip[3]));
  if (CGRectIsEmpty(CGRectIntersection(c, v.bounds))) return false;
  Node *n = &g_nodes[id];
  const KStyle *s = style_of(n);
  bool multi = is_multi_input(n), pass = is_pass_input(n);
  if (multi != g_ios_use_multi || pass != g_ios_use_pass) {
    g_ios_use_multi = multi;
    g_ios_use_pass = pass;
    g_tf_plain.hidden = multi || pass;
    g_tf_pass.hidden = !pass;
    g_tv_multi.hidden = !multi;
    restyle = true;
  }
  UIFont *uf = (__bridge UIFont *)(const void *)font_for(s); // 和自绘用同一个字体，获焦、失焦切换时字不跳
  UIColor *col = ios_uicolor(s->fg);
  if (restyle) {
    if (multi) {
      g_tv_multi.font = uf;
      g_tv_multi.textColor = col;
    } else {
      UITextField *tf = pass ? g_tf_pass : g_tf_plain;
      tf.font = uf;
      tf.textColor = col;
      tf.placeholder = n->hlen ? str(n->hint, n->hlen) : @"";
    }
  }
  float ix, iy, iw, ih;
  core_inner(n, &ix, &iy, &iw, &ih);
  g_ios_clip.frame = c;
  CGRect f = CGRectMake(ix - c.origin.x, box[1] + (iy - n->y) - c.origin.y, iw, ih);
  UIView *ed = multi ? (UIView *)g_tv_multi : (UIView *)(pass ? g_tf_pass : g_tf_plain);
  ed.frame = f;
  g_ios_clip.hidden = NO;
  g_ios_clip.alpha = 1;
  if (!ed.isFirstResponder) [ed becomeFirstResponder];
  return true;
}
void plat_edit_hide(void) {
  if (g_field) { // 只是遮一下：键盘不收、焦点不丢
    g_ios_clip.alpha = 0;
    return;
  }
  if (g_ios_clip && !g_ios_clip.hidden) {
    [g_ios_view endEditing:YES];
    g_ios_clip.hidden = YES;
  }
}
// ---------- 业务帧队列与平台命令（UIPasteboard / UIAlertController ActionSheet）----------
typedef struct Q {
  struct Q *next;
  size_t n;
  uint8_t b[];
} Q;
static Q *qh, **qt = &qh;
static pthread_mutex_t q_mu = PTHREAD_MUTEX_INITIALIZER;
static bool q_posted;

static void ios_drain(void) {
  bool any = false;
  for (;;) {
    pthread_mutex_lock(&q_mu);
    Q *q = qh;
    if (q && !(qh = q->next)) qt = &qh;
    if (!q) q_posted = false;
    pthread_mutex_unlock(&q_mu);
    if (!q) break;
    FrameInfo f = {0};
    uint64_t t = kuaw_now();
    const char *e = core_apply(q->b, q->n, &f);
    f.decode_ms = (kuaw_now() - t) / 1e6;
    g_fi = f;
    g_frames++;
    if (e) {
      fprintf(stderr, "拒收一帧: %s\n", e);
      g_rejects++;
    }
    free(q);
    any = true;
  }
  if (any) [g_ios_view renderNow];
}
void host_submit(const uint8_t *b, size_t n) {
  Q *q = malloc(sizeof *q + n);
  q->next = NULL;
  q->n = n;
  if (n) memcpy(q->b, b, n);
  pthread_mutex_lock(&q_mu);
  *qt = q;
  qt = &q->next;
  bool post = !q_posted;
  q_posted = true;
  pthread_mutex_unlock(&q_mu);
  if (post) dispatch_async(dispatch_get_main_queue(), ^{ ios_drain(); });
}
void host_emit(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  js_event(kind, node, seq, s, n);
}

// ---------- iOS 原生 NSURLSession 异步整包与实时分块流式 HTTP/HTTPS（免 libcurl，原生 TLS + 即时取消）----------
#define KUAW_IOS_HTTP_MAX_BODY (32u << 20)
#define KUAW_IOS_PREABORT_CAP  32

@interface KuawIOSHttpTaskCtx : NSObject
@property(nonatomic, assign) uint32_t reqId;
@property(nonatomic, assign) BOOL stream;
@property(nonatomic, assign) BOOL headersSent;
@property(nonatomic, assign) BOOL aborted;
@property(nonatomic, assign) uint32_t statusCode;
@property(nonatomic, assign) size_t bodyBytes;
@property(nonatomic, strong) NSMutableData *hdrData;
@property(nonatomic, strong) NSMutableData *bodyData;
@property(nonatomic, strong) NSURLSessionDataTask *task;
@end
@implementation KuawIOSHttpTaskCtx
@end

static pthread_mutex_t g_ios_http_mu = PTHREAD_MUTEX_INITIALIZER;
static NSMutableDictionary<NSNumber *, KuawIOSHttpTaskCtx *> *g_ios_http_tasks;
static uint32_t g_ios_pre_aborted[KUAW_IOS_PREABORT_CAP];
static uint32_t g_ios_pre_pos;
static NSURLSession *g_ios_http_sess;
static Class g_ios_custom_proto;

void kuaw_ios_register_url_protocol(Class proto_cls) {
  pthread_mutex_lock(&g_ios_http_mu);
  g_ios_custom_proto = proto_cls;
  g_ios_http_sess = nil;
  pthread_mutex_unlock(&g_ios_http_mu);
}

@interface KuawIOSHttpDelegate : NSObject <NSURLSessionDataDelegate>
@end
@implementation KuawIOSHttpDelegate
- (void)URLSession:(NSURLSession *)session
          dataTask:(NSURLSessionDataTask *)dataTask
didReceiveResponse:(NSURLResponse *)response
 completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler {
  (void)session;
  NSHTTPURLResponse *hr = [response isKindOfClass:NSHTTPURLResponse.class] ? (NSHTTPURLResponse *)response : nil;
  uint32_t code = (hr && hr.statusCode >= 100) ? (uint32_t)hr.statusCode : 200u;
  NSMutableData *hd = [NSMutableData data];
  if (hr) {
    for (NSString *k in hr.allHeaderFields) {
      NSString *line = [NSString stringWithFormat:@"%@: %@\n", k, hr.allHeaderFields[k]];
      NSData *ld = [line dataUsingEncoding:NSUTF8StringEncoding];
      if (ld) [hd appendData:ld];
    }
  }
  uint32_t emitReq = 0;
  pthread_mutex_lock(&g_ios_http_mu);
  KuawIOSHttpTaskCtx *ctx = g_ios_http_tasks[@(dataTask.taskIdentifier)];
  BOOL cancelled = (!ctx || ctx.aborted);
  if (!cancelled) {
    ctx.statusCode = code;
    ctx.hdrData = hd;
    if (ctx.stream && !ctx.headersSent) {
      ctx.headersSent = YES;
      emitReq = ctx.reqId;
    }
  }
  pthread_mutex_unlock(&g_ios_http_mu);
  if (cancelled) {
    completionHandler(NSURLSessionResponseCancel);
    return;
  }
  if (emitReq) {
    host_emit(EV_HTTP_STREAM, emitReq, code, hd.length ? (const char *)hd.bytes : "", (uint32_t)hd.length);
  }
  completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)dataTask didReceiveData:(NSData *)data {
  (void)session;
  if (!data.length) return;
  uint32_t reqId = 0, autoHdrCode = 0;
  BOOL isStream = NO, overflow = NO;
  pthread_mutex_lock(&g_ios_http_mu);
  KuawIOSHttpTaskCtx *ctx = g_ios_http_tasks[@(dataTask.taskIdentifier)];
  if (!ctx || ctx.aborted) {
    pthread_mutex_unlock(&g_ios_http_mu);
    return;
  }
  reqId = ctx.reqId;
  isStream = ctx.stream;
  if (ctx.bodyBytes + data.length > KUAW_IOS_HTTP_MAX_BODY) {
    overflow = YES;
    ctx.aborted = YES;
  } else {
    ctx.bodyBytes += data.length;
    if (isStream) {
      if (!ctx.headersSent) {
        ctx.headersSent = YES;
        autoHdrCode = ctx.statusCode >= 100 ? ctx.statusCode : 200u;
      }
    } else {
      if (!ctx.bodyData) ctx.bodyData = [NSMutableData dataWithCapacity:data.length];
      [ctx.bodyData appendData:data];
    }
  }
  pthread_mutex_unlock(&g_ios_http_mu);

  if (overflow) {
    [dataTask cancel];
    const char *em = "HTTP 响应体积超过 32 MB 上限";
    host_emit(isStream ? EV_HTTP_STREAM : EV_REPLY, reqId, 0u, em, (uint32_t)strlen(em));
    return;
  }
  if (!isStream) return;
  if (autoHdrCode) host_emit(EV_HTTP_STREAM, reqId, autoHdrCode, "", 0);

  const uint8_t *raw = (const uint8_t *)data.bytes;
  size_t total = data.length, off = 0;
  char b64[16384 * 4 / 3 + 16];
  while (off < total) {
    size_t step = total - off < 16384 ? total - off : 16384;
    size_t bl = kuaw_base64_encode(raw + off, step, b64);
    host_emit(EV_HTTP_STREAM, reqId, 1u, b64, (uint32_t)bl);
    off += step;
  }
}

- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error {
  (void)session;
  pthread_mutex_lock(&g_ios_http_mu);
  NSNumber *key = @(task.taskIdentifier);
  KuawIOSHttpTaskCtx *ctx = g_ios_http_tasks[key];
  if (ctx) [g_ios_http_tasks removeObjectForKey:key];
  pthread_mutex_unlock(&g_ios_http_mu);
  if (!ctx) return;

  BOOL wasAborted = ctx.aborted || (error && [error.domain isEqualToString:NSURLErrorDomain] && error.code == NSURLErrorCancelled);
  if (wasAborted) {
    if (ctx.bodyBytes <= KUAW_IOS_HTTP_MAX_BODY) {
      host_emit(ctx.stream ? EV_HTTP_STREAM : EV_REPLY, ctx.reqId, 0u, "ABORTED", 7u);
    }
    return;
  }
  if (error) {
    const char *em = (error.localizedDescription ?: @"网络请求失败").UTF8String ?: "网络请求失败";
    host_emit(ctx.stream ? EV_HTTP_STREAM : EV_REPLY, ctx.reqId, 0u, em, (uint32_t)strlen(em));
    return;
  }
  uint32_t code = ctx.statusCode >= 100 ? ctx.statusCode : 200u;
  if (ctx.stream) {
    if (!ctx.headersSent) {
      host_emit(EV_HTTP_STREAM, ctx.reqId, code, ctx.hdrData.length ? (const char *)ctx.hdrData.bytes : "", (uint32_t)ctx.hdrData.length);
    }
    host_emit(EV_HTTP_STREAM, ctx.reqId, 2u, "", 0);
  } else {
    NSMutableData *env = [NSMutableData dataWithCapacity:ctx.hdrData.length + 1 + ctx.bodyData.length];
    if (ctx.hdrData.length) [env appendData:ctx.hdrData];
    [env appendBytes:"\n" length:1];
    if (ctx.bodyData.length) [env appendData:ctx.bodyData];
    host_emit(EV_REPLY, ctx.reqId, code, (const char *)env.bytes, (uint32_t)env.length);
  }
}
@end

static NSURLSession *ios_http_session(void) {
  pthread_mutex_lock(&g_ios_http_mu);
  if (!g_ios_http_tasks) g_ios_http_tasks = [NSMutableDictionary dictionary];
  if (!g_ios_http_sess) {
    NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration defaultSessionConfiguration];
    cfg.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
    if (g_ios_custom_proto) {
      NSArray<Class> *existing = cfg.protocolClasses ?: @[];
      cfg.protocolClasses = [@[g_ios_custom_proto] arrayByAddingObjectsFromArray:existing];
    }
    g_ios_http_sess = [NSURLSession sessionWithConfiguration:cfg delegate:[KuawIOSHttpDelegate new] delegateQueue:nil];
  }
  NSURLSession *s = g_ios_http_sess;
  pthread_mutex_unlock(&g_ios_http_mu);
  return s;
}

static bool ios_http_abort(uint32_t target_req_id) {
  if (!target_req_id) return false;
  NSURLSessionDataTask *toCancel = nil;
  pthread_mutex_lock(&g_ios_http_mu);
  for (KuawIOSHttpTaskCtx *ctx in g_ios_http_tasks.allValues) {
    if (ctx.reqId == target_req_id) {
      ctx.aborted = YES;
      toCancel = ctx.task;
      break;
    }
  }
  if (!toCancel) {
    g_ios_pre_aborted[g_ios_pre_pos % KUAW_IOS_PREABORT_CAP] = target_req_id;
    g_ios_pre_pos++;
  }
  pthread_mutex_unlock(&g_ios_http_mu);
  if (toCancel) [toCancel cancel];
  return true;
}

static void ios_http_start(uint32_t req_id, uint32_t timeout_ms, const char *s, uint32_t len, bool stream) {
  pthread_mutex_lock(&g_ios_http_mu);
  bool preAborted = false;
  for (size_t i = 0; i < KUAW_IOS_PREABORT_CAP; i++) {
    if (g_ios_pre_aborted[i] == req_id) {
      g_ios_pre_aborted[i] = 0;
      preAborted = true;
    }
  }
  pthread_mutex_unlock(&g_ios_http_mu);
  if (preAborted) {
    host_emit(stream ? EV_HTTP_STREAM : EV_REPLY, req_id, 0u, "ABORTED", 7u);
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
    host_emit(stream ? EV_HTTP_STREAM : EV_REPLY, req_id, 0u, em, (uint32_t)strlen(em));
    return;
  }
  NSTimeInterval ti = timeout_ms > 0 ? (double)timeout_ms / 1000.0 : (stream ? 3600.0 : 30.0);
  NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:nsu cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:ti];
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

  NSURLSession *sess = ios_http_session();
  NSURLSessionDataTask *task = [sess dataTaskWithRequest:req];
  KuawIOSHttpTaskCtx *ctx = [KuawIOSHttpTaskCtx new];
  ctx.reqId = req_id;
  ctx.stream = stream ? YES : NO;
  ctx.task = task;
  BOOL abortNow = NO;
  pthread_mutex_lock(&g_ios_http_mu);
  for (size_t i = 0; i < KUAW_IOS_PREABORT_CAP; i++) {
    if (g_ios_pre_aborted[i] == req_id) {
      g_ios_pre_aborted[i] = 0;
      abortNow = YES;
    }
  }
  ctx.aborted = abortNow;
  g_ios_http_tasks[@(task.taskIdentifier)] = ctx;
  pthread_mutex_unlock(&g_ios_http_mu);
  [task resume];
  if (abortNow) [task cancel];
}

void plat_cmd(uint32_t req_id, uint32_t cmd, uint32_t a, uint32_t b, const char *s, uint32_t len) {
  if (cmd == CMD_TRAY || cmd == CMD_GLOBAL_KEY) {
    host_emit(EV_REPLY, req_id, 0, "", 0);
    return;
  }
  if (cmd == CMD_WINDOW) {
    if (a == WIN_OP_GET) {
      dispatch_async(dispatch_get_main_queue(), ^{
        CGRect bnd = g_ios_view ? g_ios_view.bounds : UIScreen.mainScreen.bounds;
        char buf[80];
        int n = snprintf(buf, sizeof buf, "0,0,%.0f,%.0f,1,0", (float)bnd.size.width, (float)bnd.size.height);
        host_emit(EV_REPLY, req_id, n > 0 ? 1u : 0u, n > 0 ? buf : "", n > 0 ? (uint32_t)n : 0u);
      });
    } else {
      host_emit(EV_REPLY, req_id, 0, "", 0);
    }
    return;
  }
  NSString *payload = str(s ?: "", len);
  if (cmd == CMD_TITLE) {
    dispatch_async(dispatch_get_main_queue(), ^{
      if (g_ios_vc) g_ios_vc.title = payload;
      host_emit(EV_REPLY, req_id, 1, "", 0);
    });
    return;
  }
  if (cmd == CMD_CLIP_SET) {
    g_ios_mem_clip = payload;
    dispatch_async(dispatch_get_main_queue(), ^{
      UIPasteboard.generalPasteboard.string = payload;
      if (req_id) host_emit(EV_REPLY, req_id, 1, "", 0);
    });
    return;
  }
  if (cmd == CMD_CLIP_GET) {
    dispatch_async(dispatch_get_main_queue(), ^{
      NSString *val = UIPasteboard.generalPasteboard.string ?: g_ios_mem_clip ?: @"";
      const char *u = val.UTF8String ?: "";
      host_emit(EV_REPLY, req_id, val.length > 0, u, (uint32_t)strlen(u));
    });
    return;
  }
  if (cmd == CMD_MENU) {
    float fx = 20.f, fy = 20.f;
    if (a != 0xffffffffu) memcpy(&fx, &a, 4);
    if (b != 0xffffffffu) memcpy(&fy, &b, 4);
    dispatch_async(dispatch_get_main_queue(), ^{
      UIViewController *vc = g_ios_vc;
      if (!vc) { host_emit(EV_REPLY, req_id, 0, "", 0); return; }
      UIAlertController *sheet = [UIAlertController alertControllerWithTitle:nil message:nil preferredStyle:UIAlertControllerStyleActionSheet];
      for (NSString *line in [payload componentsSeparatedByString:@"\n"]) {
        if (!line.length) continue;
        NSArray<NSString *> *parts = [line componentsSeparatedByString:@"\t"];
        if (parts.count < 3) continue;
        int fl = parts[1].intValue;
        if (fl & MENU_SEP) continue;
        NSString *itemId = parts[0], *title = (fl & MENU_CHECKED) ? [@"✓ " stringByAppendingString:parts[2]] : parts[2];
        UIAlertAction *act = [UIAlertAction actionWithTitle:title style:UIAlertActionStyleDefault handler:^(UIAlertAction *x) {
          (void)x;
          const char *u = itemId.UTF8String ?: "";
          host_emit(EV_REPLY, req_id, 1, u, (uint32_t)strlen(u));
        }];
        act.enabled = !(fl & MENU_DISABLED);
        [sheet addAction:act];
      }
      [sheet addAction:[UIAlertAction actionWithTitle:@"取消" style:UIAlertActionStyleCancel handler:^(UIAlertAction *x) {
        (void)x;
        host_emit(EV_REPLY, req_id, 0, "", 0);
      }]];
      UIPopoverPresentationController *pop = sheet.popoverPresentationController;
      if (pop && g_ios_view) {
        pop.sourceView = g_ios_view;
        pop.sourceRect = CGRectMake(fx, fy, 2, 2);
      }
      [vc presentViewController:sheet animated:YES completion:nil];
    });
    return;
  }
  if (cmd == CMD_SHARE) {
    const char *p0 = s ? s : "";
    const char *end = p0 + len;
    const char *nl0 = memchr(p0, '\n', (size_t)(end - p0));
    const char *nl1 = nl0 ? memchr(nl0 + 1, '\n', (size_t)(end - (nl0 + 1))) : NULL;
    const char *nl2 = nl1 ? memchr(nl1 + 1, '\n', (size_t)(end - (nl1 + 1))) : NULL;
    NSString *title = nl0 ? str(p0, (uint32_t)(nl0 - p0)) : str(p0, len);
    NSString *urlStr = (nl0 && nl1) ? str(nl0 + 1, (uint32_t)(nl1 - (nl0 + 1))) : @"";
    NSString *filesLine = (nl1 && nl2) ? str(nl1 + 1, (uint32_t)(nl2 - (nl1 + 1))) : @"";
    NSString *bodyText = nl2 ? str(nl2 + 1, (uint32_t)(end - (nl2 + 1))) : @"";
    float fx = -1.f, fy = -1.f;
    if (a != 0xffffffffu) memcpy(&fx, &a, 4);
    if (b != 0xffffffffu) memcpy(&fy, &b, 4);
    dispatch_async(dispatch_get_main_queue(), ^{
      UIViewController *vc = g_ios_vc;
      NSMutableArray *items = [NSMutableArray array];
      if (bodyText.length > 0) [items addObject:bodyText];
      if (urlStr.length > 0) {
        NSURL *u = [NSURL URLWithString:urlStr];
        [items addObject:(u ?: urlStr)];
      }
      if (filesLine.length > 0) {
        for (NSString *fp in [filesLine componentsSeparatedByString:@"\t"]) {
          if (fp.length > 0) [items addObject:[NSURL fileURLWithPath:fp]];
        }
      }
      if (items.count == 0 && title.length > 0) [items addObject:title];
      if (!vc || items.count == 0) {
        host_emit(EV_REPLY, req_id, 0, "", 0);
        return;
      }
      UIActivityViewController *avc = [[UIActivityViewController alloc] initWithActivityItems:items applicationActivities:nil];
      if (title.length > 0) [avc setValue:title forKey:@"subject"];
      avc.completionWithItemsHandler = ^(NSString *actType, BOOL completed, NSArray *returnedItems, NSError *activityError) {
        (void)returnedItems;
        (void)activityError;
        const char *u = completed ? ((actType.length ? actType.UTF8String : NULL) ?: "ios.share") : "";
        host_emit(EV_REPLY, req_id, completed ? 1u : 0u, u, (uint32_t)strlen(u));
      };
      UIPopoverPresentationController *pop = avc.popoverPresentationController;
      if (pop && g_ios_view) {
        CGRect bnd = g_ios_view.bounds;
        CGFloat ax = fx >= 0.f ? fx : CGRectGetMidX(bnd);
        CGFloat ay = fy >= 0.f ? fy : CGRectGetMidY(bnd);
        pop.sourceView = g_ios_view;
        pop.sourceRect = CGRectMake(ax, ay, 2, 2);
      }
      [vc presentViewController:avc animated:YES completion:nil];
    });
    return;
  }
  if (cmd == CMD_SHELL) {
    if (a != SHELL_OPEN_URL || !kuaw_safe_ext_url(s, len)) {
      host_emit(EV_REPLY, req_id, 0, "", 0);
      return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      NSURL *u = [NSURL URLWithString:payload];
      if (!u) { host_emit(EV_REPLY, req_id, 0, "", 0); return; }
      [UIApplication.sharedApplication openURL:u options:@{} completionHandler:^(BOOL ok) {
        host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
      }];
    });
    return;
  }
  if (cmd == CMD_ALERT) {
    if (a != ALERT_MODAL) {
      host_emit(EV_REPLY, req_id, 0, "", 0);
      return;
    }
    const char *p0 = s ? s : "";
    const char *end = p0 + len;
    const char *n0 = memchr(p0, '\n', (size_t)(end - p0));
    const char *n1 = n0 ? memchr(n0 + 1, '\n', (size_t)(end - (n0 + 1))) : NULL;
    const char *n2 = n1 ? memchr(n1 + 1, '\n', (size_t)(end - (n1 + 1))) : NULL;
    NSString *title = n0 ? str(p0, (uint32_t)(n0 - p0)) : payload;
    NSString *okLbl = (n0 && n1) ? str(n0 + 1, (uint32_t)(n1 - (n0 + 1))) : @"";
    NSString *cancelLbl = (n1 && n2) ? str(n1 + 1, (uint32_t)(n2 - (n1 + 1))) : @"";
    NSString *msg = n2 ? str(n2 + 1, (uint32_t)(end - (n2 + 1))) : @"";
    dispatch_async(dispatch_get_main_queue(), ^{
      UIViewController *vc = g_ios_vc;
      if (!vc) { host_emit(EV_REPLY, req_id, 0, "", 0); return; }
      UIAlertController *al = [UIAlertController alertControllerWithTitle:(title.length ? title : (vc.title ?: @"kuaw"))
                                                                  message:(msg.length ? msg : nil)
                                                           preferredStyle:UIAlertControllerStyleAlert];
      if (cancelLbl.length > 0) {
        [al addAction:[UIAlertAction actionWithTitle:cancelLbl style:UIAlertActionStyleCancel handler:^(UIAlertAction *x) {
          (void)x;
          host_emit(EV_REPLY, req_id, 0, "", 0);
        }]];
      }
      UIAlertActionStyle okStyle = b == ALERT_ERROR ? UIAlertActionStyleDestructive : UIAlertActionStyleDefault;
      [al addAction:[UIAlertAction actionWithTitle:(okLbl.length ? okLbl : @"确定") style:okStyle handler:^(UIAlertAction *x) {
        (void)x;
        host_emit(EV_REPLY, req_id, 1, "", 0);
      }]];
      [vc presentViewController:al animated:YES completion:nil];
    });
    return;
  }
  if (cmd == CMD_APP) {
    if (a == APP_OP_BADGE) {
      NSInteger badge = payload.length ? payload.integerValue : 0;
      dispatch_async(dispatch_get_main_queue(), ^{
        UIApplication.sharedApplication.applicationIconBadgeNumber = badge;
        host_emit(EV_REPLY, req_id, 1, "", 0);
      });
      return;
    }
    host_emit(EV_REPLY, req_id, 0, "", 0);
    return;
  }
  if (cmd == CMD_WS) {
    kuaw_ws_cmd(a, b, s, len);
    return;
  }
  if (cmd == CMD_HTTP_ABORT) {
    bool ok = ios_http_abort(a);
    host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
    return;
  }
  if (cmd == CMD_HTTP || cmd == CMD_HTTP_STREAM) {
    ios_http_start(req_id, a, s, len, cmd == CMD_HTTP_STREAM);
    return;
  }
  host_emit(EV_REPLY, req_id, 0, "", 0);
}

// ---------- KuawIOSView 与 KuawIOSViewController 实现 ----------
@implementation KuawIOSView {
  CADisplayLink *_link;
  NSArray *_axCache;
}
- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.opaque = YES;
    self.contentMode = UIViewContentModeRedraw;
    self.multipleTouchEnabled = NO;
    g_ios_view = self;

    g_ios_clip = [[UIView alloc] initWithFrame:CGRectZero];
    g_ios_clip.clipsToBounds = YES;
    g_ios_clip.hidden = YES;

    g_tf_plain = [[UITextField alloc] initWithFrame:CGRectZero];
    g_tf_plain.borderStyle = UITextBorderStyleNone;
    g_tf_plain.delegate = self;
    [g_tf_plain addTarget:self action:@selector(onTextFieldChanged:) forControlEvents:UIControlEventEditingChanged];

    g_tf_pass = [[UITextField alloc] initWithFrame:CGRectZero];
    g_tf_pass.borderStyle = UITextBorderStyleNone;
    g_tf_pass.secureTextEntry = YES;
    g_tf_pass.hidden = YES;
    g_tf_pass.delegate = self;
    [g_tf_pass addTarget:self action:@selector(onTextFieldChanged:) forControlEvents:UIControlEventEditingChanged];

    g_tv_multi = [[UITextView alloc] initWithFrame:CGRectZero];
    g_tv_multi.backgroundColor = UIColor.clearColor;
    g_tv_multi.textContainerInset = UIEdgeInsetsZero;
    g_tv_multi.textContainer.lineFragmentPadding = 0;
    g_tv_multi.hidden = YES;
    g_tv_multi.delegate = self;

    [g_ios_clip addSubview:g_tf_plain];
    [g_ios_clip addSubview:g_tf_pass];
    [g_ios_clip addSubview:g_tv_multi];
    [self addSubview:g_ios_clip];

    UILongPressGestureRecognizer *lp = [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(onLongPress:)];
    lp.minimumPressDuration = 0.48;
    [self addGestureRecognizer:lp];
  }
  return self;
}
- (void)ensureDisplayLink:(BOOL)on {
  if (on && !_link) {
    _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(onDisplayLink:)];
    [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
  }
  if (_link) _link.paused = !on;
}
- (void)flushDamage {
  CGRect b = self.bounds;
  KDamage dmg;
  if (!core_take_damage((float)b.size.width, (float)b.size.height, &dmg)) return;
  if (core_animating()) [self ensureDisplayLink:YES];
  if (dmg.full) {
    [self setNeedsDisplay];
    return;
  }
  for (uint32_t i = 0; i < dmg.count; i++) {
    const float *r = dmg.rects[i];
    [self setNeedsDisplayInRect:CGRectMake(r[0], r[1], r[2], r[3])];
  }
}
- (void)onDisplayLink:(CADisplayLink *)link {
  uint64_t ts = (uint64_t)(link.timestamp * 1e9);
  if (!ts) ts = kuaw_now();
  bool nl = false, anim = core_anim_tick(ts, &nl), was = core_flinging(), fling = was && core_fling_tick(ts);
  if (!anim && !fling) [self ensureDisplayLink:NO];
  if (nl || was || !anim) [self renderNow];
  else { // 只有合成通道在动：不用重排
    field_sync();
    [self flushDamage];
  }
}
- (void)safeAreaInsetsDidChange {
  [super safeAreaInsetsDidChange];
  UIEdgeInsets in = self.safeAreaInsets;
  core_safe_insets((float)in.top, (float)in.right, (float)in.bottom, (float)in.left);
  [self renderNow];
}
- (void)layoutSubviews {
  [super layoutSubviews];
  CGFloat sc = self.window.screen.scale ?: UIScreen.mainScreen.scale;
  if (sc > 0) {
    self.contentScaleFactor = sc;
    core_scale((float)sc);
  }
  UIEdgeInsets in = self.safeAreaInsets;
  core_safe_insets((float)in.top, (float)in.right, (float)in.bottom, (float)in.left);
  [self renderNow];
}
- (void)renderNow {
  CGRect b = self.bounds;
  if (!g_cap || b.size.width < 1 || b.size.height < 1) return;
  uint64_t t = kuaw_now();
  g_measured = 0;
  g_fi.laid = core_layout((float)b.size.width, (float)b.size.height);
  g_fi.measured = g_measured;
  field_sync();
  g_fi.layout_ms = (kuaw_now() - t) / 1e6;
  _axCache = nil;
  [self flushDamage];
  if (core_animating()) [self ensureDisplayLink:YES];
}
- (void)drawRect:(CGRect)rect {
  if (!g_cap || CGRectIsEmpty(rect)) return;
  uint64_t t = kuaw_now();
  CGContextRef c = UIGraphicsGetCurrentContext();
  CGContextSaveGState(c);
  CGContextClipToRect(c, rect);
  fill(c, rect, 0, core_page_bg(), 0, 0);
  paint(c, rect);
  CGContextRestoreGState(c);
  g_fi.draw_ms = (kuaw_now() - t) / 1e6;
  g_draws++;
}

// ---------- 触屏与长按手势 ----------
- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
  (void)event;
  UITouch *t = touches.anyObject;
  if (!t) return;
  if (!core_animating()) [self ensureDisplayLink:NO]; // 手指按下只叫停惯性，动画接着播
  CGPoint p = [t locationInView:self];
  uint64_t ts = t.timestamp > 0 ? (uint64_t)(t.timestamp * 1e9) : kuaw_now();
  core_touch_down((float)p.x, (float)p.y, ts, NULL);
  [self flushDamage];
}
- (void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
  (void)event;
  UITouch *t = touches.anyObject;
  if (!t) return;
  CGPoint p = [t locationInView:self];
  uint64_t ts = t.timestamp > 0 ? (uint64_t)(t.timestamp * 1e9) : kuaw_now();
  bool nl = false;
  if (core_touch_move((float)p.x, (float)p.y, ts, &nl) || nl) [self renderNow];
}
- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
  (void)event;
  UITouch *t = touches.anyObject;
  if (!t) return;
  CGPoint p = [t locationInView:self];
  uint64_t ts = t.timestamp > 0 ? (uint64_t)(t.timestamp * 1e9) : kuaw_now();
  bool fling = core_touch_up((float)p.x, (float)p.y, ts);
  [self renderNow];
  if (fling) [self ensureDisplayLink:YES];
}
- (void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
  (void)touches; (void)event;
  core_touch_cancel();
  if (!core_animating()) [self ensureDisplayLink:NO];
  [self flushDamage];
}
- (void)onLongPress:(UILongPressGestureRecognizer *)gr {
  if (gr.state == UIGestureRecognizerStateBegan) {
    CGPoint p = [gr locationInView:self];
    core_touch_cancel();
    core_context((float)p.x, (float)p.y);
    [self flushDamage];
  }
}

// ---------- 输入框回调 ----------
- (void)onTextFieldChanged:(UITextField *)tf {
  (void)tf;
  field_changed();
  if (g_field_veiled) [self flushDamage];
}
- (BOOL)textFieldShouldReturn:(UITextField *)tf {
  (void)tf;
  if (!plat_edit_composing()) core_key("Enter", 0);
  field_leave(true);
  [self renderNow];
  return YES;
}
- (void)textViewDidChange:(UITextView *)tv {
  (void)tv;
  field_changed();
  if (g_field_veiled) [self flushDamage];
}

// ---------- VoiceOver 无障碍 ----------
- (BOOL)isAccessibilityElement { return NO; }
- (NSArray *)accessibilityElements {
  if (_axCache) return _axCache;
  AxItem *items = NULL;
  uint32_t count = core_ax_collect(&items);
  NSMutableArray *arr = [NSMutableArray arrayWithCapacity:count];
  for (uint32_t i = 0; i < count; i++) {
    const AxItem *it = &items[i];
    if (it->id == g_field && it->role == AX_INPUT && !g_ios_clip.hidden) {
      UIView *ed = g_ios_use_multi ? (UIView *)g_tv_multi : (UIView *)(g_ios_use_pass ? g_tf_pass : g_tf_plain);
      if (ed) [arr addObject:ed];
      continue;
    }
    KIOSAxElement *el = [[KIOSAxElement alloc] initWithAccessibilityContainer:self];
    el.node = it->id;
    el.accessibilityLabel = str(it->label ?: "", (uint32_t)strlen(it->label ?: ""));
    if (it->value && it->value[0]) el.accessibilityValue = str(it->value, (uint32_t)strlen(it->value));
    if (it->hint && it->hint[0]) el.accessibilityHint = str(it->hint, (uint32_t)strlen(it->hint));
    el.accessibilityFrameInContainerSpace = CGRectMake(it->x, it->y, it->w, it->h);
    switch (it->role) {
    case AX_BUTTON: el.accessibilityTraits = UIAccessibilityTraitButton; break;
    case AX_IMAGE: el.accessibilityTraits = UIAccessibilityTraitImage; break;
    case AX_SPLITTER: el.accessibilityTraits = UIAccessibilityTraitAdjustable; break;
    case AX_INPUT: el.accessibilityTraits = UIAccessibilityTraitNone; break;
    default: el.accessibilityTraits = UIAccessibilityTraitStaticText; break;
    }
    [arr addObject:el];
  }
  core_ax_free(items, count);
  return _axCache = arr;
}
- (NSInteger)accessibilityElementCount { return (NSInteger)self.accessibilityElements.count; }
- (id)accessibilityElementAtIndex:(NSInteger)index {
  NSArray *els = self.accessibilityElements;
  return (index >= 0 && (NSUInteger)index < els.count) ? els[(NSUInteger)index] : nil;
}
- (NSInteger)indexOfAccessibilityElement:(id)element {
  return (NSInteger)[self.accessibilityElements indexOfObject:element];
}
@end

@implementation KuawIOSViewController
- (void)loadView {
  _kuawView = [[KuawIOSView alloc] initWithFrame:UIScreen.mainScreen.bounds];
  self.view = _kuawView;
}
- (void)viewDidLoad {
  [super viewDidLoad];
  g_ios_vc = self;
  ios_drain();
  [_kuawView renderNow];
}
@end

void kuaw_ios_notify_lifecycle(uint32_t state) {
  core_lifecycle(state);
  if (state == LIFE_BACKGROUND && g_ios_view) {
    [g_ios_view renderNow];
  }
}

static void ios_watch(NSNotificationName name, void (^block)(NSNotification *note)) {
  id tok = [NSNotificationCenter.defaultCenter addObserverForName:name object:nil queue:NSOperationQueue.mainQueue usingBlock:block];
  if (tok) [g_ios_obs addObject:tok];
}

KuawIOSViewController *kuaw_ios_make_root_controller(const char *title, const char *js_path) {
  const char *cur_dd = getenv("KUAW_DATA_DIR");
  if (!cur_dd || !cur_dd[0]) {
    NSString *appSup = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject ?: @"";
    NSString *tmpFb = [NSTemporaryDirectory() stringByAppendingPathComponent:@"kuaw-data"];
    for (NSString *cand in @[appSup, tmpFb]) {
      if (!cand.length) continue;
      BOOL isDir = NO;
      if (([NSFileManager.defaultManager createDirectoryAtPath:cand withIntermediateDirectories:YES attributes:nil error:nil] ||
           ([NSFileManager.defaultManager fileExistsAtPath:cand isDirectory:&isDir] && isDir)) &&
          [NSFileManager.defaultManager isWritableFileAtPath:cand] && cand.UTF8String) {
        setenv("KUAW_DATA_DIR", cand.UTF8String, 0);
        break;
      }
    }
  }
  if (g_ios_obs) {
    for (id tok in g_ios_obs) [NSNotificationCenter.defaultCenter removeObserver:tok];
    [g_ios_obs removeAllObjects];
  } else {
    g_ios_obs = [NSMutableArray array];
  }
  core_reset();
  core_set_reduce_motion(UIAccessibilityIsReduceMotionEnabled());
  ios_watch(UIAccessibilityReduceMotionStatusDidChangeNotification, ^(NSNotification *x) {
    (void)x;
    core_set_reduce_motion(UIAccessibilityIsReduceMotionEnabled());
  });
  ios_watch(UIKeyboardWillChangeFrameNotification, ^(NSNotification *note) {
    NSValue *val = note.userInfo[UIKeyboardFrameEndUserInfoKey];
    CGRect kbEnd = val ? val.CGRectValue : CGRectZero;
    KuawIOSView *v = g_ios_view;
    CGRect inView = v ? [v convertRect:kbEnd fromView:nil] : kbEnd;
    CGFloat vh = v ? v.bounds.size.height : UIScreen.mainScreen.bounds.size.height;
    CGFloat overlap = (vh > 0.0 && inView.size.height > 0.0) ? MIN(vh, MAX(0.0, vh - inView.origin.y)) : 0.0;
    core_keyboard_inset((float)overlap);
    if (v) [v renderNow];
  });
  ios_watch(UIKeyboardWillHideNotification, ^(NSNotification *note) {
    (void)note;
    core_keyboard_inset(0.f);
    if (g_ios_view) [g_ios_view renderNow];
  });
  ios_watch(UIApplicationDidBecomeActiveNotification, ^(NSNotification *note) {
    (void)note;
    kuaw_ios_notify_lifecycle(LIFE_ACTIVE);
  });
  ios_watch(UIApplicationWillResignActiveNotification, ^(NSNotification *note) {
    (void)note;
    kuaw_ios_notify_lifecycle(LIFE_INACTIVE);
  });
  ios_watch(UIApplicationDidEnterBackgroundNotification, ^(NSNotification *note) {
    (void)note;
    kuaw_ios_notify_lifecycle(LIFE_BACKGROUND);
  });
  ios_watch(UIApplicationDidReceiveMemoryWarningNotification, ^(NSNotification *note) {
    (void)note;
    kuaw_ios_notify_lifecycle(LIFE_MEMORY_WARNING);
  });
  CGFloat sc = UIScreen.mainScreen.scale;
  core_scale(sc > 0 ? (float)sc : 3.0f);
  KuawIOSViewController *vc = [KuawIOSViewController new];
  g_ios_vc = vc;
  vc.title = @(title ? title : KUAW_TITLE);
#ifdef KUAW_BUNDLE
  js_start(js_path);
#else
  (void)js_path;
#endif
  ios_drain();
  return vc;
}

#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
static void *ios_ext_root_view(void) {
  KuawIOSView *v = g_ios_view;
  return (__bridge void *)v;
}
static float ios_ext_scale(void) {
  CGFloat s = UIScreen.mainScreen.scale;
  return s > 0 ? (float)s : 3.0f;
}
static float ios_ext_page_scroll(void) { return 0.f; }
static bool ios_ext_is_main(void) { return NSThread.isMainThread; }
typedef struct {
  void (*fn)(void *);
  void *ud;
} IosExtMainCall;
static void ios_ext_invoke_main(void *ctx) {
  IosExtMainCall *c = (IosExtMainCall *)ctx;
  if (!c) return;
  if (g_ios_view != nil) ios_drain();
  if (c->fn) c->fn(c->ud);
  free(c);
}
static void ios_ext_run_main(void (*fn)(void *), void *ud) {
  if (!fn) return;
  if (NSThread.isMainThread && g_ios_view != nil) {
    if (!core_applying()) ios_drain();
    fn(ud);
    return;
  }
  IosExtMainCall *c = (IosExtMainCall *)malloc(sizeof(IosExtMainCall));
  if (!c) return;
  c->fn = fn;
  c->ud = ud;
  dispatch_async_f(dispatch_get_main_queue(), c, ios_ext_invoke_main);
}
__attribute__((constructor)) static void ios_ext_register_ui_bridge(void) {
  static const KuawExtUiBridge b = {
    KUAW_EXT_UI_IOS,
    ios_ext_root_view,
    ios_ext_scale,
    ios_ext_page_scroll,
    ios_ext_is_main,
    ios_ext_run_main,
    NULL,
    NULL,
  };
  kuaw_ext_set_ui_bridge(&b);
}
#endif
