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
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>
typedef struct { // 和 http.c 里的名字表一一对应
  HINTERNET(WINAPI *Open)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
  BOOL(WINAPI *SetTimeouts)(HINTERNET, int, int, int, int);
  HINTERNET(WINAPI *Connect)(HINTERNET, LPCWSTR, WORD, DWORD);
  HINTERNET(WINAPI *OpenRequest)(HINTERNET, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD);
  BOOL(WINAPI *AddRequestHeaders)(HINTERNET, LPCWSTR, DWORD, DWORD);
  BOOL(WINAPI *SetOption)(HINTERNET, DWORD, LPVOID, DWORD);
  WINHTTP_STATUS_CALLBACK(WINAPI *SetStatusCallback)(HINTERNET, WINHTTP_STATUS_CALLBACK, DWORD, DWORD_PTR);
  BOOL(WINAPI *SendRequest)(HINTERNET, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
  BOOL(WINAPI *ReceiveResponse)(HINTERNET, LPVOID);
  BOOL(WINAPI *QueryHeaders)(HINTERNET, DWORD, LPCWSTR, LPVOID, LPDWORD, LPDWORD);
  BOOL(WINAPI *QueryDataAvailable)(HINTERNET, LPDWORD);
  BOOL(WINAPI *ReadData)(HINTERNET, LPVOID, DWORD, LPDWORD);
  BOOL(WINAPI *CloseHandle)(HINTERNET);
  HINTERNET(WINAPI *Upgrade)(HINTERNET, DWORD_PTR);
  DWORD(WINAPI *Send)(HINTERNET, DWORD, PVOID, DWORD);
  DWORD(WINAPI *Receive)(HINTERNET, PVOID, DWORD, DWORD *, DWORD *);
  DWORD(WINAPI *Shutdown)(HINTERNET, USHORT, PVOID, DWORD);
  DWORD(WINAPI *CloseStatus)(HINTERNET, USHORT *, PVOID, DWORD, DWORD *);
} WinHttp;
const WinHttp *net_winhttp(void); // 系统的 winhttp.dll，第一次用到网络才加载；NULL = 用不了
HINTERNET net_win_open(int timeout_ms); // 开一个会话：异步，跟着系统代理走，不和别的会话共用旧连接

// WinHTTP 一律用异步方式。同步的句柄，别的线程还在用时不许关（微软的规定）：编号会马上转手给别的连接，
// 一条连接反悔，旁边正常的那条跟着坏。所以谁打开的谁用、谁关；别的线程要取消，只能 SetEvent(stop)，不碰句柄。
typedef struct {
  HANDLE ev;             // 办完了（成没成都响）
  DWORD err, n, type;    // err 0 = 成了；n 收到多少；type 是 WebSocket 消息的类型
} NetOp;
typedef struct {
  NetOp in, out;         // 收和发能同时进行，各记各的。普通请求只用 in
  HANDLE stop, gone;     // gone：句柄彻底关掉了，系统不会再碰我们的内存
  bool ws, hooked;       // ws：句柄已经换成 WebSocket 的，回调里带的东西不一样
} NetWin;
bool net_win_init(NetWin *w);
void net_win_free(NetWin *w);
bool net_win_hook(NetWin *w, HINTERNET req);  // 发请求之前接上回调
DWORD net_win_wait(NetWin *w, BOOL started);  // started：刚发起的那一步的返回值。等它办完，返回错误码；被叫停是 ERROR_WINHTTP_OPERATION_CANCELLED，这时要马上关句柄
void net_win_close(NetWin *w, HINTERNET h);   // 关掉，并等系统真的放手。返回之前，交给它的内存不能释放
wchar_t *net_wide(const char *u, int len); // UTF-8 转宽字符，用完要 free。len = -1：到结尾的 0 为止
bool net_win_header(HINTERNET req, const char *line, size_t n); // 加一个请求头。要一个一个加：成批给的话，有一个系统不认，其余的会跟着全丢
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
