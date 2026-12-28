// 查窗格里正在前台跑的是哪个程序、怎么启动的、在哪个目录启动的。应用重启后要把它重新跑起来，靠的就是这些。
// 只有 macOS / Linux 有：Windows 没有"前台进程组"这个概念，那边一律报 null。
#pragma once
#include "pty_internal.h"

#if defined(_WIN32) || KUAW_PTY_MOBILE
static void pty_foreground_json(PtyPane *p, PtyBuf *out) { (void)p; pty_buf_puts(out, "null"); }
#else
#ifdef __APPLE__
#include <libproc.h>
#include <sys/sysctl.h>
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
#endif
