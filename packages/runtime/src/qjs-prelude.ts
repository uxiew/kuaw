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

if (!g.performance) {
  const t0 = kuaw.now();
  g.performance = {
    timeOrigin: Date.now(),
    now: () => (kuaw.now() - t0) / 1e6,
  };
}

const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
if (!g.btoa) {
  g.btoa = (data: string): string => {
    const s = String(data);
    let out = '';
    for (let i = 0; i < s.length; i += 3) {
      const a = s.charCodeAt(i);
      const hasB = i + 1 < s.length, hasC = i + 2 < s.length;
      const b = hasB ? s.charCodeAt(i + 1) : 0;
      const c = hasC ? s.charCodeAt(i + 2) : 0;
      if (a > 0xff || b > 0xff || c > 0xff) {
        throw Object.assign(Error('btoa 仅支持 Latin1 单字节字符（UTF-8 请先经 TextEncoder 编码）'), { name: 'InvalidCharacterError' });
      }
      const n = (a << 16) | (b << 8) | c;
      out += B64[(n >> 18) & 63]! + B64[(n >> 12) & 63]! + (hasB ? B64[(n >> 6) & 63]! : '=') + (hasC ? B64[n & 63]! : '=');
    }
    return out;
  };
}

if (!g.atob) {
  g.atob = (encoded: string): string => {
    const s = String(encoded).replace(/[\t\n\f\r ]+/g, '');
    const pad = s.endsWith('==') ? 2 : s.endsWith('=') ? 1 : 0;
    if ((pad > 0 && s.length % 4 !== 0) || s.length % 4 === 1) {
      throw Object.assign(Error('非法的 Base64 字符串长度'), { name: 'InvalidCharacterError' });
    }
    const body = pad ? s.slice(0, -pad) : s;
    let out = '', buf = 0, bits = 0;
    for (let i = 0; i < body.length; i++) {
      const v = B64.indexOf(body[i]!);
      if (v < 0) throw Object.assign(Error('非法的 Base64 字符'), { name: 'InvalidCharacterError' });
      buf = (buf << 6) | v;
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        out += String.fromCharCode((buf >> bits) & 0xff);
      }
    }
    return out;
  };
}

if (!g.structuredClone) {
  const cloneVal = (val: any, seen: WeakMap<object, any>): any => {
    if (val === null || typeof val !== 'object') {
      if (typeof val === 'function' || typeof val === 'symbol') {
        throw Object.assign(Error('structuredClone 不支持克隆函数或 Symbol'), { name: 'DataCloneError' });
      }
      return val;
    }
    if (seen.has(val)) return seen.get(val);
    if (val instanceof Date) return new Date(val.getTime());
    if (val instanceof RegExp) return new RegExp(val.source, val.flags);
    if (val instanceof ArrayBuffer) {
      const copy = val.slice(0);
      seen.set(val, copy);
      return copy;
    }
    if (ArrayBuffer.isView(val)) {
      const bufCopy = cloneVal(val.buffer, seen) as ArrayBuffer;
      const Ctor = val.constructor as any;
      return val instanceof DataView
        ? new DataView(bufCopy, val.byteOffset, val.byteLength)
        : new Ctor(bufCopy, val.byteOffset, (val as any).length);
    }
    if (Array.isArray(val)) {
      const arr: any[] = new Array(val.length);
      seen.set(val, arr);
      for (let i = 0; i < val.length; i++) arr[i] = cloneVal(val[i], seen);
      return arr;
    }
    if (val instanceof Map) {
      const m = new Map();
      seen.set(val, m);
      val.forEach((v, k) => m.set(cloneVal(k, seen), cloneVal(v, seen)));
      return m;
    }
    if (val instanceof Set) {
      const st = new Set();
      seen.set(val, st);
      val.forEach(v => st.add(cloneVal(v, seen)));
      return st;
    }
    const obj: Record<string, any> = {};
    seen.set(val, obj);
    for (const k of Object.keys(val)) obj[k] = cloneVal(val[k], seen);
    return obj;
  };
  g.structuredClone = <T>(value: T): T => cloneVal(value, new WeakMap());
}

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
    _onChange?: () => void;
    constructor(init?: string | Record<string, string> | [string, string][] | URLSearchParams) {
      this._reset(init);
    }
    _reset(init?: string | Record<string, string> | [string, string][] | URLSearchParams) {
      this.items = [];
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
    append(k: string, v: string) { this.items.push([String(k), String(v)]); this._onChange?.(); }
    set(k: string, v: string) {
      const sk = String(k), sv = String(v);
      let hit = false;
      this.items = this.items.filter(([ik]) => {
        if (ik !== sk) return true;
        if (!hit) { hit = true; return true; }
        return false;
      }).map(([ik, iv]) => (ik === sk ? [ik, sv] : [ik, iv]));
      if (!hit) this.items.push([sk, sv]);
      this._onChange?.();
    }
    get(k: string): string | null { const f = this.items.find(([ik]) => ik === k); return f ? f[1] : null; }
    getAll(k: string): string[] { return this.items.filter(([ik]) => ik === k).map(([, v]) => v); }
    has(k: string): boolean { return this.items.some(([ik]) => ik === k); }
    delete(k: string) { this.items = this.items.filter(([ik]) => ik !== k); this._onChange?.(); }
    sort() { this.items.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0)); this._onChange?.(); }
    get size(): number { return this.items.length; }
    forEach(cb: (v: string, k: string) => void) { for (const [k, v] of this.items) cb(v, k); }
    *entries(): IterableIterator<[string, string]> { yield* this.items; }
    *keys(): IterableIterator<string> { for (const [k] of this.items) yield k; }
    *values(): IterableIterator<string> { for (const [, v] of this.items) yield v; }
    [Symbol.iterator]() { return this.entries(); }
    toString(): string {
      return this.items.map(([k, v]) => `${encodeURIComponent(k)}=${encodeURIComponent(v)}`).join('&');
    }
  };
}

if (!g.URL) {
  const DEF_PORT: Record<string, string> = { 'http:': '80', 'https:': '443', 'ws:': '80', 'wss:': '443' };
  const SPECIAL = new Set(['http:', 'https:', 'ws:', 'wss:', 'file:']);
  const SLASH2 = '/' + '/';
  const normPath = (raw: string): string => {
    const parts = raw.split('/');
    const out: string[] = [];
    for (let i = 0; i < parts.length; i++) {
      const seg = parts[i]!;
      if (seg === '.' || (seg === '' && i > 0 && i < parts.length - 1)) continue;
      if (seg === '..') { out.pop(); continue; }
      if (seg !== '' || i === parts.length - 1) out.push(seg);
    }
    const endsDir = raw.endsWith('/') || raw.endsWith('/.') || raw.endsWith('/..');
    let res = '/' + out.filter((s, idx) => !(s === '' && idx === out.length - 1)).join('/');
    if (endsDir && !res.endsWith('/')) res += '/';
    return res || '/';
  };

  g.URL = class URL {
    protocol = '';
    username = '';
    password = '';
    hostname = '';
    private _port = '';
    private _pathname = '/';
    private _search = '';
    private _hash = '';
    private _hasSlashes = true;
    private _syncing = false;
    readonly searchParams: any;

    constructor(input: string | URL, base?: string | URL) {
      this.searchParams = new g.URLSearchParams();
      this.searchParams._onChange = () => {
        if (this._syncing) return;
        const qs = this.searchParams.toString();
        this._search = qs ? `?${qs}` : '';
      };
      this._parse(String(input ?? ''), base !== undefined ? (base instanceof URL ? base : new URL(String(base))) : undefined);
    }

    private _parse(rawInput: string, base?: URL) {
      let s = rawInput.trim();
      const hashAt = s.indexOf('#');
      const rawHash = hashAt >= 0 ? s.slice(hashAt) : '';
      if (hashAt >= 0) s = s.slice(0, hashAt);
      const qAt = s.indexOf('?');
      const rawSearch = qAt >= 0 ? s.slice(qAt) : '';
      if (qAt >= 0) s = s.slice(0, qAt);

      const schemeMatch = /^([a-zA-Z][a-zA-Z\d+.-]*):(.*)$/.exec(s);
      if (schemeMatch && !(base && schemeMatch[1]!.toLowerCase() === base.protocol.slice(0, -1) && !schemeMatch[2]!.startsWith(SLASH2))) {
        this.protocol = `${schemeMatch[1]!.toLowerCase()}:`;
        const rest = schemeMatch[2]!;
        if (rest.startsWith(SLASH2) || SPECIAL.has(this.protocol)) {
          this._hasSlashes = true;
          const body = rest.replace(/^\/+/, '');
          if (this.protocol === 'file:' && rest.startsWith(SLASH2 + '/')) {
            this.hostname = '';
            this._port = '';
            this._pathname = normPath('/' + body);
          } else {
            const sl = body.indexOf('/');
            const authHost = sl >= 0 ? body.slice(0, sl) : body;
            const pathPart = sl >= 0 ? body.slice(sl) : '/';
            this._parseAuthority(authHost);
            this._pathname = normPath(pathPart);
          }
        } else {
          this._hasSlashes = false;
          this.hostname = '';
          this._port = '';
          this._pathname = rest;
        }
      } else if (base) {
        this.protocol = base.protocol;
        this._hasSlashes = base._hasSlashes;
        if (s.startsWith(SLASH2)) {
          const body = s.slice(2);
          const sl = body.indexOf('/');
          this._parseAuthority(sl >= 0 ? body.slice(0, sl) : body);
          this._pathname = normPath(sl >= 0 ? body.slice(sl) : '/');
        } else {
          this.username = base.username;
          this.password = base.password;
          this.hostname = base.hostname;
          this._port = base._port;
          if (!s) {
            this._pathname = base._pathname;
            if (!rawSearch) {
              this._setSearch(rawHash ? base._search : base._search);
              this._hash = rawHash && rawHash !== '#' ? rawHash : '';
              return;
            }
          } else if (s.startsWith('/')) {
            this._pathname = normPath(s);
          } else {
            const dir = base._pathname.slice(0, base._pathname.lastIndexOf('/') + 1);
            this._pathname = normPath(dir + s);
          }
        }
      } else {
        throw TypeError(`Invalid URL: ${rawInput}`);
      }
      this._setSearch(rawSearch);
      this._hash = rawHash && rawHash !== '#' ? rawHash : '';
    }

    private _parseAuthority(authHost: string) {
      const at = authHost.lastIndexOf('@');
      let hostPort = authHost;
      if (at >= 0) {
        const cred = authHost.slice(0, at);
        hostPort = authHost.slice(at + 1);
        const col = cred.indexOf(':');
        this.username = col >= 0 ? cred.slice(0, col) : cred;
        this.password = col >= 0 ? cred.slice(col + 1) : '';
      } else {
        this.username = '';
        this.password = '';
      }
      if (hostPort.startsWith('[')) {
        const rb = hostPort.indexOf(']');
        if (rb < 0) throw TypeError(`Invalid IPv6 URL host: ${authHost}`);
        this.hostname = hostPort.slice(0, rb + 1).toLowerCase();
        const rem = hostPort.slice(rb + 1);
        this.port = rem.startsWith(':') ? rem.slice(1) : '';
      } else {
        const col = hostPort.indexOf(':');
        this.hostname = (col >= 0 ? hostPort.slice(0, col) : hostPort).toLowerCase();
        this.port = col >= 0 ? hostPort.slice(col + 1) : '';
      }
      if (!this.hostname && this.protocol !== 'file:') throw TypeError(`Invalid URL host: ${authHost}`);
    }

    private _setSearch(raw: string) {
      this._syncing = true;
      const clean = raw && raw !== '?' ? (raw.startsWith('?') ? raw : `?${raw}`) : '';
      this._search = clean;
      this.searchParams._reset(clean);
      this._syncing = false;
    }

    get port(): string { return this._port; }
    set port(v: string) {
      const p = String(v ?? '').trim();
      if (!p) { this._port = ''; return; }
      const n = Number(p);
      if (!Number.isInteger(n) || n < 0 || n > 65535) throw TypeError(`Invalid URL port: ${v}`);
      const ps = String(n);
      this._port = DEF_PORT[this.protocol] === ps ? '' : ps;
    }
    get host(): string { return this._port ? `${this.hostname}:${this._port}` : this.hostname; }
    set host(v: string) { this._parseAuthority(String(v)); }
    get pathname(): string { return this._pathname; }
    set pathname(v: string) { this._pathname = this._hasSlashes ? normPath(v.startsWith('/') ? v : `/${v}`) : String(v); }
    get search(): string { return this._search; }
    set search(v: string) { this._setSearch(String(v ?? '')); }
    get hash(): string { return this._hash; }
    set hash(v: string) { const s = String(v ?? ''); this._hash = !s || s === '#' ? '' : (s.startsWith('#') ? s : `#${s}`); }
    get origin(): string {
      if (this.protocol === 'file:' || !this._hasSlashes || !this.hostname) return 'null';
      return `${this.protocol}${SLASH2}${this.host}`;
    }
    get href(): string {
      const auth = this.username || this.password ? `${this.username}${this.password ? `:${this.password}` : ''}@` : '';
      const prefix = this._hasSlashes ? `${this.protocol}${SLASH2}${auth}${this.host}` : this.protocol;
      return `${prefix}${this._pathname}${this._search}${this._hash}`;
    }
    set href(v: string) { this._parse(String(v)); }
    toString(): string { return this.href; }
    toJSON(): string { return this.href; }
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
