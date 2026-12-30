// Linux 桌面 GTK4 / GDK4 (Wayland & X11) / PangoCairo / Cairo / GIO (xdg-desktop-portal) 零构建头依赖 C ABI 表。
// 通过 dlopen/dlsym 动态绑定系统自带动态库（libgtk-4.so.1, libpangocairo-1.0.so.0, libpango-1.0.so.0, libcairo.so.2,
// libgio-2.0.so.0, libgobject-2.0.so.0, libglib-2.0.so.0），使 macOS / Windows 开发机无需安装数千个 Linux -dev 头文件即可
// 用 zig 直接交叉编译出单文件 Linux ELF64（x86_64 / arm64）可执行程序。
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { int x, y, width, height; } GdkRect;
typedef struct { uint8_t opaque[128]; } GtkTextIterBuf;
typedef struct { const void *klass; unsigned int start_index, end_index; } PangoAttrHead; // 每种 PangoAttribute 的前三个字段都是这样排的，下标按 UTF-8 字节
typedef void (*GCallback)(void);
typedef void (*GAsyncReadyCallback)(void *source_object, void *res, void *user_data);
typedef void (*GtkDrawingAreaDrawFunc)(void *area, void *cr, int width, int height, void *user_data);
typedef int (*GtkTickCallback)(void *widget, void *frame_clock, void *user_data);

enum {
  CAIRO_FORMAT_ARGB32_K = 0,
  GTK_ACCESSIBLE_PROPERTY_LABEL_K = 4,
  GTK_ACCESSIBLE_ROLE_TEXT_BOX_K = 68,
  CAIRO_FILL_RULE_WINDING_K = 0,
  CAIRO_FILL_RULE_EVEN_ODD_K = 1,
  CAIRO_LINE_CAP_ROUND_K = 1,
  CAIRO_LINE_JOIN_ROUND_K = 1,
  PANGO_SCALE_K = 1024,
  PANGO_WEIGHT_NORMAL_K = 400,
  PANGO_WEIGHT_SEMIBOLD_K = 600,
  PANGO_WRAP_WORD_CHAR_K = 2,
  PANGO_ELLIPSIZE_NONE_K = 0,
  PANGO_ELLIPSIZE_END_K = 3,
  PANGO_ALIGN_LEFT_K = 0,
  PANGO_ALIGN_CENTER_K = 1,
  PANGO_ALIGN_RIGHT_K = 2,
  GTK_EVENT_CONTROLLER_SCROLL_VERTICAL_K = 1, // 2 是横向。曾经抄成 2，Linux 上所有滚轮都没反应
  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION_K = 600,
  GTK_FILE_CHOOSER_ACTION_OPEN_K = 0,
  GTK_FILE_CHOOSER_ACTION_SAVE_K = 1,
  GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER_K = 2,
  GTK_RESPONSE_ACCEPT_K = -3,
  GDK_KEY_BackSpace_K = 0xff08,
  GDK_KEY_Tab_K = 0xff09,
  GDK_KEY_Return_K = 0xff0d,
  GDK_KEY_Escape_K = 0xff1b,
  GDK_KEY_Home_K = 0xff50,
  GDK_KEY_Left_K = 0xff51,
  GDK_KEY_Up_K = 0xff52,
  GDK_KEY_Right_K = 0xff53,
  GDK_KEY_Down_K = 0xff54,
  GDK_KEY_Page_Up_K = 0xff55,
  GDK_KEY_Page_Down_K = 0xff56,
  GDK_KEY_End_K = 0xff57,
  GDK_KEY_KP_Enter_K = 0xff8d,
  GDK_KEY_F1_K = 0xffbe,
  GDK_KEY_F12_K = 0xffc9,
  GDK_KEY_Delete_K = 0xffff,
  GDK_KEY_ISO_Left_Tab_K = 0xfe20,
  GDK_SHIFT_MASK_K = 1 << 0,
  GDK_CONTROL_MASK_K = 1 << 2,
  GDK_ALT_MASK_K = 1 << 3,
  GDK_SUPER_MASK_K = 1 << 26,
  GDK_META_MASK_K = 1 << 28
};

typedef struct Gtk4Api {
  // GLib / GObject / GIO
  void (*g_free)(void *mem);
  void (*g_object_unref)(void *obj);
  unsigned long (*g_signal_connect_data)(void *instance, const char *sig, GCallback cb, void *data, void *destroy, int flags);
  unsigned int (*g_idle_add)(int (*fn)(void *), void *data);
  void *(*g_menu_new)(void);
  void (*g_menu_append)(void *menu, const char *label, const char *action);
  void (*g_menu_append_section)(void *menu, const char *label, void *section);
  void *(*g_simple_action_group_new)(void);
  void *(*g_simple_action_new)(const char *name, const void *param_type);
  void (*g_simple_action_set_enabled)(void *act, int enabled);
  void (*g_action_map_add_action)(void *map, void *act);
  char *(*g_file_get_path)(void *gfile);
  unsigned int (*g_list_model_get_n_items)(void *list);
  void *(*g_list_model_get_item)(void *list, unsigned int pos);

  // Cairo
  void *(*cairo_image_surface_create)(int format, int w, int h);
  void (*cairo_surface_destroy)(void *surface);
  void *(*cairo_create)(void *surface);
  void (*cairo_destroy)(void *cr);
  void (*cairo_save)(void *cr);
  void (*cairo_restore)(void *cr);
  void (*cairo_translate)(void *cr, double tx, double ty);
  void (*cairo_scale)(void *cr, double sx, double sy);
  void (*cairo_rotate)(void *cr, double angle);
  void (*cairo_rectangle)(void *cr, double x, double y, double w, double h);
  void (*cairo_clip)(void *cr);
  void (*cairo_new_path)(void *cr);
  void (*cairo_new_sub_path)(void *cr);
  void (*cairo_move_to)(void *cr, double x, double y);
  void (*cairo_line_to)(void *cr, double x, double y);
  void (*cairo_curve_to)(void *cr, double x1, double y1, double x2, double y2, double x3, double y3);
  void (*cairo_arc)(void *cr, double xc, double yc, double radius, double angle1, double angle2);
  void (*cairo_close_path)(void *cr);
  void (*cairo_set_source_rgba)(void *cr, double r, double g, double b, double a);
  void (*cairo_set_line_width)(void *cr, double w);
  void (*cairo_set_line_cap)(void *cr, int cap);
  void (*cairo_set_line_join)(void *cr, int join);
  void (*cairo_set_fill_rule)(void *cr, int rule);
  void (*cairo_fill)(void *cr);
  void (*cairo_stroke)(void *cr);
  void (*cairo_paint)(void *cr);
  void (*cairo_paint_with_alpha)(void *cr, double alpha);
  void (*cairo_surface_set_device_scale)(void *surface, double x_scale, double y_scale);
  void (*cairo_set_source_surface)(void *cr, void *surface, double x, double y);
  void *(*gtk_settings_get_default)(void);
  void (*g_object_get)(void *obj, const char *first, ...);
  unsigned int (*g_timeout_add)(unsigned int ms, int (*fn)(void *), void *data);

  // GdkPixbuf（动态可选绑定系统 libgdk_pixbuf-2.0.so.0）
  void *(*gdk_pixbuf_loader_new)(void);
  int (*gdk_pixbuf_loader_write)(void *loader, const uint8_t *buf, size_t count, void **error);
  int (*gdk_pixbuf_loader_close)(void *loader, void **error);
  void *(*gdk_pixbuf_loader_get_pixbuf)(void *loader);
  int (*gdk_pixbuf_get_width)(const void *pixbuf);
  int (*gdk_pixbuf_get_height)(const void *pixbuf);
  void (*gdk_cairo_set_source_pixbuf)(void *cr, const void *pixbuf, double pixbuf_x, double pixbuf_y);

  // Pango & PangoCairo
  void *(*pango_cairo_create_layout)(void *cr);
  void (*pango_cairo_show_layout)(void *cr, void *layout);
  void *(*pango_font_description_new)(void);
  void (*pango_font_description_set_family)(void *desc, const char *family);
  void (*pango_font_description_set_absolute_size)(void *desc, double size);
  void (*pango_font_description_set_weight)(void *desc, int weight);
  void (*pango_font_description_set_style)(void *desc, int style);
  void (*pango_font_description_free)(void *desc);
  void (*pango_layout_set_font_description)(void *layout, const void *desc);
  void (*pango_layout_set_text)(void *layout, const char *text, int length);
  void (*pango_layout_set_width)(void *layout, int width);
  void (*pango_layout_set_wrap)(void *layout, int wrap);
  void (*pango_layout_set_ellipsize)(void *layout, int ellipsize);
  void (*pango_layout_set_alignment)(void *layout, int align);
  void (*pango_layout_get_pixel_size)(void *layout, int *w, int *h);
#ifdef KUAW_WITH_EXT
  int (*pango_layout_get_baseline)(void *layout); // 首行基线到顶边，单位是 1/1024 像素
#endif
  void *(*pango_attr_list_new)(void);
  void (*pango_attr_list_unref)(void *list);
  void (*pango_attr_list_insert)(void *list, PangoAttrHead *attr); // 属性归列表所有，不用再释放
  PangoAttrHead *(*pango_attr_foreground_new)(uint16_t r, uint16_t g, uint16_t b);
  PangoAttrHead *(*pango_attr_foreground_alpha_new)(uint16_t alpha);
  PangoAttrHead *(*pango_attr_background_new)(uint16_t r, uint16_t g, uint16_t b);
  PangoAttrHead *(*pango_attr_background_alpha_new)(uint16_t alpha);
  PangoAttrHead *(*pango_attr_weight_new)(int weight);
  PangoAttrHead *(*pango_attr_family_new)(const char *family);
  void (*pango_layout_set_attributes)(void *layout, void *list);

  // GTK4 / GDK4
  int (*gtk_init_check)(void);
  void *(*g_main_context_default)(void);
  int (*g_main_context_iteration)(void *ctx, int may_block);
  void *(*gtk_window_new)(void);
  void (*gtk_window_set_title)(void *win, const char *title);
  void (*gtk_window_set_default_size)(void *win, int w, int h);
  void (*gtk_window_set_child)(void *win, void *child);
  void (*gtk_window_present)(void *win);
  void (*gtk_window_destroy)(void *win);
  int (*gtk_widget_get_scale_factor)(void *w);
  int (*gtk_widget_get_width)(void *w);
  int (*gtk_widget_get_height)(void *w);
  void (*gtk_widget_queue_draw)(void *w);
  void (*gtk_widget_set_visible)(void *w, int vis);
  int (*gtk_widget_get_visible)(void *w);
  void (*gtk_widget_set_size_request)(void *w, int width, int height);
  int (*gtk_widget_grab_focus)(void *w);
  void (*gtk_widget_set_cursor_from_name)(void *w, const char *name);
  void (*gtk_widget_add_controller)(void *w, void *ctrl);
  void (*gtk_widget_insert_action_group)(void *w, const char *name, void *group);
  void (*gtk_widget_set_parent)(void *w, void *parent);
  void (*gtk_widget_unparent)(void *w);
  unsigned int (*gtk_widget_add_tick_callback)(void *w, GtkTickCallback cb, void *data, void *notify);
  void (*gtk_widget_realize)(void *w);
  void (*gtk_widget_measure)(void *w, int orientation, int for_size, int *min, int *nat, int *min_base, int *nat_base);
  void *(*gtk_overlay_new)(void);
  void (*gtk_overlay_set_child)(void *overlay, void *child);
  void (*gtk_overlay_add_overlay)(void *overlay, void *w);
  void *(*gtk_fixed_new)(void);
  void (*gtk_fixed_put)(void *fixed, void *w, double x, double y);
  void (*gtk_fixed_move)(void *fixed, void *w, double x, double y);
  void *(*gtk_drawing_area_new)(void);
  void (*gtk_drawing_area_set_draw_func)(void *area, GtkDrawingAreaDrawFunc fn, void *data, void *destroy);
  void *(*gtk_event_controller_motion_new)(void);
  void *(*gtk_gesture_click_new)(void);
  void (*gtk_gesture_single_set_button)(void *gesture, unsigned int btn);
  unsigned int (*gtk_gesture_single_get_current_button)(void *gesture);
  int (*gtk_event_controller_get_current_event_state)(void *controller);
  void *(*gtk_event_controller_scroll_new)(int flags);
  void *(*gtk_event_controller_key_new)(void);
  void *(*gtk_event_controller_get_current_event)(void *controller);
  unsigned int (*gdk_keyval_to_unicode)(unsigned int keyval);
  void *(*gtk_im_multicontext_new)(void);
  void (*gtk_im_context_set_client_widget)(void *im, void *widget);
  void (*gtk_im_context_focus_in)(void *im);
  void (*gtk_im_context_focus_out)(void *im);
  void (*gtk_im_context_reset)(void *im);
  int (*gtk_im_context_filter_keypress)(void *im, void *event);
  void (*gtk_im_context_get_preedit_string)(void *im, char **str, void **attrs, int *cursor);
  void (*gtk_im_context_set_cursor_location)(void *im, const void *rect);
  void *(*gtk_text_new)(void);
  void (*gtk_text_set_visibility)(void *t, int vis);
  void (*gtk_text_set_placeholder_text)(void *t, const char *ph);
  const char *(*gtk_editable_get_text)(void *ed);
  void (*gtk_editable_set_text)(void *ed, const char *s);
  void *(*gtk_text_view_new)(void);
  void *(*gtk_text_view_get_buffer)(void *tv);
  void (*gtk_text_buffer_set_text)(void *buf, const char *s, int len);
  void (*gtk_text_buffer_get_start_iter)(void *buf, GtkTextIterBuf *iter);
  void (*gtk_text_buffer_get_end_iter)(void *buf, GtkTextIterBuf *iter);
  char *(*gtk_text_buffer_get_text)(void *buf, const GtkTextIterBuf *start, const GtkTextIterBuf *end, int hidden);
  void *(*gdk_display_get_default)(void);
  void *(*gtk_css_provider_new)(void);
  void (*gtk_css_provider_load_from_data)(void *provider, const char *data, ptrdiff_t len);
  void (*gtk_style_context_add_provider_for_display)(void *display, void *provider, unsigned int priority);
  void (*gtk_widget_add_css_class)(void *w, const char *cls);
  void *(*gtk_widget_get_clipboard)(void *w);
  void (*gdk_clipboard_set_text)(void *clip, const char *text);
  void (*gdk_clipboard_read_text_async)(void *clip, void *cancellable, GAsyncReadyCallback cb, void *data);
  char *(*gdk_clipboard_read_text_finish)(void *clip, void *res, void **err);
  void *(*gtk_popover_menu_new_from_model)(void *model);
  void (*gtk_popover_set_pointing_to)(void *pop, const GdkRect *rect);
  void (*gtk_popover_set_has_arrow)(void *pop, int arrow);
  void (*gtk_popover_popup)(void *pop);

  // GTK 4.10+ GtkFileDialog (原生桥接 xdg-desktop-portal) + GTK 4.0+ GtkFileChooserNative 兜底
  void *(*gtk_file_dialog_new)(void);
  void (*gtk_file_dialog_set_title)(void *dlg, const char *title);
  void (*gtk_file_dialog_set_initial_name)(void *dlg, const char *name);
  void (*gtk_file_dialog_open)(void *dlg, void *parent, void *cancel, GAsyncReadyCallback cb, void *data);
  void *(*gtk_file_dialog_open_finish)(void *dlg, void *res, void **err);
  void (*gtk_file_dialog_open_multiple)(void *dlg, void *parent, void *cancel, GAsyncReadyCallback cb, void *data);
  void *(*gtk_file_dialog_open_multiple_finish)(void *dlg, void *res, void **err);
  void (*gtk_file_dialog_select_folder)(void *dlg, void *parent, void *cancel, GAsyncReadyCallback cb, void *data);
  void *(*gtk_file_dialog_select_folder_finish)(void *dlg, void *res, void **err);
  void (*gtk_file_dialog_save)(void *dlg, void *parent, void *cancel, GAsyncReadyCallback cb, void *data);
  void *(*gtk_file_dialog_save_finish)(void *dlg, void *res, void **err);
  void *(*gtk_file_chooser_native_new)(const char *title, void *parent, int action, const char *accept, const char *cancel);
  void (*gtk_native_dialog_show)(void *dlg);
  void *(*gtk_file_chooser_get_file)(void *chooser);
  void (*gtk_file_chooser_set_current_name)(void *chooser, const char *name);
  void (*gtk_window_minimize)(void *win);
  void (*gtk_window_unminimize)(void *win);
  void (*gtk_window_maximize)(void *win);
  void (*gtk_window_unmaximize)(void *win);
  int (*gtk_window_is_maximized)(void *win);
  void (*gtk_window_set_decorated)(void *win, int setting);
  void (*gtk_window_fullscreen)(void *win);
  void (*gtk_window_unfullscreen)(void *win);
  void (*gdk_display_beep)(void *display);
  int (*pango_layout_xy_to_index)(void *layout, int x, int y, int *index_, int *trailing);
  size_t (*gdk_file_list_get_type)(void);
  void *(*gdk_file_list_get_files)(const void *file_list);
  void (*g_slist_free)(void *list);
  void *(*gtk_drop_target_new)(size_t type, int actions);
  const void *(*g_value_get_boxed)(const void *value);
  int (*gtk_window_is_active)(void *win);

  // 托盘、全局热键和读屏（dbus.h、tray.h、hotkey.h、atspi.h）：GIO 的 D-Bus。全是可选的，缺了就当没有这个功能
  char *(*g_dbus_address_get_for_bus_sync)(int bus, void *cancel, void **err);
  void *(*g_dbus_connection_new_for_address_sync)(const char *addr, int flags, void *observer, void *cancel, void **err);
  int (*g_dbus_connection_close_sync)(void *conn, void *cancel, void **err);
  void *(*g_dbus_node_info_new_for_xml)(const char *xml, void **err);
  void *(*g_dbus_node_info_lookup_interface)(void *info, const char *name);
  unsigned int (*g_dbus_connection_register_object)(void *conn, const char *path, void *iface, const void *vtable, void *data, void *destroy, void **err);
  void (*g_dbus_connection_call)(void *conn, const char *bus, const char *path, const char *iface, const char *method, void *args, const void *reply_type, int flags, int timeout_ms, void *cancel, GAsyncReadyCallback cb, void *data);
  void *(*g_dbus_connection_call_finish)(void *conn, void *res, void **err);
  int (*g_dbus_connection_emit_signal)(void *conn, const char *dest, const char *path, const char *iface, const char *name, void *args, void **err);
  const char *(*g_dbus_connection_get_unique_name)(void *conn);
  void (*g_dbus_method_invocation_return_value)(void *inv, void *args);
  unsigned int (*g_bus_watch_name_on_connection)(void *conn, const char *name, int flags, void *appeared, void *vanished, void *data, void *destroy);
  void (*g_bus_unwatch_name)(unsigned int id);
  void *(*g_variant_parse)(const void *type, const char *text, const char *limit, const char **end, void **err);
  void (*g_variant_unref)(void *v);
  void *(*g_variant_get_child_value)(void *v, size_t i);
  size_t (*g_variant_n_children)(void *v);
  int (*g_variant_get_int32)(void *v);
  const char *(*g_variant_get_string)(void *v, size_t *len);
  void (*g_error_free)(void *err);
  unsigned int (*g_dbus_connection_signal_subscribe)(void *conn, const char *sender, const char *iface, const char *member, const char *path, const char *arg0, int flags, void *cb, void *data, void *destroy);
  void *(*g_variant_lookup_value)(void *dict, const char *key, const void *type);
  unsigned int (*g_variant_get_uint32)(void *v);
  unsigned int (*g_unix_fd_add)(int fd, int cond, int (*fn)(int fd, int cond, void *data), void *data);
  void (*g_bus_get)(int bus, void *cancel, GAsyncReadyCallback cb, void *data);
  void *(*g_bus_get_finish)(void *res, void **err);
  void (*g_dbus_connection_new_for_address)(const char *addr, int flags, void *observer, void *cancel, GAsyncReadyCallback cb, void *data);
  void *(*g_dbus_connection_new_for_address_finish)(void *res, void **err);
  unsigned int (*g_dbus_connection_register_subtree)(void *conn, const char *path, const void *vtable, int flags, void *data, void *destroy, void **err);
  void *(*g_dbus_interface_info_ref)(void *info);
  void (*g_dbus_method_invocation_return_dbus_error)(void *inv, const char *name, const char *msg);
  void *(*g_malloc0)(size_t n);
  void (*g_set_prgname)(const char *name);
  void (*gtk_window_set_startup_id)(void *win, const char *id);
  size_t (*gtk_text_get_type)(void);
  void *(*g_object_ref)(void *obj);
  void *(*g_object_new)(size_t type, const char *first, ...);
  void (*g_type_query)(size_t type, void *query);
  size_t (*g_type_register_static_simple)(size_t parent, const char *name, unsigned int class_size, void *class_init, unsigned int inst_size, void *inst_init, int flags);
  void (*g_type_add_interface_static)(size_t type, size_t iface, const void *info);
  size_t (*gtk_drawing_area_get_type)(void);
  size_t (*gtk_accessible_get_type)(void);                                                          // 4.10 起能自己实现
  void (*gtk_accessible_set_accessible_parent)(void *self, void *parent, void *next);               // 4.10
  void (*gtk_accessible_update_property)(void *self, int first, ...);
  void *(*gtk_at_spi_socket_new)(const char *bus_name, const char *path, void **err);               // 4.14
  int (*gtk_widget_translate_coordinates)(void *from, void *to, double x, double y, double *ox, double *oy);
  unsigned char *(*cairo_image_surface_get_data)(void *surf);
  int (*cairo_image_surface_get_stride)(void *surf);
  void (*cairo_surface_flush)(void *surf);
  void (*cairo_surface_mark_dirty)(void *surf);
} Gtk4Api;

#ifdef KUAW_TEST
void kuaw_linux_inject_gtk(const Gtk4Api *mock);
bool kuaw_linux_open(const char *title, int w, int h);
void kuaw_linux_shutdown(void);
bool kuaw_linux_sim_close(void);
#endif

#ifdef __cplusplus
}
#endif
