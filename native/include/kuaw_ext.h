// kuaw 原生 C/C++ 扩展插件稳定公共 ABI（kuaw_ext_v1）：
// - 宿主无关：插件仅依赖标准 C11 头文件与本契约，不耦合 QuickJS、Node N-API 或任何操作系统 GUI 框架头文件；
// - 异步后台 Worker：耗时 I/O、百万行 SQL 查询与加解密统一在独立 C 工作线程池执行，绝不触碰 UI 主线程（120Hz 滚动零抖动）；
// - 零拷贝 ArrayBuffer 双向传递：入参直接暴露 JS ArrayBuffer 锁定内存视图，出参通过自定义释放回调零拷贝包装为 JS ArrayBuffer（0 memcpy）；
// - 生命周期清理契约：on_init 初始化插件上下文，methods 暴露同步/异步/串行方法表，on_cleanup 在宿主退出时逆序确定性释放资源。
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KUAW_EXT_ABI_V1 1u

#ifndef KUAW_EXT_EXPORT
#ifdef _WIN32
#define KUAW_EXT_EXPORT __declspec(dllexport)
#else
#define KUAW_EXT_EXPORT __attribute__((visibility("default")))
#endif
#endif

struct KuawExtUiBridge;
#ifndef KUAW_KMOD_ABI_DEFINED
#define KUAW_KMOD_ABI_DEFINED 1
enum {
  KMOD_CTRL = 1,
  KMOD_META = 2,
  KMOD_ALT = 4,
  KMOD_SHIFT = 8,
  KMOD_PRIMARY = 16
};
#endif

#ifndef KUAW_SURFACE_ABI_DEFINED
#define KUAW_SURFACE_ABI_DEFINED 1
typedef struct KKey {
  const char *name;
  const char *text;
  uint32_t mods;
  bool repeat, up;
} KKey;
enum { SURF_DOWN = 0, SURF_DRAG = 1, SURF_UP = 2, SURF_HOVER = 3 };
enum { SURF_KEY_APP = 0, SURF_KEY_EATEN = 1, SURF_KEY_TEXT = 2 };
enum { SURF_BOLD = 1, SURF_ITALIC = 2, SURF_UNDERLINE = 4, SURF_STRIKE = 8 };
typedef struct KSurfaceOps {
  void (*paint)(void *ud, void *g, const float box[4], const float dirty[4], float alpha);
  void (*resize)(void *ud, float w, float h, float scale);
  int (*key)(void *ud, const KKey *k);
  void (*text)(void *ud, const char *s, uint32_t n);
  void (*preedit)(void *ud, const char *s, uint32_t n);
  bool (*caret)(void *ud, float out[4]);
  bool (*pointer)(void *ud, uint32_t phase, uint32_t button, float x, float y, uint32_t mods);
  bool (*wheel)(void *ud, float x, float y, float dy, uint32_t mods);
  void (*focus)(void *ud, bool on);
  void (*drop)(void *ud);
} KSurfaceOps;
#endif

/** 动态库与内置扩展共用的 K_SURFACE 零反向符号依赖绘制画笔虚表 */
typedef struct KuawExtSurfacePen {
  void (*fill)(void *g, float x, float y, float w, float h, uint32_t rgba);
  void (*text)(void *g, float x, float y, const char *s, uint32_t n, float cell_w, float size, uint32_t flags, uint32_t rgba);
  void (*cell)(float size, float *w, float *h);
  void (*measure)(const char *s, uint32_t n, float size, bool bold, float maxw, float *w, float *h);
  /** 零拷贝贴图：argb_premul 为本机端序 uint32_t 0xAARRGGBB 预乘像素（与 ThorVG ARGB8888 / CoreGraphics / Direct2D / Cairo 内存布局完全一致） */
  void (*blit_argb)(void *g, float x, float y, float w, float h, const uint32_t *argb_premul, uint32_t px_w, uint32_t px_h, uint32_t stride_px, float alpha);
  void (*request_frame)(void);
} KuawExtSurfacePen;

typedef void (*KuawExtUiSyncFn)(void);
typedef void (*KuawExtNodeDropFn)(uint32_t node_id);

/** 零拷贝缓冲区自定义释放函数（当 JS ArrayBuffer 被 GC 回收或宿主销毁结果时回调） */
typedef void (*KuawExtFreeFn)(void *data, size_t len, void *opaque);

/** 双向零拷贝二进制缓冲区描述符 */
typedef struct {
  uint8_t *data;
  size_t len;
  KuawExtFreeFn free_fn;
  void *opaque;
  bool present;
} KuawExtBuffer;

/** 插件方法调度标志位 */
enum {
  KUAW_EXT_ASYNC = 0u,       // 默认：在独立 C 后台 Worker 线程异步执行，返回 JS Promise
  KUAW_EXT_SYNC = 1u << 0,   // 轻量同步方法（仅限微秒级内存状态查询，严禁阻塞 I/O）
  KUAW_EXT_SERIAL = 1u << 1  // 插件级 FIFO 串行约束（同一插件内标记 SERIAL 的异步任务严格按序串行执行）
};

/** 宿主向插件注入的基础设施能力表 */
typedef struct KuawExtHostApi {
  uint32_t abi_version;
  void *(*alloc)(size_t size);
  void (*free_mem)(void *ptr);
  uint64_t (*now_ns)(void);
  size_t (*data_dir)(const char *app_name, char *out_utf8, size_t cap);
  void (*log)(const char *msg_utf8);
  void (*emit_event)(const char *ext_name, const char *event_name, const char *json_utf8, size_t json_len);
  // 动态库插件零反向符号依赖的宿主 UI 与 K_SURFACE 桥接入口（仅视图/画布型扩展按需使用）
  const struct KuawExtUiBridge *(*get_ui_bridge)(void);
  void (*add_ui_hooks)(KuawExtUiSyncFn on_sync, KuawExtNodeDropFn on_node_drop);
  bool (*surface_bind)(uint32_t id, const struct KSurfaceOps *ops, void *ud);
  void (*surface_focus)(uint32_t id);
  void (*surface_damage)(uint32_t id, const float *rect);
  /** 按名字和版本取另一个扩展在进程内登记的 C 函数表（如外挂浏览器内核用的 "webview.sidecar"），没有就返回 NULL */
  const void *(*query_service)(const char *name, uint32_t version);
  /** 鼠标停在这块表面上时用什么光标：0 箭头、1 文字、2 左右拉伸、3 上下拉伸。不调的话一直是文字光标 */
  void (*surface_cursor)(uint32_t id, uint32_t cursor);
} KuawExtHostApi;

/** 单次方法调用入参上下文 */
typedef struct {
  const KuawExtHostApi *host;
  void *ext_state;
  const char *text;       // UTF-8 文本或 JSON 参数（恒以 '\0' 结尾，无参数时为 ""）
  size_t text_len;
  const uint8_t *input;   // 零拷贝入参二进制视图（调用期间由宿主引用钉住，无二进制入参时为 NULL）
  size_t input_len;
} KuawExtCall;

/** 单次方法调用返回结果 */
typedef struct {
  bool ok;
  char *text;             // 成功时为可选 UTF-8 文本/JSON；失败时为错误描述
  size_t text_len;
  KuawExtFreeFn text_free;
  void *text_opaque;
  KuawExtBuffer output;   // 可选零拷贝二进制输出（直接包装为 JS ArrayBuffer，0 memcpy）
} KuawExtResult;

typedef void (*KuawExtMethodFn)(KuawExtCall *call, KuawExtResult *res);

typedef struct {
  const char *name;
  KuawExtMethodFn fn;
  uint32_t flags;
} KuawExtMethod;

/** 插件模块描述符（ABI v1） */
typedef struct {
  uint32_t abi_version;   // 必须为 KUAW_EXT_ABI_V1
  const char *name;       // 插件唯一短名（ASCII，如 "sqlite"、"keychain"）
  const char *version;    // 插件版本号（如 "1.0.0"）
  bool (*on_init)(const KuawExtHostApi *host, void **out_state);
  void (*on_cleanup)(const KuawExtHostApi *host, void *state);
  const KuawExtMethod *methods;
  size_t method_count;
} KuawExtensionV1;

typedef const KuawExtensionV1 *(*KuawExtEntryFn)(void);

// ---------- 插件作者内联辅助函数 ----------
static inline void kuaw_ext_std_free(void *data, size_t len, void *opaque) {
  (void)len;
  const KuawExtHostApi *host = (const KuawExtHostApi *)opaque;
  if (host && host->free_mem) host->free_mem(data);
  else free(data);
}

static inline void kuaw_ext_set_text_copy(KuawExtResult *res, const KuawExtHostApi *host, bool ok, const char *s, size_t len) {
  char * dst = (char *)(host && host->alloc ? host->alloc(len + 1) : malloc(len + 1));
  if (!dst) {
    res->ok = false;
    res->text = (char *)"内存分配失败";
    res->text_len = strlen(res->text);
    res->text_free = NULL;
    res->text_opaque = NULL;
    return;
  }
  if (len && s) memcpy(dst, s, len);
  dst[len] = 0;
  if (res->text && res->text_free) res->text_free(res->text, res->text_len, res->text_opaque);
  res->ok = ok;
  res->text = dst;
  res->text_len = len;
  res->text_free = kuaw_ext_std_free;
  res->text_opaque = (void *)host;
}

static inline void kuaw_ext_ok_text(KuawExtResult *res, const KuawExtHostApi *host, const char *s, size_t len) {
  kuaw_ext_set_text_copy(res, host, true, s ? s : "", len);
}

static inline void kuaw_ext_ok_cstr(KuawExtResult *res, const KuawExtHostApi *host, const char *s) {
  const char *v = s ? s : "";
  kuaw_ext_set_text_copy(res, host, true, v, strlen(v));
}

static inline void kuaw_ext_err(KuawExtResult *res, const KuawExtHostApi *host, const char *msg) {
  const char *v = (msg && msg[0]) ? msg : "扩展调用失败";
  if (res->output.present && res->output.free_fn && res->output.data) {
    res->output.free_fn(res->output.data, res->output.len, res->output.opaque);
  }
  memset(&res->output, 0, sizeof res->output);
  kuaw_ext_set_text_copy(res, host, false, v, strlen(v));
}

static inline void kuaw_ext_ok_buffer(KuawExtResult *res, uint8_t *data, size_t len, KuawExtFreeFn free_fn, void *opaque) {
  if (res->output.present && res->output.free_fn && res->output.data) {
    res->output.free_fn(res->output.data, res->output.len, res->output.opaque);
  }
  res->ok = true;
  res->output.data = data;
  res->output.len = len;
  res->output.free_fn = free_fn;
  res->output.opaque = opaque;
  res->output.present = true;
}

/** 分配一块将在完成后零拷贝移交 JS ArrayBuffer 的连续输出缓冲区（即使 len == 0 也保证返回非空有效指针） */
static inline uint8_t *kuaw_ext_ok_alloc_buf(KuawExtResult *res, const KuawExtHostApi *host, size_t len) {
  size_t alloc_sz = len ? len : 1u;
  uint8_t *buf = (uint8_t *)(host && host->alloc ? host->alloc(alloc_sz) : malloc(alloc_sz));
  if (!buf) {
    kuaw_ext_err(res, host, "输出缓冲区分配失败");
    return NULL;
  }
  if (!len) buf[0] = 0;
  kuaw_ext_ok_buffer(res, buf, len, kuaw_ext_std_free, (void *)host);
  return buf;
}

static inline void kuaw_ext_result_dispose(KuawExtResult *res) {
  if (!res) return;
  if (res->text && res->text_free) res->text_free(res->text, res->text_len, res->text_opaque);
  if (res->output.present && res->output.data && res->output.free_fn) {
    res->output.free_fn(res->output.data, res->output.len, res->output.opaque);
  }
  memset(res, 0, sizeof *res);
}

// ---------- 微内核扩展宿主运行时接口（native/core/ext.c 实现） ----------
typedef void (*KuawExtAsyncCb)(uint32_t req_id, KuawExtResult *res, void *cb_ud);
typedef void (*KuawExtEventSinkFn)(const char *ext_name, const char *event_name, const char *json_utf8, size_t json_len);

bool kuaw_ext_register(const KuawExtensionV1 *ext);
bool kuaw_ext_load_dylib(const char *spec_utf8, char *err, size_t err_cap);
void kuaw_ext_init_all(void);
void kuaw_ext_shutdown(void);
uint32_t kuaw_ext_count(void);
bool kuaw_ext_has(const char *name);
size_t kuaw_ext_list_json(char *out, size_t cap);
void kuaw_ext_set_event_sink(KuawExtEventSinkFn sink);
/** 给编进宿主的扩展用：登记一张进程内函数表，动态插件通过 host->query_service 取。table 要一直有效 */
void kuaw_ext_provide_service(const char *name, uint32_t version, const void *table);
void kuaw_ext_set_js_lifecycle(void (*quiesce_fn)(void), void (*dispose_fn)(void));
bool kuaw_ext_call_sync(const char *ext_name, const char *method_name, const char *text, size_t text_len,
                        const uint8_t *input, size_t input_len, KuawExtResult *out_res);
bool kuaw_ext_call_async(uint32_t req_id, const char *ext_name, const char *method_name, const char *text, size_t text_len,
                         const uint8_t *input, size_t input_len, KuawExtAsyncCb cb, void *cb_ud);
void kuaw_ext_dispatch_wire(uint32_t req_id, const char *payload, uint32_t len);

// ---------- 可选宿主 UI 视图桥（仅 --ext webview 等视图型扩展按需挂载；默认构建 0 字节开销） ----------
enum {
  KUAW_EXT_UI_HEADLESS = 0,
  KUAW_EXT_UI_MACOS = 1,
  KUAW_EXT_UI_WINDOWS = 2,
  KUAW_EXT_UI_LINUX = 3,
  KUAW_EXT_UI_IOS = 4,
  KUAW_EXT_UI_ANDROID = 5
};

typedef struct KuawExtUiBridge {
  uint32_t platform;                                 // KUAW_EXT_UI_*
  void *(*get_root_view)(void);                      // macOS: g_doc(NSView*), Windows: g_win(HWND), Linux: g_fixed(GtkWidget*), iOS: g_ios_view(UIView*)
  float (*get_scale)(void);                          // 当前物理像素缩放因子（DIP -> px，默认 1.0）
  float (*get_page_scroll)(void);                    // 顶层窗口整页滚动偏移（Windows g_scroll，其余平台 0.0）
  bool (*is_main_thread)(void);                      // 当前调用线程是否为原生 UI 主线程
  void (*run_on_main)(void (*fn)(void *ud), void *ud); // 投递回调至原生 UI 主线程执行
  void *(*get_aux_api)(void);                        // 平台辅助函数表（如 Linux Gtk4Api*）
  const KuawExtSurfacePen *surface_pen;              // K_SURFACE 绘制画笔（宿主自动兜底注入）
} KuawExtUiBridge;

void kuaw_ext_set_ui_bridge(const KuawExtUiBridge *bridge);
const KuawExtUiBridge *kuaw_ext_get_ui_bridge(void);
void kuaw_ext_add_ui_hooks(KuawExtUiSyncFn on_sync, KuawExtNodeDropFn on_node_drop);
void kuaw_ext_ui_sync(void);
void kuaw_ext_ui_node_drop(uint32_t node_id);

// 官方可选社区引擎桥接入口声明（仅在 kuaw build --ext 显式引入时编译链接）
const KuawExtensionV1 *kuaw_ext_sqlite(void);
const KuawExtensionV1 *kuaw_ext_keychain(void);
const KuawExtensionV1 *kuaw_ext_webview(void);
const KuawExtensionV1 *kuaw_ext_wasm(void);
const KuawExtensionV1 *kuaw_ext_pty(void);

#ifdef __cplusplus
}
#endif
