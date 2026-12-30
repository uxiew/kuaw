// 插件（浏览器主进程）和 kuaw-cef-helper（子进程）共用：运行时加载 libcef、字符串转换、引用计数。
#pragma once
#include "../ext_num.h"
#include "cef_abi.h"

#ifdef _WIN32
#define KCEF_LIB_REL "libcef.dll"
#else
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#define KCEF_LIB_REL "Chromium Embedded Framework.framework/Chromium Embedded Framework"
#else
#define KCEF_LIB_REL "libcef.so"
#endif
#endif

static struct {
  void *lib;
  const char *(*api_hash)(int version, int entry);
  int (*execute_process)(const KCef_main_args *, KCef_app *, void *);
  int (*initialize)(const KCef_main_args *, const KCef_settings *, KCef_app *, void *);
  void (*shutdown)(void);
  void (*do_message_loop_work)(void);
  int (*to_utf16)(const char *, size_t, KCefStr *);
  int (*to_utf8)(const KCefChar *, size_t, KCefStr8 *);
  void (*clear16)(KCefStr *);
  void (*clear8)(KCefStr8 *);
  void (*userfree16)(KCefStr *);
  KCef_browser *(*create_browser)(const KCef_window_info *, KCef_client *, const KCefStr *, const KCef_browser_settings *, KCef_dictionary_value *, void *);
  KCef_process_message *(*message_create)(const KCefStr *);
  KCef_dictionary_value *(*dict_create)(void);
  KCef_v8_context *(*v8_current)(void);
  KCef_v8_value *(*v8_function)(const KCefStr *, KCef_v8_handler *);
} C;

#ifdef _WIN32
static bool kcef_wide(const char *u8, wchar_t *out, int cap) { return MultiByteToWideChar(CP_UTF8, 0, u8, -1, out, cap) > 0; }
static bool kcef_file(const char *path) {
  wchar_t w[1024];
  DWORD a = kcef_wide(path, w, 1024) ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool kcef_abs(const char *p) { return (p[0] && p[1] == ':' && (p[2] == '\\' || p[2] == '/')) || (p[0] == '\\' && p[1] == '\\'); }
#else
static bool kcef_file(const char *path) {
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}
static bool kcef_abs(const char *p) { return p[0] == '/'; }
#endif

/** dir 必须是绝对路径。只按完整路径加载，不走系统的搜索顺序：当前目录里放一个同名的库劫持不了 */
static bool kcef_load(const char *dir, char *why, size_t cap) {
  if (C.lib) return true;
  char path[1200];
  snprintf(path, sizeof path, "%s/%s", dir, KCEF_LIB_REL);
  if (!kcef_abs(dir) || !kcef_file(path)) {
    snprintf(why, cap, "找不到 %s", path);
    return false;
  }
#ifdef _WIN32
  wchar_t w[1200];
  for (char *p = path; *p; p++)
    if (*p == '/') *p = '\\'; // LOAD_WITH_ALTERED_SEARCH_PATH 只认反斜杠，用了正斜杠它旁边的 DLL 就找不到
  HMODULE lib = kcef_wide(path, w, 1200) ? LoadLibraryExW(w, NULL, LOAD_WITH_ALTERED_SEARCH_PATH) : NULL;
  if (!lib) snprintf(why, cap, "加载 %s 失败（错误码 %lu）", path, (unsigned long)GetLastError());
#define SYM(field, name) \
  do { FARPROC f_ = lib ? GetProcAddress(lib, name) : NULL; memcpy(&C.field, &f_, sizeof f_); if (lib && !f_) miss = name; } while (0)
#else
  void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!lib) {
    const char *e = dlerror();
    snprintf(why, cap, "加载 %s 失败：%s", path, e ? e : "原因不明");
  }
#define SYM(field, name) \
  do { void *f_ = lib ? dlsym(lib, name) : NULL; memcpy(&C.field, &f_, sizeof f_); if (lib && !f_) miss = name; } while (0)
#endif
  if (!lib) return false;
  const char *miss = NULL;
  SYM(api_hash, "cef_api_hash");
  SYM(execute_process, "cef_execute_process");
  SYM(initialize, "cef_initialize");
  SYM(shutdown, "cef_shutdown");
  SYM(do_message_loop_work, "cef_do_message_loop_work");
  SYM(to_utf16, "cef_string_utf8_to_utf16");
  SYM(to_utf8, "cef_string_utf16_to_utf8");
  SYM(clear16, "cef_string_utf16_clear");
  SYM(clear8, "cef_string_utf8_clear");
  SYM(userfree16, "cef_string_userfree_utf16_free");
  SYM(create_browser, "cef_browser_host_create_browser_sync");
  SYM(message_create, "cef_process_message_create");
  SYM(dict_create, "cef_dictionary_value_create");
  SYM(v8_current, "cef_v8_context_get_current_context");
  SYM(v8_function, "cef_v8_value_create_function");
#undef SYM
  if (miss) {
    snprintf(why, cap, "%s 里没有 %s，这不是能用的 libcef", path, miss);
    return false; // 不卸载：Chromium 的库卸了会崩
  }
  // 必须是第一个调用：它同时告诉 libcef 我们是按哪个版本的布局编译的
  const char *h = C.api_hash(KCEF_API_VERSION, 0);
  if (!h || strcmp(h, KCEF_API_HASH) != 0) {
    snprintf(why, cap, "%s 不支持 CEF API %d（要 CEF 140 或更新、且还兼容这个版本的）。用 fetch-cef 取锁定的版本", path, KCEF_API_VERSION);
    return false;
  }
  C.lib = (void *)lib;
  return true;
}

// ---------- 字符串 ----------
static KCefStr kcef_str(const char *u8) { // 用完要 C.clear16
  KCefStr s = {0};
  if (u8 && u8[0]) C.to_utf16(u8, strlen(u8), &s);
  return s;
}
static char *kcef_dup8(const KCefStr *s) { // 返回 malloc 出来的，永远不为 NULL（除非内存不够）
  KCefStr8 t = {0};
  if (s && s->str && s->length) C.to_utf8(s->str, s->length, &t);
  char *p = (char *)malloc(t.length + 1);
  if (p) {
    if (t.length) memcpy(p, t.str, t.length);
    p[t.length] = 0;
  }
  C.clear8(&t);
  return p;
}
static char *kcef_take(KCefStr *userfree) { // cef_string_userfree_t：内容和壳子都要由 cef_string_userfree_utf16_free 释放
  char *p = kcef_dup8(userfree);
  if (userfree) C.userfree16(userfree);
  return p;
}

// ---------- 引用计数 ----------
// CEF 的规矩：指针传给谁，就把一个引用交给谁。所以 CEF 传进回调的每个对象（self 除外）用完都要 release；
// 我们传给 CEF 的对象，想自己留着就得先 add_ref。
#define KDROP(x) do { if (x) (x)->base.release(&(x)->base); } while (0)
#define KKEEP(x) ((x)->base.add_ref(&(x)->base), (x))

typedef struct KRef {
  int32_t n;
  void (*free_fn)(struct KRef *);
} KRef;
// 我们实现的每个处理器结构后面紧跟一个指向宿主对象的指针。base.size 正好是结构大小，拿它就能找回宿主，不用给每种处理器各写一套计数
#define KHANDLER(T) struct { T h; KRef *owner; }
static KRef *kref_of(KCef_base_ref_counted *b) { return *(KRef **)(void *)((char *)b + b->size); }
static void kref_add(KCef_base_ref_counted *b) { __atomic_add_fetch(&kref_of(b)->n, 1, __ATOMIC_RELAXED); }
static void kref_drop(KRef *r) {
  if (__atomic_sub_fetch(&r->n, 1, __ATOMIC_ACQ_REL) == 0) r->free_fn(r);
}
static int kref_release(KCef_base_ref_counted *b) {
  KRef *r = kref_of(b);
  int last = __atomic_sub_fetch(&r->n, 1, __ATOMIC_ACQ_REL) == 0;
  if (last) r->free_fn(r);
  return last;
}
static int kref_one(KCef_base_ref_counted *b) { return __atomic_load_n(&kref_of(b)->n, __ATOMIC_ACQUIRE) == 1; }
static int kref_any(KCef_base_ref_counted *b) { return __atomic_load_n(&kref_of(b)->n, __ATOMIC_ACQUIRE) >= 1; }
#define KINIT(field, own) \
  do { \
    (field).h.base = (KCef_base_ref_counted){sizeof((field).h), kref_add, kref_release, kref_one, kref_any}; \
    (field).owner = (own); \
  } while (0)
