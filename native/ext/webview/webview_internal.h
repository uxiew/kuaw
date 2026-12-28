// ext-webview 内部共享基础设施与跨平台后端契约（WvBackendOps）：
// 将状态槽位、跨线程引用计数等待器、几何裁剪计算、事件序列化与各 OS 原生后端实现完全解耦；
// 新增平台后端（如 Android WebView）只需实现 WvBackendOps 虚表，无需改动顶层协议分发逻辑。
#pragma once
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "kuaw.h"
#include "kuaw_ext.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#endif

#if defined(__linux__) && !defined(__ANDROID__) && !defined(KUAW_MOBILE_HOST)
#include "../../platform/linux/gtk4_abi.h"
#endif

#define KUAW_WV_MAX 32
#define KUAW_WV_HIST_MAX 32
#define KUAW_WV_MSGQ_MAX 16
#define KUAW_WV_ERR_PREFIX "__KUAW_WV_ERR__:"
#define KUAW_WV_ERR_PREFIX_LEN 16u

enum {
  WV_CMD_SYNC_OR_NAV = 1,
  WV_CMD_RELOAD = 2,
  WV_CMD_BACK = 3,
  WV_CMD_FORWARD = 4,
  WV_CMD_DELIVER_QUEUE = 5
};

// ---------- 跨平台互斥锁与条件变量 ----------
#ifdef _WIN32
typedef CRITICAL_SECTION WvMutex;
typedef CONDITION_VARIABLE WvCond;
static void wv_mu_init(WvMutex *m) { InitializeCriticalSection(m); }
static void wv_mu_lock(WvMutex *m) { EnterCriticalSection(m); }
static void wv_mu_unlock(WvMutex *m) { LeaveCriticalSection(m); }
static void wv_mu_destroy(WvMutex *m) { DeleteCriticalSection(m); }
static void wv_cv_init(WvCond *c) { InitializeConditionVariable(c); }
static void wv_cv_wake(WvCond *c) { WakeAllConditionVariable(c); }
static void wv_cv_destroy(WvCond *c) { (void)c; }
static bool wv_cv_wait_ms(WvCond *c, WvMutex *m, uint32_t ms) {
  return SleepConditionVariableCS(c, m, ms) != 0;
}
#else
typedef pthread_mutex_t WvMutex;
typedef pthread_cond_t WvCond;
static void wv_mu_init(WvMutex *m) { pthread_mutex_init(m, NULL); }
static void wv_mu_lock(WvMutex *m) { pthread_mutex_lock(m); }
static void wv_mu_unlock(WvMutex *m) { pthread_mutex_unlock(m); }
static void wv_mu_destroy(WvMutex *m) { pthread_mutex_destroy(m); }
static void wv_cv_init(WvCond *c) { pthread_cond_init(c, NULL); }
static void wv_cv_wake(WvCond *c) { pthread_cond_broadcast(c); }
static void wv_cv_destroy(WvCond *c) { pthread_cond_destroy(c); }
static bool wv_cv_wait_ms(WvCond *c, WvMutex *m, uint32_t ms) {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  ts.tv_sec += (time_t)(ms / 1000u);
  ts.tv_nsec += (long)(ms % 1000u) * 1000000L;
  if (ts.tv_nsec >= 1000000000L) {
    ts.tv_sec += 1;
    ts.tv_nsec -= 1000000000L;
  }
  return pthread_cond_timedwait(c, m, &ts) == 0;
}
#endif

// ---------- 动态字符串与 JSON 编码工具 ----------
typedef struct {
  char *b;
  size_t len, cap;
} WvStr;

static void wvs_free(WvStr *s) {
  free(s->b);
  s->b = NULL;
  s->len = s->cap = 0;
}

static bool wvs_reserve(WvStr *s, size_t add) {
  if (s->len + add + 1 <= s->cap) return true;
  size_t c = s->cap ? s->cap * 2 : 256;
  while (c < s->len + add + 1) c *= 2;
  char *nb = (char *)realloc(s->b, c);
  if (!nb) return false;
  s->b = nb;
  s->cap = c;
  return true;
}

static bool wvs_add_n(WvStr *s, const char *p, size_t n) {
  if (!wvs_reserve(s, n)) return false;
  if (n && p) memcpy(s->b + s->len, p, n);
  s->len += n;
  s->b[s->len] = 0;
  return true;
}

static bool wvs_add(WvStr *s, const char *cstr) {
  return wvs_add_n(s, cstr ? cstr : "", cstr ? strlen(cstr) : 0u);
}

static bool wvs_add_ch(WvStr *s, char c) {
  return wvs_add_n(s, &c, 1u);
}

static bool wvs_add_json_str(WvStr *s, const char *raw) {
  if (!wvs_add_ch(s, '"')) return false;
  for (const uint8_t *p = (const uint8_t *)(raw ? raw : ""); *p; p++) {
    uint8_t c = *p;
    if (c == '"' || c == '\\') {
      char esc[2] = {'\\', (char)c};
      if (!wvs_add_n(s, esc, 2)) return false;
    } else if (c == '\n') {
      if (!wvs_add_n(s, "\\n", 2)) return false;
    } else if (c == '\r') {
      if (!wvs_add_n(s, "\\r", 2)) return false;
    } else if (c == '\t') {
      if (!wvs_add_n(s, "\\t", 2)) return false;
    } else if (c < 0x20u) {
      char hex[7];
      snprintf(hex, sizeof hex, "\\u%04x", (unsigned)c);
      if (!wvs_add_n(s, hex, 6)) return false;
    } else {
      if (!wvs_add_ch(s, (char)c)) return false;
    }
  }
  return wvs_add_ch(s, '"');
}

// 位置和裁剪框，写成 "x":1.0, … "clipH":4.0,
static void wvs_add_geom(WvStr *s, const float box[4], const float clip[4]) {
  char b[256];
  float v[8];
  memcpy(v, box, 4 * sizeof *v);
  memcpy(v + 4, clip, 4 * sizeof *v);
  wvs_add_n(s, b, kuaw_fmt_nums(b, sizeof b, "\"x\":1,\"y\":1,\"w\":1,\"h\":1,\"clipX\":1,\"clipY\":1,\"clipW\":1,\"clipH\":1,", v));
}

static char *wv_dup_n(const char *s, size_t n) {
  char *p = (char *)malloc(n + 1u);
  if (!p) return NULL;
  if (n && s) memcpy(p, s, n);
  p[n] = 0;
  return p;
}

static char *wv_dup(const char *s) {
  return wv_dup_n(s ? s : "", s ? strlen(s) : 0u);
}

static void wv_replace_str(char **dst, const char *src) {
  char *cp = wv_dup(src ? src : "");
  if (!cp) return;
  free(*dst);
  *dst = cp;
}

static bool wv_has_http_scheme(const char *u, bool *is_https_out) {
  if (!u) return false;
  if (!strncmp(u, "http:", 5) && u[5] == '/' && u[6] == '/') {
    if (is_https_out) *is_https_out = false;
    return true;
  }
  if (!strncmp(u, "https:", 6) && u[6] == '/' && u[7] == '/') {
    if (is_https_out) *is_https_out = true;
    return true;
  }
  return false;
}

// ---------- 注入到 WebView 文档起点的统一 window.kuaw 桥接脚本 ----------
#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
static const char *KUAW_BRIDGE_JS_WEBKIT =
  "(function(){"
  "if(window.kuaw&&window.kuaw.__bridged)return;"
  "var ls=[];"
  "window.kuaw={"
  "__bridged:true,"
  "postMessage:function(m){"
  "var s=typeof m==='string'?m:JSON.stringify(m===undefined?null:m);"
  "if(window.webkit&&window.webkit.messageHandlers&&window.webkit.messageHandlers.kuaw){"
  "window.webkit.messageHandlers.kuaw.postMessage(s===undefined?'null':s);"
  "}"
  "},"
  "onMessage:function(fn){"
  "if(typeof fn==='function')ls.push(fn);"
  "return function(){var i=ls.indexOf(fn);if(i>=0)ls.splice(i,1);};"
  "},"
  "_deliver:function(s){"
  "for(var i=0;i<ls.length;i++){try{ls[i](s);}catch(_){}}"
  "try{window.dispatchEvent(new MessageEvent('kuaw-message',{data:s}));}catch(_){}"
  "}"
  "};"
  "})();";
#endif

#ifdef _WIN32
static const char *KUAW_BRIDGE_JS_WV2 =
  "(function(){"
  "if(window.kuaw&&window.kuaw.__bridged)return;"
  "var ls=[];"
  "window.kuaw={"
  "__bridged:true,"
  "postMessage:function(m){"
  "var s=typeof m==='string'?m:JSON.stringify(m===undefined?null:m);"
  "if(window.chrome&&window.chrome.webview){"
  "window.chrome.webview.postMessage(s===undefined?'null':s);"
  "}"
  "},"
  "onMessage:function(fn){"
  "if(typeof fn==='function')ls.push(fn);"
  "return function(){var i=ls.indexOf(fn);if(i>=0)ls.splice(i,1);};"
  "},"
  "_deliver:function(s){"
  "for(var i=0;i<ls.length;i++){try{ls[i](s);}catch(_){}}"
  "try{window.dispatchEvent(new MessageEvent('kuaw-message',{data:s}));}catch(_){}"
  "}"
  "};"
  "})();";
#endif

// 将任意用户 JS 代码包装为始终返回 JSON 字符串（或 KUAW_WV_ERR_PREFIX 纯 ASCII 前缀）的同步 IIFE
static char *wv_wrap_eval_js(const char *code) {
  WvStr s = {0};
  wvs_add(&s, "(function(){try{var __r=(0,eval)(");
  wvs_add_json_str(&s, code ? code : "");
  wvs_add(&s, ");if(__r===undefined||typeof __r==='function')return 'null';"
              "var __j=JSON.stringify(__r);return __j===undefined?'null':String(__j);"
              "}catch(__e){return '__KUAW_WV_ERR__:'+String((__e&&__e.message)||__e);}})()");
  return s.b;
}

static char *wv_wrap_deliver_js(const char *msg) {
  WvStr s = {0};
  wvs_add(&s, "(function(){if(window.kuaw&&typeof window.kuaw._deliver==='function')window.kuaw._deliver(");
  wvs_add_json_str(&s, msg ? msg : "");
  wvs_add(&s, ");return 'null';})()");
  return s.b;
}

// 解包 Chromium 内核（Windows WebView2 ExecuteScript / Android WebView.evaluateJavascript）返回的外层 JSON 字符串字面量，
// 并把 JSON 中的 UTF-16 代理对（\uD800..\uDBFF + \uDC00..\uDFFF，如 Emoji）还原为合法 4 字节 UTF-8。
static void wvs_add_utf8_cp(WvStr *out, uint32_t cp) {
  if (cp < 0x80u) {
    wvs_add_ch(out, (char)cp);
  } else if (cp < 0x800u) {
    char u[2] = {(char)(0xc0u | (cp >> 6)), (char)(0x80u | (cp & 0x3fu))};
    wvs_add_n(out, u, 2);
  } else if (cp < 0x10000u) {
    if (cp >= 0xD800u && cp <= 0xDFFFu) cp = 0xFFFDu;
    char u[3] = {(char)(0xe0u | (cp >> 12)), (char)(0x80u | ((cp >> 6) & 0x3fu)), (char)(0x80u | (cp & 0x3fu))};
    wvs_add_n(out, u, 3);
  } else if (cp <= 0x10FFFFu) {
    char u[4] = {
      (char)(0xf0u | (cp >> 18)),
      (char)(0x80u | ((cp >> 12) & 0x3fu)),
      (char)(0x80u | ((cp >> 6) & 0x3fu)),
      (char)(0x80u | (cp & 0x3fu)),
    };
    wvs_add_n(out, u, 4);
  } else {
    wvs_add_n(out, "\xEF\xBF\xBD", 3);
  }
}

static bool wv_parse_hex4(const char *p, uint32_t *out) {
  uint32_t v = 0;
  for (int k = 0; k < 4; k++) {
    uint8_t c = (uint8_t)p[k];
    v <<= 4;
    if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
    else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
    else return false;
  }
  *out = v;
  return true;
}

static char *wv_unwrap_json_str(const char *raw) {
  if (!raw) return wv_dup("null");
  size_t len = strlen(raw);
  if (len < 2 || raw[0] != '"' || raw[len - 1] != '"') return wv_dup(raw);
  WvStr out = {0};
  for (size_t i = 1; i + 1 < len; i++) {
    char c = raw[i];
    if (c == '\\' && i + 2 < len) {
      char nx = raw[++i];
      if (nx == '"' || nx == '\\' || nx == '/') wvs_add_ch(&out, nx);
      else if (nx == 'n') wvs_add_ch(&out, '\n');
      else if (nx == 'r') wvs_add_ch(&out, '\r');
      else if (nx == 't') wvs_add_ch(&out, '\t');
      else if (nx == 'b') wvs_add_ch(&out, '\b');
      else if (nx == 'f') wvs_add_ch(&out, '\f');
      else if (nx == 'u' && i + 4 < len - 1) {
        uint32_t cp = 0;
        if (wv_parse_hex4(raw + i + 1, &cp)) {
          i += 4;
          if (cp >= 0xD800u && cp <= 0xDBFFu && i + 6 < len - 1 && raw[i + 1] == '\\' && raw[i + 2] == 'u') {
            uint32_t lo = 0;
            if (wv_parse_hex4(raw + i + 3, &lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
              cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
              i += 6;
            }
          }
          wvs_add_utf8_cp(&out, cp);
        } else {
          wvs_add_ch(&out, nx);
        }
      } else wvs_add_ch(&out, nx);
    } else {
      wvs_add_ch(&out, c);
    }
  }
  return out.b ? out.b : wv_dup("");
}

// ---------- 跨线程引用计数等待器（超时或退场亦零悬垂指针） ----------
typedef struct WvWaitTask {
  WvMutex mu;
  WvCond cv;
  int refs;
  bool done;
  bool ok;
  uint32_t wv_id;
  char *in_text;
  char *out_text;
} WvWaitTask;

static WvWaitTask *wv_wait_new(uint32_t wv_id, const char *in_text) {
  WvWaitTask *t = (WvWaitTask *)calloc(1, sizeof(WvWaitTask));
  if (!t) return NULL;
  wv_mu_init(&t->mu);
  wv_cv_init(&t->cv);
  t->refs = 2; // 1 归工作线程调用方，1 归主线程/WebKit 异步回调
  t->wv_id = wv_id;
  t->in_text = wv_dup(in_text ? in_text : "");
  return t;
}

static void wv_wait_release(WvWaitTask *t) {
  if (!t) return;
  wv_mu_lock(&t->mu);
  int r = --t->refs;
  wv_mu_unlock(&t->mu);
  if (r <= 0) {
    wv_cv_destroy(&t->cv);
    wv_mu_destroy(&t->mu);
    free(t->in_text);
    free(t->out_text);
    free(t);
  }
}

static void wv_wait_complete(WvWaitTask *t, bool ok, const char *text) {
  if (!t) return;
  wv_mu_lock(&t->mu);
  if (!t->done) {
    t->done = true;
    t->ok = ok;
    t->out_text = wv_dup(text ? text : "");
    wv_cv_wake(&t->cv);
  }
  wv_mu_unlock(&t->mu);
  wv_wait_release(t);
}

// ---------- WebView 实例槽位与全局状态 ----------
typedef struct {
  char *url;
  char *html;
  char *base_url;
  bool is_html;
} WvHistEntry;

typedef struct WvSlot {
  bool used;
  uint32_t id;
  uint32_t node_id;
  char *url;
  char *base_url;
  char *title;
  char *user_agent;
  char *init_script;
  char *html;
  char *last_host_msg;
  bool pending_is_html;
  bool pending_nav;
  bool realized;
  bool loaded;
  bool visible;
  bool occluded;
  bool can_back;
  bool can_fwd;
  bool init_ran;
  uint32_t load_count;
  float box[4];
  float clip[4];
  char *msg_q[KUAW_WV_MSGQ_MAX];
  uint32_t msg_q_count;
  WvHistEntry hist[KUAW_WV_HIST_MAX];
  int hist_len;
  int hist_idx;
  void *native_clip;
  void *native_wv;
  void *native_aux;
} WvSlot;

#ifdef _WIN32
static INIT_ONCE g_wv_once = INIT_ONCE_STATIC_INIT;
static WvMutex g_wv_mu;
static WvMutex g_wv_load_mu;
static BOOL CALLBACK wv_init_once_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
  (void)once; (void)param; (void)ctx;
  wv_mu_init(&g_wv_mu);
  wv_mu_init(&g_wv_load_mu);
  return TRUE;
}
static void wv_ensure_lock(void) {
  InitOnceExecuteOnce(&g_wv_once, wv_init_once_cb, NULL, NULL);
}
#else
static WvMutex g_wv_mu = PTHREAD_MUTEX_INITIALIZER;
static WvMutex g_wv_load_mu = PTHREAD_MUTEX_INITIALIZER;
static void wv_ensure_lock(void) {}
#endif

static bool g_wv_lock_ready = true;
static volatile bool g_wv_shutting_down;
static const KuawExtHostApi *g_wv_host;
static WvSlot g_wvs[KUAW_WV_MAX];
static uint32_t g_wv_next_id = 1;

static WvSlot *wv_find_locked(uint32_t id) {
  if (!id) return NULL;
  for (int i = 0; i < KUAW_WV_MAX; i++) {
    if (g_wvs[i].used && g_wvs[i].id == id) return &g_wvs[i];
  }
  return NULL;
}

static void wv_clear_hist_locked(WvSlot *s) {
  for (int i = 0; i < s->hist_len; i++) {
    free(s->hist[i].url);
    free(s->hist[i].html);
    free(s->hist[i].base_url);
    memset(&s->hist[i], 0, sizeof s->hist[i]);
  }
  s->hist_len = 0;
  s->hist_idx = -1;
  s->can_back = false;
  s->can_fwd = false;
}

static void wv_clear_msgq_locked(WvSlot *s) {
  for (uint32_t i = 0; i < s->msg_q_count; i++) {
    free(s->msg_q[i]);
    s->msg_q[i] = NULL;
  }
  s->msg_q_count = 0;
}

static void wv_free_fields_locked(WvSlot *s) {
  free(s->url);
  free(s->base_url);
  free(s->title);
  free(s->user_agent);
  free(s->init_script);
  free(s->html);
  free(s->last_host_msg);
  wv_clear_hist_locked(s);
  wv_clear_msgq_locked(s);
  memset(s, 0, sizeof *s);
}

// ---------- 事件发射（调用时绝不持有 g_wv_mu） ----------
static void wv_emit_message(uint32_t id, uint32_t node_id, const char *data) {
  const KuawExtHostApi *h = g_wv_host;
  if (!h || !h->emit_event || g_wv_shutting_down) return;
  WvStr j = {0};
  char hdr[80];
  snprintf(hdr, sizeof hdr, "{\"id\":%u,\"nodeId\":%u,\"data\":", id, node_id);
  wvs_add(&j, hdr);
  wvs_add_json_str(&j, data ? data : "");
  wvs_add_ch(&j, '}');
  if (j.b) h->emit_event("webview", "message", j.b, j.len);
  wvs_free(&j);
}

static void wv_emit_load(uint32_t id, uint32_t node_id, const char *url, const char *title, bool back, bool fwd) {
  const KuawExtHostApi *h = g_wv_host;
  if (!h || !h->emit_event || g_wv_shutting_down) return;
  WvStr j = {0};
  char hdr[80];
  snprintf(hdr, sizeof hdr, "{\"id\":%u,\"nodeId\":%u,\"url\":", id, node_id);
  wvs_add(&j, hdr);
  wvs_add_json_str(&j, url ? url : "");
  wvs_add(&j, ",\"title\":");
  wvs_add_json_str(&j, title ? title : "");
  char tail[80];
  snprintf(tail, sizeof tail, ",\"canGoBack\":%s,\"canGoForward\":%s}", back ? "true" : "false", fwd ? "true" : "false");
  wvs_add(&j, tail);
  if (j.b) h->emit_event("webview", "load", j.b, j.len);
  wvs_free(&j);
}

static void wv_emit_title(uint32_t id, uint32_t node_id, const char *title, const char *url) {
  const KuawExtHostApi *h = g_wv_host;
  if (!h || !h->emit_event || g_wv_shutting_down) return;
  WvStr j = {0};
  char hdr[80];
  snprintf(hdr, sizeof hdr, "{\"id\":%u,\"nodeId\":%u,\"title\":", id, node_id);
  wvs_add(&j, hdr);
  wvs_add_json_str(&j, title ? title : "");
  wvs_add(&j, ",\"url\":");
  wvs_add_json_str(&j, url ? url : "");
  wvs_add_ch(&j, '}');
  if (j.b) h->emit_event("webview", "title", j.b, j.len);
  wvs_free(&j);
}

static void wv_emit_error(uint32_t id, uint32_t node_id, const char *url, const char *err_msg) {
  const KuawExtHostApi *h = g_wv_host;
  if (!h || !h->emit_event || g_wv_shutting_down) return;
  WvStr j = {0};
  char hdr[80];
  snprintf(hdr, sizeof hdr, "{\"id\":%u,\"nodeId\":%u,\"url\":", id, node_id);
  wvs_add(&j, hdr);
  wvs_add_json_str(&j, url ? url : "");
  wvs_add(&j, ",\"error\":");
  wvs_add_json_str(&j, err_msg ? err_msg : "导航失败");
  wvs_add_ch(&j, '}');
  if (j.b) h->emit_event("webview", "error", j.b, j.len);
  wvs_free(&j);
}

// ---------- 几何与模态遮挡计算（仅在主线程调用） ----------
// 切到这个 WebView 所在的窗口再干活：父视图、缩放、整页滚动各个窗口都不同。返回原来的窗口，用完还原
static KWin *wv_goto(uint32_t wv_id) {
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  uint32_t node = s ? s->node_id : 0;
  wv_mu_unlock(&g_wv_mu);
  return core_goto(node);
}
typedef struct {
  bool has_box;
  bool occluded;
  bool visible;
  float box[4];
  float clip[4];
  float inter[4];
} WvGeom;

static WvGeom wv_calc_geom_main(uint32_t node_id) {
  WvGeom g;
  memset(&g, 0, sizeof g);
  if (!node_id) return g;
  g.has_box = core_box(node_id, g.box, g.clip);
  g.occluded = !core_in_modal_scope(node_id);
  if (!g.has_box) return g;
  float x0 = fmaxf(g.box[0], g.clip[0]);
  float y0 = fmaxf(g.box[1], g.clip[1]);
  float x1 = fminf(g.box[0] + g.box[2], g.clip[0] + g.clip[2]);
  float y1 = fminf(g.box[1] + g.box[3], g.clip[1] + g.clip[3]);
  if (x1 > x0 && y1 > y0) {
    g.inter[0] = x0;
    g.inter[1] = y0;
    g.inter[2] = x1 - x0;
    g.inter[3] = y1 - y0;
  }
  g.visible = !g.occluded && g.inter[2] > 0.5f && g.inter[3] > 0.5f;
  return g;
}

// ---------- 平台后端统一调度虚表契约 ----------
typedef struct WvBackendOps {
  const char *name;
  bool (*is_available)(uint32_t platform);
  void (*schedule_cmd)(const KuawExtUiBridge *ui, uint32_t wv_id, int cmd_op);
  void (*sync_all)(const KuawExtUiBridge *ui, const uint32_t *ids, const uint32_t *nodes, uint32_t count);
  void (*destroy_handles)(const KuawExtUiBridge *ui, void *native_clip, void *native_wv, void *native_aux);
  void (*eval_on_main)(void *wait_task);
  void (*inspect_on_main)(void *wait_task);
} WvBackendOps;

#ifndef KUAW_ANDROID_WV_HOST_ABI_DEFINED
#define KUAW_ANDROID_WV_HOST_ABI_DEFINED 1
enum {
  WV_OP_PROBE = 0,
  WV_OP_CREATE = 1,
  WV_OP_DESTROY = 2,
  WV_OP_GEOM = 3,
  WV_OP_LOAD_URL = 4,
  WV_OP_LOAD_HTML = 5,
  WV_OP_RELOAD = 6,
  WV_OP_BACK = 7,
  WV_OP_FORWARD = 8,
  WV_OP_EVAL = 9,
  WV_OP_INSPECT = 10
};
enum {
  WV_EV_MESSAGE = 1,
  WV_EV_LOAD = 2,
  WV_EV_TITLE = 3,
  WV_EV_ERROR = 4
};
typedef void (*KuawAndroidWvEventFn)(
  uint32_t wv_id, int ev_kind, const char *s1, const char *s2, bool can_back, bool can_fwd);
typedef void (*KuawAndroidWvEvalCbFn)(
  uint32_t eval_id, bool ok, const char *json_or_err);
typedef struct KuawAndroidWvHostApi {
  void (*set_callbacks)(KuawAndroidWvEventFn on_event, KuawAndroidWvEvalCbFn on_eval);
  char *(*op)(int op_code, uint32_t wv_id, uint32_t aux_id,
              const char *s1, const char *s2, const float geom8[8]);
} KuawAndroidWvHostApi;
#endif
