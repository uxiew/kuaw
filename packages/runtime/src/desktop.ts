// 跨平台原生系统服务：剪贴板、原生弹出菜单、单/多文件及目录选择框、本地 UTF-8 文件读写、异步整包与实时流式 HTTP/HTTPS 请求（含即时套接字中止）。
// 所有调用经 OP.CMD 走宿主，在 QuickJS 单文件发布态、kuaw-headless 与 kuaw dev（Node --inspect 子进程）下 100% 同构。
import { base64ToBytes } from './prelude/encoding.ts';
import { batch, CMD, EV, f, MENU_FLAG, OP } from './protocol.ts';

let nextReq = 1;
const pending = new Map<number, (res: { ok: boolean; code: number; text: string }) => void>();

interface ActiveStreamEntry {
  readonly method: string;
  readonly url: string;
  readonly onHeaders: (info: { status: number; ok: boolean; headers: Record<string, string> }) => void;
  readonly onChunk: (chunk: Uint8Array) => void;
  readonly onEnd: () => void;
  readonly onError: (err: unknown) => void;
  readonly cleanup: () => void;
}
const streams = new Map<number, ActiveStreamEntry>();

function allocReqId(): number {
  const id = nextReq++;
  if (nextReq > 0x3fffffff) nextReq = 1;
  return id;
}

function ensureFallbackEventHook() {
  if (typeof kuaw !== 'undefined' && !kuaw.onevent) {
    kuaw.onevent = (kind, id, seq, text) => {
      if (kind === EV.REPLY) resolveCmdReply(id, seq, text);
      else if (kind === EV.HTTP_STREAM) dispatchHttpStream(id, seq, text);
    };
  }
}

export function resolveCmdReply(reqId: number, seq: number, text: string) {
  const fn = pending.get(reqId);
  if (fn) {
    pending.delete(reqId);
    fn({ ok: seq !== 0, code: seq, text });
    return;
  }
  if (streams.has(reqId)) {
    dispatchHttpStream(reqId, 0, text || '当前宿主拒绝流式 HTTP 请求');
  }
}

function parseRawHeaders(rawHdr: string): Record<string, string> {
  const headers: Record<string, string> = {};
  for (const line of rawHdr.split('\n')) {
    const col = line.indexOf(':');
    if (col > 0) {
      const k = line.slice(0, col).trim().toLowerCase();
      const v = line.slice(col + 1).trim();
      headers[k] = headers[k] ? `${headers[k]}, ${v}` : v;
    }
  }
  return headers;
}

function makeAbortError(reason?: unknown): unknown {
  return reason !== undefined ? reason : Object.assign(Error('请求已中止'), { name: 'AbortError' });
}

export function dispatchHttpStream(reqId: number, seq: number, text: string) {
  const st = streams.get(reqId);
  if (!st) return;
  if (seq >= 100) {
    st.onHeaders({ status: seq, ok: seq >= 200 && seq < 300, headers: parseRawHeaders(text) });
    return;
  }
  if (seq === 1) {
    if (text) st.onChunk(base64ToBytes(text));
    return;
  }
  streams.delete(reqId);
  st.cleanup();
  if (seq === 2) {
    st.onEnd();
  } else {
    const err = text === 'ABORTED'
      ? makeAbortError()
      : TypeError(text || `流式网络请求失败: ${st.method} ${st.url}`);
    st.onError(err);
  }
}

function sendCmd(cmd: number, a: number, b: number, payload: string): Promise<{ ok: boolean; code: number; text: string }> {
  ensureFallbackEventHook();
  const id = allocReqId();
  return new Promise(resolve => {
    pending.set(id, resolve);
    batch.words(OP.CMD, [id, cmd, a, b, payload]);
  });
}

/** 跨平台系统剪贴板（UTF-8 纯文本） */
export const clipboard = {
  async readText(): Promise<string> {
    const r = await sendCmd(CMD.CLIP_GET, 0, 0, '');
    return r.text;
  },
  async writeText(text: string): Promise<boolean> {
    const r = await sendCmd(CMD.CLIP_SET, 0, 0, String(text));
    return r.ok;
  },
};

export type MenuItem =
  | { separator: true; id?: never; label?: never; disabled?: never; checked?: never; shortcut?: never }
  | { id: string; label: string; disabled?: boolean; checked?: boolean; shortcut?: string; separator?: false };

/** 在指定布局坐标（缺省为当前鼠标指针处）弹出系统原生菜单，返回点中项的 id；取消返回 null */
export async function showMenu(items: readonly MenuItem[], pos?: { x: number; y: number }): Promise<string | null> {
  const lines = items.map(it => {
    if (it.separator) return `-\t${MENU_FLAG.SEP}\t-`;
    const fl = (it.disabled ? MENU_FLAG.DISABLED : 0) | (it.checked ? MENU_FLAG.CHECKED : 0);
    const clean = (s: string) => s.replace(/[\r\n\t]/g, ' ');
    return `${clean(it.id)}\t${fl}\t${clean(it.label)}${it.shortcut ? `\t${clean(it.shortcut)}` : ''}`;
  });
  const ax = pos && pos.x >= 0 ? f(pos.x) : 0xffffffff;
  const ay = pos && pos.y >= 0 ? f(pos.y) : 0xffffffff;
  const r = await sendCmd(CMD.MENU, ax, ay, lines.join('\n'));
  return r.ok && r.text ? r.text : null;
}

export interface OpenFileOptions {
  title?: string;
  defaultName?: string;
  /** 允许的扩展名（不带点，如 ['json', 'har']） */
  extensions?: readonly string[];
  directory?: boolean;
}
export interface SaveFileOptions {
  title?: string;
  defaultName?: string;
  /** 允许的扩展名（不带点，如 ['json']） */
  extensions?: readonly string[];
}
const encodeDialog = (o?: { title?: string; defaultName?: string; extensions?: readonly string[] }) =>
  [o?.title ?? '', o?.defaultName ?? '', (o?.extensions ?? []).map(e => e.replace(/^\./, '')).join(',')].map(s => s.replace(/[\r\n]/g, ' ')).join('\n');

/** 拉起系统原生打开单文件/目录选择框（macOS NSOpenPanel / Windows IFileOpenDialog / Linux Portal），取消返回 null */
export async function openFileDialog(options?: OpenFileOptions): Promise<string | null> {
  const flags = options?.directory ? 2 : 0;
  const r = await sendCmd(CMD.OPEN_FILE, flags, 0, encodeDialog(options));
  return r.ok && r.text ? r.text : null;
}

/** 拉起系统原生多文件选择框（macOS / Windows / Linux 三端统一返回选中的文件路径数组；取消返回空数组） */
export async function openFilesDialog(options?: Omit<OpenFileOptions, 'directory'>): Promise<string[]> {
  const r = await sendCmd(CMD.OPEN_FILE, 1, 0, encodeDialog(options));
  return r.ok && r.text ? r.text.split('\n').filter(Boolean) : [];
}

/** 拉起系统原生保存文件选择框（macOS NSSavePanel / Windows IFileSaveDialog / Linux Portal），取消返回 null */
export async function saveFileDialog(options?: SaveFileOptions): Promise<string | null> {
  const r = await sendCmd(CMD.SAVE_FILE, 0, 0, encodeDialog(options));
  return r.ok && r.text ? r.text : null;
}

/** 跨平台本地文件系统（QuickJS 单文件与 Node 开发态 100% 同构） */
export const fs = {
  readText: (path: string): string | null => kuaw.readFile(path),
  writeText: (path: string, content: string): boolean => kuaw.writeFile(path, content),
  exists: (path: string): boolean => kuaw.existsFile(path),
  mkdir: (path: string): boolean => kuaw.mkdirp(path),
  remove: (path: string): boolean => kuaw.removeFile(path),
  dataDir: (appName = 'kuaw'): string => kuaw.dataDir(appName),
};

/** 编程式将系统原生输入焦点切入指定 <Input> 节点（nodeId = 0 时收起当前输入框焦点） */
export async function focusNode(nodeId: number): Promise<boolean> {
  const r = await sendCmd(CMD.FOCUS, Math.max(0, nodeId | 0) >>> 0, 0, '');
  return r.ok;
}

/** 编程式收起当前获焦的系统原生输入框（软键盘/光标失焦并提交未决输入） */
export const blurField = (): Promise<boolean> => focusNode(0);

/** 动态更新系统原生窗口标题（macOS NSWindow / Windows HWND / Linux GtkWindow / iOS UIViewController / Android Activity） */
export async function setWindowTitle(title: string): Promise<boolean> {
  const clean = String(title ?? '').replace(/[\r\n]+/g, ' ').trim();
  const r = await sendCmd(CMD.TITLE, 0, 0, clean);
  return r.ok;
}

export interface NodeRect {
  readonly x: number;
  readonly y: number;
  readonly width: number;
  readonly height: number;
}

/** 查询已挂载节点在当前窗口视口中的滚动后实际包围盒（DIP）；隐藏或离树节点返回 null */
export async function measureNode(nodeId: number): Promise<NodeRect | null> {
  const id = Math.max(0, nodeId | 0) >>> 0;
  if (!id) return null;
  const r = await sendCmd(CMD.RECT, id, 0, '');
  if (!r.ok || !r.text) return null;
  const [x, y, width, height] = r.text.split(',').map(Number);
  if (![x, y, width, height].every(Number.isFinite)) return null;
  return { x: x!, y: y!, width: width!, height: height! };
}

/** 设定或解除微内核模态焦点陷阱与读屏隔离根节点（nodeId = 0 时解除模态锁定） */
export async function setModalRoot(nodeId: number): Promise<boolean> {
  const id = Math.max(0, nodeId | 0) >>> 0;
  const r = await sendCmd(CMD.MODAL, id, 0, '');
  return r.ok;
}

export interface HttpRequestOptions {
  url: string;
  method?: string;
  headers?: Record<string, string>;
  body?: string;
  /** 超时毫秒数（默认整包 30000，流式同样支持；传 0 使用底层默认） */
  timeoutMs?: number;
  signal?: AbortSignal;
}

export interface HttpResponse {
  readonly status: number;
  readonly ok: boolean;
  readonly headers: Record<string, string>;
  readonly text: string;
}

export interface HttpStreamCallbacks {
  onHeaders?: (info: { status: number; ok: boolean; headers: Record<string, string> }) => void;
  onChunk?: (chunk: Uint8Array) => void;
  onEnd?: () => void;
  onError?: (err: unknown) => void;
}

export interface HttpStreamController {
  readonly reqId: number;
  abort(reason?: unknown): void;
}

function buildHttpEnvelope(options: HttpRequestOptions): { method: string; url: string; timeout: number; envelope: string } {
  const method = (options.method ?? 'GET').trim().toUpperCase() || 'GET';
  const url = String(options.url ?? '').trim();
  if (!url) throw TypeError('httpRequest: url 不能为空');
  const hdrLines: string[] = [];
  if (options.headers) {
    for (const [k, v] of Object.entries(options.headers)) {
      const ck = k.replace(/[\r\n:]/g, '').trim();
      if (ck && v != null) hdrLines.push(`${ck}: ${String(v).replace(/[\r\n]/g, ' ')}`);
    }
  }
  const envelope = `${method} ${url}\n${hdrLines.join('\n')}${hdrLines.length ? '\n' : ''}\n${options.body ?? ''}`;
  const timeout = Math.max(0, Math.round(options.timeoutMs ?? 30000));
  return { method, url, timeout, envelope };
}

/** 立即中止底层正在传输的原生 HTTP/HTTPS 连接（触发套接字 shutdown / WinHttpCloseHandle / libcurl 中断） */
export async function httpAbort(reqId: number): Promise<boolean> {
  const id = Math.max(0, reqId | 0) >>> 0;
  if (!id) return false;
  const r = await sendCmd(CMD.HTTP_ABORT, id, 0, '');
  return r.ok;
}

/** 跨平台底层实时分块流式 HTTP/HTTPS 请求（响应头一到达立即回调 onHeaders，分块零缓冲直推 onChunk，abort 即时掐断连接） */
export function httpStream(options: HttpRequestOptions & HttpStreamCallbacks): HttpStreamController {
  const { method, url, timeout, envelope } = buildHttpEnvelope(options);
  ensureFallbackEventHook();
  const sig = options.signal as any;
  if (sig?.aborted) {
    const err = makeAbortError(sig.reason);
    Promise.resolve().then(() => options.onError?.(err));
    return { reqId: 0, abort() {} };
  }

  const reqId = allocReqId();
  let finished = false;
  const onSignalAbort = () => abort(sig?.reason);
  const cleanup = () => {
    finished = true;
    sig?.removeEventListener?.('abort', onSignalAbort);
  };
  const abort = (reason?: unknown) => {
    if (finished) return;
    streams.delete(reqId);
    cleanup();
    void httpAbort(reqId);
    options.onError?.(makeAbortError(reason));
  };

  sig?.addEventListener?.('abort', onSignalAbort);
  streams.set(reqId, {
    method,
    url,
    onHeaders: info => { if (!finished) options.onHeaders?.(info); },
    onChunk: chunk => { if (!finished) options.onChunk?.(chunk); },
    onEnd: () => options.onEnd?.(),
    onError: err => options.onError?.(err),
    cleanup,
  });
  batch.words(OP.CMD, [reqId, CMD.HTTP_STREAM, timeout, 0, envelope]);
  batch.commit();
  return { reqId, abort };
}

/** 底层跨平台异步整包 HTTP/HTTPS 请求（支持 AbortSignal 即时断开底层连接） */
export async function httpRequest(options: HttpRequestOptions): Promise<HttpResponse> {
  const { method, url, timeout, envelope } = buildHttpEnvelope(options);
  const sig = options.signal as any;
  if (sig?.aborted) throw makeAbortError(sig.reason);

  ensureFallbackEventHook();
  const reqId = allocReqId();
  const r = await new Promise<{ ok: boolean; code: number; text: string }>((resolve, reject) => {
    const onAbort = () => {
      if (!pending.delete(reqId)) return;
      void httpAbort(reqId);
      reject(makeAbortError(sig?.reason));
    };
    sig?.addEventListener?.('abort', onAbort);
    pending.set(reqId, res => {
      sig?.removeEventListener?.('abort', onAbort);
      resolve(res);
    });
    batch.words(OP.CMD, [reqId, CMD.HTTP, timeout, 0, envelope]);
    batch.commit();
  });

  if (r.code === 0) {
    if (r.text === 'ABORTED') throw makeAbortError(sig?.reason);
    throw TypeError(r.text || `网络请求失败: ${method} ${url}`);
  }
  const sep = r.text.indexOf('\n\n');
  const rawHdr = sep >= 0 ? r.text.slice(0, sep) : (r.text.startsWith('\n') ? '' : r.text);
  const bodyText = sep >= 0 ? r.text.slice(sep + 2) : (r.text.startsWith('\n') ? r.text.slice(1) : '');
  return { status: r.code, ok: r.code >= 200 && r.code < 300, headers: parseRawHeaders(rawHdr), text: bodyText };
}
