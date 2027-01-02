# kuaw

用 Vue 3（`.vue` / `.tsx`）写桌面和手机原生应用的轻量框架。

底层不打包浏览器，也不依赖系统 WebView 画主界面：Vue 3 在独立线程里跑业务逻辑，排版、绘制、滚动和动画由 C 微内核直接调用系统自带的绘图与文字引擎完成。桌面端无需本机安装 C 编译器即可秒级封包，提供**默认标准档（`~2.2 MB`，内置 SQLite / Keychain / WebView / WAMR 与动态插件装载器，总预算 `< 10 MB`）**与**极简裸核档（`--slim`，`1.1～1.3 MB`）**双档零依赖单文件可执行程序，支持 macOS、Windows、Linux、iOS 和 Android。

![kuaw 2 万行实时抓包示例 inspector](./docs/inspector.png)

*上图：仓库内置的 `examples/inspector`（20,000 行实时表、可拖拽分栏、矢量折线图与 JSON 着色，`--slim` macOS 单文件 `1.11 MB`）。*

## 快速开始

只需要 **Node.js `>= 24`**。用双档预编译空壳封包（`kuaw pack`，含封入 `node_modules` 中的多语言原生动态插件或 `.wasm` 算力包）不需要安装 C 编译器、Xcode 或 Rust；只有修改微内核 C 源码或全量静态重编（`kuaw build`）时才需要 `clang` 或 `zig 0.17`。

项目当前处于 `0.8.0` 开发期，61 包公网发包流水线已就绪（待推送 `v0.8.0` 标签发布至 npm 官方源），直接克隆仓库即可体验示例或创建自己的应用（CLI 会自动在 `/tmp/kuaw-build` 隔离准备编译依赖；需要编辑器类型提示时再执行一次 `pnpm install`）：

```bash
git clone https://github.com/uxiew/kuaw.git
git clone https://github.com/uxiew/kuaw-ui.git              # 组件库 @kuaw/ui，必须和 kuaw 并排放
cd kuaw

# 1. 运行内置示例（修改代码 < 60 ms 热更新，保留界面状态）
pnpm dev:hello                                               # ~50 行入门示例
pnpm dev                                                     # 2 万行实时抓包工作台

# 2. 创建自己的项目并打包
node packages/cli/bin/kuaw.mjs init ./my-app --title "我的应用"
node packages/cli/bin/kuaw.mjs dev ./my-app                  # 启动开发窗口与 9229 调试端口（自动挂载 kuawPlugin 动态插件）
node packages/cli/bin/kuaw.mjs pack ./my-app                 # < 0.5 秒封成单文件程序（默认标准档 ~2.2 MB；加 --slim 切回 1.1 MB 裸核）
node packages/cli/bin/kuaw.mjs release ./my-app              # 生成安装包（.app/.dmg、.exe/.zip、.deb/.tar.gz、.xcframework、.aar）

# 3. 按需初始化多语言原生插件或跨五端 WebAssembly 算力包
node packages/cli/bin/kuaw.mjs plugin-init ./my-plugin --lang rust   # 支持 rust | go | cpp | zig | c | wasm
```

写起来就是普通的 Vue 3 单文件组件（也可以混写 `.tsx`）：

```vue
<script setup lang="ts">
import { ref } from 'vue';
import { notify, setTheme, Text, View } from '@kuaw/vue';
import { Card, CardContent, CardFooter, CardHeader, CardTitle, registerUiThemes, Switch, UiButton } from '@kuaw/ui';

registerUiThemes();
const count = ref(0);
const dark = ref(false);
</script>

<template>
  <View class="col grow items-center justify-center p-16 bg-surface">
    <Card class="w-360">
      <CardHeader><CardTitle>Hello kuaw</CardTitle></CardHeader>
      <CardContent>
        <Text class="text-16 bold">点击次数：{{ count }}</Text>
        <Switch :model-value="dark" label="深色主题" @update:model-value="v => { dark = v; setTheme(v ? 'dark' : 'light'); }" />
      </CardContent>
      <CardFooter>
        <UiButton variant="secondary" size="sm" label="系统通知" @click="notify({ title: 'kuaw', body: `当前计数 ${count}` })" />
        <UiButton variant="primary" size="sm" label="加一" @click="count++" />
      </CardFooter>
    </Card>
  </View>
</template>
```

## 它算原生应用吗？优缺点是什么

算原生可执行程序，里面没有浏览器内核；但界面采用**「系统外壳 + 自绘内容」**的混合分工，不是每个按钮都建一个系统控件：

| 界面部分 | 谁负责 | 为什么这么做 |
| --- | --- | --- |
| **窗口、文件框、确认框、右键菜单、托盘** | 操作系统原生控件 | 行为、权限和系统习惯完全一致 |
| **输入框与代码编辑器输入法** | 单窗口复用系统输入控件 + `K_SURFACE` 原生行内预编辑通道 | 普通输入框与代码画布都能直接走系统输入法拼音组词、候选窗定位、光标与密码保护 |
| **文字、按钮、图标、图片、表格、滚动条** | `kuaw` 调用系统绘图与文字库自绘 | 五端样式统一、裸核仅 `~1.1 MB`，上万行表格也不会创建上万个系统视图 |
| **重型画布、3D/WebGPU 与富文档** | 按需挂载 `@kuaw-ext/*` 原生动态插件直贴 `K_SURFACE` | 不用时不占 1 字节，需要时零浏览器跑 ECharts 5、Lottie、50 MB 代码编辑器与硬件 3D |
| **读屏无障碍** | 自绘语义树统一上报给系统读屏框架 | 支持 VoiceOver、Windows UIA、TalkBack 与 Linux Orca（GTK 4.14+） |

**适合用它的场景（长处）：**

- **体积小、内存省、启动快**：极简档单文件 `1.1～1.3 MB`，标准档全内置底座 `2.18～2.32 MB`（即使一次性封入全部 7 个重型画布/WebGPU/编辑器动态插件，三端 Deflate 单文件仍严守 `5.66～7.85 MB < 10 MB`）；小应用空闲内存 `24～30 MB`，2 万行实时表稳态内存 `37～39 MB`，冷启动到首帧 `80～134 ms`。
- **界面不跟着业务卡顿**：排版、滚动、分栏拖拽和动画都在 C 主线程运行；就算 JS 线程停在 VS Code 断点上，2 万行表格照样满帧滚动、0 白屏。
- **前端上手零门槛，重算力多语言可扩展**：前端直接使用官方 `@vue/runtime-core`（`<script setup>`、`.tsx`、Pinia、`vue-tsc`），后端算力可通过内置 `WAMR 2.4.6` 直接跨五端跑 `.wasm`，或通过 `kuaw plugin-init` 用 Rust / Go / C++ / Zig / C 发布免本机编译器的 `npm` 原生插件。

**选型前要知道的边界（短板与替代方案）：**

- **主界面不是网页 DOM，不能直接照搬现成的网页 CSS 组件库**：自绘排版基于 Flexbox 原子类和样式对象，没有复杂 CSS 选择器或任意 DOM 滤镜；需要渲染复杂 Markdown / GFM / 数学公式或静态 HTML+CSS 文档时，按需引入零浏览器的 `@kuaw-ext/markdown` + `@kuaw-ext/htmlview`。
- **默认主界面按脏矩形局部自绘，重度图形/3D 走独立插件层**：微内核本身不含着色器管线；需要复杂图表动效或硬件 3D / GPGPU 计算时，按需挂载 `@kuaw-ext/canvas`（ThorVG 驱动 Apache ECharts 5 / Lottie）、`@kuaw-ext/gpu`（Metal / D3D11 / Wayland EGL）或 `@kuaw-ext/webgpu`（`navigator.gpu` + WGSL `@compute`）。
- **跨五端默认使用无 JIT 的 `QuickJS-NG`**：保障极小体积与 iOS App Store 合规；遇到重吞吐场景可走内置 `WAMR` WebAssembly、原生动态插件、macOS 零体积系统 `JavaScriptCore` FTL JIT（`--js jsc`），或桌面端外挂 `libnode` Sidecar（`--js node`）。

更详细的渲染流水线见[一帧画面是怎么来的](./docs/architecture.md#一帧画面是怎么来的)，与 Electron / Tauri、Flutter / GPUI、CPUI、NSH 等框架的横向对比见[谁来画界面](./docs/roadmap.md#51-谁来画界面kuaw-和同类框架的区别)。

## 能做什么

- **开箱即用的组件库与图表**：除了 `<View>`、`<Text>`、`<Input>`、`<ScrollView>`、`<Split>` 等基础原语，配套按需摇树、支持子路径导入与自定义图标注册的 `@kuaw/ui`（50+ 表单、数据表、描述列表、代码框、动态标签、时间线、步骤条、对话框、树、拖动排序 `<Sortable>`、日期选择 `<DatePicker>`、沉浸式标题栏 `<WindowTitlebar>` 与 `useDialog` / `useNotification` / `useLoadingBar` / `useMessage` 编程式反馈，只引单个组件仅增加约 `2.0 KB`）与微图表 `@kuaw/charts`（`<Sparkline>` / `<BarChart>`）（[组件手册](./docs/guide.md#36-零默认膨胀跨平台基础组件库kuawui)）。
- **高密数据表与多窗口桌面交互**：`<VirtualTable>` 支持 2 万+ 行实时流零白屏、首尾冻结列、拖拽列宽、三态排序与框选复制 CSV/TSV；`<Window>` 支持多开桌面窗口，面板（含正在运行的终端和网页）可在不同缩放比的屏幕和窗口间直接搬家而不重载；支持主线程进出场/旋转/呼吸动画、窗口云母与毛玻璃、`<RichText>` 搜索高亮与代码着色、静态文字划词复制、外部文件拖入（[多窗口用法](./docs/guide.md#52-多窗口window)）。
- **框架无关的原生系统服务、扩展 SDK 与网络栈（`@kuaw/native`）**：将所有非 Vue 的系统能力独立封装于零 Vue 依赖的 `@kuaw/native`（支持 `@kuaw/native/fs`、`os`、`window`、`net`、`ext`、`pty`、`sqlite`、`keychain`、`wasm`、`webview` 子路径导入与 `defineExtension` 强类型扩展 SDK，并在 `@kuaw/vue` 保留 100% 向后兼容重导出）；内置与 Node 开发态同构的流式 `fetch`（支持 SSE / NDJSON 与即时中断）和标准 `WebSocket`（直接复用系统 TLS，零第三方网络库）；提供文件读写与原子写盘、剪贴板、原生菜单与文件对话框、系统托盘常驻、全局唤醒热键、单实例锁、`myapp://` 自定义协议唤醒、开机自启，以及窗口位置和分栏比例自动记忆（[系统服务手册](./docs/guide.md#6-原生系统服务扩展-sdkkuawnative与嵌入式-web-标准网络栈)）。
- **三层原生扩展与多语言动态插件生态（不用就不占体积）**：
  - **内置核心扩展**：默认标准基底已预置 `sqlite`（SQLite 3.55 WAL + FTS5 全文检索，百万行后台扫描不卡界面）、`keychain`（系统钥匙串 / Windows DPAPI / Linux Secret Service）、`webview`（按需挂载系统 `WKWebView` / `WebView2` / `WebKitGTK`）与 `wasm`（`WAMR 2.4.6` 零拷贝共享线性内存，iOS 支持 `wamrc` AOT）；终端场景可静态编入 `pty`（基于 `libghostty-vt` 的伪终端引擎，含 `examples/pty-mini`）。
  - **官方 `@kuaw-ext/*` 重场景动态插件包**：`@kuaw-ext/canvas`（ThorVG 矢量画布，零浏览器运行 Apache ECharts 5 与 Lottie）、`@kuaw-ext/markdown` + `@kuaw-ext/htmlview`（`md4c` + `litehtml` 富文档排版与 XSS 净化）、`@kuaw-ext/editor` + `@kuaw-ext/lang-ts`（64 位 PieceTable + Tree-sitter，50 MB 百万行源码 `< 8.33 ms` 120Hz 增量高亮与中文行内预编辑）、`@kuaw-ext/gpu`（`sokol_gfx` 跨端 3D）与 `@kuaw-ext/webgpu`（`wgpu-native` 标准 `navigator.gpu` 3D 与 `@compute`）。
  - **可选外挂固定浏览器内核 Sidecar**：面向必须锁定 Chromium 或自研引擎版本的政企内网场景，提供主仓零体积膨胀的 `@kuaw-ext/webview-cef`（Chromium 140+ 真子窗口 + 独立 `kuaw-cef-helper` 沙盒进程）与 `@kuaw-ext/webview-servo`，无缝替换底层 `WvBackendOps` 而不改一行 `<WebView>` 业务代码（[模块化演进路线](./docs/modular-roadmap.md)）。
- **跨平台安装包、增量自更新与移动端导出**：`kuaw release` 在任意系统上都能直接打出桌面安装包（自动将动态插件签入 `.app/Contents/PlugIns/` 或打包入发行目录）；`@kuaw/updater` 提供 Ed25519 签名前置校验与 `.delta` 增量更新（2 MB 应用改业务代码实测仅下约 `154 KB`）；`kuaw eject ios|android` 一键导出 Xcode 与 Android Gradle 独立上架工程（[自更新](./docs/guide.md#65-单文件安全自更新kuawupdater-与-kuaw-update-sign) / [移动端导出](./docs/guide.md#67-移动端独立上架壳工程kuaw-eject与软键盘避让--生命周期--系统分享)）。

## 实测数据与平台现状

性能与体积数据基于内置的 2 万行实时抓包示例 `examples/inspector`、标准档预编译底座与独立终端应用 [Kex](https://github.com/uxiew/kex) 实测（内存口径为进程独占物理内存：macOS `phys_footprint` / Windows `PrivateMemorySize64`）：

| 指标 | macOS arm64 | Windows 11 x64 | Linux x64 / arm64 | iOS / Android（无 JIT） |
| --- | --- | --- | --- | --- |
| **`inspector` 极简档（`--slim`）** | **`1.11 MB`** (`1,165,136 B`) | **`1.28 MB`** (`1,343,488 B`) | x64 **`1.16 MB`** / arm64 **`1.11 MB`** | 双切片 `.xcframework` / `16 KB` 对齐 `.apk` |
| **默认标准档底座（含 `sqlite+keychain+webview+wasm`）** | **`2.19 MB`** | **`2.27 MB`** | x64 **`2.32 MB`** / arm64 **`2.18 MB`** | 内置 `WAMR` 解释器 / iOS `wamrc` AOT |
| **`Kex` 单文件体积（`pty + keychain`）** | **`2.11 MB`** (`2,209,424 B`) | **`2.82 MB`** (`2,956,288 B`) | x64 **`2.76 MB`** (`2,894,808 B`) | 0 非系统动态库依赖 |
| **冷启动至 2 万行首帧** | **`134 ms`** | **`79.7 ms`** | Linux `aarch64` 实测 `~40 ms` | **`33.5 ms`**（无头压测宿主） |
| **2 万行实时表稳态独占内存** | **`38.7 MB`**（小应用 `24～30 MB`） | **`37.0 MB`** | 同微内核内存模型 | 120Hz 触屏惯性滚动 **0 白屏** |
| **无编译器封包（`kuaw pack`）** | **`0.27～0.62 秒`** | **`0.27～0.42 秒`** | **`0.27～0.61 秒`** | Xcode / Gradle 原生构建 |

`kuaw` 目前处于 **`v0.8.0`（`0.x` 开发期）**，接口在正式发 `1.0` 前仍可能调整。各平台真实测试进度如下（不虚标未上过真机的平台）：

| 平台 | 当前进度 | 已验证内容 | 升 `1.0` 前待补齐 |
| --- | --- | --- | --- |
| **macOS (`arm64` / Universal)** | **物理真机已实测** | 真窗口渲染与像素比对、中文输入法、`WKWebView` 与真 CEF 156 框架、7 个 `@kuaw-ext/*` 插件、多窗口搬家、`.app`/`.dmg` 与 `.delta` 自更新 | Apple Developer ID 商业证书签名与公证异机实测 |
| **Windows 11 (`x64`)** | **物理真机已实测** | Win11 25H2 真机（150% / 100% 双缩放）Direct2D、云母材质、微软拼音、`ConPTY` 与 `WebView2` 跨屏多窗口搬家、自更新、CI 真窗口自检 | 商业 Authenticode 代码签名证书与 Windows 真 CEF 验收包复核 |
| **Linux (`x64` / `arm64`)** | **Docker 真桌面已实测（待物理机）** | Docker 内真实 GTK4 桌面（X11 + Wayland）走通键鼠、fcitx5 拼音、托盘、全局热键、Orca 读屏、纯 Wayland EGL 3D 插件审计与 `.deb` 安装 | Ubuntu 24.04+ 物理机桌面与 `WebKitGTK` / 真 CEF 复核 |
| **iOS (`arm64`)** | **真 Xcode 工具链已编（待真机）** | `kuaw eject ios` 产出双切片 `.xcframework`，经真实 Xcode SDK 完整编译链接出真机与模拟器可执行程序 | Apple 开发者签名与 iPhone / iPad 物理真机实测 |
| **Android (`arm64-v8a`)** | **真 SDK 签名 APK 已编（待真机）** | `kuaw apk` 用官方 NDK 和 Kotlin 编译器直接出签名 `.apk`，并逐项审计成品；`kuaw eject android` 导出可用 Android Studio 打开的工程 | Android 物理真机安装与触控、输入法、WebView 实测 |

运行本机全套自动化验收门禁（49 步，含微内核单测、40 万帧 `ASan + UBSan` 模糊测试、严格类型检查、多语言插件/WAMR/重场景包/外挂浏览器内核与三端真窗口回归）：

```bash
pnpm test
```

## 文档与许可证

- [开发者手册与全量 API 参考](./docs/guide.md)：CLI 命令、全部组件与样式类、多窗口、系统与网络接口、原生扩展、自更新与移动端导出。
- [微内核架构与模块约定](./docs/architecture.md)：渲染线程分工、仓库目录结构，以及修改 C 内核与各平台宿主时不能破坏的约束。
- [模块化扩展、多语言 npm 插件与重场景演进规划](./docs/modular-roadmap.md)：`10 MB` 甜点体积双档基底、Rust / Go / C++ / Wasm 的 `npm` 级插件机制与五阶段落地规格。
- [路线辨析与同类框架对比](./docs/roadmap.md)：Vue 接入路线实测数据、第三方库选型边界与前期演进记录。

许可证为 [MIT](./LICENSE)。编入单文件产物的第三方开源代码声明列在 [NOTICE](./NOTICE) 中：`kuaw release` 与 `kuaw npm-pack --exts` 生成的发布包已自动附带该文件；若自行分发 `kuaw pack` / `kuaw build` 生成的单文件程序，请一并附上 `NOTICE`。
