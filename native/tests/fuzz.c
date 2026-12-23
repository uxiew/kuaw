// 往微内核里灌改坏的帧：只许拒收，不许崩。用法：fuzz <帧数> [种子]
#include "stubs.h"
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
// 样式编号：大多落在 0～7（重定义在用的样式），一部分散到整个 16 位范围（逼着样式表扩容）
static uint32_t far_sid[16];
static uint32_t sid(void) { return rnd(4) ? rnd(8) : far_sid[rnd(16)]; }
static uint32_t new_sid(void) { return rnd(4) ? rnd(8) : (far_sid[rnd(16)] = rnd(rnd(8) ? 3000 : 65536)); }
static uint32_t bp_n[8], bp_slots[8];
int main(int ac, char **av) {
  int N = ac > 1 ? atoi(av[1]) : 100000, yes = 0, no = 0, resets = 0;
  long hit[OP_MAX + 2] = {0};
  uint32_t top = 0;
  FrameInfo fi;
  if (ac > 2) seed = (uint32_t)atoi(av[2]);
  core_reset();
  for (int i = 0; i < N; i++) { // 每帧 1 条指令：参数按当前真实状态挑，这样大多数能执行到底
    uint32_t w[200], p = 4, pool = 8 + rnd(40), op = 1 + rnd(OP_MAX), P;
    if (evil()) op = rnd(40);
    w[p++] = op;
#define STR_() (P = rnd(pool), w[p++] = v(P), w[p++] = v(rnd(pool - P + 1)))
#define SF() v(sid() | rnd(4) << 16)
    switch (op) {
    case OP_CREATE: w[p++] = v(fresh(1)), w[p++] = v(rnd(5)), w[p++] = SF(); break;
    case OP_STYLE: w[p++] = v(live(-1)), w[p++] = SF(); break;
    case OP_INSERT: {
      uint32_t a = live(rnd(6) ? K_BOX : K_VLIST), b = live(-1);
      w[p++] = v(a), w[p++] = v(b), w[p++] = v(rnd(2) ? g_nodes[a].first : 0);
      break;
    }
    case OP_TEXT: w[p++] = v(live(rnd(3) ? -1 : K_INPUT)), STR_(), w[p++] = v(rnd(3)); break;
    case OP_REMOVE: w[p++] = v(rnd(3) ? live(K_TEXT) : live(-1)); break;
    case OP_DEFSTYLE:
      w[p++] = v(new_sid()), w[p++] = v(rnd(1 << 11) | rnd(4) << S_BORDER | rnd(12) << S_RADIUS);
      for (int k = 0; k < 5; k++) w[p++] = v(rnd(3) ? 0 : F(rnd(300))); // 宽 高 最小宽 最小高 最大宽
      w[p++] = v(rnd(2) ? 0 : rnd(1 << 30)), w[p++] = v(rnd(2) ? 0 : rnd(1 << 30)), w[p++] = v(rnd(20) | rnd(40) << 16);
      for (int k = 0; k < 3; k++) w[p++] = v(rnd(1 << 30));
      break;
    case OP_DEFBP: {
      uint32_t id = rnd(8), c = 1 + rnd(5), sl = 0;
      w[p++] = v(id), w[p++] = v(c);
      for (uint32_t k = 0; k < c; k++) {
        uint32_t f = rnd(8);
        if (f & 1) sl++;
        w[p++] = v(k ? rnd(4) : 0), w[p++] = v(0), w[p++] = SF(), w[p++] = v(f), STR_();
      }
      bp_n[id] = c, bp_slots[id] = sl;
      break;
    }
    case OP_INST: {
      uint32_t id = rnd(8);
      w[p++] = v(id), w[p++] = v(fresh(bp_n[id])), w[p++] = v(live(K_BOX)), w[p++] = 0;
      for (int k = 0; k < 15; k++) w[p++] = v(rnd(8));
      break;
    }
    case OP_VLIST: w[p++] = v(live(K_VLIST)), w[p++] = v(rnd(3000)), w[p++] = v(1 + rnd(40)); break;
    case OP_INDEX: w[p++] = v(live(-1)), w[p++] = v(rnd(3000)); break;
    case OP_VDATA: w[p++] = v(live(K_VLIST)), w[p++] = v(rnd(8)), w[p++] = v(400 + rnd(200)), w[p++] = v(1 + rnd(12)); break;
    case OP_ROWS: {
      uint32_t l = live(K_VLIST), c = rnd(4), t = g_nodes[l].vl ? g_nodes[l].vl->total : 1, cols = g_nodes[l].vl ? g_nodes[l].vl->cols : 1;
      w[p++] = v(l), w[p++] = v(rnd(t + 1)), w[p++] = v(c), w[p++] = v(cols);
      for (uint32_t r = 0; r < c; r++) {
        w[p++] = v(rnd(3) ? 0 : sid());
        for (uint32_t k = 0; k < cols; k++) STR_(), w[p++] = v(rnd(3) ? 0 : sid());
      }
      break;
    }
    case OP_SCROLL: w[p++] = v(live(K_VLIST)), w[p++] = v(F(rnd(90000))); break;
    default:
      for (int k = 0; k < 4; k++) w[p++] = v(rnd(9));
    }
    uint32_t n = p * 4 + pool;
    w[0] = v(KUAW_MAGIC), w[1] = v(KUAW_VERSION << 24 | (i & 0xffffff)), w[2] = v(1), w[3] = v(p * 4);
    uint8_t *b = malloc(n); // 刚好这么大：多读一个字节都会被抓到
    memcpy(b, w, p * 4);
    memset(b + p * 4, 'x', pool);
    if (core_apply(b, n, &fi)) no++;
    else {
      yes++;
      if (op <= OP_MAX) hit[op]++;
    }
    free(b);
    if (g_nstyle > top) top = g_nstyle;
    if (!rnd(3)) core_layout(300 + rnd(400), 200 + rnd(300)), field_sync();
    uint32_t l, row, h = core_hit(rnd(600), rnd(600), &l);
    if (h && !rnd(4)) core_row(h, &row), core_press(h);
    if (h && !rnd(8)) field_enter(h);
    if (g_field && !rnd(6)) { // 用户打字、拼音开始和结束
      ed_composing = !rnd(3);
      free(ed_text);
      ed_text = strdup(rnd(2) ? "ni" : "你好");
      field_changed();
    }
    if (g_field && !rnd(40)) field_leave(rnd(2));
    if (!rnd(20)) core_next_field(g_field, rnd(2));
    for (uint32_t k = 2; k < g_cap && k < 300; k++)
      if (g_nodes[k].vl && !rnd(8)) core_scroll(k, rnd(5000)), core_blank(k);
    if (!rnd(500)) core_scale(rnd(2) ? 1.5f : 2);
    if (g_live > 250 || !rnd(3000)) {
      core_reset();
      resets++;
      if (g_live != 1 || g_nstyle != 1 || g_field) {
        printf("重置后不干净：节点 %u 样式 %u 焦点 %u\n", g_live, g_nstyle, g_field);
        return 1;
      }
    }
  }
  core_reset();
  free(ed_text);
  ed_text = NULL;
  printf("灌了 %d 帧（种子 %s）：接受 %d，拒收 %d，重置 %d 次，样式编号最高到 %u，没有崩。各指令成功次数:", N, ac > 2 ? av[2] : "1", yes, no, resets, top - 1);
  for (int k = 1; k < OP_MAX; k++) printf(" %ld", hit[k]);
  printf("\n");
  return 0;
}
