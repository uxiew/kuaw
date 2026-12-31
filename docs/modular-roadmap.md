# `kuaw` 模块化扩展、多语言 npm 插件与重场景演进规划（`v0.8` → `v1.0+`）

核对日期：2026-12-31
配套文档：[`../README.md`](../README.md)（项目总览）、[`guide.md`](./guide.md)（开发者手册与 API 参考）、[`architecture.md`](./architecture.md)（微内核架构规范）、[`roadmap.md`](./roadmap.md)（前期 M0–M24 演进记录）

## 1. 战略定位校准：前端零门槛体验优先 + `10 MB` 甜点包体

`kuaw` 最核心的竞争力，是让习惯了 Vue 3 / TypeScript 与 `npm` 生态的前端开发者**不用学 Rust / Go / Dart、也不用在本机配置庞大的原生编译工具链**，就能写出启动快、占内存少、带系统级输入法与窗口手感的真原生应用。围绕这一核心定位，下一阶段对体积策略和语言边界做如下校准：

### 1.1 单文件体积策略：从死卡 `1.2 MB` 升级为「双档预编译基底（`10 MB` 甜点区）」

当前无扩展应用（如 2 万行抓包台 `examples/inspector`，macOS 单文件 `1.11 MB` / `1,165,136 B`）是一个**双击即可运行的完整独立程序**，内部包含 `QuickJS-NG`（`~632 KB`）、`Facebook Yoga`（`~142 KB`）、`kuaw` C11 微内核与平台原生宿主（`~240 KB`）以及压缩后的官方 Vue 3 运行时与业务代码（`~100 KB`）。

在 `v0.7.0` 中，为了把默认预编译空壳死卡在 `1.2 MB`（Windows `1.5 MB`）以内，默认 `kuaw-stub-*` 没有编入 `sqlite`、`keychain`、`webview` 与 `K_SURFACE`（见 `packages/cli/src/packer.ts` 对 `extensions` 的拦截）。这导致前端开发者一旦想用本地 SQLite 数据库或内嵌 `<WebView>`，免编译器的 `kuaw pack` 就会直接报错，迫使开发者去装 `clang` 或 `zig 0.17` 跑 `kuaw build`，人为制造了上手断层。

将常规桌面/移动应用的体积预算放宽至 **`10 MB` 以内**后，预编译基底升级为两档：

| 基底档位 | 适用方式 | 内置能力 | 完整应用单文件体积 | 前端本机编译器要求 |
| --- | --- | --- | --- | --- |
| **Standard（默认档）** | `kuaw pack` / `kuaw release` 默认使用 | 微内核 + `K_SURFACE` + `KuawExtUiBridge` + **动态插件加载器** + `sqlite` + `keychain` + 系统 `webview` + `WAMR`（Wasm 算力）+ `ThorVG`（Canvas2D/Lottie）+ `md4c`（Markdown） | **`~2.8～3.8 MB`**（即使再叠加 `wgpu-native` 3D 引擎也仅 `~8～9 MB`，稳居 `10 MB` 内） | **零要求**（仅需 Node.js `>= 24`，`< 0.5 秒` 封包） |
| **Slim（极简档）** | `kuaw pack --slim` | 仅保留基础 UI 微内核、流式网络与系统桌面服务（不带扩展） | **`1.1～1.3 MB`** | **零要求**（同时继续作为微内核自身防膨胀的回归标尺） |

### 1.2 “零 Cargo / C++ 工具链强依赖”的精确边界

- **对应用开发者（前端用户）**：本机**零 Rust Cargo、零 Go SDK、零 Visual Studio C++ / CMake 强依赖**，装好 Node.js 就能走完创建、热更新调试、安装第三方原生插件、封包与生成安装包全流程。
- **对插件生态与底层模块**：**完全开放使用 Rust、Go、C++、Zig、C 编写高性能扩展**。所有非 JS 语言编写的功能模块，在发布阶段统一编译为 **WebAssembly（`.wasm`）** 或符合 `native/include/kuaw_ext.h` 纯 C ABI 的**各平台预编译二进制包**，通过 `npm` 分发给前端项目即装即用。

## 2. 多语言（Rust / Go / C++ / Zig）的 `npm` 级插件机制

依托 `kuaw_ext.h` 已冻结的纯 C 接口（`KUAW_EXT_ABI_V1 = 1`，不耦合 QuickJS 或任何平台 GUI 头文件），多语言能力通过两条标准 `npm` 通道接入：

### 2.1 双通道分工对比

| 维度 | 通道 A：Wasm 原生算力包（`.wasm`） | 通道 B：C-ABI 预编译动态插件包（`.dylib` / `.dll` / `.so`） |
| --- | --- | --- |
| **最适合的场景** | 纯 CPU 密集型计算、加解密、压缩、协议解析、分词、AST 处理、图像处理算法 | 操作系统底层硬件（串口/蓝牙/USB）、接管 `K_SURFACE` 自绘表面、挂载 `KuawExtUiBridge` 原生视图/GPU/浏览器引擎 |
| **支持的开发语言** | Rust、Go / TinyGo、C / C++、Zig、AssemblyScript | Rust（`cdylib`）、Go（`-buildmode=c-shared`）、C / C++、Zig |
| **npm 发包形态** | **单个跨全平台通用 npm 包**（内含 `.wasm` + `.mjs` 胶水 + `.d.ts` 类型） | 对齐 `esbuild` / `sharp`：主包放 TS 类型与包装，通过 **`optionalDependencies`** 按平台自动拉取预编译二进制（如 `@scope/pkg-darwin-arm64`、`@scope/pkg-win32-x64`） |
| **iOS App Store 合规性** | **100% 合规**：`kuaw eject ios` 在构建期调用 `wamrc` 将 `.wasm` 预编译为签名的 AOT 原生代码编入二进制，运行时零 JIT | **100% 合规**：插件提供 `.xcframework` / 静态库切片（由 `kuaw eject ios` 自动链入 Xcode 工程签名） |
| **桌面分发形态** | 直接打入单文件 Overlay，保持 100% 单文件 | `kuaw release` 自动拷入 `.app/Contents/PlugIns/`（统一签名）或 `plugins/`；单文件 `kuaw pack` 支持封入 Overlay 并在首次启动按 SHA-256 解压至 `<dataDir>/plugins/<sha256>/` 加载 |

### 2.2 微内核与 CLI 改造契约

1. **`native/core/ext.c` 动态插件加载器（约 `+80` 行纯 C）**：
   - 新增 `kuaw_ext_load_dylib(const char *path_utf8, char *err, size_t err_cap)`：POSIX 端调用 `dlopen(path, RTLD_NOW | RTLD_LOCAL)`，Windows 端转换宽字符调用 `LoadLibraryExW(wpath, NULL, LOAD_WITH_ALTERED_SEARCH_PATH)`；
   - 查找标准导出符号 `const KuawExtensionV1 *kuaw_ext_entry(void)`（Rust 使用 `#[unsafe(no_mangle)] pub extern "C" fn kuaw_ext_entry()`，Go 使用 `//export kuaw_ext_entry`），校验 `ext->abi_version == KUAW_EXT_ABI_V1` 后注册进 `g_exts` 工作池；
   - `kuaw_ext_shutdown()` 先排空并 join 后台工作线程，按 LIFO 逆序执行全部插件的 `on_cleanup` 后，再安全关闭动态库句柄。
2. **`package.json` 插件自动发现协议（`@kuaw/cli`）**：
   - 第三方或官方扩展包在自身 `package.json` 中声明 `"kuawPlugin"` 元数据，应用侧只需执行 `pnpm add <包名>`，无需手改原生构建脚本：

```json
{
  "name": "@kuaw-ext/canvas",
  "version": "0.8.0",
  "type": "module",
  "kuawPlugin": {
    "name": "canvas",
    "abi": 1,
    "entry": "kuaw_ext_entry",
    "platforms": {
      "darwin-arm64": "@kuaw-ext/canvas-darwin-arm64",
      "darwin-x64": "@kuaw-ext/canvas-darwin-x64",
      "win32-x64": "@kuaw-ext/canvas-win32-x64",
      "linux-x64": "@kuaw-ext/canvas-linux-x64-gnu",
      "linux-arm64": "@kuaw-ext/canvas-linux-arm64-gnu"
    }
  }
}
```

3. **多语言插件脚手架（`kuaw plugin-init`）**：
   - 新增 `kuaw plugin-init <dir> --lang rust | go | cpp | zig | wasm`，一键生成对应语言的 `kuaw_ext.h` 绑定骨架、零拷贝 `ArrayBuffer` 收发示例、Pure ESM + `.d.ts` 前端调用层，以及自动矩阵编译并发布五端 npm 包的 GitHub Actions 工作流。

## 3. 重场景模块化选型裁决与工程防坑指南

针对传统上“不适合轻量自绘框架”的三大类重场景（重度算力与 Node 生态、复杂可视化画布/3D/代码编辑器、100% 浏览器级 Web 页面），结合截至 2026 年 12 月的各上游项目实证，选型与避坑边界如下：

### 3.1 可插拔 JS 与高性能计算运行时（解耦 `native/js/js.c`）

`kuaw` 微内核与 JS 线程仅通过 `host_submit(buf, len)`（下行二进制帧）和 `js_event(...)`（上行事件）通信。将 `native/js/js.c` 中的文件系统、自更新与扩展队列抽离为引擎无关的 `native/js/js_host.c`，定义极简纯 C 驱动表 `KuawJsDriver`，即可按场景组合运行时：

| 运行时方案 | 定位与启用方式 | 体积代价 | 关键收益与必防陷阱 |
| --- | --- | --- | --- |
| **`QuickJS-NG v0.19+` + `WAMR 2.4+`** | **全平台默认组合**（内置于 Standard 基底） | QuickJS `~632 KB` + WAMR 纯 C99 核 **`~60～150 KB`**（`Apache-2.0 WITH LLVM-exception`） | Vue 界面响应式继续跑在超低内存的 QuickJS 上；重 CPU 算法通过通道 A 交由 WAMR 运行 `.wasm`（桌面 JIT/AOT，iOS 编译期 `wamrc` AOT），以不到 `200 KB` 增量在五端拿到接近原生 C/Rust 的吞吐 |
| **Apple `JavaScriptCore`** | **macOS 零成本 JIT 加速档**（`--js jsc`） | **macOS / iOS `+0 KB`**（系统自带 `JavaScriptCore.framework` 纯 C API） | macOS 直接开启四层 FTL JIT（吞吐追平 V8，且支持 `JSObjectMakeArrayBufferWithBytesNoCopy` 零拷贝）；**注意**：iOS 受 App Store 条款 2.5.2（W^X）限制，进程内仅运行 LLInt 解释器；Linux GTK 版 JSC 重达 `~31 MB` + ICU 且含 `LGPL-2.1` 组件，不作跨端默认捆绑 |
| **`@kuaw-ext/js-node`（`libnode`）** | **桌面完整 Node.js 生态档**（Sidecar 动态库） | **`~42～61 MB`**（`MIT / BSD-3`） | 基于二进制稳定的纯 C **Node-API（N-API）** 驱动，无需啃 V8 庞大的 GN 编译链，即可让桌面工具直接运行现成 Node 原生工具链、LSP 服务器或重度动态 JS（不支持 iOS） |
| **不选：`MicroQuickJS` / `Ladybird LibJS` / `Hermes V1` 默认化** | 已排除默认替换 | `mquickjs` `~100 KB`；`Hermes V1` `~2.0 MB`（无 `Intl`） | `mquickjs` 仅支持单片机受限 ES5 子集，无提速且跑不了现代 Vue 3；`Ladybird LibJS` 在 2026 年已将前端与运行时迁入 Rust 并与单仓强耦合，无 Windows/移动端 JIT；`Static Hermes` 对无类型动态 Vue 代码提速不如真 JIT，且不支持 WebAssembly、完整 `Intl` 需另加 `8.5～20 MB` ICU4X |

### 3.2 `10 MB` 内吃下 80% 重交互：画布、图表、3D、编辑器与富文档包

绝大多数原本以为“必须上 200 MB Electron”的需求，其实不需要浏览器 HTML/CSS DOM 树，只需在 `K_SURFACE` 或 `KuawExtUiBridge` 上挂载轻量 C/C++ 模块：

| 官方扩展包 | 底层开源引擎与许可证 | 体积增量 | 解锁的重场景与接入防坑契约 |
| --- | --- | --- | --- |
| **`@kuaw-ext/canvas`** | [**`ThorVG` v1.1+**](https://github.com/thorvg/thorvg)（`MIT`，`-Dbindings=capi` 纯 C 接口） | **`~155 KB`** | **运行 Apache ECharts、Chart.js 与 Lottie 动画**。在 JS 层提供轻量 `OffscreenCanvas` / `getContext('2d')` 垫片并将 `KSurfaceOps` 指针事件透传即可无浏览器直跑主流图表库。**防坑**：编译时传 `-Dextra=` 关掉默认开启的 OpenMP，避免移动端额外线程池开销 |
| **`@kuaw-ext/gpu`** | [**`sokol_gfx.h`**](https://github.com/floooh/sokol)（`Zlib`，单头文件 C11） | **`~95 KB`** | **自定义 2D/3D 着色器与 4K 高刷可视化画布**。通过 `KuawExtUiBridge` 绑定宿主的 Metal / D3D11 / GLES3 上下文。**防坑**：Linux Wayland 桌面必须定义 `SOKOL_FORCE_EGL`（默认 GLX 在纯 Wayland 下不可用） |
| **`@kuaw-ext/webgpu`** | [**`wgpu-native` v29+**](https://github.com/gfx-rs/wgpu-native)（`MIT / Apache-2.0`）或 [**Google `Dawn`**](https://github.com/google/dawn)（`BSD`） | **`~5～8 MB`**（Dawn Linux 约 `15 MB`） | **原样运行 Three.js（`three/webgpu`）与 PixiJS v8**。统一基于标准 `webgpu.h` C ABI 暴露 `navigator.gpu`（全五端含 Linux ARM64 优先用 `wgpu-native`）。**防坑**：同一进程严禁链接两份 Dawn/wgpu 副本；macOS/iOS Metal 半透明层在 wgpu v31+ 必须使用 `PreMultiplied` Alpha 模式 |
| **`@kuaw-ext/editor`** | PieceTable / Rope + [**`tree-sitter` v0.27+**](https://github.com/tree-sitter/tree-sitter)（`MIT`，纯 C11）+ 系统排版引擎 | 核心 **`~145 KB`** | **替代 Monaco 的百兆大文件 120Hz 原生代码编辑器**。直接运行在已支持拼音行内 `preedit` 与候选窗光标 `caret` 的 `K_SURFACE` 上。**防坑**：`tree-sitter` 各语言生成的 C 状态表互不共享，100+ 门语言全编入主程序会暴涨至 **`~137 MB`**，语言语法包必须拆分为按需安装的独立小包（如 `@kuaw-ext/lang-ts`） |
| **`@kuaw-ext/markdown`** & **`@kuaw-ext/htmlview`** | [**`md4c` v0.5.3**](https://github.com/mity/md4c)（`MIT`）+ [**`litehtml` v0.10**](https://github.com/litehtml/litehtml)（`BSD-3`） | `md4c` **`~50 KB`**；`litehtml` **`~400 KB`** | **高速 Markdown（可选配 `MicroTeX` 公式转 SVG）与静态富 HTML 邮件/帮助文档渲染**。`litehtml` 零外部依赖且不含渲染器，正好直接回调 `kuaw` 的 `KPaintOps` 画笔。**防坑**：不得使用 `litehtml` 示例加载器里关闭 TLS 证书校验的代码，网络统一走 `kuaw` 系统原生 `fetch` |

### 3.3 浏览器级 Web 引擎逃生舱（复用 `WvBackendOps` 多后端虚表）

当业务确需内嵌完整第三方现代网页应用（如在线协同 Office、复杂流程图 SaaS、WebRTC 视频会议），且要求跨桌面系统拥有完全一致的浏览器内核时，直接在现有 `native/ext/webview/` 的 `WvBackendOps` 虚表下扩充可选 Sidecar 后端，上层 `<WebView>` 组件代码零改动：

1. **默认档（`+0 MB`，五端系统内置 WebView）**：继续使用已落地的 `WKWebView` / `WebView2` / `WebKitGTK 6.0` / `android.webkit.WebView`。**硬红线**：苹果 App Store 审核条款 **2.5.6** 在欧盟以外地区强制要求所有网页浏览必须使用系统 WebKit，因此 **iOS 端永远固定走系统 `WKWebView`**。
2. **桌面 100% Electron 兼容档（`@kuaw-ext/webview-cef`，生产可用 Sidecar）**：
   - 基于 Chromium Embedded Framework 成熟的纯 C 接口 **`cef_capi.h`** 实现 `webview_cef.h`，仅在用户显式 `pnpm add @kuaw-ext/webview-cef` 时拉取预编译 `libcef`（下载 `105～320 MB`；实测 macOS arm64 的 `.app` 共 `333 MB`，Linux arm64 的 `.deb` `180 MB`，仅支持 macOS / Windows / Linux 桌面三端）。
   - **合规与工程注意**：macOS 需由 `kuaw release` 自动组装签名多进程 Helper `.app` 子包；官方预编译 CEF 默认关闭 `proprietary_codecs`（不含专利受限的 H.264/AAC 解码器），开启需自行编译 Chromium 并履行 MPEG LA / Via LA 专利许可。
3. **新一代中等体积独立内核储备档（`@kuaw-ext/webview-servo`，实验性 Sidecar）**：
   - 跟踪 Linux Foundation Europe 旗下的 [**`Servo` `0.9.0+`**](https://github.com/servo/servo)（`MPL-2.0` 文件级弱传染，兼容 `kuaw` 的 MIT 商业闭源分发；`2026-12` 发布的 `0.9.0` 已新增嵌入端帧绘制控制 C API，支持 macOS / Windows / Linux / Android）。由独立仓库预编译出 `libservo` 动态库供 `kuaw` 运行时 `dlopen` 合成纹理，**绝不把 Cargo、`./mach` 与 SpiderMonkey 编译链引入 `kuaw` 主仓**。
4. **明确排除的两个选项**：
   - **现阶段不选 `Ladybird`**：`2026-11` 刚发布首个桌面 Alpha，已于 `2026-02` 起大面积迁入 Rust，强耦合 12 个独立进程与 Qt 6.10+ / Clang 22 / vcpkg Skia，**无嵌入第三方宿主窗口的 C/C++ 库 ABI**，且不支持移动端、Windows 原生仍处实验态。
   - **严禁引入 `Ultralight`**：核心闭源商用许可（年收入超 `$100K` 强制收费，且**免费版直接禁用 JIT 与 WebAssembly**，基底停留在旧版 Safari 16.4 分支，缺失音视频与无障碍支持），与 `kuaw` 的 MIT 开源定位直接冲突。

## 4. 五阶段按序实施计划与验收门禁

遵循「先通公网前端体验 → 再开多语言 npm 插件通道 → 再铺算力与重组件包 → 最后接重型浏览器 Sidecar」的节奏分步推进：

| 阶段 | 目标版本 | 核心交付内容与涉及路径 | 体积影响 | 完成验收门禁（Done Gate） |
| --- | --- | --- | --- | --- |
| **阶段 1：公网 npm 首发与双档预编译基底** | **`v0.8.0`** | 1. 合入三端 CI 门禁并将 `@kuaw/*`、`create-kuaw` 发布至公网 npm；2. 改造 `packages/cli/src/packer.ts` 与 CI 发布流水线，提供 **Standard 默认全能基底**（内置常用扩展与动态加载器）与 **`--slim` 极简基底** | Standard 应用 `~3 MB`；`--slim` 保持 `< 1.2 / 1.5 MB` | 无任何 C/Zig/Rust 编译器的干净机器跑通 `npm create kuaw@latest` → 使用 `sqlite` + `<WebView>` → `< 0.5 秒` `kuaw pack` 与 `kuaw release` 启动全绿 |
| **阶段 2：多语言 `npm` 动态插件体系** | **`v0.8.x`** | 1. `native/core/ext.c` 新增 `dlopen` / `LoadLibraryW` 动态扩展加载与 LIFO 卸载；2. `@kuaw/cli` 支持 `node_modules` `"kuawPlugin"` 自动发现、安装包打包签名与单文件 Overlay SHA-256 缓存加载；3. 交付 `kuaw plugin-init --lang rust\|go\|cpp\|zig` | 微内核增量 `< 4 KB` | 用 Rust 与 Go 各编一个真实插件发为本地 `.tgz` npm 包；无 Rust/Go 环境的净室前端项目 `pnpm add` 后，`kuaw dev`、`kuaw pack`、`kuaw release` 三态零拷贝收发 `ArrayBuffer` 与 ASan 全绿 |
| **阶段 3：JS 引擎解耦与 `WAMR` 原生算力层** | **`v0.9.0`** | 1. `native/js/js.c` 拆分为 `js_host.c` + `KuawJsDriver` 纯 C 接口；2. Standard 基底集成纯 C99 `WAMR`（桌面 JIT/AOT + `kuaw eject ios` 自动 `wamrc` AOT）；3. 落地 macOS `--js jsc`（`+0 KB` 系统 JIT）与可选桌面 `@kuaw-ext/js-node` | Standard 基底约 `+150 KB`；macOS `--js jsc` 反而缩减 `~500 KB` | 同一套重计算基准（如 50 MB 日志解析/加密）在 WAMR AOT/JIT 与 macOS JSC 下达到原生级耗时（较纯 QuickJS 提速 `20x+`），iOS 产物 0 动态代码生成符号 |
| **阶段 4：官方画布、3D、编辑器与富文档包** | **`v0.9.x`** | 基于通道 B 依次发布 `@kuaw-ext/canvas`（`ThorVG` + Canvas2D 垫片）、`@kuaw-ext/markdown`（`md4c`）、`@kuaw-ext/htmlview`（`litehtml`）、`@kuaw-ext/editor`（`tree-sitter` + 按需语法包）与 `@kuaw-ext/webgpu`（`sokol_gfx` / `wgpu-native`） | 按需安装，全套叠加仍 `< 10 MB` | 无浏览器环境下实测跑通 Apache ECharts 交互图表、Three.js WebGPU 3D 场景与 50 MB 源码文件 120Hz 增量高亮编辑（含中文拼音行内预编辑 0 吞字） |
| **阶段 5：独立浏览器内核 Sidecar 逃生舱** | **`v1.0+`** | 在独立插件仓库基于 `WvBackendOps` 发布桌面 `@kuaw-ext/webview-cef`（`cef_capi.h`），并跟踪孵化 `@kuaw-ext/webview-servo`（`Servo 0.9+` C API） | 主仓 `+0 B`（仅安装 Sidecar 的项目按需引入） | 同一份 `<WebView>` 业务代码在 macOS / Windows / Ubuntu 上切换 CEF 后端后 100% 跑通 Monaco Editor 与复杂现代 Web 应用，双向 `postMessage` 与模态裁剪一致 |

### 4.1 阶段 1～5 合流收口与阶段 5 真核进展（2026-12-31，全仓统一 `v0.8.0`）

阶段 1～5 代码、10 个五端双档预编译空壳与 61 包 `kuaw npm-pack --exts`（7 核心包 + 45 个五端二进制子包 + 9 个 `@kuaw-ext/*` 纯 ESM 主包）已在 `v0.8.0` 全部合流并通过 macOS / Windows 2025 / Linux GTK4（X11 + Wayland）三平台 CI 验证；配齐 `NPM_TOKEN` 并推送 `v0.8.0` 标签即可上线公网 npm。

用法见 [`@kuaw-ext/webview-cef`](../packages/ext-webview-cef/README.md) 和 [`@kuaw-ext/webview-servo`](../packages/ext-webview-servo/README.md)，改代码时的约定见 [`architecture.md` 第 16 节](./architecture.md)。

| | CEF | Servo |
| --- | --- | --- |
| 代码、三端交叉编译、打包 | 完成 | 完成 |
| 模拟内核门禁 `tests/m32.mjs`（34 项，含 ASan + UBSan） | 通过 | 通过 |
| 真内核：macOS arm64 | 通过，11 项（`tests/verify-real-cef.mjs`） | **没验过** |
| 真内核：Linux arm64 | 通过（容器里验的）：`.deb` 装得上、普通用户能启动；完整业务页面另打单文件跑通。放宽容器权限后沙盒能开 | **没验过** |
| 真内核：Windows x64 | **没验过**。验收包用 `tests/windows-cef/build.mjs` 打，步骤在同目录的 `STEPS.md` | **没验过** |
| 真内核：macOS x64、Linux x64 | **没验过**，只验了能编译、包里文件齐全 | **没验过** |

真 CEF 156 在 macOS（M1 Pro）上的实测：Monaco 打开 2 万行 TypeScript，从启动到能编辑 1.0～2.3 秒，滚动 57～60 帧/秒；来回各 3000 条消息 91～158 毫秒，不丢不乱。共 6 个进程，内存加起来约 1.2～1.3 GB（进程间共享的部分重复算了，实际要少）。

体积：精简空壳三端 `+0 B`；标准空壳里的胶水代码 3541 字节（上限 4096）。

还差的，按要紧程度排：

1. **Windows 上没有网页沙盒**。CEF 要求主程序由它自带的 `bootstrap.exe` 启动才行，和现在的单文件主程序冲突；后续按分发形态分层处理：`kuaw pack` 单文件保持免安装便携模式（无 Chromium 沙盒），`kuaw release --target windows` 安装目录模式按需输出 `bootstrap.exe` 启动壳开启沙盒。
2. **Servo 要等上游**。0.9.0 的 C 接口没有执行 JS、键盘鼠标、标题这些，2026-12 才进主干；上游也不发布编好的 C 动态库，所以没有真内核可验。插件已经按主干的接口接好，缺哪些会如实报告。
3. **官方 CEF 没法和 ASan 一起跑**。它自带内存分配器，一加载就断言退出。内存错误靠模拟内核来查。
4. CEF 的原生子窗口模式（`KUAW_CEF_WINDOWED=1`）没有 Linux 版。
