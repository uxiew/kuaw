// CEF 和 Servo 两个外挂内核共用的部分：离屏画面怎么存、怎么贴到 <surface> 上、怎么标脏。
#pragma once
#include "../ext_num.h"
#include "../../include/kuaw_webview_sidecar.h"

#define WVK_MAX 32        // 和宿主的 KUAW_WV_MAX 一致
#define WVK_MAX_PX 8192   // 单边像素上限：再大单张画面就超过 256 MB 了，多半是尺寸算错

static const KuawExtHostApi *g_host;
static const KuawWvSidecarApiV1 *g_api;

/** 一张 0xAARRGGBB 预乘 alpha 的画面，格式和宿主画笔的 blit_argb 一致 */
typedef struct WvkImage {
  uint32_t *px;
  uint32_t w, h;
} WvkImage;

static bool wvk_size_ok(int64_t w, int64_t h) { return w >= 1 && h >= 1 && w <= WVK_MAX_PX && h <= WVK_MAX_PX; }

/** 尺寸变了就重新分配并清空。返回 false：尺寸离谱或内存不够，原来的画面保持不动 */
static bool wvk_image_fit(WvkImage *m, int64_t w, int64_t h) {
  if (!wvk_size_ok(w, h)) return false;
  if (m->px && m->w == (uint32_t)w && m->h == (uint32_t)h) return true;
  uint64_t bytes = (uint64_t)w * (uint64_t)h * 4u;
  uint32_t *px = (uint32_t *)calloc(1, (size_t)bytes);
  if (!px) return false;
  free(m->px);
  *m = (WvkImage){px, (uint32_t)w, (uint32_t)h};
  return true;
}
static void wvk_image_free(WvkImage *m) {
  free(m->px);
  *m = (WvkImage){0};
}

typedef struct WvkView {
  uint32_t surface; // 绑着的 <surface> 节点，0 = 没有
  float w, h;       // 网页的视口，DIP
  float scale;
  WvkImage img;
} WvkView;

static float wvk_scale(const WvkView *v) { return v->scale > 0.f ? v->scale : 1.f; }

/** 视口大到超过像素上限时把倍率压下来，宁可糊一点也不能没画面 */
static float wvk_fit_scale(float w, float h, float scale) {
  float side = w > h ? w : h, s = scale > 0.f ? scale : 1.f;
  return side * s > (float)WVK_MAX_PX ? (float)WVK_MAX_PX / side : s;
}

static void wvk_paint(const WvkView *v, void *g, const float box[4], float alpha) {
  const KuawExtUiBridge *ui = g_host && g_host->get_ui_bridge ? g_host->get_ui_bridge() : NULL;
  if (!ui || !ui->surface_pen || !v->img.px) return;
  // 按画面自己的尺寸贴，不拉伸：拖动窗口时新画面还没到，拉伸会让文字一跳一跳地变形
  float s = wvk_scale(v);
  ui->surface_pen->blit_argb(g, box[0], box[1], (float)v->img.w / s, (float)v->img.h / s, v->img.px, v->img.w, v->img.h, v->img.w, alpha);
}

static void wvk_damage(const WvkView *v, int x, int y, int w, int h) { // 像素坐标
  if (!v->surface || !g_host->surface_damage) return;
  float s = wvk_scale(v);
  const float r[4] = {(float)x / s, (float)y / s, (float)w / s, (float)h / s};
  g_host->surface_damage(v->surface, r);
}

/** 按 at 里给的 <surface> 绑定；没给就试试承载节点自己是不是 <surface>（直接用 webview.open 的人会这么写） */
static void wvk_bind(WvkView *v, const KuawWvPlace *at, const KSurfaceOps *ops, void *ud) {
  uint32_t want = at->surface_id ? at->surface_id : at->node_id;
  if (v->surface == want || !g_host->surface_bind) return;
  uint32_t was = v->surface;
  v->surface = 0;
  if (was) g_host->surface_bind(was, NULL, NULL);
  if (g_host->surface_bind(want, ops, ud)) v->surface = want;
}
static void wvk_unbind(WvkView *v) {
  uint32_t was = v->surface;
  v->surface = 0; // 先清掉：解绑可能触发重画，那时画面已经不能用了
  if (was && g_host->surface_bind) g_host->surface_bind(was, NULL, NULL);
}

static char *wvk_dup(const char *s) {
  size_t n = s ? strlen(s) : 0;
  char *p = (char *)malloc(n + 1);
  if (p) {
    if (n) memcpy(p, s, n);
    p[n] = 0;
  }
  return p;
}
static void wvk_set(char **dst, char *owned) {
  if (!owned) return;
  free(*dst);
  *dst = owned;
}

// ---------- 自己这个插件文件所在的目录、主程序所在的目录 ----------
#ifndef _WIN32
#include <dlfcn.h>
#include <limits.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif
/** 返回的目录不带末尾斜杠，统一用正斜杠。self = true 是插件文件，false 是主程序；leaf 不为 NULL 时顺便给出文件名 */
static bool wvk_dir(bool self, char *out, size_t cap, char *leaf, size_t leaf_cap) {
  out[0] = 0;
#ifdef _WIN32
  HMODULE m = NULL;
  wchar_t w[1024];
  if (self && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void *)&g_host, &m)) return false;
  DWORD n = GetModuleFileNameW(m, w, 1024);
  if (!n || n >= 1024 || !WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL)) return false;
  for (char *p = out; *p; p++)
    if (*p == '\\') *p = '/';
#else
  char raw[PATH_MAX], real[PATH_MAX];
  if (self) {
    Dl_info di;
    if (!dladdr((void *)&g_host, &di) || !di.dli_fname) return false;
    snprintf(raw, sizeof raw, "%s", di.dli_fname);
  } else {
#ifdef __APPLE__
    uint32_t n = sizeof raw;
    if (_NSGetExecutablePath(raw, &n) != 0) return false;
#else
    ssize_t n = readlink("/proc/self/exe", raw, sizeof raw - 1);
    if (n <= 0) return false;
    raw[n] = 0;
#endif
  }
  if (!realpath(raw, real)) return false;
  int got = snprintf(out, cap, "%s", real);
  if (got < 0 || (size_t)got >= cap) return false;
#endif
  char *sl = strrchr(out, '/');
  if (!sl) return false;
  if (leaf) snprintf(leaf, leaf_cap, "%s", sl + 1);
  *sl = 0;
  return true;
}
