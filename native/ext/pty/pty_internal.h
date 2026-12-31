// ext-pty 内部公共数据结构、跨平台锁与零溢出动态 JSON 缓冲工具。
#pragma once
#include "kuaw_ext.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#if defined(__ANDROID__) || (defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
#define KUAW_PTY_MOBILE 1
#else
#define KUAW_PTY_MOBILE 0
#endif

#if !KUAW_PTY_MOBILE
#include <ghostty/vt.h>
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <process.h>
typedef SRWLOCK PtyMutex;
static inline void pty_mutex_init(PtyMutex *m) { InitializeSRWLock(m); }
static inline void pty_mutex_lock(PtyMutex *m) { AcquireSRWLockExclusive(m); }
static inline void pty_mutex_unlock(PtyMutex *m) { ReleaseSRWLockExclusive(m); }
static inline void pty_mutex_destroy(PtyMutex *m) { (void)m; }
static inline void pty_sleep_ms(uint32_t ms) { Sleep(ms); }
#else
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
typedef pthread_mutex_t PtyMutex;
static inline void pty_mutex_init(PtyMutex *m) { pthread_mutex_init(m, NULL); }
static inline void pty_mutex_lock(PtyMutex *m) { pthread_mutex_lock(m); }
static inline void pty_mutex_unlock(PtyMutex *m) { pthread_mutex_unlock(m); }
static inline void pty_mutex_destroy(PtyMutex *m) { pthread_mutex_destroy(m); }
static inline void pty_sleep_ms(uint32_t ms) {
  struct timespec ts;
  ts.tv_sec = (time_t)(ms / 1000u);
  ts.tv_nsec = (long)((ms % 1000u) * 1000000L);
  nanosleep(&ts, NULL);
}
#endif

#if !defined(_WIN32) && !KUAW_PTY_MOBILE
// 叫醒睡在 poll 里的线程：它同时等着这个管道，往里写一个字节就醒。没有它就只能每几十毫秒自己醒一次看看，窗格一多白白费电
typedef struct { int r, w; } PtyWaker;
static inline void pty_waker_open(PtyWaker *k) {
  int fd[2];
  k->r = k->w = -1;
  if (pipe(fd) != 0) return; // 打不开也能跑，线程会退回定时醒
  for (int i = 0; i < 2; i++) {
    (void)fcntl(fd[i], F_SETFD, FD_CLOEXEC);
    (void)fcntl(fd[i], F_SETFL, O_NONBLOCK);
  }
  k->r = fd[0];
  k->w = fd[1];
}
static inline void pty_waker_poke(const PtyWaker *k) {
  if (k->w > 0 && write(k->w, "", 1) < 0) {} // 写满了也无所谓：里面有东西，它就会醒
}
static inline void pty_waker_drain(const PtyWaker *k) {
  char b[64];
  while (read(k->r, b, sizeof b) > 0) {}
}
static inline void pty_waker_close(PtyWaker *k) {
  if (k->r > 0) close(k->r);
  if (k->w > 0) close(k->w);
  k->r = k->w = -1;
}
#endif

#define KUAW_MAX_PTY_PANES 64
#define KUAW_PTY_DEFAULT_COLS 100
#define KUAW_PTY_DEFAULT_ROWS 30
#define KUAW_PTY_MAX_COLS 512
#define KUAW_PTY_MAX_ROWS 256
#define KUAW_PTY_DEFAULT_SCROLLBACK 3000
#define KUAW_PTY_MAX_PROMPTS 64

// ---------- 零溢出动态字节缓冲区 ----------
typedef struct {
  char *data;
  size_t len;
  size_t cap;
  bool oom;
} PtyBuf;

static inline void pty_buf_init(PtyBuf *b, size_t init_cap) {
  size_t c = init_cap >= 64 ? init_cap : 256;
  b->data = (char *)malloc(c);
  b->len = 0;
  b->cap = b->data ? c : 0;
  b->oom = b->data == NULL;
  if (b->data) b->data[0] = 0;
}

static inline void pty_buf_free(PtyBuf *b) {
  free(b->data);
  b->data = NULL;
  b->len = b->cap = 0;
}

static inline bool pty_buf_reserve(PtyBuf *b, size_t add) {
  if (b->oom) return false;
  if (b->len + add + 1 <= b->cap) return true;
  size_t nc = b->cap ? b->cap * 2 : 256;
  while (nc < b->len + add + 1) nc *= 2;
  char *nd = (char *)realloc(b->data, nc);
  if (!nd) {
    b->oom = true;
    return false;
  }
  b->data = nd;
  b->cap = nc;
  return true;
}

static inline void pty_buf_putc(PtyBuf *b, char c) {
  if (!pty_buf_reserve(b, 1)) return;
  b->data[b->len++] = c;
  b->data[b->len] = 0;
}

static inline void pty_buf_put_mem(PtyBuf *b, const char *s, size_t n) {
  if (!n || !s || !pty_buf_reserve(b, n)) return;
  memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = 0;
}

static inline void pty_buf_puts(PtyBuf *b, const char *s) {
  if (s && s[0]) pty_buf_put_mem(b, s, strlen(s));
}

static inline void pty_buf_printf(PtyBuf *b, const char *fmt, ...) {
  if (b->oom) return;
  char tmp[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
  va_end(ap);
  if (n <= 0) return;
  if ((size_t)n < sizeof tmp) {
    pty_buf_put_mem(b, tmp, (size_t)n);
    return;
  }
  if (!pty_buf_reserve(b, (size_t)n)) return;
  va_start(ap, fmt);
  vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
  va_end(ap);
  b->len += (size_t)n;
}

static inline void pty_buf_json_str_n(PtyBuf *b, const char *s, size_t n) {
  pty_buf_putc(b, '"');
  for (size_t i = 0; i < n; i++) {
    uint8_t c = (uint8_t)s[i];
    if (c == '"') pty_buf_put_mem(b, "\\\"", 2);
    else if (c == '\\') pty_buf_put_mem(b, "\\\\", 2);
    else if (c == '\n') pty_buf_put_mem(b, "\\n", 2);
    else if (c == '\r') pty_buf_put_mem(b, "\\r", 2);
    else if (c == '\t') pty_buf_put_mem(b, "\\t", 2);
    else if (c < 0x20) pty_buf_printf(b, "\\u%04x", (unsigned)c);
    else pty_buf_putc(b, (char)c);
  }
  pty_buf_putc(b, '"');
}

static inline void pty_buf_json_str(PtyBuf *b, const char *s) {
  const char *v = s ? s : "";
  pty_buf_json_str_n(b, v, strlen(v));
}

typedef struct PtyPane {
  bool used;
  uint32_t id;
  PtyMutex mu;
  const KuawExtHostApi *host;

  int cols;
  int rows;
#if !KUAW_PTY_MOBILE
  GhosttyTerminal term; // 屏幕内容、回滚、光标和各种模式都在它里面，要用时现取，不另存一份
  GhosttySearch find;
  uint32_t find_rev;
  GhosttyRenderState view;
  GhosttyRenderStateRowIterator view_rows;
  GhosttyRenderStateRowCells view_cells;
  GhosttyTrackedGridRef prompts[KUAW_PTY_MAX_PROMPTS];
  uint64_t packed;     // 上次压缩完回滚时的活动编号；没变就不用再压
#endif
  int prompt_count;
  int ev;              // 正在喂的这段输出触发了哪些 VT_EV_*
  PtyBuf reply;        // 要写回给程序的应答，解锁后再写
  PtyBuf out;          // 界面线程要写、但一次没写完的输入，由读线程接着写
  bool shown;          // 有 <Terminal> 正在显示它：有新输出就直接叫主线程重画，不再通知 JS
  bool wake_pending;   // 已经投递、主线程还没处理
  bool wake_owed;      // 离上次投递太近，欠着一次，由读线程空下来时补上
  uint64_t last_wake_ns;
  uint64_t held_since; // 程序从什么时候开始画一帧（?2026），0 表示没在画

  // 会话、窗口与智能体协作元数据（OSC 0/2/7/9/9;4/52/133/777/7501/7577）
  char session_id[64];
  char window_id[64];
  char title[256];
  char cwd[512];
  bool cwd_told;       // 目录是 shell 自己用 OSC 7 报的
  char last_git_cwd[512];
  char git_branch[128];
  char shell_path[256];
  char agent_name[64];
  char agent_state[32];
  char agent_kind[32];
  char agent_id[96];
  char agent_title[196];
  char agent_summary[256];
  PtyBuf resume;       // 程序用 OSC 7577 报的恢复命令，已经是 JSON：{"argv":[…],"cwd":"…"}；没有就是空
  uint32_t resume_pid; // 它属于哪个进程
  uint64_t resume_start, resume_time;
  char osc7577_token[65];
  char *clip; // 程序要写进剪贴板的文字（OSC 52）
  int progress_state;
  int progress_pct;
  bool status_progress; // 当前进度是 OSC 7501 报的，不是 OSC 9;4
  int unread_alerts;
  char last_alert[256];
  uint64_t cmd_start_ns;
  uint32_t last_cmd_ms;
  uint16_t listen_ports[8];
  int listen_port_count;
  uint64_t last_ports_ns;

  // 状态同步与速率节流
  uint64_t seq;
  uint64_t last_output_ns;
  bool dirty_notified;

  // 进程与操作系统句柄
  bool alive;
  bool closing;
  int exit_code;
  uint32_t pid;
#ifdef _WIN32
  void *hpc;
  HANDLE h_in;
  HANDLE h_out;
  HANDLE h_proc;
  HANDLE h_reader;
#elif !KUAW_PTY_MOBILE
  int master_fd;
  pid_t child_pid;
  pid_t fg_pid;      // 前台程序的进程号，收到输出时更新
  pid_t fg_told;     // 上次告诉前端的是哪个
  uint64_t fg_since; // fg_pid 从什么时候起没再变
  char os_cwd[512];  // 上次问系统时，shell 在哪个目录
  char *type_first;  // 等 shell 出现第一个提示符时，替用户敲进去的命令
  pthread_t reader_thread;
  bool reader_started;
  PtyWaker waker; // 要关窗格、有积压的输入要写时叫醒读线程
#endif
} PtyPane;

// ---------- 轻量无依赖 JSON 字段提取（仅用于解析控制面参数对象） ----------
static const char *pty_json_find_key(const char *json, const char *key) {
  if (!json || !key || !key[0]) return NULL;
  size_t klen = strlen(key);
  const char *p = json;
  while (*p) {
    if (*p == '"') {
      const char *ks = p + 1;
      const char *ke = ks;
      while (*ke && *ke != '"') {
        if (*ke == '\\' && ke[1]) ke += 2;
        else ke++;
      }
      if ((size_t)(ke - ks) == klen && memcmp(ks, key, klen) == 0 && *ke == '"') {
        const char *c = ke + 1;
        while (*c == ' ' || *c == '\t' || *c == '\r' || *c == '\n') c++;
        if (*c == ':') {
          c++;
          while (*c == ' ' || *c == '\t' || *c == '\r' || *c == '\n') c++;
          return c;
        }
      }
      p = *ke ? ke + 1 : ke;
      continue;
    }
    p++;
  }
  return NULL;
}

static bool pty_json_get_str(const char *json, const char *key, char *out, size_t cap) {
  if (!out || !cap) return false;
  out[0] = 0;
  const char *v = pty_json_find_key(json, key);
  if (!v || *v != '"') return false;
  v++;
  size_t o = 0;
  while (*v && *v != '"') {
    char ch = *v++;
    if (ch == '\\' && *v) {
      char e = *v++;
      if (e == 'n') ch = '\n';
      else if (e == 'r') ch = '\r';
      else if (e == 't') ch = '\t';
      else if (e == '"' || e == '\\' || e == '/') ch = e;
      else if (e == 'u' && v[0] && v[1] && v[2] && v[3]) {
        unsigned code = 0;
        for (int k = 0; k < 4; k++) {
          char h = v[k];
          unsigned d = (h >= '0' && h <= '9') ? (unsigned)(h - '0')
                     : (h >= 'a' && h <= 'f') ? (unsigned)(h - 'a' + 10)
                     : (h >= 'A' && h <= 'F') ? (unsigned)(h - 'A' + 10) : 0u;
          code = (code << 4) | d;
        }
        v += 4;
        if (code < 0x80) {
          if (o + 1 < cap) out[o++] = (char)code;
        } else if (code < 0x800) {
          if (o + 2 < cap) {
            out[o++] = (char)(0xC0 | (code >> 6));
            out[o++] = (char)(0x80 | (code & 0x3F));
          }
        } else {
          if (o + 3 < cap) {
            out[o++] = (char)(0xE0 | (code >> 12));
            out[o++] = (char)(0x80 | ((code >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (code & 0x3F));
          }
        }
        continue;
      } else {
        ch = e;
      }
    }
    if (o + 1 < cap) out[o++] = ch;
  }
  out[o] = 0;
  return true;
}

/** 提取长字符串字段（堆分配，调用方 free） */
static char *pty_json_alloc_str(const char *json, const char *key, size_t *out_len) {
  const char *v = pty_json_find_key(json, key);
  if (!v || *v != '"') return NULL;
  const char *scan = v + 1;
  size_t max_len = 0;
  while (*scan && *scan != '"') {
    if (*scan == '\\' && scan[1]) scan += 2;
    else scan++;
    max_len += 3;
  }
  char *buf = (char *)malloc(max_len + 1);
  if (!buf) return NULL;
  if (!pty_json_get_str(json, key, buf, max_len + 1)) {
    free(buf);
    return NULL;
  }
  if (out_len) *out_len = strlen(buf);
  return buf;
}

static int pty_json_get_int(const char *json, const char *key, int def_val) {
  const char *v = pty_json_find_key(json, key);
  if (!v || (*v != '-' && (*v < '0' || *v > '9'))) return def_val;
  return (int)strtol(v, NULL, 10);
}

static bool pty_json_get_bool(const char *json, const char *key, bool def_val) {
  const char *v = pty_json_find_key(json, key);
  if (!v) return def_val;
  if (!strncmp(v, "true", 4)) return true;
  if (!strncmp(v, "false", 5)) return false;
  return def_val;
}
