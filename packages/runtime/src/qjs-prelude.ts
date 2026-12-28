// QuickJS-NG 嵌入式运行时标准前奏聚合入口：
// 按依赖顺序依次注入事件循环/时钟、UTF-8/Base64/结构化拷贝、RFC 3986 URL 系统原生异步 fetch 和 WebSocket。
// 在 Node 24+ 开发态下所有全局对象均已原生存在，零覆盖。
import './prelude/timers.ts';
import './prelude/encoding.ts';
import './prelude/url.ts';
import './prelude/fetch.ts';
import './prelude/websocket.ts';
