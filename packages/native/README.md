# @kuaw/native

`kuaw` 框架无关的操作系统原生能力、嵌入式标准网络栈、内置引擎（SQLite / Keychain / PTY / Wasm / WebView）与强类型多语言扩展 SDK（`defineExtension`）。

- **零 Vue 依赖**：可在纯 TypeScript 业务领域层、状态存储、自动化测试或第三方扩展包中独立按子路径导入（`@kuaw/native/fs`、`@kuaw/native/os`、`@kuaw/native/window`、`@kuaw/native/net`、`@kuaw/native/ext`、`@kuaw/native/pty`、`@kuaw/native/sqlite`、`@kuaw/native/keychain`、`@kuaw/native/wasm`、`@kuaw/native/webview`）。
- **100% 同构**：在嵌入式 QuickJS / JavaScriptCore 单文件宿主与 `kuaw dev` Node 开发宿主下行为一致。
- **零默认膨胀**：`"sideEffects": false`，仅实际引用的模块进入最终打包产物。
