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

#define KUAW_MAX_PTY_PANES 64
#define KUAW_PTY_DEFAULT_COLS 100
#define KUAW_PTY_DEFAULT_ROWS 30
#define KUAW_PTY_MAX_COLS 512
#define KUAW_PTY_MAX_ROWS 256
#define KUAW_PTY_DEFAULT_SCROLLBACK 3000

// 单元格样式属性位
enum {
  VT_ATTR_BOLD = 1u << 0,
  VT_ATTR_DIM = 1u << 1,
  VT_ATTR_ITALIC = 1u << 2,
  VT_ATTR_UNDERLINE = 1u << 3,
  VT_ATTR_INVERSE = 1u << 4,
  VT_ATTR_WIDE_HEAD = 1u << 5, // 中日韩/Emoji 双宽字符左半格
  VT_ATTR_WIDE_CONT = 1u << 6, // 中日韩/Emoji 双宽字符右半占位格
  VT_FG_IDX = 1u << 7,         // fg 为 0..255 调色板索引
  VT_FG_TRUE = 1u << 8,        // fg 为 0xRRGGBB 24-bit 真彩
  VT_BG_IDX = 1u << 9,         // bg 为 0..255 调色板索引
  VT_BG_TRUE = 1u << 10        // bg 为 0xRRGGBB 24-bit 真彩
};

// 12 字节一格：码点最多 21 位，剩下 11 位正好放完上面的属性。再加属性就放不下了，得先把颜色类型挪进 fg / bg 的高 8 位
typedef struct {
  uint32_t ch : 21;
  uint32_t flags : 11;
  uint32_t fg;
  uint32_t bg;
} VtCell;
_Static_assert(sizeof(VtCell) == 12, "VtCell 必须是 12 字节：回滚历史按格子数占内存");

typedef struct {
  VtCell *cells;
  int cols;
  bool wrapped;
} VtLine;

typedef struct {
  VtLine *rows;
  int n_rows;
  int n_cols;
  int cur_r;
  int cur_c;
  int saved_r;
  int saved_c;
  uint32_t saved_fg;
  uint32_t saved_bg;
  uint16_t saved_flags;
  int scroll_top;
  int scroll_bot;
  bool pending_wrap;
} VtGrid;

typedef struct {
  uint32_t cp;
  int rem;
} VtUtf8State;

enum {
  VT_PARSE_GROUND = 0,
  VT_PARSE_ESC = 1,
  VT_PARSE_ESC_INTER = 2,
  VT_PARSE_CSI = 3,
  VT_PARSE_OSC = 4,
  VT_PARSE_OSC_ESC = 5,
  VT_PARSE_DCS = 6,
  VT_PARSE_DCS_ESC = 7
};

typedef struct {
  int state;
  int params[16];
  int n_params;
  uint16_t sub_mask; // 第 i 位：params[i] 前面是冒号，属于上一个参数的子参数（4:3 是波浪下划线，不是"下划线 + 斜体"）
  bool param_has_digit;
  char prefix;
  char inter;
  char osc_buf[4096];
  size_t osc_len;
  VtUtf8State utf8;
} VtParser;

typedef struct PtyPane {
  bool used;
  uint32_t id;
  PtyMutex mu;
  const KuawExtHostApi *host;

  VtGrid primary;
  VtGrid alt;
  bool alt_active;

  VtLine *sb_lines;
  int sb_cap;
  int sb_head;
  int sb_len;

  // 当前画笔 SGR 属性
  uint32_t pen_fg;
  uint32_t pen_bg;
  uint16_t pen_flags;

  // 终端模式
  bool app_cursor;
  bool bracketed_paste;
  bool cursor_visible;
  bool auto_wrap;
  uint8_t mouse_mode;   // 0 不上报；1 只报按下松开（?1000）；2 加拖动（?1002）；3 加移动（?1003）
  bool mouse_sgr;       // ?1006：坐标用十进制写，不受 223 列限制
  bool focus_events;    // ?1004：得失焦点时告诉程序
  bool sync_output;     // ?2026：程序正在画一帧，画完之前不要刷新，否则会看到半帧
  uint8_t cursor_style; // DECSCUSR 原值：0/1/2 方块，3/4 下划线，5/6 竖线；奇数（和 0）闪烁

  VtParser parser;

  // 会话、窗口与智能体协作元数据（OSC 0/2/7/9/9;4/52/133/777/7501/7577）
  char session_id[64];
  char window_id[64];
  char title[256];
  char cwd[512];
  char last_git_cwd[512];
  char git_branch[128];
  char shell_path[256];
  char agent_name[64];
  char agent_state[32];
  char agent_kind[32];
  char agent_id[96];
  char agent_title[196];
  char agent_summary[256];
  char resume_cmd[512];
  char osc7577_token[65];
  char osc52_clip[2048];
  int progress_state;
  int progress_pct;
  int unread_alerts;
  char last_alert[256];
  int prompt_rows[64];
  int prompt_count;
  char pending_reply[256];
  size_t pending_reply_len;

  // 状态同步与速率节流
  uint64_t seq;
  uint64_t last_output_ns;
  uint64_t last_emit_ns;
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
  pthread_t reader_thread;
  bool reader_started;
#endif
} PtyPane;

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
