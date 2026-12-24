# `kuaw` M9（v2.0）实施方案、五项避坑契约与全平台验收报告

核对日期：2026-12-24
配套文档：[`../README.md`](../README.md)（项目总览）、[`guide.md`](./guide.md)（开发者手册与 API 参考）、[`architecture.md`](./architecture.md)（微内核架构规范）、[`roadmap.md`](./roadmap.md)（M0–M9 路线图与 v2.1+ 演进储备）、[`m1-report.md`](./m1-report.md)（M1 双端建仓基线报告）

## 1. 目标范围与总体结论

M9（`v2.0`）是 `kuaw` 从“五端微内核框架源码仓（`v1.3`）”走向“开箱即用独立生态与商业级五端安装包交付（`v2.0`）”的收官里程碑，包含三大核心支柱：

1. **编译期静态子树自动蓝图化（`OP_DEFBP` + `OP_INST`）**：在不牺牲任何 Vue 3 生态兼容性、不侵入 `kuaw dev` 行级源码断点与 HMR 的前提下，将 `.vue` 生产构建中结构与样式静态、仅叶子文字含动态插值（且允许最外层根元素携带 `key` / `v-if` / `v-else-if` / `v-else` / `v-for`）的子树自动折叠为微内核蓝图。
2. **Pure ESM 独立 npm 发行矩阵与零依赖 `create-kuaw`**：在不向源码仓写入任何构建产物的条件下，于 `${KUAW_BUILD_DIR}/npm` 产出 `@kuaw/{runtime,vue,charts,cli}` 与 `create-kuaw` 共 5 个标准 Pure ESM 包（`2.0.0`），彻底打通脱离源码仓、零 C 编译器的秒级开发与封包链路。
3. **`kuaw release` 五端零重型外部依赖发布打包器**：在 macOS / Windows / Linux 任意宿主机上纯 Node.js 跨平台生成带原生图标、版本属性、高分屏清单与 `SHA256SUMS.txt` 的正式安装包（macOS `.app` / Universal `.dmg`、Windows `.exe` / `.zip`、Linux `.deb` / `.tar.gz`、iOS `.xcframework`、Android `16 KB` 页对齐 `.aar`），并预留商业证书签名与公证钩子。

**当前状态**：M9 全部代码与 `tests/m9.mjs`（57 项专项断言）已在本机落地并通过全量 **28 步、629 项自动化门禁（0 失败；CI 无头子集 16 步 351 项）**，`~/.cache/zig` 增长 `0` 字节，源码仓构建残留 `0` 字节。本文档将完整设计方案、已解决的 5 处底层代码暗坑、实测数据与打 `v2.0.0` 标签前的发版核对清单固化落盘，确保跨会话协作零信息丢失。

## 2. 方案落地解决的 5 项现存代码暗坑与架构契约

在 `365bd33`（M8 基线）之上实施 M9 时，逐一排除了以下 5 处若直接按表层思路编码必会翻车的底层隐患：

### 2.1 隐患一：蓝图编号空间撞车与微内核 `bps[256]` 硬上限

- **根因**：旧版 `native/core/core.c` 固定声明 `bps[256]`（`id > 255` 直接拒收整帧），且 `packages/vue/src/virtual.ts` 在模块私有变量中从 `0` 自增分配蓝图号。一旦编译期静态子树也发送 `OP_DEFBP`，首帧就会与 `<VirtualTable>` 撞号触发 `"蓝图不合法或重复定义"`；此外带 `resizable` 可拖拽列宽的表格若每次卸载重建都新占蓝图和可变 `sid`，长时间切换页面会耗尽 16 位编号。
- **落地契约**：
  1. `native/core/core.c` 将 `bps` 升级为与 `grow_styles()` 同构的动态翻倍扩容表（`grow_bps(id)`，上限 `65,535` 即 `0..0xffff`，`core_reset()` 全量释放并归零 `g_nbp`），`native/tests/unit.c` 与 `fuzz.c` 同步覆盖 `> 255` 编号扩容与重置零泄漏。
  2. 全局唯一蓝图号分配器收敛至 `@kuaw/runtime` 的 `allocBlueprintId()`（`packages/runtime/src/protocol.ts`），静态蓝图（`packages/runtime/src/blueprint.ts`）与 `<VirtualTable>`（`packages/vue/src/virtual.ts`）统一由同一入口领号；同时带可变列宽的 `<VirtualTable>` 在卸载时将专属蓝图与可变 `sid` 归入同结构复用池，实测反复拆装 300 轮（600 次切换）蓝图数与样式数 **0 增长**。

### 2.2 隐患二：`OP_INST` 整段节点 ID 泄漏、同位切换误复用与内部点击冒泡断链

- **根因**：
  1. `OP_INST` 一次在 C 端连续占用 `base .. base + span - 1` 共 `span` 个节点 ID，而 JS 影子树只保留 1 个根 `HostNode`（`id = base`）；旧版 `renderer.ts` `forget(n)` 固定调用 `release(n.id, 1)`，每次 `v-if` 卸载都会泄漏 `span - 1` 个编号。
  2. 若所有静态蓝图共用同一个虚拟标签名 `'__bp'`，Vue Diff 在同一位置切换两份不同结构的蓝图时会就地 `patch` 复用旧节点而非销毁重建。
  3. 蓝图内部的 `<Button>` 在 JS 侧没有独立 `HostNode`，点击时 C 端上报 `EV_PRESS(base + k)`，`byId[base + k]` 为空会导致外层父容器的 `@click` 事件冒泡断链。
- **落地契约**：
  1. **标签名编码内容哈希（`__bp:<sha1-10>`）**：不同结构的蓝图在 Vue VNode 层天然拥有不同 `type`，同位切换必走完整 `remove + create` 闭环；`v-if / v-else-if / v-else` 三个分支结构相同时自动命中同一哈希共用 1 份蓝图。
  2. **整段编号分配、反向归属回溯与整段归还**：`HostNode` 记录 `span = bp.nodes.length`，挂载时仅登记 `byId[base] = root`；内部 `<Button>` 上报 `EV_PRESS(base + k)` 时由 `ownerOf(id)` 最多向前扫描 255 个编号定位满足 `id < n.id + n.span` 的所属蓝图根向祖先冒泡，`forget(n)` 时清空 `byId[n.id]` 并调用 `release(n.id, n.span)` 整段归还。
  3. **根节点位置指令放行（`PLACEMENT`）与混合 `BP_STATIC | BP_TEXT` 动态文字槽**：`packages/cli/src/blueprint.ts` 作为 `@vue/compiler-sfc` 的 `nodeTransform` 挂载（仅生产态 `split = false` 启用，`KUAW_NO_BP=1` 可一键关闭对照）。内层节点仅允许静态 `class`，而**最外层根节点额外放行 `key` / `:key`、`v-if` / `v-else-if` / `v-else` 与 `v-for`**（Vue 编译器会先将它们剥离为外层条件/循环包裹块，不改变蓝图内部固定节点数 `2..256`）；插值表达式交由 Vue 原生编译器继续翻译（天然兼容 `v-for` 解构局部变量与 `<script setup>` `ref` 自动解包），最终收敛为 `:bpSlots="[...]"` 数组属性，更新时仅对变化的槽位发送单条 `OP_TEXT(base + offset, text, ACK_FORCE)`。

### 2.3 隐患三：Node 24+ `node_modules` 禁跑 `.ts` 源码、多入口单例分裂与空壳缓存串版

- **根因**：Node 24+ 对任何位于 `/node_modules/` 下的 `.ts` 文件强制抛出 `ERR_UNSUPPORTED_NODE_MODULES_TYPE_STRIPPING`；同时 `@kuaw/runtime` 暴露了 `.`、`./node-host`、`./qjs-prelude` 多个子路径入口，若用 `esbuild` 分别 `bundle: true` 打包，帧缓冲区 `batch` 和样式表会被复制成多份独立实例导致状态分裂；此外若预编译空壳 `kuaw-stub-*` 仅按文件名缓存，改了 C 代码或升级 CLI 版本后会误用旧内核封包，多目标并发构建时还会争抢临时文件。
- **落地契约**：
  1. **`packages/cli/src/npm-pack.ts` 采用源文件 1 对 1 转译（非合并打包）**：用 `esbuild` 逐文件编译 `.ts → dist/*.mjs`，用工作区 `typescript` 编译器 API 一次性产出精确 `.d.ts`，彻底保持模块图单例共享；同时剔除 `"private": true`、将 `"workspace:*"` 替换为精确版本 `2.0.0`、拦截仅限主仓使用的 `npm-pack` 命令，并将 `native/` 纯 C/C++/Kotlin 源码打入 `@kuaw/cli`。
  2. **`packages/cli/src/workspace.ts` 与 `packer.ts` 双模隔离（`IN_REPO`）**：主仓开发继续零构建直跑 `.ts`，空壳缓存按 `native/{core,include,js,platform,scripts}` 全部源码计算 `src-<sha256-10>` 目录哈希（改一行 C 代码自动换新目录），且并行编译先写入 `mkdtempSync(join(stubDir(), 'part-'))` 再原子 `renameSync`；作为 npm 包安装运行时，`depFile()` 与 `compiler.ts` `ALIAS()` 全部走 `import.meta.resolve` 指向 `.mjs`，空壳缓存按 `v${CLI_VERSION}` 隔离，无编译器机器首次 `kuaw pack` 在未设 `KUAW_STUB_URL` 时自动拉取 `https://github.com/uxiew/kuaw/releases/download/v${CLI_VERSION}/kuaw-stub-*`（macOS 先用 `xcode-select -p` 探测，绝不在无 CLT 机器上误弹系统安装框）。

### 2.4 隐患四：Windows PE `.rsrc` 偏移错位、Authenticode 尾部证书遮蔽与高分屏小图标发糊

- **根因**：
  1. `kuaw pack` 将 JS 载荷追加在 PE 末尾，并在最后 128 字节 `KuawPackFooter` 写入绝对偏移 `js_off`；若先封 JS 再注入 `.rsrc` 资源段，`js_off` 立即失效。
  2. Windows `signtool` 进行 Authenticode 签名时，会先补齐 8 字节再在 `.exe` 最末尾追加证书表（登记在 PE Data Directory 第 4 项 `IMAGE_DIRECTORY_ENTRY_SECURITY`），使 `KuawPackFooter` 不再位于 `EOF - 128`，导致签完名的程序启动变空白窗口。
  3. Win32 `LoadIconW` 固定按大图标尺寸缩放，未设置 `WNDCLASSEXW.hIconSm` 或误用 `LR_SHARED`（按资源 ID 缓存忽略请求尺寸）会导致 150% DPI 下标题栏与系统托盘图标模糊。
- **落地契约**：
  1. **严格先注资源、后封载荷（`packages/cli/src/pe-resource.ts` + `icon.ts`）**：纯 TS 实现幂等 PE64 `.rsrc` 节生成器（重注入前自动切除旧 `KUAWPACK` 载荷与旧证书表）。图标严格遵循微软 `rc.exe` 兼容性规范：`256×256` 存 PNG，`64 / 48 / 32 / 24 / 16` 五档存 40 字节 `BITMAPINFOHEADER`（高度记两倍）自底向上 32 位 BGRA 位图 + 1-bit 透明 AND 掩码，同时写入 UTF-16LE `VS_VERSION_INFO` 与 `PerMonitorV2` DPI 清单；写完 `.rsrc` 后再执行尾部 16 字节对齐的 `packPeBuffer`（彻底避开 `signtool` 8 字节补齐缝隙）。
  2. **签名感知自解压（`native/core/pack.c` `pack_pe_end`）**：启动时读取 PE64 头第 4 号数据目录，若存在合法证书表则从 `cert_offset - 128` 定位 `KuawPackFooter`，签名与未签名 `.exe` 100% 兼容。
  3. **每显示器 DPI 精确图标选择（`native/platform/windows/win.cpp` `sync_window_icons`）**：使用不带 `LR_SHARED` 的 `LoadImageW(..., IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR)` 按 `GetSystemMetricsForDpi` 分别加载 `SM_CXICON` 与 `SM_CXSMICON` 赋给窗口 `ICON_BIG` / `ICON_SMALL` 与系统托盘，并在 `WM_DPICHANGED` 跨屏拖动时换上新图标、释放旧句柄。

### 2.5 隐患五：macOS Universal 通用二进制片偏移与 Linux Ubuntu 24.04+ `.AppImage` 失效

- **根因**：
  1. macOS Universal Fat Mach-O（`0xcafebabe`）把 `x86_64` 与 `arm64` 两个独立 Mach-O 按 16 KB 页边界拼在同一文件内，每片内部的 `KuawPackFooter.js_off` 与 `LC_CODE_SIGNATURE` 都是**相对于各自片头**的偏移；若 `pack_load()` 从文件 `0` 字节算起，Universal `.app` 启动即空白。
  2. `.AppImage` 强依赖 `libfuse.so.2`，Ubuntu 24.04+ 默认已移除 FUSE2，用户双击无反应；同时 `dpkg` 安装 `.deb` 时不会自动补建缺失的父级图标目录（如精简系统缺少 `/usr/share/icons/hicolor/...`），且 Wayland/GNOME 下 `.desktop` 文件名（`appId`）与二进制名不一致时若缺 `StartupWMClass` 会在 Dock 出现无图标重复项。
- **落地契约**：
  1. `native/core/pack.c` 新增 `macho_slice()`：检测到 `0xcafebabe` 大端魔数时按当前芯片架构（`0x0100000c` `arm64` / `0x01000007` `x86_64`）定位所属分片起点 `base` 与片长，全部签名与载荷寻址均以 `base` 为基准；本机已实测同一份签过名的 Universal `.app` 分别以 `arch -arm64` 和 `arch -x86_64` 启动均成功执行各自片内 JS。
  2. 放弃 `.AppImage`，由 `packages/cli/src/{release,archive}.ts` 纯 JS 直接合成确定性 `.deb`（按规范固定 `debian-binary` → `control.tar.gz` → `data.tar.gz` 顺序，显式写入全部父级目录项、预发布版 `-` 转 `~` 版本号、`StartupWMClass` 与 `md5sums`）及解压即用的便携 `.tar.gz`。

## 3. M9 实测数据总表

| 验收维度 | 门禁要求 | 本机实测结果 |
| --- | --- | --- |
| **全量自动化测试套件（`kuaw test`）** | 全绿 0 失败 | ✅ **28 步、629 项断言全部通过**（`m9` 专项 57 项；CI 无头子集 16 步 351 项全绿） |
| **100 张复合卡片（707 节点）首帧指令缩减** | 减少 `≥ 70%` | ✅ 指令数 **`1,927 → 128`（`-93.4%`）**，帧字节 **`37,381 → 8,373 B`（`-77.6%`）** |
| **100 张卡片挂载提速与多轮装拆零泄漏** | 0 节点/ID 泄漏，逐节点一致 | ✅ 内联 `v-for` 挂载中位 **`6.5 → 1.8 ms`（提速 `3.6x`）**，拆子组件挂载中位 **`11.4 → 5.4 ms`（提速 `2.1x`）**；`v-if` 装拆 50 轮及根 `v-if/v-else/v-for` 增删倒序 30 圈后存活节点与最大 ID 恒定，开关下沉 `707` 节点坐标/颜色/文字 **100% 逐节点一致**（含 `ASan + UBSan`） |
| **300+ 静态蓝图 + 可拖列宽表 600 次切换** | 突破 256 上限、0 编号膨胀 | ✅ `301` 份蓝图同屏 0 拒收；600 次挂载切换后蓝图数与样式数 **0 增长**，末张表拖拽列宽 `100 → 150 px` 精确生效 |
| **默认单文件体积（无 `--ext`）** | macOS/Linux `< 1.2 MB`，Win `< 1.5 MB` | ✅ macOS arm64 **`1.07 MB`** (`1,121,024 B`)、Linux arm64 **`1.07 MB`** (`1,117,736 B`)、Linux x64 **`1.12 MB`** (`1,170,608 B`)、Win11 x64 **`1.27 MB`** (`1,331,200 B`) |
| **`kuaw npm-pack` 5 个 Pure ESM 发行包** | 逐字节可复现、0 `.ts`/`.cjs`/`workspace:*` | ✅ `kuaw-runtime` `34.3 KB`、`kuaw-vue` `40.0 KB`、`kuaw-charts` `3.2 KB`、`kuaw-cli` `308.8 KB`、`create-kuaw` `5.0 KB` |
| **仓外 `create-kuaw` 零编译器封包** | `< 3 秒`，`vue-tsc` 0 错误 | ✅ 无编译器 `PATH` 下封包 **`~230 ms`**，无头实跑、`kuaw dev` 与 `vue-tsc` 正反向类型检查全过 |
| **`kuaw release` 五端正式产物验证** | 格式合规、签名兼容、摘要一致 | ✅ macOS Universal `.dmg` `1.63 MB`（双架构实跑通过）、Win11 `.exe` `1.34 MB` / `.zip` `0.69 MB`（`RT_ICON` 逐像素+掩码核对 & 模拟 `signtool` 签名后载荷完好，含 `--ext` 源码编译路径）、Linux `.deb` `0.60 MB` (amd64) / `0.58 MB` (arm64)、iOS `.xcframework`、Android `16 KB` 对齐 `.aar` 全部通过拆包核验 |
| **构建隔离与仓库洁癖** | `~/.cache/zig` `+0 B`，仓内 0 垃圾 | ✅ `~/.cache/zig` 增长 **`0` 字节**，`hygiene` 9/9 全绿 |

## 4. 设计边界备查（为何保持当前取舍）

1. **内层结构指令与根节点非位置属性不下沉**：
   - 最外层根元素的 `v-for`、`v-if / v-else-if / v-else` 与 `key` 仅决定“这一整片放不放、放几份”，已全部支持整片直沉；若在根节点还需挂载 `@click`、`:class`、`hover-class` 或 `v-show`，推荐抽为独立 `.vue` 组件（如 `<Card v-for="..." @click="..." />`），组件内部依然 100% 整片下沉，外层透传事件与样式照常生效。
   - 蓝图**内层**子节点若带 `v-if` / `v-for`，会导致子树节点数随数据变化而不再恒定，因此自动回退为递归下沉其下方的静态子块。
2. **`.tsx` 与 `kuaw dev` 不做静态蓝图下沉**：
   - `.tsx` 中的 JSX 表达式可包含任意 TypeScript 运行时闭包与副作用，不做猜测式静态改写；百行以上高密列表在 `.tsx` 与 `.vue` 中均由 C 主线程 `<VirtualTable>` 兜底。
   - `kuaw dev` 保持原始逐元素编译，确保 VS Code 在 `<template>` 任意一行打断点与单模块 HMR 热更新 100% 精确。

## 5. `v2.0.0` 提交与正式发版操作清单（Release Runbook）

跨会话推进正式提交与打 Tag 发布前，按以下顺序核对即可：

1. **Windows 11 真机终验（可选但推荐）**：
   - 在本机运行 `node packages/cli/bin/kuaw.mjs release examples/inspector --target windows`，将生成的 `/tmp/kuaw-build/dist/release/inspector-0.1.0/inspector-0.1.0-windows-x64.exe` 拷至 Windows 11（150% DPI）真机：
   - 核对资源管理器大图标、右键“属性 → 详细信息”中的 UTF-16 中文版本属性、窗口左上角标题栏与任务栏图标、系统状态栏托盘小图标清晰度，以及双击启动渲染与 `--self-test` 全绿。
2. **本地全量门禁复验与干净提交（严禁添加 `Co-authored-by`）**：
   ```bash
   node packages/cli/bin/kuaw.mjs test
   git status -sb
   git add -A
   git commit -m "feat(m9): ship v2.0 static blueprint lowering, Pure ESM npm-pack/create-kuaw, and 5-platform kuaw release"
   ```
3. **配置外部密钥并推送 `v2.0.0` 标签触发 CI 自动发布**：
   - 若需自动同步发布至 npm 官方源：在 GitHub 仓库 Secrets 中配置 `NPM_TOKEN`（未配置时 `.github/workflows/ci.yml` 会安全跳过 `npm publish`，仍将全部 5 个 `.tgz`、五端 `kuaw-stub-*`、桌面安装包与 `SHA256SUMS.txt` 上传至 GitHub Release）。
   - 若需本机产出经 Apple Gatekeeper 公证与 Windows SmartScreen 认证的签名安装包：在打包机设置 `KUAW_APPLE_SIGN_IDENTITY`、`KUAW_APPLE_NOTARY_PROFILE` 或 `KUAW_WIN_SIGN_CMD` 后执行 `kuaw release`。
   - 推送版本标签：
     ```bash
     git tag v2.0.0
     git push origin main --tags
     ```
