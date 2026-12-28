// C11 零依赖 SVG 矢量路径编译器：支持完整 W3C SVG Path 语法（M/L/H/V/C/S/Q/T/A/Z，含椭圆弧与二次曲线升阶）
// 以及完整 <svg viewBox="..."> 片段（<path> / <circle> / <rect> / <line> / <polyline> / <polygon>），
// 编译为归一化三次贝塞尔指令流，交由 macOS CoreGraphics 与 Windows Direct2D 光栅化，体积开销 < 8 KB。
#include "kuaw.h"
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SVG_CMDS 8192u
#define PI_F 3.14159265358979323846f
#define KAPPA 0.5522847498f

typedef struct {
  SvgCmd *v;
  uint32_t n, cap;
} Stream;

static bool push_cmd(Stream *st, uint8_t op, float x1, float y1, float x2, float y2, float x, float y) {
  if (st->n >= MAX_SVG_CMDS) return false;
  if (!isfinite(x1) || !isfinite(y1) || !isfinite(x2) || !isfinite(y2) || !isfinite(x) || !isfinite(y)) return false;
  if (st->n == st->cap) {
    uint32_t c = st->cap ? st->cap * 2 : 32;
    if (c > MAX_SVG_CMDS) c = MAX_SVG_CMDS;
    SvgCmd *nv = realloc(st->v, c * sizeof(SvgCmd));
    if (!nv) return false;
    st->v = nv;
    st->cap = c;
  }
  st->v[st->n++] = (SvgCmd){.op = op, .p = {x1, y1, x2, y2, x, y}};
  return true;
}
static bool emit_m(Stream *st, float x, float y) { return push_cmd(st, SVG_M, x, y, 0, 0, x, y); }
static bool emit_l(Stream *st, float x, float y) { return push_cmd(st, SVG_L, x, y, 0, 0, x, y); }
static bool emit_c(Stream *st, float x1, float y1, float x2, float y2, float x, float y) { return push_cmd(st, SVG_C, x1, y1, x2, y2, x, y); }
static bool emit_z(Stream *st) { return push_cmd(st, SVG_Z, 0, 0, 0, 0, 0, 0); }

// W3C SVG 1.1 F.6.5/F.6.6 椭圆弧参数化 → 分段（<= 90°）精确三次贝塞尔逼近
static void emit_arc(Stream *st, float x1, float y1, float rx, float ry, float phi_deg, int fa, int fs, float x2, float y2) {
  rx = fabsf(rx);
  ry = fabsf(ry);
  if (rx < 1e-5f || ry < 1e-5f) {
    emit_l(st, x2, y2);
    return;
  }
  if (fabsf(x1 - x2) < 1e-5f && fabsf(y1 - y2) < 1e-5f) return;
  float phi = phi_deg * (PI_F / 180.f), cp = cosf(phi), sp = sinf(phi);
  float dx = (x1 - x2) * 0.5f, dy = (y1 - y2) * 0.5f;
  float x1p = cp * dx + sp * dy, y1p = -sp * dx + cp * dy;
  float rx2 = rx * rx, ry2 = ry * ry, x1p2 = x1p * x1p, y1p2 = y1p * y1p;
  float lam = x1p2 / rx2 + y1p2 / ry2;
  if (lam > 1.f) {
    float s = sqrtf(lam);
    rx *= s;
    ry *= s;
    rx2 = rx * rx;
    ry2 = ry * ry;
  }
  float num = rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2;
  float den = rx2 * y1p2 + ry2 * x1p2;
  float sq = den > 1e-9f ? sqrtf(fmaxf(0.f, num / den)) : 0.f;
  if (fa == fs) sq = -sq;
  float cxp = sq * (rx * y1p / ry), cyp = sq * (-ry * x1p / rx);
  float cx = cp * cxp - sp * cyp + (x1 + x2) * 0.5f;
  float cy = sp * cxp + cp * cyp + (y1 + y2) * 0.5f;
  float ux = (x1p - cxp) / rx, uy = (y1p - cyp) / ry;
  float vx = (-x1p - cxp) / rx, vy = (-y1p - cyp) / ry;
  float n1 = sqrtf(ux * ux + uy * uy), n2 = sqrtf(vx * vx + vy * vy);
  if (n1 < 1e-7f || n2 < 1e-7f) {
    emit_l(st, x2, y2);
    return;
  }
  float th1 = (uy < 0 ? -1.f : 1.f) * acosf(fminf(1.f, fmaxf(-1.f, ux / n1)));
  float dot = ux * vx + uy * vy;
  float dth = (ux * vy - uy * vx < 0 ? -1.f : 1.f) * acosf(fminf(1.f, fmaxf(-1.f, dot / (n1 * n2))));
  if (!fs && dth > 0) dth -= 2.f * PI_F;
  else if (fs && dth < 0) dth += 2.f * PI_F;
  int segs = (int)ceilf(fabsf(dth) / (PI_F * 0.5f));
  if (segs < 1) segs = 1;
  if (segs > 16) segs = 16;
  float step = dth / (float)segs;
  float k = (4.f / 3.f) * tanf(step * 0.25f);
  for (int i = 0; i < segs; i++) {
    float a0 = th1 + i * step, a1 = a0 + step;
    float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a1), s1 = sinf(a1);
    float p1x = rx * (c0 - k * s0), p1y = ry * (s0 + k * c0);
    float p2x = rx * (c1 + k * s1), p2y = ry * (s1 - k * c1);
    float ex = rx * c1, ey = ry * s1;
    emit_c(st, cx + cp * p1x - sp * p1y, cy + sp * p1x + cp * p1y,
           cx + cp * p2x - sp * p2y, cy + sp * p2x + cp * p2y,
           cx + cp * ex - sp * ey, cy + sp * ex + cp * ey);
  }
}

static void skip_sep(const char **p, const char *end) {
  while (*p < end && ((uint8_t)**p <= ' ' || **p == ',')) (*p)++;
}
// 按 SVG BNF 读取下一个浮点数（正确处理 "10-5.5.25" 这类紧挨负号与第二个小数点的压缩路径）
static bool next_num(const char **p, const char *end, float *out) {
  skip_sep(p, end);
  const char *s = *p;
  if (s >= end) return false;
  const char *q = s;
  if (*q == '+' || *q == '-') q++;
  bool has_digit = false;
  while (q < end && isdigit((uint8_t)*q)) {
    q++;
    has_digit = true;
  }
  if (q < end && *q == '.') {
    q++;
    while (q < end && isdigit((uint8_t)*q)) {
      q++;
      has_digit = true;
    }
  }
  if (!has_digit) return false;
  if (q + 1 < end && (*q == 'e' || *q == 'E')) {
    const char *e = q + 1;
    if (*e == '+' || *e == '-') e++;
    if (e < end && isdigit((uint8_t)*e)) {
      while (e < end && isdigit((uint8_t)*e)) e++;
      q = e;
    }
  }
  char tmp[64];
  size_t l = (size_t)(q - s);
  if (l >= sizeof tmp) l = sizeof tmp - 1;
  memcpy(tmp, s, l);
  tmp[l] = 0;
  *out = (float)kuaw_strtod(tmp, NULL);
  *p = q;
  return isfinite(*out);
}
// SVG 弧命令中的 large-arc-flag 与 sweep-flag 允许写成 "a8 8 0 10-5 5"（单个 '0' 或 '1' 字符紧贴）
static bool next_flag(const char **p, const char *end, int *out) {
  skip_sep(p, end);
  if (*p >= end || (**p != '0' && **p != '1')) return false;
  *out = **p - '0';
  (*p)++;
  return true;
}

static void parse_path_d(Stream *st, const char *s, const char *end) {
  float cx = 0, cy = 0, sx = 0, sy = 0, lcx = 0, lcy = 0;
  char cmd = 0, prev = 0;
  while (s < end && st->n < MAX_SVG_CMDS) {
    skip_sep(&s, end);
    if (s >= end) break;
    if (isalpha((uint8_t)*s)) {
      cmd = *s++;
      if (cmd == 'Z' || cmd == 'z') {
        emit_z(st);
        cx = sx;
        cy = sy;
        lcx = cx;
        lcy = cy;
        prev = cmd;
        cmd = 0;
        continue;
      }
    } else if (!cmd) break;
    bool rel = cmd >= 'a' && cmd <= 'z';
    char u = (char)toupper((uint8_t)cmd);
    float a[6];
    if (u == 'M' || u == 'L' || u == 'T') {
      if (!next_num(&s, end, &a[0]) || !next_num(&s, end, &a[1])) break;
      if (rel) a[0] += cx, a[1] += cy;
      if (u == 'M') {
        emit_m(st, a[0], a[1]);
        sx = cx = a[0];
        sy = cy = a[1];
        cmd = rel ? 'l' : 'L'; // W3C：M 后续坐标对按隐式 L 处理
      } else if (u == 'L') {
        emit_l(st, a[0], a[1]);
        cx = a[0];
        cy = a[1];
      } else {
        float qx = (prev == 'Q' || prev == 'q' || prev == 'T' || prev == 't') ? 2.f * cx - lcx : cx;
        float qy = (prev == 'Q' || prev == 'q' || prev == 'T' || prev == 't') ? 2.f * cy - lcy : cy;
        emit_c(st, cx + (2.f / 3.f) * (qx - cx), cy + (2.f / 3.f) * (qy - cy),
               a[0] + (2.f / 3.f) * (qx - a[0]), a[1] + (2.f / 3.f) * (qy - a[1]), a[0], a[1]);
        lcx = qx;
        lcy = qy;
        cx = a[0];
        cy = a[1];
      }
    } else if (u == 'H' || u == 'V') {
      if (!next_num(&s, end, &a[0])) break;
      if (u == 'H') cx = rel ? cx + a[0] : a[0];
      else cy = rel ? cy + a[0] : a[0];
      emit_l(st, cx, cy);
    } else if (u == 'C') {
      if (!next_num(&s, end, &a[0]) || !next_num(&s, end, &a[1]) || !next_num(&s, end, &a[2]) ||
          !next_num(&s, end, &a[3]) || !next_num(&s, end, &a[4]) || !next_num(&s, end, &a[5])) break;
      if (rel) a[0] += cx, a[1] += cy, a[2] += cx, a[3] += cy, a[4] += cx, a[5] += cy;
      emit_c(st, a[0], a[1], a[2], a[3], a[4], a[5]);
      lcx = a[2];
      lcy = a[3];
      cx = a[4];
      cy = a[5];
    } else if (u == 'S' || u == 'Q') {
      if (!next_num(&s, end, &a[0]) || !next_num(&s, end, &a[1]) || !next_num(&s, end, &a[2]) || !next_num(&s, end, &a[3])) break;
      if (rel) a[0] += cx, a[1] += cy, a[2] += cx, a[3] += cy;
      if (u == 'S') {
        float c1x = (prev == 'C' || prev == 'c' || prev == 'S' || prev == 's') ? 2.f * cx - lcx : cx;
        float c1y = (prev == 'C' || prev == 'c' || prev == 'S' || prev == 's') ? 2.f * cy - lcy : cy;
        emit_c(st, c1x, c1y, a[0], a[1], a[2], a[3]);
        lcx = a[0];
        lcy = a[1];
      } else {
        emit_c(st, cx + (2.f / 3.f) * (a[0] - cx), cy + (2.f / 3.f) * (a[1] - cy),
               a[2] + (2.f / 3.f) * (a[0] - a[2]), a[3] + (2.f / 3.f) * (a[1] - a[3]), a[2], a[3]);
        lcx = a[0];
        lcy = a[1];
      }
      cx = a[2];
      cy = a[3];
    } else if (u == 'A') {
      int fa = 0, fs = 0;
      if (!next_num(&s, end, &a[0]) || !next_num(&s, end, &a[1]) || !next_num(&s, end, &a[2]) ||
          !next_flag(&s, end, &fa) || !next_flag(&s, end, &fs) ||
          !next_num(&s, end, &a[4]) || !next_num(&s, end, &a[5])) break;
      if (rel) a[4] += cx, a[5] += cy;
      emit_arc(st, cx, cy, a[0], a[1], a[2], fa, fs, a[4], a[5]);
      cx = a[4];
      cy = a[5];
    } else break;
    if (u != 'C' && u != 'S' && u != 'Q' && u != 'T') lcx = cx, lcy = cy;
    prev = u;
  }
}

// 在 <tag ...> 区间内查找属性 attr="value" 或 attr='value'
static bool xml_attr(const char *t0, const char *t1, const char *name, const char **v0, const char **v1) {
  size_t nl = strlen(name);
  for (const char *p = t0; p + nl + 2 < t1; p++) {
    if ((p == t0 || isspace((uint8_t)p[-1])) && !memcmp(p, name, nl)) {
      const char *q = p + nl;
      while (q < t1 && isspace((uint8_t)*q)) q++;
      if (q >= t1 || *q != '=') continue;
      q++;
      while (q < t1 && isspace((uint8_t)*q)) q++;
      if (q >= t1 || (*q != '"' && *q != '\'')) continue;
      char quote = *q++;
      const char *e = memchr(q, quote, (size_t)(t1 - q));
      if (!e) return false;
      *v0 = q;
      *v1 = e;
      return true;
    }
  }
  return false;
}
static float xml_num(const char *t0, const char *t1, const char *name, float def) {
  const char *v0, *v1;
  float v = def;
  return xml_attr(t0, t1, name, &v0, &v1) && next_num(&v0, v1, &v) ? v : def;
}

static void add_circle(Stream *st, float cx, float cy, float rx, float ry) {
  if (rx <= 0 || ry <= 0) return;
  float kx = rx * KAPPA, ky = ry * KAPPA;
  emit_m(st, cx + rx, cy);
  emit_c(st, cx + rx, cy + ky, cx + kx, cy + ry, cx, cy + ry);
  emit_c(st, cx - kx, cy + ry, cx - rx, cy + ky, cx - rx, cy);
  emit_c(st, cx - rx, cy - ky, cx - kx, cy - ry, cx, cy - ry);
  emit_c(st, cx + kx, cy - ry, cx + rx, cy - ky, cx + rx, cy);
  emit_z(st);
}
static void add_rect(Stream *st, float x, float y, float w, float h, float rx, float ry) {
  if (w <= 0 || h <= 0) return;
  if (rx <= 0 && ry > 0) rx = ry;
  if (ry <= 0 && rx > 0) ry = rx;
  rx = fminf(fmaxf(0.f, rx), w * 0.5f);
  ry = fminf(fmaxf(0.f, ry), h * 0.5f);
  if (rx <= 0.01f || ry <= 0.01f) {
    emit_m(st, x, y);
    emit_l(st, x + w, y);
    emit_l(st, x + w, y + h);
    emit_l(st, x, y + h);
    emit_z(st);
    return;
  }
  float kx = rx * KAPPA, ky = ry * KAPPA;
  emit_m(st, x + rx, y);
  emit_l(st, x + w - rx, y);
  emit_c(st, x + w - rx + kx, y, x + w, y + ry - ky, x + w, y + ry);
  emit_l(st, x + w, y + h - ry);
  emit_c(st, x + w, y + h - ry + ky, x + w - rx + kx, y + h, x + w - rx, y + h);
  emit_l(st, x + rx, y + h);
  emit_c(st, x + rx - kx, y + h, x, y + h - ry + ky, x, y + h - ry);
  emit_l(st, x, y + ry);
  emit_c(st, x, y + ry - ky, x + rx - kx, y, x + rx, y);
  emit_z(st);
}

Svg *svg_compile(const char *src, uint32_t len, uint32_t mode, float vw, float vh, float sw) {
  const char *p = src, *end = src + len;
  while (p < end && isspace((uint8_t)*p)) p++;
  float vx = 0, vy = 0;
  Stream st = {0};
  if (p < end && *p == '<') {
    while (p < end) {
      const char *lt = memchr(p, '<', (size_t)(end - p));
      if (!lt || lt + 1 >= end) break;
      const char *gt = memchr(lt + 1, '>', (size_t)(end - (lt + 1)));
      if (!gt) break;
      p = gt + 1;
      const char *t = lt + 1;
      if (*t == '/' || *t == '!' || *t == '?') continue;
      const char *te = t;
      while (te < gt && !isspace((uint8_t)*te) && *te != '/') te++;
      size_t tl = (size_t)(te - t);
      const char *v0, *v1;
      if (tl == 3 && !memcmp(t, "svg", 3)) {
        if (vw <= 0 && xml_attr(te, gt, "viewBox", &v0, &v1)) {
          float b[4] = {0, 0, 24, 24};
          if (next_num(&v0, v1, &b[0]) && next_num(&v0, v1, &b[1]) && next_num(&v0, v1, &b[2]) && next_num(&v0, v1, &b[3]) && b[2] > 0 && b[3] > 0) {
            vx = b[0];
            vy = b[1];
            vw = b[2];
            vh = b[3];
          }
        }
        if (vw <= 0) vw = xml_num(te, gt, "width", 24.f), vh = xml_num(te, gt, "height", 24.f);
        if (sw <= 0) sw = xml_num(te, gt, "stroke-width", 0.f);
      } else if (tl == 4 && !memcmp(t, "path", 4)) {
        if (xml_attr(te, gt, "d", &v0, &v1)) parse_path_d(&st, v0, v1);
      } else if (tl == 6 && !memcmp(t, "circle", 6)) {
        float r = xml_num(te, gt, "r", 0);
        add_circle(&st, xml_num(te, gt, "cx", 0), xml_num(te, gt, "cy", 0), r, r);
      } else if (tl == 7 && !memcmp(t, "ellipse", 7)) {
        add_circle(&st, xml_num(te, gt, "cx", 0), xml_num(te, gt, "cy", 0), xml_num(te, gt, "rx", 0), xml_num(te, gt, "ry", 0));
      } else if (tl == 4 && !memcmp(t, "rect", 4)) {
        add_rect(&st, xml_num(te, gt, "x", 0), xml_num(te, gt, "y", 0), xml_num(te, gt, "width", 0), xml_num(te, gt, "height", 0), xml_num(te, gt, "rx", 0), xml_num(te, gt, "ry", 0));
      } else if (tl == 4 && !memcmp(t, "line", 4)) {
        emit_m(&st, xml_num(te, gt, "x1", 0), xml_num(te, gt, "y1", 0));
        emit_l(&st, xml_num(te, gt, "x2", 0), xml_num(te, gt, "y2", 0));
      } else if ((tl == 8 && !memcmp(t, "polyline", 8)) || (tl == 7 && !memcmp(t, "polygon", 7))) {
        if (xml_attr(te, gt, "points", &v0, &v1)) {
          float px, py;
          bool first = true;
          while (next_num(&v0, v1, &px) && next_num(&v0, v1, &py)) {
            if (first) emit_m(&st, px, py), first = false;
            else emit_l(&st, px, py);
          }
          if (!first && tl == 7) emit_z(&st);
        }
      }
    }
  } else if (p < end) {
    parse_path_d(&st, p, end);
  }
  Svg *sv = calloc(1, sizeof(Svg));
  sv->vx = vx;
  sv->vy = vy;
  sv->vw = vw > 0 ? vw : 24.f;
  sv->vh = vh > 0 ? vh : 24.f;
  sv->sw = sw > 0 ? sw : 1.75f;
  sv->mode = mode ? mode : SVG_STROKE;
  sv->ncmd = st.n;
  sv->cmds = st.v;
  return sv;
}

void svg_free(Svg *sv) {
  if (!sv) return;
  free(sv->cmds);
  free(sv);
}
