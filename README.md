# kuaw

轻量级全平台（桌面 + 移动）原生 UI 框架。底层采用纯 **C11 / C++20 微内核 + `facebook/yoga` 布局引擎 + 无 JIT `quickjs-ng` + 各平台系统原生硬件矢量与文本渲染（macOS AppKit / CoreText、Windows Win32 / Direct2D / DirectWrite、Linux Wayland / GTK4 / PangoCairo、iOS UIKit / CoreText、Android Kotlin / StaticLayout 单缓冲 JNI）**，上层完整接入官方 **Vue 3（`@vue/runtime-core`）与零 Babel `.tsx`**。桌面三端打包产物均为**零外部依赖的 `~1 MB` 级单文件可执行程序**，内置跨平台异步 `fetch` 与系统原生桌面/移动服务，同一套 `.vue` / `.tsx` 代码在移动端无 JIT 模式下冷启动 `< 25 ms`、通过 `useViewport()` 自动适配窄屏竖向分栏零横向溢出、2 万行列表 120Hz 触屏惯性满帧滚动 **0 白屏**。

## 多端实测指标（v1.1 M6 完整交付基线）

所有数据均基于同一套 **20,000+ 行 50 条/秒实时抓包流 + 顶层浮动 `<Select>` 筛选 + `<VirtualTable>` 首尾冻结列/三态排序/零泄漏拖拽列宽/多行框选 CSV&TSV 导出 + `@kuaw/charts` 实时耗时 `<Sparkline>` + `<Split>` 自适应双栏 + 原生菜单/文件批量导入导出 + 跨平台统一无障碍树 + `.vue` / `.tsx` 混写界面** 示例应用 `examples/inspector` 实测：

| 指标 | macOS arm64 | Windows 11 x64 | Linux x64 / arm64 | iOS / Android 移动端（无 JIT） |
| --- | --- | --- | --- | --- |
| **单文件发布体积** | **`1.05 MB`** (`1,103,552 B`) | **`1.29 MB`** (`1,356,800 B`) | **`1.18 MB`** (x64) / **`1.13 MB`** (`1,183,160 B`) | 静态库 / `16 KB` 页对齐 `libkuaw.so` |
| **系统库依赖** | 仅系统 AppKit / CoreText | 仅 Win10+ 系统自带 DLL | 仅 `glibc 2.28`（GTK4 运行时 `dlopen`） | 仅系统 UIKit / Android NDK `liblog` |
| **零 C 编译器秒级封包（`kuaw pack`）** | **`0.27～0.33 秒`**（纯 JS SHA-256 重签） | **`0.27～0.42 秒`**（PE Overlay） | **`0.35～0.56 秒`**（ELF64 Overlay） | Xcode / Android Gradle 原生集成 |
| **冷启动至 2 万行首帧绘完** | **`134 ms`**（无头 **`12.7 ms`**） | **`79.7 ms`**（净开销 `32.3 ms`） | 同架构双线程微内核直出 | **`36.9 ms`**（390×844 @ 3x，门禁 `< 200 ms`） |
| **2 万+ 行滚动 / 120Hz 触屏惯性** | 平均 **`0.56 ms`/步**，**0 白屏** | C 主线程槽位直绑，**0 白屏** | C 主线程槽位直绑，**0 白屏** | 120Hz 惯性平均 **`0.004 ms`/帧**，**0 白屏** |
| **状态保持热更新（HMR）与断点** | `.vue` **`51 ms`** / `.tsx` **`44 ms`** | `--child` 双管道同构 | `--child` 双管道同构 | JS 断点期间 C 主线程滚动/分栏照常 120Hz 跟手 |
| **读屏无障碍、响应式视口与原生网络** | `NSAccessibility` / `NSURLSession` | `WM_GETOBJECT`→UIA / `WinHTTP` | Wayland `preedit` / Portal / `libcurl`+POSIX | VoiceOver / TalkBack / 灵动岛避让与竖屏分栏自适应 |

## 核心架构与内置能力

- **`.vue` SFC 与 `.tsx` 同树一等公民 + 一键脚手架（`kuaw init`）**：同一个 `createApp()` 实例内无缝混写 `<script setup lang="ts">` 单文件组件与强类型 `.tsx` 函数组件，完整支持 `v-model`、`KeepAlive`、`Suspense`、插槽、`Pinia`、`VueUse` 与 `vue-tsc`（含 `.tsx` JSX 组件属性）严格类型校验；`kuaw init <目录>` 一键生成开箱即用的纯 ESM 跨端项目与 VS Code `9229` 源码断点配置。
- **M1–M6 全平台原生组件、顶层浮层、零膨胀矢量微图表、触屏物理、读屏无障碍与系统/网络服务矩阵**：
  - **布局、顶层浮动平面（`<Overlay>` / `<Popover>` / `<Select>`）、文本对齐与工作台键盘引擎（`useHotkey()`）**：`<View>`（支持 `floating` 顶层绝对定位平面与 `@drag` 跨端拖拽手柄）、`<Overlay>` / `<Popover>` / 泛型 `<Select>`（基于 `NF_FLOAT` 与 `measureNode` 视口几何测量彻底逃逸 `<ScrollView>` / `<Split>` 裁剪区，内置视口边界自动翻转夹紧、透明空白区点击穿透与 LIFO 键盘导航）、`<Text>`（`text-left` / `text-center` / `text-right` 零重排对齐）、`<Button>`、`<Input>`（`placeholder`、`multiline`、`password` UTF-8 码点脱敏、拼音安全 `@enter` 与 `focus()/blur()`），在 `100%..300%` 缩放下全树严格对齐物理整像素。
  - **硬件加速矢量图形（`<Svg>` / `<Icon>`）与零 C 膨胀微图表包（`@kuaw/charts`）**：C11 零依赖 W3C SVG Path（含椭圆弧 `A/a`、二次曲线 `Q/T` 升阶）与 `<svg viewBox>` 编译器直驱系统硬件矢量管线，内置 19 枚强类型工作台图标；`@kuaw/charts` 提供内置 LTTB（Largest-Triangle-Three-Buckets）保峰降采样的 `<Sparkline>` 与 `<BarChart>`，直接编译为 `K_SVG` 指令流（C 微内核 `0` 字节膨胀，颜色天然跟随亮/暗主题零延迟热切）。
  - **分栏、滚动容器、专业级 `<VirtualTable>` 与 120Hz 触屏惯性物理**：`<Split>`（双向夹紧、横纵动态热切归位、桌面 `±4 DIP` / 触屏 `±12 DIP` 热区）、`<ScrollView>`（双 Yoga 根纵轴不压扁子项、嵌套触底冒泡）、`<VirtualList>` 与 C 托管零白屏 `<VirtualTable>`（内置与数据列宽同步的表头栏、首尾冻结列 `pinned: 'left' | 'right'` 与 `1px` 分隔线、0 行重传横向列平移 `setColumnOffset`、点击列头 `asc ↑ → desc ↓ → null` 三态排序、基于可变样式槽位 `allocMutableSid` 的 **120Hz 零行重传拖拽调列宽**，以及 `Click` / `Shift+Click` / `Mod+Click` 多行框选与 RFC 4180 CSV / TSV 一键剪贴板导出）。
  - **跨平台统一无障碍树（`OP_ARIA` / `core_ax_collect`）**：C 微内核统一为 macOS `NSAccessibility`、Windows `WM_GETOBJECT` COM `IAccessible`→UIA、iOS `UIAccessibility`（VoiceOver）、Android `AccessibilityNodeProvider`（TalkBack）与 `kuaw-headless` 投影同一棵语义树，自动合成 `<View @click>` 胶囊按钮并严格掩码密码框。
  - **系统原生服务、实时流式 `fetch`（SSE / NDJSON）与本地数据目录持久化（`OP_CMD` / `EV_REPLY` / `EV_HTTP_STREAM` 统一通道）**：单文件发布态内置与 Node 24 开发态 100% 同构的流式 `fetch`（响应头到达即兑现 `Response.body` `ReadableStream<Uint8Array>`，支持 `getReader()` / `tee()` / `for await`、跨 TCP 分片多字节 UTF-8 无损拼接、`parseSse` 与 `parseNdjson<T>` 流式解析，以及 `AbortController.abort()` / `break` 即时关闭底层系统套接字 / `WinHTTP` 句柄 / `libcurl` 会话），完整配备 `Headers`、`URL` / `URLSearchParams`、`TextEncoder` / `TextDecoder`（`{ stream: true }`）、`btoa` / `atob`、`structuredClone`、`performance.now()`、`setWindowTitle`、`clipboard.readText/writeText`、`showMenu`、`openFileDialog`、`openFilesDialog`、`saveFileDialog`、`focusNode`/`blurField` 以及 `fs.{readText, writeText, exists, mkdir, remove, dataDir}`。
  - **零 sysroot Linux 双架构交叉编译、Android 单缓冲 JNI 与零编译器秒级封包**：Linux 宿主通过类型化 `dlopen` 绑定系统 GTK4 / PangoCairo，在 macOS 或 Windows 上仅用 `zig 0.17` 即可直接交叉编译出 `< 1.2 MB` 的 `linux-x64` 与 `linux-arm64` 单文件 ELF64 程序；Android 宿主将整帧绘制指令一次性编码进单块 `DirectByteBuffer`（**每帧仅 1 次 JNI 调用** + C 侧 512 槽位文字测量缓存 + Android 15–17 `16 KB` 页对齐）；`kuaw pack`（省略 `--target` 时默认当前宿主系统）支持在无任何 C 编译器的机器上 `< 0.6 秒` 生成 macOS / Windows / Linux 单文件应用（支持 `KUAW_STUB_URL` 镜像自动拉取与 `KUAW_STUB_SHA256` 校验）。
- **双线程二进制帧协议（`KUAW` v1，20 条指令）**：40 万帧 `ASan + UBSan` 畸形帧（覆盖全部 20 条指令与 11 类系统服务/流式网络/焦点/几何测量命令、触屏手势、惯性步进、安全区与无障碍树遍历）模糊测试 **0 崩溃、0 越界、0 泄漏**。
- **构建缓存与产物 100% 仓外隔离**：第三方源码（`Yoga`、`QuickJS-NG`）、`.o` 目标文件、Zig 交叉编译缓存与打包产物统一放置在 `${KUAW_BUILD_DIR:-/tmp/kuaw-build}`；仓库保持 **零 Rust/Cargo、零 CommonJS、零二进制构建残留**。

## 快速上手

### 环境要求

- **Node.js** `>= 24`（原生 TypeScript 执行）与 **pnpm**
- **使用预编译基底秒级封包（`kuaw pack`）**：**无需安装任何 C/C++ 编译器或 Xcode 工具链**（支持 `macos` `x64`/`arm64`、`windows` `x64`、`linux` `x64`/`arm64`）
- **从 C 源码全量编译（`kuaw build`）**：macOS 需 `clang`（Xcode Command Line Tools）；交叉编译 Windows 与 Linux（`x64` / `arm64`）需 `zig 0.17`；编译 iOS / Android 原生库按需配置 Xcode iOS SDK 或 `ANDROID_NDK_HOME`（亦可直接引用 `native/platform/android/CMakeLists.txt`）

先运行环境自检：

```bash
node packages/cli/bin/kuaw.mjs doctor
```

### 一键创建新项目、开发、秒级封包、交叉编译与自动化门禁

```bash
# 0. 零样板初始化一个纯 ESM + Vue 3 + .tsx + useViewport 自适应项目
node packages/cli/bin/kuaw.mjs init ./my-workbench --title "跨端工作台"

# 1. 开发模式：自动增量编译原生宿主、拉起窗口、开启 <60ms HMR 与 9229 调试端口
pnpm dev

# 2. 零 C 编译器秒级单文件封包（< 0.35 秒注入 JS 包并完成纯 JS Mach-O SHA-256 重签 / PE / ELF64 封包）
pnpm pack:macos
pnpm pack:windows
pnpm pack:linux

# 3. 从 C/C++ 源码全量编译单文件可执行程序至 /tmp/kuaw-build/dist/（Linux 支持 --arch x64|arm64）
pnpm build:macos
pnpm build:windows
pnpm build:linux

# 4. 运行全套自动化验收门禁（14 步 235 项断言：121 项单测、40 万帧 ASan+UBSan Fuzz、24 项类型反查、三大桌面单文件构建审计、
#    无头宿主 23 项回归（含流式 fetch/SSE/NDJSON 实时断连、Select 顶层浮层、VirtualTable 首尾冻结列/多行框选 CSV&TSV 导出/三态排序/拖拽列宽与 @kuaw/charts）、零编译器封包、kuaw init 脚手架闭环、Linux/iOS/Android 三端宿主 ASan 检验、移动端 120Hz 惯性压测、9 项洁癖检查）
pnpm test
```

> **提示**：不执行 `pnpm install` 也能直接运行 `init` / `dev` / `build` / `pack` / `test`（CLI 会在隔离构建目录自动准备所需依赖）；若希望编辑器（VS Code / Zed）获得完整的 TypeScript 与 Volar 组件类型提示，可在仓库根目录执行一次 `pnpm install`。

### 响应式视口、异步 `fetch` 与系统原生菜单示例

```tsx
import { clipboard, Icon, ScrollView, showMenu, Text, useViewport, View } from '@kuaw/vue';

export function EndpointCard(props: { method: string; endpoint: string }) {
  const vp = useViewport();
  async function onMenu(e: { x: number; y: number; stopPropagation(): void }) {
    e.stopPropagation();
    const act = await showMenu([
      { id: 'copy', label: '复制请求地址', shortcut: '⌘C' },
      { separator: true },
      { id: 'probe', label: '立即发起探测请求' },
    ], e);
    if (act === 'copy') await clipboard.writeText(props.endpoint);
    else if (act === 'probe') {
      const res = await fetch(props.endpoint, { method: props.method });
      await clipboard.writeText(`${res.status}: ${await res.text()}`);
    }
  }
  return (
    <ScrollView class={vp.compact ? 'col grow gap-6 p-8 bg-panel' : 'col grow gap-8 p-10 rounded-6 border-1 border-line bg-panel'}>
      <View
        class="row items-center gap-6 p-8 rounded-6 bg-surface border-1 border-line"
        hoverClass="bg-control border-accent"
        onContextmenu={onMenu}
      >
        <Icon name="activity" size={14} class="text-accent" />
        <Text class="text-12 bold">{props.method}</Text>
        <Text class="text-12 text-muted ellipsis">{props.endpoint}</Text>
      </View>
    </ScrollView>
  );
}
```

## 目录结构

```text
kuaw/
├── .github/workflows/       # CI 多平台自动化门禁与五端预编译 kuaw-stub-* 构建发布流水线
├── native/                  # C11 / C++20 原生微内核与六大宿主（100% 仓外构建隔离）
│   ├── include/kuaw.h       # 跨平台微内核公共 ABI、KUAW v1 二进制协议契约与平台层钩子
│   ├── core/                # 正交解耦微内核：core.c(布局/协议)、input.c(指针/120Hz 触屏/键盘)、a11y.c(读屏/脱敏)、field.c、svg.c、http.c、pack.c
│   ├── js/js.c              # 嵌入式无 JIT QuickJS-NG 工作线程与 UTF-8/Win32 宽路径文件系统桥
│   ├── headless/headless.c  # 零 GUI 依赖纯 C11 跨平台无头测试宿主（JSON-line REPL）
│   └── platform/            # 五端原生渲染与输入宿主（macos / windows / linux / ios / android）
├── packages/
│   ├── runtime/             # @kuaw/runtime：帧编码器、16 位可变/驻留样式表、系统服务与流式 HTTP（desktop.ts）、同构 SSE/NDJSON（sse.ts）、分层 Web 标准前奏（prelude/*）
│   ├── vue/                 # @kuaw/vue：Vue 3 createRenderer、分层组件（primitives/icons/split/overlay/virtual）、useViewport/useHotkey、HMR 与严格 jsx-runtime
│   ├── charts/              # @kuaw/charts：零 C 体积膨胀的 LTTB 保峰降采样硬件矢量微图表包（Sparkline / BarChart）
│   └── cli/                 # @kuaw/cli：项目脚手架（init）、增量开发服务（dev-server）、SFC/TSX 编译器、秒级封包（packer）与二进制审计（binary-audit）
├── examples/
│   └── inspector/           # 跨桌面与移动端自适应报文检视工作台（50/s 实时流、顶层 Select 筛选、冻结列/多选导出/排序/调列宽 VirtualTable、Sparkline 趋势、横/纵自适应 Split）
├── tests/                   # 端到端自动化门禁套件（14 步 235 项断言：121 项单测、40 万帧 Fuzz、24 项类型反查、23 项无头门禁、封包、脚手架、M5 移动端与 9 项洁癖门禁）
└── docs/
    ├── guide.md             # 开发者手册与全量 API 参考（CLI、组件、原子类、主题、useViewport/useHotkey、fetch/系统服务、无障碍与无头 REPL）
    ├── architecture.md      # 微内核 v1 工程化分层设计、模块边界与 M2–M5 全平台架构规范
    ├── m1-report.md         # M1 正式建仓与 macOS / Windows 11 双端真机实测报告
    └── roadmap.md           # Vue 接入路线辨析、社区轮子复用边界、M0–M5 演进与 M6–M9（v1.1→v2.0）后续规划
```

## 深入文档

- [开发者手册与全量 API 参考（组件 / 样式 / 主题 / `useViewport` / `fetch` / CLI / 无头测试）](./docs/guide.md)
- [微内核 v1 架构规范与 M2–M5 全平台能力契约](./docs/architecture.md)
- [M1 双端（macOS arm64 & Windows 11 真机）工程化实测报告](./docs/m1-report.md)
- [Vue 接入路线辨析、社区轮子查重与 M0–M5 路线图](./docs/roadmap.md)
