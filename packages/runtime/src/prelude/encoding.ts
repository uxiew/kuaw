// QuickJS-NG 编解码与结构化深拷贝前奏：UTF-8 TextEncoder/TextDecoder、RFC 4648 btoa/atob 与支持循环引用的 structuredClone。
const g = globalThis as any;
const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';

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
