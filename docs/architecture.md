# `kuaw` 微内核 v1 工程化与 Vue/TSX 开发体验架构规范

核对日期：2026-12-31
配套文档：[`guide.md`](./guide.md)（开发者手册与全量 API 参考）、[`modular-roadmap.md`](./modular-roadmap.md)（10 MB 甜点双档基底与多语言 npm 动态插件演进路线）、[`roadmap.md`](./roadmap.md)（路线辨析与 M0–M16 演进）、[`production-plan.md`](./production-plan.md)（走向主力生产按序实施规划 P0–P6）、[`m9-report.md`](./m9-report.md)（M9 v2.0 实施方案、避坑契约与全平台验收报告）、[`m1-report.md`](./m1-report.md)（macOS 与 Windows 11 双端工程化实测报告）

## 一帧画面是怎么来的

第一次看这个项目，先看这一节。后面各节都是这条流水线上某一段的细节。

```text
JS 线程                                    主线程（C）
点击回调里 count.value++
Vue 重跑受影响组件的渲染函数，比出差异
@kuaw/vue 的 renderer.ts 把差异写成一批二进制指令  ──▶  解码，改 C 里的节点树
                                                     Yoga 算每个节点的位置和大小
                                                     算出哪几块变了（最多 4 个矩形）
                                                     只重画这几块，交给系统显示
收到事件，触发 @click 之类的回调  ◀──────────────  鼠标、键盘、触摸先在这里判断点中了谁
```

发布后，JS 由程序里自带的 QuickJS 在单独的线程上跑；`kuaw dev` 时换成单独的 Node.js 进程，方便断点调试。两种情况走的是同一套指令。

**Vue 和 C 的分工**

| 事情 | 谁做 |
| --- | --- |
| 组件、`ref` / `computed`、`v-if` / `v-for`、插槽、生命周期、Pinia | 官方 `@vue/runtime-core`，没有改它的代码 |
| 把 Vue 的增删改翻译成指令 | `@kuaw/vue` 的 `renderer.ts` |
| 排版、绘制、点中了谁、滚动、拖分栏、动画、`<VirtualTable>` 换行 | C |

所以 JS 卡住时，滚动、动画和已经弹出的输入法都不受影响；但**点了按钮要等 JS 空下来才有反应**，耗时的计算别直接写在点击回调里。

Vue 靠重跑渲染函数再对比来找差异，比 NSH 那种“哪个值变了就直接改哪一处”多一步，而且 QuickJS 没有 JIT，算得比浏览器慢。大组件里有频繁变化的小块时，把它拆成子组件；上万行的数据用 `<VirtualTable>`，滚动时完全不经过 Vue。

**各平台用什么画**

每个平台都只有一块画布，界面上再多按钮也不会多出系统视图。

| 平台 | 画布 | 绘图 + 文字 | 谁在算像素 | 共用的系统输入框 |
| --- | --- | --- | --- | --- |
| macOS | 一个 `NSView`，自己管理 `IOSurface` | CoreGraphics + CoreText | CPU | `NSTextField` / `NSSecureTextField` |
| Windows | 窗口本身，先画进内存位图 | Direct2D + DirectWrite | 由 Direct2D 选，有可用显卡就用显卡 | `RichEdit` |
| Linux | 一个 `GtkDrawingArea`，先画进内存位图 | Cairo + Pango | CPU | `GtkText` / `GtkTextView` |
| iOS | 一个 `UIView` 的 `drawRect` | CoreGraphics + CoreText | CPU | `UITextField` / `UITextView` |
| Android | 一个自定义 `View` 的 `onDraw` | 系统 `Canvas` + `StaticLayout` | 显卡（系统的硬件加速） | `EditText` |

画**什么**只有一份代码：`native/core/paint.c` 从根往下走，决定哪些看得见、什么颜色、裁到哪。平台只提供“画笔”（`KPaintOps`：画框、画字、画图标、画图片、裁剪、变形），不许自己判断该不该画。要加新样式，先改 `paint.c`，再给四支画笔各补一笔（macOS 和 iOS 共用 `platform/cg_pen.h`）。Android 的画笔不落笔，而是编成指令交给 Kotlin 画；系统的硬件画布每次都要一张完整清单，所以那边不裁脏区，裁了反而会丢内容。

多数平台用 CPU 画也够快，靠的是只重画变了的那几块。代价是整屏一直在变的界面（比如全屏动画）不如用显卡的框架，也没有自定义着色器。

**两个例外**：`<WebView>` 是真的系统视图，盖在画布上面；`<Terminal>` 由扩展自己画，但画在同一块画布上。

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

## 2. 仓库目录与正交模块分层设计

主仓库遵循**「单向依赖、职责正交、公共 ABI 与内部实现物理隔离、全路径 ASCII 跨平台安全」**四项工程准则，分为纯 C11/C++20 原生微内核层（`native/`）与 100% Pure ESM 前端工具链层（`packages/`）：

- **公共 ABI 与私有实现隔离**：`native/include/kuaw.h` 仅暴露冻结的二进制协议常量与各平台宿主必须对接的 `core_* / plat_* / host_*` 最小接口；微内核内部子模块通过私有 `native/core/internal.h` 协作，平台层与微内核内部状态机零耦合。
- **单向包依赖拓扑**：`@kuaw/runtime`（帧协议与宿主桥，零 Vue 依赖）$\leftarrow$ `@kuaw/vue`（Vue 3 渲染器与分层组件）$\leftarrow$ 业务应用（`examples/inspector`）；`@kuaw/cli` 独立承载编译、封包与纯 JS 二进制格式审计（`binary-audit.ts`），零编译器环境执行 `kuaw pack` 时无需触碰任何原生构建工具链。

```text
kuaw/
├── README.md                    # 项目总览、实测指标与快速上手指南
├── package.json                 # 纯 ESM ("type": "module") 根工作区配置，零 CJS
├── pnpm-workspace.yaml          # pnpm 工作区包声明
├── tsconfig.json                # Node 24+ 原生 TS 与 Vue + JSX ("jsxImportSource": "@kuaw/vue") 配置
├── docs/
│   ├── guide.md                 # 开发者手册与全量 API 参考（CLI、组件、原子类、主题、useViewport、fetch/系统服务、多语言动态插件、单文件自更新、无障碍与无头 REPL）
│   ├── architecture.md          # 微内核 v1 架构契约、正交模块边界与 DX 设计规范（本文档）
│   ├── modular-roadmap.md       # 10 MB 甜点双档预编译基底、多语言 npm 动态插件机制与五阶段演进路线
│   ├── production-plan.md       # 走向主力生产的全链路状态盘点与按序实施规划（P0 → P6）
│   ├── m9-report.md             # M9（v2.0）实施方案、五项避坑契约与全平台验收报告
│   ├── m1-report.md             # macOS arm64 与 Windows 11 x64 双端实测报告
│   └── roadmap.md               # Vue 接入路线辨析、社区轮子复用、M0–M15 演进与后续储备
├── native/                      # 原生微内核与跨平台宿主（零 Rust，C11 + C++20）
│   ├── include/
│   │   ├── kuaw.h               # 跨平台微内核公共 ABI、KUAW v1 二进制协议（25 条指令）、22 类系统/扩展命令与封包契约
│   │   └── kuaw_ext.h           # 宿主无关原生 C/C++ 扩展插件稳定 ABI（KUAW_EXT_ABI_V1 = 1，零 QuickJS/GUI 耦合）
│   ├── core/                    # 正交解耦的纯 C11 微内核子系统（按文件独立增量编译 .o，单一职责物理隔离）
│   │   ├── internal.h           # 微内核内部私有契约（仅限 native/core/*.c 包含，不向平台宿主暴露）
│   │   ├── core.c               # 场景节点树、16 位动态样式驻留表、KUAW v1 帧解码校验、Yoga 增量布局（含位图固有纵横比推导）与模态作用域
│   │   ├── damage.c             # 零 Yoga 耦合的 4 槽两两不相交脏矩形代数（KDamage）与惰性脏节点包围盒队列
│   │   ├── paint.c              # 界面怎么画，五个平台共用：从根往下走，算出哪些看得见、什么颜色、裁到哪，再叫平台的画笔（KPaintOps）落笔
│   │   ├── vlist.c              # C 主线程零白屏虚拟列表槽位池（VList）、行蓝图实例化绑定与滚动条几何引擎
│   │   ├── anim.c               # 主线程属性插值动画引擎（OP_ANIM 合成与几何通道分离、静止态 0 唤醒）
│   │   ├── input.c              # 命中检测、指针修饰键透传、LCA 悬停链、分栏/列宽/滚动条拖拽、8-DIP 触屏防误触、120Hz 指数惯性与模态隔离键盘焦点环
│   │   ├── a11y.c               # 跨平台统一语义无障碍树合成器（core_ax_collect/press，含模态子树隔离与顶层浮层透出）与 UTF-8 码点密码掩码
│   │   ├── field.c              # 跨平台共享原生输入框状态机（seq/ack 版本号、IME 组词保护、离树自动收起）
│   │   ├── surface.c            # 自绘表面 K_SURFACE：一块由原生扩展自己画、自己收键盘/鼠标/输入法的区域（<Terminal> 就是它）。只有编进扩展时才有，否则头文件里全是空实现
│   │   ├── svg.c                # 零依赖 C11 W3C SVG Path / <svg> 三次贝塞尔编译器
│   │   ├── image.c              # 零解码库膨胀的 PNG/JPEG/GIF/WebP/BMP/ICO 头部尺寸嗅探、RFC 4648 Base64/data:URI 解码与 object-fit 几何计算器
│   │   ├── inflate.c            # 解压程序里那份 JS。打包时压过（packages/cli/src/payload.ts），每个应用省 110 KB 左右，启动多 2 毫秒
│   │   ├── pack.c               # O(1) 跨平台单文件封包自解压加载器（Mach-O __LINKEDIT / PE / ELF64 Overlay + KUAWEXT1 流式 SHA-256 动态插件校验解压）
│   │   ├── http.c               # 零外部依赖整包与流式 HTTP/HTTPS 引擎（64 槽实时套接字中断、10 态逐字节 RFC 9112 chunked 解码、Base64 分帧）
│   │   ├── ws.c                 # WebSocket（RFC 6455）：前半是不碰网络的拆帧，后半是 POSIX 和 WinHTTP 两套收发。苹果平台不编它，用 platform/apple_ws.h
│   │   ├── launch.c             # 单实例、参数转交、Windows 登记自定义链接、Windows 和 Linux 的开机自启；macOS 的在 platform/macos/launch.h
│   │   ├── net.h                # http.c 和 ws.c 共用的零件：缓冲、网址、响应头、libcurl 加载
│   │   ├── num.c                # 不受系统区域影响的数字收发。德语系统的 printf 会把 1.5 写成 1,5，坐标和 JSON 都会乱
│   │   └── ext.c                # 按需编译（#ifdef KUAW_WITH_EXT）的双线程 QoS 分级后台工作池、dlopen/LoadLibraryExW 动态插件加载器、UI 表面桥与 LIFO 卸载引擎
│   ├── ext/                     # 官方内置可选引擎（预编入标准档 kuaw-stub-std-*；极简裸核档 --slim kuaw-stub-* 保持 0 字节膨胀）
│   │   ├── sqlite/ext_sqlite.c  # 官方 SQLite 3.55.0 Amalgamation 桥接（WAL、FTS5、JSON1、KSQLP 参数绑定与 KSQL 零拷贝结果帧）
│   │   ├── keychain/ext_keychain.c # 系统级凭据存储（Security.framework / Win32 DPAPI / libsecret dlopen + KVLT v1 HMAC-SHA256 保险库）
│   │   ├── webview/             # WvBackendOps 多后端系统原生 WebView 逃生舱（webview_{internal,apple,win32,linux,android,headless,sidecar}.h + ext_webview.c）
│   │   ├── webview_cef/         # 动态插件 @kuaw-ext/webview-cef：运行时加载 libcef；cef_helper.c 是它的子进程程序
│   │   ├── webview_servo/       # 动态插件 @kuaw-ext/webview-servo：运行时加载 libservo
│   │   ├── webview_sidecar/     # 上面两个插件共用的：画面缓冲、定时线程
│   │   └── pty/                 # 纯 C11 伪终端与多智能体控制引擎（{pty_internal,vt_utf8,vt_screen,vt_parser,pty_os,pty_ipc}.h + ext_pty.c）
│   ├── headless/
│   │   └── headless.c           # 纯 C11 跨平台无头测试宿主（零 AppKit/Win32 GUI 依赖，兼容嵌入式 JS、--ext 与 --child 管道）
│   ├── js/
│   │   └── js.c                 # QuickJS-NG 嵌入式工作线程、ExtPin 零拷贝 ArrayBuffer 扩展直通桥、定时器泵与 UTF-8 文件系统绑定
│   ├── platform/
│   │   ├── cg_pen.h             # macOS 和 iOS 共用的文字测量和画笔（CoreText + CoreGraphics）
│   │   ├── ct_rich.h            # 上面那支画笔里富文本的部分：分段属性串、按行铺底色
│   │   ├── macos/               # mac.h + mac.m + app.m（AppKit + CoreGraphics/CoreText/ImageIO + NSAccessibility + NSURLSessionDataDelegate 流式）
│   │   ├── windows/             # win.cpp + shim.h + selftest.h（Win32 + Direct2D/DirectWrite + WIC COM 位图 + COM IAccessible/UIA + RichEdit + WinHTTP 流式）
│   │   ├── linux/               # gtk4_abi.h + linux.c + tray.h + hotkey.h + atspi.h + dbus.h（零 sysroot dlopen Wayland/X11 GTK4 + PangoCairo + GdkPixbuf + xdg-desktop-portal）
│   │   ├── ios/                 # ios.h + ios.m（免 JIT QuickJS-NG + UIKit + CoreText/CoreGraphics/ImageIO + 120Hz CADisplayLink + VoiceOver + NSURLSession 流式）
│   │   └── android/             # jni_abi.h + android_jni.c + KuawView.kt + CMakeLists.txt（单 DirectByteBuffer JNI + StaticLayout + BitmapFactory LRU + 16KB 页对齐 + TalkBack）
│   ├── tests/
│   │   ├── unit.c               # 微内核与原生扩展 ABI 全子系统单元测试（231 项）
│   │   ├── fuzz.c               # 协议畸形帧模糊测试器（40 万帧 ASan+UBSan 覆盖全部 25 条指令、22 类命令、选区/拖放、触屏、键盘与无障碍树）
│   │   ├── m5_linux_smoke.c     # Linux GTK4 + PangoCairo + Wayland IME + Portal ASan+UBSan 全路径自检
│   │   ├── m5_ios_smoke.m       # iOS UIKit + 真 CoreGraphics/CoreText 光栅化 + 120Hz 惯性 + VoiceOver ASan+UBSan 自检
│   │   ├── m5_android_smoke.c   # Android 单缓冲绘制流 + 512 槽测量缓存 + TalkBack JNI ASan+UBSan 自检
│   │   └── {scenes,selftest,repl-macos,stubs,ios_uikit_stub}.h
│   └── scripts/
│       └── build-native.mjs     # 统一原生并行增量编译与按需 C 扩展解析/SQLite 源码 SHA-256 校验驱动
├── .github/workflows/
│   └── ci.yml                   # GitHub Actions 全门禁回归；打 v* 标签时发布 kuaw-stub-*、npm 包与桌面安装包
├── packages/
│   ├── runtime/                 # @kuaw/runtime：协议帧编码器、ID 回收池、16 位驻留与可变样式表、系统服务/流式 HTTP、移动端桥、C 扩展同构桥与分层 Web 标准前奏
│   │   └── src/
│   │       ├── {index,protocol,style,rich,anim,blueprint,desktop,mobile,ext,sqlite,keychain,webview,pty,sse,node-host,qjs-prelude}.ts
│   │       └── prelude/         # timers.ts(时钟/队列)、encoding.ts(流式 UTF-8/高速 Base64/深拷贝)、url.ts(RFC 3986 URL)、fetch.ts(ReadableStream/流式 fetch)
│   ├── vue/                     # @kuaw/vue：Vue 3 createRenderer + 分层组件与纯算法引擎 + 托盘/全局热键 + 布局持久化 + 响应式视口/快捷键 + HMR + 严格 TSX 运行时
│   │   └── src/
│   │       ├── renderer.ts, primitives.ts, icons.ts, split.ts, transition.ts, webview.ts, components.ts, tray.ts, persist.ts, viewport.ts, window.ts(<Window> 与 useWindow), scope.ts, lifecycle.ts, hotkeys.ts, hmr.ts, jsx-runtime.ts, vue.ts, env.d.ts
│   │       ├── overlay/         # position.ts(纯视口翻转夹紧几何)、modal.ts(LIFO 模态栈与 CMD_MODAL)、{Overlay,Popover,Tooltip,Dialog,Select}.ts + barrel overlay.ts
│   │       └── virtual/         # delimited.ts(RFC 4180 CSV/TSV 纯格式化)、pool.ts(跨挂载蓝图与可变 sid 复用池)、{VirtualList,VirtualTable}.ts + barrel virtual.ts
│   ├── ui/                      # @kuaw/ui：零默认膨胀（sideEffects:false）跨平台基础组件库（src/{tokens,icons,display,forms,navigation,overlays,tree,index}.ts）
│   ├── kuav-target/             # @kuaw/kuav-target：把 kuav 的 .vue 编成内核指令，应用提交编译产物；整块长列表用，写法见它的 README
│   ├── charts/                  # @kuaw/charts：零 C 微内核膨胀的 LTTB 保峰降采样矢量微图表包（Sparkline / BarChart）
│   │   └── src/index.ts
│   ├── updater/                 # @kuaw/updater：零微内核指令膨胀的单文件安全自更新包（RFC 8032 Ed25519、SemVer 2.0.0、流式 SHA-256 与 useUpdater）
│   │   └── src/                 # index.ts, crypto.ts, semver.ts, updater.ts, vue.ts
│   ├── cli/                     # @kuaw/cli：脚手架、开发服务、编译、封包、五端发布包、移动端策略导出器、自更新密钥/签名、npm 打包与纯 JS 二进制审计
│   │   └── src/
│   │       ├── cli.ts, init.ts, plugins.ts(多语言 kuawPlugin 发现/架构校验/KUAWEXT1 编码/脚手架), workspace.ts, compiler.ts, blueprint.ts(静态子树下沉), dev-server.ts, dev-client.ts, packer.ts, build.ts,
│   │       ├── release.ts, eject.ts, update-sign.ts(Ed25519 密钥与多端清单签名), pe-resource.ts, icon.ts, archive.ts, npm-pack.ts, binary-audit.ts
│   │       └── eject/           # MobileEjectStrategy 策略模式解耦：sdk.ts(契约与 SDK/工具链探测)、ios.ts(Xcode/XCFramework 策略)、android.ts(Gradle/CMake/16KB 策略)
│   └── create-kuaw/             # create-kuaw：npm create kuaw 用的零依赖脚手架，模板与 kuaw init 同一份
├── examples/                    # 轻量框架教学与性能基准示例（大型实战应用独立建仓，如 https://github.com/uxiew/kex）
│   ├── hello/                   # ~50 行极简入门示例（Vue 3 SFC + @kuaw/ui + 主题切换 + 原生通知）
│   ├── pty-mini/                # ~120 行轻量伪终端示例（--ext pty + WindowTitlebar + OSC 7501 + kex/rex CLI）
│   └── inspector/               # 20,000+ 行 VirtualTable 性能基准与全原语检视示例（.vue + .tsx 混写）
└── tests/                       # 端到端自动化门禁套件（全 ASCII 规范路径，含 25 项 fixtures/features 特性矩阵与 9 项仓库洁癖门禁）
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
- **不常用的样式另放一份 `KStyleMore`**（阴影、单边边框、单角圆角、层级、绝对定位、负边距……）：紧跟在 `OP_DEFSTYLE` 后面用 `OP_STYLE_MORE = 24` 发，写了才分配，没写的样式一个字节都不多。阴影和不规则边框由 `paint.c` 拆成路径，所以五个平台长得一样。重发 `OP_DEFSTYLE`（换主题）会清掉它，要跟着重发。
- **固定 48 字节 `KStyle`（12 个 32 位字，缓存行友好）**：
  - 覆盖桌面 UI 高频布局与视觉属性：`flags`（`row/column`、`wrap`、`grow`、主轴 `justifyContent`、交叉轴 `alignItems`、文字粗细 `bold`、单行省略 `ellipsis`、以及复用 `11..12` 号空闲位的水平文本对齐 `S_TEXT_ALIGN`：`KTA_AUTO / KTA_CENTER / KTA_RIGHT / KTA_LEFT`，纯对齐变化经 `same_layout` 掩码跳过 Yoga 重排仅触发重绘）、`w / h / minW / minH / maxW`、四边 `padding`、四边 `margin`、`gap`、`fontSize`、`bg`、`fg`、`borderColor`、`borderWidth`、`radius`。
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
- **核心指令集**：覆盖节点生命周期、12 字样式定义、属性与文本更新、`OP_SCROLL` 编程滚动，虚拟表格专用的 `OP_VDATA` / `OP_ROWS`（支持行级与单元格级独立样式），以及数据表和编译期静态子树共用的蓝图指令 `OP_DEFBP` / `OP_INST`（编号 `0～65535`，每份最多 256 个节点）。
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

## 4. M2 桌面交互原语与协议扩展（向后兼容 v1）

在不改变 `KUAW_VERSION = 1` 与 48 字节 `KStyle` 内存布局的前提下，M2 新增 3 条指令（`OP_HINT = 15`、`OP_HOVER = 16`、`OP_SPLIT = 17`）、2 种容器节点（`K_SCROLL = 5`、`K_SPLIT = 6`）、4 个节点标志位（`NF_HOVER`、`NF_CTX`、`NF_PASS`、`NF_MULTI`）与 6 类上行事件（`EV_ENTER..EV_ROW_CTX`）：

1. **`<Split>` C 主线程 120Hz 可拖拽分栏（`K_SPLIT` / `OP_SPLIT` / `EV_SPLIT`）**：
   - 支持 `direction="horizontal" | "vertical"`、`min` / `minSecond` 双向最小尺寸夹紧、`±4 DIP` 扩宽抓取热区与系统原生双向缩放鼠标指针（`CUR_COL_RESIZE` / `CUR_ROW_RESIZE`）。
   - 分隔条拖拽与窗口缩放重夹紧均在 C 主线程同步计算并写回首栏 Yoga 尺寸，**即使业务 JS 线程停在 VS Code / CDP 断点上，拖拽分栏依然 120Hz 实时跟手**，同时异步派发 `EV_SPLIT` 同步 Vue `v-model:size`。
2. **`<ScrollView>` 双 Yoga 根滚动容器与统一可拖拽滚动条（`K_SCROLL` / `core_bar_geom`）**：
   - **双 Yoga 根节点解耦**：外层 `n->yg` 在主树中承担视口尺寸与外边距（0 个 Yoga 子节点，防止内容撑爆父容器或被默认 `flexShrink` 纵向压扁）；内层 `n->sc->yg` 保留边框、内边距与间距，以视口实宽、`YGUndefined` 无限高度独立排版任意子组件树，并在 `core_scale` 切换屏幕 DPI 时同步失效内层缓存，保证 `100% / 125% / 150% / 200%` 缩放下全节点严格落在物理整像素上。
   - **嵌套滚轮链与可拖拽滚动条**：内层 `<ScrollView>` 滚到底部/顶部后自动向祖先滚动容器冒泡；`<ScrollView>` 与 `<VirtualList>` / `<VirtualTable>` 共用 C 原生滚动条几何与拖拽状态机（悬停/按住滑块由 `4px` 自动扩宽至 `6px`，支持滑块跟手拖拽与点击轨道空白处直接跳转）。
3. **`<Input>` 占位符 / 多行 / 密码三态（`OP_HINT` / `NF_MULTI` / `NF_PASS`）**：
   - **占位提示语（`placeholder`）**：C 端按当前文字色自动派生 `45%` 透明度绘制提示色，失焦与获焦未输入态均保留显示，敲字或拼音预编辑瞬间隐藏。
   - **多行编辑（`multiline`）**：顶对齐多行折行，`Enter` 插入换行符，双平台读写统一将 `\r\n` 规范化为 `\n`。
   - **密码安全态（`password` / `type="password"`）**：自绘层、测试快照与无障碍树统一走 `core_mask_alloc` 按真实 UTF-8 码点数生成 `•` 掩码（绝不泄露明文或字节数）；获焦时 macOS 按需惰性挂载系统 `NSSecureTextField`（带防重入守卫支持获焦态明密文热切换零丢字），Windows 独立挂载 `ES_PASSWORD` `MSFTEDIT_CLASS` 安全编辑框。
4. **零 IPC 悬停样式与右键上下文事件（`OP_HOVER` / `EV_ENTER` / `EV_LEAVE` / `EV_CONTEXT` / `EV_ROW_CTX`）**：
   - `hoverClass` / `hoverStyle` 在 JS 侧预先驻留为 `hsid` 下发 C 端，鼠标滑过时 C 主线程直接切换 `active_sid(n)` 并天然继承主题热切，零跨线程往返。
   - `@mouseenter` / `@mouseleave` 在 C 端维护悬停祖先链并按最近公共祖先（LCA）差分派发，鼠标在卡片内部子节点之间移动**零抖动**；`@contextmenu` 支持树级冒泡、坐标回传与 `stopPropagation()`，`<VirtualTable @row-context>` 原生回传行号、行数据与点击坐标。

## 5. M3 矢量图形、系统桌面服务与实时抓包工作台（向后兼容 v1）

M3 继续沿用 `KUAW_VERSION = 1` 帧头契约，追加 `OP_SVG = 18`、`OP_CMD = 19`、`K_SVG = 7` 与 `EV_REPLY = 11`：

1. **零依赖 C11 SVG 编译器与矢量绘制（`native/core/svg.c` + `<Svg>` / `<Icon>`）**：
   - `svg_compile()` 在纯 C11 内完整支持 W3C SVG Path 指令集（`M/m`、`L/l`、`H/h`、`V/v`、`C/c`、`S/s`、`Q/q`、`T/t` 二次曲线精确升阶、`A/a` 椭圆弧分段 $\le 90^\circ$ 三次贝塞尔逼近、`Z/z` 及紧贴负号/双小数点压缩坐标），并支持直接解析 `<svg viewBox="...">` 复合片段（`<path>` / `<circle>` / `<ellipse>` / `<rect>` / `<line>` / `<polyline>` / `<polygon>`），设 `MAX_SVG_CMDS = 8192` 硬上限抵御畸形输入炸弹。
   - **系统绘图库直接画矢量**：macOS 端通过 `CoreGraphics CGMutablePathRef` 绘制，Windows 端在节点 `Cache` 上缓存 `Direct2D ID2D1PathGeometry` 并配合圆头/圆角 `ID2D1StrokeStyle` 抗锯齿光栅化；矢量色直接使用 `style_of(n)->fg`（即 `currentColor`），切换亮/暗主题或触发 `hoverClass` 时**零重解析、零位图模糊**，默认 `16×16` 内禀尺寸且固定 `flexShrink = 0` 防止在窄行长文本旁被挤压变形。
2. **双端同构系统桌面服务通道（`OP_CMD` / `EV_REPLY` + `packages/runtime/src/desktop.ts`）**：
   - 桌面模态框与菜单必须在 UI 主线程调用，且需在发布态（嵌入式 QuickJS 线程）与开发态（独立 `node --inspect` 子进程）下表现完全一致。`OP_CMD` 携带 `req_id` 将系统能力调用投递至主线程，完成后以 `EV_REPLY` 异步唤醒 JS `Promise`：
     - **系统剪贴板（`CMD_CLIP_GET` / `CMD_CLIP_SET`）**：对接 macOS `NSPasteboard` 与 Windows `OpenClipboard`（`CF_UNICODETEXT` UTF-16 $\leftrightarrow$ UTF-8 双向无损转换）；无头自动化测试模式下自动隔离为进程内剪贴板，不污染开发者宿主机剪贴板。
     - **原生弹出上下文菜单（`CMD_MENU` / `showMenu`）**：对接 macOS `NSMenu popUpMenuPositioningItem:` 与 Windows `CreatePopupMenu` + `TrackPopupMenuEx`，完整支持禁用态、勾选态、分隔线与快捷键标注，异步回传点选 `id`。
     - **原生文件打开/保存对话框（`CMD_OPEN_FILE` / `CMD_SAVE_FILE`）与 UTF-8 文件读写**：对接 macOS `NSOpenPanel` / `NSSavePanel`（动态 `UTType` 过滤）与 Windows Vista+ COM `IFileOpenDialog` / `IFileSaveDialog`，配合宿主直通的 UTF-8 `fs.readText` / `fs.writeText`（Windows `_wfopen` 宽路径安全）完成报文导入导出。

## 6. M4 跨平台统一无障碍树、纯 C 无头测试宿主与零编译器秒级封包（向后兼容 v1）

M4 在保持 `KUAW_VERSION = 1` 不变的前提下追加第 20 号指令 `OP_ARIA = 20`，并交付三大核心工程能力：

1. **跨平台统一 C11 无障碍引擎（`core_ax_collect` / `core_ax_press` + macOS VoiceOver & Windows UIA 对齐）**：
   - **单一真相源**：`@kuaw/vue` 在 `beforeCommit` 阶段将同帧的 `ariaLabel` / `aria-label`、`ariaHidden` / `aria-hidden` 与强类型 `role` 合并为单条 `OP_ARIA` 下发 C 端；C 微内核按可见树序、滚动裁剪交集与祖先 `AX_NONE` 屏蔽规则统一生成 `AxItem` 投影数组，同时服务于 macOS `NSAccessibility`、Windows `WM_GETOBJECT` 与 `kuaw-headless`。
   - **语义合成与零泄漏安全**：无内部子交互控件的可点击容器（如 `<View @click><Icon/><Text>仅异常</Text></View>`）自动聚拢子文本合成为单颗 `AX_BUTTON` 并跳过后代静态文本，防止读屏器重复朗读；纯装饰 `<Svg>` 自动静默，带 `aria-label` 的 `<Svg>` 映射为 `AX_IMAGE`（可点时为 `AX_BUTTON`）；`<Split>` 精准投影至分隔条抓取热区且不遮挡左右双栏控件；密码框在 `AxItem.value` 层统一经 `core_mask_alloc` 脱敏为 `•`，从根源杜绝任何平台读屏接口泄露明文口令。
   - **Windows 零膨胀 UIA 桥接（`+13 KB` vs `+640 KB` `accesskit-c`）**：`win.cpp` 在收到 `WM_GETOBJECT`（`OBJID_CLIENT`）时按需惰性实例化单个 `KuawAcc : public IAccessible` COM 对象，由系统自带 `oleacc.dll`（`LresultFromObject`）与 `UIAutomationCore.dll` 自动映射为完整 Windows UI Automation 控件树（`ROLE_SYSTEM_PUSHBUTTON` / `ROLE_SYSTEM_TEXT` + `STATE_SYSTEM_PROTECTED` / `ROLE_SYSTEM_GRAPHIC` / `ROLE_SYSTEM_SEPARATOR`、`accLocation`、`accHitTest`、`accNavigate`、`accDoDefaultAction`），未开启读屏器时内存开销为 `0` 字节。
   - **Linux AT-SPI 2（`platform/linux/atspi.h`）**：窗口、右键菜单、正在编辑的输入框是真 GTK 控件，由 GTK 自己报；我们自己画的节点另开一条无障碍总线连接登记，再用 `GtkAtSpiSocket`（GTK 4.14 起）接到 GTK 的树下，读屏软件看到的是同一个应用。改的时候注意：
     - 正在编辑的那个输入框要从我们的清单里去掉，不然念两遍；`GtkText` 默认不在读屏树里，建的时候要指定角色。
     - 读屏软件会记下问过的名字和子节点，**内容变了必须发通知**，不然它一直念旧的。有人来问过才开始比较和通知，没开读屏的机器上没有这份开销。
     - 坐标一律相对窗口，Wayland 上程序不知道自己在屏幕哪里；标题栏自己画的时候要加上它的高度。
2. **跨平台纯 C11 无头测试宿主（`native/headless/headless.c` / `kuaw-headless`）**：
   - 完整链接 `core.c + field.c + svg.c + pack.c + Yoga + QuickJS-NG`（并支持 `--child node` 双管道子进程模式），**零 `AppKit` / `CoreText` / `Direct2D` / `user32` 依赖**，内置确定性 UTF-8 中英文折行度量器、完整输入法预编辑 `mark` 状态机与隔离剪贴板/菜单/对话框桩。
   - 在无显示服务器的 Linux/macOS/Windows CI、SSH 终端或受限沙箱中以 **`~7.8 ms`** 中位首帧冷启动运行全量 JSON-line REPL 自动化断言，`stderr` 零系统窗口服务噪音。
3. **无 C 编译器环境的秒级单文件封包（`kuaw pack` / `packages/cli/src/packer.ts` + `native/core/pack.c`）**：
   - **Windows PE64 Overlay 封包**：以 16 字节对齐将 `[压缩过的 JS, 0x00, KuawPackFooter(128B)]` 追加至预编译 `kuaw-stub-windows-x64.exe` 末尾（已封包产物可自动回退至原 `js_off` 幂等重封包），不破坏 PE 节表与导入表。
   - **macOS Mach-O 64 纯 JS `__LINKEDIT` 注入与 SHA-256 重签**：Apple Silicon 内核强制校验 Mach-O 全文件 4KB 页哈希，直接向文件尾追加字节会立即被 `amfid` `SIGKILL`。`packer.ts` 用 100% 纯 Node.js（`Buffer` + `node:crypto`）将 JS 包与 `KuawPackFooter` 注入 `__LINKEDIT` 段，同步更新 `__LINKEDIT` 段大小（16KB 页对齐）与 `LC_CODE_SIGNATURE` 偏移，并按大端序生成完整 `CS_SuperBlob` + `CS_CodeDirectory v0x20400`（`CS_ADHOC`、`CS_EXECSEG_MAIN_BINARY`、全文件 4KB SHA-256 页摘要），配合纯 JS Mach-O `LC_LOAD_*_DYLIB` 依赖审计器，**全程无需 `clang`、`zig`、`ld`、`codesign` 或 `otool`**，`< 0.3 秒` 生成通过 `/usr/bin/codesign -vvv --strict` 严格校验的独立可执行文件。
   - **运行时 `O(1)` 自解压（`pack_load()`）**：启动时在 macOS 定位于 `LC_CODE_SIGNATURE.dataoff - 128`、在 Windows/Linux 定位于 `EOF - 128`，以拆分魔数校验（避免 `.rodata` 自身出现连续魔数字面量导致误匹配）直接提取业务 JS 包与窗口标题/宽高。

## 7. M5 Linux 桌面双架构、iOS / Android 移动端扩展与跨端自适应视口（向后兼容 v1）

M5 在**不新增任何下行帧协议指令**的前提下，将微内核与原生宿主扩展至 Linux 桌面（`x64` / `arm64`）、iOS 与 Android，并补齐跨平台响应式视口与零样板项目脚手架闭环：

1. **微内核移动端安全区、统一视口事件（`EV_VIEWPORT`）与 120Hz 帧率无关指数衰减惯性物理（`core.c`）**：
   - **灵动岛 / 挖孔 / 底部手势条安全区（`core_safe_insets`）与 `useViewport()` 响应式状态**：宿主将系统安全区（iOS `safeAreaInsetsDidChange`、Android `WindowInsets.Type.systemBars() | displayCutout()`）直接注入根容器 `1` 号节点的四边 Yoga `Padding`；`core_layout` 在视口宽高、DPI 缩放或安全区发生变化时单点去重派发 `EV_VIEWPORT = 12`（`"w,h,scale,top,right,bottom,left"`），六大宿主零重复胶水驱动 `@kuaw/vue` `useViewport()` 只读响应式 `{ width, height, scale, insets, compact, portrait }`；`<Split>` 在横向与纵向动态切换时自动归位主栏交叉轴尺寸，确保桌面宽屏与手机窄屏无缝热切。
   - **触屏 `8 DIP` 防误触分流与 `±12 DIP` 宽热区**：`core_touch_down/move/up/cancel` 自动识别手指轻点、列表跟手滑动（越过 `8 DIP` 阈值立即取消按钮按下态并平滑衔接剩余滑动增量，支持嵌套 `<ScrollView>` 触底冒泡）以及 `±12 DIP` 扩宽热区 `<Split>` 分栏拖拽。
   - **帧率无关指数衰减惯性（`core_fling_tick`）与轻触急停（Catch-to-Stop）**：采用时间常数 $\tau = 0.325\text{ s}$ 的解析积分 $\Delta s = v_0 \tau (1 - e^{-\Delta t / \tau})$，在 60Hz、90Hz 与 120Hz ProMotion / LTPO 刷新率下总滑行距离严格一致（终点误差 `< 1 DIP`）；高速滑行中途手指轻触屏幕立即急停且绝不误触底层行点击。
2. **Linux 桌面零 sysroot 原生宿主（`native/platform/linux/{gtk4_abi.h, linux.c}`）**：
   - 通过类型化 C11 函数表动态 `dlopen` 绑定系统 `libgtk-4.so.1`、`libpangocairo-1.0.so.0`、`libcairo.so.2` 与 `libgio-2.0.so.0`，在 macOS / Windows 上仅凭 `zig 0.17`（`*-linux-gnu.2.28`）即可直接交叉编译出 `< 1.15 MB` 的 `linux-x64` 与 `linux-arm64` 单文件 ELF64（编译期仅链接 `libc/libm/libdl/libpthread`）；`packer.ts` 同步支持 `packElfBuffer` 零编译器秒级封包（`/proc/self/exe` `O(1)` 自解压）与 `auditElf` 纯 JS 动态段审计。
   - 完整支持 Wayland / X11 三态共享输入控件（监听 `preedit-changed` 保护 IBus / Fcitx5 拼音组词）、`GdkClipboard`、`GtkPopoverMenu` 以及优先直通 `xdg-desktop-portal` 的 `GtkFileDialog`（老系统自动回退 `GtkFileChooserNative`）。
3. **iOS 免 JIT 原生宿主（`native/platform/ios/{ios.h, ios.m}`）**：
   - 纯解释态 `QuickJS-NG` 100% 满足 App Store 审核条款 2.5.2；文字折行、圆角边框与三次贝塞尔 `<Svg>` 由 `CoreText` / `CoreGraphics` 绘制；三态 `UITextField` / 安全 `UITextField` / `UITextView` 通过 `markedTextRange` 保护中文输入法组词；`CADisplayLink` 驱动 120Hz ProMotion 惯性滑行；`KIOSAxElement` 无缝对接 iOS VoiceOver。
4. **Android 单 `DirectByteBuffer` 帧协议与 `16 KB` 页对齐宿主（`native/platform/android/`）**：
   - **每帧 1 次 JNI 跨界**：`nativeStep` 在单次 JNI 调用内完成业务帧消费、120Hz 惯性步进、Yoga 布局与整帧可见绘制指令流（`KDL_CLEAR / KDL_RRECT / KDL_TEXT / KDL_SVG / KDL_CLIP_PUSH / KDL_CLIP_POP / KDL_EDIT_SYNC`）编码，`KuawView.kt` 从 `DirectByteBuffer` 顺序解码直驱硬件加速 `Canvas`；C 侧内置 512 槽位 FNV-1a 文字度量缓存，未命中时才回调 Kotlin `StaticLayout.Builder`。
   - **拼音组词、TalkBack 与 Android 15–17 16KB 页合规**：通过 `BaseInputConnection.getComposingSpanStart` 守护中文拼音组词，通过 `AccessibilityNodeProvider` 暴露虚拟无障碍树给 TalkBack，并在 `CMakeLists.txt` 与 `build-native.mjs` 默认强制 `-Wl,-z,max-page-size=16384`。
5. **嵌入式 Web 标准原语、本地数据目录持久化、动态窗口标题（`CMD_TITLE = 8`）与跨端工作台键盘引擎（`EV_KEY = 13` / `CMD_FOCUS = 7`）**：
   - 消除 `kuaw dev`（Node 24）与 `kuaw pack / build`（嵌入式 `QuickJS-NG`）之间的运行时差异：`qjs-prelude.ts` 为单文件发布态补齐 `TextEncoder` / `TextDecoder`、`URL` / `URLSearchParams`（双向实时联动）、`btoa` / `atob`、`structuredClone`（支持循环引用与 TypedArray/Map/Set）、`performance.now()`、`AbortController`、`Headers`、`Response` 与异步 `globalThis.fetch`；C 端在后台工作线程直连各平台系统原生网络栈（macOS / iOS `NSURLSession`、Windows `winhttp.dll` 按需加载、Linux 系统 `libcurl.so.4` `dlopen` + 纯 C11 POSIX HTTP/1.1 `chunked` 解码、Android `HttpURLConnection`），**零第三方 SSL/HTTP 依赖、不阻塞 UI 主线程与 QuickJS 工作线程**。
   - 补齐 Windows `IFileOpenDialog::GetResults` 多文件数组提取（`openFilesDialog()`）、`CMD_TITLE = 8` 全平台动态窗口标题（`setWindowTitle()`）以及 UTF-8/Win32 宽路径安全的 `fs.{exists, mkdir, remove, dataDir}` 本地应用配置目录持久化。
   - `core_key` 与 `CMD_FOCUS` 在微内核统一守护输入法拼音预编辑期按键与原生输入框复制/粘贴/撤销快捷键，驱动 `@kuaw/vue` 的 `useHotkey()`、`<Input @enter>` 与 `InputHandle.focus()/blur()` 编程式焦点控制。
6. **零样板项目脚手架（`kuaw init`）、默认宿主 `--target` 推导与预编译基底镜像校验（`KUAW_STUB_URL` / `KUAW_STUB_SHA256`）**：
   - `kuaw init <目录> [--title 标题]` 一键生成纯 ESM `.vue` + `.tsx` + `useViewport()` + `useHotkey()` + 数值列 `text-right` + VS Code `9229` 源码断点起始项目（带非空目录保护）；`kuaw dev` / `kuaw pack` / `kuaw build` 自动识别 macOS / Windows / Linux 宿主平台。
   - GitHub Actions 流水线自动构建与审计五平台预编译基底（`kuaw-stub-macos-arm64`、`kuaw-stub-macos-x64`、`kuaw-stub-windows-x64.exe`、`kuaw-stub-linux-x64`、`kuaw-stub-linux-arm64`），`ensureStub` 支持 `KUAW_STUB_URL` 镜像自动拉取与 Mach-O/PE64/ELF64 文件头 + `KUAW_STUB_SHA256` 完整性校验。

## 8. M7（v1.2）：OS 原生 `<Image>` 管线、`<Tooltip>` / `<Dialog>` 微内核模态焦点陷阱、系统托盘/全局热键与跨重启布局持久化（向后兼容 v1）

M7 继续保持 `KUAW_VERSION = 1` 与 48 字节 `KStyle` 零破坏追加，新增第 21 号指令 `OP_IMAGE = 21`、第 8 类原生节点 `K_IMAGE = 8`、系统命令 `CMD_MODAL = 12`、`CMD_TRAY = 13`、`CMD_GLOBAL_KEY = 14`、`CMD_WINDOW = 15` 以及上行事件 `EV_TRAY = 16`、`EV_GLOBAL_KEY = 17`：

1. **零 `libpng` / `libjpeg` 膨胀的跨端位图管线（`native/core/image.c` + 五端系统自带解码器）**：
   - **O(1) 头部尺寸嗅探与 Yoga 固有纵横比推导**：`kuaw_image_sniff()` 在不解码像素的前提下从 PNG（`IHDR`）、GIF87a/89a、WebP（`VP8 ` / `VP8L` / `VP8X`）、BMP（含负高顶向下位图）、JPEG（`SOF0..SOF15`）与 ICO 头部提取 `nat_w × nat_h`，驱动 `restyle()` 在仅声明 `w-*` 或 `h-*`（或均未声明）时按固有纵横比自动计算另一轴尺寸并响应 `max-w-*` 等比钳制；`core_image_fit_rect()` 统一五端 `contain` / `cover` / `fill` 目标绘制矩形。
   - **五端 OS 内置图形栈直绘（`0` 新增第三方动态库）**：macOS / iOS 通过零拷贝 `CFDataCreateWithBytesNoCopy` → `ImageIO.framework` `CGImageSource` 解码并按 `rev` 缓存在 `Node.view`；Windows 通过 `ole32.dll` `CoCreateInstance(CLSID_WICImagingFactory)` 按需调用系统内置 WIC 转为 `32bppPBGRA` `ID2D1Bitmap`（PE 导入表 **0 新增 DLL**）；Linux 通过 `dlopen("libgdk_pixbuf-2.0.so.0")` `GdkPixbufLoader` 配合 Cairo 圆角路径裁剪绘制；Android 在 `DirectByteBuffer` 绘制流追加 `KDL_IMAGE = 8`，按 `(uintptr_t)n->view != im->rev` 门控仅在图像变更帧内联字节（`!d.oom` 后才提交标记），Kotlin 侧以 128 槽 LRU 缓存 `BitmapFactory` 位图直驱 `Canvas.drawBitmap`。
2. **`<Tooltip>` 悬停轻提示与 `<Dialog>` 微内核级模态焦点陷阱（`CMD_MODAL = 12` + `packages/vue/src/overlay.ts`）**：
   - `<Tooltip>` 渲染于 `<Overlay :backdrop="false" :close-on-escape="false">` 顶层穿透层，默认 `180 ms` 悬停延迟，靠近视口边缘与移动端安全区自动翻转夹紧且绝不拦截底层点击。
   - `<Dialog>` 维护模块级 LIFO `modalStack` 联动 `CMD_MODAL = 12`（`setModalRoot`）：微内核 `core_in_modal_scope()` 将 `Tab` / `Shift+Tab` 焦点环、`CMD_FOCUS` 与 `core_ax_collect` / `core_ax_press` 读屏无障碍树严格约束在当前模态框子树（自动放行在模态框内部打开的后序 `NF_FLOAT` 顶层 `<Select>` / `<Popover>` 浮层），并在对话框挂载同帧支持未排版 `<Input>` 即时增量布局聚焦，关闭或节点卸载时自动解锁并按 `returnFocus` 归还焦点。
3. **系统状态栏托盘常驻、全局唤醒热键与跨重启窗口/`<Split>` 布局持久化（`CMD_TRAY` / `CMD_GLOBAL_KEY` / `CMD_WINDOW` + `tray.ts` / `persist.ts`）**：
   - **零新增外部库的状态栏托盘与关闭隐藏拦截（`CMD_TRAY = 13` / `EV_TRAY = 16`）**：对接 macOS `NSStatusBar` `NSStatusItem` + `NSMenu`（`windowShouldClose:` 拦截 `orderOut:`）、Windows `Shell_NotifyIconW` + `TrackPopupMenuEx`（`WM_CLOSE` 拦截 `SW_HIDE`）、Linux `StatusNotifierItem` + `com.canonical.dbusmenu`（`platform/linux/tray.h`，走 GTK 带进来的 GIO；单开一条 D-Bus 连接，因为规范里没有“移除图标”，只有断开连接桌面才会收走它；登记必须用异步调用，桌面收到后会马上回头来问标题和图标，干等着就互相卡死；藏着窗口时面板崩了要把窗口放出来）；`useTray(() => ...)` 在业务响应式状态变更时按签名去重增量刷新托盘勾选态与 Tooltip。
   - **系统级 64 槽后台唤醒热键（`CMD_GLOBAL_KEY = 14` / `EV_GLOBAL_KEY = 17`）**：macOS 按需 `dlopen` 系统 `Carbon.framework` `RegisterEventHotKey`（**0 新增 `LC_LOAD_DYLIB`、无需辅助功能 TCC 隐私授权弹窗**），Windows 调用 `RegisterHotKey`（`MOD_NOREPEAT`），Linux 见 `platform/linux/hotkey.h`（X11 用 `libxcb` 单开连接登记，四种大小写锁、数字锁组合都要登记，不用 Xlib 是因为它的报错走全局处理函数，会和 GTK 的互相盖掉；Wayland 走 `org.freedesktop.portal.GlobalShortcuts`，规定一个会话只能登记一次，所以攒 50 毫秒整组重报，会话名固定用程序名，KDE 拿它记住用户改过的键），移动端优雅回退 `false`，主窗口隐藏至托盘或后台失焦时仍可一键唤起工作台。
   - **跨重启零闪烁几何与比例水合（`CMD_WINDOW = 15` + `packages/vue/src/persist.ts`）**：桌面各端在 `WIN_OP_SET_BOUNDS` 内置目标显示器可视工作区钳制（防止拔掉外接显示器后窗口恢复到离屏不可见区域）；`persist.ts` 在首帧渲染前同步读取 `<fs.dataDir(appName)>/ui-state.json`，使 `<Split persist-key>` 在第 1 帧直接按持久化比例生成 `OP_SPLIT`（**0 px 启动闪烁**），高频拖拽与缩放按 `20 ms` 防抖合并写盘；同时发布态编译自动开启 `-fno-unwind-tables -fno-asynchronous-unwind-tables` 剥离无用 DWARF 展开表，在补齐 M7 全套能力的同时将 Linux / Windows 单文件体积进一步缩减逾 `80 KB`。

## 9. M8（v1.3）：宿主无关原生 C 扩展插件 ABI（`kuaw_ext_v1`）与按需社区引擎桥（`ext-sqlite` / `ext-keychain`）

M8 在严守**默认预编译基底 `kuaw-stub-*` 零字节膨胀（`+0 B`）**的前提下，交付稳定的微内核 C/C++ 插件扩展机制与两大官方按需社区引擎桥接层：

1. **纯 C11 宿主无关插件 ABI（`native/include/kuaw_ext.h`，`KUAW_EXT_ABI_V1 = 1`）与双线程后台调度器（`native/core/ext.c`）**：
   - **零引擎耦合**：插件仅包含标准 C11 头文件与 `kuaw_ext.h`，不依赖 QuickJS、Node N-API 或任何平台 GUI 头文件；通过 `KuawExtHostApi` 获取内存分配、高精度时钟、跨平台 `data_dir` 与异步事件发射器 `emit_event`（`EV_EXT = 18` → `onExtensionEvent`）。
   - **UI 主线程零介入与 `KUAW_EXT_SERIAL` 插件级 FIFO 串行调度**：双线程可连接（joinable）C 工作池承载所有耗时 I/O 与计算；标记 `KUAW_EXT_SERIAL` 的插件方法（如同一 SQLite 连接上的并发事务与百万行查询）在后台工作池内严格按 FIFO 顺序串行执行，宿主退出时 `kuaw_ext_shutdown()` 先排空并 join 工作线程，再按注册逆序（LIFO）确定性执行每个插件的 `on_cleanup`。
   - **双向零拷贝 `ArrayBuffer` 直通与 `kuaw dev --ext` 双管道同构**：嵌入式 QuickJS 模式下，`ExtPin` 在后台 C Worker 执行期间通过 `JS_DupValue`（及 `transfer: true` 下的 `JS_SetImmutableArrayBuffer`）原地钉住入参 `ArrayBuffer` 内存，Worker 返回后按需 `JS_DetachArrayBuffer`；C 插件分配的输出缓冲区通过 `JS_NewArrayBuffer` 自定义 `qjs_ext_buf_realloc` 终结器直接移交 JS GC（**`0 memcpy`**）。`kuaw dev --ext`（`--child node`）开发态自动经 `#ifdef KUAW_WITH_EXT` 条件编译的 `CMD_EXT = 16`（`\x01B64\n` 二进制信封）跨进程路由，保持 HMR 与源码断点 100% 同构。
2. **官方按需社区引擎桥接（`--ext sqlite,keychain` 或 `package.json` `kuaw.extensions`）**：
   - **`ext-sqlite`（官方 SQLite 3.55.0 Amalgamation + SHA-256 锁死校验）**：支持 UTF-8 文件库（默认开启 WAL 并发模式）与 `:memory:` 内存库、FTS5 全文检索、JSON1、C 侧预编译事务批处理 `batch`、`KSQLP` 二进制强类型参数绑定（保留 64 位 `BigInt` 与原始 `BLOB`）及 `KSQL` 零拷贝结果集解码（`SqliteBinaryTable`，BLOB 列直接映射为底层 `ArrayBuffer` 的 `Uint8Array` 切片）。实测后台 C Worker 连续全表聚合扫描 **1,000,000 行**本地数据时，UI 主线程 120Hz 2 万行 `<VirtualTable>` 滚动平均帧耗时增量仅 **`0.0914 ms`**（远低于 `< 0.2 ms` 红线）且 **0 白屏**。
   - **`ext-keychain`（零新增动态库的系统级凭据加密存储）**：macOS / iOS 运行时 `dlopen` 系统 `Security.framework`（`SecItem*`），Windows 运行时 `LoadLibraryW("crypt32.dll")` 调用会话级 DPAPI（`CryptProtectData` / `CryptUnprotectData`），Linux 运行时 `dlopen("libsecret-1.so.0")` 对接 Secret Service，无桌面会话或指定 `KUAW_KEYCHAIN_DIR` 时启用内置 FIPS 180-4 SHA-256 + 256-bit CSPRNG 主密钥 + 128-bit 随机 Nonce + RFC 2104 HMAC-SHA256 认证加密保险库（`KVLT` v1），磁盘密文翻转单比特立即拒收；静态编入 `sqlite + keychain` 的三端单文件可执行程序（macOS `1.89 MB` / Windows `2.05 MB` / Linux `1.89 MB`）依然保持 **0 非系统动态库依赖**。

## 10. M9（v2.0）：编译期静态子树下沉、独立 npm 包与五端发布包

怎么用见 [`guide.md`](./guide.md) 的 1.2 和 2.1，这里只记设计约束和改了会怎样。

1. **静态子树下沉（`packages/cli/src/blueprint.ts` → `OP_DEFBP` + `OP_INST`）**：
   - **编译期**：作为 `nodeTransform` 挂进 Vue 官方编译器，进根节点时改写语法树，插值表达式仍由 Vue 翻译，所以 `v-for` 作用域、`ref` 解包、自动 `key` 都不用自己处理。资格用白名单判断：以后 Vue 或 `kuaw` 加了新属性，默认是不下沉，而不是出错。`v-if` / `v-for` 只许写在最外层：Vue 会把它们剥成包在外面的条件和循环，不影响蓝图里的结构；放到里层，蓝图的节点数就不固定了。
   - **元素名带内容哈希（`__bp:<哈希>`）**：两份不同的蓝图对 Vue 是两种元素，同一位置切换时一定重建；不带哈希的话 Vue 会就地复用，界面停在旧结构上。
   - **会变的样式占一个槽（`BP_STYLE`）**：值是样式编号，和文字一起塞进那一条 `OP_INST`。每份实例要记着自己用着哪几个编号（`HostNode.bpSids`），换样式、拆掉时都得还；漏一处，进度条动几下编号就涨几千个。最外层的 `:class` / `:style` 不占槽，留给 Vue 当普通属性，和父组件透传走同一条路。
   - **编号整段归还**：蓝图根在 JS 侧只有一个 `HostNode`，却占 `id～id+span-1` 共 `span` 个编号。只还 1 个，反复开关的界面会让 C 端节点数组越长越大。
   - **点击要找回主人**：蓝图里的按钮没有自己的 `HostNode`，`EV_PRESS` 带回的是内部编号，要往前找到蓝图根再冒泡，否则外层 `@click` 收不到。
   - **蓝图编号只从 `allocBlueprintId()` 发**：静态蓝图和 `<VirtualTable>` 各数各的会撞号，C 端拒收整帧。带可拖列宽的表独占蓝图和可变样式，卸载后留给下一张同结构的表复用；不复用的话 65535 个样式编号迟早用光。
2. **两种运行方式（`workspace.ts`）**：仓库里直接跑 `.ts` 源码；装成 npm 包时跑编译好的 `.mjs`，框架模块用 `import.meta.resolve` 找。Node 24 不给 `node_modules` 里的文件去类型，混用会报 `ERR_UNSUPPORTED_NODE_MODULES_TYPE_STRIPPING`。`kuaw npm-pack` 按文件一对一编译，不合并：`@kuaw/runtime` 的几个入口共用同一份状态，各打一包就变成好几份。
3. **发布包（`release.ts`）**：
   - **Windows 先写资源、再封 JS**：JS 载荷的位置是写死的文件偏移，反过来做会读不到。Authenticode 证书由 `signtool` 追加在最末尾，所以 `pack.c` 从数据目录第 4 项找到证书起点，在它前面找载荷；载荷尾部按 16 字节对齐，避开 `signtool` 的补齐。
   - **Windows 图标按像素取，不能用 `LR_SHARED`**：它按资源名缓存、不看尺寸，先取过 32 像素再取 16，拿到的还是 32，标题栏和托盘会发糊。窗口图标跟着显示器缩放比重取，换上新的再释放旧的。
   - **macOS 通用二进制每片 16 KB 对齐，各带一份 JS**：`pack.c` 先按当前芯片找到自己那一片，偏移都从片头算。直接在文件开头找只会看到 `0xcafebabe`，窗口打开是空白的。
   - **Linux 目录项要写全**：`dpkg` 不会自己建缺少的目录，精简系统上没有 `hicolor` 图标目录，漏写就装不上。
   - **归档全部自己写（`archive.ts`）**：macOS / Windows 上没有 `dpkg-deb`；时间戳写死，同样的输入打出来逐字节相同。

## 11. M10（v2.1）：主线程动画引擎与窗口毛玻璃

使用方法见 [`guide.md` 3.3](./guide.md#33-进出场动画与一次性动画)，这里只写改内核时不能破坏的约定。

1. **一段动画只有两条消息**：业务发一条 `OP_ANIM = 22`，播完宿主回一条 `EV_ANIM_DONE = 19`，中间每一帧都在窗口线程里算（`native/core/anim.c`）。所以业务线程卡死、停在断点上，动画照样播完。协议版本仍是 `1`，只增不改。
   - `cfg` 各位的含义写在 `kuaw.h` 的 `KANIM_*` 旁边。带没定义过的位、`NaN`、越界数值的帧整帧拒收，树不动。
   - 被新的一段换掉、节点被删，旧的序号**永远不会**再通知。JS 侧据此把旧的 `await` 了结成 `false`。
2. **不动的节点不付钱**：状态是单独申请的，没有动画的节点只多一个空指针；在动的节点另有一张紧凑表，1 万个静止节点陪着，走一步的耗时不变。`KStyle` 仍是 48 字节。
3. **两类通道分开**：不透明度、位移、缩放、底色只影响怎么画，不碰 Yoga；宽、高每帧重排。`core_box` 给此刻画在哪（命中、绘制用），`core_rest_box` 给停下来以后在哪（`CMD_RECT` / `measure()` 用）。弹层靠后者定位，换成前者的话弹窗缩放到一半时弹出的下拉会贴歪。
4. **不开离屏图层**：父级的不透明度一路乘进每种颜色里，不用 `ID2D1Layer` / `cairo_push_group`。代价是半透明时重叠的部分会互相透出来，100 多毫秒的过渡里看不出；好处是 2 万行表格上弹窗内存不涨。
5. **退场（`KANIM_INERT`）从第一帧起就等于不在了**：命中、`Tab`、读屏、模态根、`CMD_FOCUS` 都要用 `node_gone()` 判断，不能只看 `NF_HIDE`。
6. **系统输入框没法跟着淡入缩放，所以先遮住**：`plat_edit_hide()` 被调用时如果 `g_field` 还在，意思是“只是遮一下”，平台必须让控件看不见、但**不能丢焦点**，否则弹窗打开那 150 毫秒里敲的字和没上屏的拼音就没了。遮着的时候文字由内核自己画。
7. **时钟按需开**：`core_animating() || core_flinging()` 才开，停下就关，静止时一次都不唤醒。计时从第一次步进算起（`t0`），保证起点那一帧真的画出来过。各端时钟：macOS 14+ 与 iOS 用 `CADisplayLink`，macOS 13 用 120Hz 定时器，Linux 用 GTK 帧时钟，Android 用 `postInvalidateOnAnimation`，Windows（M13 升级）用按需唤醒的 `DwmFlush` 垂直同步线程（无 DWM 或远程桌面回退 `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` 8ms 高精度计时器），静止时阻塞在条件变量上 0 次唤醒。
8. **毛玻璃（`WIN_OP_SET_BACKDROP = 8`）**：macOS 是垫在内容后面的 `NSVisualEffectView`；Windows 走 `dwmapi`，全部运行时取函数地址，不新增导入。不支持的系统回 `0`，不算错误。Windows 客户区统一走 `ID2D1DCRenderTarget` + 32 位预乘 DIB 双缓冲再 `BitBlt`（`ID2D1HwndRenderTarget` 既不支持 `PREMULTIPLIED` 透明通道导致云母透不出来，又会在多显卡加 `IddCx` 虚拟显示器环境下跨适配器呈现整窗泛白）；同时 `RichEdit` 走 GDI 画出的像素 Alpha 全是 `0`，开启材质后绘制完必须把 Alpha 刷回 `255`（`opaque_edit`），否则 DWM 会把底层材质叠进输入框（深色泛白，浅色黑字直接隐身）。

## 12. M11（v2.1）：内联富文本与等宽字体

使用方法见 [`guide.md` 3.4](./guide.md#34-富文本搜索高亮与代码着色)，这里只写改内核时不能破坏的约定。

1. **一段富文本仍然只有一个节点**：`<Span>` 只活在 JS 侧，`id` 是 0，没有原生节点，也没有 Yoga 节点。整段文字拼成一条 `OP_TEXT`，样式另发一条 `OP_SPANS = 23`：`id, 段数, 段数×{起始字节, 字节长度, sid | mask << 16}`，段数 0 表示清空。协议版本仍是 `1`，只增不改。
   - 分段必须递增、不重叠。JS 侧的 `encodeRichSpans` 负责把嵌套和重叠展平；C 端收到乱序、重叠、零长、没定义过的 `sid`、不认识的 `mask` 位，整帧拒收，原来的分段不动。
2. **存样式编号，不存颜色**：`mask`（`KSPAN_*`）说明这一段要盖住外层的哪几样，值到 `g_styles[sid]` 里现取。所以换主题只重发 `OP_DEFSTYLE`，分段表一个字都不用动。代价是 `flush_redo` 除了看节点自己的 `sid`，还要翻它的分段；漏了这一步，换主题后分段会停在旧颜色上。
   - 编号要成对 `hold` / `drop`。一次编码要申请好几个新编号，**每拿到一个必须马上占住**：在用的样式超过 1024 个后，没占住的会被下一个申请回收掉，几种颜色就变成同一种。
3. **区间以 UTF-8 字节为准，平台自己换算**：Pango 直接用；CoreText、DirectWrite、Android 要 UTF-16，用 `core_u8_advance_u16` 从上一段的终点接着数，整段只扫一遍。取区间一律先过 `core_span_clip`：文字刚变短、分段还没跟上的那一帧，越界的会裁掉，落在一个字中间的会跳过。
4. **测量走 `plat_measure_node`**：粗体和等宽会改变宽度，漏算的话文字会被裁掉或者多折一行。没有分段、也不是等宽的节点必须和 `plat_measure` 结果完全一样。只改颜色的分段不影响排版，Android 的测量缓存键里不含它们。
5. **各端怎么画**：

   | 平台 | 字体与颜色 | 底色 |
   | --- | --- | --- |
   | macOS / iOS（`platform/ct_rich.h`） | `CFAttributedString` 分段属性 | CoreText 画不出圆角底色，自己按行算位置，先铺色块再盖字 |
   | Windows | 字重、字体存进 `IDWriteTextLayout`；颜色画的时候现套，画完就摘 | `HitTestTextRange`，折几行返回几块 |
   | Linux | `PangoAttrList` | Pango 自己画，直角 |
   | Android | `SpannableString`，`KDL_TEXT` 尾部带分段 | `BackgroundColorSpan`，直角 |

   - **截断的行，底色只能铺到省略号前面**。CoreText 里 `CTLineGetStringRange` 对截断过的行仍然返回整串，截断点之后的 offset 又全是 0，只能从省略号那个 run 的起点取截断位置（`ct_cut`）；Windows 除了跳过 `isTrimmed` 和非正文内联对象（`!isText`），还要在行被截断（`lm.isTrimmed`）时从行尾扣掉省略号宽度（`dots_w`），否则底色会垫到 `…` 底下。
   - **Windows 的画刷不能留在布局缓存里**：画刷只认建它的那块画布，同一份布局既画到窗口也画到截图用的 DC，换块画布就报 `D2DERR_WRONG_RESOURCE_DOMAIN`；动画里不透明度每帧也在变。
   - **Pango 的透明度 0 是“没设”**，会画成不透明，全透明要传 1。
   - **Android 不用系统的 `StyleSpan`**：它只会加粗，不会变回常规，外层是粗体时 `:bold="false"` 就没效果。指令格式变了，`KDL_VERSION` 从 2 升到 3：`KuawView.kt` 是拷进业务工程的，和 `.so` 版本对不上会当场报错，不会画花屏。
6. **输入框获焦前后字体要一致**：`font-mono` 的 `<Input>`，自己画的和系统控件画的必须是同一个字体，否则点进去字会跳。Linux 的 GTK 控件只能用 CSS 换字体，整个进程装一份样式表，之后只加减类名。

## 13. M12（v2.1）：细粒度脏矩形裁剪与多平台黄金像素对比回归

无头与真窗口诊断命令（`damage`、`pixdiff`、`golden`）见 [`guide.md` 第 8 节](./guide.md)，这里只记改内核或各平台绘制层时不能破坏的约定。

1. **4 槽两两不相交脏区累加器（`KDamage`，`KDAMAGE_MAX = 4`）**：
   - `core_notify_damage(id)` 同时记录节点变更前的旧绘制包围盒（`core_paint_box`，含溢出子节点与祖先嵌套 `OP_ANIM` 位移/缩放变形）并打上 `NF_SNAP_NEW` 在布局完成后补记新包围盒；每个脏框外扩 `+2 DIP` 抗锯齿/焦点环边距后向外对齐到物理整像素网格。
   - 累加器通过单边 L/T 重叠削边与超过 4 槽时的**最小空白死区面积对归并**，保证吐出的 `rects[0..count-1]` **严格两两不相交**（避免同一半透明像素在同帧被两个裁剪框重复叠画导致残影加深，也避免左上与右下同时更新退化为全屏包围盒）；当累计脏面积达到视口 `85%`、视口尺寸/缩放/安全区变化或根节点页面底色切换时自动升级为 `full = true`。
2. **`OP_SPLIT` 幂等防误标脏**：`<Split>` 内部插槽刷新时若 `size / min_a / min_b` 未变，渲染器与 `core.c` 均保持幂等跳过，绝不误标脏整个分栏容器而冲掉局部裁剪。
3. **五端持久帧缓冲与系统控件物理隔离**：
   - **macOS（`mac.m`）与 iOS（`ios.m`）**：按 `KDamage.rects` 逐块调用 `setNeedsDisplayInRect:`，在 `drawRect:` 内读取系统合并后的 `getRectsBeingDrawn:count:`（iOS 持久离屏画布逐矩形 `CGContextClipToRect`），配合二维 `self_vis` `+2 DIP` 节点快速剔除。
   - **Windows（`win.cpp`）**：持久 `g_buf_dc`（32 位预乘 DIB）仅在 `GetUpdateRgn` 拆出的脏矩形（对齐 `4 DIP` 网格避开 ClearType 亚像素跨缝偏移）上 `BindDC` 重绘并局部 `BitBlt`；**`opaque_edit` 必须使用独立 `g_ed_dc` 临时位图**修正 `RichEdit` GDI Alpha 通道，严禁借用持久 `g_buf_dc` 左上角造成残影污染。
   - **Linux（`linux.c`）**：维护 HiDPI 物理分辨率 `cairo_image_surface_t` 持久后备缓冲，仅对脏矩形做 `cairo_clip` 光栅化，窗口纯曝光直接整幅贴回（`0` 次 Pango 重排版）。

## 14. M13（v2.1）：静态文本零控件选区复制、外部文件拖放与 Windows 高刷垂直同步

用法见 [`guide.md` 3.5](./guide.md#35-静态文字划词复制与外部文件拖放)，这里只记改内核或各平台宿主时不能破坏的约定。

1. **零控件全局单选区（`NF_SELECT = 256`、`CMD_SEL_GET = 17`）**：
   - **每节点 `+0 B`（`sizeof(Node) == 184 B`）**：内核只存一份 `g_sel`（`id / anchor / focus`），绝不挂载隐藏系统输入控件。`anchor` 与 `focus` 必须过 `core_u8_snap` 对齐合法 UTF-8 码点边界，节点文本更新、隐藏或销毁时立刻裁剪或清空并调用 `core_notify_damage(g_sel.id)`，否则 M12 持久后备缓冲会留下选区色块残影。
   - **交互优先级**：节点自身或祖先带 `NF_CLICK` 时保持按钮点击与箭头光标，不切 `CUR_IBEAM`；有聚焦 `<Input>` 时 `Mod+C / Mod+A / Escape` 归系统输入框，无聚焦 `<Input>` 且 `g_sel` 非空时内核直接拷入系统剪贴板并吞掉按键（不穿透触发业务表格行复制快捷键）。
2. **外部文件拖放（`EV_DROP = 20`：`DROP_OVER / DROP_LEAVE / DROP_DROP`）**：
   - 不新增下行帧指令；命中节点必须受 `core_in_modal_scope` 保护，模态 `<Dialog>` 打开时底层投放区收不到拖放事件；`DROP_DROP` 空路径载荷在 `core_file_drop` 入口直接拒收。
   - Windows 必须动态调用 `ChangeWindowMessageFilterEx` 放行 `WM_DROPFILES` 与 `WM_COPYGLOBALDATA`（`0x0049`），否则以管理员权限运行工具时普通权限资源管理器拖不进文件；Linux `GtkDropTarget` 全部走可选 `dlsym`，老版 GTK4 缺符号时静默降级不崩。
3. **Windows 按需 `DwmFlush` 垂直同步线程（`win.cpp`）**：
   - 取代受 `15.6 ms` 系统时钟粒度限制的 `SetTimer`（`~64 fps`）：工作线程在 `!g_vsync_want` 时完全阻塞在 `CONDITION_VARIABLE` 上（静止态 `0` 唤醒）；动画或惯性滑行期间对齐 `DwmFlush()`（失败时回退 `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` 8ms），并用原子 `g_vsync_queued` 门控 `PostMessageW(WM_ANIM_TICK)` 防止主线程忙时消息队列积压。

## 15. M15（v2.2.0）：单文件安全自更新与跨平台可执行文件原子自替换

用法见 [`guide.md` 6.5](./guide.md#65-单文件安全自更新kuawupdater-与-kuaw-update-sign)，这里只记改宿主或 `@kuaw/updater` 时不能破坏的约定。

1. **零微内核指令膨胀与移动端商店合规**：
   - `OP_MAX`、`sizeof(KStyle) == 48 B` 与 `sizeof(Node) == 184 B` 一律不动；不把自更新做成 `--ext` C 插件，否则使用零编译器 `kuaw pack` 的绝大多数单文件应用就用不上自更新。全部密码学验签、流式摘要与状态机收在按需摇树的 `@kuaw/updater`（不用它的项目打包 `0` 字节新增，且 `@kuaw/cli` 的 `ALIAS()` / `dev-server` 对未安装 `@kuaw/updater` 的外部项目按可选依赖按需解析）。
   - `native/js/js.c` 仅补齐极薄二进制块读写（`readBytes` / `writeBytes`）与桌面三端自替换/重启原语（`exePath` / `replaceExe` / `relaunch` + 启动期 `cleanup_old_exe()`），并用 `#if !defined(__ANDROID__) && !(defined(__APPLE__) && TARGET_OS_IPHONE)` 严格屏蔽移动端进程拉起与自覆盖符号，保证 iOS App Store 与 Google Play 审核 100% 合规。
2. **`kuaw-update-v1` 域隔离签名前置校验（未过验签 0 字节下载）**：
   - 清单验签必须在发起二进制下载之前完成，签名原文采用定界多行域隔离记录 `kuaw-update-v1\n<appId>\n<version>\n<platform>\n<size>\n<sha256>\n`，把目标应用标识、语义版本、平台架构、精确字节上限与 SHA-256 绑定在同一枚 Ed25519 签名内，彻底阻断跨应用/跨平台重放与无限大体积打满磁盘攻击。
   - `packages/updater/src/crypto.ts` 按 RFC 8032 / ZIP-215 严格拒绝 `S >= L` 可延展签名、`y >= p` 非规范编码与阶有偏点，并用恒定时间异或比对最终流式 FIPS 180-4 SHA-256。
3. **增量包（`latest.json` 里每个平台的 `delta`）**：新文件去掉原生那一段，剩下的字节单独放一个小文件；客户端把它和本机程序的同一段接起来。
   - **拼出来就是发布的那个文件，不在用户机器上重新签名**。原先设想是只下 JS，在客户端重算 macOS 签名：那会把开发者证书的签名换成临时签名，正式应用就废了，还得把整个封包器搬进客户端。
   - **`delta` 里的字段没有签名，也不能当真**：写坏了就当没有；下载量不许超过它自己写的大小；拼完必须和签过名的 `size`、`sha256` 对上。`stage()` 是唯一的放行口，整包和增量都走它，别另开一条。
   - **原生那一段由 `packer.ts` 的 `nativeSpan()` 算**，不含文件头（里面记着载荷大小、签名位置）和 Windows 的资源段（里面有版本号）。改封包布局时要一起看，算大了只是每次都退回整包，不会装坏。
   - **`kuaw release` 带扩展的应用，也是先编空壳再封 JS**。把 JS 编进代码段的话，改一行业务代码整个程序的字节就全变了。
   - **macOS 的 `.app` 要连别的文件一起换**（`latest.json` 里的 `bundle`）：程序的签名里记着 `Info.plist` 的摘要，只换程序，`codesign --verify` 就报 `invalid Info.plist`，访达里的版本号也不变。每个文件各有一枚签名，签名记录的平台那一栏写成 `平台:位置`，所以拿别的文件来顶替会被拒收。客户端只下和手上不一样的，平时就是 `Info.plist` 一个。
4. **三端运行中二进制原子替换铁律**：
   - **macOS / Linux 严禁原地 `open(exe, O_WRONLY | O_TRUNC)` 覆写**：Linux 内核对正在映射执行的 inode 直接返回 `ETXTBSY`；macOS Apple Silicon 内核按 vnode 缓存代码签名页哈希，原地改写运行中 vnode 会当场触发 `amfid` `SIGKILL`。必须先写入同目录新建临时文件（新 inode），继承可执行权限位后再调 `rename(staged, target)` 原子切换目录项（跨挂载点 `EXDEV` 时回退同目录临时副本 + `fsync` + `rename`）。
   - **Windows 双步移位与自动回滚/清理**：Windows 锁死运行中 `.exe` 的写入与删除，但允许同卷重命名。`replaceExe` 先 `MoveFileExW(target, target.old, MOVEFILE_REPLACE_EXISTING)`，再将已校验通过的新文件移入 `target`（若第二步失败立即把 `target.old` 移回 `target` 保底），新进程下次启动在 `js_run` 入口调用 `cleanup_old_exe()` 静默删除 `<exe>.old`。
   - **`kuaw dev` 宿主保护**：`packages/runtime/src/node-host.ts` 在未显式传入 `KUAW_UPDATER_EXE` 时，`exePath()` 一律返回空串，`replaceExe` 拒绝执行，绝不把开发者机器上的 `node` 二进制覆盖掉。

## 16. M16 & M18（`v0.5.0` Beta）：五端系统原生 WebView 逃生舱与 `WvBackendOps` 多后端解耦架构

用法见 [`guide.md` 6.6](./guide.md#66-可选系统原生-webview-逃生舱--ext-webview-与-webview)，这里只记改内核扩展桥或 `native/ext/webview/` 时不能破坏的约定。

1. **默认零膨胀铁律与 `WvBackendOps` 单一职责分层（`native/ext/webview/`）**：
   - **不传 `--ext webview` 时默认应用与四端 `kuaw-stub-*` 严格 `+0 B`**：不新增任何 C 微内核下行指令（`OP_MAX`、`sizeof(KStyle) == 48 B`、`sizeof(Node) == 184 B` 均不变），所有主线程调度与节点框查询钩子在微内核内全部受 `#ifdef KUAW_WITH_EXT` 门控；JS 侧 `packages/runtime/src/webview.ts` 与 `packages/vue/src/webview.ts` 保持 `0` 模块顶层副作用且 `<WebView>` 不塞进全局 `createAppWith` 默认注册表，未引用的项目经 `esbuild` 100% 摇树消除。
   - **拒绝单文件 `#ifdef` 巨石耦合**：`native/ext/webview/` 围绕统一后端虚表 `WvBackendOps`（`name`、`is_available`、`schedule_cmd`、`sync_all`、`destroy_handles`、`eval_on_main`、`inspect_on_main`）拆分为 7 个职责正交单元：`webview_internal.h`（跨平台槽位、阻塞等待契约、`wv_unwrap_json_str` UTF-16 代理对解码与 `wv_calc_geom_main` 几何/模态遮挡推导）、`webview_apple.h`（macOS / iOS `dlopen` `WebKit.framework` + KVO `title` 监听 + 受限只读沙盒或 `KUAW_WEBVIEW_EPHEMERAL=1` 自动回退 `nonPersistentDataStore`）、`webview_win32.h`（Windows 动态加载 `WebView2Loader` / Edge WebView2 COM 虚表 + `SetWindowRgn` 裁剪）、`webview_linux.h`（Linux `dlopen` `libwebkitgtk-6.0.so.4` + `GtkFixed` + `notify::title` 信号，通过 `!defined(KUAW_MOBILE_HOST)` 与 Android/无头 Linux 编译目标严格物理隔离）、`webview_android.h`（零 `<jni.h>` 直接耦合，经 `KuawExtUiBridge.get_aux_api()` 暴露的 2 函数 `KuawAndroidWvHostApi` 对接 `KuawView.kt` 的 `android.webkit.WebView`）、`webview_headless.h`（无头/单测回环 HTTP 302、最小 DOM 与历史栈引擎）及薄路由层 `ext_webview.c`。
2. **主线程排空帧队列先于扩展回调（`dispatch_on_main` 时序约束）**：
   - JS 工作线程先通过帧环形缓冲投递 `OP_CREATE / OP_STYLE / CMD_MODAL` 并唤醒 UI 主线程，随后 `ext-webview` 在后台 C Worker 调 `ui->run_on_main` 查询 `core_box` 或模态遮挡态。五端宿主（`mac.m` 的 `mac_drain_pending`、`ios.m` 的 `ios_drain`、`win.cpp` 的 `drain`、`linux.c` 的 `drain_idle`、`android_jni.c` 的 `drain_main_tasks_android` + `KuawView.scheduleMainTasks` `Handler(Looper.getMainLooper()).post`）在执行主线程扩展回调**之前必须先排空待处理帧队列并完成布局**，否则回调读到的是上一帧旧 `core_box` 或尚未生效的 `g_modal_root`，导致刚打开的 `<Dialog>` 漏遮挡背景 WebView。
3. **动态运行时绑定零额外动态库依赖与跨语言边界防坑**：
   - 四端编译 `--ext webview` 单文件均不得在链接期硬绑第三方或可选 WebView 动态库（macOS `otool -L`、Windows PE 导入表、Linux `DT_NEEDED` 审计均为 **0 非系统基础库**）。
   - C 与 JS 间传递 `evaluateJavaScript` 异常前缀必须使用纯 ASCII 定界串 `KUAW_WV_ERR_PREFIX`（`"__KUAW_WV_ERR__:"`），严禁在 C 字符串字面量中拼接 `\x01` + 十六进制字母（C11 贪婪十六进制转义会把 `\x01E` 解析为单字节 `0x1E`）；Chromium 系后端（Windows `WebView2` 与 Android `WebView.evaluateJavascript`）返回的外层 JSON 字符串必须经 `wv_unwrap_json_str` 解包并将 `\uD800..\uDBFF\uDC00..\uDFFF` 代理对合成为合法 4 字节 UTF-8；Android Release 混淆规则必须保留 `-keepattributes JavascriptInterface,*Annotation*` 与 `@android.webkit.JavascriptInterface <methods>;`，防止 R8 剥离消息桥。
   - `WKWebView.title` 在 `didFinishNavigation:` 与 SPA 无刷新改标题时均为异步更新，`webview_apple.h` 必须对 `@"title"` 注册 KVO 并在销毁或卸载槽位时成对 `removeObserver:forKeyPath:@"title"`，否则实例销毁时触发野指针崩溃。

4. **外挂内核（Sidecar）**：CEF、Servo 都是动态插件，通过 `native/include/kuaw_webview_sidecar.h` 接进来，主仓不含它们的代码。改这块时守住四条，门禁是 `tests/m32.mjs`：
   - **只在 `g_wv_mu` 锁外调插件**。插件会在回调里调回来（发事件、交结果），持锁调过去就死锁。
   - **投到主线程的任务只带实例号，不带内核指针**。轮到它跑时插件可能已经卸载，带着指针就会跳进没了的代码。
   - **iOS、Android 拒绝登记，也选不到**。App Store 审核条款 2.5.6 只许用系统 WebKit，这条写在单元测试里。
   - **胶水代码 4 KB 封顶**，它编进每个标准基底。复杂的事放到插件里做，两个插件共用的部分在 `native/ext/webview_sidecar/`。
5. **`postMessage`、`navigate` 这几个方法必须是 `KUAW_EXT_SERIAL`**：扩展有两个工作线程，标成 `ASYNC` 时连发的消息会乱序，连着跳两个网址可能停在前一个上。

## 17. M17 & M18（`v0.5.0` Beta）：移动端独立上架壳工程与软键盘避让 / 生命周期 / 系统分享契约

用法见 [`guide.md` 6.7](./guide.md#67-移动端独立上架壳工程kuaw-eject与软键盘避让--生命周期--系统分享)，这里只记改微内核滚动避让、移动端宿主或 `packages/cli/src/eject/{sdk,ios,android}.ts` 时不能破坏的约定。

`packages/cli/src/android/` 是 `kuaw apk` 和应用自己的安卓部分，用法见 [`guide.md` 6.10](./guide.md#610-安卓应用一条命令出包加自己的清单和-kotlin-代码kuaw-apk)。改它要守两条：首次导出和 `--sync` 走同一个 `applyAndroidConfig`，重复执行结果不能变；Kotlin 插件调 C 只有 `KuawPlugins.dispatch` 一个入口，改它的名字或签名要同时改 `native/ext/kotlin/ext_kotlin.c`，不然所有插件一起失效。

1. **`KUAW_MOBILE_CAP` 桌面零膨胀隔离门控（`native/include/kuaw.h`、`native/core/{core,field}.c`）**：
   - 桌面正式构建与四端 `kuaw-stub-*` 编译 `core.c` / `field.c` 时 `KUAW_MOBILE_CAP == 0`，预处理产物与 M16 完全一致，保证桌面预编译基底逐字节 **`+0 B`**；仅在 iOS（`TARGET_OS_IPHONE` / `KUAW_IOS_STUB_HEADER`）、Android（`__ANDROID__`）、无头测试宿主与单测/Fuzz（`-DKUAW_MOBILE_HOST` / `KUAW_TEST`）下开启 `KUAW_MOBILE_CAP == 1`。
   - `EV_VIEWPORT = 12` 保持 100% 向后兼容：软键盘收起（`kb_pad <= 0.05f`）时维持原有 7 字段 CSV，仅在软键盘展开时追加第 8 字段 `kb_pad`，且从展开回收起时必重发一次 7 字段事件将 `useViewport().keyboardHeight` 归零。
   - 短表单 `<ScrollView>` 软键盘避让余量（`scroll_max_of`）：当 `kb_pad > 0.05f` 时，有效可视高度收缩为 `eff_h = min(n->h, max(32, (last_h - kb_pad - 16) - scroll_top))`，使得内容原本短于屏幕高度的表单也能上滚将最底部 `<Input>` 推至软键盘上方 `>= 12 DIP`；软键盘收起时 `sync_scrolls` 自动将超出无键盘上限的 `scroll` 夹回并派发 `EV_SCROLL`。
2. **前后台生命周期（`EV_LIFECYCLE = 21`）、系统原生分享（`CMD_SHARE = 18`）与移动端沙盒/网络/JNI 安全铁律**：
   - `core_lifecycle(LIFE_BACKGROUND)` 必须先调 `core_touch_cancel()` 打断未闭合的触屏按下或惯性手势再上报事件，防止切后台瞬间残留按下态在回前台时误触按钮；连续相同的 `active / inactive / background` 状态在微内核侧幂等去重，而 `LIFE_MEMORY_WARNING` 每次必达（因此 `AppDelegate.m` 不得重复转发 `ios.m` 已监听的 `UIApplicationDidReceiveMemoryWarningNotification`）。
   - `CMD_SHARE = 18` 载荷固定以前 3 个换行符切分单行元数据（`title\nurl\nfile1\tfile2\n`），第 4 行起原样承载多行 UTF-8 正文；iOS `UIActivityViewController` 必须始终绑定 `popoverPresentationController.sourceView = g_ios_view`（防止 iPad 真机审核触发 `NSGenericException` 崩溃拒审）；Android 端分享本地附件必须经内置零 AndroidX 依赖的只读 `dev.kuaw.KuawFileProvider`（`${applicationId}.kuaw.fileprovider`，白名单目录 + `canonicalFile` 防目录穿越 + `ClipData` + `FLAG_GRANT_READ_URI_PERMISSION`）签发 `content://` URI，严禁裸传 `Uri.fromFile` 触发 API 24+ `FileUriExposedException`。
   - **移动端 `KUAW_DATA_DIR`、流式 HTTPS 与双向 JNI Modified UTF-8**：iOS `kuaw_ios_make_root_controller`（`NSApplicationSupportDirectory` 写权限校验 + `NSTemporaryDirectory` 兜底）与 Android `KuawView.init`（`nativeSetDataDir(context.filesDir.absolutePath)`）必须在 `js_start` 前完成 `KUAW_DATA_DIR` 注入；iOS `CMD_HTTP / CMD_HTTP_STREAM / CMD_HTTP_ABORT` 必须走原生 `NSURLSessionDataDelegate`（iOS 系统无 `libcurl.4.dylib`）；Android `plat_cmd` 入队首个异步平台命令时必须调 `request_frame()` 唤醒 `KuawView`，且 C ↔ JNI 字符串边界必须对称执行 `kuaw_android_utf8_to_mutf8`（`NewStringUTF` 前将 4 字节 Emoji 转为 6 字节 CESU-8 防 `CheckJNI` 崩溃）与 `kuaw_android_mutf8_to_utf8`（`GetStringUTFChars` 后将 6 字节 CESU-8 还原为标准 4 字节 UTF-8 防 QuickJS `URIError`/乱码）。
3. **商店审核防拒审、防误覆盖与 `MobileEjectStrategy` 策略模式解耦（`packages/cli/src/{icon.ts, eject.ts, eject/*}`）**：
   - `eject/` 按平台策略拆分为 `sdk.ts`（`MobileEjectStrategy` 统一接口、本机 SDK/build-tools 探测与公共读写助手）、`ios.ts`（`iosEjectStrategy`）与 `android.ts`（`androidEjectStrategy`），由顶层 `eject.ts` 编排分发，新增或演进单端打包逻辑无需触碰其他平台代码。
   - iOS `AppIcon-1024.png` 必须由 `opaquePng()` 输出 24 位无透明通道 RGB PNG（`IHDR` `colorType = 2`），严禁写入 RGBA（防 `ITMS-90717`）；`App/PrivacyInfo.xcprivacy` 必须声明 `35F9.1` 与 `C617.1`（防 `ITMS-91053`）。
   - Android 壳工程必须同时设置 `useLegacyPackaging = false`、`android:extractNativeLibs="false"` 与 CMake `-Wl,-z,max-page-size=16384`，并对任何 `--prebuilt-android` 执行 ELF64 `p_align >= 16384` 门禁校验；包名经 `androidPackageOf()` 清洗连字符、数字开头段与 Kotlin/Java 保留字。
   - `kuaw eject` 面对非空已存在目标目录默认拒绝覆盖，仅在显式 `--sync`（只刷新微内核库、`kuaw_bundle.h` 与 `KuawView.kt`）或 `--force`（整套重建）时放行。

## 18. M21–M24（`v0.6.0`–`v0.7.0` Beta）：跨平台系统与应用原生 API、`@kuaw/ui` 动效与桌面组件库、`--ext pty` 深度对齐及独立 `Kex` 产品仓解耦

1. **M21 跨端系统服务与双边界安全白名单（`CMD_SHELL = 19`、`CMD_ALERT = 20`、`WIN_OP_CENTER/ALWAYS_ON_TOP/MIN_SIZE`）**：
   - **JS 与 C 微内核协议层双重外链白名单**：`shell.openExternal(url)` 不仅在 JS 运行时校验 `isSafeExternalUrl`，`core.c` 在 `OP_CMD(CMD_SHELL, SHELL_OPEN_URL)` 解码入口亦强制执行 `kuaw_safe_ext_url(pool + off, len)`，仅放行不含空白/引号/反引号控制字符的 `https://`、`http://` 与 `mailto:`，从协议根源阻断伪造帧触发 `javascript:` / `file:` / `data:` 注入。
   - **Linux GTK4 `GtkFixed` 最小尺寸隔离**：Linux 宿主窗口使用 `GtkFixed` 承载 `g_area` 与原生输入/WebView 叠层，因此 `WIN_OP_MIN_SIZE` 必须将 `(g_min_w, g_min_h)` 设在顶层 `g_win` 上，而 `g_area` 的 `size_request` 始终跟随当前 `(g_win_w, g_win_h)`，严禁将最小尺寸写入 `g_area` 导致画布塌缩。
   - **同卷原子写盘（`fs.writeAtomic`）**：先写入同目录带进程号与计数器的临时文件落盘关闭后再 `rename`（Windows 走 `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`），杜绝断电或崩溃产生半截 JSON 配置文件。
2. **M22 零默认膨胀基础组件库 `@kuaw/ui`（`packages/ui/`）**：
   - 全包严格声明 `"sideEffects": false`，所有 `defineComponent` 导出均标注 `/* @__PURE__ */` 且模块顶层零全局副作用；实测业务仅 `import { Badge } from '@kuaw/ui'` 时生产包体积仅增长 **`+2,307 B`**（`< 2,500 B` 门禁，其余 37+ 组件与未用图标 100% 摇树消除），`kuaw npm-pack` 1 对 1 产出带 `.d.ts` 的第 7 个标准发布包。
3. **M23 纯 C11 `--ext pty` 终端引擎、`kex` 控制面、macOS XNU 非阻塞退场契约与轻量示例/独立产品仓分层（`native/ext/pty/` + `examples/pty-mini/` + 独立仓库 [`uxiew/kex`](https://github.com/uxiew/kex)）**：
   - **默认零膨胀与零外部库**：不传 `--ext pty` 时四端 `kuaw-stub-*` 严格 **`+0 B`**；POSIX 端使用标准 `posix_openpt`（不链接 `-lutil`），Windows 端运行时从 `kernel32.dll` 动态获取 `CreatePseudoConsole`（不增加编译期 DLL 依赖）。
   - **macOS XNU 套接字/伪终端退场防死锁铁律**：在 macOS BSD/XNU 内核中，另一线程对正阻塞在 `accept()` 或阻塞态 `read()` 的描述符调用 `close(fd)` 会触发内核 `FP_INCLOSE` 等待死锁。因此 `pty_ipc_accept_loop` 与 `pty_posix_reader_entry` 一律使用 `O_NONBLOCK` + `poll(..., 30~40ms)` 轮询 `closing` 标志，且 `pty_os_close` 必须**先发 `SIGHUP`、等待 `reader_thread` 完成有界 `WNOHANG`/`SIGKILL` 子进程回收并 `pthread_join` 返回之后，最后再 `close(master_fd)`**，从根源消灭并发 fd 复用竞争与退场死锁。
   - **本地回环控制安全边界**：控制服务硬绑定 `127.0.0.1`（`INADDR_LOOPBACK`），每次启动由系统 CSPRNG 生成 256-bit 随机令牌写入 `0600` 权限 `server.json`，请求鉴权采用恒定时间异或比对 `pty_constant_time_eq`，未授权请求一律回 `401 Unauthorized`。
4. **M24 应用级原生集成、C11 VSync 循环/旋转动效与 Rex 1.0.2 / Nex 0.4.0 协议级对齐（`CMD_APP = 21`、`EV_APP_MENU = 22`、`WIN_OP_TITLEBAR/FULLSCREEN/START_DRAG`、`KANIM_ROTATE`、`KANIM_DLY_LOOP/PINGPONG`）**：
   - **应用级原生能力按需摇树零默认膨胀**：`packages/runtime/src/app.ts`（Dock/任务栏角标、注意请求、15 套程序化 SDF PNG 图标生成器、7 种 22.05kHz 16-bit PCM WAV 耳标音效合成器与顶部应用菜单栏）未使用时在业务包侧 100% 摇树剥离（`examples/inspector` JS 包 `+0 B`）。
   - **C11 VSync 零 JS 唤醒循环与中心旋转几何契约**：`KANIM_ROTATE` 绕节点中心顺时针旋转，由 `xform_rect_aabb` 计算旋转后轴对齐外包脏矩形并由 `core_anim_unmap` 执行逆旋转指针命中反算，一次 Yoga 重排都不触发；`KANIM_DLY_LOOP` 与 `KANIM_DLY_PINGPONG` 借用 `OP_ANIM` `delay` 字高 2 位驱动主线程 VSync 周期取模，系统开启“减弱动态效果”且未显式加 `KANIM_FORCE` 时自动单帧收敛终态，杜绝后台空转。
   - **PTY 状态机回包防自死锁与跨线程池 `spawn_mu` 串行契约**：libghostty-vt 自己不加锁，所以对它的所有调用都在 `p->mu` 之内；它解析时会同步触发回调（设备应答、`ESC ] 7501 ; ? ST` 握手等），回调里只把要回写的字节攒进 `p->reply`，等 `pty_on_chunk_received` 释放 `p->mu` 后再调 `pty_os_write_raw`，严禁在回调里加锁或写 PTY；同时 `PtyState.spawn_mu` 将 HTTP IPC 控制线程（`/v1/run`）与 QuickJS 扩展工作线程（`pty.spawn` / `pty.close`）的 `fork()` 与描述符回收严格互斥串行化。

## 19. 多窗口（`K_WINDOW` / `OP_WINDOW = 25` / `EV_WINDOW = 24`）

所有窗口的节点都在同一个 `g_nodes` 里，样式表也只有一张。每个窗口多出来的只有一个 `KWin`（`kuaw.h`）：尺寸、缩放、Yoga 配置、脏区、模态层、正在编辑的输入框。1 号根就是主窗口，不写 `<Window>` 的应用走的还是原来那条路。

改这块代码要记住四件事：

1. **先切窗口再干活。** 带坐标的函数（`core_layout`、`core_hit`、`core_paint`……）和 `g_field`、`g_surface` 说的都是“当前窗口” `g_kw`。平台收到某个窗口的事件要先 `core_win_use(编号)`。忘了切不会报错，表现是点击落到别的窗口里。临时切用 `IN_WIN(编号)`，出作用域自动切回来；每个窗口都要做一遍用 `EACH_WIN(i)`。平台自己的窗口状态挂在 `KWin.plat` 上，`g_win`、`g_scale` 这些名字都是指向它的宏，**别的线程不能用**，那边“当前窗口”随时在变。
2. **`K_WINDOW` 节点自己就是一棵树的顶**，父节点编号始终是 0，不在 1 号根的子节点里。所以从根往下走的排版、绘制、点中、读屏、Tab 切换天然看不到别的窗口，不用到处加判断。
3. **一帧收完才动系统窗口**（`wins_flush`）。开关窗口时系统会当场发回一堆消息，收到一半就开，消息处理会撞上还没建好的节点。
4. **搬家不重建，但要换两样东西**（`rehome`）：Yoga 配置换成新窗口的，因为缩放不同，对齐物理像素的格子就不同；平台缓存用 `plat_destroy` 清掉，下次画的时候重建。`<Terminal>` 的内容和子进程不碰。WebView 由扩展把系统视图挪到新窗口，必须赶在旧窗口销毁之前，不然 Windows 和 GTK 会把它跟着旧窗口一起销毁。没挂在任何窗口上的节点一律用主窗口的 Yoga 配置，否则窗口一关就是野指针。

各平台的不同之处：

- **Windows**：画布（`ID2D1DCRenderTarget`）整个程序共用，画之前绑到各窗口自己的内存位图；每个窗口一张的话，搬过去的图片会报 `D2DERR_WRONG_RESOURCE_DOMAIN`。`SetFocus` 会把整个窗口激活到前台，所以后台窗口里的输入框要等窗口被激活再给焦点，不然用户打着字会被抢走。
- **Linux**：GTK 的样式表整个程序共用，每个窗口的输入框有自己的类名（`kuaw-ed`、`kuaw-ed1`……），不然会互相改字号和颜色。帧时钟挂在某个窗口的画布上，那个窗口关了要在别的窗口上重开。
- **macOS**：系统设置里选了“总是以标签页打开”时，新窗口会被并进主窗口，两个的大小都会变，所以关掉了自动合并。

测试：`tests/m25.mjs`（同一套步骤在无头、无头 ASan、macOS 真窗口上各跑一遍）、`tests/linux-desktop.mjs`（真 GTK4，X11 和 Wayland）、Windows 的 `--self-test`。

## 20. WebSocket（`CMD_WS = 22` / `EV_WS = 25`）

发布后的 JS 引擎里没有 `WebSocket`，由 `packages/runtime/src/prelude/websocket.ts` 补一个标准的类；开发时直接用 Node 自带的。JS 只管状态和事件，连接都在 C 的后台线程里，每条连接一个线程。

| 平台 | 谁来连 | 谁来拆帧 |
| --- | --- | --- |
| macOS、iOS | 系统的 `NSURLSessionWebSocketTask` | 系统 |
| Windows | 系统的 WinHTTP | 系统 |
| Linux、无头宿主 | 普通套接字；加密的走系统 libcurl，只借它连上和加解密 | `core/ws.c` |
| Android | 同上；加密的由 Java 的 `SSLSocket` 连，再用一对本地套接字和 C 互相转发 | `core/ws.c` |

改的时候注意：

- **别用 libcurl 自带的 `curl_ws_*`**。Ubuntu 22.04 没有，24.04 的 8.5 里还是实验功能，编译时没打开的话符号在、调用却报错。现在这条路所有版本都能用。
- **libcurl 必须限定 HTTP/1.1**。不限的话加密握手时会和服务端谈成 HTTP/2，后面的升级请求对方看不懂。
- **系统自带的实现有默认超时**（WinHTTP 收数据 30 秒，苹果的请求 60 秒），两边都要显式关掉，不然长时间没消息的连接可能被断开。
- **Windows 上谁打开的句柄谁关，别的线程要取消只能响 `stop`**（`net.h` 的 `NetWin`，`fetch` 也用它）。微软规定句柄正被别的线程用着时不许关：编号会马上转手给别的连接，再拿旧编号去读，读到的就可能是别人的内容。所以 WinHTTP 一律用异步方式，关完还要等 `HANDLE_CLOSING` 才能释放内存。
- **Windows 上每个会话只用自己的连接**（`net_win_open`，`fetch` 也用它）。WinHTTP 默认所有会话共用一池旧连接：服务端拒绝了一条、正要关，这条可能马上被分给下一个请求，对方没看到，我们收到 12152。偶尔才坏一次，重跑就好，很难查。代价是 `fetch` 每次都重新握手，和 Linux 一样。
- **Windows 关闭有顺序**：先 `WinHttpWebSocketShutdown`，等对方回应再关句柄。对方 5 秒不应才直接关。
- **macOS 发布包的 `Info.plist` 要放开 `NSAppTransportSecurity`**，否则打成 `.app` 后系统会拦下连域名的 `ws://`。开发时不拦，只有用户那边才坏。

测试：`tests/m26.mjs`（无头、无头 ASan、macOS 系统实现），`tests/linux-desktop.mjs`（真 libcurl），`tests/windows-desktop.mjs`（WinHTTP，含空闲 65 秒）；`fuzz.c` 会把乱字节切碎了喂给拆帧的部分。

## 21. 启动（`EV_LAUNCH = 26` / `APP_OP_AUTO = 5`）

`package.json` 里的 `appId`、`singleInstance`、`protocols` 编进程序（`kuaw build` 写进配置头文件，`kuaw pack` 跟在 JS 后面，长度记在 `KuawPackFooter.meta_len`），`main` 一进来就判断，不等 JS。

| | 谁是第一个 | 怎么转交 |
| --- | --- | --- |
| macOS、Linux | 用户私有目录里的文件锁 `flock`，进程没了自动放开，崩溃也不会锁死 | 同目录的 Unix 套接字，收到会回一个字节 |
| Windows | 命名互斥体，归第一个进程所有 | 只收消息的隐藏窗口 + `WM_COPYDATA` |

改的时候注意：

- **我们自己的参数到 `--` 为止**，登记链接时一律写成 `程序 -- "%1"`。程序认得 `--child <程序>`（开发用），少了 `--`，网页里一个带引号的链接就能让它启动任意程序。
- **锁和套接字要带 `CLOEXEC`**，不然终端里开的程序会继承锁，应用退了也再打不开。
- **自己重启自己时，要先放锁再拉新进程**（`launch_release`）。新进程起来时旧的往往还没退完，不放的话它会把参数交回去、自己退掉，结果两个都没了。`js.c` 通过 `g_before_relaunch` 间接调，直接调会把窗口代码链进无头宿主。
- **先说自己是怎么启动的，再收别人转交的**：套接字一开始就能连、能排队，等业务起来（`launch_ready`）才开始收，所以 `first: true` 的那条一定在最前面。
- **macOS 的几个系统事件要在 `NSApplicationWillFinishLaunching` 里接**。更早会被 `NSApp` 自己的盖掉，更晚赶不上带着应用启动的那个链接。
- **Windows 转交前要让出前台权**（`AllowSetForegroundWindow`），Linux 要带上 `XDG_ACTIVATION_TOKEN`，不然窗口到不了前面，只在任务栏上闪。

测试：`tests/m27.mjs`（macOS），`linux-desktop`（装真的 `.deb`、用 `gio open` 点链接），`windows-desktop`（真写注册表，含带引号的恶意链接）。

## 22. M1–M32（`v0.8.0` Beta）量化验收门禁

所有门禁由 `pnpm test`（`kuaw test`）统一把关：本机全量 **48 步**（含 `m29`～`m32` 双档底座、多语言动态插件、WAMR 2.4.6、重场景扩展包与外挂浏览器内核回归）。

推到 GitHub 后三个平台同时跑，互不等待（`.github/workflows/ci.yml`）：

- **macOS**：上面 48 步里的 35 步，并构建审计 10 个五端双档预编译空壳（5 个 Slim + 5 个 Standard）。没跑的是要安静机器才量得准的（滚动、热更新、断点）和要 Docker 的。
- **Windows**：`tests/windows-desktop.mjs`，在真 Windows 上现编示例应用，开真窗口跑 `--self-test`。失败时去运行页面下载 `windows-selftest`，里面有报告和截图。
- **Linux**：`tests/linux-desktop.mjs`，就是下面第 13 项。

想在合并前先看结果，推一个 `ci/` 开头的分支。打 `v*` 标签时三个平台都过才会发布。

1. **微内核、原生 C 扩展 ABI（`kuaw_ext_v1`）、M21–M24 系统与应用原生服务、C11 VSync 旋转与循环/往返动效、`ext-pty` VT100/双宽/主备屏/OSC 7501 rev 0.4/OSC 52/OSC 7577 状态机、OS 原生位图、模态焦点陷阱、实时流式 HTTP、触屏物理、软键盘避让/生命周期/系统分享、4K 脏矩形归并与静态选区/文件拖放全覆盖**：`unit` 微内核单测 **236/236 全过**；Linux GTK4、iOS UIKit 与 Android 单缓冲 JNI 三大宿主全部在 `ASan + UBSan`（`-Wall -Wextra -Werror`）下实跑通过。
2. **开发体验（DX）、严格 JSX/SFC 类型校验、M6–M8 & M21–M24 全栈联调及定制扩展基底秒级封包**：`vue-tsc` 严格类型反查 **74/74** 全过；`m21`（跨平台系统 API + `@kuaw/ui` `<Badge>` `+2,307 B < 2,500 B` 摇树与全组件无头交互）**4/4** 全过；`m22`（`--ext pty` + `kex`/`rex` CLI 实时协作 + 轻量示例 `examples/hello` `< 1.20 MB` 与 `examples/pty-mini` `< 1.35 MB` 单文件审计）**7/7** 全过；`m24`（15 套动态图标 + 7 种 PCM 耳标音 + `hiddenInset` 顶栏/全屏/菜单事件 + OSC 7501 `?` 握手/OSC 52/OSC 7577 + 三级 `Session -> Window -> Block` 拓扑重启恢复）**4/4** 全过；`init` **8/8**、`kuaw-headless` **26/26**（`ASan` **24/24**）、`m8` **12/12**（四端 `kuaw-stub-*` 里没混进扩展，基线数字写在 `tests/m8.mjs`）、`pack` **16/16**、`hygiene` **9/9** 全过。
3. **五端体积、真实 Linux `aarch64` 内核运行、移动端无 JIT 120Hz 满帧与内存安全验证**：各平台体积见 [README](../README.md#实测数据与平台现状)，每次编译都会查上限（macOS、Linux 1.2 MB，Windows 1.5 MB，不带扩展）和有没有非系统动态库；`m5` **18/18**、40 万帧 `ASan + UBSan` Fuzz **0 崩溃、0 越界、0 泄漏**；`~/.cache/zig` 增长 `0` 字节。
4. **静态下沉、npm 包与发布包（`m9`，57 项）**：同一界面下沉开、关两种产物跑同一套操作，每步逐节点比整棵树，`ASan + UBSan` 下重跑一遍；`v-if` 装拆 50 轮节点和编号零泄漏；7 个 npm 包解到仓库外、在没有编译器的 `PATH` 里封包、开发、类型检查；五个平台的发布包逐个拆开核对，macOS 的真的启动，Windows 的模拟签名后确认载荷还在。
5. **动画与毛玻璃（`m10`，70 项）**：无头宿主用虚拟时钟逐毫秒推进，进场、退场、中途反向、折叠面板、弹窗焦点、业务线程卡死、减弱动态效果逐项核对，`ASan + UBSan` 下重跑一遍；三种过渡同时连点 200 次，节点一个不漏、最大编号不涨；macOS 真窗口上确认帧时钟播完就停。
6. **富文本与等宽（`m11`，46 项）**：20 个嵌套 `<Span>` 只多 1 个原生节点；中英 Emoji 混排的字节区间逐字节核对；换主题、分段增删 400 次、1200 种样式同时在用时编号不涨也不串色，`ASan + UBSan` 下重跑一遍；macOS 真窗口上数像素，确认折行的两行都有底色、截断行的底色停在省略号前、等宽输入框点进去字不跳。
7. **细粒度脏矩形裁剪与黄金像素回归（`m12`，27 项）**：4K（`3840×2160`）视口无头与 `ASan + UBSan` 双宿主核验单角标（`0.0170%`）、左上+右下对角双更（`0.0340%`）与 5 处并发归并（`0.2926%`，累计节省 `99.78%`）；macOS 真窗口开启 `pixdiff on` 走完 16 个交互阶段持久增量帧缓冲与全新整窗重绘 **0 像素差异**，并核对 4 块黄金区域特征及 2px 偏移负向防漏检；iOS `3x` Retina 7 阶段、Linux GTK4 HiDPI Cairo 与 Windows `win_m12_selftest` 同步覆盖。
8. **静态文本选区复制、外部文件拖放与高刷垂直同步（`m13`，23 项）**：无头与 `ASan + UBSan` 核验 `<View selectable>` 向下继承、`CUR_IBEAM` 与按钮点击光标分流、ASCII/CJK 双击选词、三击全选、`Shift+Click`、`Mod+C` / `getSelectedText()`、`<Dialog>` 模态框文件拖放防穿透及 `examples/inspector` 详情选区优先复制与 `.json` 拖入导入；macOS 真窗口 `pixdiff on` 核验跨行 `<RichText selectable>` 选区与取消选区持久帧缓冲 **0 像素误差**。
9. **ProxyDesk 主力代理工作台实战吃狗粮与长尾缺陷清零（`m14`，23 项）**：不新增任何 C 微内核指令，通过外部 `kuaw npm-pack` 安装包驱动完整 **ProxyDesk** 应用（本地 HTTP NDJSON 实时流、`.har` 文件拖放、`ext-sqlite` WAL + `ext-keychain` 凭据库、2 万行 `<VirtualTable>`、`<RichText>` 160 KB 单行无空格载荷着色、`<Dialog>` 嵌套 `<Select>` 规则编辑器、`useTray` + `useGlobalHotkey` + `useWindowPersist`），在无头、`ASan + UBSan` 与 macOS 真窗口 `pixdiff on` 下验证 10 项真实长尾边界修复 **0 回归、0 像素残影**。
10. **单文件安全自更新与原子自替换（`m15`，23 项）**：FIPS 180-4 流式增量 SHA-256 与 RFC 8032 / Node `node:crypto` Ed25519 标准向量双向互验、`S >= L` 可延展签名拒收、SemVer 2.0.0 防降级、`kuaw update-keygen` / `kuaw update-sign` 多端（Mach-O / Universal / PE64 / ELF64）自动识别签名；签名伪造、`appId` 不符、降级时二进制下载地址 **0 请求**，载荷单字节篡改或超长溢出时目标程序逐字节不变且 `.tmp` 零残留；无头、`ASan + UBSan`、真实 `kuaw pack` macOS GUI 单文件（`v1.0.0 → v1.1.0` 原地替换 + 平滑重启拉起新窗口 + `/usr/bin/codesign --verify --strict` 通过 + `.old` 自动清理）及仓外独立 npm 包 `vue-tsc` / `kuaw pack` 端到端全绿。
11. **可选系统原生 WebView 逃生舱（`m16`，10 项）**：默认应用（`examples/inspector`）100% 摇树剥离 WebView 代码且未传 `--ext webview` 时同步/异步均给出明确指引；无头、`ASan + UBSan` 与 `--child node` 双管道核验本地 OAuth 2.0 `302` 重定向回调、富 HTML 切换与历史栈前进/后退、`evaluateJavaScript` 值与异常传播、双向 `postMessage`、`<Split>` / `<ScrollView>` 裁剪、`<Dialog>` 模态遮挡背景隐藏（放行弹窗内 WebView）与卸载 `0` 实例残留；真实 macOS AppKit + 系统 `WKWebView` 单文件窗口走通本地 OAuth 授权跳转、KVO `@title-change`（含 SPA `document.title` 动态更新）、`initScript`、自定义 UA、`NSView.frame/isHidden` 实时同步；`kuaw pack` 护栏拦截与四目标（macOS arm64 `1.17 MB` / Windows x64 `1.35 MB` / Linux x64 `1.19 MB` / Linux arm64 `1.13 MB`）交叉编译二进制审计 **0 非系统动态库、0 本机路径泄漏**。
12. **移动端独立上架壳工程、真实 Xcode 双端 Mach-O 链接与 Android `aapt2`/`d8`/`16 KB` 签名 `.apk` 全链路验证（`m17`，24 项）**：`archive.ts` `zip()` 原生支持未压缩 `STORE` 与 AOSP `0xD935` `16384` 字节 Local File Header 对齐（`release.ts` `.aar` 内 `jni/arm64-v8a/libkuaw.so` 默认未压缩 `16 KB` 对齐）；`kuaw eject ios` 产出真实 `ios-arm64` + `ios-arm64-simulator` 双切片 `KuawCore.xcframework`（`sqlite+keychain+webview`），通过 `xcodebuild -list` 并由真实 Xcode `iphoneos` 与 `iphonesimulator` SDK `clang -Wall -Wextra -Werror` 完整链接出 iOS 真机与模拟器 Mach-O 可执行文件；`kuaw eject android` 自动探测本机 SDK 写入 gitignore 的 `local.properties`，由真实 CMake + Zig 编出 `16 KB` 对齐 `libkuaw.so`，并经 `aapt2 compile/link` + `javac -Werror` + `d8`（`classes.dex`）+ `16 KB` `STORE` 打包 + `zipalign -c` + `apksigner sign/verify` 产出完整 V2/V3 签名 `.apk`（`soEntry.dataOffset % 16384 === 0`）。
13. **Linux 桌面实测（`linux-desktop`，80 项）**：在 Docker 里起真的 GTK4 桌面，X11 和 Wayland 各跑一遍，用模拟的鼠标键盘和 fcitx5 拼音去操作，再拿截图和应用自己报的状态核对；`gtk4_abi.h` 里手抄的常量和函数签名也拿真头文件逐个比对。`m5` 用的是假 GTK，传错参数也是绿的，改了 `linux.c` 要看这一项。第一次先准备环境（下载约 5 分钟，占 1.3 GB）：`node tests/linux-desktop.mjs --setup`；没装 Docker 或没准备就跳过，跳过时会写明原因；在 CI 上跳过算失败。
