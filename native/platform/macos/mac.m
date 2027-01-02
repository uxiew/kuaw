// macOS 平台层。文字、按钮、边框、滚动条都用 CoreText / CoreGraphics 自己画；
// 输入框用共享系统 NSTextField（单行/多行共用窗口 FieldEditor）与按需惰性创建的 NSSecureTextField，输入法、光标、撤销都归它管。
#import "mac.h"
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#include <ctype.h>
#include <dlfcn.h>
#include <malloc/malloc.h>
#include <objc/message.h>
#include <string.h>
#import <IOSurface/IOSurfaceObjC.h>
static bool mac_should_close(NSWindow *sender);
static bool headless_mode(void);
static void mac_flush_damage(void);
static void mac_sync_traffic_lights(MacWin *m);

#define MW_START .logical_vis = true, .logical_x = 120.f, .logical_y = 80.f, .min_w = 320.f, .min_h = 200.f, .tb_h = 40.f, .tb_x = 14.f, .dark = -1, .front = -1, .last_doc_w = -1, .last_doc_h = -1
MacWin g_main_mw = {MW_START};
#define g_secure (mw()->secure)
#define g_clip (mw()->clip)
#define g_glass (mw()->glass)
#define g_active_secure (mw()->active_secure)
FrameInfo g_fi;
uint32_t g_frames, g_rejects, g_draws;
static bool g_switching, g_in_mac_render;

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
#define CG_PEN_TOUCH false
#include "../cg_pen.h"
#include "../apple_ws.h"

void plat_frame(void) {
  if (g_doc) mac_render();
}

// ---------- 自绘表面的画笔 ----------
#ifdef KUAW_WITH_EXT
static char g_surf_family[128];
static uint32_t g_surf_font_gen = 1;
void plat_surface_set_font(const char *family) {
  const char *f = family ? family : "";
  if (!strncmp(g_surf_family, f, sizeof g_surf_family - 1) && strlen(f) < sizeof g_surf_family) return;
  snprintf(g_surf_family, sizeof g_surf_family, "%s", f);
  g_surf_font_gen++;
}
static CTFontRef surf_custom_font(float size, bool bold) {
  static uint32_t cached_gen;
  static CTFontRef cache[2][128];
  static bool resolved_ok;
  static NSString *resolved_name;
  if (!g_surf_family[0]) return font(size, bold, true);
  if (cached_gen != g_surf_font_gen) {
    for (int b = 0; b < 2; b++)
      for (int k = 0; k < 128; k++)
        if (cache[b][k]) { CFRelease(cache[b][k]); cache[b][k] = NULL; }
    resolved_ok = false;
    resolved_name = nil;
    cached_gen = g_surf_font_gen;
    NSArray<NSString *> *avail = CFBridgingRelease(CTFontManagerCopyAvailableFontFamilyNames());
    NSString *raw = [NSString stringWithUTF8String:g_surf_family];
    for (NSString *part in [raw componentsSeparatedByString:@","]) {
      NSString *cand = [part stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@" \t\"'"]];
      if (!cand.length) continue;
      for (NSString *af in avail) {
        if ([af caseInsensitiveCompare:cand] == NSOrderedSame) { resolved_name = af; resolved_ok = true; break; }
      }
      if (resolved_ok) break;
    }
  }
  if (!resolved_ok || !resolved_name) return font(size, bold, true);
  int i = MIN(127, MAX(1, (int)size));
  if (!cache[bold][i]) {
    CTFontRef base = CTFontCreateWithName((__bridge CFStringRef)resolved_name, (CGFloat)i, NULL);
    if (base && bold) {
      CTFontRef bf = CTFontCreateCopyWithSymbolicTraits(base, (CGFloat)i, NULL, kCTFontTraitBold, kCTFontTraitBold);
      if (bf) { CFRelease(base); base = bf; }
    }
    cache[bold][i] = base;
  }
  return cache[bold][i] ?: font(size, bold, true);
}
static CTFontRef surface_font(float size, uint32_t flags) {
  static CTFontRef slant[2][128]; // 系统等宽字体没有斜体，用切变代替
  static uint32_t slant_gen;
  if (slant_gen != g_surf_font_gen) {
    for (int b = 0; b < 2; b++)
      for (int k = 0; k < 128; k++)
        if (slant[b][k]) { CFRelease(slant[b][k]); slant[b][k] = NULL; }
    slant_gen = g_surf_font_gen;
  }
  CTFontRef up = surf_custom_font(size, (flags & SURF_BOLD) != 0);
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
  CTFontRef f = surf_custom_font(size, false);
  UniChar m = 'M';
  CGGlyph g = 0;
  CGSize adv = {0, 0};
  CTFontGetGlyphsForCharacters(f, &m, &g, 1);
  CTFontGetAdvancesForGlyphs(f, kCTFontOrientationHorizontal, &g, &adv, 1);
  CGFloat k = g_win.backingScaleFactor > 0 ? g_win.backingScaleFactor : 2;
  *w = (float)(round(adv.width * k) / k); // 对齐到物理像素，否则每列的字清晰度不一样
  *h = (float)ceil(CTFontGetAscent(f) + CTFontGetDescent(f) + CTFontGetLeading(f));
}
void plat_surface_fill(void *g, float x, float y, float w, float h, uint32_t rgba) {
  if (!(rgba & 255)) return;
  CGContextSetFillColorWithColor(g, color(rgba));
  CGContextFillRect(g, CGRectMake(x, y, w, h));
}
void plat_surface_blit(void *g, float x, float y, float w, float h, const uint32_t *argb_premul, uint32_t px_w, uint32_t px_h, uint32_t stride_px, float alpha) {
  cg_surface_blit(g, x, y, w, h, argb_premul, px_w, px_h, stride_px, alpha);
}
typedef struct {
  uint32_t cp;
  uint16_t size_i;
  uint16_t flags;
  uint32_t gen;
  bool color_glyph;
  CGGlyph glyph;
  float adv;
  CTFontRef font;
  CTLineRef color_line;
} SurfFbGlyph;

// 避开 AppKit .AppleSystemUIFontMonospaced (TSplicedFont) 在 CoreText 后备字形查找中持续向 sSplicedFonts 追加 TTenuousComponentFont 导致驻留内存无限增长
static CTFontRef mono_cascade_seed(float size, uint32_t flags) {
  static CTFontRef seeds[2][128];
  int b = (flags & SURF_BOLD) != 0, i = MIN(127, MAX(1, (int)size));
  if (!seeds[b][i]) {
    CFStringRef nm = b ? CFSTR("Menlo-Bold") : CFSTR("Menlo-Regular");
    CTFontRef base = CTFontCreateWithName(nm, (CGFloat)i, NULL);
    if (!base) base = CTFontCreateUIFontForLanguage(kCTFontUIFontUserFixedPitch, (CGFloat)i, NULL);
    seeds[b][i] = base;
  }
  return seeds[b][i];
}

void plat_surface_text(void *g, float x, float y, const char *s, uint32_t n, float cell_w, float size, uint32_t flags, uint32_t rgba) {
  enum { BATCH = 256 };
  static SurfFbGlyph fb_cache[512];
  CGContextRef c = g;
  CTFontRef f = surface_font(size, flags);
  uint16_t size_i = (uint16_t)MIN(127, MAX(1, (int)size));
  uint16_t style_key = (uint16_t)(flags & (SURF_BOLD | SURF_ITALIC));
  uint32_t cur_gen = g_surf_font_gen;
  CGFloat base = y + ceil(CTFontGetAscent(f));
  CGContextSaveGState(c);
  CGContextSetTextMatrix(c, CGAffineTransformMakeScale(1, -1));
  CGContextSetFillColorWithColor(c, color(rgba));
  CGGlyph glyphs[BATCH];
  CGPoint at[BATCH];
  uint32_t ng = 0, col = 0;
  float right = x;
  for (uint32_t i = 0; i < n; col++) {
    uint32_t cp_len = 1, cp = (uint8_t)s[i];
    if (cp >= 0xf0) cp_len = 4, cp &= 7;
    else if (cp >= 0xe0) cp_len = 3, cp &= 15;
    else if (cp >= 0xc0) cp_len = 2, cp &= 31;
    if (i + cp_len > n) break;
    for (uint32_t k = 1; k < cp_len; k++) cp = cp << 6 | ((uint8_t)s[i + k] & 63);
    bool single_cp = (cell_w > 0) || (cp_len == n);
    uint32_t len = (cell_w <= 0) ? n : cp_len;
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
    } else if (single_cp && CTFontGetGlyphsForCharacters(f, u, gl, nu) && gl[0]) {
      if (cell_w > 0) {
        glyphs[ng] = gl[0];
        at[ng++] = CGPointMake(gx, -base); // 文字矩阵把 y 翻了过来
        if (ng == BATCH) {
          CTFontDrawGlyphs(f, glyphs, at, ng, c);
          ng = 0;
        }
      } else {
        if (ng) { CTFontDrawGlyphs(f, glyphs, at, ng, c); ng = 0; }
        CGPoint pt = CGPointMake(gx, -base);
        CTFontDrawGlyphs(f, &gl[0], &pt, 1, c);
        if (flags & (SURF_UNDERLINE | SURF_STRIKE)) {
          CGSize adv = {0, 0};
          CTFontGetAdvancesForGlyphs(f, kCTFontOrientationHorizontal, &gl[0], &adv, 1);
          right = gx + (float)adv.width;
        }
      }
    } else if (single_cp) {
      if (ng) { CTFontDrawGlyphs(f, glyphs, at, ng, c); ng = 0; }
      uint32_t slot = ((cp * 2654435761u) ^ ((uint32_t)size_i << 4) ^ (uint32_t)style_key) & 511u;
      SurfFbGlyph *e = &fb_cache[slot];
      if (e->cp != cp || e->size_i != size_i || e->flags != style_key || e->gen != cur_gen || (!e->font && !e->color_line)) {
        if (e->font) CFRelease(e->font);
        if (e->color_line) CFRelease(e->color_line);
        memset(e, 0, sizeof *e);
        e->cp = cp; e->size_i = size_i; e->flags = style_key; e->gen = cur_gen;
        bool icon = (cp >= 0xe000 && cp <= 0xf8ff) || (cp >= 0xf0000 && cp <= 0x10ffff);
        CTFontRef sym = icon ? symbol_font(size) : NULL;
        CTFontRef cand = NULL;
        if (sym && CTFontGetGlyphsForCharacters(sym, u, gl, nu) && gl[0]) {
          cand = (CTFontRef)CFRetain(sym);
        } else {
          CFStringRef cf = CFStringCreateWithCharactersNoCopy(NULL, u, nu, kCFAllocatorNull);
          CTFontRef seed = mono_cascade_seed(size, flags) ?: f;
          if (cf) {
            cand = CTFontCreateForString(seed, cf, CFRangeMake(0, nu));
            CFRelease(cf);
          }
        }
        if (cand && CTFontGetGlyphsForCharacters(cand, u, gl, nu) && gl[0]) {
          bool is_color = (CTFontGetSymbolicTraits(cand) & kCTFontTraitColorGlyphs) != 0;
          if ((flags & SURF_ITALIC) && !is_color) {
            CGAffineTransform m = CGAffineTransformMake(1, 0, .2, 1, 0, 0);
            CTFontRef sl = CTFontCreateCopyWithAttributes(cand, 0, &m, NULL);
            if (sl) { CFRelease(cand); cand = sl; }
          }
          e->font = cand;
          e->glyph = gl[0];
          e->color_glyph = is_color;
          CGSize adv = {0, 0};
          CTFontGetAdvancesForGlyphs(cand, kCTFontOrientationHorizontal, &gl[0], &adv, 1);
          e->adv = (float)adv.width;
          if (is_color) {
            CFAttributedStringRef ca = attr(s + i, cp_len, cand, 0xffffffffu, KTA_LEFT);
            if (ca) { e->color_line = CTLineCreateWithAttributedString(ca); CFRelease(ca); }
          }
        } else if (cand) {
          CFRelease(cand);
        }
      }
      if (e->color_glyph && e->color_line) {
        CGContextSetTextPosition(c, gx, base);
        CTLineDraw(e->color_line, c);
        CGContextSetTextMatrix(c, CGAffineTransformMakeScale(1, -1));
        if (cell_w <= 0) right = gx + e->adv;
      } else if (e->font && e->glyph) {
        CGPoint pt = CGPointMake(gx, -base);
        CTFontDrawGlyphs(e->font, &e->glyph, &pt, 1, c);
        if (cell_w <= 0) right = gx + e->adv;
      } else {
        CTFontRef seed = mono_cascade_seed(size, flags) ?: f;
        CFAttributedStringRef a = attr(s + i, cp_len, seed, rgba, KTA_LEFT);
        CTLineRef l = CTLineCreateWithAttributedString(a);
        CGContextSetTextPosition(c, gx, base);
        CTLineDraw(l, c);
        CGContextSetTextMatrix(c, CGAffineTransformMakeScale(1, -1));
        if (cell_w <= 0) right = gx + (float)CTLineGetTypographicBounds(l, NULL, NULL, NULL);
        CFRelease(l);
        CFRelease(a);
      }
    } else { // 多码点组合 emoji 或组字串：使用实体等宽种子字体走 CoreText 排版，避免触发 TSplicedFont 泄漏
      if (ng) CTFontDrawGlyphs(f, glyphs, at, ng, c);
      ng = 0;
      CTFontRef seed = mono_cascade_seed(size, flags) ?: f;
      CFAttributedStringRef a = attr(s + i, len, seed, rgba, KTA_LEFT);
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
#endif

// ---------- 无障碍 ----------
@interface KAxNode : NSAccessibilityElement
@property uint32_t node;
@end
@implementation KAxNode
- (BOOL)accessibilityPerformPress {
  KWin *was = core_goto(_node);
  bool ok = core_ax_press(_node);
  g_kw = was;
  return ok;
}
- (void)setAccessibilityFocused:(BOOL)on {
  if (on && _node < g_cap && g_nodes[_node].used && g_nodes[_node].kind == K_INPUT) {
    KWin *was = core_goto(_node);
    field_enter(_node);
    g_kw = was;
  }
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
static void mac_clear_bg(CGContextRef ctx, NSRect r);
bool g_mac_capturing; // 正在截图：走 drawRect 按当前状态现画，不拿屏幕上那张
#define g_canvas (mw()->canvas)
#define cv_surf (mw()->surf)
#define cv_ctx (mw()->ctx)
#define cv_stale (mw()->stale)
#define cv_nstale (mw()->nstale)
#define cv_front (mw()->front)
#define cv_w (mw()->cw)
#define cv_h (mw()->ch)
#define cv_scale (mw()->cscale)
#define cv_org (mw()->org)
#define cv_idle (mw()->idle)

static void canvas_drop(MacWin *m, int i) {
  if (m->ctx[i]) CGContextRelease(m->ctx[i]);
  m->ctx[i] = NULL;
  m->surf[i] = nil;
  m->nstale[i] = 0;
}
static void mac_malloc_relief(void) {
#if !defined(__SANITIZE_ADDRESS__)
#if !defined(__has_feature) || !__has_feature(address_sanitizer)
  malloc_zone_pressure_relief(NULL, 0);
#endif
#endif
}
static void on_canvas_idle(CFRunLoopTimerRef t, void *x) {
  (void)t;
  @autoreleasepool {
    MacWin *m = x;
    bool relief = m->need_relief;
    m->need_relief = false;
    for (int i = 0; i < CANVAS_MAX; i++)
      if (i != m->front && m->surf[i]) { canvas_drop(m, i); relief = true; }
    if (relief) mac_malloc_relief();
  }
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
  bool resized = (pw != cv_w || ph != cv_h || k != cv_scale);
  int old_front = (cv_front >= 0 && cv_surf[cv_front]) ? cv_front : -1;
  if (resized) {
    // 绝不提前将 layer.contents 置 nil（避免调窗时 WindowServer 扫出空白帧闪烁）：
    // 保留 old_front 在图层上贴左上角显示，在另一槽位离屏画完新尺寸后原子替换并立即释放 old_front
    for (int i = 0; i < CANVAS_MAX; i++)
      if (i != old_front) canvas_drop(mw(), i);
    cv_front = -1;
    cv_w = pw;
    cv_h = ph;
    cv_scale = k;
    full = true;
    mw()->need_relief = true;
  }
  cv_org = canvas_origin();
  double dmg_area = 0.0, win_area = MAX(1.0, (double)z.width * (double)z.height);
  if (!full) {
    for (uint32_t i = 0; i < dmg->count; i++)
      dmg_area += (double)MAX(0.f, dmg->rects[i][2]) * (double)MAX(0.f, dmg->rects[i][3]);
  }
  int to = -1;
  if (resized) {
    int pick = (old_front == 0) ? 1 : 0;
    if (cv_surf[pick]) canvas_drop(mw(), pick);
    if (canvas_make(pick)) to = pick;
  } else if (!full && cv_front >= 0 && cv_surf[cv_front] && dmg_area <= win_area * 0.15) {
    // 光标闪烁、打字、标签/标题胶囊悬停等小脏区（<= 15%）：单张前台 IOSurface 原地微秒修补，零双缓冲分配
    to = cv_front;
  } else if (cv_front < 0) {
    if (!cv_surf[0] && canvas_make(0)) to = 0;
    else if (cv_surf[0]) to = 0;
  } else {
    // 开关大弹窗、切换标签/会话等大面积重绘（> 15% 或整窗）：走瞬态后备缓冲离屏画完原子换帧，彻底杜绝前台擦底闪烁
    int back = (cv_front == 0) ? 1 : 0;
    if (cv_surf[back] || canvas_make(back)) to = back;
    else to = cv_front;
  }
  if (to < 0 || !cv_surf[to]) return;
  IOSurface *s = cv_surf[to];
  CGContextRef c = cv_ctx[to];
  bool inplace = (to == cv_front);
  [s lockWithOptions:0 seed:nil];
  if (!inplace && !full && cv_front >= 0 && cv_surf[cv_front] && cv_nstale[to]) {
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
    if (g_cap) paint(c, NSOffsetRect(r, -cv_org.x, -cv_org.y));
    CGContextRestoreGState(c);
    if (!resized) {
      for (int j = 0; j < CANVAS_MAX; j++)
        if (j != to && cv_surf[j]) canvas_mark(j, r);
    }
  }
  [s unlockWithOptions:0 seed:nil];
  cv_front = to;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  g_canvas.layer.contentsScale = k;
  if (inplace) g_canvas.layer.contents = nil;
  g_canvas.layer.contents = s;
  [CATransaction commit];
  if (resized && old_front >= 0 && old_front != to) {
    canvas_drop(mw(), old_front);
  }
  g_draws++;
  bool has_back = false;
  for (int j = 0; j < CANVAS_MAX; j++)
    if (j != cv_front && cv_surf[j]) has_back = true;
  if (has_back || mw()->need_relief) {
    CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (!cv_idle) {
      cv_idle = CFRunLoopTimerCreate(NULL, now + .25, 1e9, 0, 0, on_canvas_idle, &(CFRunLoopTimerContext){.info = mw()});
      CFRunLoopAddTimer(CFRunLoopGetMain(), cv_idle, kCFRunLoopCommonModes);
    } else if (has_back || CFRunLoopTimerGetNextFireDate(cv_idle) > now + 5.0 || CFRunLoopTimerGetNextFireDate(cv_idle) <= now) {
      CFRunLoopTimerSetNextFireDate(cv_idle, now + .25);
    }
  }
}
@interface KCanvas : NSView
@property uint32_t at; // 是第几个窗口的
@end
@implementation KCanvas
- (BOOL)isFlipped { return YES; }
- (NSView *)hitTest:(NSPoint)p { return nil; }
- (BOOL)wantsUpdateLayer { return !g_mac_capturing; }
- (void)updateLayer {
  IN_WIN(_at);
  if (cv_front >= 0) self.layer.contents = cv_surf[cv_front];
}
- (void)drawRect:(NSRect)r {
  if (!g_cap) return;
  IN_WIN(_at);
  CGContextRef c = NSGraphicsContext.currentContext.CGContext;
  NSPoint o = canvas_origin();
  CGContextSaveGState(c);
  CGContextTranslateCTM(c, o.x, o.y);
  paint(c, NSOffsetRect(r, -o.x, -o.y));
  CGContextRestoreGState(c);
  g_draws++;
}
@end

#ifdef KUAW_WITH_EXT
#define g_marked (mw()->marked)
#define g_marked_for (mw()->marked_for)
@interface KView : NSView <NSTextFieldDelegate, NSWindowDelegate, NSDraggingDestination, NSTextInputClient> // 少了最后这个协议，系统就不会把输入法接过来
#else
@interface KView : NSView <NSTextFieldDelegate, NSWindowDelegate, NSDraggingDestination>
#endif
@property uint32_t at; // 是第几个窗口的
@end
// 事件是哪个窗口的就切到哪个，之后一直停在那儿：右键菜单、对话框这类没指明窗口的命令，用在最后收到事件的窗口上
#define HERE core_win_use(_at)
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
  IN_WIN(_at);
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
  case CUR_POINTER: [NSCursor.pointingHandCursor set]; break;
  case CUR_GRAB: [NSCursor.openHandCursor set]; break;
  case CUR_GRABBING: [NSCursor.closedHandCursor set]; break;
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
  HERE;
  NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
  bool nl = false;
  if (core_pointer_move(p.x, p.y, &nl) || nl) mac_render();
  [self syncCursor:p];
}
- (void)mouseDragged:(NSEvent *)e {
  HERE;
  NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
  bool nl = false;
  if (core_pointer_move(p.x, p.y, &nl) || nl) mac_render();
  [self syncCursor:p];
}
- (void)mouseExited:(NSEvent *)e {
  HERE;
  core_pointer_leave();
  mac_render();
  [NSCursor.arrowCursor set];
}
- (void)rightMouseDown:(NSEvent *)e {
  HERE;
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
  HERE;
  if (e.modifierFlags & NSEventModifierFlagControl) {
    [self rightMouseDown:e];
    return;
  }
  core_set_mods(mac_mods(e.modifierFlags));
  NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
  if (!headless_mode() && mw()->titlebar != WIN_TITLEBAR_DEFAULT && !mw()->logical_full &&
      p.y >= 0 && p.y < fmaxf(28.f, mw()->tb_h) && core_can_window_drag((float)p.x, (float)p.y)) {
    if (e.clickCount == 2) {
      NSWindow *win = g_win;
      dispatch_async(dispatch_get_main_queue(), ^{
        [win zoom:nil];
      });
    } else {
      [g_win performWindowDragWithEvent:e];
    }
    return;
  }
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
  HERE;
  core_set_mods(mac_mods(e.modifierFlags));
  NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
  core_pointer_up(p.x, p.y);
  core_set_mods(0);
  mac_render();
  [self syncCursor:p];
}
- (void)scrollWheel:(NSEvent *)e {
  HERE;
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
  HERE;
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
- (NSTextInputContext *)inputContext { IN_WIN(_at); return g_surface ? super.inputContext : nil; } // 没有表面拿着焦点时，别让系统以为这里能打字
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
  HERE;
  NSString *t = [s isKindOfClass:NSAttributedString.class] ? [s string] : s;
  if (g_marked) core_surface_preedit("", 0);
  g_marked = nil;
  const char *u = t.UTF8String ?: "";
  core_surface_text(u, (uint32_t)strlen(u));
}
- (void)setMarkedText:(id)s selectedRange:(NSRange)sel replacementRange:(NSRange)r {
  HERE;
  NSString *t = [s isKindOfClass:NSAttributedString.class] ? [s string] : s;
  g_marked = t.length ? [t copy] : nil;
  g_marked_for = g_surface;
  const char *u = t.UTF8String ?: "";
  core_surface_preedit(u, (uint32_t)strlen(u));
}
- (void)unmarkText {
  HERE;
  if (g_marked) core_surface_preedit("", 0);
  g_marked = nil;
}
- (BOOL)hasMarkedText { IN_WIN(_at); return g_marked.length > 0; }
- (NSRange)markedRange { IN_WIN(_at); return g_marked.length ? NSMakeRange(0, g_marked.length) : NSMakeRange(NSNotFound, 0); }
- (NSRange)selectedRange { return NSMakeRange(0, 0); }
- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)r actualRange:(NSRangePointer)a { return nil; }
- (NSArray<NSAttributedStringKey> *)validAttributesForMarkedText { return @[]; }
- (NSUInteger)characterIndexForPoint:(NSPoint)p { return 0; }
- (NSRect)firstRectForCharacterRange:(NSRange)r actualRange:(NSRangePointer)a {
  HERE;
  float b[4];
  if (!core_surface_caret(b)) return NSZeroRect;
  return [self.window convertRectToScreen:[self convertRect:NSMakeRect(b[0], b[1], b[2], b[3]) toView:nil]];
}
- (void)doCommandBySelector:(SEL)s {} // 默认实现会响提示音
#endif
- (void)paste:(id)sender {
  HERE;
  if (g_surface && core_key("v", KMOD_META | KMOD_PRIMARY)) mac_render();
}
- (void)keyDown:(NSEvent *)e {
  HERE;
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
  HERE;
  (void)sender;
  if (core_key("c", KMOD_META | KMOD_PRIMARY)) mac_render();
}
- (void)selectAll:(id)sender {
  HERE;
  (void)sender;
  if (core_key("a", KMOD_META | KMOD_PRIMARY)) mac_render();
}
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
  HERE;
  NSString *joined = mac_drag_paths(sender);
  if (!joined) return NSDragOperationNone;
  NSPoint p = [self convertPoint:sender.draggingLocation fromView:nil];
  const char *u = joined.UTF8String ?: "";
  core_file_drop(DROP_OVER, (float)p.x, (float)p.y, u, (uint32_t)strlen(u));
  return NSDragOperationCopy;
}
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender {
  HERE;
  NSString *joined = mac_drag_paths(sender);
  if (!joined) return NSDragOperationNone;
  NSPoint p = [self convertPoint:sender.draggingLocation fromView:nil];
  const char *u = joined.UTF8String ?: "";
  core_file_drop(DROP_OVER, (float)p.x, (float)p.y, u, (uint32_t)strlen(u));
  return NSDragOperationCopy;
}
- (void)draggingExited:(id<NSDraggingInfo>)sender {
  HERE;
  NSPoint p = sender ? [self convertPoint:sender.draggingLocation fromView:nil] : NSZeroPoint;
  core_file_drop(DROP_LEAVE, (float)p.x, (float)p.y, "", 0);
}
- (BOOL)performDraggingOperation:(id<NSDraggingInfo>)sender {
  HERE;
  NSString *joined = mac_drag_paths(sender);
  if (!joined) return NO;
  NSPoint p = [self convertPoint:sender.draggingLocation fromView:nil];
  const char *u = joined.UTF8String ?: "";
  core_file_drop(DROP_DROP, (float)p.x, (float)p.y, u, (uint32_t)strlen(u));
  return YES;
}
// ---------- 输入框代理 ----------
- (void)controlTextDidChange:(NSNotification *)x {
  IN_WIN(_at);
  field_changed();
  if (g_field_veiled) mac_flush_damage();
}
- (void)controlTextDidEndEditing:(NSNotification *)x {
  IN_WIN(_at);
  if (!g_switching) {
    field_leave(true);
    mac_flush_damage();
  }
}
- (BOOL)control:(NSControl *)c textView:(NSTextView *)t doCommandBySelector:(SEL)s {
  HERE;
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
- (void)windowDidResize:(NSNotification *)n {
  if (!g_in_mac_render) mac_render();
}
- (void)windowDidEndLiveResize:(NSNotification *)n {
  HERE;
  MacWin *m = mw();
  bool dropped = m->need_relief;
  m->need_relief = false;
  for (int i = 0; i < CANVAS_MAX; i++)
    if (i != m->front && m->surf[i]) { canvas_drop(m, i); dropped = true; }
  if (dropped) mac_malloc_relief();
  mac_sync_traffic_lights(m);
}
- (void)windowWillEnterFullScreen:(NSNotification *)n {
  HERE;
  mw()->fs_transition = true;
}
- (void)windowDidEnterFullScreen:(NSNotification *)n {
  HERE;
  mw()->fs_transition = false;
  mac_render();
}
- (void)windowWillExitFullScreen:(NSNotification *)n {
  HERE;
  mw()->fs_transition = true;
}
- (void)windowDidExitFullScreen:(NSNotification *)n {
  HERE;
  MacWin *m = mw();
  m->fs_transition = false;
  mac_sync_traffic_lights(m);
  mac_render();
  dispatch_async(dispatch_get_main_queue(), ^{
    mac_sync_traffic_lights(m);
  });
}
- (void)windowDidChangeBackingProperties:(NSNotification *)n { // 拖到另一块屏幕：只有这个窗口换缩放
  {
    IN_WIN(_at);
    core_scale(g_win.backingScaleFactor);
  }
  mac_render();
}
- (void)windowDidBecomeKey:(NSNotification *)n {
  HERE;
  core_win_active(_at);
  if (g_win_n > 1) mac_render(); // 换窗口时终端光标一个变空心、一个变实心，两边都要重画
}
- (void)windowDidMiniaturize:(NSNotification *)n {
  HERE;
  if (!headless_mode()) {
    MacWin *m = mw();
    for (int i = 0; i < CANVAS_MAX; i++) canvas_drop(m, i);
    m->front = -1;
    if (m->canvas) m->canvas.layer.contents = nil;
    mac_malloc_relief();
  }
}
- (void)windowDidDeminiaturize:(NSNotification *)n {
  HERE;
  core_damage_all();
  mac_render();
}
- (BOOL)windowShouldClose:(NSWindow *)sender {
  HERE;
  if (_at) { // 不自己关：告诉业务，业务把节点删了才真关
    host_emit(EV_WINDOW, g_kw->root, WINEV_CLOSE, "", 0);
    return NO;
  }
  return mac_should_close(sender) ? YES : NO;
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
  if (pass) ensure_secure();
  if (pass != g_active_secure || multi != mw()->was_multi) {
    g_switching = true;
    if (mac_editor()) [g_win makeFirstResponder:g_doc];
    g_switching = false;
    g_active_secure = pass;
    mw()->was_multi = multi;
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
// ---------- 原生桌面能力（剪贴板 / 弹出菜单 / 文件选择框 / 状态栏托盘 / 全局热键 / 窗口控制）----------
extern bool st_spy;
static NSString *g_mock_menu, *g_mock_dialog, *g_last_menu, *g_mem_clip, *g_last_tray;
static NSStatusItem *g_status_item;
static NSSound *g_active_sound;
static uint32_t g_tray_flags;
static bool g_force_quit;
#define g_mac_titlebar (mw()->titlebar)
#define g_logical_vis (mw()->logical_vis)
#define g_logical_max (mw()->logical_max)
#define g_logical_full (mw()->logical_full)
#define g_has_logical_pos (mw()->has_logical_pos)
#define g_logical_topmost (mw()->logical_topmost)
#define g_logical_x (mw()->logical_x)
#define g_logical_y (mw()->logical_y)
#define g_mac_min_w (mw()->min_w)
#define g_mac_min_h (mw()->min_h)
static bool headless_mode(void) { return st_spy || getenv("KUAW_REPL") != NULL || getenv("KUAW_HIDDEN") != NULL; }
void mac_win_front(void) {
  g_logical_vis = true;
  if (!g_win || headless_mode()) return;
  if (g_win.isMiniaturized) [g_win deminiaturize:nil];
  if (mw()->front < 0 && g_doc) {
    core_damage_all();
    mac_render();
  }
  [g_win makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
}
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
    if (!headless_mode()) {
      [sender orderOut:nil];
      MacWin *m = mw();
      for (int i = 0; i < CANVAS_MAX; i++) canvas_drop(m, i);
      m->front = -1;
      if (m->canvas) m->canvas.layer.contents = nil;
      mac_malloc_relief();
    }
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
#define g_dark (mw()->dark)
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
#ifdef KUAW_WITH_EXT
static NSData *g_mem_clip_png;
uint8_t *plat_clipboard_png(uint32_t *out_len) {
  if (out_len) *out_len = 0;
  __block NSData *png = nil;
  void (^grab)(void) = ^{
    if (headless_mode()) {
      png = g_mem_clip_png;
      return;
    }
    NSPasteboard *pb = NSPasteboard.generalPasteboard;
    png = [pb dataForType:NSPasteboardTypePNG];
    if (!png || !png.length) {
      NSData *tiff = [pb dataForType:NSPasteboardTypeTIFF];
      if (tiff && tiff.length) {
        NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:tiff];
        if (rep) png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
      }
    }
    if (!png || !png.length) png = g_mem_clip_png;
  };
  if (headless_mode() || NSThread.isMainThread) grab();
  else dispatch_sync(dispatch_get_main_queue(), grab);
  if (!png || !png.length || png.length > (64u << 20)) return NULL;
  uint32_t n = (uint32_t)png.length;
  uint8_t *buf = (uint8_t *)malloc(n);
  if (!buf) return NULL;
  memcpy(buf, png.bytes, n);
  if (out_len) *out_len = n;
  return buf;
}
bool plat_clipboard_set_png(const uint8_t *png, uint32_t len) {
  NSData *d = (png && len > 0) ? [NSData dataWithBytes:png length:len] : nil;
  void (^put)(void) = ^{
    g_mem_clip_png = d;
    if (!headless_mode()) {
      NSPasteboard *pb = NSPasteboard.generalPasteboard;
      [pb clearContents];
      if (d) [pb setData:d forType:NSPasteboardTypePNG];
    }
  };
  if (headless_mode() || NSThread.isMainThread) put();
  else dispatch_sync(dispatch_get_main_queue(), put);
  return true;
}
#endif
void plat_cmd(uint32_t req_id, uint32_t cmd, uint32_t a, uint32_t b, const char *s, uint32_t len) {
  NSString *payload = str(s ?: "", len);
  uint32_t at = core_win(); // 命令是给哪个窗口的。菜单、对话框要等主循环，那时候当前窗口可能已经换了
  if (cmd == CMD_TITLE) {
    if (!st_spy) {
      if (NSThread.isMainThread) g_win.title = payload;
      else dispatch_async(dispatch_get_main_queue(), ^{ IN_WIN(at); g_win.title = payload; });
    }
    host_emit(EV_REPLY, req_id, 1, "", 0);
    return;
  }
  if (cmd == CMD_CLIP_SET) {
#ifdef KUAW_WITH_EXT
    g_mem_clip_png = nil;
#endif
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
      IN_WIN(at);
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
      IN_WIN(at);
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
  if (cmd == CMD_WS) {
    if (st_spy) host_emit(EV_WS, a, WSEV_CLOSE, "1006\t0\t", 7);
    else kuaw_ws_cmd(a, b, s, len);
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
      IN_WIN(at);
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
      IN_WIN(at);
      char wbuf[96];
      if (a == WIN_OP_GET) {
        int n = mac_format_bounds_ex(wbuf, b != 0);
        host_emit(EV_REPLY, req_id, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
        return;
      }
      if (a == WIN_OP_SET_BOUNDS) {
        NSSize now = g_win ? g_scroll.contentSize : NSMakeSize(960, 640);
        float to[4] = {NAN, NAN, NAN, NAN}; // 没给的那几项传过来是 nan，保持原样
        kuaw_parse_nums(payload.UTF8String, to, 4);
        float fx = to[0], fy = to[1];
        float fw = fmaxf(g_mac_min_w, isfinite(to[2]) ? to[2] : (float)now.width);
        float fh = fmaxf(g_mac_min_h, isfinite(to[3]) ? to[3] : (float)now.height);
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
        mac_win_front();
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
        MacWin *m = mw();
        NSWindow *win = g_win;
        if (win && !headless_mode()) {
          dispatch_async(dispatch_get_main_queue(), ^{
            if (!win.isZoomed) [win zoom:nil];
            mac_sync_traffic_lights(m);
          });
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == WIN_OP_RESTORE) {
        g_logical_max = false;
        MacWin *m = mw();
        NSWindow *win = g_win;
        if (win && !headless_mode()) {
          dispatch_async(dispatch_get_main_queue(), ^{
            if (win.isMiniaturized) [win deminiaturize:nil];
            else if (win.isZoomed) [win zoom:nil];
            mac_sync_traffic_lights(m);
          });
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
        float to[2] = {NAN, NAN};
        if (payload.length) {
          kuaw_parse_nums(payload.UTF8String, to, 2);
          if (isfinite(to[0]) && to[0] >= 24.f && to[0] <= 120.f) mw()->tb_h = to[0];
          if (isfinite(to[1]) && to[1] >= 6.f && to[1] <= 80.f) mw()->tb_x = to[1];
        }
        if (g_win && !st_spy) {
          if (mw()->tb_orig_h <= 0.f) mac_sync_traffic_lights(mw());
          NSSize keep = g_scroll.contentSize;
          if (g_win.toolbar) g_win.toolbar = nil;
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
          g_scroll.automaticallyAdjustsContentInsets = NO;
          g_scroll.contentInsets = NSEdgeInsetsZero;
          NSRect cb = g_scroll.contentView.bounds;
          if (cb.origin.y < 0) {
            cb.origin.y = 0;
            [g_scroll.contentView setBoundsOrigin:cb.origin];
          }
          [g_win setContentSize:keep];
          mac_sync_traffic_lights(mw());
          core_damage_all();
          mac_render();
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      if (a == WIN_OP_FULLSCREEN) {
        bool cur = headless_mode() ? g_logical_full : (g_win && (g_win.styleMask & NSWindowStyleMaskFullScreen) != 0);
        bool want = (b == 2u) ? !cur : (b == 1u);
        g_logical_full = want;
        NSWindow *win = g_win;
        if (win && !headless_mode() && want != cur) {
          dispatch_async(dispatch_get_main_queue(), ^{
            bool now_fs = (win.styleMask & NSWindowStyleMaskFullScreen) != 0;
            if (want != now_fs) [win toggleFullScreen:nil];
          });
        }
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
        g_logical_vis = false;
        g_tray_flags = 0;
        if (g_status_item) {
          [NSStatusBar.systemStatusBar removeStatusItem:g_status_item];
          g_status_item = nil;
        }
        launch_release();
        host_emit(EV_REPLY, req_id, 1, "", 0);
        if (!st_spy && !getenv("KUAW_REPL")) [NSApp terminate:nil];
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
      IN_WIN(at);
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
      IN_WIN(at);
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
      IN_WIN(at);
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
      IN_WIN(at);
      if (a == APP_OP_AUTO) {
        char why[256] = "";
        int r = launch_auto((int)b, why, sizeof why);
        host_emit(EV_REPLY, req_id, (uint32_t)r, why, (uint32_t)strlen(why));
        return;
      }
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
// 原生红绿灯（_NSThemeWidget）垂直居中与水平定位：不挂载假 NSToolbar（保留标准圆角且零安全区偏移），直接调整系统 NSTitlebarContainerView 与三颗原生控制按钮坐标
static void mac_sync_traffic_lights(MacWin *m) {
  if (!m || !m->win || st_spy || m->syncing_tl || m->fs_transition) return;
  NSWindow *win = m->win;
  if ((win.styleMask & NSWindowStyleMaskFullScreen) != 0) return;
  NSButton *bClose = [win standardWindowButton:NSWindowCloseButton];
  NSButton *bMin = [win standardWindowButton:NSWindowMiniaturizeButton];
  NSButton *bZoom = [win standardWindowButton:NSWindowZoomButton];
  if (!bClose) return;
  NSView *tbView = bClose.superview;
  NSView *tbCont = tbView ? tbView.superview : nil;
  NSView *theme = tbCont ? tbCont.superview : nil;
  if (!tbView || !tbCont || tbCont.window != win || (win.contentView && theme != win.contentView.superview)) return;
  m->syncing_tl = true;
  if (m->tb_orig_h <= 0.f) {
    m->tb_orig_h = (float)tbCont.frame.size.height;
    m->tb_orig_x = (float)bClose.frame.origin.x;
    m->tb_orig_y = (float)bClose.frame.origin.y;
    CGFloat rawPitch = bMin ? (bMin.frame.origin.x - bClose.frame.origin.x) : 20.0;
    m->tb_pitch = (rawPitch >= 16.0 && rawPitch <= 32.0) ? (float)rawPitch : 20.f;
  }
  BOOL hideBtns = (m->titlebar == WIN_TITLEBAR_FRAMELESS);
  bClose.hidden = hideBtns;
  if (bMin) bMin.hidden = hideBtns;
  if (bZoom) bZoom.hidden = hideBtns;
  if (hideBtns || m->tb_orig_h <= 0.f) {
    m->syncing_tl = false;
    return;
  }
  tbCont.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
  tbView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  CGFloat barH = (m->titlebar == WIN_TITLEBAR_HIDDEN_INSET) ? MAX(24.0, (CGFloat)m->tb_h) : (CGFloat)m->tb_orig_h;
  CGFloat leftX = (m->titlebar == WIN_TITLEBAR_HIDDEN_INSET) ? MAX(6.0, (CGFloat)m->tb_x) : (CGFloat)m->tb_orig_x;
  CGFloat pitch = m->tb_pitch > 0.f ? (CGFloat)m->tb_pitch : 20.0;
  BOOL changed = NO;
  NSRect cf = tbCont.frame;
  CGFloat wantCy = (theme && !theme.isFlipped) ? (theme.bounds.size.height - barH) : 0.0;
  if (fabs(cf.size.height - barH) > 0.25 || fabs(cf.origin.y - wantCy) > 0.25) {
    cf.size.height = barH;
    cf.origin.y = wantCy;
    tbCont.frame = cf;
    changed = YES;
  }
  NSRect vf = tbCont.bounds;
  if (fabs(tbView.frame.size.height - vf.size.height) > 0.25 || fabs(tbView.frame.size.width - vf.size.width) > 0.25 || fabs(tbView.frame.origin.y - vf.origin.y) > 0.25) {
    tbView.frame = vf;
    changed = YES;
  }
  NSButton *btns[3] = {bClose, bMin, bZoom};
  for (int i = 0; i < 3; i++) {
    NSButton *btn = btns[i];
    if (!btn) continue;
    NSRect f = btn.frame;
    CGFloat wx = round(leftX + pitch * (CGFloat)i);
    CGFloat wy = (m->titlebar == WIN_TITLEBAR_HIDDEN_INSET) ? round((barH - f.size.height) * 0.5) : (CGFloat)m->tb_orig_y;
    if (fabs(f.origin.x - wx) > 0.25 || fabs(f.origin.y - wy) > 0.25) {
      f.origin.x = wx;
      f.origin.y = wy;
      btn.frame = f;
      changed = YES;
    }
  }
  if (changed) [tbView updateTrackingAreas];
  m->syncing_tl = false;
}
// 给当前窗口建系统窗口和里面的视图。at：第几个窗口
static void win_make(uint32_t at, NSString *title, CGFloat w, CGFloat h, bool visible) {
  MacWin *m = mw();
  NSWindow *win = [[KWindow alloc] initWithContentRect:NSMakeRect(200, 200, w, h) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable backing:NSBackingStoreBuffered defer:NO];
  m->win = win;
  win.title = title;
  win.releasedWhenClosed = NO;
  win.tabbingMode = NSWindowTabbingModeDisallowed; // 用户在系统设置里选了“总是用标签页打开”时，系统会把第二个窗口并进第一个，两个的大小都会变
  win.contentMinSize = NSMakeSize(m->min_w, m->min_h);
  win.colorSpace = NSColorSpace.sRGBColorSpace;
  win.depthLimit = NSWindowDepthTwentyfourBitRGB;
  if (visible) [win center];
  else {
    win.alphaValue = 0;
    win.ignoresMouseEvents = YES;
  }
  NSScrollView *s = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, w, h)];
  s.automaticallyAdjustsContentInsets = NO;
  s.contentInsets = NSEdgeInsetsZero;
  s.hasVerticalScroller = YES;
  s.autohidesScrollers = YES;
  s.drawsBackground = NO;
  KView *doc = [[KView alloc] initWithFrame:NSMakeRect(0, 0, w, h)];
  doc.at = at;
  [doc registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
  m->doc = doc;
  s.documentView = doc;
  s.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  m->scroll = s;
  NSView *box = [[NSView alloc] initWithFrame:s.frame]; // 多垫一层，毛玻璃才有地方插到滚动视图后面
  KCanvas *canvas = [[KCanvas alloc] initWithFrame:box.bounds];
  canvas.at = at;
  m->canvas = canvas;
  canvas.wantsLayer = YES;
  canvas.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  canvas.layerContentsPlacement = NSViewLayerContentsPlacementTopLeft; // 拖窗口时新画面到之前，旧画面贴左上角，不拉伸
  [box addSubview:canvas];
  [box addSubview:s];
  s.contentView.postsBoundsChangedNotifications = YES; // 整页滚动：画布不跟着内容走，要重画
  m->scroll_watch = [NSNotificationCenter.defaultCenter addObserverForName:NSViewBoundsDidChangeNotification object:s.contentView queue:nil usingBlock:^(NSNotification *x) {
    IN_WIN(at);
    mac_flush_damage();
  }];
  win.contentView = box;
  [win setContentSize:NSMakeSize(w, h)];
  win.delegate = doc;
  m->clip = [KClip new];
  m->clip.hidden = YES;
  m->edit = [NSTextField textFieldWithString:@""];
  setup_tf(m->edit, doc);
  [m->clip addSubview:m->edit];
  [doc addSubview:m->clip];
}
static void win_front(bool visible) {
  [g_win makeFirstResponder:g_doc];
  if (visible) [g_win makeKeyAndOrderFront:nil];
  else [g_win orderFrontRegardless];
}
void mac_open(const char *title, int w, int h, bool visible) {
  [NSApplication sharedApplication];
  NSApp.activationPolicy = visible ? NSApplicationActivationPolicyRegular : NSApplicationActivationPolicyAccessory;
  NSApp.mainMenu = menu();
  win_make(0, @(title), w, h, visible);
  core_reset();
  core_scale(g_win.backingScaleFactor);
  core_set_reduce_motion(NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion);
  [NSWorkspace.sharedWorkspace.notificationCenter addObserverForName:NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *x) {
    core_set_reduce_motion(NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion);
  }];
  [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationWillResignActiveNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *x) {
    (void)x;
    if (!st_spy && !headless_mode()) host_emit(EV_LIFECYCLE, 0, LIFE_INACTIVE, "inactive", 8);
  }];
  [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationDidBecomeActiveNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *x) {
    (void)x;
    if (!st_spy && !headless_mode()) host_emit(EV_LIFECYCLE, 0, LIFE_ACTIVE, "active", 6);
  }];
#ifdef KUAW_WITH_EXT
  [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationWillTerminateNotification object:nil queue:nil usingBlock:^(NSNotification *x) {
    (void)x;
    if (!st_spy && !headless_mode()) host_emit(EV_LIFECYCLE, 0, LIFE_BACKGROUND, "background", 10);
    kuaw_ext_shutdown();
  }];
#endif
  win_front(visible);
  if (visible) [NSApp activateIgnoringOtherApps:YES];
}
void plat_win_open(uint32_t win) {
  KWin *k = core_win_at(win);
  MacWin *m = calloc(1, sizeof *m);
  *m = (MacWin){MW_START};
  k->plat = m;
  m->min_w = fmaxf(k->min_w, 160.f);
  m->min_h = fmaxf(k->min_h, 100.f);
  bool visible = !headless_mode();
  win_make(win, @(k->title ?: ""), k->want_w > 0 ? k->want_w : 640, k->want_h > 0 ? k->want_h : 480, visible);
  NSWindow *from = g_main_mw.win;
  if (visible && from.isVisible) { // 叠在主窗口右下方一点，不要正好盖住
    NSRect f = from.frame, r = m->win.frame;
    [m->win setFrameOrigin:[m->win constrainFrameRect:NSMakeRect(NSMinX(f) + 40, NSMaxY(f) - 40 - r.size.height, r.size.width, r.size.height) toScreen:from.screen].origin];
  }
  core_scale(m->win.backingScaleFactor);
  win_front(visible);
}
void plat_win_change(uint32_t win) {
  KWin *k = core_win_at(win);
  g_win.title = @(k->title ?: "");
  g_mac_min_w = fmaxf(k->min_w, 160.f);
  g_mac_min_h = fmaxf(k->min_h, 100.f);
  g_win.contentMinSize = NSMakeSize(g_mac_min_w, g_mac_min_h);
  if (k->resize && k->want_w > 0 && k->want_h > 0) [g_win setContentSize:NSMakeSize(MAX(k->want_w, g_mac_min_w), MAX(k->want_h, g_mac_min_h))];
}
void plat_win_close(uint32_t win) {
  KWin *k = core_win_at(win);
  MacWin *m = k->plat;
  if (!m) return;
  [NSNotificationCenter.defaultCenter removeObserver:m->scroll_watch];
  m->win.delegate = nil;
  m->edit.delegate = nil;
  m->secure.delegate = nil;
  ((KView *)m->doc).at = ((KCanvas *)m->canvas).at = KWIN_NONE; // 之后晚到的事件不再认领任何窗口
  [m->win close];
  if (m->idle) {
    CFRunLoopTimerInvalidate(m->idle);
    CFRelease(m->idle);
  }
  for (int i = 0; i < CANVAS_MAX; i++) canvas_drop(m, i);
  if (m->inc_ctx) CGContextRelease(m->inc_ctx);
  free(m->inc_px);
  k->plat = NULL;
  *m = (MacWin){0}; // 先放掉里面的对象，再还内存
  free(m);
}
#define g_bg_rgba (mw()->bg_rgba)
static void match_theme(void) {
  if (g_dark < 0) g_bg_rgba = 0;
  uint32_t top = g_kw->root;
  bool on = top && top < g_cap && g_nodes[top].used;
  uint32_t c = on ? bg_of(&g_nodes[top]) : 0u;
  for (uint32_t k = on ? g_nodes[top].first : 0; k && !(c & 255); k = g_nodes[k].next)
    if (!(g_nodes[k].flags & NF_HIDE)) c = bg_of(&g_nodes[k]);
  if (!(c & 255)) return;
  int dark = (c >> 24) * 3 + (c >> 16 & 255) * 6 + (c >> 8 & 255) < 1280;
  if (dark != g_dark) {
    g_dark = dark;
    g_win.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
    mac_sync_traffic_lights(mw());
  }
  if (!g_glass && c != g_bg_rgba) {
    g_bg_rgba = c;
    g_win.backgroundColor = [NSColor colorWithCGColor:color(c)]; // 开着毛玻璃时窗口要一直透明，深浅由 appearance 带着材质一起变
  }
}

#define g_dmg_stats (mw()->stats)
#define g_last_doc_w (mw()->last_doc_w)
#define g_last_doc_h (mw()->last_doc_h)
#define g_inc_on (mw()->inc_on)
#define g_inc_ctx (mw()->inc_ctx)
#define g_inc_px (mw()->inc_px)
#define g_inc_pw (mw()->inc_pw)
#define g_inc_ph (mw()->inc_ph)
#define g_inc_scale (mw()->inc_scale)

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
  if (!g_glass) fill(ctx, r, 0, core_page_bg(), 0, 0);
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
    if (g_cap) paint(g_inc_ctx, full);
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
    if (g_cap) paint(g_inc_ctx, full);
    return;
  }
  for (uint32_t i = 0; i < dmg->count; i++) {
    NSRect r = NSMakeRect(dmg->rects[i][0], dmg->rects[i][1], dmg->rects[i][2], dmg->rects[i][3]);
    if (NSIsEmptyRect(r)) continue;
    CGContextSaveGState(g_inc_ctx);
    CGContextClipToRect(g_inc_ctx, r);
    mac_clear_bg(g_inc_ctx, r);
    if (g_cap) paint(g_inc_ctx, r);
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
  if (g_cap) paint(ref_ctx, full);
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
  if (g_cap) paint(ctx, full);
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
bool mac_shot_with_tl(const char *path) {
  if (!path || !path[0] || !g_doc || !g_canvas || !g_win) return false;
  mac_flush_damage();
  NSSize cs = g_canvas.bounds.size;
  if (cs.width <= 0 || cs.height <= 0) return false;
  CGFloat scale = MAX(2.0, g_win.backingScaleFactor);
  size_t pw = MAX((size_t)1, (size_t)llround(cs.width * scale)), ph = MAX((size_t)1, (size_t)llround(cs.height * scale));
  uint8_t *px = NULL;
  CGContextRef ctx = mac_make_srgb_ctx(pw, ph, scale, &px);
  if (!ctx) return false;
  uint32_t saved_f = g_field;
  g_field = 0;
  NSRect full = NSMakeRect(0, 0, cs.width, cs.height);
  NSPoint org = canvas_origin();
  mac_clear_bg(ctx, full);
  CGContextSaveGState(ctx);
  CGContextTranslateCTM(ctx, org.x, org.y);
  if (g_cap) paint(ctx, NSOffsetRect(full, -org.x, -org.y));
  CGContextRestoreGState(ctx);
  g_field = saved_f;
  if (mw()->titlebar != WIN_TITLEBAR_FRAMELESS) {
    NSWindowButton btns[3] = {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton};
    for (int i = 0; i < 3; i++) {
      NSButton *btn = [g_win standardWindowButton:btns[i]];
      if (!btn || btn.hidden) continue;
      NSBitmapImageRep *br = [btn bitmapImageRepForCachingDisplayInRect:btn.bounds];
      if (!br) continue;
      [btn cacheDisplayInRect:btn.bounds toBitmapImageRep:br];
      if (!br.CGImage) continue;
      NSRect r = [g_canvas convertRect:btn.bounds fromView:btn];
      CGContextSaveGState(ctx);
      CGContextTranslateCTM(ctx, r.origin.x, NSMaxY(r));
      CGContextScaleCTM(ctx, 1.0, -1.0);
      CGContextDrawImage(ctx, CGRectMake(0, 0, r.size.width, r.size.height), br.CGImage);
      CGContextRestoreGState(ctx);
    }
  }
  CGImageRef img = CGBitmapContextCreateImage(ctx);
  bool ok = false;
  if (img) {
    NSURL *url = [NSURL fileURLWithPath:@(path)];
    CGImageDestinationRef dst = CGImageDestinationCreateWithURL((__bridge CFURLRef)url, CFSTR("public.png"), 1, NULL);
    if (dst) {
      CGImageDestinationAddImage(dst, img, NULL);
      ok = CGImageDestinationFinalize(dst);
      CFRelease(dst);
    }
    CGImageRelease(img);
  }
  CGContextRelease(ctx);
  free(px);
  return ok;
}

static double ms(uint64_t a) { return (kuaw_now() - a) / 1e6; }
static void show_now(void) {
  mac_flush_damage();
  @autoreleasepool {
    [g_win displayIfNeeded];
  }
}
void mac_render(void) {
  if (g_in_mac_render) return;
  g_in_mac_render = true;
  g_measured = 0;
  bool laid = false;
  double lay = 0, draw = 0;
  IN_WIN(core_win());
  EACH_WIN(i) {
    uint64_t t = kuaw_now();
    NSSize v = g_scroll.contentSize;
    if (core_layout(v.width, v.height)) {
      laid = true;
      [g_doc setFrameSize:NSMakeSize(v.width, MAX(v.height, g_nodes[g_kw->root].h))];
    }
    field_sync();
#ifdef KUAW_WITH_EXT
    if (g_marked && g_marked_for != g_surface) { // 组到一半焦点走了：半截拼音作废，不能带到别处去
      g_marked = nil;
      [NSTextInputContext.currentInputContext discardMarkedText];
    }
#endif
    match_theme();
    lay += ms(t);
    t = kuaw_now();
    [(KView *)g_doc stale];
    show_now();
    draw += ms(t);
  }
  g_fi.laid = laid;
  g_fi.measured = g_measured;
  g_fi.layout_ms = lay;
  g_fi.draw_ms = draw;
  g_in_mac_render = false;
  mac_anim_clock();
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
    IN_WIN(core_win());
    EACH_WIN(i) {
      field_sync();
      show_now();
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
  @autoreleasepool {
    if (g_link_timer) CFRunLoopTimerSetNextFireDate(g_link_timer, CFAbsoluteTimeGetCurrent() + .04);
    anim_step();
  }
}
@end
static void on_link_timer(CFRunLoopTimerRef t, void *x) { @autoreleasepool { anim_step(); } }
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
  NSWindow *main = g_main_mw.win; // 时钟跟主窗口的显示器走。主窗口藏起来时由下面的定时器接管
  if ([main respondsToSelector:make]) {
    g_link = ((id (*)(id, SEL, id, SEL))objc_msgSend)(main, make, [KTicker new], @selector(tick:));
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
  @autoreleasepool {
    if (g_main_mw.doc) mac_drain_pending();
    if (c->fn) c->fn(c->ud);
  }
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
  if (NSThread.isMainThread && g_main_mw.doc) {
    if (!core_applying()) mac_drain_pending();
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
    NULL,
  };
  kuaw_ext_set_ui_bridge(&b);
}
#endif
