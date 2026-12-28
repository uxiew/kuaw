// QuickJS-NG 编解码与结构化深拷贝前奏：UTF-8 TextEncoder/TextDecoder（支持 stream:true 跨分块多字节续接）、RFC 4648 btoa/atob 与支持循环引用的 structuredClone。
const g = globalThis as any;
const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
const B64_LUT = /* @__PURE__ */ (() => {
  const t = new Int8Array(128).fill(-1);
  for (let i = 0; i < B64.length; i++) t[B64.charCodeAt(i)] = i;
  return t;
})();

export function utf8Encode(str: string): Uint8Array {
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

export function utf8Decode(bytes: Uint8Array): string {
  let out = '';
  for (let i = 0; i < bytes.length;) {
    const b0 = bytes[i++]!;
    if (b0 < 0x80) {
      out += String.fromCharCode(b0);
    } else if ((b0 & 0xe0) === 0xc0 && i < bytes.length && (bytes[i]! & 0xc0) === 0x80) {
      out += String.fromCharCode(((b0 & 0x1f) << 6) | (bytes[i++]! & 0x3f));
    } else if ((b0 & 0xf0) === 0xe0 && i + 1 < bytes.length && (bytes[i]! & 0xc0) === 0x80 && (bytes[i + 1]! & 0xc0) === 0x80) {
      out += String.fromCharCode(((b0 & 0x0f) << 12) | ((bytes[i++]! & 0x3f) << 6) | (bytes[i++]! & 0x3f));
    } else if ((b0 & 0xf8) === 0xf0 && i + 2 < bytes.length && (bytes[i]! & 0xc0) === 0x80 && (bytes[i + 1]! & 0xc0) === 0x80 && (bytes[i + 2]! & 0xc0) === 0x80) {
      const cp = (((b0 & 0x07) << 18) | ((bytes[i++]! & 0x3f) << 12) | ((bytes[i++]! & 0x3f) << 6) | (bytes[i++]! & 0x3f)) - 0x10000;
      out += String.fromCharCode(0xd800 + (cp >> 10), 0xdc00 + (cp & 0x3ff));
    } else {
      out += '\uFFFD';
    }
  }
  return out;
}

/** O(N) 查表将 Base64 ASCII 解码为原始 Uint8Array（供流式 HTTP 分块零拷贝还原） */
export function base64ToBytes(encoded: string): Uint8Array {
  try { const u = (Uint8Array as any).fromBase64?.(encoded); if (u) return u; } catch { /* 内容不合法：走下面，报和以前一样的错 */ }
  let end = encoded.length;
  while (end > 0 && encoded.charCodeAt(end - 1) <= 32) end--;
  if (!end) return new Uint8Array(0);
  const pad = encoded.charCodeAt(end - 1) === 61 ? (end > 1 && encoded.charCodeAt(end - 2) === 61 ? 2 : 1) : 0;
  const bodyEnd = end - pad;
  const out = new Uint8Array(Math.max(0, ((end >> 2) * 3) - pad));
  let o = 0, buf = 0, bits = 0;
  for (let i = 0; i < bodyEnd; i++) {
    const code = encoded.charCodeAt(i);
    if (code <= 32) continue;
    const v = code < 128 ? B64_LUT[code]! : -1;
    if (v < 0) throw Object.assign(Error('非法的 Base64 字符'), { name: 'InvalidCharacterError' });
    buf = (buf << 6) | v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (o < out.length) out[o++] = (buf >> bits) & 0xff;
    }
  }
  return o === out.length ? out : out.subarray(0, o);
}

/** O(N) 将原始二进制字节编码为标准 RFC 4648 Base64 ASCII 字符串（供 <Image :src="bytes"> 内联传输） */
export function bytesToBase64(bytes: Uint8Array): string {
  const fast = (bytes as any).toBase64?.(); // 引擎自带的，比下面逐字节拼快得多
  if (fast !== undefined) return fast;
  let out = '';
  const n = bytes.length;
  let i = 0;
  for (; i + 3 <= n; i += 3) {
    const v = (bytes[i]! << 16) | (bytes[i + 1]! << 8) | bytes[i + 2]!;
    out += B64[(v >> 18) & 63]! + B64[(v >> 12) & 63]! + B64[(v >> 6) & 63]! + B64[v & 63]!;
  }
  if (i < n) {
    const has2 = i + 1 < n;
    const v = (bytes[i]! << 16) | (has2 ? (bytes[i + 1]! << 8) : 0);
    out += B64[(v >> 18) & 63]! + B64[(v >> 12) & 63]! + (has2 ? B64[(v >> 6) & 63]! : '=') + '=';
  }
  return out;
}

function utf8ExpectedLen(lead: number): number {
  if (lead >= 0xc2 && lead <= 0xdf) return 2;
  if (lead >= 0xe0 && lead <= 0xef) return 3;
  if (lead >= 0xf0 && lead <= 0xf4) return 4;
  return 1;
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
    private carry: Uint8Array | null = null;
    decode(input?: ArrayBuffer | ArrayBufferView, options?: { stream?: boolean }): string {
      const incoming = !input
        ? new Uint8Array(0)
        : input instanceof ArrayBuffer
          ? new Uint8Array(input)
          : new Uint8Array(input.buffer, input.byteOffset, input.byteLength);
      let bytes = incoming;
      if (this.carry && this.carry.length > 0) {
        if (incoming.length === 0) {
          bytes = this.carry;
        } else {
          bytes = new Uint8Array(this.carry.length + incoming.length);
          bytes.set(this.carry, 0);
          bytes.set(incoming, this.carry.length);
        }
        this.carry = null;
      }
      if (!bytes.length) return '';
      if (options?.stream) {
        let cont = 0;
        while (cont < 3 && cont < bytes.length && (bytes[bytes.length - 1 - cont]! & 0xc0) === 0x80) cont++;
        const leadIdx = bytes.length - 1 - cont;
        if (leadIdx >= 0) {
          const need = utf8ExpectedLen(bytes[leadIdx]!);
          const have = bytes.length - leadIdx;
          if (need > 1 && have < need) {
            this.carry = bytes.slice(leadIdx);
            bytes = bytes.subarray(0, leadIdx);
          }
        }
      }
      return bytes.length ? utf8Decode(bytes) : '';
    }
  };
}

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
      const code = body.charCodeAt(i);
      const v = code < 128 ? B64_LUT[code]! : -1;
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
