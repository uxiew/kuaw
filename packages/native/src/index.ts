// @kuaw/native：框架无关的跨五端操作系统原生服务、标准网络栈、内置引擎（SQLite/Keychain/PTY/Wasm/WebView）与多语言用户扩展 SDK。
// - 零 Vue 运行时依赖：纯业务逻辑层、状态库、CLI/Worker 脚本、第三方扩展包可直接依赖 @kuaw/native（或子路径 @kuaw/native/fs 等）；
// - @kuaw/vue 仅专注 Vue 3 渲染器、原生组件与响应式生命周期组合式 API（同时保留 100% 向后兼容重导出，已有应用零迁移成本）。
export * from './fs.ts';
export * from './os.ts';
export * from './window.ts';
export * from './net.ts';
export * from './ext.ts';
export * from './kotlin.ts';
export * from './pty.ts';
export * from './sqlite.ts';
export * from './keychain.ts';
export * from './wasm.ts';
export * from './webview.ts';
