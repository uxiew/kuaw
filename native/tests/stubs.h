// 平台层的空壳：只测 core/ 和 Yoga。输入框用一段内存假装，拼音状态由测试自己拨。
#pragma once
#include "scenes.h"
static char *ed_text;
static bool ed_composing, ed_visible;
static uint32_t ev_n, ev_last[3];
static char ev_text[256];
void plat_measure(const char *s, uint32_t n, float z, bool bold, float mw, float *w, float *h) {
  volatile char c = 0;
  for (uint32_t k = 0; k < n; k++) c ^= s[k]; // 每个字节都摸一遍，越界就会被抓到
  *w = n * z / (bold ? 1.8f : 2);
  *h = z + 3;
  if (mw > 0 && *w > mw) {
    *h *= (int)(*w / mw) + 1;
    *w = mw;
  }
}
void plat_destroy(uint32_t id) {}
void plat_damage(uint32_t id) {
  float b[4], c[4];
  if (g_nodes[id].used) core_box(id, b, c);
}
bool plat_edit_show(uint32_t id, const float b[4], const float c[4], bool restyle) { return ed_visible = b[1] + b[3] > c[1] && b[1] < c[1] + c[3]; }
void plat_edit_hide(void) { ed_visible = false; }
void plat_edit_set(const char *s, uint32_t n) {
  free(ed_text);
  ed_text = (char *)malloc(n + 1);
  if (n) memcpy(ed_text, s, n);
  ed_text[n] = 0;
  field_changed(); // 真控件改内容时也会回调，必须被 muted 挡住
}
char *plat_edit_get(uint32_t *n) {
  *n = ed_text ? (uint32_t)strlen(ed_text) : 0;
  return strdup(ed_text ? ed_text : "");
}
bool plat_edit_composing(void) { return ed_composing; }
void plat_edit_end_composition(bool commit) { ed_composing = false; }
void host_emit(uint32_t k, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  ev_n++;
  ev_last[0] = k, ev_last[1] = node, ev_last[2] = seq;
  snprintf(ev_text, sizeof ev_text, "%.*s", (int)n, n ? s : "");
}
