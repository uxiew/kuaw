// 零第三方解码库膨胀的跨平台图像载荷加载、RFC 4648 Base64 解码、头部固有尺寸嗅探与 object-fit 几何计算器（native/core/image.c）。
// 仅负责将 data:image/...;base64,... 或本地文件路径装载为受控内存字节块，并从 PNG / JPEG / GIF / WebP / BMP / ICO 头部
// O(1) 提取固有像素宽高供 Yoga 排版保持纵横比；真正的像素解码完全交由各操作系统内置图形栈（ImageIO / WIC / GdkPixbuf / BitmapFactory）。
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "internal.h"
#include <ctype.h>
#include <stdio.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#define KUAW_MAX_IMAGE_BYTES (32u << 20)
#define KUAW_MAX_IMAGE_DIM   32768u

static uint16_t rd_be16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static uint32_t rd_be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static uint16_t rd_le16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t rd_le24(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16); }
static uint32_t rd_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t commit_dim(uint8_t fmt, uint32_t w, uint32_t h, uint16_t *wo, uint16_t *ho) {
  if (!w || !h || w > KUAW_MAX_IMAGE_DIM || h > KUAW_MAX_IMAGE_DIM) return IMG_FMT_NONE;
  if (wo) *wo = (uint16_t)w;
  if (ho) *ho = (uint16_t)h;
  return fmt;
}

uint8_t kuaw_image_sniff(const uint8_t *b, size_t n, uint16_t *wo, uint16_t *ho) {
  if (wo) *wo = 0;
  if (ho) *ho = 0;
  if (!b || n < 10) return IMG_FMT_NONE;

  // 1. PNG (8B signature + IHDR chunk)
  static const uint8_t kPng[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
  if (n >= 24 && !memcmp(b, kPng, 8) && !memcmp(b + 12, "IHDR", 4)) {
    return commit_dim(IMG_FMT_PNG, rd_be32(b + 16), rd_be32(b + 20), wo, ho);
  }

  // 2. GIF87a / GIF89a
  if (!memcmp(b, "GIF87a", 6) || !memcmp(b, "GIF89a", 6)) {
    return commit_dim(IMG_FMT_GIF, rd_le16(b + 6), rd_le16(b + 8), wo, ho);
  }

  // 3. WebP (RIFF....WEBP + VP8 / VP8L / VP8X)
  if (n >= 25 && !memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WEBP", 4)) {
    if (n >= 30 && !memcmp(b + 12, "VP8 ", 4) && b[23] == 0x9d && b[24] == 0x01 && b[25] == 0x2a) {
      return commit_dim(IMG_FMT_WEBP, rd_le16(b + 26) & 0x3fffu, rd_le16(b + 28) & 0x3fffu, wo, ho);
    }
    if (!memcmp(b + 12, "VP8L", 4) && b[20] == 0x2f) {
      uint32_t bits = rd_le32(b + 21);
      return commit_dim(IMG_FMT_WEBP, (bits & 0x3fffu) + 1u, ((bits >> 14) & 0x3fffu) + 1u, wo, ho);
    }
    if (n >= 30 && !memcmp(b + 12, "VP8X", 4)) {
      return commit_dim(IMG_FMT_WEBP, rd_le24(b + 24) + 1u, rd_le24(b + 27) + 1u, wo, ho);
    }
  }

  // 4. BMP (BITMAPCOREHEADER 12B / BITMAPINFOHEADER >= 40B)
  if (n >= 26 && b[0] == 'B' && b[1] == 'M') {
    uint32_t hsz = rd_le32(b + 14);
    if (hsz == 12) return commit_dim(IMG_FMT_BMP, rd_le16(b + 18), rd_le16(b + 20), wo, ho);
    if (hsz >= 40) {
      int32_t sw = (int32_t)rd_le32(b + 18), sh = (int32_t)rd_le32(b + 22);
      uint32_t uw = sw > 0 ? (uint32_t)sw : 0u;
      uint32_t uh = sh < 0 ? (uint32_t)(-(int64_t)sh) : (uint32_t)sh;
      return commit_dim(IMG_FMT_BMP, uw, uh, wo, ho);
    }
  }

  // 5. JPEG (FF D8 ... SOF0..SOF15 排除 DHT C4 / JPG C8 / DAC CC)
  if (b[0] == 0xff && b[1] == 0xd8) {
    size_t i = 2;
    while (i + 3 < n) {
      if (b[i] != 0xff) { i++; continue; }
      while (i < n && b[i] == 0xff) i++;
      if (i >= n) break;
      uint8_t m = b[i++];
      if (m == 0xd9 || m == 0xda) break;
      if (m == 0x01 || (m >= 0xd0 && m <= 0xd8)) continue;
      if (i + 2 > n) break;
      uint16_t slen = rd_be16(b + i);
      if (slen < 2 || i + slen > n) break;
      if (m >= 0xc0 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc) {
        if (slen < 7) break;
        return commit_dim(IMG_FMT_JPEG, rd_be16(b + i + 5), rd_be16(b + i + 3), wo, ho);
      }
      i += slen;
    }
  }

  // 6. ICO (00 00 01 00 + count >= 1)
  if (n >= 22 && b[0] == 0 && b[1] == 0 && b[2] == 1 && b[3] == 0 && rd_le16(b + 4) >= 1) {
    uint32_t w = b[6] ? b[6] : 256u, h = b[7] ? b[7] : 256u;
    return commit_dim(IMG_FMT_ICO, w, h, wo, ho);
  }
  return IMG_FMT_NONE;
}

static int b64_val(uint8_t c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

bool kuaw_base64_decode(const char *src, size_t len, uint8_t **out_buf, uint32_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  if (!src || !len) return false;
  size_t cap = (len / 4 + 1) * 3;
  if (cap > KUAW_MAX_IMAGE_BYTES + 16) return false;
  uint8_t *dst = malloc(cap ? cap : 1);
  if (!dst) return false;
  uint32_t acc = 0, bits = 0, o = 0;
  bool pad_seen = false;
  for (size_t i = 0; i < len; i++) {
    uint8_t c = (uint8_t)src[i];
    if (c <= 32) continue;
    if (c == '=') { pad_seen = true; continue; }
    if (pad_seen) { free(dst); return false; }
    int v = b64_val(c);
    if (v < 0) { free(dst); return false; }
    acc = (acc << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (o >= KUAW_MAX_IMAGE_BYTES) { free(dst); return false; }
      dst[o++] = (uint8_t)((acc >> bits) & 0xffu);
    }
  }
  if (!o || bits >= 6) { free(dst); return false; }
  *out_buf = dst;
  *out_len = o;
  return true;
}

static int hex_nibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static bool decode_data_uri(const char *s, uint32_t len, uint8_t **out_buf, uint32_t *out_len) {
  const char *comma = memchr(s, ',', len);
  if (!comma) return false;
  size_t meta_len = (size_t)(comma - s);
  const char *body = comma + 1;
  size_t body_len = len - meta_len - 1;
  bool is_b64 = false;
  for (size_t i = 5; i + 7 <= meta_len; i++) {
    if (s[i] == ';' && tolower((uint8_t)s[i + 1]) == 'b' && tolower((uint8_t)s[i + 2]) == 'a' &&
        tolower((uint8_t)s[i + 3]) == 's' && tolower((uint8_t)s[i + 4]) == 'e' && s[i + 5] == '6' && s[i + 6] == '4') {
      is_b64 = true;
      break;
    }
  }
  if (is_b64) return kuaw_base64_decode(body, body_len, out_buf, out_len);
  if (!body_len || body_len > KUAW_MAX_IMAGE_BYTES) return false;
  uint8_t *dst = malloc(body_len);
  if (!dst) return false;
  uint32_t o = 0;
  for (size_t i = 0; i < body_len; i++) {
    if (body[i] == '%' && i + 2 < body_len) {
      int hi = hex_nibble(body[i + 1]), lo = hex_nibble(body[i + 2]);
      if (hi >= 0 && lo >= 0) {
        dst[o++] = (uint8_t)((hi << 4) | lo);
        i += 2;
        continue;
      }
    }
    dst[o++] = (uint8_t)body[i];
  }
  if (!o) { free(dst); return false; }
  *out_buf = dst;
  *out_len = o;
  return true;
}

static bool looks_like_file_path(const char *s, uint32_t len) {
  if (!len || len >= 4096 || memchr(s, 0, len)) return false;
  if (s[0] == '/' || s[0] == '\\' || s[0] == '.') return true;
  if (len >= 3 && isalpha((uint8_t)s[0]) && s[1] == ':' && (s[2] == '\\' || s[2] == '/')) return true;
  return memchr(s, '/', len) != NULL || memchr(s, '\\', len) != NULL;
}

static bool read_local_image(const char *s, uint32_t len, uint8_t **out_buf, uint32_t *out_len) {
  if (len >= 7 && tolower((uint8_t)s[0]) == 'f' && tolower((uint8_t)s[1]) == 'i' &&
      tolower((uint8_t)s[2]) == 'l' && tolower((uint8_t)s[3]) == 'e' && s[4] == ':' && s[5] == '/' && s[6] == '/') {
    s += 7;
    len -= 7;
#ifdef _WIN32
    if (len >= 3 && s[0] == '/' && isalpha((uint8_t)s[1]) && s[2] == ':') { s++; len--; }
#endif
  }
  if (!looks_like_file_path(s, len)) return false;
  char path[4096];
  memcpy(path, s, len);
  path[len] = 0;
  FILE *fp = NULL;
#ifdef _WIN32
  int wn = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
  if (wn > 0 && wn < 4096) {
    wchar_t wpath[4096];
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wn);
    fp = _wfopen(wpath, L"rb");
  }
#else
  fp = fopen(path, "rb");
#endif
  if (!fp) return false;
  if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return false; }
  long sz = ftell(fp);
  if (sz <= 0 || (uint64_t)sz > KUAW_MAX_IMAGE_BYTES || fseek(fp, 0, SEEK_SET) != 0) {
    fclose(fp);
    return false;
  }
  uint8_t *buf = malloc((size_t)sz);
  if (!buf) { fclose(fp); return false; }
  size_t got = fread(buf, 1, (size_t)sz, fp);
  fclose(fp);
  if (got != (size_t)sz) { free(buf); return false; }
  *out_buf = buf;
  *out_len = (uint32_t)got;
  return true;
}

Img *image_load(const char *src, uint32_t len, uint8_t fit, float fb_w, float fb_h, uint32_t prev_rev) {
  Img *im = calloc(1, sizeof(Img));
  if (!im) return NULL;
  im->fit = fit <= IMG_FIT_FILL ? fit : IMG_FIT_CONTAIN;
  im->rev = prev_rev + 1u ? prev_rev + 1u : 1u;
  if (fb_w >= 1.f && fb_w <= (float)KUAW_MAX_IMAGE_DIM) im->nat_w = (uint16_t)lroundf(fb_w);
  if (fb_h >= 1.f && fb_h <= (float)KUAW_MAX_IMAGE_DIM) im->nat_h = (uint16_t)lroundf(fb_h);
  if (!src || !len) return im;

  bool is_data = len >= 5 && tolower((uint8_t)src[0]) == 'd' && tolower((uint8_t)src[1]) == 'a' &&
                 tolower((uint8_t)src[2]) == 't' && tolower((uint8_t)src[3]) == 'a' && src[4] == ':';
  uint8_t *bytes = NULL;
  uint32_t nbytes = 0;
  bool ok = is_data ? decode_data_uri(src, len, &bytes, &nbytes) : read_local_image(src, len, &bytes, &nbytes);
  if (ok && bytes && nbytes) {
    uint16_t sw = 0, sh = 0;
    im->fmt = kuaw_image_sniff(bytes, nbytes, &sw, &sh);
    if (sw > 0 && sh > 0) {
      im->nat_w = sw;
      im->nat_h = sh;
    }
    im->data = bytes;
    im->size = nbytes;
  }
  return im;
}

void image_free(Img *im) {
  if (!im) return;
  free(im->data);
  free(im);
}

void core_image_fit_rect(uint8_t fit, float box_w, float box_h, float nat_w, float nat_h, float dst[4]) {
  if (box_w <= 0.f || box_h <= 0.f) {
    dst[0] = dst[1] = dst[2] = dst[3] = 0.f;
    return;
  }
  if (fit == IMG_FIT_FILL || nat_w <= 0.f || nat_h <= 0.f) {
    dst[0] = 0.f;
    dst[1] = 0.f;
    dst[2] = box_w;
    dst[3] = box_h;
    return;
  }
  float sx = box_w / nat_w, sy = box_h / nat_h;
  float sc = (fit == IMG_FIT_COVER) ? fmaxf(sx, sy) : fminf(sx, sy);
  float dw = nat_w * sc, dh = nat_h * sc;
  dst[0] = (box_w - dw) * 0.5f;
  dst[1] = (box_h - dh) * 0.5f;
  dst[2] = dw;
  dst[3] = dh;
}
