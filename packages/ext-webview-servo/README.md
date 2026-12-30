# @kuaw-ext/webview-servo

让 `<WebView backend="servo">` 用 [Servo](https://servo.org) 渲染。**实验性质**，正式产品请用系统内核或 `@kuaw-ext/webview-cef`。

## 用起来

Servo 不发布现成的动态库，要自己编（需要 Rust，第一次大约要几十分钟）：在 [servo/servo](https://github.com/servo/servo) 里编译 `ffi/capi`，得到 `libservo_capi.dylib`（或 `.so`、`.dll`）。然后：

```sh
pnpm add @kuaw-ext/webview-servo
KUAW_SERVO_LIB=/绝对路径/libservo_capi.dylib kuaw dev .
```

```vue
<WebView backend="servo" url="https://example.com" />
```

不写 `backend="servo"` 的 `<WebView>` 不受影响。发布时把动态库放进 `.app/Contents/Frameworks/`，或者放在程序旁边的 `servo/` 目录里。

## Servo 版本决定能用什么

| | 0.9.0 | 0.9.0 之后的 main |
| --- | --- | --- |
| 显示网页、`setHtml`、前进后退 | 能 | 能 |
| 键盘、鼠标、滚轮 | **不能** | 能 |
| `evaluateJavaScript`、`window.kuaw` 消息、标题 | **不能** | 能 |

0.9.0 的 C 接口里还没有右边那些函数。遇到它时，执行 JS 会直接报错并说明原因，不会假装成功。
用 `servoStatus()` 可以查到当前这份 libservo 支持哪些。

## 和别的内核不一样的地方

- 从网址打开的页面，`window.kuaw` 和 `initScript` 要等 `<head>` 解析完才有。写在 `<head>` 里的脚本一上来就用会找不到。`setHtml` 没有这个问题。
- 上游没有前进后退接口，历史由插件自己记：能回到之前的网址，但滚动位置和填了一半的表单不会保留。
- 没有输入法接口，中文可以上屏，但组词过程不显示在网页里。
- User-Agent 整个应用只有一个，以第一个 `<WebView backend="servo">` 的为准。

## 许可证

Servo 是 MPL-2.0。本包只是运行时加载它，不含它的代码。你把 libservo 发给用户时要附上它的许可证，改过的 Servo 源文件也要公开。
