// 宿主无关原生 C/C++ 扩展插件运行时与异步后台 Worker 调度器（kuaw_ext_v1）：
// - 管理插件注册、ABI 版本校验、on_init / on_cleanup 逆序确定性生命周期；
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
#include <pthread.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif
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
} ExtSlot;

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
static bool g_inited;
static bool g_workers_started;
static bool g_stopping;
static ExtTask *g_q_head;
static KuawExtEventSinkFn g_event_sink;
static KuawExtUiBridge g_ui_bridge;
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

static const KuawExtHostApi g_host_api = {
  KUAW_EXT_ABI_V1,
  host_alloc,
  host_free_mem,
  kuaw_now,
  host_datadir,
  host_log,
  host_emit_ext_event,
};

void kuaw_ext_set_event_sink(KuawExtEventSinkFn sink) { g_event_sink = sink; }

void kuaw_ext_set_ui_bridge(const KuawExtUiBridge *bridge) {
  if (bridge) g_ui_bridge = *bridge;
  else memset(&g_ui_bridge, 0, sizeof g_ui_bridge);
}

const KuawExtUiBridge *kuaw_ext_get_ui_bridge(void) { return &g_ui_bridge; }

void kuaw_ext_add_ui_hooks(KuawExtUiSyncFn on_sync, KuawExtNodeDropFn on_node_drop) {
  if (!on_sync && !on_node_drop) return;
  for (uint32_t i = 0; i < g_ui_hook_count; i++) {
    if (g_ui_syncs[i] == on_sync && g_ui_drops[i] == on_node_drop) return;
  }
  if (g_ui_hook_count < KUAW_MAX_EXTS) {
    g_ui_syncs[g_ui_hook_count] = on_sync;
    g_ui_drops[g_ui_hook_count] = on_node_drop;
    g_ui_hook_count++;
  }
}

void kuaw_ext_ui_sync(void) {
  uint32_t n = g_ui_hook_count;
  for (uint32_t i = 0; i < n; i++) {
    if (g_ui_syncs[i]) g_ui_syncs[i]();
  }
}

void kuaw_ext_ui_node_drop(uint32_t node_id) {
  uint32_t n = g_ui_hook_count;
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
  g_exts[g_ext_count++] = (ExtSlot){ext, st, false};
  ext_unlock();
  return true;
}

#ifdef KUAW_HAS_COMPILED_EXTS
extern void kuaw_ext_register_compiled(void);
#endif

void kuaw_ext_init_all(void) {
  ext_lock();
  if (g_inited) {
    ext_unlock();
    return;
  }
  g_inited = true;
  g_stopping = false;
  ext_unlock();
#ifdef KUAW_HAS_COMPILED_EXTS
  kuaw_ext_register_compiled();
#endif
}

void kuaw_ext_shutdown(void) {
  ext_lock();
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
  g_workers_started = false;
  g_stopping = false;
  g_inited = false;
  ext_unlock();

  for (uint32_t i = cnt; i > 0; i--) {
    ExtSlot *s = &snap[i - 1];
    if (s->def && s->def->on_cleanup) s->def->on_cleanup(&g_host_api, s->state);
  }
  g_ui_hook_count = 0;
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
    pos = append_raw(out, cap, pos, ",\"methods\":[");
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
    char msg[160];
    snprintf(msg, sizeof msg, "原生扩展 \"%s\" 未编入当前宿主（请使用 kuaw build --ext %s 编译）",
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
      char msg[160];
      snprintf(msg, sizeof msg, "原生扩展 \"%s\" 未编入当前宿主（请使用 kuaw build --ext %s 编译）",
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
