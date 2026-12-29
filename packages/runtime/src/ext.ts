// 原生 C/C++ 扩展插件同构客户端桥（kuaw_ext_v1）：
// - 在嵌入式 QuickJS 单文件/无头/移动端宿主下走 kuaw.extAsync / kuaw.extSync 零拷贝 ArrayBuffer 直通桥（0 UI 主线程介入、0 memcpy）；
// - 在 kuaw dev --ext (--child node) 开发态子进程下自动回退至 CMD_EXT 跨进程管道通道，保持 100% 行为同构。
import { bindExtEventDispatcher, sendRawCmd } from './desktop.ts';
import { base64ToBytes, bytesToBase64 } from './prelude/encoding.ts';
import { CMD } from './protocol.ts';

export interface ExtensionInfo {
  readonly name: string;
  readonly version: string;
  readonly dynamic?: boolean;
  readonly methods: readonly string[];
}

export interface ExtensionCallOptions {
  /** 可选二进制入参（QuickJS 模式下原地钉住零拷贝直传 C Worker，无 Base64 开销） */
  input?: ArrayBuffer | Uint8Array | ArrayBufferView | null;
  /** 是否在调用完成后将入参 ArrayBuffer 所有权移交并标记为 detached（默认 false） */
  transfer?: boolean;
}

export interface ExtensionResult {
  readonly text: string;
  /** C 插件零拷贝返回的二进制缓冲区（无二进制输出时为 null） */
  readonly buffer: ArrayBuffer | null;
}

let nextExtReq = 1;
const pendingExt = new Map<number, {
  readonly ext: string;
  readonly method: string;
  readonly resolve: (res: ExtensionResult) => void;
  readonly reject: (err: Error) => void;
}>();

const extEventListeners = new Map<string, Set<(event: string, data: unknown, rawText: string) => void>>();

function ensureExtHooks() {
  if (typeof kuaw !== 'undefined' && !kuaw.onext) {
    kuaw.onext = (reqId, ok, text, buffer) => {
      const item = pendingExt.get(reqId);
      if (!item) return;
      pendingExt.delete(reqId);
      if (ok) item.resolve({ text, buffer: buffer ?? null });
      else item.reject(Error(text || `扩展 ${item.ext}.${item.method} 调用失败`));
    };
  }
}

bindExtEventDispatcher((raw: string) => {
  const nl = raw.indexOf('\n');
  const hdr = nl >= 0 ? raw.slice(0, nl) : raw;
  const body = nl >= 0 ? raw.slice(nl + 1) : '';
  const tab = hdr.indexOf('\t');
  if (tab <= 0) return;
  const extName = hdr.slice(0, tab);
  const evName = hdr.slice(tab + 1);
  const subs = extEventListeners.get(extName);
  if (!subs || !subs.size) return;
  let parsed: unknown = body;
  if (body) {
    try { parsed = JSON.parse(body); } catch { parsed = body; }
  }
  for (const fn of [...subs]) fn(evName, parsed, body);
});

function normalizeSlice(input?: ArrayBuffer | Uint8Array | ArrayBufferView | null): {
  ab: ArrayBuffer | null;
  offset: number;
  length: number;
  bytes: Uint8Array | null;
} {
  if (!input) return { ab: null, offset: 0, length: 0, bytes: null };
  if (input instanceof ArrayBuffer) {
    return { ab: input, offset: 0, length: input.byteLength, bytes: new Uint8Array(input) };
  }
  if (ArrayBuffer.isView(input)) {
    const ab = input.buffer as ArrayBuffer;
    return {
      ab,
      offset: input.byteOffset,
      length: input.byteLength,
      bytes: new Uint8Array(ab, input.byteOffset, input.byteLength),
    };
  }
  return { ab: null, offset: 0, length: 0, bytes: null };
}

/** 同步列出当前二进制宿主内已注册的原生 C 扩展插件（未启用 --ext 时返回空数组） */
export function listExtensions(): ExtensionInfo[] {
  if (typeof kuaw === 'undefined' || typeof kuaw.extList !== 'function') return [];
  try {
    return JSON.parse(kuaw.extList()) as ExtensionInfo[];
  } catch {
    return [];
  }
}

/** 异步查询当前宿主已注册的原生 C 扩展列表（同时兼容 QuickJS 单文件与 kuaw dev --ext 子进程模式） */
export async function listExtensionsAsync(): Promise<ExtensionInfo[]> {
  if (typeof kuaw !== 'undefined' && typeof kuaw.extList === 'function') {
    return listExtensions();
  }
  const r = await sendRawCmd(CMD.EXT, 0, 0, '__meta__\tlist\n');
  if (!r.ok || !r.text) return [];
  try {
    return JSON.parse(r.text) as ExtensionInfo[];
  } catch {
    return [];
  }
}

/** 检测指定名称的原生 C 扩展（如 'sqlite' 或 'keychain'）是否已静态编入当前宿主 */
export function hasExtension(name: string): boolean {
  const target = String(name ?? '').trim();
  if (!target) return false;
  return listExtensions().some(e => e.name === target);
}

/** 调用标记为 KUAW_EXT_SYNC 的微秒级同步扩展方法（仅在嵌入式 QuickJS 直通模式下支持同步调用） */
export function callExtensionSync(
  ext: string,
  method: string,
  text = '',
  options?: ExtensionCallOptions,
): ExtensionResult {
  if (typeof kuaw === 'undefined' || typeof kuaw.extSync !== 'function') {
    throw Error(`原生扩展 "${ext}" 未编入当前宿主，或当前处于跨进程管道模式（请改用异步 callExtension 或通过 kuaw build --ext ${ext} 编译）`);
  }
  const sl = normalizeSlice(options?.input);
  const r = kuaw.extSync(ext, method, text, sl.ab, sl.offset, sl.length, Boolean(options?.transfer));
  if (!r.ok) throw Error(r.text || `扩展 ${ext}.${method} 同步调用失败`);
  return { text: r.text, buffer: r.buffer ?? null };
}

/** 异步调用原生 C 扩展插件方法（后台独立 C Worker 线程池执行，零 UI 主线程阻塞、零拷贝 ArrayBuffer 双向传递） */
export async function callExtension(
  ext: string,
  method: string,
  text = '',
  options?: ExtensionCallOptions,
): Promise<ExtensionResult> {
  const cleanExt = String(ext ?? '').trim();
  const cleanMethod = String(method ?? '').trim();
  if (!cleanExt || !cleanMethod) throw TypeError('callExtension: ext 与 method 不能为空');

  const sl = normalizeSlice(options?.input);
  if (typeof kuaw !== 'undefined' && typeof kuaw.extAsync === 'function') {
    ensureExtHooks();
    const reqId = nextExtReq++;
    if (nextExtReq > 0x3fffffff) nextExtReq = 1;
    return new Promise<ExtensionResult>((resolve, reject) => {
      pendingExt.set(reqId, { ext: cleanExt, method: cleanMethod, resolve, reject });
      const ok = kuaw.extAsync!(reqId, cleanExt, cleanMethod, text, sl.ab, sl.offset, sl.length, Boolean(options?.transfer));
      if (!ok) {
        pendingExt.delete(reqId);
        reject(Error(`投递扩展异步任务失败: ${cleanExt}.${cleanMethod}`));
      }
    });
  }

  const isNodePipe = typeof process !== 'undefined' && Boolean((process as { versions?: { node?: string } }).versions?.node);
  if (!isNodePipe) {
    await Promise.resolve();
    throw Error(`原生扩展 "${cleanExt}" 未编入当前宿主（请使用 kuaw build --ext ${cleanExt} 编译）`);
  }

  // kuaw dev --ext (--child node) 跨进程管道同构回退路径
  const b64In = sl.bytes ? bytesToBase64(sl.bytes) : '';
  const hdr = sl.bytes ? `${cleanExt}\t${cleanMethod}\t${b64In}` : `${cleanExt}\t${cleanMethod}`;
  const r = await sendRawCmd(CMD.EXT, 0, 0, `${hdr}\n${text}`);
  if (!r.ok) {
    throw Error(r.text || `原生扩展 "${cleanExt}" 未编入当前宿主（请使用 kuaw build --ext ${cleanExt} 编译）`);
  }
  if (r.text.startsWith('\x01B64\n')) {
    const nl2 = r.text.indexOf('\n', 5);
    if (nl2 >= 5) {
      const b64Out = r.text.slice(5, nl2);
      const restText = r.text.slice(nl2 + 1);
      const u8 = b64Out ? base64ToBytes(b64Out) : new Uint8Array(0);
      const copy = new Uint8Array(u8.byteLength);
      copy.set(u8);
      return { text: restText, buffer: copy.buffer };
    }
  }
  return { text: r.text, buffer: null };
}

/** 订阅原生 C 扩展通过 host->emit_event 主动推送的异步事件，返回取消订阅函数 */
export function onExtensionEvent(
  ext: string,
  listener: (event: string, data: unknown, rawText: string) => void,
): () => void {
  const key = String(ext ?? '').trim();
  let set = extEventListeners.get(key);
  if (!set) {
    set = new Set();
    extEventListeners.set(key, set);
  }
  set.add(listener);
  return () => { set?.delete(listener); };
}
