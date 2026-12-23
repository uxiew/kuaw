# `kuaw` 微内核 v1 工程化与 Vue/TSX 开发体验架构规范

核对日期：2026-12-23
配套文档：[`roadmap.md`](./roadmap.md)（路线辨析与 M0–M5 规划）、[`m1-report.md`](./m1-report.md)（macOS 与 Windows 11 双端工程化实测报告）

## 1. M0 双关收官基线与 M1 守门红线

经过 M0 原型验证及 macOS arm64、Windows 11 真机（Build 26200，150% 原生缩放）双端闭环，`kuaw` 的核心技术指标基线与正式仓守门红线如下：

| 核心指标 | M0 macOS arm64 基线 | M0 Windows 11 x64 基线 | M1 正式仓守门红线 |
| --- | --- | --- | --- |
| **单文件发布体积（含引擎+Vue+业务）** | `933,984` 字节（`0.89 MB`） | `1,204,224` 字节（`1.15 MB`） | macOS `< 1.2 MB`，Windows `< 1.5 MB` |
| **第三方动态库依赖** | 仅系统框架（AppKit/CoreText） | 仅 18 个 Win10 1703+ 自带 DLL | **0 外部运行时 DLL/dylib** |
| **冷启动至首帧绘制完成** | `< 50 ms`（261 节点） | `117 ms`（261 节点，解码 `1.25 ms`、布局 `0.15 ms`） | 空闲机 `< 150 ms`，或比同机空系统窗口多出的净开销 `< 60 ms`（满足一个即可，见 1.2） |
| **2 万行数据表快速滚动** | 白屏 `0` 行，内存 `30.6 MB` | 白屏 `0` 行、错位 `0` 行，平均 `2.19 ms`/步 | **0 白屏**，独占内存稳态 `< 65 MB`、滚动峰值 `< 85 MB`（见 1.2） |
| **真输入法组词与防吞字** | 原生 `NSTextView` 组词零漏字 | 共享 `RichEdit` 组词零漏字，字形切换 **0 px 跳动** | `seq/ack` 零吞字、零幽灵框 |
| **开发态 HMR 与源码断点** | HMR 中位 `51 ms`；断点停 6s 拖窗 `< 23 ms` | `--child` 真 `node.exe` 双向往返跑通 | 双端 HMR `< 100 ms`，断点不卡 UI |
| **本地仓库与缓存洁癖** | 构建产物隔离至 `/tmp` | 构建产物隔离至 `/tmp` | **仓内 0 构建垃圾，零 Rust Cargo** |

### 1.1 M0-B 审校与真机测试留下的 5 项必收口清单（已在 M1 清零）

正式建仓时一次性抹平的 5 处工程隐患：

1. **穿透 Windows `.cmd` 垫片解析真实 `node.exe`**：Windows 下 `mise`、`nvm`、`fnm`、`pnpm` 暴露在 `PATH` 中的 `node` 是 `node.cmd` 批处理，经过 `cmd.exe` 中转会丢失 `STARTUPINFOW.lpReserved2` 传递的 `fd 3` 管道句柄（触发 `EBADF: bad file descriptor, write`）。M1 在 `kuaw dev` CLI 与 `native/platform/windows/shim.h` 子进程启动器中先解析真实 `node.exe` 路径再调 `CreateProcessW`。
2. **Windows 整窗离屏绘制与合成自检**：在 `wnd_proc` 中响应 `WM_PRINTCLIENT` 并用 `ID2D1DCRenderTarget` 绑定 `(HDC)wParam` 绘制自绘层；针对 Win11 `PrintWindow(..., PW_RENDERFULLCONTENT)` 绕过 `WM_PRINTCLIENT` 的系统行为，自检层先触发 `WM_PRINTCLIENT` 绘制自绘层再 `BitBlt` 合成聚焦 `RichEdit` 子控件画面，达成 Windows 11 真机 25/25 全绿（`0 / 3,072` 格差异）。
3. **修复 `.tsx` 与多段插值下的 `<Text>` / `<Button>` 子节点拼接问题**：C 微内核禁止向叶子节点 `K_TEXT` / `K_BUTTON` 挂载子控件，而 `.tsx` 写 `<Text>共 {count} 条</Text>`（或 `.vue` 写多段插值/条件文本）会生成数组子 VNode。M1 在 `@kuaw/vue` 影子树渲染器层将叶子节点内部的子文本片段合并为单条 `OP_TEXT` 下发，不在 C 端建子文本节点。
4. **`core.c` 命中测试补齐隐藏节点过滤**：`core_hit()` 遍历子节点时加上 `!(c->flags & NF_HIDE)`，与 `paint()` 对齐，堵死 `v-show="false"` 节点在未重排瞬态拦截鼠标事件的漏洞。
5. **Windows 自检点击坐标补齐虚拟列表滚动偏移 + Zig 缓存强隔离**：`st_click()` 向上累加扣减祖先 `vl->scroll`（与 macOS 端一致）；所有调用 `zig` 的构建脚本在入口强制设置 `ZIG_GLOBAL_CACHE_DIR` 与 `ZIG_LOCAL_CACHE_DIR` 指向构建隔离目录，严禁向 `~/.cache/zig` 写入一字节。

### 1.2 内存和冷启动度量口径

**内存只看进程自己独占的物理内存，不看 RSS / 工作集。** 后者把操作系统共享库一并计入（macOS 上一个空 Cocoa 窗口的 RSS 就有 77 MB，无法反映框架真实开销）。

| 平台 | 度量指标 | 查看方式 |
| --- | --- | --- |
| macOS | `phys_footprint` | 活动监视器的“内存”列 / `task_vm_info.phys_footprint` |
| Windows | `PrivateMemorySize64` | PowerShell：`(Get-Process 进程名).PrivateMemorySize64 / 1MB` |

双端统一以 2 万行 `<VirtualTable>` 应用度量：

- **稳态 `< 65 MB`**：刚打开首帧渲染完成，以及停止滚动之后。
- **极限滚动峰值 `< 85 MB`**：连续快速滚动全程的最高值。

**冷启动从进程创建算到第一帧绘制完成，满足以下任意一条即为达标：**

- 机器空闲时中位数 `< 150 ms`；
- 同一台机器上与“只开一个空系统窗口”的对照程序交替运行，中位数之差（框架净开销）`< 60 ms`。

## 2. 仓库目录结构

主仓库采用纯粹的双层架构（**纯 C11/C++20 原生微内核 + 100% Pure ESM 前端工作区**），早期探索原型已彻底移出仓库：

```text
kuaw/
├── README.md                    # 项目总览、实测指标与快速上手指南
├── package.json                 # 纯 ESM ("type": "module") 根工作区配置，零 CJS
├── pnpm-workspace.yaml          # pnpm 工作区包声明
├── tsconfig.json                # Node 24+ 原生 TS 与 Vue + JSX ("jsxImportSource": "@kuaw/vue") 配置
├── docs/
│   ├── architecture.md          # 微内核 v1 架构契约与 DX 设计规范（本文档）
│   ├── m1-report.md             # macOS arm64 与 Windows 11 x64 双端实测报告
│   └── roadmap.md               # Vue 接入路线辨析、社区轮子复用与 M0–M5 路线图
├── native/                      # 原生微内核与跨平台宿主（零 Rust，C11 + C++20）
│   ├── include/
│   │   └── kuaw.h               # 跨平台微内核 ABI、二进制帧协议 v1、平台层接口契约
│   ├── core/
│   │   ├── core.c               # 节点树、16 位动态样式表、Yoga 增量布局、C 托管虚拟表、安全校验
│   │   └── field.c              # 跨平台共享输入框状态机（seq/ack 版本号、IME 组词保护、收起规则）
│   ├── js/
│   │   └── js.c                 # QuickJS-NG 嵌入式工作线程、定时器/微任务泵、错误堆栈透传
│   ├── platform/
│   │   ├── macos/               # mac.h + mac.m + app.m（AppKit + CoreText + 共享 NSTextField FieldEditor）
│   │   └── windows/             # win.cpp + shim.h + selftest.h（Win32 + Direct2D/DirectWrite + 共享 RichEdit）
│   ├── tests/
│   │   ├── unit.c               # 微内核与像素对齐单元测试
│   │   ├── fuzz.c               # 协议畸形帧模糊测试器（含 NaN/环引用/越界回归语料）
│   │   ├── scenes.h             # 跨平台公共自检场景（折行、150% DPI 对齐、KeepAlive 离树、2 万行表）
│   │   ├── selftest.h           # 公共自检断言驱动
│   │   ├── repl-macos.h         # macOS 自动化交互测试驱动
│   │   └── stubs.h              # 无头测试桩
│   └── scripts/
│       └── build-native.mjs     # 统一原生构建驱动（抓取锁定版 Yoga/QuickJS-NG 至 /tmp/kuaw-build，支持 macos / windows 与 ASan/UBSan）
├── packages/
│   ├── runtime/                 # @kuaw/runtime：协议帧编码器、ID 回收池、样式哈希驻留、node-host 调试桥
│   │   └── src/                 # index.ts, protocol.ts, style.ts, node-host.ts, qjs-prelude.ts
│   ├── vue/                     # @kuaw/vue：Vue 3 createRenderer + 原生组件库 + 零 Babel TSX 运行时
│   │   └── src/                 # index.ts, renderer.ts, components.ts, hmr.ts, jsx-runtime.ts, vue.ts, env.d.ts
│   └── cli/                     # kuaw 开发与打包命令行（bin/kuaw.mjs）
│       └── src/                 # cli.ts, compiler.ts, dev-server.ts, dev-client.ts, workspace.ts
├── examples/
│   └── inspector/               # 标杆示例应用（.vue SFC + .tsx 函数组件同树混写 + 2 万行流式数据表）
│       ├── src/                 # App.vue, StatusBadge.tsx, SummaryBar.tsx, packets.ts, keys.ts, main.ts
│       └── .vscode/launch.json  # 开箱即用的 VS Code Attach 9229 源码断点配置
└── tests/                       # 端到端自动化测试套件（20 步门禁：单元、40 万帧 Fuzz、特性矩阵、HMR、CDP 断点、仓库洁癖）
```

## 3. 微内核 v1 的 6 项核心架构契约

### 3.1 `.vue` SFC 与 `.tsx` 同实例一等公民支持

底座采用官方 `@vue/runtime-core`（路线 V-A），**同时支持 `.vue` 与 `.tsx` 的额外运行时体积成本是 `0` 字节**：

- **统一 VNode 内核**：
  - `.vue` 文件经 `@vue/compiler-sfc`（强制 `hoistStatic: false`）编译为标准渲染函数；开发态将 `<template>` 拆为独立模块并附带精确 SourceMap，确保在 VS Code 中**不仅能在 `<script setup>` 打断点，也能直接在 `<template>` 行上打断点**。
  - `.tsx` 文件由 esbuild 原生按 `"jsx": "automatic"`、`jsxImportSource: "@kuaw/vue"` 编译，底层 `jsx(type, props, key)` 直接映射到 `@vue/runtime-core` 的 `createVNode`，**零 Babel 编译链**。
- **分工互补，同树混写**：
  - 页面主骨架、表单双向绑定（`v-model`）、条件区域（`v-if` / `v-show`）用 `.vue` `<script setup lang="ts">` 编写；
  - 动态状态徽章、递归树节点、高阶泛型封装直接用 `.tsx` 编写，享受完整 TypeScript 类型推导；
  - 两者在同一个 `createApp()` 实例下共享 `Pinia`、`provide / inject`、生命周期钩子与 HMR 热更新。
- **统一原语命名与受控输入写法**：
  - 对外暴露语义化首字母大写组件 `<View>`、`<Text>`、`<Button>`、`<Input>`、`<VirtualList>`、`<VirtualTable>`（底层同时兼容小写原生标签 `'view' | 'text' | 'button' | 'input' | 'vlist'`，且业务同名自定义组件优先）。
  - `<Input>` 同时支持 `.vue` 的 `v-model="keyword"` 与 `.tsx` 的 `<Input modelValue={keyword.value} onUpdate:modelValue={v => (keyword.value = v)} />`（及 `value` / `onInput` 简写），在 `renderer.ts` 与 `field.c` 内统一汇入 `seq / ack` 版本号校验，保证中文输入法组词零吞字。

### 3.2 样式系统：16 位动态驻留表 + 原子类/对象双写法

- **C 端 16 位动态扩容样式表**：`sid` 为 `uint16_t`（`0..65535`，`0` 号为默认空样式）。C 端维护按需翻倍扩容的 `g_styles` 与 Yoga 原型数组，初始容量 256，上限 65,535。
- **固定 48 字节 `KStyle`（12 个 32 位字，缓存行友好）**：
  - 覆盖桌面 UI 高频布局与视觉属性：`flags`（`row/column`、`wrap`、`grow`、主轴 `justifyContent`、交叉轴 `alignItems`、文字粗细 `bold`、单行省略 `ellipsis`）、`w / h / minW / minH / maxW`、四边 `padding`、四边 `margin`、`gap`、`fontSize`、`bg`、`fg`、`borderColor`、`borderWidth`、`radius`。
- **JS 端内容寻址去重（Style Interning）+ 零成本主题热切**：
  - 同时支持轻量原子类字符串（如 `class="row items-center gap-8 px-12 py-8 rounded-6"`）和类型安全的 `style={{ flexDirection: 'row', gap: 8, paddingX: 12 }}` 对象；
  - `@kuaw/runtime` 将样式规范化为 12 个 `uint32` 字并计算哈希，相同样式全局只分配 1 个 `sid`、首帧只发 1 次 `OP_DEFSTYLE`；
  - 主题切换（Light / Dark Mode）时对语义 Token 样式原地重发 `OP_DEFSTYLE`，C 端自动重刷关联节点并重绘（Windows 11 同步切换 `DWMWA_USE_IMMERSIVE_DARK_MODE` 与 `DWMWA_CAPTION_COLOR` 标题栏底色），无需重建 Vue 组件树。

### 3.3 二进制帧协议 v1（`KUAW` Wire Protocol v1）

- **16 字节对齐帧头**：
  - `u32 magic = 0x5741554B`（`"KUAW"` 小端）
  - `u32 ver_frame = (1u << 24) | (frame_seq & 0x00FFFFFFu)`（高 8 位锁死协议版本号 `1`，版本不匹配时 C 端明确报错拒收）
  - `u32 op_count`
  - `u32 str_off`（4 字节对齐且 `16 <= str_off <= total_bytes`）
- **核心指令集**：覆盖节点生命周期、12 字样式定义、属性与文本更新、`OP_SCROLL` 编程滚动，以及虚拟表格专用的 `OP_DEFBP` / `OP_VDATA` / `OP_ROWS`（支持行级与单元格级独立样式）。
- **Fuzz 安全防线**：尺寸 `isfinite` 且在 `[0, 1e6]`、`OP_INSERT` 祖先环检测、`OP_DEFBP` 定义后不可变、字符串池 `(uint64_t)off + len <= pool_len` 防溢出、`<KeepAlive>` 离树容器复用与 `core_reset` 全量回收。

### 3.4 列表双层原语：`<VirtualList>` 与零白屏 `<VirtualTable>`

- **`<VirtualList>`（灵活插槽型）**：适合几百到几千行、行内包含自定义交互组件的场景，C 端滚动时发 `EV_RANGE` 驱动 Vue 复用视口槽位。
- **`<VirtualTable>`（C 托管零白屏数据表）**：适合抓包记录、日志流、数据库表等上万行高密数据场景。业务声明列蓝图并推送文本列数据，**滚动时由 C 主线程在微秒级同步换绑槽位，即使 JS 线程停在断点上，主窗口照样满帧滚完 2 万行且 0 白屏**。

### 3.5 开发态（`kuaw dev`）分文件热更新与源码级调试

1. **一键启动**：运行 `pnpm dev`（即 `node packages/cli/bin/kuaw.mjs dev examples/inspector`）：
   - 自动按需增量编译本机原生宿主 `kuaw-host` 至 `${KUAW_BUILD_DIR:-/tmp/kuaw-build}`（热编 `< 1 秒`）；
   - 自动解析真实 `node` 可执行文件绝对路径（Windows 下穿透 `.cmd` 垫片），以 `--enable-source-maps --inspect=127.0.0.1:9229` 拉起独立 Node 子进程通过管道驱动原生窗口。
2. **单模块增量编译与状态保持 HMR（`< 100 ms`）**：
   - 每个源文件独立增量编译，修改任意 `.vue` 或 `.tsx` 文件时只重编变更模块并推送给运行中的 Node 子进程，调用 `__VUE_HMR_RUNTIME__.reload / rerender` 原地刷新原生节点，输入框内容、响应式状态与滚动位置全部保留。
3. **渲染异常隔离兜底**：开发态单个组件报错不会拖垮整个原生进程，终端打印映射到 `.vue` / `.tsx` 原始行号的堆栈，窗口内以错误占位提示并在代码修复保存后自动恢复。

### 3.6 发布态（`kuaw build`）与构建隔离铁律

- `kuaw build <app> --target macos|windows` 开启生产态摇树（`__VUE_OPTIONS_API__: false`、`__VUE_PROD_DEVTOOLS__: false`、esbuild minify），将 JS 产物嵌入 `QuickJS-NG` 并与 `core.c + field.c + js.c + Yoga + 平台壳` 静态链接、剥离调试符号，输出**零外部依赖的单一可执行文件**。
- **构建产物与缓存强隔离**：第三方 C/C++ 源码（`Yoga`、`QuickJS-NG`）、`.o` 目标文件、Zig 全局/本地缓存、自动化测试临时依赖一律位于 `${KUAW_BUILD_DIR:-/tmp/kuaw-build}`，仓库目录内始终保持 **0 二进制构建垃圾、0 Rust Cargo 产物**。

## 4. M1 量化验收门禁

所有门禁由 `pnpm test`（`kuaw test`）自动化套件与双端真机自检共同把关：

1. **M0-B 五项历史遗留清零**：`NF_HIDE` 隐藏节点 0 误点；`.tsx` / `.vue` 多段插值文本 0 拒收帧；动态样式表 1,000+ 样式扩容与主题热切 0 误差；Windows `.cmd` 垫片穿透启动正常；Windows 11 真机 `--self-test` **25/25 全项 100% 通过**。
2. **开发体验（DX）验证**：`.vue` 与 `.tsx` 同树混写及状态互通全绿；`vue-tsc` 类型检查（含 7 项反向故意犯错校验）0 漏检、0 错误；双端 HMR `< 100 ms`；CDP 源码断点精确命中且停住期间拖拽缩放窗口主线程间隔 `< 50 ms`。
3. **体积、性能与安全验证**：macOS arm64 单文件 `< 1.2 MB`，Windows x64 单文件 `< 1.5 MB`（导入表 100% 系统自带库）；`ASan + UBSan` 40 万帧畸形协议 Fuzz + `leaks` 检查 **0 崩溃、0 越界、0 泄漏**；`~/.cache/zig` 增长 `0` 字节；冷启动与独占内存全部满足 1.2 节红线。
