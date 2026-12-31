// 平台层的空壳：只测 core/、svg/ 和 Yoga。输入框与剪贴板用一段内存假装，拼音状态由测试自己拨。
#pragma once
#include "scenes.h"
static char *ed_text, *clip_text;
static bool ed_composing, ed_visible;
static uint32_t ev_n, ev_last[3], cmd_last[4];
static char ev_text[256], title_text[128], cmd_text[256];
void plat_measure(const char *s, uint32_t n, float z, bool bold, float mw, float *w, float *h) {
  volatile char c = 0;
  for (uint32_t k = 0; k < n; k++) c ^= s[k]; // 每个字节都摸一遍，越界就会被抓到
  *w = n * z / (bold ? 1.8f : 2);
  *h = z + 3;
  if (mw > 0 && *w > mw) {
    *h *= floorf(fminf(*w / mw, 1e6f)) + 1.f;
    *w = mw;
  }
}
void plat_measure_node(const Node *nd, float mw, float *w, float *h) {
  const KStyle *s = style_of(nd);
  float z = font_of(s), sum = 0.f;
  bool base_b = (s->flags & S_BOLD) != 0, base_m = (s->flags & S_MONO) != 0;
  if (!nd->text || !nd->len) { *w = 0.f; *h = z + 3.f + (base_m ? 1.f : 0.f); return; }
  volatile char c = 0;
  uint32_t sp = 0;
  bool any_m = base_m;
  for (uint32_t i = 0; i < nd->len; i++) {
    c ^= nd->text[i];
    bool b = base_b, m = base_m;
    while (sp < nd->nspan) {
      uint32_t st = 0, ed = 0;
      if (!core_span_clip(nd, &nd->spans[sp], &st, &ed)) { sp++; continue; }
      if (i < st) break;
      if (i < ed) { core_span_resolve(nd, &nd->spans[sp], NULL, NULL, &b, &m); break; }
      sp++;
    }
    any_m |= m;
    sum += m ? z * (b ? 0.62f : 0.60f) : z / (b ? 1.8f : 2.0f);
  }
  (void)c;
  *w = sum;
  *h = z + 3.f + (any_m ? 1.f : 0.f);
  if (mw > 0 && *w > mw) {
    *h *= floorf(fminf(*w / mw, 1e6f)) + 1.f;
    *w = mw;
  }
}
uint32_t plat_text_hit(uint32_t id, float lx, float ly) {
  if (!id || id >= g_cap || !g_nodes[id].used) return 0;
  const Node *nd = &g_nodes[id];
  if (!nd->text || !nd->len) return 0;
  float ix = 0.f, iy = 0.f, iw = 0.f, ih = 0.f;
  core_inner(nd, &ix, &iy, &iw, &ih);
  if (ly < -6.f) return 0;
  if (ly > ih + 6.f) return nd->len;
  const KStyle *s = style_of(nd);
  float z = font_of(s), lh = z + 3.f + ((s->flags & S_MONO) ? 1.f : 0.f);
  int want_line = core_single(nd) ? 0 : (int)floorf(fmaxf(0.f, ly) / fmaxf(1.f, lh));
  bool base_b = (s->flags & S_BOLD) != 0, base_m = (s->flags & S_MONO) != 0;
  float cur = 0.f;
  int line = 0;
  uint32_t i = 0, sp = 0, line_best = 0;
  bool hit_x = false;
  while (i < nd->len) {
    uint8_t c0 = (uint8_t)nd->text[i];
    uint32_t bl = c0 < 0x80u ? 1u : (c0 & 0xe0u) == 0xc0u ? 2u : (c0 & 0xf0u) == 0xe0u ? 3u : 4u;
    if (i + bl > nd->len) bl = nd->len - i;
    if (nd->text[i] == '\n') {
      if (line == want_line) return hit_x ? line_best : i;
      line++; cur = 0.f; i++; line_best = i; hit_x = false;
      continue;
    }
    float cw = 0.f;
    for (uint32_t k = 0; k < bl; k++) {
      bool b = base_b, m = base_m;
      while (sp < nd->nspan) {
        uint32_t st = 0, ed = 0;
        if (!core_span_clip(nd, &nd->spans[sp], &st, &ed)) { sp++; continue; }
        if (i + k < st) break;
        if (i + k < ed) { core_span_resolve(nd, &nd->spans[sp], NULL, NULL, &b, &m); break; }
        sp++;
      }
      cw += m ? z * (b ? 0.62f : 0.60f) : z / (b ? 1.8f : 2.0f);
    }
    if (!core_single(nd) && iw > 0.f && cur > 0.f && cur + cw > iw) {
      if (line == want_line) return hit_x ? line_best : i;
      line++; cur = 0.f; line_best = i; hit_x = false;
    }
    if (line == want_line && !hit_x && lx < cur + cw * 0.5f) {
      line_best = i;
      hit_x = true;
    }
    cur += cw;
    i += bl;
    if (line == want_line && !hit_x) line_best = i;
  }
  return line == want_line ? (hit_x ? line_best : nd->len) : nd->len;
}
uint32_t last_damaged;
static uint32_t destroyed; // plat_destroy 调了几次
void plat_destroy(uint32_t id) { (void)id, destroyed++; }
static char win_log[256]; // 开、改、关窗口的先后
static void win_note(const char *what, uint32_t win) {
  size_t n = strlen(win_log);
  snprintf(win_log + n, sizeof win_log - n, "%s%u(%s) ", what, win, core_win_at(win)->title ? core_win_at(win)->title : "");
}
void plat_win_open(uint32_t win) { win_note("开", win); }
void plat_win_change(uint32_t win) { win_note("改", win); }
void plat_win_close(uint32_t win) { win_note("关", win); }
// 自绘表面的假画笔：把画了什么记成一行行文字，"字@列x坐标,行y坐标#颜色"和"块:x,y,宽,高#颜色"
static char surf_log[16384];
static int surf_frames;
void plat_frame(void) { surf_frames++; }
void plat_surface_cell(float size, float *w, float *h) { *w = size * .5f, *h = size; }
void plat_surface_fill(void *g, float x, float y, float w, float h, uint32_t rgba) {
  (void)g;
  size_t n = strlen(surf_log);
  snprintf(surf_log + n, sizeof surf_log - n, "块:%g,%g,%g,%g#%08x\n", x, y, w, h, rgba);
}
void plat_surface_text(void *g, float x, float y, const char *s, uint32_t len, float cell_w, float size, uint32_t flags, uint32_t rgba) {
  (void)g, (void)size;
  size_t n = strlen(surf_log);
  snprintf(surf_log + n, sizeof surf_log - n, "%.*s@%g,%g%s%s#%08x\n", (int)len, s, x, y, cell_w > 0 ? "" : "整", flags ? "样式" : "", rgba);
}
void plat_surface_blit(void *g, float x, float y, float w, float h, const uint32_t *argb_premul, uint32_t px_w, uint32_t px_h, uint32_t stride_px, float alpha) {
  (void)g; (void)argb_premul; (void)stride_px;
  size_t n = strlen(surf_log);
  snprintf(surf_log + n, sizeof surf_log - n, "图:%g,%g,%g,%g,%ux%u@%.2f\n", x, y, w, h, px_w, px_h, alpha);
}
#ifdef KUAW_WITH_EXT
static uint8_t *clip_png;
static uint32_t clip_png_len;
void plat_surface_set_font(const char *family) { (void)family; }
uint8_t *plat_clipboard_png(uint32_t *out_len) {
  if (out_len) *out_len = clip_png_len;
  if (!clip_png || !clip_png_len) return NULL;
  uint8_t * out = (uint8_t *)malloc(clip_png_len);
  if (out) memcpy(out, clip_png, clip_png_len);
  else if (out_len) *out_len = 0;
  return out;
}
bool plat_clipboard_set_png(const uint8_t *png, uint32_t len) {
  free(clip_png);
  clip_png = NULL;
  clip_png_len = 0;
  if (!png || !len) return true;
  clip_png = (uint8_t *)malloc(len);
  if (!clip_png) return false;
  memcpy(clip_png, png, len);
  clip_png_len = len;
  return true;
}
#endif
void plat_damage(uint32_t id) {
  last_damaged = id;
  float b[4], c[4];
  if (g_nodes[id].used) core_box(id, b, c);
}
bool plat_edit_show(uint32_t id, const float b[4], const float c[4], bool restyle) {
  (void)id, (void)restyle;
  return ed_visible = b[1] + b[3] > c[1] && b[1] < c[1] + c[3];
}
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
void plat_edit_end_composition(bool commit) {
  (void)commit;
  ed_composing = false;
}
void host_emit(uint32_t k, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  ev_n++;
  ev_last[0] = k, ev_last[1] = node, ev_last[2] = seq;
  snprintf(ev_text, sizeof ev_text, "%.*s", (int)n, n ? s : "");
}
void plat_cmd(uint32_t req_id, uint32_t cmd, uint32_t a, uint32_t b, const char *s, uint32_t len) {
  volatile char touch = 0;
  for (uint32_t i = 0; i < len; i++) touch ^= s[i]; // 摸遍每个字节，供 ASan 抓越界
  (void)touch;
  cmd_last[0] = req_id, cmd_last[1] = cmd, cmd_last[2] = a, cmd_last[3] = b;
  snprintf(cmd_text, sizeof cmd_text, "%.*s", (int)len, len ? s : "");
  if (cmd == CMD_CLIP_SET) {
#ifdef KUAW_WITH_EXT
    free(clip_png);
    clip_png = NULL;
    clip_png_len = 0;
#endif
    free(clip_text);
    clip_text = (char *)malloc(len + 1);
    if (len) memcpy(clip_text, s, len);
    clip_text[len] = 0;
    if (req_id) host_emit(EV_REPLY, req_id, 1, "", 0);
  } else if (cmd == CMD_CLIP_GET) {
    const char *c = clip_text ? clip_text : "";
    host_emit(EV_REPLY, req_id, clip_text != NULL, c, (uint32_t)strlen(c));
  } else if (cmd == CMD_TITLE) {
    snprintf(title_text, sizeof title_text, "%.*s", (int)len, len ? s : "");
    host_emit(EV_REPLY, req_id, 1, "", 0);
  } else if (cmd == CMD_SHARE) {
    host_emit(EV_REPLY, req_id, len > 0 ? 1u : 0u, len > 0 ? "stub.share" : "", len > 0 ? 10u : 0u);
  } else {
    host_emit(EV_REPLY, req_id, 0, "", 0);
  }
}
