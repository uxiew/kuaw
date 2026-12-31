// 宿主无关原生 C/C++ 与多语言（Rust / Go / C++ / Zig）动态扩展运行时与异步后台 Worker 调度器（kuaw_ext_v1）：
// - 管理静态与动态插件（dlopen / LoadLibraryExW）注册、ABI v1 校验、on_init / on_cleanup 逆序确定性生命周期及 LIFO 卸载；
// - 内置双线程跨平台后台 C 工作池（POSIX pthread / Win32 _beginthreadex），支持 KUAW_EXT_SERIAL 插件级 FIFO 串行调度与无锁主线程隔离；
// - 同时对接嵌入式 QuickJS 零拷贝 ArrayBuffer 直通桥与 kuaw dev (--child node) 跨进程管道回退桥。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "kuaw.h"
#include "kuaw_ext.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KUAW_MAX_EXTS 32
#define KUAW_EXT_WORKERS 2

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <process.h>
typedef HMODULE ExtLibHandle;
typedef DWORD ExtTid;
static ExtTid ext_self_tid(void) { return GetCurrentThreadId(); }
static bool ext_tid_eq(ExtTid a, ExtTid b) { return a == b; }
static SRWLOCK g_ext_mu = SRWLOCK_INIT;
static CONDITION_VARIABLE g_ext_cv = CONDITION_VARIABLE_INIT;
static HANDLE g_workers[KUAW_EXT_WORKERS];
static void ext_lock(void) { AcquireSRWLockExclusive(&g_ext_mu); }
static void ext_unlock(void) { ReleaseSRWLockExclusive(&g_ext_mu); }
static void ext_wake_one(void) { WakeConditionVariable(&g_ext_cv); }
static void ext_wake_all(void) { WakeAllConditionVariable(&g_ext_cv); }
static void ext_wait(void) { SleepConditionVariableSRW(&g_ext_cv, &g_ext_mu, INFINITE, 0); }

static size_t host_datadir(const char *app, char *out, size_t cap) {
  if (!out || !cap) return 0;
  wchar_t w[768];
  char base[768] = ".";
  const char *leaf = (app && app[0]) ? app : "kuaw";
  DWORD kd = GetEnvironmentVariableW(L"KUAW_DATA_DIR", w, 768);
  if (kd > 0 && kd < 768) {
    WideCharToMultiByte(CP_UTF8, 0, w, -1, base, (int)sizeof base, NULL, NULL);
    int n = snprintf(out, cap, "%s\\%s", base, leaf);
    return n > 0 ? (size_t)n : 0;
  }
  DWORD an = GetEnvironmentVariableW(L"APPDATA", w, 768);
  if (an > 0 && an < 768) {
    WideCharToMultiByte(CP_UTF8, 0, w, -1, base, (int)sizeof base, NULL, NULL);
  } else if ((an = GetEnvironmentVariableW(L"USERPROFILE", w, 768)) > 0 && an < 768) {
    char up[640] = ".";
    WideCharToMultiByte(CP_UTF8, 0, w, -1, up, (int)sizeof up, NULL, NULL);
    snprintf(base, sizeof base, "%s\\AppData\\Roaming", up);
  }
  int n = snprintf(out, cap, "%s\\%s", base, leaf);
  return n > 0 ? (size_t)n : 0;
}
#else
#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#include <pthread/qos.h>
#if !TARGET_OS_IPHONE
#include <mach-o/dyld.h>
#endif
#endif
typedef void *ExtLibHandle;
typedef pthread_t ExtTid;
static ExtTid ext_self_tid(void) { return pthread_self(); }
static bool ext_tid_eq(ExtTid a, ExtTid b) { return pthread_equal(a, b) != 0; }
static pthread_mutex_t g_ext_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_ext_cv = PTHREAD_COND_INITIALIZER;
static pthread_t g_workers[KUAW_EXT_WORKERS];
static void ext_lock(void) { pthread_mutex_lock(&g_ext_mu); }
static void ext_unlock(void) { pthread_mutex_unlock(&g_ext_mu); }
static void ext_wake_one(void) { pthread_cond_signal(&g_ext_cv); }
static void ext_wake_all(void) { pthread_cond_broadcast(&g_ext_cv); }
static void ext_wait(void) { pthread_cond_wait(&g_ext_cv, &g_ext_mu); }

static size_t host_datadir(const char *app, char *out, size_t cap) {
  if (!out || !cap) return 0;
  const char *leaf = (app && app[0]) ? app : "kuaw";
  const char *kd = getenv("KUAW_DATA_DIR");
  int n = 0;
  if (kd && kd[0]) {
    n = snprintf(out, cap, "%s/%s", kd, leaf);
    return n > 0 ? (size_t)n : 0;
  }
#ifdef __APPLE__
  const char *home = getenv("HOME");
  if (home && home[0]) {
    n = snprintf(out, cap, "%s/Library/Application Support/%s", home, leaf);
    return n > 0 ? (size_t)n : 0;
  }
#else
  const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
  if (xdg && xdg[0]) {
    n = snprintf(out, cap, "%s/%s", xdg, leaf);
    return n > 0 ? (size_t)n : 0;
  }
  if (home && home[0]) {
    n = snprintf(out, cap, "%s/.config/%s", home, leaf);
    return n > 0 ? (size_t)n : 0;
  }
#endif
  n = snprintf(out, cap, "./%s", leaf);
  return n > 0 ? (size_t)n : 0;
}
#endif

typedef struct {
  const KuawExtensionV1 *def;
  void *state;
  bool serial_busy;
  bool dynamic;
} ExtSlot;

typedef struct {
  ExtLibHandle handle;
  char key[1024];
} ExtDylibSlot;

typedef struct ExtTask {
  struct ExtTask *next;
  uint32_t req_id;
  uint32_t ext_idx;
  const KuawExtMethod *method;
  char *text_copy;
  size_t text_len;
  const uint8_t *input;
  size_t input_len;
  uint8_t *owned_wire_input;
  KuawExtAsyncCb cb;
  void *cb_ud;
} ExtTask;

static ExtSlot g_exts[KUAW_MAX_EXTS];
static uint32_t g_ext_count;
static ExtDylibSlot g_dylibs[KUAW_MAX_EXTS];
static uint32_t g_dylib_count;
static int g_init_state; // 0: 未初始化, 1: 正在初始化, 2: 已完成初始化
static ExtTid g_init_tid;
static bool g_workers_started;
static bool g_stopping;
static ExtTask *g_q_head;
static KuawExtEventSinkFn g_event_sink;
static void (*g_js_quiesce)(void);
static void (*g_js_dispose)(void);
static const KuawExtSurfacePen g_default_surface_pen = {
  plat_surface_fill,
  plat_surface_text,
  plat_surface_cell,
  plat_measure,
  plat_surface_blit,
  plat_frame,
};
static KuawExtUiBridge g_ui_bridge = {
  .platform = KUAW_EXT_UI_HEADLESS,
  .surface_pen = &g_default_surface_pen,
};
static KuawExtUiSyncFn g_ui_syncs[KUAW_MAX_EXTS];
static KuawExtNodeDropFn g_ui_drops[KUAW_MAX_EXTS];
static uint32_t g_ui_hook_count;

static void *host_alloc(size_t sz) { return malloc(sz ? sz : 1u); }
static void host_free_mem(void *p) { free(p); }
static void host_log(const char *msg) {
  if (msg) fprintf(stderr, "[kuaw-ext] %s\n", msg);
}
static void host_emit_ext_event(const char *ext_name, const char *event_name, const char *json_utf8, size_t json_len) {
  const char *en = ext_name ? ext_name : "";
  const char *ev = event_name ? event_name : "";
  const char *js = json_utf8 ? json_utf8 : "{}";
  size_t jl = json_utf8 ? json_len : 2u;
  if (g_event_sink) {
    g_event_sink(en, ev, js, jl);
    return;
  }
  size_t l1 = strlen(en), l2 = strlen(ev);
  size_t tot = l1 + 1 + l2 + 1 + jl;
  char *buf = (char *)malloc(tot + 1);
  if (!buf) return;
  memcpy(buf, en, l1);
  buf[l1] = '\t';
  memcpy(buf + l1 + 1, ev, l2);
  buf[l1 + 1 + l2] = '\n';
  if (jl) memcpy(buf + l1 + 2 + l2, js, jl);
  buf[tot] = 0;
  host_emit(EV_EXT, 0, 0, buf, (uint32_t)tot);
  free(buf);
}

static bool host_surface_bind(uint32_t id, const struct KSurfaceOps *ops, void *ud) {
#ifdef KUAW_WITH_EXT
  return core_surface_bind(id, ops, ud);
#else
  (void)id; (void)ops; (void)ud;
  return false;
#endif
}

static void host_surface_focus(uint32_t id) {
#ifdef KUAW_WITH_EXT
  core_surface_focus(id);
#else
  (void)id;
#endif
}

static void host_surface_damage(uint32_t id, const float *rect) {
#ifdef KUAW_WITH_EXT
  core_surface_damage(id, rect);
#else
  (void)id; (void)rect;
#endif
}

static struct {
  const char *name;
  uint32_t version;
  const void *table;
} g_services[8];
void kuaw_ext_provide_service(const char *name, uint32_t version, const void *table) {
  if (!name || !name[0]) return;
  ext_lock();
  for (uint32_t i = 0; i < 8; i++) {
    if (g_services[i].name && (strcmp(g_services[i].name, name) || g_services[i].version != version)) continue;
    g_services[i].name = name;
    g_services[i].version = version;
    g_services[i].table = table;
    break;
  }
  ext_unlock();
}
static const void *host_query_service(const char *name, uint32_t version) {
  const void *t = NULL;
  ext_lock();
  for (uint32_t i = 0; name && i < 8 && !t; i++)
    if (g_services[i].name && !strcmp(g_services[i].name, name) && g_services[i].version == version) t = g_services[i].table;
  ext_unlock();
  return t;
}

static void host_surface_cursor(uint32_t id, uint32_t cursor) {
#ifdef KUAW_WITH_EXT
  core_surface_set_cursor(id, cursor);
#else
  (void)id; (void)cursor;
#endif
}

static const KuawExtHostApi g_host_api = {
  KUAW_EXT_ABI_V1,
  host_alloc,
  host_free_mem,
  kuaw_now,
  host_datadir,
  host_log,
  host_emit_ext_event,
  kuaw_ext_get_ui_bridge,
  kuaw_ext_add_ui_hooks,
  host_surface_bind,
  host_surface_focus,
  host_surface_damage,
  host_query_service,
  host_surface_cursor,
};

void kuaw_ext_set_event_sink(KuawExtEventSinkFn sink) { g_event_sink = sink; }

void kuaw_ext_set_js_lifecycle(void (*quiesce_fn)(void), void (*dispose_fn)(void)) {
  g_js_quiesce = quiesce_fn;
  g_js_dispose = dispose_fn;
}

void kuaw_ext_set_ui_bridge(const KuawExtUiBridge *bridge) {
  if (bridge) {
    g_ui_bridge = *bridge;
    if (!g_ui_bridge.surface_pen) g_ui_bridge.surface_pen = &g_default_surface_pen;
  } else {
    memset(&g_ui_bridge, 0, sizeof g_ui_bridge);
    g_ui_bridge.surface_pen = &g_default_surface_pen;
  }
}

const KuawExtUiBridge *kuaw_ext_get_ui_bridge(void) { return &g_ui_bridge; }

void kuaw_ext_add_ui_hooks(KuawExtUiSyncFn on_sync, KuawExtNodeDropFn on_node_drop) {
  if (!on_sync && !on_node_drop) return;
  ext_lock();
  uint32_t cur = __atomic_load_n(&g_ui_hook_count, __ATOMIC_ACQUIRE);
  for (uint32_t i = 0; i < cur; i++) {
    if (g_ui_syncs[i] == on_sync && g_ui_drops[i] == on_node_drop) {
      ext_unlock();
      return;
    }
  }
  if (cur < KUAW_MAX_EXTS) {
    g_ui_syncs[cur] = on_sync;
    g_ui_drops[cur] = on_node_drop;
    __atomic_store_n(&g_ui_hook_count, cur + 1u, __ATOMIC_RELEASE);
  }
  ext_unlock();
}

void kuaw_ext_ui_sync(void) {
  uint32_t n = __atomic_load_n(&g_ui_hook_count, __ATOMIC_ACQUIRE);
  for (uint32_t i = 0; i < n; i++) {
    if (g_ui_syncs[i]) g_ui_syncs[i]();
  }
}

void kuaw_ext_ui_node_drop(uint32_t node_id) {
  uint32_t n = __atomic_load_n(&g_ui_hook_count, __ATOMIC_ACQUIRE);
  for (uint32_t i = 0; i < n; i++) {
    if (g_ui_drops[i]) g_ui_drops[i](node_id);
  }
}

static int find_ext_locked(const char *name) {
  if (!name || !name[0]) return -1;
  for (uint32_t i = 0; i < g_ext_count; i++) {
    if (!strcmp(g_exts[i].def->name, name)) return (int)i;
  }
  return -1;
}

static const KuawExtMethod *find_method(const KuawExtensionV1 *def, const char *method_name) {
  if (!def || !method_name || !method_name[0]) return NULL;
  for (size_t i = 0; i < def->method_count; i++) {
    if (def->methods[i].name && !strcmp(def->methods[i].name, method_name)) return &def->methods[i];
  }
  return NULL;
}

static ExtTask *pop_next_runnable_locked(void) {
  uint32_t blocked_serial_mask = 0;
  ExtTask **pp = &g_q_head;
  while (*pp) {
    ExtTask *t = *pp;
    bool is_serial = (t->method->flags & KUAW_EXT_SERIAL) != 0;
    uint32_t bit = 1u << t->ext_idx;
    if (is_serial) {
      if (g_exts[t->ext_idx].serial_busy || (blocked_serial_mask & bit)) {
        blocked_serial_mask |= bit;
        pp = &t->next;
        continue;
      }
      g_exts[t->ext_idx].serial_busy = true;
    }
    *pp = t->next;
    t->next = NULL;
    return t;
  }
  return NULL;
}

static void run_worker_loop(void) {
  for (;;) {
    ext_lock();
    ExtTask *t = NULL;
    while (!g_stopping && !(t = pop_next_runnable_locked())) {
      ext_wait();
    }
    if (!t && g_stopping) {
      ext_unlock();
      return;
    }
    void *ext_state = g_exts[t->ext_idx].state;
    ext_unlock();

    KuawExtResult res;
    memset(&res, 0, sizeof res);
    KuawExtCall call = {
      &g_host_api,
      ext_state,
      t->text_copy ? t->text_copy : "",
      t->text_len,
      t->input,
      t->input_len,
    };
    t->method->fn(&call, &res);

    if ((t->method->flags & KUAW_EXT_SERIAL) != 0) {
      ext_lock();
      g_exts[t->ext_idx].serial_busy = false;
      ext_wake_all();
      ext_unlock();
    }

    free(t->text_copy);
    free(t->owned_wire_input);
    if (t->cb) t->cb(t->req_id, &res, t->cb_ud);
    else kuaw_ext_result_dispose(&res);
    free(t);
  }
}

#ifdef _WIN32
static unsigned __stdcall worker_entry(void *arg) {
  (void)arg;
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  run_worker_loop();
  return 0;
}
#else
static void *worker_entry(void *arg) {
  (void)arg;
#ifdef __APPLE__
  pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#endif
  run_worker_loop();
  return NULL;
}
#endif

static void ensure_workers_locked(void) {
  if (g_workers_started || g_stopping) return;
  g_workers_started = true;
  for (int i = 0; i < KUAW_EXT_WORKERS; i++) {
#ifdef _WIN32
    g_workers[i] = (HANDLE)_beginthreadex(NULL, 2 << 20, worker_entry, NULL, 0, NULL);
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 2 << 20);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_JOINABLE);
    pthread_create(&g_workers[i], &attr, worker_entry, NULL);
    pthread_attr_destroy(&attr);
#endif
  }
}

bool kuaw_ext_register(const KuawExtensionV1 *ext) {
  if (!ext || ext->abi_version != KUAW_EXT_ABI_V1 || !ext->name || !ext->name[0]) return false;
  if (ext->method_count > 0 && !ext->methods) return false;
  ext_lock();
  if (g_ext_count >= KUAW_MAX_EXTS || find_ext_locked(ext->name) >= 0) {
    ext_unlock();
    return false;
  }
  void *st = NULL;
  ext_unlock();
  if (ext->on_init && !ext->on_init(&g_host_api, &st)) return false;
  ext_lock();
  if (g_ext_count >= KUAW_MAX_EXTS || find_ext_locked(ext->name) >= 0) {
    ext_unlock();
    if (ext->on_cleanup) ext->on_cleanup(&g_host_api, st);
    return false;
  }
  g_exts[g_ext_count++] = (ExtSlot){ext, st, false, false};
  ext_unlock();
  return true;
}

static bool is_valid_c_sym(const char *s) {
  if (!s || !s[0]) return false;
  for (size_t i = 0; s[i]; i++) {
    char c = s[i];
    bool a = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    bool d = c >= '0' && c <= '9';
    if (i == 0 ? !a : !(a || d)) return false;
  }
  return true;
}

static void close_dylib_handle(ExtLibHandle h) {
  if (!h) return;
#ifdef _WIN32
  FreeLibrary(h);
#else
  dlclose(h);
#endif
}

bool kuaw_ext_load_dylib(const char *spec_utf8, char *err, size_t err_cap) {
  if (err && err_cap) err[0] = 0;
  if (!spec_utf8 || !spec_utf8[0]) {
    if (err && err_cap) snprintf(err, err_cap, "动态插件路径为空");
    return false;
  }
  char path[960], sym[128] = "kuaw_ext_entry";
  const char *colon = strrchr(spec_utf8, ':');
  // 跳过 Windows 盘符（如 C:\foo.dll）后的冒号，仅识别末尾形如 :symbol 的入口符号
  if (colon && (size_t)(colon - spec_utf8) > 2u && is_valid_c_sym(colon + 1)) {
    size_t pl = (size_t)(colon - spec_utf8);
    if (pl >= sizeof path) pl = sizeof path - 1;
    memcpy(path, spec_utf8, pl);
    path[pl] = 0;
    snprintf(sym, sizeof sym, "%s", colon + 1);
  } else {
    snprintf(path, sizeof path, "%s", spec_utf8);
  }

  char key[1024];
  snprintf(key, sizeof key, "%s|%s", path, sym);
  ext_lock();
  for (uint32_t i = 0; i < g_dylib_count; i++) {
    if (!strcmp(g_dylibs[i].key, key)) {
      ext_unlock();
      return true;
    }
  }
  if (g_dylib_count >= KUAW_MAX_EXTS) {
    ext_unlock();
    if (err && err_cap) snprintf(err, err_cap, "加载的动态插件数量已达上限（%d）", KUAW_MAX_EXTS);
    return false;
  }
  ext_unlock();

  ExtLibHandle handle = NULL;
  KuawExtEntryFn entry = NULL;
#ifdef _WIN32
  wchar_t wpath[1024];
  if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 1024)) {
    if (err && err_cap) snprintf(err, err_cap, "动态插件路径 UTF-8 解码失败：%s", path);
    return false;
  }
  for (size_t i = 0; wpath[i]; i++) if (wpath[i] == L'/') wpath[i] = L'\\';
  handle = LoadLibraryExW(wpath, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!handle) handle = LoadLibraryW(wpath);
  if (!handle) {
    if (err && err_cap) snprintf(err, err_cap, "LoadLibraryExW 无法加载插件 %s（错误码 %lu）", path, (unsigned long)GetLastError());
    return false;
  }
  FARPROC proc = GetProcAddress(handle, sym);
  if (proc) memcpy(&entry, &proc, sizeof entry);
#else
  handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!handle) {
    const char *de = dlerror();
    if (err && err_cap) snprintf(err, err_cap, "dlopen 无法加载插件 %s：%s", path, de ? de : "未知错误");
    return false;
  }
  void *raw_sym = dlsym(handle, sym);
  if (raw_sym) memcpy(&entry, &raw_sym, sizeof entry);
#endif
  if (!entry) {
    if (err && err_cap) snprintf(err, err_cap, "动态插件 %s 未导出入口符号 %s", path, sym);
    close_dylib_handle(handle);
    return false;
  }
  const KuawExtensionV1 *def = entry();
  if (!def || def->abi_version != KUAW_EXT_ABI_V1) {
    if (err && err_cap) {
      snprintf(err, err_cap, "动态插件 %s ABI 版本不匹配（期望 v%u，实际 v%u）",
               path, KUAW_EXT_ABI_V1, def ? def->abi_version : 0u);
    }
    close_dylib_handle(handle);
    return false;
  }
  if (!kuaw_ext_register(def)) {
    if (err && err_cap) snprintf(err, err_cap, "动态插件 \"%s\" (%s) 初始化或同名注册失败", def->name ? def->name : "?", path);
    close_dylib_handle(handle);
    return false;
  }
  ext_lock();
  int reg_idx = find_ext_locked(def->name);
  if (reg_idx >= 0) g_exts[reg_idx].dynamic = true;
  if (g_dylib_count < KUAW_MAX_EXTS) {
    g_dylibs[g_dylib_count].handle = handle;
    snprintf(g_dylibs[g_dylib_count].key, sizeof g_dylibs[g_dylib_count].key, "%s", key);
    g_dylib_count++;
  }
  ext_unlock();
  return true;
}

static bool has_plugin_suffix(const char *name) {
  size_t n = name ? strlen(name) : 0;
#ifdef _WIN32
  return n > 4 && (
    (name[n - 4] == '.') &&
    (name[n - 3] == 'd' || name[n - 3] == 'D') &&
    (name[n - 2] == 'l' || name[n - 2] == 'L') &&
    (name[n - 1] == 'l' || name[n - 1] == 'L'));
#elif defined(__APPLE__)
  return n > 6 && !strcmp(name + n - 6, ".dylib");
#else
  return n > 3 && !strcmp(name + n - 3, ".so");
#endif
}

static void load_plugins_from_dir(const char *dir_utf8) {
  if (!dir_utf8 || !dir_utf8[0]) return;
  char manifest_p[1024];
#ifdef _WIN32
  snprintf(manifest_p, sizeof manifest_p, "%s\\kuaw-plugins.manifest", dir_utf8);
  wchar_t wm[1024];
  FILE *mf = MultiByteToWideChar(CP_UTF8, 0, manifest_p, -1, wm, 1024) ? _wfopen(wm, L"rb") : NULL;
#else
  // macOS .app 规范要求 Contents/PlugIns/ 仅放纯 Mach-O 二进制，非代码清单放在 Contents/Resources/ 下供 CodeResources 哈希保护
  snprintf(manifest_p, sizeof manifest_p, "%s/../Resources/kuaw-plugins.manifest", dir_utf8);
  FILE *mf = fopen(manifest_p, "rb");
  if (!mf) {
    snprintf(manifest_p, sizeof manifest_p, "%s/kuaw-plugins.manifest", dir_utf8);
    mf = fopen(manifest_p, "rb");
  }
#endif
  if (mf) {
    char line[512];
    while (fgets(line, (int)sizeof line, mf)) {
      size_t l = strlen(line);
      while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = 0;
      if (!l || line[0] == '#') continue;
      char *tab = strchr(line, '\t');
      const char *sym = "kuaw_ext_entry";
      if (tab) {
        *tab = 0;
        if (tab[1]) sym = tab + 1;
      }
      char spec[1088], err[256];
#ifdef _WIN32
      snprintf(spec, sizeof spec, "%s\\%s:%s", dir_utf8, line, sym);
#else
      snprintf(spec, sizeof spec, "%s/%s:%s", dir_utf8, line, sym);
#endif
      if (!kuaw_ext_load_dylib(spec, err, sizeof err)) host_log(err);
    }
    fclose(mf);
    return;
  }

  char names[KUAW_MAX_EXTS][256];
  uint32_t cnt = 0;
#ifdef _WIN32
  wchar_t wpat[1024];
  if (!MultiByteToWideChar(CP_UTF8, 0, dir_utf8, -1, wpat, 1000)) return;
  wcscat(wpat, L"\\*");
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW(wpat, &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    char nm[256];
    if (!WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, nm, (int)sizeof nm, NULL, NULL)) continue;
    if (has_plugin_suffix(nm) && cnt < KUAW_MAX_EXTS) snprintf(names[cnt++], 256, "%s", nm);
  } while (FindNextFileW(h, &fd));
  FindClose(h);
#else
  DIR *d = opendir(dir_utf8);
  if (!d) return;
  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    if (de->d_name[0] == '.') continue;
    if (has_plugin_suffix(de->d_name) && cnt < KUAW_MAX_EXTS) snprintf(names[cnt++], 256, "%s", de->d_name);
  }
  closedir(d);
#endif
  for (uint32_t i = 0; i < cnt; i++) {
    for (uint32_t j = i + 1; j < cnt; j++) {
      if (strcmp(names[j], names[i]) < 0) {
        char tmp[256];
        memcpy(tmp, names[i], 256);
        memcpy(names[i], names[j], 256);
        memcpy(names[j], tmp, 256);
      }
    }
  }
  for (uint32_t i = 0; i < cnt; i++) {
    char spec[1088], err[256];
#ifdef _WIN32
    snprintf(spec, sizeof spec, "%s\\%s", dir_utf8, names[i]);
#else
    snprintf(spec, sizeof spec, "%s/%s", dir_utf8, names[i]);
#endif
    if (!kuaw_ext_load_dylib(spec, err, sizeof err)) host_log(err);
  }
}

static void load_bundled_and_env_dylibs(void) {
#ifdef KUAW_WITH_EXT
  char packed_specs[KUAW_MAX_EXTS][1024];
  uint32_t n_packed = pack_extract_plugins(packed_specs, KUAW_MAX_EXTS);
  for (uint32_t i = 0; i < n_packed; i++) {
    char err[256];
    if (!kuaw_ext_load_dylib(packed_specs[i], err, sizeof err)) host_log(err);
  }
#endif

  // 自动扫描可执行程序同级的 PlugIns / plugins 目录（如 macOS .app/Contents/PlugIns/）
#ifdef _WIN32
  wchar_t wexe[1024];
  DWORD en = GetModuleFileNameW(NULL, wexe, 1024);
  if (en > 0 && en < 1024) {
    char exe[1024];
    if (WideCharToMultiByte(CP_UTF8, 0, wexe, -1, exe, (int)sizeof exe, NULL, NULL) > 1) {
      char *sl = strrchr(exe, '\\');
      if (!sl) sl = strrchr(exe, '/');
      if (sl) {
        *sl = 0;
        char pdir[1060];
        snprintf(pdir, sizeof pdir, "%s\\plugins", exe);
        load_plugins_from_dir(pdir);
      }
    }
  }
#elif defined(__APPLE__) && !TARGET_OS_IPHONE
  char raw_exe[2048], real_exe[2048];
  uint32_t esz = sizeof raw_exe;
  if (_NSGetExecutablePath(raw_exe, &esz) == 0) {
    const char *use = realpath(raw_exe, real_exe) ? real_exe : raw_exe;
    char dir_buf[2048];
    snprintf(dir_buf, sizeof dir_buf, "%s", use);
    char *sl = strrchr(dir_buf, '/');
    if (sl) {
      *sl = 0;
      size_t dl = strlen(dir_buf);
      if (dl > 15 && !strcmp(dir_buf + dl - 15, "/Contents/MacOS")) {
        char bundle_plugins[2080];
        snprintf(bundle_plugins, sizeof bundle_plugins, "%.*s/PlugIns", (int)(dl - 6), dir_buf);
        load_plugins_from_dir(bundle_plugins);
      }
      char sib_plugins[2080];
      snprintf(sib_plugins, sizeof sib_plugins, "%s/plugins", dir_buf);
      load_plugins_from_dir(sib_plugins);
    }
  }
#elif !defined(__APPLE__) && !defined(__ANDROID__)
  char exe[1024];
  ssize_t rl = readlink("/proc/self/exe", exe, sizeof exe - 1);
  if (rl > 0) {
    exe[rl] = 0;
    char *sl = strrchr(exe, '/');
    if (sl) {
      *sl = 0;
      char sib_plugins[1060];
      snprintf(sib_plugins, sizeof sib_plugins, "%s/plugins", exe);
      load_plugins_from_dir(sib_plugins);
    }
  }
#endif

  // KUAW_EXT_LIBS：按换行分隔的 "路径" 或 "路径:入口符号" 列表（供 kuaw dev 零重编动态挂载 node_modules 原生插件）
  char env_buf[8192] = {0};
#ifdef _WIN32
  wchar_t wenv[8192];
  DWORD evn = GetEnvironmentVariableW(L"KUAW_EXT_LIBS", wenv, 8192);
  if (evn > 0 && evn < 8192) WideCharToMultiByte(CP_UTF8, 0, wenv, -1, env_buf, (int)sizeof env_buf, NULL, NULL);
#else
  const char *ev = getenv("KUAW_EXT_LIBS");
  if (ev && ev[0]) snprintf(env_buf, sizeof env_buf, "%s", ev);
#endif
  if (env_buf[0]) {
    char *cur = env_buf;
    while (*cur) {
      char *nl = strchr(cur, '\n');
      if (nl) *nl = 0;
      size_t l = strlen(cur);
      while (l > 0 && (cur[l - 1] == '\r' || cur[l - 1] == ' ' || cur[l - 1] == '\t')) cur[--l] = 0;
      while (*cur == ' ' || *cur == '\t') cur++;
      if (*cur) {
        char err[256];
        if (!kuaw_ext_load_dylib(cur, err, sizeof err)) host_log(err);
      }
      if (!nl) break;
      cur = nl + 1;
    }
  }
}

#ifdef KUAW_HAS_COMPILED_EXTS
extern void kuaw_ext_register_compiled(void);
#endif

void kuaw_ext_init_all(void) {
  ExtTid me = ext_self_tid();
  ext_lock();
  if (g_init_state == 2) {
    ext_unlock();
    return;
  }
  if (g_init_state == 1) {
    if (ext_tid_eq(me, g_init_tid)) {
      ext_unlock();
      return;
    }
    while (g_init_state == 1) ext_wait();
    ext_unlock();
    return;
  }
  g_init_state = 1;
  g_init_tid = me;
  g_stopping = false;
  ext_unlock();
#ifdef KUAW_HAS_COMPILED_EXTS
  kuaw_ext_register_compiled();
#endif
  load_bundled_and_env_dylibs();
  ext_lock();
  if (g_init_state == 1) g_init_state = 2;
  ext_wake_all();
  ext_unlock();
}

void kuaw_ext_shutdown(void) {
  void (*quiesce_fn)(void) = g_js_quiesce;
  void (*dispose_fn)(void) = g_js_dispose;
  if (quiesce_fn) quiesce_fn();

  ExtTid me = ext_self_tid();
  ext_lock();
  while (g_init_state == 1 && !ext_tid_eq(me, g_init_tid)) ext_wait();
  bool had_workers = g_workers_started;
  g_stopping = true;
  ext_wake_all();
  ext_unlock();

  if (had_workers) {
    for (int i = 0; i < KUAW_EXT_WORKERS; i++) {
#ifdef _WIN32
      if (g_workers[i]) {
        WaitForSingleObject(g_workers[i], INFINITE);
        CloseHandle(g_workers[i]);
        g_workers[i] = NULL;
      }
#else
      pthread_join(g_workers[i], NULL);
#endif
    }
  }

  ext_lock();
  while (g_q_head) {
    ExtTask *t = g_q_head;
    g_q_head = t->next;
    free(t->text_copy);
    free(t->owned_wire_input);
    if (t->cb) {
      KuawExtResult r;
      memset(&r, 0, sizeof r);
      kuaw_ext_err(&r, &g_host_api, "扩展运行时已关闭");
      t->cb(t->req_id, &r, t->cb_ud);
    }
    free(t);
  }
  uint32_t cnt = g_ext_count;
  ExtSlot snap[KUAW_MAX_EXTS];
  if (cnt) memcpy(snap, g_exts, cnt * sizeof(ExtSlot));
  memset(g_exts, 0, sizeof g_exts);
  g_ext_count = 0;

  uint32_t dcnt = g_dylib_count;
  ExtDylibSlot dsnap[KUAW_MAX_EXTS];
  if (dcnt) memcpy(dsnap, g_dylibs, dcnt * sizeof(ExtDylibSlot));
  memset(g_dylibs, 0, sizeof g_dylibs);
  g_dylib_count = 0;

  g_workers_started = false;
  g_stopping = false;
  g_init_state = 0;
  ext_wake_all();
  ext_unlock();

  // 在执行 on_cleanup 与 dlclose 之前先释放嵌入式 QuickJS 运行时与零拷贝 ArrayBuffer，保证动态库内 free_fn 仍有效且不再触发后台定时器
  if (dispose_fn) dispose_fn();

  // 必须先在所有动态库仍驻留内存时逆序完成 on_cleanup，再逆序卸载动态库句柄
  for (uint32_t i = cnt; i > 0; i--) {
    ExtSlot *s = &snap[i - 1];
    if (s->def && s->def->on_cleanup) s->def->on_cleanup(&g_host_api, s->state);
  }
  __atomic_store_n(&g_ui_hook_count, 0u, __ATOMIC_RELEASE);
  memset(g_services, 0, sizeof g_services);
  for (uint32_t i = dcnt; i > 0; i--) {
    close_dylib_handle(dsnap[i - 1].handle);
  }
}

uint32_t kuaw_ext_count(void) {
  kuaw_ext_init_all();
  ext_lock();
  uint32_t n = g_ext_count;
  ext_unlock();
  return n;
}

bool kuaw_ext_has(const char *name) {
  kuaw_ext_init_all();
  ext_lock();
  bool ok = find_ext_locked(name) >= 0;
  ext_unlock();
  return ok;
}

static size_t append_json_escaped(char *out, size_t cap, size_t pos, const char *s) {
  if (pos < cap) out[pos] = '"';
  pos++;
  for (const uint8_t *p = (const uint8_t *)(s ? s : ""); *p; p++) {
    if (*p == '"' || *p == '\\') {
      if (pos + 1 < cap) { out[pos] = '\\'; out[pos + 1] = (char)*p; }
      pos += 2;
    } else if (*p >= 0x20) {
      if (pos < cap) out[pos] = (char)*p;
      pos++;
    }
  }
  if (pos < cap) out[pos] = '"';
  pos++;
  return pos;
}

static size_t append_raw(char *out, size_t cap, size_t pos, const char *s) {
  size_t n = strlen(s);
  if (pos < cap) {
    size_t room = cap - pos;
    size_t cp = n < room ? n : room;
    memcpy(out + pos, s, cp);
  }
  return pos + n;
}

size_t kuaw_ext_list_json(char *out, size_t cap) {
  kuaw_ext_init_all();
  ext_lock();
  size_t pos = 0;
  pos = append_raw(out, cap, pos, "[");
  for (uint32_t i = 0; i < g_ext_count; i++) {
    const KuawExtensionV1 *d = g_exts[i].def;
    if (i) pos = append_raw(out, cap, pos, ",");
    pos = append_raw(out, cap, pos, "{\"name\":");
    pos = append_json_escaped(out, cap, pos, d->name);
    pos = append_raw(out, cap, pos, ",\"version\":");
    pos = append_json_escaped(out, cap, pos, d->version ? d->version : "1.0.0");
    pos = append_raw(out, cap, pos, g_exts[i].dynamic ? ",\"dynamic\":true,\"methods\":[" : ",\"dynamic\":false,\"methods\":[");
    for (size_t m = 0; m < d->method_count; m++) {
      if (m) pos = append_raw(out, cap, pos, ",");
      pos = append_json_escaped(out, cap, pos, d->methods[m].name ? d->methods[m].name : "");
    }
    pos = append_raw(out, cap, pos, "]}");
  }
  pos = append_raw(out, cap, pos, "]");
  if (cap > 0) out[pos < cap ? pos : cap - 1] = 0;
  ext_unlock();
  return pos;
}

bool kuaw_ext_call_sync(const char *ext_name, const char *method_name, const char *text, size_t text_len,
                        const uint8_t *input, size_t input_len, KuawExtResult *out_res) {
  if (!out_res) return false;
  memset(out_res, 0, sizeof *out_res);
  kuaw_ext_init_all();

  ext_lock();
  int idx = find_ext_locked(ext_name);
  if (idx < 0) {
    ext_unlock();
    char msg[200];
    snprintf(msg, sizeof msg, "原生扩展 \"%s\" 未加载（请安装对应 kuawPlugin 动态包，或使用 kuaw build --ext %s 编译）",
             ext_name ? ext_name : "", ext_name ? ext_name : "");
    kuaw_ext_err(out_res, &g_host_api, msg);
    return false;
  }
  const KuawExtensionV1 *def = g_exts[idx].def;
  void *st = g_exts[idx].state;
  const KuawExtMethod *m = find_method(def, method_name);
  if (!m || !m->fn) {
    ext_unlock();
    char msg[160];
    snprintf(msg, sizeof msg, "扩展 \"%s\" 不存在方法 \"%s\"", def->name, method_name ? method_name : "");
    kuaw_ext_err(out_res, &g_host_api, msg);
    return false;
  }
  ext_unlock();

  char *tmp_text = NULL;
  const char *c_text = "";
  if (text && text_len > 0) {
    if (text[text_len] == 0) {
      c_text = text;
    } else {
      tmp_text = (char *)malloc(text_len + 1);
      if (tmp_text) {
        memcpy(tmp_text, text, text_len);
        tmp_text[text_len] = 0;
        c_text = tmp_text;
      }
    }
  }
  KuawExtCall call = {&g_host_api, st, c_text, text_len, input, input_len};
  m->fn(&call, out_res);
  free(tmp_text);
  return out_res->ok;
}

static bool enqueue_async_task(uint32_t req_id, const char *ext_name, const char *method_name,
                               const char *text, size_t text_len,
                               const uint8_t *input, size_t input_len, uint8_t *owned_wire_input,
                               KuawExtAsyncCb cb, void *cb_ud) {
  kuaw_ext_init_all();
  ext_lock();
  if (g_stopping) {
    ext_unlock();
    free(owned_wire_input);
    return false;
  }
  int idx = find_ext_locked(ext_name);
  if (idx < 0) {
    ext_unlock();
    free(owned_wire_input);
    if (cb) {
      KuawExtResult r;
      memset(&r, 0, sizeof r);
      char msg[200];
      snprintf(msg, sizeof msg, "原生扩展 \"%s\" 未加载（请安装对应 kuawPlugin 动态包，或使用 kuaw build --ext %s 编译）",
               ext_name ? ext_name : "", ext_name ? ext_name : "");
      kuaw_ext_err(&r, &g_host_api, msg);
      cb(req_id, &r, cb_ud);
    }
    return true;
  }
  const KuawExtensionV1 *def = g_exts[idx].def;
  const KuawExtMethod *m = find_method(def, method_name);
  if (!m || !m->fn) {
    ext_unlock();
    free(owned_wire_input);
    if (cb) {
      KuawExtResult r;
      memset(&r, 0, sizeof r);
      char msg[160];
      snprintf(msg, sizeof msg, "扩展 \"%s\" 不存在方法 \"%s\"", def->name, method_name ? method_name : "");
      kuaw_ext_err(&r, &g_host_api, msg);
      cb(req_id, &r, cb_ud);
    }
    return true;
  }

  ExtTask *t = (ExtTask *)calloc(1, sizeof *t);
  if (!t) {
    ext_unlock();
    free(owned_wire_input);
    return false;
  }
  t->req_id = req_id;
  t->ext_idx = (uint32_t)idx;
  t->method = m;
  if (text && text_len > 0) {
    t->text_copy = (char *)malloc(text_len + 1);
    if (t->text_copy) {
      memcpy(t->text_copy, text, text_len);
      t->text_copy[text_len] = 0;
      t->text_len = text_len;
    }
  }
  t->input = input;
  t->input_len = input_len;
  t->owned_wire_input = owned_wire_input;
  t->cb = cb;
  t->cb_ud = cb_ud;

  ExtTask **tail = &g_q_head;
  while (*tail) tail = &(*tail)->next;
  *tail = t;
  ensure_workers_locked();
  ext_wake_one();
  ext_unlock();
  return true;
}

bool kuaw_ext_call_async(uint32_t req_id, const char *ext_name, const char *method_name, const char *text, size_t text_len,
                         const uint8_t *input, size_t input_len, KuawExtAsyncCb cb, void *cb_ud) {
  return enqueue_async_task(req_id, ext_name, method_name, text, text_len, input, input_len, NULL, cb, cb_ud);
}

static void on_wire_done(uint32_t req_id, KuawExtResult *res, void *ud) {
  (void)ud;
  if (!res->ok) {
    const char *em = res->text ? res->text : "扩展调用失败";
    host_emit(EV_REPLY, req_id, 0, em, (uint32_t)strlen(em));
    kuaw_ext_result_dispose(res);
    return;
  }
  if (res->output.present) {
    size_t b64_cap = ((res->output.len + 2u) / 3u) * 4u + 1u;
    size_t tlen = res->text ? res->text_len : 0u;
    char *env = (char *)malloc(6u + b64_cap + tlen + 1u);
    if (!env) {
      host_emit(EV_REPLY, req_id, 0, "内存不足", (uint32_t)strlen("内存不足"));
      kuaw_ext_result_dispose(res);
      return;
    }
    memcpy(env, "\x01" "B64\n", 5);
    size_t bl = res->output.len ? kuaw_base64_encode(res->output.data, res->output.len, env + 5) : 0u;
    env[5 + bl] = '\n';
    if (tlen && res->text) memcpy(env + 6 + bl, res->text, tlen);
    size_t total = 6u + bl + tlen;
    env[total] = 0;
    host_emit(EV_REPLY, req_id, 1, env, (uint32_t)total);
    free(env);
    kuaw_ext_result_dispose(res);
    return;
  }
  const char *tx = res->text ? res->text : "";
  uint32_t tl = res->text ? (uint32_t)res->text_len : 0u;
  host_emit(EV_REPLY, req_id, 1, tx, tl);
  kuaw_ext_result_dispose(res);
}

void kuaw_ext_dispatch_wire(uint32_t req_id, const char *payload, uint32_t len) {
  if (!payload || !len) {
    host_emit(EV_REPLY, req_id, 0, "扩展参数为空", (uint32_t)strlen("扩展参数为空"));
    return;
  }
  const char *end = payload + len;
  const char *nl = (const char *)memchr(payload, '\n', len);
  const char *hdr_end = nl ? nl : end;
  const char *t1 = (const char *)memchr(payload, '\t', (size_t)(hdr_end - payload));
  if (!t1) {
    host_emit(EV_REPLY, req_id, 0, "扩展帧头格式错误", (uint32_t)strlen("扩展帧头格式错误"));
    return;
  }
  const char *t2 = (const char *)memchr(t1 + 1, '\t', (size_t)(hdr_end - (t1 + 1)));
  size_t ext_len = (size_t)(t1 - payload);
  size_t m_len = t2 ? (size_t)(t2 - (t1 + 1)) : (size_t)(hdr_end - (t1 + 1));
  if (!ext_len || ext_len >= 64 || !m_len || m_len >= 64) {
    host_emit(EV_REPLY, req_id, 0, "扩展名或方法名长度不合法", (uint32_t)strlen("扩展名或方法名长度不合法"));
    return;
  }
  char ext_name[64], method_name[64];
  memcpy(ext_name, payload, ext_len);
  ext_name[ext_len] = 0;
  memcpy(method_name, t1 + 1, m_len);
  method_name[m_len] = 0;

  if (!strcmp(ext_name, "__meta__") && !strcmp(method_name, "list")) {
    char buf[4096];
    size_t n = kuaw_ext_list_json(buf, sizeof buf);
    if (n >= sizeof buf) n = sizeof buf - 1;
    host_emit(EV_REPLY, req_id, 1, buf, (uint32_t)n);
    return;
  }

  uint8_t *bin_in = NULL;
  uint32_t bin_len = 0;
  if (t2 && hdr_end > t2 + 1) {
    size_t b64_len = (size_t)(hdr_end - (t2 + 1));
    if (!kuaw_base64_decode(t2 + 1, b64_len, &bin_in, &bin_len)) {
      host_emit(EV_REPLY, req_id, 0, "扩展二进制载荷 Base64 解码失败", (uint32_t)strlen("扩展二进制载荷 Base64 解码失败"));
      return;
    }
  }
  const char *body = nl ? nl + 1 : "";
  size_t body_len = nl ? (size_t)(end - (nl + 1)) : 0u;
  if (!enqueue_async_task(req_id, ext_name, method_name, body, body_len, bin_in, bin_len, bin_in, on_wire_done, NULL)) {
    host_emit(EV_REPLY, req_id, 0, "投递扩展任务失败", (uint32_t)strlen("投递扩展任务失败"));
  }
}
