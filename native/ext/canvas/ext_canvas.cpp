// @kuaw-ext/canvas：基于 ThorVG v1.1.4（MIT，capi + cpu_engine + svg + lottie + png/raw）的零浏览器 2D 矢量画布扩展。
// - 编译期严格禁用 OpenMP 与后台线程池（tvg_engine_init(0)），零移动端额外线程开销；
// - 直接光栅化至本机端序 uint32_t 0xAARRGGBB 预乘缓冲区，通过 KuawExtSurfacePen::blit_argb 零转换直贴 K_SURFACE；
// - 支持完整 Canvas2D 二进制指令批处理（供 Apache ECharts / Chart.js 垫片驱动）、SVG 矢量图、Lottie 帧动画与指针/滚轮透传。
#include "../ext_num.h"
#include "thorvg_capi.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

enum CanvasOp : uint32_t {
  CV_OP_CLEAR_ALL = 1,        // r, g, b, a (0..255)
  CV_OP_CLEAR_RECT = 2,       // x, y, w, h
  CV_OP_PATH_SHAPE = 3,       // flags(bit0=fill,bit1=stroke,bit2=evenodd,bit3=fillGrad,bit4=strokeGrad),
                              // fillR,fillG,fillB,fillA, strokeR,strokeG,strokeB,strokeA, lineW, cap, join, miter,
                              // m0,m1,m2,m3,m4,m5 (a,b,c,d,e,f Canvas2D), clipHas, clipX,clipY,clipW,clipH,
                              // dashCnt, [dash...], dashOff,
                              // [if fillGrad: kind(0=lin,1=rad), p0..p5, stopCnt, [offset,r,g,b,a]...],
                              // [if strokeGrad: ...],
                              // cmdCnt, [subOp(0=M,1=L,2=C,3=Z), coords...]
  CV_OP_DRAW_TEXT = 4,        // x, y, size, bold(0/1), align(0=left,1=center,2=right), baseline(0=alphabetic,1=top,2=middle,3=bottom),
                              // r, g, b, a, m0,m1,m2,m3,m4,m5, byteLen, utf8Bytes(padded 4B)
  CV_OP_DRAW_RAW_ARGB = 5,    // dx, dy, dw, dh, sw, sh, opacity(0..255), pixelWords...
  CV_OP_DRAW_SVG = 6,         // dx, dy, dw, dh, opacity(0..255), byteLen, svgUtf8(padded 4B)
};

struct OverlayTextCmd {
  float x, y, size;
  bool bold;
  int align;
  int baseline;
  uint32_t rgba;
  std::string text;
};

// 内置极简 5x7 ASCII 位图字模：仅用于无窗口 getImageData 像素回读时也能在缓冲区看到文字轮廓；真窗口同时叠加系统高清字体
static const uint8_t kTinyFont5x7[96][5] = {
  {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5f,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},{0x14,0x7f,0x14,0x7f,0x14},
  {0x24,0x2a,0x7f,0x2a,0x12},{0x23,0x13,0x08,0x64,0x62},{0x36,0x49,0x55,0x22,0x50},{0x00,0x05,0x03,0x00,0x00},
  {0x00,0x1c,0x22,0x41,0x00},{0x00,0x41,0x22,0x1c,0x00},{0x14,0x08,0x3e,0x08,0x14},{0x08,0x08,0x3e,0x08,0x08},
  {0x00,0x50,0x30,0x00,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x60,0x60,0x00,0x00},{0x20,0x10,0x08,0x04,0x02},
  {0x3e,0x51,0x49,0x45,0x3e},{0x00,0x42,0x7f,0x40,0x00},{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4b,0x31},
  {0x18,0x14,0x12,0x7f,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3c,0x4a,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
  {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1e},{0x00,0x36,0x36,0x00,0x00},{0x00,0x56,0x36,0x00,0x00},
  {0x08,0x14,0x22,0x41,0x00},{0x14,0x14,0x14,0x14,0x14},{0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x51,0x09,0x06},
  {0x32,0x49,0x79,0x41,0x3e},{0x7e,0x11,0x11,0x11,0x7e},{0x7f,0x49,0x49,0x49,0x36},{0x3e,0x41,0x41,0x41,0x22},
  {0x7f,0x41,0x41,0x22,0x1c},{0x7f,0x49,0x49,0x49,0x41},{0x7f,0x09,0x09,0x09,0x01},{0x3e,0x41,0x49,0x49,0x7a},
  {0x7f,0x08,0x08,0x08,0x7f},{0x00,0x41,0x7f,0x41,0x00},{0x20,0x40,0x41,0x3f,0x01},{0x7f,0x08,0x14,0x22,0x41},
  {0x7f,0x40,0x40,0x40,0x40},{0x7f,0x02,0x0c,0x02,0x7f},{0x7f,0x04,0x08,0x10,0x7f},{0x3e,0x41,0x41,0x41,0x3e},
  {0x7f,0x09,0x09,0x09,0x06},{0x3e,0x41,0x51,0x21,0x5e},{0x7f,0x09,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},
  {0x01,0x01,0x7f,0x01,0x01},{0x3f,0x40,0x40,0x40,0x3f},{0x1f,0x20,0x40,0x20,0x1f},{0x3f,0x40,0x38,0x40,0x3f},
  {0x63,0x14,0x08,0x14,0x63},{0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},{0x00,0x7f,0x41,0x41,0x00},
  {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x7f,0x00},{0x04,0x02,0x01,0x02,0x04},{0x40,0x40,0x40,0x40,0x40},
  {0x00,0x01,0x02,0x04,0x00},{0x20,0x54,0x54,0x54,0x78},{0x7f,0x48,0x44,0x44,0x38},{0x38,0x44,0x44,0x44,0x20},
  {0x38,0x44,0x44,0x48,0x7f},{0x38,0x54,0x54,0x54,0x18},{0x08,0x7e,0x09,0x01,0x02},{0x0c,0x52,0x52,0x52,0x3e},
  {0x7f,0x08,0x04,0x04,0x78},{0x00,0x44,0x7d,0x40,0x00},{0x20,0x40,0x44,0x3d,0x00},{0x7f,0x10,0x28,0x44,0x00},
  {0x00,0x41,0x7f,0x40,0x00},{0x7c,0x04,0x18,0x04,0x78},{0x7c,0x08,0x04,0x04,0x78},{0x38,0x44,0x44,0x44,0x38},
  {0x7c,0x14,0x14,0x14,0x08},{0x08,0x14,0x14,0x18,0x7c},{0x7c,0x08,0x04,0x04,0x08},{0x48,0x54,0x54,0x54,0x20},
  {0x04,0x3f,0x44,0x40,0x20},{0x3c,0x40,0x40,0x20,0x7c},{0x1c,0x20,0x40,0x20,0x1c},{0x3c,0x40,0x30,0x40,0x3c},
  {0x44,0x28,0x10,0x28,0x44},{0x0c,0x50,0x50,0x50,0x3c},{0x44,0x64,0x54,0x4c,0x44},{0x00,0x08,0x36,0x41,0x00},
  {0x00,0x00,0x7f,0x00,0x00},{0x00,0x41,0x36,0x08,0x00},{0x10,0x08,0x08,0x10,0x08},{0x7f,0x41,0x41,0x41,0x7f},
};

static inline uint32_t premul_argb(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  uint32_t pr = ((uint32_t)r * a + 127u) / 255u;
  uint32_t pg = ((uint32_t)g * a + 127u) / 255u;
  uint32_t pb = ((uint32_t)b * a + 127u) / 255u;
  return ((uint32_t)a << 24) | (pr << 16) | (pg << 8) | pb;
}

static inline void blend_px(uint32_t &dst, uint32_t src_pm) {
  uint32_t sa = src_pm >> 24;
  if (!sa) return;
  if (sa == 255u) { dst = src_pm; return; }
  uint32_t ia = 255u - sa;
  uint32_t da = (dst >> 24) & 255u, dr = (dst >> 16) & 255u, dg = (dst >> 8) & 255u, db = dst & 255u;
  uint32_t oa = sa + (da * ia + 127u) / 255u;
  uint32_t or_ = ((src_pm >> 16) & 255u) + (dr * ia + 127u) / 255u;
  uint32_t og = ((src_pm >> 8) & 255u) + (dg * ia + 127u) / 255u;
  uint32_t ob = (src_pm & 255u) + (db * ia + 127u) / 255u;
  dst = (std::min(255u, oa) << 24) | (std::min(255u, or_) << 16) | (std::min(255u, og) << 8) | std::min(255u, ob);
}

static void stamp_tiny_text(uint32_t *buf, uint32_t bw, uint32_t bh, float fx, float fy, float fsize, uint32_t src_pm, const std::string &txt) {
  if (!buf || !bw || !bh || txt.empty() || !(src_pm >> 24)) return;
  int scale = std::max(1, (int)std::lround(fsize / 9.f));
  int pen_x = (int)std::lround(fx);
  int top_y = (int)std::lround(fy);
  for (size_t i = 0; i < txt.size();) {
    uint8_t c = (uint8_t)txt[i];
    if (c < 0x80) {
      const uint8_t *gl = kTinyFont5x7[(c >= 32 && c < 127) ? (c - 32) : 95];
      for (int gx = 0; gx < 5; gx++) {
        uint8_t col_bits = gl[gx];
        for (int gy = 0; gy < 7; gy++) {
          if (!(col_bits & (1u << gy))) continue;
          for (int sy = 0; sy < scale; sy++) {
            int py = top_y + gy * scale + sy;
            if (py < 0 || (uint32_t)py >= bh) continue;
            for (int sx = 0; sx < scale; sx++) {
              int px = pen_x + gx * scale + sx;
              if (px >= 0 && (uint32_t)px < bw) blend_px(buf[(size_t)py * bw + (uint32_t)px], src_pm);
            }
          }
        }
      }
      pen_x += 6 * scale;
      i += 1;
    } else {
      // CJK 等多字节字符在像素缓冲中绘制紧凑点阵方块，真窗口叠加系统原生高清 CJK 字形
      int gw = 9 * scale, gh = 7 * scale;
      for (int gy = 0; gy < gh; gy++) {
        int py = top_y + gy;
        if (py < 0 || (uint32_t)py >= bh) continue;
        for (int gx = 1; gx < gw - 1; gx++) {
          if (((gx + gy) & 1) == 0) {
            int px = pen_x + gx;
            if (px >= 0 && (uint32_t)px < bw) blend_px(buf[(size_t)py * bw + (uint32_t)px], src_pm);
          }
        }
      }
      pen_x += 10 * scale;
      i += (c < 0xe0) ? 2 : (c < 0xf0) ? 3 : 4;
    }
  }
}

struct CanvasSlot {
  uint32_t id = 0;
  uint32_t node_id = 0;
  uint32_t px_w = 300;
  uint32_t px_h = 150;
  float dip_w = 300.f;
  float dip_h = 150.f;
  float dpr = 1.f;
  std::vector<uint32_t> pixels;
  std::vector<OverlayTextCmd> texts;
  Tvg_Canvas tvg = nullptr;
  Tvg_Animation lottie_anim = nullptr;
  Tvg_Paint lottie_pic = nullptr;
  std::string lottie_data;
  float lottie_total_frames = 0.f;
  float lottie_duration_sec = 0.f;
  float lottie_cur_frame = 0.f;
  uint32_t draw_calls = 0;

  ~CanvasSlot() {
    if (lottie_anim) {
      tvg_animation_del(lottie_anim);
      lottie_anim = nullptr;
      lottie_pic = nullptr;
    }
    if (tvg) {
      tvg_canvas_destroy(tvg);
      tvg = nullptr;
    }
  }

  void ensure_target(uint32_t w, uint32_t h) {
    w = std::clamp(w, 1u, 8192u);
    h = std::clamp(h, 1u, 8192u);
    if (!tvg) tvg = tvg_swcanvas_create(TVG_ENGINE_OPTION_DEFAULT);
    if (pixels.size() != (size_t)w * h || px_w != w || px_h != h) {
      px_w = w;
      px_h = h;
      pixels.assign((size_t)w * h, 0u);
    }
    tvg_swcanvas_set_target(tvg, pixels.data(), px_w, px_w, px_h, TVG_COLORSPACE_ARGB8888);
  }
};

static const KuawExtHostApi *g_cv_host = nullptr;
static ExtMu g_cv_mu = EXT_MU_INIT;
static std::map<uint32_t, std::unique_ptr<CanvasSlot>> g_canvases;
static uint32_t g_next_canvas_id = 1;
static bool g_tvg_inited = false;

struct BinReader {
  const uint8_t *p;
  size_t len;
  size_t off = 0;

  bool ok(size_t need) const { return off + need <= len; }
  uint32_t u32() {
    if (!ok(4)) { off = len + 1; return 0; }
    uint32_t v = 0;
    std::memcpy(&v, p + off, 4);
    off += 4;
    return v;
  }
  float f32() {
    uint32_t u = u32();
    float f = 0.f;
    std::memcpy(&f, &u, 4);
    return f;
  }
  std::string str() {
    uint32_t n = u32();
    uint32_t pad = (4u - (n & 3u)) & 3u;
    if (!ok((size_t)n + pad)) { off = len + 1; return {}; }
    std::string s((const char *)(p + off), n);
    off += (size_t)n + pad;
    return s;
  }
};

static Tvg_Gradient read_gradient(BinReader &rd, const Tvg_Matrix &mat) {
  uint32_t kind = rd.u32();
  float p0 = rd.f32(), p1 = rd.f32(), p2 = rd.f32(), p3 = rd.f32(), p4 = rd.f32(), p5 = rd.f32();
  uint32_t stop_cnt = rd.u32();
  std::vector<Tvg_Color_Stop> stops;
  stops.reserve(std::min(stop_cnt, 64u));
  for (uint32_t i = 0; i < stop_cnt && rd.off <= rd.len; i++) {
    float offset = rd.f32();
    uint32_t r = rd.u32(), g = rd.u32(), b = rd.u32(), a = rd.u32();
    if (stops.size() < 64) {
      stops.push_back(Tvg_Color_Stop{offset, (uint8_t)r, (uint8_t)g, (uint8_t)b, (uint8_t)a});
    }
  }
  Tvg_Gradient grad = (kind == 1) ? tvg_radial_gradient_new() : tvg_linear_gradient_new();
  if (!grad) return nullptr;
  if (kind == 1) tvg_radial_gradient_set(grad, p3, p4, std::max(0.1f, p5), p0, p1, std::max(0.f, p2));
  else tvg_linear_gradient_set(grad, p0, p1, p2, p3);
  if (!stops.empty()) tvg_gradient_set_color_stops(grad, stops.data(), (uint32_t)stops.size());
  tvg_gradient_set_transform(grad, &mat);
  return grad;
}

static bool execute_canvas_stream(CanvasSlot *slot, const uint8_t *data, size_t len) {
  if (!slot) return false;
  slot->ensure_target(slot->px_w, slot->px_h);
  Tvg_Canvas canvas = slot->tvg;
  // 清空旧一帧留下的驻留节点，再按批处理构建并光栅化到持久像素缓冲区
  tvg_canvas_remove(canvas, nullptr);
  bool any_tvg_paint = false;
  auto flush_tvg = [&]() {
    if (!any_tvg_paint) return;
    tvg_canvas_draw(canvas, false);
    tvg_canvas_sync(canvas);
    tvg_canvas_remove(canvas, nullptr);
    any_tvg_paint = false;
  };

  BinReader rd{data, len, 0};
  while (rd.off < rd.len) {
    uint32_t op = rd.u32();
    if (rd.off > rd.len) break;
    if (op == CV_OP_CLEAR_ALL) {
      flush_tvg();
      slot->texts.clear();
      uint32_t r = rd.u32(), g = rd.u32(), b = rd.u32(), a = rd.u32();
      uint32_t pm = premul_argb((uint8_t)r, (uint8_t)g, (uint8_t)b, (uint8_t)a);
      std::fill(slot->pixels.begin(), slot->pixels.end(), pm);
    } else if (op == CV_OP_CLEAR_RECT) {
      flush_tvg();
      float fx = rd.f32(), fy = rd.f32(), fw = rd.f32(), fh = rd.f32();
      int x0 = std::max(0, (int)std::floor(fx)), y0 = std::max(0, (int)std::floor(fy));
      int x1 = std::min((int)slot->px_w, (int)std::ceil(fx + fw));
      int y1 = std::min((int)slot->px_h, (int)std::ceil(fy + fh));
      for (int y = y0; y < y1; y++) {
        std::memset(slot->pixels.data() + (size_t)y * slot->px_w + x0, 0, (size_t)(x1 - x0) * 4u);
      }
      if (x0 <= 0 && y0 <= 0 && x1 >= (int)slot->px_w && y1 >= (int)slot->px_h) slot->texts.clear();
    } else if (op == CV_OP_PATH_SHAPE) {
      uint32_t flags = rd.u32();
      uint32_t fr = rd.u32(), fg = rd.u32(), fb = rd.u32(), fa = rd.u32();
      uint32_t sr = rd.u32(), sg = rd.u32(), sb = rd.u32(), sa = rd.u32();
      float lw = rd.f32();
      uint32_t cap = rd.u32(), join = rd.u32();
      float miter = rd.f32();
      // Canvas2D 矩阵 (a, b, c, d, e, f) -> ThorVG 3x3 矩阵
      float ma = rd.f32(), mb = rd.f32(), mc = rd.f32(), md = rd.f32(), me = rd.f32(), mf = rd.f32();
      Tvg_Matrix mat = {ma, mc, me, mb, md, mf, 0.f, 0.f, 1.f};
      uint32_t has_clip = rd.u32();
      float cx = rd.f32(), cy = rd.f32(), cw = rd.f32(), ch = rd.f32();
      uint32_t dash_cnt = rd.u32();
      std::vector<float> dashes;
      for (uint32_t i = 0; i < dash_cnt && rd.off <= rd.len; i++) {
        float d = rd.f32();
        if (dashes.size() < 32 && d > 0.f) dashes.push_back(d);
      }
      float dash_off = rd.f32();
      Tvg_Gradient fill_grad = (flags & 8u) ? read_gradient(rd, mat) : nullptr;
      Tvg_Gradient stroke_grad = (flags & 16u) ? read_gradient(rd, mat) : nullptr;
      uint32_t cmd_cnt = rd.u32();
      Tvg_Paint sh = tvg_shape_new();
      for (uint32_t i = 0; i < cmd_cnt && rd.off <= rd.len; i++) {
        uint32_t sub = rd.u32();
        if (sub == 0) { float x = rd.f32(), y = rd.f32(); tvg_shape_move_to(sh, x, y); }
        else if (sub == 1) { float x = rd.f32(), y = rd.f32(); tvg_shape_line_to(sh, x, y); }
        else if (sub == 2) {
          float c1x = rd.f32(), c1y = rd.f32(), c2x = rd.f32(), c2y = rd.f32(), x = rd.f32(), y = rd.f32();
          tvg_shape_cubic_to(sh, c1x, c1y, c2x, c2y, x, y);
        } else if (sub == 3) {
          tvg_shape_close(sh);
        }
      }
      tvg_paint_set_transform(sh, &mat);
      if (flags & 4u) tvg_shape_set_fill_rule(sh, TVG_FILL_RULE_EVEN_ODD);
      if (flags & 1u) {
        if (fill_grad) tvg_shape_set_gradient(sh, fill_grad);
        else tvg_shape_set_fill_color(sh, (uint8_t)fr, (uint8_t)fg, (uint8_t)fb, (uint8_t)fa);
      }
      if ((flags & 2u) && lw > 0.f) {
        tvg_shape_set_stroke_width(sh, lw);
        tvg_shape_set_stroke_cap(sh, cap == 1 ? TVG_STROKE_CAP_ROUND : cap == 2 ? TVG_STROKE_CAP_SQUARE : TVG_STROKE_CAP_BUTT);
        tvg_shape_set_stroke_join(sh, join == 1 ? TVG_STROKE_JOIN_ROUND : join == 2 ? TVG_STROKE_JOIN_BEVEL : TVG_STROKE_JOIN_MITER);
        tvg_shape_set_stroke_miterlimit(sh, std::max(1.f, miter));
        if (!dashes.empty()) tvg_shape_set_stroke_dash(sh, dashes.data(), (uint32_t)dashes.size(), dash_off);
        if (stroke_grad) tvg_shape_set_stroke_gradient(sh, stroke_grad);
        else tvg_shape_set_stroke_color(sh, (uint8_t)sr, (uint8_t)sg, (uint8_t)sb, (uint8_t)sa);
      } else {
        if (stroke_grad) tvg_gradient_del(stroke_grad);
      }
      if (!(flags & 1u) && fill_grad) tvg_gradient_del(fill_grad);
      if (has_clip && cw > 0.f && ch > 0.f) {
        Tvg_Paint clipper = tvg_shape_new();
        tvg_shape_append_rect(clipper, cx, cy, cw, ch, 0.f, 0.f, true);
        tvg_paint_set_clip(sh, clipper);
      }
      tvg_canvas_add(canvas, sh);
      any_tvg_paint = true;
      slot->draw_calls++;
    } else if (op == CV_OP_DRAW_TEXT) {
      flush_tvg();
      float x = rd.f32(), y = rd.f32(), sz = rd.f32();
      bool bold = rd.u32() != 0;
      int align = (int)rd.u32();
      int baseline = (int)rd.u32();
      uint32_t r = rd.u32(), g = rd.u32(), b = rd.u32(), a = rd.u32();
      float ma = rd.f32(), mb = rd.f32(), mc = rd.f32(), md = rd.f32(), me = rd.f32(), mf = rd.f32();
      std::string txt = rd.str();
      float tx = ma * x + mc * y + me;
      float ty = mb * x + md * y + mf;
      float scale_y = std::hypot(mc, md);
      if (scale_y < 0.01f) scale_y = 1.f;
      float px_sz = sz * scale_y;
      float est_w = (float)txt.size() * px_sz * 0.52f;
      if (align == 1) tx -= est_w * 0.5f;
      else if (align == 2) tx -= est_w;
      if (baseline == 0) ty -= px_sz * 0.80f;
      else if (baseline == 2) ty -= px_sz * 0.50f;
      else if (baseline == 3) ty -= px_sz;
      stamp_tiny_text(slot->pixels.data(), slot->px_w, slot->px_h, tx, ty, px_sz, premul_argb((uint8_t)r, (uint8_t)g, (uint8_t)b, (uint8_t)a), txt);
      float inv = slot->dpr > 0.f ? 1.f / slot->dpr : 1.f;
      slot->texts.push_back(OverlayTextCmd{
        tx * inv, ty * inv, std::max(8.f, px_sz * inv), bold, align, baseline,
        ((r & 255u) << 24) | ((g & 255u) << 16) | ((b & 255u) << 8) | (a & 255u),
        std::move(txt)
      });
      slot->draw_calls++;
    } else if (op == CV_OP_DRAW_RAW_ARGB) {
      float dx = rd.f32(), dy = rd.f32(), dw = rd.f32(), dh = rd.f32();
      uint32_t sw = rd.u32(), sh = rd.u32(), opa = rd.u32();
      if (!sw || !sh || sw > 8192u || sh > 8192u) break;
      size_t pbytes = (size_t)sw * (size_t)sh * 4u;
      if (!rd.ok(pbytes)) break;
      Tvg_Paint pic = tvg_picture_new();
      if (tvg_picture_load_raw(pic, reinterpret_cast<const uint32_t *>(rd.p + rd.off), sw, sh, TVG_COLORSPACE_ARGB8888, true) == TVG_RESULT_SUCCESS) {
        tvg_picture_set_size(pic, dw, dh);
        tvg_paint_translate(pic, dx, dy);
        tvg_paint_set_opacity(pic, (uint8_t)std::min(255u, opa));
        tvg_canvas_add(canvas, pic);
        any_tvg_paint = true;
        slot->draw_calls++;
      } else {
        tvg_paint_rel(pic);
      }
      rd.off += pbytes;
    } else if (op == CV_OP_DRAW_SVG) {
      float dx = rd.f32(), dy = rd.f32(), dw = rd.f32(), dh = rd.f32();
      uint32_t opa = rd.u32();
      std::string svg = rd.str();
      if (!svg.empty()) {
        Tvg_Paint pic = tvg_picture_new();
        if (tvg_picture_load_data(pic, svg.c_str(), (uint32_t)svg.size(), "svg", "", true) == TVG_RESULT_SUCCESS) {
          if (dw > 0.f && dh > 0.f) tvg_picture_set_size(pic, dw, dh);
          tvg_paint_translate(pic, dx, dy);
          tvg_paint_set_opacity(pic, (uint8_t)std::min(255u, opa));
          tvg_canvas_add(canvas, pic);
          any_tvg_paint = true;
          slot->draw_calls++;
        } else {
          tvg_paint_rel(pic);
        }
      }
    } else {
      break;
    }
  }
  flush_tvg();
  return true;
}

static void cv_surf_paint(void *ud, void *g, const float box[4], const float dirty[4], float alpha) {
  (void)dirty;
  uint32_t cid = (uint32_t)(uintptr_t)ud;
  const KuawExtUiBridge *ui = g_cv_host && g_cv_host->get_ui_bridge ? g_cv_host->get_ui_bridge() : nullptr;
  const KuawExtSurfacePen *pen = ui ? ui->surface_pen : nullptr;
  if (!pen) return;
  ext_mu_lock(&g_cv_mu);
  auto it = g_canvases.find(cid);
  if (it != g_canvases.end()) {
    CanvasSlot *s = it->second.get();
    if (!s->pixels.empty() && pen->blit_argb) {
      pen->blit_argb(g, box[0], box[1], box[2], box[3], s->pixels.data(), s->px_w, s->px_h, s->px_w, alpha);
    }
    if (pen->text) {
      for (const auto &t : s->texts) {
        uint32_t a = (uint32_t)std::lround((float)(t.rgba & 255u) * alpha);
        uint32_t col = (t.rgba & 0xffffff00u) | a;
        pen->text(g, box[0] + t.x, box[1] + t.y, t.text.c_str(), (uint32_t)t.text.size(), 0.f, t.size, t.bold ? SURF_BOLD : 0u, col);
      }
    }
  }
  ext_mu_unlock(&g_cv_mu);
}

static void cv_surf_resize(void *ud, float w, float h, float scale) {
  uint32_t cid = (uint32_t)(uintptr_t)ud;
  ext_mu_lock(&g_cv_mu);
  auto it = g_canvases.find(cid);
  if (it != g_canvases.end()) {
    CanvasSlot *s = it->second.get();
    s->dip_w = std::max(1.f, w);
    s->dip_h = std::max(1.f, h);
    s->dpr = scale > 0.f ? scale : 1.f;
  }
  ext_mu_unlock(&g_cv_mu);
  if (g_cv_host && g_cv_host->emit_event) {
    ExtStr ev = {};
    ext_str_add(&ev, "{\"canvasId\":");
    ext_str_add_i64(&ev, cid);
    ext_str_add(&ev, ",\"width\":");
    ext_str_add_f64(&ev, w, 1);
    ext_str_add(&ev, ",\"height\":");
    ext_str_add_f64(&ev, h, 1);
    ext_str_add(&ev, ",\"scale\":");
    ext_str_add_f64(&ev, scale, 2);
    ext_str_add_ch(&ev, '}');
    g_cv_host->emit_event("canvas", "resize", ev.b ? ev.b : "{}", ev.len);
    ext_str_free(&ev);
  }
}

static bool cv_surf_pointer(void *ud, uint32_t phase, uint32_t button, float x, float y, uint32_t mods) {
  uint32_t cid = (uint32_t)(uintptr_t)ud;
  if (g_cv_host && g_cv_host->emit_event) {
    const char *pstr = phase == SURF_DOWN ? "down" : phase == SURF_DRAG ? "move" : phase == SURF_UP ? "up" : "move";
    ExtStr ev = {};
    ext_str_add(&ev, "{\"canvasId\":");
    ext_str_add_i64(&ev, cid);
    ext_str_add(&ev, ",\"phase\":");
    ext_str_add_json_str(&ev, pstr);
    ext_str_add(&ev, ",\"rawPhase\":");
    ext_str_add_i64(&ev, phase);
    ext_str_add(&ev, ",\"button\":");
    ext_str_add_i64(&ev, button);
    ext_str_add(&ev, ",\"x\":");
    ext_str_add_f64(&ev, x, 2);
    ext_str_add(&ev, ",\"y\":");
    ext_str_add_f64(&ev, y, 2);
    ext_str_add(&ev, ",\"mods\":");
    ext_str_add_i64(&ev, mods);
    ext_str_add_ch(&ev, '}');
    g_cv_host->emit_event("canvas", "pointer", ev.b ? ev.b : "{}", ev.len);
    ext_str_free(&ev);
  }
  return phase == SURF_DOWN;
}

static bool cv_surf_wheel(void *ud, float x, float y, float dy, uint32_t mods) {
  uint32_t cid = (uint32_t)(uintptr_t)ud;
  if (g_cv_host && g_cv_host->emit_event) {
    ExtStr ev = {};
    ext_str_add(&ev, "{\"canvasId\":");
    ext_str_add_i64(&ev, cid);
    ext_str_add(&ev, ",\"x\":");
    ext_str_add_f64(&ev, x, 2);
    ext_str_add(&ev, ",\"y\":");
    ext_str_add_f64(&ev, y, 2);
    ext_str_add(&ev, ",\"deltaY\":");
    ext_str_add_f64(&ev, dy, 2);
    ext_str_add(&ev, ",\"mods\":");
    ext_str_add_i64(&ev, mods);
    ext_str_add_ch(&ev, '}');
    g_cv_host->emit_event("canvas", "wheel", ev.b ? ev.b : "{}", ev.len);
    ext_str_free(&ev);
  }
  return true;
}

static void cv_surf_drop(void *ud) {
  uint32_t cid = (uint32_t)(uintptr_t)ud;
  ext_mu_lock(&g_cv_mu);
  auto it = g_canvases.find(cid);
  if (it != g_canvases.end()) it->second->node_id = 0;
  ext_mu_unlock(&g_cv_mu);
}

static const KSurfaceOps CV_SURF_OPS = {
  cv_surf_paint,
  cv_surf_resize,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  cv_surf_pointer,
  cv_surf_wheel,
  nullptr,
  cv_surf_drop,
};

struct CvMainTask {
  uint32_t cid;
  uint32_t node_id;
  int kind; // 0: damage, 1: bind, 2: unbind
};

static void cv_run_main(void *arg) {
  auto *t = static_cast<CvMainTask *>(arg);
  if (g_cv_host && t->node_id) {
    if (t->kind == 1 && g_cv_host->surface_bind) {
      g_cv_host->surface_bind(t->node_id, &CV_SURF_OPS, (void *)(uintptr_t)t->cid);
    } else if (t->kind == 2 && g_cv_host->surface_bind) {
      g_cv_host->surface_bind(t->node_id, nullptr, nullptr);
    }
    if (t->kind != 2 && g_cv_host->surface_damage) {
      g_cv_host->surface_damage(t->node_id, nullptr);
    }
  }
  const KuawExtUiBridge *ui = g_cv_host && g_cv_host->get_ui_bridge ? g_cv_host->get_ui_bridge() : nullptr;
  if (ui && ui->surface_pen && ui->surface_pen->request_frame) ui->surface_pen->request_frame();
  delete t;
}

static void cv_post_main(uint32_t cid, uint32_t node_id, int kind) {
  if (!node_id) return;
  const KuawExtUiBridge *ui = g_cv_host && g_cv_host->get_ui_bridge ? g_cv_host->get_ui_bridge() : nullptr;
  auto *t = new CvMainTask{cid, node_id, kind};
  if (ui && ui->run_on_main) ui->run_on_main(cv_run_main, t);
  else cv_run_main(t);
}

static void cv_version(KuawExtCall *call, KuawExtResult *res) {
  uint32_t maj = 0, min = 0, mic = 0;
  const char *ver = "1.1.4";
  tvg_engine_version(&maj, &min, &mic, &ver);
  ExtStr out = {};
  ext_str_add(&out, "{\"engine\":\"thorvg\",\"version\":");
  ext_str_add_json_str(&out, ver ? ver : "1.1.4");
  ext_str_add(&out, ",\"openmp\":false}");
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void cv_create(KuawExtCall *call, KuawExtResult *res) {
  uint32_t w = (uint32_t)std::max<int64_t>(1, ext_json_i64(call->text, "width", 300));
  uint32_t h = (uint32_t)std::max<int64_t>(1, ext_json_i64(call->text, "height", 150));
  float dpr = (float)std::max(0.5, ext_json_f64(call->text, "dpr", 1.0));
  ext_mu_lock(&g_cv_mu);
  uint32_t cid = g_next_canvas_id++;
  auto s = std::make_unique<CanvasSlot>();
  s->id = cid;
  s->dip_w = (float)w;
  s->dip_h = (float)h;
  s->dpr = dpr;
  s->ensure_target((uint32_t)std::lround((float)w * dpr), (uint32_t)std::lround((float)h * dpr));
  g_canvases[cid] = std::move(s);
  ext_mu_unlock(&g_cv_mu);
  ExtStr out = {};
  ext_str_add(&out, "{\"canvasId\":");
  ext_str_add_i64(&out, cid);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void cv_attach(KuawExtCall *call, KuawExtResult *res) {
  uint32_t cid = (uint32_t)ext_json_i64(call->text, "canvasId", 0);
  uint32_t nid = (uint32_t)ext_json_i64(call->text, "nodeId", 0);
  ext_mu_lock(&g_cv_mu);
  auto it = g_canvases.find(cid);
  if (it == g_canvases.end() || !nid) {
    ext_mu_unlock(&g_cv_mu);
    kuaw_ext_err(res, call->host, "无效的 canvasId 或 nodeId");
    return;
  }
  it->second->node_id = nid;
  ext_mu_unlock(&g_cv_mu);
  cv_post_main(cid, nid, 1);
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static void cv_submit(KuawExtCall *call, KuawExtResult *res) {
  uint32_t cid = (uint32_t)ext_json_i64(call->text, "canvasId", 0);
  uint32_t pw = (uint32_t)ext_json_i64(call->text, "pixelWidth", 0);
  uint32_t ph = (uint32_t)ext_json_i64(call->text, "pixelHeight", 0);
  float dpr = (float)ext_json_f64(call->text, "dpr", 0.0);
  uint32_t nid = 0;
  uint32_t draws = 0;
  ext_mu_lock(&g_cv_mu);
  auto it = g_canvases.find(cid);
  if (it == g_canvases.end()) {
    ext_mu_unlock(&g_cv_mu);
    kuaw_ext_err(res, call->host, "找不到画布实例");
    return;
  }
  CanvasSlot *s = it->second.get();
  if (dpr > 0.f) s->dpr = dpr;
  if (pw > 0 && ph > 0) s->ensure_target(pw, ph);
  if (call->input && call->input_len) {
    execute_canvas_stream(s, call->input, call->input_len);
  }
  nid = s->node_id;
  draws = s->draw_calls;
  uint32_t non_zero = 0;
  for (uint32_t px : s->pixels) if (px != 0u) non_zero++;
  ext_mu_unlock(&g_cv_mu);
  if (nid) cv_post_main(cid, nid, 0);
  ExtStr out = {};
  ext_str_add(&out, "{\"ok\":true,\"drawCalls\":");
  ext_str_add_i64(&out, draws);
  ext_str_add(&out, ",\"nonZeroPixels\":");
  ext_str_add_i64(&out, non_zero);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void cv_load_lottie(KuawExtCall *call, KuawExtResult *res) {
  uint32_t cid = (uint32_t)ext_json_i64(call->text, "canvasId", 0);
  const char *json_ptr = call->input && call->input_len ? (const char *)call->input : nullptr;
  size_t json_len = call->input && call->input_len ? call->input_len : 0;
  char *owned_json = nullptr;
  if (!json_ptr) {
    owned_json = ext_json_str_alloc(call->text, "lottie", &json_len);
    json_ptr = owned_json;
  }
  if (!json_ptr || !json_len) {
    free(owned_json);
    kuaw_ext_err(res, call->host, "缺少 Lottie JSON 数据");
    return;
  }
  ext_mu_lock(&g_cv_mu);
  auto it = g_canvases.find(cid);
  if (it == g_canvases.end()) {
    ext_mu_unlock(&g_cv_mu);
    free(owned_json);
    kuaw_ext_err(res, call->host, "找不到画布实例");
    return;
  }
  CanvasSlot *s = it->second.get();
  if (s->lottie_anim) {
    tvg_animation_del(s->lottie_anim);
    s->lottie_anim = nullptr;
    s->lottie_pic = nullptr;
  }
  s->lottie_data.assign(json_ptr, json_len);
  free(owned_json);
  s->lottie_anim = tvg_lottie_animation_new();
  s->lottie_pic = tvg_animation_get_picture(s->lottie_anim);
  Tvg_Result lr = tvg_picture_load_data(s->lottie_pic, s->lottie_data.c_str(), (uint32_t)s->lottie_data.size(), "lottie", "", true);
  if (lr != TVG_RESULT_SUCCESS) {
    tvg_animation_del(s->lottie_anim);
    s->lottie_anim = nullptr;
    s->lottie_pic = nullptr;
    ext_mu_unlock(&g_cv_mu);
    kuaw_ext_err(res, call->host, "ThorVG 解析 Lottie 动画失败");
    return;
  }
  tvg_animation_get_total_frame(s->lottie_anim, &s->lottie_total_frames);
  tvg_animation_get_duration(s->lottie_anim, &s->lottie_duration_sec);
  s->ensure_target(s->px_w, s->px_h);
  tvg_picture_set_size(s->lottie_pic, (float)s->px_w, (float)s->px_h);
  tvg_animation_set_frame(s->lottie_anim, 0.f);
  std::fill(s->pixels.begin(), s->pixels.end(), 0u);
  tvg_canvas_remove(s->tvg, nullptr);
  tvg_canvas_add(s->tvg, s->lottie_pic);
  tvg_canvas_draw(s->tvg, false);
  tvg_canvas_sync(s->tvg);
  uint32_t nz = 0;
  for (uint32_t px : s->pixels) if (px != 0u) nz++;
  uint32_t nid = s->node_id;
  float tf = s->lottie_total_frames, dur = s->lottie_duration_sec;
  ext_mu_unlock(&g_cv_mu);
  if (nid) cv_post_main(cid, nid, 0);
  ExtStr out = {};
  ext_str_add(&out, "{\"ok\":true,\"totalFrames\":");
  ext_str_add_f64(&out, tf, 2);
  ext_str_add(&out, ",\"duration\":");
  ext_str_add_f64(&out, dur, 3);
  ext_str_add(&out, ",\"nonZeroPixels\":");
  ext_str_add_i64(&out, nz);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void cv_seek_lottie(KuawExtCall *call, KuawExtResult *res) {
  uint32_t cid = (uint32_t)ext_json_i64(call->text, "canvasId", 0);
  float frame = (float)ext_json_f64(call->text, "frame", 0.0);
  ext_mu_lock(&g_cv_mu);
  auto it = g_canvases.find(cid);
  if (it == g_canvases.end() || !it->second->lottie_anim) {
    ext_mu_unlock(&g_cv_mu);
    kuaw_ext_err(res, call->host, "该画布尚未加载 Lottie 动画");
    return;
  }
  CanvasSlot *s = it->second.get();
  s->lottie_cur_frame = frame;
  tvg_animation_set_frame(s->lottie_anim, frame);
  std::fill(s->pixels.begin(), s->pixels.end(), 0u);
  tvg_canvas_update(s->tvg);
  tvg_canvas_draw(s->tvg, false);
  tvg_canvas_sync(s->tvg);
  uint32_t nz = 0;
  for (uint32_t px : s->pixels) if (px != 0u) nz++;
  uint32_t nid = s->node_id;
  ext_mu_unlock(&g_cv_mu);
  if (nid) cv_post_main(cid, nid, 0);
  ExtStr out = {};
  ext_str_add(&out, "{\"ok\":true,\"nonZeroPixels\":");
  ext_str_add_i64(&out, nz);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void cv_read_pixels(KuawExtCall *call, KuawExtResult *res) {
  uint32_t cid = (uint32_t)ext_json_i64(call->text, "canvasId", 0);
  int x0 = (int)ext_json_i64(call->text, "x", 0);
  int y0 = (int)ext_json_i64(call->text, "y", 0);
  int rw = (int)ext_json_i64(call->text, "width", 0);
  int rh = (int)ext_json_i64(call->text, "height", 0);
  ext_mu_lock(&g_cv_mu);
  auto it = g_canvases.find(cid);
  if (it == g_canvases.end()) {
    ext_mu_unlock(&g_cv_mu);
    kuaw_ext_err(res, call->host, "找不到画布实例");
    return;
  }
  CanvasSlot *s = it->second.get();
  if (rw <= 0) rw = (int)s->px_w;
  if (rh <= 0) rh = (int)s->px_h;
  rw = std::clamp(rw, 1, 8192);
  rh = std::clamp(rh, 1, 8192);
  size_t out_bytes = (size_t)rw * (size_t)rh * 4u;
  uint8_t *out = kuaw_ext_ok_alloc_buf(res, call->host, out_bytes);
  if (out) {
    std::memset(out, 0, out_bytes);
    for (int ry = 0; ry < rh; ry++) {
      int sy = y0 + ry;
      if (sy < 0 || (uint32_t)sy >= s->px_h) continue;
      for (int rx = 0; rx < rw; rx++) {
        int sx = x0 + rx;
        if (sx < 0 || (uint32_t)sx >= s->px_w) continue;
        uint32_t pm = s->pixels[(size_t)sy * s->px_w + (uint32_t)sx];
        uint8_t a = (uint8_t)(pm >> 24);
        uint8_t r = (uint8_t)((pm >> 16) & 255u);
        uint8_t g = (uint8_t)((pm >> 8) & 255u);
        uint8_t b = (uint8_t)(pm & 255u);
        if (a > 0 && a < 255) {
          r = (uint8_t)std::min(255u, ((uint32_t)r * 255u + a / 2u) / a);
          g = (uint8_t)std::min(255u, ((uint32_t)g * 255u + a / 2u) / a);
          b = (uint8_t)std::min(255u, ((uint32_t)b * 255u + a / 2u) / a);
        }
        size_t o = ((size_t)ry * (size_t)rw + (size_t)rx) * 4u;
        out[o + 0] = r;
        out[o + 1] = g;
        out[o + 2] = b;
        out[o + 3] = a;
      }
    }
  }
  ext_mu_unlock(&g_cv_mu);
}

static void cv_destroy(KuawExtCall *call, KuawExtResult *res) {
  uint32_t cid = (uint32_t)ext_json_i64(call->text, "canvasId", 0);
  uint32_t nid = 0;
  ext_mu_lock(&g_cv_mu);
  auto it = g_canvases.find(cid);
  if (it != g_canvases.end()) {
    nid = it->second->node_id;
    g_canvases.erase(it);
  }
  ext_mu_unlock(&g_cv_mu);
  if (nid) cv_post_main(cid, nid, 2);
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static bool cv_on_init(const KuawExtHostApi *host, void **out_state) {
  g_cv_host = host;
  if (out_state) *out_state = nullptr;
  if (!g_tvg_inited) {
    // 传入 threads = 0：彻底不启动任何内部渲染线程池，杜绝移动端/多实例额外线程膨胀
    if (tvg_engine_init(0) == TVG_RESULT_SUCCESS) g_tvg_inited = true;
  }
  return g_tvg_inited;
}

static void cv_on_cleanup(const KuawExtHostApi *, void *) {
  ext_mu_lock(&g_cv_mu);
  g_canvases.clear();
  ext_mu_unlock(&g_cv_mu);
  if (g_tvg_inited) {
    tvg_engine_term();
    g_tvg_inited = false;
  }
  g_cv_host = nullptr;
}

static const KuawExtMethod CV_METHODS[] = {
  {"version", cv_version, KUAW_EXT_SYNC},
  {"create", cv_create, KUAW_EXT_SYNC},
  {"attach", cv_attach, KUAW_EXT_SYNC},
  {"submit", cv_submit, KUAW_EXT_SYNC},
  {"submitAsync", cv_submit, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"loadLottie", cv_load_lottie, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"seekLottie", cv_seek_lottie, KUAW_EXT_SYNC},
  {"readPixels", cv_read_pixels, KUAW_EXT_SYNC},
  {"destroy", cv_destroy, KUAW_EXT_SYNC},
};

static const KuawExtensionV1 CV_EXT = {
  KUAW_EXT_ABI_V1,
  "canvas",
  "1.1.4",
  cv_on_init,
  cv_on_cleanup,
  CV_METHODS,
  sizeof(CV_METHODS) / sizeof(CV_METHODS[0]),
};

} // namespace

extern "C" KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_entry(void) { return &CV_EXT; }
