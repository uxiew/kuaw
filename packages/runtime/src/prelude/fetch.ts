// QuickJS-NG 异步网络标准前奏：AbortController / AbortSignal、Headers、Response 与直连系统原生 CMD_HTTP 的 globalThis.fetch。
import { httpRequest } from '../desktop.ts';
import { utf8Decode, utf8Encode } from './encoding.ts';

const g = globalThis as any;

if (!g.AbortController) {
  class KuawAbortSignal {
    aborted = false;
    reason: unknown = undefined;
    onabort: (() => void) | null = null;
    private ls = new Set<() => void>();
    addEventListener(type: string, fn: () => void) { if (type === 'abort') this.ls.add(fn); }
    removeEventListener(type: string, fn: () => void) { if (type === 'abort') this.ls.delete(fn); }
    throwIfAborted() { if (this.aborted) throw this.reason; }
    _fire(reason?: unknown) {
      if (this.aborted) return;
      this.aborted = true;
      const err = reason !== undefined ? reason : Object.assign(Error('请求已中止'), { name: 'AbortError' });
      this.reason = err;
      this.onabort?.();
      for (const fn of [...this.ls]) fn();
    }
  }
  g.AbortSignal = KuawAbortSignal;
  g.AbortController = class AbortController {
    readonly signal = new KuawAbortSignal();
    abort(reason?: unknown) { this.signal._fire(reason); }
  };
}

if (!g.fetch) {
  class KuawHeaders {
    private map = new Map<string, string>();
    constructor(init?: Record<string, string> | [string, string][] | KuawHeaders) {
      if (!init) return;
      if (init instanceof KuawHeaders) init.forEach((v, k) => this.map.set(k, v));
      else if (Array.isArray(init)) for (const [k, v] of init) this.append(k, v);
      else for (const [k, v] of Object.entries(init)) if (v != null) this.set(k, String(v));
    }
    set(k: string, v: string) { this.map.set(k.toLowerCase(), String(v)); }
    append(k: string, v: string) {
      const lk = k.toLowerCase(), cur = this.map.get(lk);
      this.map.set(lk, cur ? `${cur}, ${v}` : String(v));
    }
    get(k: string): string | null { return this.map.get(k.toLowerCase()) ?? null; }
    has(k: string): boolean { return this.map.has(k.toLowerCase()); }
    delete(k: string) { this.map.delete(k.toLowerCase()); }
    forEach(cb: (v: string, k: string) => void) { this.map.forEach((v, k) => cb(v, k)); }
    *entries(): IterableIterator<[string, string]> { yield* this.map.entries(); }
    [Symbol.iterator]() { return this.entries(); }
    toRecord(): Record<string, string> { return Object.fromEntries(this.map.entries()); }
  }

  class KuawResponse {
    readonly status: number;
    readonly ok: boolean;
    readonly statusText: string;
    readonly headers: KuawHeaders;
    readonly url: string;
    private readonly raw: string;
    constructor(body: string, init: { status?: number; statusText?: string; headers?: Record<string, string>; url?: string } = {}) {
      this.status = init.status ?? 200;
      this.ok = this.status >= 200 && this.status < 300;
      this.statusText = init.statusText ?? (this.ok ? 'OK' : String(this.status));
      this.headers = new KuawHeaders(init.headers);
      this.url = init.url ?? '';
      this.raw = body;
    }
    async text(): Promise<string> { return this.raw; }
    async json(): Promise<any> { return JSON.parse(this.raw); }
    async arrayBuffer(): Promise<ArrayBuffer> { return utf8Encode(this.raw).buffer as ArrayBuffer; }
    clone(): KuawResponse {
      return new KuawResponse(this.raw, { status: this.status, statusText: this.statusText, headers: this.headers.toRecord(), url: this.url });
    }
  }

  g.Headers ??= KuawHeaders;
  g.Response ??= KuawResponse;
  g.fetch = async (input: string | { url: string }, init?: { method?: string; headers?: any; body?: any; signal?: any; timeoutMs?: number }) => {
    const url = typeof input === 'string' ? input : String(input?.url ?? '');
    const sig = init?.signal;
    if (sig?.aborted) {
      await Promise.resolve();
      throw sig.reason ?? Object.assign(Error('请求已中止'), { name: 'AbortError' });
    }

    const hdrs = new KuawHeaders(init?.headers);
    let bodyStr: string | undefined;
    const rawBody = init?.body;
    if (rawBody != null) {
      if (typeof rawBody === 'string') {
        bodyStr = rawBody;
      } else if (g.URLSearchParams && rawBody instanceof g.URLSearchParams) {
        bodyStr = rawBody.toString();
        if (!hdrs.has('content-type')) hdrs.set('content-type', 'application/x-www-form-urlencoded;charset=UTF-8');
      } else if (rawBody instanceof ArrayBuffer) {
        bodyStr = utf8Decode(new Uint8Array(rawBody));
      } else if (ArrayBuffer.isView(rawBody)) {
        bodyStr = utf8Decode(new Uint8Array(rawBody.buffer, rawBody.byteOffset, rawBody.byteLength));
      } else {
        bodyStr = String(rawBody);
      }
    }

    const reqPromise = httpRequest({
      url,
      method: init?.method,
      headers: hdrs.toRecord(),
      body: bodyStr,
      timeoutMs: init?.timeoutMs,
    });

    const res = sig
      ? await new Promise<Awaited<ReturnType<typeof httpRequest>>>((resolve, reject) => {
          const onAbort = () => reject(sig.reason ?? Object.assign(Error('请求已中止'), { name: 'AbortError' }));
          sig.addEventListener?.('abort', onAbort);
          reqPromise.then(
            v => { sig.removeEventListener?.('abort', onAbort); resolve(v); },
            e => { sig.removeEventListener?.('abort', onAbort); reject(e); },
          );
        })
      : await reqPromise;

    return new KuawResponse(res.text, { status: res.status, headers: res.headers, url });
  };
}
