# `kuaw` 走向主力生产的全链路状态盘点与按序实施规划（P0 → P6）

核对日期：2026-12-31
配套文档：[`../README.md`](../README.md)（项目总览）、[`guide.md`](./guide.md)（开发者手册与全量 API 参考）、[`architecture.md`](./architecture.md)（微内核架构规范）、[`modular-roadmap.md`](./modular-roadmap.md)（双档基底、多语言动态插件与阶段 1–5 规划）、[`roadmap.md`](./roadmap.md)（路线辨析与 M0–M32 演进）、[`m9-report.md`](./m9-report.md)（M9 v2.0 验收报告）

## 1. 当前项目真实状态与版本治理校准（`v0.8.0` Beta / M0–M32 双档预编译基底、多语言动态插件与 61 包发包流水线闭环）

已完成对全仓源码、五端真实工具链可编译性、三端真桌面 CI 与 61 包发包流水线的总架构师审计与版本治理校准：

### 1.0 版本号去泡沫化（`2.x` → `0.4.0` → `0.8.0` Beta）与 `v1.0.0` 晋升铁律

- **为什么从内部 `2.x` 回归 `0.x` Beta**：此前 M9～M17 迭代中曾按功能批次将 `package.json` 递增至 `2.4.0`（远端留有 `v2.1.0`、`v2.1.1`、`v2.2.0` 三个早期里程碑 Git 标签，尚未向 `npmjs.com` 发布过任何包）。经总架构师全局审校：尽管 macOS 与 Windows 11 已完成物理真机真窗口实测，但 **Linux Wayland 物理桌面、iOS 完整 Xcode 真机归档与 Android Gradle/NDK 物理真机 APK 尚未走完物理真机终验**。在未达成五端真机全闭环前挂 `v2.*` 属于版本号虚高，因此自 `v0.4.0` 起统一回归 `0.x` Beta 治理，并在完成 `modular-roadmap.md` 阶段 1～5 全部代码与审计加固后统一对齐为 `0.8.0`。
- **当前版本定级**：全仓 **19 个工作区 `package.json`**（7 个核心包 `@kuaw/{runtime,vue,ui,charts,updater,cli}` + `create-kuaw`、9 个官方按需动态扩展包 `@kuaw-ext/{canvas,markdown,htmlview,editor,lang-ts,gpu,webgpu,webview-cef,webview-servo}`，以及 3 个内置示例 `examples/{hello,pty-mini,inspector}`）统一为 **`0.8.0`**（Pre-1.0 Beta）；生产级原生终端工作台已独立为 [`uxiew/kex`](https://github.com/uxiew/kex)（`v0.1.0`，待 P1 升级对接 `^0.8.0`）；远端已有 `v2.1.0`～`v2.2.0` Git 标签作为历史内部里程碑保留，后续标签按 `v0.8.0` → `v0.9.x` → `v1.0.0` 严守 SemVer 推进。
- **晋升 `v1.0.0` 的五项硬门槛（缺一不可升 `1.0`）**：
  1. **Linux 物理桌面终验**：在 Ubuntu 24.04+（Wayland + GTK4 + Fcitx5/IBus）真机安装 `.deb`，实测中文输入预编辑、脏矩形刷新、文件拖放与 `WebKitGTK 6.0` `<WebView>` OAuth 登录。
  2. **iOS 完整 Xcode 与真机终验**：在安装完整 Xcode（`iphoneos` SDK）的 macOS 上对 `kuaw eject ios` 产物执行 `xcodebuild archive`，并在物理 iPhone / iPad 真机实测 120Hz 滚动、软键盘避让、`NSURLSession` 流式 HTTPS、`UIActivityViewController` 分享与 `WKWebView`。
  3. **Android NDK/Gradle 与物理真机终验**：在配置 Android SDK/NDK 的环境对 `kuaw eject android` 产物执行 `./gradlew assembleRelease`，在 Android 14～17（含 `16 KB` 页大小）物理真机实测中文输入法、双向 Modified UTF-8 Emoji、`KuawFileProvider` 附件分享、流式 HTTPS 与 `android.webkit.WebView` OAuth 回调。
  4. **商业签名与公证闭环**：走通 macOS Developer ID + `notarytool` 公证与 Windows Authenticode 商业证书签名异机零拦截启动。
  5. **公网 npm 净室闭环**：正式发布 `@kuaw/*` 至 `npmjs.com`，在无编译器净室机器跑通 `npm create kuaw@latest`。

### 1.1 主线里程碑与总架构师审计交付基线（M0 → M32）

- **里程碑完成度**：M0 至 M32 五端代码能力、单树多窗口跨屏搬家、零外部依赖 `WebSocket`、单实例/深链接/自启、Linux AT-SPI2/SNI 托盘/Portal 热键、双档预编译底座（`--slim` + Standard）、多语言动态插件、`KuawJsDriver` + `WAMR 2.4.6`、9 个官方 `@kuaw-ext/*` 扩展包及 61 包 `kuaw npm-pack --exts` 发包流水线已全面闭环（全量 **48 步自动化门禁** + 远端 macOS / Windows 2025 / Ubuntu 24.04 GTK4 X11+Wayland 三平台真桌面 CI 全绿）。
- **最近十七项关键交付**：
  1. **M9（`7b989eb`，历史标签 `v2.0`）**：`.vue` 编译期静态子树自动蓝图化（100 张卡片首帧指令 `-93.4%`、内联 `v-for` 挂载提速 `3.7x`）、Pure ESM 1 对 1 转译 `kuaw npm-pack` + `create-kuaw`、五端零重型外部依赖发布打包器 `kuaw release`。
  2. **M10（`8068e5a`）**：C 主线程 `OP_ANIM` 属性插值动画引擎（`native/core/anim.c`，合成通道零 Yoga 重排、中途打断无缝折返、静止态 0 唤醒停表）、Vue `<Transition>` / `useAnimate` 与系统原生窗口毛玻璃材质（macOS `NSVisualEffectView` + Windows 11 DWM `mica / acrylic / tabbed`）。
  3. **M11 + Windows 11 真机闭环（`f443ad9`、`a63cb47`）**：零额外原生节点的段内富文本 `<RichText>` / `<Span>`（`OP_SPANS = 23`）、等宽字体 `S_MONO`（`font-mono`）、`highlightMatches` / `highlightCode` 五端渲染；并在 **Windows 11 25H2（Build 26200，150% DPI）真机**完成 `ID2D1DCRenderTarget` + 32 位预乘 DIB 双缓冲、`opaque_edit` Alpha=255 防云母透底、单行截断省略号前止高亮裁剪及 `--self-test` 全绿验证。
  4. **P0 / M12（`1de122a`，✅ 已完成）**：微内核 `KDamage` 4 槽两两不相交脏矩形累加器、`OP_SPLIT` 幂等防误标脏、五端持久帧缓冲局部裁剪（含 `win.cpp` 独立 `g_ed_dc` 与 `g_buf_dc` 物理隔离 + `4 DIP` 网格对齐、Linux HiDPI Cairo 后备缓冲、iOS `3x` Retina 持久离屏画布）及 `tests/m12.mjs` 16 阶段真窗口增量/全量 `0` 像素差异与黄金像素门禁。
  5. **P1 / M13（`1c12fa9`，✅ 已完成）**：零额外控件开销（`sizeof(Node) == 184 B`）的静态文本鼠标划词选中与复制（`NF_SELECT = 256`、`CMD_SEL_GET = 17`、`<Text selectable>` / `<RichText selectable>` / `<View selectable>`、ASCII/CJK 双击选词、三击全选、`Shift+Click`、`Mod+C`、`getSelectedText()`）、桌面三端外部文件拖放（`EV_DROP = 20`、`useFileDrop`、模态隔离与 Win32 UIPI 提权放行）以及 Windows 按需 `DwmFlush` 120Hz+ 垂直同步帧时钟（静止态 `0` 唤醒）。
  6. **P2 & P3 / M14 ProxyDesk 吃狗粮实战（`1d2252d` → `9bcd23f`，✅ 已推送）**：在**不新增任何 C 微内核指令**的前提下落地独立 `@kuaw/*` **ProxyDesk** 原生代理抓包与规则工作台，根治 10 项真实长尾边缘缺陷并锁入 `native/tests/unit.c` 与 `tests/m14.mjs`（23 项）。
  7. **P4 / M15 单文件安全自更新（`@kuaw/updater` + `kuaw update-keygen` / `kuaw update-sign`，`1bbac6b`，✅ 已推送）**：`0` 新增 C 微内核指令，同时兼容零编译器 `kuaw pack` 与 `kuaw build --ext` 单文件应用；交付 `kuaw-update-v1` 域隔离 RFC 8032 / ZIP-215 Ed25519 验签（未过验签 `0` 字节拉取二进制）、SemVer 2.0.0 防降级、流式增量 FIPS 180-4 SHA-256 + `size` 硬上限、三端运行中二进制原子自替换与平滑重启，沉淀 `tests/m15.mjs`（20 项）。
  8. **P5 / M16 可选系统原生 WebView 逃生舱（`--ext webview` + `<WebView>`，`0c54243`，✅ 已完成）**：`0` 新增 C 微内核指令，默认无 `--ext` 单文件与四端 `kuaw-stub-*` 严格 **`+0 B`**；采用 `WvBackendOps` 多后端解耦架构按需动态绑定 `WKWebView`（macOS / iOS）、`WebView2`（Windows）与 `WebKitGTK 6.0`（Linux），跟随 `<Split>` / `<ScrollView>` / `<Dialog>` 模态遮挡实时同步原生子视图裁剪与显隐，沉淀 `tests/m16.mjs`（10 项）。
  9. **P6 / M17 移动端独立上架壳工程与软键盘避让 / 生命周期 / 系统分享（`ae4b363`，✅ 已完成）**：四端桌面预编译 `kuaw-stub-*` 严格 **`+0 B`**；交付 `kuaw eject ios|android`（含 `--sync`）、软键盘双向自动避让、`EV_LIFECYCLE` 前后台/低内存告警与 `CMD_SHARE` 系统原生分享面板。
  10. **总架构师全局纠偏与真实工具链验证加固（`b664e43`，`v0.4.0` Beta，✅ 已完成）**：
      - **根治移动端 8 项真实运行阻断缺陷**：① 修复 Android CMake 编译 `--ext webview` 时误走 Linux `gtk4_abi.h` 导致编译失败（引入 `KUAW_MOBILE_HOST` 隔离并注册 `KUAW_EXT_UI_ANDROID` 桥）；② 新增零 AndroidX 依赖的只读沙盒 `KuawFileProvider` 并注册进 `eject` 与 `.aar` 的 `AndroidManifest.xml`，根治 Android 7.0+ 分享本地文件触发 `FileUriExposedException` 崩溃；③ 修复 `KuawView.kt` 对无自定义请求头的 `POST` 请求触发 `StringIndexOutOfBoundsException` 崩溃，以及 `CMD_HTTP_STREAM = 10` / `CMD_HTTP_ABORT = 11` 枚举错位，补齐流式 `HttpURLConnection` 分块与即时 `disconnect()` 取消；④ 修复 `android_jni.c` 后台线程异步发起 `fetch`/`share`/`clipboard` 时未调 `request_frame()` 导致命令卡死至下次触摸的问题；⑤ 新增 `kuaw_android_utf8_to_mutf8` 将 4 字节 Emoji 转为 CESU-8 代理对，消除 Android ART `CheckJNI` `NewStringUTF` 崩溃；⑥ 为 Android（`context.filesDir`）与 iOS（`NSApplicationSupportDirectory` 写权限校验 + `NSTemporaryDirectory` 兜底）自动注入 `KUAW_DATA_DIR`，修复移动端 `fs.dataDir()` / `ext-sqlite` / `usePersistedState` 返回空路径；⑦ 将 iOS `CMD_HTTP` / `CMD_HTTP_STREAM` / `CMD_HTTP_ABORT` 全量切换至原生 `NSURLSessionDataDelegate`（消除 iOS 缺失 `libcurl.4.dylib` 导致 HTTPS 不可用）并消除首帧视图控制器挂载竞态与重复内存告警回调；⑧ 修复 `release.ts` / `eject.ts` 逗号分隔 `--ext a,b` 与自定义 `.c`/`.cpp` 扩展源码舞台化，升级 `kuaw init` 模板为真交互表头 `<VirtualTable>` 并校准 `kuaw doctor` 真实工具链诊断。
      - **门禁从“字符串匹配”升级为“真编译器 + 真 SDK 字节码检验”**：`tests/m17.mjs` 直接驱动本机 CMake + Zig `aarch64` 交叉编译器将 `kuaw eject` 导出的 `CMakeLists.txt`（含 `sqlite + webview`）完整编译链接为 `16 KB` 页对齐 `libkuaw.so`，并直接解析本机真实 Android SDK `android-34/android.jar` 的 JVM `.class` 常量池校验全部 64 个导入类与系统方法签名，`tests/m5.mjs` 新增 `KuawView.kt` 与 `kuaw.h` 的 `CMD_* / LIFE_*` 双端常量 1:1 防漂移门禁。
  11. **M18 五端 `--ext webview` 全齐平（Android `android.webkit.WebView` 原生后端）与跨语言边界加固（`v0.5.0` Beta，✅ 已完成）**：
      - **零默认膨胀实现 `WV_ANDROID_OPS`（`native/ext/webview/webview_android.h` + `android_jni.c` + `KuawView.kt`）**：四端桌面 `kuaw-stub-*` 与默认单文件应用严格保持逐字节 **`+0 B`**；通过 2 函数纯 C11 `KuawAndroidWvHostApi`（经 `KuawExtUiBridge.get_aux_api()` 暴露，0 `<jni.h>` 耦合）与 Android UI Looper `MainTask` 队列（执行回调前强制先排空待处理帧队列并重排布局），完整打通 Android `android.webkit.WebView` 创建/销毁、URL/富 HTML 加载（含防 `</script>` 注入截断的 `initScript` 文档起点注入）、自定义 `userAgent`、`@JavascriptInterface` 双向 `window.kuaw.{postMessage, onMessage}`、`evaluateJavaScript`（含 `wv_unwrap_json_str` UTF-16 Emoji 代理对还原与异常透传，同步修复 Windows `WebView2` 同类代理对解码）、前进/后退/刷新、`<Split>`/`<ScrollView>` `FrameLayout` 实时裁剪、`<Dialog>` 模态遮挡自动隐藏及 R8 `@JavascriptInterface` 防混淆保护。
      - **对称补齐 JNI → C `kuaw_android_mutf8_to_utf8`、Apple WebKit 沙盒韧性与 macOS 渲染/HMR 提速**：消除 Android `GetStringUTFChars` 返回的 6 字节 CESU-8 Emoji 与 `C0 80` 空字符传入 QuickJS-NG 时的乱码/`URIError` 隐患；`webview_apple.h` 在 `KUAW_WEBVIEW_EPHEMERAL=1` 或受限只读沙盒下自动降级内存级 `nonPersistentDataStore`；移除 `mac.m` `mac_render` 内阻塞 `WindowServer` 交换链的同步 `[CATransaction flush]`；`kuaw dev` 新增 `VueScriptCache` 与 `esbuild.transform` 外部 `.map` 快速热替换。
  12. **M19 真实跨端工具链/内核闭环（Xcode 双端 SDK + Android 16KB 签名 `.apk` + Linux `aarch64` 真内核）与封包/内存加固（`v0.5.1` Beta，✅ 已完成）**：
      - **修复 `kuaw pack --stub` 定制扩展基底体积预算误杀并补齐 AOSP `0xD935` `16 KB` ZIP/AAR/APK 对齐**：`packer.ts` 对显式 `--stub` 的带扩展原生基底按实际原生段体积 + `extBudgetMb` 动态放行（同时严守默认裸基底 `< 1.2 MB / < 1.5 MB` 红线，`tests/pack.mjs` `16/16`）；`archive.ts` `zip()` 原生支持未压缩 `STORE` 与 AOSP `0xD935` `16384` 字节 Local File Header 填充对齐，使 `kuaw release --target android` `.aar` 内 `libkuaw.so` 直接满足 Android 15–17 `16 KB` 页直接 `mmap` 规范；`kuaw eject android` 与 `kuaw doctor` 自动探测本机 Android SDK 并生成 gitignore 的 `local.properties`。
      - **三大平台真实编译链与内核级门禁升级 + macOS 帧循环自动释放池收紧**：`tests/m17.mjs`（`20～23` 项，随本机 Xcode/SDK 自动启用）实跑 Xcode `iphoneos` + `iphonesimulator` SDK 双切片 `KuawCore.xcframework` 与完整 ObjC App Mach-O 链接，以及 `aapt2` + `javac -Werror` + `d8` + `16 KB` `STORE` + `zipalign -c` + `apksigner verify`（V2/V3）完整 `.apk` 构建；`tests/m5.mjs`（`17～18` 项）在离线真实 Linux `aarch64`（`glibc 2.36`）内核实跑 `/proc/self/exe` 2 万行首帧 `~40 ms`、SQLite FTS5 + WebView 扩展与 `dpkg-deb` 解包；`mac.m` `attr()` 改用零自动释放 `CFStringCreateWithBytes` 并为 `windowDidResize:` / `displayIfNeeded` / `drain` 包裹 `@autoreleasepool`，消除隐藏窗口缩放 `CA::Transaction` 挂起并将 2 万行极限滚动峰值内存压回 `~88.9 MB < 90 MB`。
  13. **M20 核心微内核、Vue 组件族与 CLI 移动端导出器正交解耦与设计模式重构（`v0.5.1` Beta，✅ 已完成）**：
      - **C11 微内核单一职责（SRP）物理拆分（`native/core/{core,damage,vlist}.c`）与后台工作池线程 QoS 分级（`native/core/ext.c`）**：将原 1,879 行单文件 `core.c` 拆分为 `core.c`（场景树、16 位样式表、`KUAW` v1 帧解码与 Yoga 布局）、`damage.c`（零 Yoga 依赖的 4 槽不相交 `KDamage` 脏矩形代数）与 `vlist.c`（C 托管零白屏 `VList` 槽位池与滚动条几何），内部通过私有 `internal.h` 协作，保持 `native/include/kuaw.h` 公共 ABI 100% 冻结；`ext.c` 为后台 C Worker 线程设置系统后台优先级（Apple `QOS_CLASS_UTILITY`、Windows `THREAD_PRIORITY_BELOW_NORMAL`），百万行 SQLite 并发扫描下 120Hz 滚动帧耗时增量压至 `< 0.05 ms`。
      - **`@kuaw/vue` 纯算法引擎与视图层分离（`overlay/*`、`virtual/*`）及 `@kuaw/cli` 策略模式解耦（`eject/*`）**：将 `overlay.ts`（846 行）拆分为 `overlay/{position,modal,Overlay,Popover,Tooltip,Dialog,Select}.ts` 7 个职责正交模块，将 `virtual.ts`（815 行）拆分为 `virtual/{delimited,pool,VirtualList,VirtualTable}.ts` 4 个模块，将 `eject.ts`（1,324 行）按 `MobileEjectStrategy` 策略契约拆分为 `eject/{sdk,ios,android}.ts` 3 个模块，顶层入口保持 100% 向后兼容重导出与 `kuaw npm-pack` 1 对 1 纯 ESM `.mjs` + `.d.ts` 零错误产物。
  14. **M21–M23 跨平台系统 API 齐平、`@kuaw/ui` 零膨胀基础组件库与 `--ext pty` 原生终端引擎（`v0.6.0` Beta，✅ 已推送 `b962b80`）**：
      - **M21 跨端系统 API 夯实**：六大原生宿主与 Node 开发态同构补齐 `fs.{stat, listDir, rename, copyFile, writeAtomic}`、`os.*`、`createStorage`、JS+C 微内核双层协议白名单 `shell.{isSafeExternalUrl, openExternal, openPath, revealItem}`、`alertDialog` / `confirmDialog` / `notify` 与窗口居中/置顶/最小尺寸控制（同步修复 Linux GTK4 `GtkFixed` `WIN_OP_MIN_SIZE` 画布尺寸隔离）。
      - **M22 `@kuaw/ui` 基础组件库（`packages/ui/`，后来搬到单独的 `kuaw-ui` 仓库）**：交付 46 枚矢量图标与 35+ 展示/表单/导航/弹层/树形无障碍键盘可导航组件，严守 `"sideEffects": false` + `/* @__PURE__ */`（单组件引用增量仅 `+1,987 B`），接入 `kuaw npm-pack` 第 7 个标准发布包（`tests/m21_api_ui.mjs` 4/4）。
      - **M23 纯 C11 `--ext pty` 与 `kex` 多智能体 CLI**：交付零外部库 POSIX PTY（`O_NONBLOCK` + `poll` + 先 `pthread_join` 后 `close` 零死锁退场）与 Windows 动态 `ConPTY`、VT100 主备屏、环形回滚、中日韩双宽折行、24-bit 真彩 RLE、OSC 7501 编程智能体状态机、`127.0.0.1` `0600` Bearer 控制服务与 `bin/kex`（`rex`）分屏编排 CLI（`tests/m22_nex.mjs` 7/7）。
  15. **M24 原生桌面/移动应用级 API、C11 VSync 循环旋转动效、`@kuaw/ui` 沉浸式顶栏、Rex 1.0.2 / Nex 0.4.0 深度对齐及独立 `Kex` 产品仓拆离（`v0.7.0` Beta，✅ 已完成）**：
      - **M24-Native 六端应用与窗口进阶控制**：补齐 `WIN_OP_TITLEBAR`（`default | hiddenInset | frameless`）、`WIN_OP_FULLSCREEN`、`WIN_OP_START_DRAG`、`WIN_OP_GET` 8 字段状态及 `CMD_APP = 21` / `EV_APP_MENU = 22`（Dock 角标、注意弹跳、15 套程序化 SDF PNG 图标生成器、7 种 22.05kHz PCM WAV 耳标音合成器与原生顶部应用菜单栏），未使用时业务包 `+0 B` 摇树剥离。
      - **M24-Motion & UI 组件进化**：C11 微内核新增零重排中心旋转 `KANIM_ROTATE` 与零 JS 唤醒 VSync 循环/往返标记 `KANIM_DLY_LOOP` / `KANIM_DLY_PINGPONG` 及全局 `MotionProfile`；`@kuaw/ui` 新增 `<WindowTitlebar>`、`<WindowDragRegion>`、`<KeySequenceHud>` 并为 `<Spinner>`、`<Skeleton>`、`<Badge pulse>`、`<Tabs>`、`<Collapsible>`、`<ToastHost>` 接入原生动效（单 `<Badge>` 引用增量仅 `+2,307 B < 2,500 B`）。
      - **M24-Kex 协议闭环与框架/产品解耦**：消除 `vt_parser_feed` 持锁回包自死锁与跨线程 `fork()` 竞争（`spawn_mu`），完整对齐 OSC 7501 rev 0.4（含 `7501;?` 握手与 Base64 键值）、OSC 133 `A` 提示符跳转、OSC 52 安全剪贴板、OSC 7577 恢复协议、原子括号粘贴 `--submit` 与全指令 `bin/rex`（`kex`）CLI（`tests/m24_rex_native_motion.mjs` 4/4）；框架仓 `examples/` 收敛为轻量示例 `examples/hello`（`< 1.20 MB`）、`examples/pty-mini`（`< 1.35 MB`）与性能基准 `examples/inspector`，完整三级 `Session -> Window -> Block` 终端工作台迁入独立仓库 [`uxiew/kex`](https://github.com/uxiew/kex)（macOS `1.39 MB`，0 非系统库）。
  16. **M25–M28 底座安全止血、统一画笔 `paint.c` / `KStyleMore`、单树多窗口 `<Window>`、零外部库 `WebSocket`、Linux 全能力齐平与 `.delta` 增量自更新（`4cea0f3`，✅ 已推送）**：
      - 升级 `quickjs-ng v0.19.0` 与 `SQLite 3.55.0`，引入区域无关定点编解码 `core/num.c`；统一五端 `paint.c` + `KPaintOps` 与稀疏扩展样式 `OP_STYLE_MORE`（阴影、单边边框、单角圆角、`z-index`、负边距）；交付单树多窗口 `<Window>`（跨不同 DPI 屏幕搬家零终端/WebView 重建）、系统 TLS 原生 `WebSocket`、单实例锁/深链接/开机自启、Linux AT-SPI2 读屏 + SNI 托盘 + Portal/XCB 全局热键、`<Sortable>` / `<DatePicker>`、`BP_STYLE` 动态蓝图槽以及不重签保 Developer ID 的 `.delta` 增量自更新，并在 `Kex` 真机吃狗粮闭环。
  17. **M29–M32 双档预编译底座、多语言 `kuawPlugin` 动态插件、`KuawJsDriver` + `WAMR 2.4.6`、9 个 `@kuaw-ext/*` 重场景与浏览器 Sidecar 包及 61 包统一发包流水线（`v0.8.0` Beta，`dd17aff`，✅ 三端 CI 已全绿）**：
      - 落地默认标准档（`~2.2 MB`，内置 `sqlite + keychain + webview + wasm` 与动态插件加载器，总预算 `< 10 MB`）与极简档（`--slim`，`1.1～1.3 MB`）双档零编译器空壳；交付 `kuaw plugin-init --lang rust|go|cpp|zig|c|wasm` 与 `KUAWEXT1` Deflate 单文件封包；解耦 `KuawJsDriver`（`qjs`、macOS `--js jsc`、`--js node`）并集成 `WAMR 2.4.6`（iOS 支持 `wamrc` AOT）；交付 7 个阶段 4 重场景插件（`canvas` / `markdown` / `htmlview` / `editor` / `lang-ts` / `gpu` / `webgpu`，7 插件全家桶单文件 `5.66～7.85 MB < 10 MB`）与 2 个主仓零膨胀浏览器 Sidecar（`webview-cef` / `webview-servo`，`ext_webview.c` 胶水 `3,541 B < 4,096 B`）；扩展 `kuaw npm-pack --exts` 与 `.github/workflows/ci.yml` 一次产出并审计全部 **61 个 npm 包**（7 核心包 + 45 个五端二进制子包 + 9 个扩展主包）及 **10 个双档预编译空壳**。
- **校准后（`v0.8.0` Beta）双档单文件体积基线（`0` 非系统动态库依赖）**：
  - **极简裸核档（`--slim`，基于 `examples/inspector`）**：macOS arm64 **`1.11 MB`**（`1,165,136 B < 1.20 MB`）、Linux arm64 **`1.11 MB`** & x64 **`1.16 MB`**（`< 1.20 MB`）、Windows x64 **`1.28 MB`**（`1,343,488 B < 1.50 MB`）
  - **默认标准档底座（含 `sqlite + keychain + webview + wasm` + 动态插件加载器）**：macOS arm64 **`2.19 MB`**、Linux arm64 **`2.18 MB`** & x64 **`2.32 MB`**、Windows x64 **`2.27 MB`**（远低于 `< 10.0 MB` 甜点上限）
- **发布标签现状**：远端保留早期内部里程碑标签 `v2.1.0`（`1d2252d`）、`v2.1.1`（`9bcd23f`）与 `v2.2.0`（`1bbac6b`）；全仓 19 个工作区包现已统一校准为 **`0.8.0`**，三平台真桌面 CI（`macos-15`、`windows-2025`、`ubuntu-24.04` GTK4 X11+Wayland）已验证全绿，配齐 `NPM_TOKEN` 后推送 `v0.8.0` 标签即可一次性发布 GitHub Release 双档空壳与 61 个公网 npm 包。

## 2. 走向主力生产的按序实施总表（P0 → P6）

严格遵循**「先收口在途半成品 → 再补齐桌面日常高频刚需 → 打标上线公网生态 → 真实业务项目吃狗粮实战 → 按需补外围模块」**的工程顺序，杜绝在无真实业务反馈时盲目堆砌低频特性：

| 执行顺序 | 阶段代号与里程碑 | 解决的核心生产卡点 | Linux x64 体积预算 | 量化验收门禁（Done Gate） |
| --- | --- | --- | --- | --- |
| **第 1 步（✅ 已完成）** | **P0：收尾 M12（脏矩形局部重绘与黄金像素门禁）** | 消除 4K/5K 大屏局部刷新时的整窗重绘带宽浪费，锁死跨平台增量渲染 0 残影 | 实测 `+7.11 KB`（`1.15 MB < 1.20 MB`） | `win.cpp` 持久 DIB 局部重绘（独立隔离 `g_ed_dc`）+ `selftest.h` 增量/全量 `0` 像素差；`tests/m12.mjs` 27 项全绿；全量 31 步 851 项门禁通过 |
| **第 2 步（✅ 已完成）** | **P1：M13 桌面主力生产力交互三件套** | 补齐工具软件用户第一天必用的**静态文字划词复制**、**外部文件拖入窗口**与 **Win 高刷屏满帧动画** | 实测 `+9.09 KB`（`1.16 MB < 1.17 MB`） | `<Text selectable>` / `<RichText selectable>` 鼠标拖选/双击选词/`Mod+C` 复制；三端外部拖入文件上报 UTF-8 路径；Win `DwmFlush` 120Hz+ 静止 0 唤醒；`tests/m13.mjs` 23 项全绿；全量 32 步 886 项门禁通过 |
| **第 3 步（✅ 已打标 `v2.1.0`）** | **P2：`v2.1.0` 首次正式打标发版与公网闭环** | 结束“0 Tag”状态，让外部无编译器机器公网跑通 `npm create kuaw@latest` 与 `kuaw pack`（商业证书签名与 Linux 物理桌面待接入对应硬件证书按需补验） | `+0 KB` | `v2.1.0` 标签（`1d2252d`）已推送至远端触发五端 `kuaw-stub-*`、5 个 `.tgz` 与桌面安装包流水线 |
| **第 4 步（✅ 已推送 `v2.1.1`）** | **P3：M14 首个真实主力业务应用实战（吃狗粮）** | 用真实高频桌面客户端 **ProxyDesk** 检验长尾手感，消灭焦点、模态快捷键、超长富文本与脏区毛刺 | 实测 `+4.44 KB`（`1.16 MB < 1.17 MB`） | 0 新增微内核指令交付外部 npm 包驱动的 ProxyDesk 工作台，根治 10 项长尾缺陷并沉淀 `tests/m14.mjs`（23 项），`v2.1.1`（`9bcd23f`）已推送远端 |
| **第 5 步（✅ 已推送 `v2.2.0`）** | **P4：M15 轻量单文件安全自更新（`@kuaw/updater`）** | 解决桌面客户端发出去之后的在线热升级闭环（无需 Electron Squirrel/Sparkle 重框架） | 实测 macOS `+832 B`、Linux x64 `+4.23 KB`（`1.17 MB < 1.20 MB`） | `kuaw-update-v1` Ed25519 + 流式 SHA-256 校验通过后三端原子替换自身二进制并平滑重启；`tests/m15.mjs` 20 项全绿，`v2.2.0`（`1bbac6b`）已推送远端 |
| **第 6 步（✅ 已完成）** | **P5：M16 可选系统 WebView 逃生舱（`--ext webview`）** | 兜底第三方 OAuth 网页登录、扫码鉴权与富 HTML 预览场景 | 实测默认基底 **`+0 B`**（开启后 Linux x64 `1.19 MB`、macOS `1.17 MB`、Win `1.35 MB`，0 非系统库） | `WvBackendOps` 动态绑定 `WKWebView` / `WebView2` / `WebKitGTK 6.0` 到指定 `<View>` 裁剪区，支持 OAuth 跳转、双向消息桥、异常传播与模态隔离；`tests/m16.mjs` 10 项全绿，全量 35 步 954 项全绿并升版至 `2.3.0` |
| **第 7 步（✅ 已完成）** | **P6：M17 移动端独立上架壳工程与软键盘避让** | 打通 iOS App Store 与 Google Play 独立 App 打包上架最后一公里 | 实测四端桌面 `kuaw-stub-*` **`+0 B`** | `kuaw eject ios\|android` 生成合规 Xcode / Gradle 工程（支持 `--sync`）；软键盘弹出自动上推获焦 `<Input>`；前后台生命周期与系统分享；`tests/m17.mjs` 18 项全绿，全量 36 步 979 项全绿并升版至 `2.4.0` |

## 3. P0 详细实施方案：收尾在途 M12（细粒度脏矩形裁剪与黄金像素门禁）

### 3.1 架构审查发现的 `win.cpp` 关键暗坑与规避方案

在审查现有 `native/platform/windows/win.cpp`（提交 `a63cb47`）时发现一处**必须在 P0 规避的缓冲区冲突**：
- **暗坑根因**：当前 `win.cpp` 的 `g_buf_dc` / `g_buf_px`（32 位预乘 DIB）每帧都被 `paint_all()` 全窗 `rt->Clear()` 重写；而 `opaque_edit()`（第 554–573 行）为了修复云母/亚克力材质下 `RichEdit` GDI 像素 Alpha=0 透底问题，**直接借用了 `g_buf_dc` 的左上角 `(0, 0, ew, eh)` 作为临时中转区**做 `BitBlt` 与 `row[x] |= 0xff000000u`。一旦 M12 将 `g_buf_dc` 改为跨帧保留像素的持久后备缓冲（仅重绘 `KDamage` 脏矩形），输入框每次光标闪烁调用 `opaque_edit()` 都会把窗口左上角 `(0, 0, ew, eh)` 的保留画面污染成输入框残影！
- **优雅解法**：为 `opaque_edit()` 拆分独立的轻量级编辑框专用临时 DIB（`g_edit_dc / g_edit_bm / g_edit_px`，尺寸仅按最大编辑框 `ew × eh` 分配，约 `20～40 KB`），与主窗口持久后备缓冲 `g_buf_dc` 彻底物理隔离。

### 3.2 P0 具体代码任务清单

1. **`native/platform/windows/win.cpp` 持久 DIB 局部脏区重绘**：
   - 新增 `g_buf_valid` 标志：窗口首次创建、`ensure_buf` 尺寸变化、`WM_DPICHANGED`、`g_scroll` 整页滚动或 `set_backdrop` 切换材质时置 `g_buf_valid = false` 并调用 `core_damage_all()`。
   - 新增 `flush_win_damage()`：调 `core_take_damage(cw, ch, &dmg)`；若 `!g_buf_valid || dmg.full` 则记录整窗脏区并 `InvalidateRect(g_win, nullptr, FALSE)`；否则将 `dmg.rects[0..count-1]` 换算为物理像素 `RECT`（向下取整左上、向上取整右下并外扩 `1 px` 防 Direct2D 抗锯齿半像素边缘残留），合并入待绘脏区列表并逐个调用 `InvalidateRect(g_win, &rc, FALSE)`。
   - `render(HDC out_dc, const RECT &rcPaint)`：在 `g_rt->BeginDraw()` 后，对本次累积的每个裁剪脏矩形执行 `g_rt->PushAxisAlignedClip(&clip_dip, D2D1_ANTIALIAS_MODE_ALIASED)` → `g_rt->Clear(&back)`（Direct2D 的 `Clear` 严格受 `PushAxisAlignedClip` 约束，既能清掉局部旧像素又支持 `glass` 透明通道清零！）→ 调用 `paint(..., clip_top, clip_bot, ...)`（可在 `paint_in` 补充横向 `n->x >= right || n->x + n->w <= left` 快速剔除）→ `PopAxisAlignedClip()`；`EndDraw()` 后仅将 `rcPaint` 区域从 `g_buf_dc` `BitBlt` 到 `out_dc`。
2. **`native/platform/windows/selftest.h` 补齐增量重绘零像素差自检**：
   - 在现有 36 项真机自检后追加第 37～38 项：在含富文本、圆角卡片、SVG 图标与浮层的复杂界面上连续执行局部文字修改、悬停切换与弹窗开合，对比持久 `g_buf_px` 与全新 `paint_dc` 全量重绘位图，断言 **`0` 像素差异**。
3. **新增 `tests/m12.mjs` 并接入 `tests/run.mjs` / `ci.yml`**：
   - 验证 `kuaw-headless` 与 macOS 真窗口 `damage` 统计（4K 视口局部角标刷新 `ratio < 0.002`、综合交互 `savedRatio > 0.85`）；
   - 开启 macOS `pixdiff on`，驱动完整工作台（悬停、按钮按下、输入框打字、`<Tooltip>` / `<Select>` / `<Dialog>` `<Transition>` 进出场动画、`<Split>` 拖拽、`<VirtualTable>` 滚动与换主题），每一步断言 `diffOver1 === 0`（局部重绘与整窗重绘像素 100% 一致，零残影、零漏画）；
   - 验证 `golden` 黄金区域特征（抗锯齿文字墨水占比/边缘能量、SVG 几何、`<Image>` 圆角裁剪、`<RichText>` 底色块）及人为偏移 `corrupt_dx` 负向检出能力；
   - 更新 `tests/m8.mjs` 的 `STUB_BASELINES`，核验四端默认单文件体积均在红线之内，更新 `README.md` 与 `docs/{architecture,guide,roadmap}.md`，全量 `kuaw test` 31 步全绿后提交 M12。

## 4. P1 详细实施方案：M13 桌面主力生产力交互三件套

这是让 `kuaw` 从“跑分与演示漂亮”跨入“每天用 8 小时不别扭”的决定性一步。严控 Linux x64 单文件增量在 `+18 KB` 以内（总体积保持 `< 1.17 MB`，留足安全余量）。

### 4.1 P1-A：静态文本（`<Text>` / `<RichText>`）零控件开销鼠标划词选中与复制

- **设计红线**：**绝不为可复制文本挂载隐藏的系统 `NSTextView` / `RichEdit`**（否则日志详情页几百行文本会退化成重型原生视图树并破坏富文本着色）。全部在现有单窗口自绘管线内用“全局单选区状态 + 原生排版器坐标反查”实现，每节点额外内存 **`0` 字节**。
- **协议与微内核设计（`kuaw.h` + `core.c` + `input.c`）**：
  1. 复用 `Node.flags` 第 7 位定义 `NF_SELECT = 1u << 7`（`<Text selectable>` / `<RichText selectable>`，或外层 `<View selectable>` 编译/渲染期向下继承标记）。
  2. 微内核仅维护**全局唯一静态文本选区**：`struct { uint32_t id, anchor, focus; bool dragging; } g_sel;`（`anchor` 与 `focus` 均为合法 UTF-8 字符边界字节偏移，`lo..hi` 即当前选中字节区间）。
  3. 平台层新增两个极薄钩子（直接复用各端已缓存的排版布局对象，零重复排版）：
     - `uint32_t plat_text_hit(uint32_t id, float local_x, float local_y)`：给定节点内容区相对坐标，返回最近的 UTF-8 字符边界字节偏移（macOS/iOS 用 `CTLineGetStringIndexForPosition` 转 UTF-8 偏移；Windows 用 `IDWriteTextLayout::HitTestPoint` 将 UTF-16 位点转回 UTF-8；Linux 用 `pango_layout_xy_to_index` 直接得 UTF-8 偏移；Android/无头按等宽或字符度量反查）。
     - 绘制层在 `id == g_sel.id && g_sel.anchor != g_sel.focus` 时，在文字字形下方、分段底色同层铺绘主题选区高亮色（默认半透明 `accent` `#3b82f64d`，复用 M11 已写好的 `HitTestTextRange` / `CTLineGetOffsetForStringIndex` / `pango_layout_line_x_to_index` 多行选区矩形提取逻辑，代码高度复用！）。
  4. **完整桌面交互手感**：
     - 鼠标移入 `NF_SELECT` 文本节点自动切换 `CUR_IBEAM` 光标（若节点自身或可点击祖先带 `NF_CLICK` 则优先保持手势/箭头，不抢按钮点击）；
     - 按下拖选实时更新 `g_sel.focus` 并仅调用 `core_damage_node(g_sel.id)` 局部重绘该文本块；
     - **双击选词**（纯 C11 按 ASCII 单词数字串 / 连续 CJK 汉字 / 标点空白边界扩展 `anchor..focus`）、**三击选整段**（`0..n->len`）、**`Shift+Click`** 扩展已有选区；
     - 键盘无聚焦 `<Input>` 且存在活跃 `g_sel` 时：**`Mod+C`** 直接提取 `n->text[lo..hi]` 写入系统剪贴板并拦截按键，**`Mod+A`** 选中当前 `g_sel.id` 全文，**`Escape`** 或点击其他区域清空选区；右键点击带选区文本时，可通过 `getSelectedText()` 在业务上下文菜单里直接提供“复制选中内容”。

### 4.2 P1-B：操作系统外部文件拖入窗口（External File Drag & Drop）

- **协议与事件契约**：
  - 新增上行事件 `EV_DROP = 20`（不增加任何下行帧指令！）：`node = core_hit(x, y)`（鼠标松手处命中的最深节点 ID，未命中为 `1`），`seq = phase`（`1 = dragover` 悬停进入/移动，`2 = dragleave` 移出窗口，`3 = drop` 松手放下），载荷字符串格式为 `"x,y\n/abs/path/one\n/abs/path/two"`（统一 UTF-8 绝对路径，`\n` 分隔）。
- **桌面三端零外部依赖宿主实现**：
  - **macOS（`mac.m`）**：`KuawDocView` 注册 `registerForDraggedTypes:@[NSPasteboardTypeFileURL]`，实现 `draggingEntered:` / `draggingUpdated:`（返回 `NSDragOperationCopy` 并派发 `phase=1`）、`draggingExited:`（`phase=2`）与 `performDraggingOperation:`（读取 `NSURL` `fileSystemRepresentation` UTF-8 路径派发 `phase=3`）。
  - **Windows（`win.cpp`）**：窗口初始化调用 `DragAcceptFiles(g_win, TRUE)`（并按需动态调用 `user32.dll` `ChangeWindowMessageFilterEx` 放行 `WM_DROPFILES` / `0x0049 WM_COPYGLOBALDATA`，避免以管理员权限运行抓包/运维工具时无法从普通权限资源管理器拖入文件！），在 `WM_DROPFILES` 中用 `DragQueryPoint` + `DragQueryFileW` 提取全部宽字符路径转 UTF-8 上报 `phase=3` 后 `DragFinish`。
  - **Linux（`linux.c`）**：在 `gtk4_abi.h` 按需 `dlsym` `gtk_drop_target_new`、`gdk_file_list_get_files`、`g_file_get_path`（符号缺失时静默降级不崩），绑定到 `GtkDrawingArea` 上报 `enter / motion / leave / drop`。
- **Vue / TSX 开发体验（`@kuaw/vue`）**：
  - 容器支持 `<View @file-drop="onDrop" @file-drag-over="onOver" @file-drag-leave="onLeave">`（支持沿组件影子树冒泡与 `hover` 高亮投放框），并导出全局组合式函数 `useFileDrop((e: { paths: string[]; x: number; y: number }) => void)`；同步在 `examples/inspector` 支持直接把 `.json` 抓包快照拖进窗口一键导入！

### 4.3 P1-C：Windows 高刷屏（120Hz / 144Hz / 165Hz）垂直同步动画时钟

- **现状短板**：macOS 与 iOS 已走 `CADisplayLink` 原生 120Hz ProMotion，Linux 走 `gtk_widget_add_tick_callback` 跟随合成器帧率，唯独 Windows 目前用 `SetTimer(g_win, 1, 8, nullptr)`，受限于 Windows 默认 `15.625 ms` 系统时钟粒度，实际只有 `~64 fps`。
- **升级方案（`win.cpp`）**：
  - 新增一个按需唤醒的轻量级垂直同步计时线程（使用 `SRWLOCK + CONDITION_VARIABLE`）：当 `core_animating() || core_flinging()` 为假时，线程完全阻塞在条件变量上（**静止态 0% CPU、0 次唤醒**）；一旦动画启动，线程优先调用 `dwmapi.dll` 的 `DwmFlush()` 严格对齐桌面合成器垂直同步（120Hz/144Hz/165Hz 原生步进；若远程桌面或无 DWM 环境 `DwmFlush` 失败则回退 `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` `8 ms`），每帧通过 `PostMessageW(g_win, WM_ANIM_TICK, 0, 0)`（带原子去重门控防止消息堆积）驱动主线程 `anim_step()`。

## 5. P2 详细实施方案：`v2.1.0` 首次正式打标发版、公网镜像闭环与真机/签名核验

完成 P0（M12）与 P1（M13）后，框架内核与桌面生产力交互即达到完整商业交付水准，进入首次公网发布闭环：

1. **包版本号统一对齐 `2.1.0`**（✅ 已完成）：已将 `packages/{runtime,vue,charts,cli,create-kuaw}/package.json` 与 `examples/inspector/package.json` 统一升至 `2.1.0`（补齐 `kuaw --version` / `create-kuaw -v` 与 CI 标签-包版本-标杆应用三方一致性门禁，消除发版安装包回落 `0.1.0` 隐患），`kuaw npm-pack` 5 个 `.tgz`、五端预编译 `kuaw-stub-*` 及桌面发布安装包本地全链路预演通过。
2. **Linux Wayland 真机与 Windows 11 真机终验**：
   - 在 Ubuntu 24.04（Wayland + GTK4 + Fcitx5/IBus 中文输入法）真机安装 `kuaw release` 产出的 `.deb`：核验应用菜单图标、Wayland `StartupWMClass` 任务栏归组、中文预编辑上屏、`<RichText>` Pango 着色、局部脏区刷新、静态文字划词复制与外部文件拖入。
   - 在 Windows 11 25H2（150% DPI）真机复验 M12 局部重绘 `--self-test`、M13 划词复制、`WM_DROPFILES` 文件拖入与 `DwmFlush` 高刷动画。
3. **配置密钥并推送 `v2.1.0` 标签上线公网生态**：
   - 在 GitHub 仓库 Secrets 配置 `NPM_TOKEN`；
   - 推送 `v2.1.0` 标签触发 `.github/workflows/ci.yml` 的 `release` 流水线，自动编译审计并上传五平台预编译基底（`kuaw-stub-macos-arm64`、`kuaw-stub-macos-x64`、`kuaw-stub-windows-x64.exe`、`kuaw-stub-linux-x64`、`kuaw-stub-linux-arm64`）、桌面安装包、`SHA256SUMS.txt`，同时将 `@kuaw/*` 与 `create-kuaw` 发布至 npm 官方源。
4. **公网净室（Clean-Room）端到端验收**：
   - 在不克隆本仓库、未安装任何 C/C++ 编译器（无 Xcode CLT、无 Zig）、不设置 `KUAW_STUB_URL` 的干净环境下，实测执行：
     ```bash
     npm create kuaw@latest demo-app -- --title "净室验收"
     cd demo-app && npm install
     npx vue-tsc --noEmit
     npm run pack
     npm run release
     ```
   - 确认自动从 GitHub Release 拉取 `v2.1.0` 空壳并在 `< 1 秒`（缓存后 `< 0.3 秒`）产出可正常启动的单文件应用与正式安装包。
5. **商业代码签名与公证接入（具备证书即可启用）**：
   - macOS 配置 `KUAW_APPLE_SIGN_IDENTITY`（Developer ID Application）与 `KUAW_APPLE_NOTARY_PROFILE` 实测 `notarytool` 公证与 `stapler` 钉入 `.dmg`，验证异机下载双击零 Gatekeeper 拦截；
   - Windows 配置 `KUAW_WIN_SIGN_CMD` 实测 `signtool` SHA-256 签名后 `pack_pe_end` 自解压正常启动。

## 6. P3 详细实施方案与完成台账：M14 首个真实主力业务应用“吃狗粮”实战门禁（✅ 已完成，`v2.1.1`）

- **核心原则**：在 P2 发版后，**0 新增微内核指令**，直接以仓外 `kuaw npm-pack` 独立安装包构建完整 **ProxyDesk** 原生代理抓包与规则工作台（本地 HTTP NDJSON 实时流、2 万行 `<VirtualTable>`、`<Split>` 分栏 `<RichText>` 报文头/JSON 着色与 Token 划词复制、外部 `.har` 文件拖放导入、`ext-sqlite` WAL 会话持久化 + `ext-keychain` 上游凭据加密、`<Dialog>` 嵌套 `<Select>` 规则编辑器、`useTray` + `useGlobalHotkey` + `useWindowPersist`），检验真实高频长尾交互。
- **M14 实战暴露并根治的 10 项框架长尾缺陷（已全部锁入 `native/tests/unit.c` 与 `tests/m14.mjs` 23 项永久回归门禁）**：
  1. **无空格超长载荷 `O(N^2)` 折行卡死（`native/headless/headless.c`）**：修复 `hl_measure_impl` 与 `plat_text_hit` 在单行 160 KB Base64/压缩 JSON 越过 `maxw` 后仍继续内层全串扫描的退化，恢复 `O(N)` 线性耗时。
  2. **CoreText 多行大文本冗余单行排版与超大排版框裁剪（`native/platform/{ct_rich.h, macos/mac.m, ios/ios.m}`）**：已知折行富文本跳过冗余单行 `CTLine` 构造，并按 `CGContextGetClipBoundingBox` 底边 `+ 64 DIP`（命中测试 `ly + 64`）钳制 `CTFrame` 高度。
  3. **`<RichText>` 160 KB+ 巨型载荷安全截断与单调分段 `O(N)` 快速编码（`packages/runtime/src/rich.ts`、`packages/vue/src/{primitives,renderer}.ts`）**：新增 `MAX_RICH_TEXT_CHARS = 65536` / `MAX_RICH_SPANS = 65536`、`truncateRichText`（UTF-16 代理对边界安全截断 + 灰色截断提示，`:max-chars="0"` 可关闭）、`highlightCode` / `highlightMatches` 可选上限参数、无重叠单调分段 `O(N)` 快速编码通道（48,000 段 JSON 编码 `~10 ms`）以及超 64 字滚动双哈希签名。
  4. **`<ScrollView>` 滚动条显隐临界切换右侧残影（`native/core/core.c`）**：`sync_scrolls` 在 `content_h` 跨越视口高度 `nh` 导致滚动条出现或消失时自动标脏右侧 `12 DIP` 轨道条，消除 macOS 真窗口 `pixdiff` 持久帧缓冲残影。
  5. **点击工具栏 `<Button>` 误清静态文本选区（`native/core/input.c`）**：`core_pointer_down` 在点击非表格行按钮（`DOWN_PRESS`）时保留 `g_sel`，使“复制选中 Token”等工具栏按钮 `@click` 可直接读取 `await getSelectedText()`。
  6. **单根 SFC 包装 `<Dialog>` 与弹窗内异步打开 `<Select>` 模态热键作用域丢失（`packages/vue/src/{hotkeys,overlay}.ts`）**：`Overlay` / `Select` 在 `setup` 期捕获 `inject(KUAW_MODAL_SCOPE)` 透传给异步事件回调注册的 `useHotkey`，并自动识别单根子组件包装模态框（如 `RuleModal.vue`），彻底隔离背景 `ArrowDown` / `Delete` / `Mod+K`。
  7. **`Mod++` 放大字号快捷键解析与多修饰键防串扰（`packages/runtime/src/desktop.ts`、`packages/vue/src/hotkeys.ts`）**：修复末尾 `+` 主键切分、主键盘 `=`/`+` 物理键匹配，并拦截 `Ctrl+Cmd+K` 等多按冗余修饰键误触 `Mod+K`。
  8. **无宿主纯 Node 单测微任务死锁（`packages/runtime/src/protocol.ts`）**：`FrameBatch.commit()` 在未连接原生宿主时排空 `pending` 缓冲，支持纯 Node 环境直接挂载测试组件。
  9. **窗口拉伸、DPI 缩放或安全区变化时顶层浮层锚点悬空（`packages/vue/src/overlay.ts`）**：`<Popover>`、`<Select>` 与 `<Tooltip>` 监听 `useViewport()` 尺寸/缩放/安全区变化实时重算坐标与翻转方向。
  10. **`<VirtualTable>` 同帧更新 `:rows` 与 `:selected` 高亮不同步（`packages/vue/src/virtual.ts`）**：补齐 `syncControlledSelection()` 在数据替换同 tick 同步刷新选中行样式。

## 7. P4 → P6 按需扩展阶段（不阻塞桌面主力应用投产）

以下三项仅在实际产品提出明确分发或跨端形态需求时按序启动，且均严守**默认微内核零体积膨胀**原则：

1. **P4（M15：1 MB 单文件安全自更新 `@kuaw/updater`，✅ 已完成，`v2.2.0`）**：
   - 已交付独立 Pure ESM 包 `@kuaw/updater`（`checkUpdate`、`downloadUpdate`、`applyStagedUpdate`、`downloadAndInstall`、`useUpdater`）与零外部依赖 CLI 命令 `kuaw update-keygen` / `kuaw update-sign`（自动识别 `macos-arm64` / `macos-x64` / Universal / `windows-x64` / `linux-x64` / `linux-arm64` 生成 `latest.json`），同时兼容零编译器 `kuaw pack` 与 `kuaw build --ext` 单文件应用；
   - 客户端先按 RFC 8032 / ZIP-215 校验 `kuaw-update-v1` 域隔离 Ed25519 签名与 SemVer 2.0.0 防降级（验签失败 `0` 字节请求二进制），再流式增量校验 FIPS 180-4 SHA-256 与 `size` 硬上限写入同目录新 inode 临时文件：macOS / Linux 原子 `rename` 覆盖并支持一键平滑重启；Windows 经 `MoveFileExW` 将运行中 `app.exe → app.exe.old`、移入新 `app.exe`（失败回滚）并在新进程启动时静默清理 `.old`；`kuaw dev` 默认隔离 `exePath()` 防止误覆盖宿主机 `node`；`tests/m15.mjs` 20 项（含真实 macOS GUI 单文件热升级重启与 `codesign --strict` 核验）全部通过。
2. **P5（M16：可选系统 WebView 逃生舱 `--ext webview`，✅ 已完成，`v2.3.0`）**：
   - 已交付 `WvBackendOps` 模块化后端插件 `native/ext/webview/`（`webview_internal.h`、`webview_apple.h`、`webview_win32.h`、`webview_linux.h`、`webview_headless.h`、`ext_webview.c`）、`@kuaw/runtime` `webview` SDK 与 `@kuaw/vue` `<WebView>` 纯组件（`/* @__PURE__ */`，未引用项目 100% 摇树剥离，默认单文件与四端 `kuaw-stub-*` 严格 **`+0 B`**）；
   - 按需动态绑定系统内置 `WKWebView`（macOS/iOS `dlopen` `WebKit.framework` + KVO `@title-change`）、`WebView2`（Windows 动态 COM vtable + `SetWindowRgn` 裁剪）与 `WebKitGTK 6.0`（Linux `dlopen` + `GtkFixed` + `notify::title`），各宿主主线程回调前自动排空待处理帧队列以实时同步 `<Split>` / `<ScrollView>` 裁剪框与 `<Dialog>` 模态遮挡（自动隐藏背景 WebView 并放行弹窗内 WebView），提供 `window.kuaw.{postMessage, onMessage}` 双向消息桥、`initScript` 与 `evaluateJavaScript`（含 JS 异常传播）；`tests/m16.mjs` 10 项（含真实 macOS `WKWebView` 本地 OAuth 授权跳转与四目标单文件 `0` 非系统库审计）全部通过。
3. **P6（M17：iOS / Android 独立上架工程脚手架与移动端输入体验闭环，✅ 已完成，`v2.4.0`）**：
   - 已交付 `kuaw eject`（`packages/cli/src/eject.ts` + `packages/cli/src/icon.ts` `opaquePng`），一键导出商店合规的 Xcode（`ios/`：`plutil -lint` 校验、24 位无透明通道 `1024×1024` RGB 图标防 `ITMS-90717`、`PrivacyInfo.xcprivacy` 防 `ITMS-91053`、`SceneDelegate` 与 `KuawCore.xcframework`）与 Android Studio/Gradle（`android/`：SDK 35、`16 KB` 页对齐 `useLegacyPackaging=false` / `extractNativeLibs="false"`、`adjustResize`、包名保留字清洗与无 NDK 自动回退的内置 `CMakeLists.txt`）宿主工程，并提供 `--sync` 增量同步保护开发者手改原生配置；
   - 微内核在 `KUAW_MOBILE_CAP` 隔离门控下（桌面四端 `kuaw-stub-*` 严格 **`+0 B`**）接入 `ios.m`（`UIKeyboardWillChangeFrameNotification`）与 `KuawView.kt`（`WindowInsets.Type.ime()`）软键盘高度上报至 `useViewport().keyboardHeight` / `keyboardOpen`，支持短表单 `<ScrollView>` 聚焦 `<Input>` 双向自动滚入可见区与收起归位、`EV_LIFECYCLE = 21`（`useAppLifecycle` / `onAppLifecycle`，进后台自动取消未闭合触屏手势）及 `CMD_SHARE = 18`（`share()`，iOS `UIActivityViewController` 含 iPad Popover 锚点 + Android `Intent.createChooser`）；`tests/m17.mjs` 18 项（含无头、`ASan + UBSan`、`--child node`、`plutil -lint`、16KB ELF64 校验与独立 `npm-pack` 沙箱导出）全部通过。

## 8. 跨会话按序执行的工程纪律（每次推进必查）

后续按 `P0 → P1 → P2 → P3...` 逐步实施时，每个阶段均须严格执行以下 6 条护栏：

1. **开干前先对现场**：先跑 `git status -sb` 与 `git log -n 3`，确认当前所处阶段与未提交改动，绝不覆盖在途代码。
2. **死守体积与零外部依赖红线**：每合入一项默认内核能力，立即核查 Linux x64 / macOS arm64 `< 1.2 MB`、Windows x64 `< 1.5 MB` 且 `binary-audit` **0 非系统动态库、0 本机路径泄漏**。
3. **100% 仓外构建隔离与 Pure ESM**：所有构建中间物、Zig 缓存、npm 产物严格留在 `${KUAW_BUILD_DIR:-/tmp/kuaw-build}`，`~/.cache/zig` 增长 `0` 字节，全仓 `0` `.cjs`、`0` CJS 语法。
4. **ASan + UBSan + Fuzz 必过**：任何触碰 `native/core/` 或帧协议的改动，必须在 `unit-asan`、`fuzz-asan`（40 万帧）与 `leaks` 下 0 崩溃、0 越界、0 泄漏。
5. **文档洁癖**：全仓路径保持纯 ASCII；所有 `.md` 文档只写 `YYYY-MM-DD` 纯日期（零时区缩写、零时间戳）；严禁混入任何无关业务项目词汇。
6. **干净 Git 提交**：每完成一个完整阶段且全量 `kuaw test` 全绿后，按用户指令做原子提交，**严禁附加 `Co-authored-by` 尾标**。
