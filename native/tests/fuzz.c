// 往微内核里灌改坏的帧：只许拒收，不许崩。用法：fuzz <帧数> [种子]
#include "stubs.h"
#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
#endif
static uint32_t seed = 1;
static uint32_t rnd(uint32_t n) {
  seed ^= seed << 13;
  seed ^= seed >> 17;
  seed ^= seed << 5;
  return seed % n;
}
static const uint32_t odd[] = {0, 1, 2, 255, 256, 0xffff, 0x10000, 0x10001, 0x2ffff, 1u << 20, 1u << 31, 0x7fc00000, 0x7f800000, 0xffffffff};
static bool evil(void) { return !rnd(60); } // 约每 60 个参数塞一个离谱值
static uint32_t v(uint32_t good) { return evil() ? odd[rnd(14)] : good; }
static uint32_t F(float f) { return sc_f(f); }
static uint32_t live(int kind) {
  for (int t = 0; t < 40; t++) {
    uint32_t i = 1 + rnd(g_cap < 300 ? g_cap - 1 : 299);
    if (g_nodes[i].used && (kind < 0 || g_nodes[i].kind == kind)) return i;
  }
  return 1;
}
static uint32_t fresh(uint32_t span) {
  for (int t = 0; t < 40; t++) {
    uint32_t i = 2 + rnd(280);
    bool ok = true;
    for (uint32_t k = 0; k < span; k++) ok &= i + k >= g_cap || !g_nodes[i + k].used;
    if (ok) return i;
  }
  return 300 + rnd(50);
}
static uint32_t far_sid[16];
static uint32_t sid(void) { return rnd(4) ? rnd(8) : far_sid[rnd(16)]; }
static uint32_t new_sid(void) { return rnd(4) ? rnd(8) : (far_sid[rnd(16)] = rnd(rnd(8) ? 3000 : 65536)); }
static uint32_t bp_id[16], bp_n[16]; // 记住 16 个蓝图：编号大多很小，四分之一落在 256 以上，偶尔到 65535
static uint32_t new_bp(uint32_t k) { return bp_id[k] = rnd(4) ? k : rnd(rnd(8) ? 3000 : 65536); }
/** WebSocket 拆帧：一半是乱字节，一半是像样但随手改坏的帧，切成随机大小的碎片喂进去。坏了要断开，不能越界、不能卡住 */
static void fuzz_ws(int n) {
  static const uint8_t ops[] = {0x81, 0x82, 0x01, 0x02, 0x00, 0x80, 0x88, 0x89, 0x8a, 0x91, 0x83};
  int cut = 0;
  for (int k = 0; k < n; k++) {
    KuawWs *w = kuaw_ws_new(7, "ws://a:1/x\nv1\nk: v\n", 20);
    if (rnd(8)) kuaw_ws_test_open(w); // 剩下的直接喂给握手
    if (!rnd(200)) { // 大消息发完、收完，缓冲区会还掉，之后要还能接着用
      size_t big = 2u << 20, out;
      char *m = calloc(1, big);
      kuaw_ws_put(w, WS_BIN, m, 0), kuaw_ws_put(w, WS_TEXT, m, big);
      kuaw_ws_out(w, &out), kuaw_ws_sent(w, out), kuaw_ws_out(w, &out);
      kuaw_ws_feed(w, m, 0);
      free(m);
    }
    uint8_t b[4096];
    size_t len = 0, at = 0;
    while (len < sizeof b - 400 && rnd(12)) {
      if (!rnd(6)) {
        for (int i = (int)rnd(40); i > 0; i--) b[len++] = (uint8_t)rnd(256);
        continue;
      }
      uint32_t m = rnd(3) ? rnd(126) : 126 + rnd(200);
      b[len++] = ops[rnd(sizeof ops)];
      b[len++] = (uint8_t)(m < 126 ? m : 126);
      if (m >= 126) b[len++] = (uint8_t)(m >> 8), b[len++] = (uint8_t)m;
      for (uint32_t i = 0; i < m; i++) b[len++] = rnd(30) ? 'a' : (uint8_t)rnd(256);
      if (!rnd(9)) b[rnd((uint32_t)len)] ^= (uint8_t)(1u << rnd(8));
    }
    bool on = true;
    while (on && at < len) {
      size_t step = 1 + rnd(rnd(2) ? 4 : 600);
      if (step > len - at) step = len - at;
      uint8_t *p = malloc(step); // 单独一块，读过头 ASan 看得见
      memcpy(p, b + at, step);
      on = kuaw_ws_feed(w, p, step);
      free(p);
      at += step;
      if (!rnd(5)) kuaw_ws_put(w, rnd(4) ? WS_TEXT : WS_CLOSE | (1000 + rnd(9)) << 16, (char *)b, rnd(300));
      size_t left;
      kuaw_ws_out(w, &left);
      if (left && rnd(2)) kuaw_ws_sent(w, 1 + rnd((uint32_t)left));
    }
    cut += !on;
    kuaw_ws_end(w, NULL);
  }
  printf("WebSocket 拆帧喂了 %d 条连接，%d 条因为内容不对断开\n", n, cut);
}
int main(int ac, char **av) {
  int N = ac > 1 ? atoi(av[1]) : 100000, yes = 0, no = 0, resets = 0;
  long hit[OP_MAX + 2] = {0};
  uint32_t top = 0, top_bp = 0;
  FrameInfo fi;
  if (ac > 2) seed = (uint32_t)atoi(av[2]);
  core_reset();
  for (int i = 0; i < N; i++) { // 每帧 1 条指令：参数按当前真实状态挑，这样大多数能执行到底
    uint32_t w[200], p = 4, pool = 8 + rnd(40), op = 1 + rnd(OP_MAX), P;
    if (evil()) op = rnd(40);
    w[p++] = op;
#define STR_() (P = rnd(pool), w[p++] = v(P), w[p++] = v(rnd(pool - P + 1)))
#define SF() v(sid() | rnd(512) << 16)
    switch (op) {
    case OP_CREATE: w[p++] = v(fresh(1)), w[p++] = v(rnd(30) ? rnd(10) : K_WINDOW), w[p++] = SF(); break; // 窗口少建一点，不然很快就占满了
    case OP_STYLE: w[p++] = v(live(-1)), w[p++] = SF(); break;
    case OP_INSERT: {
      int pk = rnd(5);
      uint32_t a = live(pk == 0 ? K_VLIST : pk == 1 ? K_SCROLL : pk == 2 ? K_SPLIT : pk == 3 ? K_WINDOW : K_BOX), b = live(-1);
      if (g_nodes[b].kind == K_WINDOW && rnd(8)) a = 1;
      w[p++] = v(a), w[p++] = v(b), w[p++] = v(rnd(2) ? g_nodes[a].first : 0);
      break;
    }
    case OP_TEXT: w[p++] = v(live(rnd(3) ? -1 : K_INPUT)), STR_(), w[p++] = v(rnd(3)); break;
    case OP_REMOVE: w[p++] = v(rnd(3) ? live(K_TEXT) : live(-1)); break;
    case OP_DEFSTYLE:
      w[p++] = v(new_sid()), w[p++] = v(rnd(1 << 13) | rnd(4) << S_BORDER | rnd(12) << S_RADIUS);
      for (int k = 0; k < 5; k++) w[p++] = v(rnd(3) ? 0 : F(rnd(300)));
      w[p++] = v(rnd(2) ? 0 : rnd(1 << 30)), w[p++] = v(rnd(2) ? 0 : rnd(1 << 30)), w[p++] = v(rnd(20) | rnd(40) << 16);
      for (int k = 0; k < 3; k++) w[p++] = v(rnd(1 << 30));
      break;
    case OP_STYLE_MORE: {
      uint32_t m = rnd(1 << 10);
      w[p++] = v(sid()), w[p++] = v(m);
      for (int k = 0; k < 9; k++)
        if (m >> k & 1)
          for (int j = 0; j < (k < 3 ? 1 : 4); j++) w[p++] = v(k == 2 ? rnd(9) - 4 : rnd(12) ? F((int)rnd(80) - (k >= 7 ? 40 : 0)) : 0x7fc00000u);
      break;
    }
    case OP_DEFBP: {
      uint32_t bk = rnd(16), c = 1 + rnd(5);
      w[p++] = v(new_bp(bk)), w[p++] = v(c);
      for (uint32_t k = 0; k < c; k++) {
        w[p++] = v(k ? rnd(4) : 0), w[p++] = v(0), w[p++] = SF(), w[p++] = v(rnd(8)), STR_();
      }
      bp_n[bk] = c;
      break;
    }
    case OP_INST: {
      uint32_t bk = rnd(16);
      w[p++] = v(bp_id[bk]), w[p++] = v(fresh(bp_n[bk])), w[p++] = v(live(rnd(2) ? K_BOX : K_SCROLL)), w[p++] = 0;
      for (int k = 0; k < 15; k++) w[p++] = v(rnd(8));
      break;
    }
    case OP_VLIST: w[p++] = v(live(K_VLIST)), w[p++] = v(rnd(3000)), w[p++] = v(1 + rnd(40)); break;
    case OP_INDEX: w[p++] = v(live(-1)), w[p++] = v(rnd(3000)); break;
    case OP_VDATA: w[p++] = v(live(K_VLIST)), w[p++] = v(bp_id[rnd(16)]), w[p++] = v(400 + rnd(200)), w[p++] = v(1 + rnd(12)); break;
    case OP_ROWS: {
      uint32_t l = live(K_VLIST), c = rnd(4), t = g_nodes[l].vl ? g_nodes[l].vl->total : 1, cols = g_nodes[l].vl ? g_nodes[l].vl->cols : 1;
      w[p++] = v(l), w[p++] = v(rnd(t + 1)), w[p++] = v(c), w[p++] = v(cols);
      for (uint32_t r = 0; r < c; r++) {
        w[p++] = v(rnd(3) ? 0 : sid());
        for (uint32_t k = 0; k < cols; k++) STR_(), w[p++] = v(rnd(3) ? 0 : sid());
      }
      break;
    }
    case OP_SCROLL: w[p++] = v(live(rnd(2) ? K_VLIST : K_SCROLL)), w[p++] = v(F(rnd(90000))); break;
    case OP_WINDOW: w[p++] = v(live(rnd(9) ? K_WINDOW : -1)); for (int k = 0; k < 4; k++) w[p++] = v(F(rnd(900))); STR_(); break;
    case OP_HINT: w[p++] = v(live(K_INPUT)), STR_(); break;
    case OP_HOVER: w[p++] = v(live(-1)), w[p++] = v(rnd(4) ? sid() : 0); break;
    case OP_SPLIT: w[p++] = v(live(K_SPLIT)), w[p++] = v(F(rnd(400))), w[p++] = v(F(rnd(120))), w[p++] = v(F(rnd(120))); break;
    case OP_SVG: w[p++] = v(live(K_SVG)), w[p++] = v(rnd(8)), w[p++] = v(F(rnd(64))), w[p++] = v(F(rnd(64))), w[p++] = v(F(rnd(6))), STR_(); break;
    case OP_CMD: {
      uint32_t ck = 1 + rnd(CMD_MAX - 1);
      uint32_t ca = ck == CMD_FOCUS ? (rnd(3) ? live(K_INPUT) : 0)
                  : (ck == CMD_RECT || ck == CMD_MODAL) ? (rnd(4) ? live(-1) : 0)
                  : ck == CMD_TRAY ? rnd(4)
                  : ck == CMD_GLOBAL_KEY ? rnd(GKEY_MAX_SLOTS + 1)
                  : ck == CMD_WINDOW ? rnd(WIN_OP_MAX + 1) | (rnd(2) ? 0 : live(K_WINDOW) << 8)
                  : ck == CMD_TITLE ? (rnd(2) ? 0 : live(K_WINDOW))
                  : ck == CMD_APP ? rnd(APP_OP_MAX + 1)
                  : (rnd(2) ? 0xffffffffu : F(rnd(400)));
      uint32_t cb = ck == CMD_GLOBAL_KEY ? ((rnd(3) ? GKEY_REG_BIT : 0u) | rnd(32)) : ck == CMD_WINDOW ? rnd(WIN_BACKDROP_MAX + 1) : (rnd(2) ? 0xffffffffu : F(rnd(400)));
      w[p++] = v(1 + rnd(1000)), w[p++] = v(ck), w[p++] = v(ca), w[p++] = v(cb), STR_();
      break;
    }
    case OP_ARIA: w[p++] = v(live(-1)), w[p++] = v(rnd(AX_MAX)), STR_(); break;
    case OP_IMAGE: w[p++] = v(live(K_IMAGE)), w[p++] = v(rnd(3)), w[p++] = v(F(rnd(128))), w[p++] = v(F(rnd(128))), STR_(); break;
    case OP_ANIM: {
      uint32_t m = rnd(8) ? rnd(KANIM_ALL + 1) : 0;
      uint32_t dly = (rnd(4) ? 0u : rnd(100)) | (rnd(5) ? 0u : KANIM_DLY_LOOP) | (rnd(5) ? 0u : KANIM_DLY_PINGPONG);
      w[p++] = v(live(rnd(3) ? K_BOX : -1)), w[p++] = v(rnd(1000)), w[p++] = v((rnd(6) ? rnd(300) : 0) | rnd(KEASE_MAX) << 16 | m << 20 | rnd(16) << 28), w[p++] = v(dly);
      for (int c = 0; c < KANIM_CHANNELS; c++)
        for (int k = 0; k < 2 && m >> c & 1; k++)
          w[p++] = v(c == 4 ? rnd(1u << 30) : F(c == 0 ? rnd(100) / 100.f : c < 3 ? (float)(int)(rnd(400) - 200) : c == 3 ? rnd(200) / 100.f : (float)rnd(500)));
      break;
    }
    case OP_SPANS: {
      uint32_t tid = live(rnd(5) ? K_TEXT : (rnd(2) ? K_BUTTON : -1)), c = rnd(6) ? rnd(7) : 0, cur = 0;
      w[p++] = v(tid), w[p++] = v(c);
      for (uint32_t k = 0; k < c; k++) {
        uint32_t st = cur + rnd(6), ln = 1 + rnd(8), m = 1 + rnd(KSPAN_ALL);
        w[p++] = v(st), w[p++] = v(ln), w[p++] = v(sid() | m << 16);
        cur = st + ln;
      }
      break;
    }
    default:
      for (int k = 0; k < 4; k++) w[p++] = v(rnd(9));
    }
    uint32_t n = p * 4 + pool;
    w[0] = v(KUAW_MAGIC), w[1] = v(KUAW_VERSION << 24 | (i & 0xffffff)), w[2] = v(1), w[3] = v(p * 4);
    uint8_t *b = malloc(n); // 刚好这么大：多读一个字节都会被抓到
    memcpy(b, w, p * 4);
    static const char *const samples[] = {"M2 2L20 18A6 6 0 1 0 8 4Q12 2 18 9Z", "<svg viewBox='0 0 24 24'><circle cx='9' cy='9' r='5'/><rect x='1' y='2' width='9' height='8' rx='2'/></svg>", "id\t2\t复制\t⌘C\n-\t4\t-", SC_TINY_PNG_URI, "__meta__\tlist\n", "sqlite\tquery\tAP+l\nSELECT 1"};
    const char *sp = samples[i % 6];
    size_t sl = strlen(sp);
    for (uint32_t k = 0; k < pool; k++) b[p * 4 + k] = evil() ? (uint8_t)rnd(256) : (uint8_t)sp[k % sl];
    if (core_apply(b, n, &fi)) no++;
    else {
      yes++;
      if (op <= OP_MAX) hit[op]++;
    }
    free(b);
    if (g_nstyle > top) top = g_nstyle;
    if (g_nbp > top_bp) top_bp = g_nbp;
    core_win_use(rnd(5)); // 事件来自哪个窗口。没有这个窗口就还是原来那个
    if (!rnd(30)) core_win_active(rnd(5));
    if (!rnd(3)) core_layout(300 + rnd(400), 200 + rnd(300)), field_sync();
    if (!rnd(6)) {
      KDamage d;
      core_take_damage(500, 400, &d);
    }
    float mx = (float)rnd(600), my = (float)rnd(600);
    bool nl = false;
    uint32_t out_id = 0, l, row;
    if (!rnd(4)) core_pointer_move(mx, my, &nl);
    if (!rnd(20)) core_set_mods(rnd(32));
    if (!rnd(8)) {
      int act = core_pointer_down(mx, my, &out_id, &nl);
      if (act == DOWN_INPUT && out_id) field_enter(out_id);
    }
    if (!rnd(8)) core_pointer_up(mx, my);
    if (!rnd(25)) core_pointer_leave();
    if (!rnd(10)) core_wheel(mx, my, (float)(int)(rnd(400) - 200));
    if (!rnd(12)) core_context(mx, my);
    if (!rnd(12)) (void)core_cursor(mx, my);
    if (!rnd(35)) (void)core_file_drop(1 + rnd(3), mx, my, "/tmp/a.json\n/tmp/b.har", 22);
    if (!rnd(14)) {
      uint64_t t_ns = (uint64_t)(i + 1) * 8333333ull;
      int tk = rnd(5);
      if (tk == 0) core_touch_down(mx, my, t_ns, &out_id);
      else if (tk == 1) core_touch_move(mx, my, t_ns, &nl);
      else if (tk == 2) (void)core_touch_up(mx, my, t_ns);
      else if (tk == 3) (void)core_fling_tick(t_ns);
      else core_touch_cancel();
    }
    if (!rnd(16)) {
      static const char *const keys[] = {"Tab", "Enter", "Escape", "ArrowDown", "ArrowUp", "k", "c", "a", "/", "F5", ""};
      ed_composing = !rnd(4);
      (void)core_key(keys[rnd(11)], rnd(32));
    }
    if (!rnd(3)) {
      bool relay = false;
      (void)core_anim_tick((uint64_t)(i + 1) * 8333333ull, &relay);
      if (relay) core_layout(500, 400);
      field_sync();
    }
    if (!rnd(400)) core_set_reduce_motion(rnd(3) == 0);
    if (!rnd(80)) core_safe_insets((float)rnd(64), (float)rnd(16), (float)rnd(40), (float)rnd(16));
    if (!rnd(45)) core_keyboard_inset(rnd(3) ? (float)rnd(360) : 0.f);
    if (!rnd(55)) core_lifecycle(rnd(6));
    uint32_t h = core_hit(mx, my, &l);
    if (h && !rnd(5)) core_row(h, &row), core_press(h);
    if (h && !rnd(8)) field_enter(h);
    if (g_field && !rnd(6)) {
      ed_composing = !rnd(3);
      free(ed_text);
      ed_text = strdup(rnd(2) ? "ni" : "你好\n换行");
      field_changed();
    }
    if (g_field && !rnd(40)) field_leave(rnd(2));
    if (!rnd(20)) core_next_field(g_field, rnd(2));
    if (!rnd(30)) {
      AxItem *ax = NULL;
      uint32_t an = core_ax_collect(&ax);
      if (an && !rnd(3)) core_ax_press(ax[rnd(an)].id);
      core_ax_free(ax, an);
    }
    for (uint32_t k = 2; k < g_cap && k < 300; k++) {
      if (g_nodes[k].vl && !rnd(8)) core_scroll(k, rnd(5000)), core_blank(k);
      if (g_nodes[k].sc && !rnd(8)) core_scroll(k, rnd(5000));
    }
    if (!rnd(500)) core_scale(rnd(2) ? 1.5f : 2);
    if (g_live > 250 || !rnd(3000)) {
      core_reset();
      resets++;
      if (g_live != 1 || g_nstyle != 1 || g_nbp || g_field || core_animating() || g_win_n != 1 || core_win()) {
        printf("重置后不干净：节点 %u 样式 %u 蓝图 %u 焦点 %u\n", g_live, g_nstyle, g_nbp, g_field);
        return 1;
      }
    }
  }
  fuzz_ws(N / 4);
  core_reset();
#ifdef KUAW_WITH_EXT
  kuaw_ext_shutdown();
#endif
  free(ed_text);
  free(clip_text);
  ed_text = clip_text = NULL;
  printf("灌了 %d 帧（种子 %s）：接受 %d，拒收 %d，重置 %d 次，样式编号最高到 %u，蓝图编号最高到 %u，没有崩。各指令成功次数:", N, ac > 2 ? av[2] : "1", yes, no, resets, top - 1, top_bp ? top_bp - 1 : 0);
  for (int k = 1; k < OP_MAX; k++) printf(" %ld", hit[k]);
  printf("\n");
  return 0;
}
