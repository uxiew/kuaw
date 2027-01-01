// 把终端窗格直接画到界面上（K_SURFACE）：屏幕内容不经过 JS，键盘、输入法、鼠标、选区、滚动也都在这里处理。
// JS 只管把一个 <Terminal> 节点和窗格编号配对，并给出字号和配色。
//
// 线程：TermView 和这里的函数都只在界面主线程上用；窗格会被读线程改、被别的线程关掉，所以每次用都要 tv_lock 重新找一遍。
// 取屏幕内容分两步：持锁时只拷贝变了的行，放锁之后再画，所以画得再慢也不会卡住程序的输出。
#pragma once
#include "kuaw.h"
#include <math.h>

typedef struct {
  char ch[128];
  uint8_t len, w;
  uint16_t flags; // SURF_*
  uint32_t fg, bg; // bg = 0：默认底色，不用画
} TvCell;

typedef struct {
  uint16_t y, x0, x1;
  uint8_t active;
} TvMatchSpan;

typedef struct TermView {
  uint32_t node, pane;
  float size, line, pad;             // 字号、行高倍数、四周留白
  float dim;                         // 压暗：画完后再盖几成底色，0 不盖
  uint32_t fg, bg, cursor, select;
  char font[128];                    // 自定义等宽字体族（支持逗号分隔回退，空串走系统默认）
  // 前缀键，比如 Ctrl+B：按下后键盘交给应用，直到应用说还回来
  char leader[48];
  char app_keys[256];                // 归应用的组合键，空格隔开，比如 "Ctrl+, F11"

  GhosttyRenderState rs;
  GhosttyRenderStateRowIterator rows;
  GhosttyRenderStateRowCells cells;
  GhosttySelectionGesture gesture;
  GhosttyMouseEncoder mouse;
  GhosttyRenderStateColors colors;
  GhosttyRenderStateCursor cur;
  TvCell line_buf[KUAW_PTY_MAX_COLS];
  uint32_t find_rev;
  uint16_t match_n;
  TvMatchSpan matches[128];

  float w, h, scale, cw, ch;         // 内容区大小、缩放、一格多大
  float wheel, sub_y;                // 触控板零头累积与亚行像素级平滑回滚偏移
  float bar_y, bar_h, bar_alpha;     // 滚动条滑块与渐隐不透明度
  float glide_ms;                    // 光标跨格临界阻尼弹簧响应时长（毫秒，0 = 直接跳变）
  uint8_t cursor_shape;              // 0=auto(DECSCUSR), 1=block, 2=bar, 3=underline
  bool cursor_blink, smooth_scroll;  // 聚焦态 600ms 智能闪烁与触控板亚行平滑滚动开关
  bool blink_hidden, cur_inited, cur_gliding;
  uint32_t cur_last_pane;
  float cur_last_cw, cur_last_ch;
  float cur_px, cur_py, cur_vx, cur_vy;
  uint64_t last_input_ns, last_blink_ns, last_scroll_ns;
  bool focus, to_app, dragging, reported; // reported：按下事件交给了程序，松开也要给它
  char preedit[256];                 // 输入法正在组的字
} TermView;

static TermView *g_tvs[KUAW_MAX_PTY_PANES];

static struct {
  PtyMutex mu;
  bool mu_inited;
  bool started;
  bool stop;
  bool tick_queued;
  bool fast_mode;
  uint64_t last_tick_ns;
#ifdef _WIN32
  HANDLE thread;
#else
  pthread_t thread;
  PtyWaker waker;
#endif
} g_tv_anim;

static uint64_t tv_now_ns(void) {
  PtyState *st = g_pty_singleton;
  return (st && st->host && st->host->now_ns) ? st->host->now_ns() : 0;
}
static bool tv_has_real_ui(void) {
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  return ui && ui->platform != KUAW_EXT_UI_HEADLESS && ui->run_on_main != NULL;
}
static void tv_damage_cursor_at(TermView *v, float px, float py) {
  if (v->cw <= 0.f || v->ch <= 0.f) return;
  float sub = (v->smooth_scroll && v->bar_h > 0.f) ? v->sub_y : 0.f;
  float r[4] = {fmaxf(0.f, v->pad + px - 2.f), fmaxf(0.f, v->pad + py + sub - 2.f), v->cw * 2.f + 4.f, v->ch + 4.f};
  core_surface_damage(v->node, r);
}
static void tv_on_anim_tick(void *ud) {
  (void)ud;
  if (g_tv_anim.mu_inited) {
    pty_mutex_lock(&g_tv_anim.mu);
    g_tv_anim.tick_queued = false;
    if (g_tv_anim.stop) { pty_mutex_unlock(&g_tv_anim.mu); return; }
    pty_mutex_unlock(&g_tv_anim.mu);
  }
  uint64_t now = tv_now_ns();
  float dt = (g_tv_anim.last_tick_ns && now > g_tv_anim.last_tick_ns) ? (float)(now - g_tv_anim.last_tick_ns) * 1e-9f : 0.008333f;
  if (dt > 0.05f) dt = 0.05f;
  if (dt < 0.001f) dt = 0.001f;
  g_tv_anim.last_tick_ns = now;
  bool any_dirty = false, any_fast = false;
  bool reduce = core_reduce_motion();
  for (int i = 0; i < KUAW_MAX_PTY_PANES; i++) {
    TermView *v = g_tvs[i];
    if (!v || v->cw <= 0.f || v->ch <= 0.f) continue;
    if (v->cur_gliding) {
      int cx = v->cur.viewport_x - (v->cur.wide_tail ? 1 : 0);
      float tx = (float)cx * v->cw, ty = (float)v->cur.viewport_y * v->ch;
      float old_x = v->cur_px, old_y = v->cur_py;
      if (reduce || !v->focus || v->glide_ms <= 0.f || !v->cur.viewport_has_value || !v->cur.visible) {
        v->cur_px = tx; v->cur_py = ty; v->cur_vx = v->cur_vy = 0.f; v->cur_gliding = false;
      } else {
        // 临界阻尼弹簧解析解（zeta = 1.0, wn = 4.2 / tau），连续击键时无损保留速度动量且零过冲
        float tau = fmaxf(0.025f, v->glide_ms * 0.001f);
        float wn = 4.2f / tau;
        float e = expf(-wn * dt);
        float ex = v->cur_px - tx, ey = v->cur_py - ty;
        float cx1 = v->cur_vx + wn * ex, cy1 = v->cur_vy + wn * ey;
        v->cur_px = tx + (ex + cx1 * dt) * e;
        v->cur_py = ty + (ey + cy1 * dt) * e;
        v->cur_vx = (v->cur_vx - wn * cx1 * dt) * e;
        v->cur_vy = (v->cur_vy - wn * cy1 * dt) * e;
        if (fabsf(v->cur_px - tx) < 0.25f && fabsf(v->cur_py - ty) < 0.25f && fabsf(v->cur_vx) < 4.f && fabsf(v->cur_vy) < 4.f) {
          v->cur_px = tx; v->cur_py = ty; v->cur_vx = v->cur_vy = 0.f; v->cur_gliding = false;
        } else {
          any_fast = true;
        }
      }
      tv_damage_cursor_at(v, old_x, old_y);
      tv_damage_cursor_at(v, v->cur_px, v->cur_py);
      any_dirty = true;
    }
    if (v->focus && v->cursor_blink && !reduce && v->cur.viewport_has_value && v->cur.visible && !v->preedit[0]) {
      uint64_t since_in = (now > v->last_input_ns) ? (now - v->last_input_ns) : 0;
      if (since_in < 520000000ull) {
        if (v->blink_hidden) {
          v->blink_hidden = false;
          v->last_blink_ns = now;
          tv_damage_cursor_at(v, v->cur_px, v->cur_py);
          any_dirty = true;
        }
      } else if (!v->last_blink_ns || (now > v->last_blink_ns && (now - v->last_blink_ns) >= 580000000ull)) {
        v->blink_hidden = !v->blink_hidden;
        v->last_blink_ns = now;
        tv_damage_cursor_at(v, v->cur_px, v->cur_py);
        any_dirty = true;
      }
    } else if (v->blink_hidden) {
      v->blink_hidden = false;
      tv_damage_cursor_at(v, v->cur_px, v->cur_py);
      any_dirty = true;
    }
    if (v->bar_h > 0.f && v->bar_alpha > 0.22f && now > v->last_scroll_ns && (now - v->last_scroll_ns) > 850000000ull) {
      float next_a = fmaxf(0.22f, v->bar_alpha - dt * 2.4f);
      if (fabsf(next_a - v->bar_alpha) > 0.005f) {
        v->bar_alpha = next_a;
        float br[4] = {fmaxf(0.f, v->w - 8.f), 0.f, 8.f, v->h};
        core_surface_damage(v->node, br);
        any_dirty = true;
      }
      if (v->bar_alpha > 0.22f) any_fast = true;
    }
  }
  if (g_tv_anim.mu_inited) {
    pty_mutex_lock(&g_tv_anim.mu);
    g_tv_anim.fast_mode = any_fast;
    pty_mutex_unlock(&g_tv_anim.mu);
  }
  if (any_dirty) plat_frame();
}
#ifdef _WIN32
static unsigned __stdcall tv_anim_loop(void *arg) {
#else
static void *tv_anim_loop(void *arg) {
#endif
  (void)arg;
  for (;;) {
    pty_mutex_lock(&g_tv_anim.mu);
    bool stop = g_tv_anim.stop;
    bool fast = g_tv_anim.fast_mode;
    pty_mutex_unlock(&g_tv_anim.mu);
    if (stop) break;
    uint32_t wait_ms = fast ? 8u : 110u;
#ifdef _WIN32
    pty_sleep_ms(wait_ms);
#else
    if (g_tv_anim.waker.r > 0) {
      struct pollfd pfd = {.fd = g_tv_anim.waker.r, .events = POLLIN};
      if (poll(&pfd, 1, (int)wait_ms) > 0) pty_waker_drain(&g_tv_anim.waker);
    } else {
      pty_sleep_ms(wait_ms);
    }
#endif
    const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
    pty_mutex_lock(&g_tv_anim.mu);
    stop = g_tv_anim.stop;
    bool should_post = !stop && !g_tv_anim.tick_queued && ui && ui->platform != KUAW_EXT_UI_HEADLESS && ui->run_on_main;
    if (should_post) g_tv_anim.tick_queued = true;
    pty_mutex_unlock(&g_tv_anim.mu);
    if (stop) break;
    if (should_post) ui->run_on_main(tv_on_anim_tick, NULL);
  }
#ifdef _WIN32
  return 0;
#else
  return NULL;
#endif
}
static void tv_maybe_wake_anim(const TermView *v, bool fast) {
  if (!tv_has_real_ui()) return;
  if (!v || (v->glide_ms <= 0.f && !v->cursor_blink && v->bar_h <= 0.f)) return;
  if (!g_tv_anim.mu_inited) {
    pty_mutex_init(&g_tv_anim.mu);
    g_tv_anim.mu_inited = true;
  }
  pty_mutex_lock(&g_tv_anim.mu);
  if (fast) g_tv_anim.fast_mode = true;
  if (!g_tv_anim.started && !g_tv_anim.stop) {
#ifdef _WIN32
    uintptr_t th = _beginthreadex(NULL, 0, tv_anim_loop, NULL, 0, NULL);
    if (th) { g_tv_anim.thread = (HANDLE)th; g_tv_anim.started = true; }
#else
    pty_waker_open(&g_tv_anim.waker);
    if (pthread_create(&g_tv_anim.thread, NULL, tv_anim_loop, NULL) == 0) g_tv_anim.started = true;
    else pty_waker_close(&g_tv_anim.waker);
#endif
  }
  pty_mutex_unlock(&g_tv_anim.mu);
#ifndef _WIN32
  if (fast && g_tv_anim.waker.w > 0) pty_waker_poke(&g_tv_anim.waker);
#endif
}
static void pty_surface_shutdown(void) {
  if (!g_tv_anim.mu_inited) return;
  pty_mutex_lock(&g_tv_anim.mu);
  g_tv_anim.stop = true;
  bool was_started = g_tv_anim.started;
  g_tv_anim.started = false;
  pty_mutex_unlock(&g_tv_anim.mu);
  if (was_started) {
#ifdef _WIN32
    WaitForSingleObject(g_tv_anim.thread, 2000);
    CloseHandle(g_tv_anim.thread);
    g_tv_anim.thread = NULL;
#else
    pty_waker_poke(&g_tv_anim.waker);
    pthread_join(g_tv_anim.thread, NULL);
    pty_waker_close(&g_tv_anim.waker);
#endif
  }
  g_tv_anim.stop = false;
  g_tv_anim.tick_queued = false;
  g_tv_anim.fast_mode = false;
}

static TermView *tv_of(uint32_t pane) {
  for (int i = 0; i < KUAW_MAX_PTY_PANES; i++)
    if (g_tvs[i] && g_tvs[i]->pane == pane) return g_tvs[i];
  return NULL;
}
/** 找到并锁住窗格；已经关了返回 NULL。用完 pty_mutex_unlock(&p->mu) */
static PtyPane *tv_lock(uint32_t pane) {
  PtyState *st = g_pty_singleton;
  if (!st || !pane) return NULL;
  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, pane);
  if (p) pty_mutex_lock(&p->mu);
  pty_mutex_unlock(&st->reg_mu);
  return p;
}

// ---------- 取内容、标记要重画的地方 ----------
static void tv_damage_rows(TermView *v, int from, int to) {
  float r[4] = {0, v->pad + (float)from * v->ch, v->w, (float)(to - from) * v->ch};
  core_surface_damage(v->node, r);
}

/** 收集当前视口内的全部查找命中区间（持 p->mu 调用），区分普通命中与当前焦点命中，绝不覆盖用户选区 */
static void tv_collect_matches(TermView *v, PtyPane *p) {
  v->match_n = 0;
  v->find_rev = p->find_rev;
  if (!p->find) return;
  (void)ghostty_search_feed(p->find);
  GhosttySelection active_sel = {0};
  bool has_active = ghostty_search_get(p->find, GHOSTTY_SEARCH_DATA_SELECTED_MATCH, &active_sel) == GHOSTTY_SUCCESS;
  GhosttySelection stack_buf[96];
  GhosttySelectionBuffer sb = {.ptr = stack_buf, .cap = 96, .len = 0};
  GhosttySelection *heap_buf = NULL;
  GhosttyResult sr = ghostty_search_get(p->find, GHOSTTY_SEARCH_DATA_VIEWPORT_MATCHES, &sb);
  if (sr == GHOSTTY_OUT_OF_SPACE && sb.len <= 1024 && (heap_buf = (GhosttySelection *)calloc(sb.len, sizeof *heap_buf)) != NULL) {
    sb.ptr = heap_buf;
    sb.cap = sb.len;
    sr = ghostty_search_get(p->find, GHOSTTY_SEARCH_DATA_VIEWPORT_MATCHES, &sb);
  }
  if (sr == GHOSTTY_SUCCESS) {
    for (size_t i = 0; i < sb.len && v->match_n < 128; i++) {
      const GhosttySelection *m = &sb.ptr[i];
      GhosttyPointCoordinate p0 = {0}, p1 = {0};
      if (ghostty_terminal_point_from_grid_ref(p->term, &m->start, GHOSTTY_POINT_TAG_VIEWPORT, &p0) != GHOSTTY_SUCCESS ||
          ghostty_terminal_point_from_grid_ref(p->term, &m->end, GHOSTTY_POINT_TAG_VIEWPORT, &p1) != GHOSTTY_SUCCESS) continue;
      if (p0.y > p1.y || (p0.y == p1.y && p0.x > p1.x)) { GhosttyPointCoordinate tmp = p0; p0 = p1; p1 = tmp; }
      bool is_act = has_active &&
                    m->start.node == active_sel.start.node && m->start.x == active_sel.start.x && m->start.y == active_sel.start.y &&
                    m->end.node == active_sel.end.node && m->end.x == active_sel.end.x && m->end.y == active_sel.end.y;
      for (uint32_t ry = p0.y; ry <= p1.y && ry < (uint32_t)p->rows && v->match_n < 128; ry++) {
        uint16_t x0 = (ry == p0.y) ? p0.x : 0;
        uint16_t x1 = (ry == p1.y) ? p1.x : (uint16_t)(p->cols > 0 ? p->cols - 1 : 0);
        v->matches[v->match_n++] = (TvMatchSpan){.y = (uint16_t)ry, .x0 = x0, .x1 = x1, .active = (uint8_t)(is_act ? 1 : 0)};
      }
    }
  }
  free(heap_buf);
}

/** 从终端取变化。p 已锁；返回时已放锁 */
static void tv_refresh(TermView *v, PtyPane *p) {
  GhosttyRenderStateCursor was = v->cur;
  GhosttyTerminalScrollbar bar = {0};
  uint16_t old_mn = v->match_n;
  uint32_t old_frev = v->find_rev;
  TvMatchSpan old_m[128];
  if (old_mn) memcpy(old_m, v->matches, old_mn * sizeof *old_m);
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &bar);
  tv_collect_matches(v, p);
  bool ok = ghostty_render_state_begin_update(v->rs, p->term) == GHOSTTY_SUCCESS;
  pty_mutex_unlock(&p->mu);
  if (!ok || ghostty_render_state_end_update(v->rs) != GHOSTTY_SUCCESS) return;

  GhosttyRenderStateDirty dirty = GHOSTTY_RENDER_STATE_DIRTY_FULL;
  v->cur = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
  v->colors.size = sizeof v->colors;
  (void)ghostty_render_state_get(v->rs, GHOSTTY_RENDER_STATE_DATA_CURSOR, &v->cur);
  (void)ghostty_render_state_get(v->rs, GHOSTTY_RENDER_STATE_DATA_COLORS, &v->colors);
  (void)ghostty_render_state_get(v->rs, GHOSTTY_RENDER_STATE_DATA_DIRTY, &dirty);

  float bh = 0, by = 0, track = v->h - 4.f;
  if (bar.total > bar.len && bar.offset + bar.len < bar.total) { // 只在往回翻的时候显示
    bh = fmaxf(24.f, track * (float)bar.len / (float)bar.total);
    by = 2.f + (track - bh) * (float)bar.offset / (float)(bar.total - bar.len);
  }
  float old_sub = v->sub_y;
  if (!v->smooth_scroll || bar.total <= bar.len || (bar.offset + bar.len >= bar.total && v->wheel >= 0.f) || (bar.offset == 0 && v->wheel <= 0.f)) {
    v->wheel = 0.f;
    v->sub_y = 0.f;
  } else {
    v->sub_y = -v->wheel;
  }
  bool bar_moved = bh != v->bar_h || by != v->bar_y || old_sub != v->sub_y;
  bool match_changed = old_frev != v->find_rev || old_mn != v->match_n || (old_mn > 0 && memcmp(old_m, v->matches, old_mn * sizeof *old_m) != 0);
  v->bar_h = bh;
  v->bar_y = by;
  if (bh <= 0.f) v->bar_alpha = 0.f;
  else if (bar_moved || v->bar_alpha <= 0.f) {
    v->bar_alpha = 1.f;
    v->last_scroll_ns = tv_now_ns();
    tv_maybe_wake_anim(v, false);
  }

  float was_px = v->cur_px, was_py = v->cur_py;
  bool was_inited = v->cur_inited;
  bool cur_changed = was.viewport_y != v->cur.viewport_y || was.viewport_x != v->cur.viewport_x || was.visible != v->cur.visible || was.visual_style != v->cur.visual_style || was.wide_tail != v->cur.wide_tail;
  if (!v->cur.viewport_has_value || !v->cur.visible || v->cw <= 0.f || v->ch <= 0.f) {
    v->cur_inited = false;
    v->cur_gliding = false;
  } else {
    int cx = v->cur.viewport_x - (v->cur.wide_tail ? 1 : 0);
    float tx = (float)cx * v->cw, ty = (float)v->cur.viewport_y * v->ch;
    if (cur_changed) {
      uint64_t now = tv_now_ns();
      v->blink_hidden = false;
      v->last_input_ns = now;
      v->last_blink_ns = now;
    }
    bool same_grid = was_inited && v->cur_last_pane == v->pane && v->cur_last_cw == v->cw && v->cur_last_ch == v->ch;
    bool far_jump = same_grid && fabsf(ty - v->cur_py) > v->ch * 10.f;
    if (tv_has_real_ui() && v->focus && v->glide_ms > 0.f && !core_reduce_motion() && same_grid && !far_jump && (fabsf(tx - v->cur_px) > 0.5f || fabsf(ty - v->cur_py) > 0.5f)) {
      v->cur_gliding = true;
      g_tv_anim.last_tick_ns = tv_now_ns();
      tv_maybe_wake_anim(v, true);
    } else if (!v->cur_gliding || !same_grid || far_jump) {
      v->cur_px = tx;
      v->cur_py = ty;
      v->cur_vx = v->cur_vy = 0.f;
      v->cur_gliding = false;
    }
    v->cur_inited = true;
    v->cur_last_pane = v->pane;
    v->cur_last_cw = v->cw;
    v->cur_last_ch = v->ch;
  }

  if (dirty == GHOSTTY_RENDER_STATE_DIRTY_FULL || bar_moved || match_changed) core_surface_damage(v->node, NULL);
  else {
    uint16_t y;
    if (dirty == GHOSTTY_RENDER_STATE_DIRTY_PARTIAL && ghostty_render_state_get(v->rs, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &v->rows) == GHOSTTY_SUCCESS)
      while (ghostty_render_state_row_iterator_next_dirty(v->rows, &y)) tv_damage_rows(v, y, y + 1);
    if (cur_changed) {
      tv_damage_rows(v, was.viewport_y, was.viewport_y + 1);
      tv_damage_rows(v, v->cur.viewport_y, v->cur.viewport_y + 1);
      if (was_inited) tv_damage_cursor_at(v, was_px, was_py);
      if (v->cur_inited) tv_damage_cursor_at(v, v->cur_px, v->cur_py);
    }
  }
  (void)ghostty_render_state_clean(v->rs);
}
static void tv_update(TermView *v) {
  PtyPane *p = tv_lock(v->pane);
  if (p) tv_refresh(v, p);
}

/** 读线程发现有新输出，投递到主线程来的 */
static void tv_on_wake(void *ud) {
  uint32_t pane = (uint32_t)(uintptr_t)ud;
  TermView *v = tv_of(pane);
  PtyPane *p = tv_lock(pane);
  if (!p) return;
  p->wake_pending = false; // 要在取内容之前清：之后再来的输出会重新投递，不会漏
  if (!v) { pty_mutex_unlock(&p->mu); return; }
  tv_refresh(v, p);
  plat_frame();
}
static void pty_surface_wake(uint32_t pane) {
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  if (ui && ui->run_on_main) ui->run_on_main(tv_on_wake, (void *)(uintptr_t)pane);
}

// ---------- 画 ----------
static uint32_t tv_rgb(GhosttyColorRgb c) { return (uint32_t)c.r << 24 | (uint32_t)c.g << 16 | (uint32_t)c.b << 8 | 255u; }
static uint32_t tv_fade(uint32_t rgba, float a) { return (rgba & ~255u) | (uint32_t)((float)(rgba & 255u) * a + .5f); }
static uint32_t tv_color(const TermView *v, const GhosttyStyleColor *c, uint32_t none) {
  return c->tag == GHOSTTY_STYLE_COLOR_RGB ? tv_rgb(c->value.rgb) : c->tag == GHOSTTY_STYLE_COLOR_PALETTE ? tv_rgb(v->colors.palette[c->value.palette]) : none;
}

/** 把一行读进 line_buf，返回列数 */
static int tv_read_row(TermView *v, int row_y) {
  GhosttyRenderStateRowSelection sel = GHOSTTY_INIT_SIZED(GhosttyRenderStateRowSelection);
  bool has_sel = ghostty_render_state_row_get(v->rows, GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION, &sel) == GHOSTTY_SUCCESS;
  if (ghostty_render_state_row_get(v->rows, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &v->cells) != GHOSTTY_SUCCESS) return 0;
  int n = 0;
  VtCell c;
  while (n < KUAW_PTY_MAX_COLS && ghostty_render_state_row_cells_next(v->cells)) {
    TvCell *o = &v->line_buf[n];
    if (!vt_cell_read(v->cells, &c)) { // 双宽字的右半格：底色跟左半格走
      *o = (TvCell){.bg = n ? v->line_buf[n - 1].bg : 0};
      n++;
      continue;
    }
    uint32_t fg = tv_color(v, &c.st.fg_color, v->fg), bg = tv_color(v, &c.st.bg_color, 0);
    if (c.st.flags & GHOSTTY_STYLE_FLAG_INVERSE) { uint32_t t = fg; fg = bg ? bg : v->bg; bg = t; }
    if (c.st.flags & GHOSTTY_STYLE_FLAG_FAINT) fg = tv_fade(fg, .55f);
    for (uint16_t mi = 0; mi < v->match_n; mi++) {
      if (v->matches[mi].y == (uint16_t)row_y && n >= v->matches[mi].x0 && n <= v->matches[mi].x1) {
        bg = v->matches[mi].active ? 0xF97316D8u : 0xF59E0B5Cu;
        if (v->matches[mi].active) { fg = 0xFFFFFFFFu; break; }
      }
    }
    if (has_sel && n >= sel.start_x && n <= sel.end_x) bg = v->select;
    o->fg = fg;
    o->bg = bg;
    o->w = c.wide ? 2 : 1;
    o->flags = (uint16_t)(((c.st.flags & GHOSTTY_STYLE_FLAG_BOLD) ? SURF_BOLD : 0) | ((c.st.flags & GHOSTTY_STYLE_FLAG_ITALIC) ? SURF_ITALIC : 0) |
                          ((c.st.flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH) ? SURF_STRIKE : 0) | (GHOSTTY_STYLE_UNDERLINE(c.st) ? SURF_UNDERLINE : 0));
    o->len = (uint8_t)(c.len < sizeof o->ch ? c.len : 0);
    memcpy(o->ch, c.text, o->len);
    n++;
  }
  return n;
}

/**
 * 制表符（U+2500～257F）和方块（U+2580～259F）自己画：一格的宽高取整过，字体里的线段接不上，表格会断断续续。
 * 画不了的（斜线）返回 false，交给字体。t 是细线的粗细
 */
static bool tv_draw_box(const TermView *v, void *g, float x, float y, uint32_t cp, uint32_t rgba) {
  // 每个字符向 左 右 上 下 伸出的线：0 没有，1 细，2 粗，3 双线
  static const char arms[] =
    "1100" "2200" "0011" "0022" "1100" "2200" "0011" "0022" "1100" "2200" "0011" "0022" "0101" "0201" "0102" "0202"  // 2500
    "1001" "2001" "1002" "2002" "0110" "0210" "0120" "0220" "1010" "2010" "1020" "2020" "0111" "0211" "0121" "0112"  // 2510
    "0122" "0221" "0212" "0222" "1011" "2011" "1021" "1012" "1022" "2021" "2012" "2022" "1101" "2101" "1201" "2201"  // 2520
    "1102" "2102" "1202" "2202" "1110" "2110" "1210" "2210" "1120" "2120" "1220" "2220" "1111" "2111" "1211" "2211"  // 2530
    "1121" "1112" "1122" "2121" "1221" "2112" "1212" "2221" "2212" "2122" "1222" "2222" "1100" "2200" "0011" "0022"  // 2540
    "3300" "0033" "0301" "0103" "0303" "3001" "1003" "3003" "0310" "0130" "0330" "3010" "1030" "3030" "0311" "0133"  // 2550
    "0333" "3011" "1033" "3033" "3301" "1103" "3303" "3310" "1130" "3330" "3311" "1133" "3333" "0101" "1001" "1010"  // 2560
    "0110" "0000" "0000" "0000" "1000" "0010" "0100" "0001" "2000" "0020" "0200" "0002" "1200" "0012" "2100" "0021"; // 2570
  float px = 1.f / (v->scale > 0 ? v->scale : 1), w = v->cw, h = v->ch;
#define PX(a) (roundf((a) / px) * px) // 对齐到物理像素，边缘才不发虚
  if (cp >= 0x2580 && cp <= 0x259F) {
    static const uint8_t quads[] = {4, 8, 1, 13, 9, 7, 11, 2, 6, 14}; // 2596～259F：1 左上 2 右上 4 左下 8 右下
    if (cp == 0x2580) plat_surface_fill(g, x, y, w, PX(h / 2), rgba);
    else if (cp <= 0x2588) { float t = PX(h * (float)(cp - 0x2580) / 8); plat_surface_fill(g, x, y + h - t, w, t, rgba); }
    else if (cp <= 0x258F) plat_surface_fill(g, x, y, PX(w * (float)(0x2590 - cp) / 8), h, rgba);
    else if (cp == 0x2590) plat_surface_fill(g, x + PX(w / 2), y, w - PX(w / 2), h, rgba);
    else if (cp <= 0x2593) plat_surface_fill(g, x, y, w, h, tv_fade(rgba, .25f * (float)(cp - 0x2590)));
    else if (cp == 0x2594) plat_surface_fill(g, x, y, w, PX(h / 8), rgba);
    else if (cp == 0x2595) plat_surface_fill(g, x + w - PX(w / 8), y, PX(w / 8), h, rgba);
    else for (int i = 0; i < 4; i++) {
      float hx = PX(w / 2), hy = PX(h / 2);
      if (quads[cp - 0x2596] >> i & 1) plat_surface_fill(g, x + (i & 1 ? hx : 0), y + (i & 2 ? hy : 0), i & 1 ? w - hx : hx, i & 2 ? h - hy : hy, rgba);
    }
    return true;
  }
  if (cp < 0x2500 || cp > 0x257F || (cp >= 0x2571 && cp <= 0x2573)) return false;
  const char *a = arms + (cp - 0x2500) * 4;
  float t = fmaxf(px, PX(v->size / 13.f)), mx = PX((w - t) / 2), my = PX((h - t) / 2);
  if (cp >= 0x256D && cp <= 0x2570) { // 圆角：用一串小方块沿四分之一圆画，两头接到格子边
    bool to_r = a[1] != '0', to_d = a[3] != '0';
    float r = fminf(w, h) / 2, cx = to_r ? mx + r : mx - r, cy = to_d ? my + r : my - r;
    for (int i = 0; i <= 24; i++) {
      float ang = 1.5707963f * (float)i / 24.f;
      plat_surface_fill(g, x + cx + (to_r ? -r : r) * cosf(ang), y + cy + (to_d ? -r : r) * sinf(ang), t, t, rgba);
    }
    if (to_r) plat_surface_fill(g, x + cx, y + my, w - cx, t, rgba); else plat_surface_fill(g, x, y + my, cx + t, t, rgba);
    if (to_d) plat_surface_fill(g, x + mx, y + cy, t, h - cy, rgba); else plat_surface_fill(g, x + mx, y, t, cy + t, rgba);
    return true;
  }
  for (int i = 0; i < 4; i++) {
    int k = a[i] - '0';
    if (!k) continue;
    float th = k == 2 ? t * 2 : t, spread = k == 3 ? t * 1.5f : 0; // 双线：中线上下（左右）各偏一点画两条
    float x0 = mx - spread, x1 = mx + t + spread, y0 = my - spread, y1 = my + t + spread; // 各条线在中心相接的范围，拐角正好盖住，不多不少
    for (int side = spread > 0 ? -1 : 0; side <= 1; side += 2) {
      float bx = PX((w - th) / 2 + (float)side * spread), by = PX((h - th) / 2 + (float)side * spread);
      if (i == 0) plat_surface_fill(g, x, y + by, x1, th, rgba);
      else if (i == 1) plat_surface_fill(g, x + x0, y + by, w - x0, th, rgba);
      else if (i == 2) plat_surface_fill(g, x + bx, y, th, y1, rgba);
      else plat_surface_fill(g, x + bx, y + y0, th, h - y0, rgba);
      if (!side) break;
    }
  }
#undef PX
  return true;
}
static uint32_t tv_cp(const TvCell *c) { // 只管三字节的：制表符都在这一段
  const uint8_t *b = (const uint8_t *)c->ch;
  return c->len == 3 && b[0] >= 0xE0 && b[0] < 0xF0 ? (uint32_t)(b[0] & 15) << 12 | (uint32_t)(b[1] & 63) << 6 | (b[2] & 63) : 0;
}
static bool tv_is_box(const TvCell *c) {
  uint32_t cp = tv_cp(c);
  return cp >= 0x2500 && cp <= 0x259F && !(cp >= 0x2571 && cp <= 0x2573);
}

static bool tv_single(const TvCell *c) { // 一格宽、只有一个码点：能和左右的字一起画
  uint8_t b = (uint8_t)c->ch[0];
  return c->w == 1 && c->len == (b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4);
}
static void tv_draw_row(TermView *v, void *g, float x, float y, int n, float a) {
  TvCell *L = v->line_buf;
  for (int i = 0, j; i < n; i = j) { // 底色：颜色相同的连成一块，中间不会有接缝
    for (j = i + 1; j < n && L[j].bg == L[i].bg; j++) {}
    if (L[i].bg) plat_surface_fill(g, x + (float)i * v->cw, y, (float)(j - i) * v->cw, v->ch, tv_fade(L[i].bg, a));
  }
  char run[KUAW_PTY_MAX_COLS * 4];
  float ty = y + (v->ch - v->ch / v->line) / 2.f; // 行高放大时，字在行里居中
  for (int i = 0; i < n;) {
    const TvCell *c = &L[i];
    bool ink = c->len && (c->len > 1 || c->ch[0] != ' ' || (c->flags & (SURF_UNDERLINE | SURF_STRIKE)));
    if (!ink) { i++; continue; }
    if (tv_is_box(c) && tv_draw_box(v, g, x + (float)i * v->cw, y, tv_cp(c), tv_fade(c->fg, a))) { i++; continue; }
    if (!tv_single(c)) {
      float mid = c->w == 2 && c->len <= 3 ? fmaxf(0, (v->cw * 2 - v->size) / 2) : 0; // 汉字宽一个字号，在两格里居中；emoji 本来就占满
      plat_surface_text(g, x + (float)i * v->cw + mid, ty, c->ch, c->len, 0, v->size, c->flags, tv_fade(c->fg, a));
      i += c->w;
      continue;
    }
    uint32_t len = 0, keep = 0;
    int j = i;
    for (; j < n; j++) { // 同色同样式的一次画完，中间的空格也带上，省得一个单词一次调用
      const TvCell *t = &L[j];
      bool blank = !t->len || (t->len == 1 && t->ch[0] == ' ' && !(t->flags & (SURF_UNDERLINE | SURF_STRIKE)));
      if (blank ? (c->flags & (SURF_UNDERLINE | SURF_STRIKE)) != 0 || t->w == 0 : !tv_single(t) || tv_is_box(t) || t->fg != c->fg || t->flags != c->flags) break;
      if (blank) run[len++] = ' ';
      else {
        memcpy(run + len, t->ch, t->len);
        len += t->len;
        keep = len;
      }
    }
    plat_surface_text(g, x + (float)i * v->cw, ty, run, keep, v->cw, v->size, c->flags, tv_fade(c->fg, a));
    i = j;
  }
}

static int tv_text_cols(const char *s) {
  int n = 0;
  for (; *s; s++)
    if (((uint8_t)*s & 0xC0) != 0x80) n += (uint8_t)*s >= 0xE3 ? 2 : 1; // 组字中的内容，中日韩占两格，拼音占一格
  return n;
}
static void tv_draw_cursor(TermView *v, void *g, float x0, float y0, const TvCell *c, int row_n, const float dirty[4], float a) {
  if (!v->cur.viewport_has_value) return;
  int cx = v->cur.viewport_x - (v->cur.wide_tail ? 1 : 0);
  uint32_t col = tv_fade(v->colors.cursor_has_value ? tv_rgb(v->colors.cursor) : v->cursor, a);
  if (v->preedit[0]) {
    float x = x0 + (float)cx * v->cw, y = y0 + (float)v->cur.viewport_y * v->ch;
    if (y + v->ch <= dirty[1] || y >= dirty[1] + dirty[3]) return;
    int cols = tv_text_cols(v->preedit), room = (row_n > cx ? row_n : cx + cols) - cx;
    if (cols > room) x -= (float)(cols - room) * v->cw; // 行尾放不下就往左挪，保证看得见
    if (x < x0) x = x0;
    plat_surface_fill(g, x, y, (float)cols * v->cw, v->ch, tv_fade(v->bg, a));
    plat_surface_text(g, x, y + (v->ch - v->ch / v->line) / 2.f, v->preedit, (uint32_t)strlen(v->preedit), 0, v->size, SURF_UNDERLINE, tv_fade(v->fg, a));
    plat_surface_fill(g, x + (float)cols * v->cw, y, 2, v->ch, col);
    return;
  }
  if (!v->cur.visible) return;
  if (v->focus && v->cursor_blink && v->blink_hidden && !core_reduce_motion()) return;
  float px = v->cur_inited ? v->cur_px : (float)cx * v->cw;
  float py = v->cur_inited ? v->cur_py : (float)v->cur.viewport_y * v->ch;
  float x = x0 + px, y = y0 + py, w = v->cw;
  if (y + v->ch <= dirty[1] || y >= dirty[1] + dirty[3]) return;
  if (!v->cur_gliding && c && c->w == 2) w *= 2;
  int st = v->cursor_shape == 1 ? (int)GHOSTTY_CURSOR_STYLE_BLOCK
    : v->cursor_shape == 2 ? (int)GHOSTTY_CURSOR_STYLE_BAR
    : v->cursor_shape == 3 ? (int)GHOSTTY_CURSOR_STYLE_UNDERLINE
    : (int)v->cur.visual_style;
  if (!v->focus) { // 没有焦点：空心框，一眼看出按键不会进这里
    plat_surface_fill(g, x, y, w, 1, col);
    plat_surface_fill(g, x, y + v->ch - 1, w, 1, col);
    plat_surface_fill(g, x, y, 1, v->ch, col);
    plat_surface_fill(g, x + w - 1, y, 1, v->ch, col);
  } else if (st == (int)GHOSTTY_CURSOR_STYLE_BAR) plat_surface_fill(g, x, y, 2, v->ch, col);
  else if (st == (int)GHOSTTY_CURSOR_STYLE_UNDERLINE) plat_surface_fill(g, x, y + v->ch - 2, w, 2, col);
  else if (v->cur_gliding) {
    plat_surface_fill(g, x, y, w, v->ch, tv_fade(col, .76f));
  } else {
    plat_surface_fill(g, x, y, w, v->ch, col);
    if (c && c->len) plat_surface_text(g, x, y + (v->ch - v->ch / v->line) / 2.f, c->ch, c->len, 0, v->size, c->flags, tv_fade(v->bg, a));
  }
}

static void tv_paint(void *ud, void *g, const float box[4], const float dirty[4], float alpha) {
  TermView *v = (TermView *)ud;
  float fx0 = fmaxf(box[0], dirty[0]), fy0 = fmaxf(box[1], dirty[1]);
  float fx1 = fminf(box[0] + box[2], dirty[0] + dirty[2]), fy1 = fminf(box[1] + box[3], dirty[1] + dirty[3]);
  if (fx1 <= fx0 || fy1 <= fy0) return;
  plat_surface_set_font(v->font);
  plat_surface_fill(g, fx0, fy0, fx1 - fx0, fy1 - fy0, tv_fade(v->bg, alpha));
  if (v->ch <= 0 || ghostty_render_state_get(v->rs, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &v->rows) != GHOSTTY_SUCCESS) return;
  float sub = (v->smooth_scroll && v->bar_h > 0.f) ? v->sub_y : 0.f;
  float x = box[0] + v->pad, top = box[1] + v->pad;
  TvCell cur_cell = {0};
  bool has_cur_cell = false;
  int cur_row_n = 0;
  int cur_cx = v->cur.viewport_x - (v->cur.wide_tail ? 1 : 0);
  for (int r = 0; ghostty_render_state_row_iterator_next(v->rows); r++) {
    float y = top + (float)r * v->ch + sub;
    if (y >= dirty[1] + dirty[3] || y >= box[1] + box[3]) break;
    if (y + v->ch <= dirty[1]) continue;
    int n = tv_read_row(v, r);
    tv_draw_row(v, g, x, y, n, alpha);
    if (r == v->cur.viewport_y) {
      cur_row_n = n;
      if (cur_cx >= 0 && cur_cx < n) { cur_cell = v->line_buf[cur_cx]; has_cur_cell = true; }
    }
  }
  tv_draw_cursor(v, g, x, top + sub, has_cur_cell ? &cur_cell : NULL, cur_row_n, dirty, alpha);
  if (sub != 0.f && v->pad > 0.f) {
    plat_surface_fill(g, box[0], box[1], box[2], v->pad, tv_fade(v->bg, alpha));
    plat_surface_fill(g, box[0], box[1] + box[3] - v->pad, box[2], v->pad, tv_fade(v->bg, alpha));
  }
  if (v->bar_h > 0) {
    float ba = v->bar_alpha > 0.f ? v->bar_alpha : 1.f;
    plat_surface_fill(g, box[0] + box[2] - 6, box[1] + v->bar_y, 4, v->bar_h, tv_fade(v->fg, .38f * ba * alpha));
  }
  // 在这里盖而不是让应用在上面叠一层半透明的框：有底色的浮动框会拦住点击，压暗的窗格就点不动了
  if (v->dim > 0) plat_surface_fill(g, fx0, fy0, fx1 - fx0, fy1 - fy0, tv_fade(v->bg, v->dim * alpha));
}

// ---------- 尺寸与焦点 ----------
static void tv_fit(TermView *v) {
  float w, h;
  plat_surface_set_font(v->font);
  plat_surface_cell(v->size, &w, &h);
  v->cw = w;
  v->ch = ceilf(h * v->line);
  if (v->w <= 0 || v->h <= 0 || v->cw <= 0 || v->ch <= 0) return;
  int cols = (int)((v->w - v->pad * 2) / v->cw), rows = (int)((v->h - v->pad * 2) / v->ch);
  PtyPane *p = tv_lock(v->pane);
  if (!p) return;
  bool changed = cols != p->cols || rows != p->rows;
  if (changed) vt_resize(p, cols, rows);
  cols = p->cols;
  rows = p->rows;
  tv_refresh(v, p);
  if (!changed) return;
  if ((p = tv_lock(v->pane))) { // 通知程序新尺寸要拿 PTY 句柄，它自己加锁，所以这里先放开
    pty_mutex_unlock(&p->mu);
    pty_os_resize(p, cols, rows);
  }
}
static void tv_resize(void *ud, float w, float h, float scale) {
  TermView *v = (TermView *)ud;
  v->w = w;
  v->h = h;
  v->scale = scale;
  tv_fit(v);
}

/** 写给程序。never 等：写不进去的由读线程接着写，界面不能因为程序不读输入就卡住 */
static void tv_send(TermView *v, const char *s, size_t n, bool typed) {
  PtyPane *p = n ? tv_lock(v->pane) : NULL;
  if (!p) return;
  pty_os_send_locked(p, s, n);
  if (!typed) { pty_mutex_unlock(&p->mu); return; }
  v->wheel = 0.f;
  v->sub_y = 0.f;
  v->blink_hidden = false;
  v->last_input_ns = v->last_blink_ns = tv_now_ns();
  bool follow = true; // 一打字就回到最底下，并放掉选区
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_VIEWPORT_ACTIVE, &follow);
  (void)ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
  if (!follow) vt_scroll_to(p, -1);
  tv_refresh(v, p);
}

static void tv_focus(void *ud, bool on) {
  TermView *v = (TermView *)ud;
  v->focus = on;
  v->to_app = false;
  v->blink_hidden = false;
  v->last_input_ns = v->last_blink_ns = tv_now_ns();
  if (!on && v->cur_inited && v->cur.viewport_has_value) {
    int cx = v->cur.viewport_x - (v->cur.wide_tail ? 1 : 0);
    v->cur_px = (float)cx * v->cw;
    v->cur_py = (float)v->cur.viewport_y * v->ch;
    v->cur_vx = v->cur_vy = 0.f;
    v->cur_gliding = false;
  }
  if (on) tv_maybe_wake_anim(v, false);
  core_surface_damage(v->node, NULL);
  PtyPane *p = tv_lock(v->pane);
  if (!p) return;
  uint8_t b[8];
  size_t n = 0;
  if (vt_mode(p, GHOSTTY_MODE_FOCUS_EVENT) && ghostty_focus_encode(on ? GHOSTTY_FOCUS_GAINED : GHOSTTY_FOCUS_LOST, b, sizeof b, &n) == GHOSTTY_SUCCESS && n) pty_os_send_locked(p, b, n);
  pty_mutex_unlock(&p->mu);
}

// ---------- 键盘与输入法 ----------
static GhosttyMods tv_mods(uint32_t m) {
  return (GhosttyMods)(((m & KMOD_CTRL) ? GHOSTTY_MODS_CTRL : 0) | ((m & KMOD_SHIFT) ? GHOSTTY_MODS_SHIFT : 0) | ((m & KMOD_ALT) ? GHOSTTY_MODS_ALT : 0) | ((m & KMOD_META) ? GHOSTTY_MODS_SUPER : 0));
}
static void tv_scroll_rows(TermView *v, int rows) {
  PtyPane *p = rows ? tv_lock(v->pane) : NULL;
  if (!p) return;
  GhosttyTerminalScrollViewport to = {.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA, .value = {.delta = rows}};
  (void)ghostty_terminal_scroll_viewport(p->term, to);
  tv_refresh(v, p);
}

/** 按下的键在不在这张表里。表是空格隔开的组合键 */
static bool tv_key_in(const char *list, const char *name, GhosttyMods mods) {
  for (size_t n; *list; list += n + (list[n] == ' ')) {
    char one[32];
    GhosttyMods m;
    n = strcspn(list, " ");
    if (!n || n >= sizeof one) continue;
    memcpy(one, list, n);
    one[n] = 0;
    const char *key = vt_key_split(one, &m);
    if (m == mods && strlen(key) == strlen(name) && vt_ieq_n(name, key, strlen(key))) return true;
  }
  return false;
}
static int tv_key(void *ud, const KKey *k) {
  TermView *v = (TermView *)ud;
  GhosttyMods mods = tv_mods(k->mods);
  if (v->to_app) return SURF_KEY_APP;
  if (k->mods & KMOD_META) return SURF_KEY_APP; // macOS 的 ⌘ 组合、其他系统的 Win 键：终端里的程序本来就收不到
#ifndef __APPLE__
  if ((k->mods & KMOD_CTRL) && (k->mods & KMOD_SHIFT)) return SURF_KEY_APP; // Ctrl+字母要留给终端（Ctrl+C 是中断），应用的快捷键用 Ctrl+Shift
#endif
  if (tv_key_in(v->app_keys, k->name, mods)) return SURF_KEY_APP;
  if (!k->up && tv_key_in(v->leader, k->name, mods)) {
    v->to_app = true;
    return SURF_KEY_APP;
  }
  if (!k->up && mods == GHOSTTY_MODS_SHIFT) { // 翻看历史
    int page = (int)((v->h - v->pad * 2) / v->ch) - 1, by = !strcmp(k->name, "PageUp") ? -page : !strcmp(k->name, "PageDown") ? page : !strcmp(k->name, "Home") ? -1000000 : !strcmp(k->name, "End") ? 1000000 : 0;
    if (by) { tv_scroll_rows(v, by); return SURF_KEY_EATEN; }
  }
  PtyPane *p = tv_lock(v->pane);
  if (!p) return SURF_KEY_EATEN;
  uint8_t kitty = 0;
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_KITTY_KEYBOARD_FLAGS, &kitty);
  bool plain = k->text[0] && !(mods & GHOSTTY_MODS_CTRL);
#ifndef __APPLE__
  plain = plain && !(mods & GHOSTTY_MODS_ALT); // macOS 上 Option+字母是在打特殊字符，其他系统 Alt+字母是给程序的
#endif
  if (plain && !(kitty & GHOSTTY_KITTY_KEY_REPORT_ALL)) { // 普通打字交给输入法，上屏的字走 tv_text
    pty_mutex_unlock(&p->mu);
    return k->up ? SURF_KEY_EATEN : SURF_KEY_TEXT;
  }
  char out[64];
  size_t n = vt_encode_event(p, k->name, mods, k->up ? GHOSTTY_KEY_ACTION_RELEASE : k->repeat ? GHOSTTY_KEY_ACTION_REPEAT : GHOSTTY_KEY_ACTION_PRESS, k->text, out, sizeof out);
  pty_mutex_unlock(&p->mu);
  tv_send(v, out, n, !k->up);
  return SURF_KEY_EATEN;
}
static void tv_text(void *ud, const char *s, uint32_t n) { tv_send((TermView *)ud, s, n, true); }
static void tv_preedit(void *ud, const char *s, uint32_t n) {
  TermView *v = (TermView *)ud;
  vt_put(v->preedit, sizeof v->preedit, s, n);
  tv_damage_rows(v, v->cur.viewport_y, v->cur.viewport_y + 1);
}
static bool tv_caret(void *ud, float out[4]) {
  TermView *v = (TermView *)ud;
  if (!v->cur.viewport_has_value) return false;
  out[0] = v->pad + (float)v->cur.viewport_x * v->cw;
  out[1] = v->pad + (float)v->cur.viewport_y * v->ch;
  out[2] = v->cw;
  out[3] = v->ch;
  return true;
}

// ---------- 鼠标 ----------
/** 程序要鼠标（vim、htop 之类开了鼠标上报）就编给它。Shift 按着时一律归我们，这样在这些程序里也能选字 */
static bool tv_report(TermView *v, GhosttyMouseAction act, GhosttyMouseButton btn, float x, float y, uint32_t mods, int times) {
  PtyPane *p = (mods & KMOD_SHIFT) ? NULL : tv_lock(v->pane);
  if (!p) return false;
  bool on = false;
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING, &on);
  GhosttyMouseEvent ev = NULL;
  if (on && (v->mouse || ghostty_mouse_encoder_new(NULL, &v->mouse) == GHOSTTY_SUCCESS) && ghostty_mouse_event_new(NULL, &ev) == GHOSTTY_SUCCESS) {
    float s = v->scale > 0 ? v->scale : 1;
    uint32_t pad = (uint32_t)(v->pad * s);
    GhosttyMouseEncoderSize sz = GHOSTTY_INIT_SIZED(GhosttyMouseEncoderSize);
    sz.screen_width = (uint32_t)(v->w * s);
    sz.screen_height = (uint32_t)(v->h * s);
    sz.cell_width = (uint32_t)(v->cw * s + .5f);
    sz.cell_height = (uint32_t)(v->ch * s + .5f);
    sz.padding_top = sz.padding_bottom = sz.padding_left = sz.padding_right = pad;
    bool held = v->reported, once = true;
    uint8_t out[128];
    size_t n = 0;
    (void)ghostty_mouse_encoder_set_from_terminal(v->mouse, p->term);
    (void)ghostty_mouse_encoder_set(v->mouse, GHOSTTY_MOUSE_ENCODER_OPT_SIZE, &sz);
    (void)ghostty_mouse_encoder_set(v->mouse, GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED, &held);
    (void)ghostty_mouse_encoder_set(v->mouse, GHOSTTY_MOUSE_ENCODER_OPT_TRACK_LAST_CELL, &once);
    (void)ghostty_mouse_event_set_action(ev, act);
    if (btn != GHOSTTY_MOUSE_BUTTON_UNKNOWN) (void)ghostty_mouse_event_set_button(ev, btn);
    (void)ghostty_mouse_event_set_mods(ev, tv_mods(mods));
    (void)ghostty_mouse_event_set_position(ev, (GhosttyMousePosition){x * s, y * s});
    if (ghostty_mouse_encoder_encode(v->mouse, ev, out, sizeof out, &n) == GHOSTTY_SUCCESS && n)
      while (times-- > 0) pty_os_send_locked(p, out, n);
  }
  ghostty_mouse_event_free(ev);
  pty_mutex_unlock(&p->mu);
  return on;
}

static bool tv_ref_at(TermView *v, PtyPane *p, float x, float y, GhosttyGridRef *out) {
  int c = (int)floorf((x - v->pad) / v->cw), r = (int)floorf((y - v->pad) / v->ch);
  GhosttyPoint pt = {.tag = GHOSTTY_POINT_TAG_VIEWPORT, .value = {.coordinate = {
    .x = (uint16_t)(c < 0 ? 0 : c >= p->cols ? p->cols - 1 : c), .y = (uint32_t)(r < 0 ? 0 : r >= p->rows ? p->rows - 1 : r)}}};
  return ghostty_terminal_grid_ref(p->term, pt, out) == GHOSTTY_SUCCESS;
}
static bool tv_is_ascii_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool tv_is_ascii_alnum(char c) { return tv_is_ascii_alpha(c) || (c >= '0' && c <= '9'); }

/** 判断提取出的词元是否是可点击的网址或代码文件/堆栈路径（排除 127.0.0.1、v0.2.0 等纯数字点号或命令行标志） */
static bool tv_is_semantic_link(const char *s) {
  if (!s || !s[0] || s[0] == '-') return false;
  if (!strncmp(s, "http://", 7) || !strncmp(s, "https://", 8) || !strncmp(s, "mailto:", 7) || !strncmp(s, "file://", 7)) return true;
  if (strstr(s, "://")) return false;
  if ((s[0] == '/' && s[1] && s[1] != '/') || !strncmp(s, "./", 2) || !strncmp(s, "../", 3) || !strncmp(s, "~/", 2)) return true;
  if (tv_is_ascii_alpha(s[0]) && s[1] == ':' && (s[2] == '\\' || s[2] == '/')) return true;
  const char *sep = strchr(s, '/');
  if (!sep) sep = strchr(s, '\\');
  if (sep && sep > s && sep[1] && sep[1] != '/' && sep[1] != '\\') return true;
  // 独立文件名（如 App.vue:42、Cargo.toml、main.c(12,4)）：扩展名必须至少含一个字母，避免把 IP 或版本号误判为文件
  const char *end = s + strlen(s);
  const char *loc = strchr(s, ':');
  const char *par = strchr(s, '(');
  if (par && (!loc || par < loc)) loc = par;
  if (loc) end = loc;
  const char *dot = NULL;
  for (const char *q = s + 1; q < end; q++) if (*q == '.') dot = q;
  if (!dot || dot + 1 >= end || (end - dot - 1) > 10) return false;
  bool has_alpha = false;
  for (const char *q = dot + 1; q < end; q++) {
    if (!tv_is_ascii_alnum(*q)) return false;
    if (tv_is_ascii_alpha(*q)) has_alpha = true;
  }
  return has_alpha;
}

/** 按住 ⌘（其他系统是 Ctrl）点链接：先认程序标的超链接（OSC 8），再识别网址或文件:行:列路径，连同当前窗格目录交给前端决定如何打开 */
static bool tv_open_link(TermView *v, float x, float y) {
  static const uint32_t stops[] = {
    ' ', '\t', '"', '\'', '`', '<', '>', '[', ']', '{', '}', '|',
    0x3001, 0x3002, 0xFF0C, 0xFF08, 0xFF09, 0xFF1A, 0xFF1B,
    0x3010, 0x3011, 0x300C, 0x300D, 0x300E, 0x300F, 0x201C, 0x201D, 0x2018, 0x2019
  };
  char url[2048] = {0}, cwd_copy[512] = {0};
  PtyPane *p = tv_lock(v->pane);
  if (!p) return false;
  snprintf(cwd_copy, sizeof cwd_copy, "%s", p->cwd);
  GhosttyTerminalSelectWordOptions o = GHOSTTY_INIT_SIZED(GhosttyTerminalSelectWordOptions);
  if (tv_ref_at(v, p, x, y, &o.ref)) {
    size_t n = 0;
    if (ghostty_grid_ref_hyperlink_uri(&o.ref, (uint8_t *)url, sizeof url - 1, &n) != GHOSTTY_SUCCESS || !n) {
      GhosttySelection sel;
      o.boundary_codepoints = stops;
      o.boundary_codepoints_len = sizeof stops / sizeof *stops;
      uint8_t *t = ghostty_terminal_select_word(p->term, &o, &sel) == GHOSTTY_SUCCESS ? vt_selection_text(p, &sel, &n) : NULL;
      if (t) vt_put(url, sizeof url, t, n);
      if (t) ghostty_free(NULL, t, n);
      // 剥离外层成对圆括号（如 (https://...) 或 (src/a.ts:10)），同时保留编译器堆栈里的 src/a.ts(10,4)
      while (url[0] == '(') {
        size_t l = strlen(url);
        memmove(url, url + 1, l);
        if (l > 1 && url[l - 2] == ')') url[l - 2] = 0;
      }
      for (n = strlen(url); n && strchr(".,;:!?", url[n - 1]); n--) url[n - 1] = 0;
      for (;;) {
        int open_p = 0, close_p = 0;
        n = strlen(url);
        for (size_t i = 0; i < n; i++) {
          if (url[i] == '(') open_p++;
          else if (url[i] == ')') close_p++;
        }
        if (n > 0 && url[n - 1] == ')' && close_p > open_p) url[n - 1] = 0;
        else break;
      }
      for (n = strlen(url); n && strchr(".,;:!?", url[n - 1]); n--) url[n - 1] = 0;
    } else url[n] = 0;
  }
  uint64_t seq = p->seq;
  const KuawExtHostApi *host = p->host;
  pty_mutex_unlock(&p->mu);
  if (!tv_is_semantic_link(url)) return false;
  if (host && host->emit_event) {
    PtyBuf jb;
    pty_buf_init(&jb, 256);
    pty_buf_printf(&jb, "{\"paneId\":%u,\"seq\":%llu,\"url\":", v->pane, (unsigned long long)seq);
    pty_buf_json_str(&jb, url);
    pty_buf_puts(&jb, ",\"cwd\":");
    pty_buf_json_str(&jb, cwd_copy);
    pty_buf_putc(&jb, '}');
    if (jb.data) host->emit_event("pty", "link", jb.data, jb.len);
    pty_buf_free(&jb);
  }
  return true;
}

static void tv_select(TermView *v, GhosttySelectionGestureEventType type, float x, float y, uint32_t mods) {
  PtyPane *p = tv_lock(v->pane);
  if (!p) return;
  float s = v->scale > 0 ? v->scale : 1;
  GhosttySelectionGestureEvent ev = NULL;
  GhosttyGridRef ref;
  if ((v->gesture || ghostty_selection_gesture_new(NULL, &v->gesture) == GHOSTTY_SUCCESS) && ghostty_selection_gesture_event_new(NULL, &ev, type) == GHOSTTY_SUCCESS && tv_ref_at(v, p, x, y, &ref)) {
    (void)ghostty_selection_gesture_event_set(ev, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_REF, &ref);
    if (type != GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_RELEASE) {
      GhosttySurfacePosition pos = {.x = x * s, .y = y * s};
      (void)ghostty_selection_gesture_event_set(ev, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_POSITION, &pos);
    }
    if (type == GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_PRESS) {
      uint64_t now = p->host && p->host->now_ns ? p->host->now_ns() : 0, gap = 400000000ull;
      double reach = v->cw * s; // 两次点击离得多近才算连击
      (void)ghostty_selection_gesture_event_set(ev, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_TIME_NS, &now);
      (void)ghostty_selection_gesture_event_set(ev, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_REPEAT_INTERVAL_NS, &gap);
      (void)ghostty_selection_gesture_event_set(ev, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_REPEAT_DISTANCE, &reach);
    }
    if (type == GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_DRAG) {
      GhosttySelectionGestureGeometry geo = {(uint32_t)p->cols, (uint32_t)(v->cw * s + .5f), (uint32_t)(v->pad * s), (uint32_t)(v->h * s)};
      bool rect = (mods & KMOD_ALT) != 0; // 按住 Alt 拖是矩形选区
      (void)ghostty_selection_gesture_event_set(ev, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_GEOMETRY, &geo);
      (void)ghostty_selection_gesture_event_set(ev, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_RECTANGLE, &rect);
      if (y < 0 || y > v->h) { // 拖出上下边：边滚边选
        GhosttyTerminalScrollViewport to = {.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA, .value = {.delta = y < 0 ? -1 : 1}};
        (void)ghostty_terminal_scroll_viewport(p->term, to);
        if (tv_ref_at(v, p, x, y, &ref)) (void)ghostty_selection_gesture_event_set(ev, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_REF, &ref);
      }
    }
    GhosttySelection sel;
    GhosttyResult r = ghostty_selection_gesture_event(v->gesture, p->term, ev, &sel);
    if (r == GHOSTTY_SUCCESS) (void)ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, &sel);
    else if (type == GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_PRESS) (void)ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
  }
  ghostty_selection_gesture_event_free(ev);
  tv_refresh(v, p);
}

static bool tv_pointer(void *ud, uint32_t phase, uint32_t button, float x, float y, uint32_t mods) {
  TermView *v = (TermView *)ud;
  GhosttyMouseButton btn = button ? GHOSTTY_MOUSE_BUTTON_RIGHT : GHOSTTY_MOUSE_BUTTON_LEFT;
  if (v->ch <= 0) return false;
  if (phase == SURF_HOVER) { (void)tv_report(v, GHOSTTY_MOUSE_ACTION_MOTION, GHOSTTY_MOUSE_BUTTON_UNKNOWN, x, y, mods, 1); return false; }
  if (phase == SURF_DOWN) {
    if (!button && (mods & KMOD_PRIMARY) && tv_open_link(v, x, y)) return true;
    v->reported = tv_report(v, GHOSTTY_MOUSE_ACTION_PRESS, btn, x, y, mods, 1);
    if (v->reported) return true;
    if (button) return false; // 右键没人要：让应用弹菜单
    v->dragging = true;
    tv_select(v, GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_PRESS, x, y, mods);
    return true;
  }
  if (v->reported) {
    (void)tv_report(v, phase == SURF_UP ? GHOSTTY_MOUSE_ACTION_RELEASE : GHOSTTY_MOUSE_ACTION_MOTION, btn, x, y, mods, 1);
    if (phase == SURF_UP) v->reported = false;
    return true;
  }
  if (!v->dragging) return false;
  tv_select(v, phase == SURF_UP ? GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_RELEASE : GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_DRAG, x, y, mods);
  if (phase == SURF_UP) v->dragging = false;
  return true;
}

static bool tv_wheel(void *ud, float x, float y, float dy, uint32_t mods) {
  TermView *v = (TermView *)ud;
  if (v->ch <= 0) return false;
  if (!v->smooth_scroll && (v->wheel > 0) != (dy > 0)) v->wheel = 0; // 非平滑模式下换方向丢掉零头
  v->wheel += dy;
  int rows = (int)(v->wheel / v->ch);
  if (!rows) {
    if (!v->smooth_scroll) return true;
    PtyPane *p = tv_lock(v->pane);
    if (!p) return true;
    bool mouse_on = false;
    GhosttyTerminalScreen scr = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
    GhosttyTerminalScrollbar bar = {0};
    if (!(mods & KMOD_SHIFT)) (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING, &mouse_on);
    (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &scr);
    (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &bar);
    pty_mutex_unlock(&p->mu);
    if (mouse_on || scr == GHOSTTY_TERMINAL_SCREEN_ALTERNATE || bar.total <= bar.len) {
      v->sub_y = 0.f;
      return true;
    }
    if ((bar.offset + bar.len >= bar.total && v->wheel > 0.f) || (bar.offset == 0 && v->wheel < 0.f)) {
      v->wheel = 0.f;
      if (v->sub_y != 0.f) { v->sub_y = 0.f; core_surface_damage(v->node, NULL); }
      return true;
    }
    v->sub_y = -v->wheel;
    v->bar_alpha = 1.f;
    v->last_scroll_ns = tv_now_ns();
    core_surface_damage(v->node, NULL);
    tv_maybe_wake_anim(v, false);
    return true;
  }
  v->wheel -= (float)rows * v->ch;
  if (tv_report(v, GHOSTTY_MOUSE_ACTION_PRESS, rows < 0 ? GHOSTTY_MOUSE_BUTTON_FOUR : GHOSTTY_MOUSE_BUTTON_FIVE, x, y, mods, abs(rows))) {
    v->sub_y = 0.f;
    return true;
  }
  PtyPane *p = tv_lock(v->pane);
  if (!p) return true;
  GhosttyTerminalScreen scr = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &scr);
  if (scr == GHOSTTY_TERMINAL_SCREEN_ALTERNATE) { // less、man 这类全屏程序没有历史可翻，滚轮换成方向键
    v->sub_y = 0.f;
    char out[64];
    size_t n = vt_mode(p, GHOSTTY_MODE_MOUSE_ALTERNATE_SCROLL) ? vt_encode_event(p, rows < 0 ? "ArrowUp" : "ArrowDown", 0, GHOSTTY_KEY_ACTION_PRESS, "", out, sizeof out) : 0;
    for (int i = abs(rows); n && i > 0; i--) pty_os_send_locked(p, out, n);
    pty_mutex_unlock(&p->mu);
    return true;
  }
  pty_mutex_unlock(&p->mu);
  tv_scroll_rows(v, rows);
  return true;
}

// ---------- 绑定 ----------
static void tv_free(TermView *v) {
  PtyPane *p = tv_lock(v->pane);
  if (p) p->shown = false;
  ghostty_selection_gesture_free(v->gesture, p ? p->term : NULL);
  if (p) pty_mutex_unlock(&p->mu);
  ghostty_mouse_encoder_free(v->mouse);
  ghostty_render_state_row_cells_free(v->cells);
  ghostty_render_state_row_iterator_free(v->rows);
  ghostty_render_state_free(v->rs);
  for (int i = 0; i < KUAW_MAX_PTY_PANES; i++)
    if (g_tvs[i] == v) g_tvs[i] = NULL;
  free(v);
}
static void tv_drop(void *ud) { tv_free((TermView *)ud); }

static const KSurfaceOps TV_OPS = {
  .paint = tv_paint, .resize = tv_resize, .key = tv_key, .text = tv_text, .preedit = tv_preedit,
  .caret = tv_caret, .pointer = tv_pointer, .wheel = tv_wheel, .focus = tv_focus, .drop = tv_drop,
};

static uint32_t tv_json_color(const char *json, const char *key, uint32_t def) {
  char hex[16];
  if (!pty_json_get_str(json, key, hex, sizeof hex) || hex[0] != '#') return def;
  unsigned long c = strtoul(hex + 1, NULL, 16);
  size_t n = strlen(hex + 1);
  return n == 6 ? (uint32_t)(c << 8 | 255u) : n == 8 ? (uint32_t)c : def;
}
static GhosttyColorRgb tv_to_rgb(uint32_t c) { return (GhosttyColorRgb){(uint8_t)(c >> 24), (uint8_t)(c >> 16), (uint8_t)(c >> 8)}; }

/** 绑定，或者给已经绑好的换字号、配色。ud 是 JSON 参数，用完释放 */
static void tv_attach(void *ud) {
  char *json = (char *)ud, pal[200] = {0};
  uint32_t node = (uint32_t)pty_json_get_int(json, "node", 0), pane = (uint32_t)pty_json_get_int(json, "paneId", 0);
  for (int i = 0; i < KUAW_MAX_PTY_PANES; i++) { // 窗格换了地方显示（切标签、改分屏），或者这个节点改去显示别的窗格：旧的先摘掉
    TermView *old = g_tvs[i];
    if (!old || (old->pane == pane) == (old->node == node)) continue;
    (void)core_surface_bind(old->node, NULL, NULL);
    tv_free(old);
  }
  TermView *v = tv_of(pane);
  PtyPane *p = tv_lock(pane);
  bool fresh = !v;
  int slot = 0;
  while (slot < KUAW_MAX_PTY_PANES && g_tvs[slot]) slot++;
  if (!p || (fresh && slot == KUAW_MAX_PTY_PANES) || (fresh && !(v = (TermView *)calloc(1, sizeof *v)))) {
    if (p) pty_mutex_unlock(&p->mu);
    free(json);
    return;
  }
  v->node = node;
  v->pane = pane;
  v->size = (float)pty_json_get_int(json, "fontSize", 13);
  v->line = (float)pty_json_get_int(json, "linePct", 100) / 100.f;
  v->pad = (float)pty_json_get_int(json, "padding", 8);
  v->dim = fminf(1.f, fmaxf(0.f, (float)pty_json_get_int(json, "dimPct", 0) / 100.f));
  v->glide_ms = fminf(400.f, fmaxf(0.f, (float)pty_json_get_int(json, "cursorGlide", 0)));
  v->cursor_blink = pty_json_get_bool(json, "cursorBlink", false);
  v->smooth_scroll = pty_json_get_bool(json, "smoothScroll", true);
  if (!v->smooth_scroll) { v->wheel = 0.f; v->sub_y = 0.f; }
  char cshape[24] = {0};
  pty_json_get_str(json, "cursorShape", cshape, sizeof cshape);
  v->cursor_shape = !strcmp(cshape, "block") ? 1 : !strcmp(cshape, "bar") ? 2 : !strcmp(cshape, "underline") ? 3 : 0;
  v->fg = tv_json_color(json, "fg", 0xE2E8F0FFu);
  v->bg = tv_json_color(json, "bg", 0x0B0F19FFu);
  v->cursor = tv_json_color(json, "cursor", v->fg);
  v->select = tv_json_color(json, "selection", 0x33467CFFu);
  v->font[0] = v->leader[0] = v->app_keys[0] = 0;
  pty_json_get_str(json, "fontFamily", v->font, sizeof v->font);
  pty_json_get_str(json, "leader", v->leader, sizeof v->leader);
  pty_json_get_str(json, "appKeys", v->app_keys, sizeof v->app_keys);
  // 配色也告诉终端本身：程序会查询底色来决定用深色还是浅色方案，不答的话 vim 之类会猜错
  GhosttyColorRgb fg = tv_to_rgb(v->fg), bg = tv_to_rgb(v->bg), cur = tv_to_rgb(v->cursor), palette[256];
  (void)ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, &fg);
  (void)ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, &bg);
  (void)ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_COLOR_CURSOR, &cur);
  if (pty_json_get_str(json, "palette", pal, sizeof pal) && ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_COLOR_PALETTE_DEFAULT, palette) == GHOSTTY_SUCCESS) {
    const char *s = pal; // "rrggbb,rrggbb,…" 十六个
    for (int i = 0; i < 16 && *s; i++) {
      char *end;
      unsigned long c = strtoul(s, &end, 16);
      if (end - s != 6) break;
      palette[i] = tv_to_rgb((uint32_t)c << 8);
      s = *end ? end + 1 : end;
    }
    (void)ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_COLOR_PALETTE, palette);
  }
  p->shown = true;
  pty_mutex_unlock(&p->mu);
  free(json);
  if (!fresh) {
    tv_fit(v);
    tv_maybe_wake_anim(v, false);
    core_surface_damage(v->node, NULL);
    plat_frame();
    return;
  }
  g_tvs[slot] = v;
  if (ghostty_render_state_new(NULL, &v->rs) != GHOSTTY_SUCCESS || ghostty_render_state_row_iterator_new(NULL, &v->rows) != GHOSTTY_SUCCESS ||
      ghostty_render_state_row_cells_new(NULL, &v->cells) != GHOSTTY_SUCCESS || !core_surface_bind(node, &TV_OPS, v)) tv_free(v);
  else tv_maybe_wake_anim(v, false);
  plat_frame();
}

/** 键盘归应用（on）还是归终端。ud 是窗格编号，负数表示归终端 */
static void tv_hold_keys(void *ud) {
  intptr_t id = (intptr_t)ud;
  TermView *v = tv_of((uint32_t)(id < 0 ? -id : id));
  if (v) v->to_app = id > 0;
}
