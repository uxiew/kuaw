# kuaw

轻量级跨平台原生桌面 UI 框架。底层采用纯 **C11 / C++20 微内核 + `facebook/yoga` 布局引擎 + `quickjs-ng` + 系统原生渲染（AppKit / CoreText 与 Win32 / Direct2D / DirectWrite）**，上层完整接入官方 **Vue 3（`@vue/runtime-core`）与零 Babel `.tsx`**，打包产物为**零外部依赖的 `~1 MB` 级单文件可执行程序**。

## 双端实测指标（M1 基线）

所有数据均基于包含 **20,000 行流式数据表 + `.vue` / `.tsx` 混写界面** 的示例应用 `examples/inspector` 在真实硬件（Apple M1 Pro & Windows 11 Build 26200 @ 150% DPI）上实测：

| 指标 | macOS arm64 | Windows 11 x64 | 说明 |
| --- | --- | --- | --- |
| **单文件发布体积** | **`0.92 MB`** (`966,928 B`) | **`1.17 MB`** (`1,225,728 B`) | 含微内核 + Yoga + QuickJS-NG + Vue 3 + 业务代码，**0 第三方 DLL/dylib** |
| **冷启动至首帧绘完** | **`134 ms`**（净开销 `30 ms`） | **`79.7 ms`**（净开销 `32.3 ms`） | 首帧直出 2 万行完整表格界面 |
| **进程独占物理内存** | 稳态 **`47～54 MB`** / 峰值 **`77～80 MB`** | 稳态 **`37.0 MB`** / 峰值 **`48.7 MB`** | `phys_footprint` / `PrivateMemorySize64`，2 万行连续极速滚动 **0 白屏** |
| **状态保持热更新（HMR）** | `.vue` **`51 ms`** / `.tsx` **`44 ms`** | 同架构跨平台管道推送 | 窗口不重启，输入框文字、Pinia 状态与滚动位置完整保留 |
| **源码断点停住时拖窗响应** | 最大间隔 **`15.8～24.3 ms`** | 最大间隔 **`7.04 ms`** | UI 主线程与 JS 线程彻底解耦，VS Code 停在断点时窗口缩放与表格滚动依然丝滑 |
| **原生中文输入法** | 共享 `NSTextField` FieldEditor | 共享无边框 `MSFTEDIT` RichEdit | 系统候选框精准跟随，`seq / ack` 版本号协议保障高速拼音组词**零吞字** |

## 核心架构特点

- **`.vue` SFC 与 `.tsx` 同树一等公民**：同一个 `createApp()` 实例内无缝混写 `<script setup lang="ts">` 单文件组件与强类型 `.tsx` 函数组件，完整支持 `v-model`、`KeepAlive`、`Suspense`、插槽、`Pinia`、`VueUse` 与 `vue-tsc` 类型校验。
- **双线程二进制帧协议（`KUAW` v1）**：发布态内置 `QuickJS-NG` 工作线程，开发态通过标准管道直连本机 `node --inspect` 子进程；C 主线程仅负责协议校验、Yoga 增量布局、C 托管 `<VirtualTable>` 同步滚屏与系统图形 API 绘制。
- **构建缓存与产物 100% 仓外隔离**：第三方 C/C++ 源码（`Yoga`、`QuickJS-NG`）、`.o` 目标文件、Zig 交叉编译缓存与打包产物统一放置在 `${KUAW_BUILD_DIR:-/tmp/kuaw-build}`。仓库自身保持 **零 Rust/Cargo、零 CommonJS、零二进制构建残留**，在 macOS 上即可用 `zig 0.17` 直接交叉编译出单文件 Windows `.exe`。

## 快速上手

### 环境要求

- **Node.js** `>= 24`（原生 TypeScript 执行）与 **pnpm**
- **macOS 构建**：Xcode Command Line Tools（`clang`）
- **Windows 交叉编译 / 本机构建**：`zig 0.17`

先运行环境自检：

```bash
node packages/cli/bin/kuaw.mjs doctor
```

### 开发、打包与自动化门禁

```bash
# 1. 开发模式：自动增量编译原生宿主、拉起窗口、开启 <60ms HMR 与 9229 调试端口
pnpm dev

# 2. 生产打包：输出零外部依赖的单文件可执行程序至 /tmp/kuaw-build/dist/
pnpm build:macos
pnpm build:windows

# 3. 运行全套 20 步自动化验收门禁（单元、40 万帧 ASan+UBSan Fuzz、特性矩阵、HMR、断点、洁癖检查）
pnpm test
```

> **提示**：不执行 `pnpm install` 也能直接运行 `dev` / `build` / `test`（CLI 会在隔离构建目录自动准备所需依赖）；若希望编辑器（VS Code / Zed）获得完整的 TypeScript 与 Volar 组件类型提示，可在仓库根目录执行一次 `pnpm install`。

### `.vue` 与 `.tsx` 混写示例

`examples/inspector/src/StatusBadge.tsx`（强类型 `.tsx` 函数组件）：

```tsx
import { Text, View } from '@kuaw/vue';

export function StatusBadge(props: { code: number }) {
  const err = props.code >= 400;
  return (
    <View class={err ? 'px-8 py-2 rounded-4 bg-#fee2e2' : 'px-8 py-2 rounded-4 bg-#dcfce7'}>
      <Text class={err ? 'text-12 bold text-#b91c1c' : 'text-12 bold text-#15803d'}>
        HTTP {props.code}
      </Text>
    </View>
  );
}
```

在 `App.vue`（`<script setup lang="ts">`）中直接引入并与受控 `<Input>`、2 万行 `<VirtualTable>` 组合使用，在 VS Code 中打开 `examples/inspector` 按 `F5` 即可对 `<script setup>`、`<template>` 和 `.tsx` 直接打源码断点。

## 目录结构

```text
kuaw/
├── native/                  # C11 / C++20 微内核（core.c, field.c, js.c）与 macOS / Windows 原生宿主壳
├── packages/
│   ├── runtime/             # @kuaw/runtime：KUAW v1 二进制帧编码器、16 位样式哈希驻留表、Node 管道宿主
│   ├── vue/                 # @kuaw/vue：Vue 3 createRenderer、内置原生组件、HMR 运行时与零 Babel jsx-runtime
│   └── cli/                 # kuaw CLI：单模块增量开发服务器、SFC/TSX 编译器、单文件打包器与环境诊断
├── examples/
│   └── inspector/           # 标杆示例应用（.vue + .tsx 混写、深浅主题热切、2 万行零白屏虚拟数据表）
├── tests/                   # 端到端自动化门禁套件（功能、泄漏、40 万帧 Fuzz、类型反查、HMR、CDP 断点、仓库洁癖）
└── docs/
    ├── architecture.md      # 微内核 v1 工程化与 Vue/TSX 开发体验架构规范
    ├── m1-report.md         # M1 正式建仓与 macOS / Windows 11 双端真机实测报告
    └── roadmap.md           # Vue 接入路线辨析、社区轮子复用边界与 M0–M5 演进路线图
```

## 深入文档

- [微内核 v1 架构规范与 DX 契约](./docs/architecture.md)
- [M1 双端（macOS arm64 & Windows 11 真机）工程化实测报告](./docs/m1-report.md)
- [Vue 接入路线辨析、社区轮子查重与 M0–M5 路线图](./docs/roadmap.md)
