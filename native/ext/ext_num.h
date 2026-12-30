// 独立动态插件通用的区域无关（Locale-free）数值解析、格式化、轻量 JSON 读取与跨平台互斥锁辅助头：
// - 严禁调用随 LC_NUMERIC 变化的 printf("%f") / strtod / atof（通过 tests/hygiene.mjs 静态门禁）；
// - 零宿主反向符号依赖，可在 macOS (.dylib)、Windows (.dll)、Linux (.so)、iOS/Android 插件中直接内联。
#pragma once
#include "kuaw_ext.h"
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
typedef SRWLOCK ExtMu;
#define EXT_MU_INIT SRWLOCK_INIT
static inline void ext_mu_lock(ExtMu *m) { AcquireSRWLockExclusive(m); }
static inline void ext_mu_unlock(ExtMu *m) { ReleaseSRWLockExclusive(m); }
#else
#include <pthread.h>
typedef pthread_mutex_t ExtMu;
#define EXT_MU_INIT PTHREAD_MUTEX_INITIALIZER
static inline void ext_mu_lock(ExtMu *m) { pthread_mutex_lock(m); }
static inline void ext_mu_unlock(ExtMu *m) { pthread_mutex_unlock(m); }
#endif

static inline bool ext_is_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline double ext_parse_f64(const char *s, const char **out_end) {
  const char *p = s;
  while (p && ext_is_space(*p)) p++;
  if (!p || !*p) {
    if (out_end) *out_end = p;
    return 0.0;
  }
  double sign = 1.0;
  if (*p == '-') { sign = -1.0; p++; }
  else if (*p == '+') p++;
  double val = 0.0;
  bool any = false;
  while (*p >= '0' && *p <= '9') {
    val = val * 10.0 + (double)(*p - '0');
    p++;
    any = true;
  }
  if (*p == '.') {
    p++;
    double frac = 0.1;
    while (*p >= '0' && *p <= '9') {
      val += (double)(*p - '0') * frac;
      frac *= 0.1;
      p++;
      any = true;
    }
  }
  if (!any) {
    if (out_end) *out_end = s;
    return 0.0;
  }
  if (*p == 'e' || *p == 'E') {
    const char *ep = p + 1;
    int esign = 1;
    if (*ep == '-') { esign = -1; ep++; }
    else if (*ep == '+') ep++;
    if (*ep >= '0' && *ep <= '9') {
      int exp_v = 0;
      while (*ep >= '0' && *ep <= '9') {
        if (exp_v < 1000) exp_v = exp_v * 10 + (*ep - '0');
        ep++;
      }
      p = ep;
      val *= pow(10.0, (double)(esign * exp_v));
    }
  }
  if (out_end) *out_end = p;
  return sign * val;
}

static inline size_t ext_fmt_f64(char *buf, size_t cap, double x, uint32_t decimals) {
  if (!buf || !cap) return 0;
  if (!isfinite(x)) {
    if (cap < 5) { buf[0] = 0; return 0; }
    memcpy(buf, "null", 5);
    return 4;
  }
  if (decimals > 6) decimals = 6;
  static const double kScale[7] = {1.0, 10.0, 100.0, 1000.0, 10000.0, 100000.0, 1000000.0};
  bool neg = x < 0.0;
  double ax = fabs(x);
  if (ax > 9e14) ax = 9e14;
  uint64_t m = (uint64_t)llrint(ax * kScale[decimals]);
  uint64_t m0 = m;
  char rev[32];
  uint32_t k = 0;
  do {
    if (decimals && k == decimals) rev[k++] = '.';
    rev[k++] = (char)('0' + (m % 10u));
    m /= 10u;
  } while (m || k <= decimals + (decimals != 0));
  size_t out = 0;
  if (neg && m0 != 0) {
    if (out + 1 >= cap) { buf[0] = 0; return 0; }
    buf[out++] = '-';
  }
  while (k) {
    if (out + 1 >= cap) { buf[0] = 0; return 0; }
    buf[out++] = rev[--k];
  }
  buf[out] = 0;
  return out;
}

static inline const char *ext_json_find_key(const char *json, const char *key) {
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
        while (ext_is_space(*c)) c++;
        if (*c == ':') {
          c++;
          while (ext_is_space(*c)) c++;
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

static inline int64_t ext_json_i64(const char *json, const char *key, int64_t def_val) {
  const char *v = ext_json_find_key(json, key);
  if (!v) return def_val;
  const char *end = NULL;
  double d = ext_parse_f64(v, &end);
  return end != v ? (int64_t)llround(d) : def_val;
}

static inline double ext_json_f64(const char *json, const char *key, double def_val) {
  const char *v = ext_json_find_key(json, key);
  if (!v) return def_val;
  const char *end = NULL;
  double d = ext_parse_f64(v, &end);
  return end != v ? d : def_val;
}

static inline bool ext_json_bool(const char *json, const char *key, bool def_val) {
  const char *v = ext_json_find_key(json, key);
  if (!v) return def_val;
  if (strncmp(v, "true", 4) == 0) return true;
  if (strncmp(v, "false", 5) == 0) return false;
  return def_val;
}

static inline int ext_hex_nibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static inline bool ext_read_u16_hex(const char *p, uint32_t *out_u16) {
  uint32_t v = 0;
  for (int i = 0; i < 4; i++) {
    int d = ext_hex_nibble(p[i]);
    if (d < 0) return false;
    v = (v << 4) | (uint32_t)d;
  }
  *out_u16 = v;
  return true;
}

static inline char *ext_json_str_alloc(const char *json, const char *key, size_t *out_len) {
  if (out_len) *out_len = 0;
  const char *v = ext_json_find_key(json, key);
  if (!v || *v != '"') return NULL;
  v++;
  size_t cap = 64, len = 0;
  char *buf = (char *)malloc(cap);
  if (!buf) return NULL;
  while (*v && *v != '"') {
    if (len + 6 >= cap) {
      cap *= 2;
      char *nb = (char *)realloc(buf, cap);
      if (!nb) { free(buf); return NULL; }
      buf = nb;
    }
    char ch = *v++;
    if (ch == '\\' && *v) {
      char e = *v++;
      if (e == 'u') {
        uint32_t cp = 0;
        if (ext_read_u16_hex(v, &cp)) {
          v += 4;
          if (cp >= 0xD800u && cp <= 0xDBFFu && v[0] == '\\' && v[1] == 'u') {
            uint32_t lo = 0;
            if (ext_read_u16_hex(v + 2, &lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
              v += 6;
              cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
            }
          }
          if (cp < 0x80u) {
            buf[len++] = (char)cp;
          } else if (cp < 0x800u) {
            buf[len++] = (char)(0xC0u | (cp >> 6));
            buf[len++] = (char)(0x80u | (cp & 0x3Fu));
          } else if (cp < 0x10000u) {
            buf[len++] = (char)(0xE0u | (cp >> 12));
            buf[len++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            buf[len++] = (char)(0x80u | (cp & 0x3Fu));
          } else {
            buf[len++] = (char)(0xF0u | (cp >> 18));
            buf[len++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            buf[len++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            buf[len++] = (char)(0x80u | (cp & 0x3Fu));
          }
          continue;
        }
      }
      switch (e) {
        case 'n': ch = '\n'; break;
        case 'r': ch = '\r'; break;
        case 't': ch = '\t'; break;
        case 'b': ch = '\b'; break;
        case 'f': ch = '\f'; break;
        case '"': ch = '"'; break;
        case '\\': ch = '\\'; break;
        case '/': ch = '/'; break;
        default: ch = e; break;
      }
    }
    buf[len++] = ch;
  }
  buf[len] = 0;
  if (out_len) *out_len = len;
  return buf;
}

typedef struct {
  char *b;
  size_t len;
  size_t cap;
} ExtStr;

static inline void ext_str_free(ExtStr *s) {
  free(s->b);
  s->b = NULL;
  s->len = s->cap = 0;
}

static inline bool ext_str_reserve(ExtStr *s, size_t extra) {
  if (s->len + extra + 1 <= s->cap) return true;
  size_t nc = s->cap ? s->cap * 2 : 256;
  while (nc < s->len + extra + 1) nc *= 2;
  char *nb = (char *)realloc(s->b, nc);
  if (!nb) return false;
  s->b = nb;
  s->cap = nc;
  return true;
}

static inline void ext_str_add_n(ExtStr *s, const char *p, size_t n) {
  if (!n || !p || !ext_str_reserve(s, n)) return;
  memcpy(s->b + s->len, p, n);
  s->len += n;
  s->b[s->len] = 0;
}

static inline void ext_str_add(ExtStr *s, const char *p) {
  if (p) ext_str_add_n(s, p, strlen(p));
}

static inline void ext_str_add_ch(ExtStr *s, char c) {
  if (!ext_str_reserve(s, 1)) return;
  s->b[s->len++] = c;
  s->b[s->len] = 0;
}

static inline void ext_str_add_i64(ExtStr *s, int64_t v) {
  char tmp[32];
  int n = snprintf(tmp, sizeof tmp, "%lld", (long long)v);
  if (n > 0) ext_str_add_n(s, tmp, (size_t)n);
}

static inline void ext_str_add_f64(ExtStr *s, double v, uint32_t dec) {
  char tmp[32];
  size_t n = ext_fmt_f64(tmp, sizeof tmp, v, dec);
  if (n > 0) ext_str_add_n(s, tmp, n);
}

static inline void ext_str_add_json_str_n(ExtStr *s, const char *p, size_t n) {
  ext_str_add_ch(s, '"');
  for (size_t i = 0; i < n; i++) {
    uint8_t c = (uint8_t)p[i];
    if (c == '"') ext_str_add_n(s, "\\\"", 2);
    else if (c == '\\') ext_str_add_n(s, "\\\\", 2);
    else if (c == '\n') ext_str_add_n(s, "\\n", 2);
    else if (c == '\r') ext_str_add_n(s, "\\r", 2);
    else if (c == '\t') ext_str_add_n(s, "\\t", 2);
    else if (c < 0x20) {
      char esc[8];
      snprintf(esc, sizeof esc, "\\u%04x", (unsigned)c);
      ext_str_add_n(s, esc, 6);
    } else {
      ext_str_add_ch(s, (char)c);
    }
  }
  ext_str_add_ch(s, '"');
}

static inline void ext_str_add_json_str(ExtStr *s, const char *p) {
  ext_str_add_json_str_n(s, p ? p : "", p ? strlen(p) : 0);
}
