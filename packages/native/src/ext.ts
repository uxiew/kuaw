// @kuaw/native/ext：原生 C/Rust/Go/Zig/C++ 扩展插件（kuaw_ext_v1）同构桥与强类型用户扩展 SDK（defineExtension）。
// 让第三方开发者无需手写 JSON 编解码与事件派发胶水，即可像声明标准 TypeScript 接口一样扩展 kuaw 原生能力。
import {
  callExtension,
  callExtensionSync,
  hasExtension,
  listExtensions,
  listExtensionsAsync,
  onExtensionEvent,
  type ExtensionCallOptions,
  type ExtensionInfo,
  type ExtensionResult,
} from '@kuaw/runtime';

export {
  callExtension,
  callExtensionSync,
  hasExtension,
  listExtensions,
  listExtensionsAsync,
  onExtensionEvent,
  type ExtensionCallOptions,
  type ExtensionInfo,
  type ExtensionResult,
};

const utf8Enc = /* @__PURE__ */ (() => (typeof TextEncoder !== 'undefined' ? new TextEncoder() : null))();
const utf8Dec = /* @__PURE__ */ (() => (typeof TextDecoder !== 'undefined' ? new TextDecoder('utf-8') : null))();

/** 将字符串编码为紧凑 UTF-8 Uint8Array（可供 callExtension binary input 零拷贝直传） */
export function encodeUtf8(text: string): Uint8Array {
  if (utf8Enc) return utf8Enc.encode(text);
  const out: number[] = [];
  for (let i = 0; i < text.length; i++) {
    let cp = text.codePointAt(i)!;
    if (cp > 0xffff) i++;
    if (cp < 0x80) out.push(cp);
    else if (cp < 0x800) out.push(0xc0 | (cp >> 6), 0x80 | (cp & 0x3f));
    else if (cp < 0x10000) out.push(0xe0 | (cp >> 12), 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f));
    else out.push(0xf0 | (cp >> 18), 0x80 | ((cp >> 12) & 0x3f), 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f));
  }
  return new Uint8Array(out);
}

/** 将原生扩展零拷贝返回的 ArrayBuffer / Uint8Array 解码为 UTF-8 字符串 */
export function decodeUtf8(bytes: ArrayBuffer | Uint8Array | ArrayBufferView | null | undefined): string {
  if (!bytes) return '';
  const view = bytes instanceof ArrayBuffer
    ? new Uint8Array(bytes)
    : new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (!view.byteLength) return '';
  if (utf8Dec) return utf8Dec.decode(view);
  let s = '';
  for (let i = 0; i < view.length; i++) s += String.fromCharCode(view[i]!);
  return s;
}

export interface ExtensionSerializedPayload {
  readonly text?: string;
  readonly input?: ArrayBuffer | Uint8Array | ArrayBufferView | null;
  readonly transfer?: boolean;
}

export interface ExtensionMethodSpec<Req = void, Res = unknown, Sync extends boolean = false> {
  /** 是否调用标记了 KUAW_EXT_SYNC 的微秒级同步方法（默认 false 走后台 C Worker 线程池） */
  readonly sync?: Sync;
  /** 自定义入参编码器；缺省时自动按 JSON.stringify（undefined/void 传空串，string 原样透传）编码 */
  readonly serialize?: (req: Req) => ExtensionSerializedPayload | string;
  /** 自定义出参解码器；缺省时若 text 非空尝试 JSON.parse，否则返回原始 text */
  readonly deserialize?: (res: ExtensionResult) => Res;
}

export type InferExtensionMethod<S> = S extends ExtensionMethodSpec<infer Req, infer Res, infer Sync>
  ? [Req] extends [void | undefined]
    ? (req?: Req, options?: ExtensionCallOptions) => Sync extends true ? Res : Promise<Res>
    : undefined extends Req
      ? (req?: Req, options?: ExtensionCallOptions) => Sync extends true ? Res : Promise<Res>
      : (req: Req, options?: ExtensionCallOptions) => Sync extends true ? Res : Promise<Res>
  : never;

export interface DefineExtensionSchema<
  Methods extends Record<string, ExtensionMethodSpec<any, any, any>> = Record<string, never>,
  _Events extends Record<string, unknown> = Record<string, unknown>,
> {
  readonly methods?: Methods;
}

export interface DefinedExtension<
  Methods extends Record<string, ExtensionMethodSpec<any, any, any>> = Record<string, never>,
  Events extends Record<string, unknown> = Record<string, unknown>,
> {
  readonly name: string;
  /** 当前宿主是否已编入或动态加载该扩展 */
  isAvailable(): boolean;
  /** 原始异步调用（零拷贝双向 ArrayBuffer） */
  call(method: string, text?: string, options?: ExtensionCallOptions): Promise<ExtensionResult>;
  /** 原始同步调用（仅限 KUAW_EXT_SYNC） */
  callSync(method: string, text?: string, options?: ExtensionCallOptions): ExtensionResult;
  /** JSON 语义异步调用 */
  callJson<Res = unknown, Req = unknown>(method: string, payload?: Req, options?: ExtensionCallOptions): Promise<Res>;
  /** JSON 语义同步调用 */
  callJsonSync<Res = unknown, Req = unknown>(method: string, payload?: Req, options?: ExtensionCallOptions): Res;
  /** 订阅强类型扩展事件，返回取消订阅函数 */
  on<K extends keyof Events & string>(event: K, handler: (payload: Events[K], rawText: string) => void): () => void;
  /** 订阅该扩展下的全量原始事件 */
  onAny(handler: (event: string, data: unknown, rawText: string) => void): () => void;
  /** 根据 schema.methods 自动生成的强类型方法集合 */
  readonly methods: { readonly [K in keyof Methods]: InferExtensionMethod<Methods[K]> };
}

function defaultSerialize(req: unknown): string {
  if (req === undefined || req === null) return '';
  if (typeof req === 'string') return req;
  return JSON.stringify(req);
}

function defaultDeserialize<T>(res: ExtensionResult): T {
  const txt = res.text;
  if (!txt) return undefined as unknown as T;
  try {
    return JSON.parse(txt) as T;
  } catch {
    return txt as unknown as T;
  }
}

/**
 * 声明一个框架无关的强类型原生扩展客户端：
 * - 支持自定义 Rust / Go / Zig / C++ / C 动态插件（`kuaw plugin-init`）或 `--ext ./my_ext.c` 静态扩展；
 * - 零运行时反射膨胀，支持 `/* @__PURE__ *\/` 按需摇树。
 */
export function defineExtension<
  Methods extends Record<string, ExtensionMethodSpec<any, any, any>> = Record<string, never>,
  Events extends Record<string, unknown> = Record<string, unknown>,
>(
  name: string,
  schema?: DefineExtensionSchema<Methods, Events>,
): DefinedExtension<Methods, Events> {
  const extName = String(name).trim();
  if (!extName) throw TypeError('defineExtension: 扩展名不能为空');

  const methodsObj: Record<string, (...args: any[]) => any> = {};
  const specs = schema?.methods;
  if (specs) {
    for (const [methodName, spec] of Object.entries(specs)) {
      const encode = (req: unknown, callOpts?: ExtensionCallOptions): { text: string; opts?: ExtensionCallOptions } => {
        if (!spec.serialize) {
          return { text: defaultSerialize(req), opts: callOpts };
        }
        const packed = spec.serialize(req);
        if (typeof packed === 'string') {
          return { text: packed, opts: callOpts };
        }
        const merged: ExtensionCallOptions = {
          input: callOpts?.input !== undefined ? callOpts.input : packed.input,
          transfer: callOpts?.transfer !== undefined ? callOpts.transfer : packed.transfer,
        };
        return { text: packed.text ?? '', opts: merged };
      };
      const decode = spec.deserialize ?? defaultDeserialize;
      if (spec.sync) {
        methodsObj[methodName] = (req?: unknown, opts?: ExtensionCallOptions) => {
          const { text, opts: merged } = encode(req, opts);
          return decode(callExtensionSync(extName, methodName, text, merged));
        };
      } else {
        methodsObj[methodName] = async (req?: unknown, opts?: ExtensionCallOptions) => {
          const { text, opts: merged } = encode(req, opts);
          const res = await callExtension(extName, methodName, text, merged);
          return decode(res);
        };
      }
    }
  }

  return {
    name: extName,
    isAvailable: () => hasExtension(extName),
    call: (method, text = '', options) => callExtension(extName, method, text, options),
    callSync: (method, text = '', options) => callExtensionSync(extName, method, text, options),
    callJson: async <Res = unknown, Req = unknown>(method: string, payload?: Req, options?: ExtensionCallOptions) => {
      const res = await callExtension(extName, method, defaultSerialize(payload), options);
      return defaultDeserialize<Res>(res);
    },
    callJsonSync: <Res = unknown, Req = unknown>(method: string, payload?: Req, options?: ExtensionCallOptions) => {
      const res = callExtensionSync(extName, method, defaultSerialize(payload), options);
      return defaultDeserialize<Res>(res);
    },
    on: <K extends keyof Events & string>(event: K, handler: (payload: Events[K], rawText: string) => void) =>
      onExtensionEvent(extName, (evName, data, raw) => {
        if (evName !== event) return;
        handler(data as Events[K], raw);
      }),
    onAny: handler => onExtensionEvent(extName, handler),
    methods: methodsObj as { readonly [K in keyof Methods]: InferExtensionMethod<Methods[K]> },
  };
}
