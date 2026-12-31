// 查窗格里正在前台跑的是哪个程序、怎么启动的、在哪个目录启动的。应用重启后要把它重新跑起来，靠的就是这些。
// macOS / Linux 通过前台进程组（tcgetpgrp）读取完整 argv 与启动目录；
// Windows 动态解析 kernel32.dll 的 CreateToolhelp32Snapshot 枚举 ConPTY 子进程树（零额外 DLL 导入）。
#pragma once
#include "pty_internal.h"

#if KUAW_PTY_MOBILE
static void pty_foreground_json(PtyPane *p, PtyBuf *out) { (void)p; pty_buf_puts(out, "null"); }
static bool pty_refresh_listening_ports(PtyPane *p) { bool ch = p->listen_port_count != 0; p->listen_port_count = 0; return ch; }
#elif defined(_WIN32)
typedef struct {
  DWORD dwSize;
  DWORD cntUsage;
  DWORD th32ProcessID;
  ULONG_PTR th32DefaultHeapID;
  DWORD th32ModuleID;
  DWORD cntThreads;
  DWORD th32ParentProcessID;
  LONG pcPriClassBase;
  DWORD dwFlags;
  WCHAR szExeFile[MAX_PATH];
} PtyWinProcEntryW;

typedef HANDLE(WINAPI *FnCreateToolhelp32Snapshot)(DWORD, DWORD);
typedef BOOL(WINAPI *FnProcess32FirstW)(HANDLE, PtyWinProcEntryW *);
typedef BOOL(WINAPI *FnProcess32NextW)(HANDLE, PtyWinProcEntryW *);

static bool pty_win_is_conhost(const char *exe) {
  return !_stricmp(exe, "conhost.exe") || !_stricmp(exe, "openconsole.exe");
}

static void pty_foreground_json(PtyPane *p, PtyBuf *out) {
  if (!p->alive || !p->pid) { pty_buf_puts(out, "null"); return; }
  static bool tried = false;
  static FnCreateToolhelp32Snapshot fn_snap = NULL;
  static FnProcess32FirstW fn_first = NULL;
  static FnProcess32NextW fn_next = NULL;
  if (!tried) {
    tried = true;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (k32) {
      fn_snap = (FnCreateToolhelp32Snapshot)(void *)GetProcAddress(k32, "CreateToolhelp32Snapshot");
      fn_first = (FnProcess32FirstW)(void *)GetProcAddress(k32, "Process32FirstW");
      fn_next = (FnProcess32NextW)(void *)GetProcAddress(k32, "Process32NextW");
    }
  }
  if (!fn_snap || !fn_first || !fn_next) { pty_buf_puts(out, "null"); return; }
  HANDLE snap = fn_snap(0x00000002u /* TH32CS_SNAPPROCESS */, 0);
  if (!snap || snap == INVALID_HANDLE_VALUE) { pty_buf_puts(out, "null"); return; }

  typedef struct { DWORD pid, ppid; char exe[128]; } WinNode;
  WinNode nodes[256];
  int count = 0;
  PtyWinProcEntryW pe;
  memset(&pe, 0, sizeof pe);
  pe.dwSize = sizeof pe;
  if (fn_first(snap, &pe)) {
    do {
      if (count < 256) {
        char exe[128] = {0};
        WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, exe, (int)sizeof exe, NULL, NULL);
        if (!pty_win_is_conhost(exe)) {
          nodes[count].pid = pe.th32ProcessID;
          nodes[count].ppid = pe.th32ParentProcessID;
          snprintf(nodes[count].exe, sizeof nodes[count].exe, "%s", exe);
          count++;
        }
      }
      pe.dwSize = sizeof pe;
    } while (fn_next(snap, &pe));
  }
  CloseHandle(snap);

  DWORD cur_pid = p->pid;
  const char *cur_exe = "";
  for (int i = 0; i < count; i++) {
    if (nodes[i].pid == cur_pid) { cur_exe = nodes[i].exe; break; }
  }
  for (int depth = 0; depth < 12; depth++) {
    DWORD child_pid = 0;
    const char *child_exe = NULL;
    for (int i = 0; i < count; i++) {
      if (nodes[i].ppid == cur_pid && nodes[i].pid != cur_pid) {
        child_pid = nodes[i].pid;
        child_exe = nodes[i].exe;
      }
    }
    if (!child_pid) break;
    cur_pid = child_pid;
    cur_exe = child_exe;
  }
  if (!cur_exe || !cur_exe[0]) { pty_buf_puts(out, "null"); return; }
  pty_buf_printf(out, "{\"pid\":%u,\"argv\":[", (unsigned)cur_pid);
  pty_buf_json_str(out, cur_exe);
  pty_buf_puts(out, "],\"cwd\":");
  pty_buf_json_str(out, p->cwd);
  pty_buf_puts(out, ",\"wrapped\":false,\"report\":");
  bool own = p->resume.len && p->resume_pid == (uint32_t)cur_pid;
  pty_buf_puts(out, own ? p->resume.data : "null");
  pty_buf_putc(out, '}');
}
static bool pty_refresh_listening_ports(PtyPane *p) {
  bool ch = p->listen_port_count != 0;
  p->listen_port_count = 0;
  return ch;
}
#else
#include <arpa/inet.h>
#ifdef __APPLE__
#include <libproc.h>
#include <sys/sysctl.h>
#else
#include <dirent.h>
#endif

typedef struct {
  pid_t ppid;
  uid_t uid;
  uint64_t start; // 启动时间。进程号会被系统回收再用，两个一起比才能确定还是同一个进程
  char name[64];
} PtyProc;

static bool pty_proc_info(pid_t pid, PtyProc *o) {
#ifdef __APPLE__
  struct proc_bsdinfo b;
  if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &b, sizeof b) != (int)sizeof b) return false;
  o->ppid = (pid_t)b.pbi_ppid;
  o->uid = b.pbi_uid;
  o->start = b.pbi_start_tvsec * 1000000ull + b.pbi_start_tvusec;
  snprintf(o->name, sizeof o->name, "%s", b.pbi_comm);
  return true;
#else
  char path[48], buf[1024];
  struct stat st;
  snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
  FILE *f = fopen(path, "rb");
  if (!f) return false;
  size_t n = fstat(fileno(f), &st) == 0 ? fread(buf, 1, sizeof buf - 1, f) : 0;
  fclose(f);
  buf[n] = 0;
  char *l = strchr(buf, '('), *r = strrchr(buf, ')'); // 程序名里可以有括号和空格，所以从最后一个右括号往后数
  int ppid = 0;
  unsigned long long start = 0;
  if (!l || !r || r < l || sscanf(r + 1, " %*c %d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu", &ppid, &start) != 2) return false;
  o->ppid = (pid_t)ppid;
  o->uid = st.st_uid;
  o->start = start;
  snprintf(o->name, sizeof o->name, "%.*s", (int)(r - l - 1), l + 1);
  return true;
#endif
}

/** 进程现在所在的目录，直接问系统。程序自己报的目录（OSC 7）谁都能伪造，cat 一个文件就行 */
static bool pty_proc_cwd(pid_t pid, char *out, size_t cap) {
#ifdef __APPLE__
  struct proc_vnodepathinfo v;
  if (proc_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0, &v, sizeof v) != (int)sizeof v || strlen(v.pvi_cdir.vip_path) >= cap) return false;
  snprintf(out, cap, "%s", v.pvi_cdir.vip_path);
#else
  char path[48];
  snprintf(path, sizeof path, "/proc/%d/cwd", (int)pid);
  ssize_t n = readlink(path, out, cap - 1);
  if (n <= 0 || (size_t)n >= cap - 1) return false;
  out[n] = 0;
#endif
  return out[0] == '/';
}

#define PTY_ARGV_MAX (32u << 10) // 命令行再长就不管了：没有人会想原样再敲一遍

/** 把启动参数写成 JSON 数组。读不到（别的用户的进程、setuid 程序）或太长就返回 false */
static bool pty_proc_argv_json(pid_t pid, PtyBuf *out) {
  char *buf = NULL;
  const char *s = NULL, *end = NULL;
  int argc = 1 << 16;
#ifdef __APPLE__
  // 系统只从尾部往回给：缓冲小了，丢的恰好是开头的参数。所以必须按上限来（1 MB，没写到的页不占内存）
  int cap = 0, mib[3] = {CTL_KERN, KERN_ARGMAX, 0};
  size_t n = sizeof cap;
  if (sysctl(mib, 2, &cap, &n, NULL, 0) != 0 || cap <= 0 || !(buf = (char *)malloc((size_t)cap))) return false;
  mib[1] = KERN_PROCARGS2;
  mib[2] = pid;
  n = (size_t)cap;
  // 布局：参数个数 | 可执行文件路径 | 若干个 0 | 参数…… | 环境变量……
  if (sysctl(mib, 3, buf, &n, NULL, 0) == 0 && n > sizeof argc) {
    memcpy(&argc, buf, sizeof argc);
    s = buf + sizeof argc;
    end = buf + n;
    while (s < end && *s) s++;
    while (s < end && !*s) s++;
  }
#else
  char path[48];
  snprintf(path, sizeof path, "/proc/%d/cmdline", (int)pid);
  FILE *f = fopen(path, "rb");
  if (f && (buf = (char *)malloc(PTY_ARGV_MAX + 1))) {
    s = buf;
    end = buf + fread(buf, 1, PTY_ARGV_MAX + 1, f);
  }
  if (f) fclose(f);
#endif
  size_t from = out->len;
  const char *first = s;
  pty_buf_putc(out, '[');
  int i = 0;
  for (; s && s < end && i < argc; i++) {
    const char *z = (const char *)memchr(s, 0, (size_t)(end - s));
    if (!z || (size_t)(z - first) > PTY_ARGV_MAX) { i = 0; break; } // 没读全，宁可不要
    if (i) pty_buf_putc(out, ',');
    pty_buf_json_str_n(out, s, (size_t)(z - s));
    s = z + 1;
  }
  pty_buf_putc(out, ']');
  free(buf);
  if (i) return true;
  out->len = from;
  out->data[from] = 0;
  return false;
}

static bool pty_is_shell(const char *name) {
  static const char *const shells[] = {"sh", "bash", "zsh", "fish", "dash", "ash", "ksh", "mksh", "oksh", "yash", "tcsh", "csh", "nu", "elvish", "xonsh", "pwsh"};
  for (size_t i = 0; i < sizeof shells / sizeof *shells; i++) if (!strcmp(name, shells[i])) return true;
  return false;
}

/** 前台程序的 JSON，说明见 pty.ts 的 PtyForeground。要持有 p->mu */
static void pty_foreground_json(PtyPane *p, PtyBuf *out) {
  pid_t pid = p->alive && p->master_fd >= 0 ? tcgetpgrp(p->master_fd) : 0;
  size_t from = out->len;
  PtyProc me, up;
  char cwd[1024];
  if (pid <= 0 || !pty_proc_info(pid, &me) || me.uid != geteuid()) { pty_buf_puts(out, "null"); return; }
  pty_buf_printf(out, "{\"pid\":%d,\"argv\":", (int)pid);
  // 目录取"敲命令时所在的"，也就是启动它的那个 shell 的目录：程序自己可能又切走了，拿它现在的目录去重跑，相对路径的参数就对不上
  if (!pty_proc_argv_json(pid, out) || !pty_proc_cwd(pid == p->child_pid ? pid : me.ppid, cwd, sizeof cwd)) {
    out->len = from;
    pty_buf_puts(out, "null");
    return;
  }
  // 从它往上走到窗格最初的 shell，中间只能是 shell。夹着沙箱、sudo 之类的，光重跑它就等于脱掉那一层
  bool wrapped = false;
  const uint32_t leader = (uint32_t)pid;
  up = me;
  for (int i = 0; pid != p->child_pid && !wrapped; i++) {
    pid = up.ppid;
    wrapped = i >= 16 || pid <= 1 || !pty_proc_info(pid, &up) || !pty_is_shell(up.name);
  }
  pty_buf_puts(out, ",\"cwd\":");
  pty_buf_json_str(out, cwd);
  pty_buf_printf(out, ",\"wrapped\":%s,\"report\":", wrapped ? "true" : "false");
  // 报过的程序退出后，它的进程号对不上前台程序，记录就自然失效，不用专门去清
  bool own = p->resume.len && p->resume_pid == leader && p->resume_start == me.start;
  pty_buf_puts(out, own ? p->resume.data : "null");
  pty_buf_putc(out, '}');
}

static void pty_insert_port_sorted(uint16_t *ports, int *cnt, int cap, uint16_t port) {
  if (!port) return;
  for (int i = 0; i < *cnt; i++) {
    if (ports[i] == port) return;
  }
  if (*cnt >= cap) return;
  int pos = *cnt;
  while (pos > 0 && ports[pos - 1] > port) {
    ports[pos] = ports[pos - 1];
    pos--;
  }
  ports[pos] = port;
  (*cnt)++;
}

static void pty_push_unique_pid(pid_t *pids, int *cnt, int cap, pid_t pid) {
  if (pid <= 1) return;
  for (int i = 0; i < *cnt; i++) {
    if (pids[i] == pid) return;
  }
  if (*cnt < cap) pids[(*cnt)++] = pid;
}

/** 扫描当前窗格子进程树正在监听的本地 TCP 端口（零子进程 fork，需持有 p->mu），变化时返回 true */
static bool pty_refresh_listening_ports(PtyPane *p) {
  if (!p->alive || p->child_pid <= 0) {
    bool ch = p->listen_port_count != 0;
    p->listen_port_count = 0;
    if (ch) p->seq++;
    return ch;
  }
  uint16_t ports[8] = {0};
  int port_cnt = 0;
  pid_t pids[64] = {0};
  int n_pids = 0;
  pids[n_pids++] = p->child_pid;

#ifdef __APPLE__
  for (int idx = 0; idx < n_pids; idx++) {
    pid_t kids[64];
    int bytes = proc_listpids(PROC_PPID_ONLY, (uint32_t)pids[idx], kids, (int)sizeof kids);
    int n_kids = bytes > 0 ? bytes / (int)sizeof(pid_t) : 0;
    for (int k = 0; k < n_kids; k++) pty_push_unique_pid(pids, &n_pids, 64, kids[k]);
  }
  for (int idx = 0; idx < n_pids && port_cnt < 8; idx++) {
    struct proc_fdinfo fds[128];
    int fb = proc_pidinfo(pids[idx], PROC_PIDLISTFDS, 0, fds, (int)sizeof fds);
    int nf = fb > 0 ? fb / (int)sizeof(struct proc_fdinfo) : 0;
    for (int f = 0; f < nf && port_cnt < 8; f++) {
      if (fds[f].proc_fdtype != PROX_FDTYPE_SOCKET) continue;
      struct socket_fdinfo si;
      if (proc_pidfdinfo(pids[idx], fds[f].proc_fd, PROC_PIDFDSOCKETINFO, &si, (int)sizeof si) != (int)sizeof si) continue;
      if (si.psi.soi_kind != SOCKINFO_TCP) continue;
      if (si.psi.soi_proto.pri_tcp.tcpsi_state != TSI_S_LISTEN) continue;
      int lport = si.psi.soi_proto.pri_tcp.tcpsi_ini.insi_lport;
      if (lport > 0) pty_insert_port_sorted(ports, &port_cnt, 8, ntohs((uint16_t)lport));
    }
  }
#else
  typedef struct { pid_t pid, ppid; } LinuxPair;
  LinuxPair all[512];
  int n_all = 0;
  DIR *dp = opendir("/proc");
  if (dp) {
    struct dirent *de;
    while ((de = readdir(dp)) != NULL && n_all < 512) {
      if (de->d_name[0] < '1' || de->d_name[0] > '9') continue;
      pid_t cpid = (pid_t)atoi(de->d_name);
      PtyProc info;
      if (cpid > 1 && pty_proc_info(cpid, &info)) {
        all[n_all].pid = cpid;
        all[n_all].ppid = info.ppid;
        n_all++;
      }
    }
    closedir(dp);
  }
  for (int pass = 0; pass < 8; pass++) {
    int before = n_pids;
    for (int i = 0; i < n_all; i++) {
      for (int j = 0; j < n_pids; j++) {
        if (all[i].ppid == pids[j]) {
          pty_push_unique_pid(pids, &n_pids, 64, all[i].pid);
          break;
        }
      }
    }
    if (n_pids == before) break;
  }
  unsigned long long inodes[128];
  int n_inodes = 0;
  for (int idx = 0; idx < n_pids && n_inodes < 128; idx++) {
    char fd_dir[48];
    snprintf(fd_dir, sizeof fd_dir, "/proc/%d/fd", (int)pids[idx]);
    DIR *fdp = opendir(fd_dir);
    if (!fdp) continue;
    struct dirent *fde;
    while ((fde = readdir(fdp)) != NULL && n_inodes < 128) {
      if (fde->d_name[0] == '.') continue;
      char lpath[80], target[80];
      snprintf(lpath, sizeof lpath, "%s/%s", fd_dir, fde->d_name);
      ssize_t ln = readlink(lpath, target, sizeof target - 1);
      if (ln <= 8) continue;
      target[ln] = 0;
      unsigned long long ino = 0;
      if (sscanf(target, "socket:[%llu]", &ino) == 1 && ino > 0) inodes[n_inodes++] = ino;
    }
    closedir(fdp);
  }
  static const char *const net_files[2] = {"/proc/net/tcp", "/proc/net/tcp6"};
  for (int nf = 0; n_inodes > 0 && nf < 2; nf++) {
    FILE *tf = fopen(net_files[nf], "rb");
    if (!tf) continue;
    char line[512];
    (void)!fgets(line, sizeof line, tf);
    while (fgets(line, sizeof line, tf)) {
      unsigned lport = 0, st = 0;
      unsigned long long ino = 0;
      if (sscanf(line, " %*d: %*[0-9A-Fa-f]:%x %*[0-9A-Fa-f]:%*x %x %*s %*s %*s %*u %*d %llu", &lport, &st, &ino) != 3) continue;
      if (st != 0x0Au || !lport || !ino) continue;
      for (int k = 0; k < n_inodes; k++) {
        if (inodes[k] == ino) {
          pty_insert_port_sorted(ports, &port_cnt, 8, (uint16_t)lport);
          break;
        }
      }
    }
    fclose(tf);
  }
#endif

  bool changed = port_cnt != p->listen_port_count ||
                 (port_cnt > 0 && memcmp(ports, p->listen_ports, (size_t)port_cnt * sizeof(uint16_t)) != 0);
  if (changed) {
    memcpy(p->listen_ports, ports, sizeof p->listen_ports);
    p->listen_port_count = port_cnt;
    p->seq++;
  }
  return changed;
}
#endif
