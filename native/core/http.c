// 跨平台零外部依赖异步 HTTP/HTTPS 传输层（native/core/http.c）：
// - 为单文件发布态的嵌入式 QuickJS-NG 提供与 Node 24 开发态完全同构的异步 globalThis.fetch；
// - Windows 端在独立工作线程按需加载系统自带 winhttp.dll（完整支持 TLS 1.2/1.3、系统代理、重定向，PE 导入表零新增）；
// - macOS / Linux / kuaw-headless 端：HTTPS 按需 dlopen 系统 libcurl（/usr/lib/libcurl.4.dylib 或 libcurl.so.4），
//   明文 HTTP（含本地 127.0.0.1 / 局域网 API / CI 无头测试服务）直接走纯 C11 POSIX 套接字 + RFC 9112 chunked 解码，零外部库依赖。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "kuaw.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KUAW_HTTP_MAX_BODY (32u << 20)

typedef struct {
  char *b;
  size_t len, cap;
} HBuf;

static bool hbuf_add(HBuf *h, const void *p, size_t n) {
  if (!n) return true;
  if (h->len + n + 1 > KUAW_HTTP_MAX_BODY) return false;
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

static bool ci_prefix(const char *s, size_t slen, const char *pfx) {
  size_t pl = strlen(pfx);
  if (slen < pl) return false;
  for (size_t i = 0; i < pl; i++)
    if (tolower((uint8_t)s[i]) != tolower((uint8_t)pfx[i])) return false;
  return true;
}

bool kuaw_http_decode_chunked(const char *src, size_t len, char **out, size_t *out_len) {
  HBuf b = {0};
  size_t p = 0;
  while (p < len) {
    size_t line_end = p;
    while (line_end < len && src[line_end] != '\n') line_end++;
    if (line_end >= len) { free(b.b); return false; }
    size_t hex_end = p;
    while (hex_end < line_end && isxdigit((uint8_t)src[hex_end])) hex_end++;
    if (hex_end == p || hex_end - p > 12) { free(b.b); return false; }
    size_t chunk_sz = 0;
    for (size_t i = p; i < hex_end; i++) {
      uint8_t c = (uint8_t)src[i];
      uint32_t v = c <= '9' ? (uint32_t)(c - '0') : (uint32_t)(tolower(c) - 'a' + 10);
      chunk_sz = (chunk_sz << 4) | v;
      if (chunk_sz > KUAW_HTTP_MAX_BODY) { free(b.b); return false; }
    }
    p = line_end + 1;
    if (chunk_sz == 0) {
      if (!b.b) {
        b.b = malloc(1);
        b.b[0] = 0;
      }
      *out = b.b;
      *out_len = b.len;
      return true;
    }
    if (p + chunk_sz > len || !hbuf_add(&b, src + p, chunk_sz)) { free(b.b); return false; }
    p += chunk_sz;
    if (p < len && src[p] == '\r') p++;
    if (p >= len || src[p] != '\n') { free(b.b); return false; }
    p++;
  }
  free(b.b);
  return false;
}

bool kuaw_http_parse_wire(const char *raw, size_t raw_len, uint32_t *status_out, char **env_out, size_t *env_len_out) {
  if (!raw || raw_len < 12) return false;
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
  int status = 0;
  const char *sp = memchr(raw, ' ', h_end);
  if (sp) status = atoi(sp + 1);
  if (status <= 0) status = 200;

  bool is_chunked = false;
  HBuf out_hdr = {0};
  const char *first_nl = memchr(raw, '\n', h_end);
  const char *hp = first_nl ? first_nl + 1 : raw + h_end;
  const char *hend_ptr = raw + h_end;
  while (hp < hend_ptr) {
    const char *nl = memchr(hp, '\n', (size_t)(hend_ptr - hp));
    const char *le = nl ? nl : hend_ptr;
    size_t ll = (size_t)(le - hp);
    if (ll && hp[ll - 1] == '\r') ll--;
    if (ll > 0) {
      if (ci_prefix(hp, ll, "transfer-encoding:")) {
        for (size_t k = 18; k + 7 <= ll; k++)
          if (ci_prefix(hp + k, ll - k, "chunked")) is_chunked = true;
      }
      if (!hbuf_add(&out_hdr, hp, ll) || !hbuf_add(&out_hdr, "\n", 1)) { free(out_hdr.b); return false; }
    }
    hp = nl ? nl + 1 : hend_ptr;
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
  *status_out = (uint32_t)status;
  *env_out = out_hdr.b ? out_hdr.b : strdup("\n");
  *env_len_out = out_hdr.len;
  return true;
}

typedef struct {
  bool https;
  char host[256];
  char host_hdr[272];
  int port;
  char *path;
} ParsedUrl;

static bool parse_url(const char *u, ParsedUrl *out) {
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
  char raw[];
} HttpJob;

static void emit_err(uint32_t req_id, const char *msg) {
  const char *m = msg ? msg : "网络请求失败";
  host_emit(EV_REPLY, req_id, 0, m, (uint32_t)strlen(m));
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

  const char *p = nl0 + 1;
  HBuf hdr = {0};
  while (p < end) {
    const char *nl = memchr(p, '\n', (size_t)(end - p));
    const char *le = nl ? nl : end;
    size_t ll = (size_t)(le - p);
    if (ll && p[ll - 1] == '\r') ll--;
    p = nl ? nl + 1 : end;
    if (ll == 0) break;
    hbuf_add(&hdr, p - (nl ? (size_t)(nl - (le - ll)) + 1 : ll), 0);
    hbuf_add(&hdr, le - ll - (ll && (le - ll) < p ? 0 : 0), 0);
    // 直接追加该行与换行
    hbuf_add(&hdr, (nl ? nl : end) - (size_t)(le - (nl ? (le - ll) : (end - ll))), 0);
  }
  // 重新干净扫描首部区
  free(hdr.b);
  hdr = (HBuf){0};
  p = nl0 + 1;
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
typedef BOOL(WINAPI *FnRead)(HINTERNET_K, LPVOID, DWORD, LPDWORD);
typedef BOOL(WINAPI *FnClose)(HINTERNET_K);

static wchar_t *to_wide(const char *u, int len) {
  int n = MultiByteToWideChar(CP_UTF8, 0, u, len, NULL, 0);
  wchar_t *w = malloc(((size_t)(n > 0 ? n : 0) + 1) * sizeof(wchar_t));
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, u, len, w, n);
  w[n > 0 ? n : 0] = 0;
  return w;
}

static unsigned __stdcall http_worker_win(void *arg) {
  HttpJob *j = (HttpJob *)arg;
  char method[32] = {0}, *url = NULL, *hdrs = NULL;
  const char *body = NULL;
  size_t body_len = 0;
  ParsedUrl pu = {0};
  if (!parse_job_envelope(j, method, sizeof method, &url, &hdrs, &body, &body_len) || !parse_url(url, &pu)) {
    uint32_t rid = j->req_id;
    free(url); free(hdrs); free(pu.path); free(j);
    emit_err(rid, "HTTP 请求参数或 URL 格式非法");
    return 0;
  }

  static HMODULE hm;
  static FnOpen pOpen; static FnTimeouts pTimeouts; static FnConnect pConnect; static FnOpenReq pOpenReq;
  static FnAddHdr pAddHdr; static FnSend pSend; static FnRecv pRecv; static FnQueryHdr pQueryHdr;
  static FnRead pRead; static FnClose pClose;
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
      pRead = (FnRead)(void *)GetProcAddress(hm, "WinHttpReadData");
      pClose = (FnClose)(void *)GetProcAddress(hm, "WinHttpCloseHandle");
    }
  }
  if (!pOpen || !pConnect || !pOpenReq || !pSend || !pRecv || !pQueryHdr || !pRead || !pClose) {
    emit_err(j->req_id, "系统 WinHTTP 组件不可用");
    goto out_clean;
  }

  {
    int tms = j->timeout_ms > 0 ? (int)j->timeout_ms : 30000;
    HINTERNET_K hSess = pOpen(L"kuaw/1.0", 4 /* AUTOMATIC_PROXY */, NULL, NULL, 0);
    if (!hSess) hSess = pOpen(L"kuaw/1.0", 0 /* DEFAULT_PROXY */, NULL, NULL, 0);
    if (!hSess) { emit_err(j->req_id, "WinHttpOpen 失败"); goto out_clean; }
    if (pTimeouts) pTimeouts(hSess, tms, tms, tms, tms);

    wchar_t *whost = to_wide(pu.host, -1), *wmeth = to_wide(method, -1), *wpath = to_wide(pu.path, -1);
    HINTERNET_K hConn = pConnect(hSess, whost, (WORD)pu.port, 0);
    HINTERNET_K hReq = hConn ? pOpenReq(hConn, wmeth, wpath, NULL, NULL, NULL, pu.https ? 0x00800000u : 0u) : NULL;
    free(whost); free(wmeth); free(wpath);
    if (!hReq) {
      if (hConn) pClose(hConn);
      pClose(hSess);
      emit_err(j->req_id, "连接目标主机失败");
      goto out_clean;
    }
    if (hdrs && hdrs[0] && pAddHdr) {
      wchar_t *whdr = to_wide(hdrs, -1);
      pAddHdr(hReq, whdr, (DWORD)-1, 0x20000000u | 0x80000000u);
      free(whdr);
    }
    BOOL ok = pSend(hReq, NULL, 0, (LPVOID)body, (DWORD)body_len, (DWORD)body_len, 0) && pRecv(hReq, NULL);
    if (!ok) {
      pClose(hReq); pClose(hConn); pClose(hSess);
      emit_err(j->req_id, "HTTP 发送或握手失败");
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
    hbuf_add(&env, "\n", 1);

    char chunk[16384];
    DWORD got = 0;
    while (pRead(hReq, chunk, sizeof chunk, &got) && got > 0) {
      if (!hbuf_add(&env, chunk, got)) break;
      got = 0;
    }
    pClose(hReq); pClose(hConn); pClose(hSess);
    host_emit(EV_REPLY, j->req_id, status ? (uint32_t)status : 200u, env.b ? env.b : "\n", (uint32_t)env.len);
    free(env.b);
  }

out_clean:
  free(url); free(hdrs); free(pu.path); free(j);
  return 0;
}

void kuaw_http_async(uint32_t req_id, uint32_t timeout_ms, const char *s, uint32_t len) {
  HttpJob *j = malloc(sizeof *j + len + 1);
  j->req_id = req_id;
  j->timeout_ms = timeout_ms;
  j->len = len;
  if (len && s) memcpy(j->raw, s, len);
  j->raw[len] = 0;
  uintptr_t th = _beginthreadex(NULL, 0, http_worker_win, j, 0, NULL);
  if (th) CloseHandle((HANDLE)th);
  else { free(j); emit_err(req_id, "创建网络线程失败"); }
}

#else
#include <dlfcn.h>
#include <errno.h>
#include <netdb.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

// ---------- libcurl 动态绑定（仅 HTTPS 或系统存在 libcurl 时按需 dlopen，零编译期依赖）----------
typedef struct {
  void *(*easy_init)(void);
  int (*easy_setopt)(void *, int, ...);
  int (*easy_perform)(void *);
  int (*easy_getinfo)(void *, int, ...);
  void (*easy_cleanup)(void *);
  const char *(*easy_strerror)(int);
  void *(*slist_append)(void *, const char *);
  void (*slist_free_all)(void *);
} CurlApi;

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
  g_curl_ok = g_curl.easy_init && g_curl.easy_setopt && g_curl.easy_perform &&
              g_curl.easy_getinfo && g_curl.easy_cleanup && g_curl.slist_append && g_curl.slist_free_all;
}

static size_t curl_write_body(char *ptr, size_t sz, size_t nm, void *ud) {
  size_t tot = sz * nm;
  return hbuf_add((HBuf *)ud, ptr, tot) ? tot : 0;
}
static size_t curl_write_hdr(char *ptr, size_t sz, size_t nm, void *ud) {
  size_t tot = sz * nm;
  HBuf *hb = (HBuf *)ud;
  if (tot >= 5 && !memcmp(ptr, "HTTP/", 5)) {
    hb->len = 0; // 发生重定向时只保留最终响应头
    if (hb->b) hb->b[0] = 0;
    return tot;
  }
  size_t len = tot;
  while (len > 0 && (ptr[len - 1] == '\r' || ptr[len - 1] == '\n')) len--;
  if (len > 0 && memchr(ptr, ':', len)) {
    if (!hbuf_add(hb, ptr, len) || !hbuf_add(hb, "\n", 1)) return 0;
  }
  return tot;
}

static bool run_via_curl(uint32_t req_id, uint32_t timeout_ms, const char *method, const char *url,
                         const char *hdrs, const char *body, size_t body_len) {
  pthread_once(&g_curl_once, load_curl_once);
  if (!g_curl_ok) return false;
  void *ez = g_curl.easy_init();
  if (!ez) return false;

  HBuf rhdr = {0}, rbody = {0};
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
  long tms = timeout_ms > 0 ? (long)timeout_ms : 30000L;
  g_curl.easy_setopt(ez, 10002 /* CURLOPT_URL */, url);
  g_curl.easy_setopt(ez, 99 /* CURLOPT_NOSIGNAL */, 1L);
  g_curl.easy_setopt(ez, 52 /* CURLOPT_FOLLOWLOCATION */, 1L);
  g_curl.easy_setopt(ez, 68 /* CURLOPT_MAXREDIRS */, 8L);
  g_curl.easy_setopt(ez, 155 /* CURLOPT_TIMEOUT_MS */, tms);
  g_curl.easy_setopt(ez, 10102 /* CURLOPT_ACCEPT_ENCODING */, "");
  g_curl.easy_setopt(ez, 10036 /* CURLOPT_CUSTOMREQUEST */, method);
  if (!strcmp(method, "HEAD")) g_curl.easy_setopt(ez, 44 /* CURLOPT_NOBODY */, 1L);
  if (slist) g_curl.easy_setopt(ez, 10023 /* CURLOPT_HTTPHEADER */, slist);
  if (body_len > 0 || !strcmp(method, "POST") || !strcmp(method, "PUT") || !strcmp(method, "PATCH")) {
    g_curl.easy_setopt(ez, 10015 /* CURLOPT_POSTFIELDS */, body ? body : "");
    g_curl.easy_setopt(ez, 60 /* CURLOPT_POSTFIELDSIZE */, (long)body_len);
  }
  g_curl.easy_setopt(ez, 20079 /* CURLOPT_HEADERFUNCTION */, curl_write_hdr);
  g_curl.easy_setopt(ez, 10029 /* CURLOPT_HEADERDATA */, &rhdr);
  g_curl.easy_setopt(ez, 20011 /* CURLOPT_WRITEFUNCTION */, curl_write_body);
  g_curl.easy_setopt(ez, 10001 /* CURLOPT_WRITEDATA */, &rbody);

  int rc = g_curl.easy_perform(ez);
  long code = 0;
  if (rc == 0) g_curl.easy_getinfo(ez, 0x200002 /* CURLINFO_RESPONSE_CODE */, &code);
  if (slist) g_curl.slist_free_all(slist);
  g_curl.easy_cleanup(ez);

  if (rc != 0) {
    const char *em = g_curl.easy_strerror ? g_curl.easy_strerror(rc) : "HTTPS 请求失败";
    emit_err(req_id, em);
  } else {
    HBuf env = {0};
    if (rhdr.len) hbuf_add(&env, rhdr.b, rhdr.len);
    hbuf_add(&env, "\n", 1);
    if (rbody.len) hbuf_add(&env, rbody.b, rbody.len);
    host_emit(EV_REPLY, req_id, code > 0 ? (uint32_t)code : 200u, env.b ? env.b : "\n", (uint32_t)env.len);
    free(env.b);
  }
  free(rhdr.b);
  free(rbody.b);
  return true;
}

// ---------- 纯 C11 POSIX 套接字 HTTP/1.1 客户端（零外部库，完整支持 Content-Length 与 chunked）----------
static void run_via_posix_socket(uint32_t req_id, uint32_t timeout_ms, const char *method, const ParsedUrl *pu,
                                 const char *hdrs, const char *body, size_t body_len) {
  char port_str[16];
  snprintf(port_str, sizeof port_str, "%d", pu->port);
  struct addrinfo hints = {0}, *res = NULL;
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(pu->host, port_str, &hints, &res) != 0 || !res) {
    emit_err(req_id, "DNS 解析或地址无效");
    return;
  }

  int fd = -1;
  uint32_t tms = timeout_ms > 0 ? timeout_ms : 30000u;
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
    if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
    close(fd);
    fd = -1;
  }
  freeaddrinfo(res);
  if (fd < 0) {
    emit_err(req_id, "连接目标服务器被拒绝或超时");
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
    ssize_t w = send(fd, req.b + sent, req.len - sent, send_flags);
    if (w <= 0) {
      if (w < 0 && errno == EINTR) continue;
      free(req.b);
      close(fd);
      emit_err(req_id, "发送 HTTP 请求失败");
      return;
    }
    sent += (size_t)w;
  }
  free(req.b);

  HBuf raw = {0};
  char buf[16384];
  for (;;) {
    ssize_t r = recv(fd, buf, sizeof buf, 0);
    if (r < 0) {
      if (errno == EINTR) continue;
      free(raw.b);
      close(fd);
      emit_err(req_id, "读取 HTTP 响应超时或中断");
      return;
    }
    if (r == 0) break;
    if (!hbuf_add(&raw, buf, (size_t)r)) {
      free(raw.b);
      close(fd);
      emit_err(req_id, "HTTP 响应体积超过 32 MB 上限");
      return;
    }
  }
  close(fd);
  if (!raw.b || raw.len < 12) {
    free(raw.b);
    emit_err(req_id, "服务端返回空响应");
    return;
  }

  uint32_t status = 0;
  char *env = NULL;
  size_t env_len = 0;
  bool parsed = kuaw_http_parse_wire(raw.b, raw.len, &status, &env, &env_len);
  free(raw.b);
  if (!parsed) {
    emit_err(req_id, "HTTP 响应头或 chunked 分块格式损坏");
    return;
  }
  host_emit(EV_REPLY, req_id, status, env, (uint32_t)env_len);
  free(env);
}

static void *http_worker_posix(void *arg) {
  HttpJob *j = (HttpJob *)arg;
  char method[32] = {0}, *url = NULL, *hdrs = NULL;
  const char *body = NULL;
  size_t body_len = 0;
  ParsedUrl pu = {0};
  if (!parse_job_envelope(j, method, sizeof method, &url, &hdrs, &body, &body_len) || !parse_url(url, &pu)) {
    emit_err(j->req_id, "HTTP 请求参数或 URL 格式非法");
    free(url); free(hdrs); free(pu.path); free(j);
    return NULL;
  }
  if (pu.https) {
    if (!run_via_curl(j->req_id, j->timeout_ms, method, url, hdrs, body, body_len)) {
      emit_err(j->req_id, "当前环境缺少系统 libcurl.so.4，无法建立 TLS 连接");
    }
  } else {
    run_via_posix_socket(j->req_id, j->timeout_ms, method, &pu, hdrs, body, body_len);
  }
  free(url);
  free(hdrs);
  free(pu.path);
  free(j);
  return NULL;
}

void kuaw_http_async(uint32_t req_id, uint32_t timeout_ms, const char *s, uint32_t len) {
  HttpJob *j = malloc(sizeof *j + len + 1);
  j->req_id = req_id;
  j->timeout_ms = timeout_ms;
  j->len = len;
  if (len && s) memcpy(j->raw, s, len);
  j->raw[len] = 0;
  pthread_t t;
  if (pthread_create(&t, NULL, http_worker_posix, j) == 0) pthread_detach(t);
  else { free(j); emit_err(req_id, "创建网络线程失败"); }
}
#endif
