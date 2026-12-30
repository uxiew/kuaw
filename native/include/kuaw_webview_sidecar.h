// <WebView> 的外挂浏览器内核（Sidecar）和宿主 webview 扩展之间的纯 C 交接协议。
// Sidecar 是一个普通动态插件（CEF、Servo……），它不认识宿主的任何符号，全部通过两张函数表往来：
//   1. on_init 里用 host->query_service(KUAW_WV_SIDECAR_SERVICE, KUAW_WV_SIDECAR_V1) 拿到 KuawWvSidecarApiV1；
//   2. 把自己的 KuawWvSidecarBackendV1 交给 register_backend；on_cleanup 里调 unregister_backend。
// 登记只有这一条路，走的是进程内的 C 指针。JS 能调的 webview 方法里没有“登记”，网页或业务脚本塞不进来指针。
//
// 线程：除了 probe 和 api->wake，其余回调和接口都只在界面主线程上。宿主调用 Sidecar 时不拿任何锁，所以可以在回调里直接调回 api。
#pragma once
#include "kuaw_ext.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KUAW_WV_SIDECAR_V1 1u
#define KUAW_WV_SIDECAR_SERVICE "webview.sidecar"

/** 一个 WebView 现在该摆在哪。坐标都是窗口里的 DIP */
typedef struct KuawWvGeom {
  bool has_box;
  bool occluded; // 有模态框打开，而它在模态框外面
  bool visible;  // 没被遮，而且裁剪之后还剩得下东西
  float box[4];
  float clip[4];
  float inter[4]; // box 和 clip 的交集：真正看得见的那块
} KuawWvGeom;

typedef struct KuawWvPlace {
  KuawWvGeom geom;
  uint32_t node_id;    // 承载它的节点
  uint32_t surface_id; // 画面贴到哪个 <surface> 节点上，0 = 还没给
  float scale;
} KuawWvPlace;

enum { KUAW_WV_RELOAD = 2, KUAW_WV_BACK = 3, KUAW_WV_FORWARD = 4 };
enum { KUAW_WV_EV_MESSAGE = 1, KUAW_WV_EV_LOAD = 2, KUAW_WV_EV_TITLE = 3, KUAW_WV_EV_ERROR = 4, KUAW_WV_EV_NAV = 5 };

/** Sidecar 实现的内核。结构体要活到 unregister_backend 返回 */
typedef struct KuawWvSidecarBackendV1 {
  uint32_t abi_version; // KUAW_WV_SIDECAR_V1
  uint32_t struct_size; // sizeof(KuawWvSidecarBackendV1)
  const char *name;     // 也是 <WebView backend="…"> 里写的名字，只能是小写字母、数字和 -，最长 15
  int32_t auto_rank;    // 大于 0：backend="auto" 时优先于系统内核，数大的先；0：点名才用
  /** 这台机器能不能用。load = false 只看文件在不在（每次查询都会调，要快）；true 才真的加载。不能用时把原因写进 why */
  bool (*probe)(uint32_t platform, bool load, char *why, size_t cap);
  /** 画面要不要靠 <surface> 节点来贴。false = 自己往原生窗口里放子视图 */
  bool (*needs_surface)(void);
  void (*create)(uint32_t id, const KuawWvPlace *at, const char *user_agent, const char *init_script);
  void (*place)(uint32_t id, const KuawWvPlace *at);
  void (*load)(uint32_t id, bool is_html, const char *src, const char *base_url);
  void (*command)(uint32_t id, int op);
  /** token 为 NULL 表示不要结果；否则必须对它恰好调一次 api->js_done，包括 destroy 时还没跑完的 */
  void (*run_js)(uint32_t id, const char *js, void *token);
  void (*destroy)(uint32_t id); // 不认识的 id 要直接忽略
  void (*pump)(void);           // api->wake 之后宿主在主线程上调一次
} KuawWvSidecarBackendV1;

/** 宿主提供给 Sidecar 的接口 */
typedef struct KuawWvSidecarApiV1 {
  uint32_t abi_version;
  uint32_t struct_size;
  /** iOS、Android 上一律返回 false：App Store 审核条款 2.5.6 要求 iOS 只能用系统 WebKit */
  bool (*register_backend)(const KuawWvSidecarBackendV1 *b);
  /** 先把还开着的 WebView 逐个 destroy 掉再返回。返回之后宿主不会再碰 b，插件可以放心被卸载 */
  void (*unregister_backend)(const KuawWvSidecarBackendV1 *b);
  /** 任何线程都能调。宿主转到主线程上调 b->pump；那时 b 已经注销的话就什么都不做，不会跳进卸载掉的代码 */
  void (*wake)(const KuawWvSidecarBackendV1 *b);
  /** kind 是 KUAW_WV_EV_*。MESSAGE：a = 内容；LOAD、TITLE、NAV：a = 网址，b = 标题；ERROR：a = 网址，b = 原因 */
  void (*event)(uint32_t id, int kind, const char *a, const char *b, bool can_back, bool can_fwd);
  void (*js_done)(void *token, bool ok, const char *text);
} KuawWvSidecarApiV1;

// 注入到每个页面最前面的 window.kuaw。所有内核用同一份，只有“怎么把字符串送出去”不同：POST 是一段以 s 为参数的 JS 语句
#define KUAW_WV_BRIDGE_JS(POST) \
  "(function(){" \
  "if(window.kuaw&&window.kuaw.__bridged)return;" \
  "var ls=[];" \
  "window.kuaw={" \
  "__bridged:true," \
  "postMessage:function(m){" \
  "var s=typeof m==='string'?m:JSON.stringify(m===undefined?null:m);" \
  POST \
  "}," \
  "onMessage:function(fn){" \
  "if(typeof fn==='function')ls.push(fn);" \
  "return function(){var i=ls.indexOf(fn);if(i>=0)ls.splice(i,1);};" \
  "}," \
  "_deliver:function(s){" \
  "for(var i=0;i<ls.length;i++){try{ls[i](s);}catch(_){}}" \
  "try{window.dispatchEvent(new MessageEvent('kuaw-message',{data:s}));}catch(_){}" \
  "}" \
  "};" \
  "})();"

#ifdef __cplusplus
}
#endif
