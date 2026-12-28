// 解 deflate（zip、gzip 里的那种压缩）。应用的 JS 压着放进程序，每个应用省一百多 KB。
// 数据是我们自己压的，但照样处处查越界：程序文件可能下载坏了。
#include "internal.h"

typedef struct {
  const uint8_t *p, *end;
  uint32_t buf, cnt;
  bool bad;
} In;
typedef struct { uint16_t count[16], sym[288]; } Huff; // 每种码长有几个，按码从小到大排的符号

static uint32_t bits(In *s, uint32_t n) { // n 最大 13
  while (s->cnt < n) {
    if (s->p == s->end) {
      s->bad = true;
      return 0;
    }
    s->buf |= (uint32_t)*s->p++ << s->cnt;
    s->cnt += 8;
  }
  uint32_t v = s->buf & ((1u << n) - 1);
  s->buf >>= n;
  s->cnt -= n;
  return v;
}
static bool build(Huff *h, const uint8_t *len, uint32_t n) {
  uint16_t at[16] = {0};
  int left = 1;
  memset(h->count, 0, sizeof h->count);
  for (uint32_t i = 0; i < n; i++) h->count[len[i]]++;
  for (int i = 1; i < 16; i++) {
    left = left * 2 - h->count[i];
    if (left < 0) return false; // 码比位置还多
    at[i] = (uint16_t)(at[i - 1] + (i > 1 ? h->count[i - 1] : 0));
  }
  for (uint32_t i = 0; i < n; i++)
    if (len[i]) h->sym[at[len[i]]++] = (uint16_t)i;
  h->count[0] = 0;
  return true;
}
static uint32_t decode(In *s, const Huff *h) {
  uint32_t code = 0, first = 0, at = 0;
  for (int i = 1; i < 16 && !s->bad; i++) {
    code |= bits(s, 1);
    uint32_t c = h->count[i];
    if (code < first + c) return h->sym[at + code - first];
    at += c;
    first = (first + c) << 1;
    code <<= 1;
  }
  s->bad = true;
  return 0;
}
static bool tables(In *s, Huff *lit, Huff *dist) { // 动态码表：码长本身又压过一遍
  static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
  uint8_t len[320] = {0};
  uint32_t nl = bits(s, 5) + 257, nd = bits(s, 5) + 1, nc = bits(s, 4) + 4, i = 0;
  for (; i < nc; i++) len[order[i]] = (uint8_t)bits(s, 3);
  if (nl > 286 || nd > 30 || !build(lit, len, 19)) return false;
  memset(len, 0, sizeof len);
  for (i = 0; i < nl + nd;) {
    uint32_t v = decode(s, lit), n = 1;
    if (v == 16) {
      if (!i) return false;
      v = len[i - 1];
      n = 3 + bits(s, 2);
    } else if (v == 17) v = 0, n = 3 + bits(s, 3);
    else if (v == 18) v = 0, n = 11 + bits(s, 7);
    if (s->bad || i + n > nl + nd) return false;
    while (n--) len[i++] = (uint8_t)v;
  }
  return build(lit, len, nl) && build(dist, len + nl, nd);
}
bool kuaw_inflate(const uint8_t *src, size_t n, uint8_t *dst, size_t want) {
  static const uint16_t LB[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
  static const uint16_t DB[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
  In s = {src, src + n, 0, 0, false};
  size_t o = 0;
  for (bool last = false; !last;) {
    last = bits(&s, 1);
    uint32_t type = bits(&s, 2);
    if (s.bad || type == 3) return false;
    if (type == 0) { // 原样存的一段
      s.buf = s.cnt = 0;
      if (s.end - s.p < 4) return false;
      uint32_t len = s.p[0] | (uint32_t)s.p[1] << 8, inv = s.p[2] | (uint32_t)s.p[3] << 8;
      s.p += 4;
      if (len != (~inv & 0xffffu) || (size_t)(s.end - s.p) < len || want - o < len) return false;
      memcpy(dst + o, s.p, len);
      s.p += len;
      o += len;
      continue;
    }
    Huff lit, dist;
    if (type == 2) {
      if (!tables(&s, &lit, &dist)) return false;
    } else {
      uint8_t len[320];
      for (int i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
      memset(len + 288, 5, 32);
      build(&lit, len, 288);
      build(&dist, len + 288, 30);
    }
    for (;;) {
      uint32_t v = decode(&s, &lit);
      if (s.bad) return false;
      if (v == 256) break;
      if (v < 256) {
        if (o == want) return false;
        dst[o++] = (uint8_t)v;
        continue;
      }
      if ((v -= 257) > 28) return false;
      uint32_t len = LB[v] + (v < 8 || v == 28 ? 0 : bits(&s, (v - 4) >> 2)), d = decode(&s, &dist);
      if (s.bad || d > 29) return false;
      uint32_t back = DB[d] + (d < 4 ? 0 : bits(&s, (d - 2) >> 1));
      if (s.bad || back > o || want - o < len) return false;
      for (; len--; o++) dst[o] = dst[o - back]; // 可能和自己重叠，只能一个个抄
    }
  }
  return o == want;
}
// 程序里的 JS：1 个字节的 1，4 个字节的原长度，后面是压缩数据（packages/cli/src/payload.ts 写的）。
// 返回带 '\0' 结尾的源码，调用方 free；坏了返回 NULL
char *kuaw_unpack_js(const uint8_t *b, size_t n, size_t *len) {
  uint32_t raw = 0;
  if (n < 6 || b[0] != 1) return NULL;
  memcpy(&raw, b + 1, 4);
  char *s = raw && raw <= (64u << 20) ? malloc((size_t)raw + 1) : NULL;
  if (!s) return NULL;
  if (!kuaw_inflate(b + 5, n - 5, (uint8_t *)s, raw)) {
    free(s);
    return NULL;
  }
  s[raw] = 0;
  *len = raw;
  return s;
}
