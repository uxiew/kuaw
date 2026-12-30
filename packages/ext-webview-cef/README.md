# @kuaw-ext/webview-cef

让 `<WebView>` 改用 Chromium 渲染。业务代码不用改，装上就生效。

什么时候需要它：网页在各家系统内核上表现不一样，或者 Linux 用户机器上没装 WebKitGTK。
代价是安装包大约多 200～300 MB（解压后）。不需要就别装，不装的应用体积一个字节都不会变。

## 用起来

```sh
pnpm add @kuaw-ext/webview-cef
node node_modules/@kuaw-ext/webview-cef/scripts/fetch-cef.mjs   # 下载 CEF，压缩包 105～320 MB
kuaw dev .
```

```vue
<WebView url="https://example.com" />                  <!-- 装了 CEF 就用 CEF，没装用系统的 -->
<WebView backend="system" url="https://example.com" /> <!-- 这一个固定用系统内核 -->
```

没生效时，问它原因：

```ts
import { cefStatus } from '@kuaw-ext/webview-cef';
console.log(await cefStatus()); // { available: false, reason: '没找到 libcef：…' }
```

`pnpm install` 不会自动下载 CEF。想让它自动下载（比如在 CI 上），设 `KUAW_FETCH_CEF=1`。
给别的平台打包要先取那个平台的：`fetch-cef.mjs --platform win32-x64`，全都要就写 `all`。
下载完会核对 SHA-256，对不上就停下，不会解压。

## 发布

`kuaw release` 会自动带上，不用配置：

| 平台 | CEF 放在哪 |
| --- | --- |
| macOS | `.app/Contents/Frameworks/`，外加 5 个 `Helper.app`，已由内向外签好名 |
| Windows | `.zip` 里程序旁边的 `cef\` 目录。只拿走 `.exe` 会退回系统内核 |
| Linux | `.tar.gz` 里的 `cef/`；`.deb` 装到 `/usr/lib/<命令名>/cef/` |

`kuaw pack` 出的是单文件，CEF 不会塞进去。它会在旁边建好 `cef/` 并告诉你还缺什么，两样要一起发。

iOS 和 Android 固定用系统内核，装了也不生效：App Store 审核条款 2.5.6 只允许用系统 WebKit。

## 许可证和视频格式

- **放不了 H.264 和 AAC**。官方 CEF 包默认关掉了 `proprietary_codecs`，很多 `.mp4` 会打不开，换成 WebM（VP9 / AV1 + Opus）就行。
  要支持它们得自己编译 Chromium，并向 Via LA（原 MPEG LA）取得专利许可。
- **CEF 和 Chromium 的许可证必须随程序一起发**。`kuaw release` 会放好：macOS 在 `Contents/Resources/CEF-LICENSE.txt` 和 `CEF-CREDITS.html`，
  Windows、Linux 在 `cef/` 里的 `LICENSE.txt` 和 `CREDITS.html`。用 `kuaw pack` 自己拼包时别漏掉。

## 要知道的限制

- **网页进程的系统沙盒不是到处都有**：macOS 打成 `.app` 之后有；Linux 用 `.deb` 装的有，用 `.tar.gz` 的要看系统让不让普通用户建命名空间；`kuaw dev`、Windows、以 root 身份运行时没有。没有沙盒时只加载你信得过的网页。
  `cefStatus().sandbox` 会如实告诉你开没开。
- 网页里保存的密码和 Cookie 默认不用系统钥匙串加密，免得一启动就弹授权框。要加密就设 `KUAW_CEF_KEYCHAIN=1`。
- `goBack()` 会略过“没有用户点击、由脚本自动跳走”的页面，比如登录时一闪而过的中转页。这是 Chromium 防止网页困住用户的规则。
- 每个应用用自己的资料目录。同一个应用开两份时，后开的那份用临时目录，关掉就清空。
- 画面默认贴在 kuaw 的界面里，弹窗、滚动、圆角都能正常盖在网页上。`KUAW_CEF_WINDOWED=1` 改成原生子窗口，适合整页视频，
  但弹窗一开网页会整个藏起来；Linux 上没有这个模式。

## 环境变量

| 名字 | 作用 |
| --- | --- |
| `KUAW_CEF_DIR` | CEF 在哪，要写绝对路径。`.app` 里不认它，只用包里那份 |
| `KUAW_CEF_WINDOWED=1` | 用原生子窗口显示 |
| `KUAW_CEF_KEYCHAIN=1` | 用系统钥匙串加密网页数据 |
| `KUAW_CEF_LOG=1` | 打出启动、关闭各用了多久 |
| `KUAW_FETCH_CEF=1` | `pnpm install` 时就下载 CEF |
