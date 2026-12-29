// macOS 宿主入口。
//   kuaw [--title 标题] [--size 宽x高]             业务内嵌在程序里（QuickJS-NG）
//   kuaw … --child <程序> [参数…]                 业务在独立子进程：fd 0 收事件，fd 3 交帧，可配 node --inspect
//   kuaw --self-test                              自动验收，结果写进当前目录的 selftest.json 和 selftest*.bmp
// 环境变量 KUAW_HIDDEN=1：窗口照常建、照常画，但看不见、不抢焦点（自动化测试用）
#import "mac.h"
#import <QuartzCore/QuartzCore.h>
#include <crt_externs.h>
#include <fcntl.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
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
#define MAX_FRAME (64u << 20)

typedef struct Q {
  struct Q *next;
  size_t n;
  uint8_t b[];
} Q;
static Q *qh, **qt = &qh;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static CFRunLoopSourceRef src;
static uint64_t t_done;
static pid_t child;
static int evfd = -1, frfd = -1, child_gone;
static dispatch_queue_t evq;
static _Atomic int ev_waiting, ev_dropped;

static void drain(void *x) {
  @autoreleasepool {
    if (!g_main_mw.doc) return; // 窗口还没开好，开好后会主动来取
    bool any = false;
    for (;;) {
      pthread_mutex_lock(&mu);
      Q *q = qh;
      if (q && !(qh = q->next)) qt = &qh;
      pthread_mutex_unlock(&mu);
      if (!q) break;
      mac_apply(q->b, q->n);
      free(q);
      any = true;
    }
    if (any) { // 攒着的几帧一起收完再画一次。被拒收的帧可能已经执行了一半，也要画，否则界面和内核对不上
      mac_render();
      mac_anim_clock();
      t_done = kuaw_now();
    }
    if (child_gone) { // 业务进程没了，窗口留着也是死的
      int st = 0;
      waitpid(child, &st, 0);
#ifdef KUAW_WITH_EXT
      kuaw_ext_shutdown();
#endif
      exit(WIFEXITED(st) ? WEXITSTATUS(st) : 1);
    }
  }
}
#ifdef KUAW_WITH_EXT
void mac_drain_pending(void) { drain(NULL); }
#endif
static void poke(void) {
  CFRunLoopSourceSignal(src);
  CFRunLoopWakeUp(CFRunLoopGetMain());
}
void host_submit(const uint8_t *b, size_t n) {
  Q *q = malloc(sizeof *q + n);
  q->next = NULL;
  q->n = n;
  memcpy(q->b, b, n);
  pthread_mutex_lock(&mu);
  *qt = q;
  qt = &q->next;
  pthread_mutex_unlock(&mu);
  poke();
}
static bool write_all(int fd, const void *p, size_t n) {
  for (ssize_t w; n; p = (const char *)p + w, n -= w)
    if ((w = write(fd, p, n)) <= 0) return false;
  return true;
}
static bool read_all(int fd, void *p, size_t n) {
  for (ssize_t r; n; p = (char *)p + r, n -= r)
    if ((r = read(fd, p, n)) <= 0) return false;
  return true;
}
bool st_spy; // 自检时打开：事件不发给业务，只记下来
uint32_t st_ev[4];
void host_emit(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  if (st_spy) {
    st_ev[0]++;
    st_ev[1] = kind;
    st_ev[2] = node;
    st_ev[3] = seq;
    return;
  }
#ifdef KUAW_BUNDLE
  if (evfd < 0) {
    js_event(kind, node, seq, s, n);
    return;
  }
#endif
  // 写管道放在单独的队列里：对方停在断点上、管道写满时，主线程不能在这里等
  if (evfd < 0) return;
  if (ev_waiting >= 65536) {
    ev_dropped++;
    return;
  }
  uint32_t h[4] = {kind, node, seq, n};
  NSMutableData *d = [NSMutableData dataWithBytes:h length:16];
  [d appendBytes:s length:n];
  ev_waiting++;
  dispatch_async(evq, ^{
    write_all(evfd, d.bytes, d.length);
    ev_waiting--;
  });
}
static void *frames(void *x) {
  uint32_t n;
  while (read_all(frfd, &n, 4)) {
    if (n > MAX_FRAME) {
      fprintf(stderr, "拒收: 一帧 %u 字节，超过上限\n", n);
      break;
    }
    uint8_t *b = malloc(n + 1);
    bool ok = read_all(frfd, b, n);
    if (ok) host_submit(b, n);
    free(b);
    if (!ok) break;
  }
  child_gone = 1;
  poke();
  return NULL;
}
static bool spawn_child(char **argv) {
  int e[2], w[2];
  if (pipe(e) || pipe(w)) return false;
  int hi[2] = {fcntl(e[0], F_DUPFD, 50), fcntl(w[1], F_DUPFD, 50)}; // dup2 的目标号可能和源号撞车，先挪到高位
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, hi[0], 0);
  posix_spawn_file_actions_adddup2(&fa, 2, 1);
  posix_spawn_file_actions_addinherit_np(&fa, 2);
  posix_spawn_file_actions_adddup2(&fa, hi[1], 3);
  posix_spawnattr_t at;
  posix_spawnattr_init(&at);
  posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);
  int r = posix_spawnp(&child, argv[0], &fa, &at, argv, *_NSGetEnviron());
  if (r) {
    fprintf(stderr, "启动子进程失败: %s: %s\n", argv[0], strerror(r));
    return false;
  }
  close(e[0]), close(w[1]), close(hi[0]), close(hi[1]);
  evfd = e[1];
  frfd = w[0];
  fcntl(evfd, F_SETNOSIGPIPE, 1);
  evq = dispatch_queue_create("kuaw.events", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
  pthread_t t;
  pthread_create(&t, NULL, frames, NULL);
  pthread_detach(t);
  return true;
}

// ---------- 自检的手和眼 ----------
static void mac_m12_selftest(void);
static void mac_m13_selftest(void);
#define KUAW_PLAT_M12_SELF_TEST mac_m12_selftest
#define KUAW_PLAT_M13_SELF_TEST mac_m13_selftest
#include "../../tests/selftest.h"
static void mac_m12_selftest(void) {
  st_reset();
  mac_pixdiff_enable(true);
  mac_damage_stats(NULL, true);
  Fb f = {0};
  sc_style(&f, 1, 0, 960, 640, 20, 14, 0xf8fafcffu, SC_INK);
  sc_style(&f, 2, (1u << S_BORDER) | (10u << S_RADIUS), 420, 110, 14, 8, SC_WHITE, SC_INK);
  sc_style(&f, 3, S_BOLD | (6u << S_RADIUS), 108, 28, 8, 0, 0x2563ebffu, SC_WHITE);
  sc_style(&f, 4, S_WRAP, 380, 0, 0, 0, 0, SC_INK);
  sc_style(&f, 5, S_BOLD, 0, 0, 0, 0, 0xfef08affu, 0xb91c1cffu);
  sc_style(&f, 6, 0, 28, 28, 0, 0, 0, 0x059669ffu);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  sc_node(&f, 11, K_BOX, 2, 10, NULL);
  sc_node(&f, 12, K_TEXT, 3, 11, "在线 12");
  sc_node(&f, 13, K_TEXT, 4, 11, "主干网关稳定运行 延迟 3.8ms");
  FB_OP(&f, OP_SPANS, 13, 1, 25, 5, 5 | ((KSPAN_FG | KSPAN_BG | KSPAN_BOLD) << 16));
  FB_OP(&f, OP_CREATE, 14, K_SVG, 6);
  FB_OP(&f, OP_INSERT, 10, 14, 0);
  sc_svg(&f, 14, SVG_STROKE, 24.f, 24.f, 2.f, "M4 12L10 18L20 6");
  sc_node(&f, 15, K_BOX, 2, 10, NULL);
  sc_node(&f, 16, K_TEXT, 3, 15, "同步就绪");
  const char *e = fb_apply(&f);
  st_relayout();
  MacPixDiff pd = {0};
  MacDamageStats ds = {0};
  bool ok = !e && mac_pixdiff_check(&pd) && pd.diff_exact == 0;
  sc_text(&f, 12, "在线 19");
  e = fb_apply(&f);
  st_relayout();
  mac_damage_stats(&ds, false);
  bool partial1 = !ds.last.full && ds.last.count == 1 && (ds.last.bounds[2] * ds.last.bounds[3]) < 960.f * 640.f * 0.04f;
  ok = ok && !e && partial1 && mac_pixdiff_check(&pd) && pd.diff_exact == 0;
  sc_text(&f, 12, "在线 42");
  sc_text(&f, 16, "已刷新");
  e = fb_apply(&f);
  st_relayout();
  mac_damage_stats(&ds, false);
  bool partial2 = !ds.last.full && ds.last.count == 2;
  ok = ok && !e && partial2 && mac_pixdiff_check(&pd) && pd.diff_exact == 0;
  FB_OP(&f, OP_STYLE, 14, 6 | (NF_HIDE << 16));
  e = fb_apply(&f);
  st_relayout();
  ok = ok && !e && mac_pixdiff_check(&pd) && pd.diff_exact == 0;
  mac_pixdiff_enable(false);
  st_check("M12 细粒度脏矩形增量光栅化与全帧零像素误差", ok, "单徽章局部%d 双角不相交%d 像素差异 %u", partial1, partial2, pd.diff_exact);
}
static void mac_m13_selftest(void) {
  st_reset();
  mac_pixdiff_enable(true);
  Fb f = {0};
  sc_style(&f, 1, 0, 960, 640, 20, 12, SC_WHITE, SC_INK);
  sc_style(&f, 2, S_WRAP, 360, 0, 8, 0, SC_WHITE, SC_INK);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  FB_OP(&f, OP_CREATE, 11, K_TEXT, 2 | (NF_SELECT << 16));
  FB_OP(&f, OP_INSERT, 10, 11, 0);
  sc_text(&f, 11, "kuaw CoreText 选区复制 OK");
  const char *e = fb_apply(&f);
  st_relayout();
  uint32_t h0 = plat_text_hit(11, 0.f, 4.f);
  uint32_t h1 = plat_text_hit(11, 320.f, 4.f);
  MacPixDiff pd0 = {0}, pd1 = {0}, pd2 = {0};
  bool ok0 = !e && h0 == 0 && h1 == g_nodes[11].len && mac_pixdiff_check(&pd0) && pd0.diff_exact == 0;
  bool sel_ok = core_select_range(11, 5, 13);
  st_relayout();
  bool ok1 = sel_ok && mac_pixdiff_check(&pd1) && pd1.diff_exact == 0;
  core_clear_selection();
  st_relayout();
  bool ok2 = mac_pixdiff_check(&pd2) && pd2.diff_exact == 0;
  mac_pixdiff_enable(false);
  memset(st_ev, 0, sizeof st_ev);
  const char *dp = "/tmp/kuaw-drop-capture.json";
  bool drop_ok = core_file_drop(DROP_DROP, 28.f, 28.f, dp, (uint32_t)strlen(dp)) && st_ev[0] == 1 && st_ev[1] == EV_DROP && st_ev[2] == 11 && st_ev[3] == DROP_DROP;
  st_check("M13 文本选区增量绘制零像素误差与外部文件拖放", ok0 && ok1 && ok2 && drop_ok, "命中 %u..%u 像素差异 %u/%u/%u 拖放%d", h0, h1, pd0.diff_exact, pd1.diff_exact, pd2.diff_exact, drop_ok);
}
static void st_pump(int ms) {
  double end = CFAbsoluteTimeGetCurrent() + ms / 1e3, left;
  while ((left = end - CFAbsoluteTimeGetCurrent()) > 0) CFRunLoopRunInMode(kCFRunLoopDefaultMode, left, true);
}
static void st_click(float x, float y) {
  NSPoint p = [g_doc convertPoint:NSMakePoint(x, y) toView:nil];
  NSEvent *(^at)(NSEventType) = ^(NSEventType t) { return [NSEvent mouseEventWithType:t location:p modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime windowNumber:g_win.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1]; };
  NSEvent *up = at(NSEventTypeLeftMouseUp);
  uint32_t l, id = core_hit(x, y, &l);
  if (id && g_nodes[id].kind == K_INPUT) [NSApp postEvent:up atStart:NO]; // 系统文本框按下后会一直等"松开"，先把它排进队列
  [g_doc mouseDown:at(NSEventTypeLeftMouseDown)];
  if (!(id && g_nodes[id].kind == K_INPUT)) [g_doc mouseUp:up];
}
static NSTextView *st_editor(void) { return mac_editor(); }
static void st_type(const char *s) { [st_editor() insertText:@(s) replacementRange:NSMakeRange(NSNotFound, 0)]; }
static void st_clear(void) {
  [st_editor() selectAll:nil];
  [st_editor() insertText:@"" replacementRange:st_editor().selectedRange];
}
static void st_compose(const char *s) {
  if (s) [st_editor() setMarkedText:@(s) selectedRange:NSMakeRange(strlen(s), 0) replacementRange:NSMakeRange(NSNotFound, 0)];
  else st_type("你");
}
static bool st_edit_box(float b[4]) {
  if (!mac_edit_visible()) return false;
  NSView *ev = mac_edit_box_view();
  NSRect r = [ev convertRect:ev.bounds toView:g_doc];
  b[0] = r.origin.x, b[1] = r.origin.y, b[2] = r.size.width, b[3] = r.size.height;
  return true;
}
static void st_relayout(void) { mac_render(); }
static void st_scale(float s) {
  core_scale(s ? s : g_win.backingScaleFactor);
  mac_render();
}
static float st_ratio(void) { return g_win.backingScaleFactor; }
static const char *st_draw_error(void) { return NULL; }
static FILE *st_open(const char *name) { return fopen(name, "wb"); }
static NSBitmapImageRep *snapshot(void) {
  NSView *v = g_win.contentView;
  NSBitmapImageRep *b = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
  g_mac_capturing = true;
  [v cacheDisplayInRect:v.bounds toBitmapImageRep:b];
  g_mac_capturing = false;
  return b;
}
static bool st_shot(const char *name, bool own, StLook *look) {
  uint32_t f = g_field;
  NSView *clip = g_edit.superview;
  clip.hidden = own || !f;
  if (own) g_field = 0; // 当作没在编辑：自绘文字会画出来，正好和整窗截图里的系统控件对比
  NSBitmapImageRep *b = snapshot();
  g_field = f;
  clip.hidden = !f;
  NSData *d = [b representationUsingType:NSBitmapImageFileTypeBMP properties:@{}];
  FILE *o = st_open(name);
  if (!o) return false;
  fwrite(d.bytes, 1, d.length, o);
  fclose(o);
  st_look(b.bitmapData, (int)b.bytesPerRow, (int)b.bitsPerPixel / 8, (int)b.pixelsWide, (int)b.pixelsHigh, look);
  return true;
}
static void *st_watchdog(void *x) {
  sleep(90);
  printf("自检 90 秒没跑完，卡在第 %d 项之后\n", st_cnt);
  st_finish("timeout");
  _exit(8);
}
static void self_test(void) {
  NSOperatingSystemVersion v = NSProcessInfo.processInfo.operatingSystemVersion;
  st_out("  \"os\": \"macOS %ld.%ld.%ld\", \"scale\": %s,\n  \"checks\": [", (long)v.majorVersion, (long)v.minorVersion, (long)v.patchVersion, st_num2((float)g_win.backingScaleFactor));
  pthread_t t;
  pthread_create(&t, NULL, st_watchdog, NULL);
  if (ST_UNTIL(g_frames > 0 && g_live > 1, 15000) && !g_draws) {
    st_pump(20);
    if (!g_draws) (void)snapshot(); // 无 WindowServer 离屏会话下显式驱动一次视图树绘制缓存
  }
  exit(st_run());
}
#ifdef KUAW_TEST
#include "../../tests/repl-macos.h"
#endif

static void later(void (*f)(void)) { // 进了事件循环再跑，窗口行为才和平时一样
  NSTimer *t = [NSTimer timerWithTimeInterval:0 repeats:NO block:^(NSTimer *x) { f(); }];
  [NSRunLoop.mainRunLoop addTimer:t forMode:NSDefaultRunLoopMode];
}
#include "launch.h"
int main(int ac, char **av) {
  @autoreleasepool {
    const PackInfo *pk = pack_load();
    const char *title = pk ? pk->title : KUAW_TITLE, *file = NULL;
    int w = pk ? pk->width : KUAW_W, h = pk ? pk->height : KUAW_H, i = 1;
    bool test = false;
    char **kid = NULL;
    for (; i < ac && !kid && strcmp(av[i], "--"); i++) { // -- 后面是给应用的，不能当成我们的参数
      if (!strcmp(av[i], "--self-test")) test = true;
      else if (!strcmp(av[i], "--title") && i + 1 < ac) title = av[++i];
      else if (!strcmp(av[i], "--size") && i + 1 < ac) sscanf(av[++i], "%dx%d", &w, &h);
      else if (!strcmp(av[i], "--child") && i + 1 < ac) kid = av + i + 1;
#ifdef KUAW_TEST
      else if (av[i][0] != '-') file = av[i]; // 只有测试版能直接加载外部脚本
#endif
    }
    signal(SIGPIPE, SIG_IGN);
    if (!kid && !test && !launch_begin(pk ? pk->meta : KUAW_META, ac, av, launch_front)) return 0;
#ifdef KUAW_TEST
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    id<NSObject> repl_act = getenv("KUAW_REPL")
      ? [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityUserInteractive | NSActivityLatencyCritical reason:@"kuaw-repl"]
      : nil;
    (void)repl_act;
#endif
    CFRunLoopSourceContext c = {.perform = drain};
    src = CFRunLoopSourceCreate(NULL, 0, &c);
    CFRunLoopAddSource(CFRunLoopGetMain(), src, kCFRunLoopCommonModes);
    if (kid && !spawn_child(kid)) return 1;
    if (!kid) {
#ifdef KUAW_BUNDLE
      js_start(file);
#else
      (void)file;
      fprintf(stderr, "这个版本不带 JS 引擎，用法: kuaw-host --child <程序> [参数…]\n");
      return 2;
#endif
    }
    // 业务先跑起来再开窗口，两边同时进行；窗口一好就把已经到的帧画出来，不等系统走完应用启动流程（那要再等几十毫秒）
    mac_open(title, w, h, !getenv("KUAW_HIDDEN"));
#ifdef KUAW_WITH_EXT
    if (kid) kuaw_ext_init_all();
#endif
    drain(NULL);
    mac_launch_hooks();
    if (test) later(self_test);
#ifdef KUAW_TEST
    else if (getenv("KUAW_REPL")) later(repl);
#endif
    [NSApp run];
  }
  return 0;
}
