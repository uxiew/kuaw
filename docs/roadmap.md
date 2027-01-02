# `kuaw` Vue 接入路线辨析、社区轮子复用与全周期演进路线图（M0–M32 · 当前 `v0.8.0` Beta）

核对日期：2026-12-31
配套文档：[`guide.md`](./guide.md)（开发者手册与全量 API 参考）、[`architecture.md`](./architecture.md)（微内核 v1 架构规范）、[`modular-roadmap.md`](./modular-roadmap.md)（`v0.8` → `v1.0+` 模块化扩展与多语言 npm 插件规划）、[`production-plan.md`](./production-plan.md)（前期走向主力生产规划）、[`m9-report.md`](./m9-report.md)（M9 验收报告）、[`m1-report.md`](./m1-report.md)（M1 双端实测报告）

## 1. 核心路线辨析：`createRenderer`（V-A）与非 DOM `Vapor IR`（V-B）

在非 DOM 原生宿主上接入 Vue 3，存在两条核心技术路径：
- **路径 V-A**：基于官方 `@vue/compiler-sfc`（`hoistStatic: false`）与 `@vue/runtime-core` `createRenderer`，在影子树层收集同帧变更为单次二进制帧下发给 C 微内核。
- **路径 V-B**：绕过 `@vue/compiler-vapor` 绑死浏览器 DOM 的默认 `generate()`，截取前半段 `Vapor IR`（或借助预编译 `ubugeeei/vize`）直接生成 `kuaw` 的 `OP_DEFBP / OP_INST` 静态蓝图与 `@vue/reactivity` 响应式副作用。

结合社区在 2026 年下半年的实证数据（[`snice/ufjs`](https://github.com/snice/ufjs/blob/main/docs/vue3.md) 与 [`ppmpreetham/BUI`](https://github.com/ppmpreetham/BUI/blob/main/docs/javascript.md)）及 `kuaw` 本机 M0-A 同台实测，两条路线的真实边界如下：

### 1.1 两条 Vue 非 DOM 接入路径对比

| 对比维度 | 路径 V-A：官方 `@vue/runtime-core` `createRenderer`（`hoistStatic: false`） | 路径 V-B：非 DOM `Vapor IR` 编译期直出 `kuaw` 蓝图 |
| --- | --- | --- |
| **实现原理** | 100% 复用官方 `@vue/compiler-sfc` 编译出带 `PatchFlags` 的渲染函数，由精简 `createRenderer` 适配器打包同帧节点变更 | 复用 `@vue/compiler-vapor` 的 `parse + transform` 提取 IR，自研非 DOM 代码生成器输出静态蓝图与 `@vue/reactivity` `effect` |
| **自研与维护成本** | **极低（约 300 行 TS）**，零自定义编译器维护负担，且天然免费获得 `.tsx` 同实例支持 | **中高（约 1,500～2,500 行）**：需自行维护 `If/For/Slot/Component` 代码生成与组件实例模拟，并紧盯上游 IR 变动 |
| **运行时 JS 体积** | 生产态摇树后 Vue 核心仅约 **`54.8 KB`**（含完整组件、插槽、`KeepAlive`、`Suspense`、指令运行时） | 仅 `@vue/reactivity` + 薄蓝图运行时，压缩后约 `15～20 KB` |
| **首屏大批量创建（QuickJS 解释器）** | **快**：对象结构扁平，4,050 节点挂载约 `18.0 ms` | **注意闭包陷阱**：若每项创建独立 `effectScope` 与块闭包，4,050 节点 `v-for` 挂载反而达 `46.5 ms`；必须配合静态蓝图或虚拟表才能发挥优势 |
| **局部高频刷新（QuickJS 解释器）** | 拆分子组件隔离后（`shouldUpdateComponent` 短路）单格更新仅 **`25～27 µs`** | 信号直击 `nodeId`，改 1 格接近 **`0.0～0.1 ms`**，改 200 格约 **`1.9 ms`** |
| **生态与 DX 兼容性** | **100% 完整生态**：`<script setup>`、`.tsx` 函数组件、插槽、`<KeepAlive>`、`provide/inject`、Pinia、VueUse、`vue-tsc`、HMR 全通 | **子集兼容**：`getCurrentInstance()`、复杂作用域插槽、`.tsx` 混写与第三方生态库受限 |

### 1.2 `kuaw` 的定型裁决：V-A 统一组件生态 + C 微内核 `<VirtualTable>` 兜底

如果像写传统 Web 页面那样用 `v-for` 平铺渲染上万行数据，任何 JS 侧渲染层在无 JIT 的 `QuickJS-NG` 下都会产生不必要的内存和遍历开销。`kuaw` 经 M0-A 实测裁决采用**「官方 `createRenderer`（V-A）+ C 层原生虚拟表格」**组合：

1. **常规界面与复杂交互走 V-A**：获得 100% Vue 3 官方生态兼容、零额外成本的 `.vue` + `.tsx` 同树混写、`vue-tsc` 强类型校验、`< 60 ms` 状态保持 HMR，且包含 M1–M3 全量桌面能力后的单文件依然控制在 macOS `0.97 MB` / Windows `1.22 MB`。
2. **百行以上高密数据一律走 C 微内核 `<VirtualList>` / `<VirtualTable>`**：滚动换绑由 C 主线程在微秒级同步完成，2 万+ 行 50 条/秒持续灌流叠加重负载快速滚动 **0 白屏**，哪怕 JS 线程停在 VS Code 断点上也不会卡住窗口滚动与分栏拖拽。

## 2. 社区轮子查重与复用边界

### 2.1 同类跨端 / Vue 原生项目对比

| 项目 | 仓库 / 许可证 | 技术栈与体积参考 | 可借鉴设计 | 为什么不直接作为 `kuaw` 底座 |
| --- | --- | --- | --- | --- |
| **`Lupine.js Native`** | [`uuware/lupine.js`](https://dev.to/uuware/lupinejs-native-five-platforms-in-depth-l9j)（MIT） | `QuickJS-ng` + `Yoga` + ObjC++/Kotlin/Win32 Direct2D（桌面 `3.3～3.7 MB`） | 单 `HWND` Direct2D 自绘 + 聚焦时挂载单个系统原生输入控件的混合思路 | 上层锁死自研 TSX 框架（不支持 Vue）；JS 同步跑在 UI 主线程无外置 Node 调试管道；不支持 Linux 桌面 |
| **`ufjs`** | [`snice/ufjs`](https://github.com/snice/ufjs)（MIT） | `QuickJS-ng` / `PrimJS` + Vue 3 `createRenderer` + 二进制批次指令 | `hoistStatic: false`、Volar 原生标签类型声明、Pinia 兼容与批次帧编码实践 | 底层绑死完整 Flutter 引擎，失去 `1 MB` 级单文件微内核优势 |
| **`BUI`** | [`ppmpreetham/BUI`](https://github.com/ppmpreetham/BUI) | Blender C 控件引擎 + `QuickJS`（`6.3 MB`）+ Vue 3.5 `createRenderer` | 字符串池去重协议与组件级更新隔离基准 | 像素全自绘控件（无系统原生输入法控件），桌面桥接仍依赖 Rust `napi-rs` |
| **`Vue Lynx`** | [`lynx-community/vue-lynx`](https://github.com/huxpro/vue-lynx)（Apache-2.0） | 字节 Lynx 双线程引擎 Vue 3 适配层 | 双线程解耦与模板下沉思路 | 强耦合重型 GN/Ninja 构建链与双虚拟机，体积与工程复杂度远超轻量桌面工具定位 |
| **`Vize`** | [`ubugeeei/vize`](https://github.com/ubugeeei/vize)（MIT） | 高性能 Vue SFC 编译与分析工具链 | 后续若探索单组件编译期静态模板下沉，可作为预编译外部 CLI 参考 | 仅负责构建期编译，不含原生渲染宿主 |

### 2.2 C/C++ 基础库复用与系统原生 API 选型裁决（零 Cargo 膨胀）

复杂跨平台算法子系统复用社区成熟宽松许可证 C/C++ 库；操作系统自带的图形绘制与系统对话框则直接走系统原生 API，拒绝重叠软件渲染层撑破 `1.2 MB` 体积红线：

1. **[`facebook/yoga`](https://github.com/facebook/yoga)（MIT，已集成，约 `+142 KB`）**：负责全部 Flexbox 布局、增量脏节点重排以及对接 `CoreText / DirectWrite` 的精确中日韩多行折行测量。
2. **[`quickjs-ng/quickjs`](https://github.com/quickjs-ng/quickjs)（MIT，纯 C11，已集成，约 `+632 KB`）**：单文件发布态内置 JS 引擎，原生支持 ES2023 Module，后续扩展 iOS 时免 JIT 合规。
3. **SVG 矢量渲染（M3 架构审校裁决：纯 C11 `svg.c` 三次贝塞尔编译器 + 系统 `CoreGraphics` / `Direct2D` 光栅化，仅 `+16 KB`）**：若在已链接 `CoreGraphics` 与 `Direct2D` 的宿主中再塞入 `ThorVG` 软件光栅化器（`+250～350 KB`）并分配 CPU 位图缓存，既浪费单文件体积预算，又失去高分屏矢量缩放精度。M3 直接在 `native/core/svg.c` 将 W3C SVG Path（含椭圆弧 `A/a` 与二次曲线 `Q/T`）及 `<svg viewBox>` 复合图元编译为归一化三次贝塞尔指令流，直驱 `CGPath` 与 `ID2D1PathGeometry` 抗锯齿绘制，天然支持 `currentColor` 零重编译主题热切。
4. **原生文件框、剪贴板与上下文菜单（M3 架构审校裁决：主线程 `OP_CMD / EV_REPLY` 直调 `NSOpenPanel` / COM `IFileDialog` 与 `NSMenu` / `TrackPopupMenuEx`）**：`kuaw` 同时支持内置 QuickJS 工作线程与外置 `node --inspect` 子进程，若在 JS 线程直接同步调 `nfd` 不仅在 macOS 非主线程必崩，在 `kuaw dev` 多进程下更无法挂载到宿主窗口。通过帧协议 `OP_CMD / EV_REPLY` 统一路由至 UI 主线程调用系统原生控件，零第三方库依赖、开发态与生产态 100% 同构（未来 M5 接入 Linux 时仅在 `platform/linux` 按需对接 `xdg-desktop-portal`）。
5. **跨平台读屏无障碍树（M4 架构审校裁决：C11 统一 `core_ax_collect` 投影引擎 + macOS `NSAccessibility` / Windows `WM_GETOBJECT` 惰性 COM `IAccessible` → 系统 `UIAutomationCore` / iOS `UIAccessibility` / Android `AccessibilityNodeProvider` 桥接，仅 `+13 KB`）**：实测静态链接 Rust `accesskit-c` 会为每个平台增加约 `+640 KB` 体积，直接导致 macOS（`1.61 MB > 1.2 MB`）与 Windows（`1.86 MB > 1.5 MB`）双双突破单文件体积红线。M4–M5 在 `core.c` 统一实现语义角色推导、`<View @click>` 子文本按钮合成、密码圆点脱敏与 `aria-hidden` 子树裁剪，同时直驱桌面与移动四端系统原生读屏框架，未开启读屏器时零内存分配。
6. **Linux 零 sysroot 交叉编译与 Android 单缓冲 JNI（M5 架构审校裁决：`gtk4_abi.h` 运行时 `dlopen` + Android 单 `DirectByteBuffer` 帧绘制流 + `16 KB` 页对齐）**：Linux 端通过类型化 C11 函数表动态加载系统 `libgtk-4.so.1 / libpangocairo-1.0.so.0 / libcairo.so.2`，使 macOS/Windows 开发机无需挂载庞大 Linux sysroot 即可用 `zig 0.17` 秒级交叉编译出仅依赖 `glibc 2.28` 的 `< 1.15 MB` `x64/arm64` 单文件 ELF64；Android 端拒绝逐节点跨 JNI 调 Java 绘制，改为 C 微内核每帧 1 次 `nativeStep` 将全部绘制命令写入 `DirectByteBuffer` 并配合 512 槽位 C 文字测量缓存与 `-Wl,-z,max-page-size=16384`（兼容 Android 15–17 16KB 页设备）。

## 3. 工程落地路线图（M0 → M5）

| 里程碑 | 状态 | 核心交付物 | 量化过关门禁（Acceptance Gate） |
| --- | --- | --- | --- |
| **M0-A：Vue 双路径与 Yoga 底座验证** | ✅ 已完成 | 换装 `Yoga` 布局引擎，同台跑通 `V-A (createRenderer)` 与 `V-B (Vapor IR)` `.vue` 组件 | 实测对比包体、首屏挂载、高频刷新与生态兼容，敲定 V-A + C 虚拟表架构；仓内构建垃圾 `0 MB` |
| **M0-B：Windows 交叉编译与最小闭环** | ✅ 已完成 | `win.cpp`（单顶层 `HWND` + `Direct2D/DirectWrite` + 共享 `MSFTEDIT_CLASS` RichEdit）+ `zig c++` 交叉编译 | Win11 150% DPI 真机验证中文折行、微软拼音组词 `seq/ack` 零吞字、单文件 `.exe` `< 1.5 MB` |
| **M1：正式建仓、微内核 v1 与 DX 闭环** | ✅ 已完成（见 [`m1-report.md`](./m1-report.md)） | 建立正式 `native/` + `packages/{runtime,vue,cli}` + `examples/inspector` + `tests/`；支持 `.vue` + `.tsx` 混写、HMR 与 CDP 断点 | macOS `284/284` 门禁全绿（`0.92 MB`），Win11 真机 `25/25` 自检全绿（`1.17 MB`）；40 万帧 ASan+UBSan Fuzz 0 崩 0 漏；双端 HMR `< 60 ms` |
| **M2：丰富桌面交互原语与样式增强** | ✅ 已完成 | `<Split>` C 主线程可拖拽分栏、`<ScrollView>` 双 Yoga 根滚动容器、统一可拖拽滚动条、`<Input>` 占位符/多行/密码三态、零 IPC `hoverClass` 悬停与 `@contextmenu` / `@row-context` 右键事件、统一工作台主题色板 | `81/81` 单测（含 `100%/125%/150%` 缩放整像素对齐）、`11/11` `vue-tsc` 类型反查、40 万帧 17 指令 Fuzz 0 崩 0 漏；单文件体积 macOS `0.94 MB` / Windows `1.19 MB` |
| **M3：系统桌面能力与完整抓包台应用** | ✅ 已完成 | C11 SVG 编译器与矢量 `<Svg>`/`<Icon>`、`OP_CMD / EV_REPLY` 跨平台剪贴板、原生弹出菜单（`NSMenu` / `TrackPopupMenuEx`）、原生文件打开/保存框（`NSOpenPanel` / `IFileDialog`）与 UTF-8 文件读写；完整升级 `examples/inspector` 实时抓包工作台 | 50 条/秒实时灌流突破 **20,000+ 条**并叠加重负载快甩平均 `0.56 ms`/步、**0 白屏**，独占内存稳态 `27.8～34.3 MB`（`< 65 MB`）；`92/92` 单测、`13/13` 类型反查、40 万帧 19 指令 Fuzz 0 崩 0 漏；单文件体积 macOS `0.97 MB` / Windows `1.22 MB` |
| **M4：无障碍树、无头测试器与秒级封包** | ✅ 已完成 | `OP_ARIA` 与 C11 统一无障碍树引擎（macOS `NSAccessibility` + Windows `WM_GETOBJECT` COM `IAccessible`/UIA 对齐）、零 GUI 依赖纯 C 无头测试宿主（`kuaw-headless`）、纯 JS 零编译器秒级单文件封包器（`kuaw pack`，含纯 JS Mach-O `__LINKEDIT` SHA-256 重签与 PE Overlay 注入） | `103/103` 单测、`14/14` 类型反查、40 万帧 20 指令 Fuzz 0 崩 0 漏；`kuaw-headless` 首帧冷启动中位 `7.8 ms`、跑通 25 项特性 + 工作台 + `--child` 管道且 `stderr` 0 警告；无编译器沙箱内 `kuaw pack` 打包 macOS `0.27 s`（`0.97 MB`，通过 `codesign --strict`）、Windows `0.25 s`（`1.23 MB`） |
| **M5：Linux 桌面与 iOS / Android 扩展及 v1.0 模块化收官** | ✅ 已完成 | 正交解耦微内核 `native/core/{core,input,a11y,field,svg,http,pack}.c`、分层运行时 `prelude/*` 与分层组件 `packages/vue/src/{primitives,icons,split,virtual}.ts`、120Hz 帧率无关触屏惯性、灵动岛安全区、`useViewport()`、`S_TEXT_ALIGN` 左/中/右对齐、`setWindowTitle`、`useHotkey()` 全键盘引擎、Linux/iOS/Android 三端宿主、嵌入式异步 `fetch` 与 Web 标准/本地目录持久化、`kuaw init` 与五平台 `kuaw-stub-*` 流水线 | 单文件体积 macOS `1.00 MB` / Linux `arm64` `1.09 MB` & `x64` `1.14 MB`（均 `< 1.2 MB`）/ Win11 `1.26 MB`（`< 1.5 MB`），0 非系统库；无 JIT 移动端冷启动中位 **`27.8 ms`**（`< 200 ms`）、2 万行 120Hz 惯性飞滚平均 **`0.004 ms`/帧** 且 **0 白屏**；14 步 **218 项**全绿（含 9 项洁癖与全路径 ASCII 门禁） |

## 4. 下一阶段演进规划：v1.1 → v2.0（M6 → M9）

> **这里的 v1.0～v2.2 不是发布版本**，是早期内部里程碑的编号，留着只为对得上当时的报告。`kuaw` 现在是 `0.8.0`，处在 0.x 开发期，接口还会改，没有发布过 1.0。

在 v1.0（M0–M5）完成五端渲染内核、响应式视口与基础开发闭环后，后续迭代必须严守**三条架构铁律**：
1. **死守微内核体积与纯粹性红线**：主单文件体积始终控制在 macOS / Linux `< 1.2 MB`、Windows `< 1.5 MB`，**绝不把重型垂直能力硬塞进必选 C 微内核**；
2. **能在纯 ESM + 现有 `K_SVG` / `K_VLIST` 原语之上构建的高阶组件，一律沉淀为可摇树的 `@kuaw/*` 上层包**；
3. **复杂高工作量底层子系统（本地 SQL/OLAP、加密存储、压缩归档等）一律通过标准 C 插件 ABI 复用成熟社区库**，绝不重复造轮子。

### 4.1 阶段里程碑总览（M6 → M9）

| 阶段 | 目标版本 | 核心主题与关键交付物 | 架构边界与量化验收门禁 |
| --- | --- | --- | --- |
| **M6：高密桌面组件族、顶层浮层、矢量图表与实时流网络** | **v1.1**（✅ 已完成） | 1. **顶层浮动层与锚定选择器**：`NF_FLOAT`、`CMD_RECT`（`measureNode`）与 `<Overlay>` / `<Popover>` / 泛型 `<Select>`，彻底逃逸 `<ScrollView>` / `<Split>` 裁剪区；2. **`<VirtualTable>` 专业表格全套能力**：内置同步表头、首尾冻结列（`pinned: 'left' \| 'right'` + `1px` 分隔线 + 0 行重传横向平移 `setColumnOffset`）、三态列排序、基于可变 `sid` 的 120Hz 零行重传拖拽调列宽，以及 `Click` / `Shift+Click` / `Mod+Click` 多行框选与 RFC 4180 CSV / TSV 一键剪贴板导出；3. **`@kuaw/charts` 轻量硬件矢量图表包**：内置 LTTB 保峰降采样的 `<Sparkline>` 与 `<BarChart>`，编译为 `K_SVG` 三次贝塞尔指令流（C 微内核 `0` 字节新增）；4. **实时流式 `fetch`（`ReadableStream<Uint8Array>` / `parseSse` / `parseNdjson`）与即时连接中止（`CMD_HTTP_STREAM` / `CMD_HTTP_ABORT`）**：响应头到达即兑现流，跨分片多字节 UTF-8 无损解码，`AbortController` / `for await` `break` 立即关闭底层原生套接字。 | 完整交付实测单文件 macOS `1.05 MB` / Linux `arm64` `1.13 MB` & `x64` `1.18 MB`（`< 1.2 MB`）/ Win11 `1.29 MB`（`< 1.5 MB`）；14 步 **235 项**断言 + 40 万帧 ASan+UBSan Fuzz 全绿。 |
| **M7：系统原生位图管线与桌面工作流深化** | **v1.2**（✅ 已完成） | 1. **零解码库膨胀的 `<Image>` 原语（`K_IMAGE = 8` / `OP_IMAGE = 21`）**：复用操作系统内置解码器（macOS/iOS `ImageIO`、Windows `WIC` COM 按需创建零新增 DLL、Linux `GdkPixbuf` `dlopen`、Android `KDL_IMAGE` 版本号门控 + `BitmapFactory` LRU 缓存），支持本地文件、`data:image/...;base64,...` 与内存 `Uint8Array` / `ArrayBuffer`、O(1) 头部尺寸嗅探驱动 Yoga 固有纵横比自适应与圆角裁剪；2. **`<Tooltip>` 悬停提示与 `<Dialog>` 模态焦点陷阱（`CMD_MODAL = 12`）**：LIFO 模态栈联动微内核锁定 `Tab`/`Shift+Tab` 焦点环、读屏无障碍树模态隔离（自动透出模态内打开的顶层 `<Select>` / `<Popover>` 浮层）与 `returnFocus` 焦点归还；3. **桌面系统托盘、全局唤醒热键与跨重启布局自动记忆（`CMD_TRAY` / `CMD_GLOBAL_KEY` / `CMD_WINDOW`）**：`useTray` 响应式状态栏菜单与 `closeToTray` 关闭隐藏拦截、`useGlobalHotkey` 64 槽系统级唤醒快捷键（macOS 按需 `dlopen` Carbon 免 TCC 弹窗 / Win32 `RegisterHotKey`）、`useWindowPersist` + `<Split persist-key>` 跨重启防离屏钳制与首帧零闪烁恢复（`fs.dataDir()/ui-state.json`）。 | 完整交付实测单文件 macOS `1.08 MB` / Linux `arm64` `1.06 MB` & `x64` `1.11 MB`（`< 1.2 MB`）/ Win11 `1.27 MB`（`< 1.5 MB`），`0` 新增外部动态库；14 步 **259 项**断言 + 40 万帧 21 指令/15 命令 Fuzz 全绿。 |
| **M8：原生 C 扩展插件 ABI 与社区引擎桥接** | **v1.3**（✅ 已完成） | 1. **稳定微内核扩展头文件 `native/include/kuaw_ext.h`（`kuaw_ext_v1`）**：提供宿主无关（零 QuickJS/GUI 耦合）的双线程后台 C Worker 任务调度（含 `KUAW_EXT_SERIAL` 插件级 FIFO 串行保序）、零拷贝 `ArrayBuffer` 双向传递（`ExtPin` 入参锁定 + `transfer:true` 原地转移 + `0 memcpy` 自定义终结器输出）、`emit_event`（`EV_EXT = 18`）与 LIFO 逆序 `on_cleanup` 契约；2. **官方可选社区库桥接插件（按需引入，不进默认基底）**：`ext-sqlite`（官方 SQLite 3.49.1 amalgamation，WAL 并发持久化、FTS5、JSON1、`batch` 预编译事务与 `KSQL` 零拷贝 BLOB 视图）与 `ext-keychain`（macOS/iOS `dlopen` `Security.framework` / Win32 `crypt32.dll` DPAPI / Linux `dlopen` `libsecret` + 256-bit CSPRNG & HMAC-SHA256 认证加密本地保险库 `KVLT` v1）；3. **`kuaw build --ext` & `kuaw dev --ext`（+ `package.json` `kuaw.extensions` 与自定义 `.c`/`.cpp` 插件）**：按需把 C/C++ 插件静态编入单文件（并在 `--child node` 开发态经 `CMD_EXT = 16` 同构路由），无插件项目依旧走零编译器 `kuaw pack`。 | 实测不带 `--ext` 时四端 `kuaw-stub-*` 严格 **`0` 字节增长**；`ext-sqlite` 后台扫描 **1,000,000 行**期间 UI 主线程 120Hz 虚拟表滚动帧耗时增量仅 **`0.0914 ms`（`< 0.2 ms`）**、**0 白屏**；三端 `--ext sqlite,keychain` 单文件 **0 非系统依赖**；15 步 **278 项**断言全绿。 |
| **M9：全平台分发流水线与编译期蓝图优化** | **v2.0**（✅ 已完成，见 [`m9-report.md`](./m9-report.md)） | 1. **`kuaw release` 发布打包器**：macOS `.app` / `.dmg`（含 Intel + Apple 芯片通用包，可接 Developer ID 与 `notarytool`）、Windows 带图标与版本信息的 `.exe` / `.zip`（可接 Authenticode）、Linux `.deb` / `.tar.gz`、iOS `.xcframework`、Android `.aar`。原计划的 `.AppImage` 改掉了：它依赖 `libfuse2`，Ubuntu 24.04 起默认不装，双击没反应；2. **独立 npm 包**：`@kuaw/{runtime,vue,charts,cli}` 与 `create-kuaw`，由 `kuaw npm-pack` 打包；3. **编译期静态子树下沉**：只做 `.vue` 模板，`.tsx` 不做（没有模板语法树，无法证明一段 JSX 是静态的）。 | 仓外独立项目在没有 C 编译器的机器上封包 **`0.23 秒`**（`< 3 秒`）；100 张卡片首帧指令减少 **`93.4%`**（`≥ 70%`）、挂载提速 **`2.1～3.6` 倍**，开关下沉的界面逐节点相同，`ASan + UBSan` 下 0 报错；通用 `.app` 在 `arm64` 和 `x86_64` 下都实际启动过；单文件 macOS `1.07 MB` / Linux `arm64` `1.07 MB` & `x64` `1.12 MB` / Win11 `1.27 MB`；全量 28 步 **629 项**断言全绿。 |

### 4.2 v2.0 之后

M0–M9 规划的内容已全部交付。还没有在真实环境里走通、需要外部条件的几件事：

1. **正式签名与公证**：代码路径都在，但需要 Apple Developer ID 证书和 Windows 代码签名证书才能实测。
2. **Windows 11 真机已复核发布包**：已在 Windows 11 25H2（Build 26200，150% DPI）真机核验 `100% / 125% / 150% / 200%` 四档 32 位图标精确选档与 `--self-test` `36/36` 全绿；带真实商业证书的 `signtool` 签名待接入证书后补测。
3. **公网标签**：远端留着 `v2.1.0`、`v2.1.1`、`v2.2.0` 三个早期内部标签，尚未往 npm 发过包。版本号已经改回 `0.x`，现在统一为 `0.8.0`（对应 10 个双档预编译空壳与 61 个 npm 发行包）；Linux 物理机、iOS 和 Android 真机没有都验过之前，不升 1.0。

## 5. 与跨端四大流派的边界对比及演进储备

### 5.1 谁来画界面：`kuaw` 和同类框架的区别

核对日期：2026-12-28。别家的说法和数字来自各自的官网、仓库，没有在同一台机器上复测，只能粗比。

“原生”这个词各家用法不一样，分清两件事就不会乱：**里面有没有浏览器**（下面只有“网页”那类有），**屏幕上的按钮是不是系统控件**（其余几类的差别主要在这）。

| 画法 | 代表 | 按钮、文字是谁画的 | 好处 | 代价 |
| --- | --- | --- | --- | --- |
| 网页 | Electron、Tauri、Wails | 浏览器内核 | CSS 和前端生态全能用 | 要带一个浏览器，或依赖系统的 WebView |
| 每个元素一个系统视图 | NSH、NSGo、React Native | 系统视图，各自再画自己那一小块 | 滚动手感、选字、读屏都是系统的 | 元素越多，系统视图越多；各平台表现会有小差别 |
| 自己画，用显卡 | GPUI、MyGo 的原生界面、Flutter | 框架直接调 Metal / Direct3D / Vulkan 等 | 整屏动画快，能写着色器 | 文字编辑要自己做；动画时显存和驱动占用高 |
| 自己画，用 CPU | CPUI、`kuaw`（Windows 和 Android 除外） | 框架在内存里算好像素再交给系统 | 占用小，没有显卡也能跑 | 整屏一直在动的界面吃力，没有着色器 |

NSH 有个例外：它在 Windows 上也是用 Direct2D 自己画，元素没有各自的系统窗口（[官方说明](https://nsh.dev/docs/windows.md)），和 `kuaw` 在 Windows 上的做法相近。

逐个看：

| | 写什么 | 界面怎么更新 | macOS 小应用体积 | macOS 空闲内存 |
| --- | --- | --- | --- | --- |
| **`kuaw`** | Vue 3（`.vue` / `.tsx`） | Vue 对比出差异，C 只改变了的节点、只重画变了的区域 | **1.17 MB** | 24～30 MB |
| [NSH](https://github.com/longbridge/nsh) | TSX 或 Rust | 信号：值变了直接改对应的那一处 | 17.6 MB | 26.5 MB |
| [NSGo](https://github.com/nsgo-dev/nsgo) | Go 或 TSX | 信号，设计移植自 NSH | 约 8 MB | 没查到 |
| [MyGo](https://github.com/egoist/mygo) | Go，或网页 | 信号 | 约 7～9 MB | 约 35～44 MB |
| [GPUI](https://github.com/zed-industries/gpui) | Rust | 状态变了就重建元素树 | 3.7 MB（MyGo 测的） | 34 MB（MyGo 测的） |
| [CPUI](https://github.com/DEEIX-AI/cpui) | Rust | 有输入或变化时重新描述整个界面，只重画变了的区域 | 约 3 MB | 28 MB |

`kuaw` 的数字是 `examples/hello` 在 Apple 芯片的 Mac 上测的，内存取了 3 次，当时机器很忙。

**`kuaw` 和 CPUI 最像，区别有三个：**

1. **语言**：CPUI 写 Rust，`kuaw` 写 Vue。
2. **文字**：CPUI 自带字体引擎；`kuaw` 用系统的 CoreText / DirectWrite / Pango，所以体积更小，字形也和系统一致。
3. **输入框**：CPUI 自己画光标和选区，再接系统输入法；`kuaw` 直接用系统输入框。

**`kuaw` 比不过别人的地方**：没有着色器和任意 CSS 滤镜，一段文字里不能混字号、混图；滚动是自己算的，滚到头没有回弹；JS 没有 JIT，重计算比 Rust、Go 慢得多。

**守住的长处**：20,000 行实时表 Windows 11 占 37 MB、macOS 占 38.7 MB（M19 实测），JS 停在断点上时表格照样能滚。

### 5.2 `v2.1+` 六项高性价比演进储备（严守默认单文件 `< 1.2 / 1.5 MB` 红线）

在不破坏微内核体积与纯粹性的前提下，以下六项储备能力已全部按序交付：

1. **C 主线程属性插值引擎（`OP_ANIM`）、Vue `<Transition>` 与窗口毛玻璃**（✅ M10 已完成，2026-12-25）：
   - 用法见 [`guide.md` 3.3](./guide.md#33-进出场动画与一次性动画)，内核约定见 [`architecture.md` 第 11 节](./architecture.md#11-m10v21主线程动画引擎与窗口毛玻璃)。
   - 实测（macOS arm64 真窗口）：弹窗 150 毫秒走 14～21 步，每步算动画加重画平均 `0.13～0.21 ms`，最长 `2.1 ms`；静止时帧时钟关闭，400 毫秒里 0 次唤醒。
   - 实测（Windows 11 25H2 Build 26200 真机，150% DPI）：`mica` / `acrylic` / `tabbed` 三种 DWM 系统材质切换、半透明卡片上的 `RichEdit` 输入框不透底与 `<Transition>` / `useAnimate` 半透明衰减均已通过。
   - 体积代价：和 v2.0 相比，单文件 macOS `+33.3 KB`、Windows `+19.0 KB`、Linux x64 `+16.6 KB` / arm64 `+15.9 KB`，0 个新增依赖。
   - 还差的：Windows 高刷屏垂直同步已在 M13 通过按需 `DwmFlush` 线程补齐；Linux、iOS、Android 的动画还没上真机看过；`<TransitionGroup>` 没有动画。
2. **原生内联富文本 `<RichText>` / `<Span>`、搜索高亮、代码着色与等宽字体**（✅ M11 已完成，2026-12-25）：
   - 用法见 [`guide.md` 3.4](./guide.md#34-富文本搜索高亮与代码着色)，内核约定见 [`architecture.md` 第 12 节](./architecture.md#12-m11v21内联富文本与等宽字体)。
   - 不解析 HTML，直接用系统自带的排版器；`<Span>` 不占原生节点，换主题不用重发分段。
   - 体积代价：和 M10 相比，单文件 macOS `+1.1 KB`、Windows `+9.5 KB`、Linux x64 `+9.5 KB` / arm64 `+9.4 KB`，0 个新增依赖。
   - 门禁：新增 `m11` 46 项，全量 30 步 814 项。32 KB 的 JSON（7200 段）在内置引擎里着色加编码约 80 毫秒。
   - 实测（Windows 11 25H2 Build 26200 真机，150% DPI）：DirectWrite 跨行底色、单行截断省略号前止边界（省略号尾部黄底 `0` 像素）、`Consolas` 等宽宽度一致（`i` / `m` 同宽）及深浅主题 Token 换色均已通过。
   - 还差的：Linux、iOS、Android 还没上真机看过；段内不能改字号，也不能放图标；Linux 和 Android 的底色块是直角。
3. **细粒度脏矩形裁剪（`KDamage` 4 槽不相交归并）与多平台黄金像素对比回归（Golden Pixel Diff）**（✅ M12 已完成，2026-12-25）：
   - 内核约定见 [`architecture.md` 第 13 节](./architecture.md#13-m12v21细粒度脏矩形裁剪与多平台黄金像素对比回归)，无头与真窗口诊断指令见 [`guide.md` 第 8 节](./guide.md)。
   - 实测：4K（`3840×2160`）视口单处角标更新重绘面积仅 **`0.0170%`**（1 个物理整像素对齐小矩形），左上+右下对角同时更新仅 **`0.0340%`**（保持 2 个不相交矩形），单帧 5 处并发更新按最小空白面积归并为 4 个不相交矩形仅 **`0.2926%`**，局部交互累计节省 **`99.78%`** 像素面积。
   - 像素等价与门禁：macOS 真窗口 16 个交互阶段（含 `<Tooltip>` / `<Select>` / `<Dialog>` 动画、`<Split>` 拖拽、`<VirtualTable>` 滚动与毛玻璃透明合成）、iOS `390×844 @ 3x` Retina 7 阶段与 Linux GTK4 HiDPI Cairo 持久后备缓冲局部重绘 vs 全量重绘全部 **0 像素误差**；新增 `m12` 27 项，全量 **31 步 851 项**。
   - 体积代价：和 M11 相比，单文件 macOS `+17.1 KB`（`1.12 MB`）、Windows `+11.1 KB`（`1.31 MB`）、Linux x64 `+7.1 KB`（`1.15 MB`）/ arm64 `+5.7 KB`（`1.10 MB`），0 个新增依赖。
4. **静态文本零控件划词复制、外部文件拖放、Windows 120Hz+ 垂直同步与 M14 ProxyDesk 吃狗粮长尾收口**（✅ M13–M14 / `v2.1.1` 已完成，2026-12-26）：
   - 用法见 [`guide.md` 3.5](./guide.md#35-静态文字划词复制与外部文件拖放)，内核约定见 [`architecture.md` 第 14 节](./architecture.md#14-m13v21静态文本零控件选区复制外部文件拖放与-windows-高刷垂直同步)。
   - `sizeof(Node)` 保持 `184 B`（`+0 B`），不挂载隐藏原生输入控件；支持 `<Text selectable>` / `<RichText selectable>` / `<View selectable>` 鼠标拖选、ASCII/CJK 双击选词、三击选整段、`Shift+Click`、`Mod+C` / `Mod+A` / `Escape`、`getSelectedText()`（点击工具栏 `<Button>` 时保留当前选区）；三端桌面外部文件拖入上报 `EV_DROP = 20`（含模态隔离与 Win32 UIPI 提权放行）；Windows 升级按需 `DwmFlush` 垂直同步线程（静止态 `0` 唤醒）；M14 以 0 新增 C 微内核指令完成独立 **ProxyDesk** 应用吃狗粮实战，根治 10 项真实长尾边界（含 160 KB 无空格载荷 `O(N)` 折行与 `<RichText>` 代理对安全截断、`<ScrollView>` 滚动条显隐脏区同步、单根 SFC 包装 `<Dialog>` 模态热键隔离、`Mod++` 快捷键解析及多显示器缩放浮层跟随）。
   - 门禁与体积代价：新增 `m13`（23 项）与 `m14`（23 项），全量 **33 步 915 项**；`v2.1.1` 默认单文件 macOS `1.14 MB`（`1,191,424 B`）、Windows `1.32 MB`（`1,389,056 B`）、Linux x64 `1.16 MB`（`1,218,776 B < 1.17 MB`）/ arm64 `1.11 MB`（`1,163,656 B`），0 个新增依赖。
5. **轻量单文件安全自更新（`@kuaw/updater` + `kuaw update-keygen` / `kuaw update-sign`）**（✅ M15 / `v2.2.0` 已完成，2026-12-26）：
   - 用法见 [`guide.md` 6.5](./guide.md#65-单文件安全自更新kuawupdater-与-kuaw-update-sign)，宿主约定见 [`architecture.md` 第 15 节](./architecture.md#15-m15v220单文件安全自更新与跨平台可执行文件原子自替换)。
   - `0` 新增 C 微内核指令，同时支持零编译器 `kuaw pack` 与 `kuaw build --ext` 单文件应用；采用 `kuaw-update-v1` 域隔离 RFC 8032 / ZIP-215 Ed25519 签名校验（未过验签 `0` 字节拉取二进制）、SemVer 2.0.0 防降级、流式 FIPS 180-4 SHA-256 + `size` 硬上限与跨平台原子自替换（macOS / Linux 新 inode `rename`，Windows `MoveFileExW` `.old` 移位回滚与启动自清理）+ 平滑重启。
   - 门禁与体积代价：新增 `m15`（20 项），全量 **34 步 938 项**（CI 22 步 658 项）；`v2.2.0` 默认单文件 macOS `1.14 MB`（`1,192,256 B`，较 M14 仅 `+832 B`）、Windows `1.33 MB`（`1,393,664 B`）、Linux x64 `1.17 MB`（`1,223,112 B`）/ arm64 `1.11 MB`（`1,167,896 B`），0 个新增依赖。
6. **五端全齐平按需内嵌系统 WebView 逃生舱插件（`--ext webview` + `<WebView>`，基于 `kuaw_ext_v1`）**（✅ M16 & M18 / `v0.5.0` Beta 已完成，2026-12-27）：
   - 用法见 [`guide.md` 6.6](./guide.md#66-可选系统原生-webview-逃生舱--ext-webview-与-webview)，后端解耦与主线程时序约定见 [`architecture.md` 第 16 节](./architecture.md#16-m16--m18v050-beta五端系统原生-webview-逃生舱与-wvbackendops-多后端解耦架构)。
   - `0` 新增 C 微内核指令，采用 `WvBackendOps` 多后端虚表将 `native/ext/webview/` 拆分为 7 个职责正交单元，完整覆盖 `WKWebView`（macOS / iOS `dlopen` `WebKit.framework` + KVO 实时标题监听 + 受限只读沙盒 `nonPersistentDataStore` 降级）、`WebView2`（Windows 动态 COM vtable + `SetWindowRgn` 裁剪）、`WebKitGTK 6.0`（Linux `dlopen` + `GtkFixed` + `notify::title`）与 `android.webkit.WebView`（Android UI Looper 主从队列 + `FrameLayout` 裁剪 + `@JavascriptInterface` 双向桥）；支持本地/第三方 OAuth 2.0 授权跳转、富 HTML 渲染、`window.kuaw.{postMessage, onMessage}`、`initScript` 文档起点注入、`evaluateJavaScript`（含 UTF-16 Emoji 代理对还原与 JS 异常透传）、`<Split>` / `<ScrollView>` 实时几何裁剪与 `<Dialog>` 模态遮挡自动隐藏（放行弹窗内 WebView）。
   - 门禁与体积代价：新增 `m16`（10 项）；不传 `--ext webview` 时默认应用与四端 `kuaw-stub-*` 零扩展膨胀（`examples/inspector` macOS `1,192,192 B` 较 M15 `-64 B`、Windows `1,393,664 B`、Linux x64 `1,223,112 B` / arm64 `1,167,896 B`）；启用 `--ext webview` 的桌面四目标单文件（macOS arm64 `1.17 MB`、Windows x64 `1.35 MB`、Linux x64 `1.19 MB` / arm64 `1.13 MB`）均保持 **0 非系统动态库依赖**。
7. **移动端独立上架壳工程导出（`kuaw eject ios|android`）、软键盘避让 / 生命周期 / 系统分享与 `v0.4.0`–`v0.5.1` Beta 真实工具链加固**（✅ M17–M19 已完成，2026-12-27）：
   - 用法见 [`guide.md` 6.7](./guide.md#67-移动端独立上架壳工程kuaw-eject与软键盘避让--生命周期--系统分享)，内核门控与商店合规约定见 [`architecture.md` 第 17 节](./architecture.md#17-m17--m18v050-beta移动端独立上架壳工程与软键盘避让--生命周期--系统分享契约)。
   - 通过 `KUAW_MOBILE_CAP` 编译期门控与零副作用 TS 模块保持四端桌面 `kuaw-stub-*` 逐字节 **`+0 B`**；`kuaw eject` 导出 Xcode（`ios/`：`plutil -lint` 校验、24 位不透明 RGB 主图标防 `ITMS-90717`、`PrivacyInfo.xcprivacy` 防 `ITMS-91053`、`KuawCore.xcframework`）与 Android Studio/Gradle（`android/`：SDK 35、`16 KB` 页对齐、`adjustResize`、零依赖只读分享 `KuawFileProvider` 与经真实 CMake + Zig 交叉编译验证的内置 `CMakeLists.txt`）工程并支持 `--sync` 增量同步；补齐 iOS 原生 `NSURLSessionDataDelegate` 流式/取消、Android 流式 `HttpURLConnection`、双向 JNI Modified UTF-8 Emoji 转换与双端 `KUAW_DATA_DIR` 沙盒路径自动初始化。
   - 门禁与体积代价：`m17` 升级至 23 项（含真实 Xcode `iphoneos`/`iphonesimulator` 双切片 XCFramework + 宿主二进制链接、真实 Android `aapt2` + `d8` + `16 KB` 对齐 + `apksigner` V2/V3 完整 `.apk` 打包验签、真实 CMake+Zig arm64 `16 KB` `.so` 编译与 `javac -Werror` 校验），连同 `m5`（18 项，含离线 Linux `aarch64` 真内核运行与 `dpkg-deb` 审计）及 `pack`（16 项，含 `--ext` 动态体积预算），全量 **36 步 988 项**（CI 24 步 706+ 项），桌面四端 `kuaw-stub-*` 保持紧凑零膨胀。
8. **核心微内核、Vue 组件族与 CLI 移动端导出器正交解耦与设计模式重构**（✅ M20 / `v0.5.1` Beta 已完成，2026-12-27）：
   - C11 微内核按单一职责拆分为 `core.c`（场景树、样式表、协议解码与 Yoga 布局）、`damage.c`（零 Yoga 依赖的 4 槽不相交 `KDamage` 脏矩形代数）与 `vlist.c`（C 托管零白屏 `VList` 槽位池与滚动条几何），`ext.c` 引入系统线程 QoS 后台降级确保百万行 SQLite 扫描不抢占 UI 主线程 120Hz 帧预算；
   - `@kuaw/vue` 拆分为 `overlay/{position,modal,Overlay,Popover,Tooltip,Dialog,Select}.ts` 与 `virtual/{delimited,pool,VirtualList,VirtualTable}.ts`（纯算法/状态池与组件视图正交分离），`@kuaw/cli` 拆分为 `eject/{sdk,ios,android}.ts`（`MobileEjectStrategy` 策略模式），对外公共 API 与 `kuaw npm-pack` 1 对 1 `.mjs` + `.d.ts` 产物 100% 兼容，默认单文件保持 macOS `1.15 MB`（`1,209,040 B`）、Windows `1.33 MB`（`1,394,688 B`）、Linux x64 `1.17 MB`（`1,223,704 B`）/ arm64 `1.11 MB`（`1,168,544 B`）。
9. **跨平台系统 API 齐平（M21）、零默认膨胀基础组件库 `@kuaw/ui`（M22）与 `--ext pty` 原生终端引擎（M23）**（✅ `v0.6.0` Beta 已完成，2026-12-27）：
   - M21 对标主力跨端运行时补齐六端宿主与 Node 开发态同构的 `fs.{stat, listDir, rename, copyFile, writeAtomic}`、`os.*` 环境与纯路径工具、`createStorage`、JS+C 微内核双层协议白名单 `shell.{isSafeExternalUrl, openExternal, openPath, revealItem}`、`alertDialog` / `confirmDialog` / `notify` 及窗口居中/置顶/最小尺寸控制，默认 `examples/inspector` 单文件保持 macOS `1.15 MB`（`1,209,568 B`）、Linux arm64 `1.12 MB`（`1,175,296 B`）& x64 `1.17 MB`（`1,230,496 B`）、Windows `1.34 MB`（`1,402,880 B`）；
   - M22 交付独立 Pure ESM 基础组件库 `@kuaw/ui`（`packages/ui/`，后来搬到单独的 `kuaw-ui` 仓库，46 枚矢量图标 + 35+ 展示/表单/导航/弹层/树形无障碍组件，仅引用单组件增量 `+1,987 B`），纳入 `kuaw npm-pack` 第 7 个标准发布包；
   - M23 交付纯 C11 `--ext pty` 伪终端与多智能体协作引擎（POSIX `posix_openpt` `O_NONBLOCK`+`poll` / Win32 动态 `ConPTY`、VT100 主备屏、环形回滚、中日韩双宽折行、24-bit 真彩 RLE、OSC 7501 状态感知、`127.0.0.1` `0600` Bearer 控制服务与 `kex`/`rex` CLI），全量门禁升级至 **38 步 1,001 项**。
10. **原生桌面/移动应用级 API、C11 VSync 循环旋转动效、`@kuaw/ui` 沉浸式顶栏、Rex 1.0.2 / Nex 0.4.0 深度对齐与独立 `Kex` 仓库解耦（M24）**（✅ `v0.7.0` Beta 已完成，2026-12-27）：
   - M24-Native 在六大原生宿主补齐 `WIN_OP_TITLEBAR`（`default | hiddenInset | frameless`）、`WIN_OP_FULLSCREEN`、`WIN_OP_START_DRAG`、`WIN_OP_GET` 8 字段状态及 `CMD_APP = 21` / `EV_APP_MENU = 22`（Dock 角标、注意请求、15 套程序化 SDF PNG 图标生成器、7 种 22.05kHz PCM 耳标音效合成器与原生顶部应用菜单栏），默认 `examples/inspector` 单文件严守红线（macOS `1.17 MB` / Linux arm64 `1.12 MB` & x64 `1.18 MB` / Windows `1.34 MB`）；
   - M24-Motion & UI 在 `native/core/anim.c` 新增零重排中心点旋转 `KANIM_ROTATE`（含旋转脏区外包框与逆旋转命中测试）、零 JS 唤醒 VSync 循环/往返标记 `KANIM_DLY_LOOP` / `KANIM_DLY_PINGPONG` 及全局 `MotionProfile`（`snappy | natural | off`），并在 `@kuaw/ui` 落地 `<WindowTitlebar>`、`<WindowDragRegion>`、`<KeySequenceHud>` 以及原生 VSync 驱动的 `<Spinner>` / `<Skeleton>` / `<Badge pulse>`（单 `<Badge>` 引用增量仅 `+2,307 B`）；
   - M24-Kex 根治 `vt_parser_feed` 持锁回包自死锁与跨线程 `fork()` 竞争，完整对齐 OSC 7501 rev 0.4（冒号键值、Base64 `title`/`msg`、`7501;?` 能力握手、`blocked`/`kind`）、OSC 133 `A` 提示符跳转与状态自动收敛、OSC 52 安全剪贴板、OSC 7577 恢复协议、原子括号粘贴 `--submit` 与全指令 `bin/rex`（`kex`）CLI；对齐 `nsh` 与 `nex` 的框架/产品分层准则，框架仓 `examples/` 仅保留轻量示例（`examples/hello`、`examples/pty-mini`）与压测基准 `examples/inspector`，完整三级 `Session -> Window (Tab) -> Block (Pane)` 架构原生终端工作台解耦为独立产品仓库 [**`uxiew/kex`**](https://github.com/uxiew/kex)（macOS `1.39 MB` 单文件，0 非系统动态库），全量门禁 **39 步 1,016 项**。

11. **补系统能力和组件：先把地基夯实**（✅ 代码已完成，2026-12-29；版本仍是 `0.7.0`）：

   | 做了什么 | 用法 | 真机情况 |
   | --- | --- | --- |
   | 多窗口 `<Window>`，面板能在窗口之间搬家，不重建 | [5.2](./guide.md#52-多窗口window) | macOS 真窗口；Windows 11 双屏 150% / 100% 来回搬 3 次；Linux 是 Docker 里的真桌面 |
   | 标准 `WebSocket` | [6.1](./guide.md#61-嵌入式-web-标准全局对象开发态与单文件发布态-100-同构) | 三个桌面平台；安卓的加密连接没在真机上试过 |
   | 单实例、自定义链接、开机自启 | [6.9](./guide.md#69-启动单实例自定义链接开机自启) | 三个桌面平台 |
   | Linux 托盘、全局热键、读屏 | [6.3](./guide.md#63-系统状态栏托盘常驻全局唤醒热键与跨重启窗口split-布局持久化) | Docker 里的真桌面；GNOME 上的全局热键没试过 |
   | `<Sortable>` 拖着换顺序、`<DatePicker>` / `<Calendar>` | [3.6](./guide.md#36-零默认膨胀跨平台基础组件库kuawui) | macOS 真窗口。触屏上拖动、跨列表拖、日期带时间还不支持 |
   | 带 `:class`、`:style` 的卡片也能整片下沉 | [2.1](./guide.md#21-静态子树自动下沉不用改代码) | 100 张卡片挂载 `16.8` → `4.8 ms`。到处是图标和按钮的界面收益很小：Kex 只收进 2 个节点 |
   | 自更新只下变了的部分（`.delta`） | [6.5](./guide.md#65-单文件安全自更新kuawupdater-与-kuaw-update-sign) | Kex 的 `.app` 真更新过：下载 `154 KB`，整包 `2169 KB`，重启后会话和程序都回来 |

   这些都在 Kex 里真用了一遍：只开一个窗口、`kex://` 链接、标签搬到单独的窗口、拖着换顺序、增量更新后自己重启。用的时候又查出 5 个框架的毛病，都修了。

12. **双档预编译底座、多语言动态插件、WAMR 算力层与 9 个 `@kuaw-ext/*` 扩展包及 61 包发包流水线（M29–M32）**（✅ `v0.8.0` Beta 已完成，2026-12-31）：
   - 完整落地 [`modular-roadmap.md`](./modular-roadmap.md) 阶段 1～5：默认标准档（`~2.2 MB`，内置 `sqlite + keychain + webview + wasm` 与动态插件装载器）与 `--slim`（`1.1～1.3 MB`）双档零编译器空壳、`kuaw plugin-init` 多语言（`rust | go | cpp | zig | c | wasm`）插件脚手架、`KuawJsDriver`（`qjs` / `--js jsc` / `--js node`）+ `WAMR 2.4.6`、7 个重场景动态插件（`canvas` / `markdown` / `htmlview` / `editor` / `lang-ts` / `gpu` / `webgpu`）与 2 个外挂浏览器内核 Sidecar（`webview-cef` / `webview-servo`），由 `kuaw npm-pack --exts` 统一交叉编译审计产出全部 61 个 npm 包。

### 5.3 永久架构禁区（“三不做”红线）

1. **绝不实现 CSS 级联选择器引擎（Cascade / Specificity / 复杂伪类）**：所有样式在 JS 层编译或驻留为扁平 48 字节 `KStyle`（`sid`），彻底杜绝树深增长后的样式重算退化。
2. **绝不在微内核自绘输入法光标与候选词状态机**：永远复用“单一获焦共享系统原生输入控件 + `seq/ack` 协议”，零维护成本享受五端系统级原生输入法、辅助功能、听写与密码自动填充演进。
3. **绝不在默认微内核静态捆绑 FreeType / HarfBuzz / Skia / libpng 等重型图形解码库**：操作系统已内置的图形、字体与图像栈一律直调系统 API，重型垂直能力一律走 `kuaw_ext.h` 按需扩展。
