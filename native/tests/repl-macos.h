// 测试版宿主才有：从标准输入收命令，每条回一行 JSON，由 tests/*.mjs 驱动。只被 app.m 包含。
#include <libproc.h>
#include <mach/mach_time.h>
static BOOL until(BOOL (^c)(void), double s) {
  double e = CFAbsoluteTimeGetCurrent() + s;
  while (!c()) {
    if (CFAbsoluteTimeGetCurrent() > e) return NO;
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.004, true);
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
  if (node_gone(n)) return;
  if (n->kind == K_INPUT) {
    if (is_pass_input(n)) {
      uint32_t ml = 0;
      char *m = core_mask_alloc(n->text ?: "", n->len, "\xE2\x80\xA2", &ml);
      NSString *s = [[NSString alloc] initWithBytes:m length:ml encoding:NSUTF8StringEncoding] ?: @"";
      free(m);
      [a addObject:[@"⌨" stringByAppendingString:s]];
    } else {
      NSString *t = @(n->text ?: "");
      [a addObject:[@"⌨" stringByAppendingString:t ?: @"?"]];
    }
  } else if (n->text) {
    NSString *t = @(n->text ?: "");
    [a addObject:t ?: @"?"];
  }
  for (uint32_t c = n->first; c; c = g_nodes[c].next) dump(c, a);
}
static uint32_t find_nth_input(uint32_t id, int *rem) {
  Node *n = &g_nodes[id];
  if (node_gone(n)) return 0;
  if (n->kind == K_INPUT && (*rem)-- == 0) return id;
  for (uint32_t c = n->first; c; c = g_nodes[c].next) {
    uint32_t got = find_nth_input(c, rem);
    if (got) return got;
  }
  return 0;
}
static uint32_t nth_input(int idx) { return g_cap > 1 ? find_nth_input(g_kw->root, &idx) : 0; }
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
  if ([c isEqual:@"rclick"]) { // 右键点击文字所在节点中心（精确优先，退回子串匹配）
    uint32_t i = st_find(a.UTF8String, false) ?: st_find(a.UTF8String, true);
    float b[4], k[4];
    if (!i || !core_box(i, b, k)) return NO_;
    bool sent = core_context(b[0] + fminf(b[2], 20) / 2, b[1] + b[3] / 2);
    return @{@"ok" : @(sent)};
  }
  if ([c isEqual:@"rclickxy"]) {
    bool sent = core_context(w[0].floatValue, w[1].floatValue);
    return @{@"ok" : @(sent)};
  }
  if ([c isEqual:@"move"] || [c isEqual:@"hover"]) {
    float x, y;
    if ([c isEqual:@"hover"]) {
      uint32_t i = st_find(a.UTF8String, false);
      float b[4], k[4];
      if (!i || !core_box(i, b, k)) return NO_;
      x = b[0] + fminf(b[2], 20) / 2;
      y = b[1] + b[3] / 2;
    } else {
      x = w[0].floatValue;
      y = w[1].floatValue;
    }
    bool nl = false;
    bool dirty = core_pointer_move(x, y, &nl);
    if (dirty || nl) mac_render();
    return @{@"ok" : @YES, @"cursor" : @(core_cursor(x, y)), @"hot" : @(g_hot_leaf)};
  }
  if ([c isEqual:@"leave"]) {
    core_pointer_leave();
    mac_render();
    return OK;
  }
  if ([c isEqual:@"mousedown"] || [c isEqual:@"mouseup"]) { // 分开发，中间才能截图、按 Esc
    uint32_t id = 0;
    bool nl = false, down = [c isEqual:@"mousedown"];
    int act = down ? core_pointer_down(w[0].floatValue, w[1].floatValue, &id, &nl) : 0;
    if (!down) core_pointer_up(w[0].floatValue, w[1].floatValue);
    mac_render();
    return @{@"ok" : @YES, @"act" : @(act), @"id" : @(id)};
  }
  if ([c isEqual:@"drag"]) { // drag <x0> <y0> <x1> <y1> [steps]
    float x0 = w[0].floatValue, y0 = w[1].floatValue, x1 = w[2].floatValue, y1 = w[3].floatValue;
    int steps = w.count > 4 ? MAX(1, w[4].intValue) : 8;
    uint32_t id = 0;
    bool nl = false;
    int act = core_pointer_down(x0, y0, &id, &nl);
    mac_render();
    for (int i = 1; i <= steps; i++) {
      float t = (float)i / steps;
      core_pointer_move(x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, &nl);
      mac_render();
    }
    core_pointer_up(x1, y1);
    mac_render();
    return @{@"ok" : @YES, @"act" : @(act), @"id" : @(id)};
  }
  if ([c isEqual:@"wheel"]) { // wheel <x> <y> <dy>
    bool moved = core_wheel(w[0].floatValue, w[1].floatValue, w[2].floatValue);
    if (moved) mac_render();
    return @{@"ok" : @(moved)};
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
  if ([c isEqual:@"anim"]) {
    bool run_ = false, vs = false;
    double tot = 0, mx = 0;
    uint32_t steps = mac_anim_steps(&run_, &vs, &tot, &mx);
    NSMutableArray *t = [NSMutableArray array];
    for (uint32_t i = 1; i < g_cap; i++)
      if (g_nodes[i].used && g_nodes[i].anim) [t addObject:@{@"id" : @(i), @"active" : @((bool)g_nodes[i].anim->active), @"opacity" : @(alpha_of(&g_nodes[i])), @"inert" : @((bool)g_nodes[i].anim->inert)}];
    return @{@"ok" : @YES, @"animating" : @(core_animating()), @"steps" : @(steps), @"totalMs" : @(tot), @"maxMs" : @(mx), @"clock" : @(run_), @"vsync" : @(vs), @"glass" : @(mac_glass()), @"draws" : @(g_draws), @"items" : t};
  }
  if ([c isEqual:@"dump"]) {
    NSMutableArray *t = [NSMutableArray array];
    dump(g_kw->root, t);
    return @{@"ok" : @YES, @"text" : t, @"live" : @(g_live), @"field" : @(g_field), @"shown" : @(mac_edit_visible()), @"rejects" : @(g_rejects), @"styles" : @(g_nstyle)};
  }
  if ([c isEqual:@"focus"]) {
    uint32_t i = a.length ? nth_input(a.intValue) : st_kind(K_INPUT);
    if (i) field_enter(i);
    mac_render();
    return i ? OK : NO_;
  }
  if ([c isEqual:@"blur"]) {
    field_leave(true);
    mac_render();
    return OK;
  }
  if ([c isEqual:@"type"] || [c isEqual:@"newline"] || [c isEqual:@"mark"] || [c isEqual:@"clear"]) {
    if (g_surface && !g_field && ([c isEqual:@"type"] || [c isEqual:@"mark"])) { // 自绘表面拿着焦点：从系统输入法的入口进，分别是上屏和正在组词
      id<NSTextInputClient> v = (id<NSTextInputClient>)g_doc;
      if ([c isEqual:@"type"]) [v insertText:a replacementRange:NSMakeRange(NSNotFound, 0)];
      else [v setMarkedText:a selectedRange:NSMakeRange(a.length, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
      mac_render();
      return OK;
    }
    if (!g_field && st_kind(K_INPUT)) field_enter(st_kind(K_INPUT));
    if (!g_field) return NO_;
    if ([c isEqual:@"type"]) st_type(a.UTF8String);
    else if ([c isEqual:@"newline"]) [st_editor() doCommandBySelector:@selector(insertNewline:)];
    else if ([c isEqual:@"mark"]) [st_editor() setMarkedText:a selectedRange:NSMakeRange(a.length, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
    else st_clear();
    mac_render();
    return OK;
  }
  if ([c isEqual:@"field"]) {
    uint32_t n = 0;
    char *raw = g_field ? plat_edit_get(&n) : strdup("");
    NSString *val = @(raw ?: "");
    free(raw);
    Node *fn = g_field ? &g_nodes[g_field] : NULL;
    return @{
      @"ok" : @YES,
      @"value" : val,
      @"hint" : fn && fn->hint ? @(fn->hint) : @"",
      @"pass" : @(fn ? is_pass_input(fn) : false),
      @"multi" : @(fn ? is_multi_input(fn) : false),
      @"marked" : @(plat_edit_composing()),
      @"on" : @(g_field),
      @"caret" : @(st_editor() ? st_editor().selectedRange.location : 0)
    };
  }
  if ([c isEqual:@"use"]) return @{@"ok" : @YES, @"foot" : @(foot(getpid())), @"peak" : @(foot_peak(getpid())), @"rss" : @(rss(getpid())), @"childFoot" : @(child ? foot(child) : 0), @"live" : @(g_live), @"dropped" : @(ev_dropped)};
  if ([c isEqual:@"node"] || [c isEqual:@"spans"]) {
    bool fuzzy = [c isEqual:@"spans"];
    uint32_t i = st_find(a.UTF8String, false);
    if (!i && fuzzy && a.length) i = st_find(a.UTF8String, true);
    if (!i) return NO_;
    Node *n = &g_nodes[i];
    const KStyle *s = style_of(n);
    float tw, th, fw, fh, b[4] = {0}, cl[4] = {0};
    plat_measure_node(n, 0, &tw, &th);
    plat_measure_node(n, n->w, &fw, &fh);
    core_rest_box(i, b, cl);
    return @{
      @"ok" : @YES, @"id" : @(i), @"kind" : @(n->kind), @"sid" : @(n->sid), @"hsid" : @(n->hsid), @"hot" : @(n->hot),
      @"x" : @(n->x), @"y" : @(n->y), @"w" : @(n->w), @"h" : @(n->h), @"bx" : @(b[0]), @"by" : @(b[1]),
      @"natural" : @(tw), @"line" : @(th), @"want" : @(fh),
      @"text" : n->text ? @(n->text) : @"",
      @"fg" : hex(s->fg), @"bg" : hex(s->bg), @"parentBg" : hex(style_of(&g_nodes[n->parent])->bg)
    };
  }
  if ([c isEqual:@"kindbox"]) { // kindbox <kind> [index]：查容器（ScrollView / Split / Input）的布局、滚动与滚动条状态
    int want = w[0].intValue, idx = w.count > 1 ? w[1].intValue : 0, seen = 0;
    for (uint32_t i = 1; i < g_cap; i++) {
      if (!st_live(i) || g_nodes[i].kind != want || (g_nodes[i].flags & NF_HIDE)) continue;
      if (seen++ != idx) continue;
      Node *n = &g_nodes[i];
      float b[4] = {0}, cl[4] = {0}, th[4] = {0}, all = 0, vh = 0, sc = 0;
      bool act = false;
      core_rest_box(i, b, cl);
      bool bar = core_bar_geom(i, &all, &vh, &sc, th, &act);
      return @{
        @"ok" : @YES, @"id" : @(i), @"x" : @(b[0]), @"y" : @(b[1]), @"w" : @(b[2]), @"h" : @(b[3]),
        @"scroll" : @(core_scroll_pos(i)), @"contentH" : @(n->sc ? n->sc->content_h : all),
        @"split" : @(n->sp ? n->sp->actual : 0), @"bar" : @(bar),
        @"tx" : @(th[0]), @"ty" : @(th[1] + (b[1] - n->y)), @"tw" : @(th[2]), @"th" : @(th[3]),
        @"hint" : n->hint ? @(n->hint) : @""
      };
    }
    return NO_;
  }
  if ([c isEqual:@"mockmenu"]) {
    mac_mock_menu(a.length ? a.UTF8String : NULL);
    return OK;
  }
  if ([c isEqual:@"mockdialog"]) {
    mac_mock_dialog(a.length ? a.UTF8String : NULL);
    return OK;
  }
  if ([c isEqual:@"lastmenu"]) return @{@"ok" : @YES, @"menu" : @(mac_last_menu())};
  if ([c isEqual:@"clip"]) return @{@"ok" : @YES, @"text" : @(mac_clip_peek())};
  if ([c isEqual:@"key"]) {
    uint32_t mods = 0;
    const char *p = a.UTF8String ?: "";
    while (*p == ' ') p++;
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
    char kname[32] = {0};
    snprintf(kname, sizeof kname, "%s", p);
    if (kname[0] >= 'A' && kname[0] <= 'Z' && kname[1] == 0) kname[0] = (char)(kname[0] - 'A' + 'a');
    bool handled = core_key(kname, mods);
    mac_render();
    st_pump(25);
    return @{@"ok" : @YES, @"handled" : @(handled), @"field" : @(g_field)};
  }
  if ([c isEqual:@"sel"]) {
    if ([a isEqual:@"clear"]) {
      core_clear_selection();
      mac_render();
      return OK;
    }
    uint32_t sl = 0, sid = 0, lo = 0, hi = 0;
    const char *st = core_selected_text(&sl, &sid);
    if (sid) core_selection_range(sid, &lo, &hi);
    NSString *sval = [[NSString alloc] initWithBytes:st length:sl encoding:NSUTF8StringEncoding] ?: @"";
    return @{@"ok" : @YES, @"id" : @(sid), @"lo" : @(lo), @"hi" : @(hi), @"text" : sval};
  }
  if ([c isEqual:@"multiclick"] || [c isEqual:@"shiftclick"]) {
    bool sh = [c isEqual:@"shiftclick"];
    int cnt = sh ? 1 : MAX(1, w[0].intValue);
    float x = w[sh ? 0 : 1].floatValue, y = w[sh ? 1 : 2].floatValue;
    uint32_t id = 0;
    bool nl = false;
    if (sh) core_set_mods(KMOD_SHIFT);
    for (int i = 0; i < cnt; i++) {
      int act = core_pointer_down(x, y, &id, &nl);
      if (act == DOWN_INPUT && id) field_enter(id);
      mac_render();
      core_pointer_up(x, y);
      mac_render();
    }
    if (sh) core_set_mods(0);
    st_pump(15);
    return @{@"ok" : @YES, @"id" : @(id)};
  }
  if ([c isEqual:@"dropfiles"]) {
    if (w.count < 3) return NO_;
    NSString *w0 = w[0];
    uint32_t ph = [w0 isEqual:@"over"] ? DROP_OVER : [w0 isEqual:@"leave"] ? DROP_LEAVE : [w0 isEqual:@"drop"] ? DROP_DROP : (uint32_t)w0.intValue;
    float x = w[1].floatValue, y = w[2].floatValue;
    NSString *raw = w.count > 3 ? [[w subarrayWithRange:NSMakeRange(3, w.count - 3)] componentsJoinedByString:@" "] : @"";
    NSString *unesc = [raw stringByReplacingOccurrencesOfString:@"\\n" withString:@"\n"];
    const char *u = unesc.UTF8String ?: "";
    uint32_t target = core_file_drop(ph, x, y, u, (uint32_t)strlen(u));
    st_pump(35);
    mac_render();
    return @{@"ok" : @(target != 0), @"target" : @(target), @"frames" : @(g_frames - f)};
  }
  if ([c isEqual:@"trayinfo"]) {
    uint32_t fl = mac_tray_flags();
    return @{
      @"ok" : @YES,
      @"enabled" : @((fl & TRAY_ENABLE) != 0),
      @"closeToTray" : @((fl & (TRAY_ENABLE | TRAY_CLOSE_HIDE)) == (TRAY_ENABLE | TRAY_CLOSE_HIDE)),
      @"hotkeys" : @(mac_global_key_count()),
      @"menu" : @(mac_tray_spec())
    };
  }
  if ([c isEqual:@"trayclick"]) {
    BOOL ok = mac_sim_tray_click(a.length ? a.UTF8String : NULL);
    st_pump(35);
    return @{@"ok" : @(ok), @"visible" : @(mac_win_logical_visible())};
  }
  if ([c isEqual:@"win"]) { // win [编号]：切到第几个窗口，之后的命令都对着它。和无头宿主的同名命令回一样的东西
    bool ok = !a.length || core_win_use((uint32_t)a.intValue);
    NSSize z = g_scroll.contentSize;
    return @{@"ok" : @(ok), @"win" : @(core_win()), @"count" : @(g_win_n), @"root" : @(g_kw->root), @"w" : @(z.width), @"h" : @(z.height), @"scale" : @(g_kw->scale), @"title" : g_win.title ?: @"",
             @"system" : @(g_win != nil && g_win.windowNumber > 0), @"views" : @(g_doc.subviews.count)}; // views：输入框的外壳 1 个，加上 WebView
  }
  if ([c isEqual:@"winfocus"]) {
    core_win_active(core_win());
    st_pump(15);
    return OK;
  }
  if ([c isEqual:@"tree"]) return @{@"ok" : @YES, @"live" : @(g_live)};
  if ([c isEqual:@"winclose"] && core_win()) { // 走系统的关闭流程：窗口代理会拦下来转告业务
    [g_win performClose:nil];
    st_pump(35);
    return @{@"ok" : @YES, @"count" : @(g_win_n)};
  }
  if ([c isEqual:@"winclose"]) {
    BOOL intercepted = mac_sim_win_close();
    st_pump(35);
    return @{@"ok" : @YES, @"intercepted" : @(intercepted), @"visible" : @(mac_win_logical_visible())};
  }
  if ([c isEqual:@"globalkey"]) {
    uint32_t hit = mac_sim_global_key(a.UTF8String);
    if (hit) st_pump(35);
    return hit ? @{@"ok" : @YES, @"id" : @(hit), @"visible" : @(mac_win_logical_visible())} : NO_;
  }
  if ([c isEqual:@"svginfo"]) { // svginfo [index]：查询第 N 个可见 K_SVG 节点的编译后命令数与尺寸
    int want = a.length ? a.intValue : 0, seen = 0;
    for (uint32_t i = 1; i < g_cap; i++) {
      float b[4], cl[4];
      if (!st_live(i) || g_nodes[i].kind != K_SVG || !core_rest_box(i, b, cl)) continue;
      if (seen++ != want) continue;
      Svg *sv = g_nodes[i].svg;
      return @{@"ok" : @YES, @"id" : @(i), @"w" : @(b[2]), @"h" : @(b[3]), @"cmds" : @(sv ? sv->ncmd : 0), @"mode" : @(sv ? sv->mode : 0), @"fg" : hex(style_of(&g_nodes[i])->fg)};
    }
    return NO_;
  }
  if ([c isEqual:@"damage"]) {
    MacDamageStats st;
    mac_damage_stats(&st, [a isEqual:@"reset"]);
    NSSize ds = g_doc ? g_doc.bounds.size : NSMakeSize(0, 0);
    double vp = ds.width * ds.height, area = 0.0;
    NSMutableArray *rs = [NSMutableArray array];
    for (uint32_t i = 0; i < st.last.count; i++) {
      area += (double)st.last.rects[i][2] * st.last.rects[i][3];
      [rs addObject:@[@(st.last.rects[i][0]), @(st.last.rects[i][1]), @(st.last.rects[i][2]), @(st.last.rects[i][3])]];
    }
    double ratio = vp > 0.0 ? area / vp : 0.0;
    double saved = st.vp_sum > 0.0 ? MAX(0.0, 1.0 - st.area_sum / st.vp_sum) : 0.0;
    return @{
      @"ok" : @YES,
      @"full" : @(st.last.full),
      @"count" : @(st.last.count),
      @"area" : @(area),
      @"vpArea" : @(vp),
      @"ratio" : @(ratio),
      @"batches" : @(st.batches),
      @"fullBatches" : @(st.full_batches),
      @"savedRatio" : @(saved),
      @"bounds" : @[@(st.last.bounds[0]), @(st.last.bounds[1]), @(st.last.bounds[2]), @(st.last.bounds[3])],
      @"rects" : rs
    };
  }
  if ([c isEqual:@"pixdiff"]) {
    if ([a isEqual:@"on"]) { mac_pixdiff_enable(true); return OK; }
    if ([a isEqual:@"off"]) { mac_pixdiff_enable(false); return OK; }
    MacPixDiff pd;
    if (!mac_pixdiff_check(&pd)) return NO_;
    return @{
      @"ok" : @YES,
      @"pw" : @(pd.pw),
      @"ph" : @(pd.ph),
      @"scale" : @(pd.scale),
      @"diffExact" : @(pd.diff_exact),
      @"diffOver1" : @(pd.diff_over1),
      @"maxDiff" : @(pd.max_diff),
      @"canvasOver1" : @(pd.canvas_over1),
      @"firstX" : @(pd.first_x),
      @"firstY" : @(pd.first_y)
    };
  }
  if ([c isEqual:@"golden"]) { // golden <x> <y> <w> <h> [corrupt_dx]
    if (w.count < 4) return NO_;
    MacGoldenRegion gr;
    int cdx = w.count > 4 ? w[4].intValue : 0;
    if (!mac_golden_region(w[0].floatValue, w[1].floatValue, w[2].floatValue, w[3].floatValue, cdx, &gr)) return NO_;
    return @{
      @"ok" : @YES,
      @"meanR" : @(gr.mean_r),
      @"meanG" : @(gr.mean_g),
      @"meanB" : @(gr.mean_b),
      @"meanA" : @(gr.mean_a),
      @"inkRatio" : @(gr.ink_ratio),
      @"edgeEnergy" : @(gr.edge_energy),
      @"widthPx" : @(gr.width_px),
      @"heightPx" : @(gr.height_px),
      @"fnv1a" : [NSString stringWithFormat:@"%08x", gr.fnv1a]
    };
  }
  if ([c isEqual:@"shot"]) return @{@"ok" : @([[snapshot() representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:a atomically:YES])};
  if ([c isEqual:@"shottl"]) return @{@"ok" : @(mac_shot_with_tl(a.UTF8String))};
  if ([c isEqual:@"tlinfo"]) { // 读取原生红绿灯几何坐标、NSScrollView 安全区 inset 与顶栏命中透传状态
    MacWin *m = mw();
    NSButton *bClose = [g_win standardWindowButton:NSWindowCloseButton];
    NSButton *bMin = [g_win standardWindowButton:NSWindowMiniaturizeButton];
    NSButton *bZoom = [g_win standardWindowButton:NSWindowZoomButton];
    NSView *cv = m->canvas;
    if (!bClose || !cv) return NO_;
    NSPoint org = [cv convertPoint:NSZeroPoint fromView:g_doc];
    NSRect rc = [cv convertRect:bClose.bounds fromView:bClose];
    NSRect rm = bMin ? [cv convertRect:bMin.bounds fromView:bMin] : NSZeroRect;
    NSRect rz = bZoom ? [cv convertRect:bZoom.bounds fromView:bZoom] : NSZeroRect;
    NSView *root = g_win.contentView.superview;
    NSPoint pCloseWin = [cv convertPoint:NSMakePoint(NSMidX(rc), NSMidY(rc)) toView:nil];
    NSPoint pBarWin = [cv convertPoint:NSMakePoint(NSMaxX(rz) + 24.0, NSMidY(rc)) toView:nil];
    NSView *hit0 = root ? [root hitTest:pCloseWin] : nil;
    NSView *hit1 = root ? [root hitTest:pBarWin] : nil;
    BOOL hitClose = (hit0 == bClose || (hit0 && [hit0 isDescendantOf:bClose]));
    BOOL hitPass = (hit1 == g_doc || (hit1 && [hit1 isDescendantOf:g_doc]));
    return @{
      @"ok" : @YES,
      @"titlebar" : @(m->titlebar),
      @"tbHeight" : @(m->tb_h),
      @"tbX" : @(m->tb_x),
      @"hasToolbar" : @(g_win.toolbar ? YES : NO),
      @"insetTop" : @(g_scroll.contentInsets.top),
      @"clipOriginY" : @(g_scroll.contentView.bounds.origin.y),
      @"originX" : @(org.x),
      @"originY" : @(org.y),
      @"closeX" : @(rc.origin.x),
      @"closeY" : @(rc.origin.y),
      @"closeW" : @(rc.size.width),
      @"closeH" : @(rc.size.height),
      @"minX" : @(rm.origin.x),
      @"zoomX" : @(rz.origin.x),
      @"zoomMaxX" : @(NSMaxX(rz)),
      @"centerY" : @(NSMidY(rc)),
      @"hidden" : @(bClose.hidden),
      @"hitClose" : @(hitClose),
      @"hitPassThrough" : @(hitPass)
    };
  }
  if ([c isEqual:@"colorhits"]) { // colorhits <x> <y> <w> <h> <rrggbb> [容差]：窗口截图的这块区域里，有多少物理像素是这个颜色
    if (w.count < 5) return NO_;
    NSBitmapImageRep *b = snapshot();
    size_t pw = (size_t)b.pixelsWide, ph = (size_t)b.pixelsHigh;
    uint8_t *px = calloc(pw * ph, 4);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB); // 截图带的是显示器的色彩空间，先统一画进 sRGB，不然同一个颜色在不同屏幕上数值不同
    CGContextRef g = CGBitmapContextCreate(px, pw, ph, 8, pw * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGContextDrawImage(g, CGRectMake(0, 0, pw, ph), b.CGImage);
    double k = pw / g_win.contentView.bounds.size.width;
    size_t x0 = MIN(pw, (size_t)MAX(0, w[0].doubleValue * k)), y0 = MIN(ph, (size_t)MAX(0, w[1].doubleValue * k));
    size_t x1 = MIN(pw, (size_t)MAX(0, (w[0].doubleValue + w[2].doubleValue) * k)), y1 = MIN(ph, (size_t)MAX(0, (w[1].doubleValue + w[3].doubleValue) * k));
    uint32_t want = (uint32_t)strtoul(w[4].UTF8String, NULL, 16);
    int tol = w.count > 5 ? w[5].intValue : 24;
    size_t hits = 0, total = 0;
    for (size_t y = y0; y < y1; y++)
      for (size_t x = x0; x < x1; x++, total++) {
        const uint8_t *q = px + (y * pw + x) * 4;
        hits += abs(q[0] - (int)(want >> 16 & 255)) <= tol && abs(q[1] - (int)(want >> 8 & 255)) <= tol && abs(q[2] - (int)(want & 255)) <= tol;
      }
    CGContextRelease(g);
    CGColorSpaceRelease(cs);
    free(px);
    return @{@"ok" : @YES, @"hits" : @(hits), @"total" : @(total)};
  }
  if ([c isEqual:@"size"]) {
    [g_win setContentSize:NSMakeSize(w[0].intValue, w[1].intValue)];
    st_pump(20);
    return OK;
  }
  if ([c isEqual:@"ax"] || [c isEqual:@"axpress"]) {
    int n[5] = {0};
    for (id e in g_doc.accessibilityChildren) {
      NSString *r = [e accessibilityRole];
      n[0] += [r isEqual:NSAccessibilityStaticTextRole];
      n[1] += [r isEqual:NSAccessibilityButtonRole];
      n[2] += [r isEqual:NSAccessibilityTextFieldRole] || [r isEqual:NSAccessibilityTextAreaRole];
      n[3] += [r isEqual:NSAccessibilityImageRole];
      n[4] += [r isEqual:NSAccessibilitySplitterRole];
      if (![c isEqual:@"axpress"]) continue;
      NSString *lbl = [e respondsToSelector:@selector(accessibilityTitle)] ? [e accessibilityTitle] : nil;
      if (!lbl.length && [e respondsToSelector:@selector(accessibilityLabel)]) lbl = [e accessibilityLabel];
      if (![lbl isEqual:a]) continue;
      [e accessibilityPerformPress];
      mac_render();
      return ([r isEqual:NSAccessibilityTextFieldRole] || [r isEqual:NSAccessibilityTextAreaRole] || framed(5)) ? OK : NO_;
    }
    return [c isEqual:@"ax"] ? @{@"ok" : @YES, @"text" : @(n[0]), @"button" : @(n[1]), @"input" : @(n[2]), @"image" : @(n[3]), @"splitter" : @(n[4])} : NO_;
  }
  if ([c isEqual:@"axtree"]) {
    static NSString *const names[] = {@"auto", @"none", @"text", @"button", @"input", @"image", @"splitter"};
    AxItem *items = NULL;
    uint32_t count = core_ax_collect(&items);
    NSMutableArray *arr = [NSMutableArray arrayWithCapacity:count];
    for (uint32_t k = 0; k < count; k++) {
      const AxItem *it = &items[k];
      [arr addObject:@{
        @"id" : @(it->id),
        @"role" : it->role < AX_MAX ? names[it->role] : @"text",
        @"label" : @(it->label ?: ""),
        @"value" : @(it->value ?: ""),
        @"hint" : @(it->hint ?: ""),
        @"focused" : @(it->focused),
        @"pass" : @(it->pass),
        @"multi" : @(it->multi),
        @"x" : @(it->x),
        @"y" : @(it->y),
        @"w" : @(it->w),
        @"h" : @(it->h)
      }];
    }
    core_ax_free(items, count);
    return @{@"ok" : @YES, @"count" : @(count), @"items" : arr};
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
    id<NSObject> act = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInteractive | NSActivityLatencyCritical reason:@"kuaw-repl-gap"];
    st_pump(24);
    CFRunLoopTimerRef t = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent(), .008, 0, 0, on_tick, NULL);
    CFRunLoopTimerSetTolerance(t, 0);
    tick = maxgap = 0;
    CFRunLoopAddTimer(CFRunLoopGetMain(), t, kCFRunLoopCommonModes);
    NSSize was = g_win.contentView.frame.size;
    double e = CFAbsoluteTimeGetCurrent() + w[0].doubleValue / 1e3;
    double next_rz = CFAbsoluteTimeGetCurrent();
    int k = 0;
    while (CFAbsoluteTimeGetCurrent() < e) @autoreleasepool {
      double now_t = CFAbsoluteTimeGetCurrent();
      if (w.count > 1 && now_t >= next_rz) {
        int sx = k % 60, sy = k % 40;
        if (sx > 30) sx = 60 - sx;
        if (sy > 20) sy = 40 - sy;
        on_tick(t, NULL);
        [g_win setContentSize:NSMakeSize(was.width + sx * 4, was.height + sy * 3)];
        on_tick(t, NULL);
        k++;
        next_rz = now_t + (1.0 / 60.0);
      }
      CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.002, true);
      on_tick(t, NULL);
    }
    CFRunLoopTimerInvalidate(t);
    CFRelease(t);
    [g_win setContentSize:was];
    if (act) [NSProcessInfo.processInfo endActivity:act];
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
    if (!nl.length) {
#ifdef KUAW_WITH_EXT
      kuaw_ext_shutdown();
#endif
      exit(0);
    }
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
