// Linux GTK4 宿主（native/platform/linux/linux.c）ASan + UBSan 全路径冒烟测试：
// 注入确定性 Gtk4Api 函数表，覆盖窗口打开、Pango 文字测量与中日韩折行、Cairo 圆角边框与三次贝塞尔 <Svg> 绘制、
// Wayland preedit-changed 输入法预编辑防吞字、鼠标悬停/点击/滚轮、GdkClipboard、GtkPopoverMenu 与 xdg-desktop-portal GtkFileDialog。
#include "../platform/linux/gtk4_abi.h"
#include "scenes.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint32_t g_last_ev[4];
static char g_last_payload[256];
static int g_ev_count;

void js_start(const char *path) { (void)path; }
void js_event(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  g_last_ev[0] = kind;
  g_last_ev[1] = node;
  g_last_ev[2] = seq;
  g_last_ev[3] = n;
  uint32_t c = n < sizeof g_last_payload - 1 ? n : (uint32_t)sizeof g_last_payload - 1;
  if (c && s) memcpy(g_last_payload, s, c);
  g_last_payload[c] = 0;
  g_ev_count++;
}

// ---------- 轻量级 GTK4 / Pango / Cairo 模拟对象与调用计数 ----------
typedef struct {
  int kind, visible, w, h;
  char text[256], hint[128], cursor[32];
  int maxw_pango;
} MockObj;

typedef struct {
  void *inst;
  char sig[32];
  GCallback cb;
  void *ud;
} SigSlot;

static SigSlot g_sigs[128];
static int g_nsig;
static GtkDrawingAreaDrawFunc g_draw_fn;
static void *g_draw_area;
static int (*g_pending_idle)(void *);
static void *g_pending_idle_ud;
static int g_cairo_fills, g_cairo_strokes, g_cairo_curves, g_pango_shows, g_pixbuf_paints;
static unsigned int g_cur_btn = 1;
static char g_clip_store[256];
static const char *g_portal_pick_path = "/tmp/kuaw-portal-capture.json";

static MockObj *mk_obj(int kind) {
  MockObj *o = calloc(1, sizeof *o);
  o->kind = kind;
  o->w = 960;
  o->h = 640;
  return o;
}

static MockObj *g_allocated[256];
static int g_nalloc;
static void *track_obj(int kind) {
  MockObj *o = mk_obj(kind);
  if (g_nalloc < 256) g_allocated[g_nalloc++] = o;
  return o;
}

static int g_mock_anims;
static void *m_settings(void) { return &g_mock_anims; }
static void m_obj_get(void *o, const char *first, ...) {
  va_list ap;
  va_start(ap, first);
  if (!strcmp(first, "gtk-enable-animations")) *va_arg(ap, int *) = *(int *)o;
  va_end(ap);
}
static void m_g_free(void *m) { free(m); }
static void m_g_unref(void *o) { (void)o; }
static unsigned long m_sig_connect(void *inst, const char *sig, GCallback cb, void *ud, void *destroy, int flags) {
  (void)destroy; (void)flags;
  if (g_nsig < 128) {
    g_sigs[g_nsig].inst = inst;
    snprintf(g_sigs[g_nsig].sig, sizeof g_sigs[g_nsig].sig, "%s", sig);
    g_sigs[g_nsig].cb = cb;
    g_sigs[g_nsig].ud = ud;
    g_nsig++;
  }
  return (unsigned long)g_nsig;
}
static unsigned int m_idle_add(int (*fn)(void *), void *ud) {
  g_pending_idle = fn;
  g_pending_idle_ud = ud;
  return 1;
}
static void flush_idle(void) {
  while (g_pending_idle) {
    int (*fn)(void *) = g_pending_idle;
    void *ud = g_pending_idle_ud;
    g_pending_idle = NULL;
    g_pending_idle_ud = NULL;
    fn(ud);
  }
}

static void *m_menu_new(void) { return track_obj(10); }
static void m_menu_append(void *m, const char *l, const char *a) { (void)m; (void)l; (void)a; }
static void m_menu_sec(void *m, const char *l, void *s) { (void)m; (void)l; (void)s; }
static void *m_act_grp_new(void) { return track_obj(11); }
static void *m_act_new(const char *name, const void *pt) {
  (void)pt;
  MockObj *o = track_obj(12);
  snprintf(o->text, sizeof o->text, "%s", name ? name : "");
  return o;
}
static void m_act_en(void *a, int e) { (void)a; (void)e; }
static void m_act_add(void *m, void *a) { (void)m; (void)a; }
static char *m_gfile_path(void *gf) {
  MockObj *o = (MockObj *)gf;
  return strdup(o && o->text[0] ? o->text : g_portal_pick_path);
}
static unsigned int m_list_n(void *l) { (void)l; return 2; }
static void *m_list_item(void *l, unsigned int pos) {
  (void)l;
  MockObj *o = track_obj(13);
  snprintf(o->text, sizeof o->text, "/tmp/file-%u.json", pos);
  return o;
}

static double g_last_rect[4], g_clip_area;
static int g_clip_calls, g_src_surf_calls;
static void *g_watch_back_cr;
static void *m_surf_create(int fmt, int w, int h) { (void)fmt; MockObj *o = track_obj(20); o->w = w; o->h = h; return o; }
static void m_surf_destroy(void *s) { (void)s; }
static void m_surf_dev_scale(void *s, double sx, double sy) { (void)s; (void)sx; (void)sy; }
static void *m_cr_create(void *s) {
  void *c = track_obj(21);
  if (s && ((MockObj *)s)->w > 1) g_watch_back_cr = c;
  return c;
}
static void m_cr_destroy(void *c) { (void)c; }
static void m_cr_noop(void *c) { (void)c; }
static void m_cr_clip(void *c) {
  if (c == g_watch_back_cr) {
    g_clip_calls++;
    g_clip_area += g_last_rect[2] * g_last_rect[3];
  }
}
static void m_cr_src_surf(void *c, void *s, double x, double y) { (void)c; (void)s; (void)x; (void)y; g_src_surf_calls++; }
static void m_cr_tr(void *c, double x, double y) { (void)c; (void)x; (void)y; }
static void m_cr_rect(void *c, double x, double y, double w, double h) {
  (void)c;
  g_last_rect[0] = x; g_last_rect[1] = y; g_last_rect[2] = w; g_last_rect[3] = h;
}
static void m_cr_pt(void *c, double x, double y) { (void)c; (void)x; (void)y; }
static void m_cr_curve(void *c, double x1, double y1, double x2, double y2, double x3, double y3) {
  (void)c; (void)x1; (void)y1; (void)x2; (void)y2; (void)x3; (void)y3;
  g_cairo_curves++;
}
static void m_cr_arc(void *c, double x, double y, double r, double a1, double a2) { (void)c; (void)x; (void)y; (void)r; (void)a1; (void)a2; }
static double g_min_alpha = 1, g_img_alpha = 1, g_last_scale = 1;
static void m_cr_rgba(void *c, double r, double g, double b, double a) { (void)c; (void)r; (void)g; (void)b; if (a < g_min_alpha) g_min_alpha = a; }
static void m_cr_scale(void *c, double x, double y) { (void)c; if (x == y && x < g_last_scale) g_last_scale = x; } // 图标、图片自己也会放大，只看最小的
static void m_cr_lw(void *c, double w) { (void)c; (void)w; }
static void m_cr_int(void *c, int v) { (void)c; (void)v; }
static void m_cr_fill(void *c) { (void)c; g_cairo_fills++; }
static void m_cr_stroke(void *c) { (void)c; g_cairo_strokes++; }
static void m_cr_paint(void *c) { (void)c; g_pixbuf_paints++; }
static void m_cr_paint_al(void *c, double a) { (void)c; g_img_alpha = a; }
static void *m_pb_new(void) { MockObj *o = track_obj(40); o->w = 4; o->h = 2; return o; }
static int m_pb_write(void *l, const uint8_t *b, size_t n, void **e) {
  (void)e;
  uint16_t w = 0, h = 0;
  if (kuaw_image_sniff(b, n, &w, &h) != IMG_FMT_PNG) return 0;
  ((MockObj *)l)->w = w;
  ((MockObj *)l)->h = h;
  return 1;
}
static int m_pb_close(void *l, void **e) { (void)l; (void)e; return 1; }
static void *m_pb_get(void *l) { return l; }
static int m_pb_w(const void *p) { return ((const MockObj *)p)->w; }
static int m_pb_h(const void *p) { return ((const MockObj *)p)->h; }
static void m_gdk_cr_pb(void *cr, const void *pb, double x, double y) { (void)cr; (void)pb; (void)x; (void)y; }

static void *m_pango_create(void *cr) { (void)cr; return track_obj(30); }
static void m_pango_show(void *cr, void *lay) { (void)cr; (void)lay; g_pango_shows++; }
static void *m_font_new(void) { return track_obj(31); }
static void m_font_fam(void *d, const char *f) { ((MockObj *)d)->w = !strcmp(f, "monospace"); } // w：是不是等宽
static void m_font_sz(void *d, double s) { ((MockObj *)d)->h = (int)(s / PANGO_SCALE_K); }
static void m_font_wt(void *d, int w) { (void)d; (void)w; }
static void m_font_free(void *d) { (void)d; }
static void m_lay_font(void *l, const void *d) { ((MockObj *)l)->visible = ((const MockObj *)d)->w; ((MockObj *)l)->h = ((const MockObj *)d)->h > 0 ? ((const MockObj *)d)->h : 13; }
static void m_lay_text(void *l, const char *t, int len) {
  MockObj *o = (MockObj *)l;
  int c = len >= 0 && len < 255 ? len : 255;
  if (c && t) memcpy(o->text, t, (size_t)c);
  o->text[c] = 0;
}
static void m_lay_w(void *l, int w) { ((MockObj *)l)->maxw_pango = w; }
static void m_lay_int(void *l, int v) { (void)l; (void)v; }
typedef struct { PangoAttrHead h; char kind; uint32_t v[3]; } MockAttr; // F 前景 f 前景透明度 B 底色 b 底色透明度 W 字重 M 字体（1 = 等宽）
static MockAttr g_attrs[64]; // 最近一份排版收到的分段属性
static int g_nattr, g_attr_live;
static PangoAttrHead *mk_attr(char kind, uint32_t a, uint32_t b, uint32_t c) {
  MockAttr *m = calloc(1, sizeof *m);
  m->kind = kind, m->v[0] = a, m->v[1] = b, m->v[2] = c;
  g_attr_live++;
  return &m->h;
}
static PangoAttrHead *m_at_fg(uint16_t r, uint16_t g, uint16_t b) { return mk_attr('F', r, g, b); }
static PangoAttrHead *m_at_fga(uint16_t a) { return mk_attr('f', a, 0, 0); }
static PangoAttrHead *m_at_bg(uint16_t r, uint16_t g, uint16_t b) { return mk_attr('B', r, g, b); }
static PangoAttrHead *m_at_bga(uint16_t a) { return mk_attr('b', a, 0, 0); }
static PangoAttrHead *m_at_wt(int w) { return mk_attr('W', (uint32_t)w, 0, 0); }
static PangoAttrHead *m_at_fam(const char *f) { return mk_attr('M', !strcmp(f, "monospace"), 0, 0); }
static void *m_at_list(void) { g_nattr = 0; g_attr_live++; return calloc(1, 1); }
static void m_at_unref(void *l) { g_attr_live--; free(l); }
static void m_at_insert(void *l, PangoAttrHead *a) { (void)l; if (g_nattr < 64) g_attrs[g_nattr++] = *(MockAttr *)a; g_attr_live--; free(a); }
static void m_lay_attrs(void *l, void *list) { (void)list; ((MockObj *)l)->kind = 33; } // 33：套过分段
static bool has_attr(char kind, uint32_t st, uint32_t ed, uint32_t a, uint32_t b, uint32_t c) {
  for (int i = 0; i < g_nattr; i++)
    if (g_attrs[i].kind == kind && g_attrs[i].h.start_index == st && g_attrs[i].h.end_index == ed && g_attrs[i].v[0] == a && g_attrs[i].v[1] == b && g_attrs[i].v[2] == c) return true;
  return false;
}
static char g_css[512];
static int g_css_provs;
static int g_styled_eds; // 挂了我们样式类名的输入控件
static void *m_display(void) { return &g_css; }
static void *m_css_new(void) { return track_obj(17); }
static void m_css_load(void *p, const char *d, ptrdiff_t n) { (void)p; (void)n; snprintf(g_css, sizeof g_css, "%s", d); }
static void m_css_use(void *d, void *p, unsigned int pr) { (void)d; (void)p; (void)pr; g_css_provs++; }
static void m_css_add(void *w, const char *c) { (void)w; if (!strcmp(c, "kuaw-ed")) g_styled_eds++; }
static void m_lay_px(void *l, int *w, int *h) {
  MockObj *o = (MockObj *)l;
  int fs = o->h > 0 ? o->h : 13;
  int raw_w = (int)strlen(o->text) * (fs / 2 + 1 + (o->visible ? 2 : 0)); // visible：整段等宽，每个字节多算 2
  for (int i = 0; o->kind == 33 && i < g_nattr; i++)
    if (g_attrs[i].kind == 'W' || g_attrs[i].kind == 'M') raw_w += (int)(g_attrs[i].h.end_index - g_attrs[i].h.start_index);
  int lim = o->maxw_pango > 0 ? o->maxw_pango / PANGO_SCALE_K : 0;
  int lines = (lim > 0 && raw_w > lim) ? (raw_w + lim - 1) / lim : 1;
  *w = lim > 0 && raw_w > lim ? lim : raw_w;
  *h = lines * (fs + 4);
}

static int m_gtk_init(void) { return 1; }
static void *m_main_ctx(void) { return NULL; }
static int m_main_iter(void *c, int b) { (void)c; (void)b; return 0; }
static void *m_win_new(void) { return track_obj(1); }
static void m_win_title(void *w, const char *t) { snprintf(((MockObj *)w)->text, 256, "%s", t ? t : ""); }
enum { MOCK_TITLEBAR = 37 }; // 像 GNOME 那样，标题栏算在窗口高度里
static MockObj *g_sizer_obj; // 铺满窗口的那个量尺控件：尺寸由窗口给，自己要求的只当最小值
static int g_sizer_req[2];
static void m_win_sz(void *w, int width, int height) {
  ((MockObj *)w)->w = width;
  ((MockObj *)w)->h = height;
  if (g_sizer_obj) g_sizer_obj->w = width, g_sizer_obj->h = height - MOCK_TITLEBAR;
}
static void m_measure(void *w, int o, int f, int *mn, int *nat, int *mb, int *nb) { (void)w; (void)f; (void)mn; (void)mb; (void)nb; *nat = o ? g_sizer_req[1] + MOCK_TITLEBAR : g_sizer_req[0]; }
static void *m_overlay_new(void) { return track_obj(2); }
static void m_overlay_child(void *o, void *c) { (void)o; g_sizer_obj = c; }
static void m_overlay_add(void *o, void *w) { (void)o; (void)w; }
static void m_win_child(void *w, void *c) { (void)w; (void)c; }
static void m_win_noop(void *w) { (void)w; }
static int m_scale(void *w) { (void)w; return 2; }
static int m_get_w(void *w) { return ((MockObj *)w)->w; }
static int m_get_h(void *w) { return ((MockObj *)w)->h; }
static void m_set_vis(void *w, int v) { ((MockObj *)w)->visible = v; }
static int m_get_vis(void *w) { return ((MockObj *)w)->visible; }
static void m_sz_req(void *w, int width, int height) {
  if (w == g_sizer_obj) g_sizer_req[0] = width, g_sizer_req[1] = height;
  else ((MockObj *)w)->w = width, ((MockObj *)w)->h = height;
}
static int m_focus(void *w) { ((MockObj *)w)->visible = 1; return 1; }
static void m_cursor(void *w, const char *n) { snprintf(((MockObj *)w)->cursor, 32, "%s", n ? n : ""); }
static void m_add_ctrl(void *w, void *c) { (void)w; (void)c; }
static void m_ins_grp(void *w, const char *n, void *g) { (void)w; (void)n; (void)g; }
static void m_set_parent(void *w, void *p) { (void)w; (void)p; }
static GtkTickCallback g_tick_cb;
static int (*g_timeout_cb)(void *);
static unsigned int m_add_tick(void *w, GtkTickCallback cb, void *d, void *n) { (void)w; (void)d; (void)n; g_tick_cb = cb; return 1; }
static unsigned int m_add_timeout(unsigned int ms, int (*fn)(void *), void *d) { (void)ms; (void)d; g_timeout_cb = fn; return 1; }
static void *m_fixed_new(void) { return track_obj(2); }
static void m_fixed_xy(void *f, void *w, double x, double y) { (void)f; (void)w; (void)x; (void)y; }
static void *m_area_new(void) { g_draw_area = track_obj(3); return g_draw_area; }
static void m_area_draw(void *a, GtkDrawingAreaDrawFunc fn, void *d, void *n) { (void)a; (void)d; (void)n; g_draw_fn = fn; }
static void *m_ctrl_new(void) { return track_obj(4); }
static int g_scroll_flags;
static void *m_scroll_new(int f) { g_scroll_flags = f; return track_obj(5); }
static void m_btn_set(void *g, unsigned int b) { (void)g; (void)b; }
static unsigned int m_btn_get(void *g) { (void)g; return g_cur_btn; }
static void *m_text_new(void) { return track_obj(6); }
static void m_text_vis(void *t, int v) { (void)t; (void)v; }
static void m_text_ph(void *t, const char *p) { snprintf(((MockObj *)t)->hint, 128, "%s", p ? p : ""); }
static const char *m_ed_get(void *e) { return ((MockObj *)e)->text; }
static void m_ed_set(void *e, const char *s) { snprintf(((MockObj *)e)->text, 256, "%s", s ? s : ""); }
static void *m_tv_new(void) { return track_obj(7); }
static void *m_tv_buf(void *tv) { return tv; }
static void m_buf_set(void *b, const char *s, int len) {
  MockObj *o = (MockObj *)b;
  int c = len >= 0 && len < 255 ? len : 255;
  if (c && s) memcpy(o->text, s, (size_t)c);
  o->text[c] = 0;
}
static void m_buf_iter(void *b, GtkTextIterBuf *it) { (void)b; memset(it, 0, sizeof *it); }
static char *m_buf_get(void *b, const GtkTextIterBuf *s, const GtkTextIterBuf *e, int h) {
  (void)s; (void)e; (void)h;
  return strdup(((MockObj *)b)->text);
}
static void *m_get_clip(void *w) { return w; }
static void m_clip_set(void *c, const char *t) { (void)c; snprintf(g_clip_store, sizeof g_clip_store, "%s", t ? t : ""); }
static void m_clip_read(void *c, void *can, GAsyncReadyCallback cb, void *ud) { (void)can; cb(c, c, ud); }
static char *m_clip_fin(void *c, void *res, void **err) { (void)c; (void)res; (void)err; return strdup(g_clip_store); }
static void *m_pop_new(void *m) { (void)m; return track_obj(14); }
static void m_pop_rect(void *p, const GdkRect *r) { (void)p; (void)r; }
static void m_pop_arrow(void *p, int a) { (void)p; (void)a; }
static void m_pop_popup(void *pop) {
  // 模拟用户在弹出菜单中点选第 2 个动作 m2（非第 1 个，也非最后 1 个，严格检验各菜单项独立 ID 绑定），随后菜单关闭
  for (int i = 0; i < g_nsig; i++) {
    MockObj *inst = (MockObj *)g_sigs[i].inst;
    if (inst && inst->kind == 12 && !strcmp(inst->text, "m2") && !strcmp(g_sigs[i].sig, "activate")) {
      ((void (*)(void *, void *, void *))g_sigs[i].cb)(inst, NULL, g_sigs[i].ud);
    }
  }
  for (int i = 0; i < g_nsig; i++) {
    if (g_sigs[i].inst == pop && !strcmp(g_sigs[i].sig, "closed")) {
      ((void (*)(void *, void *))g_sigs[i].cb)(pop, g_sigs[i].ud);
    }
  }
}

static void *m_fd_new(void) { return track_obj(15); }
static void m_fd_str(void *d, const char *s) { (void)d; (void)s; }
static void m_fd_async(void *d, void *p, void *c, GAsyncReadyCallback cb, void *ud) { (void)p; (void)c; cb(d, d, ud); }
static void *m_fd_fin(void *d, void *r, void **e) {
  (void)d; (void)r; (void)e;
  MockObj *f = track_obj(16);
  snprintf(f->text, sizeof f->text, "%s", g_portal_pick_path);
  return f;
}

int main(void) {
  Gtk4Api api = {0};
  api.g_free = m_g_free; api.g_object_unref = m_g_unref; api.g_signal_connect_data = m_sig_connect; api.g_idle_add = m_idle_add;
  api.g_menu_new = m_menu_new; api.g_menu_append = m_menu_append; api.g_menu_append_section = m_menu_sec;
  api.g_simple_action_group_new = m_act_grp_new; api.g_simple_action_new = m_act_new;
  api.g_simple_action_set_enabled = m_act_en; api.g_action_map_add_action = m_act_add;
  api.g_file_get_path = m_gfile_path; api.g_list_model_get_n_items = m_list_n; api.g_list_model_get_item = m_list_item;
  api.cairo_image_surface_create = m_surf_create; api.cairo_surface_destroy = m_surf_destroy;
  api.cairo_create = m_cr_create; api.cairo_destroy = m_cr_destroy;
  api.cairo_save = m_cr_noop; api.cairo_restore = m_cr_noop; api.cairo_translate = m_cr_tr; api.cairo_scale = m_cr_scale;
  api.cairo_rectangle = m_cr_rect; api.cairo_clip = m_cr_clip; api.cairo_new_path = m_cr_noop; api.cairo_new_sub_path = m_cr_noop;
  api.cairo_move_to = m_cr_pt; api.cairo_line_to = m_cr_pt; api.cairo_curve_to = m_cr_curve; api.cairo_arc = m_cr_arc;
  api.cairo_close_path = m_cr_noop; api.cairo_set_source_rgba = m_cr_rgba; api.cairo_set_line_width = m_cr_lw;
  api.cairo_set_line_cap = m_cr_int; api.cairo_set_line_join = m_cr_int; api.cairo_set_fill_rule = m_cr_int;
  api.cairo_fill = m_cr_fill; api.cairo_stroke = m_cr_stroke; api.cairo_paint = m_cr_paint; api.cairo_paint_with_alpha = m_cr_paint_al; api.g_timeout_add = m_add_timeout;
  api.gdk_pixbuf_loader_new = m_pb_new; api.gdk_pixbuf_loader_write = m_pb_write; api.gdk_pixbuf_loader_close = m_pb_close;
  api.gdk_pixbuf_loader_get_pixbuf = m_pb_get; api.gdk_pixbuf_get_width = m_pb_w; api.gdk_pixbuf_get_height = m_pb_h;
  api.gdk_cairo_set_source_pixbuf = m_gdk_cr_pb;
  api.pango_cairo_create_layout = m_pango_create; api.pango_cairo_show_layout = m_pango_show;
  api.pango_font_description_new = m_font_new; api.pango_font_description_set_family = m_font_fam;
  api.pango_font_description_set_absolute_size = m_font_sz; api.pango_font_description_set_weight = m_font_wt;
  api.pango_font_description_free = m_font_free; api.pango_layout_set_font_description = m_lay_font;
  api.pango_layout_set_text = m_lay_text; api.pango_layout_set_width = m_lay_w;
  api.pango_layout_set_wrap = m_lay_int; api.pango_layout_set_ellipsize = m_lay_int;
  api.pango_layout_set_alignment = m_lay_int; api.pango_layout_get_pixel_size = m_lay_px;
  api.pango_attr_list_new = m_at_list; api.pango_attr_list_unref = m_at_unref; api.pango_attr_list_insert = m_at_insert; api.pango_layout_set_attributes = m_lay_attrs;
  api.pango_attr_foreground_new = m_at_fg; api.pango_attr_foreground_alpha_new = m_at_fga; api.pango_attr_background_new = m_at_bg;
  api.pango_attr_background_alpha_new = m_at_bga; api.pango_attr_weight_new = m_at_wt; api.pango_attr_family_new = m_at_fam;
  api.gdk_display_get_default = m_display; api.gtk_css_provider_new = m_css_new; api.gtk_css_provider_load_from_data = m_css_load;
  api.gtk_style_context_add_provider_for_display = m_css_use; api.gtk_widget_add_css_class = m_css_add;
  api.gtk_init_check = m_gtk_init; api.g_main_context_default = m_main_ctx; api.g_main_context_iteration = m_main_iter;
  api.gtk_window_new = m_win_new; api.gtk_window_set_title = m_win_title; api.gtk_window_set_default_size = m_win_sz;
  api.gtk_window_set_child = m_win_child; api.gtk_window_present = m_win_noop; api.gtk_window_destroy = m_win_noop;
  api.gtk_widget_get_scale_factor = m_scale; api.gtk_widget_get_width = m_get_w; api.gtk_widget_get_height = m_get_h;
  api.gtk_widget_queue_draw = m_win_noop; api.gtk_widget_set_visible = m_set_vis; api.gtk_widget_get_visible = m_get_vis;
  api.gtk_widget_set_size_request = m_sz_req; api.gtk_widget_grab_focus = m_focus; api.gtk_widget_set_cursor_from_name = m_cursor;
  api.gtk_widget_add_controller = m_add_ctrl; api.gtk_widget_insert_action_group = m_ins_grp;
  api.gtk_widget_set_parent = m_set_parent; api.gtk_widget_unparent = m_win_noop; api.gtk_widget_add_tick_callback = m_add_tick;
  api.gtk_widget_realize = m_win_noop; api.gtk_widget_measure = m_measure;
  api.gtk_overlay_new = m_overlay_new; api.gtk_overlay_set_child = m_overlay_child; api.gtk_overlay_add_overlay = m_overlay_add;
  api.gtk_fixed_new = m_fixed_new; api.gtk_fixed_put = m_fixed_xy; api.gtk_fixed_move = m_fixed_xy;
  api.gtk_drawing_area_new = m_area_new; api.gtk_drawing_area_set_draw_func = m_area_draw;
  api.gtk_event_controller_motion_new = m_ctrl_new; api.gtk_gesture_click_new = m_ctrl_new;
  api.gtk_gesture_single_set_button = m_btn_set; api.gtk_gesture_single_get_current_button = m_btn_get;
  api.gtk_event_controller_scroll_new = m_scroll_new; api.gtk_event_controller_key_new = m_ctrl_new;
  api.gtk_text_new = m_text_new; api.gtk_text_set_visibility = m_text_vis; api.gtk_text_set_placeholder_text = m_text_ph;
  api.gtk_editable_get_text = m_ed_get; api.gtk_editable_set_text = m_ed_set;
  api.gtk_text_view_new = m_tv_new; api.gtk_text_view_get_buffer = m_tv_buf;
  api.gtk_text_buffer_set_text = m_buf_set; api.gtk_text_buffer_get_start_iter = m_buf_iter;
  api.gtk_text_buffer_get_end_iter = m_buf_iter; api.gtk_text_buffer_get_text = m_buf_get;
  api.gtk_widget_get_clipboard = m_get_clip; api.gdk_clipboard_set_text = m_clip_set;
  api.gdk_clipboard_read_text_async = m_clip_read; api.gdk_clipboard_read_text_finish = m_clip_fin;
  api.gtk_popover_menu_new_from_model = m_pop_new; api.gtk_popover_set_pointing_to = m_pop_rect;
  api.gtk_popover_set_has_arrow = m_pop_arrow; api.gtk_popover_popup = m_pop_popup;
  api.gtk_file_dialog_new = m_fd_new; api.gtk_file_dialog_set_title = m_fd_str; api.gtk_file_dialog_set_initial_name = m_fd_str;
  api.gtk_file_dialog_open = m_fd_async; api.gtk_file_dialog_open_finish = m_fd_fin;
  api.gtk_file_dialog_open_multiple = m_fd_async; api.gtk_file_dialog_open_multiple_finish = m_fd_fin;
  api.gtk_file_dialog_select_folder = m_fd_async; api.gtk_file_dialog_select_folder_finish = m_fd_fin;
  api.gtk_file_dialog_save = m_fd_async; api.gtk_file_dialog_save_finish = m_fd_fin;

  api.gtk_settings_get_default = m_settings; api.g_object_get = m_obj_get;

  kuaw_linux_inject_gtk(&api);
  if (!kuaw_linux_open("kuaw Linux GTK4 Smoke", 960, 640)) return 1;
  if (!(g_scroll_flags & 1)) return 27; // GTK4 里 1 是竖向、2 是横向；没要竖向的话，滚轮在真机上完全没反应，而别的检查都是绿的
  if (g_sizer_obj->w != 960 || g_sizer_obj->h != 640) return 28; // 标题栏不能从内容里扣
  bool reduced = core_reduce_motion(); // 系统里关了动画：启动时就要读到，中途打开也要跟上
  g_mock_anims = 1;
  for (int i = 0; i < g_nsig; i++)
    if (!strcmp(g_sigs[i].sig, "notify::gtk-enable-animations")) ((void (*)(void *, void *, void *))g_sigs[i].cb)(g_sigs[i].inst, NULL, g_sigs[i].ud);
  if (!reduced || core_reduce_motion()) return 26;

  // 1. 提交含 Split / ScrollView / 三态 Input / SVG 的完整业务帧并触发 Cairo + Pango 光栅化路径
  Fb f = {0};
  sc_style(&f, 1, S_ROW, 960, 640, 8, 8, SC_WHITE, SC_INK);
  sc_style(&f, 2, (2u << S_BORDER) | (6u << S_RADIUS), 220, 34, 6, 4, SC_WHITE, SC_INK);
  sc_style(&f, 3, 0, 24, 24, 0, 0, 0, 0x2563ebffu);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  sc_node(&f, 11, K_INPUT, 2, 10, "初始查询");
  sc_hint(&f, 11, "输入 SQL / 过滤表达式");
  FB_OP(&f, OP_CREATE, 12, K_SVG, 3);
  FB_OP(&f, OP_INSERT, 10, 12, 0);
  sc_svg(&f, 12, SVG_STROKE | SVG_FILL, 24.f, 24.f, 2.f, "M2 12A10 10 0 1 1 22 12Q12 22 2 12Z");
  FB_OP(&f, OP_CREATE, 13, K_IMAGE, 3);
  FB_OP(&f, OP_INSERT, 10, 13, 0);
  sc_img(&f, 13, IMG_FIT_COVER, 0.f, 0.f, SC_TINY_PNG_URI);
  uint8_t *raw = NULL;
  size_t raw_len = fb_raw(&f, &raw);
  host_submit(raw, raw_len);
  free(raw);
  flush_idle();
  void *cr = m_cr_create(NULL);
  g_draw_fn(g_draw_area, cr, 960, 640, NULL);
  if (g_cairo_fills < 2 || g_pango_shows < 1 || g_cairo_curves < 4 || g_pixbuf_paints != 1) {
    fprintf(stderr, "Cairo/Pango/Pixbuf 绘制计数异常: fills=%d pango=%d curves=%d pixbuf=%d\n", g_cairo_fills, g_pango_shows, g_cairo_curves, g_pixbuf_paints);
    return 2;
  }

  // 1.5 动画：来了才开帧时钟，画的时候套上变形、颜色乘过不透明度，播完时钟自己停
  if (g_tick_cb || core_animating()) return 20;
  SC_ANIM(&f, 10, 55, 1, KEASE_LINEAR, KANIM_OPACITY | KANIM_SCALE | KANIM_HOLD_END, 0, sc_f(.5f), sc_f(.25f), sc_f(.75f), sc_f(.5f));
  raw_len = fb_raw(&f, &raw);
  host_submit(raw, raw_len);
  free(raw);
  flush_idle();
  if (!g_tick_cb || !g_timeout_cb) return 21;
  g_min_alpha = g_last_scale = 1;
  g_draw_fn(g_draw_area, cr, 960, 640, NULL);
  if (fabs(g_min_alpha - .5) > .01 || fabs(g_img_alpha - .5) > .01 || fabs(g_last_scale - .75) > .01) {
    fprintf(stderr, "Linux 动画绘制不对：颜色 %.2f 图片 %.2f 缩放 %.2f\n", g_min_alpha, g_img_alpha, g_last_scale);
    return 22;
  }
  int more = g_tick_cb(g_draw_area, NULL, NULL);
  for (int i = 0; i < 200 && more; i++) {
    nanosleep(&(struct timespec){0, 500000}, NULL);
    more = i & 1 ? g_timeout_cb(NULL) : g_tick_cb(g_draw_area, NULL, NULL); // 两个时钟交替走，结果一样
  }
  if (more || core_animating() || g_last_ev[0] != EV_ANIM_DONE || g_last_ev[2] != 55) return 23;
  g_tick_cb(g_draw_area, NULL, NULL);
  g_min_alpha = 1;
  g_draw_fn(g_draw_area, cr, 960, 640, NULL);
  if (fabs(g_min_alpha - .25) > .01) return 24; // 停在终点
  sc_anim(&f, 10, 0, 0, 0, 0, 0, 0, NULL);
  raw_len = fb_raw(&f, &raw);
  host_submit(raw, raw_len);
  free(raw);
  flush_idle();
  plat_cmd(700, CMD_WINDOW, WIN_OP_SET_BACKDROP, WIN_BACKDROP_MICA, "", 0);
  flush_idle();
  if (g_last_ev[0] != EV_REPLY || g_last_ev[1] != 700 || g_last_ev[2] != 0) return 25; // Linux 没有这个材质：回 0，不报错

  // 2. Wayland preedit-changed 中文拼音预编辑门控校验
  field_enter(11);
  SigSlot *pre_sig = NULL, *chg_sig = NULL;
  for (int i = 0; i < g_nsig; i++) {
    MockObj *inst = (MockObj *)g_sigs[i].inst;
    if (inst && inst->kind == 6 && inst->visible) {
      if (!strcmp(g_sigs[i].sig, "preedit-changed")) pre_sig = &g_sigs[i];
      if (!strcmp(g_sigs[i].sig, "changed")) chg_sig = &g_sigs[i];
    }
  }
  if (!pre_sig || !chg_sig) return 3;
  g_ev_count = 0;
  ((void (*)(void *, const char *, void *))pre_sig->cb)(pre_sig->inst, "zhong'wen", NULL);
  m_ed_set(pre_sig->inst, "初始查询zhongwen");
  ((void (*)(void *, void *))chg_sig->cb)(chg_sig->inst, NULL);
  if (!plat_edit_composing() || g_ev_count != 0) {
    fprintf(stderr, "Wayland preedit 预编辑期间不应提前外发 EV_INPUT\n");
    return 4;
  }
  m_ed_set(pre_sig->inst, "初始查询"); // 真的 GtkText 从不把拼音串算进文本
  ((void (*)(void *, const char *, void *))pre_sig->cb)(pre_sig->inst, "", NULL);
  m_ed_set(pre_sig->inst, "初始查询中文");
  ((void (*)(void *, void *))chg_sig->cb)(chg_sig->inst, NULL);
  if (plat_edit_composing() || g_ev_count != 1 || g_last_ev[0] != EV_INPUT || strcmp(g_last_payload, "初始查询中文") != 0) {
    fprintf(stderr, "Wayland preedit 上屏后未准确上报 EV_INPUT: got=%s\n", g_last_payload);
    return 5;
  }
  // fcitx 的顺序反过来：先上屏，后清空拼音
  ((void (*)(void *, const char *, void *))pre_sig->cb)(pre_sig->inst, "hao", NULL);
  m_ed_set(pre_sig->inst, "初始查询中文好");
  ((void (*)(void *, void *))chg_sig->cb)(chg_sig->inst, NULL);
  ((void (*)(void *, const char *, void *))pre_sig->cb)(pre_sig->inst, "", NULL);
  if (g_ev_count != 2 || strcmp(g_last_payload, "初始查询中文好") != 0) return 16;

  // 3. GdkClipboard + GtkPopoverMenu（检验选中第 2 项 id）+ xdg-desktop-portal GtkFileDialog
  plat_cmd(701, CMD_CLIP_SET, 0, 0, "Wayland剪贴板🚀", (uint32_t)strlen("Wayland剪贴板🚀"));
  flush_idle();
  plat_cmd(702, CMD_CLIP_GET, 0, 0, "", 0);
  flush_idle();
  if (g_last_ev[0] != EV_REPLY || g_last_ev[1] != 702 || strcmp(g_last_payload, "Wayland剪贴板🚀") != 0) return 6;

  const char *menu_spec = "copy_curl\t0\t复制 cURL\nexport_har\t2\t导出 HAR\ndelete_row\t0\t删除记录";
  plat_cmd(703, CMD_MENU, 0xffffffffu, 0xffffffffu, menu_spec, (uint32_t)strlen(menu_spec));
  flush_idle();
  if (g_last_ev[0] != EV_REPLY || g_last_ev[1] != 703 || g_last_ev[2] != 1 || strcmp(g_last_payload, "export_har") != 0) {
    fprintf(stderr, "GtkPopoverMenu 第 2 项回调 ID 不匹配: req=%u ok=%u payload=%s\n", g_last_ev[1], g_last_ev[2], g_last_payload);
    return 7;
  }

  plat_cmd(704, CMD_OPEN_FILE, 0, 0, "导入抓包快照\n\njson", (uint32_t)strlen("导入抓包快照\n\njson"));
  flush_idle();
  if (g_last_ev[0] != EV_REPLY || g_last_ev[1] != 704 || g_last_ev[2] != 1 || strcmp(g_last_payload, g_portal_pick_path) != 0) return 8;

  // 4. 托盘和全局热键没接上就得说没接上，关窗要真的能关；CMD_WINDOW 几何与显隐恢复
  const char *tray_spec = "kuaw\t后台常驻\nwake\t0\t显示主窗口\ndisabled_it\t1\t禁用项";
  plat_cmd(705, CMD_TRAY, TRAY_ENABLE | TRAY_CLOSE_HIDE, 0, tray_spec, (uint32_t)strlen(tray_spec));
  flush_idle();
  if (g_last_ev[0] != EV_REPLY || g_last_ev[1] != 705 || g_last_ev[2] != 0) return 9;
  if (kuaw_linux_sim_close()) return 10; // 真 = 被拦下来了，窗口只藏不关
  plat_cmd(706, CMD_WINDOW, WIN_OP_HIDE, 0, "", 0);
  flush_idle();
  plat_cmd(707, CMD_GLOBAL_KEY, 3, GKEY_REG_BIT | KMOD_PRIMARY | KMOD_SHIFT, "k", 1);
  flush_idle();
  if (g_last_ev[0] != EV_REPLY || g_last_ev[1] != 707 || g_last_ev[2] != 0) return 14;
  plat_cmd(708, CMD_WINDOW, WIN_OP_SET_BOUNDS, 0, "210,140,1080,700", 16);
  flush_idle();
  plat_cmd(709, CMD_WINDOW, WIN_OP_SHOW, 0, "", 0);
  flush_idle();
  plat_cmd(710, CMD_WINDOW, WIN_OP_GET, 0, "", 0);
  flush_idle();
  if (g_last_ev[0] != EV_REPLY || g_last_ev[1] != 710 || strcmp(g_last_payload, "210,140,1080,700,1,0") != 0) return 15;
  if (g_sizer_req[0] != 320 || g_sizer_req[1] != 200) return 29; // 控件要求的尺寸就是窗口的最小尺寸：留着 1080x700 的话，用户再也缩不小窗口

  // 5. 内联富文本：分段原样变成 Pango 属性（字节下标、16 位颜色、乘过不透明度），等宽算进测量，等宽输入框换字体
  field_leave(true);
  core_reset();
  sc_style(&f, 1, 1u << S_ALIGN, 400, 300, 0, 4, SC_WHITE, SC_INK);
  sc_style(&f, 2, 0, 0, 0, 0, 0, 0, SC_INK);
  sc_style(&f, 3, S_BOLD, 0, 0, 0, 0, 0xfde04780u, 0xef4444ffu);
  sc_style(&f, 4, S_MONO, 0, 0, 0, 0, 0, 0x2563ebffu);
  sc_style(&f, 5, S_MONO | S_BOLD, 200, 30, 0, 0, SC_WHITE, SC_INK);
  sc_style(&f, 6, 0, 200, 30, 0, 0, SC_WHITE, SC_INK);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  sc_node(&f, 20, K_TEXT, 2, 10, "\xF0\x9F\x9A\x80 状态 OK"); // 🚀 占 0..4，状态 占 5..11，OK 占 12..14
  sc_node(&f, 21, K_TEXT, 4, 10, "iiii");
  sc_node(&f, 22, K_TEXT, 2, 10, "iiii");
  sc_node(&f, 23, K_INPUT, 5, 10, "abc");
  sc_node(&f, 24, K_INPUT, 6, 10, "abc");
  if (fb_apply(&f)) return 30;
  core_layout(960, 640);
  float plain_w = g_nodes[20].w;
  FB_OP(&f, OP_SPANS, 20, 2, 5, 6, 3 | ((KSPAN_FG | KSPAN_BG | KSPAN_BOLD) << 16), 12, 2, 4 | ((KSPAN_FG | KSPAN_MONO) << 16));
  if (fb_apply(&f)) return 30;
  core_layout(960, 640);
  if (g_nodes[20].w <= plain_w || g_nodes[21].w <= g_nodes[22].w) {
    fprintf(stderr, "Linux 分段或等宽没算进测量：%.0f → %.0f，等宽 %.0f 常规 %.0f\n", plain_w, g_nodes[20].w, g_nodes[21].w, g_nodes[22].w);
    return 31;
  }
  SC_ANIM(&f, 10, 0, 100, KEASE_LINEAR, KANIM_OPACITY | KANIM_HOLD_END, 0, sc_f(.5f), sc_f(.5f)); // 半透明时分段的颜色也要跟着变淡
  if (fb_apply(&f)) return 30;
  bool lay = false;
  core_anim_tick(1000000000ull, &lay);
  g_nattr = 0;
  g_draw_fn(g_draw_area, cr, 960, 640, NULL);
  if (g_nattr != 8 || !has_attr('F', 5, 11, 0xefef, 0x4444, 0x4444) || !has_attr('f', 5, 11, 0x8080, 0, 0) || !has_attr('B', 5, 11, 0xfdfd, 0xe0e0, 0x4747) ||
      !has_attr('b', 5, 11, 0x4040, 0, 0) || !has_attr('W', 5, 11, PANGO_WEIGHT_SEMIBOLD_K, 0, 0) || !has_attr('F', 12, 14, 0x2525, 0x6363, 0xebeb) || !has_attr('f', 12, 14, 0x8080, 0, 0) || !has_attr('M', 12, 14, 1, 0, 0)) {
    for (int i = 0; i < g_nattr; i++) fprintf(stderr, "Pango 属性 %c %u..%u %x %x %x\n", g_attrs[i].kind, g_attrs[i].h.start_index, g_attrs[i].h.end_index, g_attrs[i].v[0], g_attrs[i].v[1], g_attrs[i].v[2]);
    return 32;
  }
  field_enter(23);
  bool mono = strstr(g_css, "font:600 13px monospace") != NULL;
  field_enter(24);
  char ink[64];
  snprintf(ink, sizeof ink, "{font:400 13px Sans;color:#%08x;", SC_INK);
  if (!mono || !strstr(g_css, ink) || g_css_provs != 1 || g_styled_eds != 3) return 33; // 点进哪个框，编辑控件就穿哪个框的字体和颜色；样式表只装一份
  field_leave(true);
  if (g_attr_live) return 34; // 属性或列表没释放

  // 6. M12 细粒度脏矩形 Cairo 持久后备缓冲局部重绘与 2D X/Y 剔除
  api.cairo_surface_set_device_scale = m_surf_dev_scale;
  api.cairo_set_source_surface = m_cr_src_surf;
  kuaw_linux_inject_gtk(&api);
  core_reset();
  core_scale(2.0f);
  sc_style(&f, 1, S_ROW | S_WRAP, 960, 640, 16, 16, 0xf8fafcffu, SC_INK);
  sc_style(&f, 2, (1u << S_BORDER) | (8u << S_RADIUS), 170, 110, 10, 6, SC_WHITE, SC_INK);
  sc_style(&f, 3, S_BOLD, 0, 0, 0, 0, 0, 0x2563ebffu);
  sc_node(&f, 10, K_BOX, 1, 1, NULL);
  for (uint32_t i = 0; i < 10; i++) {
    char lbl[32];
    snprintf(lbl, sizeof lbl, "节点 #%u 正常", i + 1);
    sc_node(&f, 30 + i, K_BOX, 2, 10, NULL);
    sc_node(&f, 50 + i, K_TEXT, 3, 30 + i, lbl);
  }
  if (fb_apply(&f)) return 35;
  core_layout(960, 640);
  int p0 = g_pango_shows;
  g_src_surf_calls = 0;
  g_draw_fn(g_draw_area, cr, 960, 640, NULL);
  if (g_pango_shows - p0 != 10 || g_src_surf_calls != 1) {
    fprintf(stderr, "Linux M12 首帧应全量绘制 10 个卡片并合成 1 次: pango=%d surf=%d\n", g_pango_shows - p0, g_src_surf_calls);
    return 36;
  }
  // 仅更新左上角第 1 张卡片徽章：2D 裁剪应只重画这 1 个文本节点（其余 9 张卡片零 Pango 调用）
  sc_text(&f, 50, "节点 #1 告警");
  if (fb_apply(&f)) return 35;
  core_layout(960, 640);
  p0 = g_pango_shows;
  g_clip_calls = 0;
  g_clip_area = 0.0;
  g_draw_fn(g_draw_area, cr, 960, 640, NULL);
  if (g_pango_shows - p0 != 1 || g_clip_calls < 1 || g_clip_area > 960.0 * 640.0 * 0.05) {
    fprintf(stderr, "Linux M12 单卡片增量重绘未精确裁剪: pango=%d clips=%d area=%.1f\n", g_pango_shows - p0, g_clip_calls, g_clip_area);
    return 37;
  }
  // 同时更新左上第 1 张与右下第 10 张卡片：保持 2 个不相交脏矩形，仅重画 2 个文本节点
  sc_text(&f, 50, "节点 #1 恢复");
  sc_text(&f, 59, "节点 #10 告警");
  if (fb_apply(&f)) return 35;
  core_layout(960, 640);
  p0 = g_pango_shows;
  g_draw_fn(g_draw_area, cr, 960, 640, NULL);
  if (g_pango_shows - p0 != 2) {
    fprintf(stderr, "Linux M12 双角增量重绘应只画 2 个文本节点: got=%d\n", g_pango_shows - p0);
    return 38;
  }
  // 无任何业务变更时的窗口暴露（expose）：0 节点遍历、0 Pango 排版，O(1) 后备缓冲直拷
  p0 = g_pango_shows;
  g_src_surf_calls = 0;
  g_draw_fn(g_draw_area, cr, 960, 640, NULL);
  if (g_pango_shows - p0 != 0 || g_src_surf_calls != 1) {
    fprintf(stderr, "Linux M12 静止暴露应 0 Pango 重绘: pango=%d surf=%d\n", g_pango_shows - p0, g_src_surf_calls);
    return 39;
  }

  // 7. M13 静态文本零控件选区高亮、Mod+C 静默写剪贴板与 EV_DROP 外部文件拖放
  FB_OP(&f, OP_STYLE, 50, 3 | (NF_SELECT << 16));
  if (fb_apply(&f)) return 40;
  core_layout(960, 640);
  if (plat_text_hit(50, 0.f, 4.f) != 0 || plat_text_hit(50, 400.f, 4.f) != g_nodes[50].len) return 41;
  if (!core_select_range(50, 0, 6)) return 42; // "节点" (6 字节 UTF-8)
  g_nattr = 0;
  g_draw_fn(g_draw_area, cr, 960, 640, NULL);
  if (!has_attr('B', 0, 6, 0x3b3b, 0x8282, 0xf6f6) || !has_attr('b', 0, 6, 0x5555, 0, 0)) {
    fprintf(stderr, "Linux M13 Pango 选区底色属性未生成: nattr=%d\n", g_nattr);
    return 43;
  }
  g_ev_count = 0;
  if (!core_key("c", KMOD_PRIMARY)) return 44;
  flush_idle();
  if (g_ev_count != 0 || strcmp(g_clip_store, "节点") != 0) {
    fprintf(stderr, "Linux M13 Mod+C 静默复制异常: ev=%d clip=%s\n", g_ev_count, g_clip_store);
    return 45;
  }
  core_clear_selection();
  g_ev_count = 0;
  if (!core_file_drop(DROP_DROP, 32.f, 32.f, "/tmp/linux-drop.json", 20) || g_ev_count != 1 || g_last_ev[0] != EV_DROP || g_last_ev[2] != DROP_DROP || !strstr(g_last_payload, "/tmp/linux-drop.json")) {
    fprintf(stderr, "Linux M13 文件拖放事件异常: ev=%d kind=%u seq=%u payload=%s\n", g_ev_count, g_last_ev[0], g_last_ev[2], g_last_payload);
    return 46;
  }

  // 8. GtkGestureClick cancel：拖动 <Sortable>（NF_LAZY）中途被桌面弹窗/Alt+Tab 打断时，必须派发 EV_DRAG seq=3 取消态并清空拖拽捕获
  FB_OP(&f, OP_STYLE, 30, 2 | ((NF_CLICK | NF_DRAG | NF_LAZY) << 16));
  if (fb_apply(&f)) return 47;
  core_layout(960, 640);
  SigSlot *press_sig = NULL, *cancel_sig = NULL, *mot_sig = NULL;
  for (int i = 0; i < g_nsig; i++) {
    if (!strcmp(g_sigs[i].sig, "pressed")) press_sig = &g_sigs[i];
    else if (!strcmp(g_sigs[i].sig, "cancel")) cancel_sig = &g_sigs[i];
    else if (!strcmp(g_sigs[i].sig, "motion") && !mot_sig) mot_sig = &g_sigs[i];
  }
  if (!press_sig || !cancel_sig || !mot_sig) return 48;
  g_cur_btn = 1;
  g_ev_count = 0;
  double gx = g_nodes[30].x + 20.0, gy = g_nodes[30].y + 20.0;
  ((void (*)(void *, int, double, double, void *))press_sig->cb)(press_sig->inst, 1, gx, gy, press_sig->ud);
  ((void (*)(void *, double, double, void *))mot_sig->cb)(mot_sig->inst, gx + 18.0, gy + 12.0, mot_sig->ud);
  if (!core_dragging() || g_last_ev[0] != EV_DRAG || g_last_ev[1] != 30 || g_last_ev[2] != 1) {
    fprintf(stderr, "Linux NF_LAZY 拖动未启动: dragging=%d kind=%u node=%u seq=%u\n", core_dragging(), g_last_ev[0], g_last_ev[1], g_last_ev[2]);
    return 49;
  }
  ((void (*)(void *, void *, void *))cancel_sig->cb)(cancel_sig->inst, NULL, cancel_sig->ud);
  if (core_dragging() || g_down_node != 0 || g_last_ev[0] != EV_DRAG || g_last_ev[1] != 30 || g_last_ev[2] != 3) {
    fprintf(stderr, "Linux GtkGestureClick cancel 未取消拖拽: dragging=%d down=%u kind=%u seq=%u\n", core_dragging(), g_down_node, g_last_ev[0], g_last_ev[2]);
    return 50;
  }

  kuaw_linux_shutdown();
  for (int i = 0; i < g_nalloc; i++) free(g_allocated[i]);
  printf("Linux GTK4 宿主 ASan+UBSan 全路径自检通过（Cairo fills=%d, curves=%d, Pango layouts=%d, M12/M13 通过）\n",
         g_cairo_fills, g_cairo_curves, g_pango_shows);
  return 0;
}
