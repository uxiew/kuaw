// 引擎无关的 JS 宿主线程、跨平台 UTF-8 文件/系统服务、单文件自更新原语与四阶段有序停机调度器。
// JS 引擎跑在独立后台线程：业务代码或同步计算耗时较长时，UI 主线程照样 120Hz 滚动与响应输入法。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "js_host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include KUAW_BUNDLE // 构建脚本生成的 app_js / app_js_len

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
static unsigned __stdcall js_thread_main(void *p);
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
static void on_js_quiesce(void);
static void on_js_dispose(void);
static void spawn_thread(void *p) {
  kuaw_ext_set_js_lifecycle(on_js_quiesce, on_js_dispose);
  g_js_thr = (HANDLE)_beginthreadex(NULL, 8 << 20, js_thread_main, p, STACK_SIZE_PARAM_IS_A_RESERVATION, (unsigned *)&g_js_tid);
}
#else
static void spawn_thread(void *p) { _beginthreadex(NULL, 8 << 20, js_thread_main, p, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL); }
#endif
static FILE *open_utf8(const char *p, const char *mode) {
  wchar_t w[1024], m[16];
  return MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024) && MultiByteToWideChar(CP_UTF8, 0, mode, -1, m, 16) ? _wfopen(w, m) : NULL;
}
bool js_host_exists(const char *p) {
  wchar_t w[1024];
  if (!p || !p[0] || !MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024)) return false;
  return GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
}
bool js_host_mkdirp(const char *p) {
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
bool js_host_remove(const char *p) {
  wchar_t w[1024];
  if (!p || !p[0] || !MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024)) return false;
  DWORD a = GetFileAttributesW(w);
  if (a == INVALID_FILE_ATTRIBUTES) return false;
  return (a & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(w) != 0 : DeleteFileW(w) != 0;
}
void js_host_datadir(const char *app, char *out, size_t cap) {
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
bool js_host_stat(const char *p, char *out, size_t cap) {
  wchar_t w[1024];
  WIN32_FILE_ATTRIBUTE_DATA fad;
  if (!p || !p[0] || !MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024) || !GetFileAttributesExW(w, GetFileExInfoStandard, &fad)) return false;
  uint64_t sz = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
  snprintf(out, cap, "%c\t%llu\t%llu", (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 'd' : 'f', (unsigned long long)sz, (unsigned long long)win_ft_ms(fad.ftLastWriteTime));
  return true;
}
char *js_host_listdir(const char *p, size_t *out_len) {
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
bool js_host_copy(const char *from, const char *to) {
  wchar_t wf[1024], wt[1024];
  if (!from || !to || !from[0] || !to[0]) return false;
  return MultiByteToWideChar(CP_UTF8, 0, from, -1, wf, 1024) && MultiByteToWideChar(CP_UTF8, 0, to, -1, wt, 1024) && CopyFileW(wf, wt, FALSE) != 0;
}
bool js_host_rename(const char *from, const char *to) {
  wchar_t wf[1024], wt[1024];
  if (!from || !to || !from[0] || !to[0]) return false;
  return MultiByteToWideChar(CP_UTF8, 0, from, -1, wf, 1024) && MultiByteToWideChar(CP_UTF8, 0, to, -1, wt, 1024) &&
         MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) != 0;
}
void js_host_osinfo(char *out, size_t cap) {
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
bool js_host_getenv(const char *key, char *out, size_t cap) {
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
static void *js_thread_main(void *p);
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
static void on_js_quiesce(void);
static void on_js_dispose(void);
static void spawn_thread(void *p) {
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setstacksize(&a, 2 << 20);
  kuaw_ext_set_js_lifecycle(on_js_quiesce, on_js_dispose);
  if (pthread_create(&g_js_thr, &a, js_thread_main, p) == 0) g_js_thr_started = true;
  pthread_attr_destroy(&a);
}
#else
static void spawn_thread(void *p) {
  pthread_t t;
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setstacksize(&a, 2 << 20);
  pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
  pthread_create(&t, &a, js_thread_main, p);
  pthread_attr_destroy(&a);
}
#endif
static FILE *open_utf8(const char *p, const char *mode) { return fopen(p, mode); }
bool js_host_exists(const char *p) {
  struct stat st;
  return p && p[0] && stat(p, &st) == 0;
}
bool js_host_mkdirp(const char *p) {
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
bool js_host_remove(const char *p) {
  struct stat st;
  if (!p || !p[0] || stat(p, &st) != 0) return false;
  return S_ISDIR(st.st_mode) ? rmdir(p) == 0 : unlink(p) == 0;
}
void js_host_datadir(const char *app, char *out, size_t cap) {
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
bool js_host_stat(const char *p, char *out, size_t cap) {
  struct stat st;
  if (!p || !p[0] || stat(p, &st) != 0) return false;
  uint64_t sz = st.st_size > 0 ? (uint64_t)st.st_size : 0ull;
  snprintf(out, cap, "%c\t%llu\t%llu", S_ISDIR(st.st_mode) ? 'd' : 'f', (unsigned long long)sz, (unsigned long long)posix_mtime_ms(&st));
  return true;
}
char *js_host_listdir(const char *p, size_t *out_len) {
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
bool js_host_copy(const char *from, const char *to) {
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
bool js_host_rename(const char *from, const char *to) {
  if (!from || !to || !from[0] || !to[0]) return false;
  if (rename(from, to) == 0) return true;
  if (errno == EXDEV && js_host_copy(from, to)) {
    (void)unlink(from);
    return true;
  }
  return false;
}
void js_host_osinfo(char *out, size_t cap) {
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
bool js_host_getenv(const char *key, char *out, size_t cap) {
  const char *v = (key && key[0]) ? getenv(key) : NULL;
  if (!v) return false;
  snprintf(out, cap, "%s", v);
  return true;
}
#endif

char *js_host_slurp(const char *p, size_t *n) {
  FILE *f = open_utf8(p, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long z = ftell(f);
  rewind(f);
  char *b = malloc((z < 0 ? 0 : (size_t)z) + 1);
  if (!b) { fclose(f); return NULL; }
  *n = fread(b, 1, z < 0 ? 0 : (size_t)z, f);
  b[*n] = 0;
  fclose(f);
  return b;
}

bool js_host_write_file(const char *p, const char *s, size_t n, bool owner_only) {
  FILE *f = open_utf8(p, "wb");
#ifndef _WIN32
  if (f && owner_only) (void)fchmod(fileno(f), 0600); // 要赶在写内容之前
#else
  (void)owner_only;
#endif
  bool ok = f && (!n || fwrite(s, 1, n, f) == n) && fclose(f) == 0;
  if (f && !ok) fclose(f);
  return ok;
}

bool js_host_write_bytes(const char *p, const uint8_t *data, size_t len, bool append) {
  FILE *f = open_utf8(p, append ? "ab" : "wb");
  bool ok = f && (!len || fwrite(data, 1, len, f) == len) && fclose(f) == 0;
  if (f && !ok) fclose(f);
  return ok;
}

const char *js_host_platform_info(void) {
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

bool js_host_self_exe(char *out, size_t cap) {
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
  if (!js_host_self_exe(exe, sizeof exe)) return;
  snprintf(oldp, sizeof oldp, "%s.old", exe);
#ifdef _WIN32
  wchar_t w[1040];
  if (MultiByteToWideChar(CP_UTF8, 0, oldp, -1, w, 1040) && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES) {
    for (int i = 0; i < 4 && !DeleteFileW(w); i++) Sleep(35);
  }
#else
  if (js_host_exists(oldp)) (void)unlink(oldp);
#endif
#endif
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

static const char *replace_exe_impl(const char *staged, const char *target_arg) {
  if (!staged || !staged[0]) return "ERR_NO_STAGED";
  char self_buf[1024];
  const char *target = (target_arg && target_arg[0]) ? target_arg : (js_host_self_exe(self_buf, sizeof self_buf) ? self_buf : NULL);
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
  char *raw = js_host_slurp(staged, &sz);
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

static bool relaunch_exe_impl(const char *target_arg, const char *raw_args) {
  char self_buf[1024];
  const char *target = (target_arg && target_arg[0]) ? target_arg : (js_host_self_exe(self_buf, sizeof self_buf) ? self_buf : NULL);
  if (!target || !target[0] || !js_host_exists(target)) return false;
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

const char *js_host_replace_exe(const char *staged, const char *target) {
#if !defined(__ANDROID__) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
  return replace_exe_impl(staged, target);
#else
  (void)staged;
  (void)target;
  return "ERR_UNSUPPORTED_MOBILE";
#endif
}

bool js_host_relaunch_exe(const char *target, const char *args) {
#if !defined(__ANDROID__) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
  return relaunch_exe_impl(target, args);
#else
  (void)target;
  (void)args;
  return false;
#endif
}

size_t js_host_strip_esm_tail(const char *src, size_t len) {
  while (len > 0 && (src[len - 1] == ' ' || src[len - 1] == '\t' || src[len - 1] == '\r' || src[len - 1] == '\n')) len--;
  if (len >= 10 && memcmp(src + len - 10, "export {};", 10) == 0) return len - 10;
  if (len >= 9 && memcmp(src + len - 9, "export{};", 9) == 0) return len - 9;
  if (len >= 9 && memcmp(src + len - 9, "export {}", 9) == 0) return len - 9;
  return len;
}

// ---------- 事件与扩展完成单调队列 ----------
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
typedef struct ExtDone {
  struct ExtDone *next;
  uint64_t qseq;
  uint32_t req_id;
  KuawExtResult res;
} ExtDone;
static ExtDone *ext_head, **ext_tail = &ext_head;
static uint64_t g_qseq;
static volatile int g_js_stop_req;
static volatile int g_js_flush_req;
static bool g_js_quiesced;
static bool g_js_flushed;

bool js_host_is_stopping(void) { return g_js_stop_req != 0; }

void js_host_on_ext_done(uint32_t req_id, KuawExtResult *res, void *ud) {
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

void js_host_on_ext_event(const char *ext_name, const char *event_name, const char *json_utf8, size_t json_len) {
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

static void on_js_quiesce(void) {
  if (js_is_self_thread()) return;
  const KuawJsDriver *drv = kuaw_js_driver_active();
  lock();
#ifdef _WIN32
  bool running = g_js_thr != NULL;
#else
  bool running = g_js_thr_started;
#endif
  if (running) {
    if (!g_js_quiesced && !g_js_stop_req && !g_js_flushed) {
      g_js_flush_req = 1;
      wake_all();
      uint64_t deadline = kuaw_now() + 250000000ull;
      while (!g_js_flushed && !g_js_quiesced && kuaw_now() < deadline) nap(deadline);
    }
    g_js_stop_req = 1;
    if (drv && drv->request_interrupt) drv->request_interrupt();
    wake_all();
    while (!g_js_quiesced) nap(0);
  }
  unlock();
}

static void on_js_dispose(void) {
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

static bool boot_host(const KuawJsDriver *drv, const char *path) {
  cleanup_old_exe();
#ifdef KUAW_WITH_EXT
  kuaw_ext_set_event_sink(js_host_on_ext_event);
  kuaw_ext_init_all();
#endif
  if (!drv || !drv->init()) return false;
  const PackInfo *pk = path ? NULL : pack_load();
  size_t n = pk ? pk->js_len : app_js_len;
  char *own = path ? js_host_slurp(path, &n) : NULL;
  if (path && !own) {
    fprintf(stderr, "读不了 %s\n", path);
    return false;
  }
  const char *src = own ? own : pk ? pk->js : (const char *)app_js;
  if (!own && n > 0 && src[0] == 1) { // 压缩存放的。JS 源码不会以 0x01 开头
    src = own = kuaw_unpack_js((const uint8_t *)src, n, &n);
    if (!own) {
      fprintf(stderr, "程序里的 JS 解不开，文件可能没下载完整\n");
      return false;
    }
  }
  const char *mod = path ? path : pk ? "packed.mjs" : "app.mjs";
  bool ok = drv->eval_bundle(src, n, mod);
  free(own);
  if (pk) pack_drop_js();
  return ok;
}

#ifdef _WIN32
static unsigned __stdcall js_thread_main(void *p) {
#else
static void *js_thread_main(void *p) {
#ifdef __APPLE__
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
#endif
  const KuawJsDriver *drv = kuaw_js_driver_active();
  if (!boot_host(drv, (const char *)p)) _exit(3);
  for (;;) {
#ifdef KUAW_WITH_EXT
    if (g_js_stop_req) break;
#endif
    double wait = drv->call_ontimer();
    uint64_t until = wait < 0 ? 0 : kuaw_now() + (uint64_t)(wait * 1e6) + 1;
    lock();
#ifdef KUAW_WITH_EXT
    while (!g_js_stop_req && !(g_js_flush_req && !g_js_flushed) && !head && !ext_head && (!until || kuaw_now() < until)) nap(until);
    if (g_js_stop_req) { unlock(); break; }
    if (g_js_flush_req && !g_js_flushed && !head && !ext_head) {
      unlock();
      drv->call_onevent(EV_LIFECYCLE, 0, LIFE_BACKGROUND, "background", 10);
      lock();
      g_js_flushed = true;
      wake_all();
      unlock();
      continue;
    }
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
      drv->call_onext(ed->req_id, &ed->res);
      kuaw_ext_result_dispose(&ed->res);
      free(ed);
      continue;
    }
#endif
    if (!e) continue;
    drv->call_onevent(e->kind, e->node, e->seq, e->s, e->n);
    free(e);
  }
#ifdef KUAW_WITH_EXT
  lock();
  g_js_quiesced = true;
  wake_all();
  while (g_js_stop_req < 2) nap(0);
  unlock();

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
  if (drv && drv->dispose) drv->dispose();
#endif
  return 0;
}

void js_start(const char *path) { spawn_thread((void *)path); }

void js_event(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
#ifdef KUAW_WITH_EXT
  if (g_js_stop_req >= 2) return;
#endif
  Ev *e = malloc(sizeof *e + n);
  if (!e) return;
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
