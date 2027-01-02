// @kuaw/native/kotlin：调用应用自己用 Kotlin 写的安卓插件（native/platform/android/KuawPlugins.kt）。
// 不在安卓上时走 mock，所以 kuaw dev 和无头测试不用手机也能跑完整个流程，模拟逻辑用 TS 写，不用写 C。
import { callExtension, hasExtension, onExtensionEvent } from '@kuaw/runtime';

/** code 是 Kotlin 那边 KuawPluginException 的 code；没写的是 FAILED，没有这个插件是 NO_PLUGIN，不在安卓上又没给 mock 是 UNSUPPORTED */
export class KotlinPluginError extends Error {
  readonly code: string;
  constructor(code: string, message: string) {
    super(message);
    this.name = 'KotlinPluginError';
    this.code = code;
  }
}

/** 只写类型：methods 里每个方法最多一个参数，是能转成 JSON 的对象；events 是插件会主动发来的事件 */
export interface KotlinPluginShape { methods: object; events?: object }
type Methods<S extends KotlinPluginShape> = { [K in keyof S['methods']]: S['methods'][K] extends (...a: infer A) => infer R ? { args: A; res: Awaited<R> } : never };
type Events<S extends KotlinPluginShape> = NonNullable<S['events']>;

export interface KotlinPluginOptions<S extends KotlinPluginShape> {
  /** 会改动系统状态的方法写在这里：同一时刻只执行一个，按调用先后排队 */
  readonly serial?: readonly (keyof S['methods'] & string)[];
  /** 不在安卓上时用它代替。没写的方法调了会报 UNSUPPORTED */
  readonly mock?: { readonly [K in keyof S['methods']]?: (...args: Methods<S>[K]['args']) => Methods<S>[K]['res'] | Promise<Methods<S>[K]['res']> };
}
export interface KotlinPlugin<S extends KotlinPluginShape> {
  /** 现在调的是真插件（true）还是 mock（false） */
  readonly native: boolean;
  /** 失败时抛 KotlinPluginError */
  call<K extends keyof S['methods'] & string>(method: K, ...args: Methods<S>[K]['args']): Promise<Methods<S>[K]['res']>;
  /** 接插件用 host.emit 发来的事件，返回取消函数 */
  on<K extends keyof Events<S> & string>(event: K, handler: (data: Events<S>[K]) => void): () => void;
  /** 给 mock 用：假装插件发来一个事件 */
  emitMock<K extends keyof Events<S> & string>(event: K, data: Events<S>[K]): void;
}

export function defineKotlinPlugin<S extends KotlinPluginShape>(name: string, options: KotlinPluginOptions<S> = {}): KotlinPlugin<S> {
  if (!/^[A-Za-z][\w-]*$/.test(name)) throw TypeError(`插件名只能用字母、数字、_ 和 -，现在是 "${name}"`);
  const serial = new Set<string>(options.serial), mock = options.mock as Record<string, ((...a: unknown[]) => unknown) | undefined> | undefined;
  const listeners = new Map<string, Set<(data: any) => void>>(), fire = (event: string, data: unknown) => { for (const fn of [...(listeners.get(event) ?? [])]) fn(data); };
  let bound = false;
  return {
    get native() { return hasExtension('kotlin'); },
    async call(method, ...args) {
      if (!hasExtension('kotlin')) {
        const fn = mock?.[method];
        if (!fn) throw new KotlinPluginError('UNSUPPORTED', `${name}.${method} 只在安卓上能用，也没有写 mock`);
        return fn(...args) as never;
      }
      let text: string;
      try {
        text = (await callExtension('kotlin', serial.has(method) ? 'callSerial' : 'call', `${name}\n${method}\n${args[0] === undefined ? '' : JSON.stringify(args[0])}`)).text;
      } catch (e) {
        const said = e instanceof Error ? e.message : String(e), nl = said.indexOf('\n');
        throw nl > 0 ? new KotlinPluginError(said.slice(0, nl), said.slice(nl + 1)) : e;
      }
      return JSON.parse(text) as never;
    },
    on(event, handler) {
      if (!bound) {
        bound = true;
        onExtensionEvent('kotlin', (ev, data) => { if (ev.startsWith(`${name}.`)) fire(ev.slice(name.length + 1), data); });
      }
      let set = listeners.get(event);
      if (!set) listeners.set(event, set = new Set());
      set.add(handler);
      return () => { set.delete(handler); };
    },
    emitMock: fire,
  };
}
