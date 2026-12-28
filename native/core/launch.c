// 桌面三端的启动：单实例、把参数转交给已经开着的那个、登记自定义链接（kex://…）、开机自启。macOS 的链接和自启走系统接口，在 platform/macos/launch.h。
// 手机上系统本来就只开一个，这个文件编出来是空的。
//
// 第二个进程在开窗口之前就要走完“转交、退出”，所以这些都在 C 里，配置由 package.json 编进程序，不等 JS。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#endif
#include "kuaw.h"
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
#if !defined(__ANDROID__) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char app_id[128], schemes[256]; // schemes：逗号分开
static bool single;
static void (*to_front)(const char *token);
static char *mine; // 这个进程自己的参数：令牌 \x1f 当前目录 \x1f 参数…
static size_t mine_n;
static bool said, at_login;

static uint64_t id_hash(void) { // 路径、窗口类名都有长度限制，不能直接用应用编号
  uint64_t h = 14695981039346656037ull;
  for (const char *p = app_id; *p; p++) h = (h ^ (uint8_t)*p) * 1099511628211ull;
  return h;
}
void launch_say(const char *s, size_t n) { // s：当前目录 \x1f 参数…
  host_emit(EV_LAUNCH, (said ? 0 : LAUNCH_FIRST) | (at_login ? LAUNCH_LOGIN : 0), 0, s, (uint32_t)n);
  said = true;
  at_login = false;
}
static void heard(const char *b, size_t n) { // 另一个进程转交过来的
  const char *cwd = memchr(b, '\x1f', n);
  if (!cwd) return;
  char *token = strndup(b, (size_t)(cwd - b));
  launch_say(cwd + 1, n - (size_t)(cwd + 1 - b));
  if (to_front) to_front(token);
  free(token);
}
static void put(const char *s) { // 加到 mine 后面
  size_t k = strlen(s);
  mine = realloc(mine, mine_n + k + 2);
  mine[mine_n++] = '\x1f';
  memcpy(mine + mine_n, s, k + 1);
  mine_n += k;
}

// ---------- 找第一个、转交 ----------
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#define WM_KUAW_RELEASE (WM_USER + 1)
static HANDLE g_mu;
static HWND g_mail_hwnd;
static DWORD g_mail_tid;
static volatile LONG g_released;
static char *cur_dir(void) {
  wchar_t w[2048];
  char *u = malloc(8192);
  u[0] = 0;
  if (GetCurrentDirectoryW(2048, w)) WideCharToMultiByte(CP_UTF8, 0, w, -1, u, 8192, NULL, NULL);
  return u;
}
static void win_release_here(void) {
  if (g_mu) {
    ReleaseMutex(g_mu);
    CloseHandle(g_mu);
    g_mu = NULL;
  }
  HWND h = g_mail_hwnd;
  g_mail_hwnd = NULL;
  if (h) DestroyWindow(h);
}
static LRESULT CALLBACK mail_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == WM_KUAW_RELEASE) {
    win_release_here();
    return 1;
  }
  const COPYDATASTRUCT *d = (const COPYDATASTRUCT *)l;
  if (m != WM_COPYDATA || !d || d->dwData != 0x4B4C /* 'LK' */ || !d->lpData) return DefWindowProcW(h, m, w, l);
  if (InterlockedCompareExchange(&g_released, 0, 0)) return 0; // 正在退出或重启：拒收转交，让新进程继续等锁放开后自己当主实例
  heard(d->lpData, d->cbData);
  return 1;
}
static bool first_one(void) {
  wchar_t name[48];
  swprintf(name, 48, L"Local\\kuaw-%016llx", (unsigned long long)id_hash()); // Local：每个登录用户各算各的
  InterlockedExchange(&g_released, 0);
  HANDLE mu = CreateMutexW(NULL, FALSE, name);
  const wchar_t *cls = name + 6;
  for (int i = 0; mu && i < 150; i++) { // 第一个可能还没准备好收信，也可能正在退出
    DWORD got = WaitForSingleObject(mu, 0);
    if (got == WAIT_OBJECT_0 || got == WAIT_ABANDONED) break; // 占住了，一直到进程结束或主动 launch_release
    HWND h = FindWindowExW(HWND_MESSAGE, NULL, cls, NULL);
    DWORD pid = 0;
    DWORD_PTR ok = 0;
    if (h) {
      COPYDATASTRUCT d = {0x4B4C, (DWORD)mine_n, mine};
      GetWindowThreadProcessId(h, &pid);
      AllowSetForegroundWindow(pid); // 前台权在我们手里（用户刚点的是我们），不让出去它只会在任务栏上闪
      if (SendMessageTimeoutW(h, WM_COPYDATA, 0, (LPARAM)&d, SMTO_ABORTIFHUNG, 5000, &ok) && ok == 1) {
        CloseHandle(mu);
        return false;
      }
    }
    if (i == 149) {
      fprintf(stderr, "已经开着一个了，但它没有回应\n");
      CloseHandle(mu);
      return false;
    }
    Sleep(30);
  }
  g_mu = mu;
  g_mail_tid = GetCurrentThreadId();
  WNDCLASSW wc = {0};
  wc.lpfnWndProc = mail_proc;
  wc.hInstance = GetModuleHandleW(NULL);
  wc.lpszClassName = cls;
  RegisterClassW(&wc);
  HWND h = CreateWindowExW(0, cls, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, wc.hInstance, NULL);
  g_mail_hwnd = h;
  if (h) ChangeWindowMessageFilterEx(h, WM_COPYDATA, 1 /* 放行 */, NULL); // 第一个是管理员身份、第二个不是时，默认会被拦下
  return true;
}
void launch_release(void) {
  if (InterlockedExchange(&g_released, 1)) return;
  if (GetCurrentThreadId() == g_mail_tid) {
    win_release_here(); // Win32 互斥体与窗口只能由占住它们的主线程自己放
    return;
  }
  HWND h = g_mail_hwnd;
  if (h) {
    DWORD_PTR ok = 0;
    SendMessageTimeoutW(h, WM_KUAW_RELEASE, 0, 0, SMTO_ABORTIFHUNG, 2000, &ok);
  }
}
#else
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
static char *cur_dir(void) {
  char *d = getcwd(NULL, 0);
  return d ? d : strdup("/");
}
/** 只有自己能进的目录。拿不到返回 false */
static bool run_dir(char *b, size_t cap) {
#ifdef __APPLE__
  size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, b, cap);
  return n > 1 && n < cap;
#else
  const char *x = getenv("XDG_RUNTIME_DIR");
  struct stat st;
  if (x && *x) snprintf(b, cap, "%s/", x);
  else {
    snprintf(b, cap, "/tmp/kuaw-%u", (unsigned)getuid());
    mkdir(b, 0700);
    if (lstat(b, &st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 077)) return false; // 别人可能抢先建了同名目录等着
    snprintf(b + strlen(b), cap - strlen(b), "/");
  }
  return true;
#endif
}
static void wait_max(int fd, int sec) {
  struct timeval t = {.tv_sec = sec};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof t);
}
static pthread_mutex_t g_launch_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_lock_fd = -1, srv = -1;
static char g_sock_path[108];
static bool g_released;
static int cur_srv(bool *out_rel) {
  pthread_mutex_lock(&g_launch_mu);
  if (out_rel) *out_rel = g_released;
  int s = g_released ? -1 : srv;
  pthread_mutex_unlock(&g_launch_mu);
  return s;
}
static void *mailbox(void *ud) {
  (void)ud;
  for (;;) {
    bool rel = false;
    int s = cur_srv(&rel);
    if (rel || s < 0) return NULL;
    int c = accept(s, NULL, NULL);
    if (c < 0) {
      if (cur_srv(&rel) < 0 || rel) return NULL;
      usleep(20000);
      continue;
    }
    fcntl(c, F_SETFD, FD_CLOEXEC);
    wait_max(c, 3);
    char *b = NULL;
    size_t n = 0;
    ssize_t r = 1;
    while (n < (1u << 20) && r > 0) {
      b = realloc(b, n + 4096);
      r = read(c, b + n, 4096);
      if (r > 0) n += (size_t)r;
    }
    if (!r && n) {
      pthread_mutex_lock(&g_launch_mu);
      bool dead = g_released;
      pthread_mutex_unlock(&g_launch_mu);
      if (!dead) {
        heard(b, n);
        (void)!write(c, "1", 1);
      }
    }
    free(b);
    close(c);
  }
  return NULL;
}
static bool first_one(void) {
  char dir[1024], path[1100];
  struct sockaddr_un a = {.sun_family = AF_UNIX};
  if (!run_dir(dir, sizeof dir)) return true; // 没法判断，宁可多开一个
  int n = snprintf(a.sun_path, sizeof a.sun_path, "%skuaw-%016llx.sock", dir, (unsigned long long)id_hash());
  if (n >= (int)sizeof a.sun_path) return true;
  snprintf(path, sizeof path, "%s.lock", a.sun_path);
  int lock = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600); // CLOEXEC：终端里开的程序要是继承了它，应用退了锁还占着
  if (lock < 0) return true;
  for (int i = 0; flock(lock, LOCK_EX | LOCK_NB); i++) { // 第一个可能还没准备好收信，也可能正在退出。锁随进程走，崩溃了也会放开
    int c = socket(AF_UNIX, SOCK_STREAM, 0);
    if (!connect(c, (struct sockaddr *)&a, sizeof a)) {
      char ok = 0;
      wait_max(c, 5);
#ifdef __APPLE__
      int on = 1;
      setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
      for (size_t at = 0; at < mine_n;) {
        ssize_t w = write(c, mine + at, mine_n - at);
        if (w <= 0) break;
        at += (size_t)w;
      }
      shutdown(c, SHUT_WR);
      if (read(c, &ok, 1) == 1) {
        close(c);
        close(lock);
        return false;
      }
    }
    close(c);
    if (i >= 150) {
      fprintf(stderr, "已经开着一个了，但它没有回应\n");
      close(lock);
      return false;
    }
    usleep(30000);
  }
  unlink(a.sun_path); // 上一个留下的
  int s = socket(AF_UNIX, SOCK_STREAM, 0);
  if (s >= 0) {
    fcntl(s, F_SETFD, FD_CLOEXEC);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 64)) {
      close(s);
      s = -1;
    }
  }
  pthread_mutex_lock(&g_launch_mu);
  g_released = false;
  g_lock_fd = lock;
  srv = s;
  snprintf(g_sock_path, sizeof g_sock_path, "%s", s >= 0 ? a.sun_path : "");
  pthread_mutex_unlock(&g_launch_mu);
  return true; // 现在就能连上来排队，等 launch_ready 了才开始收：先告诉业务自己是怎么启动的，再说后来的
}
static void open_mailbox(void) {
  pthread_t t;
  if (cur_srv(NULL) >= 0 && !pthread_create(&t, NULL, mailbox, NULL)) pthread_detach(t);
}
void launch_release(void) {
  pthread_mutex_lock(&g_launch_mu);
  if (g_released) {
    pthread_mutex_unlock(&g_launch_mu);
    return;
  }
  g_released = true;
  if (g_sock_path[0]) {
    unlink(g_sock_path);
    g_sock_path[0] = 0;
  }
  int s = srv, l = g_lock_fd;
  srv = -1;
  g_lock_fd = -1;
  pthread_mutex_unlock(&g_launch_mu);
  if (s >= 0) {
    shutdown(s, SHUT_RDWR);
    close(s);
  }
  if (l >= 0) {
    flock(l, LOCK_UN);
    close(l);
  }
}
#endif

void launch_ready(bool login) { // 业务起来之后调：告诉它这次是怎么启动的
  at_login = at_login || login;
  const char *cwd = mine ? strchr(mine, '\x1f') + 1 : "";
  if (!said) launch_say(cwd, mine ? mine_n - (size_t)(cwd - mine) : 0); // macOS 上点链接启动时，链接比这里先到，那就是第一个
#ifndef _WIN32
  open_mailbox();
#endif
}
bool launch_begin(const char *meta, int ac, char **av, void (*front)(const char *token)) {
  const char *nl = strchr(meta, '\n'), *nl2 = nl ? strchr(nl + 1, '\n') : NULL;
  if (nl2) {
    snprintf(app_id, sizeof app_id, "%.*s", (int)(nl - meta), meta);
    single = nl[1] == '1';
    snprintf(schemes, sizeof schemes, "%s", nl2 + 1);
  }
  const char *token = getenv("XDG_ACTIVATION_TOKEN"); // 桌面给的“用户刚点了它”的凭证，Wayland 上没有它窗口到不了前面
  if (!token || !*token) token = getenv("DESKTOP_STARTUP_ID");
  mine = strdup(token ? token : "");
  mine_n = strlen(mine);
  char *cwd = cur_dir();
  put(cwd);
  free(cwd);
  bool plain = false;
  for (int i = 1; i < ac; i++) {
    if (!plain && !strcmp(av[i], "--")) plain = true; // 后面的一律当普通参数，不再认下面这些
    else if (!plain && !strcmp(av[i], "--kuaw-login")) at_login = true;
    else if (!plain && (!strcmp(av[i], "--title") || !strcmp(av[i], "--size"))) i++;
    else if (plain || strncmp(av[i], "-psn_", 5)) put(av[i]); // -psn_：老版本 macOS 的访达会塞一个
  }
  to_front = front;
  if (single && app_id[0]) {
    if (!first_one()) return false;
    g_before_relaunch = launch_release;
  }
  launch_links();
  return true;
}

// ---------- 自定义链接 ----------
#ifdef _WIN32
static void self_path(wchar_t *w, DWORD cap) { w[GetModuleFileNameW(NULL, w, cap - 1)] = 0; }
static void reg_put(const wchar_t *key, const wchar_t *name, const wchar_t *v) { // 一样就不写
  wchar_t old[2200];
  DWORD n = sizeof old;
  if (!RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_SZ, NULL, old, &n) && !wcscmp(old, v)) return;
  RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, v, (DWORD)((wcslen(v) + 1) * sizeof *v));
}
void launch_links(void) { // 没有安装程序，每次启动自己登记；程序挪了地方，下次启动就更正
  wchar_t exe[1024], key[160], cmd[1100];
  self_path(exe, 1024);
  for (const char *p = schemes; *p;) {
    int n = (int)strcspn(p, ",");
    swprintf(key, 160, L"Software\\Classes\\%.*hs", n, p);
    swprintf(cmd, 1100, L"URL:%.*hs", n, p);
    reg_put(key, NULL, cmd);
    reg_put(key, L"URL Protocol", L"");
    swprintf(key, 160, L"Software\\Classes\\%.*hs\\shell\\open\\command", n, p);
    swprintf(cmd, 1100, L"\"%ls\" -- \"%%1\"", exe); // 必须有 --：链接是外人给的，里面带引号就能拼出别的参数，不能让它碰到 --child 这种会启动程序的
    reg_put(key, NULL, cmd);
    p += n + (p[n] == ',');
  }
}
#else
void launch_links(void) {} // Linux 写在 .deb 的 .desktop 里，macOS 写在 Info.plist 里
#endif

// ---------- 开机自启 ----------
#ifdef _WIN32
#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define RUN_OK L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run"
int launch_auto(int op, char *why, size_t cap) {
  wchar_t exe[1024], cmd[1100], name[256];
  self_path(exe, 1024);
  const wchar_t *base = wcsrchr(exe, L'\\');
  if (app_id[0]) swprintf(name, 256, L"%hs", app_id);
  else swprintf(name, 256, L"%ls", base ? base + 1 : exe);
  swprintf(cmd, 1100, L"\"%ls\" --kuaw-login", exe);
  LSTATUS e = 0;
  if (op == AUTO_ON) e = RegSetKeyValueW(HKEY_CURRENT_USER, RUN_KEY, name, REG_SZ, cmd, (DWORD)((wcslen(cmd) + 1) * sizeof *cmd));
  if (op == AUTO_OFF) e = RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, name);
  if (e && !(op == AUTO_OFF && e == ERROR_FILE_NOT_FOUND)) {
    snprintf(why, cap, "写注册表失败（%ld）", (long)e);
    return AUTO_FAIL;
  }
  if (RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, name, RRF_RT_REG_SZ, NULL, NULL, NULL)) return AUTO_IS_OFF;
  uint8_t ok[16] = {0};
  DWORD n = sizeof ok;
  if (!RegGetValueW(HKEY_CURRENT_USER, RUN_OK, name, RRF_RT_REG_BINARY, NULL, ok, &n) && (ok[0] & 1)) return AUTO_IS_BLOCKED; // 用户在任务管理器里关掉了，不替他打开
  return AUTO_IS_ON;
}
#elif defined(__linux__)
int launch_auto(int op, char *why, size_t cap) {
  char exe[1024], dir[1024], path[1400];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
  exe[n > 0 ? n : 0] = 0;
  const char *cfg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME"), *base = strrchr(exe, '/');
  if (cfg && *cfg) snprintf(dir, sizeof dir, "%s", cfg);
  else snprintf(dir, sizeof dir, "%s/.config", home ? home : "");
  mkdir(dir, 0700);
  snprintf(dir + strlen(dir), sizeof dir - strlen(dir), "/autostart");
  snprintf(path, sizeof path, "%s/%s.desktop", dir, app_id[0] ? app_id : base ? base + 1 : "kuaw");
  if (op == AUTO_OFF) unlink(path);
  if (op == AUTO_ON) {
    mkdir(dir, 0700);
    FILE *f = fopen(path, "w");
    if (!f) {
      snprintf(why, cap, "写不了 %s", path);
      return AUTO_FAIL;
    }
    fprintf(f, "[Desktop Entry]\nType=Application\nName=%s\nX-GNOME-Autostart-enabled=true\nExec=\"", base ? base + 1 : "kuaw");
    for (const char *p = exe; *p; p++) { // 引号里这几个要转义，而这个文件自己又要转一次反斜杠
      if (strchr("\"`$\\", *p)) fputs("\\\\", f);
      if (*p == '%' || *p == '\\') fputc(*p, f);
      fputc(*p, f);
    }
    fputs("\" --kuaw-login\n", f);
    fclose(f);
  }
  FILE *f = fopen(path, "r");
  if (!f) return AUTO_IS_OFF;
  char line[2048];
  bool off = false;
  while (fgets(line, sizeof line, f)) off = off || !strncmp(line, "Hidden=true", 11) || !strncmp(line, "X-GNOME-Autostart-enabled=false", 31);
  fclose(f);
  return off ? AUTO_IS_BLOCKED : AUTO_IS_ON;
}
#endif
#else
void launch_release(void) {}
#endif
