# kuaw

轻量级跨平台原生桌面 UI 框架。底层采用纯 **C11 / C++20 微内核 + `facebook/yoga` 布局引擎 + `quickjs-ng` + 系统原生硬件矢量与文本渲染（AppKit / CoreGraphics / CoreText 与 Win32 / Direct2D / DirectWrite）**，上层完整接入官方 **Vue 3（`@vue/runtime-core`）与零 Babel `.tsx`**，打包产物为**零外部依赖的 `~1 MB` 级单文件可执行程序**。

## 双端实测指标（M1–M4 基线）

所有数据均基于包含 **20,000+ 行 50 条/秒实时抓包流 + `<Split>` 双栏工作台 + `<Svg>/<Icon>` 矢量工具栏 + 原生右键弹出菜单 / 文件导入导出 + 跨平台统一无障碍树 + `.vue` / `.tsx` 混写界面** 的示例应用 `examples/inspector` 实测（macOS arm64 & Windows 11 Build 26200 @ 150% DPI）：

| 指标 | macOS arm64 | Windows 11 x64 | 说明 |
| --- | --- | --- | --- |
| **单文件发布体积** | **`0.97 MB`** (`1,019,392 B`) | **`1.23 MB`** (`1,292,288 B`) | 含微内核 + SVG + 统一无障碍树 + Yoga + QuickJS-NG + Vue 3，**0 第三方 DLL/dylib** |
| **零 C 编译器单文件封包（`kuaw pack`）** | **`0.27 秒`**（`0.97 MB`） | **`0.25 秒`**（`1.23 MB`） | 纯 Node.js 注入 JS 包并重签 Mach-O SHA-256 `CS_CodeDirectory` / PE Overlay，**零 `clang`/`zig`/`codesign`/`otool` 依赖**，支持幂等重封包 |
| **冷启动至首帧绘完** | **`134 ms`**（无头宿主 **`7.8 ms`**） | **`79.7 ms`**（净开销 `32.3 ms`） | 首帧直出 2 万行双栏工作台完整界面；纯 C `kuaw-headless` 零 GUI 依赖启动快 ~10 倍 |
| **2 万+ 行 50/s 实时流与重负载滚屏** | 平均 **`0.56 ms`/步**，**0 白屏行** | 同架构 C 主线程槽位直绑，**0 白屏行** | 50 条/秒持续灌流突破 2 万行并叠加业务重负载快甩，稳态内存 **`28～54 MB`**（红线 `< 65 MB`） |
| **状态保持热更新（HMR）** | `.vue` **`51 ms`** / `.tsx` **`44 ms`** | 同架构跨平台管道推送 | 窗口不重启，输入框文字、Pinia 状态与滚动位置完整保留 |
| **源码断点停住时交互响应** | 拖窗最大间隔 **`15.8～24.3 ms`** | 拖窗最大间隔 **`7.04 ms`** | JS 停在断点期间，窗口缩放、表格滚动、`<Split>` 分栏拖拽与滚动条拖拽在 C 主线程照常 120Hz 跟手 |
| **读屏无障碍、原生输入法与桌面服务** | `NSAccessibility` / `NSTextField` / `NSMenu` / `NSOpenPanel` | `WM_GETOBJECT` `IAccessible`→UIA / `MSFTEDIT` / `IFileDialog` | VoiceOver 与 Windows Narrator/NVDA 语义对齐（胶囊按钮文本合成、密码圆点脱敏、`aria-hidden` 屏蔽） |

## 核心架构与内置能力

- **`.vue` SFC 与 `.tsx` 同树一等公民**：同一个 `createApp()` 实例内无缝混写 `<script setup lang="ts">` 单文件组件与强类型 `.tsx` 函数组件，完整支持 `v-model`、`KeepAlive`、`Suspense`、插槽、`Pinia`、`VueUse` 与 `vue-tsc` 严格类型校验。
- **M1–M4 原生桌面组件、读屏无障碍与系统服务矩阵**：
  - **布局与基础控件**：`<View>`、`<Text>`（中日韩与超长 URL 精确折行 / 单行省略）、`<Button>`、`<Input>`（`placeholder`、`multiline`、`password` UTF-8 码点脱敏与系统级安全防复制）。
  - **硬件加速矢量图形（`<Svg>` / `<Icon>`）**：C11 零依赖 W3C SVG Path（含椭圆弧 `A/a`、二次曲线 `Q/T` 升阶）与 `<svg viewBox>` 编译器直驱 `CoreGraphics CGPath` 与 `Direct2D ID2D1PathGeometry`，任意 DPI 缩放锐利无锯齿，颜色天然跟随主题热切与 `hoverClass`，内置 16 枚常用工作台矢量图标且编译体积开销仅 `~16 KB`。
  - **分栏与滚动容器**：`<Split>`（双向 `min` / `minSecond` 夹紧、`±4 DIP` 热区、原生缩放光标、`v-model:size`）、`<ScrollView>`（双 Yoga 根纵轴不压扁子项、嵌套滚轮触底冒泡）、`<VirtualList>` 与 C 托管零白屏 `<VirtualTable>`（共用 C 原生可拖拽滚动条）。
  - **跨平台统一无障碍树（`OP_ARIA` / `core_ax_collect`）**：全组件支持强类型 `ariaLabel` / `aria-label`、`ariaHidden` / `aria-hidden` 与 `role`（`'none' | 'text' | 'button' | 'input' | 'image' | 'splitter'`）。C 微内核统一为 macOS `NSAccessibility`、Windows `WM_GETOBJECT` COM `IAccessible`（系统 `UIAutomationCore` 自动桥接为完整 UIA 树，仅增 `+13 KB` 且无读屏器时零内存开销）与 `kuaw-headless` 投影同一棵语义树，自动将 `<View @click>` 胶囊合成为单颗读屏按钮并严格掩码密码框。
  - **系统桌面服务（`OP_CMD` / `EV_REPLY` 双端统一通道）**：`clipboard.readText/writeText`、`showMenu`（macOS `NSMenu` / Windows `TrackPopupMenuEx`，支持禁用、勾选、分隔线与快捷键标注）、`openFileDialog` / `saveFileDialog`（macOS `NSOpenPanel`/`NSSavePanel` / Windows COM `IFileOpenDialog`/`IFileSaveDialog`）及跨平台 UTF-8 `fs.readText/writeText`，在发布单文件（QuickJS）与 `kuaw dev`（Node `--inspect`）下行为 100% 一致。
  - **纯 C 跨平台无头测试器（`kuaw-headless`）与零编译器秒级封包（`kuaw pack`）**：`kuaw-headless` 完全剥离 AppKit / Win32 GUI 依赖，在 CI、SSH 或沙箱终端中以 `~7.8 ms` 首帧冷启动与 `0` 系统 stderr 噪音执行完整 UI 自动化与无障碍树断言；`kuaw pack` 在无任何 C/C++ 工具链与系统 `codesign` 的机器上仅凭 Node.js `< 0.3 秒` 生成通过 Apple Silicon `--strict` 校验的独立单文件应用。
- **双线程二进制帧协议（`KUAW` v1，20 条指令）**：40 万帧 `ASan + UBSan` 畸形帧（覆盖全部 20 条指令及随机无障碍树遍历与动作触发）模糊测试 **0 崩溃、0 越界、0 泄漏**。
- **构建缓存与产物 100% 仓外隔离**：第三方 C/C++ 源码（`Yoga`、`QuickJS-NG`）、`.o` 目标文件、Zig 交叉编译缓存与打包产物统一放置在 `${KUAW_BUILD_DIR:-/tmp/kuaw-build}`。仓库自身保持 **零 Rust/Cargo、零 CommonJS、零二进制构建残留**，在 macOS 上即可用 `zig 0.17` 直接交叉编译出单文件 Windows `.exe`，或用 `kuaw pack` 零编译器秒级封包。

## 快速上手

### 环境要求

- **Node.js** `>= 24`（原生 TypeScript 执行）与 **pnpm**
- **使用预编译基底秒级封包（`kuaw pack`）**：**无需安装任何 C/C++ 编译器或 Xcode 工具链**
- **从 C 源码全量编译（`kuaw build` / `kuaw dev` 首次建宿主）**：macOS 需 `clang`（Xcode Command Line Tools），Windows 版需 `zig 0.17`

先运行环境自检：

```bash
node packages/cli/bin/kuaw.mjs doctor
```

### 开发、秒级封包、全量编译与自动化门禁

```bash
# 1. 开发模式：自动增量编译原生宿主、拉起窗口、开启 <60ms HMR 与 9229 调试端口
pnpm dev

# 2. 零 C 编译器秒级单文件封包（< 0.3 秒注入 JS 包并完成纯 JS Mach-O SHA-256 重签 / PE 封包）
pnpm pack:macos
pnpm pack:windows

# 3. 从 C/C++ 源码全量静态编译单文件可执行程序至 /tmp/kuaw-build/dist/
pnpm build:macos
pnpm build:windows

# 4. 运行全套自动化验收门禁（103 项单测、40 万帧 ASan+UBSan Fuzz、14 项类型反查、无头宿主、无编译器封包、50/s 实时流压测、HMR、断点、洁癖检查）
pnpm test
```

> **提示**：不执行 `pnpm install` 也能直接运行 `dev` / `build` / `test`（CLI 会在隔离构建目录自动准备所需依赖）；若希望编辑器（VS Code / Zed）获得完整的 TypeScript 与 Volar 组件类型提示，可在仓库根目录执行一次 `pnpm install`。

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
├── native/                  # C11 / C++20 微内核（core.c, field.c, svg.c, pack.c, js.c）、无头宿主（headless.c）与 macOS / Windows 原生壳
├── packages/
│   ├── runtime/             # @kuaw/runtime：KUAW v1 帧编码器、16 位样式驻留表、桌面系统服务（desktop.ts）、Node 管道宿主
│   ├── vue/                 # @kuaw/vue：Vue 3 createRenderer、内置桌面组件（Svg/Icon/Split/ScrollView/VirtualTable）、无障碍属性、HMR 与 jsx-runtime
│   └── cli/                 # kuaw CLI：单模块增量开发服务器、SFC/TSX 编译器、零编译器秒级封包器（packer.ts）与全量构建器
├── examples/
│   └── inspector/           # 桌面抓包与调试工作台（50/s 实时流、Split 分栏、SVG 图标、原生菜单、剪贴板、JSON 导入导出、2 万+ 行虚拟表）
├── tests/                   # 端到端自动化门禁套件（单测、40 万帧 Fuzz、类型反查、纯 C 无头宿主、无编译器封包、实时流压测、HMR、CDP 断点、洁癖检查）
└── docs/
    ├── architecture.md      # 微内核 v1 工程化、M2–M4 原语与系统服务/无障碍/封包架构规范
    ├── m1-report.md         # M1 正式建仓与 macOS / Windows 11 双端真机实测报告
    └── roadmap.md           # Vue 接入路线辨析、社区轮子复用边界与 M0–M5 演进路线图
```

## 深入文档

- [微内核 v1 架构规范与 M2–M4 系统能力契约](./docs/architecture.md)
- [M1 双端（macOS arm64 & Windows 11 真机）工程化实测报告](./docs/m1-report.md)
- [Vue 接入路线辨析、社区轮子查重与 M0–M5 路线图](./docs/roadmap.md)
