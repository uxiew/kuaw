// QuickJS-NG 跑在自己的线程：业务卡住时，主线程照样能滚动、能打字。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "kuaw.h"
#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
#endif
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
#ifdef KUAW_WITH_EXT
static void wake_all(void) { WakeAllConditionVariable(&cv); }
static HANDLE g_js_thr;
static DWORD g_js_tid;
static bool js_is_self_thread(void) { return g_js_tid && GetCurrentThreadId() == g_js_tid; }
static void join_js_thread_os(void) {
  if (g_js_thr) {
    WaitForSingleObject(g_js_thr, INFINITE);
    CloseHandle(g_js_thr);
    g_js_thr = NULL;
    g_js_tid = 0;
  }
}
static void on_qjs_quiesce(void);
static void on_qjs_dispose(void);
static void spawn_thread(void *p) {
  kuaw_ext_set_js_lifecycle(on_qjs_quiesce, on_qjs_dispose);
  g_js_thr = (HANDLE)_beginthreadex(NULL, 8 << 20, thread, p, STACK_SIZE_PARAM_IS_A_RESERVATION, (unsigned *)&g_js_tid);
}
#else
static void spawn_thread(void *p) { _beginthreadex(NULL, 8 << 20, thread, p, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL); }
#endif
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
static uint64_t win_ft_ms(FILETIME ft) {
  uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
  return t > 116444736000000000ull ? (t - 116444736000000000ull) / 10000ull : 0ull;
}
static bool stat_utf8(const char *p, char *out, size_t cap) {
  wchar_t w[1024];
  WIN32_FILE_ATTRIBUTE_DATA fad;
  if (!p || !p[0] || !MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024) || !GetFileAttributesExW(w, GetFileExInfoStandard, &fad)) return false;
  uint64_t sz = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
  snprintf(out, cap, "%c\t%llu\t%llu", (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 'd' : 'f', (unsigned long long)sz, (unsigned long long)win_ft_ms(fad.ftLastWriteTime));
  return true;
}
static char *listdir_utf8(const char *p, size_t *out_len) {
  wchar_t w[1024], pat[1032];
  if (!p || !p[0] || !MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1020)) return NULL;
  DWORD a0 = GetFileAttributesW(w);
  if (a0 == INVALID_FILE_ATTRIBUTES || !(a0 & FILE_ATTRIBUTE_DIRECTORY)) return NULL;
  size_t wl = wcslen(w);
  while (wl > 1 && (w[wl - 1] == L'\\' || w[wl - 1] == L'/') && !(wl == 3 && w[1] == L':')) w[--wl] = 0;
  _snwprintf(pat, 1032, L"%ls\\*", w);
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW(pat, &fd);
  if (h == INVALID_HANDLE_VALUE) return NULL;
  size_t cap = 1024, len = 0;
  char *buf = malloc(cap);
  if (!buf) { FindClose(h); return NULL; }
  buf[0] = 0;
  do {
    if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
    char nm[768];
    if (!WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, nm, (int)sizeof nm, NULL, NULL)) continue;
    for (char *q = nm; *q; q++) if (*q == '\t' || *q == '\n' || *q == '\r') *q = ' ';
    uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    char line[896];
    int ln = snprintf(line, sizeof line, "%s\t%c\t%llu\t%llu\n", nm, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 'd' : 'f', (unsigned long long)sz, (unsigned long long)win_ft_ms(fd.ftLastWriteTime));
    if (ln <= 0) continue;
    while (len + (size_t)ln + 1 > cap) { cap *= 2; buf = realloc(buf, cap); }
    memcpy(buf + len, line, (size_t)ln);
    len += (size_t)ln;
    buf[len] = 0;
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  if (out_len) *out_len = len;
  return buf;
}
static bool copy_utf8(const char *from, const char *to) {
  wchar_t wf[1024], wt[1024];
  if (!from || !to || !from[0] || !to[0]) return false;
  return MultiByteToWideChar(CP_UTF8, 0, from, -1, wf, 1024) && MultiByteToWideChar(CP_UTF8, 0, to, -1, wt, 1024) && CopyFileW(wf, wt, FALSE) != 0;
}
static bool rename_utf8(const char *from, const char *to) {
  wchar_t wf[1024], wt[1024];
  if (!from || !to || !from[0] || !to[0]) return false;
  return MultiByteToWideChar(CP_UTF8, 0, from, -1, wf, 1024) && MultiByteToWideChar(CP_UTF8, 0, to, -1, wt, 1024) &&
         MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) != 0;
}
static void osinfo_utf8(char *out, size_t cap) {
  wchar_t wh[768] = L".", wt[768] = L".", wc[768] = L".", wl[85] = L"en-US", wn[256] = L"localhost";
  char home[768] = ".", tmp[768] = ".", cwd[768] = ".", loc[96] = "en-US", host[256] = "localhost";
  if (GetEnvironmentVariableW(L"USERPROFILE", wh, 768) > 0) WideCharToMultiByte(CP_UTF8, 0, wh, -1, home, (int)sizeof home, NULL, NULL);
  if (GetTempPathW(768, wt) > 0) WideCharToMultiByte(CP_UTF8, 0, wt, -1, tmp, (int)sizeof tmp, NULL, NULL);
  if (GetCurrentDirectoryW(768, wc) > 0) WideCharToMultiByte(CP_UTF8, 0, wc, -1, cwd, (int)sizeof cwd, NULL, NULL);
  if (GetUserDefaultLocaleName(wl, 85) > 0) WideCharToMultiByte(CP_UTF8, 0, wl, -1, loc, (int)sizeof loc, NULL, NULL);
  DWORD hsz = 255;
  if (GetComputerNameW(wn, &hsz)) WideCharToMultiByte(CP_UTF8, 0, wn, -1, host, (int)sizeof host, NULL, NULL);
  snprintf(out, cap, "%s\n%s\n%s\n%s\n%s\n%lu", home, tmp, cwd, loc, host, (unsigned long)GetCurrentProcessId());
}
static bool getenv_utf8(const char *key, char *out, size_t cap) {
  wchar_t wk[256], wv[2048];
  if (!key || !key[0] || !MultiByteToWideChar(CP_UTF8, 0, key, -1, wk, 256)) return false;
  SetLastError(0);
  DWORD n = GetEnvironmentVariableW(wk, wv, 2048);
  if (!n && GetLastError() == ERROR_ENVVAR_NOT_FOUND) return false;
  if (n >= 2048) return false;
  wv[n] = 0;
  WideCharToMultiByte(CP_UTF8, 0, wv, -1, out, (int)cap, NULL, NULL);
  return true;
}
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#include <pthread/qos.h>
#if !TARGET_OS_IPHONE
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/xattr.h>
extern char **environ;
#endif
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
#ifdef KUAW_WITH_EXT
static void wake_all(void) { pthread_once(&cv_once, init_cv); pthread_cond_broadcast(&cv); }
static pthread_t g_js_thr;
static bool g_js_thr_started;
static bool js_is_self_thread(void) { return g_js_thr_started && pthread_equal(pthread_self(), g_js_thr) != 0; }
static void join_js_thread_os(void) {
  if (g_js_thr_started) {
    pthread_join(g_js_thr, NULL);
    g_js_thr_started = false;
  }
}
static void on_qjs_quiesce(void);
static void on_qjs_dispose(void);
static void spawn_thread(void *p) {
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setstacksize(&a, 8 << 20);
  kuaw_ext_set_js_lifecycle(on_qjs_quiesce, on_qjs_dispose);
  if (pthread_create(&g_js_thr, &a, thread, p) == 0) g_js_thr_started = true;
  pthread_attr_destroy(&a);
}
#else
static void spawn_thread(void *p) {
  pthread_t t;
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setstacksize(&a, 8 << 20);
  pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
  pthread_create(&t, &a, thread, p);
  pthread_attr_destroy(&a);
}
#endif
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
static uint64_t posix_mtime_ms(const struct stat *st) {
#ifdef __APPLE__
  return (uint64_t)st->st_mtimespec.tv_sec * 1000ull + (uint64_t)(st->st_mtimespec.tv_nsec / 1000000L);
#else
  return (uint64_t)st->st_mtim.tv_sec * 1000ull + (uint64_t)(st->st_mtim.tv_nsec / 1000000L);
#endif
}
static bool stat_utf8(const char *p, char *out, size_t cap) {
  struct stat st;
  if (!p || !p[0] || stat(p, &st) != 0) return false;
  uint64_t sz = st.st_size > 0 ? (uint64_t)st.st_size : 0ull;
  snprintf(out, cap, "%c\t%llu\t%llu", S_ISDIR(st.st_mode) ? 'd' : 'f', (unsigned long long)sz, (unsigned long long)posix_mtime_ms(&st));
  return true;
}
static char *listdir_utf8(const char *p, size_t *out_len) {
  DIR *d = (p && p[0]) ? opendir(p) : NULL;
  if (!d) return NULL;
  size_t cap = 1024, len = 0, pl = strlen(p);
  while (pl > 1 && p[pl - 1] == '/') pl--;
  char *buf = malloc(cap);
  if (!buf) { closedir(d); return NULL; }
  buf[0] = 0;
  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
    char full[1536], nm[512];
    snprintf(nm, sizeof nm, "%s", de->d_name);
    for (char *q = nm; *q; q++) if (*q == '\t' || *q == '\n' || *q == '\r') *q = ' ';
    snprintf(full, sizeof full, "%.*s/%s", (int)pl, p, de->d_name);
    struct stat st;
    bool ok_st = stat(full, &st) == 0;
    bool is_dir = ok_st && S_ISDIR(st.st_mode);
    uint64_t sz = (ok_st && st.st_size > 0) ? (uint64_t)st.st_size : 0ull;
    uint64_t mt = ok_st ? posix_mtime_ms(&st) : 0ull;
    char line[640];
    int ln = snprintf(line, sizeof line, "%s\t%c\t%llu\t%llu\n", nm, is_dir ? 'd' : 'f', (unsigned long long)sz, (unsigned long long)mt);
    if (ln <= 0) continue;
    while (len + (size_t)ln + 1 > cap) { cap *= 2; buf = realloc(buf, cap); }
    memcpy(buf + len, line, (size_t)ln);
    len += (size_t)ln;
    buf[len] = 0;
  }
  closedir(d);
  if (out_len) *out_len = len;
  return buf;
}
static bool copy_utf8(const char *from, const char *to) {
  if (!from || !to || !from[0] || !to[0]) return false;
  struct stat st;
  if (stat(from, &st) != 0 || S_ISDIR(st.st_mode)) return false;
  FILE *rf = fopen(from, "rb");
  if (!rf) return false;
  FILE *wf = fopen(to, "wb");
  if (!wf) { fclose(rf); return false; }
  uint8_t chunk[16384];
  bool ok = true;
  size_t r = 0;
  while ((r = fread(chunk, 1, sizeof chunk, rf)) > 0) {
    if (fwrite(chunk, 1, r, wf) != r) { ok = false; break; }
  }
  if (ferror(rf)) ok = false;
  fclose(rf);
  (void)fchmod(fileno(wf), st.st_mode & 0777);
  if (fclose(wf) != 0) ok = false;
  if (!ok) (void)unlink(to);
  return ok;
}
static bool rename_utf8(const char *from, const char *to) {
  if (!from || !to || !from[0] || !to[0]) return false;
  if (rename(from, to) == 0) return true;
  if (errno == EXDEV && copy_utf8(from, to)) {
    (void)unlink(from);
    return true;
  }
  return false;
}
static void osinfo_utf8(char *out, size_t cap) {
  const char *home = getenv("HOME");
  const char *tmp = getenv("TMPDIR");
  const char *loc = getenv("LC_ALL");
  if (!loc || !loc[0]) loc = getenv("LANG");
  char cwd[1024] = ".", host[256] = "localhost";
  if (!getcwd(cwd, sizeof cwd)) snprintf(cwd, sizeof cwd, ".");
  if (gethostname(host, sizeof host - 1) != 0) snprintf(host, sizeof host, "localhost");
  host[sizeof host - 1] = 0;
  snprintf(out, cap, "%s\n%s\n%s\n%s\n%s\n%lu",
           (home && home[0]) ? home : ".",
           (tmp && tmp[0]) ? tmp : "/tmp",
           cwd,
           (loc && loc[0]) ? loc : "en_US.UTF-8",
           host,
           (unsigned long)getpid());
}
static bool getenv_utf8(const char *key, char *out, size_t cap) {
  const char *v = (key && key[0]) ? getenv(key) : NULL;
  if (!v) return false;
  snprintf(out, cap, "%s", v);
  return true;
}
#endif

typedef struct Ev {
  struct Ev *next;
#ifdef KUAW_WITH_EXT
  uint64_t qseq;
#endif
  uint32_t kind, node, seq, n;
  char s[];
} Ev;
static Ev *head, **tail = &head;
#ifdef KUAW_WITH_EXT
static uint64_t g_qseq;
static volatile int g_js_stop_req;
static bool g_js_quiesced;
static int qjs_interrupt_cb(JSContext *c, void *opaque) {
  (void)c;
  (void)opaque;
  return g_js_stop_req ? 1 : 0;
}
#endif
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
#ifndef _WIN32
  if (f && ac > 2 && JS_ToBool(c, av[2]) > 0) (void)fchmod(fileno(f), 0600); // 要赶在写内容之前
#endif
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
FN(f_stat_file) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  char out[128];
  bool ok = stat_utf8(p, out, sizeof out);
  JS_FreeCString(c, p);
  return ok ? JS_NewString(c, out) : JS_NULL;
}
FN(f_list_dir) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  size_t len = 0;
  char *buf = listdir_utf8(p, &len);
  JS_FreeCString(c, p);
  if (!buf) return JS_NULL;
  JSValue v = JS_NewStringLen(c, buf, len);
  free(buf);
  return v;
}
FN(f_rename_file) {
  const char *from = JS_ToCString(c, av[0]);
  const char *to = from ? JS_ToCString(c, av[1]) : NULL;
  if (!from || !to) { JS_FreeCString(c, from); return JS_EXCEPTION; }
  bool ok = rename_utf8(from, to);
  JS_FreeCString(c, to);
  JS_FreeCString(c, from);
  return JS_NewBool(c, ok);
}
FN(f_copy_file) {
  const char *from = JS_ToCString(c, av[0]);
  const char *to = from ? JS_ToCString(c, av[1]) : NULL;
  if (!from || !to) { JS_FreeCString(c, from); return JS_EXCEPTION; }
  bool ok = copy_utf8(from, to);
  JS_FreeCString(c, to);
  JS_FreeCString(c, from);
  return JS_NewBool(c, ok);
}
FN(f_os_info) {
  char out[3072];
  osinfo_utf8(out, sizeof out);
  return JS_NewString(c, out);
}
FN(f_get_env) {
  const char *k = JS_ToCString(c, av[0]);
  if (!k) return JS_EXCEPTION;
  char out[4096];
  bool ok = getenv_utf8(k, out, sizeof out);
  JS_FreeCString(c, k);
  return ok ? JS_NewString(c, out) : JS_NULL;
}

static const char *platform_info_str(void) {
#if defined(_WIN32)
#if defined(__aarch64__) || defined(_M_ARM64)
  return "windows-arm64";
#else
  return "windows-x64";
#endif
#elif defined(__ANDROID__)
#if defined(__aarch64__)
  return "android-arm64";
#else
  return "android-x64";
#endif
#elif defined(__APPLE__) && TARGET_OS_IPHONE
  return "ios-arm64";
#elif defined(__APPLE__)
#if defined(__aarch64__)
  return "macos-arm64";
#else
  return "macos-x64";
#endif
#else
#if defined(__aarch64__)
  return "linux-arm64";
#else
  return "linux-x64";
#endif
#endif
}

static bool self_exe_utf8(char *out, size_t cap) {
  if (!out || cap < 4) return false;
  out[0] = 0;
#ifdef _WIN32
  wchar_t ew[1024];
  DWORD en = GetEnvironmentVariableW(L"KUAW_UPDATER_EXE", ew, 1024);
  if (en > 0 && en < 1024 && WideCharToMultiByte(CP_UTF8, 0, ew, -1, out, (int)cap, NULL, NULL) > 1) return true;
  DWORD n = GetModuleFileNameW(NULL, ew, 1024);
  return n > 0 && n < 1024 && WideCharToMultiByte(CP_UTF8, 0, ew, -1, out, (int)cap, NULL, NULL) > 1;
#else
  const char *ov = getenv("KUAW_UPDATER_EXE");
  if (ov && ov[0]) {
    snprintf(out, cap, "%s", ov);
    return true;
  }
#if defined(__APPLE__) && !TARGET_OS_IPHONE
  char raw[2048], real[2048];
  uint32_t sz = sizeof raw;
  if (_NSGetExecutablePath(raw, &sz) != 0) return false;
  const char *use = realpath(raw, real) ? real : raw;
  snprintf(out, cap, "%s", use);
  return out[0] != 0;
#elif !defined(__APPLE__) && !defined(__ANDROID__)
  ssize_t r = readlink("/proc/self/exe", out, cap - 1);
  if (r <= 0) return false;
  out[r] = 0;
  return true;
#else
  return false;
#endif
#endif
}

static void cleanup_old_exe(void) {
#if !defined(__ANDROID__) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
  char exe[1024], oldp[1040];
  if (!self_exe_utf8(exe, sizeof exe)) return;
  snprintf(oldp, sizeof oldp, "%s.old", exe);
#ifdef _WIN32
  wchar_t w[1040];
  if (MultiByteToWideChar(CP_UTF8, 0, oldp, -1, w, 1040) && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES) {
    for (int i = 0; i < 4 && !DeleteFileW(w); i++) Sleep(35);
  }
#else
  if (exists_utf8(oldp)) (void)unlink(oldp);
#endif
#endif
}

static void *qjs_raw_buf_realloc(JSRuntime *r, void *opaque, void *ptr, size_t size) {
  (void)r;
  (void)opaque;
  if (size == 0) {
    free(ptr);
    return NULL;
  }
  return realloc(ptr, size);
}

FN(f_platform_info) { return JS_NewString(c, platform_info_str()); }
FN(f_exe_path) {
  char out[1024];
  return JS_NewString(c, self_exe_utf8(out, sizeof out) ? out : "");
}
FN(f_read_bytes) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  size_t n = 0;
  char *b = slurp(p, &n);
  JS_FreeCString(c, p);
  if (!b) return JS_NULL;
  JSValue ab = JS_NewArrayBuffer(c, (uint8_t *)b, n, 0, qjs_raw_buf_realloc, NULL, false);
  if (JS_IsException(ab)) free(b);
  return ab;
}
FN(f_write_bytes) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  size_t cap = 0;
  uint8_t *base = ac > 1 ? JS_GetArrayBuffer(c, &cap, av[1]) : NULL;
  uint32_t off = 0, len = (uint32_t)cap;
  if (!base || (ac > 2 && !JS_IsUndefined(av[2]) && JS_ToUint32(c, &off, av[2])) ||
      (ac > 3 && !JS_IsUndefined(av[3]) && JS_ToUint32(c, &len, av[3])) ||
      (size_t)off > cap || (size_t)len > cap - (size_t)off) {
    JS_FreeCString(c, p);
    return JS_ThrowRangeError(c, "writeBytes slice");
  }
  bool append = ac > 4 && JS_ToBool(c, av[4]) > 0;
  FILE *f = open_utf8(p, append ? "ab" : "wb");
  bool ok = f && (!len || fwrite(base + off, 1, len, f) == len) && fclose(f) == 0;
  if (f && !ok) fclose(f);
  JS_FreeCString(c, p);
  return JS_NewBool(c, ok);
}

#if !defined(__ANDROID__) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
static bool valid_target_exe_magic(const uint8_t *h, size_t n) {
#ifdef _WIN32
  return n >= 64 && h[0] == 'M' && h[1] == 'Z';
#elif defined(__APPLE__)
  if (n < 32) return false;
  bool thin64 = h[0] == 0xcf && h[1] == 0xfa && h[2] == 0xed && h[3] == 0xfe;
  bool fat = h[0] == 0xca && h[1] == 0xfe && h[2] == 0xba && h[3] == 0xbe && h[7] >= 1 && h[7] <= 8;
  return thin64 || fat;
#else
  return n >= 64 && h[0] == 0x7f && h[1] == 'E' && h[2] == 'L' && h[3] == 'F' && h[4] == 2;
#endif
}

static const char *replace_exe_utf8(const char *staged, const char *target_arg) {
  if (!staged || !staged[0]) return "ERR_NO_STAGED";
  char self_buf[1024];
  const char *target = (target_arg && target_arg[0]) ? target_arg : (self_exe_utf8(self_buf, sizeof self_buf) ? self_buf : NULL);
  if (!target || !target[0]) return "ERR_NO_TARGET";
  FILE *sf = open_utf8(staged, "rb");
  if (!sf) return "ERR_NO_STAGED";
  uint8_t hdr[64];
  size_t rd = fread(hdr, 1, sizeof hdr, sf);
  fclose(sf);
  if (!valid_target_exe_magic(hdr, rd)) return "ERR_BAD_BINARY";

#ifdef _WIN32
  wchar_t sw[1024], tw[1024], ow[1048], pw[1048];
  if (!MultiByteToWideChar(CP_UTF8, 0, staged, -1, sw, 1024) || !MultiByteToWideChar(CP_UTF8, 0, target, -1, tw, 1024)) return "ERR_BAD_PATH";
  _snwprintf(ow, 1048, L"%ls.old", tw);
  _snwprintf(pw, 1048, L"%ls.kuaw-swap", tw);
  if (!MoveFileExW(sw, pw, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)) {
    return GetLastError() == ERROR_ACCESS_DENIED ? "ERR_PERMISSION_DENIED" : "ERR_STAGE_FAILED";
  }
  if (GetFileAttributesW(ow) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(ow)) {
    wchar_t aw[1064];
    _snwprintf(aw, 1064, L"%ls.%lu", ow, (unsigned long)GetTickCount());
    (void)MoveFileExW(ow, aw, MOVEFILE_REPLACE_EXISTING);
  }
  bool had_target = GetFileAttributesW(tw) != INVALID_FILE_ATTRIBUTES;
  if (had_target && !MoveFileExW(tw, ow, MOVEFILE_REPLACE_EXISTING)) {
    DWORD err = GetLastError();
    (void)DeleteFileW(pw);
    return err == ERROR_ACCESS_DENIED ? "ERR_PERMISSION_DENIED" : "ERR_BACKUP_FAILED";
  }
  if (!MoveFileExW(pw, tw, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    if (had_target) (void)MoveFileExW(ow, tw, MOVEFILE_REPLACE_EXISTING);
    (void)DeleteFileW(pw);
    return "ERR_SWAP_FAILED";
  }
  (void)DeleteFileW(ow);
  return NULL;
#else
  struct stat tst;
  mode_t mode = (stat(target, &tst) == 0 ? (tst.st_mode & 0777) : 0755) | 0755;
  int sfd = open(staged, O_RDONLY);
  if (sfd >= 0) {
    (void)fsync(sfd);
    close(sfd);
  }
  if (chmod(staged, mode) != 0) return "ERR_CHMOD_FAILED";
#ifdef __APPLE__
  (void)removexattr(staged, "com.apple.quarantine", 0);
#endif
  if (rename(staged, target) == 0) return NULL;
  if (errno == EACCES || errno == EPERM || errno == EROFS) return "ERR_PERMISSION_DENIED";
  if (errno != EXDEV) return "ERR_RENAME_FAILED";
  char swap_p[1064];
  snprintf(swap_p, sizeof swap_p, "%s.kuaw-swap.%d", target, (int)getpid());
  size_t sz = 0;
  char *raw = slurp(staged, &sz);
  if (!raw) return "ERR_NO_STAGED";
  FILE *wf = fopen(swap_p, "wb");
  if (!wf) {
    int e = errno;
    free(raw);
    return (e == EACCES || e == EPERM || e == EROFS) ? "ERR_PERMISSION_DENIED" : "ERR_STAGE_FAILED";
  }
  bool copied = (!sz || fwrite(raw, 1, sz, wf) == sz) && fflush(wf) == 0 && fsync(fileno(wf)) == 0;
  (void)fchmod(fileno(wf), mode);
  if (fclose(wf) != 0) copied = false;
  free(raw);
  if (!copied) {
    (void)unlink(swap_p);
    return "ERR_STAGE_FAILED";
  }
#ifdef __APPLE__
  (void)removexattr(swap_p, "com.apple.quarantine", 0);
#endif
  if (rename(swap_p, target) != 0) {
    int e = errno;
    (void)unlink(swap_p);
    return (e == EACCES || e == EPERM || e == EROFS) ? "ERR_PERMISSION_DENIED" : "ERR_RENAME_FAILED";
  }
  (void)unlink(staged);
  return NULL;
#endif
}

static bool relaunch_exe_utf8(const char *target_arg, const char *raw_args) {
  char self_buf[1024];
  const char *target = (target_arg && target_arg[0]) ? target_arg : (self_exe_utf8(self_buf, sizeof self_buf) ? self_buf : NULL);
  if (!target || !target[0] || !exists_utf8(target)) return false;
  char *dup_args = (raw_args && raw_args[0]) ? strdup(raw_args) : NULL;
  char *argv[20];
  int argc = 0;
  argv[argc++] = (char *)target;
  if (dup_args) {
    char *cur = dup_args;
    while (*cur && argc < 19) {
      char *nl = strchr(cur, '\n');
      if (nl) *nl = 0;
      if (*cur) argv[argc++] = cur;
      if (!nl) break;
      cur = nl + 1;
    }
  }
  argv[argc] = NULL;
#ifdef _WIN32
  wchar_t tw[1024], cmdw[4096];
  if (!MultiByteToWideChar(CP_UTF8, 0, target, -1, tw, 1024)) { free(dup_args); return false; }
  size_t pos = (size_t)_snwprintf(cmdw, 4096, L"\"%ls\"", tw);
  for (int i = 1; i < argc && pos + 8 < 4096; i++) {
    wchar_t aw[512];
    if (MultiByteToWideChar(CP_UTF8, 0, argv[i], -1, aw, 512)) {
      pos += (size_t)_snwprintf(cmdw + pos, 4096 - pos, L" \"%ls\"", aw);
    }
  }
  if (g_before_relaunch) g_before_relaunch();
  STARTUPINFOW si;
  PROCESS_INFORMATION pi;
  memset(&si, 0, sizeof si);
  memset(&pi, 0, sizeof pi);
  si.cb = sizeof si;
  BOOL ok = CreateProcessW(tw, cmdw, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
  if (ok) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
  free(dup_args);
  return ok != 0;
#elif defined(__APPLE__)
  if (g_before_relaunch) g_before_relaunch();
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  posix_spawnattr_t at;
  posix_spawnattr_init(&at);
  posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);
  pid_t pid = 0;
  int rc = posix_spawn(&pid, target, &fa, &at, argv, environ);
  posix_spawnattr_destroy(&at);
  posix_spawn_file_actions_destroy(&fa);
  free(dup_args);
  return rc == 0;
#else
  if (g_before_relaunch) g_before_relaunch();
  pid_t pid = fork();
  if (pid < 0) { free(dup_args); return false; }
  if (pid == 0) {
    (void)setsid();
    int devnull = open("/dev/null", O_RDONLY);
    if (devnull >= 0) {
      (void)dup2(devnull, 0);
      if (devnull > 2) close(devnull);
    }
    for (int fd = 3; fd < 256; fd++) close(fd);
    execv(target, argv);
    _exit(127);
  }
  free(dup_args);
  return true;
#endif
}
#endif

FN(f_replace_exe) {
  const char *staged = ac > 0 ? JS_ToCString(c, av[0]) : NULL;
  if (!staged) return JS_EXCEPTION;
  const char *target = (ac > 1 && !JS_IsUndefined(av[1]) && !JS_IsNull(av[1])) ? JS_ToCString(c, av[1]) : NULL;
#if !defined(__ANDROID__) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
  const char *err = replace_exe_utf8(staged, target);
#else
  const char *err = "ERR_UNSUPPORTED_MOBILE";
#endif
  JS_FreeCString(c, target);
  JS_FreeCString(c, staged);
  return JS_NewString(c, err ? err : "");
}
FN(f_relaunch) {
  const char *target = (ac > 0 && !JS_IsUndefined(av[0]) && !JS_IsNull(av[0])) ? JS_ToCString(c, av[0]) : NULL;
  const char *args = (ac > 1 && !JS_IsUndefined(av[1]) && !JS_IsNull(av[1])) ? JS_ToCString(c, av[1]) : NULL;
#if !defined(__ANDROID__) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
  bool ok = relaunch_exe_utf8(target, args);
#else
  bool ok = false;
#endif
  JS_FreeCString(c, args);
  JS_FreeCString(c, target);
  return JS_NewBool(c, ok);
}

static void report(const char *what, JSValueConst x) {
#ifdef KUAW_WITH_EXT
  if (g_js_stop_req) return;
#endif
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

#ifdef KUAW_WITH_EXT
typedef struct {
  KuawExtFreeFn free_fn;
  void *opaque;
  size_t len;
} QjsExtBufMeta;

static void *qjs_ext_buf_realloc(JSRuntime *r, void *opaque, void *ptr, size_t size) {
  (void)r;
  QjsExtBufMeta *m = (QjsExtBufMeta *)opaque;
  if (size == 0) {
    if (m) {
      if (m->free_fn && ptr) m->free_fn(ptr, m->len, m->opaque);
      free(m);
    }
    return NULL;
  }
  return NULL;
}

static JSValue wrap_ext_output_buffer(JSContext *c, KuawExtBuffer *ob) {
  if (!ob->present) return JS_NULL;
  uint8_t *ptr = ob->data;
  if (!ptr) {
    ptr = (uint8_t *)malloc(1);
    if (!ptr) return JS_ThrowOutOfMemory(c);
    ptr[0] = 0;
    ob->free_fn = kuaw_ext_std_free;
    ob->opaque = NULL;
  }
  QjsExtBufMeta *m = (QjsExtBufMeta *)malloc(sizeof *m);
  if (!m) return JS_ThrowOutOfMemory(c);
  m->free_fn = ob->free_fn;
  m->opaque = ob->opaque;
  m->len = ob->len;
  JSValue ab = JS_NewArrayBuffer(c, ptr, ob->len, 0, qjs_ext_buf_realloc, m, false);
  if (JS_IsException(ab)) {
    if (m->free_fn) m->free_fn(ptr, m->len, m->opaque);
    free(m);
    ob->present = false;
    ob->data = NULL;
    return ab;
  }
  // 所有权已零拷贝移交 QuickJS ArrayBuffer，清空原结构体防止二次释放
  ob->present = false;
  ob->data = NULL;
  ob->free_fn = NULL;
  return ab;
}

typedef struct ExtPin {
  struct ExtPin *next;
  uint32_t req_id;
  JSValue ab;
  bool transfer;
} ExtPin;
static ExtPin *g_ext_pins;

typedef struct ExtDone {
  struct ExtDone *next;
  uint64_t qseq;
  uint32_t req_id;
  KuawExtResult res;
} ExtDone;
static ExtDone *ext_head, **ext_tail = &ext_head;

static void on_qjs_ext_done(uint32_t req_id, KuawExtResult *res, void *ud) {
  (void)ud;
  ExtDone *d = (ExtDone *)malloc(sizeof *d);
  if (!d) {
    kuaw_ext_result_dispose(res);
    return;
  }
  d->next = NULL;
  d->req_id = req_id;
  d->res = *res;
  memset(res, 0, sizeof *res);
  lock();
  d->qseq = ++g_qseq;
  *ext_tail = d;
  ext_tail = &d->next;
  wake();
  unlock();
}

static void on_qjs_ext_event(const char *ext_name, const char *event_name, const char *json_utf8, size_t json_len) {
  size_t l1 = strlen(ext_name), l2 = strlen(event_name);
  size_t tot = l1 + 1 + l2 + 1 + json_len;
  char *buf = (char *)malloc(tot + 1);
  if (!buf) return;
  memcpy(buf, ext_name, l1);
  buf[l1] = '\t';
  memcpy(buf + l1 + 1, event_name, l2);
  buf[l1 + 1 + l2] = '\n';
  if (json_len) memcpy(buf + l1 + 2 + l2, json_utf8, json_len);
  buf[tot] = 0;
  js_event(EV_EXT, 0, 0, buf, (uint32_t)tot);
  free(buf);
}

static bool extract_slice_arg(JSContext *c, JSValueConst ab_val, JSValueConst off_val, JSValueConst len_val,
                              const uint8_t **out_ptr, size_t *out_len) {
  *out_ptr = NULL;
  *out_len = 0;
  if (JS_IsNull(ab_val) || JS_IsUndefined(ab_val)) return true;
  size_t cap = 0;
  uint8_t *base = JS_GetArrayBuffer(c, &cap, ab_val);
  if (!base) return false;
  uint32_t off = 0, sub = (uint32_t)cap;
  if (!JS_IsUndefined(off_val)) JS_ToUint32(c, &off, off_val);
  if (!JS_IsUndefined(len_val)) JS_ToUint32(c, &sub, len_val);
  if ((size_t)off > cap || (size_t)sub > cap - (size_t)off) {
    JS_ThrowRangeError(c, "ext input slice out of bounds");
    return false;
  }
  *out_ptr = base + off;
  *out_len = (size_t)sub;
  return true;
}

FN(f_ext_list) {
  char stack_buf[4096];
  size_t n = kuaw_ext_list_json(stack_buf, sizeof stack_buf);
  if (n < sizeof stack_buf) return JS_NewStringLen(c, stack_buf, n);
  char *heap_buf = (char *)malloc(n + 1);
  if (!heap_buf) return JS_ThrowOutOfMemory(c);
  kuaw_ext_list_json(heap_buf, n + 1);
  JSValue v = JS_NewStringLen(c, heap_buf, n);
  free(heap_buf);
  return v;
}

FN(f_ext_sync) {
  size_t tlen = 0, in_len = 0;
  const char *ext = JS_ToCString(c, av[0]);
  const char *meth = ext ? JS_ToCString(c, av[1]) : NULL;
  const char *txt = (ext && meth) ? JS_ToCStringLen(c, &tlen, av[2]) : NULL;
  const uint8_t *in_ptr = NULL;
  if (!ext || !meth || !txt || (ac > 3 && !extract_slice_arg(c, av[3], ac > 4 ? av[4] : JS_UNDEFINED, ac > 5 ? av[5] : JS_UNDEFINED, &in_ptr, &in_len))) {
    JS_FreeCString(c, txt);
    JS_FreeCString(c, meth);
    JS_FreeCString(c, ext);
    return JS_EXCEPTION;
  }
  KuawExtResult res;
  kuaw_ext_call_sync(ext, meth, txt, tlen, in_ptr, in_len, &res);
  JS_FreeCString(c, txt);
  JS_FreeCString(c, meth);
  JS_FreeCString(c, ext);
  if (ac > 6 && JS_ToBool(c, av[6]) > 0 && ac > 3 && !JS_IsNull(av[3]) && !JS_IsUndefined(av[3])) {
    JS_DetachArrayBuffer(c, av[3]);
  }
  JSValue obj = JS_NewObject(c);
  JS_SetPropertyStr(c, obj, "ok", JS_NewBool(c, res.ok));
  JS_SetPropertyStr(c, obj, "text", JS_NewStringLen(c, res.text ? res.text : "", res.text ? res.text_len : 0));
  if (res.output.present) {
    JSValue ab = wrap_ext_output_buffer(c, &res.output);
    if (JS_IsException(ab)) {
      JS_FreeValue(c, obj);
      kuaw_ext_result_dispose(&res);
      return JS_EXCEPTION;
    }
    JS_SetPropertyStr(c, obj, "buffer", ab);
  }
  kuaw_ext_result_dispose(&res);
  return obj;
}

FN(f_ext_async) {
  uint32_t req_id = 0;
  size_t tlen = 0, in_len = 0;
  if (JS_ToUint32(c, &req_id, av[0]) || !req_id) return JS_ThrowRangeError(c, "extAsync reqId");
  const char *ext = JS_ToCString(c, av[1]);
  const char *meth = ext ? JS_ToCString(c, av[2]) : NULL;
  const char *txt = (ext && meth) ? JS_ToCStringLen(c, &tlen, av[3]) : NULL;
  const uint8_t *in_ptr = NULL;
  if (!ext || !meth || !txt || (ac > 4 && !extract_slice_arg(c, av[4], ac > 5 ? av[5] : JS_UNDEFINED, ac > 6 ? av[6] : JS_UNDEFINED, &in_ptr, &in_len))) {
    JS_FreeCString(c, txt);
    JS_FreeCString(c, meth);
    JS_FreeCString(c, ext);
    return JS_EXCEPTION;
  }
  bool has_ab = ac > 4 && !JS_IsNull(av[4]) && !JS_IsUndefined(av[4]);
  bool transfer = ac > 7 && JS_ToBool(c, av[7]) > 0;
  if (has_ab) {
    ExtPin *pin = (ExtPin *)malloc(sizeof *pin);
    if (pin) {
      pin->req_id = req_id;
      pin->ab = JS_DupValue(c, av[4]);
      pin->transfer = transfer;
      pin->next = g_ext_pins;
      g_ext_pins = pin;
      if (transfer) JS_SetImmutableArrayBuffer(av[4], true);
    }
  }
  bool ok = kuaw_ext_call_async(req_id, ext, meth, txt, tlen, in_ptr, in_len, on_qjs_ext_done, NULL);
  JS_FreeCString(c, txt);
  JS_FreeCString(c, meth);
  JS_FreeCString(c, ext);
  if (!ok && has_ab) {
    ExtPin **pp = &g_ext_pins;
    while (*pp) {
      if ((*pp)->req_id == req_id) {
        ExtPin *rm = *pp;
        *pp = rm->next;
        JS_FreeValue(c, rm->ab);
        free(rm);
        break;
      }
      pp = &(*pp)->next;
    }
  }
  return JS_NewBool(c, ok);
}

static void release_ext_pin(uint32_t req_id) {
  ExtPin **pp = &g_ext_pins;
  while (*pp) {
    if ((*pp)->req_id == req_id) {
      ExtPin *rm = *pp;
      *pp = rm->next;
      if (rm->transfer) {
        JS_SetImmutableArrayBuffer(rm->ab, false);
        JS_DetachArrayBuffer(ctx, rm->ab);
      }
      JS_FreeValue(ctx, rm->ab);
      free(rm);
      return;
    }
    pp = &(*pp)->next;
  }
}

static void on_qjs_quiesce(void) {
  if (js_is_self_thread()) return;
  lock();
#ifdef _WIN32
  bool running = g_js_thr != NULL;
#else
  bool running = g_js_thr_started;
#endif
  if (running) {
    g_js_stop_req = 1;
    wake_all();
    while (!g_js_quiesced) nap(0);
  }
  unlock();
}

static void on_qjs_dispose(void) {
  if (js_is_self_thread()) return;
  kuaw_ext_set_event_sink(NULL);
  kuaw_ext_set_js_lifecycle(NULL, NULL);
  lock();
  g_js_stop_req = 2;
  wake_all();
  unlock();
  join_js_thread_os();
}
#endif

static bool boot(const char *path) {
  static const struct {
    const char *n;
    JSCFunction *f;
    int c;
  } fs[] = {
    {"now", f_now, 0}, {"cpu", f_cpu, 0}, {"submit", f_submit, 2}, {"strs", f_strs, 4},
    {"log", f_log, 1}, {"mem", f_mem, 0}, {"readFile", f_read_file, 1}, {"writeFile", f_write_file, 3},
    {"existsFile", f_exists_file, 1}, {"mkdirp", f_mkdirp, 1}, {"removeFile", f_remove_file, 1}, {"dataDir", f_data_dir, 1},
    {"platformInfo", f_platform_info, 0}, {"exePath", f_exe_path, 0}, {"readBytes", f_read_bytes, 1},
    {"writeBytes", f_write_bytes, 5}, {"replaceExe", f_replace_exe, 2}, {"relaunch", f_relaunch, 2},
    {"statFile", f_stat_file, 1}, {"listDir", f_list_dir, 1}, {"renameFile", f_rename_file, 2},
    {"copyFile", f_copy_file, 2}, {"osInfo", f_os_info, 0}, {"getEnv", f_get_env, 1}
#ifdef KUAW_WITH_EXT
    , {"extList", f_ext_list, 0}, {"extSync", f_ext_sync, 7}, {"extAsync", f_ext_async, 8}
#endif
  };
  cleanup_old_exe();
#ifdef KUAW_WITH_EXT
  kuaw_ext_set_event_sink(on_qjs_ext_event);
  kuaw_ext_init_all();
#endif
  rt = JS_NewRuntime();
  JS_SetMaxStackSize(rt, 4 << 20);
  JS_SetHostPromiseRejectionTracker(rt, rejected, NULL);
#ifdef KUAW_WITH_EXT
  JS_SetInterruptHandler(rt, qjs_interrupt_cb, NULL);
#endif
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
  if (!own && src[0] == 1) { // 压缩存放的。JS 源码不会以它开头
    src = own = kuaw_unpack_js((const uint8_t *)src, n, &n);
    if (!own) {
      fprintf(stderr, "程序里的 JS 解不开，文件可能没下载完整\n");
      return false;
    }
  }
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
#ifdef KUAW_WITH_EXT
    if (g_js_stop_req) break;
#endif
    double wait = call("ontimer", 0, NULL); // 执行到期的 setTimeout，返回离下一个还有几毫秒；没有就是 -1
    uint64_t until = wait < 0 ? 0 : kuaw_now() + (uint64_t)(wait * 1e6) + 1;
    lock();
#ifdef KUAW_WITH_EXT
    while (!g_js_stop_req && !head && !ext_head && (!until || kuaw_now() < until)) nap(until);
    if (g_js_stop_req) { unlock(); break; }
    bool take_ext = ext_head && (!head || ext_head->qseq < head->qseq);
    ExtDone *ed = take_ext ? ext_head : NULL;
    if (ed && !(ext_head = ed->next)) ext_tail = &ext_head;
    Ev *e = take_ext ? NULL : head;
#else
    while (!head && (!until || kuaw_now() < until)) nap(until);
    Ev *e = head;
#endif
    if (e && !(head = e->next)) tail = &head;
    unlock();
#ifdef KUAW_WITH_EXT
    if (ed) {
      release_ext_pin(ed->req_id);
      JSValue ab = ed->res.output.present ? wrap_ext_output_buffer(ctx, &ed->res.output) : JS_NULL;
      if (JS_IsException(ab)) {
        failed(ab);
        ab = JS_NULL;
      }
      JSValue ea[4] = {
        JS_NewUint32(ctx, ed->req_id),
        JS_NewUint32(ctx, ed->res.ok ? 1u : 0u),
        JS_NewStringLen(ctx, ed->res.text ? ed->res.text : "", ed->res.text ? ed->res.text_len : 0u),
        ab,
      };
      call("onext", 4, ea);
      JS_FreeValue(ctx, ea[2]);
      JS_FreeValue(ctx, ea[3]);
      kuaw_ext_result_dispose(&ed->res);
      free(ed);
      continue;
    }
#endif
    if (!e) continue;
    JSValue a[4] = {JS_NewUint32(ctx, e->kind), JS_NewUint32(ctx, e->node), JS_NewUint32(ctx, e->seq), JS_NewStringLen(ctx, e->s, e->n)};
    call("onevent", 4, a);
    JS_FreeValue(ctx, a[3]);
    free(e);
  }
#ifdef KUAW_WITH_EXT
  lock();
  g_js_quiesced = true;
  wake_all();
  while (g_js_stop_req < 2) nap(0);
  unlock();

  while (g_ext_pins) {
    ExtPin *rm = g_ext_pins;
    g_ext_pins = rm->next;
    if (rm->transfer) JS_SetImmutableArrayBuffer(rm->ab, false);
    JS_FreeValue(ctx, rm->ab);
    free(rm);
  }
  lock();
  while (ext_head) {
    ExtDone *ed = ext_head;
    ext_head = ed->next;
    kuaw_ext_result_dispose(&ed->res);
    free(ed);
  }
  ext_tail = &ext_head;
  while (head) {
    Ev *ev = head;
    head = ev->next;
    free(ev);
  }
  tail = &head;
  unlock();
  if (ctx) { JS_FreeContext(ctx); ctx = NULL; }
  if (rt) { JS_FreeRuntime(rt); rt = NULL; }
#endif
  return 0;
}
void js_start(const char *path) { spawn_thread((void *)path); }
void js_event(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
#ifdef KUAW_WITH_EXT
  if (g_js_stop_req >= 2) return;
#endif
  Ev *e = malloc(sizeof *e + n);
  e->next = NULL;
  e->kind = kind; e->node = node; e->seq = seq; e->n = n;
  if (n) memcpy(e->s, s, n);
  lock();
#ifdef KUAW_WITH_EXT
  e->qseq = ++g_qseq;
#endif
  *tail = e;
  tail = &e->next;
  wake();
  unlock();
}
