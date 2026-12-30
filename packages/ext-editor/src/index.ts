// @kuaw-ext/editor：基于 64-bit PieceTable + tree-sitter v0.27.3 的百兆大文件 120Hz 原生代码编辑器封装。
// - 支持 Uint8Array / ArrayBuffer 零拷贝喂入 50 MB+ 源码；
// - 若检测到宿主已加载 @kuaw-ext/lang-ts 且语言设为 typescript/ts，自动挂载按需拆分的 TypeScript 语法库；
// - 键盘导航、选区、光标跟随候选窗（caret）与中文拼音行内预编辑（preedit）全部在原生 K_SURFACE 内直通处理。
import { defineComponent, h, onBeforeUnmount, onMounted, shallowRef, watch } from '@vue/runtime-core';
import { batch, callExtension, callExtensionSync, hasExtension } from '@kuaw/runtime';
import type { BaseProps, InputHandle } from '@kuaw/vue';

export interface EditorCreateOptions {
  language?: string;
  fontSize?: number;
}

export interface EditorLoadStats {
  readonly ok: boolean;
  readonly bytes: number;
  readonly lines: number;
  readonly loadMs: number;
  readonly parseMs: number;
}

export interface EditorEditStats {
  readonly ok: boolean;
  readonly bytes: number;
  readonly lines: number;
  readonly editMs: number;
  readonly parseMs: number;
}

export interface EditorState {
  readonly bytes: number;
  readonly lines: number;
  readonly pieces: number;
  readonly cursorByte: number;
  readonly cursorLine: number;
  readonly cursorCol: number;
  readonly scrollLine: number;
  readonly preedit: string;
  readonly tokens: number;
  readonly hasTree: boolean;
  readonly lastEditMs: number;
  readonly lastParseMs: number;
  readonly lastPaintMs: number;
}

export interface EditorGrammarSpec {
  readonly language: string;
  readonly libraryPath: string;
  readonly symbol?: string;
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
    } else out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
  }
  return new Uint8Array(out);
}

function normalizeLanguage(lang?: string): string {
  if (!lang) return '';
  const clean = lang.trim().toLowerCase();
  if (clean === 'ts' || clean === 'tsx') return 'typescript';
  return clean;
}

/** 显式向 @kuaw-ext/editor 动态挂载任意外部 Tree-sitter 语言语法包 */
export function loadEditorGrammar(spec: EditorGrammarSpec): { ok: boolean; abi?: number; symbols?: number; cached?: boolean } {
  const r = callExtensionSync('editor', 'loadGrammar', JSON.stringify(spec));
  return JSON.parse(r.text) as { ok: boolean; abi?: number; symbols?: number; cached?: boolean };
}

function tryAutoLoadBundledGrammar(language: string): void {
  if (language === 'typescript' && hasExtension('lang_ts')) {
    try {
      const infoRes = callExtensionSync('lang_ts', 'info');
      const info = JSON.parse(infoRes.text) as { libraryPath?: string; symbol?: string };
      if (info.libraryPath) {
        loadEditorGrammar({
          language: 'typescript',
          libraryPath: info.libraryPath,
          symbol: info.symbol ?? 'tree_sitter_typescript',
        });
      }
    } catch {
      // 未配置或加载失败时退回纯文本无高亮模式，不阻断编辑
    }
  }
}

export class EditorController {
  readonly editorId: number;
  readonly language: string;
  private _destroyed = false;

  constructor(options?: EditorCreateOptions) {
    const lang = normalizeLanguage(options?.language);
    if (lang) tryAutoLoadBundledGrammar(lang);
    const r = callExtensionSync(
      'editor',
      'create',
      JSON.stringify({
        language: lang,
        fontSize: options?.fontSize ?? 13,
      }),
    );
    const parsed = JSON.parse(r.text) as { editorId: number };
    this.editorId = parsed.editorId;
    this.language = lang;
  }

  attach(nodeId: number): void {
    if (this._destroyed || !nodeId) return;
    batch.commit();
    callExtensionSync('editor', 'attach', JSON.stringify({ editorId: this.editorId, nodeId }));
  }

  /** 异步载入源码（支持直接传入 50 MB+ Uint8Array / ArrayBuffer 走零拷贝二进制通道） */
  async setContent(content: string | Uint8Array | ArrayBuffer): Promise<EditorLoadStats> {
    if (this._destroyed) throw Error('EditorController 已销毁');
    const bytes = typeof content === 'string' ? encodeUtf8(content) : content;
    const r = await callExtension(
      'editor',
      'setContent',
      JSON.stringify({ editorId: this.editorId }),
      { input: bytes },
    );
    return JSON.parse(r.text) as EditorLoadStats;
  }

  /** O(log N) PieceTable 增量编辑 + Tree-sitter 视口增量重解析（offset < 0 时在当前光标处插入/替换） */
  edit(insert: string, options?: { offset?: number; deleteCount?: number }): EditorEditStats {
    if (this._destroyed) throw Error('EditorController 已销毁');
    const r = callExtensionSync(
      'editor',
      'edit',
      JSON.stringify({
        editorId: this.editorId,
        offset: options?.offset ?? -1,
        deleteCount: options?.deleteCount ?? 0,
        insert,
      }),
    );
    return JSON.parse(r.text) as EditorEditStats;
  }

  /** 按 0-based 行号读取单行文本（不含末尾换行符） */
  getLine(line: number): string {
    const r = callExtensionSync('editor', 'getLine', JSON.stringify({ editorId: this.editorId, line }));
    return r.text;
  }

  /** 读取当前编辑器状态、光标/预编辑与最近一次编辑/解析/绘制毫秒耗时 */
  getState(): EditorState {
    const r = callExtensionSync('editor', 'state', JSON.stringify({ editorId: this.editorId }));
    return JSON.parse(r.text) as EditorState;
  }

  /** 跳转至指定 0-based 行号（大文件跨视口滚动时自动切换 Tree-sitter 解析窗口） */
  scrollToLine(line: number, moveCursor = false): void {
    if (this._destroyed) return;
    callExtensionSync('editor', 'scroll', JSON.stringify({ editorId: this.editorId, line, moveCursor }));
  }

  destroy(): void {
    if (this._destroyed) return;
    this._destroyed = true;
    try {
      callExtensionSync('editor', 'destroy', JSON.stringify({ editorId: this.editorId }));
    } catch {}
  }
}

export interface CodeEditorProps extends Omit<BaseProps, 'onClick' | 'onDrag'> {
  content?: string | Uint8Array;
  language?: string;
  fontSize?: number;
  autofocus?: boolean;
  onFocus?: () => void;
  onBlur?: () => void;
}

const CodeEditorImpl = /* @__PURE__ */ defineComponent({
  name: 'CodeEditor',
  props: {
    content: { type: [String, Object], default: '' },
    language: { type: String, default: 'typescript' },
    fontSize: { type: Number, default: 13 },
    autofocus: { type: Boolean, default: false },
  },
  emits: ['focus', 'blur'],
  setup(p, { attrs, emit, expose }) {
    const box = shallowRef<(InputHandle & { id: number }) | null>(null);
    const ctrl = new EditorController({ language: p.language, fontSize: p.fontSize });
    onMounted(() => {
      if (box.value) {
        ctrl.attach(box.value.id);
        if (p.autofocus) void box.value.focus();
      }
      if (p.content && (typeof p.content === 'string' ? p.content.length > 0 : (p.content as Uint8Array).byteLength > 0)) {
        void ctrl.setContent(p.content as string | Uint8Array);
      }
    });
    watch(
      () => p.content,
      val => {
        if (val !== undefined) void ctrl.setContent(val as string | Uint8Array);
      },
    );
    onBeforeUnmount(() => ctrl.destroy());
    expose({
      controller: ctrl,
      focus: () => box.value?.focus() ?? Promise.resolve(false),
      blur: () => box.value?.blur(),
      getState: () => ctrl.getState(),
      getLine: (line: number) => ctrl.getLine(line),
      edit: (insert: string, opts?: { offset?: number; deleteCount?: number }) => ctrl.edit(insert, opts),
      scrollToLine: (line: number, moveCursor?: boolean) => ctrl.scrollToLine(line, moveCursor),
      setContent: (c: string | Uint8Array | ArrayBuffer) => ctrl.setContent(c),
    });
    return () =>
      h('surface', {
        ...attrs,
        ref: box,
        onFocus: () => emit('focus'),
        onBlur: () => emit('blur'),
      });
  },
});

export const CodeEditor = CodeEditorImpl as unknown as new () => { $props: CodeEditorProps };
