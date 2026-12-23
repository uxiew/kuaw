// 测试版宿主才有：从标准输入收命令，每条回一行 JSON，由 tests/*.mjs 驱动。只被 app.m 包含。
#include <libproc.h>
#include <mach/mach_time.h>
static BOOL until(BOOL (^c)(void), double s) {
  double e = CFAbsoluteTimeGetCurrent() + s;
  while (!c()) {
    if (CFAbsoluteTimeGetCurrent() > e) return NO;
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, true);
  }
  return YES;
}
static uint64_t tick, maxgap;
static void on_tick(CFRunLoopTimerRef t, void *x) {
  uint64_t n = kuaw_now();
  if (tick) maxgap = MAX(maxgap, n - tick);
  tick = n;
}
static double foot(pid_t p) {
  struct rusage_info_v2 r = {0};
  proc_pid_rusage(p, RUSAGE_INFO_V2, (rusage_info_t *)&r);
  return r.ri_phys_footprint / 1048576.;
}
static double foot_peak(pid_t p) { // 进程启动以来的最高值，由系统记录，比自己隔一会儿取一次准
  struct rusage_info_v4 r = {0};
  proc_pid_rusage(p, RUSAGE_INFO_V4, (rusage_info_t *)&r);
  return r.ri_lifetime_max_phys_footprint / 1048576.;
}
static double rss(pid_t p) {
  struct rusage_info_v2 r = {0};
  proc_pid_rusage(p, RUSAGE_INFO_V2, (rusage_info_t *)&r);
  return r.ri_resident_size / 1048576.;
}
static void dump(uint32_t id, NSMutableArray *a) {
  Node *n = &g_nodes[id];
  if (n->flags & NF_HIDE) return;
  NSString *t = @(n->text ?: "");
  if (n->kind == K_INPUT) [a addObject:[@"⌨" stringByAppendingString:t ?: @"?"]];
  else if (n->text) [a addObject:t ?: @"?"];
  for (uint32_t c = n->first; c; c = g_nodes[c].next) dump(c, a);
}
static NSString *hex(uint32_t c) { return [NSString stringWithFormat:@"%08x", c]; }
static NSDictionary *frame_info(uint64_t t0) {
  return @{@"ok" : @YES, @"js" : @(g_fi.cpu_ns / 1e6), @"bytes" : @(g_fi.bytes), @"ops" : @(g_fi.ops), @"decode" : @(g_fi.decode_ms), @"layout" : @(g_fi.layout_ms), @"draw" : @(g_fi.draw_ms), @"laid" : @(g_fi.laid), @"measured" : @(g_fi.measured), @"total" : @((t_done - t0) / 1e6), @"live" : @(g_live)};
}
static NSDictionary *run(NSString *line) {
  NSRange sp = [line rangeOfString:@" "];
  NSString *c = sp.length ? [line substringToIndex:sp.location] : line, *a = sp.length ? [line substringFromIndex:sp.location + 1] : @"";
  NSArray<NSString *> *w = [a componentsSeparatedByString:@" "];
  uint32_t f = g_frames;
  uint64_t t0 = kuaw_now();
  NSDictionary *OK = @{@"ok" : @YES}, *NO_ = @{@"ok" : @NO};
  BOOL (^framed)(double) = ^(double s) { return until(^{ return (BOOL)(g_frames > f); }, s); };
  if ([c isEqual:@"start"]) { // 从进程创建到第一帧画完
    BOOL ok = until(^{ return (BOOL)(g_frames > 0); }, 20);
    struct proc_bsdinfo i;
    proc_pidinfo(getpid(), PROC_PIDTBSDINFO, 0, &i, sizeof i);
    double e = (clock_gettime_nsec_np(CLOCK_REALTIME) - (kuaw_now() - t_done) - (i.pbi_start_tvsec * 1000000000ull + i.pbi_start_tvusec * 1000ull)) / 1e6;
    return @{@"ok" : @(ok), @"ms" : @(e), @"live" : @(g_live), @"decode" : @(g_fi.decode_ms), @"layout" : @(g_fi.layout_ms), @"draw" : @(g_fi.draw_ms)};
  }
  if ([c isEqual:@"post"] || [c isEqual:@"ask"]) { // post <种类> <节点> <序号> [文字]；ask 会等到下一帧画完
    const char *s = w.count > 3 ? [[w subarrayWithRange:NSMakeRange(3, w.count - 3)] componentsJoinedByString:@" "].UTF8String : "";
    host_emit(w[0].intValue, w.count > 1 ? w[1].intValue : 0, w.count > 2 ? w[2].intValue : 0, s, (uint32_t)strlen(s));
    if ([c isEqual:@"post"]) return OK;
    return framed(5) ? frame_info(t0) : NO_;
  }
  if ([c isEqual:@"click"] || [c isEqual:@"clickasync"]) { // 真的鼠标事件，走命中测试
    uint32_t i = st_find(a.UTF8String, false);
    if (!st_press(i)) return @{@"ok" : @NO, @"why" : @"没有这段文字，或者看不见"};
    if ([c isEqual:@"clickasync"]) return OK;
    return framed(20) ? frame_info(t0) : NO_;
  }
  if ([c isEqual:@"hit"]) { // 这段文字所在的位置，实际点中的是谁
    uint32_t i = st_find(a.UTF8String, false), l;
    float b[4], k[4];
    if (!i || !core_box(i, b, k)) return NO_;
    uint32_t h = core_hit(b[0] + 2, b[1] + 2, &l);
    return @{@"ok" : @YES, @"text" : h && g_nodes[h].text ? @(g_nodes[h].text) : @"", @"self" : @(h == i)};
  }
  if ([c isEqual:@"frame"]) return framed(a.doubleValue) ? frame_info(t0) : NO_;
  if ([c isEqual:@"wait"]) {
    st_pump(a.intValue);
    return @{@"ok" : @YES, @"frames" : @(g_frames - f)};
  }
  if ([c isEqual:@"dump"]) {
    NSMutableArray *t = [NSMutableArray array];
    dump(1, t);
    return @{@"ok" : @YES, @"text" : t, @"live" : @(g_live), @"field" : @(g_field), @"shown" : @(!g_edit.superview.hidden), @"rejects" : @(g_rejects), @"styles" : @(g_nstyle)};
  }
  if ([c isEqual:@"focus"]) {
    uint32_t i = st_kind(K_INPUT);
    if (i) field_enter(i);
    return i ? OK : NO_;
  }
  if ([c isEqual:@"type"] || [c isEqual:@"mark"] || [c isEqual:@"clear"]) {
    if (!g_field && st_kind(K_INPUT)) field_enter(st_kind(K_INPUT));
    if (!g_field) return NO_;
    if ([c isEqual:@"type"]) st_type(a.UTF8String);
    else if ([c isEqual:@"mark"]) [st_editor() setMarkedText:a selectedRange:NSMakeRange(a.length, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
    else st_clear();
    return OK;
  }
  if ([c isEqual:@"field"]) return @{@"ok" : @YES, @"value" : [(st_editor() ? st_editor().string : g_edit.stringValue) copy], @"marked" : @(plat_edit_composing()), @"on" : @(g_field), @"caret" : @(st_editor().selectedRange.location)};
  if ([c isEqual:@"use"]) return @{@"ok" : @YES, @"foot" : @(foot(getpid())), @"peak" : @(foot_peak(getpid())), @"rss" : @(rss(getpid())), @"childFoot" : @(child ? foot(child) : 0), @"live" : @(g_live), @"dropped" : @(ev_dropped)};
  if ([c isEqual:@"node"]) {
    uint32_t i = st_find(a.UTF8String, false);
    if (!i) return NO_;
    Node *n = &g_nodes[i];
    const KStyle *s = style_of(n);
    float tw, th, fw, fh;
    plat_measure(n->text, n->len, font_of(s), s->flags & S_BOLD, 0, &tw, &th);
    plat_measure(n->text, n->len, font_of(s), s->flags & S_BOLD, n->w, &fw, &fh);
    return @{@"ok" : @YES, @"id" : @(i), @"kind" : @(n->kind), @"sid" : @(n->sid), @"x" : @(n->x), @"y" : @(n->y), @"w" : @(n->w), @"h" : @(n->h), @"natural" : @(tw), @"line" : @(th), @"want" : @(fh), @"fg" : hex(s->fg), @"bg" : hex(s->bg), @"parentBg" : hex(style_of(&g_nodes[n->parent])->bg)};
  }
  if ([c isEqual:@"shot"]) return @{@"ok" : @([[snapshot() representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:a atomically:YES])};
  if ([c isEqual:@"size"]) {
    [g_win setContentSize:NSMakeSize(w[0].intValue, w[1].intValue)];
    st_pump(20);
    return OK;
  }
  if ([c isEqual:@"ax"] || [c isEqual:@"axpress"]) {
    int n[3] = {0};
    for (id e in g_doc.accessibilityChildren) {
      NSString *r = [e accessibilityRole];
      n[0] += [r isEqual:NSAccessibilityStaticTextRole];
      n[1] += [r isEqual:NSAccessibilityButtonRole];
      n[2] += [r isEqual:NSAccessibilityTextFieldRole];
      if (![c isEqual:@"axpress"] || ![r isEqual:NSAccessibilityButtonRole] || ![[e accessibilityTitle] isEqual:a]) continue;
      [e accessibilityPerformPress];
      return framed(5) ? OK : NO_;
    }
    return [c isEqual:@"ax"] ? @{@"ok" : @YES, @"text" : @(n[0]), @"button" : @(n[1]), @"input" : @(n[2])} : NO_;
  }
  if ([c isEqual:@"scroll"]) { // scroll <每步像素> <步数>：每 8 ms 一步，边滚边记录每步耗时和白屏行数
    uint32_t l = st_kind(K_VLIST);
    if (!l) return NO_;
    double mx = 0, sum = 0;
    int n = w[1].intValue, worst = 0, steps = 0;
    for (int i = 0; i < n; i++) @autoreleasepool { // 平时每转一圈事件循环都会释放临时对象，这里也要，否则内存虚高
      uint64_t t = kuaw_now();
      core_scroll(l, g_nodes[l].vl->scroll + w[0].floatValue);
      mac_render();
      double d = (kuaw_now() - t) / 1e6;
      mx = MAX(mx, d);
      sum += d;
      int b = core_blank(l);
      worst = MAX(worst, b);
      steps += b > 0;
      st_pump(8);
    }
    st_pump(50);
    VList *v = g_nodes[l].vl;
    return @{@"ok" : @YES, @"avg" : @(sum / n), @"max" : @(mx), @"worstBlank" : @(worst), @"blankSteps" : @(steps), @"steps" : @(n), @"finalBlank" : @(core_blank(l)), @"first" : @(v->first), @"count" : @(v->count), @"total" : @(v->total), @"at" : @(v->scroll)};
  }
  if ([c isEqual:@"gap"]) { // gap <毫秒> [busy]：主线程 8 ms 定时器的最长间隔；busy 时同时改窗口大小，模拟用户在拖窗口
    CFRunLoopTimerRef t = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent(), .008, 0, 0, on_tick, NULL);
    tick = maxgap = 0;
    CFRunLoopAddTimer(CFRunLoopGetMain(), t, kCFRunLoopCommonModes);
    NSSize was = g_win.contentView.frame.size;
    double e = CFAbsoluteTimeGetCurrent() + w[0].doubleValue / 1e3;
    int k = 0;
    while (CFAbsoluteTimeGetCurrent() < e) @autoreleasepool {
      if (w.count > 1) [g_win setContentSize:NSMakeSize(was.width + k % 60 * 4, was.height + k % 40 * 3)], k++;
      st_pump(16);
    }
    CFRunLoopTimerInvalidate(t);
    CFRelease(t);
    [g_win setContentSize:was];
    return @{@"ok" : @YES, @"maxGap" : @(maxgap / 1e6), @"resizes" : @(k)};
  }
  return @{@"ok" : @NO, @"why" : @"不认识的命令"};
}
static void repl(void) {
  NSMutableData *buf = [NSMutableData new];
  NSData *lf = [NSData dataWithBytes:"\n" length:1];
  __block BOOL eof = NO;
  fcntl(0, F_SETFL, O_NONBLOCK);
  BOOL (^line)(void) = ^{
    char t[4096];
    ssize_t r;
    while ((r = read(0, t, sizeof t)) > 0) [buf appendBytes:t length:r];
    if (r == 0) eof = YES;
    return (BOOL)(eof || [buf rangeOfData:lf options:0 range:NSMakeRange(0, buf.length)].length);
  };
  for (;;) {
    double e = CFAbsoluteTimeGetCurrent();
    while (!line()) CFRunLoopRunInMode(kCFRunLoopDefaultMode, CFAbsoluteTimeGetCurrent() - e > .2 ? .01 : .0005, true);
    NSRange nl = [buf rangeOfData:lf options:0 range:NSMakeRange(0, buf.length)];
    if (!nl.length) exit(0);
    @autoreleasepool {
      NSString *s = [[NSString alloc] initWithData:[buf subdataWithRange:NSMakeRange(0, nl.location)] encoding:NSUTF8StringEncoding];
      [buf replaceBytesInRange:NSMakeRange(0, nl.location + 1) withBytes:NULL length:0];
      NSData *j = [NSJSONSerialization dataWithJSONObject:run(s) options:0 error:nil];
      fwrite(j.bytes, 1, j.length, stdout);
      fputc('\n', stdout);
      fflush(stdout);
    }
  }
}
