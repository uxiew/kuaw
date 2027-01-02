// 跨平台纯 C 无头测试宿主（kuaw-headless）：
// 不链接 AppKit / CoreText / Direct2D / Win32 窗口子系统，在 CI、SSH、沙箱或无显示服务器的环境中以 ~10x 启动速度
// 运行完整 C 微内核 + Yoga 布局 + QuickJS-NG（或 --child Node 子进程），并通过标准输入/输出提供与真窗口 100% 兼容的 JSON-line REPL。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "kuaw.h"
#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
#endif
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef KUAW_CONFIG
#include KUAW_CONFIG
#else
#define KUAW_TITLE "kuaw"
#define KUAW_W 960
#define KUAW_H 640
#endif
#define MAX_FRAME (64u << 20)

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <process.h>
static SRWLOCK g_mu = SRWLOCK_INIT;
static CONDITION_VARIABLE g_cv = CONDITION_VARIABLE_INIT;
static void hl_lock(void) { AcquireSRWLockExclusive(&g_mu); }
static void hl_unlock(void) { ReleaseSRWLockExclusive(&g_mu); }
static void hl_wake(void) { WakeAllConditionVariable(&g_cv); }
static void hl_wait_ms(int ms) { SleepConditionVariableSRW(&g_cv, &g_mu, ms < 0 ? 0 : (DWORD)ms, 0); }
static void hl_sleep_ms(int ms) { if (ms > 0) Sleep((DWORD)ms); }
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#include <libproc.h>
static char **hl_environ(void) { return *_NSGetEnviron(); }
#else
extern char **environ;
static char **hl_environ(void) { return environ; }
#endif
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static void hl_lock(void) { pthread_mutex_lock(&g_mu); }
static void hl_unlock(void) { pthread_mutex_unlock(&g_mu); }
static void hl_wake(void) { pthread_cond_broadcast(&g_cv); }
static void hl_wait_ms(int ms) {
  if (ms <= 0) return;
  struct timespec ts = {(time_t)(ms / 1000), (long)((ms % 1000) * 1000000L)};
#ifdef __APPLE__
  pthread_cond_timedwait_relative_np(&g_cv, &g_mu, &ts);
#else
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  now.tv_sec += ts.tv_sec;
  now.tv_nsec += ts.tv_nsec;
  if (now.tv_nsec >= 1000000000L) { now.tv_sec++; now.tv_nsec -= 1000000000L; }
  pthread_cond_timedwait(&g_cv, &g_mu, &now);
#endif
}
static void hl_sleep_ms(int ms) {
  if (ms <= 0) return;
  struct timespec ts = {(time_t)(ms / 1000), (long)((ms % 1000) * 1000000L)};
  nanosleep(&ts, NULL);
}
#endif

// 每个窗口一份：假的系统窗口和假的系统输入框。下面的 g_win_w、ed_buf 这些名字说的都是当前窗口
typedef struct {
  float x, y, w, h, min_w, min_h, scale;
  bool visible, minimized, maximized, topmost, fullscreen;
  uint32_t backdrop, titlebar, drags; // 毛玻璃材质 / 标题栏形态 / 拖拽计数
  char title[128];
  bool shown, veiled; // veiled：弹窗还在淡入，控件暂时遮着
  char *buf, *mark;
  uint32_t len, cap, caret;
} HlWin;
static HlWin g_hw[KWIN_MAX] = {{120.f, 80.f, KUAW_W, KUAW_H, 100.f, 100.f, 2.f, .visible = true, .title = KUAW_TITLE}};
static HlWin *hw(void) { return &g_hw[core_win()]; }
#define g_win_x (hw()->x)
#define g_win_y (hw()->y)
#define g_win_w (hw()->w)
#define g_win_h (hw()->h)
#define g_min_w (hw()->min_w)
#define g_min_h (hw()->min_h)
#define g_scale (hw()->scale)
#define g_win_visible (hw()->visible)
#define g_win_minimized (hw()->minimized)
#define g_win_maximized (hw()->maximized)
#define g_win_topmost (hw()->topmost)
#define g_win_fullscreen (hw()->fullscreen)
#define g_backdrop (hw()->backdrop)
#define g_win_titlebar (hw()->titlebar)
#define g_win_drags (hw()->drags)
#define g_title (hw()->title)
#define ed_shown (hw()->shown)
#define ed_veiled (hw()->veiled)
#define ed_buf (hw()->buf)
#define ed_mark (hw()->mark)
#define ed_len (hw()->len)
#define ed_cap (hw()->cap)
#define ed_caret (hw()->caret)
static uint32_t g_anim_done; // 播完了几段动画
static char g_app_badge[64];
static uint32_t g_app_backs; // 返回键没人要、交还给系统的次数
static uint32_t g_app_attentions, g_app_icon_bytes, g_app_sounds, g_last_sound_vol;
static char *g_app_menu_spec;
static uint64_t g_vclock = 1; // 动画用的虚拟时钟（纳秒）。只有 tick、wait 这类命令会推进它，机器忙不忙都不影响动画走到哪
static FrameInfo g_fi;
static uint32_t g_frames, g_rejects, g_draws, g_tray_flags;
static uint64_t g_t0_boot, g_t_done;

// ---------- 确定性跨平台 UTF-8 文字度量（中英文折行与省略号与桌面引擎对齐）----------
static uint32_t next_cp(const char *s, uint32_t n, uint32_t *i) {
  uint8_t c = (uint8_t)s[(*i)++];
  if (c < 0x80) return c;
  uint32_t cp = 0;
  int extra = (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : 0;
  cp = c & (0x3f >> extra);
  while (extra-- > 0 && *i < n && ((uint8_t)s[*i] & 0xc0) == 0x80) cp = (cp << 6) | ((uint8_t)s[(*i)++] & 0x3f);
  return cp;
}
static uint32_t count_cps(const char *s, uint32_t n) {
  uint32_t i = 0, c = 0;
  while (i < n) { next_cp(s, n, &i); c++; }
  return c;
}
static float glyph_adv_ex(uint32_t cp, float size, bool bold, bool mono) {
  if (mono && cp >= 0x20 && cp < 0x80) return size * (bold ? 0.62f : 0.60f);
  if (cp == ' ') return size * 0.34f;
  if (cp == '\t') return size * (mono ? 2.40f : 1.36f);
  if (cp < 0x80) return size * (bold ? 0.60f : 0.56f);
  if (cp >= 0x2E80 || cp == 0x2022 || cp == 0x25CF || cp == 0x2026) return size * (bold ? 1.03f : 1.0f);
  return size * 0.66f;
}
static void hl_style_at(const Node *nd, uint32_t pos, bool base_bold, bool base_mono, uint32_t *sp_idx, bool *out_bold, bool *out_mono) {
  *out_bold = base_bold;
  *out_mono = base_mono;
  if (!nd || !nd->nspan) return;
  while (*sp_idx < nd->nspan) {
    const KSpan *sp = &nd->spans[*sp_idx];
    uint32_t st = 0, ed = 0;
    if (!core_span_clip(nd, sp, &st, &ed)) { (*sp_idx)++; continue; }
    if (pos < st) return;
    if (pos < ed) {
      core_span_resolve(nd, sp, NULL, NULL, out_bold, out_mono);
      return;
    }
    (*sp_idx)++;
  }
}
static void hl_measure_impl(const Node *nd, const char *s, uint32_t n, float size, bool base_bold, bool base_mono, float maxw, float *w, float *h) {
  float lh = ceilf(size * 1.35f);
  if (!s || !n) {
    *w = 0;
    *h = lh;
    return;
  }
  float cur = 0, best = 0;
  int lines = 1;
  uint32_t i = 0, sp_idx = 0;
  while (i < n) {
    uint32_t p0 = i, cp = next_cp(s, n, &i);
    if (cp == '\r') continue;
    if (cp == '\n') {
      if (cur > best) best = cur;
      cur = 0;
      lines++;
      continue;
    }
    bool b0 = base_bold, m0 = base_mono;
    hl_style_at(nd, p0, base_bold, base_mono, &sp_idx, &b0, &m0);
    if (maxw > 0 && cp > ' ' && cp < 0x80 && cur > 0) {
      float ww = glyph_adv_ex(cp, size, b0, m0);
      uint32_t j = i, sp2 = sp_idx;
      while (j < n && ww <= maxw) {
        uint32_t k = j, c2 = next_cp(s, n, &k);
        if (c2 <= ' ' || c2 >= 0x80) break;
        bool b2 = base_bold, m2 = base_mono;
        hl_style_at(nd, j, base_bold, base_mono, &sp2, &b2, &m2);
        ww += glyph_adv_ex(c2, size, b2, m2);
        j = k;
      }
      if (cur + ww > maxw && ww <= maxw) {
        if (cur > best) best = cur;
        cur = 0;
        lines++;
      }
    }
    float adv = glyph_adv_ex(cp, size, b0, m0);
    if (maxw > 0 && cur > 0 && cur + adv > maxw) {
      if (cur > best) best = cur;
      cur = 0;
      lines++;
      if (cp == ' ') continue;
    }
    cur += adv;
  }
  if (cur > best) best = cur;
  *w = ceilf(maxw > 0 ? fminf(best, maxw) : best);
  *h = ceilf((float)lines * lh);
}
void plat_measure(const char *s, uint32_t n, float size, bool bold, float maxw, float *w, float *h) {
  hl_measure_impl(NULL, s, n, size, bold, false, maxw, w, h);
}
void plat_measure_node(const Node *n, float maxw, float *w, float *h) {
  const KStyle *s = style_of(n);
  hl_measure_impl(n, n->text, n->len, font_of(s), (s->flags & S_BOLD) != 0, (s->flags & S_MONO) != 0, maxw, w, h);
}
uint32_t plat_text_hit(uint32_t id, float lx, float ly) {
  if (!id || id >= g_cap || !g_nodes[id].used) return 0;
  const Node *nd = &g_nodes[id];
  if (!nd->text || !nd->len) return 0;
  float ix = 0.f, iy = 0.f, iw = 0.f, ih = 0.f;
  core_inner(nd, &ix, &iy, &iw, &ih);
  if (ly < -6.f) return 0;
  if (ly > ih + 6.f) return nd->len;
  const KStyle *st = style_of(nd);
  float size = font_of(st), lh = ceilf(size * 1.35f), maxw = core_single(nd) ? 0.f : iw;
  bool base_bold = (st->flags & S_BOLD) != 0, base_mono = (st->flags & S_MONO) != 0;
  int align = text_align_of(nd, st);
  float dx = 0.f;
  if (core_single(nd) && (align == KTA_CENTER || align == KTA_RIGHT)) {
    float tw = 0.f, th = 0.f;
    plat_measure_node(nd, 0.f, &tw, &th);
    dx = align == KTA_CENTER ? fmaxf(0.f, roundf((iw - tw) * 0.5f)) : fmaxf(0.f, roundf(iw - tw));
  }
  lx -= dx;
  int want_line = core_single(nd) ? 0 : (int)floorf(fmaxf(0.f, ly) / fmaxf(1.f, lh));
  float cur = 0.f;
  int line = 0;
  uint32_t i = 0, sp_idx = 0, line_best = 0;
  bool hit_x = false;
  while (i < nd->len) {
    uint32_t p0 = i, cp = next_cp(nd->text, nd->len, &i);
    if (cp == '\r') continue;
    if (cp == '\n') {
      if (line == want_line) return hit_x ? line_best : p0;
      line++; cur = 0.f; line_best = i; hit_x = false;
      continue;
    }
    bool b0 = base_bold, m0 = base_mono;
    hl_style_at(nd, p0, base_bold, base_mono, &sp_idx, &b0, &m0);
    if (maxw > 0.f && cp > ' ' && cp < 0x80 && cur > 0.f) {
      float ww = glyph_adv_ex(cp, size, b0, m0);
      uint32_t j = i, sp2 = sp_idx;
      while (j < nd->len && ww <= maxw) {
        uint32_t k = j, c2 = next_cp(nd->text, nd->len, &k);
        if (c2 <= ' ' || c2 >= 0x80) break;
        bool b2 = base_bold, m2 = base_mono;
        hl_style_at(nd, j, base_bold, base_mono, &sp2, &b2, &m2);
        ww += glyph_adv_ex(c2, size, b2, m2);
        j = k;
      }
      if (cur + ww > maxw && ww <= maxw) {
        if (line == want_line) return hit_x ? line_best : p0;
        line++; cur = 0.f; line_best = p0; hit_x = false;
      }
    }
    float adv = glyph_adv_ex(cp, size, b0, m0);
    if (maxw > 0.f && cur > 0.f && cur + adv > maxw) {
      if (line == want_line) return hit_x ? line_best : p0;
      line++; cur = 0.f; line_best = p0; hit_x = false;
      if (cp == ' ') { line_best = i; continue; }
    }
    if (line == want_line && !hit_x && lx < cur + adv * 0.5f) {
      line_best = p0;
      hit_x = true;
    }
    cur += adv;
    if (line == want_line && !hit_x) line_best = i;
  }
  return line == want_line ? (hit_x ? line_best : nd->len) : nd->len;
}

// ---------- 纯内存系统输入框与输入法预编辑状态机 ----------
static void ed_set_buf(const char *s, uint32_t n) {
  if (n + 1 > ed_cap) {
    ed_cap = ed_cap ? ed_cap * 2 : 64;
    while (ed_cap < n + 1) ed_cap *= 2;
    ed_buf = realloc(ed_buf, ed_cap);
  }
  if (n && s) memcpy(ed_buf, s, n);
  ed_buf[n] = 0;
  ed_len = n;
}
static void ed_append(const char *s, uint32_t n) {
  if (!n) return;
  if (ed_len + n + 1 > ed_cap) {
    ed_cap = ed_cap ? ed_cap * 2 : 64;
    while (ed_cap < ed_len + n + 1) ed_cap *= 2;
    ed_buf = realloc(ed_buf, ed_cap);
  }
  memcpy(ed_buf + ed_len, s, n);
  ed_len += n;
  ed_buf[ed_len] = 0;
  ed_caret = count_cps(ed_buf, ed_len);
}
bool plat_edit_composing(void) { return ed_mark != NULL; }
void plat_edit_end_composition(bool commit) {
  if (!ed_mark) return;
  char *m = ed_mark;
  ed_mark = NULL;
  if (commit) ed_append(m, (uint32_t)strlen(m));
  free(m);
}
char *plat_edit_get(uint32_t *n) {
  uint32_t ml = ed_mark ? (uint32_t)strlen(ed_mark) : 0;
  uint32_t tot = ed_len + ml;
  char *r = malloc(tot + 1);
  if (ed_len && ed_buf) memcpy(r, ed_buf, ed_len);
  if (ml) memcpy(r + ed_len, ed_mark, ml);
  r[tot] = 0;
  if (n) *n = tot;
  return r;
}
void plat_edit_set(const char *s, uint32_t n) {
  free(ed_mark);
  ed_mark = NULL;
  ed_set_buf(s ? s : "", n);
  uint32_t cps = count_cps(ed_buf, ed_len);
  if (ed_caret > cps) ed_caret = cps;
}
bool plat_edit_show(uint32_t id, const float box[4], const float clip[4], bool restyle) {
  (void)restyle;
  float x0 = fmaxf(0.f, fmaxf(box[0], clip[0])), y0 = fmaxf(0.f, fmaxf(box[1], clip[1]));
  float x1 = fminf(g_win_w, fminf(box[0] + box[2], clip[0] + clip[2]));
  float y1 = fminf(g_win_h, fminf(box[1] + box[3], clip[1] + clip[3]));
  if (x1 <= x0 || y1 <= y0) return false;
  ed_veiled = false;
  if (!ed_shown) {
    Node *n = &g_nodes[id];
    ed_set_buf(n->text ? n->text : "", n->len);
    free(ed_mark);
    ed_mark = NULL;
    ed_caret = count_cps(ed_buf, ed_len);
    ed_shown = true;
  }
  return true;
}
void plat_edit_hide(void) {
  ed_veiled = g_field != 0;
  if (ed_veiled) return;
  ed_shown = false;
  free(ed_mark);
  ed_mark = NULL;
}
void plat_destroy(uint32_t id) { (void)id; }
void plat_win_open(uint32_t win) {
  const KWin *k = core_win_at(win);
  HlWin *h = &g_hw[win];
  *h = (HlWin){160.f + 40.f * (float)win, 120.f, k->want_w >= 100.f ? k->want_w : 640.f, k->want_h >= 100.f ? k->want_h : 480.f, fmaxf(100.f, k->min_w), fmaxf(100.f, k->min_h), g_hw[0].scale, .visible = true};
  snprintf(h->title, sizeof h->title, "%s", k->title ? k->title : "");
  core_scale(h->scale);
}
void plat_win_change(uint32_t win) {
  const KWin *k = core_win_at(win);
  HlWin *h = &g_hw[win];
  if (k->title) snprintf(h->title, sizeof h->title, "%s", k->title);
  h->min_w = fmaxf(100.f, k->min_w), h->min_h = fmaxf(100.f, k->min_h);
  if (k->resize && k->want_w >= 100.f) h->w = k->want_w;
  if (k->resize && k->want_h >= 100.f) h->h = k->want_h;
}
void plat_win_close(uint32_t win) {
  free(g_hw[win].buf);
  free(g_hw[win].mark);
  g_hw[win] = (HlWin){0};
}
void plat_damage(uint32_t id) { (void)id; }
static uint32_t g_hl_surf_fills, g_hl_surf_texts, g_hl_surf_frames;
#ifdef KUAW_WITH_EXT
static uint32_t g_hl_surf_blits, g_hl_surf_blit_w, g_hl_surf_blit_h, g_hl_surf_nonzero_px, g_hl_surf_hash;
#endif
static char g_hl_surf_last_text[256];
void plat_frame(void) { g_hl_surf_frames++; }
void plat_surface_fill(void *g, float x, float y, float w, float h, uint32_t rgba) {
  (void)g; (void)x; (void)y;
  if (w > 0.f && h > 0.f && (rgba & 255u)) g_hl_surf_fills++;
}
void plat_surface_text(void *g, float x, float y, const char *s, uint32_t n, float cell_w, float size, uint32_t flags, uint32_t rgba) {
  (void)g; (void)x; (void)y; (void)cell_w; (void)size; (void)flags;
  if (s && n && (rgba & 255u)) {
    g_hl_surf_texts++;
    uint32_t cp = n < sizeof g_hl_surf_last_text - 1 ? n : (uint32_t)(sizeof g_hl_surf_last_text - 1);
    memcpy(g_hl_surf_last_text, s, cp);
    g_hl_surf_last_text[cp] = 0;
  }
}
void plat_surface_cell(float size, float *w, float *h) { *w = size * .6f, *h = size * 1.2f; }
#ifdef KUAW_WITH_EXT
static char g_hl_surf_font[128];
static uint8_t *g_mem_clip_png;
static uint32_t g_mem_clip_png_len;
void plat_surface_set_font(const char *family) {
  snprintf(g_hl_surf_font, sizeof g_hl_surf_font, "%s", family ? family : "");
}
uint8_t *plat_clipboard_png(uint32_t *out_len) {
  if (out_len) *out_len = g_mem_clip_png_len;
  if (!g_mem_clip_png || !g_mem_clip_png_len) return NULL;
  uint8_t *out = (uint8_t *)malloc(g_mem_clip_png_len);
  if (out) memcpy(out, g_mem_clip_png, g_mem_clip_png_len);
  else if (out_len) *out_len = 0;
  return out;
}
bool plat_clipboard_set_png(const uint8_t *png, uint32_t len) {
  free(g_mem_clip_png);
  g_mem_clip_png = NULL;
  g_mem_clip_png_len = 0;
  if (!png || !len) return true;
  g_mem_clip_png = (uint8_t *)malloc(len);
  if (!g_mem_clip_png) return false;
  memcpy(g_mem_clip_png, png, len);
  g_mem_clip_png_len = len;
  return true;
}
void plat_surface_blit(void *g, float x, float y, float w, float h, const uint32_t *argb_premul, uint32_t px_w, uint32_t px_h, uint32_t stride_px, float alpha) {
  (void)g; (void)x; (void)y;
  if (!argb_premul || !px_w || !px_h || w <= 0.f || h <= 0.f || alpha <= 0.f) return;
  g_hl_surf_blits++;
  g_hl_surf_blit_w = px_w;
  g_hl_surf_blit_h = px_h;
  uint32_t row_px = stride_px >= px_w ? stride_px : px_w;
  uint32_t nz = 0, h32 = 2166136261u;
  for (uint32_t r = 0; r < px_h; r++) {
    const uint32_t *row = argb_premul + (size_t)r * row_px;
    for (uint32_t c = 0; c < px_w; c++) {
      uint32_t v = row[c];
      if (v) nz++;
      h32 = (h32 ^ v) * 16777619u;
    }
  }
  g_hl_surf_nonzero_px = nz;
  g_hl_surf_hash = h32;
}
#endif

#ifdef KUAW_WITH_EXT
static bool hl_drain_frames(void);
typedef struct HlMainTask {
  struct HlMainTask *next;
  void (*fn)(void *);
  void *ud;
} HlMainTask;
static HlMainTask *g_hl_mhead, **g_hl_mtail = &g_hl_mhead;
#ifdef _WIN32
static DWORD g_hl_main_tid;
static bool hl_ext_is_main(void) { return GetCurrentThreadId() == g_hl_main_tid; }
#else
static pthread_t g_hl_main_tid;
static bool hl_ext_is_main(void) { return pthread_equal(pthread_self(), g_hl_main_tid) != 0; }
#endif
static void *hl_ext_root_view(void) { return NULL; }
static float hl_ext_scale(void) { return g_scale > 0.f ? g_scale : 2.f; }
static float hl_ext_page_scroll(void) { return 0.f; }
static void hl_ext_run_main(void (*fn)(void *), void *ud) {
  if (!fn) return;
  if (hl_ext_is_main()) {
    if (!core_applying()) hl_drain_frames();
    fn(ud);
    return;
  }
  HlMainTask *t = (HlMainTask *)malloc(sizeof *t);
  if (!t) return;
  t->next = NULL;
  t->fn = fn;
  t->ud = ud;
  hl_lock();
  *g_hl_mtail = t;
  g_hl_mtail = &t->next;
  hl_wake();
  hl_unlock();
}
static bool hl_drain_main_tasks(void) {
  bool any = false;
  for (;;) {
    hl_lock();
    HlMainTask *t = g_hl_mhead;
    if (t && !(g_hl_mhead = t->next)) g_hl_mtail = &g_hl_mhead;
    hl_unlock();
    if (!t) break;
    t->fn(t->ud);
    free(t);
    any = true;
  }
  return any;
}
static void hl_pen_box(void *g, const KBox *b) { (void)g; (void)b; }
static void hl_pen_text(void *g, uint32_t id, const float in[4], const char *s, uint32_t n, uint32_t fg, int aln, float al) {
  (void)g; (void)id; (void)in; (void)s; (void)n; (void)fg; (void)aln; (void)al;
}
static void hl_pen_svg(void *g, uint32_t id, float ox, float oy, float k, float lw, uint32_t rgba) {
  (void)g; (void)id; (void)ox; (void)oy; (void)k; (void)lw; (void)rgba;
}
static void hl_pen_image(void *g, uint32_t id, const float in[4], float rad, float al) {
  (void)g; (void)id; (void)in; (void)rad; (void)al;
}
static void hl_pen_path(void *g, const SvgCmd *c, uint32_t n, uint32_t rgba) {
  (void)g; (void)c; (void)n; (void)rgba;
}
static void hl_pen_clip(void *g, const float r[4], float sc, bool scr) { (void)g; (void)r; (void)sc; (void)scr; }
static void hl_pen_unclip(void *g) { (void)g; }
static void hl_pen_xform(void *g, const float m[5], float rot) { (void)g; (void)m; (void)rot; }
static void hl_pen_unxform(void *g, float rot) { (void)g; (void)rot; }
static void hl_paint_window(void) {
  static const KPaintOps ops = {hl_pen_box, hl_pen_text, hl_pen_svg, hl_pen_image, hl_pen_path, hl_pen_clip, hl_pen_unclip, hl_pen_xform, hl_pen_unxform, false};
  core_paint(&ops, NULL, (const float[4]){0.f, 0.f, g_win_w, g_win_h}, g_field);
}
#endif

// ---------- 桌面能力模拟与真实无头异步 HTTP（剪贴板 / 菜单 / 文件对话框完全隔离在进程内）----------
static char *g_mock_menu, *g_mock_dialog, *g_mock_http, *g_mock_share, *g_mock_alert;
static char *g_last_menu, *g_last_http, *g_last_share, *g_last_shell, *g_last_alert, *g_mem_clip, *g_last_tray;
static char g_tray_title[128], g_tray_tip[256];
static uint32_t g_mock_http_code, g_mock_hang_req;
static bool g_mock_http_hang;
typedef struct { bool active; uint32_t mods; char key[24]; } HlGlobalKey;
static HlGlobalKey g_gkeys[GKEY_MAX_SLOTS + 1];
static void hl_render(void);
static void set_str_slot(char **slot, const char *s, uint32_t n) {
  free(*slot);
  *slot = NULL;
  if (!s) return;
  *slot = malloc(n + 1);
  if (n) memcpy(*slot, s, n);
  (*slot)[n] = 0;
}
static bool hl_ieq(const char *a, const char *b) {
  if (!a || !b) return false;
  while (*a && *b && tolower((uint8_t)*a) == tolower((uint8_t)*b)) { a++; b++; }
  return *a == 0 && *b == 0;
}
static void hl_parse_chord(const char *arg, uint32_t *out_mods, char out_key[32]) {
  uint32_t mods = 0;
  const char *p = arg ? arg : "";
  while (*p == ' ') p++;
  for (;;) {
    const char *plus = strchr(p, '+');
    if (!plus || plus == p) break;
    size_t ml = (size_t)(plus - p);
    char mbuf[16] = {0};
    if (ml >= sizeof mbuf) break;
    for (size_t k = 0; k < ml; k++) mbuf[k] = (char)tolower((uint8_t)p[k]);
    if (!strcmp(mbuf, "mod") || !strcmp(mbuf, "primary")) {
#ifdef __APPLE__
      mods |= KMOD_META | KMOD_PRIMARY;
#else
      mods |= KMOD_CTRL | KMOD_PRIMARY;
#endif
    } else if (!strcmp(mbuf, "ctrl") || !strcmp(mbuf, "control")) {
      mods |= KMOD_CTRL;
#ifndef __APPLE__
      mods |= KMOD_PRIMARY;
#endif
    } else if (!strcmp(mbuf, "cmd") || !strcmp(mbuf, "meta")) {
      mods |= KMOD_META;
#ifdef __APPLE__
      mods |= KMOD_PRIMARY;
#endif
    } else if (!strcmp(mbuf, "alt") || !strcmp(mbuf, "opt")) {
      mods |= KMOD_ALT;
    } else if (!strcmp(mbuf, "shift")) {
      mods |= KMOD_SHIFT;
    } else break;
    p = plus + 1;
  }
  snprintf(out_key, 32, "%s", p);
  if (out_key[0] >= 'A' && out_key[0] <= 'Z' && out_key[1] == 0) out_key[0] = (char)(out_key[0] - 'A' + 'a');
  *out_mods = mods;
}
static bool hl_tray_item_ok(const char *spec, const char *want_id) {
  if (!spec || !want_id || !want_id[0]) return false;
  const char *nl0 = strchr(spec, '\n');
  if (!nl0) return false;
  const char *p = nl0 + 1;
  size_t wl = strlen(want_id);
  while (*p) {
    const char *nl = strchr(p, '\n');
    const char *le = nl ? nl : p + strlen(p);
    const char *t1 = memchr(p, '\t', (size_t)(le - p));
    const char *t2 = t1 ? memchr(t1 + 1, '\t', (size_t)(le - (t1 + 1))) : NULL;
    if (t1 && t2 && (size_t)(t1 - p) == wl && !memcmp(p, want_id, wl)) {
      int fl = atoi(t1 + 1);
      return !(fl & (MENU_DISABLED | MENU_SEP));
    }
    p = nl ? nl + 1 : le;
  }
  return false;
}
static bool hl_app_menu_item_ok(const char *spec, const char *want_id) {
  if (!spec || !want_id || !want_id[0]) return false;
  const char *p = spec;
  size_t wl = strlen(want_id);
  while (*p) {
    const char *nl = strchr(p, '\n');
    const char *le = nl ? nl : p + strlen(p);
    const char *t0 = memchr(p, '\t', (size_t)(le - p));
    const char *t1 = t0 ? memchr(t0 + 1, '\t', (size_t)(le - (t0 + 1))) : NULL;
    const char *t2 = t1 ? memchr(t1 + 1, '\t', (size_t)(le - (t1 + 1))) : NULL;
    if (t0 && t1 && t2 && (size_t)(t1 - (t0 + 1)) == wl && !memcmp(t0 + 1, want_id, wl)) {
      int fl = atoi(t1 + 1);
      return !(fl & (MENU_DISABLED | MENU_SEP));
    }
    p = nl ? nl + 1 : le;
  }
  return false;
}
static bool hl_check_wav(const char *s, uint32_t len) {
  if (!s || !len) return false;
  static const char pfx[] = "data:audio/wav;base64,";
  if (len > sizeof(pfx) - 1 && !strncmp(s, pfx, sizeof(pfx) - 1)) {
    uint8_t *raw = NULL;
    uint32_t rlen = 0;
    bool ok = kuaw_base64_decode(s + sizeof(pfx) - 1, len - (sizeof(pfx) - 1), &raw, &rlen) &&
              rlen >= 44 && !memcmp(raw, "RIFF", 4) && !memcmp(raw + 8, "WAVE", 4);
    free(raw);
    return ok;
  }
  char *p = malloc(len + 1);
  memcpy(p, s, len);
  p[len] = 0;
  FILE *f = fopen(p, "rb");
  free(p);
  if (!f) return false;
  uint8_t hdr[12] = {0};
  size_t rd = fread(hdr, 1, 12, f);
  fclose(f);
  return rd == 12 && !memcmp(hdr, "RIFF", 4) && !memcmp(hdr + 8, "WAVE", 4);
}
void plat_cmd(uint32_t req_id, uint32_t cmd, uint32_t a, uint32_t b, const char *s, uint32_t len) {
  if (cmd == CMD_TITLE) {
    snprintf(g_title, sizeof g_title, "%.*s", (int)len, s ? s : "");
    host_emit(EV_REPLY, req_id, 1, "", 0);
    return;
  }
  if (cmd == CMD_CLIP_SET) {
#ifdef KUAW_WITH_EXT
    free(g_mem_clip_png);
    g_mem_clip_png = NULL;
    g_mem_clip_png_len = 0;
#endif
    set_str_slot(&g_mem_clip, s ? s : "", len);
    if (req_id) host_emit(EV_REPLY, req_id, 1, "", 0);
    return;
  }
  if (cmd == CMD_CLIP_GET) {
    const char *c = g_mem_clip ? g_mem_clip : "";
    uint32_t cl = (uint32_t)strlen(c);
    host_emit(EV_REPLY, req_id, cl > 0, c, cl);
    return;
  }
  if (cmd == CMD_MENU) {
    set_str_slot(&g_last_menu, s ? s : "", len);
    if (g_mock_menu) {
      char *m = g_mock_menu;
      g_mock_menu = NULL;
      uint32_t ml = (uint32_t)strlen(m);
      host_emit(EV_REPLY, req_id, ml > 0, m, ml);
      free(m);
    } else host_emit(EV_REPLY, req_id, 0, "", 0);
    return;
  }
  if (cmd == CMD_OPEN_FILE || cmd == CMD_SAVE_FILE) {
    if (g_mock_dialog) {
      char *p = g_mock_dialog;
      g_mock_dialog = NULL;
      uint32_t pl = (uint32_t)strlen(p);
      host_emit(EV_REPLY, req_id, pl > 0, p, pl);
      free(p);
    } else host_emit(EV_REPLY, req_id, 0, "", 0);
    return;
  }
  if (cmd == CMD_SHARE) {
    set_str_slot(&g_last_share, s ? s : "", len);
    bool has_any = false;
    for (uint32_t i = 0; i < len; i++) {
      if (s[i] != '\n' && s[i] != '\t') { has_any = true; break; }
    }
    if (!has_any) {
      host_emit(EV_REPLY, req_id, 0, "", 0);
      return;
    }
    if (g_mock_share) {
      char *m = g_mock_share;
      g_mock_share = NULL;
      if (!strcmp(m, "cancel") || !strcmp(m, "0")) {
        host_emit(EV_REPLY, req_id, 0, "", 0);
      } else {
        host_emit(EV_REPLY, req_id, 1, m, (uint32_t)strlen(m));
      }
      free(m);
    } else {
      const char *act = "headless.share";
      host_emit(EV_REPLY, req_id, 1, act, (uint32_t)strlen(act));
    }
    return;
  }
  if (cmd == CMD_SHELL) {
    bool ok = false;
    const char *tag = a == SHELL_OPEN_URL ? "url" : a == SHELL_OPEN_PATH ? "open" : "reveal";
    if (a == SHELL_OPEN_URL) {
      ok = kuaw_safe_ext_url(s, len);
    } else if ((a == SHELL_OPEN_PATH || a == SHELL_REVEAL_PATH) && s && len > 0 && len < 4096) {
      bool clean = true;
      for (uint32_t i = 0; i < len; i++) if ((uint8_t)s[i] < 0x20u) { clean = false; break; }
      if (clean) {
        char *p = malloc(len + 1);
        memcpy(p, s, len);
        p[len] = 0;
#ifdef _WIN32
        int wn = MultiByteToWideChar(CP_UTF8, 0, p, -1, NULL, 0);
        wchar_t *wp = wn > 0 ? malloc((size_t)wn * sizeof(wchar_t)) : NULL;
        if (wp) { MultiByteToWideChar(CP_UTF8, 0, p, -1, wp, wn); ok = GetFileAttributesW(wp) != INVALID_FILE_ATTRIBUTES; free(wp); }
#else
        ok = access(p, F_OK) == 0;
#endif
        free(p);
      }
    }
    size_t rl = strlen(tag) + 4 + len;
    char *rec = malloc(rl + 1);
    int hn = snprintf(rec, rl + 1, "%s:%d\t", tag, ok ? 1 : 0);
    if (len && s) memcpy(rec + hn, s, len);
    rec[hn + (int)len] = 0;
    set_str_slot(&g_last_shell, rec, (uint32_t)(hn + (int)len));
    free(rec);
    host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
    return;
  }
  if (cmd == CMD_ALERT) {
    const char *kind = a == ALERT_NOTIFY ? "notify" : "modal";
    size_t rl = strlen(kind) + 16 + len;
    char *rec = malloc(rl + 1);
    int hn = snprintf(rec, rl + 1, "%s:%u\n", kind, b);
    if (len && s) memcpy(rec + hn, s, len);
    rec[hn + (int)len] = 0;
    set_str_slot(&g_last_alert, rec, (uint32_t)(hn + (int)len));
    free(rec);
    uint32_t ok = 1u;
    if (a == ALERT_MODAL && g_mock_alert) {
      char *m = g_mock_alert;
      g_mock_alert = NULL;
      if (!strcmp(m, "0") || !strcmp(m, "cancel") || !strcmp(m, "false")) ok = 0u;
      free(m);
    }
    host_emit(EV_REPLY, req_id, ok, "", 0);
    return;
  }
  if (cmd == CMD_WS) {
    kuaw_ws_cmd(a, b, s, len);
    return;
  }
  if (cmd == CMD_HTTP_ABORT) {
    bool ok = false;
    if (a && g_mock_hang_req == a) {
      g_mock_hang_req = 0;
      ok = true;
    } else {
      ok = kuaw_http_abort(a);
    }
    host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
    return;
  }
  if (cmd == CMD_HTTP_STREAM) {
    set_str_slot(&g_last_http, s ? s : "", len);
    if (g_mock_http) {
      char *m = g_mock_http;
      uint32_t code = g_mock_http_code;
      bool hang = g_mock_http_hang;
      g_mock_http = NULL;
      g_mock_http_code = 0;
      g_mock_http_hang = false;
      const char *sep = strstr(m, "\n\n");
      size_t hlen = sep ? (size_t)(sep - m) : 0;
      const char *body = sep ? sep + 2 : m;
      size_t blen = strlen(body);
      host_emit(EV_HTTP_STREAM, req_id, code >= 100 ? code : 200u, m, (uint32_t)hlen);
      for (size_t off = 0; off < blen; off += 5) {
        size_t part = blen - off < 5 ? blen - off : 5;
        char b64[16];
        size_t enc_n = kuaw_base64_encode((const uint8_t *)body + off, part, b64);
        host_emit(EV_HTTP_STREAM, req_id, 1u, b64, (uint32_t)enc_n);
      }
      if (hang) g_mock_hang_req = req_id;
      else host_emit(EV_HTTP_STREAM, req_id, 2u, "", 0);
      free(m);
    } else {
      kuaw_http_stream(req_id, a, s, len);
    }
    return;
  }
  if (cmd == CMD_HTTP) {
    set_str_slot(&g_last_http, s ? s : "", len);
    if (g_mock_http) {
      char *m = g_mock_http;
      uint32_t code = g_mock_http_code;
      g_mock_http = NULL;
      g_mock_http_code = 0;
      host_emit(EV_REPLY, req_id, code, m, (uint32_t)strlen(m));
      free(m);
    } else {
      kuaw_http_async(req_id, a, s, len);
    }
    return;
  }
  if (cmd == CMD_TRAY) {
    g_tray_title[0] = 0;
    g_tray_tip[0] = 0;
    if (a & TRAY_ENABLE) {
      g_tray_flags = a & (TRAY_ENABLE | TRAY_CLOSE_HIDE);
      set_str_slot(&g_last_tray, s ? s : "", len);
      const char *p0 = g_last_tray ? g_last_tray : "";
      const char *nl0 = strchr(p0, '\n');
      const char *le0 = nl0 ? nl0 : p0 + strlen(p0);
      const char *tb = memchr(p0, '\t', (size_t)(le0 - p0));
      if (tb) {
        snprintf(g_tray_title, sizeof g_tray_title, "%.*s", (int)(tb - p0), p0);
        snprintf(g_tray_tip, sizeof g_tray_tip, "%.*s", (int)(le0 - (tb + 1)), tb + 1);
      } else {
        snprintf(g_tray_title, sizeof g_tray_title, "%.*s", (int)(le0 - p0), p0);
      }
    } else {
      g_tray_flags = 0;
      set_str_slot(&g_last_tray, NULL, 0);
    }
    host_emit(EV_REPLY, req_id, 1, "", 0);
    return;
  }
  if (cmd == CMD_GLOBAL_KEY) {
    if (a == 0) {
      memset(g_gkeys, 0, sizeof g_gkeys);
      host_emit(EV_REPLY, req_id, 1, "", 0);
    } else if (a <= GKEY_MAX_SLOTS) {
      if ((b & GKEY_REG_BIT) && len > 0 && s) {
        g_gkeys[a].active = true;
        g_gkeys[a].mods = b & ~GKEY_REG_BIT;
        snprintf(g_gkeys[a].key, sizeof g_gkeys[a].key, "%.*s", (int)len, s);
      } else {
        memset(&g_gkeys[a], 0, sizeof g_gkeys[a]);
      }
      host_emit(EV_REPLY, req_id, 1, "", 0);
    } else {
      host_emit(EV_REPLY, req_id, 0, "", 0);
    }
    return;
  }
  if (cmd == CMD_WINDOW) {
    char wbuf[96];
    if (a == WIN_OP_GET) {
      int n = b ? snprintf(wbuf, sizeof wbuf, "%.0f,%.0f,%.0f,%.0f,%d,%d,%d,%u", g_win_x, g_win_y, g_win_w, g_win_h, g_win_visible ? 1 : 0, g_win_maximized ? 1 : 0, g_win_fullscreen ? 1 : 0, g_win_titlebar)
                : snprintf(wbuf, sizeof wbuf, "%.0f,%.0f,%.0f,%.0f,%d,%d", g_win_x, g_win_y, g_win_w, g_win_h, g_win_visible ? 1 : 0, g_win_maximized ? 1 : 0);
      host_emit(EV_REPLY, req_id, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
      return;
    }
    if (a == WIN_OP_SET_BOUNDS) {
      char tmp[128] = {0};
      snprintf(tmp, sizeof tmp, "%.*s", (int)len, s ? s : "");
      float to[4] = {NAN, NAN, g_win_w, g_win_h};
      kuaw_parse_nums(tmp, to, 4);
      float fx = to[0], fy = to[1], fw = to[2], fh = to[3];
      if (isfinite(fx) && fx > -1e8f) g_win_x = fx;
      if (isfinite(fy) && fy > -1e8f) g_win_y = fy;
      if (isfinite(fw) && fw >= 100.f) g_win_w = fmaxf(g_min_w, fw);
      if (isfinite(fh) && fh >= 100.f) g_win_h = fmaxf(g_min_h, fh);
      hl_render();
      int n = snprintf(wbuf, sizeof wbuf, "%.0f,%.0f,%.0f,%.0f,%d,%d", g_win_x, g_win_y, g_win_w, g_win_h, g_win_visible ? 1 : 0, g_win_maximized ? 1 : 0);
      host_emit(EV_REPLY, req_id, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
      return;
    }
    if (a == WIN_OP_SHOW) { g_win_visible = true; g_win_minimized = false; host_emit(EV_REPLY, req_id, 1, "", 0); return; }
    if (a == WIN_OP_HIDE) { g_win_visible = false; host_emit(EV_REPLY, req_id, 1, "", 0); return; }
    if (a == WIN_OP_MINIMIZE) { g_win_minimized = true; host_emit(EV_REPLY, req_id, 1, "", 0); return; }
    if (a == WIN_OP_MAXIMIZE) { g_win_maximized = true; g_win_minimized = false; host_emit(EV_REPLY, req_id, 1, "", 0); return; }
    if (a == WIN_OP_RESTORE) { g_win_maximized = false; g_win_minimized = false; host_emit(EV_REPLY, req_id, 1, "", 0); return; }
    if (a == WIN_OP_QUIT) { g_tray_flags = 0; g_win_visible = false; host_emit(EV_REPLY, req_id, 1, "", 0); return; }
    if (a == WIN_OP_SET_BACKDROP) { g_backdrop = b; host_emit(EV_REPLY, req_id, 1, "", 0); return; }
    if (a == WIN_OP_CENTER) {
      g_win_x = roundf((1440.f - g_win_w) * 0.5f);
      g_win_y = roundf((900.f - g_win_h) * 0.5f);
      int n = snprintf(wbuf, sizeof wbuf, "%.0f,%.0f,%.0f,%.0f,%d,%d", g_win_x, g_win_y, g_win_w, g_win_h, g_win_visible ? 1 : 0, g_win_maximized ? 1 : 0);
      host_emit(EV_REPLY, req_id, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
      return;
    }
    if (a == WIN_OP_ALWAYS_ON_TOP) { g_win_topmost = b != 0; host_emit(EV_REPLY, req_id, 1, "", 0); return; }
    if (a == WIN_OP_TITLEBAR) { g_win_titlebar = b; host_emit(EV_REPLY, req_id, 1, "", 0); return; }
    if (a == WIN_OP_FULLSCREEN) { g_win_fullscreen = (b == 2u) ? !g_win_fullscreen : (b == 1u); host_emit(EV_REPLY, req_id, 1, "", 0); return; }
    if (a == WIN_OP_START_DRAG) { g_win_drags++; host_emit(EV_REPLY, req_id, 1, "", 0); return; }
    if (a == WIN_OP_MIN_SIZE) {
      char tmp[64] = {0};
      snprintf(tmp, sizeof tmp, "%.*s", (int)len, s ? s : "");
      float m[2];
      if (kuaw_parse_nums(tmp, m, 2) == 2 && isfinite(m[0]) && isfinite(m[1])) {
        g_min_w = fmaxf(100.f, m[0]);
        g_min_h = fmaxf(80.f, m[1]);
        if (g_win_w < g_min_w || g_win_h < g_min_h) {
          g_win_w = fmaxf(g_win_w, g_min_w);
          g_win_h = fmaxf(g_win_h, g_min_h);
          hl_render();
        }
        host_emit(EV_REPLY, req_id, 1, "", 0);
      } else host_emit(EV_REPLY, req_id, 0, "", 0);
      return;
    }
    host_emit(EV_REPLY, req_id, 0, "", 0);
    return;
  }
  if (cmd == CMD_APP) {
    if (a == APP_OP_BACK) {
      g_app_backs++;
      return;
    }
    if (a == APP_OP_BADGE) {
      snprintf(g_app_badge, sizeof g_app_badge, "%.*s", (int)len, s ? s : "");
      host_emit(EV_REPLY, req_id, 1, "", 0);
      return;
    }
    if (a == APP_OP_ATTENTION) {
      g_app_attentions += b ? 2u : 1u;
      host_emit(EV_REPLY, req_id, 1, "", 0);
      return;
    }
    if (a == APP_OP_ICON) {
      if (!len) {
        g_app_icon_bytes = 0;
        host_emit(EV_REPLY, req_id, 1, "", 0);
        return;
      }
      Img *im = image_load(s, len, IMG_FIT_CONTAIN, 0.f, 0.f, 0);
      bool ok = im && im->fmt != IMG_FMT_NONE && im->size > 0;
      if (ok) g_app_icon_bytes = im->size;
      image_free(im);
      host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
      return;
    }
    if (a == APP_OP_SOUND) {
      bool ok = hl_check_wav(s, len);
      if (ok) {
        g_app_sounds++;
        g_last_sound_vol = b;
      }
      host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
      return;
    }
    if (a == APP_OP_MENU) {
      set_str_slot(&g_app_menu_spec, s ? s : "", len);
      host_emit(EV_REPLY, req_id, 1, "", 0);
      return;
    }
    host_emit(EV_REPLY, req_id, 0, "", 0);
    return;
  }
  host_emit(EV_REPLY, req_id, 0, "", 0);
}

// ---------- 帧队列与子进程管道 ----------
typedef struct Q {
  struct Q *next;
  size_t n;
  uint8_t b[];
} Q;
static Q *qh, **qt = &qh;
#ifndef _WIN32
static int g_child_gone;
static pid_t g_child_pid;
static int g_evfd = -1, g_frfd = -1;
#endif

void host_submit(const uint8_t *b, size_t n) {
  Q *q = malloc(sizeof *q + n);
  q->next = NULL;
  q->n = n;
  if (n) memcpy(q->b, b, n);
  hl_lock();
  *qt = q;
  qt = &q->next;
  hl_wake();
  hl_unlock();
}

void host_emit(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  g_anim_done += kind == EV_ANIM_DONE;
#ifndef _WIN32
  if (g_evfd >= 0) {
    uint32_t h[4] = {kind, node, seq, n};
    ssize_t w1 = write(g_evfd, h, 16);
    ssize_t w2 = n ? write(g_evfd, s, n) : 0;
    (void)w1;
    (void)w2;
    return;
  }
#endif
  js_event(kind, node, seq, s, n);
}

#ifndef _WIN32
static bool read_all_fd(int fd, void *p, size_t n) {
  for (ssize_t r; n; p = (char *)p + r, n -= (size_t)r)
    if ((r = read(fd, p, n)) <= 0) return false;
  return true;
}
static void *child_reader(void *x) {
  (void)x;
  uint32_t n;
  while (read_all_fd(g_frfd, &n, 4)) {
    if (n > MAX_FRAME) break;
    uint8_t *b = malloc((size_t)n + 1);
    bool ok = read_all_fd(g_frfd, b, n);
    if (ok) host_submit(b, n);
    free(b);
    if (!ok) break;
  }
  hl_lock();
  g_child_gone = 1;
  hl_wake();
  hl_unlock();
  return NULL;
}
static bool spawn_child_posix(char **argv) {
  int e[2], w[2];
  if (pipe(e) || pipe(w)) return false;
  int hi[2] = {fcntl(e[0], F_DUPFD, 50), fcntl(w[1], F_DUPFD, 50)};
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, hi[0], 0);
  posix_spawn_file_actions_adddup2(&fa, 2, 1);
  posix_spawn_file_actions_adddup2(&fa, 2, 2);
  posix_spawn_file_actions_adddup2(&fa, hi[1], 3);
  posix_spawnattr_t at;
  posix_spawnattr_init(&at);
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
  posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);
#endif
  int r = posix_spawnp(&g_child_pid, argv[0], &fa, &at, argv, hl_environ());
  if (r) {
    fprintf(stderr, "启动子进程失败: %s: %s\n", argv[0], strerror(r));
    return false;
  }
  close(e[0]);
  close(w[1]);
  close(hi[0]);
  close(hi[1]);
  g_evfd = e[1];
  g_frfd = w[0];
#ifdef F_SETNOSIGPIPE
  fcntl(g_evfd, F_SETNOSIGPIPE, 1);
#endif
  pthread_t t;
  pthread_create(&t, NULL, child_reader, NULL);
  pthread_detach(t);
  return true;
}
#endif

static KDamage g_last_dmg;
static uint32_t g_dmg_batches, g_dmg_fulls;
static double g_dmg_area_sum, g_dmg_vp_sum;
static void hl_flush_damage(void) {
  KDamage dmg;
  if (!core_take_damage(g_win_w, g_win_h, &dmg)) return;
  g_last_dmg = dmg;
  g_dmg_batches++;
  if (dmg.full) g_dmg_fulls++;
  double a = 0.0;
  for (uint32_t i = 0; i < dmg.count; i++) a += (double)dmg.rects[i][2] * dmg.rects[i][3];
  g_dmg_area_sum += a;
  g_dmg_vp_sum += (double)g_win_w * g_win_h;
}
static double elapsed_ms(uint64_t t0) { return (double)(kuaw_now() - t0) / 1e6; }
static void hl_render(void) {
  if (core_animating()) core_anim_tick(g_vclock, NULL);
  uint64_t t = kuaw_now();
  g_measured = 0;
  g_fi.laid = false;
  IN_WIN(core_win());
  EACH_WIN(i) {
    if (core_layout(g_win_w, g_win_h)) g_fi.laid = true;
    field_sync();
#ifdef KUAW_WITH_EXT
    core_surface_sync();
    kuaw_ext_ui_sync();
#endif
    hl_flush_damage();
  }
  g_fi.measured = g_measured;
  g_fi.layout_ms = elapsed_ms(t);
  g_fi.draw_ms = 0.0;
  g_draws++;
}
/** 把虚拟时钟推进到 to，按 120 帧一秒的步子走，和真窗口里一样每一步都重排 */
static void hl_advance(uint64_t to) {
  const uint64_t frame = 8333333ull;
  while (core_animating() && g_vclock < to) {
    bool nl = false;
    g_vclock = to - g_vclock > frame ? g_vclock + frame : to;
    core_anim_tick(g_vclock, &nl);
    if (nl) hl_render();
    else {
      IN_WIN(core_win());
      EACH_WIN(i) {
        field_sync();
        hl_flush_damage();
      }
    }
  }
  g_vclock = to;
}
static bool hl_drain_frames(void) {
  bool any = false;
  for (;;) {
    hl_lock();
    Q *q = qh;
    if (q && !(qh = q->next)) qt = &qh;
    hl_unlock();
    if (!q) break;
    FrameInfo f;
    memset(&f, 0, sizeof f);
    uint64_t t = kuaw_now();
    const char *e = core_apply(q->b, q->n, &f);
    f.decode_ms = elapsed_ms(t);
    g_fi = f;
    g_frames++;
    if (e) {
      fprintf(stderr, "拒收一帧: %s\n", e);
      g_rejects++;
    }
    free(q);
    any = true;
  }
  if (any) {
    if (core_animating()) core_anim_tick(g_vclock, NULL); // 刚来的动画从此刻开始计时
    hl_render();
    g_t_done = kuaw_now();
  }
  return any;
}
static bool hl_drain(void) {
  bool any = hl_drain_frames();
#ifdef KUAW_WITH_EXT
  if (hl_drain_main_tasks()) {
    hl_render();
    any = true;
  }
  if (qh && hl_drain_frames()) any = true;
#endif
#ifndef _WIN32
  if (g_child_gone && !qh) {
    int st = 0;
    if (g_child_pid) waitpid(g_child_pid, &st, 0);
    exit(WIFEXITED(st) ? WEXITSTATUS(st) : 1);
  }
#endif
  return any;
}
static void hl_pump(int ms) {
  uint64_t t0 = kuaw_now(), v0 = g_vclock, span = (uint64_t)(ms > 0 ? ms : 0) * 1000000ull, end = t0 + span;
  hl_drain();
  for (;;) {
    uint64_t now = kuaw_now();
    if (now >= end) break;
    int left = (int)((end - now + 999999ull) / 1000000ull);
    if (left > 10) left = 10;
    hl_lock();
#ifdef KUAW_WITH_EXT
    if (!qh && !g_hl_mhead) hl_wait_ms(left);
#else
    if (!qh) hl_wait_ms(left);
#endif
    hl_unlock();
    hl_drain();
    now = kuaw_now();
    if (now < end) hl_advance(v0 + (now - t0));
  }
  hl_advance(v0 + span); // 正好推进 ms 毫秒：实际多睡的那点不算
  hl_drain();
}
static bool hl_wait_frame(uint32_t prev_frames, double sec) {
  uint64_t t0 = kuaw_now(), v0 = g_vclock, end = t0 + (uint64_t)(sec * 1e9);
  for (;;) {
    hl_drain();
    if (g_frames > prev_frames) return true;
    uint64_t now = kuaw_now();
    if (now >= end) return false;
    if (now - t0 > 60000000ull) hl_advance(v0 + (now - t0)); // 等了 60 毫秒还没有帧：业务可能在等动画播完才回，时钟得走起来
    int left = (int)((end - now + 999999ull) / 1000000ull);
    if (left > 15) left = 15;
    hl_lock();
    if (!qh) hl_wait_ms(left);
    hl_unlock();
  }
}

// ---------- 节点检索与 JSON 输出工具 ----------
static bool hl_live(uint32_t i) {
  if (!i || i >= g_cap || !g_nodes[i].used) return false;
  if (core_inert(i)) return false; // 正在退场的不算
  while (g_nodes[i].parent) i = g_nodes[i].parent;
  return i == g_kw->root;
}
static uint32_t hl_find(const char *s, bool part) {
  uint32_t fallback = 0;
  for (uint32_t i = 1; i < g_cap; i++) {
    if (!g_nodes[i].used || !g_nodes[i].text || !hl_live(i)) continue;
    bool match = part ? strstr(g_nodes[i].text, s) != NULL : !strcmp(g_nodes[i].text, s);
    if (!match) continue;
    float b[4], c[4];
    if (core_box(i, b, c)) {
      float ix0 = fmaxf(b[0], c[0]), iy0 = fmaxf(b[1], c[1]);
      float ix1 = fminf(b[0] + b[2], c[0] + c[2]), iy1 = fminf(b[1] + b[3], c[1] + c[3]);
      if (ix1 > ix0 && iy1 > iy0) return i;
    }
    if (!fallback) fallback = i;
  }
  return fallback;
}
static uint32_t hl_kind(int k) {
  for (uint32_t i = 1; i < g_cap; i++)
    if (hl_live(i) && g_nodes[i].kind == k && !(g_nodes[i].flags & NF_HIDE)) return i;
  return 0;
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

static void hl_click_xy(float x, float y) {
  uint32_t id = 0;
  bool nl = false;
  int act = core_pointer_down(x, y, &id, &nl);
  if (act == DOWN_INPUT) {
    field_enter(id);
    hl_render();
    return;
  }
  hl_render();
  core_pointer_up(x, y);
  hl_render();
}
static bool hl_press_node(uint32_t id) {
  float b[4], c[4];
  if (!id || !core_box(id, b, c)) return false;
  float ix0 = fmaxf(b[0], c[0]), iy0 = fmaxf(b[1], c[1]);
  float ix1 = fminf(b[0] + b[2], c[0] + c[2]), iy1 = fminf(b[1] + b[3], c[1] + c[3]);
  if (ix1 <= ix0 || iy1 <= iy0) return false;
  hl_click_xy(ix0 + fminf(ix1 - ix0, 20.f) * 0.5f, (iy0 + iy1) * 0.5f);
  return true;
}

static void jstr_n(const char *s, size_t n) {
  fputc('"', stdout);
  for (size_t i = 0; i < n; i++) {
    uint8_t c = (uint8_t)s[i];
    if (c == '"') fputs("\\\"", stdout);
    else if (c == '\\') fputs("\\\\", stdout);
    else if (c == '\b') fputs("\\b", stdout);
    else if (c == '\f') fputs("\\f", stdout);
    else if (c == '\n') fputs("\\n", stdout);
    else if (c == '\r') fputs("\\r", stdout);
    else if (c == '\t') fputs("\\t", stdout);
    else if (c < 0x20) fprintf(stdout, "\\u%04x", c);
    else fputc(c, stdout);
  }
  fputc('"', stdout);
}
static void jstr(const char *s) { jstr_n(s ? s : "", s ? strlen(s) : 0); }

static void dump_walk(uint32_t id, int *cnt) {
  Node *n = &g_nodes[id];
  if (node_gone(n)) return;
  if (n->kind == K_INPUT) {
    if ((*cnt)++) fputc(',', stdout);
    if (is_pass_input(n)) {
      uint32_t ml = 0;
      char *m = core_mask_alloc(n->text ? n->text : "", n->len, "\xE2\x80\xA2", &ml);
      char *tmp = malloc(ml + 4);
      memcpy(tmp, "\xE2\x8C\xA8", 3);
      memcpy(tmp + 3, m, ml);
      jstr_n(tmp, ml + 3);
      free(tmp);
      free(m);
    } else {
      uint32_t tl = n->text ? n->len : 0;
      char *tmp = malloc(tl + 4);
      memcpy(tmp, "\xE2\x8C\xA8", 3);
      if (tl) memcpy(tmp + 3, n->text, tl);
      jstr_n(tmp, tl + 3);
      free(tmp);
    }
  } else if (n->text) {
    if ((*cnt)++) fputc(',', stdout);
    jstr_n(n->text, n->len);
  }
  for (uint32_t c = n->first; c; c = g_nodes[c].next) dump_walk(c, cnt);
}

// 整棵树逐节点输出：[层级, 种类, 标记, x, y, w, h, 文字色, 底色, 边框色, 文字]。不带节点编号和样式编号，两种写法的界面可以直接比
static void tree_walk(uint32_t id, int depth, int *cnt) {
  Node *n = &g_nodes[id];
  const KStyle *s = style_of(n);
  fprintf(stdout, "%s[%d,%u,%u,%.2f,%.2f,%.2f,%.2f,\"%08x\",\"%08x\",\"%08x\",", (*cnt)++ ? "," : "", depth, n->kind, n->flags, n->x, n->y, n->w, n->h, s->fg, s->bg, s->border);
  if (n->text && !is_pass_input(n)) jstr_n(n->text, n->len);
  else fputs("null", stdout);
  fputc(']', stdout);
  for (uint32_t c = n->first; c; c = g_nodes[c].next) tree_walk(c, depth + 1, cnt);
}

static void print_frame_info(uint64_t t0) {
  double tot = g_t_done >= t0 ? (double)(g_t_done - t0) / 1e6 : elapsed_ms(t0);
  fprintf(stdout, "{\"ok\":true,\"js\":%.4f,\"bytes\":%u,\"ops\":%u,\"decode\":%.4f,\"layout\":%.4f,\"draw\":%.4f,\"laid\":%s,\"measured\":%u,\"total\":%.4f,\"live\":%u}\n",
          g_fi.cpu_ns / 1e6, g_fi.bytes, g_fi.ops, g_fi.decode_ms, g_fi.layout_ms, g_fi.draw_ms, g_fi.laid ? "true" : "false", g_fi.measured, tot, g_live);
}

static int split_words(char *buf, char **out, int max_w) {
  int n = 0;
  char *p = buf;
  while (*p && n < max_w) {
    while (*p == ' ') p++;
    if (!*p) break;
    out[n++] = p;
    while (*p && *p != ' ') p++;
    if (*p == ' ') *p++ = 0;
  }
  return n;
}

/** 读一个字符。kuaw dev 和宿主共用一个标准输入，那边的 Node 随时可能把它改成非阻塞；
 *  这时"暂时没有数据"和"输入结束"都返回 EOF，不分开的话宿主会莫名其妙地退出 */
static int next_char(void) {
  for (;;) {
    int ch = fgetc(stdin);
#ifndef _WIN32
    if (ch == EOF && ferror(stdin) && errno == EAGAIN) {
      clearerr(stdin);
      struct pollfd p = {0, POLLIN, 0};
      poll(&p, 1, -1);
      continue;
    }
#endif
    return ch;
  }
}
static void run_cmd(const char *line) {
  const char *sp = strchr(line, ' ');
  size_t clen = sp ? (size_t)(sp - line) : strlen(line);
  char cmd[32] = {0};
  if (clen >= sizeof cmd) clen = sizeof cmd - 1;
  memcpy(cmd, line, clen);
  const char *arg = sp ? sp + 1 : "";

  char *wbuf = strdup(arg);
  char *w[16] = {0};
  int nw = split_words(wbuf, w, 16);

  hl_drain();
  uint32_t f0 = g_frames;
  uint64_t t0 = kuaw_now();

  if (!strcmp(cmd, "start")) {
    bool ok = hl_wait_frame(0, 20.0);
    double ms = g_t_done >= g_t0_boot ? (double)(g_t_done - g_t0_boot) / 1e6 : elapsed_ms(g_t0_boot);
    fprintf(stdout, "{\"ok\":%s,\"ms\":%.3f,\"live\":%u,\"ops\":%u,\"bytes\":%u,\"decode\":%.4f,\"layout\":%.4f,\"draw\":%.4f,\"title\":",
            ok ? "true" : "false", ms, g_live, g_fi.ops, g_fi.bytes, g_fi.decode_ms, g_fi.layout_ms, g_fi.draw_ms);
    jstr(g_title);
    fprintf(stdout, ",\"w\":%.0f,\"h\":%.0f}\n", g_win_w, g_win_h);
    goto done;
  }
  if (!strcmp(cmd, "post") || !strcmp(cmd, "ask")) {
    int kind = nw > 0 ? atoi(w[0]) : 0, node = nw > 1 ? atoi(w[1]) : 0, seq = nw > 2 ? atoi(w[2]) : 0;
    const char *s = "";
    const char *p = arg;
    for (int k = 0; k < 3 && *p; k++) {
      while (*p == ' ') p++;
      while (*p && *p != ' ') p++;
    }
    if (*p == ' ') s = p + 1;
    host_emit((uint32_t)kind, (uint32_t)node, (uint32_t)seq, s, (uint32_t)strlen(s));
    if (!strcmp(cmd, "post")) fputs("{\"ok\":true}\n", stdout);
    else if (hl_wait_frame(f0, 5.0)) print_frame_info(t0);
    else fputs("{\"ok\":false}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "click") || !strcmp(cmd, "clickasync") || !strcmp(cmd, "clickmod")) {
    uint32_t mods = 0;
    const char *target = arg;
    if (!strcmp(cmd, "clickmod")) {
      if (nw < 2) { fputs("{\"ok\":false}\n", stdout); goto done; }
      const char *m0 = w[0];
      for (const char *q = m0; *q;) {
        const char *pl = strchr(q, '+');
        size_t ml = pl ? (size_t)(pl - q) : strlen(q);
        char mb[8] = {0};
        if (ml < sizeof mb) {
          for (size_t mi = 0; mi < ml; mi++) mb[mi] = (char)tolower((uint8_t)q[mi]);
        }
        if (!strcmp(mb, "shift")) mods |= KMOD_SHIFT;
        else if (!strcmp(mb, "mod") || !strcmp(mb, "cmd")) {
#ifdef __APPLE__
          mods |= KMOD_META | KMOD_PRIMARY;
#else
          mods |= KMOD_CTRL | KMOD_PRIMARY;
#endif
        } else if (!strcmp(mb, "ctrl")) {
          mods |= KMOD_CTRL;
#ifndef __APPLE__
          mods |= KMOD_PRIMARY;
#endif
        } else if (!strcmp(mb, "meta")) {
          mods |= KMOD_META;
#ifdef __APPLE__
          mods |= KMOD_PRIMARY;
#endif
        } else if (!strcmp(mb, "alt")) mods |= KMOD_ALT;
        if (!pl) break;
        q = pl + 1;
      }
      const char *sp1 = strchr(arg, ' ');
      while (sp1 && *sp1 == ' ') sp1++;
      target = sp1 ? sp1 : "";
    }
    uint32_t i = hl_find(target, false);
    core_set_mods(mods);
    bool pressed = hl_press_node(i);
    core_set_mods(0);
    if (!pressed) {
      fputs("{\"ok\":false,\"why\":\"没有这段文字，或者看不见\"}\n", stdout);
      goto done;
    }
    if (!strcmp(cmd, "clickasync")) fputs("{\"ok\":true}\n", stdout);
    else if (hl_wait_frame(f0, 20.0)) print_frame_info(t0);
    else fputs("{\"ok\":false}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "rclick")) {
    uint32_t i = hl_find(arg, false);
    if (!i) i = hl_find(arg, true);
    float b[4], k[4];
    if (!i || !core_box(i, b, k)) { fputs("{\"ok\":false}\n", stdout); goto done; }
    bool sent = core_context(b[0] + fminf(b[2], 20.f) * 0.5f, b[1] + b[3] * 0.5f);
    fprintf(stdout, "{\"ok\":%s}\n", sent ? "true" : "false");
    goto done;
  }
  if (!strcmp(cmd, "rclickxy")) {
    float x = nw > 0 ? (float)atof(w[0]) : 0.f, y = nw > 1 ? (float)atof(w[1]) : 0.f;
    bool sent = core_context(x, y);
    fprintf(stdout, "{\"ok\":%s}\n", sent ? "true" : "false");
    goto done;
  }
  if (!strcmp(cmd, "move") || !strcmp(cmd, "hover")) {
    float x = 0.f, y = 0.f;
    if (!strcmp(cmd, "hover")) {
      uint32_t i = hl_find(arg, false);
      float b[4], k[4];
      if (!i || !core_box(i, b, k)) { fputs("{\"ok\":false}\n", stdout); goto done; }
      x = b[0] + fminf(b[2], 20.f) * 0.5f;
      y = b[1] + b[3] * 0.5f;
    } else {
      x = nw > 0 ? (float)atof(w[0]) : 0.f;
      y = nw > 1 ? (float)atof(w[1]) : 0.f;
    }
    bool nl = false;
    if (core_pointer_move(x, y, &nl) || nl) hl_render();
    fprintf(stdout, "{\"ok\":true,\"cursor\":%d,\"hot\":%u}\n", core_cursor(x, y), g_hot_leaf);
    goto done;
  }
  if (!strcmp(cmd, "leave")) {
    core_pointer_leave();
    hl_render();
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "mousedown") || !strcmp(cmd, "mouseup")) { // 分开发，中间才能插别的：看一眼画面、按 Esc、滚滚轮
    float x = nw > 0 ? (float)atof(w[0]) : 0.f, y = nw > 1 ? (float)atof(w[1]) : 0.f;
    uint32_t id = 0;
    bool nl = false;
    int act = 0;
    if (cmd[5] == 'd') act = core_pointer_down(x, y, &id, &nl);
    else core_pointer_up(x, y);
    hl_render();
    fprintf(stdout, "{\"ok\":true,\"act\":%d,\"id\":%u}\n", act, id);
    goto done;
  }
  if (!strcmp(cmd, "drag")) {
    float x0 = nw > 0 ? (float)atof(w[0]) : 0.f, y0 = nw > 1 ? (float)atof(w[1]) : 0.f;
    float x1 = nw > 2 ? (float)atof(w[2]) : 0.f, y1 = nw > 3 ? (float)atof(w[3]) : 0.f;
    int steps = nw > 4 && atoi(w[4]) > 1 ? atoi(w[4]) : 8;
    uint32_t id = 0;
    bool nl = false;
    int act = core_pointer_down(x0, y0, &id, &nl);
    hl_render();
    for (int i = 1; i <= steps; i++) {
      float t = (float)i / (float)steps;
      core_pointer_move(x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, &nl);
      hl_render();
    }
    core_pointer_up(x1, y1);
    hl_render();
    fprintf(stdout, "{\"ok\":true,\"act\":%d,\"id\":%u}\n", act, id);
    goto done;
  }
  if (!strcmp(cmd, "wheel")) {
    float x = nw > 0 ? (float)atof(w[0]) : 0.f, y = nw > 1 ? (float)atof(w[1]) : 0.f, dy = nw > 2 ? (float)atof(w[2]) : 0.f;
    bool moved = core_wheel(x, y, dy);
    if (moved) hl_render();
    fprintf(stdout, "{\"ok\":%s}\n", moved ? "true" : "false");
    goto done;
  }
  if (!strcmp(cmd, "box")) { // 这段文字此刻画在哪，动画挪开的也算进去
    uint32_t i = hl_find(arg, false);
    float b[4] = {0}, k[4];
    bool ok = i && core_box(i, b, k);
    fprintf(stdout, "{\"ok\":%s,\"x\":%.2f,\"y\":%.2f,\"w\":%.2f,\"h\":%.2f}\n", ok ? "true" : "false", b[0], b[1], b[2], b[3]);
    goto done;
  }
  if (!strcmp(cmd, "hit")) {
    uint32_t i = hl_find(arg, false), l = 0;
    float b[4], k[4];
    if (!i || !core_box(i, b, k)) { fputs("{\"ok\":false}\n", stdout); goto done; }
    uint32_t h = core_hit(b[0] + 2.f, b[1] + 2.f, &l);
    fputs("{\"ok\":true,\"text\":", stdout);
    jstr(h && g_nodes[h].text ? g_nodes[h].text : "");
    fprintf(stdout, ",\"self\":%s}\n", h == i ? "true" : "false");
    goto done;
  }
  if (!strcmp(cmd, "frame")) {
    if (hl_wait_frame(f0, atof(arg))) print_frame_info(t0);
    else fputs("{\"ok\":false}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "wait")) {
    hl_pump(atoi(arg));
    fprintf(stdout, "{\"ok\":true,\"frames\":%u}\n", g_frames - f0);
    goto done;
  }
  if (!strcmp(cmd, "tick")) { // 虚拟时钟往前走这么多毫秒，动画走到哪只看这个数
    uint32_t done0 = g_anim_done;
    hl_advance(g_vclock + (uint64_t)(fmax(0, atof(arg)) * 1e6));
    fprintf(stdout, "{\"ok\":true,\"animating\":%s,\"done\":%u}\n", core_animating() ? "true" : "false", g_anim_done - done0);
    goto done;
  }
  if (!strcmp(cmd, "damage")) {
    hl_flush_damage();
    if (nw > 0 && !strcmp(w[0], "reset")) {
      memset(&g_last_dmg, 0, sizeof g_last_dmg);
      g_dmg_batches = g_dmg_fulls = 0;
      g_dmg_area_sum = g_dmg_vp_sum = 0.0;
    }
    double vp = (double)g_win_w * g_win_h, area = 0.0;
    for (uint32_t i = 0; i < g_last_dmg.count; i++) area += (double)g_last_dmg.rects[i][2] * g_last_dmg.rects[i][3];
    double ratio = vp > 0.0 ? area / vp : 0.0;
    double saved = g_dmg_vp_sum > 0.0 ? fmax(0.0, 1.0 - g_dmg_area_sum / g_dmg_vp_sum) : 0.0;
    fprintf(stdout, "{\"ok\":true,\"full\":%s,\"count\":%u,\"area\":%.2f,\"vpArea\":%.2f,\"ratio\":%.6f,\"batches\":%u,\"fullBatches\":%u,\"savedRatio\":%.6f,\"bounds\":[%.2f,%.2f,%.2f,%.2f],\"rects\":[",
            g_last_dmg.full ? "true" : "false", g_last_dmg.count, area, vp, ratio, g_dmg_batches, g_dmg_fulls, saved,
            g_last_dmg.bounds[0], g_last_dmg.bounds[1], g_last_dmg.bounds[2], g_last_dmg.bounds[3]);
    for (uint32_t i = 0; i < g_last_dmg.count; i++) {
      fprintf(stdout, "%s[%.2f,%.2f,%.2f,%.2f]", i ? "," : "", g_last_dmg.rects[i][0], g_last_dmg.rects[i][1], g_last_dmg.rects[i][2], g_last_dmg.rects[i][3]);
    }
    fputs("]}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "anim")) { // 每个带动画状态的节点一行。box 是此刻画在哪，rest 是落定后在哪
    int cnt = 0;
    fprintf(stdout, "{\"ok\":true,\"animating\":%s,\"reduce\":%s,\"items\":[", core_animating() ? "true" : "false", core_reduce_motion() ? "true" : "false");
    for (uint32_t i = 1; i < g_cap; i++) {
      const KAnim *a = g_nodes[i].used ? g_nodes[i].anim : NULL;
      if (!a) continue;
      float b[4] = {0}, r[4] = {0}, k[4], al = 1.f, sc = 1.f, m[5] = {0, 0, 0, 0, 1.f};
      core_box(i, b, k);
      core_rest_box(i, r, k);
      core_node_visual_state(i, &al, NULL, NULL, &sc);
      core_anim_xform(&g_nodes[i], m);
      float rot_deg = core_anim_rot(&g_nodes[i]) * 57.2957795f;
      fprintf(stdout, "%s{\"id\":%u,\"active\":%s,\"hold\":%s,\"inert\":%s,\"loop\":%s,\"pingpong\":%s,\"mask\":%u,\"ease\":%u,\"dur\":%u,\"opacity\":%.4f,\"alpha\":%.4f,\"tx\":%.3f,\"ty\":%.3f,\"scale\":%.4f,\"rot\":%.2f,\"bg\":\"%08x\",\"box\":[%.2f,%.2f,%.2f,%.2f],\"rest\":[%.2f,%.2f,%.2f,%.2f]}",
              cnt++ ? "," : "", i, a->active ? "true" : "false", a->hold ? "true" : "false", a->inert ? "true" : "false", a->loop ? "true" : "false", a->pingpong ? "true" : "false", a->mask, a->ease, a->dur_ms, alpha_of(&g_nodes[i]), al, m[2], m[3], m[4], rot_deg, bg_of(&g_nodes[i]), b[0], b[1], b[2], b[3], r[0], r[1], r[2], r[3]);
    }
    fputs("]}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "dump")) {
    fputs("{\"ok\":true,\"text\":[", stdout);
    int cnt = 0;
    if (g_cap > 1) dump_walk(g_kw->root, &cnt);
    fputs("],\"title\":", stdout);
    jstr(g_title);
    fprintf(stdout, ",\"live\":%u,\"field\":%u,\"shown\":%s,\"rejects\":%u,\"styles\":%u,\"modal\":%u}\n",
            g_live, g_field, ed_shown && !ed_veiled ? "true" : "false", g_rejects, g_nstyle, core_modal_root());
    goto done;
  }
  if (!strcmp(cmd, "tree")) {
    uint32_t top = 0;
    for (uint32_t i = 1; i < g_cap; i++)
      if (g_nodes[i].used) top = i;
    fprintf(stdout, "{\"ok\":true,\"live\":%u,\"top\":%u,\"bps\":%u,\"rejects\":%u,\"nodes\":[", g_live, top, g_nbp, g_rejects); // top：在用的最大节点编号。反复开关还在涨，就是编号没还干净
    int cnt = 0;
    if (g_cap > 1) tree_walk(g_kw->root, 0, &cnt);
    fputs("]}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "focus")) {
    uint32_t i = arg[0] ? nth_input(atoi(arg)) : hl_kind(K_INPUT);
    if (i) field_enter(i);
    hl_render();
    fprintf(stdout, "{\"ok\":%s}\n", i ? "true" : "false");
    goto done;
  }
  if (!strcmp(cmd, "blur")) {
    field_leave(true);
    hl_render();
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
#ifdef KUAW_WITH_EXT
  if (!strcmp(cmd, "surface")) {
    uint32_t sid = arg[0] ? (uint32_t)atoi(arg) : hl_kind(K_SURFACE);
    g_hl_surf_fills = g_hl_surf_texts = g_hl_surf_blits = g_hl_surf_nonzero_px = g_hl_surf_hash = 0;
    g_hl_surf_blit_w = g_hl_surf_blit_h = 0;
    g_hl_surf_last_text[0] = 0;
    hl_render();
    hl_paint_window();
    float b[4] = {0}, k[4] = {0}, cr[4] = {0};
    bool vis = sid ? core_box(sid, b, k) : false;
    bool has_caret = core_surface_caret(cr);
    fprintf(stdout, "{\"ok\":%s,\"id\":%u,\"focused\":%u,\"visible\":%s,\"box\":[%.2f,%.2f,%.2f,%.2f],\"hasCaret\":%s,\"caret\":[%.2f,%.2f,%.2f,%.2f],\"fills\":%u,\"texts\":%u,\"blits\":%u,\"blitW\":%u,\"blitH\":%u,\"nonZeroPx\":%u,\"pixelHash\":%u,\"lastText\":",
            sid ? "true" : "false", sid, g_surface, vis ? "true" : "false", b[0], b[1], b[2], b[3],
            has_caret ? "true" : "false", cr[0], cr[1], cr[2], cr[3],
            g_hl_surf_fills, g_hl_surf_texts, g_hl_surf_blits, g_hl_surf_blit_w, g_hl_surf_blit_h, g_hl_surf_nonzero_px, g_hl_surf_hash);
    jstr(g_hl_surf_last_text);
    fputs("}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "surffocus")) {
    uint32_t sid = arg[0] ? (uint32_t)atoi(arg) : hl_kind(K_SURFACE);
    core_surface_focus(sid);
    hl_render();
    fprintf(stdout, "{\"ok\":%s,\"focused\":%u}\n", sid ? "true" : "false", g_surface);
    goto done;
  }
  if (!strcmp(cmd, "surftext")) {
    core_surface_text(arg, (uint32_t)strlen(arg));
    hl_drain_main_tasks();
    hl_render();
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "surfpreedit")) {
    core_surface_preedit(arg, (uint32_t)strlen(arg));
    hl_drain_main_tasks();
    hl_render();
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
#endif
  if (!strcmp(cmd, "key")) {
    uint32_t mods = 0;
    const char *p = arg;
    while (*p == ' ') p++;
    for (;;) {
      const char *plus = strchr(p, '+');
      if (!plus || plus == p) break;
      size_t ml = (size_t)(plus - p);
      char mbuf[16] = {0};
      if (ml >= sizeof mbuf) break;
      for (size_t k = 0; k < ml; k++) mbuf[k] = (char)tolower((uint8_t)p[k]);
      if (!strcmp(mbuf, "mod") || !strcmp(mbuf, "primary")) {
#ifdef __APPLE__
        mods |= KMOD_META | KMOD_PRIMARY;
#else
        mods |= KMOD_CTRL | KMOD_PRIMARY;
#endif
      } else if (!strcmp(mbuf, "ctrl") || !strcmp(mbuf, "control")) {
        mods |= KMOD_CTRL;
#ifndef __APPLE__
        mods |= KMOD_PRIMARY;
#endif
      } else if (!strcmp(mbuf, "cmd") || !strcmp(mbuf, "meta")) {
        mods |= KMOD_META;
#ifdef __APPLE__
        mods |= KMOD_PRIMARY;
#endif
      } else if (!strcmp(mbuf, "alt") || !strcmp(mbuf, "opt")) {
        mods |= KMOD_ALT;
      } else if (!strcmp(mbuf, "shift")) {
        mods |= KMOD_SHIFT;
      } else if (!strcmp(mbuf, "back")) {
        mods |= KMOD_BACK; // back+Escape：安卓的返回键
      } else break;
      p = plus + 1;
    }
    char kname[32] = {0};
    snprintf(kname, sizeof kname, "%s", p);
    if (kname[0] >= 'A' && kname[0] <= 'Z' && kname[1] == 0) kname[0] = (char)(kname[0] - 'A' + 'a');
    bool handled = core_key(kname, mods);
    hl_render();
    hl_pump(25);
    fprintf(stdout, "{\"ok\":true,\"handled\":%s,\"field\":%u,\"backs\":%u}\n", handled ? "true" : "false", g_field, g_app_backs);
    goto done;
  }
  if (!strcmp(cmd, "type") || !strcmp(cmd, "newline") || !strcmp(cmd, "mark") || !strcmp(cmd, "clear")) {
    if (!g_field && hl_kind(K_INPUT)) field_enter(hl_kind(K_INPUT));
    if (!g_field) { fputs("{\"ok\":false}\n", stdout); goto done; }
    if (!strcmp(cmd, "type")) {
      free(ed_mark);
      ed_mark = NULL;
      ed_append(arg, (uint32_t)strlen(arg));
      field_changed();
    } else if (!strcmp(cmd, "newline")) {
      if (is_multi_input(&g_nodes[g_field])) {
        free(ed_mark);
        ed_mark = NULL;
        ed_append("\n", 1);
        field_changed();
      }
    } else if (!strcmp(cmd, "mark")) {
      free(ed_mark);
      ed_mark = arg[0] ? strdup(arg) : NULL;
    } else {
      free(ed_mark);
      ed_mark = NULL;
      ed_set_buf("", 0);
      ed_caret = 0;
      field_changed();
    }
    hl_render();
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "field")) {
    uint32_t n = 0;
    char *raw = g_field ? plat_edit_get(&n) : strdup("");
    Node *fn = g_field ? &g_nodes[g_field] : NULL;
    uint32_t mcps = ed_mark ? count_cps(ed_mark, (uint32_t)strlen(ed_mark)) : 0;
    fputs("{\"ok\":true,\"value\":", stdout);
    jstr_n(raw, n);
    fputs(",\"hint\":", stdout);
    jstr(fn && fn->hint ? fn->hint : "");
    fprintf(stdout, ",\"pass\":%s,\"multi\":%s,\"marked\":%s,\"on\":%u,\"caret\":%u}\n",
            (fn && is_pass_input(fn)) ? "true" : "false",
            (fn && is_multi_input(fn)) ? "true" : "false",
            plat_edit_composing() ? "true" : "false",
            g_field,
            g_field ? (ed_caret + mcps) : 0u);
    free(raw);
    goto done;
  }
  if (!strcmp(cmd, "use")) {
    double foot = 0, peak = 0, rss = 0, child_foot = 0;
#ifdef __APPLE__
    struct rusage_info_v4 r4;
    memset(&r4, 0, sizeof r4);
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&r4) == 0) {
      foot = r4.ri_phys_footprint / 1048576.0;
      peak = r4.ri_lifetime_max_phys_footprint / 1048576.0;
      rss = r4.ri_resident_size / 1048576.0;
    }
    if (g_child_pid) {
      struct rusage_info_v2 rc;
      memset(&rc, 0, sizeof rc);
      if (proc_pid_rusage(g_child_pid, RUSAGE_INFO_V2, (rusage_info_t *)&rc) == 0) child_foot = rc.ri_phys_footprint / 1048576.0;
    }
#elif defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc;
    memset(&pmc, 0, sizeof pmc);
    pmc.cb = sizeof pmc;
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) {
      rss = pmc.WorkingSetSize / 1048576.0;
      foot = pmc.PagefileUsage / 1048576.0;
      peak = pmc.PeakWorkingSetSize / 1048576.0;
    }
#endif
    fprintf(stdout, "{\"ok\":true,\"foot\":%.2f,\"peak\":%.2f,\"rss\":%.2f,\"childFoot\":%.2f,\"live\":%u,\"dropped\":0}\n",
            foot, peak, rss, child_foot, g_live);
    goto done;
  }
  if (!strcmp(cmd, "node") || !strcmp(cmd, "spans")) {
    bool fuzzy = !strcmp(cmd, "spans");
    uint32_t i = hl_find(arg, false);
    if (!i && fuzzy && arg[0]) i = hl_find(arg, true);
    if (!i) { fputs("{\"ok\":false}\n", stdout); goto done; }
    Node *n = &g_nodes[i];
    const KStyle *s = style_of(n);
    float tw = 0, th = 0, fw = 0, fh = 0, b[4] = {0}, cl[4] = {0};
    plat_measure_node(n, 0, &tw, &th);
    plat_measure_node(n, n->w, &fw, &fh);
    core_rest_box(i, b, cl);
    uint32_t pbg = n->parent ? style_of(&g_nodes[n->parent])->bg : 0, cbg = 0, cfg = 0, cbd = 0;
    core_paint_colors(n, s, &cbg, &cfg, &cbd);
    fprintf(stdout, "{\"ok\":true,\"id\":%u,\"kind\":%u,\"sid\":%u,\"hsid\":%u,\"psid\":%u,\"hot\":%u,\"align\":%d,\"bold\":%s,\"mono\":%s,\"x\":%.2f,\"y\":%.2f,\"w\":%.2f,\"h\":%.2f,\"bx\":%.2f,\"by\":%.2f,\"natural\":%.2f,\"line\":%.2f,\"want\":%.2f,\"fg\":\"%08x\",\"bg\":\"%08x\",\"parentBg\":\"%08x\",\"paintFg\":\"%08x\",\"paintBg\":\"%08x\",\"paintBorder\":\"%08x\",\"text\":",
            i, n->kind, n->sid, n->hsid, n->psid, n->hot, text_align_of(n, s), (s->flags & S_BOLD) ? "true" : "false", (s->flags & S_MONO) ? "true" : "false",
            n->x, n->y, n->w, n->h, b[0], b[1], tw, th, fh, s->fg, s->bg, pbg, cfg, cbg, cbd);
    jstr_n(n->text ? n->text : "", n->text ? n->len : 0);
    fputs(",\"spans\":[", stdout);
    int scnt = 0;
    for (uint32_t k = 0; k < n->nspan; k++) {
      uint32_t st = 0, ed = 0, sfg = 0, sbg = 0;
      bool sbold = false, smono = false;
      if (!core_span_clip(n, &n->spans[k], &st, &ed)) continue;
      core_span_resolve(n, &n->spans[k], &sfg, &sbg, &sbold, &smono);
      if (scnt++) fputc(',', stdout);
      fprintf(stdout, "{\"start\":%u,\"len\":%u,\"sid\":%u,\"mask\":%u,\"fg\":\"%08x\",\"bg\":\"%08x\",\"bold\":%s,\"mono\":%s,\"text\":",
              st, ed - st, n->spans[k].sid, n->spans[k].mask, sfg, sbg, sbold ? "true" : "false", smono ? "true" : "false");
      jstr_n(n->text + st, ed - st);
      fputc('}', stdout);
    }
    fputs("]}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "kindbox")) {
    int want = nw > 0 ? atoi(w[0]) : 0, idx = nw > 1 ? atoi(w[1]) : 0, seen = 0;
    for (uint32_t i = 1; i < g_cap; i++) {
      if (!hl_live(i) || g_nodes[i].kind != want || (g_nodes[i].flags & NF_HIDE)) continue;
      if (seen++ != idx) continue;
      Node *n = &g_nodes[i];
      float b[4] = {0}, cl[4] = {0}, th[4] = {0}, all = 0, vh = 0, sc = 0;
      bool act = false;
      core_rest_box(i, b, cl);
      bool bar = core_bar_geom(i, &all, &vh, &sc, th, &act);
      fprintf(stdout, "{\"ok\":true,\"id\":%u,\"x\":%.2f,\"y\":%.2f,\"w\":%.2f,\"h\":%.2f,\"scroll\":%.2f,\"contentH\":%.2f,\"split\":%.2f,\"bar\":%s,\"tx\":%.2f,\"ty\":%.2f,\"tw\":%.2f,\"th\":%.2f,\"hint\":",
              i, b[0], b[1], b[2], b[3], core_scroll_pos(i), n->sc ? n->sc->content_h : all, n->sp ? n->sp->actual : 0.f, bar ? "true" : "false",
              th[0], th[1] + (b[1] - n->y), th[2], th[3]);
      jstr(n->hint ? n->hint : "");
      fputs("}\n", stdout);
      goto done;
    }
    fputs("{\"ok\":false}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "mockmenu")) {
    set_str_slot(&g_mock_menu, arg[0] ? arg : NULL, (uint32_t)strlen(arg));
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "mockdialog")) {
    char *unesc = strdup(arg);
    size_t uo = 0;
    for (size_t ui = 0; unesc[ui]; ui++) {
      if (unesc[ui] == '\\' && unesc[ui + 1] == 'n') { unesc[uo++] = '\n'; ui++; }
      else unesc[uo++] = unesc[ui];
    }
    unesc[uo] = 0;
    set_str_slot(&g_mock_dialog, uo ? unesc : NULL, (uint32_t)uo);
    free(unesc);
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "mockhttp") || !strcmp(cmd, "mockhttphang")) {
    g_mock_http_hang = !strcmp(cmd, "mockhttphang");
    if (nw >= 1) {
      g_mock_http_code = (uint32_t)atoi(w[0]);
      const char *sp1 = strchr(arg, ' ');
      const char *raw_body = sp1 ? sp1 + 1 : "";
      char *unesc = strdup(raw_body);
      size_t uo = 0;
      for (size_t ui = 0; unesc[ui]; ui++) {
        if (unesc[ui] == '\\' && unesc[ui + 1] == 'n') { unesc[uo++] = '\n'; ui++; }
        else if (unesc[ui] == '\\' && unesc[ui + 1] == 'r') { unesc[uo++] = '\r'; ui++; }
        else if (unesc[ui] == '\\' && unesc[ui + 1] == 'x' && isxdigit((uint8_t)unesc[ui + 2]) && isxdigit((uint8_t)unesc[ui + 3])) {
          char hx[3] = {unesc[ui + 2], unesc[ui + 3], 0};
          unesc[uo++] = (char)strtol(hx, NULL, 16);
          ui += 3;
        } else unesc[uo++] = unesc[ui];
      }
      unesc[uo] = 0;
      const char *hdr = "content-type: application/json\nx-trace-id: trace-kuaw-01\n\n";
      size_t hlen = strlen(hdr);
      char *env = malloc(hlen + uo + 1);
      memcpy(env, hdr, hlen);
      if (uo) memcpy(env + hlen, unesc, uo);
      env[hlen + uo] = 0;
      set_str_slot(&g_mock_http, env, (uint32_t)(hlen + uo));
      free(env);
      free(unesc);
    } else {
      set_str_slot(&g_mock_http, NULL, 0);
      g_mock_http_code = 0;
      g_mock_http_hang = false;
    }
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "lastmenu")) {
    fputs("{\"ok\":true,\"menu\":", stdout);
    jstr(g_last_menu ? g_last_menu : "");
    fputs("}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "lasthttp")) {
    fputs("{\"ok\":true,\"http\":", stdout);
    jstr(g_last_http ? g_last_http : "");
    fputs("}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "mockshare")) {
    set_str_slot(&g_mock_share, arg[0] ? arg : NULL, (uint32_t)strlen(arg));
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "lastshare")) {
    const char *raw = g_last_share ? g_last_share : "";
    size_t rl = strlen(raw);
    const char *end = raw + rl;
    const char *n0 = memchr(raw, '\n', rl);
    const char *n1 = n0 ? memchr(n0 + 1, '\n', (size_t)(end - (n0 + 1))) : NULL;
    const char *n2 = n1 ? memchr(n1 + 1, '\n', (size_t)(end - (n1 + 1))) : NULL;
    fputs("{\"ok\":true,\"title\":", stdout);
    jstr_n(raw, n0 ? (uint32_t)(n0 - raw) : (uint32_t)rl);
    fputs(",\"url\":", stdout);
    jstr_n(n0 && n1 ? n0 + 1 : "", n0 && n1 ? (uint32_t)(n1 - (n0 + 1)) : 0u);
    fputs(",\"files\":", stdout);
    jstr_n(n1 && n2 ? n1 + 1 : "", n1 && n2 ? (uint32_t)(n2 - (n1 + 1)) : 0u);
    fputs(",\"text\":", stdout);
    jstr_n(n2 ? n2 + 1 : "", n2 ? (uint32_t)(end - (n2 + 1)) : 0u);
    fputs("}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "lastshell")) {
    fputs("{\"ok\":true,\"shell\":", stdout);
    jstr(g_last_shell ? g_last_shell : "");
    fputs("}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "mockalert")) {
    set_str_slot(&g_mock_alert, arg[0] ? arg : NULL, (uint32_t)strlen(arg));
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "lastalert")) {
    fputs("{\"ok\":true,\"alert\":", stdout);
    jstr(g_last_alert ? g_last_alert : "");
    fputs("}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "clip")) {
    fputs("{\"ok\":true,\"text\":", stdout);
    jstr(g_mem_clip ? g_mem_clip : "");
    fputs("}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "sel")) {
    if (nw > 0 && !strcmp(w[0], "clear")) {
      core_clear_selection();
      hl_render();
      fputs("{\"ok\":true}\n", stdout);
      goto done;
    }
    uint32_t sl = 0, sid = 0, lo = 0, hi = 0;
    const char *st = core_selected_text(&sl, &sid);
    if (sid) core_selection_range(sid, &lo, &hi);
    fprintf(stdout, "{\"ok\":true,\"id\":%u,\"lo\":%u,\"hi\":%u,\"text\":", sid, lo, hi);
    jstr_n(st, sl);
    fputs("}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "multiclick") || !strcmp(cmd, "shiftclick")) {
    bool sh = !strcmp(cmd, "shiftclick");
    int cnt = sh ? 1 : (nw > 0 && atoi(w[0]) > 0 ? atoi(w[0]) : 2);
    float x = nw > (sh ? 0 : 1) ? (float)atof(w[sh ? 0 : 1]) : 0.f;
    float y = nw > (sh ? 1 : 2) ? (float)atof(w[sh ? 1 : 2]) : 0.f;
    uint32_t id = 0;
    bool nl = false;
    if (sh) core_set_mods(KMOD_SHIFT);
    for (int i = 0; i < cnt; i++) {
      int act = core_pointer_down(x, y, &id, &nl);
      if (act == DOWN_INPUT && id) field_enter(id);
      hl_render();
      core_pointer_up(x, y);
      hl_render();
    }
    if (sh) core_set_mods(0);
    hl_pump(15);
    fprintf(stdout, "{\"ok\":true,\"id\":%u}\n", id);
    goto done;
  }
  if (!strcmp(cmd, "dropfiles")) {
    if (nw < 3) { fputs("{\"ok\":false}\n", stdout); goto done; }
    uint32_t ph = !strcmp(w[0], "over") ? DROP_OVER : !strcmp(w[0], "leave") ? DROP_LEAVE : !strcmp(w[0], "drop") ? DROP_DROP : (uint32_t)atoi(w[0]);
    float x = (float)atof(w[1]), y = (float)atof(w[2]);
    const char *p = arg;
    for (int k = 0; k < 3 && *p; k++) {
      while (*p == ' ') p++;
      while (*p && *p != ' ') p++;
    }
    while (*p == ' ') p++;
    char *unesc = strdup(p);
    size_t uo = 0;
    for (size_t ui = 0; unesc[ui]; ui++) {
      if (unesc[ui] == '\\' && unesc[ui + 1] == 'n') { unesc[uo++] = '\n'; ui++; }
      else unesc[uo++] = unesc[ui];
    }
    unesc[uo] = 0;
    uint32_t target = core_file_drop(ph, x, y, unesc, (uint32_t)uo);
    free(unesc);
    hl_pump(35);
    hl_render();
    fprintf(stdout, "{\"ok\":%s,\"target\":%u,\"frames\":%u}\n", target ? "true" : "false", target, g_frames - f0);
    goto done;
  }
  if (!strcmp(cmd, "svginfo")) {
    int want = arg[0] ? atoi(arg) : 0, seen = 0;
    for (uint32_t i = 1; i < g_cap; i++) {
      float b[4], cl[4];
      if (!hl_live(i) || g_nodes[i].kind != K_SVG || !core_rest_box(i, b, cl)) continue;
      if (seen++ != want) continue;
      Svg *sv = g_nodes[i].svg;
      fprintf(stdout, "{\"ok\":true,\"id\":%u,\"w\":%.2f,\"h\":%.2f,\"cmds\":%u,\"mode\":%u,\"fg\":\"%08x\"}\n",
              i, b[2], b[3], sv ? sv->ncmd : 0u, sv ? sv->mode : 0u, style_of(&g_nodes[i])->fg);
      goto done;
    }
    fputs("{\"ok\":false}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "imginfo")) {
    static const char *const fmts[] = {"none", "png", "jpeg", "gif", "webp", "bmp", "ico"};
    static const char *const fits[] = {"contain", "cover", "fill"};
    int want = arg[0] ? atoi(arg) : 0, seen = 0;
    for (uint32_t i = 1; i < g_cap; i++) {
      if (!hl_live(i) || g_nodes[i].kind != K_IMAGE || (g_nodes[i].flags & NF_HIDE)) continue;
      if (seen++ != want) continue;
      float b[4] = {0}, cl[4] = {0}, ix = 0, iy = 0, iw = 0, ih = 0, dst[4] = {0};
      core_rest_box(i, b, cl);
      core_inner(&g_nodes[i], &ix, &iy, &iw, &ih);
      Img *im = g_nodes[i].img;
      uint8_t fmt = (im && im->fmt <= IMG_FMT_ICO) ? im->fmt : 0;
      uint8_t fit = (im && im->fit <= IMG_FIT_FILL) ? im->fit : 0;
      core_image_fit_rect(fit, iw, ih, im ? (float)im->nat_w : 0.f, im ? (float)im->nat_h : 0.f, dst);
      fprintf(stdout, "{\"ok\":true,\"id\":%u,\"x\":%.2f,\"y\":%.2f,\"w\":%.2f,\"h\":%.2f,\"dx\":%.2f,\"dy\":%.2f,\"dw\":%.2f,\"dh\":%.2f,\"natW\":%u,\"natH\":%u,\"bytes\":%u,\"rev\":%u,\"format\":\"%s\",\"fit\":\"%s\",\"radius\":%.1f}\n",
              i, b[0], b[1], b[2], b[3], dst[0], dst[1], dst[2], dst[3],
              im ? (unsigned)im->nat_w : 0u, im ? (unsigned)im->nat_h : 0u,
              im ? im->size : 0u, im ? im->rev : 0u,
              fmts[fmt], fits[fit], radius_of(style_of(&g_nodes[i])));
      goto done;
    }
    fputs("{\"ok\":false}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "size")) {
    if (nw >= 2) {
      g_win_w = fmaxf(100.f, (float)atof(w[0]));
      g_win_h = fmaxf(100.f, (float)atof(w[1]));
      hl_render();
      hl_pump(10);
    }
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "movewin")) {
    if (nw >= 2) {
      g_win_x = (float)atof(w[0]);
      g_win_y = (float)atof(w[1]);
    }
    if (nw >= 4) {
      g_win_w = fmaxf(100.f, (float)atof(w[2]));
      g_win_h = fmaxf(100.f, (float)atof(w[3]));
      hl_render();
    }
    hl_pump(15);
    fprintf(stdout, "{\"ok\":true,\"x\":%.0f,\"y\":%.0f,\"w\":%.0f,\"h\":%.0f,\"visible\":%s}\n",
            g_win_x, g_win_y, g_win_w, g_win_h, g_win_visible ? "true" : "false");
    goto done;
  }
  if (!strcmp(cmd, "wininfo")) {
    fprintf(stdout, "{\"ok\":true,\"x\":%.0f,\"y\":%.0f,\"w\":%.0f,\"h\":%.0f,\"minW\":%.0f,\"minH\":%.0f,\"visible\":%s,\"minimized\":%s,\"maximized\":%s,\"fullscreen\":%s,\"topmost\":%s,\"backdrop\":%u,\"titlebar\":%u,\"drags\":%u,\"title\":",
            g_win_x, g_win_y, g_win_w, g_win_h, g_min_w, g_min_h,
            g_win_visible ? "true" : "false",
            g_win_minimized ? "true" : "false",
            g_win_maximized ? "true" : "false",
            g_win_fullscreen ? "true" : "false",
            g_win_topmost ? "true" : "false", g_backdrop,
            g_win_titlebar, g_win_drags);
    jstr(g_title);
    fputs("}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "appinfo")) {
    fprintf(stdout, "{\"ok\":true,\"attentions\":%u,\"iconBytes\":%u,\"sounds\":%u,\"soundVol\":%u,\"badge\":",
            g_app_attentions, g_app_icon_bytes, g_app_sounds, g_last_sound_vol);
    jstr(g_app_badge);
    fputs(",\"menu\":", stdout);
    jstr(g_app_menu_spec ? g_app_menu_spec : "");
    fputs("}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "appmenu")) {
    const char *id = arg;
    while (*id == ' ') id++;
    if (!hl_app_menu_item_ok(g_app_menu_spec, id)) {
      fputs("{\"ok\":false}\n", stdout);
      goto done;
    }
    host_emit(EV_APP_MENU, 0, 1, id, (uint32_t)strlen(id));
    hl_pump(35);
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "trayinfo")) {
    uint32_t hk = 0;
    for (uint32_t k = 1; k <= GKEY_MAX_SLOTS; k++) if (g_gkeys[k].active) hk++;
    fprintf(stdout, "{\"ok\":true,\"enabled\":%s,\"closeToTray\":%s,\"hotkeys\":%u,\"title\":",
            (g_tray_flags & TRAY_ENABLE) ? "true" : "false",
            ((g_tray_flags & (TRAY_ENABLE | TRAY_CLOSE_HIDE)) == (TRAY_ENABLE | TRAY_CLOSE_HIDE)) ? "true" : "false",
            hk);
    jstr(g_tray_title);
    fputs(",\"tooltip\":", stdout);
    jstr(g_tray_tip);
    fputs(",\"menu\":", stdout);
    jstr(g_last_tray ? g_last_tray : "");
    fputs("}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "trayclick")) {
    if (!(g_tray_flags & TRAY_ENABLE)) { fputs("{\"ok\":false}\n", stdout); goto done; }
    const char *id = arg;
    while (*id == ' ') id++;
    if (!*id) {
      host_emit(EV_TRAY, 0, TRAY_EV_ACTIVATE, "", 0);
    } else {
      if (!hl_tray_item_ok(g_last_tray, id)) { fputs("{\"ok\":false}\n", stdout); goto done; }
      host_emit(EV_TRAY, 0, TRAY_EV_MENU, id, (uint32_t)strlen(id));
    }
    hl_pump(35);
    fprintf(stdout, "{\"ok\":true,\"visible\":%s}\n", g_win_visible ? "true" : "false");
    goto done;
  }
  if (!strcmp(cmd, "win")) { // win [编号]：切到第几个窗口，之后的命令都对着它；不给编号只查有几个。回当前窗口的编号、标题和大小
    bool ok = nw < 1 || core_win_use((uint32_t)atoi(w[0]));
    fprintf(stdout, "{\"ok\":%s,\"win\":%u,\"count\":%u,\"root\":%u,\"w\":%.0f,\"h\":%.0f,\"scale\":%.2f,\"title\":", ok ? "true" : "false", core_win(), g_win_n, g_kw->root, g_win_w, g_win_h, g_scale);
    jstr(g_title);
    fputs("}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "winfocus")) { // 系统把键盘给了当前窗口
    core_win_active(core_win());
    hl_pump(15);
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "winclose") && core_win()) { // 用户点了关闭按钮：只告诉业务，业务把节点删了才真关
    host_emit(EV_WINDOW, g_kw->root, WINEV_CLOSE, "", 0);
    hl_pump(35);
    fprintf(stdout, "{\"ok\":true,\"count\":%u}\n", g_win_n);
    goto done;
  }
  if (!strcmp(cmd, "winclose")) {
    bool intercepted = ((g_tray_flags & (TRAY_ENABLE | TRAY_CLOSE_HIDE)) == (TRAY_ENABLE | TRAY_CLOSE_HIDE));
    g_win_visible = false;
    if (intercepted) {
      host_emit(EV_TRAY, 0, TRAY_EV_CLOSE_HIDE, "", 0);
      hl_pump(35);
    }
    fprintf(stdout, "{\"ok\":true,\"intercepted\":%s,\"visible\":%s}\n",
            intercepted ? "true" : "false", g_win_visible ? "true" : "false");
    goto done;
  }
  if (!strcmp(cmd, "globalkey")) {
    uint32_t hit_slot = 0;
    const char *q = arg;
    while (*q == ' ') q++;
    bool all_digits = *q != 0;
    for (const char *d = q; *d; d++) if (!isdigit((uint8_t)*d)) all_digits = false;
    if (all_digits) {
      uint32_t sl = (uint32_t)atoi(q);
      if (sl >= 1 && sl <= GKEY_MAX_SLOTS && g_gkeys[sl].active) hit_slot = sl;
    } else {
      uint32_t want_mods = 0;
      char want_key[32] = {0};
      hl_parse_chord(q, &want_mods, want_key);
      for (uint32_t sl = 1; sl <= GKEY_MAX_SLOTS; sl++) {
        if (!g_gkeys[sl].active || !hl_ieq(g_gkeys[sl].key, want_key)) continue;
        uint32_t sm = g_gkeys[sl].mods;
        bool mod_match = (sm == want_mods) ||
                         ((sm & KMOD_PRIMARY) && (want_mods & KMOD_PRIMARY) &&
                          ((sm & (KMOD_ALT | KMOD_SHIFT)) == (want_mods & (KMOD_ALT | KMOD_SHIFT))));
        if (mod_match) { hit_slot = sl; break; }
      }
    }
    if (!hit_slot) { fputs("{\"ok\":false}\n", stdout); goto done; }
    host_emit(EV_GLOBAL_KEY, hit_slot, g_gkeys[hit_slot].mods, g_gkeys[hit_slot].key, (uint32_t)strlen(g_gkeys[hit_slot].key));
    hl_pump(35);
    fprintf(stdout, "{\"ok\":true,\"id\":%u,\"visible\":%s}\n", hit_slot, g_win_visible ? "true" : "false");
    goto done;
  }
  if (!strcmp(cmd, "scale")) {
    if (nw >= 1 && atof(w[0]) > 0) {
      g_scale = (float)atof(w[0]);
      core_scale(g_scale);
      hl_render();
      hl_pump(15);
    }
    fprintf(stdout, "{\"ok\":true,\"scale\":%.2f}\n", g_scale);
    goto done;
  }
  if (!strcmp(cmd, "insets")) {
    float tp = nw > 0 ? (float)atof(w[0]) : 0.f, rt = nw > 1 ? (float)atof(w[1]) : 0.f;
    float bt = nw > 2 ? (float)atof(w[2]) : 0.f, lf = nw > 3 ? (float)atof(w[3]) : 0.f;
    core_safe_insets(tp, rt, bt, lf);
    hl_render();
    hl_pump(15);
    fputs("{\"ok\":true}\n", stdout);
    goto done;
  }
  if (!strcmp(cmd, "keyboard")) {
    float kb = nw > 0 ? (float)atof(w[0]) : 0.f;
    core_keyboard_inset(kb);
    hl_render();
    hl_pump(25);
    hl_render();
    fprintf(stdout, "{\"ok\":true,\"keyboard\":%.1f}\n", core_keyboard_height());
    goto done;
  }
  if (!strcmp(cmd, "lifecycle")) {
    const char *st = nw > 0 ? w[0] : "";
    uint32_t code = !strcmp(st, "active") ? LIFE_ACTIVE
                  : !strcmp(st, "inactive") ? LIFE_INACTIVE
                  : !strcmp(st, "background") ? LIFE_BACKGROUND
                  : (!strcmp(st, "memory-warning") || !strcmp(st, "memory")) ? LIFE_MEMORY_WARNING
                  : (uint32_t)atoi(st);
    if (code < LIFE_ACTIVE || code > LIFE_MEMORY_WARNING) {
      fputs("{\"ok\":false}\n", stdout);
      goto done;
    }
    core_lifecycle(code);
    hl_render();
    hl_pump(25);
    hl_render();
    static const char *const names[] = {"", "active", "inactive", "background", "memory-warning"};
    fprintf(stdout, "{\"ok\":true,\"state\":\"%s\"}\n", names[code]);
    goto done;
  }
  if (!strcmp(cmd, "touchbegin")) {
    float x = nw > 0 ? (float)atof(w[0]) : 0.f, y = nw > 1 ? (float)atof(w[1]) : 0.f;
    uint32_t out_id = 0;
    core_touch_down(x, y, kuaw_now(), &out_id);
    hl_render();
    fprintf(stdout, "{\"ok\":true,\"id\":%u,\"downNode\":%u}\n", out_id, g_down_node);
    goto done;
  }
  if (!strcmp(cmd, "touchtap")) {
    float x = 0.f, y = 0.f;
    if (nw >= 2 && (isdigit((uint8_t)w[0][0]) || w[0][0] == '-')) {
      x = (float)atof(w[0]);
      y = (float)atof(w[1]);
    } else {
      uint32_t i = hl_find(arg, false);
      if (!i) i = hl_find(arg, true);
      float b[4], k[4];
      if (!i || !core_box(i, b, k)) { fputs("{\"ok\":false}\n", stdout); goto done; }
      x = fmaxf(b[0], k[0]) + fminf(b[2], 20.f) * 0.5f;
      y = (fmaxf(b[1], k[1]) + fminf(b[1] + b[3], k[1] + k[3])) * 0.5f;
    }
    uint64_t ts = kuaw_now();
    uint32_t out_id = 0;
    core_touch_down(x, y, ts, &out_id);
    hl_render();
    core_touch_up(x, y, ts + 25000000ull);
    hl_render();
    hl_pump(20);
    fprintf(stdout, "{\"ok\":true,\"id\":%u}\n", out_id);
    goto done;
  }
  if (!strcmp(cmd, "touchpan")) {
    float x0 = nw > 0 ? (float)atof(w[0]) : 0.f, y0 = nw > 1 ? (float)atof(w[1]) : 0.f;
    float x1 = nw > 2 ? (float)atof(w[2]) : 0.f, y1 = nw > 3 ? (float)atof(w[3]) : 0.f;
    int dur_ms = nw > 4 && atoi(w[4]) > 16 ? atoi(w[4]) : 80;
    int steps = dur_ms / 8 > 4 ? dur_ms / 8 : 8;
    uint64_t ts = kuaw_now(), dt = (uint64_t)dur_ms * 1000000ull / (uint64_t)steps;
    core_touch_down(x0, y0, ts, NULL);
    hl_render();
    bool nl = false;
    for (int i = 1; i <= steps; i++) {
      float t = (float)i / (float)steps;
      core_touch_move(x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, ts + dt * (uint64_t)i, &nl);
      hl_render();
    }
    bool flinging = core_touch_up(x1, y1, ts + (uint64_t)dur_ms * 1000000ull);
    hl_render();
    fprintf(stdout, "{\"ok\":true,\"flinging\":%s}\n", flinging ? "true" : "false");
    goto done;
  }
  if (!strcmp(cmd, "touchfling")) {
    uint32_t l = hl_kind(K_VLIST);
    if (!l) l = hl_kind(K_SCROLL);
    float x0 = nw > 0 ? (float)atof(w[0]) : 180.f, y0 = nw > 1 ? (float)atof(w[1]) : 420.f;
    float vy = nw > 2 ? (float)atof(w[2]) : -2800.f; // 手指上划负速度 -> 列表向下惯性飞滚
    int max_frames = nw > 3 && atoi(w[3]) > 0 ? atoi(w[3]) : 120;
    uint64_t ts = kuaw_now(), frame_ns = 8333333ull; // 120Hz (8.33 ms/帧)
    core_touch_down(x0, y0, ts, NULL);
    bool nl = false;
    for (int i = 1; i <= 6; i++) {
      uint64_t ti = ts + (uint64_t)i * frame_ns;
      core_touch_move(x0, y0 + vy * ((float)(i * 8.333333e-3f)), ti, &nl);
      hl_render();
    }
    uint64_t t_up = ts + 6ull * frame_ns;
    bool flinging = core_touch_up(x0, y0 + vy * 0.05f, t_up);
    int ran = 0, worst = 0;
    double sum = 0.0, mx = 0.0;
    for (int i = 1; flinging && i <= max_frames; i++) {
      uint64_t wall0 = kuaw_now();
      flinging = core_fling_tick(t_up + (uint64_t)i * frame_ns);
      hl_render();
      double d = elapsed_ms(wall0);
      sum += d;
      if (d > mx) mx = d;
      if (l && g_nodes[l].vl) {
        int b = core_blank(l);
        if (b > worst) worst = b;
      }
      ran++;
      hl_drain();
    }
    float pos = l ? core_scroll_pos(l) : 0.f;
    uint32_t first = (l && g_nodes[l].vl) ? g_nodes[l].vl->first : 0u;
    uint32_t count = (l && g_nodes[l].vl) ? g_nodes[l].vl->count : 0u;
    fprintf(stdout, "{\"ok\":true,\"frames\":%d,\"avg\":%.4f,\"max\":%.4f,\"worstBlank\":%d,\"scroll\":%.2f,\"first\":%u,\"count\":%u}\n",
            ran, ran ? sum / ran : 0.0, mx, worst, pos, first, count);
    goto done;
  }
  if (!strcmp(cmd, "ax") || !strcmp(cmd, "axpress")) {
    AxItem *items = NULL;
    uint32_t count = core_ax_collect(&items), n[5] = {0};
    bool pressed = false, is_input = false;
    for (uint32_t k = 0; k < count; k++) {
      const AxItem *it = &items[k];
      if (it->role >= AX_TEXT && it->role <= AX_SPLITTER) n[it->role - AX_TEXT]++;
      if (!strcmp(cmd, "axpress") && !pressed && it->label && !strcmp(it->label, arg)) {
        is_input = it->role == AX_INPUT;
        pressed = core_ax_press(it->id);
      }
    }
    core_ax_free(items, count);
    if (!strcmp(cmd, "axpress")) {
      hl_render();
      bool ok = pressed && (is_input || hl_wait_frame(f0, 5.0));
      fprintf(stdout, "{\"ok\":%s}\n", ok ? "true" : "false");
    } else {
      fprintf(stdout, "{\"ok\":true,\"text\":%u,\"button\":%u,\"input\":%u,\"image\":%u,\"splitter\":%u}\n",
              n[0], n[1], n[2], n[3], n[4]);
    }
    goto done;
  }
  if (!strcmp(cmd, "axtree")) {
    static const char *const names[] = {"auto", "none", "text", "button", "input", "image", "splitter"};
    AxItem *items = NULL;
    uint32_t count = core_ax_collect(&items);
    fprintf(stdout, "{\"ok\":true,\"count\":%u,\"items\":[", count);
    for (uint32_t k = 0; k < count; k++) {
      const AxItem *it = &items[k];
      if (k) fputc(',', stdout);
      fprintf(stdout, "{\"id\":%u,\"role\":\"%s\",\"label\":", it->id, it->role < AX_MAX ? names[it->role] : "text");
      jstr(it->label);
      fputs(",\"value\":", stdout);
      jstr(it->value);
      fputs(",\"hint\":", stdout);
      jstr(it->hint);
      fprintf(stdout, ",\"focused\":%s,\"pass\":%s,\"multi\":%s,\"x\":%.2f,\"y\":%.2f,\"w\":%.2f,\"h\":%.2f}",
              it->focused ? "true" : "false", it->pass ? "true" : "false", it->multi ? "true" : "false",
              it->x, it->y, it->w, it->h);
    }
    fputs("]}\n", stdout);
    core_ax_free(items, count);
    goto done;
  }
  if (!strcmp(cmd, "scroll")) {
    uint32_t l = hl_kind(K_VLIST);
    if (!l || nw < 2) { fputs("{\"ok\":false}\n", stdout); goto done; }
    float step = (float)atof(w[0]);
    int n = atoi(w[1]), worst = 0, bsteps = 0;
    if (n < 1) n = 1;
    double mx = 0, sum = 0;
    for (int i = 0; i < n; i++) {
      uint64_t t = kuaw_now();
      core_scroll(l, g_nodes[l].vl->scroll + step);
      hl_render();
      double d = elapsed_ms(t);
      if (d > mx) mx = d;
      sum += d;
      int b = core_blank(l);
      if (b > worst) worst = b;
      bsteps += b > 0;
      hl_pump(2);
    }
    hl_pump(20);
    VList *v = g_nodes[l].vl;
    fprintf(stdout, "{\"ok\":true,\"avg\":%.4f,\"max\":%.4f,\"worstBlank\":%d,\"blankSteps\":%d,\"steps\":%d,\"finalBlank\":%d,\"first\":%u,\"count\":%u,\"total\":%u,\"at\":%.2f}\n",
            sum / n, mx, worst, bsteps, n, core_blank(l), v->first, v->count, v->total, v->scroll);
    goto done;
  }
  if (!strcmp(cmd, "gap")) {
    int total_ms = nw > 0 ? atoi(w[0]) : 100;
    bool busy = nw > 1;
    float was_w = g_win_w, was_h = g_win_h;
    uint64_t end = kuaw_now() + (uint64_t)total_ms * 1000000ull, prev = kuaw_now(), maxgap = 0;
    int k = 0;
    while (kuaw_now() < end) {
      if (busy) {
        g_win_w = was_w + (float)((k % 60) * 4);
        g_win_h = was_h + (float)((k % 40) * 3);
        hl_render();
        k++;
      }
      hl_sleep_ms(4);
      hl_drain();
      uint64_t now = kuaw_now();
      if (now - prev > maxgap) maxgap = now - prev;
      prev = now;
    }
    g_win_w = was_w;
    g_win_h = was_h;
    hl_render();
    fprintf(stdout, "{\"ok\":true,\"maxGap\":%.3f,\"resizes\":%d}\n", (double)maxgap / 1e6, k);
    goto done;
  }
  fputs("{\"ok\":false,\"why\":\"不认识的命令\"}\n", stdout);

done:
  fflush(stdout);
  free(wbuf);
}

int main(int ac, char **av) {
  g_t0_boot = kuaw_now();
#ifdef __APPLE__
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
#ifndef _WIN32
  signal(SIGPIPE, SIG_IGN);
#endif
  const PackInfo *pk = pack_load();
  if (pk) {
    g_win_w = (float)pk->width;
    g_win_h = (float)pk->height;
    snprintf(g_title, sizeof g_title, "%s", pk->title);
  }
  const char *file = NULL;
  char **kid = NULL;
  for (int i = 1; i < ac && !kid; i++) {
    if (!strcmp(av[i], "--title") && i + 1 < ac) snprintf(g_title, sizeof g_title, "%s", av[++i]);
    else if (!strcmp(av[i], "--size") && i + 1 < ac) {
      int w = 0, h = 0;
      if (sscanf(av[++i], "%dx%d", &w, &h) == 2 && w >= 100 && h >= 100) { g_win_w = (float)w; g_win_h = (float)h; }
    } else if (!strcmp(av[i], "--scale") && i + 1 < ac) {
      float sc = (float)atof(av[++i]);
      if (sc > 0) g_scale = sc;
    } else if (!strcmp(av[i], "--child") && i + 1 < ac) kid = av + i + 1;
    else if (av[i][0] != '-') file = av[i];
  }
  core_reset();
  core_scale(g_scale);
#ifdef KUAW_WITH_EXT
#ifdef _WIN32
  g_hl_main_tid = GetCurrentThreadId();
#else
  g_hl_main_tid = pthread_self();
#endif
  static const KuawExtUiBridge hl_ui_bridge = {
    KUAW_EXT_UI_HEADLESS,
    hl_ext_root_view,
    hl_ext_scale,
    hl_ext_page_scroll,
    hl_ext_is_main,
    hl_ext_run_main,
    NULL,
    NULL,
  };
  kuaw_ext_set_ui_bridge(&hl_ui_bridge);
  if (kid) kuaw_ext_init_all();
#endif
  if (kid) {
#ifndef _WIN32
    if (!spawn_child_posix(kid)) return 1;
#else
    fprintf(stderr, "Windows 版无头宿主请直接传打包后的 .mjs 或封包运行\n");
    return 1;
#endif
  } else {
    js_start(file);
  }

  size_t cap = 4096, len = 0;
  char *line = malloc(cap);
  int ch;
  while ((ch = next_char()) != EOF) {
    if (ch == '\r') continue;
    if (ch == '\n') {
      line[len] = 0;
      if (len > 0) run_cmd(line);
      len = 0;
      continue;
    }
    if (len + 2 >= cap) {
      cap *= 2;
      line = realloc(line, cap);
    }
    line[len++] = (char)ch;
  }
  if (len > 0) {
    line[len] = 0;
    run_cmd(line);
  }
  free(line);
  free(ed_buf);
  free(ed_mark);
  free(g_mock_menu);
  free(g_mock_dialog);
  free(g_mock_http);
  free(g_mock_share);
  free(g_mock_alert);
  free(g_last_menu);
  free(g_last_http);
  free(g_last_share);
  free(g_last_shell);
  free(g_last_alert);
  free(g_mem_clip);
  free(g_last_tray);
#ifdef KUAW_WITH_EXT
  free(g_mem_clip_png);
  g_mem_clip_png = NULL;
  g_mem_clip_png_len = 0;
  kuaw_ext_shutdown();
#endif
  return 0;
}
