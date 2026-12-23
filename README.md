# kuaw

轻量级全平台（桌面 + 移动）原生 UI 框架。底层采用纯 **C11 / C++20 微内核 + `facebook/yoga` 布局引擎 + 无 JIT `quickjs-ng` + 各平台系统原生硬件矢量与文本渲染（macOS AppKit / CoreText、Windows Win32 / Direct2D / DirectWrite、Linux Wayland / GTK4 / PangoCairo、iOS UIKit / CoreText、Android Kotlin / StaticLayout 单缓冲 JNI）**，上层完整接入官方 **Vue 3（`@vue/runtime-core`）与零 Babel `.tsx`**。桌面三端打包产物均为**零外部依赖的 `~1 MB` 级单文件可执行程序**，同一套 `.vue` / `.tsx` 业务代码**零行修改**即可在移动端无 JIT 模式下冷启动 `< 25 ms`、2 万行列表 120Hz 触屏惯性满帧滚动 **0 白屏**。

## 多端实测指标（M1–M5 全量基线）

所有数据均基于**零修改**的同一套 **20,000+ 行 50 条/秒实时抓包流 + `<Split>` 双栏工作台 + `<Svg>/<Icon>` 矢量工具栏 + 原生右键/长按弹出菜单与文件导入导出 + 跨平台统一无障碍树 + `.vue` / `.tsx` 混写界面** 示例应用 `examples/inspector` 实测：

| 指标 | macOS arm64 | Windows 11 x64 | Linux x64 / arm64 | iOS / Android 移动端（无 JIT） |
| --- | --- | --- | --- | --- |
| **单文件发布体积** | **`0.97 MB`** (`1,019,392 B`) | **`1.23 MB`** (`1,292,288 B`) | **`1.11 MB`** (x64) / **`1.06 MB`** (arm64) | 静态库 / `16 KB` 页对齐 `libkuaw.so` |
| **系统库依赖** | 仅系统 AppKit / CoreText | 仅 Win10+ 系统自带 DLL | 仅 `glibc 2.28`（GTK4 运行时 `dlopen`） | 仅系统 UIKit / Android NDK `liblog` |
| **零 C 编译器秒级封包（`kuaw pack`）** | **`0.27 秒`**（纯 JS SHA-256 重签） | **`0.25 秒`**（PE Overlay） | **`0.22～0.23 秒`**（ELF64 Overlay） | Xcode / Android Gradle 原生集成 |
| **冷启动至 2 万行首帧绘完** | **`134 ms`**（无头 **`7.8 ms`**） | **`79.7 ms`**（净开销 `32.3 ms`） | 同架构双线程微内核直出 | **`23.3 ms`**（390×844 @ 3x，门禁 `< 200 ms`） |
| **2 万+ 行滚动 / 120Hz 触屏惯性** | 平均 **`0.56 ms`/步**，**0 白屏** | C 主线程槽位直绑，**0 白屏** | C 主线程槽位直绑，**0 白屏** | 120Hz 惯性平均 **`0.004 ms`/帧**，**0 白屏** |
| **状态保持热更新（HMR）与断点** | `.vue` **`51 ms`** / `.tsx` **`44 ms`** | `--child` 双管道同构 | `--child` 双管道同构 | JS 断点期间 C 主线程滚动/分栏照常 120Hz 跟手 |
| **读屏无障碍、原生输入法与安全区** | `NSAccessibility` / `NSTextField` | `WM_GETOBJECT`→UIA / `MSFTEDIT` | Wayland `preedit` / `xdg-desktop-portal` | VoiceOver / TalkBack / 灵动岛与手势条自动避让 |

## 核心架构与内置能力

- **`.vue` SFC 与 `.tsx` 同树一等公民（五端零修改复用）**：同一个 `createApp()` 实例内无缝混写 `<script setup lang="ts">` 单文件组件与强类型 `.tsx` 函数组件，完整支持 `v-model`、`KeepAlive`、`Suspense`、插槽、`Pinia`、`VueUse` 与 `vue-tsc` 严格类型校验。
- **M1–M5 全平台原生组件、触屏物理、读屏无障碍与系统服务矩阵**：
  - **布局、高分屏像素对齐与移动端安全区**：`<View>`、`<Text>`（中日韩与超长 URL 精确折行 / 单行省略）、`<Button>`、`<Input>`（`placeholder`、`multiline`、`password` UTF-8 码点脱敏），在 `100% / 125% / 150% / 200% / 275% (Android QHD) / 300% (iOS 3x Retina)` 缩放下全树严格对齐物理整像素；`core_safe_insets` 自动将 iPhone 灵动岛/刘海与 iOS/Android 底部手势导航条注入根容器内边距，**业务代码零修改自动避让**。
  - **硬件加速矢量图形（`<Svg>` / `<Icon>`）**：C11 零依赖 W3C SVG Path（含椭圆弧 `A/a`、二次曲线 `Q/T` 升阶）与 `<svg viewBox>` 编译器直驱 `CoreGraphics CGPath`（macOS / iOS）、`Direct2D ID2D1PathGeometry`（Windows）、`Cairo`（Linux）与硬件加速 `android.graphics.Path`（Android），颜色天然跟随主题热切与 `hoverClass`，内置 16 枚常用工作台矢量图标且编译体积开销仅 `~16 KB`。
  - **分栏、滚动容器与 120Hz 帧率无关触屏惯性物理**：`<Split>`（双向 `min` / `minSecond` 夹紧、桌面 `±4 DIP` / 触屏手指 `±12 DIP` 自适应抓取热区、`v-model:size`）、`<ScrollView>`（双 Yoga 根纵轴不压扁子项、桌面滚轮与移动端触屏嵌套触底冒泡）、`<VirtualList>` 与 C 托管零白屏 `<VirtualTable>`。微内核内置 `8 DIP` 轻点/滑动防误触分流、帧率无关指数衰减惯性积分（$\tau = 0.325\text{ s}$，60Hz / 90Hz / 120Hz ProMotion 终点严格一致）与滑行中途轻触急停（Catch-to-Stop 零误触行点击）。
  - **跨平台统一无障碍树（`OP_ARIA` / `core_ax_collect`）**：C 微内核统一为 macOS `NSAccessibility`、Windows `WM_GETOBJECT` COM `IAccessible`→UIA、iOS `UIAccessibility`（VoiceOver）、Android `AccessibilityNodeProvider`（TalkBack）与 `kuaw-headless` 投影同一棵语义树，自动合成 `<View @click>` 胶囊按钮并严格掩码密码框。
  - **系统原生服务（`OP_CMD` / `EV_REPLY` 统一通道）**：`clipboard.readText/writeText`、`showMenu`（macOS `NSMenu` / Windows `TrackPopupMenuEx` / Linux `GtkPopoverMenu` / iOS `UIAlertControllerStyleActionSheet` / Android `PopupMenu`）、`openFileDialog` / `saveFileDialog`（macOS `NSOpenPanel` / Windows `IFileDialog` / Linux `xdg-desktop-portal` `GtkFileDialog` / Android SAF）及跨平台 UTF-8 `fs.readText/writeText`。
  - **零 sysroot Linux 双架构交叉编译、Android 单缓冲 JNI 与零编译器秒级封包**：Linux 宿主通过类型化 `dlopen` 绑定系统 GTK4 / PangoCairo，在 macOS 或 Windows 上仅用 `zig 0.17` 即可直接交叉编译出 `< 1.15 MB` 的 `linux-x64` 与 `linux-arm64` 单文件 ELF64 程序；Android 宿主将整帧绘制指令一次性编码进单块 `DirectByteBuffer`（**每帧仅 1 次 JNI 调用** + C 侧 512 槽位文字测量缓存 + Android 15–17 `16 KB` 页对齐）；`kuaw pack` 支持在无任何 C 编译器的机器上 `< 0.3 秒` 生成 macOS / Windows / Linux 单文件应用。
- **双线程二进制帧协议（`KUAW` v1，20 条指令）**：40 万帧 `ASan + UBSan` 畸形帧（覆盖全部 20 条指令、触屏手势、惯性步进、安全区与无障碍树遍历）模糊测试 **0 崩溃、0 越界、0 泄漏**。
- **构建缓存与产物 100% 仓外隔离**：第三方源码（`Yoga`、`QuickJS-NG`）、`.o` 目标文件、Zig 交叉编译缓存与打包产物统一放置在 `${KUAW_BUILD_DIR:-/tmp/kuaw-build}`；仓库保持 **零 Rust/Cargo、零 CommonJS、零二进制构建残留**。

## 快速上手

### 环境要求

- **Node.js** `>= 24`（原生 TypeScript 执行）与 **pnpm**
- **使用预编译基底秒级封包（`kuaw pack`）**：**无需安装任何 C/C++ 编译器或 Xcode 工具链**（支持 `macos`、`windows`、`linux` `x64`/`arm64`）
- **从 C 源码全量编译（`kuaw build`）**：macOS 需 `clang`（Xcode Command Line Tools）；交叉编译 Windows 与 Linux（`x64` / `arm64`）需 `zig 0.17`；编译 iOS / Android 原生库按需配置 Xcode iOS SDK 或 `ANDROID_NDK_HOME`（亦可直接引用 `native/platform/android/CMakeLists.txt`）

先运行环境自检：

```bash
node packages/cli/bin/kuaw.mjs doctor
```

### 开发、秒级封包、全量交叉编译与自动化门禁

```bash
# 1. 开发模式：自动增量编译原生宿主、拉起窗口、开启 <60ms HMR 与 9229 调试端口
pnpm dev

# 2. 零 C 编译器秒级单文件封包（< 0.3 秒注入 JS 包并完成纯 JS Mach-O SHA-256 重签 / PE / ELF64 封包）
pnpm pack:macos
pnpm pack:windows
pnpm pack:linux

# 3. 从 C/C++ 源码全量编译单文件可执行程序至 /tmp/kuaw-build/dist/（Linux 支持 --arch x64|arm64）
pnpm build:macos
pnpm build:windows
pnpm build:linux

# 4. 运行全套自动化验收门禁（110 项单测、40 万帧 ASan+UBSan Fuzz、14 项类型反查、三大桌面单文件构建审计、
#    无头宿主、零编译器封包、Linux/iOS/Android 三端宿主 ASan 检验、移动端无 JIT 120Hz 惯性压测、HMR、断点、洁癖检查）
pnpm test
```

> **提示**：不执行 `pnpm install` 也能直接运行 `dev` / `build` / `pack` / `test`（CLI 会在隔离构建目录自动准备所需依赖）；若希望编辑器（VS Code / Zed）获得完整的 TypeScript 与 Volar 组件类型提示，可在仓库根目录执行一次 `pnpm install`。

### 矢量图标与系统原生菜单示例

```tsx
import { clipboard, Icon, ScrollView, showMenu, Text, View } from '@kuaw/vue';

export function EndpointCard(props: { method: string; url: string }) {
  async function onMenu(e: { x: number; y: number; stopPropagation(): void }) {
    e.stopPropagation();
    const act = await showMenu([
      { id: 'copy', label: '复制请求地址', shortcut: '⌘C' },
      { separator: true },
      { id: 'curl', label: '复制 cURL 命令' },
    ], e);
    if (act === 'copy') await clipboard.writeText(props.url);
  }
  return (
    <ScrollView class="col grow gap-8 p-10 rounded-6 border-1 border-line bg-panel">
      <View
        class="row items-center gap-6 p-8 rounded-6 bg-surface border-1 border-line"
        hoverClass="bg-control border-accent"
        onContextmenu={onMenu}
      >
        <Icon name="activity" size={14} class="text-accent" />
        <Text class="text-12 bold">{props.method}</Text>
        <Text class="text-12 text-muted ellipsis">{props.url}</Text>
      </View>
    </ScrollView>
  );
}
```

## 目录结构

```text
kuaw/
├── native/                  # C11 / C++20 微内核（core.c, field.c, svg.c, pack.c, js.c）、无头宿主（headless.c）与五端原生宿主（macos / windows / linux / ios / android）
├── packages/
│   ├── runtime/             # @kuaw/runtime：KUAW v1 帧编码器、16 位样式驻留表、系统服务（desktop.ts）、Node 管道宿主
│   ├── vue/                 # @kuaw/vue：Vue 3 createRenderer、内置组件（Svg/Icon/Split/ScrollView/VirtualTable）、无障碍属性、HMR 与 jsx-runtime
│   └── cli/                 # kuaw CLI：单模块增量开发服务器、SFC/TSX 编译器、零编译器三端秒级封包器（packer.ts）与全平台构建器
├── examples/
│   └── inspector/           # 跨桌面与移动端零修改抓包与调试工作台（50/s 实时流、Split 分栏、SVG 图标、原生菜单、剪贴板、JSON 导入导出、2 万+ 行虚拟表）
├── tests/                   # 端到端自动化门禁套件（110 项单测、40 万帧 Fuzz、类型反查、无头宿主、三端秒级封包、M5 多平台与 120Hz 移动端门禁、HMR、CDP 断点、洁癖检查）
└── docs/
    ├── architecture.md      # 微内核 v1 工程化与 M2–M5 全平台原语/系统服务/无障碍/封包/触屏架构规范
    ├── m1-report.md         # M1 正式建仓与 macOS / Windows 11 双端真机实测报告
    └── roadmap.md           # Vue 接入路线辨析、社区轮子复用边界与 M0–M5 演进路线图
```

## 深入文档

- [微内核 v1 架构规范与 M2–M5 全平台能力契约](./docs/architecture.md)
- [M1 双端（macOS arm64 & Windows 11 真机）工程化实测报告](./docs/m1-report.md)
- [Vue 接入路线辨析、社区轮子查重与 M0–M5 路线图](./docs/roadmap.md)
