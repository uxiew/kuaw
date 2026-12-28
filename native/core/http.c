// 跨平台零外部依赖异步与流式 HTTP/HTTPS 传输层（native/core/http.c）：
// - 同时提供整包缓冲（CMD_HTTP -> EV_REPLY）与实时分块流式传输（CMD_HTTP_STREAM -> EV_HTTP_STREAM，驱动 ReadableStream / SSE / NDJSON）；
// - 流式响应体块经纯 7-bit ASCII Base64 封装推送，彻底杜绝跨 TCP 分片的半截多字节 UTF-8 被 JS 字符串桥损坏为 U+FFFD，并无损保真任意二进制字节流；
// - 内置线程安全活跃连接注册表（kuaw_http_abort）：AbortController.abort() 触发 CMD_HTTP_ABORT 时立即 shutdown 套接字 / 关闭 WinHTTP 句柄 / 中止 libcurl；
// - Windows 端按需加载系统 winhttp.dll（WinHttpQueryDataAvailable 零凑包延迟），macOS/Linux HTTPS 按需 dlopen 系统 libcurl，明文 HTTP 走纯 C11 POSIX 套接字 + RFC 9112 增量 chunked 状态机。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "net.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KUAW_HTTP_MAX_BODY KUAW_NET_MAX_BODY
#define KUAW_HTTP_MAX_HDR  KUAW_NET_MAX_HDR
#define KUAW_HTTP_SLOTS    64
#define KUAW_PREABORT_CAP  32

bool hbuf_add_cap(HBuf *h, const void *p, size_t n, size_t limit) {
  if (!n) return true;
  if (h->len + n + 1 > limit) return false;
  if (h->len + n + 1 > h->cap) {
    size_t c = h->cap ? h->cap * 2 : 1024;
    while (c < h->len + n + 1) c *= 2;
    char *nb = realloc(h->b, c);
    if (!nb) return false;
    h->b = nb;
    h->cap = c;
  }
  memcpy(h->b + h->len, p, n);
  h->len += n;
  h->b[h->len] = 0;
  return true;
}

bool hbuf_add(HBuf *h, const void *p, size_t n) {
  return hbuf_add_cap(h, p, n, KUAW_HTTP_MAX_BODY);
}

bool ci_prefix(const char *s, size_t slen, const char *pfx) {
  size_t pl = strlen(pfx);
  if (slen < pl) return false;
  for (size_t i = 0; i < pl; i++)
    if (tolower((uint8_t)s[i]) != tolower((uint8_t)pfx[i])) return false;
  return true;
}

bool ci_contains_token(const char *s, size_t slen, const char *tok) {
  size_t tl = strlen(tok);
  if (slen < tl) return false;
  for (size_t i = 0; i + tl <= slen; i++)
    if (ci_prefix(s + i, slen - i, tok)) return true;
  return false;
}

// ---------- RFC 4648 Base64 编码（无损跨事件管道传输任意二进制块与被 TCP 切断的多字节 UTF-8）----------
size_t kuaw_base64_encode(const uint8_t *src, size_t len, char *dst) {
  static const char T[65] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t o = 0, i = 0;
  for (; i + 3 <= len; i += 3) {
    uint32_t v = ((uint32_t)src[i] << 16) | ((uint32_t)src[i + 1] << 8) | (uint32_t)src[i + 2];
    dst[o++] = T[(v >> 18) & 63u];
    dst[o++] = T[(v >> 12) & 63u];
    dst[o++] = T[(v >> 6) & 63u];
    dst[o++] = T[v & 63u];
  }
  if (i < len) {
    bool has2 = (i + 1 < len);
    uint32_t v = ((uint32_t)src[i] << 16) | (has2 ? ((uint32_t)src[i + 1] << 8) : 0u);
    dst[o++] = T[(v >> 18) & 63u];
    dst[o++] = T[(v >> 12) & 63u];
    dst[o++] = has2 ? T[(v >> 6) & 63u] : '=';
    dst[o++] = '=';
  }
  dst[o] = 0;
  return o;
}

// ---------- RFC 9112 增量流式 chunked 状态机（1 字节粒度任意切分亦零等待输出）----------
enum {
  CH_HEX = 0,
  CH_EXT,
  CH_HEX_LF,
  CH_DATA,
  CH_DATA_CR,
  CH_DATA_LF,
  CH_TRAILER_START,
  CH_TRAILER_LINE,
  CH_FINAL_LF,
  CH_DONE,
  CH_ERR
};

void kuaw_http_chunk_init(KuawChunkDecoder *d) {
  memset(d, 0, sizeof *d);
  d->state = CH_HEX;
}

bool kuaw_http_chunk_done(const KuawChunkDecoder *d) {
  return d && d->state == CH_DONE;
}

bool kuaw_http_chunk_feed(KuawChunkDecoder *d, const char *src, size_t len, KuawChunkCb cb, void *ud) {
  if (!d || d->state == CH_ERR) return false;
  size_t p = 0;
  while (p < len) {
    if (d->state == CH_DONE) break;
    if (d->state == CH_DATA) {
      size_t avail = len - p;
      size_t take = avail < d->chunk_rem ? avail : d->chunk_rem;
      if (d->total_out + take > KUAW_HTTP_MAX_BODY) {
        d->state = CH_ERR;
        return false;
      }
      if (take > 0 && cb) cb(src + p, take, ud);
      p += take;
      d->chunk_rem -= take;
      d->total_out += take;
      if (d->chunk_rem == 0) d->state = CH_DATA_CR;
      continue;
    }
    uint8_t c = (uint8_t)src[p++];
    switch (d->state) {
    case CH_HEX:
      if (isxdigit(c)) {
        if (d->hex_digits >= 12) { d->state = CH_ERR; return false; }
        uint32_t v = c <= '9' ? (uint32_t)(c - '0') : (uint32_t)(tolower(c) - 'a' + 10);
        d->chunk_rem = (d->chunk_rem << 4) | v;
        d->hex_digits++;
        if (d->chunk_rem > KUAW_HTTP_MAX_BODY) { d->state = CH_ERR; return false; }
      } else if ((c == ';' || c == ' ' || c == '\t') && d->hex_digits > 0) {
        d->state = CH_EXT;
      } else if (c == '\r' && d->hex_digits > 0) {
        d->state = CH_HEX_LF;
      } else if (c == '\n' && d->hex_digits > 0) {
        d->state = d->chunk_rem ? CH_DATA : CH_TRAILER_START;
      } else {
        d->state = CH_ERR;
        return false;
      }
      break;
    case CH_EXT:
      if (c == '\r') d->state = CH_HEX_LF;
      else if (c == '\n') d->state = d->chunk_rem ? CH_DATA : CH_TRAILER_START;
      break;
    case CH_HEX_LF:
      if (c != '\n') { d->state = CH_ERR; return false; }
      d->state = d->chunk_rem ? CH_DATA : CH_TRAILER_START;
      break;
    case CH_DATA_CR:
      if (c == '\r') d->state = CH_DATA_LF;
      else if (c == '\n') { d->hex_digits = 0; d->chunk_rem = 0; d->state = CH_HEX; }
      else { d->state = CH_ERR; return false; }
      break;
    case CH_DATA_LF:
      if (c != '\n') { d->state = CH_ERR; return false; }
      d->hex_digits = 0;
      d->chunk_rem = 0;
      d->state = CH_HEX;
      break;
    case CH_TRAILER_START:
      if (c == '\r') d->state = CH_FINAL_LF;
      else if (c == '\n') d->state = CH_DONE;
      else d->state = CH_TRAILER_LINE;
      break;
    case CH_TRAILER_LINE:
      if (c == '\n') d->state = CH_TRAILER_START;
      break;
    case CH_FINAL_LF:
      if (c != '\n') { d->state = CH_ERR; return false; }
      d->state = CH_DONE;
      break;
    default:
      d->state = CH_ERR;
      return false;
    }
  }
  return d->state != CH_ERR;
}

typedef struct {
  HBuf buf;
  bool ok;
} BatchChunkCtx;

static void on_batch_chunk(const char *data, size_t len, void *ud) {
  BatchChunkCtx *c = (BatchChunkCtx *)ud;
  if (c->ok && !hbuf_add(&c->buf, data, len)) c->ok = false;
}

bool kuaw_http_decode_chunked(const char *src, size_t len, char **out, size_t *out_len) {
  KuawChunkDecoder dec;
  kuaw_http_chunk_init(&dec);
  BatchChunkCtx ctx = {{0}, true};
  if (!kuaw_http_chunk_feed(&dec, src, len, on_batch_chunk, &ctx) || !ctx.ok || !kuaw_http_chunk_done(&dec)) {
    free(ctx.buf.b);
    return false;
  }
  if (!ctx.buf.b) {
    ctx.buf.b = malloc(1);
    ctx.buf.b[0] = 0;
  }
  *out = ctx.buf.b;
  *out_len = ctx.buf.len;
  return true;
}

bool scan_http_headers(const char *raw, size_t raw_len, size_t *body_off_out, uint32_t *status_out,
                              bool *chunked_out, bool *has_cl_out, size_t *cl_out, HBuf *out_hdr) {
  size_t h_end = 0, body_off = 0;
  for (size_t i = 0; i + 1 < raw_len; i++) {
    if (i + 3 < raw_len && raw[i] == '\r' && raw[i + 1] == '\n' && raw[i + 2] == '\r' && raw[i + 3] == '\n') {
      h_end = i;
      body_off = i + 4;
      break;
    }
    if (raw[i] == '\n' && raw[i + 1] == '\n') {
      h_end = i;
      body_off = i + 2;
      break;
    }
  }
  if (!body_off) return false;
  if (raw_len < 12 || memcmp(raw, "HTTP/", 5) != 0) return false;

  int status = 0;
  const char *sp = memchr(raw, ' ', h_end);
  if (sp) status = atoi(sp + 1);
  if (status <= 0) status = 200;

  bool is_chunked = false, has_cl = false;
  size_t cl_val = 0;
  const char *first_nl = memchr(raw, '\n', h_end);
  const char *hp = first_nl ? first_nl + 1 : raw + h_end;
  const char *hend_ptr = raw + h_end;
  while (hp < hend_ptr) {
    const char *nl = memchr(hp, '\n', (size_t)(hend_ptr - hp));
    const char *le = nl ? nl : hend_ptr;
    size_t ll = (size_t)(le - hp);
    if (ll && hp[ll - 1] == '\r') ll--;
    if (ll > 0) {
      if (ci_prefix(hp, ll, "transfer-encoding:") && ci_contains_token(hp + 18, ll - 18, "chunked")) {
        is_chunked = true;
      } else if (ci_prefix(hp, ll, "content-length:")) {
        const char *vp = hp + 15;
        while (vp < hp + ll && (*vp == ' ' || *vp == '\t')) vp++;
        if (vp < hp + ll && isdigit((uint8_t)*vp)) {
          has_cl = true;
          cl_val = (size_t)strtoull(vp, NULL, 10);
        }
      }
      if (!hbuf_add_cap(out_hdr, hp, ll, KUAW_HTTP_MAX_HDR) || !hbuf_add_cap(out_hdr, "\n", 1, KUAW_HTTP_MAX_HDR)) {
        return false;
      }
    }
    hp = nl ? nl + 1 : hend_ptr;
  }
  *body_off_out = body_off;
  *status_out = (uint32_t)status;
  if (chunked_out) *chunked_out = is_chunked;
  if (has_cl_out) *has_cl_out = has_cl;
  if (cl_out) *cl_out = cl_val;
  return true;
}

bool kuaw_http_parse_wire(const char *raw, size_t raw_len, uint32_t *status_out, char **env_out, size_t *env_len_out) {
  if (!raw || raw_len < 12) return false;
  size_t body_off = 0;
  uint32_t status = 0;
  bool is_chunked = false;
  HBuf out_hdr = {0};
  if (!scan_http_headers(raw, raw_len, &body_off, &status, &is_chunked, NULL, NULL, &out_hdr)) {
    free(out_hdr.b);
    return false;
  }
  if (!hbuf_add(&out_hdr, "\n", 1)) { free(out_hdr.b); return false; }

  const char *bptr = raw + body_off;
  size_t blen = raw_len - body_off;
  if (is_chunked) {
    char *decoded = NULL;
    size_t dec_len = 0;
    if (!kuaw_http_decode_chunked(bptr, blen, &decoded, &dec_len)) { free(out_hdr.b); return false; }
    bool ok = hbuf_add(&out_hdr, decoded, dec_len);
    free(decoded);
    if (!ok) { free(out_hdr.b); return false; }
  } else if (blen > 0 && !hbuf_add(&out_hdr, bptr, blen)) {
    free(out_hdr.b);
    return false;
  }
  *status_out = status;
  *env_out = out_hdr.b ? out_hdr.b : strdup("\n");
  *env_len_out = out_hdr.len;
  return true;
}

bool parse_url(const char *u, ParsedUrl *out) {
  memset(out, 0, sizeof *out);
  size_t off = 0;
  if (ci_prefix(u, strlen(u), "https:") && u[6] == '/' && u[7] == '/') {
    out->https = true;
    out->port = 443;
    off = 8;
  } else if (ci_prefix(u, strlen(u), "http:") && u[5] == '/' && u[6] == '/') {
    out->https = false;
    out->port = 80;
    off = 7;
  } else {
    return false;
  }
  const char *p = u + off;
  const char *slash = strpbrk(p, "/?#");
  const char *authority_end = slash ? slash : p + strlen(p);
  if (authority_end <= p) return false;

  const char *host_start = p, *host_end = authority_end;
  if (*p == '[') {
    const char *rb = memchr(p, ']', (size_t)(authority_end - p));
    if (!rb) return false;
    host_start = p + 1;
    host_end = rb;
    if (rb + 1 < authority_end) {
      if (rb[1] != ':') return false;
      out->port = atoi(rb + 2);
    }
  } else {
    const char *colon = memchr(p, ':', (size_t)(authority_end - p));
    if (colon) {
      host_end = colon;
      out->port = atoi(colon + 1);
    }
  }
  size_t hlen = (size_t)(host_end - host_start);
  if (!hlen || hlen >= sizeof out->host || out->port <= 0 || out->port > 65535) return false;
  memcpy(out->host, host_start, hlen);
  out->host[hlen] = 0;

  bool def_port = (out->https && out->port == 443) || (!out->https && out->port == 80);
  if (memchr(out->host, ':', hlen)) {
    if (def_port) snprintf(out->host_hdr, sizeof out->host_hdr, "[%s]", out->host);
    else snprintf(out->host_hdr, sizeof out->host_hdr, "[%s]:%d", out->host, out->port);
  } else {
    if (def_port) snprintf(out->host_hdr, sizeof out->host_hdr, "%s", out->host);
    else snprintf(out->host_hdr, sizeof out->host_hdr, "%s:%d", out->host, out->port);
  }

  if (!slash) out->path = strdup("/");
  else if (*slash == '/') out->path = strdup(slash);
  else {
    size_t sl = strlen(slash);
    out->path = malloc(sl + 2);
    out->path[0] = '/';
    memcpy(out->path + 1, slash, sl + 1);
  }
  return out->path != NULL;
}

typedef struct {
  uint32_t req_id, timeout_ms, len;
  bool stream;
  char raw[];
} HttpJob;

static void emit_err_ex(uint32_t req_id, bool stream, const char *msg) {
  const char *m = msg ? msg : "网络请求失败";
  host_emit(stream ? EV_HTTP_STREAM : EV_REPLY, req_id, 0u, m, (uint32_t)strlen(m));
}

static void emit_stream_headers(uint32_t req_id, uint32_t status, const char *hdrs, size_t hdrs_len) {
  uint32_t code = status >= 100u ? status : 200u;
  host_emit(EV_HTTP_STREAM, req_id, code, hdrs ? hdrs : "", (uint32_t)hdrs_len);
}

static void emit_stream_chunk(uint32_t req_id, const char *data, size_t len) {
  char b64[16384 * 4 / 3 + 16];
  size_t off = 0;
  while (off < len) {
    size_t step = len - off < 16384 ? len - off : 16384;
    size_t bl = kuaw_base64_encode((const uint8_t *)(data + off), step, b64);
    host_emit(EV_HTTP_STREAM, req_id, 1u, b64, (uint32_t)bl);
    off += step;
  }
}

static void emit_stream_eof(uint32_t req_id) {
  host_emit(EV_HTTP_STREAM, req_id, 2u, "", 0);
}

static bool parse_job_envelope(const HttpJob *j, char *method_out, size_t mcap, char **url_out,
                               char **hdrs_out, const char **body_out, size_t *body_len_out) {
  const char *s = j->raw, *end = s + j->len;
  const char *nl0 = memchr(s, '\n', j->len);
  if (!nl0) return false;
  size_t l0 = (size_t)(nl0 - s);
  if (l0 && s[l0 - 1] == '\r') l0--;
  const char *sp = memchr(s, ' ', l0);
  if (!sp || sp == s || (size_t)(sp - s) >= mcap) return false;
  size_t ml = (size_t)(sp - s);
  memcpy(method_out, s, ml);
  method_out[ml] = 0;
  while (sp < s + l0 && *sp == ' ') sp++;
  size_t ul = (size_t)((s + l0) - sp);
  if (!ul) return false;
  *url_out = malloc(ul + 1);
  memcpy(*url_out, sp, ul);
  (*url_out)[ul] = 0;

  HBuf hdr = {0};
  const char *p = nl0 + 1;
  while (p < end) {
    const char *line_start = p;
    const char *nl = memchr(p, '\n', (size_t)(end - p));
    const char *le = nl ? nl : end;
    size_t ll = (size_t)(le - line_start);
    if (ll && line_start[ll - 1] == '\r') ll--;
    p = nl ? nl + 1 : end;
    if (ll == 0) break;
    hbuf_add(&hdr, line_start, ll);
    hbuf_add(&hdr, "\n", 1);
  }
  *hdrs_out = hdr.b ? hdr.b : strdup("");
  *body_out = p;
  *body_len_out = (size_t)(end - p);
  return true;
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <process.h>

typedef LPVOID HINTERNET_K;
typedef HINTERNET_K(WINAPI *FnOpen)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
typedef BOOL(WINAPI *FnTimeouts)(HINTERNET_K, int, int, int, int);
typedef HINTERNET_K(WINAPI *FnConnect)(HINTERNET_K, LPCWSTR, WORD, DWORD);
typedef HINTERNET_K(WINAPI *FnOpenReq)(HINTERNET_K, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD);
typedef BOOL(WINAPI *FnAddHdr)(HINTERNET_K, LPCWSTR, DWORD, DWORD);
typedef BOOL(WINAPI *FnSend)(HINTERNET_K, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
typedef BOOL(WINAPI *FnRecv)(HINTERNET_K, LPVOID);
typedef BOOL(WINAPI *FnQueryHdr)(HINTERNET_K, DWORD, LPCWSTR, LPVOID, LPDWORD, LPDWORD);
typedef BOOL(WINAPI *FnQueryAvail)(HINTERNET_K, LPDWORD);
typedef BOOL(WINAPI *FnRead)(HINTERNET_K, LPVOID, DWORD, LPDWORD);
typedef BOOL(WINAPI *FnClose)(HINTERNET_K);

typedef struct {
  uint32_t req_id;
  bool used;
  volatile bool aborted;
  HINTERNET_K hReq;
  FnClose pClose;
} ActiveSlot;

static SRWLOCK g_http_mu = SRWLOCK_INIT;
static ActiveSlot g_slots[KUAW_HTTP_SLOTS];
static uint32_t g_pre_aborted[KUAW_PREABORT_CAP];
static uint32_t g_pre_pos;

static ActiveSlot *slot_acquire(uint32_t req_id) {
  AcquireSRWLockExclusive(&g_http_mu);
  bool pre = false;
  for (size_t i = 0; i < KUAW_PREABORT_CAP; i++) {
    if (g_pre_aborted[i] == req_id) {
      g_pre_aborted[i] = 0;
      pre = true;
    }
  }
  ActiveSlot *res = NULL;
  for (size_t i = 0; i < KUAW_HTTP_SLOTS; i++) {
    if (!g_slots[i].used) {
      g_slots[i] = (ActiveSlot){.req_id = req_id, .used = true, .aborted = pre, .hReq = NULL, .pClose = NULL};
      res = &g_slots[i];
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_http_mu);
  return res;
}

static bool slot_bind_win(ActiveSlot *sl, HINTERNET_K hReq, FnClose pClose) {
  if (!sl) return true;
  AcquireSRWLockExclusive(&g_http_mu);
  bool ok = !sl->aborted;
  if (ok) {
    sl->hReq = hReq;
    sl->pClose = pClose;
  }
  ReleaseSRWLockExclusive(&g_http_mu);
  return ok;
}

static HINTERNET_K slot_take_win(ActiveSlot *sl) {
  if (!sl) return NULL;
  AcquireSRWLockExclusive(&g_http_mu);
  HINTERNET_K h = sl->hReq;
  sl->hReq = NULL;
  ReleaseSRWLockExclusive(&g_http_mu);
  return h;
}

static void slot_release(ActiveSlot *sl) {
  if (!sl) return;
  AcquireSRWLockExclusive(&g_http_mu);
  *sl = (ActiveSlot){0};
  ReleaseSRWLockExclusive(&g_http_mu);
}

bool kuaw_http_abort(uint32_t target_req_id) {
  if (!target_req_id) return false;
  HINTERNET_K to_close = NULL;
  FnClose fn_close = NULL;
  AcquireSRWLockExclusive(&g_http_mu);
  bool found = false;
  for (size_t i = 0; i < KUAW_HTTP_SLOTS; i++) {
    if (g_slots[i].used && g_slots[i].req_id == target_req_id) {
      g_slots[i].aborted = true;
      to_close = g_slots[i].hReq;
      fn_close = g_slots[i].pClose;
      g_slots[i].hReq = NULL;
      found = true;
      break;
    }
  }
  if (!found) {
    g_pre_aborted[g_pre_pos % KUAW_PREABORT_CAP] = target_req_id;
    g_pre_pos++;
  }
  ReleaseSRWLockExclusive(&g_http_mu);
  if (to_close && fn_close) fn_close(to_close);
  return true;
}

wchar_t *net_wide(const char *u, int len) {
  int n = MultiByteToWideChar(CP_UTF8, 0, u, len, NULL, 0);
  wchar_t *w = malloc(((size_t)(n > 0 ? n : 0) + 1) * sizeof(wchar_t));
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, u, len, w, n);
  w[n > 0 ? n : 0] = 0;
  return w;
}

bool net_win_header(NetAddHeaders add, void *req, const char *line, size_t n) {
  while (n && (line[n - 1] == '\r' || line[n - 1] == '\n')) n--;
  if (!n) return true;
  const unsigned long how = 0x20000000u | 0x80000000u; // 没有就加，有就换
  wchar_t *w = net_wide(line, (int)n);
  bool ok = add(req, w, (unsigned long)-1, how);
  free(w);
  if (ok) return true;
  w = calloc(n + 1, sizeof *w); // 带中文的它不收：把 UTF-8 的每个字节当成一个字符再试，发出去的字节和别的平台一样
  for (size_t i = 0; i < n; i++) w[i] = (uint8_t)line[i];
  ok = add(req, w, (unsigned long)-1, how);
  free(w);
  return ok;
}
static unsigned __stdcall http_worker_win(void *arg) {
  HttpJob *j = (HttpJob *)arg;
  ActiveSlot *sl = slot_acquire(j->req_id);
  if (sl && sl->aborted) {
    emit_err_ex(j->req_id, j->stream, "ABORTED");
    slot_release(sl);
    free(j);
    return 0;
  }

  char method[32] = {0}, *url = NULL, *hdrs = NULL;
  const char *body = NULL;
  size_t body_len = 0;
  ParsedUrl pu = {0};
  if (!parse_job_envelope(j, method, sizeof method, &url, &hdrs, &body, &body_len) || !parse_url(url, &pu)) {
    uint32_t rid = j->req_id;
    bool st = j->stream;
    slot_release(sl);
    free(url); free(hdrs); free(pu.path); free(j);
    emit_err_ex(rid, st, "HTTP 请求参数或 URL 格式非法");
    return 0;
  }

  static HMODULE hm;
  static FnOpen pOpen; static FnTimeouts pTimeouts; static FnConnect pConnect; static FnOpenReq pOpenReq;
  static FnAddHdr pAddHdr; static FnSend pSend; static FnRecv pRecv; static FnQueryHdr pQueryHdr;
  static FnQueryAvail pQueryAvail; static FnRead pRead; static FnClose pClose;
  if (!hm) {
    hm = LoadLibraryExW(L"winhttp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (hm) {
      pOpen = (FnOpen)(void *)GetProcAddress(hm, "WinHttpOpen");
      pTimeouts = (FnTimeouts)(void *)GetProcAddress(hm, "WinHttpSetTimeouts");
      pConnect = (FnConnect)(void *)GetProcAddress(hm, "WinHttpConnect");
      pOpenReq = (FnOpenReq)(void *)GetProcAddress(hm, "WinHttpOpenRequest");
      pAddHdr = (FnAddHdr)(void *)GetProcAddress(hm, "WinHttpAddRequestHeaders");
      pSend = (FnSend)(void *)GetProcAddress(hm, "WinHttpSendRequest");
      pRecv = (FnRecv)(void *)GetProcAddress(hm, "WinHttpReceiveResponse");
      pQueryHdr = (FnQueryHdr)(void *)GetProcAddress(hm, "WinHttpQueryHeaders");
      pQueryAvail = (FnQueryAvail)(void *)GetProcAddress(hm, "WinHttpQueryDataAvailable");
      pRead = (FnRead)(void *)GetProcAddress(hm, "WinHttpReadData");
      pClose = (FnClose)(void *)GetProcAddress(hm, "WinHttpCloseHandle");
    }
  }
  if (!pOpen || !pConnect || !pOpenReq || !pSend || !pRecv || !pQueryHdr || !pRead || !pClose) {
    emit_err_ex(j->req_id, j->stream, "系统 WinHTTP 组件不可用");
    goto out_clean;
  }

  {
    int tms = j->timeout_ms > 0 ? (int)j->timeout_ms : 30000;
    HINTERNET_K hSess = pOpen(L"kuaw/1.1", 4 /* AUTOMATIC_PROXY */, NULL, NULL, 0);
    if (!hSess) hSess = pOpen(L"kuaw/1.1", 0 /* DEFAULT_PROXY */, NULL, NULL, 0);
    if (!hSess) { emit_err_ex(j->req_id, j->stream, "WinHttpOpen 失败"); goto out_clean; }
    if (pTimeouts) pTimeouts(hSess, tms, tms, tms, tms);

    wchar_t *whost = net_wide(pu.host, -1), *wmeth = net_wide(method, -1), *wpath = net_wide(pu.path, -1);
    HINTERNET_K hConn = pConnect(hSess, whost, (WORD)pu.port, 0);
    HINTERNET_K hReq = hConn ? pOpenReq(hConn, wmeth, wpath, NULL, NULL, NULL, pu.https ? 0x00800000u : 0u) : NULL;
    free(whost); free(wmeth); free(wpath);
    if (!hReq) {
      if (hConn) pClose(hConn);
      pClose(hSess);
      emit_err_ex(j->req_id, j->stream, "连接目标主机失败");
      goto out_clean;
    }
    if (!slot_bind_win(sl, hReq, pClose)) {
      pClose(hReq); pClose(hConn); pClose(hSess);
      emit_err_ex(j->req_id, j->stream, "ABORTED");
      goto out_clean;
    }
    for (const char *p = hdrs, *nl; pAddHdr && p && *p; p = nl + (*nl != 0)) {
      nl = p + strcspn(p, "\n");
      if (net_win_header((NetAddHeaders)(void *)pAddHdr, hReq, p, (size_t)(nl - p))) continue;
      char why[160]; // 少带一个头照样发出去的话，对方多半回 401，查半天也想不到是这里丢的
      snprintf(why, sizeof why, "系统不接受这个请求头：%.*s", (int)strcspn(p, ":\n"), p);
      HINTERNET_K hr = slot_take_win(sl);
      if (hr) pClose(hr);
      pClose(hConn); pClose(hSess);
      emit_err_ex(j->req_id, j->stream, why);
      goto out_clean;
    }
    BOOL ok = pSend(hReq, NULL, 0, (LPVOID)body, (DWORD)body_len, (DWORD)body_len, 0) && pRecv(hReq, NULL);
    if (!ok || (sl && sl->aborted)) {
      HINTERNET_K hr = slot_take_win(sl);
      if (hr) pClose(hr);
      pClose(hConn); pClose(hSess);
      emit_err_ex(j->req_id, j->stream, (sl && sl->aborted) ? "ABORTED" : "HTTP 发送或握手失败");
      goto out_clean;
    }
    DWORD status = 0, st_sz = sizeof status;
    pQueryHdr(hReq, 19u | 0x20000000u, NULL, &status, &st_sz, NULL);

    HBuf env = {0};
    DWORD raw_sz = 0;
    pQueryHdr(hReq, 22u /* RAW_HEADERS_CRLF */, NULL, NULL, &raw_sz, NULL);
    if (raw_sz > 2 && raw_sz < 262144) {
      wchar_t *wraw = calloc(raw_sz / 2 + 2, sizeof(wchar_t));
      if (pQueryHdr(hReq, 22u, NULL, wraw, &raw_sz, NULL)) {
        int ulen = WideCharToMultiByte(CP_UTF8, 0, wraw, -1, NULL, 0, NULL, NULL);
        if (ulen > 1) {
          char *uh = malloc((size_t)ulen);
          WideCharToMultiByte(CP_UTF8, 0, wraw, -1, uh, ulen, NULL, NULL);
          const char *first_nl = strchr(uh, '\n');
          const char *hp = first_nl ? first_nl + 1 : uh;
          for (; *hp; hp++) {
            if (*hp == '\r') continue;
            if (*hp == '\n' && (env.len == 0 || env.b[env.len - 1] == '\n')) continue;
            hbuf_add(&env, hp, 1);
          }
          free(uh);
        }
      }
      free(wraw);
    }
    if (env.len && env.b[env.len - 1] != '\n') hbuf_add(&env, "\n", 1);

    if (j->stream) {
      emit_stream_headers(j->req_id, status ? (uint32_t)status : 200u, env.b ? env.b : "", env.len);
      free(env.b);
      char chunk[16384];
      size_t total = 0;
      bool stream_err = false;
      for (;;) {
        if (sl && sl->aborted) { stream_err = true; break; }
        DWORD avail = sizeof chunk;
        if (pQueryAvail) {
          avail = 0;
          if (!pQueryAvail(hReq, &avail)) { stream_err = true; break; }
          if (avail == 0) break;
          if (avail > sizeof chunk) avail = sizeof chunk;
        }
        DWORD got = 0;
        if (!pRead(hReq, chunk, avail, &got)) { stream_err = true; break; }
        if (got == 0) break;
        if (total + got > KUAW_HTTP_MAX_BODY) { stream_err = true; break; }
        total += got;
        emit_stream_chunk(j->req_id, chunk, (size_t)got);
      }
      HINTERNET_K hr = slot_take_win(sl);
      if (hr) pClose(hr);
      pClose(hConn); pClose(hSess);
      if (stream_err || (sl && sl->aborted)) {
        emit_err_ex(j->req_id, true, (sl && sl->aborted) ? "ABORTED" : "读取流式 HTTP 响应中断");
      } else {
        emit_stream_eof(j->req_id);
      }
    } else {
      hbuf_add(&env, "\n", 1);
      char chunk[16384];
      DWORD got = 0;
      while (!(sl && sl->aborted) && pRead(hReq, chunk, sizeof chunk, &got) && got > 0) {
        if (!hbuf_add(&env, chunk, got)) break;
        got = 0;
      }
      bool was_aborted = sl && sl->aborted;
      HINTERNET_K hr = slot_take_win(sl);
      if (hr) pClose(hr);
      pClose(hConn); pClose(hSess);
      if (was_aborted) emit_err_ex(j->req_id, false, "ABORTED");
      else host_emit(EV_REPLY, j->req_id, status ? (uint32_t)status : 200u, env.b ? env.b : "\n", (uint32_t)env.len);
      free(env.b);
    }
  }

out_clean:
  slot_release(sl);
  free(url); free(hdrs); free(pu.path); free(j);
  return 0;
}

static void start_win_http(uint32_t req_id, uint32_t timeout_ms, const char *s, uint32_t len, bool stream) {
  HttpJob *j = malloc(sizeof *j + len + 1);
  j->req_id = req_id;
  j->timeout_ms = timeout_ms;
  j->len = len;
  j->stream = stream;
  if (len && s) memcpy(j->raw, s, len);
  j->raw[len] = 0;
  uintptr_t th = _beginthreadex(NULL, 0, http_worker_win, j, 0, NULL);
  if (th) CloseHandle((HANDLE)th);
  else { free(j); emit_err_ex(req_id, stream, "创建网络线程失败"); }
}

void kuaw_http_async(uint32_t req_id, uint32_t timeout_ms, const char *s, uint32_t len) {
  start_win_http(req_id, timeout_ms, s, len, false);
}
void kuaw_http_stream(uint32_t req_id, uint32_t timeout_ms, const char *s, uint32_t len) {
  start_win_http(req_id, timeout_ms, s, len, true);
}

#else
#include <dlfcn.h>
#include <errno.h>
#include <netdb.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

typedef struct {
  uint32_t req_id;
  bool used;
  volatile bool aborted;
  int fd;
} ActiveSlot;

static pthread_mutex_t g_http_mu = PTHREAD_MUTEX_INITIALIZER;
static ActiveSlot g_slots[KUAW_HTTP_SLOTS];
static uint32_t g_pre_aborted[KUAW_PREABORT_CAP];
static uint32_t g_pre_pos;

static ActiveSlot *slot_acquire(uint32_t req_id) {
  pthread_mutex_lock(&g_http_mu);
  bool pre = false;
  for (size_t i = 0; i < KUAW_PREABORT_CAP; i++) {
    if (g_pre_aborted[i] == req_id) {
      g_pre_aborted[i] = 0;
      pre = true;
    }
  }
  ActiveSlot *res = NULL;
  for (size_t i = 0; i < KUAW_HTTP_SLOTS; i++) {
    if (!g_slots[i].used) {
      g_slots[i] = (ActiveSlot){.req_id = req_id, .used = true, .aborted = pre, .fd = -1};
      res = &g_slots[i];
      break;
    }
  }
  pthread_mutex_unlock(&g_http_mu);
  return res;
}

static bool slot_bind_fd(ActiveSlot *sl, int fd) {
  if (!sl) return true;
  pthread_mutex_lock(&g_http_mu);
  bool ok = !sl->aborted;
  if (ok) sl->fd = fd;
  pthread_mutex_unlock(&g_http_mu);
  if (!ok && fd >= 0) shutdown(fd, SHUT_RDWR);
  return ok;
}

static void slot_unbind_fd(ActiveSlot *sl) {
  if (!sl) return;
  pthread_mutex_lock(&g_http_mu);
  sl->fd = -1;
  pthread_mutex_unlock(&g_http_mu);
}

static void slot_release(ActiveSlot *sl) {
  if (!sl) return;
  pthread_mutex_lock(&g_http_mu);
  *sl = (ActiveSlot){.fd = -1};
  pthread_mutex_unlock(&g_http_mu);
}

bool kuaw_http_abort(uint32_t target_req_id) {
  if (!target_req_id) return false;
  int fd_to_shut = -1;
  pthread_mutex_lock(&g_http_mu);
  bool found = false;
  for (size_t i = 0; i < KUAW_HTTP_SLOTS; i++) {
    if (g_slots[i].used && g_slots[i].req_id == target_req_id) {
      g_slots[i].aborted = true;
      fd_to_shut = g_slots[i].fd;
      found = true;
      break;
    }
  }
  if (!found) {
    g_pre_aborted[g_pre_pos % KUAW_PREABORT_CAP] = target_req_id;
    g_pre_pos++;
  }
  pthread_mutex_unlock(&g_http_mu);
  if (fd_to_shut >= 0) shutdown(fd_to_shut, SHUT_RDWR);
  return true;
}

// ---------- libcurl 动态绑定（仅 HTTPS 按需 dlopen，完整支持整包与实时流式分块 + XFERINFO 即时中止）----------
static CurlApi g_curl;
static pthread_once_t g_curl_once = PTHREAD_ONCE_INIT;
static bool g_curl_ok;

static void load_curl_once(void) {
  static const char *const libs[] = {
#ifdef __APPLE__
    "/usr/lib/libcurl.4.dylib", "libcurl.4.dylib",
#else
    "libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so",
#endif
  };
  void *h = NULL;
  for (size_t i = 0; i < sizeof libs / sizeof libs[0] && !h; i++) h = dlopen(libs[i], RTLD_LAZY | RTLD_LOCAL);
  if (!h) return;
  g_curl.easy_init = (void *(*)(void))dlsym(h, "curl_easy_init");
  g_curl.easy_setopt = (int (*)(void *, int, ...))dlsym(h, "curl_easy_setopt");
  g_curl.easy_perform = (int (*)(void *))dlsym(h, "curl_easy_perform");
  g_curl.easy_getinfo = (int (*)(void *, int, ...))dlsym(h, "curl_easy_getinfo");
  g_curl.easy_cleanup = (void (*)(void *))dlsym(h, "curl_easy_cleanup");
  g_curl.easy_strerror = (const char *(*)(int))dlsym(h, "curl_easy_strerror");
  g_curl.slist_append = (void *(*)(void *, const char *))dlsym(h, "curl_slist_append");
  g_curl.slist_free_all = (void (*)(void *))dlsym(h, "curl_slist_free_all");
  g_curl.easy_recv = (int (*)(void *, void *, size_t, size_t *))dlsym(h, "curl_easy_recv");
  g_curl.easy_send = (int (*)(void *, const void *, size_t, size_t *))dlsym(h, "curl_easy_send");
  g_curl_ok = g_curl.easy_init && g_curl.easy_setopt && g_curl.easy_perform &&
              g_curl.easy_getinfo && g_curl.easy_cleanup && g_curl.slist_append && g_curl.slist_free_all;
}
const CurlApi *net_curl(void) {
  pthread_once(&g_curl_once, load_curl_once);
  return g_curl_ok ? &g_curl : NULL;
}

typedef struct {
  uint32_t req_id;
  bool stream, hdr_emitted;
  uint32_t cur_status;
  size_t streamed_bytes;
  ActiveSlot *slot;
  HBuf rhdr, rbody;
} CurlCtx;

static int curl_xfer_cb(void *clientp, long long dltotal, long long dlnow, long long ultotal, long long ulnow) {
  (void)dltotal; (void)dlnow; (void)ultotal; (void)ulnow;
  CurlCtx *c = (CurlCtx *)clientp;
  return (c && c->slot && c->slot->aborted) ? 1 : 0;
}

static bool is_redirect_or_interim(uint32_t st) {
  return st == 100 || st == 101 || st == 103 || st == 301 || st == 302 || st == 303 || st == 307 || st == 308;
}

static size_t curl_write_hdr(char *ptr, size_t sz, size_t nm, void *ud) {
  size_t tot = sz * nm;
  CurlCtx *c = (CurlCtx *)ud;
  if (c->slot && c->slot->aborted) return 0;
  if (tot >= 5 && !memcmp(ptr, "HTTP/", 5)) {
    c->rhdr.len = 0;
    if (c->rhdr.b) c->rhdr.b[0] = 0;
    const char *sp = memchr(ptr, ' ', tot);
    int st = sp ? atoi(sp + 1) : 200;
    c->cur_status = st > 0 ? (uint32_t)st : 200u;
    return tot;
  }
  size_t len = tot;
  while (len > 0 && (ptr[len - 1] == '\r' || ptr[len - 1] == '\n')) len--;
  if (len == 0) {
    if (c->stream && !c->hdr_emitted && c->cur_status > 0 && !is_redirect_or_interim(c->cur_status)) {
      c->hdr_emitted = true;
      emit_stream_headers(c->req_id, c->cur_status, c->rhdr.b ? c->rhdr.b : "", c->rhdr.len);
    }
    return tot;
  }
  if (memchr(ptr, ':', len)) {
    if (!hbuf_add_cap(&c->rhdr, ptr, len, KUAW_HTTP_MAX_HDR) || !hbuf_add_cap(&c->rhdr, "\n", 1, KUAW_HTTP_MAX_HDR)) return 0;
  }
  return tot;
}

static size_t curl_write_body(char *ptr, size_t sz, size_t nm, void *ud) {
  size_t tot = sz * nm;
  CurlCtx *c = (CurlCtx *)ud;
  if (c->slot && c->slot->aborted) return 0;
  if (c->stream) {
    if (!c->hdr_emitted) {
      c->hdr_emitted = true;
      emit_stream_headers(c->req_id, c->cur_status ? c->cur_status : 200u, c->rhdr.b ? c->rhdr.b : "", c->rhdr.len);
    }
    if (c->streamed_bytes + tot > KUAW_HTTP_MAX_BODY) return 0;
    c->streamed_bytes += tot;
    if (tot > 0) emit_stream_chunk(c->req_id, ptr, tot);
    return tot;
  }
  return hbuf_add(&c->rbody, ptr, tot) ? tot : 0;
}

static bool run_via_curl(const HttpJob *j, ActiveSlot *sl, const char *method, const char *url,
                         const char *hdrs, const char *body, size_t body_len) {
  if (!net_curl()) return false;
  void *ez = g_curl.easy_init();
  if (!ez) return false;

  CurlCtx cctx = {.req_id = j->req_id, .stream = j->stream, .slot = sl};
  void *slist = NULL;
  const char *p = hdrs;
  while (p && *p) {
    const char *nl = strchr(p, '\n');
    size_t l = nl ? (size_t)(nl - p) : strlen(p);
    if (l > 0) {
      char *line = malloc(l + 1);
      memcpy(line, p, l);
      line[l] = 0;
      slist = g_curl.slist_append(slist, line);
      free(line);
    }
    p = nl ? nl + 1 : p + l;
  }
  long tms = j->timeout_ms > 0 ? (long)j->timeout_ms : (j->stream ? 0L : 30000L);
  g_curl.easy_setopt(ez, 10002 /* CURLOPT_URL */, url);
  g_curl.easy_setopt(ez, 99 /* CURLOPT_NOSIGNAL */, 1L);
  g_curl.easy_setopt(ez, 52 /* CURLOPT_FOLLOWLOCATION */, 1L);
  g_curl.easy_setopt(ez, 68 /* CURLOPT_MAXREDIRS */, 8L);
  if (tms > 0) g_curl.easy_setopt(ez, 155 /* CURLOPT_TIMEOUT_MS */, tms);
  g_curl.easy_setopt(ez, 78 /* CURLOPT_CONNECTTIMEOUT */, 15L);
  g_curl.easy_setopt(ez, 10102 /* CURLOPT_ACCEPT_ENCODING */, "");
  g_curl.easy_setopt(ez, 10036 /* CURLOPT_CUSTOMREQUEST */, method);
  if (!strcmp(method, "HEAD")) g_curl.easy_setopt(ez, 44 /* CURLOPT_NOBODY */, 1L);
  if (slist) g_curl.easy_setopt(ez, 10023 /* CURLOPT_HTTPHEADER */, slist);
  if (body_len > 0 || !strcmp(method, "POST") || !strcmp(method, "PUT") || !strcmp(method, "PATCH")) {
    g_curl.easy_setopt(ez, 10015 /* CURLOPT_POSTFIELDS */, body ? body : "");
    g_curl.easy_setopt(ez, 60 /* CURLOPT_POSTFIELDSIZE */, (long)body_len);
  }
  g_curl.easy_setopt(ez, 20079 /* CURLOPT_HEADERFUNCTION */, curl_write_hdr);
  g_curl.easy_setopt(ez, 10029 /* CURLOPT_HEADERDATA */, &cctx);
  g_curl.easy_setopt(ez, 20011 /* CURLOPT_WRITEFUNCTION */, curl_write_body);
  g_curl.easy_setopt(ez, 10001 /* CURLOPT_WRITEDATA */, &cctx);
  g_curl.easy_setopt(ez, 43 /* CURLOPT_NOPROGRESS */, 0L);
  g_curl.easy_setopt(ez, 20219 /* CURLOPT_XFERINFOFUNCTION */, curl_xfer_cb);
  g_curl.easy_setopt(ez, 10057 /* CURLOPT_XFERINFODATA */, &cctx);

  int rc = g_curl.easy_perform(ez);
  long code = 0;
  if (rc == 0) g_curl.easy_getinfo(ez, 0x200002 /* CURLINFO_RESPONSE_CODE */, &code);
  if (slist) g_curl.slist_free_all(slist);
  g_curl.easy_cleanup(ez);

  bool was_aborted = sl && sl->aborted;
  if (was_aborted) {
    emit_err_ex(j->req_id, j->stream, "ABORTED");
  } else if (rc != 0) {
    const char *em = g_curl.easy_strerror ? g_curl.easy_strerror(rc) : "HTTPS 请求失败";
    emit_err_ex(j->req_id, j->stream, em);
  } else if (j->stream) {
    if (!cctx.hdr_emitted) {
      emit_stream_headers(j->req_id, code > 0 ? (uint32_t)code : 200u, cctx.rhdr.b ? cctx.rhdr.b : "", cctx.rhdr.len);
    }
    emit_stream_eof(j->req_id);
  } else {
    HBuf env = {0};
    if (cctx.rhdr.len) hbuf_add(&env, cctx.rhdr.b, cctx.rhdr.len);
    hbuf_add(&env, "\n", 1);
    if (cctx.rbody.len) hbuf_add(&env, cctx.rbody.b, cctx.rbody.len);
    host_emit(EV_REPLY, j->req_id, code > 0 ? (uint32_t)code : 200u, env.b ? env.b : "\n", (uint32_t)env.len);
    free(env.b);
  }
  free(cctx.rhdr.b);
  free(cctx.rbody.b);
  return true;
}

// ---------- 纯 C11 POSIX 套接字 HTTP/1.1 客户端（零外部库，支持实时 SSE/NDJSON 流式分块与 shutdown 瞬时中止）----------
typedef struct {
  uint32_t req_id;
} PosixStreamCtx;

static void on_posix_stream_chunk(const char *data, size_t len, void *ud) {
  PosixStreamCtx *sc = (PosixStreamCtx *)ud;
  emit_stream_chunk(sc->req_id, data, len);
}

static void run_via_posix_socket(const HttpJob *j, ActiveSlot *sl, const char *method, const ParsedUrl *pu,
                                 const char *hdrs, const char *body, size_t body_len) {
  char port_str[16];
  snprintf(port_str, sizeof port_str, "%d", pu->port);
  struct addrinfo hints = {0}, *res = NULL;
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(pu->host, port_str, &hints, &res) != 0 || !res) {
    emit_err_ex(j->req_id, j->stream, "DNS 解析或地址无效");
    return;
  }
  if (sl && sl->aborted) {
    freeaddrinfo(res);
    emit_err_ex(j->req_id, j->stream, "ABORTED");
    return;
  }

  int fd = -1;
  uint32_t tms = j->timeout_ms > 0 ? j->timeout_ms : 30000u;
  struct timeval tv = {(time_t)(tms / 1000u), (int)((tms % 1000u) * 1000u)};
  for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
    fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) continue;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    if (!slot_bind_fd(sl, fd)) {
      close(fd);
      fd = -1;
      break;
    }
    if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
    slot_unbind_fd(sl);
    close(fd);
    fd = -1;
    if (sl && sl->aborted) break;
  }
  freeaddrinfo(res);
  if (fd < 0) {
    emit_err_ex(j->req_id, j->stream, (sl && sl->aborted) ? "ABORTED" : "连接目标服务器被拒绝或超时");
    return;
  }

  bool has_host = false, has_cl = false, has_conn = false;
  HBuf req = {0};
  char head0[1024];
  int h0n = snprintf(head0, sizeof head0, "%s %s HTTP/1.1\r\n", method, pu->path);
  hbuf_add(&req, head0, h0n > 0 ? (size_t)h0n : 0);

  const char *p = hdrs;
  while (p && *p) {
    const char *nl = strchr(p, '\n');
    size_t l = nl ? (size_t)(nl - p) : strlen(p);
    if (l > 0) {
      if (ci_prefix(p, l, "host:")) has_host = true;
      if (ci_prefix(p, l, "content-length:")) has_cl = true;
      if (ci_prefix(p, l, "connection:")) has_conn = true;
      hbuf_add(&req, p, l);
      hbuf_add(&req, "\r\n", 2);
    }
    p = nl ? nl + 1 : p + l;
  }
  if (!has_host) {
    char hh[320];
    int n = snprintf(hh, sizeof hh, "Host: %s\r\n", pu->host_hdr);
    hbuf_add(&req, hh, n > 0 ? (size_t)n : 0);
  }
  if (!has_conn) hbuf_add(&req, "Connection: close\r\n", 19);
  if (!has_cl && (body_len > 0 || !strcmp(method, "POST") || !strcmp(method, "PUT") || !strcmp(method, "PATCH"))) {
    char cl[64];
    int n = snprintf(cl, sizeof cl, "Content-Length: %zu\r\n", body_len);
    hbuf_add(&req, cl, n > 0 ? (size_t)n : 0);
  }
  hbuf_add(&req, "\r\n", 2);
  if (body_len > 0) hbuf_add(&req, body, body_len);

  size_t sent = 0;
  int send_flags = 0;
#ifdef MSG_NOSIGNAL
  send_flags = MSG_NOSIGNAL;
#endif
  while (sent < req.len) {
    if (sl && sl->aborted) {
      free(req.b);
      slot_unbind_fd(sl);
      close(fd);
      emit_err_ex(j->req_id, j->stream, "ABORTED");
      return;
    }
    ssize_t w = send(fd, req.b + sent, req.len - sent, send_flags);
    if (w <= 0) {
      if (w < 0 && errno == EINTR) continue;
      free(req.b);
      slot_unbind_fd(sl);
      close(fd);
      emit_err_ex(j->req_id, j->stream, (sl && sl->aborted) ? "ABORTED" : "发送 HTTP 请求失败");
      return;
    }
    sent += (size_t)w;
  }
  free(req.b);

  if (!j->stream) {
    HBuf raw = {0};
    char buf[16384];
    for (;;) {
      if (sl && sl->aborted) {
        free(raw.b);
        slot_unbind_fd(sl);
        close(fd);
        emit_err_ex(j->req_id, false, "ABORTED");
        return;
      }
      ssize_t r = recv(fd, buf, sizeof buf, 0);
      if (r < 0) {
        if (errno == EINTR) continue;
        free(raw.b);
        slot_unbind_fd(sl);
        close(fd);
        emit_err_ex(j->req_id, false, (sl && sl->aborted) ? "ABORTED" : "读取 HTTP 响应超时或中断");
        return;
      }
      if (r == 0) break;
      if (!hbuf_add(&raw, buf, (size_t)r)) {
        free(raw.b);
        slot_unbind_fd(sl);
        close(fd);
        emit_err_ex(j->req_id, false, "HTTP 响应体积超过 32 MB 上限");
        return;
      }
    }
    slot_unbind_fd(sl);
    close(fd);
    if (sl && sl->aborted) {
      free(raw.b);
      emit_err_ex(j->req_id, false, "ABORTED");
      return;
    }
    if (!raw.b || raw.len < 12) {
      free(raw.b);
      emit_err_ex(j->req_id, false, "服务端返回空响应");
      return;
    }
    uint32_t status = 0;
    char *env = NULL;
    size_t env_len = 0;
    bool parsed = kuaw_http_parse_wire(raw.b, raw.len, &status, &env, &env_len);
    free(raw.b);
    if (!parsed) {
      emit_err_ex(j->req_id, false, "HTTP 响应头或 chunked 分块格式损坏");
      return;
    }
    host_emit(EV_REPLY, j->req_id, status, env, (uint32_t)env_len);
    free(env);
    return;
  }

  // ---------- 实时流式响应消费（响应头一到达立即 resolve fetch，后续分块零缓冲直推 ReadableStream）----------
  HBuf hraw = {0};
  bool hdr_done = false, is_chunked = false, has_resp_cl = false;
  bool head_only = !strcmp(method, "HEAD");
  size_t resp_cl = 0, body_seen = 0;
  KuawChunkDecoder dec;
  kuaw_http_chunk_init(&dec);
  PosixStreamCtx sctx = {.req_id = j->req_id};
  char buf[16384];

  for (;;) {
    if (sl && sl->aborted) {
      free(hraw.b);
      slot_unbind_fd(sl);
      close(fd);
      emit_err_ex(j->req_id, true, "ABORTED");
      return;
    }
    ssize_t r = recv(fd, buf, sizeof buf, 0);
    if (r < 0) {
      if (errno == EINTR) continue;
      free(hraw.b);
      slot_unbind_fd(sl);
      close(fd);
      emit_err_ex(j->req_id, true, (sl && sl->aborted) ? "ABORTED" : "读取流式 HTTP 响应超时或中断");
      return;
    }
    if (sl && sl->aborted) {
      free(hraw.b);
      slot_unbind_fd(sl);
      close(fd);
      emit_err_ex(j->req_id, true, "ABORTED");
      return;
    }
    if (r == 0) break;

    if (!hdr_done) {
      if (!hbuf_add_cap(&hraw, buf, (size_t)r, KUAW_HTTP_MAX_HDR)) {
        free(hraw.b);
        slot_unbind_fd(sl);
        close(fd);
        emit_err_ex(j->req_id, true, "HTTP 响应头超过 64 KB 上限");
        return;
      }
      size_t body_off = 0;
      uint32_t status = 0;
      HBuf out_hdr = {0};
      if (!scan_http_headers(hraw.b, hraw.len, &body_off, &status, &is_chunked, &has_resp_cl, &resp_cl, &out_hdr)) {
        free(out_hdr.b);
        continue;
      }
      hdr_done = true;
      emit_stream_headers(j->req_id, status, out_hdr.b ? out_hdr.b : "", out_hdr.len);
      free(out_hdr.b);

      if (head_only || status == 204 || status == 304) {
        free(hraw.b);
        slot_unbind_fd(sl);
        close(fd);
        emit_stream_eof(j->req_id);
        return;
      }

      size_t left = hraw.len - body_off;
      if (left > 0) {
        const char *lp = hraw.b + body_off;
        if (is_chunked) {
          if (!kuaw_http_chunk_feed(&dec, lp, left, on_posix_stream_chunk, &sctx)) {
            free(hraw.b);
            slot_unbind_fd(sl);
            close(fd);
            emit_err_ex(j->req_id, true, "流式 chunked 分块格式损坏");
            return;
          }
        } else {
          size_t take = has_resp_cl && left > resp_cl ? resp_cl : left;
          if (take > KUAW_HTTP_MAX_BODY) {
            free(hraw.b);
            slot_unbind_fd(sl);
            close(fd);
            emit_err_ex(j->req_id, true, "HTTP 响应体积超过 32 MB 上限");
            return;
          }
          body_seen += take;
          if (take > 0) emit_stream_chunk(j->req_id, lp, take);
        }
      }
      free(hraw.b);
      hraw = (HBuf){0};
      if ((is_chunked && kuaw_http_chunk_done(&dec)) || (has_resp_cl && body_seen >= resp_cl)) break;
      continue;
    }

    if (is_chunked) {
      if (!kuaw_http_chunk_feed(&dec, buf, (size_t)r, on_posix_stream_chunk, &sctx)) {
        slot_unbind_fd(sl);
        close(fd);
        emit_err_ex(j->req_id, true, "流式 chunked 分块格式损坏");
        return;
      }
      if (kuaw_http_chunk_done(&dec)) break;
    } else {
      size_t take = (size_t)r;
      if (has_resp_cl && body_seen + take > resp_cl) take = resp_cl - body_seen;
      if (body_seen + take > KUAW_HTTP_MAX_BODY) {
        slot_unbind_fd(sl);
        close(fd);
        emit_err_ex(j->req_id, true, "HTTP 响应体积超过 32 MB 上限");
        return;
      }
      body_seen += take;
      if (take > 0) emit_stream_chunk(j->req_id, buf, take);
      if (has_resp_cl && body_seen >= resp_cl) break;
    }
  }

  free(hraw.b);
  slot_unbind_fd(sl);
  close(fd);

  if (sl && sl->aborted) {
    emit_err_ex(j->req_id, true, "ABORTED");
    return;
  }
  if (!hdr_done) {
    emit_err_ex(j->req_id, true, "服务端未返回完整 HTTP 响应头");
    return;
  }
  if (is_chunked && !kuaw_http_chunk_done(&dec)) {
    emit_err_ex(j->req_id, true, "流式 chunked 响应未闭合即断开");
    return;
  }
  emit_stream_eof(j->req_id);
}

static void *http_worker_posix(void *arg) {
  HttpJob *j = (HttpJob *)arg;
  ActiveSlot *sl = slot_acquire(j->req_id);
  if (sl && sl->aborted) {
    emit_err_ex(j->req_id, j->stream, "ABORTED");
    slot_release(sl);
    free(j);
    return NULL;
  }
  char method[32] = {0}, *url = NULL, *hdrs = NULL;
  const char *body = NULL;
  size_t body_len = 0;
  ParsedUrl pu = {0};
  if (!parse_job_envelope(j, method, sizeof method, &url, &hdrs, &body, &body_len) || !parse_url(url, &pu)) {
    emit_err_ex(j->req_id, j->stream, "HTTP 请求参数或 URL 格式非法");
    slot_release(sl);
    free(url); free(hdrs); free(pu.path); free(j);
    return NULL;
  }
  if (pu.https) {
    if (!run_via_curl(j, sl, method, url, hdrs, body, body_len)) {
      emit_err_ex(j->req_id, j->stream, "当前环境缺少系统 libcurl.so.4，无法建立 TLS 连接");
    }
  } else {
    run_via_posix_socket(j, sl, method, &pu, hdrs, body, body_len);
  }
  slot_release(sl);
  free(url);
  free(hdrs);
  free(pu.path);
  free(j);
  return NULL;
}

static void start_posix_http(uint32_t req_id, uint32_t timeout_ms, const char *s, uint32_t len, bool stream) {
  HttpJob *j = malloc(sizeof *j + len + 1);
  j->req_id = req_id;
  j->timeout_ms = timeout_ms;
  j->len = len;
  j->stream = stream;
  if (len && s) memcpy(j->raw, s, len);
  j->raw[len] = 0;
  pthread_t t;
  if (pthread_create(&t, NULL, http_worker_posix, j) == 0) pthread_detach(t);
  else { free(j); emit_err_ex(req_id, stream, "创建网络线程失败"); }
}

void kuaw_http_async(uint32_t req_id, uint32_t timeout_ms, const char *s, uint32_t len) {
  start_posix_http(req_id, timeout_ms, s, len, false);
}

void kuaw_http_stream(uint32_t req_id, uint32_t timeout_ms, const char *s, uint32_t len) {
  start_posix_http(req_id, timeout_ms, s, len, true);
}
#endif
