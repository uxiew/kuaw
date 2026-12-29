// 引擎无关的 JS 宿主层契约（KuawJsDriver）：
// 将后台线程调度、事件与扩展完成队列（单调序号保序）、四阶段确定性停机、跨平台 UTF-8 文件系统及桌面自更新与具体 JS 虚拟机彻底解耦。
// 具体引擎驱动（js_qjs.c / js_jsc.c / js_node.c）只需实现 KuawJsDriver 纯 C 虚表并向全局注入 kuaw.* 宿主原语。
#pragma once
#include "kuaw.h"
#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KuawJsDriver {
  const char *name; // "qjs" | "jsc" | "node"
  bool (*init)(void);
  bool (*eval_bundle)(const char *src, size_t len, const char *mod_name);
  double (*call_ontimer)(void);
  void (*call_onevent)(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n);
#ifdef KUAW_WITH_EXT
  void (*call_onext)(uint32_t req_id, KuawExtResult *res);
  void (*request_interrupt)(void);
#endif
  void (*dispose)(void);
} KuawJsDriver;

const KuawJsDriver *kuaw_js_driver_active(void);

// ---------- 宿主公共系统与文件服务（由 js_host.c 统一实现，各引擎驱动直接复用） ----------
char *js_host_slurp(const char *path_utf8, size_t *out_len);
bool js_host_write_file(const char *path_utf8, const char *data, size_t len, bool owner_only);
bool js_host_write_bytes(const char *path_utf8, const uint8_t *data, size_t len, bool append);
bool js_host_exists(const char *path_utf8);
bool js_host_mkdirp(const char *path_utf8);
bool js_host_remove(const char *path_utf8);
void js_host_datadir(const char *app_name, char *out, size_t cap);
bool js_host_stat(const char *path_utf8, char *out, size_t cap);
char *js_host_listdir(const char *path_utf8, size_t *out_len);
bool js_host_copy(const char *from_utf8, const char *to_utf8);
bool js_host_rename(const char *from_utf8, const char *to_utf8);
void js_host_osinfo(char *out, size_t cap);
bool js_host_getenv(const char *key_utf8, char *out, size_t cap);
const char *js_host_platform_info(void);
bool js_host_self_exe(char *out, size_t cap);
const char *js_host_replace_exe(const char *staged_utf8, const char *target_utf8);
bool js_host_relaunch_exe(const char *target_utf8, const char *raw_args_utf8);

// 剥离 esbuild 空入口可能附带的末尾 `export {};` 以便非 Module 经典求值入口（如 JSC C API / N-API）无缝运行
size_t js_host_strip_esm_tail(const char *src, size_t len);

#ifdef KUAW_WITH_EXT
bool js_host_is_stopping(void);
void js_host_on_ext_done(uint32_t req_id, KuawExtResult *res, void *ud);
void js_host_on_ext_event(const char *ext_name, const char *event_name, const char *json_utf8, size_t json_len);
#endif

#ifdef __cplusplus
}
#endif
