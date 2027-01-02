# `kuaw` 开发者手册与全量 API 参考

核对日期：2026-12-31
配套文档：[`../README.md`](../README.md)（项目总览）、[`architecture.md`](./architecture.md)（微内核 v1 架构契约）、[`modular-roadmap.md`](./modular-roadmap.md)（10 MB 甜点双档基底与多语言 npm 动态插件演进路线）、[`roadmap.md`](./roadmap.md)（路线辨析与 M0–M17 演进）、[`production-plan.md`](./production-plan.md)（走向主力生产按序实施规划 P0–P6）、[`m9-report.md`](./m9-report.md)（M9 v2.0 实施方案与验收报告）、[`m1-report.md`](./m1-report.md)（M1 双端真机实测报告）

## 1. 快速起步与 CLI 命令全表

**只想用 `kuaw` 写应用，不需要克隆这个仓库**（要 Node.js `>= 24`，不需要 C 编译器）：

```bash
npm create kuaw@latest my-app -- --title "我的应用"
cd my-app && npm install
npm run dev        # 开窗口，改代码立刻生效
npm run pack       # 打成一个单文件程序
npm run release    # 出正式安装包
```

第一次 `dev` / `pack` / `release` 会从 GitHub Release 下载约 2 MB 的默认标准档预编译空壳（`kuaw-stub-std-*`，内置 `sqlite`、`keychain`、`webview`、`K_SURFACE` 与多语言动态插件加载器，甜点体积上限 `< 10.0 MB`），之后都用缓存；追求极致单文件体积可加 `--slim` 切换极简裸核档（`kuaw-stub-*`，`< 1.2 MB` / `< 1.5 MB`）。连不上 GitHub 时用 `KUAW_STUB_URL` 指到镜像或本地目录。

下面是仓库里的用法，命令和参数一样，只是把 `kuaw` 换成 `node packages/cli/bin/kuaw.mjs`。

`kuaw` 要求 **Node.js `>= 24`**（直接原生执行 TypeScript，零 Babel 编译链）。使用 `kuaw pack` 与 `kuaw release` 零编译器秒级封包时，**无需安装任何 C/C++/Rust/Zig 编译器或 Xcode**，即可直接打包带 `sqlite`、`keychain`、`<WebView>` 以及 `npm` 多语言动态插件（`kuawPlugin`）的应用；仅在执行 `kuaw build` 从 C/C++ 源码全量静态编译时才需要 `clang`（macOS）或 `zig 0.17`（交叉编译 Windows / Linux `x64` & `arm64`）。

```bash
# 1. 环境自检
node packages/cli/bin/kuaw.mjs doctor

# 2. 一键初始化零样板纯 ESM 跨端项目，或生成多语言（Rust/Go/C++/Zig/C）npm 动态插件脚手架
node packages/cli/bin/kuaw.mjs init ./my-app --title "跨端工作台"
node packages/cli/bin/kuaw.mjs plugin-init ./my-plugin --lang rust

# 3. 开发态：拉起原生窗口 + 单模块 <60ms 状态保持 HMR + 自动挂载 node_modules 中的 kuawPlugin 动态库
node packages/cli/bin/kuaw.mjs dev ./my-app --port 9229 [--ext sqlite,keychain,webview] [--plugin <包或动态库>]

# 4. 零 C 编译器秒级单文件封包（默认标准档 ~2.0 MB 封入 sqlite/keychain/webview 及 KUAWEXT1 动态插件，< 10.0 MB；传 --slim 切回 ~1.1 MB 极简裸核档）
node packages/cli/bin/kuaw.mjs pack ./my-app
node packages/cli/bin/kuaw.mjs pack ./my-app --slim
node packages/cli/bin/kuaw.mjs pack ./my-app --target windows --out ./my-app.exe
node packages/cli/bin/kuaw.mjs pack ./my-app --target linux --arch arm64
node packages/cli/bin/kuaw.mjs pack ./my-app --stub ./custom-ext-stub

# 5. 从 C/C++ 微内核源码全量编译单文件程序或移动端原生库（支持 --ext 按需静态编入 pty 或自定义 C/C++ 插件）
node packages/cli/bin/kuaw.mjs build ./my-app [--target macos|windows|linux|ios|android] [--arch x64|arm64] [--ext sqlite,keychain,webview,pty|./native/my_ext.c]

# 6. 出正式安装包（见 1.2，macOS 自动将动态插件签入 .app/Contents/PlugIns/）
node packages/cli/bin/kuaw.mjs release ./my-app --target macos --arch universal [--slim]
node packages/cli/bin/kuaw.mjs eject ./my-app --target all [--ext sqlite,webview] [--sync] [--force]

# 安卓：一条命令出能直接装的签名 .apk，--run 装到手机上并打开（见 6.10）
node packages/cli/bin/kuaw.mjs apk ./my-app [--install] [--run] [--device <序列号>]

# 7. 生成 Ed25519 自更新密钥对，并对多平台单文件产物签名生成 latest.json（见 6.5）
node packages/cli/bin/kuaw.mjs update-keygen [--out ./keys]
node packages/cli/bin/kuaw.mjs update-sign --update-version 1.2.0 --key ./keys/kuaw-update.key --base-url <静态发布目录URL> /tmp/kuaw-build/dist/

# 8. 把 @kuaw/*（含 @kuaw/native、@kuaw/ui 与 @kuaw/updater 共 8 个包）和 create-kuaw 打成可发布的 npm 包（默认放在 /tmp/kuaw-build/npm）
node packages/cli/bin/kuaw.mjs npm-pack [--out <目录>]

# 9. 运行全套或单项自动化验收门禁（不写名字就全跑）
node packages/cli/bin/kuaw.mjs test
node packages/cli/bin/kuaw.mjs test unit types headless m5 android init m8 m9 m10 m11 m12 m13 m14 m15 m16 m17 m21 m22 m24 hygiene
```

`kuaw init` 默认生成放在本仓库里跑的项目；加 `--standalone` 就和 `npm create kuaw` 生成的一样，用 npm 装依赖。

### 1.1 应用配置（`package.json`）与环境变量

应用目录下的 `package.json` 必须保持纯 ESM（`"type": "module"`），通过 `"kuaw"` 字段声明默认窗口标题、初始逻辑宽高（DIP）、可选入口、内置扩展列表 `extensions` 以及额外动态插件列表 `plugins`（已安装在 `dependencies` / `optionalDependencies` 且声明了 `"kuawPlugin"` 的 npm 包会被自动发现，无需重复手写）：

```json
{
  "name": "my-workbench",
  "private": true,
  "type": "module",
  "kuaw": {
    "title": "跨端工作台",
    "width": 960,
    "height": 640,
    "entry": "src/main.ts",
    "extensions": ["sqlite", "keychain"]
  }
}
```

| 环境变量 | 默认值 | 用途 |
| --- | --- | --- |
| `KUAW_BUILD_DIR` | macOS/Linux `/tmp/kuaw-build`，Windows `%TEMP%\kuaw-build` | 存放 Yoga/QuickJS/SQLite 锁定源码、`.o` 缓存、Zig 缓存与 `dist/` 产物（仓库内零构建残留） |
| `KUAW_STUB_DIR` | `${KUAW_BUILD_DIR}/stub/<内核版本>` | 指向 CI 预编译好的 `kuaw-stub-*` 目录，供无编译器的机器直接运行 `kuaw pack`。默认目录按内核版本分开，升级后不会误用旧空壳；自己指定时要自己保证版本对得上 |
| `KUAW_STUB_URL` | 未设置 | 首次 `kuaw pack` 时去哪拿预编译空壳（本地目录、`file:` 或网址）。不设时：npm 安装的 CLI 在没有编译器的机器上去 GitHub Release 拿同版本的；其余情况在本机编 |
| `KUAW_STUB_SHA256` | 未设置 | 配合 `KUAW_STUB_URL` 对拉取的预编译基底执行严格 SHA-256 摘要校验（篡改立即拒收不落盘） |
| `KUAW_SQLITE_ZIP` | 未设置 | 可选离线镜像路径，指向官方 `sqlite-amalgamation-3550000.zip`（内置 SHA-256 锁死校验） |
| `KUAW_KEYCHAIN_DIR` | 未设置 | 显式启用 `ext-keychain` 独立目录 `KVLT` v1（256-bit CSPRNG + HMAC-SHA256）认证加密凭据保险库 |
| `ANDROID_NDK_HOME` | 自动找 | 指定用哪份 Android NDK。不设就用 SDK 里装的最新一份，再没有就用 `kuaw apk` 下载过的 |
| `KUAW_ANDROID_KEYSTORE` | `~/.android/debug.keystore` | `kuaw apk` 签名用的密钥文件。不设就用调试密钥，签出来的包能自己装，上不了商店 |
| `KUAW_ANDROID_KEYSTORE_PASS` / `KUAW_ANDROID_KEY_ALIAS` | 未设置 | 上面那个密钥文件的密码，和里面用哪一把（只有一把时不用写） |
| `KUAW_DATA_DIR` | 系统标准应用配置根目录 | 显式覆盖 `fs.dataDir(appName)` 根路径（便携绿色版或自动化跨重启测试隔离） |
| `KUAW_REDUCE_MOTION` | 跟随系统 | 设为 `1` 时动画全部直接到终点，设为 `0` 时不管系统设置照常播。Linux 上跟随的是 GTK 的 `gtk-enable-animations` |
| `KUAW_NO_BP` | 未设置 | 设为 `1` 关掉静态子树下沉（见 2.1），怀疑它出错时用来对照 |
| `KUAW_APPLE_SIGN_IDENTITY` | `-`（临时签名） | `kuaw release` 给 `.app` / `.dmg` 签名用的 Developer ID 证书名 |
| `KUAW_APPLE_NOTARY_PROFILE` | 未设置 | `xcrun notarytool store-credentials` 存好的配置名；设了就提交公证并把结果钉进 `.dmg` |
| `KUAW_WIN_SIGN_CMD` | 未设置 | Windows 签名命令，`{file}` 会换成 `.exe` 路径，如 `signtool sign /fd SHA256 /a {file}` |
| `KUAW_UPDATE_PRIVKEY` | 未设置 | `kuaw update-sign` 未传 `--key` 时读取的 Ed25519 私钥种子（64 位十六进制字符串、44 字符 Base64 或私钥文件路径，适合 CI Secrets） |
| `KUAW_UPDATER_EXE` | 未设置 | `kuaw dev`（Node 子进程模式）下默认将 `getExecutablePath()` 置空以防误覆盖系统 `node`；确需在开发态演练自替换时指向独立测试二进制 |
| `KUAW_NEX_HOME` | `<fs.dataDir('kuaw-nex')>` | `--ext pty` 写入 `server.json`（`0600`）与 `bin/kex`、`bin/rex` 控制 CLI 的隔离运行时目录 |
| `KUAW_HIDDEN` | 未设置 | 设为 `1` 时以隐藏窗口模式运行 GUI 自检（`--self-test`） |

### 1.2 出正式安装包（`kuaw release`）

```bash
kuaw release <应用目录> [--target macos|windows|linux|ios|android|all] [--arch x64|arm64|universal] [--ext sqlite,keychain,webview] [--out <目录>]
```

产物默认在 `/tmp/kuaw-build/dist/release/<名字>-<版本>/`，同目录的 `SHA256SUMS.txt` 列出每个文件的摘要，可以用 `shasum -c SHA256SUMS.txt` 校验。

| 平台 | 产物 | 要什么工具 |
| --- | --- | --- |
| `macos` | `<标题>.app` + `.dmg`。`--arch universal` 让一个包同时支持 Intel 和 Apple 芯片 | macOS 自带的 `codesign`、`hdiutil`。没有 `hdiutil` 时改出 `.app.tar.gz` |
| `windows` | 带图标、版本信息和高分屏清单的 `.exe` + `.zip`（只有 x64） | 不需要，macOS / Linux 上也能出 |
| `linux` | `.deb` + 解压即用的 `.tar.gz` | 不需要 |
| `ios` | `<标题>.xcframework` + `.zip` | 完整的 Xcode；或者用 `--prebuilt-ios` 给编好的 `libkuaw.a` |
| `android` | `.aar`（含 `KuawView.kt` 源码，拷进自己的工程一起编译） | `ANDROID_NDK_HOME`；或者用 `--prebuilt-android` 给编好的 arm64 `libkuaw.so` |

在 `package.json` 里写发布信息，全部可以不写：

```json
{
  "version": "1.2.0",
  "description": "一句话说明",
  "author": "Example Team <team@example.com>",
  "kuaw": {
    "title": "抓包工作台",
    "appId": "com.example.inspector",
    "icon": "assets/icon.png",
    "copyright": "Copyright (c) Example Team"
  }
}
```

| 字段 | 不写时 | 要求 |
| --- | --- | --- |
| `version` | `0.1.0` | `1.2.3` 或 `1.2.3-beta.1` |
| `kuaw.appId` | `dev.kuaw.<目录名>` | 倒过来的域名。发布后别改，系统靠它认出是同一个应用 |
| `kuaw.icon` | 自带的蓝色默认图标 | 正方形 PNG，8 位、非交错，边长 256～4096。建议 1024，各平台要的小尺寸会自动缩 |
| `kuaw.copyright` | `Copyright (c) <标题>` | |

几个容易撞的墙：

- **`.app` 发给别人打不开，提示"已损坏"或"无法验证开发者"**：默认是临时签名，只能在自己机器上开。要发出去必须设置 `KUAW_APPLE_SIGN_IDENTITY` 和 `KUAW_APPLE_NOTARY_PROFILE`。
- **`--target all` 会跳过 iOS / Android**：没有对应工具链时跳过并说明；单独点名 `--target android` 则直接报错，不会给你一个缺 `.so` 的包。
- **为什么没有 `.AppImage`**：它靠 `libfuse2`，而 Ubuntu 24.04 起默认不装，用户双击没有任何反应。用 `.deb` 或 `.tar.gz`。

## 2. `.vue` SFC 与 `.tsx` 同树混写

`kuaw` 基于官方 `@vue/runtime-core` `createRenderer` 构建，同一个 `createApp(App).mount()` 实例内可零成本混写 `.vue` 单文件组件与强类型 `.tsx` 函数组件：

- **注意**：`kuaw` 不使用浏览器 DOM/CSS 级联选择器，`.vue` 中的 `<style>` 标签不会生效，所有布局和视觉样式统一通过 **`class` 原子类** 或类型安全的 **`style` 对象** 编写，并由 C 微内核驻留为固定 48 字节的 `KStyle`。
- **VS Code 源码级调试**：在终端启动 `kuaw dev <目录>` 后，在 VS Code 按 `F5`（Attach `127.0.0.1:9229`），不仅可以在 `.ts` / `.tsx` 和 `<script setup>` 中命中断点，还能直接在 `.vue` 的 `<template>` 行上打断点；**断点挂起 JS 线程期间，C 主线程托管的窗口缩放、`<Split>` 分栏拖拽与 `<VirtualTable>` 2 万行滚动依然保持 120Hz 满帧响应**。

### 2.1 静态子树自动下沉（不用改代码）

`kuaw pack` / `build` / `release` 会把 `.vue` 模板里"结构写死、只有文字和样式会变"的一片，编译成一份蓝图：挂载时一条指令建好整片，更新时只比对变了的那几处。实测 100 张卡片（707 个原生节点）首帧指令从 `1927` 条降到 `128` 条；挂载耗时，卡片直接写在 `v-for` 里时从 `6.5 ms` 降到 `1.8 ms`，拆成组件时从 `11.4 ms` 降到 `5.4 ms`；带 `:class`、`:style` 的卡片从 `16.8 ms` 降到 `4.8 ms`。

```vue
<!-- 整张卡片收成 1 份蓝图，两处 {{ }} 和一处 :class 各占一个动态槽 -->
<View v-for="c in cards" :key="c.id" class="col gap-4 p-8 bg-panel">
  <View class="row justify-between"><Text class="text-muted">{{ c.name }}</Text><Text>实时</Text></View>
  <Text class="bold" :class="c.value > 99 ? 'text-accent' : ''">共 {{ c.value }} 条</Text>
  <Button>详情</Button>
</View>
```

一片里**每个**元素都满足下面几条才会下沉，有一处不满足就往里找更小的一片：

- 只有 `View`、`Text`、`Button`（大小写都行），至少 2 个、最多 256 个；自己写的同名组件不算。
- 除了 `class`、`:class`、`:style`，没有别的属性：指令、事件、`ref`、写死的 `style="…"`、`hover-class`、`active-class`、`aria-*` 都不行，图标这类组件也不行。所以卡片、列表收得多，工具栏这种到处是按钮和图标的界面基本收不了。
- **只有最外层例外**，可以写 `v-for`、`v-if` / `v-else-if` / `v-else` 和 `key`。里层的元素写了这些，整片就不收：节点数会变，没法当成固定的蓝图。
- 文字只写在 `Text` / `Button` 里，里面不再套标签。

最外层要挂 `@click` 或 `v-show` 时，把卡片抽成组件，写在使用它的地方：`<Card v-for="…" @click="…" />`。卡片内部照样整片下沉，透传进来的这几样照常生效。`kuaw dev` 不做下沉，断点和热更新不受影响；`.tsx` 也不做。

### 2.2 样式类拼错了，编译时就会说

```
src/App.vue:7:65 不认识的样式类 "undrline"
```

`kuaw dev`、`build`、`pack` 都会查模板里写死的 `class`、`hover-class` 和 `active-class`，只警告，不拦住编译。写在 `:class` 里的、`.tsx` 里的查不到，要等那块界面真的显示出来，控制台才会警告。

## 3. 内置原生组件参考（`@kuaw/vue`）

所有组件均从 `@kuaw/vue` 导出（在 `.vue` `<template>` 中无需显式 `import` 也可直接使用），共享基础属性 `BaseProps`（`key`、`ref`、`class`、`style`、`hoverClass`、`hoverStyle`、`activeClass`、`activeStyle`、`ariaLabel` / `aria-label`、`ariaHidden` / `aria-hidden`、`role`、`onClick`、`onContextmenu`、`onMouseenter`、`onMouseleave`、`onKeydown`、`onDrag`），且所有原生节点 `ref`（`NodeHandle`）均支持 `await el.measure()` 查询滚动修正后的视口包围盒。

| 组件 | 底层节点类型 | 核心属性与行为说明 |
| --- | --- | --- |
| `<View>` | `K_BOX` | Flexbox 容器（默认纵向 `col`）。支持 `selectable?: boolean`（整块容器子文本可划词选中）、`floating?: boolean`（`NF_FLOAT` 顶层绝对定位层）、`@drag`（一按下就拖，给滑块、分隔条用）、`draggable`（配合 `@drag`：移过 5 像素才算拖，这样的东西既能点又能拖；按 Esc 取消，`phase` 是 3）以及 `@file-drop` / `@file-drag-over` / `@file-drag-leave` 外部文件拖入事件。 |
| `<Text>` | `K_TEXT` | 系统文字引擎排版的文本（CoreText / DirectWrite / Pango / StaticLayout）。支持 `selectable?: boolean` 零控件开销鼠标拖选复制、多段插值自动合并、`wrap` 中英文折行、`ellipsis` 单行省略号及 `text-left` / `text-center` / `text-right` 水平对齐。 |
| `<RichText>` / `<Span>` | `K_TEXT` + `OP_SPANS` | 一段文字里混排颜色、底色、粗体、等宽，支持 `selectable?: boolean` 跨分段鼠标划词复制与 `maxChars?: number`（默认 `65536` UTF-16 字符安全截断保护，`:max-chars="0"` 可关闭）。属性：`text`、`spans`、`maxChars`；`<Span>` 有 `color`、`background-color`、`bold`、`mono`。见 [3.4](#34-富文本搜索高亮与代码着色) 与 [3.5](#35-静态文字划词复制与外部文件拖放)。 |
| `<Button>` | `K_BUTTON` | 原生自绘按钮（自带主题边框、底色与悬停/按下态反馈，支持 `hoverClass` 覆盖），文本默认水平垂直居中（可用 `text-left` / `text-right` 显式覆盖）。 |
| `<Input>` | `K_INPUT` | 共享系统原生输入控件（完美支持中文拼音组词 `seq/ack` 防吞字、撤销栈隔离与 Tab 焦点环）。属性：`v-model` / `modelValue`、`@enter="(v: string) => void"`、`placeholder`、`multiline`、`password`；模板 `ref`（`InputHandle`）提供 `focus()`、`blur()` 与 `measure()`。 |
| `<ScrollView>` | `K_SCROLL` | 双 Yoga 根通用滚动容器（内部纵向子项绝不被压缩，内置自绘可拖拽滚动条，支持桌面滚轮与移动端触屏嵌套触底冒泡）。属性：`scrollTop?: number`、`@scroll="(top: number) => void"`。 |
| `<Split>` | `K_SPLIT` | C 主线程 120Hz 可拖拽双栏容器。属性：`direction?: 'horizontal' \| 'vertical'`、`v-model:size`（`0`～`1` 之间是占比，如 `0.5` 对半，窗口变大小时两栏一起变；`1` 以上是像素，第一栏固定宽，适合侧栏）、`defaultSize`、`min`、`minSecond`、`barSize`、`persistKey?: string`（按 `horizontal` / `vertical` 独立记忆分栏比例并在重启首帧零闪烁恢复）、`persistApp?: string`。 |
| `<Overlay>` | `Teleport` + `NF_FLOAT` | 顶层浮动承载层（自动挂载至窗口根顶层，逃逸一切滚动/分栏裁剪并阻断下层 `<Split>` 误抢）。属性：`v-model:open`、`x`、`y`、`backdrop`（设为 `false` 时空白区点击穿透）、`backdropClass`、`closeOnBackdrop`、`closeOnEscape`、`transition`（默认没有，见 [3.3](#33-进出场动画与一次性动画)）、`duration`。 |
| `<Popover>` | `<Overlay>` + `CMD_RECT` | 锚定气泡浮层（自动测量触发器坐标并在靠近屏幕或移动端安全区边缘时自动翻转/夹紧）。属性：`v-model:open`、`placement`（`'bottom-start' \| 'bottom-end' \| 'top-start' \| 'top-end'`）、`offset`、`width`、`matchTriggerWidth`，含 `#trigger` 与默认插槽。 |
| `<Tooltip>` | `<Overlay>` + `CMD_RECT` | 悬停轻提示气泡（默认 `180 ms` 延迟，渲染于 `backdrop=false` 穿透层，绝不阻断底层按钮点击，靠近边缘或安全区自动翻转钳制）。属性：`content`、`#content` 插槽、`placement`（`'top' \| 'bottom' \| PopoverPlacement`）、`delay`、`offset`、`disabled`、`v-model:open`。 |
| `<Dialog>` | `<Overlay>` + `CMD_MODAL` | 微内核模态对话框（维护 LIFO 模态栈联动 `setModalRoot` / `CMD_MODAL = 12`，将 `Tab` / `Shift+Tab` 键盘焦点环严格锁死在对话框内部、自动聚焦首个 `<Input>`、关闭自动归还 `returnFocus`，并将读屏无障碍树隔离至当前模态框及模态内点开的 `<Select>` / `<Popover>` 浮层）。属性：`v-model:open`、`title`、`description`、`width`（默认 `420`，窄屏自动按安全区内缩）、`closeOnBackdrop`、`closeOnEscape`、`autoFocus`、`returnFocus`、`showClose`，含 `#header`、默认与 `#footer` 插槽。 |
| `<Select>` | `<Overlay>` + `CMD_RECT` | 强类型泛型下拉选择器（支持超长列表自动切换 `<ScrollView>` 与 LIFO 全键盘 `↑`/`↓`/`Enter`/`Escape` 导航）。属性：`v-model`、`options: readonly SelectOption<T>[]`、`placeholder`、`disabled`、`dropdownWidth`、`maxHeight`。 |
| `<Transition>` | `OP_ANIM` | 给里面那一个元素加进出场动画，也叫 `<KuawTransition>`。见 [3.3](#33-进出场动画与一次性动画)。 |
| `<Image>` | `K_IMAGE` + `OP_IMAGE` | 零第三方解码库膨胀、系统自带解码器解出的位图（Apple `ImageIO` / Win32 `WIC` / Linux `GdkPixbuf` `dlopen` / Android `BitmapFactory`）。支持本地文件路径（含 `file://`）、`data:image/...;base64,...` 与内存 `Uint8Array` / `ArrayBuffer`，O(1) 嗅探 PNG / JPEG / GIF / WebP / BMP / ICO 头部尺寸供 Yoga 按固有纵横比自动推导缺省宽或高（兼容 `max-w-*` 等比缩放与 `rounded-*` 圆角裁剪）。属性：`src`、`fit?: 'contain' \| 'cover' \| 'fill'`（默认 `'contain'`）、`alt`（非空映射为读屏 `AX_IMAGE`，缺省静默）、`intrinsicWidth`、`intrinsicHeight`。 |
| `<Svg>` | `K_SVG` | 三次贝塞尔矢量图（默认 `16×16` 且 `flexShrink=0` 防挤压，颜色自动跟随 `text-*` 与主题热切）。属性：`d`、`content`、`viewBox`、`strokeWidth`、`fill`、`stroke`、`evenOdd`。 |
| `<Icon>` | `K_SVG` | 零外部包体积的内置 24×24 工作台图标组件。内置 20 个强类型图标名：`search`、`play`、`pause`、`plus`、`trash`、`sun`、`moon`、`upload`、`download`、`copy`、`filter`、`activity`、`check`、`code`、`file`、`refresh`、`chevronDown`、`chevronUp`、`sliders`、`close`。 |
| `<VirtualList>` | `K_VLIST` | 插槽型虚拟列表（行内可放任意自定义组件）。属性：`items: readonly T[]`、`rowHeight: number`、`overscan?: number`（默认 `8`）。 |
| `<VirtualTable>` | `K_VLIST` + `OP_VDATA` | **C 主线程托管零白屏万行级数据表**。支持内置同步表头（`Column.title`）、首尾冻结列（`pinned: 'left' \| 'right'`，自带 `1px` 分隔竖线与 0 行重传横向平移 `v-model:column-offset`）、三态列排序（`sortable` / `@sort-change`）、120Hz 零行重传拖拽调列宽（`resizable` / `@column-resize`）、桌面级多行框选（`multi-select` / `v-model:selected-rows` / `@selection-change`，支持 `Click`、`Shift+Click` 连续区间与 `Mod+Click` 增删切换，排序时自动保持选中对象身份）以及 RFC 4180 CSV / TSV 格式化与剪贴板一键导出。 |
| `<WebView>` | `K_BOX` + `ext-webview` | **按需启用的系统原生 WebView 逃生舱**（需 `kuaw build/dev --ext webview`，未引用时 100% 摇树剥离 `+0 B`）。动态绑定系统内置 `WKWebView` / `WebView2` / `WebKitGTK 6.0`，跟随 `<Split>`、`<ScrollView>` 裁剪区与 `<Dialog>` 模态遮挡自动同步原生子视图位置与显隐。属性：`url`、`html`、`baseUrl`、`userAgent`、`initScript`、`@message`、`@load`、`@error`、`@title-change`；模板 `ref`（`WebViewHandle`）提供 `navigate`、`setHtml`、`evaluateJavaScript`、`postMessage`、`reload`、`goBack`、`goForward` 与 `inspect`。见 [6.6](#66-可选系统原生-webview-逃生舱--ext-webview-与-webview)。 |

### 3.1 `<VirtualTable>` 专业列定义与句柄（`VirtualTableHandle<T>`）

```ts
export interface Column<T> {
  title?: string;          // 提供 title 时自动渲染与数据列宽实时对齐的表头栏
  headerClass?: string;    // 表头附加样式（默认自动继承列上的 text-right / text-center）
  key?: keyof T & string;
  text?: (row: T, index: number) => string;
  width?: number;          // 固定列宽（DIP）；省略则自动占满剩余宽度（grow）
  minWidth?: number;       // 拖拽最小列宽（默认 40）
  maxWidth?: number;       // 拖拽最大列宽（默认 640）
  resizable?: boolean;     // 开启 120Hz 零 OP_ROWS 重传列宽拖拽（原地更新可变 sid）
  sortable?: boolean | ((a: T, b: T) => number); // 开启点击表头 asc ↑ → desc ↓ → null 三态排序
  pinned?: 'left' | 'right'; // 首尾冻结列，自动插入 1px 分隔竖线，横向列偏移时稳固贴边不动
  class?: string;
  cellClass?: (row: T, index: number) => string | undefined;
}

export interface VirtualTableHandle<T> {
  setRows(rows: readonly T[]): void;
  appendRows(rows: readonly T[]): void;
  updateRows(start: number, rows: readonly T[]): void;
  scrollTo(index: number): void;
  rowAt(index: number): T | undefined; // 读取当前视觉行号（含排序态）对应的数据项
  sortBy(column: number, order: 'asc' | 'desc' | null): void;
  setColumnWidth(column: number, width: number): void;
  columnWidth(column: number): number;
  setColumnOffset(offset: number): void; // 0 OP_ROWS 重传横向折叠前序非冻结列
  columnOffset(): number;
  selectedIndices(): number[];
  selectedItems(): T[];
  setSelection(indices: readonly number[]): void;
  selectAll(): void;
  clearSelection(): void;
  formatDelimited(format?: 'tsv' | 'csv', options?: { includeHeader?: boolean; allRows?: boolean }): string;
  copySelection(format?: 'tsv' | 'csv', options?: { includeHeader?: boolean; allRows?: boolean }): Promise<number>;
  readonly length: number;
}
```

### 3.2 零 C 膨胀矢量微图表（`@kuaw/charts`）

`@kuaw/charts` 将万级时序数据经 **LTTB（Largest-Triangle-Three-Buckets）** 保峰降采样后直接编译为 `<Svg>`（`K_SVG`）单调三次贝塞尔曲线或几何柱状路径，C 微内核 `0` 字节新增，颜色通过 `class="text-accent"` 等语义 Token 自动跟随主题零延迟热切：

```tsx
import { BarChart, lttbDownsample, Sparkline } from '@kuaw/charts';

// 传入 10,000+ 原始采样点亦会自动经 LTTB 保峰降采样至 maxPoints（默认 48 点）
<Sparkline data={latencies} width={108} height={20} smooth area={false} class="text-accent" ariaLabel="耗时趋势" />
<BarChart data={buckets} width={120} height={24} gap={2} class="text-ok" ariaLabel="吞吐分布" />
```

### 3.3 进出场动画与一次性动画

套一层 `<Transition>`，里面的 `v-if` / `v-show` 切换就带动画：

```vue
<Transition preset="slide-up">
  <View v-if="open" class="p-10 bg-panel"><Text>详情</Text></View>
</Transition>
```

| 属性 | 默认 | 说明 |
| --- | --- | --- |
| `preset` | `'fade'` | `fade` 淡入淡出、`scale` 放大进来、`slide-up` / `slide-down` / `slide-left` / `slide-right` 往那个方向滑进来、`collapse` 折叠面板（高度从 0 展开，下面的内容跟着让位） |
| `duration` / `delay` | `160` / `0` | 毫秒。进、退不一样长就写 `:duration="{ enter: 200, leave: 120 }"` |
| `easing` | `'ease-out'` | 还有 `linear`、`ease-in`、`ease-in-out`、`spring`（冲过头约 1% 再弹回来） |
| `enterFrom` / `enterTo` / `leaveFrom` / `leaveTo` | 来自 `preset` | 自己定起止值，可写 `opacity`、`x`、`y`、`scale`、`backgroundColor`、`width`、`height`。只写 `enterFrom` 就够了：进场从它回到原样，退场原路退回去 |
| `rotate` / `loop` / `alternate`（`animateNode` / `useAnimate`） | `0` / `false` | `rotate` 以节点中心顺时针旋转（度，纯合成零重排）；`loop: true` 与 `alternate: true` 在 C11 VSync 主线程无限循环/首尾往返呼吸（零 JS 唤醒）；全局可通过 `setMotionProfile('snappy' \| 'natural' \| 'off')` 切换动效节奏 |
| `appear` | `false` | 第一次渲染就在的内容也播进场 |
| `mode` | 同时进出 | `out-in` 旧的退完新的再进，`in-out` 反过来 |

还有 `@before-enter`、`@after-enter`、`@enter-cancelled`、`@before-leave`、`@after-leave`、`@leave-cancelled` 六个事件。

用之前要知道的几件事：

- **里面只能有一个元素**，和网页版 Vue 一样。
- **没有 CSS 类。** `name="fade"`、`enter-active-class`、`@enter` 这些从网页搬过来的写法不起作用，终端会提醒一次。
- **`x`、`y`、`scale` 不影响别人的位置**，`width`、`height` 会，每一帧都要重排。大面积的内容优先用前者。
- **退场从开始那一刻起就当它不在了**：点击穿过去，`Tab`、读屏也跳过它，画面播完才真的删。
- **动到一半又反过来**，会从当前位置接着走，不会跳。
- `<TransitionGroup>` 还没有动画，只保证内容能显示。

`<Dialog>`、`<Select>`、`<Popover>`、`<Tooltip>` 默认就有过渡（150 / 120 / 120 / 100 毫秒），用 `:transition="false"` 关掉，或者写预设名换一种。`<Dialog>` 关掉的瞬间焦点就还回去了，不等动画播完。

不是进出场，只想让某个东西动一下，用 `useAnimate()`：

```ts
import { useTemplateRef } from 'vue';
import { useAnimate, type NodeHandle } from '@kuaw/vue';

const box = useTemplateRef<NodeHandle>('box');
const animate = useAnimate();

await animate(box, { from: { x: -8 }, duration: 300, easing: 'spring' });      // 提交失败：抖一下
await animate(box, { from: { backgroundColor: '#fde047' }, duration: 600 });   // 收到新数据：闪一下底色再褪掉
await animate(box, { to: { scale: 1.1 }, hold: true });                        // 停在终点，不回来
animate.cancel(box);                                                           // 立刻回到样式本来的样子
```

等到的是 `true` 表示自然播完；`false` 表示被同一个元素上新的一段换掉了、被取消了，或者元素没了。

系统打开“减弱动态效果”后，上面这些全部直接到终点，事件和 `await` 照常来，不用另外判断。确实要播的加 `force: true`。

### 3.4 富文本、搜索高亮与代码着色

一段文字里要有几种颜色、粗细，用 `<RichText>` 套 `<Span>`：

```vue
<RichText class="wrap">
  状态 <Span bold color="#16a34a">正常</Span>，延迟 <Span mono background-color="#fde047">12ms</Span>
</RichText>
```

`<Span>` 可以一层套一层，里层没写的跟着外层走。外层是粗体、里面想变回常规，写 `:bold="false"`。颜色也能用 `class="text-accent bg-control"` 这种主题色，换主题时自动跟着变。`<Text>` 和 `<Button>` 里同样能放 `<Span>`。

文字和高亮位置是算出来的，用 `:text` 加 `:spans`：

```vue
<script setup lang="ts">
import { computed, ref } from 'vue'
import { highlightMatches } from '@kuaw/vue'

const log = ref('2026-12-25 ERROR 网关超时 error=502'), q = ref('error 超时')
const spans = computed(() => highlightMatches(log.value, q.value.split(' ')))
</script>
<template>
  <Input v-model="q" class="font-mono" />
  <RichText class="wrap" :text="log" :spans="spans" />
</template>
```

`spans` 是一个数组，每项 `{ start, end, color?, backgroundColor?, bold?, mono?, class?, style? }`。`start` 和 `end` 就是 JavaScript 字符串的下标，`indexOf`、正则的 `index` 可以直接填；几项重叠时，后面的盖过前面的。

两个现成的着色函数，返回值直接给 `:spans`：

| 函数 | 说明 |
| --- | --- |
| `highlightMatches(text, query, style?, options?)` | 找出关键词。`query` 是字符串或字符串数组，默认不分大小写（`{ caseSensitive: true }` 改掉，`maxMatches` 默认 `65536`），按原样匹配，不当正则。`style` 默认是主题强调色加淡黄底、粗体 |
| `highlightCode(text, lang, palette?, options?)` | 给代码着色。`lang` 是 `'json'`、`'http'`（请求或响应全文，正文是 JSON 也一起着色）或 `'log'`。`palette` 只写要改的颜色：`key`、`string`、`number`、`keyword`、`punctuation`、`method`、`ok`、`warn`、`error`、`muted`；`options.maxSpans` 默认 `65536`（超长报文可传如 `{ maxSpans: 16384 }` 封顶） |

代码面板一般这么写：`<RichText class="wrap font-mono" :text="body" :spans="spans" />`。`font-mono` 是等宽字体，`<Text>`、`<Input>` 也能用：macOS / iOS 用 SF Mono，Windows 用 Consolas，Linux 和 Android 用系统设的等宽字体。

用之前要知道的几件事：

- **`spans` 要放进 `computed`。** 直接在模板里写 `:spans="highlightCode(...)"`，组件每次更新都会重算一遍。单调无重叠词法分段走 O(N) 快速通道，48,000 段 JSON 编码约 10 毫秒；`<RichText>` 默认在 `MAX_RICH_TEXT_CHARS = 65536` 处按合法 UTF-16 代理对边界自动截断并附灰色提示（传 `:max-chars="0"` 或自行调用 `truncateRichText()` 可定制）。
- **`<Span>` 只管颜色、底色、粗细、等宽。** 字号、边距、点击事件都不生效；要点击就拆成几个 `<Text>` 放进 `row`。
- **`<RichText>` 里只能放文字和 `<Span>`。** 放 `<View>`、`<Icon>` 只会取里面的文字，终端会提醒。
- **底色块的圆角**只有 macOS、iOS、Windows 有，Linux 和 Android 是直角。

### 3.5 静态文字划词复制与外部文件拖放

给 `<Text>`、`<RichText>` 或外层容器（`<View>` / `<ScrollView>`）加上 `selectable`，即可在**不挂载任何原生编辑框（`+0 B` 节点开销）**的前提下开启桌面级鼠标划词复制：

```vue
<script setup lang="ts">
import { getSelectedText, RichText, ScrollView, Span, Text, useFileDrop, View, type FileDropEvent } from '@kuaw/vue'

// 1. 窗口级外部文件拖入监听（自动追踪悬停态、过滤扩展名，模态框开启时可暂停）
const { dragging } = useFileDrop(
  files => console.log('导入 JSON 文件:', files),
  { extensions: ['json'] },
)

// 2. 子区域独立拖放框（e.stopPropagation() 可阻断向祖先与窗口级 useFileDrop 冒泡）
function onZoneDrop(e: FileDropEvent) {
  e.stopPropagation()
  console.log('投放到专属区域:', e.x, e.y, e.paths)
}

// 3. 右键保留当前选区，可在上下文菜单中直接读取选中字符串
async function onMenu() {
  const picked = await getSelectedText()
  if (picked) console.log('当前划词选区:', picked)
}
</script>
<template>
  <ScrollView selectable class="col gap-8 p-12" @contextmenu="onMenu">
    <Text v-if="dragging" class="text-accent bold">松开鼠标即可导入 JSON</Text>
    <Text>trace_id_9001 状态正常 latency=4.2ms</Text>
    <RichText>网关 <Span bold background-color="#fef08a">告警峰值</Span> 正常</RichText>
    <View class="p-12 border-1 border-line rounded-6" @file-drop="onZoneDrop">
      <Text>专属文件投放区</Text>
    </View>
  </ScrollView>
</template>
```

交互细节与优先级规则：

- **容器级继承不吞控件**：在 `<View selectable>` 或 `<ScrollView selectable>` 内部，所有后代静态文本（含编译期下沉的静态蓝图文本）自动继承 `CUR_IBEAM` 光标与拖选能力，但内部的 `<Button>`、`@click` 可点容器、`<Input>`、滚动条与 `<Split>` 分隔条始终优先保留自身点击/拖拽与默认光标。
- **选词与快捷键**：支持按住拖拽逐字选中、**双击智能选词**（自动识别 ASCII 标识符 `[A-Za-z0-9_]`、连续中日韩词块、空白与标点/Emoji）、**三击全选当前文本块**、`Shift+Click` 扩选；无聚焦 `<Input>` 时按 `Mod+C` 由 C 微内核直接写入系统剪贴板（零跨线程往返）、`Mod+A` 全选当前块、`Escape` 清除选区（清除后 `Mod+C` 自动回落给业务 `useHotkey('Mod+C')`）。
- **模态防穿透**：`<Dialog>` 打开期间，拖放到模态框外部背景区域的外部文件会被微内核严格钳制在当前模态作用域内，不会误触发底层主界面的拖放区。

### 3.6 零默认膨胀跨平台基础组件库（`@kuaw/ui`）

> 长列表、表格这类整块内容还可以用 kuav 提前编译，首次显示约快 3 倍，见 [`packages/kuav-target`](../packages/kuav-target/README.md)。

`@kuaw/ui`（`packages/ui/`）在 `@kuaw/vue` 原语之上提供一套开箱即用、键盘可导航、读屏友好、支持子路径导入（`@kuaw/ui/forms`、`@kuaw/ui/feedback`、`@kuaw/ui/data` 等）且**默认零体积膨胀**（`"sideEffects": false` + 全量 `/* @__PURE__ */` 标记，仅引入 `<Badge>` 时打包增量 `< 2.5 KB`，未引用组件 100% 摇树剥离）的跨端组件与编程式反馈体系：

| 分组 | 组件和函数 |
| --- | --- |
| **主题、配置和图标** | `registerUiThemes()`（注入浅色/深色语义令牌）、`<UiConfigProvider>` + `useUiConfig()`（作用域尺寸与主题覆盖）、`<UiIcon name="…">`（内置 68+ 工作台图标 `UI_ICONS`）、`registerUiIcons()`（按需注册自定义 SVG 图标，配合 `CustomUiIcons` 模块类型扩展） |
| **展示与工作台数据** | `<Badge>`、`<Tag>`（可关闭/可选中标签）、`<DynamicTags>`（交互式动态标签组）、`<Avatar>`、`<Alert>`、`<Card>`（配 `<CardHeader>` `<CardTitle>` `<CardDescription>` `<CardContent>` `<CardFooter>`）、`<StatCard>`（KPI 指标卡）、`<Descriptions>` + `<DescriptionsItem>`（多列结构化键值详情，支持一键复制）、`<CodeBlock>`（原生语法高亮与一键复制代码框）、`<DiffView>` + `parseUnifiedDiff()`（单栏 Unified / 双栏 Split 代码差异对比、行内词级 LCS 高亮与上下文折叠）、`<Timeline>`、`<Steps>`、`<Empty>`、`<Kbd>`、`<Progress>`、`<Separator>`、`<Skeleton>`、`<Spinner>`、`<Accordion>`、`<Collapsible>` |
| **表单** | `<UiButton>`、`<ButtonGroup>`、`<UiSelect>`（遵循 UI 尺寸令牌的下拉选择）、`<Checkbox>`、`<Switch>`、`<RadioGroup>`、`<Slider>`、`<NumberInput>`、`<Textarea>`、`<InputGroup>`、`<Combobox>`、`<DatePicker>`、`<Calendar>`、`<Field>`、`<Label>` |
| **导航** | `<Tabs>`（配 `<TabsList>` `<TabsTrigger>` `<TabsContent>`）、`<SegmentedControl>`、`<Toggle>`、`<ToggleGroup>`、`<Breadcrumb>` |
| **弹层与编程式反馈** | `<DropdownMenu>`、`<ContextMenu>`、`<Popconfirm>`（行内气泡确认）、`<CommandPalette>`、`<Sheet>`、`<AlertDialog>`、`<DialogHost>` + `useDialog()`（Promise 化模态确认与输入）、`<NotificationHost>` + `useNotification()`（右上角富通知卡片）、`<LoadingBarHost>` + `useLoadingBar()`（顶边异步加载条）、`<ToastHost>` + `useToast()` + `useMessage()` |
| **数据表与列表** | `<DataTable>`（内置实时过滤与一键 CSV 复制的高阶虚拟表）、`<Tree>`、`<Sortable>`（拖着换顺序） |
| **停靠分屏与窗口** | `<DockArea>` + `<DockDropOverlay>` + `resolveDockDropZone()` + `dockMovePanel()`（递归分屏多标签面板组与五向拖拽停靠热区）、`<WindowTitlebar>`、`<WindowDragRegion>`、`<KeySequenceHud>`（按了前缀键之后，提示还能按什么） |

```vue
<script setup lang="ts">
import { ref } from 'vue'
import { View } from '@kuaw/vue'
import { Badge, CommandPalette, registerUiThemes, SegmentedControl, Switch, ToastHost, UiButton, useToast } from '@kuaw/ui'

registerUiThemes()
const mode = ref('split')
const followAgent = ref(true)
const paletteOpen = ref(false)
const toast = useToast()
</script>
<template>
  <View class="row items-center gap-8 p-10 bg-panel">
    <Badge tone="success">Agent Ready</Badge>
    <SegmentedControl v-model="mode" :options="[{ value: 'split', label: '分屏视图' }, { value: 'focus', label: '专注视图' }]" />
    <Switch v-model="followAgent" label="自动跟随告警窗格" />
    <UiButton variant="primary" icon="terminal" label="保存" @click="toast.success('已同步工作区配置')" />
    <CommandPalette v-model:open="paletteOpen" :items="[{ id: 'new-pane', label: '向右新建分屏', shortcut: 'Mod+D' }]" />
    <ToastHost />
  </View>
</template>
```

**选日期**用 `<DatePicker>`。值是 `"2026-12-28"` 这样的字符串，没选是空串。不用 `Date` 对象，是因为它带时区，存一趟再读回来可能差一天：

```vue
<script setup lang="ts">
import { ref } from 'vue'
import { DatePicker } from '@kuaw/ui'

const due = ref('')
const holidays = ['2026-10-01', '2026-10-02'] // 这几天不让选
</script>
<template>
  <DatePicker v-model="due" min="2026-01-01" :disabled-date="d => holidays.includes(d)" placeholder="截止日期" />
</template>
```

- 键盘：方向键挪一天或一周，PageUp / PageDown 翻月，回车选中，Esc 关掉。点顶上的“2026 年 12 月”可以直接跳年、跳月。
- 界面文字默认中文。引擎里没有 `Intl`，换语言要用 `labels` 自己给月份和星期；一周从星期日开始用 `:week-start="0"`。
- **还不支持**：选时间、一次选一段日期、在框里直接打字。

**拖着换顺序**（标签页、列表）用 `<Sortable>`：

```vue
<script setup lang="ts">
import { ref } from 'vue'
import { Text, View } from '@kuaw/vue'
import { moveItem, Sortable } from '@kuaw/ui'

const tabs = ref([{ id: 1, name: 'main.ts' }, { id: 2, name: 'App.vue' }, { id: 3, name: 'store.ts' }])
const open = (id: number) => console.log('打开', id)
</script>
<template>
  <Sortable direction="row" class="gap-4" :items="tabs" :item-key="t => t.id" @move="(from, to) => { tabs = moveItem(tabs, from, to) }">
    <template #default="{ item, dragging }">
      <View :class="`px-10 h-26 rounded-6 ${dragging ? 'bg-control' : ''}`" @click="open(item.id)"><Text>{{ item.name }}</Text></View>
    </template>
  </Sortable>
</template>
```

- 按住移过 5 像素才算拖，所以里面的点击、右键、关闭按钮都照常用。按 Esc 取消。拖的时候可以滚滚轮。
- `@move` 只在松手、顺序真的变了时来一次。你不改 `items`，它就自己回到原位。
- `item-key` 不能用下标：换了顺序下标就变，会认错东西。
- **还不支持**：触屏上拖（手指按住仍是滚动）；拖到边上自动滚；从一个列表拖到另一个。只用键盘的人拖不了，记得另给个办法，比如右键菜单里放“左移、右移”。

## 4. 原子样式类、`StyleProps` 与零重建主题系统

### 4.1 支持的原子类速查表（数值单位均为逻辑像素 DIP）

| 类别 | 原子类语法 | 等价 `StyleProps` 字段 |
| --- | --- | --- |
| **排向与弹性** | `row`、`col` / `column`、`wrap`、`grow` | `flexDirection`、`flexWrap`、`flexGrow` |
| **主轴对齐** | `justify-start`、`justify-center`、`justify-end`、`justify-between`、`justify-around`、`justify-evenly` | `justifyContent` |
| **交叉轴对齐** | `items-stretch`、`items-start`、`items-center`、`items-end` | `alignItems` |
| **尺寸约束** | `w-<n>`、`h-<n>`、`min-w-<n>`、`min-h-<n>`、`max-w-<n>`、`max-h-<n>`、`aspect-<比>`（`aspect-1.5` 或 `aspect-16/9`）、`gap-<n>` | `width`、`height`、`minWidth`、`minHeight`、`maxWidth`、`maxHeight`、`aspectRatio`、`gap` |
| **内外边距** | `p-<n>`、`px-<n>`、`py-<n>`、`pl/pr/pt/pb-<n>`；`m-<n>`、`mx-<n>`、`my-<n>`、`ml/mr/mt/mb-<n>`。外边距可以是负数，减号写最前面：`-mt-8` | `padding*`、`margin*` |
| **文字排版** | `text-<1..126>`（字号，默认 `13`）、`bold` / `font-normal`、`font-mono` / `mono`、`font-sans`、`ellipsis` / `truncate`、`text-left`、`text-center`、`text-right` | `fontSize`、`fontWeight`、`fontFamily`（`'sans'` / `'mono'`）、`textOverflow`、`textAlign` |
| **颜色与边框** | `bg-<color>`、`text-<color>`、`border`、`border-<0..255>`、`border-<color>`、`rounded-<0..255>` | `backgroundColor`、`color`、`borderWidth`、`borderColor`、`borderRadius` |
| **单边边框、单角圆角** | `border-<l/r/t/b/x/y>`（1 像素）、`border-b-2`；`rounded-t-8`（上面两角）、`rounded-tl-8`（左上角） | `borderBottomWidth` 等、`borderTopLeftRadius` 等 |
| **阴影** | `shadow-sm`、`shadow`、`shadow-md`、`shadow-lg`、`shadow-xl`、`shadow-2xl`、`shadow-none` | `boxShadow: { x, y, blur, color }` |
| **定位与层级** | `absolute`、`left/right/top/bottom-<n>`、`inset-<n>`，可以是负数：`-top-8`；`z-<n>`、`-z-1` | `position`、`left` 等、`zIndex` |
| **UI 线程平滑悬停与按压** | `hover-class="..."` / `hover-style="{...}"` / `active-class="..."` / `active-style="{...}"` | 由 C11 主线程在鼠标进出或按下松开时切换预驻留 `hsid` / `psid`，并以默认 `120 ms` 自动平滑插值色彩、支持半途反向折返（`setMotionProfile('off')` 或系统减弱动态效果时瞬切） |

容易踩的地方：

- 写在后面的盖掉前面的：`border-1 border-b-3` 是底边 3 像素、其余 1 像素；反过来写就四边都是 1 像素。
- `absolute` 的子节点不占位置，按父节点的边来摆，父节点不用另外写什么。伸到父节点外面的部分照样显示、照样能点（比如卡片右上角的红点）；父节点是 `<ScrollView>` 时外面的会被裁掉，也就点不到。伸出去的地方要有底色、边框、文字或 `@click` 才接得住点击，空白会漏给底下的东西。
- `z-<n>` 只在同一个父节点的子节点之间比。弹窗、下拉菜单用 `<Dialog>`、`<Select>`，它们本来就在最上层。
- 阴影画在框外面，父节点如果是 `<ScrollView>` 会被裁掉，给它留点内边距。底色半透明的框，阴影会从底下透出来。
- `<Image>` 的圆角要四个角一样；只圆其中几个角时按直角裁。

### 4.2 语义主题 Token 与零重建热切换

内置 `light` 与 `dark` 两套工作台主题色板，默认包含 8 个语义 Token：`text`、`muted`、`surface`、`panel`、`control`、`field`、`line`、`accent`。颜色值支持 `#rgb`、`#rrggbb`、`#rrggbbaa`、`transparent` 或任意主题 Token 名：

```ts
import { currentTheme, defineTheme, setTheme } from '@kuaw/vue';

// 扩展或覆盖自定义语义色
defineTheme('light', { ok: '#15803d', bad: '#dc2626', select: '#dbeafe' });
defineTheme('dark', { ok: '#4ade80', bad: '#f87171', select: '#1e3a5f' });

// 切换主题：只向 C 端重发受影响的 OP_DEFSTYLE，无需重建 Vue 组件树，macOS / Win11 标题栏自动同步深浅色
setTheme(currentTheme() === 'dark' ? 'light' : 'dark');
```

## 5. 跨平台响应式视口与移动端安全区（`useViewport()`）

C 微内核在窗口拉伸、高分屏 DPI 变化或移动端旋转/安全区变化时单点派发 `EV_VIEWPORT`，驱动 `@kuaw/vue` 的 `useViewport()` 组合式函数：

```ts
import { useViewport } from '@kuaw/vue';

const vp = useViewport();
// vp.width / vp.height : 当前逻辑宽高（DIP）
// vp.scale             : 物理像素密度（如 1 / 1.25 / 1.5 / 2 / 2.75 / 3）
// vp.insets            : { top, right, bottom, left }（灵动岛、状态栏挖孔、底部手势条安全区）
// vp.compact           : boolean（width < 680 DIP 窄屏紧凑态）
// vp.portrait          : boolean（height > width 竖屏态）
```

- **零代码安全区避让**：iOS（`safeAreaInsetsDidChange`）与 Android（`WindowInsets`）宿主已自动调用 `core_safe_insets` 为根容器 `1` 号节点注入四边安全区内边距，业务页面无需手写顶部刘海占位即可天然避让。
- **桌面与手机一套代码自适应**：推荐在 `vp.compact` 为 `true` 时为工具栏开启 `row wrap`，并将 `<Split>` 的 `:direction` 从 `'horizontal'` 切为 `'vertical'`。

### 5.1 跨平台快捷键与工作台键盘导航（`useHotkey()` + `InputHandle`）

C 微内核 `core_key` 统一处理 Tab 焦点环、输入法拼音组词期按键保护（拼音未上屏时绝不误触 `@enter` / `Escape` / `Tab`）与系统编辑框原生 `⌘A/C/V/X/Z`（或 `Ctrl+A/C/V/X/Z/Y`）放行，并将工作台快捷键通过 `EV_KEY` 派发给 `@kuaw/vue` 的 `useHotkey()`（组件卸载时自动清理）：

```ts
import { ref } from 'vue';
import { useHotkey, type InputHandle, type VirtualTableHandle } from '@kuaw/vue';

const searchInput = ref<InputHandle | null>(null);
const tableRef = ref<VirtualTableHandle<Row> | null>(null);

// Mod 自动在 macOS/iOS 映射 ⌘ Command，在 Windows/Linux/Android 映射 Ctrl；
// 无修饰符的 '/'、'ArrowDown' 等在 <Input> 获焦打字时自动静默，零输入干扰
useHotkey(['Mod+K', '/'], () => { void searchInput.value?.focus(); });
useHotkey('ArrowDown', () => { tableRef.value?.scrollTo(nextIndex); });
useHotkey('Escape', () => { clearSelection(); }, { allowInInput: true });
```

**安卓返回键**就是一次 `Escape`：`<Overlay>`、`<Dialog>`、`<Sheet>` 这些弹层会自己关掉，一次关一层；没有人接时应用退到后台，不销毁。自己写的页面要支持“返回上一页”，就用 `useHotkey('Escape', goBack, { enabled: () => stack.length > 0 })`。**`enabled` 不能省**：只要有人接了，系统就不会再退出，少了它用户在首页按返回会毫无反应。已经用 `kuaw eject` 导出过的工程，要把 `MainActivity.kt` 里的 `onBackPressed()` 改成 `kuawView.goBack()` 才生效。

### 5.2 多窗口（`<Window>`）

macOS、Windows、Linux 上，挂载一个 `<Window>` 就打开一个系统窗口，卸载就关掉。它写在模板哪里都行，不占位置；里面还是同一棵 Vue 组件树，`ref`、`Pinia`、`provide` 都直接能用。

```vue
<script setup lang="ts">
import { ref } from 'vue';
import { Button, Text, View, Window } from '@kuaw/vue'; // Window 要自己导入，不用的应用不会变大

const show = ref(false), count = ref(0);
</script>

<template>
  <View class="col p-16 gap-8">
    <Button @click="show = true">打开日志窗口</Button>
    <Window v-if="show" title="日志" :width="640" :height="400" class="col p-12" @close="show = false">
      <Text>两个窗口看到的是同一个数：{{ count }}</Text>
      <Button @click="count++">加一</Button>
    </Window>
  </View>
</template>
```

| 属性 / 事件 | 说明 |
| --- | --- |
| `title`、`width`、`height` | 标题和内容区大小（默认 640×480，不含标题栏）。打开之后再改，窗口跟着变；用户自己拖过的大小不会写回来 |
| `minWidth`、`minHeight` | 最小能缩到多小，不写是 160×100 |
| `v-model:open` | 不写：点关闭按钮就关。写了：开不开由它说了算，点关闭只发事件，适合先问“要不要保存” |
| `@close`、`@focus`、`@blur` | 用户点了关闭；键盘到了这个窗口、离开了这个窗口 |

**哪些东西各管各的**：`<Dialog>`、`<Select>` 这些弹层开在自己所在的窗口里，对话框只挡住自己的窗口；`useViewport()` 给的是组件所在窗口的大小和缩放；`useHotkey()` 只在组件所在的窗口里响，想到处都响就加 `{ global: true }`。`windowControl` 管的始终是主窗口，要操作组件所在的窗口用 `useWindow()`：

```ts
import { useWindow } from '@kuaw/vue';

const win = useWindow(); // 要在 setup 里调；用在主窗口里拿到的就是主窗口
await win.setBounds({ width: 800, height: 600 });
await win.setAlwaysOnTop(true);
```

**把面板搬到另一个窗口**：用 Vue 自带的 `<Teleport>` 换目标，不要用 `v-if` 在两边各写一份。`v-if` 会把面板销毁重建，终端里的画面、输入框里没提交的字都没了；`<Teleport>` 只是搬家。

```vue
<View :ref="el => (home = el)" class="col grow" />
<Window v-if="show" title="终端" @close="show = false">
  <View :ref="el => (away = el)" class="col grow" />
</Window>
<Teleport v-if="home" :to="show && away ? away : home">
  <Terminal :pane-id="id" class="grow" />
</Teleport>
```

- 关掉主窗口，整个应用就退出，其他窗口跟着关。
- 一个应用最多 64 个窗口。
- 手机上只有一个窗口，`<Window>` 不显示，控制台提醒一次。
- Linux 的 Wayland 桌面不许应用决定自己的窗口摆在哪，`setBounds` 里的 `x`、`y` 在那里不起作用。

## 6. 原生系统服务、扩展 SDK（`@kuaw/native`）与嵌入式 Web 标准网络栈

`kuaw` 将**框架无关的操作系统原生能力与扩展 SDK**独立封装在零 Vue 依赖的 **`@kuaw/native`** 包中（同时在 `@kuaw/vue` 中保留 100% 向后兼容重导出）：

- **分层职责清晰**：`.vue` / `.tsx` 视图层使用 `@kuaw/vue`（渲染器、原生组件与 `useViewport` / `useHotkey` / `useWindow` 等响应式生命周期组合式 API）与 `@kuaw/ui`；纯 TypeScript 业务领域层、持久化存储、CLI 工具或第三方扩展包可直接依赖 `@kuaw/native` 或其子路径（`@kuaw/native/fs`、`@kuaw/native/os`、`@kuaw/native/window`、`@kuaw/native/net`、`@kuaw/native/ext`、`@kuaw/native/pty`、`@kuaw/native/sqlite`、`@kuaw/native/keychain`、`@kuaw/native/wasm`、`@kuaw/native/webview`），彻底解耦 UI 框架与系统底座。
- **强类型用户扩展 SDK（`defineExtension`）**：基于 `@kuaw/native/ext` 的 `defineExtension(name, schema)`（配套 `encodeUtf8` / `decodeUtf8`），用户编写自定义 Rust / Go / Zig / C++ / C 动态插件或 `--ext ./my_ext.c` 静态扩展时，无需手写 JSON 序列化与事件分发胶水即可获得完整的同步/异步方法与事件类型推导。

### 6.1 嵌入式 Web 标准全局对象（开发态与单文件发布态 100% 同构）

在 `kuaw dev`（Node 24）与 `kuaw pack` / `kuaw build`（嵌入式 `QuickJS-NG`）下，以下 Web 标准 API 均可直接使用，**无需引入任何 polyfill 或第三方库**：

- **流式 `fetch(url, init)` / `ReadableStream<Uint8Array>` / `Headers` / `Response`**：底层走 `OP_CMD`（`CMD_HTTP_STREAM = 10` / `CMD_HTTP_ABORT = 11`）系统原生零缓冲流式传输（macOS / iOS `NSURLSessionDataDelegate` 实时分块、Windows `WinHttpQueryDataAvailable` 按包直推、Linux `libcurl` `CURLOPT_WRITEFUNCTION` / 纯 C11 10 态逐字节 RFC 9112 `KuawChunkDecoder`、Android `InputStream.read`），**响应头一到达立即兑现 `Response`**，通过 `res.body`（`ReadableStream<Uint8Array>`，完整支持 `getReader()`、`tee()`、`cancel()` 与 `for await`）增量吐出字节流；调用 `AbortController.abort()` 或提前 `break` 退出流消费循环时，立即触发 `CMD_HTTP_ABORT` 在操作系统层关闭套接字 / `WinHttpCloseHandle` / 中止 `libcurl` 会话。`Response` 同时完整支持 `await res.bytes()`、`await res.text()`、`await res.json()`、`await res.arrayBuffer()` 与 `res.clone()`。
- **同构流式协议解析器 `parseSse` 与 `parseNdjson<T>`（从 `@kuaw/vue` 或 `@kuaw/runtime` 导入）**：
  ```ts
  import { parseNdjson, parseSse } from '@kuaw/vue';

  const ac = new AbortController();
  const resp = await fetch(streamEndpoint, { signal: ac.signal });
  for await (const evt of parseSse(resp, { signal: ac.signal })) {
    // 跨 TCP 分片 3/4 字节中文 UTF-8 与 CRLF 边界零乱码拼接；支持 event / id / retry / 多行 data
    if (evt.event === 'done') break; // break 自动触发 reader.cancel() 并立即关闭底层原生连接
  }
  for await (const row of parseNdjson<{ seq: number; delta: string }>(ndjsonResp)) {
    console.log(row.seq, row.delta);
  }
  ```
- **`WebSocket`**：和浏览器里的用法一样，VueUse 的 `useWebSocket`（自带断线重连、心跳）这类库可以直接用。连接在后台线程，业务卡住也不丢消息。
  ```ts
  const ws = new WebSocket('wss://example.com/live', { protocols: ['v1'], headers: { Authorization: 'Bearer …' } }); // 第二个参数也可以像浏览器那样只写子协议
  ws.onmessage = e => { /* 文字是 string，二进制是 ArrayBuffer */ };
  ws.onerror = e => console.error((e as ErrorEvent).message); // 说得出原因，比如“服务端没有升级成 WebSocket，回的是 HTTP 403”
  ```
  和浏览器不同的地方：能带自己的请求头；二进制只给 `ArrayBuffer`，没有 `Blob`；一条消息最大 32 MB；不压缩。macOS、iOS、Windows 跟着系统代理走，Linux 只认 `https_proxy` 这类环境变量，而且只对 `wss://` 有效。macOS 和 iOS 用的是苹果自带的实现，服务端回的 `Connection` 头如果带了多个值（如 `keep-alive, Upgrade`）它会拒绝，要在服务端改。iOS 上架的应用默认只许 `wss://`。Linux 连 `wss://` 要系统装了 libcurl：`kuaw release` 出的 `.deb` 把它写成推荐安装，用 `apt` 装会一起装上，用 `dpkg -i` 不会。
- **`URL` 与 `URLSearchParams`**：支持 RFC 3986 相对路径解析、`origin` / `pathname` / `port` / `hash` 提取，以及 `url.searchParams` 与 `url.href` / `url.search` 实时双向联动。
- **`TextEncoder` / `TextDecoder`**（支持 `{ stream: true }` 跨分片多字节 UTF-8 状态保持续接）、**`btoa` / `atob`**（RFC 4648 Latin1 Base64 编解码，越界码点抛 `InvalidCharacterError`）、**`structuredClone`**（支持循环引用、`Map`、`Set`、`Date`、`RegExp`、`ArrayBuffer` 与 TypedArray 深拷贝）、**`performance.now()`**（高精度单调时钟）与 **`AbortController` / `AbortSignal`**。
- 若需直接调用底层回调式流通道或整包接口，也可从 `@kuaw/vue` 导入 `httpStream`、`httpAbort` 与 `httpRequest`。

### 6.2 动态窗口标题、剪贴板、原生菜单、单/多文件对话框与本地数据目录持久化

```ts
import {
  clipboard, fs, openFileDialog, openFilesDialog, saveFileDialog, setWindowBackdrop, setWindowTitle, showMenu,
} from '@kuaw/vue';

// 0. 动态更新原生窗口标题（macOS NSWindow / Win32 SetWindowTextW / Linux GtkWindow / Android Activity / 无头宿主）
await setWindowTitle('报文工作台 · 128/20,000 条');

// 1. UTF-8 系统剪贴板
await clipboard.writeText('curl -X POST /v1/query');
const clip = await clipboard.readText();

// 2. 系统原生弹出上下文菜单（macOS NSMenu / Win32 TrackPopupMenuEx / Linux GtkPopoverMenu / iOS ActionSheet / Android PopupMenu）
const picked = await showMenu([
  { id: 'copy', label: '复制载荷', shortcut: '⌘C' },
  { separator: true },
  { id: 'only-err', label: '仅看异常', checked: true },
  { id: 'export', label: '导出记录…', disabled: false },
], { x: 120, y: 80 });

// 3. 系统原生文件/目录打开框与多文件批量选择框（取消分别返回 null / []）
const oneFile = await openFileDialog({ title: '打开配置', extensions: ['json'] });
const dirPath = await openFileDialog({ title: '选择输出目录', directory: true });
const batchFiles = await openFilesDialog({ title: '批量导入抓包快照', extensions: ['json'] });

// 4. 跨平台应用数据目录与 UTF-8 文件持久化（macOS ~/Library/Application Support/<app>、Win %APPDATA%\<app>、Linux ~/.config/<app>）
const appData = fs.dataDir('my-workbench');
if (appData && fs.mkdir(appData)) {
  const prefsPath = `${appData}/prefs.json`;
  fs.writeText(prefsPath, JSON.stringify({ theme: 'dark', lastPick: oneFile ?? dirPath }, null, 2));
  if (fs.exists(prefsPath)) {
    const raw = fs.readText(prefsPath);
    void raw;
  }
}

// 5. 系统原生保存文件框与文件删除
const saveTo = await saveFileDialog({ title: '导出结果', defaultName: 'report.json', extensions: ['json'] });
if (saveTo) {
  fs.writeText(saveTo, JSON.stringify({ clip, picked, count: batchFiles.length }, null, 2));
  // 需要清理临时快照时可调用 fs.remove(path)
}

// 6. 窗口毛玻璃：'mica' | 'acrylic' | 'tabbed' | 'none'
const glass = await setWindowBackdrop('mica');
```

此外，M21 在六大原生宿主与 `kuaw dev` Node 宿主上统一补齐了日常文件系统、运行环境/纯路径工具、键值原子存储、双层协议白名单外链/本地文件定位、原生模态确认框与窗口进阶控制 API：

```ts
import {
  alertDialog, centerWindow, confirmDialog, createStorage,
  fs, notify, os, setWindowAlwaysOnTop, setWindowMinSize, shell,
} from '@kuaw/vue';

// 1. 增强文件系统（stat / listDir / rename / copyFile / writeAtomic 同目录临时文件原子落盘）
const dir = os.joinPath(fs.dataDir('my-workbench'), 'sessions');
fs.mkdir(dir);
fs.writeAtomic(os.joinPath(dir, 'layout.json'), JSON.stringify({ panes: 2 })); // 第三个参数传 true，文件就只有本人能读（createStorage 一直是这样）
const info = fs.stat(os.joinPath(dir, 'layout.json')); // { exists, isFile, isDir, size, mtimeMs }
const entries = fs.listDir(dir);                       // [{ name, isDir, isFile }, ...]

// 2. 跨平台 OS 环境与零 Node 依赖纯路径工具（QuickJS 单文件与 Node 开发态 100% 同构）
const envHome = os.homedir();
const sysInfo = os.info(); // { platform, arch, target, isDesktop, isMobile, sep, homedir, tmpdir, cwd, locale, hostname, pid }

// 3. 轻量 JSON 键值原子持久化存储
const store = createStorage<{ recentFiles: string[] }>('my-workbench', 'state.json');
store.set('recentFiles', [os.joinPath(envHome, 'notes.md')]);

// 4. JS + C 微内核双层协议白名单外链与本地文件管理器定位（仅放行 https://、http://、mailto:，严密拦截 javascript:/file:/data:）
if (shell.isSafeExternalUrl('https://github.com/uxiew/kuaw')) {
  await shell.openExternal('https://github.com/uxiew/kuaw');
}
await shell.revealItem(os.joinPath(dir, 'layout.json')); // macOS Finder 高亮 / Win Explorer /select / Linux 父目录定位

// 5. 系统原生模态警告框、确认框、通知、沉浸式标题栏/全屏与应用级角标/图标/音效/菜单（M21 & M24）
await setWindowMinSize(720, 480);
await centerWindow();
await setWindowAlwaysOnTop(false);
// 还支持 setWindowTitlebar('hiddenInset' | 'frameless' | 'default')、toggleWindowFullscreen()、getWindowState()、
// setAppBadge('3')、requestUserAttention(true)、setAppIcon(generateAppIconPngUri('blue-graphite'))、
// playSoundCue('ready', 0.7) 与 setAppMenu([...]) / onAppMenu(id => ...)
const confirmed = await confirmDialog('确定关闭当前活跃会话？', { title: '关闭确认', level: 'warning' });
if (confirmed) {
  await alertDialog('会话已归档保存', { title: '操作完成' });
  await notify('后台构建已完成', '耗时 2.4 秒');
}
void info; void entries; void sysInfo;
```

毛玻璃要两步：打开材质，再让最外层的底色带透明度（比如 `:class="glass ? 'bg-#ffffffb0' : 'bg-surface'"`）。底色不透明的话打开了也看不见。macOS 和 Windows 11 22H2 以上返回 `true`；老 Windows、Linux、手机上返回 `false`，这时别用透明底色。

### 6.3 系统状态栏托盘常驻、全局唤醒热键与跨重启窗口/`<Split>` 布局持久化

> **Linux 的托盘要看桌面有没有**：KDE、Xfce、Cinnamon、Ubuntu 自带；原版 GNOME（Debian、Fedora 默认）没有，要用户自己装 AppIndicator 扩展。没有时 `setTray()` 返回 `false`，点关闭就是正常退出，`closeToTray` 不用按平台关掉。返回 `false` 之后托盘才出现的（比如开机时应用比面板先启动），图标会自己补上。用 `.deb` 装的显示应用图标，直接运行的单文件显示标题第一个字。
> **Linux 的全局热键分两种桌面**：X11 上直接能用。Wayland 上程序不许自己抓键盘，要请桌面代劳：KDE 和 GNOME 48 起支持，第一次可能弹窗让用户确认，用户也能改成别的键，所以 `ready` 可能要等用户点完才有结果；别的桌面多半不支持，`ready` 返回 `false`，应用里要留一个不靠热键的入口。

```ts
import {
  flushPersistedState, quitApp, showWindow, toggleWindow,
  useGlobalHotkey, usePersistedState, useTray, useWindowPersist, windowControl,
} from '@kuaw/vue';

// 1. 自动持久化并跨进程重启恢复主窗口坐标、内容区逻辑尺寸与最大化状态（带多显示器防离屏钳制，移动端视口自动跳过）
useWindowPersist({ appName: 'my-workbench' });

// 2. 任意业务偏好跨重启响应式持久化（20 ms 防抖合并写入 fs.dataDir('my-workbench')/ui-state.json）
const dark = usePersistedState('theme:dark', false, { appName: 'my-workbench' });

// 3. 系统级全局唤醒热键（1..64 槽位，主窗口隐藏在系统托盘或失焦后台时仍可触发；组件卸载自动注销）
useGlobalHotkey('Mod+Shift+K', () => { void toggleWindow(); });

// 4. 响应式系统状态栏托盘图标、勾选菜单与关闭按钮隐藏至托盘拦截（closeToTray: true）
useTray(() => ({
  title: 'kuaw',
  tooltip: dark.value ? '工作台（深色模式）' : '工作台（后台常驻）',
  closeToTray: true,
  items: [
    { id: 'show', label: '显示主窗口', shortcut: 'Mod+Shift+K' },
    { separator: true },
    { id: 'dark', label: '深色主题', checked: dark.value },
    { separator: true },
    { id: 'quit', label: '彻底退出' },
  ],
  onActivate: () => { void showWindow(); },
  onMenu: id => {
    if (id === 'show') void showWindow();
    else if (id === 'dark') dark.value = !dark.value;
    else if (id === 'quit') { flushPersistedState('my-workbench'); void quitApp(); }
  },
}));

// 5. 编程式窗口几何与显隐控制（getBounds / setBounds / show / hide / toggle / minimize / maximize / restore / quit）
const bounds = await windowControl.getBounds();
if (bounds) await windowControl.setBounds({ width: Math.max(960, bounds.width), height: bounds.height });
```

### 6.4 多语言 `npm` 动态原生插件（Rust / Go / C++ / Zig / C）与内置 `sqlite` / `keychain` 引擎

默认标准档基底 `kuaw-stub-std-*`（`~2.0 MB`）已预编入 `sqlite`、`keychain`、`webview`、`K_SURFACE` 与动态插件加载器；极简裸核档 `--slim`（`kuaw-stub-*`，`~1.1 MB`）保持零可选库膨胀。除了内置引擎，任何能导出纯 C ABI（`kuaw_ext.h`，`KUAW_EXT_ABI_V1 = 1`）的语言（Rust `cdylib`、Go `c-shared`、C++20、Zig、C11）都可以像前端 npm 包一样发布预编译动态库（`.dylib` / `.dll` / `.so`），由业务前端 `npm install` 后在零编译器环境直接 `kuaw dev`、`kuaw pack`（以 `KUAWEXT1` + SHA-256 校验段封入单文件）与 `kuaw release`（macOS 自动签入 `.app/Contents/PlugIns/`）。所有异步插件方法自动在后台双线程 C Worker 池执行，UI 主线程 120Hz 滚动零阻塞：

```bash
# 一键生成带强类型 TS 包装、五平台交叉构建脚本与 GitHub Actions 发布流水线的多语言插件项目
kuaw plugin-init ./kuaw-plugin-cipher --lang rust   # 支持 --lang rust | go | cpp | zig | c
```

```ts
import {
  callExtension, hasExtension, keychain, listExtensionsAsync,
  onExtensionEvent, openDatabase, sqliteVersion,
} from '@kuaw/vue';

// 1. 标准档内置 SQLite 3.55.0 引擎（WAL 文件持久化、FTS5、JSON1、BigInt 精度与 KSQL 零拷贝 Uint8Array BLOB 视图）
if (hasExtension('sqlite')) {
  console.log('SQLite Engine:', sqliteVersion());
  const db = await openDatabase('./local-cache.db', { wal: true });
  await db.exec('CREATE TABLE IF NOT EXISTS snapshots (id INTEGER PRIMARY KEY, tag TEXT, raw BLOB)');
  await db.batch('INSERT OR REPLACE INTO snapshots(id, tag, raw) VALUES (?1, ?2, ?3)', [
    [1, 'v1', new Uint8Array([0x00, 0xff, 0x42])],
    [2, 'v2', new Uint8Array([0xde, 0xad, 0xbe, 0xef])],
  ]);
  const rows = await db.query<{ id: number; tag: string; raw: Uint8Array }>('SELECT id, tag, raw FROM snapshots');
  await db.close();
  void rows;
}

// 2. 标准档内置系统级凭据加密存储（macOS Keychain / Win32 DPAPI / Linux libsecret / 256-bit HMAC-SHA256 保险库）
await keychain.set('my-workbench', 'api-token', 'sk_live_secret');
const token = await keychain.get('my-workbench', 'api-token');
const rawSeed = await keychain.getBytes('my-workbench', 'binary-seed');
void token; void rawSeed;

// 3. 调用 npm 动态插件或静态 C11/C++20 插件（支持 ArrayBuffer 零拷贝直传、transfer:true 所有权移交与异步事件订阅）
const exts = await listExtensionsAsync(); // 返回 [{ name, version, dynamic, methods }, ...]
const off = onExtensionEvent('custom_cipher', (event, payload) => console.log(event, payload));
const input = new Uint8Array(65536);
const res = await callExtension('custom_cipher', 'xorTransform', '0x5a', { input, transfer: true });
off();
void exts; void res.buffer;
```

编写动态插件只需导出 `KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_entry(void)`，并在插件 `package.json` 声明 `"kuawPlugin"`（同时支持 `optionalDependencies` 平台子包与 `./prebuilds/<platform>/` 单包双模式）；若需把本地 `.c` / `.cpp` 源码直接静态编入单文件，仍可使用 `kuaw build --ext ./native/my_ext.c`。宿主退出时严格按注册逆序（LIFO）先执行完所有 `on_cleanup` 再卸载动态库句柄。插件给 JS 返回小数时别直接用 `printf("%f")`：在 Linux 的德语、法语系统上 1.5 会写成 `1,5`，JS 那边解析不了；改用整数（比如毫秒）或二进制缓冲。

### 6.5 单文件安全自更新（`@kuaw/updater` 与 `kuaw update-sign`）

桌面单文件应用发出去后，只需一个静态托管地址（GitHub Releases、对象存储或任意 HTTPS 静态目录）放 `latest.json` 与各平台单文件二进制，配合 `@kuaw/updater` 即可完成在线热升级，无需引入 Electron Squirrel 或 Sparkle，同时兼容零编译器 `kuaw pack` 与 `kuaw build --ext` 应用：

1. **生成一次 Ed25519 签名密钥对**（私钥 `0600` 妥善保存在发版机或 CI `KUAW_UPDATE_PRIVKEY`，32 字节公钥写进业务代码）：
   ```bash
   kuaw update-keygen --out ./keys
   # 产出 ./keys/kuaw-update.key（私钥种子，切勿入库）与 ./keys/kuaw-update.pub（64 位 hex 公钥）
   ```
2. **每次发版对多端二进制生成签名清单 `latest.json`**（支持传入目录或 `platform=file`，自动通过 `binary-audit` 识别 `macos-arm64`、`macos-x64`、Universal 通用二进制、`windows-x64`、`linux-x64`、`linux-arm64`）：
   ```bash
   kuaw update-sign \
     --update-version 1.2.0 \
     --app-id com.example.workbench \
     --key ./keys/kuaw-update.key \
     --base-url <静态发布目录URL> \
     --notes "修复代理规则导入性能" \
     --out ./site/latest.json \
     ./rel/MyApp.app ./rel/my-app-1.2.0-windows-x64.exe
   ```
   `site` 目录里就是要上传的全部文件。macOS 要把**整个 `.app`** 交给它：程序的签名认着 `Info.plist`，只换程序的话，更新后签名失效，版本号也停在旧的。交了 `.app`，变了的那几个文件会跟着一起换。
   其中 `.delta` 结尾的是**增量包**：用户只下变了的部分。改一行业务代码，实测 Kex 的 macOS 版从 2169 KB 降到 154 KB，Windows 从 2927 KB 降到 163 KB。
3. **在应用中接入响应式 `useUpdater()`（或命令式 `checkUpdate` / `downloadAndInstall`）**：
   ```vue
   <script setup lang="ts">
   import { Button, Text, View } from '@kuaw/vue'
   import { useUpdater } from '@kuaw/updater'

   const updater = useUpdater({
     manifestUrl: MANIFEST_URL,
     publicKey: '9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60',
     currentVersion: '1.1.0',
     appId: 'com.example.workbench',
   })
   </script>
   <template>
     <View class="row items-center gap-8">
       <Button @click="updater.check()">检查更新</Button>
       <Button v-if="updater.latest.value?.available" @click="updater.updateNow({ restart: true })">
         升级至 v{{ updater.latest.value.version }} 并重启
       </Button>
       <Text v-if="updater.downloading.value">
         下载中 {{ (updater.progress.value?.percent ?? 0).toFixed(1) }}%
       </Text>
       <Text v-if="updater.error.value" class="text-bad">{{ updater.error.value.code }}</Text>
     </View>
   </template>
   ```

增量包不用写代码，也不用管它成不成：

- **什么时候能用上**：新旧两版是同一版 kuaw 打出来的。换了 kuaw 版本、加了扩展，原生部分就变了，会自动改下整包，控制台有一行说明。
- **没传、传错、下坏了都不影响更新**，同样自动改下整包。拼出来的文件要和签过名的整包摘要一字不差才会用。
- 用 `kuaw pack` 或 `kuaw release` 出的程序才有。`kuaw build` 把业务代码编进了程序内部，没有能复用的部分。macOS 通用二进制（两种芯片合一）只能省一半左右，想省得多就按芯片分开发。
- **用 `.deb` 装的 Linux 版更新不了自己**：程序在 `/usr/bin`，普通用户写不进去，要走包管理器。解压 `.tar.gz` 用的可以。
- **开了单实例也能放心重启**：拉起新版本之前会先把锁放开，不会出现“新的以为旧的还在，自己退了”。
- 想知道这次有没有用上，看 `downloadUpdate()` 返回的 `downloaded`，比 `size` 小就是用上了。

安全边界与宿主替换行为：

- **先验签，再拉二进制**：客户端拿到 `latest.json` 后先用内置 RFC 8032 / ZIP-215 Ed25519 校验 `kuaw-update-v1` 域隔离签名记录（同时锁死 `appId`、`version`、`platform`、`size`、`sha256`，拒绝非规范曲线点与 `S >= L` 可延展签名）并校验 SemVer 2.0.0 严格高于 `currentVersion`；清单被篡改、跨应用重放或降级时立即抛 `UpdaterError`，**不会向二进制下载地址发出哪怕 1 个字节的请求**。
- **流式增量 SHA-256 与体积硬上限**：下载过程走原生流式 `fetch`，边写同卷临时文件 `.kuaw-upd-<pid>.tmp`（利用 `@kuaw/vue` / `@kuaw/runtime` 导出的二进制 `fs.writeBytes` / `fs.readBytes`）边增量计算 FIPS 180-4 SHA-256；一旦响应字节超过已签名 `size` 立即中止流并清理残留文件，杜绝磁盘打满攻击。
- **跨平台原子自替换与 `kuaw dev` 护栏**：macOS 与 Linux 采用同目录新建临时 inode + 原子 `rename` 覆盖原路径（不原地覆写运行中 vnode，规避 Linux `ETXTBSY` 与 Apple Silicon `amfid` 代码签名页缓存 `SIGKILL`）；Windows 利用运行中 `.exe` 允许目录项改名的机制，经 `MoveFileExW` 将当前程序移至 `<exe>.old`、移入新 `.exe`（第二步失败自动回滚 `.old`），新进程启动时静默清理 `<exe>.old`。在 `kuaw dev` 开发模式下，`getExecutablePath()` 默认返回空串（除非显式指定 `KUAW_UPDATER_EXE`），从根源防止误替换宿主机 `node`。

### 6.6 可选系统原生 WebView 逃生舱（`--ext webview` 与 `<WebView>`）

常规高密桌面与移动界面一律使用原生 `<View>` / `<Text>` / `<RichText>` / `<VirtualTable>`；仅当业务必须内嵌**第三方 OAuth 2.0 授权登录页、扫码/人机验证页或富 HTML 预览**时，才在 `package.json` 的 `kuaw.extensions` 中加入 `"webview"`（或传 `kuaw dev --ext webview` / `kuaw build --ext webview`）。未启用该扩展的应用不编入任何 WebView C 代码，未 `import { WebView }` 的 JS 包 `100%` 摇树消除（默认单文件与 `kuaw-stub-*` 严格 **`+0 B`**）：

```vue
<script setup lang="ts">
import { ref } from 'vue'
import { Button, Split, Text, View, WebView, type WebViewHandle } from '@kuaw/vue'

const wvRef = ref<WebViewHandle | null>(null)
const authUrl = ref('https://example.com/oauth/authorize') // 换成你的授权地址
const pageTitle = ref('等待授权…')

async function onPageMessage(raw: string) {
  const msg = JSON.parse(raw)
  if (msg.step === 'consent-ready') {
    // 宿主 -> 网页双向通信（网页通过 window.kuaw.onMessage(fn) 或 'kuaw-message' 事件接收）
    await wvRef.value?.postMessage({ nonce: 'challenge-2026' })
  }
}

async function readHeading() {
  const heading = await wvRef.value?.evaluateJavaScript<string>('document.querySelector("h1")?.textContent ?? ""')
  console.log('页面标题元素:', heading)
}
</script>

<template>
  <Split class="grow" :default-size="220">
    <View class="col p-10 gap-8 bg-panel">
      <Text class="bold">{{ pageTitle }}</Text>
      <Button @click="readHeading">读取 DOM 标题</Button>
      <Button @click="wvRef?.reload()">刷新页面</Button>
    </View>
    <WebView
      ref="wvRef"
      class="grow"
      :url="authUrl"
      user-agent="MyWorkbench/2.3"
      init-script="window.__workbenchBridge = true;"
      @message="onPageMessage"
      @title-change="t => (pageTitle = t)"
    />
  </Split>
</template>
```

网页侧内置统一桥接对象 `window.kuaw`（在 `DocumentStart` 阶段早于页面脚本与 `initScript` 注入）：

- **网页发往宿主**：调用 `window.kuaw.postMessage(payload)`（对象会自动序列化为字符串，触发 `<WebView @message="(data, ev) => ...">`）。
- **宿主发往网页**：调用 `await wvRef.value.postMessage(data)`，网页可通过 `const off = window.kuaw.onMessage(raw => ...)` 或 `window.addEventListener('kuaw-message', e => console.log(e.data))` 订阅。收到的都是字符串，发的是对象时要自己 `JSON.parse`。
- **原生层叠与裁剪边界**：系统 WebView 是挂载在五端宿主上的真实 OS 子视图（macOS / iOS `WKWebView` + 裁剪容器 `NSView`/`UIView`、Windows `WebView2` 子 `HWND` + `SetWindowRgn`、Linux `WebKitGTK 6.0` + `GtkFixed`、Android `android.webkit.WebView` + `FrameLayout` `clipChildren` 容器；Apple 端设置 `KUAW_WEBVIEW_EPHEMERAL=1` 或处于只读受限容器时自动切换内存级 `nonPersistentDataStore`）。UI 主线程在每次布局、`<Split>` 拖拽、`<ScrollView>` 滚动与 `<Dialog>` 模态栈变化后自动同步裁剪框与显隐：当顶层 `<Dialog>` 打开遮挡背景时，背景 `<WebView>` 自动隐藏防触摸穿透，而放在 `<Dialog>` 内部的 `<WebView>` 正常放行显示。由于启用了原生 C 扩展，打包发布时需使用 `kuaw build --ext webview`（移动端使用 `kuaw eject --ext webview` 或 `kuaw release --ext webview`），`kuaw pack` 会主动拦截并给出明确提示。

#### 换成 Chromium 或 Servo

系统内核在各平台表现不一致时，可以装一个外挂内核，业务代码不用改：

| `backend` | 用哪个内核 | 怎么装 |
| --- | --- | --- |
| 不写，或 `auto` | 装了 CEF 就用 CEF，否则用系统的 | |
| `system` | 固定用系统的 | |
| `cef` | Chromium，三端桌面表现一致，安装包约多 200～300 MB | [`@kuaw-ext/webview-cef`](../packages/ext-webview-cef/README.md) |
| `servo` | Servo，实验性质 | [`@kuaw-ext/webview-servo`](../packages/ext-webview-servo/README.md) |

点名要的内核用不了时，会触发 `@error` 并说明原因，不会悄悄换成别的。iOS 和 Android 上这个属性不起作用，永远用系统内核。

### 6.7 移动端独立上架壳工程（`kuaw eject`）与软键盘避让 / 生命周期 / 系统分享

1. **导出与增量同步 iOS / Android 上架壳工程（`kuaw eject`）**：

```bash
# 同时导出 ios/（Xcode 工程）与 android/（Android Studio / Gradle Kotlin DSL 工程）
kuaw eject ./my-app

# 仅导出单平台（支持位置简写、逗号分隔 --ext 静态扩展与自定义 .c/.cpp 插件源码舞台化）
kuaw eject ios ./my-app --ext sqlite,webview
kuaw eject android ./my-app --ext sqlite,keychain,webview

# 业务 .vue/.tsx 修改后仅刷新打包载荷与微内核库，不覆盖已手改的证书签名、Info.plist 或 AndroidManifest.xml
kuaw eject ./my-app --sync
```

- **iOS 壳工程（`ios/`）**：自动生成确定性 `<ProjectName>.xcodeproj/project.pbxproj`、共享 `xcscheme`、`AppDelegate` / `SceneDelegate`、`LaunchScreen.storyboard`、符合 App Store 必填原因 API 规范的 `PrivacyInfo.xcprivacy`（`35F9.1` 与 `C617.1`，规避 `ITMS-91053`）、24 位无透明通道 `1024×1024` 商店主图标（`colorType = 2`，规避 `ITMS-90717`）及 `Frameworks/KuawCore.xcframework`（无 Xcode `iphoneos` SDK 的机器可先导出壳工程或传 `--prebuilt-ios`，后续执行 `node ios/scripts/sync-bundle.mjs` 补齐）；运行时自动初始化可写沙盒 `KUAW_DATA_DIR`（`NSApplicationSupportDirectory`）并以原生 `NSURLSessionDataDelegate` 承载流式 `fetch()`。
- **Android 壳工程（`android/`）**：默认配置 `compileSdk = 35`、`minSdk = 24`、`targetSdk = 35`、`abiFilters = ["arm64-v8a"]`、`useLegacyPackaging = false`、`android:extractNativeLibs="false"`（满足 Android 15+ `16 KB` 内存页设备与 Google Play 上架要求）、`android:windowSoftInputMode="adjustResize"` 以及内置零 AndroidX 依赖的只读文件分享 `dev.kuaw.KuawFileProvider`（`${applicationId}.kuaw.fileprovider`，仅暴露应用私有沙盒与系统临时目录文件，规避 Android 7.0+ `FileUriExposedException`）；本机已设 `ANDROID_NDK_HOME`（或传 `--prebuilt-android`）时直接写入审计通过的 `app/src/main/jniLibs/arm64-v8a/libkuaw.so`，未设 NDK 时自动启用内置 `app/src/main/cpp/CMakeLists.txt` 源码构建。

2. **软键盘避让（`useViewport().keyboardHeight`）、前后台生命周期（`useAppLifecycle`）与系统原生分享（`share`）**：

```vue
<script setup lang="ts">
import { ref } from 'vue'
import { Button, Input, ScrollView, share, Text, useAppLifecycle, useViewport, View } from '@kuaw/vue'

const vp = useViewport()
const note = ref('')
const life = useAppLifecycle(ev => {
  if (ev.isMemoryWarning) console.log('收到系统低内存告警，可释放非必要缓存')
})

async function onShare() {
  const res = await share({
    title: '巡检报告',
    text: `当前状态：${life.state}\n备注：${note.value}`,
    files: ['/tmp/report.json'],
  })
  console.log('分享完成:', res.shared, res.activity)
}
</script>

<template>
  <View class="col grow">
    <Text>{{ `前后台=${life.state} 软键盘=${vp.keyboardOpen ? vp.keyboardHeight : 0} DIP` }}</Text>
    <!-- 软键盘弹出或输入框切换焦点时，C 微内核自动滚动祖先 ScrollView 使活跃 Input 保持在键盘上方 12 DIP -->
    <ScrollView class="col grow p-12 gap-12">
      <View class="h-520 bg-panel rounded-8" />
      <Input v-model="note" class="h-44 px-10 border-1 border-line rounded-6" placeholder="底部备注（弹键盘自动上推）" />
      <Button @click="onShare">调用系统分享面板</Button>
    </ScrollView>
  </View>
</template>
```

### 6.8 原生伪终端与编程智能体协作引擎（`--ext pty`、`kex` CLI 与轻量示例）

通过 `kuaw dev --ext pty` 或 `kuaw build --ext pty`（默认不传时单文件与 `kuaw-stub-*` 严格 **`+0 B`**），`kuaw` 可按需静态编入伪终端与多智能体控制引擎 `native/ext/pty/`：

> 编这个扩展需要 `zig 0.17`（在 macOS 上编 macOS 版也要），因为终端引擎 libghostty-vt 是用 zig 写的。每个平台第一次编要等两分钟左右：先下载约 10 MB 源码，编好后缓存在构建目录里，以后直接复用。单文件约增加 0.9 MB（macOS）或 1.5 MB（Linux、Windows）。

- **跨平台零外部库 PTY 后端**：macOS / Linux 直接基于标准 libc `posix_openpt` + `O_NONBLOCK` `poll` + `fork/setsid/TIOCSCTTY`（`0` `-lutil` 依赖）；Windows 运行时从 `kernel32.dll` 动态解析 `CreatePseudoConsole` / `ResizePseudoConsole`（`ConPTY`，`0` 额外 DLL 导入）。
- **终端屏幕与编程智能体状态**：解析、屏幕和回滚由 Ghostty 的 libghostty-vt 负责（`vim` / `htop` / `lazygit` / `claude` / `codex` 等全屏程序都能跑），支持改宽度后重新折行、组合 Emoji、kitty 键盘协议、同步刷新（`?2026`，避免看到半帧）；macOS / Linux 上静置 1 秒后自动压缩回滚历史。在它之上提供 16 主题索引色 + 256 色 + 24-bit 真彩行快照、回滚全文检索，以及 OSC `0/2`（标题）、`7`（当前目录 + 纯 C11 `.git/HEAD` 分支名免子进程检测）、`9` / `777`（桌面提醒）、`9;4`（任务进度条）、`52`（焦点窗格门控安全剪贴板）、`133`（64 槽提示符虚拟行索引支持 `Mod+ArrowUp/Down` 跳转，`133;A` 自动清除 `working`/`blocked` 且保留 `done`/`error`）、`7577`（程序上报重启后怎么把它带回来，见下面的“重启后接着跑”）与 **`OSC 7501` rev 0.4**（冒号键值 `state=idle|working|done|blocked|error`、`kind=permission|question|auth`、Base64 `title`/`msg` 与 `ESC ] 7501 ; ? ST` 能力握手回写）。只认标准写法：早期版本额外支持的分号写法（`state=…;agent=…;msg=明文`）已去掉，写错了会被整条忽略，不会报错；脚本里建议直接用 `kex agent`。
- **本地回环控制服务与 `rex` / `kex` 多智能体 CLI**：启动首个终端窗格时自动在 `127.0.0.1` 随机空闲端口拉起 256-bit CSPRNG Bearer Token 认证控制服务（`<KUAW_NEX_HOME>/server.json` 权限严格锁为 `0600`），并向每个 PTY 子进程注入 `REX_BLOCK`、`REX_SERVER`、`REX_BIN_DIR`、`OSC7577_TOKEN`、`KUAW_NEX_HOME`、`KUAW_NEX_PANE_ID`、`KUAW_NEX_SESSION_ID` 与 `<KUAW_NEX_HOME>/bin`（`PATH` 前置），使终端内运行的脚本或 AI 编程智能体可直接编排三级 `Session -> Window -> Block` 拓扑：

```bash
kex whoami                                        # 查看当前所在窗格 ID、会话、CWD 与 Git 分支
kex ls                                            # 列出所有活跃窗格、运行进程与智能体状态
PANE=$(kex run --split right -- "npm test")       # 在右侧自动切出新分屏运行测试并拿到窗格编号
kex send --pane "$PANE" --submit "echo done"      # 向指定分屏发送指令并回车提交
kex send-key --pane "$PANE" Ctrl+C                # 发送命名控制键序列
kex wait --pane "$PANE" --pattern "done" --idle-ms 300 --timeout-ms 10000
kex capture --pane "$PANE" --lines 50 --trim      # 抓取终端屏幕与历史回滚纯文本输出
kex agent --state attention --agent claude --msg "等待确认数据库迁移方案"
kex close --pane "$PANE"                          # 任务完成后关闭协作分屏并自动回收工作台布局树
```

把窗格显示到界面上用 `<Terminal>`：

```vue
<script setup lang="ts">
import { onMounted, ref } from 'vue';
import { pty, Terminal } from '@kuaw/vue';

const pane = ref(0);
onMounted(async () => { pane.value = (await pty.spawn({ cwd: '/tmp' })).id; });
</script>

<template>
  <Terminal v-if="pane" :pane-id="pane" class="grow" autofocus :font-size="13" />
</template>
```

- 屏幕、键盘、输入法、鼠标、选字和滚动都在 C 里处理，不经过 JS，刷屏时界面照样流畅。显示着的窗格不再发 `dirty` 事件；标题、目录、智能体状态仍通过 `meta` 和 `alert` 事件通知。
- 行列数按节点大小自动算，不用自己调 `pty.resize()`。
- 复制粘贴：macOS 是 `⌘C` / `⌘V`，Windows 和 Linux 是 `Ctrl+Shift+C` / `V`，因为终端里 `Ctrl+C` 要留给中断程序。同样的道理，后两个系统上应用自己的快捷键要以 `Ctrl+Shift` 开头；想用别的（比如 `F11`、`Ctrl+,`），写进 `:app-keys="['F11', 'Ctrl+,']"`，不写就会发给终端里的程序，应用收不到。
- 几个终端并排时，给没焦点的加 `:dim="0.4"` 压暗。别自己在上面叠半透明的 `<View floating>`：有底色的浮动框会拦住点击，压暗的那个就点不动了。
- 配色用 `theme`，前缀键用 `leader="Ctrl+B"`：按下前缀键后，后面的按键从 `@keydown` 交给应用，处理完调组件的 `resumeKeys()` 还回去。忘了还的话，终端看起来像是打不了字。
- 其他操作在 `pty` 上：`pty.scroll()`、`pty.find()`、`pty.selection()`。

重启后接着跑程序（macOS / Linux；Windows 上 `foreground` 一直是 `null`）：

```ts
// 记下来：标题、目录、前台程序一变就会来 meta 事件，这时取一次存盘
const [p] = await pty.list();
p.foreground; // { pid, argv: ['htop', '-d', '10'], cwd: '/tmp', wrapped: false, report: null }

// 下次启动时
await pty.spawn({ cwd: '/tmp', typeAtPrompt: 'htop -d 10' });
```

- `typeAtPrompt` 会等 shell 出现提示符再敲，所以启动脚本里有提问也不会被答掉，用户的别名、函数、环境变量都有效，程序退出后还留在 shell 里。用 `cmd` 的话这些都没有。
- **拼命令时每个参数都要自己加引号**，参数里的 `$(…)`、`;` 会被 shell 当真。也别什么都重跑：`rm`、`git push` 这种跑第二遍会出事，只放行你认得的程序。
- `wrapped` 为真时别重跑：它外面还套着沙箱之类的程序，单独跑等于脱掉那一层。
- `report` 是程序自己用 [OSC 7577](https://www.superlogical.com/rex/docs/build/program-resume) 报的恢复命令。只收签名正确、一分钟以内、来自当前前台程序的；`cat` 一个藏了这种序列的文件不会有任何效果。以 root 运行时一律不收。

约 120 行的最小接入示例见仓内 **`examples/pty-mini/`**（`pnpm dev:pty` / `pnpm build:pty:macos`）；完整生产级原生终端与多智能体工作台见独立仓库 [**`uxiew/kex`**](https://github.com/uxiew/kex)（集成三级 `Session -> Window -> Block` 拓扑持久化恢复、15 套程序化应用图标、7 种合成耳标音效、10 套内置配色及 4 种外部终端配色文件一键导入）。

### 6.9 启动：单实例、自定义链接、开机自启

在 `package.json` 里开，不用写代码：

```json
{ "kuaw": { "appId": "com.example.kex", "singleInstance": true, "protocols": ["kex"] } }
```

- **`singleInstance`**：只许开一个。再双击一次，已经开着的窗口会到前面来，新的那个在开窗口之前就退出（实测 10 毫秒左右），不会闪一下。
- **`protocols`**：点 `kex://…` 这样的链接就打开应用。配了它就默认单实例，不然点一次链接多开一个。

应用每被打开一次，`onLaunch` 就调一次，包括第一次：

```ts
import { onLaunch, autoLaunch, windowControl } from '@kuaw/vue';

onLaunch(({ args, urls, cwd, first, atLogin }) => {
  for (const u of urls) open(new URL(u));        // kex://open?id=1
  if (atLogin) void windowControl.hide();        // 开机带起来的，先待在托盘里
});
await autoLaunch.set(true);                      // 开机自启。返回 'on' | 'off' | 'blocked' | 'unsupported'
```

- **链接谁都能发**，网页上一个 `<a href="kex://delete?id=1">` 就能把参数送进来。要当成不可信的输入：先核对，会改数据的操作先问用户。
- **`blocked`** 是登记了、但用户在系统设置（Windows 是任务管理器）里关着，程序改不了，只能请他自己去打开。
- **`kuaw dev` 里这三样都不生效**，要用 `kuaw build` 或 `kuaw release` 出来的程序试。
- 各平台什么时候认得自定义链接：macOS 要打成 `.app`；Linux 要装 `.deb`；Windows 没有安装步骤，程序第一次运行时自己登记。开机自启在 macOS 上也要打成 `.app`。

### 6.10 安卓应用：一条命令出包，加自己的清单和 Kotlin 代码（`kuaw apk`）

```bash
kuaw apk ./my-app          # 出签名 .apk，打印文件在哪
kuaw apk ./my-app --run    # 再装到插着的手机上并打开
```

电脑上要有 Android Studio（自带 Java 和 Kotlin 编译器）和 Android SDK 34 以上，**不用 Gradle**。没有 NDK（编 C 代码的工具）的话，macOS 上会自动下载要用的约 130 MB，只下一次；其他系统要自己装好。首次出包十几秒，之后只改界面的话约 2 秒。

出完会检查成品，有一条不对就报错，不给你文件。查的都是“装得上、一打开就闪退”的问题，比如依赖了手机上没有的库、没按 16 KB 对齐、Kotlin 里声明的方法在 C 里没有。

**换了签名密钥就不能覆盖安装**，只能先卸载，应用数据也跟着没了。所以正式发布前先用 `KUAW_ANDROID_KEYSTORE` 定好密钥，并备份。

#### 加权限、组件、图标和第三方库

在 `package.json` 旁边建一个 `android-overlay/` 目录，要什么放什么，都不是必需的：

| 放什么 | 作用 |
| --- | --- |
| `AndroidManifest.xml` | 普通的安卓清单，只写你要加的。`<application>` 外面的（权限等）和里面的（组件等）各归各位，写在 `<application>` 标签上的属性会覆盖默认值 |
| `java/` | Kotlin 或 Java 代码，按包名分目录 |
| `res/`、`assets/` | 资源，同名的会盖掉默认的，比如图标 |
| `proguard-rules.pro` | 只被反射或 C 代码按名字用到的类要写进来，不然会被当成没用的删掉 |

```json
{
  "kuaw": {
    "android": {
      "minSdk": 30,
      "plugins": ["com.example.app.Vibrate"],
      "dependencies": { "dev.rikka.shizuku:api:13.1.5": "4def9bde498ef8626614c2fc5db9af4749c86f16f6c33e3f5658d35e70bab59b" }
    }
  }
}
```

- `dependencies` 的值是文件的 SHA-256。第一次可以写成 `""`，报错里会给出算好的值，确认来源可信再填进去。它依赖的别的库也要一个个写上；自带界面资源的库用不了，那种要导出工程交给 Gradle 编。
- 代码里用资源类 `R` 时，它在 `appId` 那个包里：`import com.example.app.R`。
- 用过 `kuaw eject android` 的项目，`kuaw apk` 会直接用项目里的 `android/`，你在里面手改的都算数。

#### 用 Kotlin 写原生能力，给 JS 调

不用写 C，也不用写 JNI。`android-overlay/java/com/example/app/Vibrate.kt`：

```kotlin
package com.example.app

import android.os.VibrationEffect
import android.os.Vibrator
import dev.kuaw.KuawPlugin
import dev.kuaw.KuawPluginException
import dev.kuaw.KuawPluginHost
import org.json.JSONObject

class Vibrate : KuawPlugin {
  override val name = "vibrate"
  private lateinit var host: KuawPluginHost
  override fun onAttach(host: KuawPluginHost) { this.host = host }

  override fun call(method: String, args: JSONObject): Any? = when (method) {
    "buzz" -> {
      val v = host.context.getSystemService(Vibrator::class.java)
      if (!v.hasVibrator()) throw KuawPluginException("NO_MOTOR", "这台设备没有振动马达")
      v.vibrate(VibrationEffect.createOneShot(args.getLong("ms"), VibrationEffect.DEFAULT_AMPLITUDE))
      host.emit("buzzed", args)
    }
    else -> throw KuawPluginException("NO_METHOD", "没有 $method")
  }
}
```

界面里这样用。`mock` 是不在安卓上时的替身，有了它，`kuaw dev` 在电脑上也能把流程走完：

```vue
<script setup lang="ts">
import { ref } from 'vue'
import { Button, defineKotlinPlugin, KotlinPluginError, Text, View } from '@kuaw/vue'

const vibrate = defineKotlinPlugin<{
  methods: { buzz(req: { ms: number }): null }
  events: { buzzed: { ms: number } }
}>('vibrate', {
  mock: { buzz: req => { vibrate.emitMock('buzzed', req); return null } },
})
const said = ref('')
vibrate.on('buzzed', e => { said.value = `振了 ${e.ms} 毫秒` })

async function go() {
  try { await vibrate.call('buzz', { ms: 30 }) } catch (e) {
    said.value = e instanceof KotlinPluginError && e.code === 'NO_MOTOR' ? '这台设备不会振动' : String(e)
  }
}
</script>

<template>
  <View class="col gap-8 p-16">
    <Button @click="go">振一下</Button>
    <Text>{{ said }}</Text>
  </View>
</template>
```

- **`call` 在后台线程上跑**，可以慢慢做。但同时最多两个，都占着时后面的调用全得等，别在里面死等。
- 会改动系统状态的方法写进 `serial: ['方法名']`，就会一个做完再做下一个。
- 要用户授权用 `host.requestPermissions(…)`，要打开别的界面拿结果用 `host.startForResult(intent)`，两个都会等用户操作完再返回，等的时候也占着一个名额。
- 状态栏和手势条的图标颜色不用管，会按界面顶部、底部的底色自动换深浅。
- **按返回退出后，进程多半还在**。再打开时接着用原来的页面和变量，`main.ts` 不会重新跑；`<WebView>` 会重新加载到当时的网址，网页里没提交的内容保不住。要每次打开都刷新数据，用 `useAppLifecycle` 在回到 `active` 时做。

## 7. 无障碍语义与 `kuaw-headless` 无头自动化测试

### 7.1 跨平台统一无障碍属性

**Linux 上要 GTK 4.14 以上**（Ubuntu 24.04、Debian 13、Fedora 40 起）。再老的系统上，Orca 只读得到窗口标题和正在编辑的输入框。终端里的字还读不到，只报得出这里有个终端。

C 微内核通过 `core_ax_collect` 统一向 macOS VoiceOver（`NSAccessibility`）、Windows UI Automation（`WM_GETOBJECT` / `IAccessible`）、iOS VoiceOver（`UIAccessibility`）、Android TalkBack（`AccessibilityNodeProvider`）以及 `kuaw-headless` 暴露同一棵语义树：

- `aria-label="..."` / `alt="..."`：为图标、`<Image>` 位图、输入框、分栏器或容器指定明确读屏标签（未加 `aria-label` / `alt` 的纯装饰 `<Svg>` / `<Icon>` / `<Image>` 自动静默；`<Dialog>` 打开期间微内核自动屏蔽背景主界面读屏节点，仅暴露当前模态框及模态内点开的顶层浮层）。
- `aria-hidden`：对读屏器隐藏当前节点及整棵子树。
- `role`：显式覆盖角色，可选 `'none' | 'text' | 'button' | 'input' | 'image' | 'splitter'`。

### 7.2 `kuaw-headless` JSON-line REPL 常用指令速查

`kuaw-headless` 不链接任何桌面 GUI 库，可在无显示服务器的 Linux/macOS/Windows CI 中以 `~14 ms` 首帧冷启动驱动完整微内核与嵌入式 QuickJS（或 `--child node`）：

| 指令 | 说明 |
| --- | --- |
| `tick <ms>` / `anim` | 把动画时钟往前拨这么多毫秒，返回 `done`（播完了几段）和 `animating`（还有没有在动的）；列出每个在动的节点此刻的不透明度、位移、缩放、底色，`box` 是此刻画在哪，`rest` 是停下来以后在哪。动画只在 `tick` 和 `wait` 时前进，所以机器忙不忙结果都一样 |
| `start` / `wait <ms>` / `frame <sec>` | 等待首帧完成并输出耗时、等待指定毫秒排空帧队列、等待下一帧提交 |
| `tree` | 逐节点输出整棵树：层级、种类、标记、位置大小、颜色、文字，另带最大节点编号 `top` 和蓝图数 `bps`。不含节点编号和样式编号，两种写法的界面可以直接比 |
| `dump` / `node <文本>` / `kindbox <kind> <idx>` / `imginfo [idx]` | 导出可见文本数组（密码框自动圆点脱敏）、当前窗口 `title`、当前模态锁定根 `modal` 与活跃节点统计；查询节点包围盒、颜色、水平对齐 `align` 以及 `<Image>` 嗅探格式、固有尺寸与 `fit` 绘制矩形 |
| `spans <文本>` | 和 `node` 一样，找不到完全相同的文字时再按包含找；两个命令都会列出富文本分段：UTF-8 字节区间、切出来的文字、解析后的颜色、粗体、等宽 |
| `click <文本>` / `clickmod <Shift\|Mod> <文本>` / `clickasync <文本>` / `rclick <文本>` | 鼠标左键点击（普通 / 携带修饰键区间或多选切换 / 异步不等帧）、右键触发上下文菜单 |
| `hover <文本>` / `move <x> <y>` / `leave` / `drag <x0> <y0> <x1> <y1>` | 悬停样式与光标检测、鼠标按住拖拽 `<Split>` 分栏条、表头列宽手柄或滚动条 |
| `focus [idx]` / `blur` / `type <文本>` / `mark <拼音>` / `clear` / `field` | 聚焦/收起输入框、输入文本、模拟输入法未上屏拼音预编辑、清空与读取当前编辑器状态 |
| `key <combo>` / `globalkey <combo或槽位>` | 触发窗口内快捷键（`EV_KEY`）或系统级后台全局唤醒热键（`EV_GLOBAL_KEY`，窗口隐藏态仍可触发） |
| `trayinfo` / `trayclick [id]` / `winclose` | 查询系统托盘标题/Tooltip/菜单与热键槽位数、点击托盘主图标或指定菜单项（自动拒收禁用项）、模拟点击窗口关闭按钮检验 `closeToTray` 拦截 |
| `wheel <x> <y> <dy>` / `scroll <step> <n>` | 滚轮滚动（支持嵌套冒泡）、高速连续滚动并统计每步耗时与白屏行数（`worstBlank`） |
| `size <w> <h>` / `movewin <x> <y> [w h]` / `wininfo` / `appinfo` / `appmenu <id>` | 动态改变窗口宽高或屏幕坐标；查询窗口几何/全屏/标题栏样式与拖拽计数（`wininfo`）；查询应用 Dock 角标、注意请求、动态图标字节、音效播放计数与顶部菜单规格，并模拟触发应用菜单项（`appmenu <id>`） |
| `scale <dpi>` / `insets <t> <r> <b> <l>` / `keyboard <dip>` | 动态改变 DPI 缩放、移动端安全区或软键盘遮挡高度（实时触发 `EV_VIEWPORT`、`useViewport().keyboardHeight` 与 `<ScrollView>` 聚焦输入框自动避让） |
| `lifecycle <active\|inactive\|background\|memory-warning>` | 派发应用前后台切换与系统内存告警事件 `EV_LIFECYCLE`（进后台自动取消未闭合触屏手势） |
| `touchbegin <x> <y>` / `touchtap <文本或坐标>` / `touchpan ...` / `touchfling <x> <y> <vy> <frames>` | 移动端触屏按下保持、轻点、跟手滑动与 120Hz 帧率无关指数衰减惯性飞滚基准压测 |
| `ax` / `axtree` / `axpress <标签>` | 统计读屏节点分类数量、导出完整无障碍树 JSON、通过读屏标签直接触发控件默认动作 |
| `sel [clear]` / `multiclick <2\|3> <x> <y>` / `shiftclick <x> <y>` | 查询或清空当前活跃静态文本选区（返回 `{ id, lo, hi, text }`）、在指定坐标执行双击选词/三击全选与 `Shift+Click` 扩选 |
| `dropfiles <over\|leave\|drop> <x> <y> [path1\npath2]` | 模拟操作系统外部文件悬停、移出或投放到窗口坐标 `(x, y)`，验证 `<View @file-*>` 冒泡与 `useFileDrop` |
| `damage [reset]` / `pixdiff [on\|off]` / `golden <x> <y> <w> <h> [dx]` | 读取/重置 `KDamage` 细粒度脏矩形面积与累计节省率、校验持久帧缓冲增量绘制 vs 全量绘制逐像素零误差、提取黄金区域色彩/边缘指纹 |
| `mockmenu <id>` / `mockdialog <path1\npath2>` / `mockshare <activity\|cancel>` / `mockhttp[hang] <code> <body>` | 进程内隔离模拟原生菜单点选、文件对话框、系统分享面板目标/取消与细粒度 Base64 分块流式 HTTP 响应（配合 `lastmenu` / `lastshare` / `lasthttp` / `clip` 断言） |
