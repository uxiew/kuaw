// QuickJS-NG WHATWG / RFC 3986 URL 与 URLSearchParams 双向实时联动实现。
const g = globalThis as any;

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
              this._setSearch(base._search);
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

export {};
