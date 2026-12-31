// 跨平台伪终端（POSIX posix_openpt + fork/setsid/TIOCSCTTY 与 Windows 动态 ConPTY）进程生命周期实现。
// - POSIX 仅依赖标准 libc，零 -lutil 外部库依赖；
// - Windows 通过 GetModuleHandleW(L"kernel32.dll") 动态解析 CreatePseudoConsole，零额外 DLL 导入，Win10 1809+ / Win11 原生运行。
#pragma once
#include "vt_engine.h"

#if !defined(_WIN32) && !KUAW_PTY_MOBILE
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#endif

#ifdef _WIN32
#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE 0x00020016
#endif
typedef void *PtyHPCON;
typedef struct { SHORT X; SHORT Y; } PtyCoord;
typedef HRESULT(WINAPI *FnCreatePseudoConsole)(PtyCoord, HANDLE, HANDLE, DWORD, PtyHPCON *);
typedef HRESULT(WINAPI *FnResizePseudoConsole)(PtyHPCON, PtyCoord);
typedef void(WINAPI *FnClosePseudoConsole)(PtyHPCON);
typedef BOOL(WINAPI *FnInitProcAttrList)(LPPROC_THREAD_ATTRIBUTE_LIST, DWORD, DWORD, PSIZE_T);
typedef BOOL(WINAPI *FnUpdateProcAttr)(LPPROC_THREAD_ATTRIBUTE_LIST, DWORD, DWORD_PTR, PVOID, SIZE_T, PVOID, PSIZE_T);
typedef void(WINAPI *FnDeleteProcAttrList)(LPPROC_THREAD_ATTRIBUTE_LIST);

typedef struct {
  bool tried;
  bool ok;
  FnCreatePseudoConsole create_pc;
  FnResizePseudoConsole resize_pc;
  FnClosePseudoConsole close_pc;
  FnInitProcAttrList init_attr;
  FnUpdateProcAttr update_attr;
  FnDeleteProcAttrList delete_attr;
} WinConPtyApi;

static WinConPtyApi g_conpty;

static bool ensure_win_conpty(void) {
  if (g_conpty.tried) return g_conpty.ok;
  g_conpty.tried = true;
  HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
  if (!k32) return false;
  g_conpty.create_pc = (FnCreatePseudoConsole)(void *)GetProcAddress(k32, "CreatePseudoConsole");
  g_conpty.resize_pc = (FnResizePseudoConsole)(void *)GetProcAddress(k32, "ResizePseudoConsole");
  g_conpty.close_pc = (FnClosePseudoConsole)(void *)GetProcAddress(k32, "ClosePseudoConsole");
  g_conpty.init_attr = (FnInitProcAttrList)(void *)GetProcAddress(k32, "InitializeProcThreadAttributeList");
  g_conpty.update_attr = (FnUpdateProcAttr)(void *)GetProcAddress(k32, "UpdateProcThreadAttribute");
  g_conpty.delete_attr = (FnDeleteProcAttrList)(void *)GetProcAddress(k32, "DeleteProcThreadAttributeList");
  g_conpty.ok = g_conpty.create_pc && g_conpty.resize_pc && g_conpty.close_pc &&
                g_conpty.init_attr && g_conpty.update_attr && g_conpty.delete_attr;
  return g_conpty.ok;
}
#endif

static bool pty_os_write_raw(PtyPane *p, const void *data, size_t len) {
  if (!p || !data || !len) return true;
#ifdef _WIN32
  if (!p->h_in || p->h_in == INVALID_HANDLE_VALUE) return false;
  const uint8_t *ptr = (const uint8_t *)data;
  size_t off = 0;
  while (off < len) {
    DWORD chunk = (len - off) > 65536u ? 65536u : (DWORD)(len - off);
    DWORD wr = 0;
    if (!WriteFile(p->h_in, ptr + off, chunk, &wr, NULL) || wr == 0) return false;
    off += (size_t)wr;
  }
  return true;
#elif !KUAW_PTY_MOBILE
  pty_mutex_lock(&p->mu);
  int fd = p->closing ? -1 : p->master_fd;
  pty_mutex_unlock(&p->mu);
  if (fd < 0) return false;
  const uint8_t *ptr = (const uint8_t *)data;
  size_t off = 0;
  int retries = 0;
  while (off < len) {
    if (p->closing) return false;
    ssize_t wr = write(fd, ptr + off, len - off);
    if (wr < 0) {
      if (errno == EINTR) continue;
      if ((errno == EAGAIN || errno == EWOULDBLOCK) && retries++ < 2000) {
        pty_sleep_ms(1);
        continue;
      }
      return false;
    }
    retries = 0;
    off += (size_t)wr;
  }
  return true;
#else
  (void)p; (void)data; (void)len;
  return false;
#endif
}

/** 写给程序，持锁调用，绝不等：写得进就立刻写，写不进的攒着由读线程接着写。界面线程只能用这个，程序不读输入时才不会卡住整个窗口 */
static void pty_os_send_locked(PtyPane *p, const void *data, size_t n) {
#ifdef _WIN32
  (void)pty_os_write_raw(p, data, n); // ConPTY 的输入管道由系统服务不停地读，不会写不进
#elif !KUAW_PTY_MOBILE
  if (p->closing || p->master_fd < 0) return;
  ssize_t w = p->out.len ? 0 : write(p->master_fd, data, n);
  if (w < 0) w = 0;
  if ((size_t)w < n && p->out.len + n < (16u << 20)) {
    pty_buf_put_mem(&p->out, (const char *)data + w, n - (size_t)w);
    pty_waker_poke(&p->waker);
  }
#endif
}

static void pty_emit_pane_event(const KuawExtHostApi *host, const char *ev_name, uint32_t pane_id, uint64_t seq, int exit_code, const char *extra_key, const char *extra_val) {
  if (!host || !host->emit_event) return;
  PtyBuf jb;
  pty_buf_init(&jb, 192);
  pty_buf_printf(&jb, "{\"paneId\":%u,\"seq\":%llu", pane_id, (unsigned long long)seq);
  if (!strcmp(ev_name, "exit")) pty_buf_printf(&jb, ",\"exitCode\":%d", exit_code);
  if (extra_key && extra_val) {
    pty_buf_putc(&jb, ',');
    pty_buf_json_str(&jb, extra_key);
    pty_buf_putc(&jb, ':');
    pty_buf_json_str(&jb, extra_val);
  }
  pty_buf_putc(&jb, '}');
  if (jb.data) host->emit_event("pty", ev_name, jb.data, jb.len);
  pty_buf_free(&jb);
}

static void pty_emit_cmd_done_event(const KuawExtHostApi *host, uint32_t pane_id, uint64_t seq, uint32_t duration_ms, const char *title) {
  if (!host || !host->emit_event) return;
  PtyBuf jb;
  pty_buf_init(&jb, 192);
  pty_buf_printf(&jb, "{\"paneId\":%u,\"seq\":%llu,\"durationMs\":%u,\"title\":", pane_id, (unsigned long long)seq, (unsigned)duration_ms);
  pty_buf_json_str(&jb, title ? title : "");
  pty_buf_putc(&jb, '}');
  if (jb.data) host->emit_event("pty", "command_done", jb.data, jb.len);
  pty_buf_free(&jb);
}

static void pty_surface_wake(uint32_t pane);
#define PTY_WAKE_GAP_NS 8000000ull // 连续刷屏时每 8 毫秒最多叫一次界面：显示器也就刷这么快，叫多了只是互相抢锁
#define PTY_HOLD_MAX_NS 1000000000ull // 程序说"正在画一帧"之后最多等这么久，免得它崩在半路，屏幕就一直冻着

#define PTY_FG_STABLE_NS 300000000ull
/**
 * 看看前台换没换程序，持锁调用。换了要稳定 300 毫秒才通知前端：脚本里一条接一条的短命令，不值得每条都吵醒 JS 两次。
 * 返回还要等多久再来看，0 表示不用等
 */
static uint64_t pty_track_fg(PtyPane *p, uint64_t now, int *ev) {
#if !defined(_WIN32) && !KUAW_PTY_MOBILE
  pid_t fg = p->master_fd >= 0 ? tcgetpgrp(p->master_fd) : 0;
  if (fg > 0 && fg != p->fg_pid) {
    p->fg_pid = fg;
    p->fg_since = now;
  }
  if (p->fg_pid == p->fg_told) return 0;
  if (now - p->fg_since < PTY_FG_STABLE_NS) return PTY_FG_STABLE_NS - (now - p->fg_since);
  p->fg_told = p->fg_pid;
  *ev |= VT_EV_FG;
#endif
  return 0;
}

#if !defined(_WIN32) && !KUAW_PTY_MOBILE
/** shell 不发 OSC 7 时（macOS 和多数 Linux 的默认配置都不发），cd 之后就没人告诉我们目录变了，只能去问系统。持锁调用 */
static void pty_track_cwd(PtyPane *p) {
  char dir[512], real[PATH_MAX];
  if (p->cwd_told || !p->alive || !pty_proc_cwd(p->child_pid, dir, sizeof dir) || !strcmp(dir, p->os_cwd)) return;
  snprintf(p->os_cwd, sizeof p->os_cwd, "%s", dir);
  if (realpath(p->cwd, real) && !strcmp(real, dir)) return; // 系统给的是解开符号链接后的路径，/tmp 会变成 /private/tmp；同一个目录就别改用户看惯的写法
  vt_set_cwd(p, dir);
}

/**
 * shell 是不是正停在提示符上等人敲命令，持锁调用。早了不行：启动脚本里可能有"要不要更新？[Y/n]"，敲进去的字会被它吃掉。
 * zsh、fish 和新版 bash 一到提示符就打开括号粘贴，看这个最准；老 bash（macOS 自带 3.2）不会，就看它有没有关掉系统的整行输入。
 */
static bool pty_at_prompt(PtyPane *p) {
  const char *name = strrchr(p->shell_path, '/');
  struct termios t;
  name = name ? name + 1 : p->shell_path;
  if (tcgetpgrp(p->master_fd) != p->child_pid) return false;
  if (vt_mode(p, GHOSTTY_MODE_BRACKETED_PASTE)) return true;
  return strcmp(name, "zsh") && strcmp(name, "fish") && tcgetattr(p->master_fd, &t) == 0 && !(t.c_lflag & ICANON);
}
#endif

/** 返回多久之后要去 pty_on_idle 看一次（纳秒） */
static uint64_t pty_on_chunk_received(PtyPane *p, const uint8_t *buf, size_t n) {
  const KuawExtHostApi *host = p->host;
  uint64_t now = host && host->now_ns ? host->now_ns() : 0;
  bool emit_dirty = false, wake = false;
  char alert[256] = {0}, state[32] = {0}, title[256] = {0};
  uint32_t cmd_ms = 0;
  char *clip = NULL;

  pty_mutex_lock(&p->mu);
  int fg_ev = 0;
  uint64_t again = pty_track_fg(p, now, &fg_ev); // 赶在解析之前：程序上报恢复命令时，要核对它是不是前台那个
  int ev = vt_feed(p, buf, n) | fg_ev;
  PtyBuf reply = p->reply; // 应答要写 PTY，可能阻塞，所以把整块拿走，解锁后再写
  memset(&p->reply, 0, sizeof p->reply);
  p->last_output_ns = now;
  uint64_t seq = p->seq;
  uint32_t id = p->id;
  bool held = p->held_since && now - p->held_since < PTY_HOLD_MAX_NS;
  if (p->shown) {
#ifdef _WIN32
    bool soon = false; // 读线程阻塞在读上，没有空闲时机补发，所以每次都投递
#else
    bool soon = now - p->last_wake_ns < PTY_WAKE_GAP_NS;
#endif
    if (!held && !p->wake_pending) {
      wake = p->wake_pending = !soon;
      p->wake_owed = soon;
      if (wake) p->last_wake_ns = now;
    }
  } else if (!held && !p->dirty_notified) { // 通知一次就够，等前端来取过快照再通知下一次：没人看的后台窗格刷屏时，一次都不会多吵醒 JS
    p->dirty_notified = true;
    emit_dirty = true;
  }
  if (ev & VT_EV_ALERT) snprintf(alert, sizeof alert, "%s", p->last_alert);
  if (ev & VT_EV_AGENT) snprintf(state, sizeof state, "%s", p->agent_state);
  if (ev & VT_EV_CMD_DONE) {
    cmd_ms = p->last_cmd_ms;
    snprintf(title, sizeof title, "%s", p->title);
  }
  if (ev & VT_EV_CLIP) { clip = p->clip; p->clip = NULL; }
#if !defined(_WIN32) && !KUAW_PTY_MOBILE
  if (p->type_first && pty_at_prompt(p)) {
    vt_encode_paste(p, p->type_first, strlen(p->type_first), true, &reply);
    pty_buf_putc(&reply, '\r');
    free(p->type_first);
    p->type_first = NULL;
  }
#endif
  pty_mutex_unlock(&p->mu);

  if (reply.len > 0) (void)pty_os_write_raw(p, reply.data, reply.len);
  pty_buf_free(&reply);
  if (wake) pty_surface_wake(id);
  if (emit_dirty) pty_emit_pane_event(host, "dirty", id, seq, 0, NULL, NULL);
  if (ev & (VT_EV_TITLE | VT_EV_CWD | VT_EV_AGENT | VT_EV_FG | VT_EV_PORTS | VT_EV_CMD_DONE)) pty_emit_pane_event(host, "meta", id, seq, 0, state[0] ? "agentState" : NULL, state[0] ? state : NULL);
  if (ev & VT_EV_CMD_DONE) pty_emit_cmd_done_event(host, id, seq, cmd_ms, title);
  if (ev & VT_EV_ALERT) pty_emit_pane_event(host, "alert", id, seq, 0, "message", alert);
  if (clip) pty_emit_pane_event(host, "clipboard", id, seq, 0, "text", clip);
  if (ev & VT_EV_BELL) pty_emit_pane_event(host, "bell", id, seq, 0, NULL, NULL);
  free(clip);
  return again ? again : 1000000000ull;
}

#if !defined(_WIN32) && !KUAW_PTY_MOBILE
/** 程序安静的时候：放开画了一半就不动的画面；静了 1 秒后把回滚历史一点点压缩，3000 行彩色日志能从 3.2 MB 降到 1 MB */
static int pty_on_idle(PtyPane *p) {
  uint64_t next = 2500000000ull; // 没事时 2.5 秒看一次：增量压缩回滚并扫描子进程树新打开的本地开发端口
  uint64_t now = p->host && p->host->now_ns ? p->host->now_ns() : 0, token = 0, seq = 0;
  bool thaw = false, wake = false;
  pty_mutex_lock(&p->mu);
  if (p->held_since && now - p->held_since >= PTY_HOLD_MAX_NS) {
    p->held_since = 0;
    p->dirty_notified = thaw = true;
  } else if (p->held_since) next = PTY_HOLD_MAX_NS - (now - p->held_since);
  if (p->shown && !p->held_since && (p->wake_owed || thaw)) {
    p->wake_owed = false;
    p->last_wake_ns = now;
    wake = p->wake_pending = true;
  }
  thaw = thaw && !p->shown;
  uint64_t quiet = now - p->last_output_ns;
  if (quiet <= 1000000000ull) next = next < 1000000000ull - quiet ? next : 1000000000ull - quiet;
  else if (ghostty_terminal_compression_activity(p->term, &token) == GHOSTTY_SUCCESS && token != p->packed) {
    GhosttyTerminalCompressionResult r = GHOSTTY_TERMINAL_COMPRESSION_RESULT_UNSUPPORTED;
    (void)ghostty_terminal_compress(p->term, GHOSTTY_TERMINAL_COMPRESSION_MODE_INCREMENTAL, &r);
    if (r != GHOSTTY_TERMINAL_COMPRESSION_RESULT_PENDING) p->packed = token;
    else next = 30000000ull; // 还没压完，分几次来，每次只占一小会儿锁
  }
  int ev = 0;
  uint64_t again = pty_track_fg(p, now, &ev); // 启动了却一声不吭的程序（tail -f、开发服务器）只有在这里才发现得了
  if (again && again < next) next = again;
  p->ev = 0;
  pty_track_cwd(p);
  ev |= p->ev;
  if (!p->last_ports_ns || now - p->last_ports_ns >= 2000000000ull) {
    p->last_ports_ns = now;
    if (pty_refresh_listening_ports(p)) ev |= VT_EV_PORTS;
  }
  seq = p->seq;
  pty_mutex_unlock(&p->mu);
  if (ev) pty_emit_pane_event(p->host, "meta", p->id, seq, 0, NULL, NULL);
  if (wake) pty_surface_wake(p->id);
  if (thaw) pty_emit_pane_event(p->host, "dirty", p->id, seq, 0, NULL, NULL);
  return (int)(next / 1000000ull) + 1;
}
#endif

#ifdef _WIN32
static unsigned __stdcall pty_win_reader_entry(void *arg) {
  PtyPane *p = (PtyPane *)arg;
  uint8_t buf[8192];
  for (;;) {
    DWORD rd = 0;
    BOOL ok = p->h_out && ReadFile(p->h_out, buf, sizeof buf, &rd, NULL);
    if (!ok || rd == 0) break;
    pty_on_chunk_received(p, buf, (size_t)rd);
  }
  DWORD code = 0;
  if (p->h_proc) {
    WaitForSingleObject(p->h_proc, 1500);
    if (!GetExitCodeProcess(p->h_proc, &code) || code == STILL_ACTIVE) code = 0;
  }
  const KuawExtHostApi *host = p->host;
  pty_mutex_lock(&p->mu);
  p->alive = false;
  p->exit_code = (int)code;
  p->seq++;
  uint32_t id = p->id;
  uint64_t seq = p->seq;
  int ec = p->exit_code;
  pty_mutex_unlock(&p->mu);
  pty_emit_pane_event(host, "exit", id, seq, ec, NULL, NULL);
  return 0;
}
#elif !KUAW_PTY_MOBILE
// 等子进程退出并收走它，返回退出码。必须边等边读主端：macOS 上进程退出时，内核要等终端里没读走的输出排空，
// 没人读它就停在退出半路，这时 SIGKILL 也没用，waitpid 永远不返回，关窗格、退程序一起挂死（实测剩 67 字节没读就会）。
static int pty_reap_child(PtyPane *p, int fd) {
  uint8_t sink[4096];
  int status = 0;
  for (uint32_t closing_ms = 0;;) {
    for (int i = 0; i < 64 && fd >= 0 && read(fd, sink, sizeof sink) > 0; i++) {} // 有上限：碰上狂刷输出的程序也要能走到下面的 SIGKILL
    pid_t r = waitpid(p->child_pid, &status, WNOHANG);
    if (r > 0) return WIFEXITED(status) ? WEXITSTATUS(status) : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 0;
    if (r < 0 && errno != EINTR) return 0; // 已经被别处收走
    if (p->closing) {
      if (closing_ms == 80) {
        (void)kill(-p->child_pid, SIGKILL);
        (void)kill(p->child_pid, SIGKILL);
      }
      if (closing_ms >= 2000) return -1; // 一个收不回来的子进程不能拖住整个程序
      closing_ms += 5;
    }
    pty_sleep_ms(p->closing ? 5 : 20);
  }
}
static void pty_flush_out(PtyPane *p) {
  pty_mutex_lock(&p->mu);
  ssize_t w = p->out.len && p->master_fd >= 0 ? write(p->master_fd, p->out.data, p->out.len) : 0;
  if (w > 0) {
    p->out.len -= (size_t)w;
    memmove(p->out.data, p->out.data + w, p->out.len);
  }
  pty_mutex_unlock(&p->mu);
}
static void *pty_posix_reader_entry(void *arg) {
  PtyPane *p = (PtyPane *)arg;
  uint8_t buf[8192];
  int wait = 1000;
  for (;;) {
    pty_mutex_lock(&p->mu);
    int fd = p->master_fd;
    bool closing = p->closing, more = p->out.len > 0, owed = p->wake_owed;
    pty_mutex_unlock(&p->mu);
    if (closing || fd < 0) break;

    bool can_wake = p->waker.r > 0;
    struct pollfd pfd[2] = {{.fd = fd, .events = (short)(POLLIN | (more ? POLLOUT : 0))}, {.fd = p->waker.r, .events = POLLIN}};
    int pr = poll(pfd, can_wake ? 2 : 1, owed ? 8 : can_wake || wait < 30 ? wait : 30);
    if (p->closing) break;
    if (pr == 0) wait = pty_on_idle(p);
    if (pr == 0 || (pr < 0 && errno == EINTR)) continue;
    if (pr < 0) break;
    if (can_wake && pfd[1].revents) pty_waker_drain(&p->waker);
    if (pfd[0].revents & POLLOUT) pty_flush_out(p);
    if (!(pfd[0].revents & ~POLLOUT)) continue;

    ssize_t rd = read(fd, buf, sizeof buf);
    if (rd > 0) {
      wait = (int)(pty_on_chunk_received(p, buf, (size_t)rd) / 1000000ull) + 1;
      continue;
    }
    if (rd < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
      if (pfd[0].revents & (POLLHUP | POLLERR)) break;
      continue;
    }
    break;
  }
  int ec = p->child_pid > 0 ? pty_reap_child(p, p->master_fd) : 0;
  const KuawExtHostApi *host = p->host;
  pty_mutex_lock(&p->mu);
  p->alive = false;
  p->exit_code = ec;
  p->seq++;
  uint32_t id = p->id;
  uint64_t seq = p->seq;
  pty_mutex_unlock(&p->mu);
  pty_emit_pane_event(host, "exit", id, seq, ec, NULL, NULL);
  return NULL;
}
#endif

static bool pty_os_spawn(
  PtyPane *p,
  const char *shell_override,
  const char *cmd_str,
  const char *cwd_override,
  const char *nex_home,
  uint16_t srv_port,
  char err_out[256]
) {
  err_out[0] = 0;
#if KUAW_PTY_MOBILE
  (void)p; (void)shell_override; (void)cmd_str; (void)cwd_override; (void)nex_home; (void)srv_port;
  snprintf(err_out, 256, "当前移动操作系统不支持本地 PTY 子进程");
  return false;
#elif defined(_WIN32)
  if (!ensure_win_conpty()) {
    snprintf(err_out, 256, "当前 Windows 版本不支持 ConPTY (需 Windows 10 1809+)");
    return false;
  }
  HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL;
  if (!CreatePipe(&in_r, &in_w, NULL, 0) || !CreatePipe(&out_r, &out_w, NULL, 0)) {
    if (in_r) CloseHandle(in_r);
    if (in_w) CloseHandle(in_w);
    if (out_r) CloseHandle(out_r);
    if (out_w) CloseHandle(out_w);
    snprintf(err_out, 256, "创建 ConPTY 匿名管道失败");
    return false;
  }
  PtyCoord sz = {(SHORT)p->cols, (SHORT)p->rows};
  PtyHPCON hpc = NULL;
  HRESULT hr = g_conpty.create_pc(sz, in_r, out_w, 0, &hpc);
  CloseHandle(in_r);
  CloseHandle(out_w);
  if (FAILED(hr) || !hpc) {
    CloseHandle(in_w);
    CloseHandle(out_r);
    snprintf(err_out, 256, "CreatePseudoConsole 失败 (0x%08lx)", (unsigned long)hr);
    return false;
  }

  SIZE_T attr_sz = 0;
  g_conpty.init_attr(NULL, 1, 0, &attr_sz);
  LPPROC_THREAD_ATTRIBUTE_LIST attr = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(attr_sz);
  if (!attr || !g_conpty.init_attr(attr, 1, 0, &attr_sz) ||
      !g_conpty.update_attr(attr, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc, sizeof(PtyHPCON), NULL, NULL)) {
    free(attr);
    g_conpty.close_pc(hpc);
    CloseHandle(in_w);
    CloseHandle(out_r);
    snprintf(err_out, 256, "配置 ConPTY 进程属性表失败");
    return false;
  }

  char cmd_u8[2048];
  if (cmd_str && cmd_str[0]) {
    snprintf(cmd_u8, sizeof cmd_u8, "cmd.exe /C %s", cmd_str);
    snprintf(p->shell_path, sizeof p->shell_path, "cmd.exe");
  } else if (shell_override && shell_override[0]) {
    snprintf(cmd_u8, sizeof cmd_u8, "%s", shell_override);
    snprintf(p->shell_path, sizeof p->shell_path, "%s", shell_override);
  } else {
    snprintf(cmd_u8, sizeof cmd_u8, "powershell.exe -NoLogo");
    snprintf(p->shell_path, sizeof p->shell_path, "powershell.exe");
  }

  if (cwd_override && cwd_override[0]) snprintf(p->cwd, sizeof p->cwd, "%s", cwd_override);
  else {
    wchar_t wcwd[512];
    if (GetCurrentDirectoryW(512, wcwd) > 0) WideCharToMultiByte(CP_UTF8, 0, wcwd, -1, p->cwd, (int)sizeof p->cwd, NULL, NULL);
    else snprintf(p->cwd, sizeof p->cwd, ".");
  }

  // 为子进程注入 KUAW_NEX_* 环境变量及 PATH 前缀
  if (nex_home && nex_home[0]) {
    char bin_dir[768], old_path[3072] = {0}, new_path[3840];
    snprintf(bin_dir, sizeof bin_dir, "%s\\bin", nex_home);
    wchar_t wpath[3072];
    if (GetEnvironmentVariableW(L"Path", wpath, 3072) > 0) {
      WideCharToMultiByte(CP_UTF8, 0, wpath, -1, old_path, (int)sizeof old_path, NULL, NULL);
    }
    if (!strstr(old_path, bin_dir)) {
      snprintf(new_path, sizeof new_path, "%s;%s", bin_dir, old_path);
      wchar_t wnew[3840];
      if (MultiByteToWideChar(CP_UTF8, 0, new_path, -1, wnew, 3840)) SetEnvironmentVariableW(L"Path", wnew);
    }
    wchar_t wh[768];
    if (MultiByteToWideChar(CP_UTF8, 0, nex_home, -1, wh, 768)) SetEnvironmentVariableW(L"KUAW_NEX_HOME", wh);
    wchar_t wbin[768];
    if (MultiByteToWideChar(CP_UTF8, 0, bin_dir, -1, wbin, 768)) SetEnvironmentVariableW(L"REX_BIN_DIR", wbin);
  }
  wchar_t wpane[32], wsess[64];
  _snwprintf(wpane, 32, L"%u", p->id);
  SetEnvironmentVariableW(L"KUAW_NEX_PANE_ID", wpane);
  SetEnvironmentVariableW(L"REX_BLOCK", wpane);
  if (MultiByteToWideChar(CP_UTF8, 0, p->session_id, -1, wsess, 64)) SetEnvironmentVariableW(L"KUAW_NEX_SESSION_ID", wsess);
  if (srv_port > 0) {
    wchar_t wsrv[64];
    _snwprintf(wsrv, 64, L"%s://127.0.0.1:%u", L"http", (unsigned)srv_port);
    SetEnvironmentVariableW(L"REX_SERVER", wsrv);
  }
  if (p->osc7577_token[0]) {
    wchar_t wtok[80];
    if (MultiByteToWideChar(CP_UTF8, 0, p->osc7577_token, -1, wtok, 80)) SetEnvironmentVariableW(L"OSC7577_TOKEN", wtok);
  }
  SetEnvironmentVariableW(L"TERM", L"xterm-256color");
  SetEnvironmentVariableW(L"COLORTERM", L"truecolor");
  SetEnvironmentVariableW(L"TERM_PROGRAM", L"kuaw-nex");

  wchar_t wcmd[2048], wdir[512];
  MultiByteToWideChar(CP_UTF8, 0, cmd_u8, -1, wcmd, 2048);
  bool has_dir = p->cwd[0] && MultiByteToWideChar(CP_UTF8, 0, p->cwd, -1, wdir, 512) &&
                 GetFileAttributesW(wdir) != INVALID_FILE_ATTRIBUTES;

  STARTUPINFOEXW si;
  PROCESS_INFORMATION pi;
  memset(&si, 0, sizeof si);
  memset(&pi, 0, sizeof pi);
  si.StartupInfo.cb = sizeof(STARTUPINFOEXW);
  si.lpAttributeList = attr;

  BOOL created = CreateProcessW(
    NULL, wcmd, NULL, NULL, FALSE,
    EXTENDED_STARTUPINFO_PRESENT,
    NULL, has_dir ? wdir : NULL,
    &si.StartupInfo, &pi
  );
  g_conpty.delete_attr(attr);
  free(attr);

  if (!created) {
    g_conpty.close_pc(hpc);
    CloseHandle(in_w);
    CloseHandle(out_r);
    snprintf(err_out, 256, "启动 ConPTY 子进程失败");
    return false;
  }
  CloseHandle(pi.hThread);
  p->hpc = hpc;
  p->h_in = in_w;
  p->h_out = out_r;
  p->h_proc = pi.hProcess;
  p->pid = (uint32_t)pi.dwProcessId;
  p->alive = true;
  if (!p->title[0]) snprintf(p->title, sizeof p->title, "%s", p->shell_path);
  vt_detect_git_branch(p->cwd, p->git_branch);
  snprintf(p->last_git_cwd, sizeof p->last_git_cwd, "%s", p->cwd);
  p->h_reader = (HANDLE)_beginthreadex(NULL, 1 << 20, pty_win_reader_entry, p, 0, NULL);
  return true;
#else
  int master_fd = posix_openpt(O_RDWR | O_NOCTTY);
  if (master_fd < 0) {
    snprintf(err_out, 256, "posix_openpt 失败: %s", strerror(errno));
    return false;
  }
  if (grantpt(master_fd) != 0 || unlockpt(master_fd) != 0) {
    snprintf(err_out, 256, "grantpt/unlockpt 失败: %s", strerror(errno));
    close(master_fd);
    return false;
  }
  char slave_name[256] = {0};
#if defined(__linux__) && defined(_GNU_SOURCE)
  if (ptsname_r(master_fd, slave_name, sizeof slave_name) != 0) slave_name[0] = 0;
#endif
  if (!slave_name[0]) {
    const char *sn = ptsname(master_fd);
    if (sn) snprintf(slave_name, sizeof slave_name, "%s", sn);
  }
  if (!slave_name[0]) {
    snprintf(err_out, 256, "ptsname 获取从设备路径失败");
    close(master_fd);
    return false;
  }
  int fl = fcntl(master_fd, F_GETFD);
  if (fl >= 0) (void)fcntl(master_fd, F_SETFD, fl | FD_CLOEXEC);
  int status_fl = fcntl(master_fd, F_GETFL);
  if (status_fl >= 0) (void)fcntl(master_fd, F_SETFL, status_fl | O_NONBLOCK);

  struct winsize ws;
  memset(&ws, 0, sizeof ws);
  ws.ws_col = (unsigned short)p->cols;
  ws.ws_row = (unsigned short)p->rows;
  (void)ioctl(master_fd, TIOCSWINSZ, &ws);

  const char *sh_bin = (shell_override && shell_override[0]) ? shell_override : getenv("SHELL");
  if (!sh_bin || !sh_bin[0] || access(sh_bin, X_OK) != 0) {
    sh_bin = access("/bin/zsh", X_OK) == 0 ? "/bin/zsh" : access("/bin/bash", X_OK) == 0 ? "/bin/bash" : "/bin/sh";
  }
  snprintf(p->shell_path, sizeof p->shell_path, "%s", sh_bin);

  if (cwd_override && cwd_override[0]) {
    snprintf(p->cwd, sizeof p->cwd, "%s", cwd_override);
  } else {
    const char *home = getenv("HOME");
    if (!getcwd(p->cwd, sizeof p->cwd)) snprintf(p->cwd, sizeof p->cwd, "%s", (home && home[0]) ? home : "/");
  }
  vt_detect_git_branch(p->cwd, p->git_branch);
  snprintf(p->last_git_cwd, sizeof p->last_git_cwd, "%s", p->cwd);
  if (!p->title[0]) {
    const char *base = strrchr(sh_bin, '/');
    snprintf(p->title, sizeof p->title, "%s", base ? base + 1 : sh_bin);
  }

  char pane_id_str[32];
  snprintf(pane_id_str, sizeof pane_id_str, "%u", p->id);
  char new_path[4096] = {0};
  char bin_dir_str[1024] = {0};
  char srv_url_str[64] = {0};
  const char *old_path = getenv("PATH");
  if (nex_home && nex_home[0]) {
    snprintf(bin_dir_str, sizeof bin_dir_str, "%s/bin", nex_home);
    snprintf(new_path, sizeof new_path, "%s/bin:%s", nex_home, (old_path && old_path[0]) ? old_path : "/usr/local/bin:/usr/bin:/bin");
  }
  if (srv_port > 0) {
    snprintf(srv_url_str, sizeof srv_url_str, "%s://127.0.0.1:%u", "http", (unsigned)srv_port);
  }

  pid_t pid = fork();
  if (pid < 0) {
    snprintf(err_out, 256, "fork 失败: %s", strerror(errno));
    close(master_fd);
    return false;
  }
  if (pid == 0) {
    close(master_fd);
    (void)setsid();
    int slave_fd = open(slave_name, O_RDWR);
    if (slave_fd < 0) _exit(126);
#ifdef TIOCSCTTY
    (void)ioctl(slave_fd, TIOCSCTTY, 0);
#endif
    (void)ioctl(slave_fd, TIOCSWINSZ, &ws);
    (void)dup2(slave_fd, STDIN_FILENO);
    (void)dup2(slave_fd, STDOUT_FILENO);
    (void)dup2(slave_fd, STDERR_FILENO);
    if (slave_fd > STDERR_FILENO) close(slave_fd);
    int max_fd = (int)sysconf(_SC_OPEN_MAX);
    if (max_fd < 64 || max_fd > 4096) max_fd = 1024;
    for (int fd = 3; fd < max_fd; fd++) close(fd);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_DFL;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGPIPE, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
    sigset_t empty;
    sigemptyset(&empty);
    pthread_sigmask(SIG_SETMASK, &empty, NULL);

    if (p->cwd[0]) (void)chdir(p->cwd);
    setenv("TERM", "xterm-256color", 1);
    setenv("COLORTERM", "truecolor", 1);
    setenv("TERM_PROGRAM", "kuaw-nex", 1);
    // 防止 macOS/Linux 从 Dock/桌面直接启动 GUI 时无 LANG 导致子进程回退 ASCII 中文乱码
    const char *cur_lang = getenv("LANG");
    const char *cur_lcall = getenv("LC_ALL");
    if ((!cur_lang || !cur_lang[0]) && (!cur_lcall || !cur_lcall[0])) {
      setenv("LANG", "en_US.UTF-8", 1);
    }
    setenv("KUAW_NEX_PANE_ID", pane_id_str, 1);
    setenv("REX_BLOCK", pane_id_str, 1);
    unsetenv("REX_SESSION");
    unsetenv("REX_WINDOW");
    if (p->session_id[0]) setenv("KUAW_NEX_SESSION_ID", p->session_id, 1);
    if (srv_url_str[0]) setenv("REX_SERVER", srv_url_str, 1);
    if (p->osc7577_token[0]) setenv("OSC7577_TOKEN", p->osc7577_token, 1);
    else unsetenv("OSC7577_TOKEN"); // 别把外层终端的令牌传进来
    if (nex_home && nex_home[0]) {
      setenv("KUAW_NEX_HOME", nex_home, 1);
      if (bin_dir_str[0]) setenv("REX_BIN_DIR", bin_dir_str, 1);
      if (new_path[0]) setenv("PATH", new_path, 1);
    }

    if (cmd_str && cmd_str[0]) {
      char *argv_cmd[4] = {(char *)sh_bin, (char *)"-c", (char *)cmd_str, NULL};
      execv(sh_bin, argv_cmd);
    } else {
      // 交互式登录 Shell（抑制 macOS zsh 末尾残留 % 提示或静默初始化）
      setenv("PROMPT_EOL_MARK", "", 1);
      char *argv_sh[3] = {(char *)sh_bin, (char *)"-i", NULL};
      execv(sh_bin, argv_sh);
    }
    _exit(127);
  }

  p->master_fd = master_fd;
  p->child_pid = p->fg_pid = p->fg_told = pid;
  p->pid = (uint32_t)pid;
  p->alive = true;
  pty_waker_open(&p->waker); // 在 fork 之后才开，子进程不会带走它

  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 1 << 20);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_JOINABLE);
  if (pthread_create(&p->reader_thread, &attr, pty_posix_reader_entry, p) == 0) {
    p->reader_started = true;
  } else {
    pthread_attr_destroy(&attr);
    kill(pid, SIGKILL);
    close(master_fd);
    pty_waker_close(&p->waker);
    p->master_fd = -1;
    p->alive = false;
    snprintf(err_out, 256, "启动 PTY 读取线程失败");
    return false;
  }
  pthread_attr_destroy(&attr);
  return true;
#endif
}

static void pty_os_resize(PtyPane *p, int cols, int rows) {
#ifdef _WIN32
  if (p->hpc && g_conpty.resize_pc) {
    PtyCoord sz = {(SHORT)cols, (SHORT)rows};
    (void)g_conpty.resize_pc(p->hpc, sz);
  }
#elif !KUAW_PTY_MOBILE
  if (p->master_fd >= 0) {
    struct winsize ws;
    memset(&ws, 0, sizeof ws);
    ws.ws_col = (unsigned short)cols;
    ws.ws_row = (unsigned short)rows;
    (void)ioctl(p->master_fd, TIOCSWINSZ, &ws);
    if (p->alive && p->child_pid > 0) (void)kill(-p->child_pid, SIGWINCH);
  }
#else
  (void)p; (void)cols; (void)rows;
#endif
}

static void pty_os_close(PtyPane *p) {
  if (!p) return;
  pty_mutex_lock(&p->mu);
  if (p->closing) {
    pty_mutex_unlock(&p->mu);
    return;
  }
  p->closing = true;
  pty_mutex_unlock(&p->mu);

#ifdef _WIN32
  if (p->h_in) { CloseHandle(p->h_in); p->h_in = NULL; }
  if (p->hpc && g_conpty.close_pc) { g_conpty.close_pc(p->hpc); p->hpc = NULL; }
  if (p->h_out) { CloseHandle(p->h_out); p->h_out = NULL; }
  if (p->h_proc) {
    if (WaitForSingleObject(p->h_proc, 120) == WAIT_TIMEOUT) TerminateProcess(p->h_proc, 0);
  }
  if (p->h_reader) {
    WaitForSingleObject(p->h_reader, 2000);
    CloseHandle(p->h_reader);
    p->h_reader = NULL;
  }
  if (p->h_proc) { CloseHandle(p->h_proc); p->h_proc = NULL; }
#elif !KUAW_PTY_MOBILE
  if (p->child_pid > 0 && p->alive) {
    (void)kill(-p->child_pid, SIGHUP);
    (void)kill(p->child_pid, SIGHUP);
  }
  if (p->reader_started) {
    pty_waker_poke(&p->waker);
    pthread_join(p->reader_thread, NULL);
    p->reader_started = false;
  }
  pty_mutex_lock(&p->mu);
  int fd = p->master_fd;
  p->master_fd = -1;
  pty_waker_close(&p->waker);
  pty_mutex_unlock(&p->mu);
  if (fd >= 0) close(fd);
#endif
}
