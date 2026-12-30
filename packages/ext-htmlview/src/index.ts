// @kuaw-ext/htmlview：基于 litehtml v0.10（BSD-3）的零浏览器富 HTML / Markdown 排版组件与控制器。
// - C++ 端严格零网络/零内置 TLS，外部 CSS 与图片由本层通过 kuaw 系统原生 TLS fetch 拉取后喂回；
// - 同时提供 <HtmlView> 与开箱即用的 <MarkdownView>（配合 @kuaw-ext/markdown）。
import { defineComponent, h, onBeforeUnmount, onMounted, shallowRef, watch, type PropType } from '@vue/runtime-core';
import { batch, callExtension, callExtensionSync, hasExtension, onExtensionEvent, shell } from '@kuaw/runtime';
import type { BaseProps, InputHandle } from '@kuaw/vue';

export interface HtmlViewCreateOptions {
  width?: number;
  height?: number;
  fontSize?: number;
  /** 0xRRGGBBAA 背景色，默认 0xffffffff（纯白） */
  bgRgba?: number;
  /** 解析相对资源 URL 的基准前缀（如 "https://example.com/docs/"） */
  baseUrl?: string;
  /** 是否自动通过 kuaw 原生 fetch 拉取未缓存的外部 CSS 样式（默认 true） */
  autoFetchAssets?: boolean;
  /** 自定义外部资源加载器（可用于本地文件或内存资源拦截） */
  assetFetcher?: (url: string) => Promise<{ kind: 'css'; data: string | Uint8Array } | { kind: 'image'; width: number; height: number; argbPremul: Uint32Array } | null>;
}

export interface HtmlLayoutResult {
  readonly width: number;
  readonly height: number;
  readonly title: string;
  readonly pendingUrls: readonly string[];
}

export interface HtmlViewMetrics {
  readonly width: number;
  readonly height: number;
  readonly scrollY: number;
  readonly title: string;
  readonly anchorClicks: number;
  readonly lastUrl: string;
}

export interface HtmlLinkEvent {
  readonly viewId: number;
  readonly url: string;
}

function toUtf8(s: string): Uint8Array {
  const Enc = (globalThis as { TextEncoder?: new () => { encode(v: string): Uint8Array } }).TextEncoder;
  if (Enc) return new Enc().encode(s);
  const arr: number[] = [];
  for (let i = 0; i < s.length; i++) {
    let c = s.charCodeAt(i);
    if (c < 0x80) arr.push(c);
    else if (c < 0x800) arr.push(0xc0 | (c >> 6), 0x80 | (c & 0x3f));
    else if (c >= 0xd800 && c <= 0xdbff && i + 1 < s.length) {
      const c2 = s.charCodeAt(++i);
      c = 0x10000 + (((c & 0x3ff) << 10) | (c2 & 0x3ff));
      arr.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 0x3f), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
    } else arr.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
  }
  return new Uint8Array(arr);
}

const DEFAULT_DOC_CSS = `
body { margin: 12px 16px; color: #1f2328; line-height: 1.55; }
h1, h2, h3, h4 { color: #111827; margin-top: 14px; margin-bottom: 8px; font-weight: 700; }
h1 { font-size: 22px; border-bottom: 1px solid #e5e7eb; padding-bottom: 6px; }
h2 { font-size: 18px; border-bottom: 1px solid #f1f5f9; padding-bottom: 4px; }
h3 { font-size: 15px; }
p, ul, ol, table, pre, blockquote { margin-top: 0; margin-bottom: 10px; }
code { font-family: monospace; background-color: #f3f4f6; padding: 1px 4px; }
pre { font-family: monospace; background-color: #f6f8fa; padding: 10px 12px; border: 1px solid #e5e7eb; }
blockquote { border-left: 3px solid #3b82f6; padding-left: 10px; color: #4b5563; }
table { border-collapse: collapse; width: 100%; }
th, td { border: 1px solid #d0d7de; padding: 6px 10px; }
th { background-color: #f6f8fa; font-weight: 700; }
a { color: #2563eb; text-decoration: underline; }
`;

function resolveAssetUrl(rawUrl: string, baseUrl?: string): string {
  if (!baseUrl || /^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(rawUrl)) return rawUrl;
  try {
    return new URL(rawUrl, baseUrl).href;
  } catch {
    return rawUrl;
  }
}

export class HtmlViewController {
  readonly viewId: number;
  private _destroyed = false;
  private readonly _baseUrl: string | undefined;
  private readonly _autoFetch: boolean;
  private readonly _fetcher: HtmlViewCreateOptions['assetFetcher'];
  private readonly _offEvent: () => void;
  private readonly _linkHandlers = new Set<(url: string) => void>();

  constructor(options?: HtmlViewCreateOptions) {
    const r = callExtensionSync(
      'htmlview',
      'create',
      JSON.stringify({
        width: options?.width ?? 640,
        height: options?.height ?? 480,
        fontSize: options?.fontSize ?? 14,
        bgRgba: options?.bgRgba ?? 0xffffffff,
      }),
    );
    const parsed = JSON.parse(r.text) as { viewId: number };
    this.viewId = parsed.viewId;
    this._baseUrl = options?.baseUrl;
    this._autoFetch = options?.autoFetchAssets ?? true;
    this._fetcher = options?.assetFetcher;
    this._offEvent = onExtensionEvent('htmlview', (ev, data) => {
      if (ev !== 'link' || !data || typeof data !== 'object') return;
      const payload = data as HtmlLinkEvent;
      if (payload.viewId !== this.viewId || typeof payload.url !== 'string') return;
      for (const fn of [...this._linkHandlers]) fn(payload.url);
    });
  }

  attach(nodeId: number): void {
    if (this._destroyed || !nodeId) return;
    batch.commit();
    callExtensionSync('htmlview', 'attach', JSON.stringify({ viewId: this.viewId, nodeId }));
  }

  onLink(handler: (url: string) => void): () => void {
    this._linkHandlers.add(handler);
    return () => { this._linkHandlers.delete(handler); };
  }

  async setHtml(html: string | Uint8Array, css = DEFAULT_DOC_CSS): Promise<HtmlLayoutResult> {
    if (this._destroyed) throw Error('HtmlViewController 已销毁');
    const bytes = typeof html === 'string' ? toUtf8(html) : html;
    const r = await callExtension('htmlview', 'setHtml', JSON.stringify({ viewId: this.viewId, css }), { input: bytes });
    const layout = JSON.parse(r.text) as HtmlLayoutResult;
    if (this._autoFetch && layout.pendingUrls.length > 0) {
      await this._resolvePendingUrls(layout.pendingUrls);
    }
    return layout;
  }

  async setCssAsset(url: string, cssContent: string | Uint8Array): Promise<{ ok: boolean; height: number }> {
    if (this._destroyed) throw Error('HtmlViewController 已销毁');
    const bytes = typeof cssContent === 'string' ? toUtf8(cssContent) : cssContent;
    const r = await callExtension('htmlview', 'setAsset', JSON.stringify({ viewId: this.viewId, url, kind: 'css' }), { input: bytes });
    return JSON.parse(r.text) as { ok: boolean; height: number };
  }

  async setImageAsset(url: string, width: number, height: number, argbPremul: Uint32Array): Promise<{ ok: boolean; height: number }> {
    if (this._destroyed) throw Error('HtmlViewController 已销毁');
    const bytes = new Uint8Array(argbPremul.buffer, argbPremul.byteOffset, argbPremul.byteLength);
    const r = await callExtension(
      'htmlview',
      'setAsset',
      JSON.stringify({ viewId: this.viewId, url, kind: 'image', width, height }),
      { input: bytes },
    );
    return JSON.parse(r.text) as { ok: boolean; height: number };
  }

  metrics(): HtmlViewMetrics {
    const r = callExtensionSync('htmlview', 'metrics', JSON.stringify({ viewId: this.viewId }));
    return JSON.parse(r.text) as HtmlViewMetrics;
  }

  destroy(): void {
    if (this._destroyed) return;
    this._destroyed = true;
    this._offEvent();
    this._linkHandlers.clear();
    try {
      callExtensionSync('htmlview', 'destroy', JSON.stringify({ viewId: this.viewId }));
    } catch {}
  }

  private async _resolvePendingUrls(urls: readonly string[]): Promise<void> {
    const f = (globalThis as { fetch?: (u: string) => Promise<{ ok: boolean; headers?: { get(k: string): string | null }; text(): Promise<string> }> }).fetch;
    for (const rawUrl of urls) {
      if (this._destroyed) return;
      try {
        if (this._fetcher) {
          const custom = await this._fetcher(rawUrl);
          if (custom?.kind === 'css') {
            await this.setCssAsset(rawUrl, custom.data);
            continue;
          }
          if (custom?.kind === 'image') {
            await this.setImageAsset(rawUrl, custom.width, custom.height, custom.argbPremul);
            continue;
          }
        }
        const fullUrl = resolveAssetUrl(rawUrl, this._baseUrl);
        if (!f || !/^https?:\/\//i.test(fullUrl)) continue;
        const resp = await f(fullUrl);
        if (!resp.ok) continue;
        const ct = resp.headers?.get('content-type') ?? '';
        if (ct.includes('css') || /\.css(\?|$)/i.test(rawUrl)) {
          await this.setCssAsset(rawUrl, await resp.text());
        }
      } catch {
        // 单个外部样式拉取失败不阻断整体文档渲染
      }
    }
  }
}

export interface HtmlViewProps extends Omit<BaseProps, 'onClick' | 'onDrag'> {
  html: string;
  css?: string;
  fontSize?: number;
  bgRgba?: number;
  baseUrl?: string;
  /** 点击超链接时触发；未提供时对安全外部 URL 调用系统浏览器打开 */
  onLink?: (url: string) => void;
  onLayout?: (metrics: HtmlViewMetrics) => void;
}

const HtmlViewImpl = /* @__PURE__ */ defineComponent({
  name: 'HtmlView',
  props: {
    html: { type: String, required: true },
    css: { type: String, default: DEFAULT_DOC_CSS },
    fontSize: { type: Number, default: 14 },
    bgRgba: { type: Number, default: 0xffffffff },
    baseUrl: { type: String, default: undefined },
    onLink: { type: Function as PropType<(url: string) => void>, default: undefined },
    onLayout: { type: Function as PropType<(metrics: HtmlViewMetrics) => void>, default: undefined },
  },
  setup(p, { attrs, expose }) {
    const box = shallowRef<(InputHandle & { id: number }) | null>(null);
    const ctrl = new HtmlViewController({
      fontSize: p.fontSize,
      bgRgba: p.bgRgba,
      baseUrl: p.baseUrl,
    });
    ctrl.onLink(url => {
      if (p.onLink) p.onLink(url);
      else if (/^https?:\/\//i.test(url)) void shell.openExternal(url);
    });
    const syncContent = async () => {
      await ctrl.setHtml(p.html, p.css);
      p.onLayout?.(ctrl.metrics());
    };
    onMounted(() => {
      if (box.value) ctrl.attach(box.value.id);
      void syncContent();
    });
    watch(() => [p.html, p.css], () => { void syncContent(); });
    onBeforeUnmount(() => ctrl.destroy());
    expose({
      controller: ctrl,
      metrics: () => ctrl.metrics(),
    });
    return () => h('surface', { ...attrs, ref: box });
  },
});

export const HtmlView = HtmlViewImpl as unknown as new () => { $props: HtmlViewProps };

export interface MarkdownViewProps extends Omit<HtmlViewProps, 'html'> {
  markdown: string;
  sanitize?: boolean;
}

const MarkdownViewImpl = /* @__PURE__ */ defineComponent({
  name: 'MarkdownView',
  props: {
    markdown: { type: String, required: true },
    sanitize: { type: Boolean, default: true },
    css: { type: String, default: DEFAULT_DOC_CSS },
    fontSize: { type: Number, default: 14 },
    bgRgba: { type: Number, default: 0xffffffff },
    baseUrl: { type: String, default: undefined },
    onLink: { type: Function as PropType<(url: string) => void>, default: undefined },
    onLayout: { type: Function as PropType<(metrics: HtmlViewMetrics) => void>, default: undefined },
  },
  setup(p, { attrs, expose }) {
    const renderedHtml = shallowRef('');
    const inner = shallowRef<{ controller: HtmlViewController; metrics: () => HtmlViewMetrics } | null>(null);
    const compileMd = async () => {
      if (!hasExtension('markdown')) {
        throw Error('<MarkdownView> 需要同时安装并加载 @kuaw-ext/markdown 插件');
      }
      const r = await callExtension(
        'markdown',
        'toHtml',
        JSON.stringify({ sanitize: p.sanitize }),
        { input: toUtf8(p.markdown) },
      );
      renderedHtml.value = r.text;
    };
    onMounted(() => { void compileMd(); });
    watch(() => [p.markdown, p.sanitize], () => { void compileMd(); });
    expose({
      metrics: () => inner.value?.metrics(),
    });
    return () =>
      h(HtmlViewImpl, {
        ...attrs,
        ref: inner,
        html: renderedHtml.value,
        css: p.css,
        fontSize: p.fontSize,
        bgRgba: p.bgRgba,
        baseUrl: p.baseUrl,
        onLink: p.onLink,
        onLayout: p.onLayout,
      });
  },
});

export const MarkdownView = MarkdownViewImpl as unknown as new () => { $props: MarkdownViewProps };
export { DEFAULT_DOC_CSS };
