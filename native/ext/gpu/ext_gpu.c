// @kuaw-ext/gpu：基于 sokol_gfx.h（Zlib，单头文件 C11，~95 KB）的跨平台原生 2D/3D 着色器与高刷可视化画布扩展。
// - macOS / iOS：Metal 硬件后端（MTLCreateSystemDefaultDevice + MSL 着色器 + 队列栅栏同步回读 -> K_SURFACE 零转换 blit_argb）；
// - Windows：Direct3D 11 后端（硬件设备优先，无显卡 CI 自动回退 WARP 光栅器 + HLSL SM4/5）；
// - Linux：强制启用 SOKOL_FORCE_EGL + GLES3（动态加载 libEGL.so.1 无表面上下文，纯 Wayland 桌面零 GLX/X11 依赖）。
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../ext_num.h"

#if defined(__APPLE__)
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#elif defined(_WIN32)
#define COBJMACROS
#include <d3d11.h>
#include <d3dcompiler.h>
#elif defined(__linux__)
#include <dlfcn.h>
#ifdef KUAW_LINUX_EGL_GL_H
#include KUAW_LINUX_EGL_GL_H
#endif
#endif

#define SOKOL_IMPL
#define SOKOL_NO_DEPRECATED
#include "sokol_gfx.h"

typedef struct {
  float mvp[16];
  float light_dir[4];
  float params[4]; // [time, width, height, mode]
} GpuUniforms;

typedef struct {
  float pos[3];
  float normal[3];
  float color[4];
} GpuVertex;

typedef struct {
  uint32_t id;
  uint32_t node_id;
  uint32_t px_w;
  uint32_t px_h;
  float dip_w;
  float dip_h;
  float dpr;
  sg_image color_img;
  sg_image depth_img;
  sg_view color_view;
  sg_view depth_view;
  sg_shader custom_shd;
  sg_pipeline custom_pip;
  bool has_custom_pip;
  uint32_t *pixels; // 本机端序 0xAARRGGBB 预乘像素
  uint64_t frame_count;
  double last_render_ms;
} GpuSlot;

#define KUAW_MAX_GPU_SLOTS 32

static const KuawExtHostApi *g_gpu_host = NULL;
static ExtMu g_gpu_mu = EXT_MU_INIT;
static GpuSlot *g_gpu_slots[KUAW_MAX_GPU_SLOTS];
static uint32_t g_next_gpu_id = 1;
static bool g_sg_ready = false;
static bool g_gpu_sw_fallback = false;
static char g_gpu_backend_name[32] = "none";
static char g_gpu_device_name[128] = "";
static sg_shader g_builtin_shd = {0};
static sg_pipeline g_builtin_pip = {0};
static sg_buffer g_cube_vbuf = {0};
static sg_buffer g_cube_ibuf = {0};

static const GpuVertex kCubeVerts[24] = {
  // +Z (青蓝)
  {{-0.7f,-0.7f, 0.7f}, {0,0,1}, {0.15f,0.68f,0.98f,1.0f}},
  {{ 0.7f,-0.7f, 0.7f}, {0,0,1}, {0.15f,0.68f,0.98f,1.0f}},
  {{ 0.7f, 0.7f, 0.7f}, {0,0,1}, {0.25f,0.85f,1.00f,1.0f}},
  {{-0.7f, 0.7f, 0.7f}, {0,0,1}, {0.25f,0.85f,1.00f,1.0f}},
  // -Z (珊瑚橙)
  {{ 0.7f,-0.7f,-0.7f}, {0,0,-1}, {0.96f,0.42f,0.28f,1.0f}},
  {{-0.7f,-0.7f,-0.7f}, {0,0,-1}, {0.96f,0.42f,0.28f,1.0f}},
  {{-0.7f, 0.7f,-0.7f}, {0,0,-1}, {1.00f,0.58f,0.36f,1.0f}},
  {{ 0.7f, 0.7f,-0.7f}, {0,0,-1}, {1.00f,0.58f,0.36f,1.0f}},
  // +Y (翠绿)
  {{-0.7f, 0.7f, 0.7f}, {0,1,0}, {0.20f,0.86f,0.55f,1.0f}},
  {{ 0.7f, 0.7f, 0.7f}, {0,1,0}, {0.20f,0.86f,0.55f,1.0f}},
  {{ 0.7f, 0.7f,-0.7f}, {0,1,0}, {0.32f,0.94f,0.66f,1.0f}},
  {{-0.7f, 0.7f,-0.7f}, {0,1,0}, {0.32f,0.94f,0.66f,1.0f}},
  // -Y (琥珀金)
  {{-0.7f,-0.7f,-0.7f}, {0,-1,0}, {0.95f,0.75f,0.20f,1.0f}},
  {{ 0.7f,-0.7f,-0.7f}, {0,-1,0}, {0.95f,0.75f,0.20f,1.0f}},
  {{ 0.7f,-0.7f, 0.7f}, {0,-1,0}, {0.98f,0.82f,0.32f,1.0f}},
  {{-0.7f,-0.7f, 0.7f}, {0,-1,0}, {0.98f,0.82f,0.32f,1.0f}},
  // +X (紫罗兰)
  {{ 0.7f,-0.7f, 0.7f}, {1,0,0}, {0.64f,0.42f,0.98f,1.0f}},
  {{ 0.7f,-0.7f,-0.7f}, {1,0,0}, {0.64f,0.42f,0.98f,1.0f}},
  {{ 0.7f, 0.7f,-0.7f}, {1,0,0}, {0.76f,0.56f,1.00f,1.0f}},
  {{ 0.7f, 0.7f, 0.7f}, {1,0,0}, {0.76f,0.56f,1.00f,1.0f}},
  // -X (青碧)
  {{-0.7f,-0.7f,-0.7f}, {-1,0,0}, {0.18f,0.78f,0.76f,1.0f}},
  {{-0.7f,-0.7f, 0.7f}, {-1,0,0}, {0.18f,0.78f,0.76f,1.0f}},
  {{-0.7f, 0.7f, 0.7f}, {-1,0,0}, {0.30f,0.90f,0.88f,1.0f}},
  {{-0.7f, 0.7f,-0.7f}, {-1,0,0}, {0.30f,0.90f,0.88f,1.0f}},
};
static const uint16_t kCubeIdx[36] = {
  0,1,2, 0,2,3,       4,5,6, 4,6,7,
  8,9,10, 8,10,11,    12,13,14, 12,14,15,
  16,17,18, 16,18,19, 20,21,22, 20,22,23
};

#if defined(__APPLE__)
static id<MTLDevice> g_mtl_device = nil;
#elif defined(_WIN32)
static ID3D11Device *g_d3d_dev = NULL;
static ID3D11DeviceContext *g_d3d_ctx = NULL;
#elif defined(__linux__)
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLContext;
typedef void *EGLSurface;
typedef unsigned int EGLBoolean;
typedef int32_t EGLint;
static void *g_egl_lib = NULL;
static void *g_gles_lib = NULL;
static EGLDisplay g_egl_dpy = NULL;
static EGLContext g_egl_ctx = NULL;
static EGLBoolean (*p_eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext) = NULL;
static EGLBoolean (*p_eglDestroyContext)(EGLDisplay, EGLContext) = NULL;
static EGLBoolean (*p_eglTerminate)(EGLDisplay) = NULL;
#endif

static inline uint32_t gpu_premul_argb(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  uint32_t pr = ((uint32_t)r * a + 127u) / 255u;
  uint32_t pg = ((uint32_t)g * a + 127u) / 255u;
  uint32_t pb = ((uint32_t)b * a + 127u) / 255u;
  return ((uint32_t)a << 24) | (pr << 16) | (pg << 8) | pb;
}

static void mat4_identity(float m[16]) {
  memset(m, 0, 16 * sizeof(float));
  m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void mat4_mul(float out[16], const float a[16], const float b[16]) {
  float r[16];
  for (int c = 0; c < 4; c++) {
    for (int row = 0; row < 4; row++) {
      r[c * 4 + row] =
        a[0 * 4 + row] * b[c * 4 + 0] +
        a[1 * 4 + row] * b[c * 4 + 1] +
        a[2 * 4 + row] * b[c * 4 + 2] +
        a[3 * 4 + row] * b[c * 4 + 3];
    }
  }
  memcpy(out, r, sizeof r);
}

static void mat4_perspective(float m[16], float fov_rad, float aspect, float zn, float zf) {
  memset(m, 0, 16 * sizeof(float));
  float f = 1.0f / tanf(fov_rad * 0.5f);
  m[0] = f / (aspect > 0.01f ? aspect : 1.0f);
  m[5] = f;
  m[10] = zf / (zn - zf);
  m[11] = -1.0f;
  m[14] = (zn * zf) / (zn - zf);
}

static void mat4_translate(float m[16], float x, float y, float z) {
  mat4_identity(m);
  m[12] = x;
  m[13] = y;
  m[14] = z;
}

static void mat4_rotate_yx(float m[16], float ry, float rx) {
  float cy = cosf(ry), sy = sinf(ry);
  float cx = cosf(rx), sx = sinf(rx);
  float my[16], mx[16];
  mat4_identity(my);
  my[0] = cy;  my[8] = sy;
  my[2] = -sy; my[10] = cy;
  mat4_identity(mx);
  mx[5] = cx;  mx[9] = -sx;
  mx[6] = sx;  mx[10] = cx;
  mat4_mul(m, my, mx);
}

/** 无显卡/受限沙箱/无头 Linux CI 容器兜底：内置深度缓冲 + 背面剔除 + Lambertian 光照软件光栅器 */
static bool gpu_render_sw_fallback(GpuSlot *s, const GpuUniforms *u, float bg_r, float bg_g, float bg_b, float bg_a) {
  if (!s || !s->pixels || !s->px_w || !s->px_h) return false;
  uint32_t w = s->px_w, h = s->px_h;
  size_t n = (size_t)w * (size_t)h;
  float *zbuf = (float *)malloc(n * sizeof(float));
  if (!zbuf) return false;
  uint8_t cr = (uint8_t)fminf(255.f, fmaxf(0.f, roundf(bg_r * 255.f)));
  uint8_t cg = (uint8_t)fminf(255.f, fmaxf(0.f, roundf(bg_g * 255.f)));
  uint8_t cb = (uint8_t)fminf(255.f, fmaxf(0.f, roundf(bg_b * 255.f)));
  uint8_t ca = (uint8_t)fminf(255.f, fmaxf(0.f, roundf(bg_a * 255.f)));
  uint32_t clear_px = gpu_premul_argb(cr, cg, cb, ca);
  for (size_t i = 0; i < n; i++) {
    s->pixels[i] = clear_px;
    zbuf[i] = 1.0f;
  }
  float lx = u->light_dir[0], ly = u->light_dir[1], lz = u->light_dir[2];
  float llen = sqrtf(lx * lx + ly * ly + lz * lz);
  if (llen > 1e-6f) { lx /= llen; ly /= llen; lz /= llen; }

  float sx[24], sy[24], sz[24];
  bool vis[24];
  for (int i = 0; i < 24; i++) {
    const float *p = kCubeVerts[i].pos;
    float cx = u->mvp[0] * p[0] + u->mvp[4] * p[1] + u->mvp[8] * p[2] + u->mvp[12];
    float cy = u->mvp[1] * p[0] + u->mvp[5] * p[1] + u->mvp[9] * p[2] + u->mvp[13];
    float cz = u->mvp[2] * p[0] + u->mvp[6] * p[1] + u->mvp[10] * p[2] + u->mvp[14];
    float cw = u->mvp[3] * p[0] + u->mvp[7] * p[1] + u->mvp[11] * p[2] + u->mvp[15];
    vis[i] = cw > 1e-4f;
    if (vis[i]) {
      float inv = 1.0f / cw;
      sx[i] = (cx * inv * 0.5f + 0.5f) * (float)w;
      sy[i] = (0.5f - cy * inv * 0.5f) * (float)h;
      sz[i] = cz * inv;
    }
  }
  for (int t = 0; t < 36; t += 3) {
    uint16_t i0 = kCubeIdx[t], i1 = kCubeIdx[t + 1], i2 = kCubeIdx[t + 2];
    if (!vis[i0] || !vis[i1] || !vis[i2]) continue;
    float x0 = sx[i0], y0 = sy[i0], x1 = sx[i1], y1 = sy[i1], x2 = sx[i2], y2 = sy[i2];
    float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area >= -1e-3f) continue;
    float inv_area = 1.0f / area;
    int min_x = (int)floorf(fminf(x0, fminf(x1, x2)));
    int max_x = (int)ceilf(fmaxf(x0, fmaxf(x1, x2)));
    int min_y = (int)floorf(fminf(y0, fminf(y1, y2)));
    int max_y = (int)ceilf(fmaxf(y0, fmaxf(y1, y2)));
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x > (int)w - 1) max_x = (int)w - 1;
    if (max_y > (int)h - 1) max_y = (int)h - 1;
    const float *nrm = kCubeVerts[i0].normal;
    float diff = fmaxf(0.0f, nrm[0] * lx + nrm[1] * ly + nrm[2] * lz);
    float shade = 0.28f + 0.72f * diff;
    for (int py = min_y; py <= max_y; py++) {
      float fy = (float)py + 0.5f;
      for (int px = min_x; px <= max_x; px++) {
        float fx = (float)px + 0.5f;
        float w0 = ((x1 - fx) * (y2 - fy) - (y1 - fy) * (x2 - fx)) * inv_area;
        float w1 = ((x2 - fx) * (y0 - fy) - (y2 - fy) * (x0 - fx)) * inv_area;
        float w2 = 1.0f - w0 - w1;
        if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
        float z = w0 * sz[i0] + w1 * sz[i1] + w2 * sz[i2];
        size_t idx = (size_t)py * w + (size_t)px;
        if (z < 0.0f || z > zbuf[idx]) continue;
        zbuf[idx] = z;
        float r = (w0 * kCubeVerts[i0].color[0] + w1 * kCubeVerts[i1].color[0] + w2 * kCubeVerts[i2].color[0]) * shade;
        float g = (w0 * kCubeVerts[i0].color[1] + w1 * kCubeVerts[i1].color[1] + w2 * kCubeVerts[i2].color[1]) * shade;
        float b = (w0 * kCubeVerts[i0].color[2] + w1 * kCubeVerts[i1].color[2] + w2 * kCubeVerts[i2].color[2]) * shade;
        float a = w0 * kCubeVerts[i0].color[3] + w1 * kCubeVerts[i1].color[3] + w2 * kCubeVerts[i2].color[3];
        s->pixels[idx] = gpu_premul_argb(
          (uint8_t)fminf(255.f, fmaxf(0.f, roundf(r * 255.f))),
          (uint8_t)fminf(255.f, fmaxf(0.f, roundf(g * 255.f))),
          (uint8_t)fminf(255.f, fmaxf(0.f, roundf(b * 255.f))),
          (uint8_t)fminf(255.f, fmaxf(0.f, roundf(a * 255.f)))
        );
      }
    }
  }
  free(zbuf);
  return true;
}

static const char *builtin_vs_source(void) {
#if defined(SOKOL_METAL)
  return
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct Uniforms { float4x4 mvp; float4 light_dir; float4 params; };\n"
    "struct VsIn {\n"
    "  float3 pos [[attribute(0)]];\n"
    "  float3 normal [[attribute(1)]];\n"
    "  float4 color [[attribute(2)]];\n"
    "};\n"
    "struct VsOut {\n"
    "  float4 pos [[position]];\n"
    "  float3 normal;\n"
    "  float4 color;\n"
    "};\n"
    "vertex VsOut vs_main(VsIn in [[stage_in]], constant Uniforms &u [[buffer(0)]]) {\n"
    "  VsOut o;\n"
    "  o.pos = u.mvp * float4(in.pos, 1.0);\n"
    "  o.normal = in.normal;\n"
    "  o.color = in.color;\n"
    "  return o;\n"
    "}\n";
#elif defined(SOKOL_D3D11)
  return
    "cbuffer Uniforms : register(b0) { float4x4 mvp; float4 light_dir; float4 params; };\n"
    "struct VsIn { float3 pos : TEXCOORD0; float3 normal : TEXCOORD1; float4 color : TEXCOORD2; };\n"
    "struct VsOut { float4 pos : SV_Position; float3 normal : TEXCOORD0; float4 color : COLOR0; };\n"
    "VsOut vs_main(VsIn i) {\n"
    "  VsOut o;\n"
    "  o.pos = mul(mvp, float4(i.pos, 1.0));\n"
    "  o.normal = i.normal;\n"
    "  o.color = i.color;\n"
    "  return o;\n"
    "}\n";
#else
  return
    "#version 300 es\n"
    "uniform vec4 u_blk[6];\n"
    "layout(location=0) in vec3 a_pos;\n"
    "layout(location=1) in vec3 a_normal;\n"
    "layout(location=2) in vec4 a_color;\n"
    "out vec3 v_normal;\n"
    "out vec4 v_color;\n"
    "void main() {\n"
    "  mat4 mvp = mat4(u_blk[0], u_blk[1], u_blk[2], u_blk[3]);\n"
    "  gl_Position = mvp * vec4(a_pos, 1.0);\n"
    "  v_normal = a_normal;\n"
    "  v_color = a_color;\n"
    "}\n";
#endif
}

static const char *builtin_fs_source(void) {
#if defined(SOKOL_METAL)
  return
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct Uniforms { float4x4 mvp; float4 light_dir; float4 params; };\n"
    "struct VsOut {\n"
    "  float4 pos [[position]];\n"
    "  float3 normal;\n"
    "  float4 color;\n"
    "};\n"
    "fragment float4 fs_main(VsOut in [[stage_in]], constant Uniforms &u [[buffer(0)]]) {\n"
    "  float3 n = normalize(in.normal);\n"
    "  float3 l = normalize(u.light_dir.xyz);\n"
    "  float diff = max(dot(n, l), 0.0);\n"
    "  float3 rgb = in.color.rgb * (0.28 + 0.72 * diff);\n"
    "  float a = in.color.a;\n"
    "  return float4(rgb * a, a);\n"
    "}\n";
#elif defined(SOKOL_D3D11)
  return
    "cbuffer Uniforms : register(b0) { float4x4 mvp; float4 light_dir; float4 params; };\n"
    "struct VsOut { float4 pos : SV_Position; float3 normal : TEXCOORD0; float4 color : COLOR0; };\n"
    "float4 fs_main(VsOut i) : SV_Target {\n"
    "  float3 n = normalize(i.normal);\n"
    "  float3 l = normalize(light_dir.xyz);\n"
    "  float diff = max(dot(n, l), 0.0);\n"
    "  float3 rgb = i.color.rgb * (0.28 + 0.72 * diff);\n"
    "  float a = i.color.a;\n"
    "  return float4(rgb * a, a);\n"
    "}\n";
#else
  return
    "#version 300 es\n"
    "precision mediump float;\n"
    "uniform vec4 u_blk[6];\n"
    "in vec3 v_normal;\n"
    "in vec4 v_color;\n"
    "out vec4 frag_color;\n"
    "void main() {\n"
    "  vec3 n = normalize(v_normal);\n"
    "  vec3 l = normalize(u_blk[4].xyz);\n"
    "  float diff = max(dot(n, l), 0.0);\n"
    "  vec3 rgb = v_color.rgb * (0.28 + 0.72 * diff);\n"
    "  float a = v_color.a;\n"
    "  frag_color = vec4(rgb * a, a);\n"
    "}\n";
#endif
}

static bool gpu_activate_sw_fallback_locked(void) {
  g_sg_ready = false;
  g_gpu_sw_fallback = true;
  snprintf(g_gpu_backend_name, sizeof g_gpu_backend_name, "software-fallback");
  snprintf(g_gpu_device_name, sizeof g_gpu_device_name, "CPU Depth-Buffered Rasterizer");
  return true;
}

static bool gpu_ensure_backend_locked(void) {
  if (g_sg_ready || g_gpu_sw_fallback) return true;
#if defined(__APPLE__)
  g_mtl_device = MTLCreateSystemDefaultDevice();
  if (!g_mtl_device) return gpu_activate_sw_fallback_locked();
  const char *dname = [[g_mtl_device name] UTF8String];
  snprintf(g_gpu_backend_name, sizeof g_gpu_backend_name, "metal");
  snprintf(g_gpu_device_name, sizeof g_gpu_device_name, "%s", dname ? dname : "Apple Metal");
  sg_desc desc;
  memset(&desc, 0, sizeof desc);
  desc.environment.defaults.color_format = SG_PIXELFORMAT_BGRA8;
  desc.environment.defaults.depth_format = SG_PIXELFORMAT_DEPTH;
  desc.environment.defaults.sample_count = 1;
  desc.environment.metal.device = (__bridge const void *)g_mtl_device;
  sg_setup(&desc);
#elif defined(_WIN32)
  D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, &fl, 1, D3D11_SDK_VERSION, &g_d3d_dev, NULL, &g_d3d_ctx);
  const char *kind = "d3d11-hw";
  if (FAILED(hr)) {
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, flags, &fl, 1, D3D11_SDK_VERSION, &g_d3d_dev, NULL, &g_d3d_ctx);
    kind = "d3d11-warp";
  }
  if (FAILED(hr) || !g_d3d_dev || !g_d3d_ctx) {
    if (g_d3d_ctx) { ID3D11DeviceContext_Release(g_d3d_ctx); g_d3d_ctx = NULL; }
    if (g_d3d_dev) { ID3D11Device_Release(g_d3d_dev); g_d3d_dev = NULL; }
    return gpu_activate_sw_fallback_locked();
  }
  snprintf(g_gpu_backend_name, sizeof g_gpu_backend_name, "d3d11");
  snprintf(g_gpu_device_name, sizeof g_gpu_device_name, "%s", kind);
  sg_desc desc;
  memset(&desc, 0, sizeof desc);
  desc.environment.defaults.color_format = SG_PIXELFORMAT_BGRA8;
  desc.environment.defaults.depth_format = SG_PIXELFORMAT_DEPTH;
  desc.environment.defaults.sample_count = 1;
  desc.environment.d3d11.device = (const void *)g_d3d_dev;
  desc.environment.d3d11.device_context = (const void *)g_d3d_ctx;
  sg_setup(&desc);
#elif defined(__linux__)
  g_egl_lib = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
  g_gles_lib = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_LOCAL);
  bool egl_ok = false;
  if (g_egl_lib && g_gles_lib) {
    EGLDisplay (*p_eglGetDisplay)(void *) = (EGLDisplay (*)(void *))dlsym(g_egl_lib, "eglGetDisplay");
    EGLBoolean (*p_eglInitialize)(EGLDisplay, EGLint *, EGLint *) = (EGLBoolean (*)(EGLDisplay, EGLint *, EGLint *))dlsym(g_egl_lib, "eglInitialize");
    EGLBoolean (*p_eglBindAPI)(unsigned int) = (EGLBoolean (*)(unsigned int))dlsym(g_egl_lib, "eglBindAPI");
    EGLBoolean (*p_eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *) =
      (EGLBoolean (*)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *))dlsym(g_egl_lib, "eglChooseConfig");
    EGLContext (*p_eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *) =
      (EGLContext (*)(EGLDisplay, EGLConfig, EGLContext, const EGLint *))dlsym(g_egl_lib, "eglCreateContext");
    void *(*p_eglGetProcAddress)(const char *) = (void *(*)(const char *))dlsym(g_egl_lib, "eglGetProcAddress");
    p_eglMakeCurrent = (EGLBoolean (*)(EGLDisplay, EGLSurface, EGLSurface, EGLContext))dlsym(g_egl_lib, "eglMakeCurrent");
    p_eglDestroyContext = (EGLBoolean (*)(EGLDisplay, EGLContext))dlsym(g_egl_lib, "eglDestroyContext");
    p_eglTerminate = (EGLBoolean (*)(EGLDisplay))dlsym(g_egl_lib, "eglTerminate");
    if (p_eglGetDisplay && p_eglInitialize && p_eglBindAPI && p_eglChooseConfig && p_eglCreateContext && p_eglMakeCurrent) {
      g_egl_dpy = p_eglGetDisplay(NULL);
      if (g_egl_dpy && p_eglInitialize(g_egl_dpy, NULL, NULL)) {
        p_eglBindAPI(0x30A0); // EGL_OPENGL_ES_API
        const EGLint cfg_attr[] = {0x3040 /*EGL_RENDERABLE_TYPE*/, 0x0040 /*EGL_OPENGL_ES3_BIT*/, 0x3038 /*EGL_NONE*/};
        EGLConfig cfg = NULL;
        EGLint ncfg = 0;
        p_eglChooseConfig(g_egl_dpy, cfg_attr, &cfg, 1, &ncfg);
        const EGLint ctx_attr[] = {0x3098 /*EGL_CONTEXT_CLIENT_VERSION*/, 3, 0x3038 /*EGL_NONE*/};
        g_egl_ctx = ncfg > 0 ? p_eglCreateContext(g_egl_dpy, cfg, NULL, ctx_attr) : NULL;
        if (g_egl_ctx && p_eglMakeCurrent(g_egl_dpy, NULL, NULL, g_egl_ctx) &&
            kuaw_linux_egl_load_gles3(p_eglGetProcAddress, g_gles_lib)) {
          egl_ok = true;
        }
      }
    }
  }
  if (!egl_ok) {
    if (g_egl_dpy && p_eglMakeCurrent) p_eglMakeCurrent(g_egl_dpy, NULL, NULL, NULL);
    if (g_egl_dpy && g_egl_ctx && p_eglDestroyContext) p_eglDestroyContext(g_egl_dpy, g_egl_ctx);
    if (g_egl_dpy && p_eglTerminate) p_eglTerminate(g_egl_dpy);
    g_egl_ctx = NULL;
    g_egl_dpy = NULL;
    if (g_gles_lib) { dlclose(g_gles_lib); g_gles_lib = NULL; }
    if (g_egl_lib) { dlclose(g_egl_lib); g_egl_lib = NULL; }
    return gpu_activate_sw_fallback_locked();
  }
  snprintf(g_gpu_backend_name, sizeof g_gpu_backend_name, "egl-gles3");
  snprintf(g_gpu_device_name, sizeof g_gpu_device_name, "Wayland/EGL GLES3");
  sg_desc desc;
  memset(&desc, 0, sizeof desc);
  desc.environment.defaults.color_format = SG_PIXELFORMAT_RGBA8;
  desc.environment.defaults.depth_format = SG_PIXELFORMAT_DEPTH;
  desc.environment.defaults.sample_count = 1;
  sg_setup(&desc);
#endif
  if (!sg_isvalid()) return gpu_activate_sw_fallback_locked();

  sg_buffer_desc vbd;
  memset(&vbd, 0, sizeof vbd);
  vbd.usage.vertex_buffer = true;
  vbd.data = SG_RANGE(kCubeVerts);
  g_cube_vbuf = sg_make_buffer(&vbd);

  sg_buffer_desc ibd;
  memset(&ibd, 0, sizeof ibd);
  ibd.usage.index_buffer = true;
  ibd.data = SG_RANGE(kCubeIdx);
  g_cube_ibuf = sg_make_buffer(&ibd);

  sg_shader_desc sd;
  memset(&sd, 0, sizeof sd);
  sd.vertex_func.source = builtin_vs_source();
  sd.vertex_func.entry = "vs_main";
  sd.fragment_func.source = builtin_fs_source();
  sd.fragment_func.entry = "fs_main";
  sd.attrs[0].hlsl_sem_name = "TEXCOORD";
  sd.attrs[0].hlsl_sem_index = 0;
  sd.attrs[1].hlsl_sem_name = "TEXCOORD";
  sd.attrs[1].hlsl_sem_index = 1;
  sd.attrs[2].hlsl_sem_name = "TEXCOORD";
  sd.attrs[2].hlsl_sem_index = 2;
  sd.uniform_blocks[0].stage = SG_SHADERSTAGE_VERTEX;
  sd.uniform_blocks[0].size = sizeof(GpuUniforms);
  sd.uniform_blocks[0].msl_buffer_n = 0;
  sd.uniform_blocks[0].hlsl_register_b_n = 0;
  sd.uniform_blocks[0].glsl_uniforms[0].type = SG_UNIFORMTYPE_FLOAT4;
  sd.uniform_blocks[0].glsl_uniforms[0].array_count = 6;
  sd.uniform_blocks[0].glsl_uniforms[0].glsl_name = "u_blk";
  sd.uniform_blocks[1].stage = SG_SHADERSTAGE_FRAGMENT;
  sd.uniform_blocks[1].size = sizeof(GpuUniforms);
  sd.uniform_blocks[1].msl_buffer_n = 0;
  sd.uniform_blocks[1].hlsl_register_b_n = 0;
  sd.uniform_blocks[1].glsl_uniforms[0].type = SG_UNIFORMTYPE_FLOAT4;
  sd.uniform_blocks[1].glsl_uniforms[0].array_count = 6;
  sd.uniform_blocks[1].glsl_uniforms[0].glsl_name = "u_blk";
  g_builtin_shd = sg_make_shader(&sd);

  sg_pipeline_desc pd;
  memset(&pd, 0, sizeof pd);
  pd.shader = g_builtin_shd;
  pd.layout.attrs[0].format = SG_VERTEXFORMAT_FLOAT3;
  pd.layout.attrs[1].format = SG_VERTEXFORMAT_FLOAT3;
  pd.layout.attrs[2].format = SG_VERTEXFORMAT_FLOAT4;
  pd.index_type = SG_INDEXTYPE_UINT16;
  pd.cull_mode = SG_CULLMODE_BACK;
  pd.face_winding = SG_FACEWINDING_CCW;
  pd.depth.compare = SG_COMPAREFUNC_LESS_EQUAL;
  pd.depth.write_enabled = true;
  pd.depth.pixel_format = SG_PIXELFORMAT_DEPTH;
  pd.colors[0].pixel_format =
#if defined(__linux__)
    SG_PIXELFORMAT_RGBA8;
#else
    SG_PIXELFORMAT_BGRA8;
#endif
  g_builtin_pip = sg_make_pipeline(&pd);

  g_sg_ready = (sg_query_pipeline_state(g_builtin_pip) == SG_RESOURCESTATE_VALID);
  return g_sg_ready ? true : gpu_activate_sw_fallback_locked();
}

static void gpu_slot_release_targets(GpuSlot *s) {
  if (!g_sg_ready) return;
  if (s->color_view.id) { sg_destroy_view(s->color_view); s->color_view.id = 0; }
  if (s->depth_view.id) { sg_destroy_view(s->depth_view); s->depth_view.id = 0; }
  if (s->color_img.id) { sg_destroy_image(s->color_img); s->color_img.id = 0; }
  if (s->depth_img.id) { sg_destroy_image(s->depth_img); s->depth_img.id = 0; }
}

static bool gpu_slot_ensure_targets(GpuSlot *s, uint32_t w, uint32_t h) {
  w = w < 16u ? 16u : (w > 4096u ? 4096u : w);
  h = h < 16u ? 16u : (h > 4096u ? 4096u : h);
  if ((s->color_img.id || g_gpu_sw_fallback) && s->px_w == w && s->px_h == h && s->pixels) return true;
  gpu_slot_release_targets(s);
  free(s->pixels);
  s->pixels = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
  if (!s->pixels) return false;
  s->px_w = w;
  s->px_h = h;
  if (g_gpu_sw_fallback) return true;

  sg_image_desc cd;
  memset(&cd, 0, sizeof cd);
  cd.usage.color_attachment = true;
  cd.width = (int)w;
  cd.height = (int)h;
  cd.sample_count = 1;
  cd.pixel_format =
#if defined(__linux__)
    SG_PIXELFORMAT_RGBA8;
#else
    SG_PIXELFORMAT_BGRA8;
#endif
  s->color_img = sg_make_image(&cd);

  sg_image_desc dd;
  memset(&dd, 0, sizeof dd);
  dd.usage.depth_stencil_attachment = true;
  dd.width = (int)w;
  dd.height = (int)h;
  dd.sample_count = 1;
  dd.pixel_format = SG_PIXELFORMAT_DEPTH;
  s->depth_img = sg_make_image(&dd);

  sg_view_desc cvd;
  memset(&cvd, 0, sizeof cvd);
  cvd.color_attachment.image = s->color_img;
  s->color_view = sg_make_view(&cvd);

  sg_view_desc dvd;
  memset(&dvd, 0, sizeof dvd);
  dvd.depth_stencil_attachment.image = s->depth_img;
  s->depth_view = sg_make_view(&dvd);
  return s->color_view.id != 0 && s->depth_view.id != 0;
}

static bool gpu_readback_slot(GpuSlot *s) {
  if (!s || !s->pixels || !s->color_img.id) return false;
#if defined(__APPLE__)
  id<MTLCommandQueue> q = (__bridge id<MTLCommandQueue>)sg_mtl_command_queue();
  sg_mtl_image_info ii = sg_mtl_query_image_info(s->color_img);
  id<MTLTexture> tex = (__bridge id<MTLTexture>)ii.tex[ii.active_slot];
  if (!q || !tex || !g_mtl_device) return false;
  NSUInteger bpr = (NSUInteger)s->px_w * 4u;
  NSUInteger total_bytes = bpr * (NSUInteger)s->px_h;
  // sokol_gfx Metal 颜色附件默认采用 MTLStorageModePrivate（Apple Silicon GPU 帧压缩无 CPU 映射），必须经 MTLBlitCommandEncoder 解压拷入 Shared 缓冲
  id<MTLBuffer> rb = [g_mtl_device newBufferWithLength:total_bytes options:MTLResourceStorageModeShared];
  if (!rb) return false;
  id<MTLCommandBuffer> cb = [q commandBuffer];
  id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
  [blit copyFromTexture:tex
            sourceSlice:0
            sourceLevel:0
           sourceOrigin:MTLOriginMake(0, 0, 0)
             sourceSize:MTLSizeMake(s->px_w, s->px_h, 1)
               toBuffer:rb
      destinationOffset:0
 destinationBytesPerRow:bpr
destinationBytesPerImage:total_bytes];
  [blit endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  if (![rb contents]) return false;
  memcpy(s->pixels, [rb contents], (size_t)total_bytes);
  return true;
#elif defined(_WIN32)
  sg_d3d11_image_info ii = sg_d3d11_query_image_info(s->color_img);
  ID3D11Texture2D *src_tex = (ID3D11Texture2D *)ii.tex2d;
  if (!src_tex || !g_d3d_dev || !g_d3d_ctx) return false;
  D3D11_TEXTURE2D_DESC td;
  ID3D11Texture2D_GetDesc(src_tex, &td);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  td.MiscFlags = 0;
  ID3D11Texture2D *stg = NULL;
  if (FAILED(ID3D11Device_CreateTexture2D(g_d3d_dev, &td, NULL, &stg)) || !stg) return false;
  ID3D11DeviceContext_CopyResource(g_d3d_ctx, (ID3D11Resource *)stg, (ID3D11Resource *)src_tex);
  D3D11_MAPPED_SUBRESOURCE mp;
  bool ok = false;
  if (SUCCEEDED(ID3D11DeviceContext_Map(g_d3d_ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &mp))) {
    for (uint32_t y = 0; y < s->px_h; y++) {
      memcpy(s->pixels + (size_t)y * s->px_w, (const uint8_t *)mp.pData + (size_t)y * mp.RowPitch, (size_t)s->px_w * 4u);
    }
    ID3D11DeviceContext_Unmap(g_d3d_ctx, (ID3D11Resource *)stg, 0);
    ok = true;
  }
  ID3D11Texture2D_Release(stg);
  return ok;
#elif defined(__linux__)
  uint8_t *rgba = (uint8_t *)malloc((size_t)s->px_w * (size_t)s->px_h * 4u);
  if (!rgba) return false;
  sg_gl_image_info ii = sg_gl_query_image_info(s->color_img);
  GLuint fbo = 0;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ii.tex[ii.active_slot], 0);
  glFinish();
  glReadPixels(0, 0, (GLsizei)s->px_w, (GLsizei)s->px_h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
  for (uint32_t y = 0; y < s->px_h; y++) {
    uint32_t sy = s->px_h - 1u - y;
    for (uint32_t x = 0; x < s->px_w; x++) {
      const uint8_t *p = rgba + ((size_t)sy * s->px_w + x) * 4u;
      s->pixels[(size_t)y * s->px_w + x] = gpu_premul_argb(p[0], p[1], p[2], p[3]);
    }
  }
  free(rgba);
  return true;
#else
  return false;
#endif
}

static GpuSlot *gpu_find_locked(uint32_t id) {
  for (int i = 0; i < KUAW_MAX_GPU_SLOTS; i++) {
    if (g_gpu_slots[i] && g_gpu_slots[i]->id == id) return g_gpu_slots[i];
  }
  return NULL;
}

static void gpu_surf_paint(void *ud, void *g, const float box[4], const float dirty[4], float alpha) {
  (void)dirty;
  uint32_t gid = (uint32_t)(uintptr_t)ud;
  const KuawExtUiBridge *ui = g_gpu_host && g_gpu_host->get_ui_bridge ? g_gpu_host->get_ui_bridge() : NULL;
  const KuawExtSurfacePen *pen = ui ? ui->surface_pen : NULL;
  if (!pen || !pen->blit_argb) return;
  ext_mu_lock(&g_gpu_mu);
  GpuSlot *s = gpu_find_locked(gid);
  if (s && s->pixels && s->px_w && s->px_h) {
    pen->blit_argb(g, box[0], box[1], box[2], box[3], s->pixels, s->px_w, s->px_h, s->px_w, alpha);
  }
  ext_mu_unlock(&g_gpu_mu);
}

static bool gpu_surf_pointer(void *ud, uint32_t phase, uint32_t button, float x, float y, uint32_t mods) {
  uint32_t gid = (uint32_t)(uintptr_t)ud;
  if (g_gpu_host && g_gpu_host->emit_event) {
    ExtStr ev = {0};
    ext_str_add(&ev, "{\"gpuId\":");
    ext_str_add_i64(&ev, gid);
    ext_str_add(&ev, ",\"phase\":");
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
    g_gpu_host->emit_event("gpu", "pointer", ev.b ? ev.b : "{}", ev.len);
    ext_str_free(&ev);
  }
  return phase == SURF_DOWN;
}

static void gpu_surf_drop(void *ud) {
  uint32_t gid = (uint32_t)(uintptr_t)ud;
  ext_mu_lock(&g_gpu_mu);
  GpuSlot *s = gpu_find_locked(gid);
  if (s) s->node_id = 0;
  ext_mu_unlock(&g_gpu_mu);
}

static const KSurfaceOps GPU_SURF_OPS = {
  gpu_surf_paint,
  NULL,
  NULL,
  NULL,
  NULL,
  NULL,
  gpu_surf_pointer,
  NULL,
  NULL,
  gpu_surf_drop,
};

typedef struct {
  uint32_t gid;
  uint32_t node_id;
  int kind;
} GpuMainTask;

static void gpu_run_main(void *arg) {
  GpuMainTask *t = (GpuMainTask *)arg;
  if (g_gpu_host && t->node_id) {
    if (t->kind == 1 && g_gpu_host->surface_bind) {
      g_gpu_host->surface_bind(t->node_id, &GPU_SURF_OPS, (void *)(uintptr_t)t->gid);
    } else if (t->kind == 2 && g_gpu_host->surface_bind) {
      g_gpu_host->surface_bind(t->node_id, NULL, NULL);
    }
    if (t->kind != 2 && g_gpu_host->surface_damage) {
      g_gpu_host->surface_damage(t->node_id, NULL);
    }
  }
  const KuawExtUiBridge *ui = g_gpu_host && g_gpu_host->get_ui_bridge ? g_gpu_host->get_ui_bridge() : NULL;
  if (ui && ui->surface_pen && ui->surface_pen->request_frame) ui->surface_pen->request_frame();
  free(t);
}

static void gpu_post_main(uint32_t gid, uint32_t node_id, int kind) {
  if (!node_id) return;
  GpuMainTask *t = (GpuMainTask *)malloc(sizeof *t);
  if (!t) return;
  t->gid = gid;
  t->node_id = node_id;
  t->kind = kind;
  const KuawExtUiBridge *ui = g_gpu_host && g_gpu_host->get_ui_bridge ? g_gpu_host->get_ui_bridge() : NULL;
  if (ui && ui->run_on_main) ui->run_on_main(gpu_run_main, t);
  else gpu_run_main(t);
}

static inline void gpu_lock_and_bind(void) {
  ext_mu_lock(&g_gpu_mu);
#if defined(__linux__)
  if (g_sg_ready && g_egl_dpy && g_egl_ctx && p_eglMakeCurrent) {
    p_eglMakeCurrent(g_egl_dpy, NULL, NULL, g_egl_ctx);
  }
#endif
}

static inline void gpu_unbind_and_unlock(void) {
#if defined(__linux__)
  if (g_egl_dpy && p_eglMakeCurrent) {
    p_eglMakeCurrent(g_egl_dpy, NULL, NULL, NULL);
  }
#endif
  ext_mu_unlock(&g_gpu_mu);
}

static void gpu_method_info(KuawExtCall *call, KuawExtResult *res) {
  gpu_lock_and_bind();
  bool ok = gpu_ensure_backend_locked();
  ExtStr out = {0};
  ext_str_add(&out, "{\"engine\":\"sokol_gfx\",\"available\":");
  ext_str_add(&out, ok ? "true" : "false");
  ext_str_add(&out, ",\"backend\":");
  ext_str_add_json_str(&out, g_gpu_backend_name);
  ext_str_add(&out, ",\"device\":");
  ext_str_add_json_str(&out, g_gpu_device_name);
  ext_str_add(&out, ",\"forceEgl\":");
#if defined(SOKOL_FORCE_EGL)
  ext_str_add(&out, "true}");
#else
  ext_str_add(&out, "false}");
#endif
  gpu_unbind_and_unlock();
  kuaw_ext_ok_text(res, call->host, out.b ? out.b : "{}", out.len);
  ext_str_free(&out);
}

static void gpu_method_create(KuawExtCall *call, KuawExtResult *res) {
  uint32_t w = (uint32_t)fmax(16.0, (double)ext_json_i64(call->text, "width", 320));
  uint32_t h = (uint32_t)fmax(16.0, (double)ext_json_i64(call->text, "height", 240));
  float dpr = (float)fmax(0.5, ext_json_f64(call->text, "dpr", 1.0));
  gpu_lock_and_bind();
  if (!gpu_ensure_backend_locked()) {
    gpu_unbind_and_unlock();
    kuaw_ext_err(res, call->host, "初始化 sokol_gfx 原生 GPU 设备失败");
    return;
  }
  int idx = -1;
  for (int i = 0; i < KUAW_MAX_GPU_SLOTS; i++) if (!g_gpu_slots[i]) { idx = i; break; }
  if (idx < 0) {
    gpu_unbind_and_unlock();
    kuaw_ext_err(res, call->host, "GPU 画布实例数量已满");
    return;
  }
  GpuSlot *s = (GpuSlot *)calloc(1, sizeof *s);
  s->id = g_next_gpu_id++;
  s->dip_w = (float)w;
  s->dip_h = (float)h;
  s->dpr = dpr;
  if (!gpu_slot_ensure_targets(s, (uint32_t)llround((double)w * dpr), (uint32_t)llround((double)h * dpr))) {
    free(s->pixels);
    free(s);
    gpu_unbind_and_unlock();
    kuaw_ext_err(res, call->host, "分配 GPU 离屏渲染目标失败");
    return;
  }
  g_gpu_slots[idx] = s;
  uint32_t gid = s->id;
  gpu_unbind_and_unlock();

  ExtStr out = {0};
  ext_str_add(&out, "{\"gpuId\":");
  ext_str_add_i64(&out, gid);
  ext_str_add(&out, ",\"backend\":");
  ext_str_add_json_str(&out, g_gpu_backend_name);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void gpu_method_attach(KuawExtCall *call, KuawExtResult *res) {
  uint32_t gid = (uint32_t)ext_json_i64(call->text, "gpuId", 0);
  uint32_t nid = (uint32_t)ext_json_i64(call->text, "nodeId", 0);
  ext_mu_lock(&g_gpu_mu);
  GpuSlot *s = gpu_find_locked(gid);
  if (!s || !nid) {
    ext_mu_unlock(&g_gpu_mu);
    kuaw_ext_err(res, call->host, "无效的 gpuId 或 nodeId");
    return;
  }
  s->node_id = nid;
  ext_mu_unlock(&g_gpu_mu);
  gpu_post_main(gid, nid, 1);
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static void gpu_method_render_scene(KuawExtCall *call, KuawExtResult *res) {
  uint32_t gid = (uint32_t)ext_json_i64(call->text, "gpuId", 0);
  float ry = (float)ext_json_f64(call->text, "rotY", 0.65);
  float rx = (float)ext_json_f64(call->text, "rotX", 0.42);
  float bg_r = (float)ext_json_f64(call->text, "clearR", 0.06);
  float bg_g = (float)ext_json_f64(call->text, "clearG", 0.08);
  float bg_b = (float)ext_json_f64(call->text, "clearB", 0.14);
  float bg_a = (float)ext_json_f64(call->text, "clearA", 1.0);
  uint64_t t0 = call->host && call->host->now_ns ? call->host->now_ns() : 0;

  gpu_lock_and_bind();
  GpuSlot *s = gpu_find_locked(gid);
  if (!s || (!g_sg_ready && !g_gpu_sw_fallback)) {
    gpu_unbind_and_unlock();
    kuaw_ext_err(res, call->host, "找不到有效 GPU 画布实例");
    return;
  }
  float proj[16], view[16], rot[16], mv[16];
  GpuUniforms u;
  memset(&u, 0, sizeof u);
  mat4_perspective(proj, 1.04719755f /*60 deg*/, (float)s->px_w / (float)s->px_h, 0.1f, 50.0f);
  mat4_translate(view, 0.0f, 0.0f, -3.2f);
  mat4_rotate_yx(rot, ry, rx);
  mat4_mul(mv, view, rot);
  mat4_mul(u.mvp, proj, mv);
  u.light_dir[0] = 0.55f;
  u.light_dir[1] = 0.75f;
  u.light_dir[2] = 0.62f;
  u.light_dir[3] = 0.0f;
  u.params[0] = ry;
  u.params[1] = (float)s->px_w;
  u.params[2] = (float)s->px_h;
  u.params[3] = 1.0f;

  bool rb_ok = false;
  if (g_sg_ready) {
    sg_pass pass;
    memset(&pass, 0, sizeof pass);
    pass.attachments.colors[0] = s->color_view;
    pass.attachments.depth_stencil = s->depth_view;
    pass.action.colors[0].load_action = SG_LOADACTION_CLEAR;
    pass.action.colors[0].store_action = SG_STOREACTION_STORE;
    pass.action.colors[0].clear_value = (sg_color){bg_r * bg_a, bg_g * bg_a, bg_b * bg_a, bg_a};
    pass.action.depth.load_action = SG_LOADACTION_CLEAR;
    pass.action.depth.store_action = SG_STOREACTION_DONTCARE;
    pass.action.depth.clear_value = 1.0f;

    sg_bindings bind;
    memset(&bind, 0, sizeof bind);
    bind.vertex_buffers[0] = g_cube_vbuf;
    bind.index_buffer = g_cube_ibuf;

    sg_begin_pass(&pass);
    sg_apply_pipeline(s->has_custom_pip ? s->custom_pip : g_builtin_pip);
    sg_apply_bindings(&bind);
    sg_apply_uniforms(0, &SG_RANGE(u));
    sg_apply_uniforms(1, &SG_RANGE(u));
    sg_draw(0, 36, 1);
    sg_end_pass();
    sg_commit();

    rb_ok = gpu_readback_slot(s);
  } else {
    rb_ok = gpu_render_sw_fallback(s, &u, bg_r, bg_g, bg_b, bg_a);
  }
  uint32_t non_bg = 0;
  uint32_t bg_px = s->pixels ? s->pixels[0] : 0;
  for (size_t i = 0, n = (size_t)s->px_w * s->px_h; i < n; i++) {
    if (s->pixels[i] != bg_px && (s->pixels[i] >> 24) > 0) non_bg++;
  }
  s->frame_count++;
  uint64_t t1 = call->host && call->host->now_ns ? call->host->now_ns() : t0;
  s->last_render_ms = (double)(t1 - t0) / 1e6;
  double rms = s->last_render_ms;
  uint64_t fc = s->frame_count;
  uint32_t nid = s->node_id;
  gpu_unbind_and_unlock();

  if (nid) gpu_post_main(gid, nid, 0);
  if (!rb_ok) {
    kuaw_ext_err(res, call->host, "GPU 帧缓冲回读失败");
    return;
  }
  ExtStr out = {0};
  ext_str_add(&out, "{\"ok\":true,\"frames\":");
  ext_str_add_i64(&out, (int64_t)fc);
  ext_str_add(&out, ",\"shadedPixels\":");
  ext_str_add_i64(&out, non_bg);
  ext_str_add(&out, ",\"renderMs\":");
  ext_str_add_f64(&out, rms, 3);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void gpu_method_read_pixels(KuawExtCall *call, KuawExtResult *res) {
  uint32_t gid = (uint32_t)ext_json_i64(call->text, "gpuId", 0);
  ext_mu_lock(&g_gpu_mu);
  GpuSlot *s = gpu_find_locked(gid);
  if (!s || !s->pixels) {
    ext_mu_unlock(&g_gpu_mu);
    kuaw_ext_err(res, call->host, "找不到 GPU 画布像素缓冲");
    return;
  }
  size_t n = (size_t)s->px_w * (size_t)s->px_h;
  uint8_t *out = kuaw_ext_ok_alloc_buf(res, call->host, n * 4u);
  if (out) {
    for (size_t i = 0; i < n; i++) {
      uint32_t pm = s->pixels[i];
      uint8_t a = (uint8_t)(pm >> 24);
      uint8_t r = (uint8_t)((pm >> 16) & 255u);
      uint8_t g = (uint8_t)((pm >> 8) & 255u);
      uint8_t b = (uint8_t)(pm & 255u);
      if (a > 0u && a < 255u) {
        uint32_t ur = ((uint32_t)r * 255u + (a >> 1)) / a;
        uint32_t ug = ((uint32_t)g * 255u + (a >> 1)) / a;
        uint32_t ub = ((uint32_t)b * 255u + (a >> 1)) / a;
        r = (uint8_t)(ur > 255u ? 255u : ur);
        g = (uint8_t)(ug > 255u ? 255u : ug);
        b = (uint8_t)(ub > 255u ? 255u : ub);
      }
      out[i * 4u + 0] = r;
      out[i * 4u + 1] = g;
      out[i * 4u + 2] = b;
      out[i * 4u + 3] = a;
    }
  }
  ext_mu_unlock(&g_gpu_mu);
}

static void gpu_method_destroy(KuawExtCall *call, KuawExtResult *res) {
  uint32_t gid = (uint32_t)ext_json_i64(call->text, "gpuId", 0);
  uint32_t nid = 0;
  gpu_lock_and_bind();
  for (int i = 0; i < KUAW_MAX_GPU_SLOTS; i++) {
    GpuSlot *s = g_gpu_slots[i];
    if (s && s->id == gid) {
      nid = s->node_id;
      if (s->has_custom_pip) {
        if (s->custom_pip.id) sg_destroy_pipeline(s->custom_pip);
        if (s->custom_shd.id) sg_destroy_shader(s->custom_shd);
      }
      gpu_slot_release_targets(s);
      free(s->pixels);
      free(s);
      g_gpu_slots[i] = NULL;
      break;
    }
  }
  gpu_unbind_and_unlock();
  if (nid) gpu_post_main(gid, nid, 2);
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static bool gpu_on_init(const KuawExtHostApi *host, void **out_state) {
  g_gpu_host = host;
  if (out_state) *out_state = NULL;
  return true;
}

static void gpu_on_cleanup(const KuawExtHostApi *host, void *state) {
  (void)host; (void)state;
  gpu_lock_and_bind();
  for (int i = 0; i < KUAW_MAX_GPU_SLOTS; i++) {
    GpuSlot *s = g_gpu_slots[i];
    if (s) {
      if (s->has_custom_pip) {
        if (s->custom_pip.id) sg_destroy_pipeline(s->custom_pip);
        if (s->custom_shd.id) sg_destroy_shader(s->custom_shd);
      }
      gpu_slot_release_targets(s);
      free(s->pixels);
      free(s);
      g_gpu_slots[i] = NULL;
    }
  }
  if (g_sg_ready) {
    if (g_builtin_pip.id) sg_destroy_pipeline(g_builtin_pip);
    if (g_builtin_shd.id) sg_destroy_shader(g_builtin_shd);
    if (g_cube_vbuf.id) sg_destroy_buffer(g_cube_vbuf);
    if (g_cube_ibuf.id) sg_destroy_buffer(g_cube_ibuf);
    g_builtin_pip.id = g_builtin_shd.id = g_cube_vbuf.id = g_cube_ibuf.id = 0;
    sg_shutdown();
    g_sg_ready = false;
  }
  g_gpu_sw_fallback = false;
#if defined(__APPLE__)
  g_mtl_device = nil;
#elif defined(_WIN32)
  if (g_d3d_ctx) { ID3D11DeviceContext_Release(g_d3d_ctx); g_d3d_ctx = NULL; }
  if (g_d3d_dev) { ID3D11Device_Release(g_d3d_dev); g_d3d_dev = NULL; }
#elif defined(__linux__)
  if (g_egl_dpy && p_eglMakeCurrent) p_eglMakeCurrent(g_egl_dpy, NULL, NULL, NULL);
  if (g_egl_dpy && g_egl_ctx && p_eglDestroyContext) p_eglDestroyContext(g_egl_dpy, g_egl_ctx);
  if (g_egl_dpy && p_eglTerminate) p_eglTerminate(g_egl_dpy);
  g_egl_ctx = NULL;
  g_egl_dpy = NULL;
  if (g_gles_lib) { dlclose(g_gles_lib); g_gles_lib = NULL; }
  if (g_egl_lib) { dlclose(g_egl_lib); g_egl_lib = NULL; }
#endif
  ext_mu_unlock(&g_gpu_mu);
  g_gpu_host = NULL;
}

static const KuawExtMethod GPU_METHODS[] = {
  {"info", gpu_method_info, KUAW_EXT_SYNC},
  {"create", gpu_method_create, KUAW_EXT_SYNC},
  {"attach", gpu_method_attach, KUAW_EXT_SYNC},
  {"renderScene", gpu_method_render_scene, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"renderSceneSync", gpu_method_render_scene, KUAW_EXT_SYNC},
  {"readPixels", gpu_method_read_pixels, KUAW_EXT_SYNC},
  {"destroy", gpu_method_destroy, KUAW_EXT_SYNC},
};

static const KuawExtensionV1 GPU_EXT = {
  KUAW_EXT_ABI_V1,
  "gpu",
  "1.0.0",
  gpu_on_init,
  gpu_on_cleanup,
  GPU_METHODS,
  sizeof(GPU_METHODS) / sizeof(GPU_METHODS[0]),
};

KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_entry(void) { return &GPU_EXT; }
