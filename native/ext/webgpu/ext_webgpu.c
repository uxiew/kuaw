// @kuaw-ext/webgpu：基于标准 webgpu.h C ABI（wgpu-native v29.0.1.1，MIT / Apache-2.0）的原生 WebGPU 3D 与通用计算扩展。
// - 防坑红线 1（进程级单例哨兵）：同一进程严禁重复初始化两份 Dawn / wgpu-native 实例，通过进程级环境变量原子锁拦截重复实例；
// - 防坑红线 2（Apple Metal 预乘 Alpha）：macOS / iOS 半透明表面强制校验并锁定 WGPUCompositeAlphaMode_Premultiplied；
// - 完整支持 WGSL 3D 顶点/片元渲染管线（任意自定义网格 + 深度测试 + 256B 对齐 GPU 纹理回读 -> K_SURFACE 零转换贴图）与 @compute 计算着色器；
// - 无显卡 CI 容器 / IOKit 受限沙箱环境下自动优雅降级至内置 C11 WGSL @compute 解释器与深度缓冲 3D 光栅器。
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../ext_num.h"
#include "webgpu.h"
#include "wgpu.h"

#define KUAW_WGPU_SINGLETON_ENV "KUAW_WGPU_ACTIVE_INSTANCE_ADDR"
#define KUAW_MAX_WGPU_CTX 16
#define KUAW_MAX_WGPU_BUFS 128
#define KUAW_MAX_WGPU_SHADERS 64
#define KUAW_WGPU_SW_MAX_BUF (256ULL * 1024ULL * 1024ULL)

typedef struct {
  uint32_t id;
  bool active;
  WGPUBuffer buf;
  uint8_t *sw_data;
  uint64_t size;
  WGPUBufferUsage usage;
} WgpuBufSlot;

typedef struct {
  uint32_t id;
  bool active;
  WGPUShaderModule mod;
  char *sw_code;
} WgpuShaderSlot;

typedef struct {
  uint32_t id;
  uint32_t node_id;
  uint32_t px_w;
  uint32_t px_h;
  float dip_w;
  float dip_h;
  float dpr;
  WGPUCompositeAlphaMode alpha_mode;
  WGPUTexture color_tex;
  WGPUTextureView color_view;
  WGPUTexture depth_tex;
  WGPUTextureView depth_view;
  WGPUBuffer readback_buf;
  uint32_t padded_bpr;
  uint64_t readback_cap;
  uint32_t *pixels; // 本机端序 0xAARRGGBB 预乘像素
  uint64_t frame_count;
  double last_render_ms;
} WgpuSurfaceCtx;

static const KuawExtHostApi *g_wg_host = NULL;
static ExtMu g_wg_mu = EXT_MU_INIT;
static WGPUInstance g_wg_instance = NULL;
static WGPUAdapter g_wg_adapter = NULL;
static WGPUDevice g_wg_device = NULL;
static WGPUQueue g_wg_queue = NULL;
static bool g_wg_sw_fallback = false;
static bool g_wg_singleton_owned = false;
static char g_wg_vendor[128] = "";
static char g_wg_arch[128] = "";
static char g_wg_device_name[192] = "";
static char g_wg_backend[32] = "unknown";
static char g_wg_last_err[512] = "";

static WgpuSurfaceCtx *g_wg_ctxs[KUAW_MAX_WGPU_CTX];
static WgpuBufSlot g_wg_bufs[KUAW_MAX_WGPU_BUFS];
static WgpuShaderSlot g_wg_shaders[KUAW_MAX_WGPU_SHADERS];
static uint32_t g_next_ctx_id = 1;
static uint32_t g_next_buf_id = 1;
static uint32_t g_next_shd_id = 1;

static inline WGPUStringView wg_sv(const char *s) {
  WGPUStringView v;
  v.data = s;
  v.length = s ? strlen(s) : 0;
  return v;
}

static void wg_copy_sv(char *dst, size_t cap, WGPUStringView sv) {
  if (!dst || !cap) return;
  if (!sv.data || sv.length == 0) { dst[0] = 0; return; }
  size_t n = sv.length == WGPU_STRLEN ? strlen(sv.data) : sv.length;
  if (n >= cap) n = cap - 1;
  memcpy(dst, sv.data, n);
  dst[n] = 0;
}

static const char *wg_backend_str(WGPUBackendType t) {
  switch (t) {
    case WGPUBackendType_Metal: return "metal";
    case WGPUBackendType_Vulkan: return "vulkan";
    case WGPUBackendType_D3D12: return "d3d12";
    case WGPUBackendType_D3D11: return "d3d11";
    case WGPUBackendType_OpenGL: return "opengl";
    case WGPUBackendType_OpenGLES: return "opengles";
    case WGPUBackendType_WebGPU: return "webgpu";
    default: return "unknown";
  }
}

static bool wg_env_get(char *out, size_t cap) {
  if (!out || !cap) return false;
  out[0] = 0;
#ifdef _WIN32
  DWORD n = GetEnvironmentVariableA(KUAW_WGPU_SINGLETON_ENV, out, (DWORD)cap);
  return n > 0 && n < (DWORD)cap;
#else
  const char *v = getenv(KUAW_WGPU_SINGLETON_ENV);
  if (!v || !v[0]) return false;
  snprintf(out, cap, "%s", v);
  return true;
#endif
}

static void wg_env_set(const char *val) {
#ifdef _WIN32
  SetEnvironmentVariableA(KUAW_WGPU_SINGLETON_ENV, (val && val[0]) ? val : NULL);
#else
  if (val && val[0]) setenv(KUAW_WGPU_SINGLETON_ENV, val, 1);
  else unsetenv(KUAW_WGPU_SINGLETON_ENV);
#endif
}

static bool wg_acquire_process_singleton(char *err, size_t err_cap) {
  if (g_wg_singleton_owned) return true;
  char cur[128];
  char self_tag[64];
  snprintf(self_tag, sizeof self_tag, "wgpu:%p", (void *)&g_wg_instance);
  if (wg_env_get(cur, sizeof cur) && strcmp(cur, self_tag) != 0) {
    snprintf(err, err_cap, "检测到同一进程内已存在另一份 Dawn/wgpu 实例（%s），拒绝重复初始化以防图形驱动状态冲突", cur);
    return false;
  }
  wg_env_set(self_tag);
  g_wg_singleton_owned = true;
  return true;
}

static void wg_release_process_singleton(void) {
  if (!g_wg_singleton_owned) return;
  wg_env_set(NULL);
  g_wg_singleton_owned = false;
}

typedef struct {
  WGPUAdapter adapter;
  WGPURequestAdapterStatus status;
  bool done;
  char msg[256];
} WgAdapterWait;

static void on_adapter_cb(WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message, void *ud1, void *ud2) {
  (void)ud2;
  WgAdapterWait *w = (WgAdapterWait *)ud1;
  w->status = status;
  w->adapter = adapter;
  wg_copy_sv(w->msg, sizeof w->msg, message);
  w->done = true;
}

typedef struct {
  WGPUDevice device;
  WGPURequestDeviceStatus status;
  bool done;
  char msg[256];
} WgDeviceWait;

static void on_device_cb(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void *ud1, void *ud2) {
  (void)ud2;
  WgDeviceWait *w = (WgDeviceWait *)ud1;
  w->status = status;
  w->device = device;
  wg_copy_sv(w->msg, sizeof w->msg, message);
  w->done = true;
}

static void on_uncaptured_err_cb(WGPUDevice const *device, WGPUErrorType type, WGPUStringView message, void *ud1, void *ud2) {
  (void)device; (void)type; (void)ud1; (void)ud2;
  wg_copy_sv(g_wg_last_err, sizeof g_wg_last_err, message);
}

typedef struct {
  WGPUMapAsyncStatus status;
  bool done;
  char msg[256];
} WgMapWait;

static void on_map_cb(WGPUMapAsyncStatus status, WGPUStringView message, void *ud1, void *ud2) {
  (void)ud2;
  WgMapWait *w = (WgMapWait *)ud1;
  w->status = status;
  wg_copy_sv(w->msg, sizeof w->msg, message);
  w->done = true;
}

static bool wg_activate_sw_fallback_locked(void) {
  if (g_wg_queue) { wgpuQueueRelease(g_wg_queue); g_wg_queue = NULL; }
  if (g_wg_device) { wgpuDeviceDestroy(g_wg_device); wgpuDeviceRelease(g_wg_device); g_wg_device = NULL; }
  if (g_wg_adapter) { wgpuAdapterRelease(g_wg_adapter); g_wg_adapter = NULL; }
  if (g_wg_instance) { wgpuInstanceRelease(g_wg_instance); g_wg_instance = NULL; }
  g_wg_sw_fallback = true;
  snprintf(g_wg_vendor, sizeof g_wg_vendor, "kuaw");
  snprintf(g_wg_arch, sizeof g_wg_arch, "cpu-wgsl");
  snprintf(g_wg_device_name, sizeof g_wg_device_name, "CPU WGSL Software Fallback");
  snprintf(g_wg_backend, sizeof g_wg_backend, "software-fallback");
  return true;
}

static bool wg_ensure_device_locked(char *err, size_t err_cap) {
  if ((g_wg_device && g_wg_queue) || g_wg_sw_fallback) return true;
  if (!wg_acquire_process_singleton(err, err_cap)) return false;

  WGPUInstanceExtras extras;
  memset(&extras, 0, sizeof extras);
  extras.chain.sType = (WGPUSType)WGPUSType_InstanceExtras;
  extras.backends = WGPUInstanceBackend_All;

  WGPUInstanceDescriptor idesc;
  memset(&idesc, 0, sizeof idesc);
  idesc.nextInChain = &extras.chain;
  g_wg_instance = wgpuCreateInstance(&idesc);
  if (!g_wg_instance) {
    return wg_activate_sw_fallback_locked();
  }

  WGPURequestAdapterOptions aopts;
  memset(&aopts, 0, sizeof aopts);
  aopts.powerPreference = WGPUPowerPreference_HighPerformance;

  WgAdapterWait aw;
  memset(&aw, 0, sizeof aw);
  WGPURequestAdapterCallbackInfo acb;
  memset(&acb, 0, sizeof acb);
  acb.mode = WGPUCallbackMode_AllowSpontaneous;
  acb.callback = on_adapter_cb;
  acb.userdata1 = &aw;
  wgpuInstanceRequestAdapter(g_wg_instance, &aopts, acb);
  while (!aw.done) wgpuInstanceProcessEvents(g_wg_instance);
  if (aw.status != WGPURequestAdapterStatus_Success || !aw.adapter) {
    // 硬件独显/集显不可用时（如无显卡 CI / Lavapipe / WARP），先尝试请求系统级 ICD Fallback Adapter
    memset(&aw, 0, sizeof aw);
    memset(&aopts, 0, sizeof aopts);
    aopts.powerPreference = WGPUPowerPreference_LowPower;
    aopts.forceFallbackAdapter = 1;
    wgpuInstanceRequestAdapter(g_wg_instance, &aopts, acb);
    while (!aw.done) wgpuInstanceProcessEvents(g_wg_instance);
  }
  if (aw.status != WGPURequestAdapterStatus_Success || !aw.adapter) {
    // 无显卡容器或 IOKit 受限沙箱：保持进程级单例锁并切换至内置 C11 WGSL 软件回退引擎
    return wg_activate_sw_fallback_locked();
  }
  g_wg_adapter = aw.adapter;

  WGPUAdapterInfo info;
  memset(&info, 0, sizeof info);
  if (wgpuAdapterGetInfo(g_wg_adapter, &info) == WGPUStatus_Success) {
    wg_copy_sv(g_wg_vendor, sizeof g_wg_vendor, info.vendor);
    wg_copy_sv(g_wg_arch, sizeof g_wg_arch, info.architecture);
    wg_copy_sv(g_wg_device_name, sizeof g_wg_device_name, info.device.length ? info.device : info.description);
    snprintf(g_wg_backend, sizeof g_wg_backend, "%s", wg_backend_str(info.backendType));
    wgpuAdapterInfoFreeMembers(info);
  }

  WGPUDeviceDescriptor ddesc;
  memset(&ddesc, 0, sizeof ddesc);
  ddesc.label = wg_sv("kuaw-webgpu-device");
  ddesc.uncapturedErrorCallbackInfo.callback = on_uncaptured_err_cb;

  WgDeviceWait dw;
  memset(&dw, 0, sizeof dw);
  WGPURequestDeviceCallbackInfo dcb;
  memset(&dcb, 0, sizeof dcb);
  dcb.mode = WGPUCallbackMode_AllowSpontaneous;
  dcb.callback = on_device_cb;
  dcb.userdata1 = &dw;
  wgpuAdapterRequestDevice(g_wg_adapter, &ddesc, dcb);
  while (!dw.done) wgpuInstanceProcessEvents(g_wg_instance);
  if (dw.status != WGPURequestDeviceStatus_Success || !dw.device) {
    return wg_activate_sw_fallback_locked();
  }
  g_wg_device = dw.device;
  g_wg_queue = wgpuDeviceGetQueue(g_wg_device);
  if (!g_wg_queue) {
    return wg_activate_sw_fallback_locked();
  }
  return true;
}

static void wg_ctx_release_targets(WgpuSurfaceCtx *c) {
  if (c->color_view) { wgpuTextureViewRelease(c->color_view); c->color_view = NULL; }
  if (c->color_tex) { wgpuTextureDestroy(c->color_tex); wgpuTextureRelease(c->color_tex); c->color_tex = NULL; }
  if (c->depth_view) { wgpuTextureViewRelease(c->depth_view); c->depth_view = NULL; }
  if (c->depth_tex) { wgpuTextureDestroy(c->depth_tex); wgpuTextureRelease(c->depth_tex); c->depth_tex = NULL; }
  if (c->readback_buf) { wgpuBufferDestroy(c->readback_buf); wgpuBufferRelease(c->readback_buf); c->readback_buf = NULL; }
  c->readback_cap = 0;
}

static bool wg_ctx_ensure_targets(WgpuSurfaceCtx *c, uint32_t w, uint32_t h) {
  w = w < 16u ? 16u : (w > 4096u ? 4096u : w);
  h = h < 16u ? 16u : (h > 4096u ? 4096u : h);
  if ((c->color_tex || g_wg_sw_fallback) && c->px_w == w && c->px_h == h && c->pixels) return true;
  wg_ctx_release_targets(c);
  free(c->pixels);
  c->pixels = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
  if (!c->pixels) return false;
  c->px_w = w;
  c->px_h = h;
  c->padded_bpr = ((w * 4u) + 255u) & ~255u;
  c->readback_cap = (uint64_t)c->padded_bpr * (uint64_t)h;
  if (g_wg_sw_fallback) return true;

  WGPUTextureDescriptor td;
  memset(&td, 0, sizeof td);
  td.label = wg_sv("kuaw-wgpu-color");
  td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
  td.dimension = WGPUTextureDimension_2D;
  td.size = (WGPUExtent3D){w, h, 1};
  td.format = WGPUTextureFormat_BGRA8Unorm;
  td.mipLevelCount = 1;
  td.sampleCount = 1;
  c->color_tex = wgpuDeviceCreateTexture(g_wg_device, &td);
  c->color_view = c->color_tex ? wgpuTextureCreateView(c->color_tex, NULL) : NULL;

  WGPUTextureDescriptor dd;
  memset(&dd, 0, sizeof dd);
  dd.label = wg_sv("kuaw-wgpu-depth");
  dd.usage = WGPUTextureUsage_RenderAttachment;
  dd.dimension = WGPUTextureDimension_2D;
  dd.size = (WGPUExtent3D){w, h, 1};
  dd.format = WGPUTextureFormat_Depth24Plus;
  dd.mipLevelCount = 1;
  dd.sampleCount = 1;
  c->depth_tex = wgpuDeviceCreateTexture(g_wg_device, &dd);
  c->depth_view = c->depth_tex ? wgpuTextureCreateView(c->depth_tex, NULL) : NULL;

  WGPUBufferDescriptor bd;
  memset(&bd, 0, sizeof bd);
  bd.label = wg_sv("kuaw-wgpu-readback");
  bd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
  bd.size = c->readback_cap;
  c->readback_buf = wgpuDeviceCreateBuffer(g_wg_device, &bd);
  return c->color_view && c->depth_view && c->readback_buf;
}

static WgpuSurfaceCtx *wg_find_ctx_locked(uint32_t id) {
  for (int i = 0; i < KUAW_MAX_WGPU_CTX; i++) {
    if (g_wg_ctxs[i] && g_wg_ctxs[i]->id == id) return g_wg_ctxs[i];
  }
  return NULL;
}

static WgpuShaderSlot *wg_find_shd_locked(uint32_t id) {
  for (int i = 0; i < KUAW_MAX_WGPU_SHADERS; i++) {
    if (g_wg_shaders[i].active && g_wg_shaders[i].id == id) return &g_wg_shaders[i];
  }
  return NULL;
}

static WgpuBufSlot *wg_find_buf_locked(uint32_t id) {
  for (int i = 0; i < KUAW_MAX_WGPU_BUFS; i++) {
    if (g_wg_bufs[i].active && g_wg_bufs[i].id == id) return &g_wg_bufs[i];
  }
  return NULL;
}

/* ---------------- WGSL 软件回退引擎（校验器 + @compute 解释器 + 深度缓冲 3D 光栅器） ---------------- */

static inline bool wg_is_ident_start(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static inline bool wg_is_ident_ch(char c) {
  return wg_is_ident_start(c) || (c >= '0' && c <= '9');
}

static void wg_skip_ws_comments(const char **pp) {
  const char *p = *pp;
  while (p && *p) {
    if (ext_is_space(*p)) { p++; continue; }
    if (p[0] == '/' && p[1] == '/') {
      p += 2;
      while (*p && *p != '\n') p++;
      continue;
    }
    if (p[0] == '/' && p[1] == '*') {
      p += 2;
      while (*p && !(p[0] == '*' && p[1] == '/')) p++;
      if (*p) p += 2;
      continue;
    }
    break;
  }
  *pp = p;
}

static bool wg_validate_wgsl_basic(const char *code, size_t len) {
  if (!code || !len) return false;
  bool has_stage = strstr(code, "@vertex") != NULL || strstr(code, "@fragment") != NULL || strstr(code, "@compute") != NULL;
  if (!has_stage || !strstr(code, "fn ")) return false;
  int braces = 0, parens = 0;
  for (size_t i = 0; i < len; i++) {
    char c = code[i];
    if (c == '/' && i + 1 < len && code[i + 1] == '/') {
      while (i < len && code[i] != '\n') i++;
      continue;
    }
    if (c == '/' && i + 1 < len && code[i + 1] == '*') {
      i += 2;
      while (i + 1 < len && !(code[i] == '*' && code[i + 1] == '/')) i++;
      i++;
      continue;
    }
    if (c == '{') braces++;
    else if (c == '}') { braces--; if (braces < 0) return false; }
    else if (c == '(') parens++;
    else if (c == ')') { parens--; if (parens < 0) return false; }
  }
  return braces == 0 && parens == 0;
}

typedef enum {
  WG_ELEM_F32 = 0,
  WG_ELEM_U32 = 1,
  WG_ELEM_I32 = 2,
} WgSwElemKind;

typedef struct {
  char name[32];
  double val;
} WgSwVar;

typedef struct {
  uint8_t *buf;
  size_t elem_count;
  WgSwElemKind elem_kind;
  char arr_name[32];
  char gid_name[32];
  char lid_name[32];
  char wid_name[32];
  uint32_t gid[3];
  uint32_t lid[3];
  uint32_t wid[3];
  WgSwVar locals[16];
  int local_count;
  bool returned;
  bool err;
} WgSwComputeVm;

static double wg_sw_read_elem(const WgSwComputeVm *vm, size_t idx) {
  if (idx >= vm->elem_count) return 0.0;
  if (vm->elem_kind == WG_ELEM_U32) {
    uint32_t v = 0;
    memcpy(&v, vm->buf + idx * 4u, 4u);
    return (double)v;
  }
  if (vm->elem_kind == WG_ELEM_I32) {
    int32_t v = 0;
    memcpy(&v, vm->buf + idx * 4u, 4u);
    return (double)v;
  }
  float v = 0.0f;
  memcpy(&v, vm->buf + idx * 4u, 4u);
  return (double)v;
}

static void wg_sw_write_elem(WgSwComputeVm *vm, size_t idx, double val) {
  if (idx >= vm->elem_count) return;
  if (vm->elem_kind == WG_ELEM_U32) {
    uint32_t v = val <= 0.0 ? 0u : (val >= 4294967295.0 ? 4294967295u : (uint32_t)val);
    memcpy(vm->buf + idx * 4u, &v, 4u);
    return;
  }
  if (vm->elem_kind == WG_ELEM_I32) {
    int32_t v = val <= -2147483648.0 ? (int32_t)-2147483648LL : (val >= 2147483647.0 ? 2147483647 : (int32_t)val);
    memcpy(vm->buf + idx * 4u, &v, 4u);
    return;
  }
  float v = (float)val;
  memcpy(vm->buf + idx * 4u, &v, 4u);
}

static size_t wg_read_ident(const char **pp, char *out, size_t cap) {
  wg_skip_ws_comments(pp);
  const char *p = *pp;
  if (!p || !wg_is_ident_start(*p)) {
    if (out && cap) out[0] = 0;
    return 0;
  }
  size_t n = 0;
  while (wg_is_ident_ch(p[n])) n++;
  if (out && cap) {
    size_t c = n < cap - 1 ? n : cap - 1;
    memcpy(out, p, c);
    out[c] = 0;
  }
  *pp = p + n;
  return n;
}

static double wg_sw_eval_expr(WgSwComputeVm *vm, const char **pp, int depth);

static double wg_sw_eval_primary(WgSwComputeVm *vm, const char **pp, int depth) {
  if (depth > 32 || vm->err) { vm->err = true; return 0.0; }
  wg_skip_ws_comments(pp);
  const char *p = *pp;
  if (!p || !*p) { vm->err = true; return 0.0; }

  if (*p == '(') {
    p++;
    *pp = p;
    double v = wg_sw_eval_expr(vm, pp, depth + 1);
    wg_skip_ws_comments(pp);
    if (**pp == ')') (*pp)++;
    else vm->err = true;
    return v;
  }
  if (*p == '!') {
    *pp = p + 1;
    return wg_sw_eval_primary(vm, pp, depth + 1) == 0.0 ? 1.0 : 0.0;
  }
  if (*p == '-' && !(p[1] >= '0' && p[1] <= '9') && p[1] != '.') {
    *pp = p + 1;
    return -wg_sw_eval_primary(vm, pp, depth + 1);
  }
  if (*p == '+' && !(p[1] >= '0' && p[1] <= '9') && p[1] != '.') {
    *pp = p + 1;
    return wg_sw_eval_primary(vm, pp, depth + 1);
  }

  if ((*p >= '0' && *p <= '9') || *p == '.' || ((*p == '-' || *p == '+') && ((p[1] >= '0' && p[1] <= '9') || p[1] == '.'))) {
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
      uint64_t hv = 0;
      p += 2;
      while ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F')) {
        uint64_t d = (*p <= '9') ? (uint64_t)(*p - '0') : (uint64_t)((*p | 32) - 'a' + 10);
        hv = (hv << 4) | d;
        p++;
      }
      while (*p == 'u' || *p == 'i') p++;
      *pp = p;
      return (double)hv;
    }
    const char *end = NULL;
    double d = ext_parse_f64(p, &end);
    if (!end || end == p) { vm->err = true; return 0.0; }
    while (*end == 'f' || *end == 'u' || *end == 'i' || *end == 'h') end++;
    *pp = end;
    return d;
  }

  char id[32];
  if (!wg_read_ident(pp, id, sizeof id)) {
    vm->err = true;
    return 0.0;
  }
  if (strcmp(id, "true") == 0) return 1.0;
  if (strcmp(id, "false") == 0) return 0.0;

  wg_skip_ws_comments(pp);
  // 函数调用或类型转换
  if (**pp == '(') {
    (*pp)++;
    if (strcmp(id, "arrayLength") == 0) {
      wg_skip_ws_comments(pp);
      if (**pp == '&') (*pp)++;
      char target[32];
      wg_read_ident(pp, target, sizeof target);
      wg_skip_ws_comments(pp);
      if (**pp == ')') (*pp)++;
      return (double)vm->elem_count;
    }
    double args[3] = {0.0, 0.0, 0.0};
    int argc = 0;
    wg_skip_ws_comments(pp);
    if (**pp != ')') {
      while (argc < 3) {
        args[argc++] = wg_sw_eval_expr(vm, pp, depth + 1);
        wg_skip_ws_comments(pp);
        if (**pp == ',') { (*pp)++; continue; }
        break;
      }
    }
    if (**pp == ')') (*pp)++;
    else vm->err = true;

    if (strcmp(id, "f32") == 0) return (double)(float)args[0];
    if (strcmp(id, "u32") == 0) return args[0] <= 0.0 ? 0.0 : (double)(uint32_t)args[0];
    if (strcmp(id, "i32") == 0) return (double)(int32_t)args[0];
    if (strcmp(id, "abs") == 0) return fabs(args[0]);
    if (strcmp(id, "sqrt") == 0) return args[0] >= 0.0 ? sqrt(args[0]) : 0.0;
    if (strcmp(id, "sin") == 0) return sin(args[0]);
    if (strcmp(id, "cos") == 0) return cos(args[0]);
    if (strcmp(id, "tan") == 0) return tan(args[0]);
    if (strcmp(id, "exp") == 0) return exp(args[0]);
    if (strcmp(id, "log") == 0) return args[0] > 0.0 ? log(args[0]) : 0.0;
    if (strcmp(id, "floor") == 0) return floor(args[0]);
    if (strcmp(id, "ceil") == 0) return ceil(args[0]);
    if (strcmp(id, "round") == 0) return round(args[0]);
    if (strcmp(id, "fract") == 0) return args[0] - floor(args[0]);
    if (strcmp(id, "sign") == 0) return args[0] > 0.0 ? 1.0 : (args[0] < 0.0 ? -1.0 : 0.0);
    if (strcmp(id, "min") == 0 && argc >= 2) return fmin(args[0], args[1]);
    if (strcmp(id, "max") == 0 && argc >= 2) return fmax(args[0], args[1]);
    if (strcmp(id, "pow") == 0 && argc >= 2) return pow(args[0], args[1]);
    if (strcmp(id, "step") == 0 && argc >= 2) return args[1] < args[0] ? 0.0 : 1.0;
    if (strcmp(id, "clamp") == 0 && argc >= 3) return fmin(fmax(args[0], args[1]), args[2]);
    if (strcmp(id, "mix") == 0 && argc >= 3) return args[0] + (args[1] - args[0]) * args[2];
    if (strcmp(id, "fma") == 0 && argc >= 3) return args[0] * args[1] + args[2];
    if (strcmp(id, "select") == 0 && argc >= 3) return args[2] != 0.0 ? args[1] : args[0];
    vm->err = true;
    return 0.0;
  }

  // vec3 内建轴访问（gid.x / lid.y / wid.z）
  if (**pp == '.') {
    (*pp)++;
    char comp[16];
    wg_read_ident(pp, comp, sizeof comp);
    int axis = (comp[0] == 'y' || comp[0] == 'g') ? 1 : ((comp[0] == 'z' || comp[0] == 'b') ? 2 : 0);
    if (strcmp(id, vm->gid_name) == 0) return (double)vm->gid[axis];
    if (strcmp(id, vm->lid_name) == 0) return (double)vm->lid[axis];
    if (strcmp(id, vm->wid_name) == 0) return (double)vm->wid[axis];
    vm->err = true;
    return 0.0;
  }

  // 存储数组下标读取 data[idx]
  if (**pp == '[') {
    (*pp)++;
    double idx_d = wg_sw_eval_expr(vm, pp, depth + 1);
    wg_skip_ws_comments(pp);
    if (**pp == ']') (*pp)++;
    else vm->err = true;
    if (strcmp(id, vm->arr_name) != 0) { vm->err = true; return 0.0; }
    if (idx_d < 0.0 || (size_t)idx_d >= vm->elem_count) return 0.0;
    return wg_sw_read_elem(vm, (size_t)idx_d);
  }

  for (int i = vm->local_count - 1; i >= 0; i--) {
    if (strcmp(vm->locals[i].name, id) == 0) return vm->locals[i].val;
  }
  vm->err = true;
  return 0.0;
}

static double wg_sw_eval_mul(WgSwComputeVm *vm, const char **pp, int depth) {
  double v = wg_sw_eval_primary(vm, pp, depth);
  while (!vm->err) {
    wg_skip_ws_comments(pp);
    char op = **pp;
    if ((op != '*' && op != '/' && op != '%') || (*pp)[1] == '=') break;
    (*pp)++;
    double rhs = wg_sw_eval_primary(vm, pp, depth + 1);
    if (op == '*') v *= rhs;
    else if (op == '/') v = fabs(rhs) > 1e-30 ? (v / rhs) : 0.0;
    else v = fabs(rhs) > 1e-30 ? fmod(v, rhs) : 0.0;
  }
  return v;
}

static double wg_sw_eval_add(WgSwComputeVm *vm, const char **pp, int depth) {
  double v = wg_sw_eval_mul(vm, pp, depth);
  while (!vm->err) {
    wg_skip_ws_comments(pp);
    char op = **pp;
    if ((op != '+' && op != '-') || (*pp)[1] == '=') break;
    (*pp)++;
    double rhs = wg_sw_eval_mul(vm, pp, depth + 1);
    if (op == '+') v += rhs;
    else v -= rhs;
  }
  return v;
}

static double wg_sw_eval_cmp(WgSwComputeVm *vm, const char **pp, int depth) {
  double v = wg_sw_eval_add(vm, pp, depth);
  while (!vm->err) {
    wg_skip_ws_comments(pp);
    const char *p = *pp;
    if (p[0] == '=' && p[1] == '=') { *pp = p + 2; double r = wg_sw_eval_add(vm, pp, depth + 1); v = (v == r) ? 1.0 : 0.0; }
    else if (p[0] == '!' && p[1] == '=') { *pp = p + 2; double r = wg_sw_eval_add(vm, pp, depth + 1); v = (v != r) ? 1.0 : 0.0; }
    else if (p[0] == '<' && p[1] == '=') { *pp = p + 2; double r = wg_sw_eval_add(vm, pp, depth + 1); v = (v <= r) ? 1.0 : 0.0; }
    else if (p[0] == '>' && p[1] == '=') { *pp = p + 2; double r = wg_sw_eval_add(vm, pp, depth + 1); v = (v >= r) ? 1.0 : 0.0; }
    else if (p[0] == '<' && p[1] != '<') { *pp = p + 1; double r = wg_sw_eval_add(vm, pp, depth + 1); v = (v < r) ? 1.0 : 0.0; }
    else if (p[0] == '>' && p[1] != '>') { *pp = p + 1; double r = wg_sw_eval_add(vm, pp, depth + 1); v = (v > r) ? 1.0 : 0.0; }
    else break;
  }
  return v;
}

static double wg_sw_eval_expr(WgSwComputeVm *vm, const char **pp, int depth) {
  double v = wg_sw_eval_cmp(vm, pp, depth);
  while (!vm->err) {
    wg_skip_ws_comments(pp);
    const char *p = *pp;
    if (p[0] == '&' && p[1] == '&') {
      *pp = p + 2;
      double r = wg_sw_eval_cmp(vm, pp, depth + 1);
      v = (v != 0.0 && r != 0.0) ? 1.0 : 0.0;
    } else if (p[0] == '|' && p[1] == '|') {
      *pp = p + 2;
      double r = wg_sw_eval_cmp(vm, pp, depth + 1);
      v = (v != 0.0 || r != 0.0) ? 1.0 : 0.0;
    } else {
      break;
    }
  }
  return v;
}

static const char *wg_find_matching_brace(const char *open_brace) {
  if (!open_brace || *open_brace != '{') return NULL;
  int d = 0;
  for (const char *p = open_brace; *p; p++) {
    if (p[0] == '/' && p[1] == '/') { while (*p && *p != '\n') p++; if (!*p) break; continue; }
    if (p[0] == '/' && p[1] == '*') { p += 2; while (*p && !(p[0] == '*' && p[1] == '/')) p++; if (!*p) break; p++; continue; }
    if (*p == '{') d++;
    else if (*p == '}') { d--; if (d == 0) return p; }
  }
  return NULL;
}

static void wg_sw_exec_block(WgSwComputeVm *vm, const char *p, const char *end, int depth) {
  if (depth > 16 || vm->err || vm->returned) return;
  while (p < end && !vm->err && !vm->returned) {
    wg_skip_ws_comments(&p);
    if (p >= end || !*p || *p == '}') break;
    if (*p == ';') { p++; continue; }
    if (*p == '{') {
      const char *sub_end = wg_find_matching_brace(p);
      if (!sub_end || sub_end > end) { vm->err = true; return; }
      int saved_locals = vm->local_count;
      wg_sw_exec_block(vm, p + 1, sub_end, depth + 1);
      vm->local_count = saved_locals;
      p = sub_end + 1;
      continue;
    }

    char kw[32];
    const char *stmt_start = p;
    if (!wg_read_ident(&p, kw, sizeof kw)) { vm->err = true; return; }

    if (strcmp(kw, "return") == 0) {
      while (p < end && *p != ';') p++;
      if (p < end && *p == ';') p++;
      vm->returned = true;
      return;
    }

    if (strcmp(kw, "if") == 0) {
      double cond = wg_sw_eval_expr(vm, &p, 0);
      wg_skip_ws_comments(&p);
      if (p >= end || *p != '{') { vm->err = true; return; }
      const char *if_end = wg_find_matching_brace(p);
      if (!if_end || if_end > end) { vm->err = true; return; }
      const char *after = if_end + 1;
      if (cond != 0.0) {
        int saved_locals = vm->local_count;
        wg_sw_exec_block(vm, p + 1, if_end, depth + 1);
        vm->local_count = saved_locals;
      }
      wg_skip_ws_comments(&after);
      const char *save_after = after;
      char maybe_else[16];
      if (after < end && wg_read_ident(&after, maybe_else, sizeof maybe_else) && strcmp(maybe_else, "else") == 0) {
        wg_skip_ws_comments(&after);
        if (after < end && *after == '{') {
          const char *el_end = wg_find_matching_brace(after);
          if (!el_end || el_end > end) { vm->err = true; return; }
          if (cond == 0.0) {
            int saved_locals = vm->local_count;
            wg_sw_exec_block(vm, after + 1, el_end, depth + 1);
            vm->local_count = saved_locals;
          }
          p = el_end + 1;
          continue;
        }
      }
      p = save_after;
      continue;
    }

    if (strcmp(kw, "let") == 0 || strcmp(kw, "var") == 0 || strcmp(kw, "const") == 0) {
      char vname[32];
      if (!wg_read_ident(&p, vname, sizeof vname)) { vm->err = true; return; }
      wg_skip_ws_comments(&p);
      if (*p == ':') {
        p++;
        while (p < end && *p != '=' && *p != ';') p++;
      }
      double init_v = 0.0;
      if (p < end && *p == '=') {
        p++;
        init_v = wg_sw_eval_expr(vm, &p, 0);
      }
      wg_skip_ws_comments(&p);
      if (p < end && *p == ';') p++;
      if (vm->local_count < 16) {
        snprintf(vm->locals[vm->local_count].name, sizeof vm->locals[0].name, "%s", vname);
        vm->locals[vm->local_count].val = init_v;
        vm->local_count++;
      }
      continue;
    }

    // 赋值语句：<arr>[idx] = expr; 或 <local> = expr;（支持 +=, -=, *=, /=）
    wg_skip_ws_comments(&p);
    if (*p == '[') {
      p++;
      double idx_d = wg_sw_eval_expr(vm, &p, 0);
      wg_skip_ws_comments(&p);
      if (*p != ']') { vm->err = true; return; }
      p++;
      wg_skip_ws_comments(&p);
      char op = 0;
      if ((*p == '+' || *p == '-' || *p == '*' || *p == '/') && p[1] == '=') { op = *p; p += 2; }
      else if (*p == '=') p++;
      else { vm->err = true; return; }
      double rhs = wg_sw_eval_expr(vm, &p, 0);
      wg_skip_ws_comments(&p);
      if (p < end && *p == ';') p++;
      if (strcmp(kw, vm->arr_name) == 0 && idx_d >= 0.0 && (size_t)idx_d < vm->elem_count) {
        size_t idx = (size_t)idx_d;
        double cur = op ? wg_sw_read_elem(vm, idx) : 0.0;
        double nv = op == '+' ? cur + rhs : (op == '-' ? cur - rhs : (op == '*' ? cur * rhs : (op == '/' ? (fabs(rhs) > 1e-30 ? cur / rhs : 0.0) : rhs)));
        wg_sw_write_elem(vm, idx, nv);
      }
      continue;
    }

    char op = 0;
    if ((*p == '+' || *p == '-' || *p == '*' || *p == '/') && p[1] == '=') { op = *p; p += 2; }
    else if (*p == '=') p++;
    else { (void)stmt_start; vm->err = true; return; }
    double rhs = wg_sw_eval_expr(vm, &p, 0);
    wg_skip_ws_comments(&p);
    if (p < end && *p == ';') p++;
    bool found = false;
    for (int i = vm->local_count - 1; i >= 0; i--) {
      if (strcmp(vm->locals[i].name, kw) == 0) {
        double cur = vm->locals[i].val;
        vm->locals[i].val = op == '+' ? cur + rhs : (op == '-' ? cur - rhs : (op == '*' ? cur * rhs : (op == '/' ? (fabs(rhs) > 1e-30 ? cur / rhs : 0.0) : rhs)));
        found = true;
        break;
      }
    }
    if (!found) { vm->err = true; return; }
  }
}

static void wg_parse_builtin_param(const char *params, size_t plen, const char *builtin_key, char *out, size_t cap, const char *fallback) {
  snprintf(out, cap, "%s", fallback);
  const char *hit = strstr(params, builtin_key);
  if (!hit || (size_t)(hit - params) >= plen) return;
  const char *p = strchr(hit, ')');
  if (!p || (size_t)(p - params) >= plen) return;
  p++;
  char tmp[32];
  if (wg_read_ident(&p, tmp, sizeof tmp) && (size_t)(p - params) <= plen + 32) {
    snprintf(out, cap, "%s", tmp);
  }
}

static bool wg_sw_run_compute(const char *code, const char *ep, uint32_t wx, uint32_t wy, uint32_t wz, uint8_t *buf, uint64_t byte_len) {
  if (!code || !buf || byte_len < 4 || !wg_validate_wgsl_basic(code, strlen(code))) return false;
  WgSwComputeVm vm;
  memset(&vm, 0, sizeof vm);
  vm.buf = buf;
  vm.elem_count = (size_t)(byte_len / 4ULL);
  vm.elem_kind = WG_ELEM_F32;
  snprintf(vm.arr_name, sizeof vm.arr_name, "data");

  // 解析存储缓冲变量名与元素类型：var<storage...> <arr_name> : array<f32|u32|i32>
  const char *vs = strstr(code, "var<storage");
  if (vs) {
    const char *gt = strchr(vs, '>');
    if (gt) {
      const char *p = gt + 1;
      char aname[32];
      if (wg_read_ident(&p, aname, sizeof aname)) {
        snprintf(vm.arr_name, sizeof vm.arr_name, "%s", aname);
      }
      const char *arr_kw = strstr(p, "array<");
      if (arr_kw) {
        if (strncmp(arr_kw + 6, "u32", 3) == 0) vm.elem_kind = WG_ELEM_U32;
        else if (strncmp(arr_kw + 6, "i32", 3) == 0) vm.elem_kind = WG_ELEM_I32;
      }
    }
  }

  uint32_t lx = 1, ly = 1, lz = 1;
  const char *wgs = strstr(code, "@workgroup_size");
  if (wgs) {
    const char *lp = strchr(wgs, '(');
    if (lp) {
      const char *p = lp + 1;
      const char *e1 = NULL;
      double d1 = ext_parse_f64(p, &e1);
      if (e1 && e1 != p && d1 >= 1.0) {
        lx = (uint32_t)fmin(1024.0, d1);
        p = e1;
        wg_skip_ws_comments(&p);
        if (*p == ',') {
          p++;
          double d2 = ext_parse_f64(p, &e1);
          if (e1 && e1 != p && d2 >= 1.0) {
            ly = (uint32_t)fmin(1024.0, d2);
            p = e1;
            wg_skip_ws_comments(&p);
            if (*p == ',') {
              p++;
              double d3 = ext_parse_f64(p, &e1);
              if (e1 && e1 != p && d3 >= 1.0) lz = (uint32_t)fmin(1024.0, d3);
            }
          }
        }
      }
    }
  }

  // 定位目标入口函数
  const char *fn_pos = NULL;
  if (ep && ep[0]) {
    char pat[80];
    snprintf(pat, sizeof pat, "fn %s", ep);
    fn_pos = strstr(code, pat);
  }
  if (!fn_pos) {
    const char *cmp = strstr(code, "@compute");
    fn_pos = cmp ? strstr(cmp, "fn ") : NULL;
  }
  if (!fn_pos) return false;

  const char *p_open = strchr(fn_pos, '(');
  const char *p_close = p_open ? strchr(p_open, ')') : NULL;
  const char *b_open = p_close ? strchr(p_close, '{') : NULL;
  const char *b_close = b_open ? wg_find_matching_brace(b_open) : NULL;
  if (!p_open || !p_close || !b_open || !b_close) return false;

  size_t plen = (size_t)(p_close - p_open);
  wg_parse_builtin_param(p_open, plen, "global_invocation_id", vm.gid_name, sizeof vm.gid_name, "gid");
  wg_parse_builtin_param(p_open, plen, "local_invocation_id", vm.lid_name, sizeof vm.lid_name, "lid");
  wg_parse_builtin_param(p_open, plen, "workgroup_id", vm.wid_name, sizeof vm.wid_name, "wid");

  uint64_t total_inv = (uint64_t)wx * lx * (uint64_t)wy * ly * (uint64_t)wz * lz;
  if (total_inv > 4ULL * 1024ULL * 1024ULL) return false;

  for (uint32_t gz_w = 0; gz_w < wz; gz_w++) {
    for (uint32_t gy_w = 0; gy_w < wy; gy_w++) {
      for (uint32_t gx_w = 0; gx_w < wx; gx_w++) {
        for (uint32_t lz_i = 0; lz_i < lz; lz_i++) {
          for (uint32_t ly_i = 0; ly_i < ly; ly_i++) {
            for (uint32_t lx_i = 0; lx_i < lx; lx_i++) {
              vm.wid[0] = gx_w; vm.wid[1] = gy_w; vm.wid[2] = gz_w;
              vm.lid[0] = lx_i; vm.lid[1] = ly_i; vm.lid[2] = lz_i;
              vm.gid[0] = gx_w * lx + lx_i;
              vm.gid[1] = gy_w * ly + ly_i;
              vm.gid[2] = gz_w * lz + lz_i;
              vm.local_count = 0;
              vm.returned = false;
              wg_sw_exec_block(&vm, b_open + 1, b_close, 0);
              if (vm.err) return false;
            }
          }
        }
      }
    }
  }
  return true;
}

typedef struct {
  float pos[3];
  float normal[3];
  float color[4];
} WgVert3D;

static inline uint32_t wg_premul_argb(float r, float g, float b, float a) {
  float ca = fminf(1.0f, fmaxf(0.0f, a));
  uint32_t pr = (uint32_t)fminf(255.0f, fmaxf(0.0f, roundf(fminf(1.0f, fmaxf(0.0f, r)) * ca * 255.0f)));
  uint32_t pg = (uint32_t)fminf(255.0f, fmaxf(0.0f, roundf(fminf(1.0f, fmaxf(0.0f, g)) * ca * 255.0f)));
  uint32_t pb = (uint32_t)fminf(255.0f, fmaxf(0.0f, roundf(fminf(1.0f, fmaxf(0.0f, b)) * ca * 255.0f)));
  uint32_t pa = (uint32_t)fminf(255.0f, fmaxf(0.0f, roundf(ca * 255.0f)));
  return (pa << 24) | (pr << 16) | (pg << 8) | pb;
}

static bool wg_sw_render_3d(
  WgpuSurfaceCtx *c,
  const float uniform_f32[20],
  const WgVert3D *verts,
  uint32_t vcount,
  const uint16_t *indices,
  uint32_t icount,
  double cr, double cg, double cb, double ca,
  uint32_t *out_shaded
) {
  if (!c || !c->pixels || !c->px_w || !c->px_h || !verts || !vcount || !indices || icount < 3) return false;
  uint32_t w = c->px_w, h = c->px_h;
  size_t n = (size_t)w * (size_t)h;
  float *zbuf = (float *)malloc(n * sizeof(float));
  float *sx = (float *)malloc((size_t)vcount * sizeof(float));
  float *sy = (float *)malloc((size_t)vcount * sizeof(float));
  float *sz = (float *)malloc((size_t)vcount * sizeof(float));
  uint8_t *vis = (uint8_t *)malloc((size_t)vcount);
  if (!zbuf || !sx || !sy || !sz || !vis) {
    free(zbuf); free(sx); free(sy); free(sz); free(vis);
    return false;
  }

  uint32_t clear_px = wg_premul_argb((float)cr, (float)cg, (float)cb, (float)ca);
  for (size_t i = 0; i < n; i++) {
    c->pixels[i] = clear_px;
    zbuf[i] = 1.0f;
  }

  const float *mvp = uniform_f32;
  float lx = uniform_f32[16], ly = uniform_f32[17], lz = uniform_f32[18];
  float llen = sqrtf(lx * lx + ly * ly + lz * lz);
  if (llen > 1e-6f) { lx /= llen; ly /= llen; lz /= llen; }

  for (uint32_t i = 0; i < vcount; i++) {
    const float *p = verts[i].pos;
    float cx = mvp[0] * p[0] + mvp[4] * p[1] + mvp[8] * p[2] + mvp[12];
    float cy = mvp[1] * p[0] + mvp[5] * p[1] + mvp[9] * p[2] + mvp[13];
    float cz = mvp[2] * p[0] + mvp[6] * p[1] + mvp[10] * p[2] + mvp[14];
    float cw = mvp[3] * p[0] + mvp[7] * p[1] + mvp[11] * p[2] + mvp[15];
    vis[i] = cw > 1e-4f ? 1u : 0u;
    if (vis[i]) {
      float inv = 1.0f / cw;
      sx[i] = (cx * inv * 0.5f + 0.5f) * (float)w;
      sy[i] = (0.5f - cy * inv * 0.5f) * (float)h;
      sz[i] = cz * inv;
    }
  }

  for (uint32_t t = 0; t + 2 < icount; t += 3) {
    uint16_t i0 = indices[t], i1 = indices[t + 1], i2 = indices[t + 2];
    if (i0 >= vcount || i1 >= vcount || i2 >= vcount) continue;
    if (!vis[i0] || !vis[i1] || !vis[i2]) continue;
    float x0 = sx[i0], y0 = sy[i0], x1 = sx[i1], y1 = sy[i1], x2 = sx[i2], y2 = sy[i2];
    float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area >= -1e-3f) continue; // CCW 正面在屏幕 Y 向下坐标系中叉积为负，背面剔除
    float inv_area = 1.0f / area;
    int min_x = (int)floorf(fminf(x0, fminf(x1, x2)));
    int max_x = (int)ceilf(fmaxf(x0, fmaxf(x1, x2)));
    int min_y = (int)floorf(fminf(y0, fminf(y1, y2)));
    int max_y = (int)ceilf(fmaxf(y0, fmaxf(y1, y2)));
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x > (int)w - 1) max_x = (int)w - 1;
    if (max_y > (int)h - 1) max_y = (int)h - 1;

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
        if (z < 0.0f || z >= zbuf[idx]) continue;
        zbuf[idx] = z;

        float nx = w0 * verts[i0].normal[0] + w1 * verts[i1].normal[0] + w2 * verts[i2].normal[0];
        float ny = w0 * verts[i0].normal[1] + w1 * verts[i1].normal[1] + w2 * verts[i2].normal[1];
        float nz = w0 * verts[i0].normal[2] + w1 * verts[i1].normal[2] + w2 * verts[i2].normal[2];
        float nlen = sqrtf(nx * nx + ny * ny + nz * nz);
        if (nlen > 1e-6f) { nx /= nlen; ny /= nlen; nz /= nlen; }
        float diff = fmaxf(0.0f, nx * lx + ny * ly + nz * lz);
        // reflect(-l, n) = -l + 2*dot(n, l)*n，取 z 分量计算高光
        float rz = -lz + 2.0f * (nx * lx + ny * ly + nz * lz) * nz;
        float spec = rz > 0.0f ? powf(rz, 16.0f) * 0.25f : 0.0f;
        float shade = 0.25f + 0.75f * diff;

        float r = (w0 * verts[i0].color[0] + w1 * verts[i1].color[0] + w2 * verts[i2].color[0]) * shade + spec;
        float g = (w0 * verts[i0].color[1] + w1 * verts[i1].color[1] + w2 * verts[i2].color[1]) * shade + spec;
        float b = (w0 * verts[i0].color[2] + w1 * verts[i1].color[2] + w2 * verts[i2].color[2]) * shade + spec;
        float a = w0 * verts[i0].color[3] + w1 * verts[i1].color[3] + w2 * verts[i2].color[3];
        c->pixels[idx] = wg_premul_argb(r, g, b, a);
      }
    }
  }

  uint32_t shaded = 0;
  for (size_t i = 0; i < n; i++) {
    if (c->pixels[i] != clear_px && (c->pixels[i] >> 24) > 0) shaded++;
  }
  if (out_shaded) *out_shaded = shaded;
  free(zbuf); free(sx); free(sy); free(sz); free(vis);
  return true;
}

static void wg_surf_paint(void *ud, void *g, const float box[4], const float dirty[4], float alpha) {
  (void)dirty;
  uint32_t cid = (uint32_t)(uintptr_t)ud;
  const KuawExtUiBridge *ui = g_wg_host && g_wg_host->get_ui_bridge ? g_wg_host->get_ui_bridge() : NULL;
  const KuawExtSurfacePen *pen = ui ? ui->surface_pen : NULL;
  if (!pen || !pen->blit_argb) return;
  ext_mu_lock(&g_wg_mu);
  WgpuSurfaceCtx *c = wg_find_ctx_locked(cid);
  if (c && c->pixels && c->px_w && c->px_h) {
    pen->blit_argb(g, box[0], box[1], box[2], box[3], c->pixels, c->px_w, c->px_h, c->px_w, alpha);
  }
  ext_mu_unlock(&g_wg_mu);
}

static void wg_surf_drop(void *ud) {
  uint32_t cid = (uint32_t)(uintptr_t)ud;
  ext_mu_lock(&g_wg_mu);
  WgpuSurfaceCtx *c = wg_find_ctx_locked(cid);
  if (c) c->node_id = 0;
  ext_mu_unlock(&g_wg_mu);
}

static const KSurfaceOps WG_SURF_OPS = {
  wg_surf_paint, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, wg_surf_drop
};

typedef struct {
  uint32_t cid;
  uint32_t node_id;
  int kind;
} WgMainTask;

static void wg_run_main(void *arg) {
  WgMainTask *t = (WgMainTask *)arg;
  if (g_wg_host && t->node_id) {
    if (t->kind == 1 && g_wg_host->surface_bind) {
      g_wg_host->surface_bind(t->node_id, &WG_SURF_OPS, (void *)(uintptr_t)t->cid);
    } else if (t->kind == 2 && g_wg_host->surface_bind) {
      g_wg_host->surface_bind(t->node_id, NULL, NULL);
    }
    if (t->kind != 2 && g_wg_host->surface_damage) {
      g_wg_host->surface_damage(t->node_id, NULL);
    }
  }
  const KuawExtUiBridge *ui = g_wg_host && g_wg_host->get_ui_bridge ? g_wg_host->get_ui_bridge() : NULL;
  if (ui && ui->surface_pen && ui->surface_pen->request_frame) ui->surface_pen->request_frame();
  free(t);
}

static void wg_post_main(uint32_t cid, uint32_t node_id, int kind) {
  if (!node_id) return;
  WgMainTask *t = (WgMainTask *)malloc(sizeof *t);
  if (!t) return;
  t->cid = cid;
  t->node_id = node_id;
  t->kind = kind;
  const KuawExtUiBridge *ui = g_wg_host && g_wg_host->get_ui_bridge ? g_wg_host->get_ui_bridge() : NULL;
  if (ui && ui->run_on_main) ui->run_on_main(wg_run_main, t);
  else wg_run_main(t);
}

static const char *K_DEFAULT_WGSL_3D =
  "struct Uniforms {\n"
  "  mvp: mat4x4<f32>,\n"
  "  lightDir: vec4<f32>,\n"
  "};\n"
  "@group(0) @binding(0) var<uniform> u: Uniforms;\n"
  "struct VsIn {\n"
  "  @location(0) pos: vec3<f32>,\n"
  "  @location(1) normal: vec3<f32>,\n"
  "  @location(2) color: vec4<f32>,\n"
  "};\n"
  "struct VsOut {\n"
  "  @builtin(position) pos: vec4<f32>,\n"
  "  @location(0) normal: vec3<f32>,\n"
  "  @location(1) color: vec4<f32>,\n"
  "};\n"
  "@vertex fn vs_main(in: VsIn) -> VsOut {\n"
  "  var o: VsOut;\n"
  "  o.pos = u.mvp * vec4<f32>(in.pos, 1.0);\n"
  "  o.normal = in.normal;\n"
  "  o.color = in.color;\n"
  "  return o;\n"
  "}\n"
  "@fragment fn fs_main(in: VsOut) -> @location(0) vec4<f32> {\n"
  "  let n = normalize(in.normal);\n"
  "  let l = normalize(u.lightDir.xyz);\n"
  "  let diff = max(dot(n, l), 0.0);\n"
  "  let spec = pow(max(dot(reflect(-l, n), vec3<f32>(0.0, 0.0, 1.0)), 0.0), 16.0) * 0.25;\n"
  "  let rgb = min(vec3<f32>(1.0), in.color.rgb * (0.25 + 0.75 * diff) + vec3<f32>(spec));\n"
  "  let a = in.color.a;\n"
  "  return vec4<f32>(rgb * a, a);\n"
  "}\n";

static void wg_method_request_adapter(KuawExtCall *call, KuawExtResult *res) {
  char err[256] = {0};
  ext_mu_lock(&g_wg_mu);
  bool ok = wg_ensure_device_locked(err, sizeof err);
  if (!ok) {
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, err);
    return;
  }
  uint32_t max_tex_2d = 4096u;
  int64_t max_buf_sz = (int64_t)KUAW_WGPU_SW_MAX_BUF;
  if (!g_wg_sw_fallback && g_wg_device) {
    WGPULimits lim;
    memset(&lim, 0, sizeof lim);
    wgpuDeviceGetLimits(g_wg_device, &lim);
    max_tex_2d = lim.maxTextureDimension2D;
    max_buf_sz = (int64_t)lim.maxBufferSize;
  }
  uint32_t ver = wgpuGetVersion();
  ExtStr out = {0};
  ext_str_add(&out, "{\"engine\":\"wgpu-native\",\"versionRaw\":");
  ext_str_add_i64(&out, ver);
  ext_str_add(&out, ",\"backend\":");
  ext_str_add_json_str(&out, g_wg_backend);
  ext_str_add(&out, ",\"vendor\":");
  ext_str_add_json_str(&out, g_wg_vendor);
  ext_str_add(&out, ",\"architecture\":");
  ext_str_add_json_str(&out, g_wg_arch);
  ext_str_add(&out, ",\"device\":");
  ext_str_add_json_str(&out, g_wg_device_name);
  ext_str_add(&out, ",\"preferredFormat\":\"bgra8unorm\",\"defaultAlphaMode\":\"premultiplied\",\"singletonGuarded\":true");
  ext_str_add(&out, ",\"maxTextureDimension2D\":");
  ext_str_add_i64(&out, max_tex_2d);
  ext_str_add(&out, ",\"maxBufferSize\":");
  ext_str_add_i64(&out, max_buf_sz);
  ext_str_add_ch(&out, '}');
  ext_mu_unlock(&g_wg_mu);
  kuaw_ext_ok_text(res, call->host, out.b ? out.b : "{}", out.len);
  ext_str_free(&out);
}

/** 显式测试进程内重复 Dawn/wgpu 实例拦截器（模拟另一份副本尝试抢占单例哨兵） */
static void wg_method_check_singleton(KuawExtCall *call, KuawExtResult *res) {
  bool simulate_foreign = ext_json_bool(call->text, "simulateForeignInstance", false);
  ext_mu_lock(&g_wg_mu);
  if (!simulate_foreign) {
    char cur[128] = {0};
    wg_env_get(cur, sizeof cur);
    ext_mu_unlock(&g_wg_mu);
    ExtStr out = {0};
    ext_str_add(&out, "{\"singletonActive\":");
    ext_str_add(&out, cur[0] ? "true" : "false");
    ext_str_add(&out, ",\"owner\":");
    ext_str_add_json_str(&out, cur);
    ext_str_add_ch(&out, '}');
    kuaw_ext_ok_text(res, call->host, out.b, out.len);
    ext_str_free(&out);
    return;
  }
  char prev[128] = {0};
  bool had_prev = wg_env_get(prev, sizeof prev);
  bool saved_owned = g_wg_singleton_owned;
  wg_env_set("dawn:0xdeadbeef");
  g_wg_singleton_owned = false;
  char err[256] = {0};
  bool blocked = !wg_acquire_process_singleton(err, sizeof err);
  if (had_prev) wg_env_set(prev);
  else wg_env_set(NULL);
  g_wg_singleton_owned = saved_owned;
  ext_mu_unlock(&g_wg_mu);

  ExtStr out = {0};
  ext_str_add(&out, "{\"blockedDuplicate\":");
  ext_str_add(&out, blocked ? "true" : "false");
  ext_str_add(&out, ",\"reason\":");
  ext_str_add_json_str(&out, err);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void wg_method_create_context(KuawExtCall *call, KuawExtResult *res) {
  uint32_t w = (uint32_t)fmax(16.0, (double)ext_json_i64(call->text, "width", 320));
  uint32_t h = (uint32_t)fmax(16.0, (double)ext_json_i64(call->text, "height", 240));
  float dpr = (float)fmax(0.5, ext_json_f64(call->text, "dpr", 1.0));
  char *alpha_req = ext_json_str_alloc(call->text, "alphaMode", NULL);
  bool strict_alpha = ext_json_bool(call->text, "strictPremultiplied", false);

#if defined(__APPLE__)
  // Apple Metal 半透明合成硬约束：必须采用 WGPUCompositeAlphaMode_Premultiplied
  if (strict_alpha && alpha_req && strcmp(alpha_req, "premultiplied") != 0) {
    free(alpha_req);
    kuaw_ext_err(res, call->host, "Apple Metal 半透明表面必须使用 alphaMode=\"premultiplied\"（WGPUCompositeAlphaMode_Premultiplied）");
    return;
  }
  WGPUCompositeAlphaMode resolved_alpha = WGPUCompositeAlphaMode_Premultiplied;
#else
  (void)strict_alpha;
  WGPUCompositeAlphaMode resolved_alpha =
    (alpha_req && strcmp(alpha_req, "opaque") == 0) ? WGPUCompositeAlphaMode_Opaque : WGPUCompositeAlphaMode_Premultiplied;
#endif
  free(alpha_req);

  char err[256] = {0};
  ext_mu_lock(&g_wg_mu);
  if (!wg_ensure_device_locked(err, sizeof err)) {
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, err);
    return;
  }
  int slot = -1;
  for (int i = 0; i < KUAW_MAX_WGPU_CTX; i++) if (!g_wg_ctxs[i]) { slot = i; break; }
  if (slot < 0) {
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, "WebGPU 上下文实例数已满");
    return;
  }
  WgpuSurfaceCtx *c = (WgpuSurfaceCtx *)calloc(1, sizeof *c);
  if (!c) {
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, "分配 WebGPU 上下文结构内存失败");
    return;
  }
  c->id = g_next_ctx_id++;
  c->dip_w = (float)w;
  c->dip_h = (float)h;
  c->dpr = dpr;
  c->alpha_mode = resolved_alpha;
  if (!wg_ctx_ensure_targets(c, (uint32_t)llround((double)w * dpr), (uint32_t)llround((double)h * dpr))) {
    wg_ctx_release_targets(c);
    free(c->pixels);
    free(c);
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, "分配 WebGPU 离屏纹理与对齐回读缓冲失败");
    return;
  }
  g_wg_ctxs[slot] = c;
  uint32_t cid = c->id;
  ext_mu_unlock(&g_wg_mu);

  ExtStr out = {0};
  ext_str_add(&out, "{\"contextId\":");
  ext_str_add_i64(&out, cid);
  ext_str_add(&out, ",\"format\":\"bgra8unorm\",\"alphaMode\":");
  ext_str_add_json_str(&out, resolved_alpha == WGPUCompositeAlphaMode_Premultiplied ? "premultiplied" : "opaque");
  ext_str_add(&out, ",\"compositeAlphaMode\":");
  ext_str_add_i64(&out, (int64_t)resolved_alpha);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void wg_method_attach(KuawExtCall *call, KuawExtResult *res) {
  uint32_t cid = (uint32_t)ext_json_i64(call->text, "contextId", 0);
  uint32_t nid = (uint32_t)ext_json_i64(call->text, "nodeId", 0);
  ext_mu_lock(&g_wg_mu);
  WgpuSurfaceCtx *c = wg_find_ctx_locked(cid);
  if (!c || !nid) {
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, "无效的 contextId 或 nodeId");
    return;
  }
  c->node_id = nid;
  ext_mu_unlock(&g_wg_mu);
  wg_post_main(cid, nid, 1);
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static void wg_method_create_shader(KuawExtCall *call, KuawExtResult *res) {
  const char *code = call->input && call->input_len ? (const char *)call->input : NULL;
  size_t code_len = call->input && call->input_len ? call->input_len : 0;
  char *owned_code = NULL;
  if (!code) {
    owned_code = ext_json_str_alloc(call->text, "code", &code_len);
    code = owned_code;
  }
  if (!code || !code_len) {
    free(owned_code);
    kuaw_ext_err(res, call->host, "缺少 WGSL 着色器源码");
    return;
  }
  char err[256] = {0};
  ext_mu_lock(&g_wg_mu);
  if (!wg_ensure_device_locked(err, sizeof err)) {
    ext_mu_unlock(&g_wg_mu);
    free(owned_code);
    kuaw_ext_err(res, call->host, err);
    return;
  }
  int slot = -1;
  for (int i = 0; i < KUAW_MAX_WGPU_SHADERS; i++) if (!g_wg_shaders[i].active) { slot = i; break; }
  if (slot < 0) {
    ext_mu_unlock(&g_wg_mu);
    free(owned_code);
    kuaw_ext_err(res, call->host, "WGSL 着色器槽位已满");
    return;
  }

  uint32_t sid = 0;
  if (g_wg_sw_fallback) {
    char *dup = (char *)malloc(code_len + 1u);
    if (!dup) {
      free(owned_code);
      ext_mu_unlock(&g_wg_mu);
      kuaw_ext_err(res, call->host, "分配 WGSL 源码内存失败");
      return;
    }
    memcpy(dup, code, code_len);
    dup[code_len] = 0;
    free(owned_code);
    if (!wg_validate_wgsl_basic(dup, code_len)) {
      free(dup);
      ext_mu_unlock(&g_wg_mu);
      kuaw_ext_err(res, call->host, "WGSL 编译错误：缺少有效着色器入口或括号不匹配");
      return;
    }
    sid = g_next_shd_id++;
    g_wg_shaders[slot] = (WgpuShaderSlot){sid, true, NULL, dup};
  } else {
    g_wg_last_err[0] = 0;
    WGPUShaderSourceWGSL wgsl;
    memset(&wgsl, 0, sizeof wgsl);
    wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
    wgsl.code.data = code;
    wgsl.code.length = code_len;

    WGPUShaderModuleDescriptor md;
    memset(&md, 0, sizeof md);
    md.nextInChain = &wgsl.chain;
    md.label = wg_sv("kuaw-wgsl-shader");
    WGPUShaderModule mod = wgpuDeviceCreateShaderModule(g_wg_device, &md);
    free(owned_code);
    if (!mod || g_wg_last_err[0]) {
      if (mod) wgpuShaderModuleRelease(mod);
      char msg[560];
      snprintf(msg, sizeof msg, "WGSL 编译错误：%s", g_wg_last_err[0] ? g_wg_last_err : "创建模块失败");
      ext_mu_unlock(&g_wg_mu);
      kuaw_ext_err(res, call->host, msg);
      return;
    }
    sid = g_next_shd_id++;
    g_wg_shaders[slot] = (WgpuShaderSlot){sid, true, mod, NULL};
  }
  ext_mu_unlock(&g_wg_mu);

  ExtStr out = {0};
  ext_str_add(&out, "{\"shaderId\":");
  ext_str_add_i64(&out, sid);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void wg_method_create_buffer(KuawExtCall *call, KuawExtResult *res) {
  uint64_t sz = (uint64_t)fmax(16.0, (double)ext_json_i64(call->text, "size", (int64_t)(call->input_len ? call->input_len : 64)));
  if (sz > KUAW_WGPU_SW_MAX_BUF) {
    kuaw_ext_err(res, call->host, "请求的 WGPUBuffer 容量超出上限");
    return;
  }
  sz = (sz + 3ULL) & ~3ULL;
  uint64_t raw_usage = (uint64_t)ext_json_i64(call->text, "usage", (int64_t)(WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc));
  char err[256] = {0};
  ext_mu_lock(&g_wg_mu);
  if (!wg_ensure_device_locked(err, sizeof err)) {
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, err);
    return;
  }
  int slot = -1;
  for (int i = 0; i < KUAW_MAX_WGPU_BUFS; i++) if (!g_wg_bufs[i].active) { slot = i; break; }
  if (slot < 0) {
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, "WebGPU 缓冲区槽位已满");
    return;
  }

  uint32_t bid = 0;
  if (g_wg_sw_fallback) {
    uint8_t *mem = (uint8_t *)calloc(1, (size_t)sz);
    if (!mem) {
      ext_mu_unlock(&g_wg_mu);
      kuaw_ext_err(res, call->host, "创建软件 WGPUBuffer 失败");
      return;
    }
    if (call->input && call->input_len && (raw_usage & WGPUBufferUsage_CopyDst)) {
      size_t copy_n = call->input_len <= sz ? (call->input_len & ~3ULL) : (size_t)sz;
      if (copy_n) memcpy(mem, call->input, copy_n);
    }
    bid = g_next_buf_id++;
    g_wg_bufs[slot] = (WgpuBufSlot){bid, true, NULL, mem, sz, (WGPUBufferUsage)raw_usage};
  } else {
    WGPUBufferDescriptor bd;
    memset(&bd, 0, sizeof bd);
    bd.label = wg_sv("kuaw-wgpu-buf");
    bd.size = sz;
    bd.usage = (WGPUBufferUsage)raw_usage;
    WGPUBuffer buf = wgpuDeviceCreateBuffer(g_wg_device, &bd);
    if (!buf) {
      ext_mu_unlock(&g_wg_mu);
      kuaw_ext_err(res, call->host, "创建 WGPUBuffer 失败");
      return;
    }
    if (call->input && call->input_len && (raw_usage & WGPUBufferUsage_CopyDst)) {
      size_t copy_n = call->input_len <= sz ? (call->input_len & ~3ULL) : (size_t)sz;
      if (copy_n) wgpuQueueWriteBuffer(g_wg_queue, buf, 0, call->input, copy_n);
    }
    bid = g_next_buf_id++;
    g_wg_bufs[slot] = (WgpuBufSlot){bid, true, buf, NULL, sz, (WGPUBufferUsage)raw_usage};
  }
  ext_mu_unlock(&g_wg_mu);

  ExtStr out = {0};
  ext_str_add(&out, "{\"bufferId\":");
  ext_str_add_i64(&out, bid);
  ext_str_add(&out, ",\"size\":");
  ext_str_add_i64(&out, (int64_t)sz);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void wg_method_write_buffer(KuawExtCall *call, KuawExtResult *res) {
  uint32_t bid = (uint32_t)ext_json_i64(call->text, "bufferId", 0);
  uint64_t off = (uint64_t)fmax(0.0, (double)ext_json_i64(call->text, "offset", 0));
  if (!call->input || !call->input_len) {
    kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
    return;
  }
  ext_mu_lock(&g_wg_mu);
  WgpuBufSlot *b = wg_find_buf_locked(bid);
  if (!b || off > b->size || call->input_len > b->size - off || (off & 3ULL) != 0) {
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, "无效的 bufferId、未按 4 字节对齐或写入越界");
    return;
  }
  size_t aligned = call->input_len & ~3ULL;
  if (aligned) {
    if (g_wg_sw_fallback && b->sw_data) {
      memcpy(b->sw_data + (size_t)off, call->input, aligned);
    } else if (g_wg_queue && b->buf) {
      wgpuQueueWriteBuffer(g_wg_queue, b->buf, off, call->input, aligned);
    } else {
      ext_mu_unlock(&g_wg_mu);
      kuaw_ext_err(res, call->host, "WebGPU 队列尚未就绪");
      return;
    }
  }
  ext_mu_unlock(&g_wg_mu);
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static bool wg_map_and_copy(WGPUBuffer read_buf, uint64_t size, void *dst) {
  WgMapWait mw;
  memset(&mw, 0, sizeof mw);
  WGPUBufferMapCallbackInfo cb;
  memset(&cb, 0, sizeof cb);
  cb.mode = WGPUCallbackMode_AllowSpontaneous;
  cb.callback = on_map_cb;
  cb.userdata1 = &mw;
  wgpuBufferMapAsync(read_buf, WGPUMapMode_Read, 0, (size_t)size, cb);
  while (!mw.done) {
    wgpuDevicePoll(g_wg_device, 1, NULL);
    wgpuInstanceProcessEvents(g_wg_instance);
  }
  if (mw.status != WGPUMapAsyncStatus_Success) return false;
  const void *ptr = wgpuBufferGetConstMappedRange(read_buf, 0, (size_t)size);
  if (!ptr) {
    wgpuBufferUnmap(read_buf);
    return false;
  }
  memcpy(dst, ptr, (size_t)size);
  wgpuBufferUnmap(read_buf);
  return true;
}

/** 运行 WGSL @compute 计算管线：输入 call->input（Float32/Uint32 ArrayBuffer），返回 GPU 计算后的零拷贝 ArrayBuffer */
static void wg_method_compute(KuawExtCall *call, KuawExtResult *res) {
  size_t code_len = 0, ep_len = 0;
  char *code = ext_json_str_alloc(call->text, "code", &code_len);
  char *ep = ext_json_str_alloc(call->text, "entryPoint", &ep_len);
  uint32_t wx = (uint32_t)fmax(1.0, (double)ext_json_i64(call->text, "workgroupsX", 1));
  uint32_t wy = (uint32_t)fmax(1.0, (double)ext_json_i64(call->text, "workgroupsY", 1));
  uint32_t wz = (uint32_t)fmax(1.0, (double)ext_json_i64(call->text, "workgroupsZ", 1));
  uint64_t byte_len = call->input && call->input_len ? ((call->input_len + 3ULL) & ~3ULL) : (uint64_t)fmax(16.0, (double)ext_json_i64(call->text, "byteLength", 64));
  if (!code || !code_len || byte_len > KUAW_WGPU_SW_MAX_BUF) {
    free(code); free(ep);
    kuaw_ext_err(res, call->host, "compute 缺少 WGSL code 或缓冲区越限");
    return;
  }

  char err[256] = {0};
  ext_mu_lock(&g_wg_mu);
  if (!wg_ensure_device_locked(err, sizeof err)) {
    ext_mu_unlock(&g_wg_mu);
    free(code); free(ep);
    kuaw_ext_err(res, call->host, err);
    return;
  }

  if (g_wg_sw_fallback) {
    ext_mu_unlock(&g_wg_mu);
    uint8_t *tmp = (uint8_t *)calloc(1, (size_t)byte_len);
    if (!tmp) {
      free(code); free(ep);
      kuaw_ext_err(res, call->host, "分配软件计算缓冲区失败");
      return;
    }
    if (call->input && call->input_len) {
      memcpy(tmp, call->input, call->input_len <= byte_len ? call->input_len : (size_t)byte_len);
    }
    bool sw_ok = wg_sw_run_compute(code, (ep && ep[0]) ? ep : "cs_main", wx, wy, wz, tmp, byte_len);
    free(code);
    free(ep);
    if (!sw_ok) {
      free(tmp);
      kuaw_ext_err(res, call->host, "计算着色器 WGSL 执行失败");
      return;
    }
    uint8_t *out = kuaw_ext_ok_alloc_buf(res, call->host, (size_t)byte_len);
    if (out) memcpy(out, tmp, (size_t)byte_len);
    free(tmp);
    if (!out) kuaw_ext_err(res, call->host, "分配输出缓冲区失败");
    return;
  }

  g_wg_last_err[0] = 0;
  WGPUShaderSourceWGSL wgsl;
  memset(&wgsl, 0, sizeof wgsl);
  wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
  wgsl.code.data = code;
  wgsl.code.length = code_len;
  WGPUShaderModuleDescriptor md;
  memset(&md, 0, sizeof md);
  md.nextInChain = &wgsl.chain;
  WGPUShaderModule mod = wgpuDeviceCreateShaderModule(g_wg_device, &md);
  free(code);
  if (!mod || g_wg_last_err[0]) {
    if (mod) wgpuShaderModuleRelease(mod);
    free(ep);
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, "计算着色器 WGSL 编译失败");
    return;
  }

  WGPUBufferDescriptor sbd;
  memset(&sbd, 0, sizeof sbd);
  sbd.size = byte_len;
  sbd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc;
  WGPUBuffer sbuf = wgpuDeviceCreateBuffer(g_wg_device, &sbd);
  if (call->input && call->input_len && sbuf) {
    wgpuQueueWriteBuffer(g_wg_queue, sbuf, 0, call->input, call->input_len & ~3ULL);
  }

  WGPUBufferDescriptor rbd;
  memset(&rbd, 0, sizeof rbd);
  rbd.size = byte_len;
  rbd.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
  WGPUBuffer rbuf = wgpuDeviceCreateBuffer(g_wg_device, &rbd);

  WGPUComputePipelineDescriptor cpd;
  memset(&cpd, 0, sizeof cpd);
  cpd.compute.module = mod;
  cpd.compute.entryPoint = wg_sv((ep && ep[0]) ? ep : "cs_main");
  WGPUComputePipeline pip = (sbuf && rbuf) ? wgpuDeviceCreateComputePipeline(g_wg_device, &cpd) : NULL;
  free(ep);
  if (!pip || g_wg_last_err[0]) {
    if (pip) wgpuComputePipelineRelease(pip);
    if (rbuf) { wgpuBufferDestroy(rbuf); wgpuBufferRelease(rbuf); }
    if (sbuf) { wgpuBufferDestroy(sbuf); wgpuBufferRelease(sbuf); }
    wgpuShaderModuleRelease(mod);
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, "创建 WebGPU ComputePipeline 失败");
    return;
  }
  WGPUBindGroupLayout bgl = wgpuComputePipelineGetBindGroupLayout(pip, 0);

  WGPUBindGroupEntry bge;
  memset(&bge, 0, sizeof bge);
  bge.binding = 0;
  bge.buffer = sbuf;
  bge.offset = 0;
  bge.size = byte_len;
  WGPUBindGroupDescriptor bgd;
  memset(&bgd, 0, sizeof bgd);
  bgd.layout = bgl;
  bgd.entryCount = 1;
  bgd.entries = &bge;
  WGPUBindGroup bg = wgpuDeviceCreateBindGroup(g_wg_device, &bgd);

  WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_wg_device, NULL);
  WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(enc, NULL);
  wgpuComputePassEncoderSetPipeline(pass, pip);
  wgpuComputePassEncoderSetBindGroup(pass, 0, bg, 0, NULL);
  wgpuComputePassEncoderDispatchWorkgroups(pass, wx, wy, wz);
  wgpuComputePassEncoderEnd(pass);
  wgpuComputePassEncoderRelease(pass);
  wgpuCommandEncoderCopyBufferToBuffer(enc, sbuf, 0, rbuf, 0, byte_len);
  WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, NULL);
  wgpuQueueSubmit(g_wg_queue, 1, &cmd);
  wgpuCommandBufferRelease(cmd);
  wgpuCommandEncoderRelease(enc);

  uint8_t *out = kuaw_ext_ok_alloc_buf(res, call->host, (size_t)byte_len);
  bool ok = out ? wg_map_and_copy(rbuf, byte_len, out) : false;

  wgpuBindGroupRelease(bg);
  wgpuBindGroupLayoutRelease(bgl);
  wgpuComputePipelineRelease(pip);
  wgpuBufferDestroy(rbuf); wgpuBufferRelease(rbuf);
  wgpuBufferDestroy(sbuf); wgpuBufferRelease(sbuf);
  wgpuShaderModuleRelease(mod);
  ext_mu_unlock(&g_wg_mu);
  if (!ok) kuaw_ext_err(res, call->host, "回读 WebGPU 计算缓冲区失败");
}

static void wg_mat4_ident(float m[16]) {
  memset(m, 0, 16 * sizeof(float));
  m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void wg_mat4_mul(float out[16], const float a[16], const float b[16]) {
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

/**
 * 渲染 3D WGSL 网格帧：
 * - 支持传入自定义 shaderId + 自定义交错顶点/索引二进制载荷（供 Three.js WebGPU / 自定义 3D 场景直通驱动），
 *   也支持缺省内置立方体 PBR 光照场景；
 * - 渲染至 BGRA8Unorm + Depth24Plus 离屏纹理，经 256B 对齐 GPU 拷贝回读至 0xAARRGGBB 预乘像素并触发 K_SURFACE 重绘。
 */
static void wg_method_render_3d(KuawExtCall *call, KuawExtResult *res) {
  uint32_t cid = (uint32_t)ext_json_i64(call->text, "contextId", 0);
  uint32_t shd_id = (uint32_t)ext_json_i64(call->text, "shaderId", 0);
  float ry = (float)ext_json_f64(call->text, "rotY", 0.72);
  float rx = (float)ext_json_f64(call->text, "rotX", 0.38);
  double cr = ext_json_f64(call->text, "clearR", 0.05);
  double cg = ext_json_f64(call->text, "clearG", 0.07);
  double cb = ext_json_f64(call->text, "clearB", 0.12);
  double ca = ext_json_f64(call->text, "clearA", 1.0);
  uint32_t custom_vcount = (uint32_t)ext_json_i64(call->text, "vertexCount", 0);
  uint32_t custom_icount = (uint32_t)ext_json_i64(call->text, "indexCount", 0);
  uint64_t t0 = call->host && call->host->now_ns ? call->host->now_ns() : 0;

  ext_mu_lock(&g_wg_mu);
  WgpuSurfaceCtx *c = wg_find_ctx_locked(cid);
  if (!c || (!g_wg_sw_fallback && (!g_wg_device || !g_wg_queue))) {
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, "找不到有效 WebGPU 表面上下文");
    return;
  }

  // 构建 80 字节 Uniforms: mat4x4 mvp (64B) + vec4 lightDir (16B)
  float uniform_f32[20];
  memset(uniform_f32, 0, sizeof uniform_f32);
  if (call->input && call->input_len >= 80 && custom_vcount > 0) {
    memcpy(uniform_f32, call->input, 80);
  } else {
    float proj[16], view[16], rot_y[16], rot_x[16], rot[16], mv[16];
    memset(proj, 0, sizeof proj);
    float aspect = (float)c->px_w / (float)c->px_h;
    float f = 1.0f / tanf(0.95f * 0.5f);
    float zn = 0.1f, zf = 50.0f;
    proj[0] = f / (aspect > 0.01f ? aspect : 1.0f);
    proj[5] = f;
    proj[10] = zf / (zn - zf);
    proj[11] = -1.0f;
    proj[14] = (zn * zf) / (zn - zf);
    wg_mat4_ident(view); view[14] = -3.1f;
    wg_mat4_ident(rot_y); rot_y[0] = cosf(ry); rot_y[8] = sinf(ry); rot_y[2] = -sinf(ry); rot_y[10] = cosf(ry);
    wg_mat4_ident(rot_x); rot_x[5] = cosf(rx); rot_x[9] = -sinf(rx); rot_x[6] = sinf(rx); rot_x[10] = cosf(rx);
    wg_mat4_mul(rot, rot_y, rot_x);
    wg_mat4_mul(mv, view, rot);
    wg_mat4_mul(uniform_f32, proj, mv);
    uniform_f32[16] = 0.58f;
    uniform_f32[17] = 0.76f;
    uniform_f32[18] = 0.64f;
    uniform_f32[19] = 1.0f;
  }

  static const WgVert3D kDefaultVerts[24] = {
    {{-0.72f,-0.72f, 0.72f},{0,0,1},{0.22f,0.68f,1.00f,1}}, {{ 0.72f,-0.72f, 0.72f},{0,0,1},{0.22f,0.68f,1.00f,1}},
    {{ 0.72f, 0.72f, 0.72f},{0,0,1},{0.38f,0.86f,1.00f,1}}, {{-0.72f, 0.72f, 0.72f},{0,0,1},{0.38f,0.86f,1.00f,1}},
    {{ 0.72f,-0.72f,-0.72f},{0,0,-1},{0.98f,0.38f,0.32f,1}},{{-0.72f,-0.72f,-0.72f},{0,0,-1},{0.98f,0.38f,0.32f,1}},
    {{-0.72f, 0.72f,-0.72f},{0,0,-1},{1.00f,0.56f,0.44f,1}},{{ 0.72f, 0.72f,-0.72f},{0,0,-1},{1.00f,0.56f,0.44f,1}},
    {{-0.72f, 0.72f, 0.72f},{0,1,0},{0.18f,0.88f,0.56f,1}}, {{ 0.72f, 0.72f, 0.72f},{0,1,0},{0.18f,0.88f,0.56f,1}},
    {{ 0.72f, 0.72f,-0.72f},{0,1,0},{0.34f,0.96f,0.68f,1}}, {{-0.72f, 0.72f,-0.72f},{0,1,0},{0.34f,0.96f,0.68f,1}},
    {{-0.72f,-0.72f,-0.72f},{0,-1,0},{0.96f,0.76f,0.18f,1}},{{ 0.72f,-0.72f,-0.72f},{0,-1,0},{0.96f,0.76f,0.18f,1}},
    {{ 0.72f,-0.72f, 0.72f},{0,-1,0},{1.00f,0.84f,0.34f,1}},{{-0.72f,-0.72f, 0.72f},{0,-1,0},{1.00f,0.84f,0.34f,1}},
    {{ 0.72f,-0.72f, 0.72f},{1,0,0},{0.68f,0.40f,0.98f,1}}, {{ 0.72f,-0.72f,-0.72f},{1,0,0},{0.68f,0.40f,0.98f,1}},
    {{ 0.72f, 0.72f,-0.72f},{1,0,0},{0.80f,0.58f,1.00f,1}}, {{ 0.72f, 0.72f, 0.72f},{1,0,0},{0.80f,0.58f,1.00f,1}},
    {{-0.72f,-0.72f,-0.72f},{-1,0,0},{0.16f,0.82f,0.80f,1}},{{-0.72f,-0.72f, 0.72f},{-1,0,0},{0.16f,0.82f,0.80f,1}},
    {{-0.72f, 0.72f, 0.72f},{-1,0,0},{0.32f,0.92f,0.90f,1}},{{-0.72f, 0.72f,-0.72f},{-1,0,0},{0.32f,0.92f,0.90f,1}},
  };
  static const uint16_t kDefaultIdx[36] = {
    0,1,2,0,2,3, 4,5,6,4,6,7, 8,9,10,8,10,11, 12,13,14,12,14,15, 16,17,18,16,18,19, 20,21,22,20,22,23
  };

  const uint8_t *vdata = (const uint8_t *)kDefaultVerts;
  size_t vbytes = sizeof kDefaultVerts;
  uint32_t vcount = 24;
  const uint8_t *idata = (const uint8_t *)kDefaultIdx;
  size_t ibytes = sizeof kDefaultIdx;
  uint32_t draw_indices = 36;
  if (custom_vcount > 0 && custom_icount > 0 && custom_vcount <= 2000000u && custom_icount <= 6000000u && call->input) {
    size_t need_v = (size_t)custom_vcount * sizeof(WgVert3D);
    size_t need_i = ((size_t)custom_icount * sizeof(uint16_t) + 3u) & ~3u;
    if (call->input_len >= 80u + need_v + need_i) {
      vdata = call->input + 80u;
      vbytes = need_v;
      vcount = custom_vcount;
      idata = call->input + 80u + need_v;
      ibytes = need_i;
      draw_indices = custom_icount;
    }
  }

  bool rb_ok = false;
  uint32_t shaded = 0;

  if (g_wg_sw_fallback) {
    if (shd_id && !wg_find_shd_locked(shd_id)) {
      ext_mu_unlock(&g_wg_mu);
      kuaw_ext_err(res, call->host, "找不到指定的 WGSL shaderId");
      return;
    }
    WgVert3D *aligned_v = (WgVert3D *)malloc(vbytes);
    uint16_t *aligned_i = (uint16_t *)malloc((size_t)draw_indices * sizeof(uint16_t));
    if (aligned_v && aligned_i) {
      memcpy(aligned_v, vdata, vbytes);
      memcpy(aligned_i, idata, (size_t)draw_indices * sizeof(uint16_t));
      rb_ok = wg_sw_render_3d(c, uniform_f32, aligned_v, vcount, aligned_i, draw_indices, cr, cg, cb, ca, &shaded);
    }
    free(aligned_v);
    free(aligned_i);
  } else {
    bool temp_mod = false;
    WGPUShaderModule mod = NULL;
    if (shd_id) {
      WgpuShaderSlot *ss = wg_find_shd_locked(shd_id);
      if (ss) mod = ss->mod;
    }
    if (!mod) {
      WGPUShaderSourceWGSL wgsl;
      memset(&wgsl, 0, sizeof wgsl);
      wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
      wgsl.code = wg_sv(K_DEFAULT_WGSL_3D);
      WGPUShaderModuleDescriptor md;
      memset(&md, 0, sizeof md);
      md.nextInChain = &wgsl.chain;
      mod = wgpuDeviceCreateShaderModule(g_wg_device, &md);
      temp_mod = true;
    }
    if (!mod) {
      ext_mu_unlock(&g_wg_mu);
      kuaw_ext_err(res, call->host, "构建 3D WGSL 模块失败");
      return;
    }

    WGPUBufferDescriptor ubd = {NULL, wg_sv("u"), WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, sizeof uniform_f32, 0};
    WGPUBuffer ubuf = wgpuDeviceCreateBuffer(g_wg_device, &ubd);
    if (ubuf) wgpuQueueWriteBuffer(g_wg_queue, ubuf, 0, uniform_f32, sizeof uniform_f32);

    WGPUBufferDescriptor vbd = {NULL, wg_sv("v"), WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst, vbytes, 0};
    WGPUBuffer vbuf = wgpuDeviceCreateBuffer(g_wg_device, &vbd);
    if (vbuf) wgpuQueueWriteBuffer(g_wg_queue, vbuf, 0, vdata, vbytes);

    WGPUBufferDescriptor ibd = {NULL, wg_sv("i"), WGPUBufferUsage_Index | WGPUBufferUsage_CopyDst, (ibytes + 3u) & ~3u, 0};
    WGPUBuffer ibuf = wgpuDeviceCreateBuffer(g_wg_device, &ibd);
    if (ibuf) wgpuQueueWriteBuffer(g_wg_queue, ibuf, 0, idata, (ibytes + 3u) & ~3u);

    WGPUVertexAttribute attrs[3];
    memset(attrs, 0, sizeof attrs);
    attrs[0] = (WGPUVertexAttribute){NULL, WGPUVertexFormat_Float32x3, 0, 0};
    attrs[1] = (WGPUVertexAttribute){NULL, WGPUVertexFormat_Float32x3, 12, 1};
    attrs[2] = (WGPUVertexAttribute){NULL, WGPUVertexFormat_Float32x4, 24, 2};

    WGPUVertexBufferLayout vbl;
    memset(&vbl, 0, sizeof vbl);
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.arrayStride = sizeof(WgVert3D);
    vbl.attributeCount = 3;
    vbl.attributes = attrs;

    WGPUColorTargetState cts;
    memset(&cts, 0, sizeof cts);
    cts.format = WGPUTextureFormat_BGRA8Unorm;
    cts.writeMask = WGPUColorWriteMask_All;

    WGPUFragmentState fs;
    memset(&fs, 0, sizeof fs);
    fs.module = mod;
    fs.entryPoint = wg_sv("fs_main");
    fs.targetCount = 1;
    fs.targets = &cts;

    WGPUDepthStencilState ds;
    memset(&ds, 0, sizeof ds);
    ds.format = WGPUTextureFormat_Depth24Plus;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;
    ds.stencilFront.compare = WGPUCompareFunction_Always;
    ds.stencilBack.compare = WGPUCompareFunction_Always;
    ds.stencilReadMask = 0xFFFFFFFFu;
    ds.stencilWriteMask = 0xFFFFFFFFu;

    WGPURenderPipelineDescriptor rpd;
    memset(&rpd, 0, sizeof rpd);
    rpd.vertex.module = mod;
    rpd.vertex.entryPoint = wg_sv("vs_main");
    rpd.vertex.bufferCount = 1;
    rpd.vertex.buffers = &vbl;
    rpd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    rpd.primitive.frontFace = WGPUFrontFace_CCW;
    rpd.primitive.cullMode = WGPUCullMode_Back;
    rpd.depthStencil = &ds;
    rpd.multisample.count = 1;
    rpd.multisample.mask = 0xFFFFFFFFu;
    rpd.fragment = &fs;

    g_wg_last_err[0] = 0;
    WGPURenderPipeline pip = (ubuf && vbuf && ibuf) ? wgpuDeviceCreateRenderPipeline(g_wg_device, &rpd) : NULL;
    if (!pip || g_wg_last_err[0]) {
      if (pip) wgpuRenderPipelineRelease(pip);
      if (ibuf) { wgpuBufferDestroy(ibuf); wgpuBufferRelease(ibuf); }
      if (vbuf) { wgpuBufferDestroy(vbuf); wgpuBufferRelease(vbuf); }
      if (ubuf) { wgpuBufferDestroy(ubuf); wgpuBufferRelease(ubuf); }
      if (temp_mod) wgpuShaderModuleRelease(mod);
      ext_mu_unlock(&g_wg_mu);
      kuaw_ext_err(res, call->host, "创建 WebGPU 3D RenderPipeline 失败");
      return;
    }
    WGPUBindGroupLayout bgl = wgpuRenderPipelineGetBindGroupLayout(pip, 0);
    WGPUBindGroupEntry bge;
    memset(&bge, 0, sizeof bge);
    bge.binding = 0;
    bge.buffer = ubuf;
    bge.offset = 0;
    bge.size = sizeof uniform_f32;
    WGPUBindGroupDescriptor bgd = {NULL, wg_sv("bg"), bgl, 1, &bge};
    WGPUBindGroup bg = wgpuDeviceCreateBindGroup(g_wg_device, &bgd);

    WGPURenderPassColorAttachment ca_att;
    memset(&ca_att, 0, sizeof ca_att);
    ca_att.view = c->color_view;
    ca_att.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
    ca_att.loadOp = WGPULoadOp_Clear;
    ca_att.storeOp = WGPUStoreOp_Store;
    ca_att.clearValue = (WGPUColor){cr * ca, cg * ca, cb * ca, ca};

    WGPURenderPassDepthStencilAttachment da_att;
    memset(&da_att, 0, sizeof da_att);
    da_att.view = c->depth_view;
    da_att.depthLoadOp = WGPULoadOp_Clear;
    da_att.depthStoreOp = WGPUStoreOp_Discard;
    da_att.depthClearValue = 1.0f;
    da_att.stencilLoadOp = WGPULoadOp_Undefined;
    da_att.stencilStoreOp = WGPUStoreOp_Undefined;

    WGPURenderPassDescriptor pass_desc;
    memset(&pass_desc, 0, sizeof pass_desc);
    pass_desc.colorAttachmentCount = 1;
    pass_desc.colorAttachments = &ca_att;
    pass_desc.depthStencilAttachment = &da_att;

    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_wg_device, NULL);
    WGPURenderPassEncoder rpass = wgpuCommandEncoderBeginRenderPass(enc, &pass_desc);
    wgpuRenderPassEncoderSetPipeline(rpass, pip);
    wgpuRenderPassEncoderSetBindGroup(rpass, 0, bg, 0, NULL);
    wgpuRenderPassEncoderSetVertexBuffer(rpass, 0, vbuf, 0, vbytes);
    wgpuRenderPassEncoderSetIndexBuffer(rpass, ibuf, WGPUIndexFormat_Uint16, 0, ibytes);
    wgpuRenderPassEncoderDrawIndexed(rpass, draw_indices, 1, 0, 0, 0);
    wgpuRenderPassEncoderEnd(rpass);
    wgpuRenderPassEncoderRelease(rpass);

    WGPUTexelCopyTextureInfo src_tex = {c->color_tex, 0, {0, 0, 0}, WGPUTextureAspect_All};
    WGPUTexelCopyBufferInfo dst_buf = {{0, c->padded_bpr, c->px_h}, c->readback_buf};
    WGPUExtent3D ext3 = {c->px_w, c->px_h, 1};
    wgpuCommandEncoderCopyTextureToBuffer(enc, &src_tex, &dst_buf, &ext3);

    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, NULL);
    wgpuQueueSubmit(g_wg_queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);

    WgMapWait mw;
    memset(&mw, 0, sizeof mw);
    WGPUBufferMapCallbackInfo mcb = {NULL, WGPUCallbackMode_AllowSpontaneous, on_map_cb, &mw, NULL};
    wgpuBufferMapAsync(c->readback_buf, WGPUMapMode_Read, 0, (size_t)c->readback_cap, mcb);
    while (!mw.done) {
      wgpuDevicePoll(g_wg_device, 1, NULL);
      wgpuInstanceProcessEvents(g_wg_instance);
    }
    if (mw.status == WGPUMapAsyncStatus_Success) {
      const uint8_t *mapped = (const uint8_t *)wgpuBufferGetConstMappedRange(c->readback_buf, 0, (size_t)c->readback_cap);
      if (mapped) {
        for (uint32_t y = 0; y < c->px_h; y++) {
          // BGRA8Unorm 在小端内存中的字节序 [B, G, R, A] 即 uint32_t 0xAARRGGBB，零通道交换直接整行 memcpy
          memcpy(c->pixels + (size_t)y * c->px_w, mapped + (size_t)y * c->padded_bpr, (size_t)c->px_w * 4u);
        }
        uint32_t bg_px = c->pixels[0];
        for (size_t i = 0, n = (size_t)c->px_w * c->px_h; i < n; i++) {
          if (c->pixels[i] != bg_px && (c->pixels[i] >> 24) > 0) shaded++;
        }
        rb_ok = true;
      }
      wgpuBufferUnmap(c->readback_buf);
    }

    wgpuBindGroupRelease(bg);
    wgpuBindGroupLayoutRelease(bgl);
    wgpuRenderPipelineRelease(pip);
    wgpuBufferDestroy(ibuf); wgpuBufferRelease(ibuf);
    wgpuBufferDestroy(vbuf); wgpuBufferRelease(vbuf);
    wgpuBufferDestroy(ubuf); wgpuBufferRelease(ubuf);
    if (temp_mod) wgpuShaderModuleRelease(mod);
  }

  c->frame_count++;
  uint64_t t1 = call->host && call->host->now_ns ? call->host->now_ns() : t0;
  c->last_render_ms = (double)(t1 - t0) / 1e6;
  double rms = c->last_render_ms;
  uint64_t fc = c->frame_count;
  uint32_t nid = c->node_id;
  char backend_snap[32];
  snprintf(backend_snap, sizeof backend_snap, "%s", g_wg_backend);
  ext_mu_unlock(&g_wg_mu);

  if (nid) wg_post_main(cid, nid, 0);
  if (!rb_ok) {
    kuaw_ext_err(res, call->host, "WebGPU 3D 离屏纹理回读失败");
    return;
  }
  ExtStr out = {0};
  ext_str_add(&out, "{\"ok\":true,\"frames\":");
  ext_str_add_i64(&out, (int64_t)fc);
  ext_str_add(&out, ",\"shadedPixels\":");
  ext_str_add_i64(&out, shaded);
  ext_str_add(&out, ",\"renderMs\":");
  ext_str_add_f64(&out, rms, 3);
  ext_str_add(&out, ",\"backend\":");
  ext_str_add_json_str(&out, backend_snap);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void wg_method_read_pixels(KuawExtCall *call, KuawExtResult *res) {
  uint32_t cid = (uint32_t)ext_json_i64(call->text, "contextId", 0);
  ext_mu_lock(&g_wg_mu);
  WgpuSurfaceCtx *c = wg_find_ctx_locked(cid);
  if (!c || !c->pixels) {
    ext_mu_unlock(&g_wg_mu);
    kuaw_ext_err(res, call->host, "找不到 WebGPU 像素缓冲区");
    return;
  }
  size_t n = (size_t)c->px_w * (size_t)c->px_h;
  uint8_t *out = kuaw_ext_ok_alloc_buf(res, call->host, n * 4u);
  if (out) {
    for (size_t i = 0; i < n; i++) {
      uint32_t pm = c->pixels[i];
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
  ext_mu_unlock(&g_wg_mu);
}

static void wg_method_destroy_context(KuawExtCall *call, KuawExtResult *res) {
  uint32_t cid = (uint32_t)ext_json_i64(call->text, "contextId", 0);
  uint32_t nid = 0;
  ext_mu_lock(&g_wg_mu);
  for (int i = 0; i < KUAW_MAX_WGPU_CTX; i++) {
    if (g_wg_ctxs[i] && g_wg_ctxs[i]->id == cid) {
      nid = g_wg_ctxs[i]->node_id;
      wg_ctx_release_targets(g_wg_ctxs[i]);
      free(g_wg_ctxs[i]->pixels);
      free(g_wg_ctxs[i]);
      g_wg_ctxs[i] = NULL;
      break;
    }
  }
  ext_mu_unlock(&g_wg_mu);
  if (nid) wg_post_main(cid, nid, 2);
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static bool wg_on_init(const KuawExtHostApi *host, void **out_state) {
  g_wg_host = host;
  if (out_state) *out_state = NULL;
  return true;
}

static void wg_on_cleanup(const KuawExtHostApi *host, void *state) {
  (void)host; (void)state;
  ext_mu_lock(&g_wg_mu);
  for (int i = 0; i < KUAW_MAX_WGPU_CTX; i++) {
    if (g_wg_ctxs[i]) {
      wg_ctx_release_targets(g_wg_ctxs[i]);
      free(g_wg_ctxs[i]->pixels);
      free(g_wg_ctxs[i]);
      g_wg_ctxs[i] = NULL;
    }
  }
  for (int i = 0; i < KUAW_MAX_WGPU_BUFS; i++) {
    if (g_wg_bufs[i].active) {
      if (g_wg_bufs[i].buf) {
        wgpuBufferDestroy(g_wg_bufs[i].buf);
        wgpuBufferRelease(g_wg_bufs[i].buf);
      }
      free(g_wg_bufs[i].sw_data);
      memset(&g_wg_bufs[i], 0, sizeof g_wg_bufs[i]);
    }
  }
  for (int i = 0; i < KUAW_MAX_WGPU_SHADERS; i++) {
    if (g_wg_shaders[i].active) {
      if (g_wg_shaders[i].mod) wgpuShaderModuleRelease(g_wg_shaders[i].mod);
      free(g_wg_shaders[i].sw_code);
      memset(&g_wg_shaders[i], 0, sizeof g_wg_shaders[i]);
    }
  }
  if (g_wg_queue) { wgpuQueueRelease(g_wg_queue); g_wg_queue = NULL; }
  if (g_wg_device) { wgpuDeviceDestroy(g_wg_device); wgpuDeviceRelease(g_wg_device); g_wg_device = NULL; }
  if (g_wg_adapter) { wgpuAdapterRelease(g_wg_adapter); g_wg_adapter = NULL; }
  if (g_wg_instance) { wgpuInstanceRelease(g_wg_instance); g_wg_instance = NULL; }
  g_wg_sw_fallback = false;
  wg_release_process_singleton();
  ext_mu_unlock(&g_wg_mu);
  g_wg_host = NULL;
}

static const KuawExtMethod WG_METHODS[] = {
  {"requestAdapter", wg_method_request_adapter, KUAW_EXT_SYNC},
  {"checkSingleton", wg_method_check_singleton, KUAW_EXT_SYNC},
  {"createContext", wg_method_create_context, KUAW_EXT_SYNC},
  {"attach", wg_method_attach, KUAW_EXT_SYNC},
  {"createShader", wg_method_create_shader, KUAW_EXT_SYNC},
  {"createBuffer", wg_method_create_buffer, KUAW_EXT_SYNC},
  {"writeBuffer", wg_method_write_buffer, KUAW_EXT_SYNC},
  {"compute", wg_method_compute, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"render3d", wg_method_render_3d, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"readPixels", wg_method_read_pixels, KUAW_EXT_SYNC},
  {"destroyContext", wg_method_destroy_context, KUAW_EXT_SYNC},
};

static const KuawExtensionV1 WG_EXT = {
  KUAW_EXT_ABI_V1,
  "webgpu",
  "29.0.1",
  wg_on_init,
  wg_on_cleanup,
  WG_METHODS,
  sizeof(WG_METHODS) / sizeof(WG_METHODS[0]),
};

KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_entry(void) { return &WG_EXT; }
