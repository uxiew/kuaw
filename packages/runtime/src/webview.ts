// 官方可选系统原生 WebView 逃生舱 SDK（对接 ext-webview，需 kuaw build --ext webview 或 kuaw dev --ext webview）：
// - macOS / iOS 动态绑定系统内置 WKWebView，Windows 动态绑定系统内置 Edge WebView2，Linux 动态绑定 WebKitGTK 6.0，Android 对接系统 android.webkit.WebView；
// - 严格按需编译与纯函数导出（0 模块顶层副作用）：未引用应用由 esbuild 100% 摇树消除，默认单文件 +0 字节膨胀。
import { callExtension, callExtensionSync, onExtensionEvent } from './ext.ts';
import { utf8Encode } from './prelude/encoding.ts';
import { batch } from './protocol.ts';

export type WebViewBackend = 'wkwebview' | 'webview2' | 'webkitgtk' | 'android-webview' | 'headless' | 'unavailable' | 'cef' | 'servo' | (string & {});
/**
 * 用哪个浏览器内核：
 * - auto（默认）：桌面上装了 @kuaw-ext/webview-cef 且能用就用它，否则用系统的；
 * - system：总是用系统的；
 * - cef / servo：点名，用不了就报错，不会悄悄换成别的。
 * iOS 和 Android 不看这个值，永远是系统内核（iOS 是 App Store 审核条款 2.5.6 的要求）。
 */
export type WebViewBackendChoice = 'auto' | 'system' | 'cef' | 'servo' | (string & {});
export type WebViewPlatform = 'macos' | 'windows' | 'linux' | 'ios' | 'android' | 'headless';

export interface WebViewBackendInfo {
  readonly backend: WebViewBackend;
  readonly nativeAvailable: boolean;
  readonly platform: WebViewPlatform;
  readonly instances: number;
}

export interface WebViewCreateOptions {
  /** 承载系统 WebView 的目标 <View> 容器节点 ID（必须 > 1） */
  nodeId: number;
  /** 初始导航 URL（如第三方 OAuth 授权地址或本地回调页；与 html 二选一） */
  url?: string;
  /** 初始富 HTML 文档源码（设置后优先于 url 调用 loadHTMLString / NavigateToString / load_html） */
  html?: string;
  /** 配合 html 使用的基准源地址（可选） */
  baseUrl?: string;
  /** 自定义 User-Agent 请求头（可选） */
  userAgent?: string;
  /** 文档创建起点（DocumentStart）预注入的用户脚本（在 window.kuaw 桥就绪后立即执行） */
  initScript?: string;
  /** 用哪个浏览器内核，默认 auto */
  backend?: WebViewBackendChoice;
}

export interface WebViewOpened {
  readonly id: number;
  /** 外挂内核的名字；系统内核时是空串 */
  readonly sidecar: string;
  /** 为 true 时画面要贴到一个 <surface> 节点上：建好节点后调 webview.attach */
  readonly needsSurface: boolean;
}

export interface WebViewInspectInfo {
  readonly id: number;
  readonly nodeId: number;
  readonly backend: WebViewBackend;
  readonly realized: boolean;
  readonly mounted: boolean;
  readonly visible: boolean;
  readonly occludedByModal: boolean;
  readonly x: number;
  readonly y: number;
  readonly w: number;
  readonly h: number;
  readonly clipX: number;
  readonly clipY: number;
  readonly clipW: number;
  readonly clipH: number;
  readonly url: string;
  readonly title: string;
  readonly canGoBack: boolean;
  readonly canGoForward: boolean;
  readonly loadCount: number;
}

export interface WebViewMessageEvent {
  readonly id: number;
  readonly nodeId: number;
  readonly data: string;
}

export interface WebViewLoadEvent {
  readonly id: number;
  readonly nodeId: number;
  readonly url: string;
  readonly title: string;
  readonly canGoBack: boolean;
  readonly canGoForward: boolean;
}

export interface WebViewTitleEvent {
  readonly id: number;
  readonly nodeId: number;
  readonly title: string;
  readonly url: string;
}

export interface WebViewErrorEvent {
  readonly id: number;
  readonly nodeId: number;
  readonly url: string;
  readonly error: string;
}

export interface WebViewEventMap {
  message: WebViewMessageEvent;
  load: WebViewLoadEvent;
  title: WebViewTitleEvent;
  error: WebViewErrorEvent;
}

function cleanSingleLine(v?: string): string {
  return String(v ?? '').replace(/[\r\n\t]/g, '').trim();
}

function assertValidId(id: number, label = 'id'): number {
  const n = Math.trunc(Number(id));
  if (!Number.isFinite(n) || n <= 0) throw TypeError(`webview: 非法的 ${label} (${String(id)})`);
  return n;
}

export const webview = {
  /** 同步查询当前宿主平台的系统 WebView 后端状态（仅嵌入式 QuickJS 模式支持同步调用） */
  info(): WebViewBackendInfo {
    const r = callExtensionSync('webview', 'info');
    return JSON.parse(r.text) as WebViewBackendInfo;
  },

  /** 异步查询当前宿主平台的系统 WebView 后端状态（同时兼容嵌入式 QuickJS 与 kuaw dev --ext webview 子进程管道） */
  async infoAsync(): Promise<WebViewBackendInfo> {
    const r = await callExtension('webview', 'info');
    return JSON.parse(r.text) as WebViewBackendInfo;
  },

  /** 在指定 <View> 容器节点上创建并挂载 WebView 实例，返回实例 ID。用外挂内核（CEF、Servo）时改用 open，它会告诉你要不要再给一个 <surface> */
  async create(options: WebViewCreateOptions): Promise<number> {
    return (await webview.open(options)).id;
  },

  /** 同 create，多返回用的是哪个外挂内核、画面要不要贴到 <surface> 上。直接写 <WebView> 组件的话这些它都替你做了 */
  async open(options: WebViewCreateOptions): Promise<WebViewOpened> {
    const nodeId = assertValidId(options?.nodeId, 'nodeId');
    if (nodeId <= 1) throw RangeError('webview.create: nodeId 必须为具体子容器节点（> 1）');
    // 先提交当前待发帧，确保 OP_CREATE / OP_INSERT 已送达微内核再触发主线程 core_box 同步
    batch.commit();
    const ua = cleanSingleLine(options.userAgent);
    const url = cleanSingleLine(options.url);
    const baseUrl = cleanSingleLine(options.baseUrl);
    const initScript = String(options.initScript ?? '');
    const text = `${nodeId}\t${ua}\t${cleanSingleLine(options.backend)}\n${url}\n${baseUrl}\n${initScript}`;
    const hasHtml = options.html !== undefined && options.html !== null;
    const htmlBytes = hasHtml ? utf8Encode(String(options.html || ' ')) : null;
    const r = await callExtension('webview', 'create', text, htmlBytes ? { input: htmlBytes } : undefined);
    const [id, sidecar = '', surface] = r.text.split('\t');
    return { id: assertValidId(Number(id), 'instanceId'), sidecar, needsSurface: surface === '1' };
  },

  /** 把外挂内核的画面贴到指定的 <surface> 节点上 */
  async attach(id: number, surfaceNodeId: number): Promise<boolean> {
    const wid = assertValidId(id), sid = assertValidId(surfaceNodeId, 'surfaceNodeId');
    batch.commit();
    const r = await callExtension('webview', 'attach', `${wid}\n${sid}`);
    return r.text === '1';
  },

  /** 销毁并从原生视图树卸载指定 WebView 实例 */
  async destroy(id: number): Promise<boolean> {
    const wid = assertValidId(id);
    const r = await callExtension('webview', 'destroy', String(wid));
    return r.text === '1';
  },

  /** 导航至指定 URL */
  async navigate(id: number, url: string): Promise<boolean> {
    const wid = assertValidId(id);
    const u = cleanSingleLine(url);
    if (!u) throw TypeError('webview.navigate: url 不能为空');
    const r = await callExtension('webview', 'navigate', `${wid}\n${u}`);
    return r.text === '1';
  },

  /** 直接加载富 HTML 文档字符串与可选 baseUrl */
  async setHtml(id: number, html: string, baseUrl = ''): Promise<boolean> {
    const wid = assertValidId(id);
    const base = cleanSingleLine(baseUrl);
    const raw = String(html ?? '');
    const bytes = utf8Encode(raw.length > 0 ? raw : ' ');
    const r = await callExtension('webview', 'setHtml', `${wid}\n${base}`, { input: bytes });
    return r.text === '1';
  },

  /** 在页面上下文执行 JavaScript 表达式并异步返回反序列化后的结果（页面抛错时 reject） */
  async evaluateJavaScript<T = unknown>(id: number, code: string): Promise<T> {
    const wid = assertValidId(id);
    const r = await callExtension('webview', 'eval', `${wid}\n${String(code ?? '')}`);
    return (r.text ? JSON.parse(r.text) : null) as T;
  },

  /** 向页面 window.kuaw.onMessage / 'kuaw-message' 事件投递消息（字符串原样传递，对象自动 JSON 序列化） */
  async postMessage(id: number, message: unknown): Promise<boolean> {
    const wid = assertValidId(id);
    const payload = typeof message === 'string' ? message : JSON.stringify(message === undefined ? null : message);
    const r = await callExtension('webview', 'postMessage', `${wid}\n${payload}`);
    return r.text === '1';
  },

  /** 重新加载当前页面 */
  async reload(id: number): Promise<boolean> {
    const wid = assertValidId(id);
    const r = await callExtension('webview', 'reload', String(wid));
    return r.text === '1';
  },

  /** 后退一页（无历史记录时返回 false） */
  async goBack(id: number): Promise<boolean> {
    const wid = assertValidId(id);
    const r = await callExtension('webview', 'goBack', String(wid));
    return r.text === '1';
  },

  /** 前进一页（无前进记录时返回 false） */
  async goForward(id: number): Promise<boolean> {
    const wid = assertValidId(id);
    const r = await callExtension('webview', 'goForward', String(wid));
    return r.text === '1';
  },

  /** 显式触发一次所有活跃 WebView 与微内核 core_box / 模态作用域的几何同步 */
  async sync(): Promise<boolean> {
    batch.commit();
    const r = await callExtension('webview', 'sync');
    return r.text === '1';
  },

  /** 读取指定 WebView 实例在原生宿主中的实时几何包围盒、裁剪区、模态遮挡态与当前 URL/标题快照 */
  async inspect(id: number): Promise<WebViewInspectInfo> {
    batch.commit();
    const wid = assertValidId(id);
    const r = await callExtension('webview', 'inspect', String(wid));
    return JSON.parse(r.text) as WebViewInspectInfo;
  },

  /** 订阅指定类型的 WebView 原生事件（message / load / title / error），返回取消订阅函数 */
  onEvent<K extends keyof WebViewEventMap>(
    event: K,
    listener: (payload: WebViewEventMap[K]) => void,
  ): () => void {
    return onExtensionEvent('webview', (evName, data) => {
      if (evName === event && data && typeof data === 'object') {
        listener(data as WebViewEventMap[K]);
      }
    });
  },
} as const;
