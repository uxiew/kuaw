// 跨五端 WebAssembly 原生算力桥（WAMR 2.4.6 + Node/WebAssembly 同构回退）：
// - 在标准发布态单文件/安装包/移动端宿主中直通内置 WAMR 纯 C99 引擎（支持 .wasm 快速解释与 .aot 原生代码，后台 C Worker 线程池不卡 120Hz UI）；
// - 在 kuaw dev（Node 子进程未编入 ext-wasm）或纯 JS 环境中自动回退至标准 WebAssembly，保持 100% API 与二进制语义同构。
import { callExtension, callExtensionSync, hasExtension } from './ext.ts';

export type WasmValKind = 'i32' | 'i64' | 'f32' | 'f64' | 'other';
export type JsEngineId = 'qjs' | 'jsc' | 'node' | 'node-dev';

export interface WasmExportDesc {
  readonly name: string;
  readonly kind: 'func' | 'memory' | 'global' | 'table';
  readonly params?: readonly WasmValKind[];
  readonly results?: readonly WasmValKind[];
}

export interface WasmRuntimeInfo {
  readonly engine: 'wamr' | 'webassembly';
  readonly version: string;
  readonly aot: boolean;
  readonly fastInterp: boolean;
  readonly bulkMemory: boolean;
}

export interface WasmOpenOptions {
  /** 执行栈字节数（默认 131072 = 128 KB） */
  stackBytes?: number;
  /** WAMR 宿主托管堆字节数（默认 0，使用模块自身线性内存） */
  heapBytes?: number;
  /** 覆盖线性内存最大页数上限（64 KB/页，默认 0 沿用模块自身上限） */
  maxPages?: number;
}

export interface WasmBufferCallOptions {
  /** 期望输出的缓冲区最大字节数（> 0 时向 Wasm 函数传入 outOffset, outCap 并零拷贝返回输出 Uint8Array） */
  outputBytes?: number;
  /** 若为 true，则以 Wasm 函数返回的整数作为实际有效输出字节长度切片（默认 false，返回完整 outputBytes） */
  returnValueIsOutputLength?: boolean;
  /** 线性内存中用于放置输入/输出缓冲区的起始偏移（默认 65536 = 跳过第 0 页静态数据段） */
  scratchOffset?: number;
  /** 追加在 (inPtr, inLen[, outPtr, outCap]) 之后的额外 i32 标量参数 */
  extraArgs?: readonly number[];
  /** 是否将传入的 ArrayBuffer 所有权原地移交并 detach（默认 false） */
  transfer?: boolean;
}

export interface WasmBufferCallResult {
  /** Wasm 函数的整数返回值（i32 为 number，i64 超出安全整数范围时仍可通过 rawReturn 读取精确十进制文本） */
  readonly returnValue: number;
  readonly rawReturn: string;
  /** 当 outputBytes > 0 时返回的零拷贝输出字节视图，否则为 null */
  readonly output: Uint8Array | null;
}

export type WasmScalar = number | bigint;

export interface WasmModule {
  readonly id: number;
  readonly kind: 'bytecode' | 'aot' | 'webassembly';
  readonly memoryBytes: number;
  readonly exports: readonly WasmExportDesc[];
  /** 在后台独立 C Worker 线程异步执行导出函数（不阻塞 UI 主线程） */
  call(fn: string, args?: readonly WasmScalar[]): Promise<WasmScalar | WasmScalar[] | undefined>;
  /** 在当前 JS 线程微秒级同步直调导出函数 */
  callSync(fn: string, args?: readonly WasmScalar[]): WasmScalar | WasmScalar[] | undefined;
  /** 大块 ArrayBuffer/Uint8Array 异步批处理（自动扩容线性内存，C 层直拷，50 MB+ 日志/加解密/哈希零阻塞） */
  callBuffer(fn: string, input: Uint8Array | ArrayBuffer, options?: WasmBufferCallOptions): Promise<WasmBufferCallResult>;
  /** 大块 ArrayBuffer/Uint8Array 同步批处理 */
  callBufferSync(fn: string, input: Uint8Array | ArrayBuffer, options?: WasmBufferCallOptions): WasmBufferCallResult;
  readMemory(offset: number, length: number): Promise<Uint8Array>;
  writeMemory(offset: number, data: Uint8Array | ArrayBuffer): Promise<void>;
  growMemory(incPages: number): Promise<number>;
  close(): Promise<void>;
  closeSync(): void;
}

/** 返回当前宿主正在运行的 JS 引擎标识（'qjs' | 'jsc' | 'node' | 'node-dev'） */
export function jsEngineName(): JsEngineId {
  if (typeof kuaw !== 'undefined' && typeof kuaw.jsEngine === 'function') {
    return kuaw.jsEngine() as JsEngineId;
  }
  if (typeof process !== 'undefined' && Boolean((process as { versions?: { node?: string } }).versions?.node)) {
    return 'node-dev';
  }
  return 'qjs';
}

const hasGlobalWebAssembly = (): boolean =>
  typeof (globalThis as { WebAssembly?: unknown }).WebAssembly === 'object' &&
  (globalThis as { WebAssembly?: unknown }).WebAssembly !== null;

/** 查询当前宿主可用的 WebAssembly 算力引擎能力 */
export function wasmRuntimeInfo(): WasmRuntimeInfo {
  if (hasExtension('wasm')) {
    try {
      const r = callExtensionSync('wasm', 'info');
      return JSON.parse(r.text) as WasmRuntimeInfo;
    } catch {}
  }
  if (hasGlobalWebAssembly()) {
    return { engine: 'webassembly', version: 'v8-std', aot: false, fastInterp: true, bulkMemory: true };
  }
  throw Error('当前宿主未编入 wasm 算力扩展（请使用默认标准基底或传入 --ext wasm）');
}

function toBytes(bin: Uint8Array | ArrayBuffer): Uint8Array {
  return bin instanceof Uint8Array ? bin : new Uint8Array(bin);
}

function encodeScalarArgs(fnDesc: WasmExportDesc | undefined, args: readonly WasmScalar[]): Uint8Array {
  const params = fnDesc?.params;
  const count = params ? params.length : args.length;
  if (args.length < count) {
    throw RangeError(`Wasm 函数 "${fnDesc?.name ?? ''}" 需要 ${count} 个参数，实际传入 ${args.length} 个`);
  }
  const buf = new ArrayBuffer(count * 8);
  const dv = new DataView(buf);
  for (let i = 0; i < count; i++) {
    const v = args[i]!;
    const kind = params?.[i] ?? (typeof v === 'bigint' ? 'i64' : 'i32');
    const o = i * 8;
    if (kind === 'i64') dv.setBigInt64(o, typeof v === 'bigint' ? v : BigInt(Math.trunc(v)), true);
    else if (kind === 'f32') dv.setFloat32(o, Number(v), true);
    else if (kind === 'f64') dv.setFloat64(o, Number(v), true);
    else dv.setInt32(o, Number(v) | 0, true);
  }
  return new Uint8Array(buf);
}

function decodeScalarResults(buf: ArrayBuffer | null, countText: string): WasmScalar | WasmScalar[] | undefined {
  const n = Number(countText) | 0;
  if (n <= 0 || !buf) return undefined;
  const dv = new DataView(buf);
  const out: WasmScalar[] = [];
  for (let i = 0; i < n; i++) {
    const o = i * 9;
    const kind = dv.getUint8(o);
    if (kind === 1) out.push(dv.getBigInt64(o + 1, true));       // WASM_I64
    else if (kind === 2) out.push(dv.getFloat32(o + 1, true));   // WASM_F32
    else if (kind === 3) out.push(dv.getFloat64(o + 1, true));   // WASM_F64
    else out.push(dv.getInt32(o + 1, true));                     // WASM_I32
  }
  return out.length === 1 ? out[0] : out;
}

function formatOpenSpec(opts?: WasmOpenOptions): string {
  const st = Math.max(0, Math.trunc(opts?.stackBytes ?? 131072));
  const hp = Math.max(0, Math.trunc(opts?.heapBytes ?? 0));
  const mp = Math.max(0, Math.trunc(opts?.maxPages ?? 0));
  return `${st}\t${hp}\t${mp}`;
}

function formatBufSpec(id: number, fn: string, opts?: WasmBufferCallOptions): string {
  const outCap = Math.max(0, Math.trunc(opts?.outputBytes ?? 0));
  const off = Math.max(0, Math.trunc(opts?.scratchOffset ?? 65536));
  const flag = opts?.returnValueIsOutputLength ? 1 : 0;
  const extra = (opts?.extraArgs ?? []).map(x => String(Number(x) | 0));
  return [String(id), fn, String(outCap), String(off), String(flag), ...extra].join('\t');
}

function wrapWamrModule(meta: {
  id: number;
  kind: 'bytecode' | 'aot';
  memoryBytes: number;
  exports: WasmExportDesc[];
}): WasmModule {
  const fnMap = new Map<string, WasmExportDesc>();
  for (const e of meta.exports) if (e.kind === 'func') fnMap.set(e.name, e);
  let curMem = meta.memoryBytes;
  let closed = false;

  const guard = () => {
    if (closed) throw Error(`WasmModule(#${meta.id}) 已关闭`);
  };

  return {
    id: meta.id,
    kind: meta.kind,
    get memoryBytes() { return curMem; },
    exports: meta.exports,
    async call(fn, args = []) {
      guard();
      const packed = encodeScalarArgs(fnMap.get(fn), args);
      const r = await callExtension('wasm', 'call', `${meta.id}\t${fn}`, { input: packed });
      return decodeScalarResults(r.buffer, r.text);
    },
    callSync(fn, args = []) {
      guard();
      const packed = encodeScalarArgs(fnMap.get(fn), args);
      const r = callExtensionSync('wasm', 'call', `${meta.id}\t${fn}`, { input: packed });
      return decodeScalarResults(r.buffer, r.text);
    },
    async callBuffer(fn, input, options) {
      guard();
      const r = await callExtension('wasm', 'call_buf', formatBufSpec(meta.id, fn, options), {
        input,
        transfer: options?.transfer,
      });
      return {
        returnValue: Number(r.text),
        rawReturn: r.text,
        output: r.buffer ? new Uint8Array(r.buffer) : null,
      };
    },
    callBufferSync(fn, input, options) {
      guard();
      const r = callExtensionSync('wasm', 'call_buf', formatBufSpec(meta.id, fn, options), {
        input,
        transfer: options?.transfer,
      });
      return {
        returnValue: Number(r.text),
        rawReturn: r.text,
        output: r.buffer ? new Uint8Array(r.buffer) : null,
      };
    },
    async readMemory(offset, length) {
      guard();
      const r = await callExtension('wasm', 'mem_read', `${meta.id}\t${Math.trunc(offset)}\t${Math.trunc(length)}`);
      return r.buffer ? new Uint8Array(r.buffer) : new Uint8Array(0);
    },
    async writeMemory(offset, data) {
      guard();
      await callExtension('wasm', 'mem_write', `${meta.id}\t${Math.trunc(offset)}`, { input: data });
    },
    async growMemory(incPages) {
      guard();
      const r = await callExtension('wasm', 'mem_grow', `${meta.id}\t${Math.trunc(incPages)}`);
      curMem = Number(r.text) || curMem;
      return curMem;
    },
    async close() {
      if (closed) return;
      closed = true;
      await callExtension('wasm', 'unload', String(meta.id));
    },
    closeSync() {
      if (closed) return;
      closed = true;
      callExtensionSync('wasm', 'unload', String(meta.id));
    },
  };
}

let nextStdId = 10000;
function wrapStandardWebAssembly(bytes: Uint8Array): WasmModule {
  const WA = (globalThis as { WebAssembly?: any }).WebAssembly;
  if (!WA) throw Error('当前宿主未启用 WAMR 扩展且不存在全局 WebAssembly');
  const mod = new WA.Module(bytes);
  const inst = new WA.Instance(mod, {});
  const expList: WasmExportDesc[] = WA.Module.exports(mod).map((e: { name: string; kind: string }) => ({
    name: e.name,
    kind: (e.kind === 'function' ? 'func' : e.kind) as WasmExportDesc['kind'],
  }));
  const findMem = (): { buffer: ArrayBuffer; grow(pages: number): number } | null => {
    for (const v of Object.values(inst.exports)) {
      if (v && typeof v === 'object' && v instanceof WA.Memory) return v as any;
    }
    return null;
  };
  let closed = false;
  const id = ++nextStdId;
  const guard = () => { if (closed) throw Error(`WasmModule(#${id}) 已关闭`); };

  const runBuf = (fn: string, input: Uint8Array | ArrayBuffer, options?: WasmBufferCallOptions): WasmBufferCallResult => {
    guard();
    const f = inst.exports[fn];
    if (typeof f !== 'function') throw Error(`找不到指定的 Wasm 导出函数 "${fn}"`);
    const mem = findMem();
    if (!mem) throw Error('该 Wasm 模块未导出线性内存');
    const u8 = toBytes(input);
    const baseOff = Math.max(0, Math.trunc(options?.scratchOffset ?? 65536));
    const outCap = Math.max(0, Math.trunc(options?.outputBytes ?? 0));
    const outOff = (baseOff + u8.byteLength + 15) & ~15;
    const needEnd = outCap > 0 ? outOff + outCap : baseOff + u8.byteLength;
    if (needEnd > mem.buffer.byteLength) {
      const addPages = Math.ceil((needEnd - mem.buffer.byteLength) / 65536);
      mem.grow(addPages);
    }
    new Uint8Array(mem.buffer, baseOff, u8.byteLength).set(u8);
    const extra = (options?.extraArgs ?? []).map(x => Number(x) | 0);
    const raw = outCap > 0
      ? f(baseOff, u8.byteLength, outOff, outCap, ...extra)
      : f(baseOff, u8.byteLength, ...extra);
    const retNum = typeof raw === 'bigint' ? Number(raw) : (Number(raw ?? 0));
    let output: Uint8Array | null = null;
    if (outCap > 0) {
      const len = options?.returnValueIsOutputLength ? Math.max(0, Math.min(outCap, retNum)) : outCap;
      output = new Uint8Array(len);
      output.set(new Uint8Array(mem.buffer, outOff, len));
    }
    return { returnValue: retNum, rawReturn: String(raw ?? 0), output };
  };

  return {
    id,
    kind: 'webassembly',
    get memoryBytes() { return findMem()?.buffer.byteLength ?? 0; },
    exports: expList,
    async call(fn, args = []) { return this.callSync(fn, args); },
    callSync(fn, args = []) {
      guard();
      const f = inst.exports[fn];
      if (typeof f !== 'function') throw Error(`找不到指定的 Wasm 导出函数 "${fn}"`);
      return f(...args);
    },
    async callBuffer(fn, input, options) { return runBuf(fn, input, options); },
    callBufferSync(fn, input, options) { return runBuf(fn, input, options); },
    async readMemory(offset, length) {
      guard();
      const mem = findMem();
      if (!mem) throw Error('模块无默认内存');
      const out = new Uint8Array(length);
      out.set(new Uint8Array(mem.buffer, offset, length));
      return out;
    },
    async writeMemory(offset, data) {
      guard();
      const mem = findMem();
      if (!mem) throw Error('模块无默认内存');
      const u8 = toBytes(data);
      new Uint8Array(mem.buffer, offset, u8.byteLength).set(u8);
    },
    async growMemory(incPages) {
      guard();
      const mem = findMem();
      if (!mem) throw Error('模块无默认内存');
      if (incPages > 0) mem.grow(incPages);
      return mem.buffer.byteLength;
    },
    async close() { closed = true; },
    closeSync() { closed = true; },
  };
}

/** 异步加载并实例化 .wasm 字节码或预编译 .aot 原生模块（优先走内置 WAMR C Worker 线程池，零 UI 阻塞） */
export async function openWasm(binary: Uint8Array | ArrayBuffer, options?: WasmOpenOptions): Promise<WasmModule> {
  const bytes = toBytes(binary);
  const isNodePipe = typeof process !== 'undefined' && Boolean((process as { versions?: { node?: string } }).versions?.node);
  if (hasExtension('wasm')) {
    const r = await callExtension('wasm', 'load', formatOpenSpec(options), { input: bytes });
    return wrapWamrModule(JSON.parse(r.text));
  }
  if (isNodePipe) {
    try {
      const r = await callExtension('wasm', 'load', formatOpenSpec(options), { input: bytes });
      return wrapWamrModule(JSON.parse(r.text));
    } catch {
      return wrapStandardWebAssembly(bytes);
    }
  }
  if (hasGlobalWebAssembly()) {
    return wrapStandardWebAssembly(bytes);
  }
  throw Error('当前宿主未启用 wasm 原生算力扩展（请去掉 --slim 使用默认标准基底，或通过 kuaw build --ext wasm 编译）');
}

/** 同步加载并实例化 .wasm 或 .aot 模块 */
export function openWasmSync(binary: Uint8Array | ArrayBuffer, options?: WasmOpenOptions): WasmModule {
  const bytes = toBytes(binary);
  if (hasExtension('wasm')) {
    const r = callExtensionSync('wasm', 'load', formatOpenSpec(options), { input: bytes });
    return wrapWamrModule(JSON.parse(r.text));
  }
  if (hasGlobalWebAssembly()) {
    return wrapStandardWebAssembly(bytes);
  }
  throw Error('当前宿主未编入 wasm 原生算力扩展或处于跨进程管道模式（请改用异步 openWasm 或使用默认标准基底）');
}
