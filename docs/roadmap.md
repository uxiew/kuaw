# `kuaw` Vue 接入路线辨析、社区轮子复用与 M0–M5 落地路线图

核对日期：2026-12-23
配套文档：[`architecture.md`](./architecture.md)（微内核 v1 架构规范）、[`m1-report.md`](./m1-report.md)（M1 双端工程化实测报告）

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

1. **常规界面与复杂交互走 V-A**：获得 100% Vue 3 官方生态兼容、零额外成本的 `.vue` + `.tsx` 同树混写、`vue-tsc` 强类型校验、`< 60 ms` 状态保持 HMR，且整包单文件依然控制在 macOS `0.92 MB` / Windows `1.17 MB`。
2. **百行以上高密数据一律走 C 微内核 `<VirtualList>` / `<VirtualTable>`**：滚动换绑由 C 主线程在微秒级同步完成，2 万行快速滚动 **0 白屏**，哪怕 JS 线程停在 VS Code 断点上也不会卡住窗口滚动与缩放。

## 2. 社区轮子查重与复用边界

### 2.1 同类跨端 / Vue 原生项目对比

| 项目 | 仓库 / 许可证 | 技术栈与体积参考 | 可借鉴设计 | 为什么不直接作为 `kuaw` 底座 |
| --- | --- | --- | --- | --- |
| **`Lupine.js Native`** | [`uuware/lupine.js`](https://dev.to/uuware/lupinejs-native-five-platforms-in-depth-l9j)（MIT） | `QuickJS-ng` + `Yoga` + ObjC++/Kotlin/Win32 Direct2D（桌面 `3.3～3.7 MB`） | 单 `HWND` Direct2D 自绘 + 聚焦时挂载单个系统原生输入控件的混合思路 | 上层锁死自研 TSX 框架（不支持 Vue）；JS 同步跑在 UI 主线程无外置 Node 调试管道；不支持 Linux 桌面 |
| **`ufjs`** | [`snice/ufjs`](https://github.com/snice/ufjs)（MIT） | `QuickJS-ng` / `PrimJS` + Vue 3 `createRenderer` + 二进制批次指令 | `hoistStatic: false`、Volar 原生标签类型声明、Pinia 兼容与批次帧编码实践 | 底层绑死完整 Flutter 引擎，失去 `1 MB` 级单文件微内核优势 |
| **`BUI`** | [`ppmpreetham/BUI`](https://github.com/ppmpreetham/BUI) | Blender C 控件引擎 + `QuickJS`（`6.3 MB`）+ Vue 3.5 `createRenderer` | 字符串池去重协议与组件级更新隔离基准 | 像素全自绘控件（无系统原生输入法控件），桌面桥接仍依赖 Rust `napi-rs` |
| **`Vue Lynx`** | [`lynx-community/vue-lynx`](https://github.com/huxpro/vue-lynx)（Apache-2.0） | 字节 Lynx 双线程引擎 Vue 3 适配层 | 双线程解耦与模板下沉思路 | 强耦合重型 GN/Ninja 构建链与双虚拟机，体积与工程复杂度远超轻量桌面工具定位 |
| **`Vize`** | [`ubugeeei/vize`](https://github.com/ubugeeei/vize)（MIT） | 高性能 Vue SFC 编译与分析工具链 | 后续若探索单组件编译期静态模板下沉，可作为预编译外部 CLI 参考 | 仅负责构建期编译，不含原生渲染宿主 |

### 2.2 `kuaw` 直接集成或规划接入的 5 个成熟 C/C++ 基础库（零 Cargo 膨胀）

复杂底层子系统一律复用社区成熟宽松许可证 C/C++ 库，不在本机引入重型 Rust Cargo 编译：

1. **[`facebook/yoga`](https://github.com/facebook/yoga)（MIT，已集成，约 `+142 KB`）**：负责全部 Flexbox 布局、增量脏节点重排以及对接 `CoreText / DirectWrite` 的精确中日韩多行折行测量。
2. **[`quickjs-ng/quickjs`](https://github.com/quickjs-ng/quickjs)（MIT，纯 C11，已集成，约 `+632 KB`）**：单文件发布态内置 JS 引擎，原生支持 ES2023 Module，后续扩展 iOS 时免 JIT 合规。
3. **[`AccessKit/accesskit-c`](https://github.com/AccessKit/accesskit-c)（MIT / Apache-2.0，M4 接入预编译 C 静态库，约 `+640 KB`）**：直接消费官方 Releases 预编译静态库 + `accesskit.h`（本机零 Rust 编译），一套 C 接口打通 macOS `NSAccessibility`、Windows `UI Automation` 与 Linux `AT-SPI`（未开读屏时惰性零开销）。
4. **[`btzy/nativefiledialog-extended`](https://github.com/btzy/nativefiledialog-extended)（zlib，M3 接入，约 `+40 KB`）**：跨平台拉起 Windows `IFileDialog`、macOS `NSOpenPanel` 与 Linux `xdg-desktop-portal` 原生文件选择框。
5. **[`thorvg/thorvg`](https://github.com/thorvg/thorvg)（MIT，M3 接入，核心约 `+150 KB`）**：超轻量跨平台 SVG 图标与矢量光栅化引擎。

## 3. 工程落地路线图（M0 → M5）

| 里程碑 | 状态 | 核心交付物 | 量化过关门禁（Acceptance Gate） |
| --- | --- | --- | --- |
| **M0-A：Vue 双路径与 Yoga 底座验证** | ✅ 已完成 | 换装 `Yoga` 布局引擎，同台跑通 `V-A (createRenderer)` 与 `V-B (Vapor IR)` `.vue` 组件 | 实测对比包体、首屏挂载、高频刷新与生态兼容，敲定 V-A + C 虚拟表架构；仓内构建垃圾 `0 MB` |
| **M0-B：Windows 交叉编译与最小闭环** | ✅ 已完成 | `win.cpp`（单顶层 `HWND` + `Direct2D/DirectWrite` + 共享 `MSFTEDIT_CLASS` RichEdit）+ `zig c++` 交叉编译 | Win11 150% DPI 真机验证中文折行、微软拼音组词 `seq/ack` 零吞字、单文件 `.exe` `< 1.5 MB` |
| **M1：正式建仓、微内核 v1 与 DX 闭环** | ✅ 已完成（见 [`m1-report.md`](./m1-report.md)） | 建立正式 `native/` + `packages/{runtime,vue,cli}` + `examples/inspector` + `tests/`；支持 `.vue` + `.tsx` 混写、HMR 与 CDP 断点 | macOS `284/284` 门禁全绿（`0.92 MB`），Win11 真机 `25/25` 自检全绿（`1.17 MB`）；40 万帧 ASan+UBSan Fuzz 0 崩 0 漏；双端 HMR `< 60 ms` |
| **M2：丰富桌面交互原语与样式增强** | ⏭ 下一阶段 | `<Split>` 可拖拽分栏、`<ScrollView>` 通用滚动容器、可拖拽滚动条、`<Input>` 占位符/多行/密码态、鼠标悬停与右键上下文事件 | 全部新原语在 macOS 与 Win11 150% DPI 下像素级对齐；`vue-tsc` 完整类型覆盖；单文件体积保持 `< 1.5 MB` |
| **M3：系统桌面能力与完整抓包台应用** | 待启动 | 集成 `nfd` 文件选择框、`ThorVG` SVG 图标、跨平台系统剪贴板 API 与原生菜单（`NSMenu` / `TrackPopupMenu`）；构建完整桌面抓包与调试工作台 | 持续灌入 **20,000+ 条**实时流数据（50 条/秒）且模拟重负载时，双端滚动满帧 0 白屏，独占内存稳态 `< 65 MB` |
| **M4：无障碍树、无头测试器与秒级封包** | 待启动 | 按需接入预编译 `accesskit-c`（或补齐 Win32 UIA Provider）；支持无 C 编译器环境基于预编译宿主底座 3 秒封装应用可执行文件 | macOS VoiceOver 与 Windows Narrator 完整识别并操作核心控件；无编译链机器 3 秒产出单文件 `.exe` / macOS 二进制 |
| **M5：Linux 桌面与 iOS / Android 扩展** | 按需迭代 | `platform/linux`（Wayland/GTK4 + Pango/Cairo）、`platform/ios`（UIKit + CoreText）、`platform/android`（Kotlin + StaticLayout JNI） | 同一套 `.vue` / `.tsx` 业务代码零修改在移动端无 JIT 模式下冷启动 `< 200 ms`、列表滚动满帧 |
