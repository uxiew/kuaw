// QuickJS-NG 跑在自己的线程：业务卡住时，主线程照样能滚动、能打字。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "kuaw.h"
#include "quickjs.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include KUAW_BUNDLE // 构建脚本生成的 app_js / app_js_len

// 锁、条件变量、线程只有这几个用法，直接用各家系统自带的，不带第三方线程库。nap 的参数是截止时刻，0 表示一直等
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <process.h>
static SRWLOCK mu = SRWLOCK_INIT;
static CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
static void lock(void) { AcquireSRWLockExclusive(&mu); }
static void unlock(void) { ReleaseSRWLockExclusive(&mu); }
static void wake(void) { WakeConditionVariable(&cv); }
static void nap(uint64_t until) {
  uint64_t t = kuaw_now();
  SleepConditionVariableSRW(&cv, &mu, !until ? INFINITE : until <= t ? 0 : (DWORD)((until - t + 999999) / 1000000), 0);
}
static unsigned __stdcall thread(void *p);
static void spawn_thread(void *p) { _beginthreadex(NULL, 8 << 20, thread, p, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL); }
static FILE *open_utf8(const char *p, const char *mode) {
  wchar_t w[1024], m[16];
  return MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024) && MultiByteToWideChar(CP_UTF8, 0, mode, -1, m, 16) ? _wfopen(w, m) : NULL;
}
static bool exists_utf8(const char *p) {
  wchar_t w[1024];
  if (!p || !p[0] || !MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024)) return false;
  return GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
}
static bool mkdirp_utf8(const char *p) {
  wchar_t w[1024];
  if (!p || !p[0] || !MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024)) return false;
  size_t n = wcslen(w);
  for (size_t i = 0; i < n; i++) if (w[i] == L'/') w[i] = L'\\';
  while (n > 1 && w[n - 1] == L'\\' && !(n == 3 && w[1] == L':')) w[--n] = 0;
  DWORD a0 = GetFileAttributesW(w);
  if (a0 != INVALID_FILE_ATTRIBUTES) return (a0 & FILE_ATTRIBUTE_DIRECTORY) != 0;
  size_t i = (n >= 2 && w[1] == L':') ? 3 : (n >= 2 && w[0] == L'\\' && w[1] == L'\\') ? 2 : 1;
  for (; i < n; i++) {
    if (w[i] != L'\\') continue;
    w[i] = 0;
    DWORD a = GetFileAttributesW(w);
    if (a == INVALID_FILE_ATTRIBUTES) {
      if (!CreateDirectoryW(w, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
    } else if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return false;
    w[i] = L'\\';
  }
  return CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}
static bool remove_utf8(const char *p) {
  wchar_t w[1024];
  if (!p || !p[0] || !MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024)) return false;
  DWORD a = GetFileAttributesW(w);
  if (a == INVALID_FILE_ATTRIBUTES) return false;
  return (a & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(w) != 0 : DeleteFileW(w) != 0;
}
static void datadir_utf8(const char *app, char *out, size_t cap) {
  wchar_t w[768];
  char base[768] = ".";
  DWORD kd = GetEnvironmentVariableW(L"KUAW_DATA_DIR", w, 768);
  if (kd > 0 && kd < 768) {
    WideCharToMultiByte(CP_UTF8, 0, w, -1, base, (int)sizeof base, NULL, NULL);
    if (app && app[0]) snprintf(out, cap, "%s\\%s", base, app);
    else snprintf(out, cap, "%s", base);
    return;
  }
  DWORD n = GetEnvironmentVariableW(L"APPDATA", w, 768);
  if (n > 0 && n < 768) {
    WideCharToMultiByte(CP_UTF8, 0, w, -1, base, (int)sizeof base, NULL, NULL);
  } else if ((n = GetEnvironmentVariableW(L"USERPROFILE", w, 768)) > 0 && n < 768) {
    char up[640] = ".";
    WideCharToMultiByte(CP_UTF8, 0, w, -1, up, (int)sizeof up, NULL, NULL);
    snprintf(base, sizeof base, "%s\\AppData\\Roaming", up);
  }
  if (app && app[0]) snprintf(out, cap, "%s\\%s", base, app);
  else snprintf(out, cap, "%s", base);
}
#else
#include <errno.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv;
static pthread_once_t cv_once = PTHREAD_ONCE_INIT;
static void init_cv(void) {
  pthread_condattr_t ca;
  pthread_condattr_init(&ca);
#ifndef __APPLE__
  pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
#endif
  pthread_cond_init(&cv, &ca);
  pthread_condattr_destroy(&ca);
}
static void lock(void) { pthread_once(&cv_once, init_cv); pthread_mutex_lock(&mu); }
static void unlock(void) { pthread_mutex_unlock(&mu); }
static void wake(void) { pthread_once(&cv_once, init_cv); pthread_cond_signal(&cv); }
static void nap(uint64_t until) {
  if (!until) {
    pthread_cond_wait(&cv, &mu);
    return;
  }
  uint64_t t = kuaw_now(), d = until > t ? until - t : 0;
#ifdef __APPLE__
  struct timespec ts = {(time_t)(d / 1000000000u), (long)(d % 1000000000u)};
  pthread_cond_timedwait_relative_np(&cv, &mu, &ts);
#else
  struct timespec ts = {0, 0};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  uint64_t ns = (uint64_t)ts.tv_nsec + d;
  ts.tv_sec += (time_t)(ns / 1000000000ull);
  ts.tv_nsec = (long)(ns % 1000000000ull);
  pthread_cond_timedwait(&cv, &mu, &ts);
#endif
}
static void *thread(void *p);
static void spawn_thread(void *p) {
  pthread_t t;
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setstacksize(&a, 8 << 20);
  pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
  pthread_create(&t, &a, thread, p);
  pthread_attr_destroy(&a);
}
static FILE *open_utf8(const char *p, const char *mode) { return fopen(p, mode); }
static bool exists_utf8(const char *p) {
  struct stat st;
  return p && p[0] && stat(p, &st) == 0;
}
static bool mkdirp_utf8(const char *p) {
  if (!p || !p[0]) return false;
  char tmp[1024];
  size_t n = strlen(p);
  if (n >= sizeof tmp) return false;
  memcpy(tmp, p, n + 1);
  while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
  struct stat st;
  if (stat(tmp, &st) == 0) return S_ISDIR(st.st_mode);
  for (size_t i = 1; i < n; i++) {
    if (tmp[i] != '/') continue;
    tmp[i] = 0;
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
      if (stat(tmp, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    }
    tmp[i] = '/';
  }
  if (mkdir(tmp, 0755) == 0) return true;
  return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
}
static bool remove_utf8(const char *p) {
  struct stat st;
  if (!p || !p[0] || stat(p, &st) != 0) return false;
  return S_ISDIR(st.st_mode) ? rmdir(p) == 0 : unlink(p) == 0;
}
static void datadir_utf8(const char *app, char *out, size_t cap) {
  const char *kd = getenv("KUAW_DATA_DIR");
  if (kd && kd[0]) {
    if (app && app[0]) snprintf(out, cap, "%s/%s", kd, app);
    else snprintf(out, cap, "%s", kd);
    return;
  }
#ifdef __APPLE__
  const char *home = getenv("HOME");
  if (home && home[0]) {
    if (app && app[0]) snprintf(out, cap, "%s/Library/Application Support/%s", home, app);
    else snprintf(out, cap, "%s/Library/Application Support", home);
    return;
  }
#else
  const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
  if (xdg && xdg[0]) {
    if (app && app[0]) snprintf(out, cap, "%s/%s", xdg, app);
    else snprintf(out, cap, "%s", xdg);
    return;
  }
  if (home && home[0]) {
    if (app && app[0]) snprintf(out, cap, "%s/.config/%s", home, app);
    else snprintf(out, cap, "%s/.config", home);
    return;
  }
#endif
  if (app && app[0]) snprintf(out, cap, "./%s", app);
  else snprintf(out, cap, ".");
}
#endif

typedef struct Ev {
  struct Ev *next;
  uint32_t kind, node, seq, n;
  char s[];
} Ev;
static Ev *head, **tail = &head;
static JSContext *ctx;
static JSRuntime *rt;

static char *slurp(const char *p, size_t *n) {
  FILE *f = open_utf8(p, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long z = ftell(f);
  rewind(f);
  char *b = malloc((z < 0 ? 0 : (size_t)z) + 1);
  *n = fread(b, 1, z < 0 ? 0 : (size_t)z, f);
  b[*n] = 0;
  fclose(f);
  return b;
}

#define FN(name) static JSValue name(JSContext *c, JSValueConst t, int ac, JSValueConst *av)
FN(f_now) { return JS_NewFloat64(c, (double)kuaw_now()); }
FN(f_cpu) { return JS_NewFloat64(c, (double)kuaw_cpu()); }
FN(f_submit) {
  size_t n;
  uint32_t len;
  uint8_t *b = JS_GetArrayBuffer(c, &n, av[0]);
  if (!b || JS_ToUint32(c, &len, av[1]) || len > n) return JS_ThrowRangeError(c, "submit");
  host_submit(b, len);
  return JS_UNDEFINED;
}
// strs = [位置, 字符串, 位置, 字符串…]：编码进 buf 的 off 处，把偏移和长度回填到各自位置，返回总字节数；放不下返回 -1。
// QuickJS-NG 没有 TextEncoder；整批交给 C 循环，比在 JS 里逐条调用省一大截解释开销
FN(f_strs) {
  size_t cap;
  uint32_t n, off, o = 0;
  uint8_t *b = JS_GetArrayBuffer(c, &cap, av[1]);
  if (!b || JS_ToUint32(c, &n, av[2]) || JS_ToUint32(c, &off, av[3])) return JS_EXCEPTION;
  for (uint32_t i = 0; i < n; i += 2) {
    uint32_t at;
    size_t l;
    JSValue p = JS_GetPropertyUint32(c, av[0], i), v = JS_GetPropertyUint32(c, av[0], i + 1);
    JS_ToUint32(c, &at, p);
    const char *s = JS_ToCStringLen(c, &l, v);
    JS_FreeValue(c, v);
    if (!s) return JS_EXCEPTION;
    if (off + o + l > cap || (at + 2) * 4ull > off) {
      JS_FreeCString(c, s);
      return JS_NewInt32(c, -1);
    }
    memcpy(b + off + o, s, l);
    ((uint32_t *)b)[at] = o;
    ((uint32_t *)b)[at + 1] = (uint32_t)l;
    o += (uint32_t)l;
    JS_FreeCString(c, s);
  }
  return JS_NewUint32(c, o);
}
FN(f_log) {
  const char *s = JS_ToCString(c, av[0]);
  if (s) fprintf(stderr, "%s\n", s);
  JS_FreeCString(c, s);
  return JS_UNDEFINED;
}
FN(f_mem) {
  JSMemoryUsage u;
  JS_RunGC(rt);
  JS_ComputeMemoryUsage(rt, &u);
  return JS_NewFloat64(c, (double)u.malloc_size);
}
FN(f_read_file) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  size_t n = 0;
  char *b = slurp(p, &n);
  JS_FreeCString(c, p);
  if (!b) return JS_NULL;
  JSValue v = JS_NewStringLen(c, b, n);
  free(b);
  return v;
}
FN(f_write_file) {
  size_t n = 0;
  const char *p = JS_ToCString(c, av[0]);
  const char *s = p ? JS_ToCStringLen(c, &n, av[1]) : NULL;
  if (!p || !s) {
    JS_FreeCString(c, p);
    return JS_EXCEPTION;
  }
  FILE *f = open_utf8(p, "wb");
  bool ok = f && (!n || fwrite(s, 1, n, f) == n) && fclose(f) == 0;
  if (f && !ok) fclose(f);
  JS_FreeCString(c, s);
  JS_FreeCString(c, p);
  return JS_NewBool(c, ok);
}
FN(f_exists_file) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  bool ok = exists_utf8(p);
  JS_FreeCString(c, p);
  return JS_NewBool(c, ok);
}
FN(f_mkdirp) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  bool ok = mkdirp_utf8(p);
  JS_FreeCString(c, p);
  return JS_NewBool(c, ok);
}
FN(f_remove_file) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  bool ok = remove_utf8(p);
  JS_FreeCString(c, p);
  return JS_NewBool(c, ok);
}
FN(f_data_dir) {
  const char *app = (ac > 0 && !JS_IsUndefined(av[0]) && !JS_IsNull(av[0])) ? JS_ToCString(c, av[0]) : NULL;
  char out[1024];
  datadir_utf8(app ? app : "kuaw", out, sizeof out);
  if (app) JS_FreeCString(c, app);
  return JS_NewString(c, out);
}

static void report(const char *what, JSValueConst x) {
  const char *s = JS_ToCString(ctx, x);
  JSValue k = JS_GetPropertyStr(ctx, x, "stack");
  const char *st = JS_IsUndefined(k) ? NULL : JS_ToCString(ctx, k);
  fprintf(stderr, "%s: %s\n%s", what, s ? s : "（无法转成文字）", st ? st : "");
  JS_FreeCString(ctx, s);
  JS_FreeCString(ctx, st);
  JS_FreeValue(ctx, k);
}
static bool failed(JSValue v) {
  bool e = JS_IsException(v);
  if (e) {
    JSValue x = JS_GetException(ctx);
    report("JS 出错", x);
    JS_FreeValue(ctx, x);
  }
  JS_FreeValue(ctx, v);
  return e;
}
static void rejected(JSContext *c, JSValueConst p, JSValueConst why, bool handled, void *o) {
  if (!handled) report("Promise 没人接的错误", why);
}
static void jobs(void) {
  JSContext *c;
  int r;
  while ((r = JS_ExecutePendingJob(rt, &c)))
    if (r < 0) failed(JS_EXCEPTION);
}
static bool boot(const char *path) {
  static const struct {
    const char *n;
    JSCFunction *f;
    int c;
  } fs[] = {
    {"now", f_now, 0}, {"cpu", f_cpu, 0}, {"submit", f_submit, 2}, {"strs", f_strs, 4},
    {"log", f_log, 1}, {"mem", f_mem, 0}, {"readFile", f_read_file, 1}, {"writeFile", f_write_file, 2},
    {"existsFile", f_exists_file, 1}, {"mkdirp", f_mkdirp, 1}, {"removeFile", f_remove_file, 1}, {"dataDir", f_data_dir, 1}
  };
  rt = JS_NewRuntime();
  JS_SetMaxStackSize(rt, 4 << 20);
  JS_SetHostPromiseRejectionTracker(rt, rejected, NULL);
  ctx = JS_NewContext(rt);
  JSValue g = JS_GetGlobalObject(ctx), k = JS_NewObject(ctx);
  for (size_t i = 0; i < sizeof fs / sizeof *fs; i++) JS_SetPropertyStr(ctx, k, fs[i].n, JS_NewCFunction(ctx, fs[i].f, fs[i].n, fs[i].c));
  JS_SetPropertyStr(ctx, g, "kuaw", k);
  JS_FreeValue(ctx, g);
  const PackInfo *pk = path ? NULL : pack_load();
  size_t n = pk ? pk->js_len : app_js_len;
  char *own = path ? slurp(path, &n) : NULL;
  if (path && !own) {
    fprintf(stderr, "读不了 %s\n", path);
    return false;
  }
  const char *src = own ? own : pk ? pk->js : (const char *)app_js;
  const char *mod = path ? path : pk ? "packed.mjs" : "app.mjs";
  JSValue p = JS_Eval(ctx, src, n, mod, JS_EVAL_TYPE_MODULE);
  free(own);
  jobs();
  if (!JS_IsException(p) && JS_PromiseState(ctx, p) == JS_PROMISE_REJECTED) {
    JSValue r = JS_PromiseResult(ctx, p);
    JS_FreeValue(ctx, p);
    p = JS_Throw(ctx, r);
  }
  return !failed(p);
}
// 调 kuaw.<name>(…)，没有这个函数就跳过。返回数字结果，没有就是 -1
static double call(const char *name, int n, JSValue *a) {
  double d = -1;
  JSValue g = JS_GetGlobalObject(ctx), k = JS_GetPropertyStr(ctx, g, "kuaw"), f = JS_GetPropertyStr(ctx, k, name);
  if (JS_IsFunction(ctx, f)) {
    JSValue r = JS_Call(ctx, f, k, n, a);
    if (JS_IsNumber(r)) JS_ToFloat64(ctx, &d, r);
    failed(r);
    jobs();
  }
  JS_FreeValue(ctx, f);
  JS_FreeValue(ctx, k);
  JS_FreeValue(ctx, g);
  return d;
}
#ifdef _WIN32
static unsigned __stdcall thread(void *p) {
#else
static void *thread(void *p) {
#ifdef __APPLE__
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
#endif
  if (!boot(p)) _exit(3);
  for (;;) {
    double wait = call("ontimer", 0, NULL); // 执行到期的 setTimeout，返回离下一个还有几毫秒；没有就是 -1
    uint64_t until = wait < 0 ? 0 : kuaw_now() + (uint64_t)(wait * 1e6) + 1;
    lock();
    while (!head && (!until || kuaw_now() < until)) nap(until);
    Ev *e = head;
    if (e && !(head = e->next)) tail = &head;
    unlock();
    if (!e) continue;
    JSValue a[4] = {JS_NewUint32(ctx, e->kind), JS_NewUint32(ctx, e->node), JS_NewUint32(ctx, e->seq), JS_NewStringLen(ctx, e->s, e->n)};
    call("onevent", 4, a);
    JS_FreeValue(ctx, a[3]);
    free(e);
  }
  return 0;
}
void js_start(const char *path) { spawn_thread((void *)path); }
void js_event(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  Ev *e = malloc(sizeof *e + n);
  *e = (Ev){NULL, kind, node, seq, n};
  if (n) memcpy(e->s, s, n);
  lock();
  *tail = e;
  tail = &e->next;
  wake();
  unlock();
}
