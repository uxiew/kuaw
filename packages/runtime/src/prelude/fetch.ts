// QuickJS-NG 异步与流式网络标准前奏：AbortController / AbortSignal、ReadableStream<Uint8Array>、Headers、Response 与直连 CMD_HTTP_STREAM 的流式 globalThis.fetch。
import { httpStream } from '../desktop.ts';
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

interface StreamSource<R> {
  start?: (controller: StreamCtrl<R>) => void;
  pull?: (controller: StreamCtrl<R>) => void;
  cancel?: (reason?: unknown) => void | Promise<void>;
}
interface StreamCtrl<R> {
  enqueue(chunk: R): void;
  close(): void;
  error(err?: unknown): void;
}

if (!g.ReadableStream) {
  class KuawReadableStream<R = Uint8Array> {
    private queue: R[] = [];
    private waiters: { resolve: (v: { value: R | undefined; done: boolean }) => void; reject: (e: unknown) => void }[] = [];
    private closed = false;
    private errored = false;
    private storedErr: unknown = undefined;
    private _locked = false;
    private pullFn?: (ctrl: StreamCtrl<R>) => void;
    private cancelFn?: (reason?: unknown) => void | Promise<void>;
    private readonly ctrl: StreamCtrl<R>;

    constructor(source?: StreamSource<R>) {
      this.pullFn = source?.pull;
      this.cancelFn = source?.cancel;
      this.ctrl = {
        enqueue: (chunk: R) => {
          if (this.closed || this.errored) return;
          const w = this.waiters.shift();
          if (w) w.resolve({ value: chunk, done: false });
          else this.queue.push(chunk);
        },
        close: () => {
          if (this.closed || this.errored) return;
          this.closed = true;
          this.cancelFn = undefined;
          while (this.waiters.length > 0) this.waiters.shift()!.resolve({ value: undefined, done: true });
        },
        error: (err?: unknown) => {
          if (this.closed || this.errored) return;
          this.errored = true;
          this.storedErr = err;
          this.queue.length = 0;
          this.cancelFn = undefined;
          // 仅拒绝当前正在 await read() 的等待者；若尚无消费者在等，则暂存于 storedErr，避免触发 QuickJS 未捕获 Promise 告警
          while (this.waiters.length > 0) this.waiters.shift()!.reject(err);
        },
      };
      source?.start?.(this.ctrl);
    }

    get locked(): boolean { return this._locked; }

    private async _cancelInternal(reason?: unknown): Promise<void> {
      this.queue.length = 0;
      if (!this.closed && !this.errored) {
        this.closed = true;
        while (this.waiters.length > 0) this.waiters.shift()!.resolve({ value: undefined, done: true });
      }
      const fn = this.cancelFn;
      this.cancelFn = undefined;
      if (fn) await fn(reason);
    }

    async cancel(reason?: unknown): Promise<void> {
      if (this._locked) throw TypeError('ReadableStream 已锁定，请通过 reader.cancel() 取消');
      await this._cancelInternal(reason);
    }

    getReader() {
      if (this._locked) throw TypeError('ReadableStream 已锁定');
      this._locked = true;
      let active = true;
      return {
        read: (): Promise<{ value: R | undefined; done: boolean }> => {
          if (!active) return Promise.reject(TypeError('Reader 已释放锁'));
          if (this.queue.length > 0) return Promise.resolve({ value: this.queue.shift()!, done: false });
          if (this.errored) return Promise.reject(this.storedErr);
          if (this.closed) return Promise.resolve({ value: undefined, done: true });
          const p = new Promise<{ value: R | undefined; done: boolean }>((resolve, reject) => {
            this.waiters.push({ resolve, reject });
          });
          this.pullFn?.(this.ctrl);
          return p;
        },
        cancel: async (reason?: unknown): Promise<void> => {
          if (!active) throw TypeError('Reader 已释放锁');
          await this._cancelInternal(reason);
        },
        releaseLock: () => {
          if (!active) return;
          active = false;
          this._locked = false;
        },
      };
    }

    tee(): [KuawReadableStream<R>, KuawReadableStream<R>] {
      const reader = this.getReader();
      const ctrls: [StreamCtrl<R> | null, StreamCtrl<R> | null] = [null, null];
      const canceled: [boolean, boolean] = [false, false];
      let reading = false;
      const pull = () => {
        if (reading) return;
        reading = true;
        reader.read().then(
          ({ value, done }) => {
            reading = false;
            if (done) {
              if (!canceled[0]) ctrls[0]?.close();
              if (!canceled[1]) ctrls[1]?.close();
              reader.releaseLock();
              return;
            }
            if (!canceled[0]) ctrls[0]?.enqueue(value as R);
            if (!canceled[1]) ctrls[1]?.enqueue(value as R);
          },
          err => {
            reading = false;
            if (!canceled[0]) ctrls[0]?.error(err);
            if (!canceled[1]) ctrls[1]?.error(err);
            reader.releaseLock();
          },
        );
      };
      const makeBranch = (idx: 0 | 1) =>
        new KuawReadableStream<R>({
          start(c) { ctrls[idx] = c; },
          pull,
          async cancel(reason) {
            canceled[idx] = true;
            if (canceled[0] && canceled[1]) {
              await reader.cancel(reason);
              reader.releaseLock();
            }
          },
        });
      return [makeBranch(0), makeBranch(1)];
    }

    async *[Symbol.asyncIterator](): AsyncIterableIterator<R> {
      const reader = this.getReader();
      let finished = false;
      try {
        for (;;) {
          const { value, done } = await reader.read();
          if (done) {
            finished = true;
            return;
          }
          yield value as R;
        }
      } finally {
        if (!finished) {
          try { await reader.cancel(); } catch {}
        }
        reader.releaseLock();
      }
    }
  }

  g.ReadableStream = KuawReadableStream;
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

  function concatChunks(chunks: readonly Uint8Array[], total: number): Uint8Array {
    if (chunks.length === 0) return new Uint8Array(0);
    if (chunks.length === 1) return chunks[0]!;
    const out = new Uint8Array(total);
    let off = 0;
    for (const c of chunks) {
      out.set(c, off);
      off += c.byteLength;
    }
    return out;
  }

  class KuawResponse {
    readonly status: number;
    readonly ok: boolean;
    readonly statusText: string;
    readonly headers: KuawHeaders;
    readonly url: string;
    private _body: any;
    private _used = false;

    constructor(
      body?: string | Uint8Array | ArrayBuffer | ReadableStream<Uint8Array> | null,
      init: { status?: number; statusText?: string; headers?: Record<string, string> | KuawHeaders; url?: string } = {},
    ) {
      this.status = init.status ?? 200;
      this.ok = this.status >= 200 && this.status < 300;
      this.statusText = init.statusText ?? (this.ok ? 'OK' : String(this.status));
      this.headers = init.headers instanceof KuawHeaders ? new KuawHeaders(init.headers) : new KuawHeaders(init.headers);
      this.url = init.url ?? '';
      if (body == null) {
        this._body = null;
      } else if (typeof (body as any).getReader === 'function') {
        this._body = body;
      } else {
        const bytes = typeof body === 'string'
          ? utf8Encode(body)
          : body instanceof ArrayBuffer
            ? new Uint8Array(body)
            : ArrayBuffer.isView(body)
              ? new Uint8Array(body.buffer, body.byteOffset, body.byteLength)
              : utf8Encode(String(body));
        this._body = new g.ReadableStream({
          start(c: StreamCtrl<Uint8Array>) {
            if (bytes.byteLength > 0) c.enqueue(bytes);
            c.close();
          },
        });
      }
    }

    get body(): ReadableStream<Uint8Array> | null { return this._body; }
    get bodyUsed(): boolean { return this._used || Boolean(this._body?.locked); }

    async bytes(): Promise<Uint8Array> {
      if (this._used) throw TypeError('Response body 已被消费');
      this._used = true;
      if (!this._body) return new Uint8Array(0);
      const reader = this._body.getReader();
      const chunks: Uint8Array[] = [];
      let total = 0;
      try {
        for (;;) {
          const { value, done } = await reader.read();
          if (done) break;
          if (value && value.byteLength > 0) {
            chunks.push(value);
            total += value.byteLength;
          }
        }
      } finally {
        reader.releaseLock();
      }
      return concatChunks(chunks, total);
    }

    async arrayBuffer(): Promise<ArrayBuffer> {
      const u8 = await this.bytes();
      return u8.byteOffset === 0 && u8.byteLength === u8.buffer.byteLength
        ? (u8.buffer as ArrayBuffer)
        : (u8.slice().buffer as ArrayBuffer);
    }

    async text(): Promise<string> {
      return utf8Decode(await this.bytes());
    }

    async json(): Promise<any> {
      return JSON.parse(await this.text());
    }

    clone(): KuawResponse {
      if (this.bodyUsed) throw TypeError('无法 clone 已消费的 Response');
      let clonedBody: any = null;
      if (this._body && typeof this._body.tee === 'function') {
        const [b1, b2] = this._body.tee();
        this._body = b1;
        clonedBody = b2;
      }
      return new KuawResponse(clonedBody, {
        status: this.status,
        statusText: this.statusText,
        headers: this.headers,
        url: this.url,
      });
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

    return await new Promise<KuawResponse>((resolve, reject) => {
      let headersArrived = false;
      let streamCtrl: StreamCtrl<Uint8Array> | null = null;
      let handle: ReturnType<typeof httpStream> | null = null;

      const bodyStream = new g.ReadableStream({
        start(c: StreamCtrl<Uint8Array>) { streamCtrl = c; },
        cancel(reason?: unknown) { handle?.abort(reason); },
      });

      handle = httpStream({
        url,
        method: init?.method,
        headers: hdrs.toRecord(),
        body: bodyStr,
        timeoutMs: init?.timeoutMs,
        signal: sig,
        onHeaders(info) {
          headersArrived = true;
          resolve(new KuawResponse(bodyStream, { status: info.status, headers: info.headers, url }));
        },
        onChunk(chunk) {
          streamCtrl?.enqueue(chunk);
        },
        onEnd() {
          streamCtrl?.close();
        },
        onError(err) {
          if (!headersArrived) reject(err);
          else streamCtrl?.error(err);
        },
      });
    });
  };
}
