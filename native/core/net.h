// http.c 和 ws.c 共用的零件，只在 core 里用
#pragma once
#include "kuaw.h"

#define KUAW_NET_MAX_BODY (32u << 20) // 一个响应、一条 WebSocket 消息最大 32 MB
#define KUAW_NET_MAX_HDR (64u << 10)

typedef struct {
  char *b;
  size_t len, cap;
} HBuf;
bool hbuf_add_cap(HBuf *h, const void *p, size_t n, size_t limit); // 超过 limit 返回 false，原有内容不动
bool hbuf_add(HBuf *h, const void *p, size_t n);
bool ci_prefix(const char *s, size_t slen, const char *pfx); // 不分大小写
bool ci_contains_token(const char *s, size_t slen, const char *tok);

typedef struct {
  bool https;
  char host[256];
  char host_hdr[272]; // 写进 Host 头的样子：默认端口不写，IPv6 带方括号
  int port;
  char *path;         // 用完要 free
} ParsedUrl;
bool parse_url(const char *u, ParsedUrl *out); // 只认 http:// 和 https://

// 头还没收全、或者不是 HTTP 响应都返回 false。out_hdr 里每行一个“名字: 值”，用 \n 分开
bool scan_http_headers(const char *raw, size_t raw_len, size_t *body_off_out, uint32_t *status_out, bool *chunked_out, bool *has_cl_out, size_t *cl_out, HBuf *out_hdr);

#ifdef _WIN32
#include <wchar.h>
wchar_t *net_wide(const char *u, int len); // UTF-8 转宽字符，用完要 free。len = -1：到结尾的 0 为止
typedef int(__stdcall *NetAddHeaders)(void *req, const wchar_t *h, unsigned long len, unsigned long flags); // WinHttpAddRequestHeaders
bool net_win_header(NetAddHeaders add, void *req, const char *line, size_t n); // 加一个请求头。要一个一个加：成批给的话，有一个系统不认，其余的会跟着全丢
#else
typedef struct {
  void *(*easy_init)(void);
  int (*easy_setopt)(void *, int, ...);
  int (*easy_perform)(void *);
  int (*easy_getinfo)(void *, int, ...);
  void (*easy_cleanup)(void *);
  const char *(*easy_strerror)(int);
  void *(*slist_append)(void *, const char *);
  void (*slist_free_all)(void *);
  int (*easy_recv)(void *, void *, size_t, size_t *);
  int (*easy_send)(void *, const void *, size_t, size_t *);
} CurlApi;
const CurlApi *net_curl(void); // 系统的 libcurl，第一次用到加密连接才加载；NULL = 这台机器没有
#endif
