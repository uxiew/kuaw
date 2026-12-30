// CEF C API 的最小声明：只列出本插件碰得到的结构，编译时不需要 CEF 的头文件，也不链接 libcef。
// - 字段顺序照 CEF 官方头文件（BSD-3-Clause，Copyright (c) Marshall A. Greenblatt 及贡献者）在 API 版本 14000 下的展开结果；
//   没用到的成员只占位（void *），删一个或换个顺序，后面的函数指针就全部错位，一调就崩。
// - 官方保证同一个 API 版本的布局不变，所以 CEF 140 及以后、还支持 14000 的版本都能用。加载时用 cef_api_hash 核对，对不上就拒绝加载。
// - KUAW_CEF_DIR 指到带 include/ 的官方包时，m32 会把每个字段的偏移和官方头文件逐个比对。
#pragma once
#include <stddef.h>
#include <stdint.h>

#define KCEF_API_VERSION 14000
#if defined(_WIN32)
#define KCEF_API_HASH "a77810510fbf0ff5ee9768cf572941a9311c316c"
#elif defined(__APPLE__)
#define KCEF_API_HASH "a280e368310e8ea75a21dc7ba8f192657b7c8455"
#else
#define KCEF_API_HASH "a9f5630f5a4fd8f43e003aff6f8a2cba7bcff18f"
#endif

typedef uint16_t KCefChar; // UTF-16
typedef struct KCefStr {
  KCefChar *str;
  size_t length;
  void (*dtor)(KCefChar *);
} KCefStr;
typedef struct KCefStr8 {
  char *str;
  size_t length;
  void (*dtor)(char *);
} KCefStr8;

enum { KCEF_PID_BROWSER = 0, KCEF_PID_RENDERER = 1 };
enum { KCEF_KEY_RAWDOWN = 0, KCEF_KEY_UP = 2, KCEF_KEY_CHAR = 3 };
enum { KCEF_PET_VIEW = 0, KCEF_PET_POPUP = 1 };
enum { KCEF_STYLE_ALLOY = 2 };
enum { KCEF_ERR_ABORTED = -3 };
enum { KCEF_TT_RELOAD = 8, KCEF_TT_FORWARD_BACK = 0x01000000 };

#if defined(_WIN32)
typedef struct KCef_main_args { void *instance; } KCef_main_args;
#else
typedef struct KCef_main_args { int argc; char **argv; } KCef_main_args;
#endif

typedef struct KCef_base_ref_counted KCef_base_ref_counted;
typedef struct KCef_app KCef_app;
typedef struct KCef_browser_process_handler KCef_browser_process_handler;
typedef struct KCef_command_line KCef_command_line;
typedef struct KCef_client KCef_client;
typedef struct KCef_life_span_handler KCef_life_span_handler;
typedef struct KCef_load_handler KCef_load_handler;
typedef struct KCef_display_handler KCef_display_handler;
typedef struct KCef_render_handler KCef_render_handler;
typedef struct KCef_request_handler KCef_request_handler;
typedef struct KCef_resource_request_handler KCef_resource_request_handler;
typedef struct KCef_resource_handler KCef_resource_handler;
typedef struct KCef_context_menu_handler KCef_context_menu_handler;
typedef struct KCef_menu_model KCef_menu_model;
typedef struct KCef_browser KCef_browser;
typedef struct KCef_frame KCef_frame;
typedef struct KCef_browser_host KCef_browser_host;
typedef struct KCef_navigation_entry KCef_navigation_entry;
typedef struct KCef_dev_tools_message_observer KCef_dev_tools_message_observer;
typedef struct KCef_registration KCef_registration;
typedef struct KCef_process_message KCef_process_message;
typedef struct KCef_list_value KCef_list_value;
typedef struct KCef_dictionary_value KCef_dictionary_value;
typedef struct KCef_render_process_handler KCef_render_process_handler;
typedef struct KCef_v8_handler KCef_v8_handler;
typedef struct KCef_v8_context KCef_v8_context;
typedef struct KCef_v8_value KCef_v8_value;
typedef struct KCef_v8_exception KCef_v8_exception;
typedef struct KCef_request KCef_request;
typedef struct KCef_response KCef_response;

typedef struct KCef_range {
  uint32_t from;
  uint32_t to;
} KCef_range;

typedef struct KCef_rect {
  int x;
  int y;
  int width;
  int height;
} KCef_rect;

typedef struct KCef_window_info {
  size_t size;
#if defined(_WIN32)
  uint32_t ex_style;
#endif
  KCefStr window_name;
#if defined(_WIN32)
  uint32_t style;
#endif
  KCef_rect bounds;
#if defined(__APPLE__)
  int hidden;
#endif
  void *parent;
#if defined(_WIN32)
  void *menu;
#endif
  int windowless_rendering_enabled;
  int shared_texture_enabled;
  int external_begin_frame_enabled;
  void *window;
  int runtime_style;
} KCef_window_info;

typedef struct KCef_settings {
  size_t size;
  int no_sandbox;
  KCefStr browser_subprocess_path;
  KCefStr framework_dir_path;
  KCefStr main_bundle_path;
  int multi_threaded_message_loop;
  int external_message_pump;
  int windowless_rendering_enabled;
  int command_line_args_disabled;
  KCefStr cache_path;
  KCefStr root_cache_path;
  int persist_session_cookies;
  KCefStr user_agent;
  KCefStr user_agent_product;
  KCefStr locale;
  KCefStr log_file;
  int log_severity;
  int log_items;
  KCefStr javascript_flags;
  KCefStr resources_dir_path;
  KCefStr locales_dir_path;
  int remote_debugging_port;
  int uncaught_exception_stack_size;
  uint32_t background_color;
  KCefStr accept_language_list;
  KCefStr cookieable_schemes_list;
  int cookieable_schemes_exclude_defaults;
  KCefStr chrome_policy_id;
  int chrome_app_icon_id;
  int disable_signal_handlers;
} KCef_settings;

typedef struct KCef_browser_settings {
  size_t size;
  int windowless_frame_rate;
  KCefStr standard_font_family;
  KCefStr fixed_font_family;
  KCefStr serif_font_family;
  KCefStr sans_serif_font_family;
  KCefStr cursive_font_family;
  KCefStr fantasy_font_family;
  int default_font_size;
  int default_fixed_font_size;
  int minimum_font_size;
  int minimum_logical_font_size;
  KCefStr default_encoding;
  int remote_fonts;
  int javascript;
  int javascript_close_windows;
  int javascript_access_clipboard;
  int javascript_dom_paste;
  int image_loading;
  int image_shrink_standalone_to_fit;
  int text_area_resize;
  int tab_to_links;
  int local_storage;
  int databases_deprecated;
  int webgl;
  uint32_t background_color;
  int chrome_status_bubble;
  int chrome_zoom_bubble;
} KCef_browser_settings;

typedef struct KCef_key_event {
  size_t size;
  int type;
  uint32_t modifiers;
  int windows_key_code;
  int native_key_code;
  int is_system_key;
  KCefChar character;
  KCefChar unmodified_character;
  int focus_on_editable_field;
} KCef_key_event;

typedef struct KCef_mouse_event {
  int x;
  int y;
  uint32_t modifiers;
} KCef_mouse_event;

typedef struct KCef_composition_underline {
  size_t size;
  KCef_range range;
  uint32_t color;
  uint32_t background_color;
  int thick;
  int style;
} KCef_composition_underline;

typedef struct KCef_screen_info {
  size_t size;
  float device_scale_factor;
  int depth;
  int depth_per_component;
  int is_monochrome;
  KCef_rect rect;
  KCef_rect available_rect;
} KCef_screen_info;

struct KCef_base_ref_counted {
  size_t size;
  void (*add_ref)(KCef_base_ref_counted *self);
  int (*release)(KCef_base_ref_counted *self);
  int (*has_one_ref)(KCef_base_ref_counted *self);
  int (*has_at_least_one_ref)(KCef_base_ref_counted *self);
};

struct KCef_app {
  KCef_base_ref_counted base;
  void (*on_before_command_line_processing)(KCef_app *self, const KCefStr *process_type, KCef_command_line *command_line);
  void *on_register_custom_schemes, *get_resource_bundle_handler;
  KCef_browser_process_handler *(*get_browser_process_handler)(KCef_app *self);
  KCef_render_process_handler *(*get_render_process_handler)(KCef_app *self);
};

struct KCef_browser_process_handler {
  KCef_base_ref_counted base;
  void *on_register_custom_preferences, *on_context_initialized;
  void (*on_before_child_process_launch)(KCef_browser_process_handler *self, KCef_command_line *command_line);
  void *on_already_running_app_relaunch;
  void (*on_schedule_message_pump_work)(KCef_browser_process_handler *self, int64_t delay_ms);
  void *get_default_client, *get_default_request_context_handler;
};

struct KCef_command_line {
  KCef_base_ref_counted base;
  void *is_valid, *is_read_only, *copy, *init_from_argv, *init_from_string, *reset, *get_argv, *get_command_line_string, *get_program, *set_program,
      *has_switches;
  int (*has_switch)(KCef_command_line *self, const KCefStr *name);
  void *get_switch_value, *get_switches;
  void (*append_switch)(KCef_command_line *self, const KCefStr *name);
  void (*append_switch_with_value)(KCef_command_line *self, const KCefStr *name, const KCefStr *value);
  void *has_arguments, *get_arguments, *append_argument, *prepend_wrapper;
};

struct KCef_client {
  KCef_base_ref_counted base;
  void *get_audio_handler, *get_command_handler;
  KCef_context_menu_handler *(*get_context_menu_handler)(KCef_client *self);
  void *get_dialog_handler;
  KCef_display_handler *(*get_display_handler)(KCef_client *self);
  void *get_download_handler, *get_drag_handler, *get_find_handler, *get_focus_handler, *get_frame_handler, *get_permission_handler,
      *get_jsdialog_handler, *get_keyboard_handler;
  KCef_life_span_handler *(*get_life_span_handler)(KCef_client *self);
  KCef_load_handler *(*get_load_handler)(KCef_client *self);
  void *get_print_handler;
  KCef_render_handler *(*get_render_handler)(KCef_client *self);
  KCef_request_handler *(*get_request_handler)(KCef_client *self);
  int (*on_process_message_received)(KCef_client *self, KCef_browser *browser, KCef_frame *frame, int source_process, KCef_process_message *message);
};

struct KCef_life_span_handler {
  KCef_base_ref_counted base;
  int (*on_before_popup)(KCef_life_span_handler *self, KCef_browser *browser, KCef_frame *frame, int popup_id, const KCefStr *target_url, const KCefStr *target_frame_name, int target_disposition, int user_gesture, const void *popupFeatures, KCef_window_info *windowInfo, KCef_client **client, KCef_browser_settings *settings, KCef_dictionary_value **extra_info, int *no_javascript_access);
  void *on_before_popup_aborted, *on_before_dev_tools_popup;
  void (*on_after_created)(KCef_life_span_handler *self, KCef_browser *browser);
  int (*do_close)(KCef_life_span_handler *self, KCef_browser *browser);
  void (*on_before_close)(KCef_life_span_handler *self, KCef_browser *browser);
};

struct KCef_load_handler {
  KCef_base_ref_counted base;
  void (*on_loading_state_change)(KCef_load_handler *self, KCef_browser *browser, int isLoading, int canGoBack, int canGoForward);
  void (*on_load_start)(KCef_load_handler *self, KCef_browser *browser, KCef_frame *frame, int transition_type);
  void (*on_load_end)(KCef_load_handler *self, KCef_browser *browser, KCef_frame *frame, int httpStatusCode);
  void (*on_load_error)(KCef_load_handler *self, KCef_browser *browser, KCef_frame *frame, int errorCode, const KCefStr *errorText, const KCefStr *failedUrl);
};

struct KCef_display_handler {
  KCef_base_ref_counted base;
  void (*on_address_change)(KCef_display_handler *self, KCef_browser *browser, KCef_frame *frame, const KCefStr *url);
  void (*on_title_change)(KCef_display_handler *self, KCef_browser *browser, const KCefStr *title);
  void *on_favicon_urlchange, *on_fullscreen_mode_change, *on_tooltip, *on_status_message, *on_console_message, *on_auto_resize,
      *on_loading_progress_change;
  int (*on_cursor_change)(KCef_display_handler *self, KCef_browser *browser, void *cursor, int type, const void *custom_cursor_info);
  void *on_media_access_change, *on_contents_bounds_change, *get_root_window_screen_rect;
};

struct KCef_render_handler {
  KCef_base_ref_counted base;
  void *get_accessibility_handler, *get_root_screen_rect;
  void (*get_view_rect)(KCef_render_handler *self, KCef_browser *browser, KCef_rect *rect);
  void *get_screen_point;
  int (*get_screen_info)(KCef_render_handler *self, KCef_browser *browser, KCef_screen_info *screen_info);
  void (*on_popup_show)(KCef_render_handler *self, KCef_browser *browser, int show);
  void (*on_popup_size)(KCef_render_handler *self, KCef_browser *browser, const KCef_rect *rect);
  void (*on_paint)(KCef_render_handler *self, KCef_browser *browser, int type, size_t dirtyRectsCount, KCef_rect const *dirtyRects, const void *buffer, int width, int height);
  void *on_accelerated_paint, *get_touch_handle_size, *on_touch_handle_state_changed, *start_dragging, *update_drag_cursor, *on_scroll_offset_changed;
  void (*on_ime_composition_range_changed)(KCef_render_handler *self, KCef_browser *browser, const KCef_range *selected_range, size_t character_boundsCount, KCef_rect const *character_bounds);
  void *on_text_selection_changed, *on_virtual_keyboard_requested;
};

struct KCef_request_handler {
  KCef_base_ref_counted base;
  void *on_before_browse, *on_open_urlfrom_tab;
  KCef_resource_request_handler *(*get_resource_request_handler)(KCef_request_handler *self, KCef_browser *browser, KCef_frame *frame, KCef_request *request, int is_navigation, int is_download, const KCefStr *request_initiator, int *disable_default_handling);
  void *get_auth_credentials, *on_certificate_error, *on_select_client_certificate, *on_render_view_ready, *on_render_process_unresponsive,
      *on_render_process_responsive;
  void (*on_render_process_terminated)(KCef_request_handler *self, KCef_browser *browser, int status, int error_code, const KCefStr *error_string);
  void *on_document_available_in_main_frame;
};

struct KCef_resource_request_handler {
  KCef_base_ref_counted base;
  void *get_cookie_access_filter, *on_before_resource_load;
  KCef_resource_handler *(*get_resource_handler)(KCef_resource_request_handler *self, KCef_browser *browser, KCef_frame *frame, KCef_request *request);
  void *on_resource_redirect, *on_resource_response, *get_resource_response_filter, *on_resource_load_complete, *on_protocol_execution;
};

struct KCef_resource_handler {
  KCef_base_ref_counted base;
  int (*open)(KCef_resource_handler *self, KCef_request *request, int *handle_request, void *callback);
  void *process_request;
  void (*get_response_headers)(KCef_resource_handler *self, KCef_response *response, int64_t *response_length, KCefStr *redirectUrl);
  void *skip;
  int (*read)(KCef_resource_handler *self, void *data_out, int bytes_to_read, int *bytes_read, void *callback);
  void *read_response;
  void (*cancel)(KCef_resource_handler *self);
};

struct KCef_context_menu_handler {
  KCef_base_ref_counted base;
  void (*on_before_context_menu)(KCef_context_menu_handler *self, KCef_browser *browser, KCef_frame *frame, void *params, KCef_menu_model *model);
  void *run_context_menu, *on_context_menu_command, *on_context_menu_dismissed, *run_quick_menu, *on_quick_menu_command, *on_quick_menu_dismissed;
};

struct KCef_menu_model {
  KCef_base_ref_counted base;
  void *is_sub_menu;
  int (*clear)(KCef_menu_model *self);
  void *get_count, *add_separator, *add_item, *add_check_item, *add_radio_item, *add_sub_menu, *insert_separator_at, *insert_item_at,
      *insert_check_item_at, *insert_radio_item_at, *insert_sub_menu_at, *remove, *remove_at, *get_index_of, *get_command_id_at, *set_command_id_at,
      *get_label, *get_label_at, *set_label, *set_label_at, *get_type, *get_type_at, *get_group_id, *get_group_id_at, *set_group_id, *set_group_id_at,
      *get_sub_menu, *get_sub_menu_at, *is_visible, *is_visible_at, *set_visible, *set_visible_at, *is_enabled, *is_enabled_at, *set_enabled,
      *set_enabled_at, *is_checked, *is_checked_at, *set_checked, *set_checked_at, *has_accelerator, *has_accelerator_at, *set_accelerator,
      *set_accelerator_at, *remove_accelerator, *remove_accelerator_at, *get_accelerator, *get_accelerator_at, *set_color, *set_color_at, *get_color,
      *get_color_at, *set_font_list, *set_font_list_at;
};

struct KCef_browser {
  KCef_base_ref_counted base;
  void *is_valid;
  KCef_browser_host *(*get_host)(KCef_browser *self);
  int (*can_go_back)(KCef_browser *self);
  void (*go_back)(KCef_browser *self);
  int (*can_go_forward)(KCef_browser *self);
  void (*go_forward)(KCef_browser *self);
  void *is_loading;
  void (*reload)(KCef_browser *self);
  void *reload_ignore_cache, *stop_load;
  int (*get_identifier)(KCef_browser *self);
  void *is_same, *is_popup, *has_document;
  KCef_frame *(*get_main_frame)(KCef_browser *self);
  void *get_focused_frame, *get_frame_by_identifier, *get_frame_by_name, *get_frame_count, *get_frame_identifiers, *get_frame_names;
};

struct KCef_frame {
  KCef_base_ref_counted base;
  void *is_valid;
  void (*undo)(KCef_frame *self);
  void (*redo)(KCef_frame *self);
  void (*cut)(KCef_frame *self);
  void (*copy)(KCef_frame *self);
  void (*paste)(KCef_frame *self);
  void *paste_and_match_style, *del;
  void (*select_all)(KCef_frame *self);
  void *view_source, *get_source, *get_text, *load_request;
  void (*load_url)(KCef_frame *self, const KCefStr *url);
  void (*execute_java_script)(KCef_frame *self, const KCefStr *code, const KCefStr *script_url, int start_line);
  int (*is_main)(KCef_frame *self);
  void *is_focused, *get_name, *get_identifier, *get_parent;
  KCefStr *(*get_url)(KCef_frame *self);
  void *get_browser;
  KCef_v8_context *(*get_v8_context)(KCef_frame *self);
  void *visit_dom, *create_urlrequest;
  void (*send_process_message)(KCef_frame *self, int target_process, KCef_process_message *message);
};

struct KCef_browser_host {
  KCef_base_ref_counted base;
  void *get_browser;
  void (*close_browser)(KCef_browser_host *self, int force_close);
  void *try_close_browser, *is_ready_to_be_closed;
  void (*set_focus)(KCef_browser_host *self, int focus);
  void *(*get_window_handle)(KCef_browser_host *self);
  void *get_opener_window_handle, *get_opener_identifier, *has_view, *get_client, *get_request_context, *can_zoom, *zoom, *get_default_zoom_level,
      *get_zoom_level, *set_zoom_level, *run_file_dialog, *start_download, *download_image, *print, *print_to_pdf, *find, *stop_finding,
      *show_dev_tools, *close_dev_tools, *has_dev_tools, *send_dev_tools_message;
  int (*execute_dev_tools_method)(KCef_browser_host *self, int message_id, const KCefStr *method, KCef_dictionary_value *params);
  KCef_registration *(*add_dev_tools_message_observer)(KCef_browser_host *self, KCef_dev_tools_message_observer *observer);
  void *get_navigation_entries, *replace_misspelling, *add_word_to_dictionary, *is_window_rendering_disabled;
  void (*was_resized)(KCef_browser_host *self);
  void (*was_hidden)(KCef_browser_host *self, int hidden);
  void (*notify_screen_info_changed)(KCef_browser_host *self);
  void (*invalidate)(KCef_browser_host *self, int type);
  void *send_external_begin_frame;
  void (*send_key_event)(KCef_browser_host *self, const KCef_key_event *event);
  void (*send_mouse_click_event)(KCef_browser_host *self, const KCef_mouse_event *event, int type, int mouseUp, int clickCount);
  void (*send_mouse_move_event)(KCef_browser_host *self, const KCef_mouse_event *event, int mouseLeave);
  void (*send_mouse_wheel_event)(KCef_browser_host *self, const KCef_mouse_event *event, int deltaX, int deltaY);
  void *send_touch_event, *send_capture_lost_event, *notify_move_or_resize_started, *get_windowless_frame_rate, *set_windowless_frame_rate;
  void (*ime_set_composition)(KCef_browser_host *self, const KCefStr *text, size_t underlinesCount, KCef_composition_underline const *underlines, const KCef_range *replacement_range, const KCef_range *selection_range);
  void (*ime_commit_text)(KCef_browser_host *self, const KCefStr *text, const KCef_range *replacement_range, int relative_cursor_pos);
  void (*ime_finish_composing_text)(KCef_browser_host *self, int keep_selection);
  void (*ime_cancel_composition)(KCef_browser_host *self);
  void *drag_target_drag_enter, *drag_target_drag_over, *drag_target_drag_leave, *drag_target_drop, *drag_source_ended_at,
      *drag_source_system_drag_ended;
  KCef_navigation_entry *(*get_visible_navigation_entry)(KCef_browser_host *self);
  void *set_accessibility_state, *set_auto_resize_enabled, *set_audio_muted, *is_audio_muted, *is_fullscreen, *exit_fullscreen,
      *can_execute_chrome_command, *execute_chrome_command, *is_render_process_unresponsive, *get_runtime_style;
};

struct KCef_dev_tools_message_observer {
  KCef_base_ref_counted base;
  void *on_dev_tools_message;
  void (*on_dev_tools_method_result)(KCef_dev_tools_message_observer *self, KCef_browser *browser, int message_id, int success, const void *result, size_t result_size);
  void *on_dev_tools_event, *on_dev_tools_agent_attached, *on_dev_tools_agent_detached;
};

struct KCef_registration {
  KCef_base_ref_counted base;
};

struct KCef_navigation_entry {
  KCef_base_ref_counted base;
  void *is_valid, *get_url, *get_display_url, *get_original_url;
  KCefStr *(*get_title)(KCef_navigation_entry *self);
  void *get_transition_type, *has_post_data, *get_completion_time, *get_http_status_code, *get_sslstatus;
};

struct KCef_process_message {
  KCef_base_ref_counted base;
  void *is_valid, *is_read_only, *copy;
  KCefStr *(*get_name)(KCef_process_message *self);
  KCef_list_value *(*get_argument_list)(KCef_process_message *self);
  void *get_shared_memory_region;
};

struct KCef_list_value {
  KCef_base_ref_counted base;
  void *is_valid, *is_owned, *is_read_only, *is_same, *is_equal, *copy;
  int (*set_size)(KCef_list_value *self, size_t size);
  void *get_size, *clear, *remove, *get_type, *get_value, *get_bool;
  int (*get_int)(KCef_list_value *self, size_t index);
  void *get_double;
  KCefStr *(*get_string)(KCef_list_value *self, size_t index);
  void *get_binary, *get_dictionary, *get_list, *set_value, *set_null, *set_bool;
  int (*set_int)(KCef_list_value *self, size_t index, int value);
  void *set_double;
  int (*set_string)(KCef_list_value *self, size_t index, const KCefStr *value);
  void *set_binary, *set_dictionary, *set_list;
};

struct KCef_dictionary_value {
  KCef_base_ref_counted base;
  void *is_valid, *is_owned, *is_read_only, *is_same, *is_equal, *copy, *get_size, *clear, *has_key, *get_keys, *remove, *get_type, *get_value,
      *get_bool, *get_int, *get_double;
  KCefStr *(*get_string)(KCef_dictionary_value *self, const KCefStr *key);
  void *get_binary, *get_dictionary, *get_list, *set_value, *set_null, *set_bool, *set_int, *set_double;
  int (*set_string)(KCef_dictionary_value *self, const KCefStr *key, const KCefStr *value);
  void *set_binary, *set_dictionary, *set_list;
};

struct KCef_render_process_handler {
  KCef_base_ref_counted base;
  void *on_web_kit_initialized;
  void (*on_browser_created)(KCef_render_process_handler *self, KCef_browser *browser, KCef_dictionary_value *extra_info);
  void (*on_browser_destroyed)(KCef_render_process_handler *self, KCef_browser *browser);
  void *get_load_handler;
  void (*on_context_created)(KCef_render_process_handler *self, KCef_browser *browser, KCef_frame *frame, KCef_v8_context *context);
  void *on_context_released, *on_uncaught_exception, *on_focused_node_changed;
  int (*on_process_message_received)(KCef_render_process_handler *self, KCef_browser *browser, KCef_frame *frame, int source_process, KCef_process_message *message);
};

struct KCef_v8_handler {
  KCef_base_ref_counted base;
  int (*execute)(KCef_v8_handler *self, const KCefStr *name, KCef_v8_value *object, size_t argumentsCount, KCef_v8_value *const *arguments, KCef_v8_value **retval, KCefStr *exception);
};

struct KCef_v8_context {
  KCef_base_ref_counted base;
  void *get_task_runner, *is_valid, *get_browser;
  KCef_frame *(*get_frame)(KCef_v8_context *self);
  KCef_v8_value *(*get_global)(KCef_v8_context *self);
  int (*enter)(KCef_v8_context *self);
  int (*exit)(KCef_v8_context *self);
  void *is_same;
  int (*eval)(KCef_v8_context *self, const KCefStr *code, const KCefStr *script_url, int start_line, KCef_v8_value **retval, KCef_v8_exception **exception);
};

struct KCef_v8_value {
  KCef_base_ref_counted base;
  void *is_valid, *is_undefined, *is_null, *is_bool, *is_int, *is_uint, *is_double, *is_date;
  int (*is_string)(KCef_v8_value *self);
  void *is_object, *is_array, *is_array_buffer, *is_function, *is_promise, *is_same, *get_bool_value, *get_int_value, *get_uint_value,
      *get_double_value, *get_date_value;
  KCefStr *(*get_string_value)(KCef_v8_value *self);
  void *is_user_created, *has_exception, *get_exception, *clear_exception, *will_rethrow_exceptions, *set_rethrow_exceptions, *has_value_bykey,
      *has_value_byindex;
  int (*delete_value_bykey)(KCef_v8_value *self, const KCefStr *key);
  void *delete_value_byindex, *get_value_bykey, *get_value_byindex;
  int (*set_value_bykey)(KCef_v8_value *self, const KCefStr *key, KCef_v8_value *value, int attribute);
  void *set_value_byindex, *set_value_byaccessor, *get_keys, *set_user_data, *get_user_data, *get_externally_allocated_memory,
      *adjust_externally_allocated_memory, *get_array_length, *get_array_buffer_release_callback, *neuter_array_buffer, *get_array_buffer_byte_length,
      *get_array_buffer_data, *get_function_name, *get_function_handler, *execute_function, *execute_function_with_context, *resolve_promise,
      *reject_promise;
};

struct KCef_v8_exception {
  KCef_base_ref_counted base;
  KCefStr *(*get_message)(KCef_v8_exception *self);
  void *get_source_line, *get_script_resource_name, *get_line_number, *get_start_position, *get_end_position, *get_start_column, *get_end_column;
};

struct KCef_request {
  KCef_base_ref_counted base;
  void *is_read_only;
  KCefStr *(*get_url)(KCef_request *self);
  void *set_url, *get_method, *set_method, *set_referrer, *get_referrer_url, *get_referrer_policy, *get_post_data, *set_post_data, *get_header_map,
      *set_header_map, *get_header_by_name, *set_header_by_name, *set, *get_flags, *set_flags, *get_first_party_for_cookies,
      *set_first_party_for_cookies, *get_resource_type;
  int (*get_transition_type)(KCef_request *self);
  void *get_identifier;
};

struct KCef_response {
  KCef_base_ref_counted base;
  void *is_read_only, *get_error, *set_error, *get_status;
  void (*set_status)(KCef_response *self, int status);
  void *get_status_text, *set_status_text, *get_mime_type;
  void (*set_mime_type)(KCef_response *self, const KCefStr *mimeType);
  void *get_charset;
  void (*set_charset)(KCef_response *self, const KCefStr *charset);
  void *get_header_by_name, *set_header_by_name, *get_header_map, *set_header_map, *get_url, *set_url;
};
