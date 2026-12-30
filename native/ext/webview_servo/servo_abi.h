// Servo 嵌入接口（上游 ffi/capi，由 cbindgen 生成 C 头文件）的最小声明和运行时加载。不含也不链接任何 Servo 代码，编译不需要 Rust。
// 签名照 servo/servo 仓库抄录：
//   - 必备的一组：v0.9.0（2026-12-11）就有；
//   - 可选的一组：v0.9.0 发布分支没有，之后的 main 才加上（执行 JS 是 #49331，2026-12-07 合入 main）。缺了就关掉对应功能并说明原因，不假装能用。
// 上游的函数收到空指针会 panic 并结束进程，所以调用前必须自己检查。
#pragma once
#include "../ext_num.h"

typedef struct SvBuilder SvBuilder;
typedef struct SvOptions SvOptions;
typedef struct SvPrefs SvPrefs;
typedef struct SvServo SvServo;
typedef struct SvContext SvContext;
typedef struct SvRefresh SvRefresh;
typedef struct SvViewBuilder SvViewBuilder;
typedef struct SvView SvView;
typedef struct SvValue SvValue;
typedef struct SvRequest SvRequest;
typedef struct SvResponse SvResponse;

typedef struct SvWaker { void (*wake)(void); } SvWaker; // 会从 Servo 的内部线程调过来

enum { SV_LOAD_STARTED = 0, SV_LOAD_HEAD_PARSED = 1, SV_LOAD_COMPLETE = 2, SV_LOAD_STOPPED = 3 };
enum { SV_JS_NULL = 1, SV_JS_STRING = 4 };
enum { SV_MOD_ALT = 1 << 0, SV_MOD_CTRL = 1 << 3, SV_MOD_META = 1 << 6, SV_MOD_SHIFT = 1 << 9 };

// v0.9.0 只有前三项，之后的版本多了第四项。这里总按四项传、第四项填 NULL：三种调用约定（SysV、Win64、AAPCS64）下，
// 只认三项的旧库都只读前三项，多出来的不影响
typedef struct SvDelegate {
  void *user_data;
  void (*load_status)(SvView *, int32_t status, void *);
  void (*new_frame)(SvView *, void *);
  void (*input_handled)(SvView *, uint64_t id, uint32_t result, void *);
} SvDelegate;

static struct {
  void *lib;
  // ---- 必备 ----
  SvBuilder *(*builder_create)(void);
  void (*builder_set_waker)(SvBuilder *, SvWaker);
  void (*builder_set_options)(SvBuilder *, SvOptions *);
  void (*builder_set_prefs)(SvBuilder *, SvPrefs *);
  SvServo *(*builder_build)(SvBuilder *);
  SvOptions *(*options_create)(void);
  void (*options_set_multiprocess)(SvOptions *, bool);
  SvPrefs *(*prefs_create)(void);
  void (*prefs_set_string)(SvPrefs *, const char *, const char *);
  void (*servo_free)(SvServo *);
  void (*spin)(SvServo *);
  SvRefresh *(*refresh_create)(void *, void (*)(void *));
  void (*refresh_start_frame)(SvRefresh *);
  void (*refresh_free)(SvRefresh *);
  SvContext *(*context_create)(uint32_t, uint32_t, SvRefresh *);
  SvViewBuilder *(*vb_create)(SvServo *, SvContext *); // 连 context 一起拿走
  int32_t (*vb_set_url)(SvViewBuilder *, const char *);
  void (*vb_set_delegate)(SvViewBuilder *, SvDelegate);
  SvView *(*vb_build)(SvViewBuilder *);
  void (*view_paint)(SvView *);
  void (*view_set_scale)(SvView *, float);
  void (*view_resize)(SvView *, uint32_t, uint32_t);
  int32_t (*view_load)(SvView *, const char *);
  void (*view_shot)(SvView *, void (*)(const uint8_t *, uint32_t, uint32_t, int32_t, void *), void *);
  void (*view_free)(SvView *);
  // ---- 可选 ----
  void (*eval)(SvView *, const char *, void (*)(const SvValue *, int32_t, void *), void *);
  int32_t (*js_kind)(const SvValue *);
  const char *(*js_string)(const SvValue *, size_t *);
  int32_t (*add_protocol)(SvBuilder *, const char *, void (*)(const SvRequest *, SvResponse *, void *), void *, bool);
  uint64_t (*mouse_move)(SvView *, float, float);
  uint64_t (*mouse_button)(SvView *, int, int16_t, float, float);
  uint64_t (*wheel)(SvView *, double, double, double, int, float, float);
  uint64_t (*keyboard)(SvView *, int, const char *, const char *, uint32_t);
} V;

#ifndef _WIN32
#include <dlfcn.h>
#endif
static void *sv_sym(void *lib, const char *name) {
#ifdef _WIN32
  FARPROC f = GetProcAddress((HMODULE)lib, name);
  void *p;
  memcpy(&p, &f, sizeof p);
  return p;
#else
  return dlsym(lib, name);
#endif
}
static bool sv_load(const char *path, char *why, size_t cap) { // path 必须是绝对路径，由调用方保证
  if (V.lib) return true;
#ifdef _WIN32
  wchar_t w[1200];
  void *lib = NULL;
  if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1200) > 0) {
    for (wchar_t *p = w; *p; p++)
      if (*p == L'/') *p = L'\\';
    lib = (void *)LoadLibraryExW(w, NULL, LOAD_WITH_ALTERED_SEARCH_PATH); // libEGL 等伴随库从它旁边找
  }
  if (!lib) snprintf(why, cap, "加载 %s 失败（错误码 %lu）", path, (unsigned long)GetLastError());
#else
  void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!lib) {
    const char *e = dlerror();
    snprintf(why, cap, "加载 %s 失败：%s", path, e ? e : "原因不明");
  }
#endif
  if (!lib) return false;
  const struct { void *at; const char *name; bool must; } T[] = {
    {&V.builder_create, "servo_builder_create", true},
    {&V.builder_set_waker, "servo_builder_set_event_loop_waker", true},
    {&V.builder_set_options, "servo_builder_set_options", true},
    {&V.builder_set_prefs, "servo_builder_set_preferences", true},
    {&V.builder_build, "servo_builder_build", true},
    {&V.options_create, "servo_options_create", true},
    {&V.options_set_multiprocess, "servo_options_set_multiprocess", true},
    {&V.prefs_create, "servo_preferences_create", true},
    {&V.prefs_set_string, "servo_preferences_set_string", true},
    {&V.servo_free, "servo_free", true},
    {&V.spin, "servo_spin_event_loop", true},
    {&V.refresh_create, "servo_refresh_driver_create", true},
    {&V.refresh_start_frame, "servo_refresh_driver_start_frame", true},
    {&V.refresh_free, "servo_refresh_driver_free", true},
    {&V.context_create, "servo_rendering_context_create_software_with_refresh_driver", true},
    {&V.vb_create, "servo_webview_builder_create", true},
    {&V.vb_set_url, "servo_webview_builder_set_url", true},
    {&V.vb_set_delegate, "servo_webview_builder_set_delegate", true},
    {&V.vb_build, "servo_webview_builder_build", true},
    {&V.view_paint, "servo_webview_paint", true},
    {&V.view_set_scale, "servo_webview_set_hidpi_scale_factor", true},
    {&V.view_resize, "servo_webview_resize", true},
    {&V.view_load, "servo_webview_load", true},
    {&V.view_shot, "servo_webview_take_screenshot", true},
    {&V.view_free, "servo_webview_free", true},
    {&V.eval, "servo_webview_evaluate_javascript", false},
    {&V.js_kind, "servo_js_value_kind", false},
    {&V.js_string, "servo_js_value_string", false},
    {&V.add_protocol, "servo_builder_add_protocol_handler", false},
    {&V.mouse_move, "servo_webview_notify_mouse_move", false},
    {&V.mouse_button, "servo_webview_notify_mouse_button", false},
    {&V.wheel, "servo_webview_notify_wheel", false},
    {&V.keyboard, "servo_webview_notify_keyboard", false},
  };
  for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
    void *f = sv_sym(lib, T[i].name);
    if (!f && T[i].must) {
      snprintf(why, cap, "%s 里没有 %s：要 Servo 0.9.0 或更新版本用 ffi/capi 编出来的动态库", path, T[i].name);
      return false; // 不卸载：它可能已经起了线程
    }
    memcpy(T[i].at, &f, sizeof f);
  }
  if (!V.js_kind || !V.js_string) V.eval = NULL; // 三个要一起有才用得上
  V.lib = lib;
  return true;
}
