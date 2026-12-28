// WebSocket 客户端（RFC 6455）。每条连接一个后台线程，主线程只往队列里放东西，从不等网络。
// 苹果平台不编这个文件：那边用系统的 NSURLSessionWebSocketTask（platform/apple_ws.h）。
// Windows 用系统的 WinHTTP，连帧都由它拆；其余平台由前半段的 KuawWs 拆帧，网络部分是普通套接字，加密的走系统 libcurl（只借它连上和加解密）。
// 不协商压缩扩展：服务端都支持不压缩，多带一套解压只会变大。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#endif
#include "net.h"
#ifndef KUAW_WS_APPLE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WS_CLOSE_WAIT_MS 5000 // 我们说了要关，对方一直不应，最多等这么久
#define WS_CONNECT_MS 30000

static void ws_emit(uint32_t id, uint32_t ev, const char *s, size_t n) { host_emit(EV_WS, id, ev, s ? s : "", (uint32_t)n); }
static void ws_emit_close(uint32_t id, uint32_t code, bool clean, const char *why, size_t n) {
  char b[640];
  int k = snprintf(b, sizeof b, "%u\t%d\t%.*s", code, clean ? 1 : 0, (int)(n < 600 ? n : 600), why ? why : "");
  ws_emit(id, WSEV_CLOSE, b, k > 0 ? (size_t)k : 0);
}
static void ws_emit_sent(uint32_t id, size_t n) {
  char b[24];
  int k = snprintf(b, sizeof b, "%zu", n);
  if (n) ws_emit(id, WSEV_SENT, b, (size_t)k);
}
static void ws_emit_msg(uint32_t id, bool text, const char *b, size_t n) {
  if (text) {
    ws_emit(id, WSEV_TEXT, b, n);
    return;
  }
  char *e = malloc((n + 2) / 3 * 4 + 1);
  size_t k = kuaw_base64_encode((const uint8_t *)b, n, e);
  ws_emit(id, WSEV_BIN, e, k);
  free(e);
}
// 主线程交过来的东西。二进制在这里从 Base64 还原，免得占主线程
typedef struct WsItem {
  struct WsItem *next;
  uint32_t op; // 同 kuaw_ws_put
  size_t n;
  char b[];
} WsItem;
static WsItem *ws_item(uint32_t arg, const char *s, uint32_t len) {
  WsItem *it = malloc(sizeof *it + len + 1);
  it->next = NULL;
  it->op = arg;
  it->n = len;
  if (len) memcpy(it->b, s, len);
  it->b[len] = 0;
  return it;
}
static bool ws_unpack(WsItem *it, uint8_t **raw) { // false = 不是合法的 Base64（只会是业务绕过封装乱发）
  uint32_t n = 0;
  *raw = NULL;
  if ((it->op & 255u) != WS_BIN || !it->n) return true;
  if (!kuaw_base64_decode(it->b, (uint32_t)it->n, raw, &n)) return false;
  it->n = n;
  return true;
}

// ws:// 换成 http:// 之后和普通网址一样拆
static bool ws_url(const char *s, size_t n, ParsedUrl *out) {
  size_t cut = ci_prefix(s, n, "wss://") ? 3 : ci_prefix(s, n, "ws://") ? 2 : 0;
  if (!cut) return false;
  char *u = malloc(n + 4);
  size_t p = cut == 3 ? 5 : 4;
  memcpy(u, cut == 3 ? "https" : "http", p);
  memcpy(u + p, s + cut, n - cut);
  u[p + n - cut] = 0;
  bool ok = parse_url(u, out);
  free(u);
  return ok;
}
// 握手和分帧自己要用的头，业务不能改；改了连不上，报的错还看不懂
static bool ws_own_header(const char *l, size_t n) {
  static const char *const own[] = {"host:", "upgrade:", "connection:", "sec-websocket-", "content-length:", "transfer-encoding:"};
  for (size_t i = 0; i < sizeof own / sizeof own[0]; i++)
    if (ci_prefix(l, n, own[i])) return true;
  return false;
}
static bool in_list(const char *list, size_t len, const char *s, size_t n) { // 逗号分开的列表里有没有这一项
  for (const char *p = list, *end = list + len; p < end;) {
    const char *q = p;
    while (q < end && *q != ',' && *q != ' ') q++;
    if ((size_t)(q - p) == n && !memcmp(p, s, n)) return n > 0;
    p = q + 1;
  }
  return false;
}
typedef struct {
  const char *url, *protos, *hdrs, *end;
  size_t url_n, protos_n;
} WsOpen;
static WsOpen ws_open_parts(const char *s, uint32_t len) {
  const char *end = s + len, *a = memchr(s, '\n', len), *b = a ? memchr(a + 1, '\n', (size_t)(end - a - 1)) : NULL;
  WsOpen o = {.url = s, .url_n = (size_t)((a ? a : end) - s), .protos = a ? a + 1 : end, .hdrs = b ? b + 1 : end, .end = end};
  o.protos_n = a ? (size_t)((b ? b : end) - (a + 1)) : 0;
  return o;
}

#ifndef _WIN32
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

// ---------- 协议部分 ----------
enum { ST_HELLO, ST_OPEN, ST_CLOSING }; // 等握手回应 / 能收发 / 我们已经发了关闭帧
struct KuawWs {
  uint32_t id, msg_op; // msg_op：正在拼的消息是 WS_TEXT 还是 WS_BIN，0 = 没在拼
  int st;
  bool told, bye, tls; // told：发过 OPEN；bye：收到了对方的关闭帧
  uint32_t code;       // 对方的关闭码
  char accept[32], reason[128];
  char *protos, *fail; // protos：我们要过的子协议；fail：我们主动断开的原因
  HBuf in, msg, out;
  size_t in_off, out_off;
};

#ifndef __APPLE__
static int rand_fd = -1; // 一直开着：每帧都要 4 个随机字节，反复打开太慢
static void rand_open(void) { rand_fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC); }
#endif
static void ws_random(uint8_t *b, size_t n) {
#ifdef __APPLE__
  arc4random_buf(b, n);
#else
  static pthread_once_t once = PTHREAD_ONCE_INIT; // 好几条连接的线程会同时第一次用到
  pthread_once(&once, rand_open);
  int fd = rand_fd;
  for (size_t at = 0; at < n;) {
    ssize_t r = fd >= 0 ? read(fd, b + at, n - at) : -1;
    if (r > 0) at += (size_t)r;
    else { // 读不到只可能是极简容器没挂 /dev。掩码防的是中间的老代理误缓存，不是保密，退回时钟不影响连接本身
      uint64_t t = kuaw_now() * 6364136223846793005ull + at;
      b[at++] = (uint8_t)(t >> 33);
    }
  }
#endif
}
static void sha1(const uint8_t *s, size_t n, uint8_t out[20]) { // 握手校验规定用它，不是拿来保密的。n 要小于 119
  uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u}, w[80];
  uint8_t m[128] = {0};
  size_t tot = n < 56 ? 64 : 128;
  memcpy(m, s, n);
  m[n] = 0x80;
  m[tot - 2] = (uint8_t)(n * 8 >> 8);
  m[tot - 1] = (uint8_t)(n * 8);
  for (const uint8_t *p = m; p < m + tot; p += 64) {
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 80; i++) {
      uint32_t x = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
      w[i] = x << 1 | x >> 31;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
      uint32_t f = i < 20 ? ((b & c) | (~b & d)) + 0x5A827999u : i < 40 ? (b ^ c ^ d) + 0x6ED9EBA1u : i < 60 ? ((b & c) | (b & d) | (c & d)) + 0x8F1BBCDCu : (b ^ c ^ d) + 0xCA62C1D6u;
      uint32_t t = (a << 5 | a >> 27) + f + e + w[i];
      e = d, d = c, c = b << 30 | b >> 2, b = a, a = t;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
  }
  for (int i = 0; i < 20; i++) out[i] = (uint8_t)(h[i / 4] >> (24 - i % 4 * 8));
}
static bool utf8_ok(const uint8_t *s, size_t n) {
  for (size_t i = 0; i < n;) {
    uint8_t c = s[i];
    size_t k = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : 9;
    if (k > 3 || i + k >= n) return false;
    if (k > 1 && ((c == 0xE0 && s[i + 1] < 0xA0) || (c == 0xED && s[i + 1] > 0x9F) || (c == 0xF0 && s[i + 1] < 0x90) || (c == 0xF4 && s[i + 1] > 0x8F))) return false; // 多余的长编码、代理对、超出范围
    for (size_t j = 1; j <= k; j++)
      if ((s[i + j] & 0xC0) != 0x80) return false;
    i += k + 1;
  }
  return true;
}
static void out_add(KuawWs *w, const void *p, size_t n) {
  if (w->out_off == w->out.len) w->out.len = w->out_off = 0;
  hbuf_add_cap(&w->out, p, n, SIZE_MAX);
}
static void out_frame(KuawWs *w, uint8_t op, const void *body, size_t n) { // 客户端发的帧必须带掩码，不带的话服务端会直接断开
  uint8_t h[14] = {(uint8_t)(0x80 | op)};
  size_t k = 2;
  if (n < 126) h[1] = (uint8_t)(0x80 | n);
  else if (n < 65536) {
    h[1] = 0x80 | 126;
    h[2] = (uint8_t)(n >> 8);
    h[3] = (uint8_t)n;
    k = 4;
  } else {
    h[1] = 0x80 | 127;
    for (int i = 0; i < 8; i++) h[2 + i] = (uint8_t)((uint64_t)n >> (56 - i * 8));
    k = 10;
  }
  ws_random(h + k, 4);
  out_add(w, h, k + 4);
  size_t at = w->out.len;
  if (n) out_add(w, body, n);
  uint8_t *o = (uint8_t *)w->out.b + at;
  for (size_t i = 0; i < n; i++) o[i] ^= h[k + (i & 3)];
}
static void out_close(KuawWs *w, uint32_t code, const char *why, size_t n) {
  if (w->st == ST_CLOSING) return;
  uint8_t b[125];
  if (n > 123) n = 123;
  b[0] = (uint8_t)(code >> 8);
  b[1] = (uint8_t)code;
  if (n) memcpy(b + 2, why, n);
  out_frame(w, 8, b, code ? n + 2 : 0);
  w->st = ST_CLOSING;
}
/** 对方不守规矩：告诉它为什么，然后断开 */
static bool ws_fail(KuawWs *w, uint32_t code, const char *why) {
  if (!w->fail) w->fail = strdup(why);
  if (w->st != ST_HELLO) out_close(w, code, "", 0);
  return false;
}

KuawWs *kuaw_ws_new(uint32_t id, const char *open, uint32_t len) {
  WsOpen o = ws_open_parts(open, len);
  ParsedUrl u = {0};
  if (!ws_url(o.url, o.url_n, &u)) return NULL;
  KuawWs *w = calloc(1, sizeof *w);
  w->id = id;
  w->tls = u.https;
  w->protos = strndup(o.protos, o.protos_n);
  uint8_t rnd[16], dig[20];
  char key[32], mix[80];
  ws_random(rnd, sizeof rnd);
  kuaw_base64_encode(rnd, sizeof rnd, key);
  int k = snprintf(mix, sizeof mix, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
  sha1((const uint8_t *)mix, (size_t)k, dig);
  kuaw_base64_encode(dig, sizeof dig, w->accept);
#define PUT(s) out_add(w, s, strlen(s))
  PUT("GET "), PUT(u.path), PUT(" HTTP/1.1\r\nHost: "), PUT(u.host_hdr);
  PUT("\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: "), PUT(key), PUT("\r\n");
  if (w->protos[0]) PUT("Sec-WebSocket-Protocol: "), PUT(w->protos), PUT("\r\n");
  for (const char *p = o.hdrs, *nl; p < o.end; p = nl + 1) {
    nl = memchr(p, '\n', (size_t)(o.end - p));
    if (!nl) nl = o.end;
    if (nl > p && !ws_own_header(p, (size_t)(nl - p))) out_add(w, p, (size_t)(nl - p)), PUT("\r\n");
  }
  PUT("\r\n");
  free(u.path);
  return w;
}
static bool ws_hello(KuawWs *w) { // 收到了服务端的握手回应。true = 还没收全，或者已经打开
  HBuf hdr = {0};
  uint32_t status = 0;
  size_t body = 0;
  if (!scan_http_headers(w->in.b, w->in.len, &body, &status, NULL, NULL, NULL, &hdr)) {
    free(hdr.b);
    if (w->in.len >= 5 && memcmp(w->in.b, "HTTP/", 5)) return ws_fail(w, 0, "对方回的不是 HTTP，这个端口上跑的可能是别的服务");
    return w->in.len < KUAW_NET_MAX_HDR ? true : ws_fail(w, 0, "握手回应太长");
  }
  bool up = false, conn = false, acc = false, bad_proto = false;
  char proto[128] = "";
  for (char *p = hdr.b, *nl; p && *p && (nl = strchr(p, '\n')); p = nl + 1) {
    const char *v = memchr(p, ':', (size_t)(nl - p));
    if (!v) continue;
    v++;
    while (v < nl && (*v == ' ' || *v == '\t')) v++;
    size_t n = (size_t)(nl - v), l = (size_t)(nl - p);
    while (n && (v[n - 1] == ' ' || v[n - 1] == '\t')) n--;
    if (ci_prefix(p, l, "upgrade:")) up |= n == 9 && ci_prefix(v, n, "websocket");
    else if (ci_prefix(p, l, "connection:")) conn |= ci_contains_token(v, n, "upgrade");
    else if (ci_prefix(p, l, "sec-websocket-accept:")) acc = n == strlen(w->accept) && !memcmp(v, w->accept, n);
    else if (ci_prefix(p, l, "sec-websocket-protocol:")) {
      bad_proto = n >= sizeof proto || !in_list(w->protos, strlen(w->protos), v, n);
      if (!bad_proto) snprintf(proto, sizeof proto, "%.*s", (int)n, v);
    }
  }
  free(hdr.b);
  if (status != 101) {
    char why[96];
    snprintf(why, sizeof why, "服务端没有升级成 WebSocket，回的是 HTTP %u", status);
    return ws_fail(w, 0, why);
  }
  if (!up || !conn || !acc) return ws_fail(w, 0, "服务端的握手回应不对（Upgrade / Connection / Sec-WebSocket-Accept）");
  if (bad_proto) return ws_fail(w, 0, "服务端选了我们没提过的子协议");
  if (w->protos[0] && !proto[0]) return ws_fail(w, 0, "服务端没有选我们要的子协议"); // RFC 允许不选，浏览器和 Node 都当失败，跟它们一致
  w->in_off = body;
  w->st = ST_OPEN;
  w->told = true;
  ws_emit(w->id, WSEV_OPEN, proto, strlen(proto));
  return true;
}
static bool ws_control(KuawWs *w, uint8_t op, const uint8_t *p, size_t n) {
  if (op == 9) {
    if (w->st == ST_OPEN) out_frame(w, 10, p, n);
    return true;
  }
  if (op == 10) return true;
  uint32_t c = n >= 2 ? (uint32_t)p[0] << 8 | p[1] : 1005; // 1005：对方没说原因
  bool legal = c == 1005 ? !n : (c >= 1000 && c <= 1014 && c != 1004 && c != 1005 && c != 1006) || (c >= 3000 && c < 5000);
  if (!legal || (n > 2 && !utf8_ok(p + 2, n - 2))) return ws_fail(w, 1002, "对方发来的关闭帧不合规范");
  w->bye = true;
  w->code = c;
  if (n > 2) snprintf(w->reason, sizeof w->reason, "%.*s", (int)(n - 2), (const char *)p + 2);
  out_close(w, n ? c : 0, "", 0);
  return false;
}
static int ws_frame(KuawWs *w) { // 拆一帧。1 = 拆了一帧，0 = 还没收全，-1 = 该断开了
  const uint8_t *p = (const uint8_t *)w->in.b + w->in_off;
  size_t have = w->in.len - w->in_off, k = 2;
  if (have < 2) return 0;
  uint8_t op = p[0] & 15;
  bool fin = p[0] & 0x80, ctl = op & 8;
  uint64_t n = p[1] & 127;
  if (p[0] & 0x70) return ws_fail(w, 1002, "对方用了没协商过的扩展"), -1;
  if (p[1] & 0x80) return ws_fail(w, 1002, "服务端发来的帧不该带掩码"), -1;
  if ((op > 2 && op < 8) || op > 10 || (ctl && (!fin || n > 125))) return ws_fail(w, 1002, "对方发来的帧不合规范"), -1;
  if (!ctl && (op == 0) != (w->msg_op != 0)) return ws_fail(w, 1002, "消息分片的顺序不对"), -1;
  if (n >= 126) {
    size_t more = n == 126 ? 2 : 8;
    if (have < k + more) return 0;
    n = 0;
    for (size_t i = 0; i < more; i++) n = n << 8 | p[k + i];
    k += more;
  }
  if (n > KUAW_NET_MAX_BODY || w->msg.len + n > KUAW_NET_MAX_BODY) return ws_fail(w, 1009, "消息超过 32 MB"), -1;
  if (have < k + n) return 0;
  p += k;
  w->in_off += k + (size_t)n;
  if (ctl) return ws_control(w, op, p, (size_t)n) ? 1 : -1;
  if (op) w->msg_op = op == 1 ? WS_TEXT : WS_BIN;
  if (!fin || w->msg.len) hbuf_add_cap(&w->msg, p, (size_t)n, SIZE_MAX);
  if (!fin) return 1;
  bool whole = !w->msg.len, text = w->msg_op == WS_TEXT;
  const char *b = whole ? (const char *)p : w->msg.b; // 没分片的直接用收到的那块，不再抄一遍
  size_t len = whole ? (size_t)n : w->msg.len;
  if (text && !utf8_ok((const uint8_t *)b, len)) return ws_fail(w, 1007, "文本消息不是合法的 UTF-8"), -1;
  ws_emit_msg(w->id, text, b, len);
  w->msg.len = 0;
  w->msg_op = 0;
  if (w->msg.cap > (1u << 20)) { // 偶尔来一条大的，别一直占着
    free(w->msg.b);
    w->msg = (HBuf){0};
  }
  return 1;
}
bool kuaw_ws_feed(KuawWs *w, const void *b, size_t n) {
  if (w->fail || w->bye) return false;
  if (!n) return true;
  hbuf_add_cap(&w->in, b, n, SIZE_MAX);
  if (w->st == ST_HELLO && !ws_hello(w)) return false;
  int r = w->st == ST_HELLO ? 0 : 1;
  while (r > 0) r = ws_frame(w);
  if (w->in_off) {
    memmove(w->in.b, w->in.b + w->in_off, w->in.len - w->in_off);
    w->in.len -= w->in_off;
    w->in_off = 0;
  }
  if (!w->in.len && w->in.cap > (1u << 20)) {
    free(w->in.b);
    w->in = (HBuf){0};
  }
  return r >= 0;
}
void kuaw_ws_put(KuawWs *w, uint32_t op, const char *b, size_t n) {
  if (w->st != ST_OPEN) return;
  if ((op & 255u) == WS_CLOSE) out_close(w, op >> 16, b, n);
  else out_frame(w, (op & 255u) == WS_TEXT ? 1 : 2, b, n);
}
const char *kuaw_ws_out(KuawWs *w, size_t *n) {
  *n = w->out.len - w->out_off;
  return *n ? w->out.b + w->out_off : ""; // 发完大消息会把缓冲区还掉，空指针连加 0 都不行
}
void kuaw_ws_sent(KuawWs *w, size_t n) {
  w->out_off += n;
  if (w->out_off == w->out.len && w->out.cap > (1u << 20)) {
    free(w->out.b);
    w->out = (HBuf){0};
    w->out_off = 0;
  }
}
#ifdef KUAW_TEST
void kuaw_ws_test_open(KuawWs *w) {
  w->st = ST_OPEN;
  w->out.len = w->out_off = 0;
}
#endif
void kuaw_ws_end(KuawWs *w, const char *why) {
  if (w->bye && !w->fail) ws_emit_close(w->id, w->code, true, w->reason, strlen(w->reason));
  else {
    const char *m = w->fail ? w->fail : why ? why : "连接断开了";
    ws_emit_close(w->id, 1006, false, m, strlen(m));
  }
  free(w->in.b), free(w->msg.b), free(w->out.b), free(w->protos), free(w->fail);
  free(w);
}

// ---------- 网络部分 ----------
#include <errno.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>

typedef struct WsConn {
  struct WsConn *next;
  uint32_t id, open_n;
  int wake[2];           // 主线程往里写一个字节，把正在等网络的线程叫醒
  WsItem *head, **tail;
  volatile bool abort;   // 还没连上就要关：连接、加密握手途中靠它中止
  int fd;
  void *ez;              // 加密连接是 libcurl 的句柄，普通连接是 NULL
  char err[256], open[];
} WsConn;
static pthread_mutex_t ws_mu = PTHREAD_MUTEX_INITIALIZER;
static WsConn *ws_all;

static bool woken(WsConn *c, int fd, short ev, int ms) { // 等 fd 能用，或者主线程来叫。返回 fd 能不能用了
  struct pollfd p[2] = {{fd, ev, 0}, {c->wake[0], POLLIN, 0}};
  if (poll(p, 2, ms) <= 0) return false;
  if (p[1].revents) {
    char t[64];
    while (read(c->wake[0], t, sizeof t) > 0) {}
  }
  return p[0].revents != 0;
}
static const char *dial(WsConn *c, const ParsedUrl *u) { // 返回出错说明，NULL = 连上了
  char port[16];
  snprintf(port, sizeof port, "%d", u->port);
  struct addrinfo hint = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM}, *all = NULL;
  if (getaddrinfo(u->host, port, &hint, &all) || !all) return "找不到这个主机，检查网址和网络";
  for (struct addrinfo *a = all; a && c->fd < 0 && !c->abort; a = a->ai_next) {
    int fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol), e = 0;
    if (fd < 0) continue;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (connect(fd, a->ai_addr, a->ai_addrlen)) e = errno;
    if (e == EINPROGRESS) {
      uint64_t end = kuaw_now() + WS_CONNECT_MS * 1000000ull;
      bool up = false;
      while (!up && !c->abort && kuaw_now() < end) up = woken(c, fd, POLLOUT, (int)((end - kuaw_now()) / 1000000 + 1));
      socklen_t l = sizeof e;
      if (!up || getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l)) e = ETIMEDOUT;
    }
    if (e) close(fd);
    else c->fd = fd;
  }
  freeaddrinfo(all);
  return c->fd < 0 ? "连不上服务端：没人在监听，或者超时了" : NULL;
}
#ifdef __ANDROID__
static const char *dial_tls(WsConn *c, const ParsedUrl *u) {
  int p[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, p)) return "打开的连接或文件太多了";
  char *e = plat_tls_open(u->host, u->port, p[1]);
  if (e) {
    snprintf(c->err, sizeof c->err, "加密连接没建成：%s", e);
    free(e);
    close(p[0]);
    return c->err;
  }
  fcntl(p[0], F_SETFL, O_NONBLOCK);
  c->fd = p[0];
  return NULL;
}
#else
static int curl_quit(void *ud, long long a, long long b, long long d, long long e) { return ((WsConn *)ud)->abort ? 1 : 0; }
static const char *dial_tls(WsConn *c, const ParsedUrl *u) {
  const CurlApi *q = net_curl();
  if (!q || !q->easy_recv || !q->easy_send) return "这台机器没有 libcurl（libcurl.so.4），连不了 wss://";
  if (!(c->ez = q->easy_init())) return "libcurl 初始化失败";
  char url[384];
  snprintf(url, sizeof url, "https://%s/", u->host_hdr);
  q->easy_setopt(c->ez, 10002 /* URL */, url);
  q->easy_setopt(c->ez, 141 /* CONNECT_ONLY */, 1L);
  q->easy_setopt(c->ez, 84 /* HTTP_VERSION */, 2L /* 1.1 */); // 不写的话它会和服务端谈成 HTTP/2，后面的升级请求对方就看不懂了
  q->easy_setopt(c->ez, 99 /* NOSIGNAL */, 1L);
  q->easy_setopt(c->ez, 156 /* CONNECTTIMEOUT_MS */, (long)WS_CONNECT_MS);
  q->easy_setopt(c->ez, 43 /* NOPROGRESS */, 0L);
  q->easy_setopt(c->ez, 20219 /* XFERINFOFUNCTION */, curl_quit);
  q->easy_setopt(c->ez, 10057 /* XFERINFODATA */, c);
#ifdef KUAW_TEST
  const char *ca = getenv("KUAW_TEST_CA"); // 测试用自己签的证书
  if (ca) q->easy_setopt(c->ez, 10065 /* CAINFO */, ca);
#endif
  int rc = q->easy_perform(c->ez);
  if (rc) {
    snprintf(c->err, sizeof c->err, "加密连接没建成：%s", q->easy_strerror ? q->easy_strerror(rc) : "");
    return c->err;
  }
  int fd = -1;
  long old = -1;
  if (q->easy_getinfo(c->ez, 0x50002C /* ACTIVESOCKET */, &fd) || fd < 0) { // 7.45 之前没有这一项
    q->easy_getinfo(c->ez, 0x20001D /* LASTSOCKET */, &old);
    fd = (int)old;
  }
  c->fd = fd;
  return fd < 0 ? "拿不到 libcurl 的套接字" : NULL;
}
#endif
// 收发都不等。> 0 字节数；0 = 现在没有或发不动；-1 = 断了
static long net_read(WsConn *c, void *b, size_t n) {
  if (c->ez) {
    size_t got = 0;
    int rc = net_curl()->easy_recv(c->ez, b, n, &got);
    return rc == 81 /* AGAIN */ ? 0 : rc || !got ? -1 : (long)got;
  }
  ssize_t r = recv(c->fd, b, n, 0);
  return r > 0 ? (long)r : r < 0 && (errno == EAGAIN || errno == EINTR) ? 0 : -1;
}
static long net_write(WsConn *c, const void *b, size_t n) {
  if (c->ez) {
    size_t put = 0;
    int rc = net_curl()->easy_send(c->ez, b, n, &put);
    return rc == 81 ? 0 : rc ? -1 : (long)put;
  }
#ifdef MSG_NOSIGNAL
  ssize_t r = send(c->fd, b, n, MSG_NOSIGNAL);
#else
  ssize_t r = send(c->fd, b, n, 0);
#endif
  return r >= 0 ? (long)r : errno == EAGAIN || errno == EINTR ? 0 : -1;
}
static bool flush_out(WsConn *c, KuawWs *w) { // false = 断了。发不动时留着，下一轮再发
  size_t n;
  for (const char *p = kuaw_ws_out(w, &n); n; p = kuaw_ws_out(w, &n)) {
    long k = net_write(c, p, n);
    if (k < 0) return false;
    if (!k) return true;
    kuaw_ws_sent(w, (size_t)k);
  }
  return true;
}
static void run(WsConn *c, KuawWs *w, const char **why) {
  int one = 1;
  setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one); // 小消息不等着凑整包
  setsockopt(c->fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
#ifdef SO_NOSIGPIPE
  setsockopt(c->fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
  uint64_t end = kuaw_now() + WS_CONNECT_MS * 1000000ull; // 握手和关闭都有时限，平时没有
  size_t owed = 0, left;  // owed：放进 out 但还没报告发完的消息字节
  char *buf = malloc(65536);
  for (bool alive = true; alive;) {
    pthread_mutex_lock(&ws_mu);
    WsItem *it = w->st == ST_HELLO ? NULL : c->head;
    if (it) c->head = NULL, c->tail = &c->head;
    pthread_mutex_unlock(&ws_mu);
    for (WsItem *nx; it; it = nx) {
      nx = it->next;
      uint8_t *raw;
      if (w->st == ST_OPEN && ws_unpack(it, &raw)) {
        kuaw_ws_put(w, it->op, raw ? (char *)raw : it->b, it->n);
        if ((it->op & 255u) == WS_CLOSE) end = kuaw_now() + WS_CLOSE_WAIT_MS * 1000000ull;
        else owed += it->n;
        free(raw);
      }
      free(it);
    }
    if (c->abort && w->st == ST_HELLO) break;
    if (!flush_out(c, w)) break;
    kuaw_ws_out(w, &left);
    if (!left) ws_emit_sent(c->id, owed), owed = 0;
    bool idle = false;
    for (int i = 0; i < 16 && alive && !idle; i++) { // 一次最多收 1 MB 就回头看看有没有要发的，对方一直灌也不会把我们的消息饿死
      long k = net_read(c, buf, 65536);
      if (k > 0) alive = kuaw_ws_feed(w, buf, (size_t)k);
      else if (!k) idle = true;
      else goto out; // 对方没打招呼就断了
    }
    if (!alive) { // 道别也要发出去，但不为它多等
      for (int i = 0; i < 20 && flush_out(c, w) && (kuaw_ws_out(w, &left), left); i++) woken(c, c->fd, POLLOUT, 50);
      break;
    }
    if (!idle) continue;
    uint64_t now = kuaw_now();
    if (w->st != ST_OPEN && now >= end) {
      *why = w->st == ST_HELLO ? "服务端一直没有回应握手" : "对方没有回应关闭";
      break;
    }
    kuaw_ws_out(w, &left);
    woken(c, c->fd, (short)(POLLIN | (left ? POLLOUT : 0)), w->st == ST_OPEN ? -1 : (int)((end - now) / 1000000 + 1));
  }
out:
  free(buf);
}
static void *ws_main(void *arg) {
  WsConn *c = arg;
  KuawWs *w = kuaw_ws_new(c->id, c->open, c->open_n);
  if (!w) {
    const char *m = "网址不对，要以 ws:// 或 wss:// 开头";
    ws_emit_close(c->id, 1006, false, m, strlen(m));
  } else {
    ParsedUrl u = {0};
    WsOpen o = ws_open_parts(c->open, c->open_n);
    ws_url(o.url, o.url_n, &u);
    const char *why = u.https ? dial_tls(c, &u) : dial(c, &u);
    free(u.path);
    if (!why) run(c, w, &why);
    kuaw_ws_end(w, c->abort && w->st == ST_HELLO ? "还没连上就关了" : why);
  }
  pthread_mutex_lock(&ws_mu); // 先从名单上摘掉，之后主线程就找不到它了，再拆才安全
  for (WsConn **p = &ws_all; *p; p = &(*p)->next)
    if (*p == c) {
      *p = c->next;
      break;
    }
  pthread_mutex_unlock(&ws_mu);
  for (WsItem *it = c->head, *nx; it; it = nx) nx = it->next, free(it);
  if (c->ez) net_curl()->easy_cleanup(c->ez); // 套接字归它关
  else if (c->fd >= 0) close(c->fd);
  close(c->wake[0]), close(c->wake[1]);
  free(c);
  return NULL;
}
void kuaw_ws_cmd(uint32_t id, uint32_t arg, const char *s, uint32_t len) {
  if ((arg & 255u) == WS_OPEN) {
    WsConn *c = calloc(1, sizeof *c + len + 1);
    c->id = id;
    c->open_n = len;
    if (len) memcpy(c->open, s, len);
    c->tail = &c->head;
    c->fd = -1;
    pthread_t t;
    bool ok = !pipe(c->wake);
    if (ok)
      for (int i = 0; i < 2; i++) fcntl(c->wake[i], F_SETFL, O_NONBLOCK), fcntl(c->wake[i], F_SETFD, FD_CLOEXEC);
    pthread_mutex_lock(&ws_mu);
    c->next = ws_all;
    ws_all = c;
    if (ok && pthread_create(&t, NULL, ws_main, c)) {
      close(c->wake[0]), close(c->wake[1]);
      ok = false;
    }
    if (ok) pthread_detach(t);
    else ws_all = c->next;
    pthread_mutex_unlock(&ws_mu);
    if (!ok) {
      free(c);
      const char *m = "开不了网络线程，打开的连接或文件太多了";
      ws_emit_close(id, 1006, false, m, strlen(m));
    }
    return;
  }
  WsItem *it = ws_item(arg, s, len);
  pthread_mutex_lock(&ws_mu);
  WsConn *c = ws_all;
  while (c && c->id != id) c = c->next;
  if (c) {
    *c->tail = it;
    c->tail = &it->next;
    if ((arg & 255u) == WS_CLOSE) c->abort = true; // 只在还没连上时起作用
    if (write(c->wake[1], "", 1) < 0) {} // 管道满了说明它早晚会醒
  }
  pthread_mutex_unlock(&ws_mu);
  if (!c) free(it); // 刚好断开了
}

#else // ---------- Windows：连帧都交给系统的 WinHTTP ----------
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <process.h>
typedef LPVOID HNET;
static struct {
  HNET(WINAPI *Open)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
  BOOL(WINAPI *SetTimeouts)(HNET, int, int, int, int);
  HNET(WINAPI *Connect)(HNET, LPCWSTR, WORD, DWORD);
  HNET(WINAPI *OpenRequest)(HNET, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD);
  BOOL(WINAPI *AddRequestHeaders)(HNET, LPCWSTR, DWORD, DWORD);
  BOOL(WINAPI *SetOption)(HNET, DWORD, LPVOID, DWORD);
  BOOL(WINAPI *SendRequest)(HNET, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
  BOOL(WINAPI *ReceiveResponse)(HNET, LPVOID);
  BOOL(WINAPI *QueryHeaders)(HNET, DWORD, LPCWSTR, LPVOID, LPDWORD, LPDWORD);
  BOOL(WINAPI *CloseHandle)(HNET);
  HNET(WINAPI *Upgrade)(HNET, DWORD_PTR);
  DWORD(WINAPI *Send)(HNET, DWORD, PVOID, DWORD);
  DWORD(WINAPI *Receive)(HNET, PVOID, DWORD, DWORD *, DWORD *);
  DWORD(WINAPI *Shutdown)(HNET, USHORT, PVOID, DWORD);
  DWORD(WINAPI *CloseStatus)(HNET, USHORT *, PVOID, DWORD, DWORD *);
} H;
static bool load_winhttp(void) {
  static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
  static bool ok;
  BOOL first = FALSE;
  InitOnceBeginInitialize(&once, 0, &first, NULL);
  if (first) {
    HMODULE m = LoadLibraryExW(L"winhttp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static const char *const names[] = {"WinHttpOpen", "WinHttpSetTimeouts", "WinHttpConnect", "WinHttpOpenRequest", "WinHttpAddRequestHeaders", "WinHttpSetOption", "WinHttpSendRequest", "WinHttpReceiveResponse",
                                        "WinHttpQueryHeaders", "WinHttpCloseHandle", "WinHttpWebSocketCompleteUpgrade", "WinHttpWebSocketSend", "WinHttpWebSocketReceive", "WinHttpWebSocketShutdown", "WinHttpWebSocketQueryCloseStatus"};
    _Static_assert(sizeof H == sizeof names, "两张表要一一对应");
    FARPROC *f = (FARPROC *)(void *)&H;
    ok = m != NULL;
    for (size_t i = 0; ok && i < sizeof names / sizeof names[0]; i++) ok = (f[i] = GetProcAddress(m, names[i])) != NULL;
    InitOnceComplete(&once, 0, NULL);
  }
  return ok;
}
typedef struct WsConn {
  struct WsConn *next;
  uint32_t id, open_n;
  HNET req, ws;      // 还没连上是 req，连上之后是 ws
  HANDLE wake, done; // wake：队列里有东西了；done：收的线程收完了
  WsItem *head, **tail;
  bool abort;
  char err[256], open[];
} WsConn;
static SRWLOCK ws_mu = SRWLOCK_INIT;
static WsConn *ws_all;

static HNET take(HNET *h) { // 句柄只能关一次：谁先拿到谁关
  AcquireSRWLockExclusive(&ws_mu);
  HNET r = *h;
  *h = NULL;
  ReleaseSRWLockExclusive(&ws_mu);
  return r;
}
static unsigned __stdcall ws_writer(void *arg) { // 发送单独一个线程：系统允许一收一发同时进行，但各自都会等
  WsConn *c = arg;
  HANDLE any[2] = {c->done, c->wake};
  for (bool open = true; open && WaitForMultipleObjects(2, any, FALSE, INFINITE) == WAIT_OBJECT_0 + 1;) {
    AcquireSRWLockExclusive(&ws_mu);
    WsItem *it = c->head;
    c->head = NULL;
    c->tail = &c->head;
    ReleaseSRWLockExclusive(&ws_mu);
    for (WsItem *nx; it; it = nx) {
      nx = it->next;
      uint8_t *raw = NULL;
      uint32_t op = it->op & 255u;
      if (open && op == WS_CLOSE) {
        open = false;
        DWORD n = it->n > 123 ? 123 : (DWORD)it->n;
        H.Shutdown(c->ws, (USHORT)(it->op >> 16 ? it->op >> 16 : 1005), n ? it->b : NULL, n); // 1005：不带关闭码
      } else if (open && ws_unpack(it, &raw)) {
        if (H.Send(c->ws, op == WS_TEXT ? 2 : 0, it->n ? raw ? (void *)raw : it->b : NULL, (DWORD)it->n)) open = false; // 空消息的指针也得是空的，不然它报参数错误
        else ws_emit_sent(c->id, it->n);
        free(raw);
      }
      free(it);
    }
  }
  if (WaitForSingleObject(c->done, WS_CLOSE_WAIT_MS) == WAIT_TIMEOUT) { // 对方一直不应：掐断，收的那边会立刻返回
    HNET h = take(&c->ws);
    if (h) H.CloseHandle(h);
  }
  return 0;
}
static bool receive(WsConn *c, uint32_t *code, char *reason, size_t cap, const char **why) { // 一直收到断开。true = 正常道别
  HBuf msg = {0};
  char *buf = malloc(65536);
  bool bye = false;
  for (;;) {
    DWORD got = 0, type = 0;
    if (H.Receive(c->ws, buf, 65536, &got, &type)) break;
    if (type == 4) { // 对方要关
      USHORT st = 1005;
      DWORD n = 0;
      H.CloseStatus(c->ws, &st, reason, (DWORD)cap - 1, &n);
      reason[n < cap ? n : cap - 1] = 0;
      *code = st;
      bye = true;
      break;
    }
    if (!hbuf_add_cap(&msg, buf, got, KUAW_NET_MAX_BODY + 1u)) {
      *why = "消息超过 32 MB";
      H.Shutdown(c->ws, 1009, NULL, 0);
      break;
    }
    if (type == 0 || type == 2) { // 1 和 3 是还没完
      ws_emit_msg(c->id, type == 2, msg.b ? msg.b : "", msg.len);
      msg.len = 0;
      if (msg.cap > (1u << 20)) free(msg.b), msg = (HBuf){0};
    }
  }
  free(msg.b);
  free(buf);
  return bye;
}
static const char *upgrade(WsConn *c, const WsOpen *o, HNET req, char *proto, size_t cap, HNET *ws) { // 服务端回话了：核对，再换成 WebSocket 句柄。返回出错说明
  DWORD st = 0, n = sizeof st;
  H.QueryHeaders(req, 19u | 0x20000000u, NULL, &st, &n, NULL);
  if (st != 101) {
    snprintf(c->err, sizeof c->err, "服务端没有升级成 WebSocket，回的是 HTTP %lu", (unsigned long)st);
    return c->err;
  }
  wchar_t wp[128] = {0};
  n = sizeof wp - sizeof wp[0];
  if (H.QueryHeaders(req, 65535 /* 按名字查 */, L"Sec-WebSocket-Protocol", wp, &n, NULL)) WideCharToMultiByte(CP_UTF8, 0, wp, -1, proto, (int)cap - 1, NULL, NULL);
  if (proto[0] && !in_list(o->protos, o->protos_n, proto, strlen(proto))) return "服务端选了我们没提过的子协议"; // 系统不查这个
  if (o->protos_n && !proto[0]) return "服务端没有选我们要的子协议";
  DWORD forever = 0xffffffffu; // 默认 30 秒没消息就当超时断开，长连接不能这样
  H.SetOption(req, 6 /* RECEIVE_TIMEOUT */, &forever, sizeof forever);
  *ws = H.Upgrade(req, 0);
  if (!*ws) return "升级成 WebSocket 时出错";
  H.SetOption(*ws, 6, &forever, sizeof forever);
  return NULL;
}
static const char *dial(WsConn *c, HNET *sess, HNET *conn) { // 返回出错说明，NULL = 连上了
  WsOpen o = ws_open_parts(c->open, c->open_n);
  ParsedUrl u = {0};
  if (!ws_url(o.url, o.url_n, &u)) return "网址不对，要以 ws:// 或 wss:// 开头";
  if (!load_winhttp()) {
    free(u.path);
    return "系统的 WinHTTP 不支持 WebSocket（要 Windows 8 以上）";
  }
  *sess = H.Open(L"kuaw/1.1", 4 /* 跟着系统代理走 */, NULL, NULL, 0);
  if (*sess) H.SetTimeouts(*sess, WS_CONNECT_MS, WS_CONNECT_MS, WS_CONNECT_MS, WS_CONNECT_MS);
  wchar_t *host = net_wide(u.host, -1), *path = net_wide(u.path, -1);
  *conn = *sess ? H.Connect(*sess, host, (WORD)u.port, 0) : NULL;
  HNET req = *conn ? H.OpenRequest(*conn, L"GET", path, NULL, NULL, NULL, u.https ? 0x00800000u : 0u) : NULL;
  free(host), free(path), free(u.path);
  if (!req) return "连不上服务端";
  H.SetOption(req, 114 /* UPGRADE_TO_WEB_SOCKET */, NULL, 0);
  bool took = true;
  if (o.protos_n) {
    HBuf l = {0};
    hbuf_add(&l, "Sec-WebSocket-Protocol: ", 24), hbuf_add(&l, o.protos, o.protos_n);
    took = net_win_header((NetAddHeaders)(void *)H.AddRequestHeaders, req, l.b, l.len);
    if (!took) snprintf(c->err, sizeof c->err, "系统不接受这组子协议");
    free(l.b);
  }
  for (const char *p = o.hdrs, *nl; took && p < o.end; p = nl + 1) {
    nl = memchr(p, '\n', (size_t)(o.end - p));
    if (!nl) nl = o.end;
    if (nl == p || ws_own_header(p, (size_t)(nl - p))) continue;
    took = net_win_header((NetAddHeaders)(void *)H.AddRequestHeaders, req, p, (size_t)(nl - p));
    if (!took) snprintf(c->err, sizeof c->err, "系统不接受这个请求头：%.*s", (int)strcspn(p, ":\n"), p);
  }
  if (!took) {
    H.CloseHandle(req);
    return c->err;
  }
  AcquireSRWLockExclusive(&ws_mu);
  bool quit = c->abort;
  if (!quit) c->req = req;
  ReleaseSRWLockExclusive(&ws_mu);
  if (quit) {
    H.CloseHandle(req);
    return "还没连上就关了";
  }
  bool ok = H.SendRequest(req, NULL, 0, NULL, 0, 0, 0) && H.ReceiveResponse(req, NULL);
  DWORD e = ok ? 0 : GetLastError();
  if (!take(&c->req)) return "还没连上就关了"; // 主线程已经把它关了。关掉的编号可能马上被别的连接用上，再碰就碰到别人的
  HNET ws = NULL;
  char proto[384] = {0};
  const char *why = c->err;
  if (ok) why = upgrade(c, &o, req, proto, sizeof proto, &ws);
  else snprintf(c->err, sizeof c->err, e == 12175 ? "加密连接没建成：证书不对（%lu）" : e == 12002 ? "连接超时（%lu）" : "连不上服务端（WinHTTP 错误 %lu）", (unsigned long)e);
  H.CloseHandle(req);
  if (why) return why;
  AcquireSRWLockExclusive(&ws_mu);
  quit = c->abort;
  if (!quit) c->ws = ws;
  ReleaseSRWLockExclusive(&ws_mu);
  if (quit) {
    H.CloseHandle(ws);
    return "还没连上就关了";
  }
  ws_emit(c->id, WSEV_OPEN, proto, strlen(proto));
  return NULL;
}
static unsigned __stdcall ws_main(void *arg) {
  WsConn *c = arg;
  HNET sess = NULL, conn = NULL, h;
  const char *why = dial(c, &sess, &conn);
  uint32_t code = 1006;
  char reason[128] = {0};
  bool bye = false;
  if (!why) {
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, ws_writer, c, 0, NULL);
    bye = t && receive(c, &code, reason, sizeof reason, &why);
    if (bye) H.Shutdown(c->ws, (USHORT)code, NULL, 0); // 回应对方的道别。我们先说的话系统会忽略这一次
    SetEvent(c->done);
    if (t) WaitForSingleObject(t, INFINITE), CloseHandle(t); // 发的线程退出之后才能关句柄
  }
  if (bye) ws_emit_close(c->id, code, true, reason, strlen(reason));
  else {
    if (!why) why = "连接断开了";
    ws_emit_close(c->id, 1006, false, why, strlen(why));
  }
  AcquireSRWLockExclusive(&ws_mu);
  for (WsConn **p = &ws_all; *p; p = &(*p)->next)
    if (*p == c) {
      *p = c->next;
      break;
    }
  ReleaseSRWLockExclusive(&ws_mu);
  if ((h = take(&c->ws))) H.CloseHandle(h);
  if (conn) H.CloseHandle(conn);
  if (sess) H.CloseHandle(sess);
  for (WsItem *it = c->head, *nx; it; it = nx) nx = it->next, free(it);
  CloseHandle(c->wake), CloseHandle(c->done);
  free(c);
  return 0;
}
void kuaw_ws_cmd(uint32_t id, uint32_t arg, const char *s, uint32_t len) {
  if ((arg & 255u) == WS_OPEN) {
    WsConn *c = calloc(1, sizeof *c + len + 1);
    c->id = id;
    c->open_n = len;
    if (len) memcpy(c->open, s, len);
    c->tail = &c->head;
    c->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    c->done = CreateEventW(NULL, TRUE, FALSE, NULL);
    AcquireSRWLockExclusive(&ws_mu);
    c->next = ws_all;
    ws_all = c;
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, ws_main, c, 0, NULL);
    if (!t) ws_all = c->next;
    ReleaseSRWLockExclusive(&ws_mu);
    if (t) {
      CloseHandle(t);
      return;
    }
    CloseHandle(c->wake), CloseHandle(c->done);
    free(c);
    const char *m = "开不了网络线程";
    ws_emit_close(id, 1006, false, m, strlen(m));
    return;
  }
  WsItem *it = ws_item(arg, s, len);
  HNET cut = NULL;
  AcquireSRWLockExclusive(&ws_mu);
  WsConn *c = ws_all;
  while (c && c->id != id) c = c->next;
  if (c) {
    *c->tail = it;
    c->tail = &it->next;
    if ((arg & 255u) == WS_CLOSE && !c->ws) { // 还在连：关掉请求句柄，等着的那一步会立刻返回
      c->abort = true;
      cut = c->req;
      c->req = NULL;
    }
    SetEvent(c->wake);
  }
  ReleaseSRWLockExclusive(&ws_mu);
  if (cut) H.CloseHandle(cut);
  if (!c) free(it);
}
#endif
#endif
