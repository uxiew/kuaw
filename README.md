# kuaw

轻量级全平台（桌面 + 移动）原生 UI 框架。底层采用纯 **C11 / C++20 微内核 + `facebook/yoga` 布局引擎 + 无 JIT `quickjs-ng` + 各平台系统自带的 2D 绘图与文字引擎（macOS AppKit / CoreText / ImageIO、Windows Win32 / Direct2D / DirectWrite / WIC、Linux Wayland / GTK4 / PangoCairo / GdkPixbuf、iOS UIKit / CoreText / ImageIO、Android Kotlin / StaticLayout / BitmapFactory 单缓冲 JNI）**，上层完整接入官方 **Vue 3（`@vue/runtime-core`）与零 Babel `.tsx`**。桌面三端打包产物均为**零外部依赖的 `~1 MB` 级单文件可执行程序**，内置跨平台流式 `fetch` 与系统原生桌面/移动服务，同一套 `.vue` / `.tsx` 代码在移动端无 JIT 模式下冷启动 `< 40 ms`、通过 `useViewport()` 自动适配窄屏竖向分栏零横向溢出、2 万行列表 120Hz 触屏惯性满帧滚动 **0 白屏**。

## 三步写出第一个应用

要 Node.js `>= 24`，不需要 C 编译器，也不用克隆这个仓库：

```bash
npm create kuaw@latest my-app -- --title "我的应用"
cd my-app && npm install
npm run dev        # 开窗口，改代码立刻生效
```

`npm run pack` 打成一个约 1 MB 的单文件程序，`npm run release` 出带图标和版本信息的正式安装包（`.dmg` / `.exe` / `.deb`……）。

## 它算原生应用吗？

算原生程序：打出来是一个可执行文件，里面没有浏览器；你写的 JS 由内置的 QuickJS 解释执行，其余都是编译好的 C。但**按钮、文字这些不是系统控件，是 kuaw 自己画的**，画的时候用系统自带的绘图和文字引擎，所以不用往安装包里塞图形库。

| 界面上的东西 | 谁负责 |
| --- | --- |
| 窗口、文件框、确认框、右键菜单 | 系统的 |
| 输入框 | 系统的。整个窗口共用一个，点到哪个框就挪到哪，所以输入法、光标、撤销都和别的应用一样 |
| 文字、按钮、图片、图标、表格、滚动条 | 自己画。好处是样式完全由你定，各端基本一样（字体跟着系统走）；代价是系统控件换新样子时不会跟着变 |
| 读屏 | 自己画的东西会另外报给系统，读屏软件能读到。Linux 要 GTK 4.14 以上（Ubuntu 24.04 起） |

**Vue 管“界面该长什么样”，C 管“怎么排、怎么画、怎么动”。** 你写的组件、`ref`、`v-if` 由官方 Vue 3 运行，它算出哪里变了，打包成一批指令交给 C。排版、绘制、滚动、动画都在 C 里，和 Vue 不在一个线程，所以业务代码卡住时照样能滚动。

想看各平台具体怎么画，见[一帧画面是怎么来的](./docs/architecture.md#一帧画面是怎么来的)；和 NSH、NSGo、MyGo、GPUI、CPUI 的区别，见[谁来画界面](./docs/roadmap.md#51-谁来画界面kuaw-和同类框架的区别)。

## 版本定位与五端真实成熟度矩阵（v0.7.0 Beta）

`kuaw` 当前处于 **`v0.7.0`（Pre-1.0 Beta）** 阶段（注：早期内部迭代曾使用 `v2.0`～`v2.2.0` 里程碑标签，为真实反映跨端物理设备实测进度、杜绝版本号虚高，在正式发布至 npm 前统一回归 **`0.x` 语义化版本治理**；远端历史 Git 标签仅作里程碑归档保留）。目前五端核心原语、完整跨平台桌面与应用级原生 API（`fs.*` / `os.*` / `createStorage` / 双层协议白名单 `shell.*` / `alertDialog` / `confirmDialog` / `notify` / 沉浸式 `hiddenInset` 与无边框标题栏 / 原生全屏与窗口拖拽 / Dock 角标与注意弹跳 / 15 套程序化动态应用图标 / 7 种 PCM 耳标音效 / 原生顶部应用菜单栏）、C11 VSync 零 JS 唤醒循环/往返与旋转动效引擎、零默认膨胀基础组件库 **`@kuaw/ui`**（38+ 无障碍键盘可导航组件，含 `<WindowTitlebar>` 与 `<KeySequenceHud>`）以及 `--ext sqlite / keychain / webview / pty` 原生扩展的代码都已写好，但**物理真机只跑过 macOS 和 Windows 11**，Linux 的托盘、全局热键和读屏还没接上，各端情况见下表；框架仓 `examples/` 保持轻量教学示例（`examples/hello`、`examples/pty-mini` 与万行压测基准 `examples/inspector`），基于 `kuaw` 构建的完整原生终端与多智能体协作工作台已解耦为独立产品仓库 [**Kex**](https://github.com/uxiew/kex)（对标 Rex 1.0.2 & Nex 0.4.0，三级 `Session -> Window -> Block` 拓扑持久化恢复 + OSC 7501 rev 0.4 / OSC 52 / OSC 7577 / OSC 133 + `rex` / `kex` CLI 控制面，macOS 单文件仅 `1.39 MB`）；在完成物理真机终验与商业证书公证前，版本号严格保持 `0.x`：

| 平台目标 | 当前成熟度等级 | 已完成的真实工具链与宿主实证 | 晋升 `v1.0.0` 前待补齐的物理真机项 |
| --- | --- | --- | --- |
| **macOS (`arm64` / Universal)** | **真机真窗口已实测** | 本机 AppleClang 编译、AppKit 真窗口、`WKWebView` OAuth、`pixdiff` 零像素误差、`.app`/`.dmg` 启动与原地热自更新全绿 | Developer ID 商业证书签名与 Apple 公证（`notarytool`）异机双击实测 |
| **Windows 11 (`x64`)** | **真机真窗口已实测** | `zig c++` 交叉编译 PE64，**Windows 11 25H2（Build 26200，150% DPI）真机**通过 Direct2D/DirectWrite、Mica/Acrylic 云母材质、RichEdit 中文输入法与 `--self-test` 全绿；双屏 150% / 100% 之间来回搬终端和 `WebView2` 不重载、不糊 | 商业 Authenticode 证书 `signtool` 签名 |
| **Linux (`x64` / `arm64`)** | **Docker 里的真 GTK4 桌面已实测（待物理机）** | Docker 里起真 GTK4 桌面，X11 和 Wayland 都用模拟键鼠和 fcitx5 拼音操作过；`zig cc` 零 sysroot 产出 `glibc 2.28` 单文件 ELF64，在真实 Linux `aarch64` 内核（`glibc 2.36`）实跑 `/proc/self/exe` 2 万行首帧 `~40 ms`、SQLite 3.55.0 FTS5 + WebView 原生扩展与无 GTK4 优雅降级，`.deb` 通过真实 `dpkg-deb --info/--contents` 校验 | Ubuntu 24.04+ Wayland 物理桌面安装 `.deb`、Fcitx5/IBus 中文输入与 `WebKitGTK 6.0` 真窗口实测 |
| **iOS (`arm64`)** | **真 Xcode `iphoneos` + `iphonesimulator` 全链路 Mach-O 已编（待真机）** | `kuaw eject ios` 通过 `plutil -lint` 与 `xcodebuild -list`，双切片 `KuawCore.xcframework`（`sqlite+keychain+webview`）经真实 Xcode `iphoneos` 与 `iphonesimulator` SDK `clang -Wall -Wextra -Werror` 完整链接出 iOS 真机与模拟器 Mach-O 可执行程序 | Apple 开发者证书签名、物理 iPhone/iPad 真机触控/软键盘/分享与 TestFlight 实测 |
| **Android (`arm64-v8a`)** | **真 `aapt2` + `d8` + `16 KB` `STORE` + `apksigner` V2/V3 `.apk` 已编（待真机）** | `kuaw eject android` 自动探测本机 SDK 生成 `local.properties`，`CMakeLists.txt` 编出 `16 KB` 页对齐 `libkuaw.so`，经真实 `aapt2` + `javac -Werror` + `d8`（`classes.dex`）+ AOSP `0xD935` `16 KB` 未压缩对齐（`.aar`/`.apk`）+ `zipalign -c` + `apksigner verify` 产出 V2/V3 签名 `.apk` | Android 14～17（含 16KB 页设备）物理真机安装 APK 实测触控、输入法、分享与 WebView OAuth |

## 多端基准实测指标（v0.7.0 / M21–M24）

所有数据均基于同一套 **20,000+ 行 50 条/秒实时抓包流 + 详情面板静态文字零控件划词复制（`<ScrollView selectable>`）+ 外部抓包文件直接拖入窗口导入（`useFileDrop`）+ 系统状态栏托盘菜单常驻与关闭隐藏拦截（`useTray`）+ 全局热键后台唤醒（`useGlobalHotkey`）+ 跨重启窗口几何与 `<Split>` 分栏比例零闪烁自动恢复（`useWindowPersist` / `persist-key`）+ `<Dialog>` 微内核模态焦点陷阱 + `<Tooltip>` 悬停提示 + OS 原生 `<Image>` 固有纵横比位图 + 顶层浮动 `<Select>` 筛选 + `<VirtualTable>` 首尾冻结列/三态排序/零泄漏拖拽列宽/多行框选 CSV&TSV 导出 + `@kuaw/charts` 实时耗时 `<Sparkline>` + 原生菜单/文件批量导入导出 + 跨平台统一无障碍树 + `.vue` / `.tsx` 混写界面** 示例应用 `examples/inspector` 实测（其中移动端性能数据基于 `390×844 @ 3x` 无 JIT QuickJS-NG 无头宿主与 CoreGraphics/JNI `ASan` 宿主实测）：

| 指标 | macOS arm64 | Windows 11 x64 | Linux x64 / arm64 | iOS / Android 移动端（无 JIT） |
| --- | --- | --- | --- | --- |
| **默认单文件发布体积（`inspector`）** | **`1.11 MB`** (`1,165,136 B`) | **`1.28 MB`** (`1,343,488 B`) | x64 **`1.16 MB`** (`1,217,984 B`) / arm64 **`1.11 MB`** (`1,159,424 B`) | 双切片 `.xcframework` / `16 KB` 对齐 `.aar` & `.apk` |
| **独立实战项目 [`Kex`](https://github.com/uxiew/kex)（`--ext pty,keychain` + `@kuaw/ui`）** | **`2.11 MB`** (`2,209,424 B`) | **`2.82 MB`** (`2,956,288 B`) | x64 **`2.76 MB`** (`2,894,808 B`) | 0 非系统动态库、0 本机路径泄漏 |
| **系统库依赖** | 仅系统 AppKit / CoreText / ImageIO（Carbon 按需 `dlopen`） | 仅 Win10+ 系统自带 DLL（`Shell_NotifyIconW` / WIC COM） | 仅 `glibc 2.28`（GTK4 / GdkPixbuf 运行时 `dlopen`） | 仅系统 UIKit / ImageIO / Android NDK `liblog` |
| **零 C 编译器秒级封包（`kuaw pack`）** | **`0.27～0.35 秒`**（纯 JS SHA-256 重签） | **`0.27～0.42 秒`**（PE Overlay） | **`0.27～0.61 秒`**（ELF64 Overlay） | Xcode / Android Gradle 原生集成 |
| **冷启动至 2 万行首帧绘完** | **`134 ms`**（无头 **`12.9 ms`**） | **`79.7 ms`**（净开销 `32.3 ms`） | 同架构双线程微内核直出 | **`33.5 ms`**（390×844 @ 3x，门禁 `< 200 ms`） |
| **2 万+ 行滚动 / 120Hz 触屏惯性** | 平均 **`0.60 ms`/步**，**0 白屏** | C 主线程槽位直绑，**0 白屏** | C 主线程槽位直绑，**0 白屏** | 120Hz 惯性平均 **`0.005 ms`/帧**，**0 白屏** |
| **状态保持热更新（HMR）与断点** | `.vue` 中位 **`~21 ms`** / `.tsx` **`~13 ms`** | `--child` 双管道同构 | `--child` 双管道同构 | JS 断点期间 C 主线程滚动/分栏照常 120Hz 跟手 |
| **读屏无障碍、响应式视口与原生网络** | `NSAccessibility` / `NSURLSession` | `WM_GETOBJECT`→UIA / `WinHTTP` | Wayland `preedit` / Portal / `libcurl`+POSIX | VoiceOver / TalkBack / 灵动岛避让与竖屏分栏自适应 |

## 核心架构与内置能力

- **`.vue` SFC 与 `.tsx` 同树一等公民 + 一键脚手架（`kuaw init`）**：同一个 `createApp()` 实例内无缝混写 `<script setup lang="ts">` 单文件组件与强类型 `.tsx` 函数组件，完整支持 `v-model`、`KeepAlive`、`Suspense`、插槽、`Pinia`、`VueUse` 与 `vue-tsc`（含 `.tsx` JSX 组件属性）严格类型校验；`kuaw init <目录>` 一键生成开箱即用的纯 ESM 跨端项目与 VS Code `9229` 源码断点配置。
- **多窗口（`<Window>`）**：写个 `<Window v-if="show">` 就在桌面上多开一个窗口，数据、样式、主题和主窗口直接共用，不用传消息。面板可以在窗口之间搬，里面的输入框、滚动位置、网页和正在跑的终端都不会重来（[用法](./docs/guide.md#52-多窗口window)）。
- **标准 `WebSocket`**：和浏览器用法一样，还能带自己的请求头，连接在后台线程，业务卡住也不丢消息；不带第三方网络库，加密用系统自带的（[用法](./docs/guide.md#61-嵌入式-web-标准全局对象开发态与单文件发布态-100-同构)）。
- **单实例、自定义链接（`kex://…`）、开机自启**：在 `package.json` 里开，应用被打开、被再次打开、被链接打开都从一个 `onLaunch` 拿到参数（[用法](./docs/guide.md#69-启动单实例自定义链接开机自启)）。
- **静态子树自动下沉**：编译时把模板里结构和样式写死的一片收成蓝图，挂载时一条指令建好整片。100 张卡片（707 个原生节点）首帧指令 `1927` → `128` 条，挂载耗时 `6.5` → `1.8 ms`，不用改代码，界面逐节点不变（[哪些写法会下沉](./docs/guide.md#21-静态子树自动下沉不用改代码)）。
- **进出场动画（`<Transition>`）、零 JS 唤醒 VSync 循环/旋转动效与窗口毛玻璃（`setWindowBackdrop`）**：弹窗、下拉、提示默认带过渡；`animateNode` / `useAnimate` 原生支持中心点旋转 `rotate`、无限循环 `loop`、首尾往返呼吸 `alternate` 与全局动效档位 `setMotionProfile('snappy' | 'natural' | 'off')`。动画由 C11 窗口主线程按垂直同步逐帧推进，业务代码卡住或停在断点上照样顺滑，系统开启“减弱动态效果”时自动跳至终态（[用法](./docs/guide.md#33-进出场动画与一次性动画)）。
- **富文本、搜索高亮和代码着色（`<RichText>` / `<Span>`）**：一段文字里混排颜色、底色、粗体、等宽，中英文和 Emoji 混着也不会切坏。`highlightMatches` 标出搜索命中，`highlightCode` 给 JSON、HTTP 报文、日志上色；`font-mono` 等宽字体在文字和输入框里都能用（[用法](./docs/guide.md#34-富文本搜索高亮与代码着色)）。
- **细粒度脏矩形局部重绘（`KDamage`）与零像素残影回归**：微内核将每帧样式、文本、动画、浮层与滚动变更收敛为至多 4 个互不重叠的物理整像素脏矩形；4K（`3840×2160`）视口单处徽章刷新重绘面积仅 **`0.017%`**、左上+右下对角双更 **`0.034%`**（拒绝对角大外包框膨胀），持久帧缓冲增量绘制与整窗全量绘制逐像素对比 **0 差异**。
- **桌面主力生产力交互三件套（M13）**：静态文本零控件开销鼠标划词选中与复制（`<Text selectable>` / `<RichText selectable>` / `<View selectable>` / `getSelectedText()`，`+0 B` `Node` 膨胀，完整支持双击智能选词、三击全选、`Shift+Click`、`Mod+C` / `Mod+A` / `Escape` 与跨 `<Span>` 半透明选区渲染）、操作系统外部文件拖入窗口（`<View @file-drop @file-drag-over @file-drag-leave>` 与 `useFileDrop()`，含 Windows `ChangeWindowMessageFilterEx` 提权拖放兼容与模态防穿透）以及 Windows 120Hz+ `DwmFlush` 按需垂直同步帧时钟（静止 0% CPU、0 唤醒）。
- **轻量单文件安全自更新（`@kuaw/updater` + `kuaw update-keygen` / `kuaw update-sign`，M15）**：`0` 新增 C 微内核指令，无需引入 Electron Squirrel / Sparkle 等重型更新器，同时支持零编译器 `kuaw pack` 与 `kuaw build --ext` 单文件应用；远端仅需静态托管 `latest.json` 与单文件二进制，客户端先通过内置 RFC 8032 / ZIP-215 Ed25519（`kuaw-update-v1` 域隔离签名锁死 `appId / version / platform / size / sha256`）与 SemVer 2.0.0 防降级校验清单（验签失败时 **0 字节**拉取二进制），再流式增量计算 FIPS 180-4 SHA-256 写入同卷临时文件，校验无误后执行跨平台原子自替换（macOS / Linux 同卷新 inode `rename` 规避 `ETXTBSY` 与 Apple Silicon `amfid` 页哈希 `SIGKILL`，Windows `MoveFileExW` `.old` 移位加失败回滚与重启自动清理）并平滑拉起新版本（[用法](./docs/guide.md#65-单文件安全自更新kuawupdater-与-kuaw-update-sign)）。
- **五端全齐平按需系统原生 WebView 逃生舱（`--ext webview` + `<WebView>`，M16 & M18）**：`0` 新增 C 微内核指令，默认应用与四端预编译 `kuaw-stub-*` 严格保持 **`+0 B`**（未引用时 JS 运行时与组件 100% 摇树剥离）；仅当业务确需内嵌第三方 OAuth 2.0 网页授权、扫码鉴权或富 HTML 报表预览时，通过 `--ext webview` 按需接入 `WvBackendOps` 统一后端虚表，运行时对接五端系统内置 WebView：**`WKWebView`**（macOS / iOS `dlopen` `WebKit.framework` + KVO 实时标题监听 + 受限只读沙盒自动降级内存级 `nonPersistentDataStore`）、**`WebView2`**（Windows 动态 COM vtable + `SetWindowRgn` 裁剪）、**`WebKitGTK 6.0`**（Linux `dlopen` + `GtkFixed` + `notify::title`）与 **`android.webkit.WebView`**（Android UI Looper 主从队列 + `FrameLayout` 硬件裁剪 + `@JavascriptInterface` 双向桥），在 `<Split>` 拖拽缩放、`<ScrollView>` 滚动裁剪与 `<Dialog>` 模态遮挡下实时同步原生子视图几何与显隐，内置 `window.kuaw.{postMessage, onMessage}`、`initScript` 文档起点注入与 `evaluateJavaScript`（含 UTF-16 Emoji 代理对还原与 JS 异常透传），桌面四目标单文件（macOS arm64 `1.17 MB`、Windows x64 `1.35 MB`、Linux x64 `1.19 MB` / arm64 `1.13 MB`）保持 **0 非系统动态库依赖**（[用法](./docs/guide.md#66-可选系统原生-webview-逃生舱--ext-webview-与-webview)）。
- **跨平台系统与应用原生 API 齐平（M21 & M24）及零默认膨胀基础组件库 `@kuaw/ui`（M22 & M24）**：在六大原生宿主与 `kuaw dev` Node 宿主上补齐文件系统原语 `fs.{stat, listDir, rename, copyFile, writeAtomic}`、环境与纯路径工具 `os.*`、键值原子存储 `createStorage`、JS+C 微内核双层协议白名单 `shell.{isSafeExternalUrl, openExternal, openPath, revealItem}`、系统原生模态确认框与通知 `alertDialog` / `confirmDialog` / `notify`、桌面窗口进阶控制（`centerWindow` / `setWindowAlwaysOnTop` / `setWindowMinSize` / `setWindowTitlebar('default' | 'hiddenInset' | 'frameless')` / `setWindowFullscreen` / `toggleWindowFullscreen` / `startWindowDrag` / `getWindowState`），以及按需摇树 **`+0 B`** 的应用级原生集成（`setAppBadge` / `requestUserAttention` / `setAppIcon` + 15 套程序化 SDF PNG 图标生成器 `generateAppIconPngUri` / `playSound` & 7 种 22.05kHz PCM 耳标音效 `playSoundCue` / `setAppMenu` & `onAppMenu`）；配套独立 Pure ESM 组件库 **`@kuaw/ui`**（`packages/ui/`，`"sideEffects": false` + `/* @__PURE__ */`，仅引入 `<Badge>` 打包增量仅 **`+2,307 B`**），提供 46 枚矢量图标与 38+ 无障碍键盘可导航组件（含原生 VSync 旋转 `<Spinner>`、呼吸 `<Skeleton>` 与 `<Badge pulse>`、弹簧滑动 `<Tabs>`、折叠动画 `<Collapsible>` / `<Accordion>`、沉浸式红绿灯自适应 `<WindowTitlebar>` / `<WindowDragRegion>` 与 `which-key` 前缀提示胶囊 `<KeySequenceHud>`）（[用法](./docs/guide.md#36-零默认膨胀跨平台基础组件库kuawui)）。
- **原生伪终端（`--ext pty`，终端引擎是 Ghostty 的 [libghostty-vt](https://github.com/ghostty-org/ghostty)，MIT）、`rex` / `kex` 多智能体 CLI 与独立终端工作台 [Kex](https://github.com/uxiew/kex)（M23 & M24）**：不传 `--ext pty` 时默认应用与四端 `kuaw-stub-*` 严格保持 **`+0 B`**；启用后单文件约增加 `0.9 MB`（macOS）/ `1.5 MB`（Linux、Windows），提供 POSIX `posix_openpt`（`0` `-lutil` 外部依赖）与 Windows 动态 `ConPTY`（`0` 额外 DLL 导入）、主/备双屏幕、3,000+ 行回滚（空闲时自动压缩）、改窗口宽度时内容重新折行、组合 Emoji、kitty 键盘协议、24-bit 真彩快照、全文检索，并深度对齐 **OSC 7501 rev 0.4**（冒号键值、Base64 `title`/`msg` 解码、`ESC ] 7501 ; ? ST` 特性握手回写、`blocked` + `kind=permission|question|auth`）、**OSC 133 `A`**（64 槽提示符行索引支持 `Mod+Up/Down` 跳转，自动清除 `working`/`blocked` 且保留 `done`/`error`）、**OSC 52**（焦点窗格门控安全剪贴板）、**OSC 7577**（进程恢复元数据）与原子括号粘贴 `--submit`；自动向子进程注入 `$REX_BLOCK` / `$REX_SERVER` / `$REX_BIN_DIR` / `$OSC7577_TOKEN` 与完整 `bin/rex`（同构 `bin/kex`：`new / ls -q / run / split --no-focus / focus / zoom / swap / resize / send --submit / send-key / capture / wait / agent / open / close / session / window / block / whoami`）。仓内提供约 120 行轻量接入示例 **`examples/pty-mini`**（`< 2.20 MB`），完整三级 **`Session -> Window (Tab) -> Block (Pane)`** 原生终端产品已解耦至独立仓库 [**`uxiew/kex`**](https://github.com/uxiew/kex)（[用法](./docs/guide.md#68-原生伪终端与编程智能体协作引擎--ext-ptykex-cli-与轻量示例)）。
- **移动端独立上架壳工程导出与输入/生命周期/分享闭环（`kuaw eject ios|android`，M17）**：桌面四端预编译 `kuaw-stub-*` 与默认单文件应用严格保持 **`+0 B`**（`KUAW_MOBILE_CAP` 编译门控 + 未引用时 JS 100% 摇树剥离）；`kuaw eject` 一键导出 Xcode 工程（`ios/`：通过 `plutil -lint` 的确定性 `project.pbxproj`、`SceneDelegate`、`LaunchScreen.storyboard`、防 `ITMS-91053` 的 `PrivacyInfo.xcprivacy`、防 `ITMS-90717` 的 24 位无透明通道 `1024×1024` 图标与 `KuawCore.xcframework`）及 Android Studio / Gradle 工程（`android/`：`compileSdk/targetSdk = 35`、`16 KB` 页对齐 `useLegacyPackaging = false` / `extractNativeLibs="false"`、`adjustResize` + `WindowInsets.Type.ime()`、内置零 AndroidX 依赖的只读沙盒分享 `KuawFileProvider` 与无 NDK 自动回退的内置 `CMakeLists.txt`），并提供 `--sync` 增量刷新业务包而不覆盖用户手改签名与权限；内置 `useViewport().keyboardHeight` / `keyboardOpen` 与 `<ScrollView>` 聚焦 `<Input>` 软键盘双向自动避让（含短表单动态滚动余量与收起归位）、`useAppLifecycle` / `onAppLifecycle` 前后台与低内存状态流（进后台自动取消未闭合触屏手势）及 `share()` 系统原生分享面板（iOS `UIActivityViewController` 含 iPad Popover 锚点、Android `KuawFileProvider` + `Intent.createChooser`）（[用法](./docs/guide.md#67-移动端独立上架壳工程kuaw-eject与软键盘避让--生命周期--系统分享)）。
- **一条命令出安装包（`kuaw release`）**：macOS `.app` / `.dmg`（可同时支持 Intel 和 Apple 芯片）、Windows `.exe` / `.zip`、Linux `.deb` / `.tar.gz`、iOS `.xcframework`、Android `.aar`，附 `SHA256SUMS.txt`。Windows 和 Linux 的包在任何系统上都能出，不需要额外工具。
- **M1–M8 & M16 全平台原生组件、宿主无关 C 扩展插件 ABI（`kuaw_ext_v1` / 按需静态编入 `ext-sqlite`、`ext-keychain` & `ext-webview`）、系统托盘/全局热键/跨重启布局恢复、顶层浮层/模态焦点陷阱、OS 原生位图、零膨胀矢量微图表、触屏物理、读屏无障碍与系统/网络服务矩阵**：
  - **布局、顶层浮动平面（`<Overlay>` / `<Popover>` / `<Select>` / `<Tooltip>` / `<Dialog>`）、文本对齐与工作台键盘引擎（`useHotkey()` / `useGlobalHotkey()`）**：`<View>`（支持 `floating` 顶层绝对定位平面与 `@drag` 跨端拖拽手柄）、`<Overlay>` / `<Popover>` / 泛型 `<Select>` / `<Tooltip>`（可配置悬停延迟、自动翻转钳制与 `backdrop=false` 全点击穿透）/ `<Dialog>`（基于 LIFO 模态栈与微内核 `CMD_MODAL = 12` 锁定 `Tab` / `Shift+Tab` 键盘焦点陷阱、自动聚焦首个 `<Input>`、关闭自动归还 `returnFocus`，并将读屏树严格隔离至当前模态框及模态内打开的顶层 `<Select>` / `<Popover>` 浮层）、`<Text>`（`text-left` / `text-center` / `text-right` 零重排对齐）、`<RichText>` / `<Span>`、`<Button>`、`<Input>`（`placeholder`、`multiline`、`password` UTF-8 码点脱敏、拼音安全 `@enter` 与 `focus()/blur()`），在 `100%..300%` 缩放下全树严格对齐物理整像素。
  - **桌面状态栏托盘常驻（`useTray`）、系统级全局唤醒热键（`useGlobalHotkey`）与跨重启窗口/`<Split>` 布局自动持久化（`useWindowPersist` / `persist-key`）**：`CMD_TRAY = 13` / `EV_TRAY = 16` 对接 macOS `NSStatusItem` + `NSMenu`、Windows `Shell_NotifyIconW` + `TrackPopupMenuEx`、Linux StatusNotifierItem（哪些桌面有，见 [guide 6.3](./docs/guide.md#63-系统状态栏托盘常驻全局唤醒热键与跨重启窗口split-布局持久化)），支持勾选态/禁用态/分隔线响应式同步及 `closeToTray` 主窗口关闭隐藏至托盘拦截；`CMD_GLOBAL_KEY = 14` / `EV_GLOBAL_KEY = 17` 提供 64 槽系统级后台唤醒快捷键（macOS 按需 `dlopen` Carbon `RegisterEventHotKey` 免辅助功能 TCC 弹窗、Windows `RegisterHotKey` `MOD_NOREPEAT`、Linux X11 直接登记，Wayland 请桌面代劳）；`CMD_WINDOW = 15`（`windowControl`）配合 `useWindowPersist`、`usePersistedState` 与 `<Split persist-key>` 将窗口屏幕坐标（带多显示器防离屏边界钳制）、逻辑尺寸与分栏比例防抖落盘至 `fs.dataDir()/ui-state.json`，下次启动首帧同步水合 **0 px 闪烁**。
  - **零 `libpng`/`libjpeg` 体积膨胀的 OS 原生位图原语（`<Image>`，`K_IMAGE = 8` / `OP_IMAGE = 21`）与矢量图形（`<Svg>` / `<Icon>` / `@kuaw/charts`）**：`native/core/image.c` 在纯 C11 内支持本地文件路径（含 `file://`）、`data:image/...;base64,...` 内联 URI 与内存 `Uint8Array` / `ArrayBuffer`，O(1) 嗅探 PNG / JPEG / GIF / WebP / BMP / ICO 头部固有尺寸驱动 Yoga 等比自动推导宽/高（支持 `max-w-*` 等比缩放、`contain` / `cover` / `fill` 三种模式与 `rounded-*` 圆角硬件裁剪），像素解码 100% 复用各系统内置图形栈（Apple `ImageIO`、Windows `WIC` COM 按需加载零新增 DLL 导入、Linux `GdkPixbuf` `dlopen`、Android `KDL_IMAGE` 版本号门控零重传 + `BitmapFactory` LRU 缓存）；`<Svg>` / `<Icon>` 内置 20 枚强类型工作台图标，`@kuaw/charts` 提供 LTTB 保峰降采样的 `<Sparkline>` 与 `<BarChart>`。
  - **分栏、滚动容器、专业级 `<VirtualTable>` 与 120Hz 触屏惯性物理**：`<Split>`（双向夹紧、横纵动态热切归位、`persist-key` 按横纵方向独立记忆分栏比例、桌面 `±4 DIP` / 触屏 `±12 DIP` 热区）、`<ScrollView>`（双 Yoga 根纵轴不压扁子项、嵌套触底冒泡）、`<VirtualList>` 与 C 托管零白屏 `<VirtualTable>`（内置与数据列宽同步的表头栏、首尾冻结列 `pinned: 'left' | 'right'` 与 `1px` 分隔线、0 行重传横向列平移 `setColumnOffset`、点击列头 `asc ↑ → desc ↓ → null` 三态排序、基于可变样式槽位 `allocMutableSid` 的 **120Hz 零行重传拖拽调列宽**，以及 `Click` / `Shift+Click` / `Mod+Click` 多行框选与 RFC 4180 CSV / TSV 一键剪贴板导出）。
  - **跨平台统一无障碍树（`OP_ARIA` / `CMD_MODAL` / `core_ax_collect`）**：C 微内核统一为 macOS `NSAccessibility`、Windows `WM_GETOBJECT` COM `IAccessible`→UIA、iOS `UIAccessibility`（VoiceOver）、Android `AccessibilityNodeProvider`（TalkBack）与 `kuaw-headless` 投影同一棵语义树，自动合成 `<View @click>` 胶囊按钮、将带 `alt` 的 `<Image>` 映射为 `AX_IMAGE`（纯装饰图自动静默）、在 `<Dialog>` 打开期间屏蔽背景控件，并严格掩码密码框。
  - **系统原生服务、实时流式 `fetch`（SSE / NDJSON）与跨端环境/文件系统持久化（`OP_CMD` / `EV_REPLY` / `EV_HTTP_STREAM` 统一通道）**：单文件发布态内置与 Node 24 开发态 100% 同构的流式 `fetch`（响应头到达即兑现 `Response.body` `ReadableStream<Uint8Array>`，支持 `getReader()` / `tee()` / `for await`、跨 TCP 分片多字节 UTF-8 无损拼接、`parseSse` 与 `parseNdjson<T>` 流式解析，以及 `AbortController.abort()` / `break` 即时关闭底层系统套接字 / `WinHTTP` 句柄 / `libcurl` 会话），完整配备 `Headers`、`URL` / `URLSearchParams`、`TextEncoder` / `TextDecoder`（`{ stream: true }`）、`btoa` / `atob`、`base64ToBytes` / `bytesToBase64`、`structuredClone`、`performance.now()`、`windowControl`（含 `center` / `setAlwaysOnTop` / `setMinSize`）、`setTray`、`registerGlobalHotkey`、`setWindowTitle`、`setModalRoot`、`clipboard.readText/writeText`、`showMenu`、`openFileDialog`、`openFilesDialog`、`saveFileDialog`、`shell.{isSafeExternalUrl, openExternal, openPath, revealItem}`、`alertDialog` / `confirmDialog` / `notify`、`focusNode`/`blurField`、`getExecutablePath`、`getPlatformTarget`、`os.*`、`createStorage` 以及 `fs.{readText, writeText, writeAtomic, readBytes, writeBytes, exists, stat, listDir, mkdir, remove, rename, copyFile, dataDir}`。
  - **零默认膨胀原生 C 扩展插件 ABI（`native/include/kuaw_ext.h`，`KUAW_EXT_ABI_V1`）与可选社区引擎桥（`ext-sqlite` / `ext-keychain`）**：插件仅依赖纯 C11 公开头文件，不耦合 QuickJS 或 OS GUI 头文件，由双线程后台 C 工作池（支持 `KUAW_EXT_SERIAL` 插件级 FIFO 串行保序）、零拷贝 `ArrayBuffer` 双向直通桥（支持 `{ transfer: true }` 原地移交与 `0 memcpy` 自定义释放输出缓冲）、`emit_event`（`EV_EXT = 18`）与 LIFO 逆序 `on_cleanup` 驱动；不传 `--ext` 时四端 `kuaw-stub-*` 严格保持 **`0` 字节增长**。按需传入 `--ext sqlite,keychain`（或 `package.json` `kuaw.extensions` / 自定义 `./plugin.c`）即可静态编入官方 **SQLite 3.55.0**（WAL 并发文件库、FTS5、JSON1、`KSQLP`/`KSQL` 二进制绑定与零拷贝 BLOB 视图，后台 C 线程扫描 **1,000,000 行**本地数据时 UI 主线程 120Hz 虚拟表滚动帧耗时增量仅 **`0.09 ms` `< 0.2 ms`**、**0 白屏**）与系统级加密凭据库 **`ext-keychain`**（macOS/iOS `dlopen` `Security.framework`、Win32 `crypt32.dll` DPAPI、Linux `dlopen` `libsecret` 与 256-bit CSPRNG + HMAC-SHA256 认证加密本地保险库，磁盘密文篡改 1 比特立即拒收），且 `kuaw dev --ext`（`--child node` `CMD_EXT = 16`）与单文件发布态 100% 同构。
  - **零 sysroot Linux 双架构交叉编译、Android 单缓冲 JNI 与零编译器秒级封包**：Linux 宿主通过类型化 `dlopen` 绑定系统 GTK4 / PangoCairo / GdkPixbuf，在 macOS 或 Windows 上仅用 `zig 0.17`（自动裁剪非调试展开表）即可直接交叉编译出 **`1.09～1.14 MB`** 的 `linux-arm64` 与 `linux-x64` 单文件 ELF64 程序；Android 宿主将整帧绘制指令一次性编码进单块 `DirectByteBuffer`（**每帧仅 1 次 JNI 调用** + `KDL_IMAGE` 按 `rev` 门控仅首帧传字节 + C 侧 512 槽位文字测量缓存 + Android 15–17 `16 KB` 页对齐）；`kuaw pack` 支持在无任何 C 编译器的机器上 `< 0.65 秒` 生成 macOS / Windows / Linux 单文件应用（支持 `KUAW_STUB_URL` 镜像自动拉取与 `KUAW_STUB_SHA256` 校验）。
- **双线程二进制帧协议（`KUAW` v1，25 条指令 + 22 类系统/扩展命令）**：40 万帧 `ASan + UBSan` 畸形帧（覆盖全部 25 条指令与 22 类系统服务/应用级菜单角标音效/外链白名单/原生确认框/系统分享/选区/文件拖放/托盘/全局热键/窗口标题栏与全屏几何/流式网络/模态焦点陷阱/按需扩展管道命令、中心旋转与循环呼吸动画、软键盘避让、前后台生命周期、触屏手势、惯性步进、安全区与无障碍树遍历）模糊测试 **0 崩溃、0 越界、0 泄漏**。
- **构建缓存与产物 100% 仓外隔离**：第三方源码（`Yoga`、`QuickJS-NG`）、`.o` 目标文件、Zig 交叉编译缓存与打包产物统一放置在 `${KUAW_BUILD_DIR:-/tmp/kuaw-build}`；仓库保持 **零 Rust/Cargo、零 CommonJS、零二进制构建残留**。

## 快速上手

### 环境要求

- **Node.js** `>= 24`（原生 TypeScript 执行）与 **pnpm**
- **使用预编译基底秒级封包（`kuaw pack`）**：**无需安装任何 C/C++ 编译器或 Xcode 工具链**（支持 `macos` `x64`/`arm64`、`windows` `x64`、`linux` `x64`/`arm64`）
- **从 C 源码全量编译（`kuaw build`）**：macOS 需 `clang`（Xcode Command Line Tools）；交叉编译 Windows 与 Linux（`x64` / `arm64`）、以及编译带终端（`--ext pty`）的应用需 `zig 0.17`；编译 iOS / Android 原生库按需配置 Xcode iOS SDK 或 `ANDROID_NDK_HOME`（亦可直接引用 `native/platform/android/CMakeLists.txt`）

先运行环境自检：

```bash
node packages/cli/bin/kuaw.mjs doctor
```

### 在仓库里开发：创建项目、秒级封包、交叉编译与自动化门禁

```bash
# 0. 零样板初始化一个纯 ESM + Vue 3 + .tsx + useViewport 自适应项目
node packages/cli/bin/kuaw.mjs init ./my-workbench --title "跨端工作台"

# 1. 开发模式：自动增量编译原生宿主、拉起窗口、开启 <60ms HMR 与 9229 调试端口
pnpm dev
pnpm dev:hello
pnpm dev:pty

# 2. 零 C 编译器秒级单文件封包（< 0.4 秒注入 JS 包并完成纯 JS Mach-O SHA-256 重签 / PE / ELF64 封包）
pnpm pack:macos
pnpm pack:windows
pnpm pack:linux

# 3. 从 C/C++ 源码全量编译单文件可执行程序至 /tmp/kuaw-build/dist/（支持 --ext sqlite,keychain,webview,pty 或自定义 ./plugin.c）
pnpm build:macos
pnpm build:windows
pnpm build:linux
pnpm build:pty:macos
node packages/cli/bin/kuaw.mjs build ./my-workbench --ext sqlite,keychain,webview,pty

# 4. 出正式安装包、导出 iOS/Android 独立上架壳工程、生成 Ed25519 自更新签名清单 latest.json、把 @kuaw/* 打成 npm 包
node packages/cli/bin/kuaw.mjs release ./my-workbench --target macos --arch universal
node packages/cli/bin/kuaw.mjs eject ./my-workbench --target all
node packages/cli/bin/kuaw.mjs update-keygen --out ./keys
node packages/cli/bin/kuaw.mjs update-sign --update-version 1.2.0 --key ./keys/kuaw-update.key --base-url <静态发布目录URL> /tmp/kuaw-build/dist/
node packages/cli/bin/kuaw.mjs npm-pack

# 5. 运行全套自动化验收门禁（44 步，本机约 7 分钟）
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
├── .github/workflows/       # CI 门禁；打 v* 标签时发布预编译空壳、npm 包与桌面安装包
├── native/                  # C11 / C++20 原生微内核与六大宿主（100% 仓外构建隔离）
│   ├── include/             # kuaw.h（微内核协议与平台钩子）+ kuaw_ext.h（宿主无关 C/C++ 扩展插件 ABI v1）
│   ├── core/                # 正交解耦微内核：core.c、damage.c、paint.c、vlist.c、anim.c、input.c、a11y.c、field.c、svg.c、image.c、http.c、inflate.c、pack.c、num.c 与按需编译的 ext.c(QoS 分级后台工作池)
│   ├── ext/                 # 官方可选引擎与逃生舱插件（默认不进 stub）：sqlite/(SQLite 3.55.0)、keychain/(系统凭据/加密库)、webview/(WvBackendOps 系统 WebView) 与 pty/(VT100/ConPTY 伪终端与 kex CLI 控制面)
│   ├── js/js.c              # 嵌入式无 JIT QuickJS-NG 工作线程、零拷贝 ArrayBuffer 扩展直通桥与 UTF-8/Win32 宽路径文件系统桥
│   ├── headless/headless.c  # 零 GUI 依赖纯 C11 跨平台无头测试宿主（JSON-line REPL）
│   └── platform/            # 五端原生渲染与输入宿主（macos / windows / linux / ios / android）
├── packages/
│   ├── runtime/             # @kuaw/runtime：帧编码器、16 位可变/驻留样式表、系统服务/流式 HTTP/fs/os/shell/alert（desktop.ts）、移动端生命周期与系统分享（mobile.ts）、C 扩展桥与 SQLite/Keychain/WebView/PTY SDK、同构 SSE/NDJSON、Web 标准前奏（prelude/*）
│   ├── vue/                 # @kuaw/vue：Vue 3 createRenderer、分层组件与纯引擎（primitives/icons/split/transition/overlay/*/virtual/*/webview）、托盘/热键（tray）、布局持久化（persist）、useViewport（含软键盘高度）/useAppLifecycle/useHotkey、HMR 与严格 jsx-runtime
│   ├── ui/                  # @kuaw/ui：零默认膨胀（sideEffects:false）跨平台基础组件库（图标，展示、表单、日期、拖动排序、导航、弹层、树）
│   ├── charts/              # @kuaw/charts：零 C 体积膨胀的 LTTB 保峰降采样矢量微图表包（Sparkline / BarChart）
│   ├── updater/             # @kuaw/updater：单文件安全自更新包（RFC 8032 / ZIP-215 Ed25519 验签、SemVer 2.0.0 防降级、流式 FIPS 180-4 SHA-256、原子自替换与 useUpdater）
│   ├── cli/                 # @kuaw/cli：脚手架（init）、开发服务（dev）、SFC/TSX 编译与静态下沉、封包（pack）、源码编译（build --ext）、安装包（release）、iOS/Android 上架壳工程策略导出（eject/{sdk,ios,android}）、自更新密钥/清单签名（update-keygen / update-sign）、npm 打包（npm-pack）与二进制审计
│   └── create-kuaw/         # create-kuaw：npm create kuaw 用的零依赖脚手架
├── examples/                # 轻量教学与基准示例（大型实战项目解耦为独立仓库，如 https://github.com/uxiew/kex）
│   ├── hello/               # ~50 行极简起步示例（Vue 3 SFC + @kuaw/ui 卡片/开关/角标 + 主题热切 + 原生通知，< 1.20 MB）
│   ├── pty-mini/            # ~120 行轻量伪终端示例（--ext pty + WindowTitlebar + OSC 7501 状态感知 + kex/rex CLI 挂载，< 2.20 MB）
│   └── inspector/           # 20,000+ 行 VirtualTable 性能基准与全原语检视示例（50/s 实时流、托盘/全局热键、文件拖放、Sparkline）
├── tests/                   # 端到端自动化门禁套件（单测、40 万帧 Fuzz、类型反查、无头回归、封包、脚手架、移动端、C 扩展、静态下沉与发布包、动画与毛玻璃、富文本、脏矩形与黄金像素、划词复制与文件拖放、ProxyDesk 实战长尾门禁、单文件自更新门禁、系统 WebView 逃生舱门禁、仓库洁癖）
└── docs/
    ├── guide.md             # 开发者手册与全量 API 参考（CLI、组件、原子类、主题、useViewport/useAppLifecycle/useHotkey、fetch/系统服务/share、C 扩展、单文件自更新、系统 WebView 逃生舱、kuaw eject、无障碍与无头 REPL）
    ├── architecture.md      # 微内核 v1 工程化分层设计、模块边界与 M2–M17 架构约束
    ├── production-plan.md   # 走向主力生产的全链路状态盘点与按序实施规划（P0 → P6）
    ├── m9-report.md         # M9（v2.0）实施方案、五项避坑契约与全平台验收报告
    ├── m1-report.md         # M1 正式建仓与 macOS / Windows 11 双端真机实测报告
    └── roadmap.md           # Vue 接入路线辨析、社区轮子复用边界、M0–M16 演进与后续储备
```

## 深入文档

- [开发者手册与全量 API 参考（组件 / 样式 / 主题 / `useViewport` / `fetch` / C 扩展 / 自更新 / WebView / CLI / 无头测试）](./docs/guide.md)
- [微内核 v1 架构规范与 M2–M16 全平台能力契约](./docs/architecture.md)
- [走向主力生产的全链路状态盘点与按序实施规划（P0 → P6）](./docs/production-plan.md)
- [M9（v2.0）实施方案、五项避坑契约与全平台验收报告](./docs/m9-report.md)
- [M1 双端（macOS arm64 & Windows 11 真机）工程化实测报告](./docs/m1-report.md)
- [Vue 接入路线辨析、四大流派边界对比与 M0–M16 路线图](./docs/roadmap.md)

## 许可证

[MIT](./LICENSE)。编进应用里的第三方代码列在 [NOTICE](./NOTICE)，对外分发应用时要一起带上：`kuaw release` 出的包里已经有了，自己分发 `kuaw build` 出来的单文件时别忘了。
