// 嵌入式引擎里的标准 WebSocket。连接和收发在 C 的后台线程（native/core/ws.c、platform/apple_ws.h），这里只管状态和事件。
// 和浏览器不同的两处：第二个参数可以是 { protocols, headers }（和 Node 一样，能带自己的请求头）；binaryType 默认是 'arraybuffer'，因为这里没有 Blob。
import { bindWsDispatcher } from '../desktop.ts';
import { batch, CMD, OP, WS_EV, WS_OP } from '../protocol.ts';
import { base64ToBytes, bytesToBase64, utf8Encode } from './encoding.ts';

const g = globalThis as any;

if (!g.WebSocket) {
  type Listener = ((e: any) => void) | { handleEvent(e: any): void };
  interface Options { protocols?: string | string[]; headers?: Record<string, string> | Iterable<[string, string]> }

  const MAX = 32 << 20; // 和 C 那边一条消息的上限一致
  const fail = (name: string, msg: string) => Object.assign(Error(msg), { name });
  const utf8Size = (s: string) => {
    if (/^[\x00-\x7f]*$/.test(s)) return s.length;
    let n = 0;
    for (let i = 0; i < s.length; i++) {
      const c = s.charCodeAt(i);
      if (c >= 0xd800 && c < 0xdc00) { n += 4; i++; } else n += c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
    }
    return n;
  };
  const all = new Map<number, WebSocket>();
  let last = 0;

  class WebSocket {
    static readonly CONNECTING = 0;
    static readonly OPEN = 1;
    static readonly CLOSING = 2;
    static readonly CLOSED = 3;
    readonly CONNECTING = 0;
    readonly OPEN = 1;
    readonly CLOSING = 2;
    readonly CLOSED = 3;
    readonly url: string;
    readonly extensions = '';
    readyState = 0;
    protocol = '';
    bufferedAmount = 0;
    onopen: ((e: any) => void) | null = null;
    onmessage: ((e: any) => void) | null = null;
    onerror: ((e: any) => void) | null = null;
    onclose: ((e: any) => void) | null = null;
    private readonly id: number;
    private ls: { type: string; fn: Listener; once: boolean }[] = [];

    constructor(url: string | { toString(): string }, arg: string | string[] | Options = []) {
      const o: Options = typeof arg === 'string' || Array.isArray(arg) ? { protocols: arg } : arg ?? {};
      let u: any;
      try { u = new g.URL(String(url)); } catch { throw fail('SyntaxError', `WebSocket 网址不对：${url}`); }
      if (/^https?:$/.test(u.protocol)) u.protocol = u.protocol.replace('http', 'ws');
      if (!/^wss?:$/.test(u.protocol) || !u.hostname) throw fail('SyntaxError', `WebSocket 网址要以 ws:// 或 wss:// 开头：${url}`);
      if (u.hash) throw fail('SyntaxError', `WebSocket 网址里不能带 #：${url}`);
      const ps = (typeof o.protocols === 'string' ? [o.protocols] : [...(o.protocols ?? [])]).map(String);
      if (ps.some((p, i) => !/^[!#$%&'*+\-.^_`|~\w]+$/.test(p) || ps.indexOf(p) !== i)) throw fail('SyntaxError', `子协议名不合法，或者重复了：${ps.join(', ')}`);
      const hs = o.headers ? [...(typeof (o.headers as any)[Symbol.iterator] === 'function' ? o.headers as Iterable<[string, string]> : Object.entries(o.headers))] : [];
      this.url = u.href;
      this.id = last = last >= 0x3fffffff ? 1 : last + 1;
      all.set(this.id, this);
      const head = hs.map(([k, v]) => `${String(k).replace(/[\r\n:]/g, '').trim()}: ${String(v).replace(/[\r\n]/g, ' ')}\n`).join('');
      this.cmd(WS_OP.OPEN, `${this.url}\n${ps.join(', ')}\n${head}`);
    }

    get binaryType() { return 'arraybuffer'; }
    set binaryType(v: string) { if (v !== 'arraybuffer') throw TypeError("这里没有 Blob，binaryType 只能是 'arraybuffer'"); }

    private cmd(op: number, payload: string) {
      batch.words(OP.CMD, [this.id, CMD.WS, this.id, op, payload]);
    }

    send(data: string | ArrayBuffer | ArrayBufferView) {
      if (this.readyState === 0) throw fail('InvalidStateError', '还没连上，等 open 事件之后再 send');
      const raw = data instanceof ArrayBuffer ? new Uint8Array(data) : ArrayBuffer.isView(data) ? new Uint8Array(data.buffer, data.byteOffset, data.byteLength) : null;
      const s = raw ? '' : (x => (x as any).toWellFormed?.() ?? x)(String(data)); // 半个表情符号要换成 �，不然对方会因为编码不对而断开
      const n = raw ? raw.byteLength : utf8Size(s);
      if (n > MAX) throw RangeError(`一条消息最大 32 MB，这条有 ${(n / 1048576).toFixed(1)} MB，拆开发`);
      this.bufferedAmount += n;
      if (this.readyState === 1) this.cmd(raw ? WS_OP.BIN : WS_OP.TEXT, raw ? bytesToBase64(raw) : s);
    }

    close(code?: number, reason = '') {
      if (code !== undefined && code !== 1000 && !(code >= 3000 && code <= 4999)) throw fail('InvalidAccessError', `关闭码只能是 1000 或 3000～4999，给的是 ${code}`);
      const why = String(reason);
      if (utf8Encode(why).length > 123) throw fail('SyntaxError', '关闭原因最多 123 个字节');
      if (this.readyState >= 2) return;
      if (this.readyState === 0) queueMicrotask(() => this._on(WS_EV.CLOSE, '1006\t0\t还没连上就关了')); // 不等后台线程：它可能正卡在查域名上，要几十秒才醒
      this.readyState = 2;
      this.cmd(WS_OP.CLOSE | (code ?? (why ? 1000 : 0)) << 16, why);
    }

    addEventListener(type: string, fn: Listener | null, opt?: boolean | { once?: boolean }) {
      if (fn && !this.ls.some(l => l.type === type && l.fn === fn)) this.ls.push({ type, fn, once: typeof opt === 'object' && Boolean(opt?.once) });
    }
    removeEventListener(type: string, fn: Listener | null) { this.ls = this.ls.filter(l => l.type !== type || l.fn !== fn); }
    dispatchEvent(e: any) {
      e.target ??= this;
      e.currentTarget = this;
      const run = (fn: Listener | null) => {
        try { typeof fn === 'function' ? fn.call(this, e) : fn?.handleEvent(e); } catch (err) { console.error(err); } // 一个监听出错，不能让后面的收不到消息
      };
      run((this as any)[`on${e.type}`]);
      for (const l of [...this.ls]) {
        if (l.type !== e.type) continue;
        if (l.once) this.removeEventListener(l.type, l.fn);
        run(l.fn);
      }
      return true;
    }

    /** @internal */
    _on(kind: number, text: string) {
      if (this.readyState === 3) return;
      if (kind === WS_EV.SENT) { this.bufferedAmount = Math.max(0, this.bufferedAmount - Number(text)); return; }
      if (kind === WS_EV.CLOSE) {
        all.delete(this.id);
        this.readyState = 3;
        const a = text.indexOf('\t'), b = text.indexOf('\t', a + 1), wasClean = text[a + 1] === '1', why = text.slice(b + 1);
        if (!wasClean) this.dispatchEvent({ type: 'error', message: why, error: Error(why) });
        this.dispatchEvent({ type: 'close', code: Number(text.slice(0, a)), reason: wasClean ? why : '', wasClean });
        return;
      }
      if (kind === WS_EV.OPEN) {
        this.readyState = 1;
        this.protocol = text;
        this.dispatchEvent({ type: 'open' });
        return;
      }
      if (this.readyState !== 1) return;
      let data: string | ArrayBuffer = text;
      if (kind === WS_EV.BIN) {
        const u8 = base64ToBytes(text);
        data = u8.byteLength === u8.buffer.byteLength ? u8.buffer as ArrayBuffer : u8.slice().buffer as ArrayBuffer;
      }
      this.dispatchEvent({ type: 'message', data, origin: this.url.split('/', 3).join('/'), lastEventId: '' });
    }
  }
  bindWsDispatcher((id, kind, text) => all.get(id)?._on(kind, text));
  g.WebSocket = WebSocket;
}
