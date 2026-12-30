// @kuaw-ext/markdown：基于 md4c v0.5.3（MIT）的高速 CommonMark + GFM + LaTeX 公式解析扩展。
import { callExtension, callExtensionSync } from '@kuaw/runtime';

export interface MarkdownVersionInfo {
  readonly engine: 'md4c';
  readonly version: string;
}

export interface MarkdownHeading {
  readonly level: number;
  readonly text: string;
  readonly slug: string;
}

export interface MarkdownCodeBlock {
  readonly lang: string;
  readonly bytes: number;
}

export interface MarkdownOutline {
  readonly headings: readonly MarkdownHeading[];
  readonly codeBlocks: readonly MarkdownCodeBlock[];
  readonly tasks: {
    readonly total: number;
    readonly checked: number;
  };
  readonly tables: number;
  readonly links: number;
  readonly mathInline: number;
  readonly mathDisplay: number;
}

export interface MarkdownRenderOptions {
  /** 默认 true：转义原始 <script> / <iframe> / <object> 标签并阻断 javascript: 协议 */
  sanitize?: boolean;
}

function encodeUtf8(str: string): Uint8Array {
  const Enc = (globalThis as { TextEncoder?: new () => { encode(s: string): Uint8Array } }).TextEncoder;
  if (Enc) return new Enc().encode(str);
  const out: number[] = [];
  for (let i = 0; i < str.length; i++) {
    let c = str.charCodeAt(i);
    if (c < 0x80) out.push(c);
    else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 0x3f));
    else if (c >= 0xd800 && c <= 0xdbff && i + 1 < str.length) {
      const c2 = str.charCodeAt(++i);
      c = 0x10000 + (((c & 0x3ff) << 10) | (c2 & 0x3ff));
      out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 0x3f), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
    } else {
      out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
    }
  }
  return new Uint8Array(out);
}

export function markdownVersion(): MarkdownVersionInfo {
  const r = callExtensionSync('markdown', 'version');
  return JSON.parse(r.text) as MarkdownVersionInfo;
}

/** 同步将 Markdown 转为 HTML（适用于小段文本或即时首屏） */
export function markdownToHtmlSync(markdown: string | Uint8Array, options?: MarkdownRenderOptions): string {
  const sanitize = options?.sanitize ?? true;
  const bytes = typeof markdown === 'string' ? encodeUtf8(markdown) : markdown;
  const r = callExtensionSync('markdown', 'toHtmlSync', JSON.stringify({ sanitize }), { input: bytes });
  return r.text;
}

/** 在后台 C Worker 线程将大篇幅 Markdown 零阻塞解析为 HTML */
export async function markdownToHtml(markdown: string | Uint8Array, options?: MarkdownRenderOptions): Promise<string> {
  const sanitize = options?.sanitize ?? true;
  const bytes = typeof markdown === 'string' ? encodeUtf8(markdown) : markdown;
  const r = await callExtension('markdown', 'toHtml', JSON.stringify({ sanitize }), { input: bytes });
  return r.text;
}

/** 提取文档大纲（标题目录与 slug、代码块语言统计、任务清单进度、表格/链接/公式计数） */
export async function markdownOutline(markdown: string | Uint8Array): Promise<MarkdownOutline> {
  const bytes = typeof markdown === 'string' ? encodeUtf8(markdown) : markdown;
  const r = await callExtension('markdown', 'outline', '', { input: bytes });
  return JSON.parse(r.text) as MarkdownOutline;
}
