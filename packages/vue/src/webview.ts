// 按需挂载系统原生 WebView 逃生舱组件 <WebView>（需 kuaw build --ext webview 或 kuaw dev --ext webview）：
// - 以单个原生 <View> 容器承载系统 WKWebView / WebView2 / WebKitGTK / android.webkit.WebView，C 主线程在每次布局、分栏拖拽、滚动裁剪、动画步进与模态开关时自动同步几何与显隐；
// - 采用 /* @__PURE__ */ 纯组件导出且不注入全局 createAppWith 注册表：未 import { WebView } 的应用 100% 摇树剥离，默认单文件 +0 B。
import {
  defineComponent, h, nextTick, onBeforeUnmount, onMounted, shallowRef, watch,
  type PropType, type VNode,
} from '@vue/runtime-core';
import {
  webview,
  type NodeRect,
  type StyleProps,
  type WebViewBackendChoice,
  type WebViewErrorEvent,
  type WebViewInspectInfo,
  type WebViewLoadEvent,
  type WebViewMessageEvent,
  type WebViewTitleEvent,
} from '@kuaw/runtime';
import type { BaseProps, NodeHandle } from './primitives.ts';

export interface WebViewHandle extends NodeHandle {
  /** 原生 WebView 实例 ID（尚未完成异步挂载或已卸载时为 0） */
  readonly webviewId: number;
  /** 导航至新 URL */
  navigate(url: string): Promise<boolean>;
  /** 直接加载富 HTML 字符串与可选 baseUrl */
  setHtml(html: string, baseUrl?: string): Promise<boolean>;
  /** 在页面上下文执行 JavaScript 表达式并异步返回结果 */
  evaluateJavaScript<T = unknown>(code: string): Promise<T>;
  /** 向页面 window.kuaw.onMessage / 'kuaw-message' 投递消息 */
  postMessage(message: unknown): Promise<boolean>;
  /** 重新加载当前页 */
  reload(): Promise<boolean>;
  /** 后退一页 */
  goBack(): Promise<boolean>;
  /** 前进一页 */
  goForward(): Promise<boolean>;
  /** 查询原生视图挂载态、裁剪包围盒、模态遮挡态与实时 URL/标题 */
  inspect(): Promise<WebViewInspectInfo>;
}

export interface WebViewProps extends BaseProps {
  /** 目标导航 URL（支持响应式变更自动跳转） */
  url?: string;
  /** 直接渲染的富 HTML 字符串（提供时优先于 url，支持响应式热更新） */
  html?: string;
  /** 配合 html 使用的基准 URL */
  baseUrl?: string;
  /** 自定义 User-Agent（挂载时生效） */
  userAgent?: string;
  /** 文档起点（DocumentStart）预注入脚本（挂载时生效） */
  initScript?: string;
  /** 用哪个浏览器内核（挂载时生效）：auto（默认，装了 CEF 就用 CEF）、system、cef、servo。iOS 和 Android 上固定用系统的 */
  backend?: WebViewBackendChoice;
  class?: any;
  style?: StyleProps;
  /** 页面调用 window.kuaw.postMessage(data) 时触发 */
  onMessage?: (data: string, event: WebViewMessageEvent) => void;
  /** 页面导航完成时触发 */
  onLoad?: (event: WebViewLoadEvent) => void;
  /** 页面导航失败时触发 */
  onError?: (event: WebViewErrorEvent) => void;
  /** 页面 document.title 变化时触发（.vue 中可写 @title-change） */
  onTitleChange?: (title: string, event: WebViewTitleEvent) => void;
  'onTitle-change'?: (title: string, event: WebViewTitleEvent) => void;
}

export const WebView = /* @__PURE__ */ defineComponent({
  name: 'WebView',
  props: {
    url: { type: String, default: undefined },
    html: { type: String, default: undefined },
    baseUrl: { type: String, default: undefined },
    userAgent: { type: String, default: undefined },
    initScript: { type: String, default: undefined },
    backend: { type: String as PropType<WebViewBackendChoice>, default: undefined },
  },
  emits: ['message', 'load', 'error', 'title-change'],
  setup(p, { attrs, emit, expose }) {
    const boxRef = shallowRef<NodeHandle | null>(null);
    // 外挂内核没有自己的原生视图，画面贴在容器里铺满的一个 <surface> 上，键盘鼠标也从它进。用系统内核时不建这个节点
    const surfaceRef = shallowRef<NodeHandle | null>(null);
    const needsSurface = shallowRef(false);
    let currentId = 0;
    let hostNodeId = 0;
    let unmounted = false;
    let lastAppliedUrl = '';
    let lastAppliedHtml: string | undefined;
    let lastAppliedBase = '';
    let readyPromise: Promise<number> | null = null;
    const unsubs: (() => void)[] = [];

    const matchesThis = (ev: { id: number; nodeId: number }): boolean =>
      !unmounted && ((currentId > 0 && ev.id === currentId) || (currentId === 0 && hostNodeId > 0 && ev.nodeId === hostNodeId));

    const ensureReady = (): Promise<number> => {
      if (currentId > 0) return Promise.resolve(currentId);
      if (readyPromise) return readyPromise;
      const nodeId = boxRef.value?.id ?? 0;
      if (!nodeId) return Promise.reject(Error('WebView 容器节点尚未挂载'));
      hostNodeId = nodeId;
      if (unsubs.length === 0) {
        unsubs.push(
          webview.onEvent('message', ev => {
            if (matchesThis(ev)) emit('message', ev.data, ev);
          }),
          webview.onEvent('load', ev => {
            if (matchesThis(ev)) {
              if (ev.url) lastAppliedUrl = ev.url;
              emit('load', ev);
            }
          }),
          webview.onEvent('title', ev => {
            if (matchesThis(ev)) {
              emit('title-change', ev.title, ev);
            }
          }),
          webview.onEvent('error', ev => {
            if (matchesThis(ev)) emit('error', ev);
          }),
        );
      }
      const initUrl = p.html === undefined ? (p.url ?? '') : '';
      lastAppliedUrl = initUrl;
      lastAppliedHtml = p.html;
      lastAppliedBase = p.baseUrl ?? '';
      readyPromise = webview.open({
        nodeId,
        url: initUrl || undefined,
        html: p.html,
        baseUrl: p.baseUrl,
        userAgent: p.userAgent,
        initScript: p.initScript,
        backend: p.backend,
      }).then(async ({ id, needsSurface: draw }) => {
        if (draw && !unmounted) {
          needsSurface.value = true;
          await nextTick();
          if (surfaceRef.value) await webview.attach(id, surfaceRef.value.id);
        }
        if (unmounted) {
          void webview.destroy(id).catch(() => {});
          return 0;
        }
        currentId = id;
        return id;
      });
      return readyPromise;
    };

    onMounted(() => {
      void ensureReady().catch(err => {
        if (!unmounted) {
          emit('error', {
            id: currentId,
            nodeId: hostNodeId,
            url: p.url ?? '',
            error: err instanceof Error ? err.message : String(err),
          } satisfies WebViewErrorEvent);
        }
      });
    });

    watch(
      () => p.url,
      nextUrl => {
        if (unmounted || p.html !== undefined) return;
        const u = (nextUrl ?? '').trim();
        if (!u || u === lastAppliedUrl) return;
        lastAppliedUrl = u;
        void ensureReady().then(id => (id ? webview.navigate(id, u) : false)).catch(() => {});
      },
    );

    watch(
      () => [p.html, p.baseUrl] as const,
      ([nextHtml, nextBase]) => {
        if (unmounted || nextHtml === undefined) return;
        const b = nextBase ?? '';
        if (nextHtml === lastAppliedHtml && b === lastAppliedBase) return;
        lastAppliedHtml = nextHtml;
        lastAppliedBase = b;
        void ensureReady().then(id => (id ? webview.setHtml(id, nextHtml, b) : false)).catch(() => {});
      },
    );

    onBeforeUnmount(() => {
      unmounted = true;
      while (unsubs.length) unsubs.pop()?.();
      const id = currentId;
      currentId = 0;
      if (id > 0) {
        void webview.destroy(id).catch(() => {});
      } else if (readyPromise) {
        void readyPromise.then(rid => (rid > 0 ? webview.destroy(rid) : false)).catch(() => {});
      }
      readyPromise = null;
    });

    const handle: WebViewHandle = {
      get id(): number { return boxRef.value?.id ?? 0; },
      get webviewId(): number { return currentId; },
      measure(): Promise<NodeRect | null> {
        return boxRef.value ? boxRef.value.measure() : Promise.resolve(null);
      },
      async navigate(url: string): Promise<boolean> {
        const id = await ensureReady();
        if (!id) return false;
        lastAppliedUrl = url.trim();
        return webview.navigate(id, url);
      },
      async setHtml(html: string, baseUrl = p.baseUrl ?? ''): Promise<boolean> {
        const id = await ensureReady();
        if (!id) return false;
        lastAppliedHtml = html;
        lastAppliedBase = baseUrl;
        return webview.setHtml(id, html, baseUrl);
      },
      async evaluateJavaScript<T = unknown>(code: string): Promise<T> {
        const id = await ensureReady();
        if (!id) throw Error('WebView 已卸载');
        return webview.evaluateJavaScript<T>(id, code);
      },
      async postMessage(message: unknown): Promise<boolean> {
        const id = await ensureReady();
        return id ? webview.postMessage(id, message) : false;
      },
      async reload(): Promise<boolean> {
        const id = await ensureReady();
        return id ? webview.reload(id) : false;
      },
      async goBack(): Promise<boolean> {
        const id = await ensureReady();
        return id ? webview.goBack(id) : false;
      },
      async goForward(): Promise<boolean> {
        const id = await ensureReady();
        return id ? webview.goForward(id) : false;
      },
      async inspect(): Promise<WebViewInspectInfo> {
        const id = await ensureReady();
        if (!id) throw Error('WebView 已卸载');
        return webview.inspect(id);
      },
    };

    expose(handle);

    return () =>
      h('view', {
        ...attrs,
        ref: boxRef,
        class: `col ${(attrs.class as string) ?? ''}`.trim(),
      }, needsSurface.value ? [h('surface', { ref: surfaceRef, style: { position: 'absolute', left: 0, top: 0, right: 0, bottom: 0 } })] : undefined);
  },
}) as unknown as (props: WebViewProps & { ref?: any }) => VNode & {
  __ctx?: { props: WebViewProps & { ref?: any }; expose(e: WebViewHandle): void };
};
