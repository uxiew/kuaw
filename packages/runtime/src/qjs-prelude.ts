// QuickJS-NG 嵌入式运行时标准前奏：补齐 console、定时器、queueMicrotask，以及与 Node 24 开发态同构的
// TextEncoder / TextDecoder、URLSearchParams、AbortController、Headers、Response 与异步 globalThis.fetch。
// 在 Node 24 开发态下已有原生实现，不会覆盖任何内置全局对象。
import { httpRequest } from './desktop.ts';

type Timer = { id: number; at: number; fn: () => void };
const g = globalThis as any;

if (!g.console) {
  const safe = (x: unknown) => { try { return JSON.stringify(x) ?? String(x); } catch { return String(x); } };
  const p = (...a: any[]) => kuaw.log(a.map(x => (x && x.stack ? `${x}\n${x.stack}` : typeof x === 'object' ? safe(x) : String(x))).join(' '));
  g.console = { log: p, info: p, warn: p, error: p, debug: p };
}

if (!g.setTimeout) {
  let q: Timer[] = [], id = 0;
  const now = () => kuaw.now() / 1e6;
  g.setTimeout = (fn: (...a: any[]) => void, ms = 0, ...a: any[]) => { q.push({ id: ++id, at: now() + ms, fn: () => fn(...a) }); return id; };
  g.setInterval = (fn: (...a: any[]) => void, ms = 0, ...a: any[]) => {
    const me = ++id, go = () => { q.push({ id: me, at: now() + Math.max(1, ms), fn: () => { go(); fn(...a); } }); };
    go();
    return me;
  };
  g.clearTimeout = g.clearInterval = (i: number) => { q = q.filter(t => t.id !== i); };
  kuaw.ontimer = () => {
    const t = now(), due = q.filter(x => x.at <= t).sort((a, b) => a.at - b.at || a.id - b.id);
    for (const x of due) {
      if (!q.includes(x)) continue;
      q.splice(q.indexOf(x), 1);
      try { x.fn(); } catch (e) { console.error(e); }
    }
    return q.length ? Math.max(0, Math.min(...q.map(x => x.at)) - now()) : -1;
  };
}

g.queueMicrotask ??= (fn: () => void) => { Promise.resolve().then(fn); };

function utf8Encode(str: string): Uint8Array {
  const out: number[] = [];
  for (let i = 0; i < str.length; i++) {
    let c = str.charCodeAt(i);
    if (c >= 0xd800 && c <= 0xdbff && i + 1 < str.length) {
      const lo = str.charCodeAt(i + 1);
      if (lo >= 0xdc00 && lo <= 0xdfff) {
        c = 0x10000 + ((c - 0xd800) << 10) + (lo - 0xdc00);
        i++;
      }
    }
    if (c < 0x80) out.push(c);
    else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 0x3f));
    else if (c < 0x10000) out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
    else out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 0x3f), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
  }
  return new Uint8Array(out);
}

function utf8Decode(bytes: Uint8Array): string {
  let out = '';
  for (let i = 0; i < bytes.length;) {
    const b0 = bytes[i++]!;
    if (b0 < 0x80) {
      out += String.fromCharCode(b0);
    } else if ((b0 & 0xe0) === 0xc0 && i < bytes.length) {
      out += String.fromCharCode(((b0 & 0x1f) << 6) | (bytes[i++]! & 0x3f));
    } else if ((b0 & 0xf0) === 0xe0 && i + 1 < bytes.length) {
      out += String.fromCharCode(((b0 & 0x0f) << 12) | ((bytes[i++]! & 0x3f) << 6) | (bytes[i++]! & 0x3f));
    } else if ((b0 & 0xf8) === 0xf0 && i + 2 < bytes.length) {
      const cp = (((b0 & 0x07) << 18) | ((bytes[i++]! & 0x3f) << 12) | ((bytes[i++]! & 0x3f) << 6) | (bytes[i++]! & 0x3f)) - 0x10000;
      out += String.fromCharCode(0xd800 + (cp >> 10), 0xdc00 + (cp & 0x3ff));
    } else {
      out += '\uFFFD';
    }
  }
  return out;
}

if (!g.TextEncoder) {
  g.TextEncoder = class TextEncoder {
    readonly encoding = 'utf-8';
    encode(input = ''): Uint8Array { return utf8Encode(String(input)); }
  };
}

if (!g.TextDecoder) {
  g.TextDecoder = class TextDecoder {
    readonly encoding = 'utf-8';
    decode(input?: ArrayBuffer | ArrayBufferView): string {
      if (!input) return '';
      const u8 = input instanceof ArrayBuffer
        ? new Uint8Array(input)
        : new Uint8Array(input.buffer, input.byteOffset, input.byteLength);
      return utf8Decode(u8);
    }
  };
}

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

if (!g.URLSearchParams) {
  g.URLSearchParams = class URLSearchParams {
    private items: [string, string][] = [];
    constructor(init?: string | Record<string, string> | [string, string][] | URLSearchParams) {
      if (!init) return;
      if (typeof init === 'string') {
        const s = init.startsWith('?') ? init.slice(1) : init;
        for (const part of s.split('&')) {
          if (!part) continue;
          const eq = part.indexOf('=');
          const k = eq >= 0 ? part.slice(0, eq) : part;
          const v = eq >= 0 ? part.slice(eq + 1) : '';
          this.items.push([decodeURIComponent(k.replace(/\+/g, ' ')), decodeURIComponent(v.replace(/\+/g, ' '))]);
        }
      } else if (Array.isArray(init)) {
        for (const [k, v] of init) this.items.push([String(k), String(v)]);
      } else if (typeof (init as any).forEach === 'function') {
        (init as any).forEach((v: string, k: string) => this.items.push([k, v]));
      } else {
        for (const [k, v] of Object.entries(init)) this.items.push([k, String(v)]);
      }
    }
    append(k: string, v: string) { this.items.push([String(k), String(v)]); }
    set(k: string, v: string) {
      const sk = String(k), sv = String(v);
      let hit = false;
      this.items = this.items.filter(([ik]) => {
        if (ik !== sk) return true;
        if (!hit) { hit = true; return true; }
        return false;
      }).map(([ik, iv]) => (ik === sk ? [ik, sv] : [ik, iv]));
      if (!hit) this.items.push([sk, sv]);
    }
    get(k: string): string | null { const f = this.items.find(([ik]) => ik === k); return f ? f[1] : null; }
    getAll(k: string): string[] { return this.items.filter(([ik]) => ik === k).map(([, v]) => v); }
    has(k: string): boolean { return this.items.some(([ik]) => ik === k); }
    delete(k: string) { this.items = this.items.filter(([ik]) => ik !== k); }
    forEach(cb: (v: string, k: string) => void) { for (const [k, v] of this.items) cb(v, k); }
    *entries(): IterableIterator<[string, string]> { yield* this.items; }
    [Symbol.iterator]() { return this.entries(); }
    toString(): string {
      return this.items.map(([k, v]) => `${encodeURIComponent(k)}=${encodeURIComponent(v)}`).join('&');
    }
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
