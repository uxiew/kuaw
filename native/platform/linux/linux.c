// Linux 桌面原生宿主（Wayland / X11 GTK4 + PangoCairo + Cairo，画在内存位图上 + xdg-desktop-portal）：
// - 通过 dlopen 动态绑定系统 libgtk-4.so.1 / libpangocairo-1.0.so.0 / libcairo.so.2，构建期零 sysroot 依赖；
// - 文字排版与中日韩折行由 PangoLayout 驱动，圆角边框、滚动条与 <Svg>/<Icon> 三次贝塞尔曲线由 Cairo 抗锯齿绘制；
// - 三态共享原生输入框（GtkText 单行、GtkText 密码框、GtkTextView 多行框）原生接入 Wayland zwp_text_input_v3 / IBus / Fcitx5
//   preedit-changed 预编辑信号，配合微内核 seq/ack 实现中文组词零吞字；
// - 原生文件打开/保存对话框优先走 GTK 4.10+ GtkFileDialog（底层直通 org.freedesktop.portal.FileChooser xdg-desktop-portal），
//   在老系统上自动回退 GtkFileChooserNative；同时支持 --child Node 调试双管道与 kuaw pack 自解压单文件运行。
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include "gtk4_abi.h"
#include "kuaw.h"
#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
#endif
#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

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
#define PI_K 3.14159265358979323846

#ifdef __APPLE__
#include <crt_externs.h>
static char **lx_environ(void) { return *_NSGetEnviron(); }
#else
extern char **environ;
static char **lx_environ(void) { return environ; }
#endif

static Gtk4Api G;
typedef struct {
  uint32_t id, label, value; // label、value 是内容的散列
  bool focused;
} AxSaid; // 告诉过读屏软件的样子
// 每个窗口一份：系统窗口、画布、输入框控件、输入法，挂在 KWin.plat 上。下面的 g_win、g_area 这些名字说的都是当前窗口（g_kw）的
typedef struct {
  void *win, *sizer, *fixed, *area, *ed_single, *ed_pass, *ed_multi, *ed_buf, *active_ed;
  void *back_surf, *back_cr, *im, *menu_pop, *menu; // im：GtkIMContext；menu：正弹着的右键菜单
  int x, y, w, h, min_w, min_h, back_w, back_h;
  float back_sc, scale, mx, my; // mx、my：滚轮事件不带坐标，用最后一次移动的位置
  bool visible, maximized, topmost, fullscreen, im_composing, surf_composing;
  uint32_t titlebar, im_for; // im_for：输入法现在服务哪个表面
  char css[512];             // 输入控件现在穿的样式
  void *ax_socket;           // 读屏（atspi.h）：GTK 的树里接我们那棵的地方
  char *ax_up;               // 接在哪个对象下面
  AxItem *ax;                // 节点清单，ax_stale = 画面变过，要重新收集
  AxSaid *ax_said;
  uint32_t ax_n, ax_said_n;
  bool ax_stale;
} LxWin;
#define LW_START .x = 120, .y = 80, .w = KUAW_W, .h = KUAW_H, .min_w = 320, .min_h = 200, .visible = true, .scale = 1.f
static const char *g_app_title = KUAW_TITLE;
static LxWin g_main_lw = {LW_START};
static LxWin *lw(void) { return g_kw->plat ? (LxWin *)g_kw->plat : &g_main_lw; }
#define g_win (lw()->win)
#define g_sizer (lw()->sizer)
#define g_fixed (lw()->fixed)
#define g_area (lw()->area)
#define g_ed_single (lw()->ed_single)
#define g_ed_pass (lw()->ed_pass)
#define g_ed_multi (lw()->ed_multi)
#define g_ed_buf (lw()->ed_buf)
#define g_active_ed (lw()->active_ed)
#define g_back_surf (lw()->back_surf)
#define g_back_cr (lw()->back_cr)
#define g_win_x (lw()->x)
#define g_win_y (lw()->y)
#define g_win_w (lw()->w)
#define g_win_h (lw()->h)
#define g_min_w (lw()->min_w)
#define g_min_h (lw()->min_h)
#define g_back_w (lw()->back_w)
#define g_back_h (lw()->back_h)
#define g_back_sc (lw()->back_sc)
#define g_win_visible (lw()->visible)
#define g_win_maximized (lw()->maximized)
#define g_win_topmost (lw()->topmost)
#define g_win_fullscreen (lw()->fullscreen)
#define g_win_titlebar (lw()->titlebar)
#define g_scale (lw()->scale)
#define g_im_composing (lw()->im_composing)
#define AT(i) ((void *)(uintptr_t)(i)) // 信号的附带数据里放窗口编号，回调靠它认出是哪个窗口
/** 事件是哪个窗口的就切到哪个，之后一直停在那儿：右键菜单、对话框这类没指明窗口的命令，用在最后收到事件的窗口上。false = 窗口正在关或者已经关了 */
static bool here(void *ud) { return core_win_use((uint32_t)(uintptr_t)ud) && g_win; }
static bool g_gtk_loaded, g_quit;
static void *g_meas_surf, *g_meas_cr;
static uint32_t g_frames, g_rejects, g_draws;
static FrameInfo g_fi;
static char *g_mem_clip;
#ifdef KUAW_WITH_EXT
#include <pthread.h>
static uint8_t *g_mem_clip_png;
static uint32_t g_mem_clip_png_len;
static pthread_mutex_t g_clip_png_mu = PTHREAD_MUTEX_INITIALIZER;
#endif
static unsigned int g_tick_id;
static uint32_t g_tick_win; // 帧时钟挂在哪个窗口的画布上
static bool g_tick_backup;
#ifdef KUAW_WITH_EXT
static pthread_t g_lx_main_tid;
#endif

static int on_close_req(void *win, void *ud);
static void on_menu_closed(void *pop, void *ud);
#ifdef KUAW_TEST
void kuaw_linux_inject_gtk(const Gtk4Api *mock) {
  if (mock) {
    G = *mock;
    g_gtk_loaded = true;
  }
}
void kuaw_linux_shutdown(void) {
  if (g_back_cr && G.cairo_destroy) { G.cairo_destroy(g_back_cr); g_back_cr = NULL; }
  if (g_back_surf && G.cairo_surface_destroy) { G.cairo_surface_destroy(g_back_surf); g_back_surf = NULL; }
  g_back_w = g_back_h = 0;
  g_back_sc = 0.f;
  if (g_meas_cr && G.cairo_destroy) { G.cairo_destroy(g_meas_cr); g_meas_cr = NULL; }
  if (g_meas_surf && G.cairo_surface_destroy) { G.cairo_surface_destroy(g_meas_surf); g_meas_surf = NULL; }
  free(g_mem_clip);
  g_mem_clip = NULL;
#ifdef KUAW_WITH_EXT
  pthread_mutex_lock(&g_clip_png_mu);
  free(g_mem_clip_png);
  g_mem_clip_png = NULL;
  g_mem_clip_png_len = 0;
  pthread_mutex_unlock(&g_clip_png_mu);
#endif
  g_win_visible = true;
  g_win_maximized = false;
  g_win_fullscreen = false;
  g_win_titlebar = 0;
  core_reset();
}
bool kuaw_linux_sim_close(void) {
  return on_close_req(g_win, NULL) != 0;
}
#endif

static void *sym_from(void *const *libs, int n, const char *name) {
  for (int i = 0; i < n; i++) {
    if (!libs[i]) continue;
    void *p = dlsym(libs[i], name);
    if (p) return p;
  }
  return dlsym(RTLD_DEFAULT, name);
}

static bool load_gtk4(void) {
  if (g_gtk_loaded) return true;
  static const char *const names[] = {
    "libgtk-4.so.1", "libpangocairo-1.0.so.0", "libpango-1.0.so.0",
    "libcairo.so.2", "libgio-2.0.so.0", "libgobject-2.0.so.0", "libglib-2.0.so.0", "libgdk_pixbuf-2.0.so.0"
  };
  void *libs[8] = {0};
  for (int i = 0; i < 8; i++) libs[i] = dlopen(names[i], RTLD_LAZY | RTLD_LOCAL);
  if (!libs[0] || !libs[1] || !libs[2] || !libs[3]) {
    fprintf(stderr, "未找到系统 GTK4 运行库（需要 libgtk-4.so.1、libpangocairo-1.0.so.0、libcairo.so.2）。在无桌面服务器上请使用 kuaw-headless。\n");
    return false;
  }
#define BIND(fn) G.fn = (__typeof__(G.fn))sym_from(libs, 8, #fn)
#define REQ(fn) do { BIND(fn); if (!G.fn) { fprintf(stderr, "GTK4 缺少符号: %s\n", #fn); return false; } } while (0)
  REQ(g_free); REQ(g_object_unref); REQ(g_signal_connect_data); REQ(g_idle_add);
  REQ(g_menu_new); REQ(g_menu_append); REQ(g_menu_append_section);
  REQ(g_simple_action_group_new); REQ(g_simple_action_new); REQ(g_simple_action_set_enabled); REQ(g_action_map_add_action);
  REQ(g_file_get_path); REQ(g_list_model_get_n_items); REQ(g_list_model_get_item);

  REQ(cairo_image_surface_create); REQ(cairo_surface_destroy); REQ(cairo_create); REQ(cairo_destroy);
  REQ(cairo_save); REQ(cairo_restore); REQ(cairo_translate); REQ(cairo_rectangle); REQ(cairo_clip);
  REQ(cairo_new_path); REQ(cairo_new_sub_path); REQ(cairo_move_to); REQ(cairo_line_to); REQ(cairo_curve_to);
  REQ(cairo_arc); REQ(cairo_close_path); REQ(cairo_set_source_rgba); REQ(cairo_set_line_width);
  REQ(cairo_set_line_cap); REQ(cairo_set_line_join); REQ(cairo_set_fill_rule); REQ(cairo_fill); REQ(cairo_stroke);

  REQ(pango_cairo_create_layout); REQ(pango_cairo_show_layout);
  REQ(pango_font_description_new); REQ(pango_font_description_set_family); REQ(pango_font_description_set_absolute_size);
  REQ(pango_font_description_set_weight); REQ(pango_font_description_free);
  REQ(pango_layout_set_font_description); REQ(pango_layout_set_text); REQ(pango_layout_set_width);
  REQ(pango_layout_set_wrap); REQ(pango_layout_set_ellipsize); REQ(pango_layout_set_alignment); REQ(pango_layout_get_pixel_size);
#ifdef KUAW_WITH_EXT
  REQ(pango_layout_get_baseline);
#endif
  REQ(pango_attr_list_new); REQ(pango_attr_list_unref); REQ(pango_attr_list_insert); REQ(pango_layout_set_attributes);
  REQ(pango_attr_foreground_new); REQ(pango_attr_foreground_alpha_new); REQ(pango_attr_background_new); REQ(pango_attr_background_alpha_new);
  REQ(pango_attr_weight_new); REQ(pango_attr_family_new);

  REQ(gtk_init_check); REQ(g_main_context_default); REQ(g_main_context_iteration);
  REQ(gtk_window_new); REQ(gtk_window_set_title); REQ(gtk_window_set_default_size);
  REQ(gtk_window_set_child); REQ(gtk_window_present); REQ(gtk_window_destroy);
  REQ(gtk_widget_get_scale_factor); REQ(gtk_widget_get_width); REQ(gtk_widget_get_height);
  REQ(gtk_widget_queue_draw); REQ(gtk_widget_set_visible); REQ(gtk_widget_get_visible);
  REQ(gtk_widget_set_size_request); REQ(gtk_widget_grab_focus); REQ(gtk_widget_set_cursor_from_name);
  REQ(gtk_widget_add_controller); REQ(gtk_widget_insert_action_group); REQ(gtk_widget_set_parent);
  REQ(gtk_widget_unparent); REQ(gtk_widget_add_tick_callback);
  REQ(gtk_fixed_new); REQ(gtk_fixed_put); REQ(gtk_fixed_move);
  REQ(gtk_widget_realize); REQ(gtk_widget_measure);
  REQ(gtk_overlay_new); REQ(gtk_overlay_set_child); REQ(gtk_overlay_add_overlay);
  REQ(gtk_drawing_area_new); REQ(gtk_drawing_area_set_draw_func);
  REQ(gtk_event_controller_motion_new); REQ(gtk_gesture_click_new);
  REQ(gtk_gesture_single_set_button); REQ(gtk_gesture_single_get_current_button);
  REQ(gtk_event_controller_scroll_new); REQ(gtk_event_controller_key_new);
  REQ(gtk_text_new); REQ(gtk_text_set_visibility); REQ(gtk_text_set_placeholder_text);
  REQ(gtk_editable_get_text); REQ(gtk_editable_set_text);
  REQ(gtk_text_view_new); REQ(gtk_text_view_get_buffer); REQ(gtk_text_buffer_set_text);
  REQ(gtk_text_buffer_get_start_iter); REQ(gtk_text_buffer_get_end_iter); REQ(gtk_text_buffer_get_text);
  REQ(gtk_widget_get_clipboard); REQ(gdk_clipboard_set_text);
  REQ(gdk_clipboard_read_text_async); REQ(gdk_clipboard_read_text_finish);
  REQ(gtk_popover_menu_new_from_model); REQ(gtk_popover_set_pointing_to);
  REQ(gtk_popover_set_has_arrow); REQ(gtk_popover_popup);

  BIND(gdk_display_get_default); BIND(gtk_css_provider_new); BIND(gtk_css_provider_load_from_data);
  BIND(gtk_style_context_add_provider_for_display); BIND(gtk_widget_add_css_class);
  BIND(gtk_file_dialog_new); BIND(gtk_file_dialog_set_title); BIND(gtk_file_dialog_set_initial_name);
  BIND(gtk_file_dialog_open); BIND(gtk_file_dialog_open_finish);
  BIND(gtk_file_dialog_open_multiple); BIND(gtk_file_dialog_open_multiple_finish);
  BIND(gtk_file_dialog_select_folder); BIND(gtk_file_dialog_select_folder_finish);
  BIND(gtk_file_dialog_save); BIND(gtk_file_dialog_save_finish);
  BIND(gtk_event_controller_get_current_event_state);
#ifdef KUAW_WITH_EXT // 只有自绘表面用到
  BIND(pango_font_description_set_style); BIND(gtk_event_controller_get_current_event); BIND(gdk_keyval_to_unicode);
  BIND(gtk_im_multicontext_new); BIND(gtk_im_context_set_client_widget); BIND(gtk_im_context_focus_in); BIND(gtk_im_context_focus_out);
  BIND(gtk_im_context_reset); BIND(gtk_im_context_filter_keypress); BIND(gtk_im_context_get_preedit_string); BIND(gtk_im_context_set_cursor_location);
#endif
  BIND(gtk_file_chooser_native_new); BIND(gtk_native_dialog_show);
  BIND(gtk_file_chooser_get_file); BIND(gtk_file_chooser_set_current_name);
  BIND(cairo_scale); BIND(cairo_rotate); BIND(cairo_paint); BIND(cairo_paint_with_alpha); BIND(g_timeout_add);
  BIND(cairo_surface_set_device_scale); BIND(cairo_set_source_surface);
  BIND(gtk_settings_get_default); BIND(g_object_get);
  BIND(gdk_pixbuf_loader_new); BIND(gdk_pixbuf_loader_write); BIND(gdk_pixbuf_loader_close);
  BIND(gdk_pixbuf_loader_get_pixbuf); BIND(gdk_pixbuf_get_width); BIND(gdk_pixbuf_get_height);
  BIND(gdk_cairo_set_source_pixbuf);
  BIND(gtk_window_minimize); BIND(gtk_window_unminimize);
  BIND(gtk_window_maximize); BIND(gtk_window_unmaximize); BIND(gtk_window_is_maximized);
  BIND(gtk_window_set_decorated); BIND(gtk_window_fullscreen); BIND(gtk_window_unfullscreen); BIND(gdk_display_beep);
  BIND(pango_layout_xy_to_index); BIND(gdk_file_list_get_type); BIND(gdk_file_list_get_files);
  BIND(g_slist_free); BIND(gtk_drop_target_new); BIND(g_value_get_boxed); BIND(gtk_window_is_active);
  BIND(g_dbus_address_get_for_bus_sync); BIND(g_dbus_connection_new_for_address_sync); BIND(g_dbus_connection_close_sync); BIND(g_dbus_node_info_new_for_xml);
  BIND(g_dbus_node_info_lookup_interface); BIND(g_dbus_connection_register_object); BIND(g_dbus_connection_call); BIND(g_dbus_connection_call_finish);
  BIND(g_dbus_connection_emit_signal); BIND(g_dbus_connection_get_unique_name); BIND(g_dbus_method_invocation_return_value); BIND(g_bus_watch_name_on_connection);
  BIND(g_bus_unwatch_name); BIND(g_variant_parse); BIND(g_variant_unref); BIND(g_variant_get_child_value);
  BIND(g_variant_n_children); BIND(g_variant_get_int32); BIND(g_variant_get_string); BIND(g_error_free); BIND(g_dbus_connection_signal_subscribe); BIND(g_variant_lookup_value); BIND(g_variant_get_uint32); BIND(g_unix_fd_add);
  BIND(g_bus_get); BIND(g_bus_get_finish); BIND(g_dbus_connection_new_for_address); BIND(g_dbus_connection_new_for_address_finish);
  BIND(g_dbus_connection_register_subtree); BIND(g_dbus_interface_info_ref); BIND(g_dbus_method_invocation_return_dbus_error); BIND(g_malloc0); BIND(g_set_prgname); BIND(gtk_window_set_startup_id); BIND(gtk_text_get_type);
  BIND(g_object_ref); BIND(g_object_new); BIND(g_type_query); BIND(g_type_register_static_simple);
  BIND(g_type_add_interface_static); BIND(gtk_drawing_area_get_type); BIND(gtk_accessible_get_type); BIND(gtk_accessible_set_accessible_parent);
  BIND(gtk_accessible_update_property); BIND(gtk_at_spi_socket_new); BIND(gtk_widget_translate_coordinates);
  BIND(cairo_image_surface_get_data); BIND(cairo_image_surface_get_stride); BIND(cairo_surface_flush);
#ifdef KUAW_WITH_EXT
  BIND(cairo_surface_mark_dirty);
#endif
#undef REQ
#undef BIND
  g_gtk_loaded = true;
  return true;
}

// ---------- Pango 文字测量与 Cairo 自绘 ----------
#define SANS_FAMILY "Sans"
#define MONO_FAMILY "monospace"
static void ensure_measure_cr(void) {
  if (!g_meas_cr && g_gtk_loaded) {
    g_meas_surf = G.cairo_image_surface_create(CAIRO_FORMAT_ARGB32_K, 1, 1);
    g_meas_cr = G.cairo_create(g_meas_surf);
  }
}
static void *build_pango(void *cr, const char *s, uint32_t n, float size, bool bold, bool mono, float maxw, bool wrap, bool ellip, int align) {
  void *lay = G.pango_cairo_create_layout(cr);
  void *desc = G.pango_font_description_new();
  G.pango_font_description_set_family(desc, mono ? MONO_FAMILY : SANS_FAMILY);
  G.pango_font_description_set_absolute_size(desc, (double)size * PANGO_SCALE_K);
  G.pango_font_description_set_weight(desc, bold ? PANGO_WEIGHT_SEMIBOLD_K : PANGO_WEIGHT_NORMAL_K);
  G.pango_layout_set_font_description(lay, desc);
  G.pango_font_description_free(desc);
  G.pango_layout_set_text(lay, s ? s : "", (int)n);
  if (maxw > 0) {
    G.pango_layout_set_width(lay, (int)ceilf(maxw * PANGO_SCALE_K));
    if (wrap) G.pango_layout_set_wrap(lay, PANGO_WRAP_WORD_CHAR_K);
    if (ellip) G.pango_layout_set_ellipsize(lay, PANGO_ELLIPSIZE_END_K);
  } else {
    G.pango_layout_set_width(lay, -1);
  }
  G.pango_layout_set_alignment(lay, align == KTA_CENTER ? PANGO_ALIGN_CENTER_K : align == KTA_RIGHT ? PANGO_ALIGN_RIGHT_K : PANGO_ALIGN_LEFT_K);
  return lay;
}
static void add_attr(void *list, PangoAttrHead *a, uint32_t st, uint32_t ed) {
  a->start_index = st;
  a->end_index = ed;
  G.pango_attr_list_insert(list, a);
}
// 分段样式与选区底色。Pango 的下标就是 UTF-8 字节，和 KSpan / core_selection_range 一样，不用换算
static void apply_spans(void *lay, const Node *n, float al, bool with_sel) {
  uint32_t sel_lo = 0, sel_hi = 0;
  bool has_sel = with_sel && n && n->kind == K_TEXT && core_selection_range((uint32_t)(n - g_nodes), &sel_lo, &sel_hi);
  if (!n->nspan && !has_sel) return;
  void *list = G.pango_attr_list_new();
  uint32_t st, ed, fg, bg;
  bool bold, mono;
  for (uint32_t i = 0; i < n->nspan; i++) {
    const KSpan *sp = &n->spans[i];
    if (!core_span_clip(n, sp, &st, &ed)) continue;
    core_span_resolve(n, sp, &fg, &bg, &bold, &mono);
    if (sp->mask & KSPAN_FG) {
      fg = fade(fg, al);
      add_attr(list, G.pango_attr_foreground_new((uint16_t)((fg >> 24) * 257u), (uint16_t)((fg >> 16 & 255u) * 257u), (uint16_t)((fg >> 8 & 255u) * 257u)), st, ed);
      add_attr(list, G.pango_attr_foreground_alpha_new(fg & 255u ? (uint16_t)((fg & 255u) * 257u) : 1), st, ed); // 0 在 Pango 里是"没设"，会画成不透明
    }
    if ((bg = fade(bg, al)) & 255u) {
      add_attr(list, G.pango_attr_background_new((uint16_t)((bg >> 24) * 257u), (uint16_t)((bg >> 16 & 255u) * 257u), (uint16_t)((bg >> 8 & 255u) * 257u)), st, ed);
      add_attr(list, G.pango_attr_background_alpha_new((uint16_t)((bg & 255u) * 257u)), st, ed);
    }
    if (sp->mask & KSPAN_BOLD) add_attr(list, G.pango_attr_weight_new(bold ? PANGO_WEIGHT_SEMIBOLD_K : PANGO_WEIGHT_NORMAL_K), st, ed);
    if (sp->mask & KSPAN_MONO) add_attr(list, G.pango_attr_family_new(mono ? MONO_FAMILY : SANS_FAMILY), st, ed);
  }
  if (has_sel) {
    uint32_t sbg = fade(KSEL_BG, al);
    if (sbg & 255u) {
      add_attr(list, G.pango_attr_background_new((uint16_t)((sbg >> 24) * 257u), (uint16_t)((sbg >> 16 & 255u) * 257u), (uint16_t)((sbg >> 8 & 255u) * 257u)), sel_lo, sel_hi);
      add_attr(list, G.pango_attr_background_alpha_new((uint16_t)((sbg & 255u) * 257u)), sel_lo, sel_hi);
    }
  }
  G.pango_layout_set_attributes(lay, list);
  G.pango_attr_list_unref(list);
}
static void measure(const Node *rich, const char *s, uint32_t n, float size, bool bold, bool mono, float maxw, float *w, float *h) {
  ensure_measure_cr();
  if (!g_meas_cr) {
    *w = ceilf((float)n * size * 0.55f);
    *h = ceilf(size * 1.35f);
    return;
  }
  bool has_nl = s && n && memchr(s, '\n', n) != NULL;
  void *lay = build_pango(g_meas_cr, s, n, size, bold, mono, maxw, maxw > 0 || has_nl, false, KTA_LEFT);
  if (rich) apply_spans(lay, rich, 1.f, false);
  int pw = 0, ph = 0;
  G.pango_layout_get_pixel_size(lay, &pw, &ph);
  G.g_object_unref(lay);
  *w = (float)pw;
  *h = (float)(ph > 0 ? ph : (int)ceilf(size * 1.35f));
}
void plat_measure(const char *s, uint32_t n, float size, bool bold, float maxw, float *w, float *h) {
  measure(NULL, s, n, size, bold, false, maxw, w, h);
}
void plat_measure_node(const Node *n, float maxw, float *w, float *h) {
  const KStyle *s = style_of(n);
  measure(n, n->text, n->len, font_of(s), (s->flags & S_BOLD) != 0, (s->flags & S_MONO) != 0, maxw, w, h);
}
uint32_t plat_text_hit(uint32_t id, float lx, float ly) {
  if (!id || id >= g_cap || !g_nodes[id].used) return 0;
  Node *n = &g_nodes[id];
  if (!n->text || !n->len) return 0;
  const KStyle *s = style_of(n);
  float ix, iy, iw, ih;
  core_inner(n, &ix, &iy, &iw, &ih);
  if (iw <= 0.f || ih <= 0.f) return lx <= 0.f ? 0 : n->len;
  if (ly < -6.f) return 0;
  if (ly > ih + 6.f) return n->len;
  ensure_measure_cr();
  if (g_meas_cr && G.pango_layout_xy_to_index) {
    void *lay = build_pango(g_meas_cr, n->text, n->len, font_of(s), (s->flags & S_BOLD) != 0, (s->flags & S_MONO) != 0, iw, !core_single(n), (s->flags & S_ELLIPSIS) != 0, text_align_of(n, s));
    apply_spans(lay, n, 1.f, false);
    int idx = 0, trailing = 0;
    float cy = fmaxf(0.f, fminf(ly, fmaxf(0.f, ih - 0.5f)));
    G.pango_layout_xy_to_index(lay, (int)lroundf(lx * PANGO_SCALE_K), (int)lroundf(cy * PANGO_SCALE_K), &idx, &trailing);
    G.g_object_unref(lay);
    uint32_t off = idx < 0 ? 0u : (uint32_t)idx;
    while (trailing-- > 0 && off < n->len) {
      off++;
      while (off < n->len && ((uint8_t)n->text[off] & 0xc0u) == 0x80u) off++;
    }
    return core_u8_snap(n->text, n->len, off);
  }
  float tw = 0.f, th = 0.f;
  plat_measure_node(n, 0.f, &tw, &th);
  if (lx <= 0.f || tw <= 0.f) return 0;
  if (lx >= tw) return n->len;
  return core_u8_snap(n->text, n->len, (uint32_t)lroundf((lx / tw) * (float)n->len));
}

static void set_rgba(void *cr, uint32_t c) {
  G.cairo_set_source_rgba(cr, (c >> 24) / 255.0, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0);
}
static void rounded_path(void *cr, double x, double y, double w, double h, double r) {
  G.cairo_new_path(cr);
  double m = fmin(w, h) * 0.5;
  if (r > m) r = m;
  if (r <= 0.0) {
    G.cairo_rectangle(cr, x, y, w, h);
    return;
  }
  G.cairo_new_sub_path(cr);
  G.cairo_arc(cr, x + w - r, y + r, r, -PI_K * 0.5, 0.0);
  G.cairo_arc(cr, x + w - r, y + h - r, r, 0.0, PI_K * 0.5);
  G.cairo_arc(cr, x + r, y + h - r, r, PI_K * 0.5, PI_K);
  G.cairo_arc(cr, x + r, y + r, r, PI_K, PI_K * 1.5);
  G.cairo_close_path(cr);
}
static void fill_box(void *cr, double x, double y, double w, double h, double rad, uint32_t bg, double bw, uint32_t line) {
  if (w <= 0 || h <= 0) return;
  if (bw > 0) { x += bw * 0.5; y += bw * 0.5; w -= bw; h -= bw; }
  if (w <= 0 || h <= 0) return;
  if (bg & 255) {
    rounded_path(cr, x, y, w, h, rad);
    set_rgba(cr, bg);
    G.cairo_fill(cr);
  }
  if (bw > 0 && (line & 255)) {
    rounded_path(cr, x, y, w, h, rad);
    set_rgba(cr, line);
    G.cairo_set_line_width(cr, bw);
    G.cairo_stroke(cr);
  }
}
static void pen_text(void *cr, uint32_t id, const float in[4], const char *s_ptr, uint32_t s_len, uint32_t fg, int align, float al) {
  Node *n = &g_nodes[id];
  const KStyle *s = style_of(n);
  float x = in[0], y = in[1], w = in[2], h = in[3];
  bool single = core_single(n);
  bool ellip = (s->flags & S_ELLIPSIS) != 0;
  void *lay = build_pango(cr, s_ptr, s_len, font_of(s), (s->flags & S_BOLD) != 0, (s->flags & S_MONO) != 0, w, !single, ellip, align);
  apply_spans(lay, n, al, true);
  int pw = 0, ph = 0;
  G.pango_layout_get_pixel_size(lay, &pw, &ph);
  float top = (n->kind == K_TEXT || is_multi_input(n)) ? 0.f : fmaxf(0.f, roundf((h - (float)ph) * 0.5f));
  G.cairo_save(cr);
  G.cairo_rectangle(cr, x, y, w, h);
  G.cairo_clip(cr);
  G.cairo_translate(cr, x, y + top);
  set_rgba(cr, fg);
  G.pango_cairo_show_layout(cr, lay);
  G.cairo_restore(cr);
  G.g_object_unref(lay);
}
// ---------- 自绘表面的画笔 ----------
#ifdef KUAW_WITH_EXT
static char g_surf_family[160];
static uint32_t g_surf_font_gen = 1;
void plat_surface_set_font(const char *family) {
  char next[160] = {0};
  if (family && family[0]) snprintf(next, sizeof next, "%s, %s", family, MONO_FAMILY);
  if (!strcmp(g_surf_family, next)) return;
  memcpy(g_surf_family, next, sizeof g_surf_family);
  g_surf_font_gen++;
}
static void *build_surf_pango(void *cr, const char *s, uint32_t n, float size, uint32_t flags) {
  void *lay = G.pango_cairo_create_layout(cr);
  void *d = G.pango_font_description_new();
  G.pango_font_description_set_family(d, g_surf_family[0] ? g_surf_family : MONO_FAMILY);
  G.pango_font_description_set_absolute_size(d, (double)size * PANGO_SCALE_K);
  G.pango_font_description_set_weight(d, (flags & SURF_BOLD) ? PANGO_WEIGHT_SEMIBOLD_K : PANGO_WEIGHT_NORMAL_K);
  if ((flags & SURF_ITALIC) && G.pango_font_description_set_style) G.pango_font_description_set_style(d, 2); // PANGO_STYLE_ITALIC
  G.pango_layout_set_font_description(lay, d);
  G.pango_font_description_free(d);
  G.pango_layout_set_text(lay, s ? s : "", (int)n);
  G.pango_layout_set_width(lay, -1);
  G.pango_layout_set_alignment(lay, PANGO_ALIGN_LEFT_K);
  return lay;
}
uint8_t *plat_clipboard_png(uint32_t *out_len) {
  if (out_len) *out_len = 0;
  pthread_mutex_lock(&g_clip_png_mu);
  if (g_mem_clip_png && g_mem_clip_png_len > 0) {
    uint32_t n = g_mem_clip_png_len;
    uint8_t *cp = (uint8_t *)malloc(n);
    if (cp) { memcpy(cp, g_mem_clip_png, n); if (out_len) *out_len = n; }
    pthread_mutex_unlock(&g_clip_png_mu);
    return cp;
  }
  pthread_mutex_unlock(&g_clip_png_mu);
  if (getenv("KUAW_HIDDEN")) return NULL;
  FILE *fp = popen("wl-paste --no-newline --type image/png 2>/dev/null || xclip -selection clipboard -t image/png -o 2>/dev/null", "r");
  if (!fp) return NULL;
  size_t cap = 16384, len = 0;
  uint8_t *buf = (uint8_t *)malloc(cap);
  while (buf && len < (64u << 20)) {
    if (len == cap) {
      size_t nc = cap * 2;
      uint8_t *nb = (uint8_t *)realloc(buf, nc);
      if (!nb) { free(buf); buf = NULL; break; }
      buf = nb;
      cap = nc;
    }
    size_t r = fread(buf + len, 1, cap - len, fp);
    if (!r) break;
    len += r;
  }
  pclose(fp);
  static const uint8_t magic[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
  if (!buf || len < 8 || memcmp(buf, magic, 8) != 0) {
    free(buf);
    return NULL;
  }
  if (out_len) *out_len = (uint32_t)len;
  return buf;
}
bool plat_clipboard_set_png(const uint8_t *png, uint32_t len) {
  pthread_mutex_lock(&g_clip_png_mu);
  free(g_mem_clip_png);
  g_mem_clip_png = NULL;
  g_mem_clip_png_len = 0;
  bool ok = true;
  if (png && len > 0) {
    g_mem_clip_png = (uint8_t *)malloc(len);
    if (g_mem_clip_png) {
      memcpy(g_mem_clip_png, png, len);
      g_mem_clip_png_len = len;
    } else ok = false;
  }
  pthread_mutex_unlock(&g_clip_png_mu);
  return ok;
}
void plat_surface_fill(void *g, float x, float y, float w, float h, uint32_t rgba) {
  if (!(rgba & 255)) return;
  G.cairo_new_path(g);
  G.cairo_rectangle(g, x, y, w, h);
  set_rgba(g, rgba);
  G.cairo_fill(g);
}
void plat_surface_cell(float size, float *w, float *h) {
  int pw = 0, ph = 0;
  ensure_measure_cr();
  void *lay = build_surf_pango(g_meas_cr, "MMMMMMMMMM", 10, size, 0);
  G.pango_layout_get_pixel_size(lay, &pw, &ph); // Pango 把每个字的宽度取整到像素，所以十个字正好是十倍，整段排也对得齐
  G.g_object_unref(lay);
  *w = (float)pw / 10.f;
  *h = (float)ph;
}
static float surf_base(float size) { // 等宽字体自己的基线，同一字号只量一次
  static float at, base;
  static uint32_t gen;
  if (at != size || gen != g_surf_font_gen) {
    ensure_measure_cr();
    void *lay = build_surf_pango(g_meas_cr, "M", 1, size, 0);
    base = (float)G.pango_layout_get_baseline(lay) / PANGO_SCALE_K;
    G.g_object_unref(lay);
    at = size;
    gen = g_surf_font_gen;
  }
  return base;
}
// base：这一行的基线。后备字体（中文、emoji）的上沿和主字体不一样高，按顶边对齐的话中文会比英文低几像素，还会被下一行的底色切掉一截
static float surf_draw(void *cr, float x, float base, const char *s, uint32_t n, float size, uint32_t flags, uint32_t rgba) {
  int pw = 0, ph = 0;
  void *lay = build_surf_pango(cr, s, n, size, flags);
  G.pango_layout_get_pixel_size(lay, &pw, &ph);
  G.cairo_move_to(cr, x, base - (float)G.pango_layout_get_baseline(lay) / PANGO_SCALE_K);
  set_rgba(cr, rgba);
  G.pango_cairo_show_layout(cr, lay);
  G.g_object_unref(lay);
  return (float)pw;
}
void plat_surface_text(void *g, float x, float y, const char *s, uint32_t n, float cell_w, float size, uint32_t flags, uint32_t rgba) {
  float col = 0, right = x, base = y + roundf(surf_base(size));
  for (uint32_t i = 0; i < n;) {
    uint32_t from = i, cols = 1;
    if (cell_w <= 0) i = n;
    else if ((uint8_t)s[i] < 0x80) {
      while (i < n && (uint8_t)s[i] < 0x80) i++;
      cols = i - from;
    } else { // 可能来自后备字体，宽度说不准，逐个钉在自己的格子里
      for (i++; i < n && ((uint8_t)s[i] & 0xC0) == 0x80;) i++;
    }
    float w = surf_draw(g, x + col * cell_w, base, s + from, i - from, size, flags, rgba);
    if (cell_w <= 0) right = x + w;
    col += (float)cols;
  }
  if (cell_w > 0) right = x + col * cell_w;
  if (flags & SURF_UNDERLINE) plat_surface_fill(g, x, y + size * 1.15f, right - x, 1, rgba);
  if (flags & SURF_STRIKE) plat_surface_fill(g, x, y + size * .75f, right - x, 1, rgba);
}
void plat_surface_blit(void *g, float x, float y, float w, float h, const uint32_t *argb_premul, uint32_t px_w, uint32_t px_h, uint32_t stride_px, float alpha) {
  if (!g || !argb_premul || !px_w || !px_h || px_w > 16384u || px_h > 16384u || stride_px > 65536u || w <= 0.f || h <= 0.f || alpha <= 0.f) return;
  if (!G.cairo_image_surface_create || !G.cairo_image_surface_get_data || !G.cairo_image_surface_get_stride) return;
  void *surf = G.cairo_image_surface_create(CAIRO_FORMAT_ARGB32_K, (int)px_w, (int)px_h);
  if (!surf) return;
  if (G.cairo_surface_flush) G.cairo_surface_flush(surf);
  uint8_t *dst = G.cairo_image_surface_get_data(surf);
  int dst_stride = G.cairo_image_surface_get_stride(surf);
  uint32_t src_row_px = stride_px >= px_w ? stride_px : px_w;
  if (dst && dst_stride >= (int)(px_w * 4u)) {
    for (uint32_t row = 0; row < px_h; row++) {
      memcpy(dst + (size_t)row * (size_t)dst_stride, argb_premul + (size_t)row * (size_t)src_row_px, (size_t)px_w * 4u);
    }
    if (G.cairo_surface_mark_dirty) G.cairo_surface_mark_dirty(surf);
    G.cairo_save(g);
    G.cairo_rectangle(g, x, y, w, h);
    G.cairo_clip(g);
    G.cairo_translate(g, x, y);
    if (G.cairo_scale) G.cairo_scale(g, (double)w / (double)px_w, (double)h / (double)px_h);
    G.cairo_set_source_surface(g, surf, 0.0, 0.0);
    if (alpha < 1.f && G.cairo_paint_with_alpha) G.cairo_paint_with_alpha(g, alpha);
    else G.cairo_paint(g);
    G.cairo_restore(g);
  }
  G.cairo_surface_destroy(surf);
}
#endif

static void pen_box(void *cr, const KBox *b) { fill_box(cr, b->x, b->y, b->w, b->h, b->rad, b->bg, b->bw, b->line); }
static void set_path(void *cr, const SvgCmd *cmd, uint32_t n, float ox, float oy, float k) {
  G.cairo_new_path(cr);
  for (uint32_t i = 0; i < n; i++) {
    const SvgCmd *m = &cmd[i];
    float p[6];
    for (int j = 0; j < 6; j++) p[j] = (j & 1 ? oy : ox) + m->p[j] * k;
    if (m->op == SVG_M) G.cairo_move_to(cr, p[4], p[5]);
    else if (m->op == SVG_L) G.cairo_line_to(cr, p[4], p[5]);
    else if (m->op == SVG_C) G.cairo_curve_to(cr, p[0], p[1], p[2], p[3], p[4], p[5]);
    else if (m->op == SVG_Z) G.cairo_close_path(cr);
  }
}
static void pen_path(void *cr, const SvgCmd *cmd, uint32_t n, uint32_t rgba) {
  set_path(cr, cmd, n, 0, 0, 1);
  set_rgba(cr, rgba);
  G.cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD_K);
  G.cairo_fill(cr);
  G.cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING_K);
}
static void pen_svg(void *cr, uint32_t id, float ox, float oy, float k, float lw, uint32_t rgba) {
  const Svg *sv = g_nodes[id].svg;
  G.cairo_save(cr);
  set_rgba(cr, rgba);
  if (sv->mode & SVG_FILL) {
    set_path(cr, sv->cmds, sv->ncmd, ox, oy, k);
    G.cairo_set_fill_rule(cr, (sv->mode & SVG_EVENODD) ? CAIRO_FILL_RULE_EVEN_ODD_K : CAIRO_FILL_RULE_WINDING_K);
    G.cairo_fill(cr);
  }
  if (sv->mode & SVG_STROKE) {
    set_path(cr, sv->cmds, sv->ncmd, ox, oy, k);
    G.cairo_set_line_width(cr, lw);
    G.cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND_K);
    G.cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND_K);
    G.cairo_stroke(cr);
  }
  G.cairo_restore(cr);
}
typedef struct {
  void *loader, *pix;
  int w, h;
  uint32_t rev;
} LinuxImgCache;
static LinuxImgCache *linux_decode_image(Node *n) {
  Img *im = n->img;
  if (!im || !im->data || !im->size || !G.gdk_pixbuf_loader_new || !G.gdk_pixbuf_loader_write ||
      !G.gdk_pixbuf_loader_close || !G.gdk_pixbuf_loader_get_pixbuf || !G.gdk_pixbuf_get_width ||
      !G.gdk_pixbuf_get_height || !G.gdk_cairo_set_source_pixbuf || !G.cairo_scale || !G.cairo_paint) return NULL;
  LinuxImgCache *c = (LinuxImgCache *)n->view;
  if (c && c->rev == im->rev) return c->pix ? c : NULL;
  if (!c) n->view = c = calloc(1, sizeof *c);
  if (c->loader) { G.g_object_unref(c->loader); c->loader = c->pix = NULL; }
  c->rev = im->rev;
  c->w = c->h = 0;
  void *ld = G.gdk_pixbuf_loader_new();
  if (!ld) return NULL;
  void *err1 = NULL, *err2 = NULL;
  int w_ok = G.gdk_pixbuf_loader_write(ld, im->data, im->size, &err1);
  int c_ok = G.gdk_pixbuf_loader_close(ld, &err2);
  if (err1) G.g_free(err1);
  if (err2) G.g_free(err2);
  void *px = (w_ok && c_ok) ? G.gdk_pixbuf_loader_get_pixbuf(ld) : NULL;
  if (!px) { G.g_object_unref(ld); return NULL; }
  c->loader = ld;
  c->pix = px;
  c->w = G.gdk_pixbuf_get_width(px);
  c->h = G.gdk_pixbuf_get_height(px);
  return (c->w > 0 && c->h > 0) ? c : NULL;
}
static void pen_image(void *cr, uint32_t id, const float in[4], float rad, float al) {
  Node *n = &g_nodes[id];
  LinuxImgCache *c = linux_decode_image(n);
  if (!c || !c->pix) return;
  float dst[4];
  core_image_fit_rect(n->img->fit, in[2], in[3], (float)c->w, (float)c->h, dst);
  if (dst[2] <= 0.f || dst[3] <= 0.f) return;
  G.cairo_save(cr);
  if (rad > 0.f || n->img->fit == IMG_FIT_COVER) {
    rounded_path(cr, in[0], in[1], in[2], in[3], rad);
    G.cairo_clip(cr);
  }
  G.cairo_translate(cr, in[0] + dst[0], in[1] + dst[1]);
  G.cairo_scale(cr, (double)dst[2] / (double)c->w, (double)dst[3] / (double)c->h);
  G.gdk_cairo_set_source_pixbuf(cr, c->pix, 0.0, 0.0);
  if (al < 1.f && G.cairo_paint_with_alpha) G.cairo_paint_with_alpha(cr, al);
  else G.cairo_paint(cr);
  G.cairo_restore(cr);
}
static void pen_clip(void *cr, const float r[4], float scroll, bool scroller) {
  (void)scroller;
  G.cairo_save(cr);
  G.cairo_rectangle(cr, r[0], r[1], r[2], r[3]);
  G.cairo_clip(cr);
  if (scroll != 0.f) G.cairo_translate(cr, 0, -scroll);
}
static void pen_xform(void *cr, const float m[5], float rot) {
  G.cairo_save(cr);
  G.cairo_translate(cr, m[0] + m[2], m[1] + m[3]);
  if (G.cairo_scale) G.cairo_scale(cr, m[4], m[4]);
  if (rot != 0.f && G.cairo_rotate) G.cairo_rotate(cr, rot);
  G.cairo_translate(cr, -m[0], -m[1]);
}
static void pen_pop(void *cr) { G.cairo_restore(cr); }
static void pen_unxform(void *cr, float rot) { (void)rot; G.cairo_restore(cr); }
static void paint(void *cr, float x, float y, float w, float h) { // 要画的范围，布局坐标
  static const KPaintOps ops = {pen_box, pen_text, pen_svg, pen_image, pen_path, pen_clip, pen_pop, pen_xform, pen_unxform, false};
  core_paint(&ops, cr, (const float[4]){x, y, x + w, y + h}, g_field);
}
static bool ensure_back_cr(int width, int height) {
  float sc = (g_scale > 1.f && G.cairo_surface_set_device_scale) ? g_scale : 1.f;
  int pw = (int)lroundf((float)width * sc), ph = (int)lroundf((float)height * sc);
  if (g_back_cr && g_back_w == pw && g_back_h == ph && g_back_sc == sc) return false;
  if (g_back_cr && G.cairo_destroy) G.cairo_destroy(g_back_cr);
  if (g_back_surf && G.cairo_surface_destroy) G.cairo_surface_destroy(g_back_surf);
  g_back_surf = G.cairo_image_surface_create(CAIRO_FORMAT_ARGB32_K, pw, ph);
  if (sc != 1.f && G.cairo_surface_set_device_scale) G.cairo_surface_set_device_scale(g_back_surf, sc, sc);
  g_back_cr = G.cairo_create(g_back_surf);
  g_back_w = pw;
  g_back_h = ph;
  g_back_sc = sc;
  return true;
}
static void on_draw(void *area, void *cr, int width, int height, void *ud) {
  (void)area;
  IN_WIN(core_win());
  if (!here(ud) || !g_cap || width <= 0 || height <= 0) return;
  uint64_t t = kuaw_now();
  KDamage dmg;
  bool has_dmg = core_take_damage((float)width, (float)height, &dmg);
  uint32_t bg = core_page_bg();
  if (G.cairo_set_source_surface && G.cairo_paint) {
    bool fresh = ensure_back_cr(width, height);
    if (fresh || (has_dmg && dmg.full)) {
      G.cairo_save(g_back_cr);
      fill_box(g_back_cr, 0, 0, width, height, 0, bg, 0, 0);
      paint(g_back_cr, 0.f, 0.f, (float)width, (float)height);
      G.cairo_restore(g_back_cr);
    } else if (has_dmg) {
      for (uint32_t i = 0; i < dmg.count; i++) {
        float rx = dmg.rects[i][0], ry = dmg.rects[i][1], rw = dmg.rects[i][2], rh = dmg.rects[i][3];
        G.cairo_save(g_back_cr);
        G.cairo_rectangle(g_back_cr, rx, ry, rw, rh);
        G.cairo_clip(g_back_cr);
        fill_box(g_back_cr, rx, ry, rw, rh, 0, bg, 0, 0);
        paint(g_back_cr, rx, ry, rw, rh);
        G.cairo_restore(g_back_cr);
      }
    }
    G.cairo_save(cr);
    G.cairo_set_source_surface(cr, g_back_surf, 0.0, 0.0);
    G.cairo_paint(cr);
    G.cairo_restore(cr);
  } else {
    fill_box(cr, 0, 0, width, height, 0, bg, 0, 0);
    paint(cr, 0.f, 0.f, (float)width, (float)height);
  }
  g_fi.draw_ms = (double)(kuaw_now() - t) / 1e6;
  g_draws++;
}

// ---------- 三态共享原生输入框与 Wayland IME 预编辑 ----------
bool plat_edit_composing(void) { return g_im_composing; }
void plat_edit_end_composition(bool commit) {
  (void)commit;
  g_im_composing = false;
}
char *plat_edit_get(uint32_t *n) {
  if (!g_active_ed) { if (n) *n = 0; return strdup(""); }
  if (g_active_ed == g_ed_multi) {
    GtkTextIterBuf s0, s1;
    G.gtk_text_buffer_get_start_iter(g_ed_buf, &s0);
    G.gtk_text_buffer_get_end_iter(g_ed_buf, &s1);
    char *raw = G.gtk_text_buffer_get_text(g_ed_buf, &s0, &s1, 0);
    char *dup = strdup(raw ? raw : "");
    if (raw) G.g_free(raw);
    if (n) *n = (uint32_t)strlen(dup);
    return dup;
  }
  const char *s = G.gtk_editable_get_text(g_active_ed);
  char *dup = strdup(s ? s : "");
  if (n) *n = (uint32_t)strlen(dup);
  return dup;
}
void plat_edit_set(const char *s, uint32_t n) {
  if (!g_active_ed) return;
  g_im_composing = false;
  char *tmp = malloc(n + 1);
  if (n && s) memcpy(tmp, s, n);
  tmp[n] = 0;
  if (g_active_ed == g_ed_multi) G.gtk_text_buffer_set_text(g_ed_buf, tmp, (int)n);
  else G.gtk_editable_set_text(g_active_ed, tmp);
  free(tmp);
}
// GTK4 的输入控件只认 CSS。不按节点的样式设一遍，它就用系统主题的黑字和默认字号：深色主题的应用里，正在打的字几乎看不见
static const char *edit_class(uint32_t win, char buf[24]) { // 样式表是整个程序共用的，每个窗口得有自己的类名，不然两个窗口里的输入框会互相改颜色和字号
  if (win) snprintf(buf, 24, "kuaw-ed%u", win);
  else snprintf(buf, 24, "kuaw-ed");
  return buf;
}
static void edit_style(const KStyle *s) {
  static void *provs[KWIN_MAX]; // 窗口关了也留着，编号会被下一个窗口接着用
  char css[sizeof lw()->css], cls[24];
  if (!G.gdk_display_get_default || !G.gtk_css_provider_new || !G.gtk_css_provider_load_from_data || !G.gtk_style_context_add_provider_for_display || !G.gtk_widget_add_css_class) return;
  uint32_t c = s->fg, h = hint_color_of(s), at = core_win();
  edit_class(at, cls);
  snprintf(css, sizeof css,
           ".%s,.%s text{font:%s %dpx %s;color:#%08x;caret-color:#%08x;background:none;min-height:0;padding:0;}"
           ".%s placeholder{color:#%08x;opacity:1;}",
           cls, cls, (s->flags & S_BOLD) ? "600" : "400", (int)font_of(s), (s->flags & S_MONO) ? MONO_FAMILY : SANS_FAMILY, c, c, cls, h);
  if (!strcmp(css, lw()->css)) return;
  if (!lw()->css[0]) {
    void *eds[3] = {g_ed_single, g_ed_pass, g_ed_multi};
    for (int k = 0; k < 3; k++) G.gtk_widget_add_css_class(eds[k], cls);
  }
  memcpy(lw()->css, css, sizeof css);
  if (!provs[at]) {
    provs[at] = G.gtk_css_provider_new();
    G.gtk_style_context_add_provider_for_display(G.gdk_display_get_default(), provs[at], GTK_STYLE_PROVIDER_PRIORITY_APPLICATION_K);
  }
  G.gtk_css_provider_load_from_data(provs[at], css, -1);
}
bool plat_edit_show(uint32_t id, const float box[4], const float clip[4], bool restyle) {
  (void)restyle;
  if (!g_fixed) return false;
  float x0 = fmaxf(0.f, fmaxf(box[0], clip[0])), y0 = fmaxf(0.f, fmaxf(box[1], clip[1]));
  float x1 = fminf((float)g_win_w, fminf(box[0] + box[2], clip[0] + clip[2]));
  float y1 = fminf((float)g_win_h, fminf(box[1] + box[3], clip[1] + clip[3]));
  if (x1 <= x0 || y1 <= y0) return false;
  Node *n = &g_nodes[id];
  void *want = is_pass_input(n) ? g_ed_pass : is_multi_input(n) ? g_ed_multi : g_ed_single;
  if (want != g_active_ed) {
    if (g_active_ed) G.gtk_widget_set_visible(g_active_ed, 0);
    g_active_ed = want;
  }
  edit_style(style_of(n));
  if (g_active_ed != g_ed_multi) G.gtk_text_set_placeholder_text(g_active_ed, n->hlen ? n->hint : "");
  float ix, iy, iw, ih;
  core_inner(n, &ix, &iy, &iw, &ih);
  float dy = box[1] - n->y;
  G.gtk_widget_set_size_request(g_active_ed, (int)ceilf(fmaxf(8.f, iw)), (int)ceilf(fmaxf(14.f, ih)));
  G.gtk_fixed_move(g_fixed, g_active_ed, ix, iy + dy);
  if (!G.gtk_widget_get_visible(g_active_ed)) {
    if (G.gtk_accessible_update_property) { // 读屏念的名字。三个输入框控件轮流给所有输入框用，每次都要换
      char *label = n->alen ? strndup(n->aria, n->alen) : strndup(n->hlen ? n->hint : "", n->hlen);
      G.gtk_accessible_update_property(g_active_ed, GTK_ACCESSIBLE_PROPERTY_LABEL_K, label, -1);
      free(label);
    }
    G.gtk_widget_set_visible(g_active_ed, 1);
    G.gtk_widget_grab_focus(g_active_ed);
  }
  return true;
}
void plat_edit_hide(void) {
  if (g_field) { // 只是遮一下：挪到窗口外面。设成不可见会丢焦点，动画途中敲的字就没了
    if (g_active_ed) G.gtk_fixed_move(g_fixed, g_active_ed, -32000, -32000);
    return;
  }
  g_im_composing = false;
  if (g_active_ed) G.gtk_widget_set_visible(g_active_ed, 0);
}
void plat_destroy(uint32_t id) {
  LinuxImgCache *c = (LinuxImgCache *)g_nodes[id].view;
  if (!c) return;
  if (c->loader && G.g_object_unref) G.g_object_unref(c->loader);
  free(c);
  g_nodes[id].view = NULL;
}
void plat_damage(uint32_t id) {
  KWin *was = core_goto(id);
  if (g_area) G.gtk_widget_queue_draw(g_area);
  g_kw = was;
}

static int on_frame_tick(void *w, void *clock, void *ud);
static int on_backup_tick(void *ud);
static void lx_clock(void) { // 有动画或惯性滑行才开帧时钟，停下来就关，平时一次都不唤醒
  if (g_tick_id || !g_area || !(core_animating() || core_flinging())) return;
  g_tick_win = core_win(); // 挂在最后收到事件的窗口上：它多半开着。主窗口可能最小化了，那样时钟不走
  g_tick_id = G.gtk_widget_add_tick_callback(g_area, on_frame_tick, NULL, NULL);
  if (!g_tick_backup && G.g_timeout_add) g_tick_backup = G.g_timeout_add(100, on_backup_tick, NULL) != 0;
}
// 让内容区变成 w×h。GNOME 上标题栏是 GTK 自己画的、算在窗口高度里，直接拿内容尺寸当窗口尺寸会矮一截，所以先让 GTK 量一遍带标题栏要多大
static void lx_win_size(int w, int h) {
  int ww = w, wh = h;
  G.gtk_widget_set_size_request(g_sizer, w, h);
  G.gtk_widget_measure(g_win, 0, -1, NULL, &ww, NULL, NULL);
  G.gtk_widget_measure(g_win, 1, ww, NULL, &wh, NULL, NULL);
  G.gtk_window_set_default_size(g_win, ww, wh);
  G.gtk_widget_set_size_request(g_sizer, g_min_w, g_min_h); // 只留最小尺寸，否则窗口再也缩不回来
}
static void ax_changed(void);
static void lx_redraw(void) { // 哪个窗口有要重画的地方就排哪个。鼠标在一个窗口里动，可能要重画另一个：清掉那边选中的文字、取消那边的悬停
  lx_clock();
  IN_WIN(core_win());
  EACH_WIN(i) {
    KDamage peek;
    if (g_area && core_peek_damage((float)g_win_w, (float)g_win_h, &peek)) G.gtk_widget_queue_draw(g_area);
  }
  ax_changed();
}
static void lx_relayout(void) {
  lx_clock();
  uint64_t t = kuaw_now();
  g_measured = 0;
  g_fi.laid = false;
  IN_WIN(core_win());
  EACH_WIN(i) {
    if (!g_area) continue;
    int sc = G.gtk_widget_get_scale_factor(g_area);
    if (sc > 0 && (float)sc != g_scale) {
      g_scale = (float)sc;
      core_scale(g_scale);
    }
    int w = G.gtk_widget_get_width(g_sizer), h = G.gtk_widget_get_height(g_sizer);
    if (w > 0) g_win_w = w;
    if (h > 0) g_win_h = h;
    G.gtk_widget_set_size_request(g_area, g_win_w, g_win_h);
    bool laid = core_layout((float)g_win_w, (float)g_win_h);
    field_sync();
    if (laid) {
      g_fi.laid = true;
      G.gtk_widget_queue_draw(g_area);
    } else lx_redraw();
  }
  g_fi.measured = g_measured;
  g_fi.layout_ms = (double)(kuaw_now() - t) / 1e6;
  ax_changed();
}

void plat_frame(void) { lx_relayout(); }

// ---------- 帧队列与 --child 双管道 IPC ----------
typedef struct Q {
  struct Q *next;
  size_t n;
  uint8_t b[];
} Q;
static Q *qh, **qt = &qh;
static pthread_mutex_t q_mu = PTHREAD_MUTEX_INITIALIZER;
static bool q_scheduled;
static pid_t g_child_pid;
static int g_evfd = -1, g_frfd = -1, g_child_gone;

static int drain_idle(void *ud) {
  (void)ud;
  bool any = false;
  for (;;) {
    pthread_mutex_lock(&q_mu);
    Q *q = qh;
    if (q && !(qh = q->next)) qt = &qh;
    if (!q) q_scheduled = false;
    pthread_mutex_unlock(&q_mu);
    if (!q) break;
    FrameInfo f;
    memset(&f, 0, sizeof f);
    uint64_t t = kuaw_now();
    const char *e = core_apply(q->b, q->n, &f);
    f.decode_ms = (double)(kuaw_now() - t) / 1e6;
    g_fi = f;
    g_frames++;
    if (e) {
      fprintf(stderr, "拒收一帧: %s\n", e);
      g_rejects++;
    }
    free(q);
    any = true;
  }
  if (any) lx_relayout();
  if (g_child_gone) g_quit = true;
  return 0; // G_SOURCE_REMOVE
}

void host_submit(const uint8_t *b, size_t n) {
  Q *q = malloc(sizeof *q + n);
  q->next = NULL;
  q->n = n;
  if (n) memcpy(q->b, b, n);
  pthread_mutex_lock(&q_mu);
  *qt = q;
  qt = &q->next;
  bool need = !q_scheduled && g_gtk_loaded && G.g_idle_add != NULL;
  if (need) q_scheduled = true;
  pthread_mutex_unlock(&q_mu);
  if (need) G.g_idle_add(drain_idle, NULL);
}

void host_emit(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  if (g_evfd >= 0) {
    uint32_t h[4] = {kind, node, seq, n};
    ssize_t w1 = write(g_evfd, h, 16);
    ssize_t w2 = n ? write(g_evfd, s, n) : 0;
    (void)w1; (void)w2;
    return;
  }
#if defined(KUAW_BUNDLE) || defined(KUAW_LINUX_NO_MAIN)
  js_event(kind, node, seq, s, n);
#else
  (void)kind; (void)node; (void)seq; (void)s; (void)n;
#endif
}

static bool read_all_fd(int fd, void *p, size_t n) {
  for (ssize_t r; n; p = (char *)p + r, n -= (size_t)r)
    if ((r = read(fd, p, n)) <= 0) return false;
  return true;
}
static void *child_frames(void *ud) {
  (void)ud;
  uint32_t n;
  while (read_all_fd(g_frfd, &n, 4)) {
    if (n > MAX_FRAME) break;
    uint8_t *b = malloc((size_t)n + 1);
    bool ok = read_all_fd(g_frfd, b, n);
    if (ok) host_submit(b, n);
    free(b);
    if (!ok) break;
  }
  g_child_gone = 1;
  if (g_gtk_loaded && G.g_idle_add) G.g_idle_add(drain_idle, NULL);
  return NULL;
}
static bool spawn_child_linux(char **argv) {
  int e[2], w[2];
  if (pipe(e) || pipe(w)) return false;
  int hi[2] = {fcntl(e[0], F_DUPFD, 50), fcntl(w[1], F_DUPFD, 50)};
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, hi[0], 0);
  posix_spawn_file_actions_adddup2(&fa, 2, 1);
  posix_spawn_file_actions_adddup2(&fa, 2, 2);
  posix_spawn_file_actions_adddup2(&fa, hi[1], 3);
  int r = posix_spawnp(&g_child_pid, argv[0], &fa, NULL, argv, lx_environ());
  posix_spawn_file_actions_destroy(&fa);
  if (r) {
    fprintf(stderr, "启动子进程失败: %s: %s\n", argv[0], strerror(r));
    return false;
  }
  close(e[0]); close(w[1]); close(hi[0]); close(hi[1]);
  g_evfd = e[1];
  g_frfd = w[0];
  pthread_t t;
  pthread_create(&t, NULL, child_frames, NULL);
  pthread_detach(t);
  return true;
}

// ---------- 原生桌面能力（剪贴板 / GtkPopoverMenu / xdg-desktop-portal GtkFileDialog）----------
typedef struct { uint32_t req_id, mode; void *pop; char id[128]; } AsyncCmd;

static void on_clip_read(void *clip, void *res, void *ud) {
  uint32_t req_id = (uint32_t)(uintptr_t)ud;
  void *err = NULL;
  char *txt = G.gdk_clipboard_read_text_finish(clip, res, &err);
  const char *u = txt ? txt : (g_mem_clip ? g_mem_clip : "");
  uint32_t ul = (uint32_t)strlen(u);
  host_emit(EV_REPLY, req_id, ul > 0, u, ul);
  if (txt) G.g_free(txt);
}
static void on_menu_pick(void *act, void *param, void *ud) {
  (void)act; (void)param;
  AsyncCmd *c = (AsyncCmd *)ud;
  AsyncCmd *root = (AsyncCmd *)c->pop;
  if (!root || !root->req_id) return;
  host_emit(EV_REPLY, root->req_id, 1, c->id, (uint32_t)strlen(c->id));
  root->req_id = 0;
}
static void on_menu_closed(void *pop, void *ud) {
  AsyncCmd *root = (AsyncCmd *)ud;
  KWin *k = core_win_at(root->mode); // mode 里存的是窗口编号
  LxWin *m = k && k->plat ? (LxWin *)k->plat : &g_main_lw;
  if (m->menu == root) m->menu = m->menu_pop = NULL;
  if (root->req_id) host_emit(EV_REPLY, root->req_id, 0, "", 0);
  G.gtk_widget_unparent(pop);
  free(root);
}
static void on_portal_done(void *dlg, void *res, void *ud) {
  AsyncCmd *c = (AsyncCmd *)ud;
  void *err = NULL;
  if (c->mode == 1) { // open multiple
    void *list = G.gtk_file_dialog_open_multiple_finish(dlg, res, &err);
    if (list) {
      unsigned int cnt = G.g_list_model_get_n_items(list);
      size_t cap = 512, len = 0;
      char *joined = malloc(cap);
      joined[0] = 0;
      for (unsigned int i = 0; i < cnt; i++) {
        void *gf = G.g_list_model_get_item(list, i);
        char *p = gf ? G.g_file_get_path(gf) : NULL;
        if (p) {
          size_t pl = strlen(p);
          while (len + pl + 2 > cap) joined = realloc(joined, cap *= 2);
          if (len) joined[len++] = '\n';
          memcpy(joined + len, p, pl);
          len += pl;
          joined[len] = 0;
          G.g_free(p);
        }
        if (gf) G.g_object_unref(gf);
      }
      G.g_object_unref(list);
      host_emit(EV_REPLY, c->req_id, len > 0, joined, (uint32_t)len);
      free(joined);
      G.g_object_unref(dlg);
      free(c);
      return;
    }
  } else {
    void *gf = c->mode == 2 ? G.gtk_file_dialog_select_folder_finish(dlg, res, &err)
             : c->mode == 3 ? G.gtk_file_dialog_save_finish(dlg, res, &err)
                            : G.gtk_file_dialog_open_finish(dlg, res, &err);
    if (gf) {
      char *p = G.g_file_get_path(gf);
      const char *u = p ? p : "";
      host_emit(EV_REPLY, c->req_id, u[0] != 0, u, (uint32_t)strlen(u));
      if (p) G.g_free(p);
      G.g_object_unref(gf);
      G.g_object_unref(dlg);
      free(c);
      return;
    }
  }
  host_emit(EV_REPLY, c->req_id, 0, "", 0);
  G.g_object_unref(dlg);
  free(c);
}
static void on_legacy_portal_resp(void *dlg, int resp, void *ud) {
  AsyncCmd *c = (AsyncCmd *)ud;
  if (resp == GTK_RESPONSE_ACCEPT_K && G.gtk_file_chooser_get_file) {
    void *gf = G.gtk_file_chooser_get_file(dlg);
    char *p = gf ? G.g_file_get_path(gf) : NULL;
    const char *u = p ? p : "";
    host_emit(EV_REPLY, c->req_id, u[0] != 0, u, (uint32_t)strlen(u));
    if (p) G.g_free(p);
    if (gf) G.g_object_unref(gf);
  } else {
    host_emit(EV_REPLY, c->req_id, 0, "", 0);
  }
  G.g_object_unref(dlg);
  free(c);
}

#include "tray.h"
#include "hotkey.h"
#include "atspi.h"
typedef struct { uint32_t req, cmd, a, b, len, win; char s[]; } MainCmd; // win：给哪个窗口的。排队期间当前窗口可能已经换了
static int exec_cmd_idle(void *ud) {
  MainCmd *mc = (MainCmd *)ud;
  IN_WIN(mc->win);
  if (core_win() != mc->win && (mc->cmd == CMD_TITLE || mc->cmd == CMD_WINDOW)) { // 排队期间窗口关了：不能改到别的窗口头上
    host_emit(EV_REPLY, mc->req, 0, "", 0);
    free(mc);
    return 0;
  }
  if (mc->cmd == CMD_TITLE) {
    if (g_win) G.gtk_window_set_title(g_win, mc->s);
    host_emit(EV_REPLY, mc->req, 1, "", 0);
  } else if (mc->cmd == CMD_CLIP_SET) {
#ifdef KUAW_WITH_EXT
    pthread_mutex_lock(&g_clip_png_mu);
    free(g_mem_clip_png);
    g_mem_clip_png = NULL;
    g_mem_clip_png_len = 0;
    pthread_mutex_unlock(&g_clip_png_mu);
#endif
    free(g_mem_clip);
    g_mem_clip = strdup(mc->s);
    void *clip = g_win ? G.gtk_widget_get_clipboard(g_win) : NULL;
    if (clip) G.gdk_clipboard_set_text(clip, mc->s);
    if (mc->req) host_emit(EV_REPLY, mc->req, 1, "", 0);
  } else if (mc->cmd == CMD_CLIP_GET) {
    void *clip = g_win ? G.gtk_widget_get_clipboard(g_win) : NULL;
    if (clip) G.gdk_clipboard_read_text_async(clip, NULL, on_clip_read, (void *)(uintptr_t)mc->req);
    else {
      const char *u = g_mem_clip ? g_mem_clip : "";
      host_emit(EV_REPLY, mc->req, u[0] != 0, u, (uint32_t)strlen(u));
    }
  } else if (mc->cmd == CMD_MENU && g_area) {
    void *grp = G.g_simple_action_group_new();
    void *top = G.g_menu_new(), *sec = G.g_menu_new();
    AsyncCmd *slots = calloc(65, sizeof(AsyncCmd));
    slots[0].req_id = mc->req;
    slots[0].mode = core_win();
    int idx = 1;
    const char *p = mc->s, *end = mc->s + mc->len;
    while (p < end && idx < 64) {
      const char *nl = memchr(p, '\n', (size_t)(end - p));
      const char *le = nl ? nl : end;
      const char *t1 = memchr(p, '\t', (size_t)(le - p));
      const char *t2 = t1 ? memchr(t1 + 1, '\t', (size_t)(le - (t1 + 1))) : NULL;
      if (t1 && t2) {
        int fl = atoi(t1 + 1);
        if (fl & MENU_SEP) {
          G.g_menu_append_section(top, NULL, sec);
          G.g_object_unref(sec);
          sec = G.g_menu_new();
        } else {
          const char *t3 = memchr(t2 + 1, '\t', (size_t)(le - (t2 + 1)));
          size_t il = (size_t)(t1 - p), ll = (size_t)((t3 ? t3 : le) - (t2 + 1));
          if (il >= sizeof slots[idx].id) il = sizeof slots[idx].id - 1;
          memcpy(slots[idx].id, p, il);
          slots[idx].req_id = mc->req;
          slots[idx].pop = &slots[0];
          char aname[16], full[24], label[256];
          snprintf(aname, sizeof aname, "m%d", idx);
          snprintf(full, sizeof full, "km.%s", aname);
          snprintf(label, sizeof label, "%s%.*s", (fl & MENU_CHECKED) ? "✓ " : "", (int)ll, t2 + 1);
          void *act = G.g_simple_action_new(aname, NULL);
          G.g_simple_action_set_enabled(act, !(fl & MENU_DISABLED));
          G.g_signal_connect_data(act, "activate", (GCallback)on_menu_pick, &slots[idx], NULL, 0);
          G.g_action_map_add_action(grp, act);
          G.g_object_unref(act);
          G.g_menu_append(sec, label, full);
          idx++;
        }
      }
      p = nl ? nl + 1 : end;
    }
    G.g_menu_append_section(top, NULL, sec);
    G.g_object_unref(sec);
    G.gtk_widget_insert_action_group(g_area, "km", grp);
    G.g_object_unref(grp);
    void *pop = G.gtk_popover_menu_new_from_model(top);
    G.g_object_unref(top);
    G.gtk_widget_set_parent(pop, g_area);
    G.gtk_popover_set_has_arrow(pop, 0);
    float fx = 16.f, fy = 16.f;
    if (mc->a != 0xffffffffu) memcpy(&fx, &mc->a, 4);
    if (mc->b != 0xffffffffu) memcpy(&fy, &mc->b, 4);
    GdkRect rc = {(int)lroundf(fx), (int)lroundf(fy), 1, 1};
    G.gtk_popover_set_pointing_to(pop, &rc);
    G.g_signal_connect_data(pop, "closed", (GCallback)on_menu_closed, slots, NULL, 0);
    lw()->menu = slots;
    lw()->menu_pop = pop;
    G.gtk_popover_popup(pop);
  } else if ((mc->cmd == CMD_OPEN_FILE || mc->cmd == CMD_SAVE_FILE) && g_win) {
    const char *l0 = mc->s, *end = mc->s + mc->len;
    const char *n0 = memchr(l0, '\n', (size_t)(end - l0));
    const char *l1 = n0 ? n0 + 1 : end;
    const char *n1 = l1 < end ? memchr(l1, '\n', (size_t)(end - l1)) : NULL;
    char title[128] = {0}, def_name[128] = {0};
    snprintf(title, sizeof title, "%.*s", (int)((n0 ? n0 : end) - l0), l0);
    snprintf(def_name, sizeof def_name, "%.*s", (int)((n1 ? n1 : end) - l1), l1);
    AsyncCmd *c = calloc(1, sizeof *c);
    c->req_id = mc->req;
    if (G.gtk_file_dialog_new) {
      void *dlg = G.gtk_file_dialog_new();
      if (title[0]) G.gtk_file_dialog_set_title(dlg, title);
      if (def_name[0]) G.gtk_file_dialog_set_initial_name(dlg, def_name);
      if (mc->cmd == CMD_SAVE_FILE) {
        c->mode = 3;
        G.gtk_file_dialog_save(dlg, g_win, NULL, on_portal_done, c);
      } else if (mc->a & 2) {
        c->mode = 2;
        G.gtk_file_dialog_select_folder(dlg, g_win, NULL, on_portal_done, c);
      } else if (mc->a & 1) {
        c->mode = 1;
        G.gtk_file_dialog_open_multiple(dlg, g_win, NULL, on_portal_done, c);
      } else {
        c->mode = 0;
        G.gtk_file_dialog_open(dlg, g_win, NULL, on_portal_done, c);
      }
    } else if (G.gtk_file_chooser_native_new) {
      int action = mc->cmd == CMD_SAVE_FILE ? GTK_FILE_CHOOSER_ACTION_SAVE_K
                 : (mc->a & 2) ? GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER_K : GTK_FILE_CHOOSER_ACTION_OPEN_K;
      void *dlg = G.gtk_file_chooser_native_new(title[0] ? title : "选择文件", g_win, action, NULL, NULL);
      if (mc->cmd == CMD_SAVE_FILE && def_name[0] && G.gtk_file_chooser_set_current_name) {
        G.gtk_file_chooser_set_current_name(dlg, def_name);
      }
      G.g_signal_connect_data(dlg, "response", (GCallback)on_legacy_portal_resp, c, NULL, 0);
      G.gtk_native_dialog_show(dlg);
    } else {
      free(c);
      host_emit(EV_REPLY, mc->req, 0, "", 0);
    }
  } else if (mc->cmd == CMD_TRAY) {
    tray_set(mc->req, mc->a, mc->s, mc->len); // 桌面没有托盘要如实说没有：应用以为有，关窗就只藏不退，用户再也找不回窗口
  } else if (mc->cmd == CMD_GLOBAL_KEY) {
    hotkey_cmd(mc->req, mc->a, mc->b, mc->s, mc->len);
  } else if (mc->cmd == CMD_WINDOW) {
    char wbuf[96];
    bool is_max = (g_win && G.gtk_window_is_maximized) ? (G.gtk_window_is_maximized(g_win) != 0) : g_win_maximized;
    if (mc->a == WIN_OP_GET) {
      int n = mc->b ? snprintf(wbuf, sizeof wbuf, "%d,%d,%d,%d,%d,%d,%d,%u", g_win_x, g_win_y, g_win_w, g_win_h, g_win_visible ? 1 : 0, is_max ? 1 : 0, g_win_fullscreen ? 1 : 0, g_win_titlebar)
                    : snprintf(wbuf, sizeof wbuf, "%d,%d,%d,%d,%d,%d", g_win_x, g_win_y, g_win_w, g_win_h, g_win_visible ? 1 : 0, is_max ? 1 : 0);
      host_emit(EV_REPLY, mc->req, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
    } else if (mc->a == WIN_OP_SET_BOUNDS) {
      float to[4] = {NAN, NAN, (float)g_win_w, (float)g_win_h};
      kuaw_parse_nums(mc->s, to, 4);
      float fx = to[0], fy = to[1], fw = to[2], fh = to[3];
      if (isfinite(fx) && fx > -1e8f) g_win_x = (int)lroundf(fx);
      if (isfinite(fy) && fy > -1e8f) g_win_y = (int)lroundf(fy);
      if (isfinite(fw) && fw >= 120.f) g_win_w = (int)lroundf(fmaxf((float)g_min_w, fw));
      if (isfinite(fh) && fh >= 80.f) g_win_h = (int)lroundf(fmaxf((float)g_min_h, fh));
      int bw = g_win_w, bh = g_win_h; // 开着的窗口要到下一帧才真的变，这时去量还是旧尺寸
      if (g_win) lx_win_size(bw, bh);
      lx_relayout();
      int n = snprintf(wbuf, sizeof wbuf, "%d,%d,%d,%d,%d,%d", g_win_x, g_win_y, bw, bh, g_win_visible ? 1 : 0, is_max ? 1 : 0);
      host_emit(EV_REPLY, mc->req, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
    } else if (mc->a == WIN_OP_SHOW) {
      g_win_visible = true;
      if (g_win) {
        if (G.gtk_widget_set_visible) G.gtk_widget_set_visible(g_win, 1);
        if (G.gtk_window_unminimize) G.gtk_window_unminimize(g_win);
        if (G.gtk_window_present) G.gtk_window_present(g_win);
      }
      host_emit(EV_REPLY, mc->req, 1, "", 0);
    } else if (mc->a == WIN_OP_HIDE) {
      g_win_visible = false;
      if (g_win && G.gtk_widget_set_visible) G.gtk_widget_set_visible(g_win, 0);
      host_emit(EV_REPLY, mc->req, 1, "", 0);
    } else if (mc->a == WIN_OP_MINIMIZE) {
      if (g_win && G.gtk_window_minimize) G.gtk_window_minimize(g_win);
      host_emit(EV_REPLY, mc->req, 1, "", 0);
    } else if (mc->a == WIN_OP_MAXIMIZE) {
      g_win_maximized = true;
      if (g_win && G.gtk_window_maximize) G.gtk_window_maximize(g_win);
      host_emit(EV_REPLY, mc->req, 1, "", 0);
    } else if (mc->a == WIN_OP_RESTORE) {
      g_win_maximized = false;
      if (g_win) {
        if (G.gtk_window_unmaximize) G.gtk_window_unmaximize(g_win);
        if (G.gtk_window_unminimize) G.gtk_window_unminimize(g_win);
      }
      host_emit(EV_REPLY, mc->req, 1, "", 0);
    } else if (mc->a == WIN_OP_CENTER) {
      g_win_x = (1440 - g_win_w) / 2;
      g_win_y = (900 - g_win_h) / 2;
      int n = snprintf(wbuf, sizeof wbuf, "%d,%d,%d,%d,%d,%d", g_win_x, g_win_y, g_win_w, g_win_h, g_win_visible ? 1 : 0, is_max ? 1 : 0);
      host_emit(EV_REPLY, mc->req, n > 0 ? 1u : 0u, n > 0 ? wbuf : "", n > 0 ? (uint32_t)n : 0u);
    } else if (mc->a == WIN_OP_ALWAYS_ON_TOP) {
      g_win_topmost = mc->b != 0;
      host_emit(EV_REPLY, mc->req, 1, "", 0);
    } else if (mc->a == WIN_OP_TITLEBAR) {
      g_win_titlebar = mc->b;
      if (g_win && G.gtk_window_set_decorated) G.gtk_window_set_decorated(g_win, mc->b == WIN_TITLEBAR_DEFAULT ? 1 : 0);
      host_emit(EV_REPLY, mc->req, 1, "", 0);
    } else if (mc->a == WIN_OP_FULLSCREEN) {
      bool want = (mc->b == 2u) ? !g_win_fullscreen : (mc->b == 1u);
      g_win_fullscreen = want;
      if (g_win) {
        if (want && G.gtk_window_fullscreen) G.gtk_window_fullscreen(g_win);
        else if (!want && G.gtk_window_unfullscreen) G.gtk_window_unfullscreen(g_win);
      }
      host_emit(EV_REPLY, mc->req, 1, "", 0);
    } else if (mc->a == WIN_OP_START_DRAG) {
      host_emit(EV_REPLY, mc->req, 1, "", 0);
    } else if (mc->a == WIN_OP_MIN_SIZE) {
      float m[2];
      if (kuaw_parse_nums(mc->s, m, 2) == 2 && isfinite(m[0]) && isfinite(m[1])) {
        g_min_w = (int)lroundf(fmaxf(120.f, m[0]));
        g_min_h = (int)lroundf(fmaxf(80.f, m[1]));
        if (g_win_w < g_min_w) g_win_w = g_min_w;
        if (g_win_h < g_min_h) g_win_h = g_min_h;
        if (g_sizer) G.gtk_widget_set_size_request(g_sizer, g_min_w, g_min_h); // 窗口比它小的话 GTK 会自己撑大
        lx_relayout();
        host_emit(EV_REPLY, mc->req, 1, "", 0);
      } else host_emit(EV_REPLY, mc->req, 0, "", 0);
    } else if (mc->a == WIN_OP_QUIT) {
      g_quit = true;
      launch_release();
      host_emit(EV_REPLY, mc->req, 1, "", 0);
    } else {
      host_emit(EV_REPLY, mc->req, 0, "", 0);
    }
  } else if (mc->cmd == CMD_SHELL) {
    bool ok = false;
    if (mc->a == SHELL_OPEN_URL) {
      if (kuaw_safe_ext_url(mc->s, mc->len)) {
        if (getenv("KUAW_HIDDEN")) ok = true;
        else {
          pid_t pid = 0;
          char *av[] = {(char *)"xdg-open", mc->s, NULL};
          ok = posix_spawnp(&pid, "xdg-open", NULL, NULL, av, lx_environ()) == 0;
        }
      }
    } else if ((mc->a == SHELL_OPEN_PATH || mc->a == SHELL_REVEAL_PATH) && mc->len > 0 && access(mc->s, F_OK) == 0) {
      if (getenv("KUAW_HIDDEN")) ok = true;
      else {
        char *target = strdup(mc->s);
        if (mc->a == SHELL_REVEAL_PATH) {
          char *sl = strrchr(target, '/');
          if (sl && sl > target) *sl = 0;
        }
        pid_t pid = 0;
        char *av[] = {(char *)"xdg-open", target, NULL};
        ok = posix_spawnp(&pid, "xdg-open", NULL, NULL, av, lx_environ()) == 0;
        free(target);
      }
    }
    host_emit(EV_REPLY, mc->req, ok ? 1u : 0u, "", 0);
  } else if (mc->cmd == CMD_ALERT) {
    const char *p0 = mc->s, *end = mc->s + mc->len;
    const char *n0 = memchr(p0, '\n', (size_t)(end - p0));
    const char *n1 = n0 ? memchr(n0 + 1, '\n', (size_t)(end - (n0 + 1))) : NULL;
    const char *n2 = n1 ? memchr(n1 + 1, '\n', (size_t)(end - (n1 + 1))) : NULL;
    char title[256] = {0};
    snprintf(title, sizeof title, "%.*s", (int)((n0 ? n0 : end) - p0), p0);
    const char *msg = n2 ? n2 + 1 : "";
    if (getenv("KUAW_HIDDEN")) {
      host_emit(EV_REPLY, mc->req, 1, "", 0);
    } else if (mc->a == ALERT_NOTIFY) {
      pid_t pid = 0;
      const char *urg = mc->b == ALERT_ERROR ? "critical" : "normal";
      char *av[] = {(char *)"notify-send", (char *)"-u", (char *)urg, (char *)(title[0] ? title : KUAW_TITLE), (char *)msg, NULL};
      bool ok = posix_spawnp(&pid, "notify-send", NULL, NULL, av, lx_environ()) == 0;
      host_emit(EV_REPLY, mc->req, ok ? 1u : 0u, "", 0);
    } else {
      host_emit(EV_REPLY, mc->req, 1, "", 0);
    }
  } else if (mc->cmd == CMD_APP && mc->a == APP_OP_AUTO) {
#ifdef __linux__
    char why[256] = "";
    int r = launch_auto((int)mc->b, why, sizeof why);
    host_emit(EV_REPLY, mc->req, (uint32_t)r, why, (uint32_t)strlen(why));
#else
    host_emit(EV_REPLY, mc->req, 0, "", 0);
#endif
  } else if (mc->cmd == CMD_APP) {
    bool ok = true;
    if (mc->a == APP_OP_ICON && mc->len > 0) {
      Img *im = image_load(mc->s, mc->len, IMG_FIT_CONTAIN, 0.f, 0.f, 0);
      ok = im && im->fmt != IMG_FMT_NONE && im->size > 0;
      image_free(im);
    } else if (mc->a == APP_OP_SOUND) {
      ok = mc->len > 0;
      if (ok && !getenv("KUAW_HIDDEN") && G.gdk_display_get_default && G.gdk_display_beep) {
        void *disp = G.gdk_display_get_default();
        if (disp) G.gdk_display_beep(disp);
      }
    }
    host_emit(EV_REPLY, mc->req, ok ? 1u : 0u, "", 0);
  } else {
    host_emit(EV_REPLY, mc->req, 0, "", 0);
  }
  free(mc);
  return 0;
}

void plat_cmd(uint32_t req_id, uint32_t cmd, uint32_t a, uint32_t b, const char *s, uint32_t len) {
  if (cmd == CMD_WS) {
    kuaw_ws_cmd(a, b, s, len);
    return;
  }
  if (cmd == CMD_HTTP) {
    kuaw_http_async(req_id, a, s, len);
    return;
  }
  if (cmd == CMD_HTTP_STREAM) {
    kuaw_http_stream(req_id, a, s, len);
    return;
  }
  if (cmd == CMD_HTTP_ABORT) {
    bool ok = kuaw_http_abort(a);
    host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
    return;
  }
  MainCmd *mc = malloc(sizeof *mc + len + 1);
  mc->req = req_id; mc->cmd = cmd; mc->a = a; mc->b = b; mc->len = len; mc->win = core_win();
  if (len && s) memcpy(mc->s, s, len);
  mc->s[len] = 0;
  if (g_gtk_loaded && G.g_idle_add) G.g_idle_add(exec_cmd_idle, mc);
  else exec_cmd_idle(mc);
}

// ---------- GTK4 输入与鼠标/滚轮/键盘控制器回调 ----------
static void sync_cursor_gtk(float x, float y) {
  const char *name = "default";
  switch (core_cursor(x, y)) {
  case CUR_IBEAM: name = "text"; break;
  case CUR_COL_RESIZE: name = "col-resize"; break;
  case CUR_ROW_RESIZE: name = "row-resize"; break;
  case CUR_POINTER: name = "pointer"; break;
  case CUR_GRAB: name = "grab"; break;
  case CUR_GRABBING: name = "grabbing"; break;
  }
  G.gtk_widget_set_cursor_from_name(g_area, name);
}
static bool frame_step(void) {
  bool nl = false, more = core_anim_tick(kuaw_now(), &nl), fling = core_flinging() && core_fling_tick(kuaw_now());
  if (nl || fling || !more) lx_relayout();
  else { // 只有合成通道在动：不用重排
    IN_WIN(core_win());
    EACH_WIN(i) {
      if (!g_area) continue;
      field_sync();
      lx_redraw();
    }
  }
  return more || fling;
}
static int on_frame_tick(void *w, void *clock, void *ud) {
  (void)w; (void)clock; (void)ud;
  if (frame_step()) return 1;
  g_tick_id = 0;
  return 0;
}
static int on_backup_tick(void *ud) { // 窗口最小化、藏进托盘时帧时钟会停，靠它把动画播完，不然等着卸载的节点一直留着
  (void)ud;
  g_tick_backup = g_tick_id && frame_step();
  return g_tick_backup;
}
static void on_motion(void *ctrl, double x, double y, void *ud) {
  (void)ctrl;
  if (!here(ud)) return;
  lw()->mx = (float)x;
  lw()->my = (float)y;
  bool nl = false;
  bool dirty = core_pointer_move((float)x, (float)y, &nl);
  if (nl) lx_relayout();
  else if (dirty) lx_redraw();
  sync_cursor_gtk((float)x, (float)y);
}
static void on_leave(void *ctrl, void *ud) {
  (void)ctrl;
  if (!here(ud)) return;
  core_pointer_leave();
  lx_redraw();
}
static uint32_t gdk_state_to_mods(int state) {
  uint32_t mods = 0;
  if (state & GDK_CONTROL_MASK_K) mods |= KMOD_CTRL | KMOD_PRIMARY;
  if (state & (GDK_SUPER_MASK_K | GDK_META_MASK_K)) mods |= KMOD_META;
  if (state & GDK_ALT_MASK_K) mods |= KMOD_ALT;
  if (state & GDK_SHIFT_MASK_K) mods |= KMOD_SHIFT;
  return mods;
}
static void on_pressed(void *gesture, int n_press, double x, double y, void *ud) {
  (void)n_press;
  if (!here(ud)) return;
  unsigned int btn = G.gtk_gesture_single_get_current_button(gesture);
  if (btn == 3) {
    core_context((float)x, (float)y);
    return;
  }
  if (btn != 1) return;
  int st = G.gtk_event_controller_get_current_event_state ? G.gtk_event_controller_get_current_event_state(gesture) : 0;
  core_set_mods(gdk_state_to_mods(st));
  uint32_t id = 0;
  bool nl = false;
  int act = core_pointer_down((float)x, (float)y, &id, &nl);
  if (act == DOWN_INPUT) {
    field_enter(id);
    lx_relayout();
    return;
  }
  if (nl) lx_relayout();
  else lx_redraw();
  sync_cursor_gtk((float)x, (float)y);
}
static void on_released(void *gesture, int n_press, double x, double y, void *ud) {
  (void)n_press;
  if (!here(ud) || G.gtk_gesture_single_get_current_button(gesture) != 1) return;
  int st = G.gtk_event_controller_get_current_event_state ? G.gtk_event_controller_get_current_event_state(gesture) : 0;
  core_set_mods(gdk_state_to_mods(st));
  core_pointer_up((float)x, (float)y);
  core_set_mods(0);
  lx_relayout();
  sync_cursor_gtk((float)x, (float)y);
}
static void on_cancel(void *gesture, void *seq, void *ud) {
  (void)gesture; (void)seq;
  if (!here(ud) || !(g_down_node || core_dragging())) return;
  core_pointer_up(-1e9f, -1e9f);
  core_set_mods(0);
  lx_redraw();
}
static int on_scroll(void *ctrl, double dx, double dy, void *ud) {
  (void)ctrl; (void)dx;
  if (!here(ud)) return 0;
  // GTK4 scroll dy 为行数单位（约每格 1.0），换算为 36 DIP 步长
  if (core_wheel(lw()->mx, lw()->my, (float)dy * 36.f)) {
    lx_relayout();
    return 1;
  }
  return 0;
}
static const char *gdk_key_name(unsigned int kv, char buf[16]) {
  switch (kv) {
  case GDK_KEY_Tab_K: case GDK_KEY_ISO_Left_Tab_K: return "Tab";
  case GDK_KEY_Return_K: case GDK_KEY_KP_Enter_K: return "Enter";
  case GDK_KEY_Escape_K: return "Escape";
  case GDK_KEY_BackSpace_K: return "Backspace";
  case GDK_KEY_Delete_K: return "Delete";
  case GDK_KEY_Up_K: return "ArrowUp";
  case GDK_KEY_Down_K: return "ArrowDown";
  case GDK_KEY_Left_K: return "ArrowLeft";
  case GDK_KEY_Right_K: return "ArrowRight";
  case GDK_KEY_Page_Up_K: return "PageUp";
  case GDK_KEY_Page_Down_K: return "PageDown";
  case GDK_KEY_Home_K: return "Home";
  case GDK_KEY_End_K: return "End";
  case ' ': return "Space";
  }
  if (kv >= GDK_KEY_F1_K && kv <= GDK_KEY_F12_K) {
    snprintf(buf, 16, "F%u", kv - GDK_KEY_F1_K + 1u);
    return buf;
  }
  if (kv >= 'A' && kv <= 'Z') { buf[0] = (char)(kv - 'A' + 'a'); buf[1] = 0; return buf; }
  if (kv > 0x20 && kv < 0x7f) { buf[0] = (char)kv; buf[1] = 0; return buf; }
  return NULL;
}
#ifdef KUAW_WITH_EXT
// ---------- 自绘表面的输入法 ----------
#define g_im (lw()->im)
#define g_im_for (lw()->im_for)
#define g_surf_composing (lw()->surf_composing)
static char g_im_text[256]; // 这一次按键里输入法上屏的字，等 surface_key 决定怎么发
static bool g_im_in_key;
static void on_im_commit(void *im, const char *s, void *ud) {
  (void)im;
  IN_WIN(core_win());
  if (!here(ud)) return;
  g_surf_composing = false;
  if (!s) return;
  size_t had = strlen(g_im_text), n = strlen(s);
  if (g_im_in_key && had + n < sizeof g_im_text) memcpy(g_im_text + had, s, n + 1);
  else core_surface_text(s, (uint32_t)n);
}
static void on_im_preedit(void *im, void *ud) {
  IN_WIN(core_win());
  if (!here(ud)) return;
  char *s = NULL;
  G.gtk_im_context_get_preedit_string(im, &s, NULL, NULL);
  g_surf_composing = s && s[0];
  core_surface_preedit(s ? s : "", s ? (uint32_t)strlen(s) : 0);
  G.g_free(s);
  lx_relayout();
}
static void im_follow(void) { // 焦点换了表面、光标动了，都要告诉输入法
  if (!g_im) return;
  if (g_im_for != g_surface) {
    G.gtk_im_context_reset(g_im);
    g_surf_composing = false;
    if (g_surface) G.gtk_im_context_focus_in(g_im);
    else G.gtk_im_context_focus_out(g_im);
    g_im_for = g_surface;
  }
  float r[4];
  if (g_surface && core_surface_caret(r)) {
    int at[4] = {(int)r[0], (int)r[1], (int)r[2], (int)r[3]}; // GdkRectangle
    G.gtk_im_context_set_cursor_location(g_im, at);
  }
}
static bool im_filter(void *ctrl) {
  void *ev = g_im && G.gtk_event_controller_get_current_event ? G.gtk_event_controller_get_current_event(ctrl) : NULL;
  return ev && G.gtk_im_context_filter_keypress(g_im, ev);
}
static void surface_key(void *ctrl, unsigned int keyval, const char *name, uint32_t mods, bool up) {
  im_follow();
  unsigned int cp = G.gdk_keyval_to_unicode ? G.gdk_keyval_to_unicode(keyval) : 0;
  char text[8] = {0};
  if (cp >= 0x20 && cp != 0x7f) {
    if (cp < 0x80) text[0] = (char)cp;
    else if (cp < 0x800) { text[0] = (char)(0xC0 | cp >> 6); text[1] = (char)(0x80 | (cp & 63)); }
    else if (cp < 0x10000) { text[0] = (char)(0xE0 | cp >> 12); text[1] = (char)(0x80 | (cp >> 6 & 63)); text[2] = (char)(0x80 | (cp & 63)); }
    else { text[0] = (char)(0xF0 | cp >> 18); text[1] = (char)(0x80 | (cp >> 12 & 63)); text[2] = (char)(0x80 | (cp >> 6 & 63)); text[3] = (char)(0x80 | (cp & 63)); }
  }
  // 每个键都先给输入法，带 Ctrl 的也一样：fcitx 默认用 Ctrl+空格切换中英文，不给它就永远切不过来
  bool composing = g_surf_composing;
  g_im_text[0] = 0;
  g_im_in_key = true;
  bool ate = im_filter(ctrl);
  g_im_in_key = false;
  if (ate && (up || composing || strcmp(g_im_text, text) || !text[0])) {
    if (g_im_text[0]) core_surface_text(g_im_text, (uint32_t)strlen(g_im_text));
    return;
  }
  // 走到这里要么它不管，要么它只是把普通字母原样还回来：仍按“按键”发，vim、htop 这类程序才收得到完整的键
  if (!name && !text[0]) return;
  KKey k = {.name = name ? name : "", .text = text, .mods = mods, .up = up};
  if (core_surface_key(&k) == SURF_KEY_TEXT) core_surface_text(text, (uint32_t)strlen(text));
}
#endif
static uint32_t key_mods(unsigned int keyval, int state) {
  uint32_t mods = 0;
  if (state & GDK_CONTROL_MASK_K) mods |= KMOD_CTRL | KMOD_PRIMARY;
  if (state & (GDK_SUPER_MASK_K | GDK_META_MASK_K)) mods |= KMOD_META;
  if (state & GDK_ALT_MASK_K) mods |= KMOD_ALT;
  if ((state & GDK_SHIFT_MASK_K) || keyval == GDK_KEY_ISO_Left_Tab_K) mods |= KMOD_SHIFT;
  return mods;
}
static int on_key(void *ctrl, unsigned int keyval, unsigned int keycode, int state, void *ud) {
  (void)ctrl; (void)keycode;
  if (!here(ud)) return 0;
  uint32_t mods = key_mods(keyval, state);
  char buf[16];
  const char *kn = gdk_key_name(keyval, buf);
#ifdef KUAW_WITH_EXT
  if (g_surface) {
    surface_key(ctrl, keyval, kn, mods, false);
    lx_relayout();
    return 1;
  }
#endif
  if (kn && core_key(kn, mods)) {
    lx_relayout();
    return 1;
  }
  return 0;
}
#ifdef KUAW_WITH_EXT
// 松开也要告诉输入法：fcitx 靠“单按一下 Shift”切中英文，没有松开就判断不出来
static void on_key_up(void *ctrl, unsigned int keyval, unsigned int keycode, int state, void *ud) {
  (void)keycode;
  char buf[16];
  if (here(ud) && g_surface) surface_key(ctrl, keyval, gdk_key_name(keyval, buf), key_mods(keyval, state), true);
}
#endif
static void on_preedit(void *ed, const char *preedit, void *ud) {
  (void)ed;
  IN_WIN(core_win());
  if (!here(ud)) return;
  bool was = g_im_composing;
  g_im_composing = preedit && preedit[0] != 0;
  if (was && !g_im_composing) field_changed(); // fcitx 先上屏、后清空拼音：上屏那一刻还算在组词，没往外报，这里补上。不补的话框里有字、应用里没有
}
static void on_ed_changed(void *ed, void *ud) {
  (void)ed;
  IN_WIN(core_win());
  if (here(ud)) field_changed();
}
static void on_ed_activate(void *ed, void *ud) {
  (void)ed;
  if (here(ud) && core_key("Enter", 0)) lx_relayout();
}
static void on_resize(void *area, int w, int h, void *ud) {
  (void)area;
  IN_WIN(core_win());
  if (here(ud) && w > 0 && h > 0) {
    g_win_w = w;
    g_win_h = h;
    lx_relayout();
  }
}
static int on_close_req(void *win, void *ud) {
  (void)win;
  if (ud) { // 子窗口不自己关：告诉业务，业务把节点删了才真关
    if (here(ud)) host_emit(EV_WINDOW, g_kw->root, WINEV_CLOSE, "", 0);
    return 1;
  }
  if (tray.up && (tray.flags & TRAY_CLOSE_HIDE)) {
    g_main_lw.visible = false;
    G.gtk_widget_set_visible(g_main_lw.win, 0);
    host_emit(EV_TRAY, 0, TRAY_EV_CLOSE_HIDE, "", 0);
    return 1;
  }
  g_quit = true;
  return 0;
}
static void on_active(void *win, void *spec, void *ud) {
  (void)spec;
  if (!here(ud)) return;
  bool on = G.gtk_window_is_active(win) != 0;
#ifdef KUAW_WITH_EXT
  if (g_im && g_im_for) { // 输入法的光标框跟着键盘走，不然候选词会弹在上一个窗口边上
    if (on) G.gtk_im_context_focus_in(g_im);
    else G.gtk_im_context_focus_out(g_im);
  }
#endif
  if (on) core_win_active(core_win());
}

typedef struct LxSList {
  void *data;
  struct LxSList *next;
} LxSList;
static int on_drop_enter(void *dt, double x, double y, void *ud) {
  (void)dt;
  if (!here(ud)) return 0;
  core_file_drop(DROP_OVER, (float)x, (float)y, "", 0);
  return 1; // GDK_ACTION_COPY
}
static int on_drop_motion(void *dt, double x, double y, void *ud) {
  (void)dt;
  if (!here(ud)) return 0;
  core_file_drop(DROP_OVER, (float)x, (float)y, "", 0);
  return 1;
}
static void on_drop_leave(void *dt, void *ud) {
  (void)dt;
  if (here(ud)) core_file_drop(DROP_LEAVE, 0.f, 0.f, "", 0);
}
static int on_drop_drop(void *dt, const void *val, double x, double y, void *ud) {
  (void)dt;
  if (!here(ud)) return 0;
  const void *fl = (val && G.g_value_get_boxed) ? G.g_value_get_boxed(val) : NULL;
  LxSList *head = (fl && G.gdk_file_list_get_files) ? (LxSList *)G.gdk_file_list_get_files(fl) : NULL;
  size_t cap = 512, len = 0;
  char *joined = malloc(cap);
  joined[0] = 0;
  for (LxSList *it = head; it; it = it->next) {
    char *p = (it->data && G.g_file_get_path) ? G.g_file_get_path(it->data) : NULL;
    if (p) {
      size_t pl = strlen(p);
      if (pl) {
        while (len + pl + 2 > cap) joined = realloc(joined, cap *= 2);
        if (len) joined[len++] = '\n';
        memcpy(joined + len, p, pl);
        len += pl;
        joined[len] = 0;
      }
      G.g_free(p);
    }
  }
  if (head && G.g_slist_free) G.g_slist_free(head);
  if (len > 0) core_file_drop(DROP_DROP, (float)x, (float)y, joined, (uint32_t)len);
  free(joined);
  return len > 0 ? 1 : 0;
}

static void on_anim_pref(void *st, void *spec, void *ud) { // GNOME 设置 → 辅助功能 → 减少动画
  (void)spec; (void)ud;
  int on = 1;
  G.g_object_get(st, "gtk-enable-animations", &on, NULL);
  core_set_reduce_motion(!on);
}
// 给当前窗口建系统窗口和里面的控件
static void lx_make(const char *title, int w, int h) {
  void *at = AT(core_win());
  g_win_w = w;
  g_win_h = h;
  g_win = G.gtk_window_new();
  G.gtk_window_set_title(g_win, title);
  g_app_title = title;
  G.g_signal_connect_data(g_win, "close-request", (GCallback)on_close_req, at, NULL, 0);
  if (G.gtk_window_is_active) G.g_signal_connect_data(g_win, "notify::is-active", (GCallback)on_active, at, NULL, 0);

  // GtkFixed 不会让里面的东西铺满，画布的尺寸只能由我们定；可一旦定死，它又成了窗口的最小尺寸，窗口就缩不小了。
  // 所以外面套一层 GtkOverlay：底层是个空的 g_sizer，自动铺满、报告窗口真实大小；g_fixed 是浮层，不计入最小尺寸，画布跟着 g_sizer 走
  void *root = G.gtk_overlay_new();
  g_sizer = ax_area_new();
  g_fixed = G.gtk_fixed_new();
  G.gtk_overlay_set_child(root, g_sizer);
  G.gtk_overlay_add_overlay(root, g_fixed);
  G.g_signal_connect_data(g_sizer, "resize", (GCallback)on_resize, at, NULL, 0);
  g_area = G.gtk_drawing_area_new();
  G.gtk_widget_set_size_request(g_area, w, h);
  G.gtk_drawing_area_set_draw_func(g_area, on_draw, at, NULL);
  G.gtk_fixed_put(g_fixed, g_area, 0, 0);

  g_ed_single = ax_text_new();
  g_ed_pass = ax_text_new();
  G.gtk_text_set_visibility(g_ed_pass, 0);
  g_ed_multi = G.gtk_text_view_new();
  g_ed_buf = G.gtk_text_view_get_buffer(g_ed_multi);

  void *eds[3] = {g_ed_single, g_ed_pass, g_ed_multi};
  for (int i = 0; i < 3; i++) {
    G.gtk_widget_set_visible(eds[i], 0);
    G.gtk_fixed_put(g_fixed, eds[i], 0, 0);
    G.g_signal_connect_data(eds[i], "preedit-changed", (GCallback)on_preedit, at, NULL, 0);
    if (i < 2) {
      G.g_signal_connect_data(eds[i], "changed", (GCallback)on_ed_changed, at, NULL, 0);
      G.g_signal_connect_data(eds[i], "activate", (GCallback)on_ed_activate, at, NULL, 0);
    }
  }
  G.g_signal_connect_data(g_ed_buf, "changed", (GCallback)on_ed_changed, at, NULL, 0);

  void *mot = G.gtk_event_controller_motion_new();
  G.g_signal_connect_data(mot, "motion", (GCallback)on_motion, at, NULL, 0);
  G.g_signal_connect_data(mot, "leave", (GCallback)on_leave, at, NULL, 0);
  G.gtk_widget_add_controller(g_area, mot);

  void *clk = G.gtk_gesture_click_new();
  G.gtk_gesture_single_set_button(clk, 0);
  G.g_signal_connect_data(clk, "pressed", (GCallback)on_pressed, at, NULL, 0);
  G.g_signal_connect_data(clk, "released", (GCallback)on_released, at, NULL, 0);
  G.g_signal_connect_data(clk, "cancel", (GCallback)on_cancel, at, NULL, 0);
  G.gtk_widget_add_controller(g_area, clk);

  void *scr = G.gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL_K);
  G.g_signal_connect_data(scr, "scroll", (GCallback)on_scroll, at, NULL, 0);
  G.gtk_widget_add_controller(g_area, scr);

  void *key = G.gtk_event_controller_key_new();
  G.g_signal_connect_data(key, "key-pressed", (GCallback)on_key, at, NULL, 0);
#ifdef KUAW_WITH_EXT
  G.g_signal_connect_data(key, "key-released", (GCallback)on_key_up, at, NULL, 0);
#endif
  G.gtk_widget_add_controller(g_win, key);
#ifdef KUAW_WITH_EXT
  if (G.gtk_im_multicontext_new && G.gtk_im_context_set_client_widget && G.gtk_im_context_focus_in && G.gtk_im_context_focus_out && G.gtk_im_context_reset &&
      G.gtk_im_context_filter_keypress && G.gtk_im_context_get_preedit_string && G.gtk_im_context_set_cursor_location) {
    g_im = G.gtk_im_multicontext_new();
    G.gtk_im_context_set_client_widget(g_im, g_area);
    G.g_signal_connect_data(g_im, "commit", (GCallback)on_im_commit, at, NULL, 0);
    G.g_signal_connect_data(g_im, "preedit-changed", (GCallback)on_im_preedit, at, NULL, 0);
  }
#endif

  if (G.gtk_drop_target_new && G.gdk_file_list_get_type && G.gdk_file_list_get_files && G.g_value_get_boxed) {
    void *dt = G.gtk_drop_target_new(G.gdk_file_list_get_type(), 1 /* GDK_ACTION_COPY */);
    if (dt) {
      G.g_signal_connect_data(dt, "enter", (GCallback)on_drop_enter, at, NULL, 0);
      G.g_signal_connect_data(dt, "motion", (GCallback)on_drop_motion, at, NULL, 0);
      G.g_signal_connect_data(dt, "leave", (GCallback)on_drop_leave, at, NULL, 0);
      G.g_signal_connect_data(dt, "drop", (GCallback)on_drop_drop, at, NULL, 0);
      G.gtk_widget_add_controller(g_area, dt);
    }
  }

  G.gtk_window_set_child(g_win, root);
  G.gtk_widget_realize(g_win); // 标题栏这时才建好，之后才量得准
  lx_win_size(w, h);
  ax_attach();
}
static void lx_scale(void) {
  int sf = G.gtk_widget_get_scale_factor(g_win);
  g_scale = sf > 0 ? (float)sf : 1.0f;
  core_scale(g_scale);
}
bool kuaw_linux_open(const char *title, int w, int h) {
  if (!load_gtk4()) return false;
  if (G.g_set_prgname) G.g_set_prgname(app_name()); // 桌面拿它对上 .desktop 里的 StartupWMClass。不设就是空的，程序坞里没有图标
  if (!G.gtk_init_check()) return false;
  lx_make(title, w, h);
  ax_start();
  core_reset();
  void *st = G.gtk_settings_get_default && G.g_object_get ? G.gtk_settings_get_default() : NULL;
  if (st) {
    on_anim_pref(st, NULL, NULL);
    G.g_signal_connect_data(st, "notify::gtk-enable-animations", (GCallback)on_anim_pref, NULL, NULL, 0);
  }
  lx_scale();
#ifdef KUAW_WITH_EXT
  g_lx_main_tid = pthread_self();
#endif
  if (!getenv("KUAW_HIDDEN")) G.gtk_window_present(g_win);
  return true;
}

void plat_win_open(uint32_t win) {
  KWin *k = core_win_at(win);
  LxWin *m = calloc(1, sizeof *m);
  *m = (LxWin){LW_START};
  k->plat = m;
  m->min_w = (int)fmaxf(k->min_w, 160.f);
  m->min_h = (int)fmaxf(k->min_h, 100.f);
  if (!g_main_lw.win) return; // 没有主窗口就没有 GTK（只在测试里会这样）
  lx_make(k->title ? k->title : "", k->want_w > 0 ? (int)lroundf(k->want_w) : 640, k->want_h > 0 ? (int)lroundf(k->want_h) : 480);
  lx_scale();
  if (!getenv("KUAW_HIDDEN")) G.gtk_window_present(m->win);
}
void plat_win_change(uint32_t win) {
  KWin *k = core_win_at(win);
  if (!g_win) return;
  G.gtk_window_set_title(g_win, k->title ? k->title : "");
  g_min_w = (int)fmaxf(k->min_w, 160.f);
  g_min_h = (int)fmaxf(k->min_h, 100.f);
  if (k->resize && k->want_w > 0 && k->want_h > 0) lx_win_size((int)lroundf(fmaxf(k->want_w, (float)g_min_w)), (int)lroundf(fmaxf(k->want_h, (float)g_min_h)));
  else G.gtk_widget_set_size_request(g_sizer, g_min_w, g_min_h);
}
void plat_win_close(uint32_t win) {
  LxWin *m = core_win_at(win)->plat;
  if (!m) return;
  void *w = m->win;
  m->win = NULL; // 拆的过程中控件还会发信号，here() 看到它是空的就不理了
  if (m->menu) on_menu_closed(m->menu_pop, m->menu); // 菜单还弹着：不回话的话业务那边会一直等
  if (g_tick_win == win) g_tick_id = 0;              // 帧时钟挂在它的画布上，跟着一起没了；还有动画的话 lx_clock 会在别的窗口上重开
  if (m->im) G.g_object_unref(m->im);
  if (w) G.gtk_window_destroy(w);
  if (m->back_cr) G.cairo_destroy(m->back_cr);
  if (m->back_surf) G.cairo_surface_destroy(m->back_surf);
  ax_detach(m);
  core_win_at(win)->plat = NULL;
  free(m);
}

#ifndef KUAW_LINUX_NO_MAIN
static int front_idle(void *ud) {
  IN_WIN(0);
  if (g_win && !getenv("KUAW_HIDDEN")) {
    g_win_visible = true;
    if (*(char *)ud && G.gtk_window_set_startup_id) G.gtk_window_set_startup_id(g_win, ud);
    if (G.gtk_widget_set_visible) G.gtk_widget_set_visible(g_win, 1);
    if (G.gtk_window_unminimize) G.gtk_window_unminimize(g_win);
    if (G.gtk_window_present) G.gtk_window_present(g_win);
  }
  free(ud);
  return 0;
}
static void launch_front(const char *token) { G.g_idle_add(front_idle, strdup(token)); }
int main(int ac, char **av) {
  signal(SIGPIPE, SIG_IGN);
  const PackInfo *pk = pack_load();
  const char *title = pk ? pk->title : KUAW_TITLE, *file = NULL;
  int w = pk ? pk->width : KUAW_W, h = pk ? pk->height : KUAW_H;
  char **kid = NULL;
  for (int i = 1; i < ac && !kid && strcmp(av[i], "--"); i++) { // -- 后面是给应用的，不能当成我们的参数
    if (!strcmp(av[i], "--title") && i + 1 < ac) title = av[++i];
    else if (!strcmp(av[i], "--size") && i + 1 < ac) sscanf(av[++i], "%dx%d", &w, &h);
    else if (!strcmp(av[i], "--child") && i + 1 < ac) kid = av + i + 1;
#ifdef KUAW_TEST
    else if (av[i][0] != '-') file = av[i];
#endif
  }
  if (!kid && !launch_begin(pk ? pk->meta : KUAW_META, ac, av, launch_front)) return 0;
  if (!kuaw_linux_open(title, w, h)) return 1;
#ifdef KUAW_WITH_EXT
  if (kid) kuaw_ext_init_all();
#endif
  if (kid && !spawn_child_linux(kid)) return 1;
  if (!kid) {
#ifdef KUAW_BUNDLE
    js_start(file);
#else
    (void)file;
    fprintf(stderr, "这个版本不带 JS 引擎，用法: kuaw-host --child <程序> [参数…]\n");
    return 2;
#endif
  }
  launch_ready(false);
  drain_idle(NULL);
  void *ctx = G.g_main_context_default();
  while (!g_quit) {
    G.g_main_context_iteration(ctx, 1);
    lx_clock();
  }
  if (g_child_pid) {
    int st = 0;
    waitpid(g_child_pid, &st, WNOHANG);
  }
#ifdef KUAW_WITH_EXT
  kuaw_ext_shutdown();
  pthread_mutex_lock(&g_clip_png_mu);
  free(g_mem_clip_png);
  g_mem_clip_png = NULL;
  g_mem_clip_png_len = 0;
  pthread_mutex_unlock(&g_clip_png_mu);
#endif
  return 0;
}
#endif

#ifdef KUAW_WITH_EXT
typedef struct {
  void (*fn)(void *);
  void *ud;
} LxExtMainCall;

static int lx_ext_idle_cb(void *data) {
  drain_idle(NULL);
  LxExtMainCall *c = (LxExtMainCall *)data;
  if (c) {
    if (c->fn) c->fn(c->ud);
    free(c);
  }
  return 0;
}
static void *lx_ext_root_view(void) { return g_fixed; } // 当前窗口的。WebView 调之前会先切到自己所在的窗口
static float lx_ext_scale(void) { return g_scale > 0.f ? g_scale : 1.f; }
static float lx_ext_page_scroll(void) { return 0.f; }
static bool lx_ext_is_main(void) { return pthread_equal(pthread_self(), g_lx_main_tid) != 0; }
static void lx_ext_run_main(void (*fn)(void *), void *ud) {
  if (!fn) return;
  if (lx_ext_is_main() && g_main_lw.win) {
    if (!core_applying()) drain_idle(NULL);
    fn(ud);
    return;
  }
  if (!G.g_idle_add) return;
  LxExtMainCall *c = (LxExtMainCall *)malloc(sizeof(LxExtMainCall));
  if (!c) return;
  c->fn = fn;
  c->ud = ud;
  G.g_idle_add(lx_ext_idle_cb, c);
}
static void *lx_ext_aux_api(void) { return g_gtk_loaded ? (void *)&G : NULL; }
__attribute__((constructor)) static void lx_ext_register_ui_bridge(void) {
  g_lx_main_tid = pthread_self();
  static const KuawExtUiBridge b = {
    KUAW_EXT_UI_LINUX,
    lx_ext_root_view,
    lx_ext_scale,
    lx_ext_page_scroll,
    lx_ext_is_main,
    lx_ext_run_main,
    lx_ext_aux_api,
    NULL,
  };
  kuaw_ext_set_ui_bridge(&b);
}
#endif
