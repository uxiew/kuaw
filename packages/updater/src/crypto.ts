// 零外部依赖密码学校验模块（Node 24 与嵌入式无 JIT QuickJS-NG 100% 同构）：
// - FIPS 180-4 增量流式 SHA-256（支持任意大小分块流式更新，零整包内存翻倍）
// - FIPS 180-4 SHA-512 + RFC 8032 / ZIP-215 严格规范化 Ed25519 公钥签名验证（拒绝 S >= L 可塑性与非法曲线点）
// - KUAW-UPDATE-V1 域隔离签名记录（同时锁死 appId、version、platform、size 与 sha256，在拉取二进制前即拦截降级/串平台/超大包 DoS）
import { base64ToBytes } from '@kuaw/runtime';

const HEX = '0123456789abcdef';

export function bytesToHex(bytes: Uint8Array): string {
  let out = '';
  for (let i = 0; i < bytes.length; i++) {
    const b = bytes[i]!;
    out += HEX[b >> 4]! + HEX[b & 15]!;
  }
  return out;
}

export function hexToBytes(hex: string): Uint8Array | null {
  const clean = hex.trim();
  if (clean.length === 0 || (clean.length & 1) !== 0 || !/^[0-9a-fA-F]+$/.test(clean)) return null;
  const out = new Uint8Array(clean.length >> 1);
  for (let i = 0; i < out.length; i++) {
    out[i] = Number.parseInt(clean.slice(i * 2, i * 2 + 2), 16);
  }
  return out;
}

/** 解析定长密钥或签名（兼容 Uint8Array、十六进制、标准 Base64 与 Base64URL） */
export function decodeFixedKeyBytes(input: Uint8Array | string, expectedLength: number): Uint8Array | null {
  if (input instanceof Uint8Array) return input.length === expectedLength ? input : null;
  if (typeof input !== 'string') return null;
  const s = input.trim();
  if (!s) return null;
  if (s.length === expectedLength * 2 && /^[0-9a-fA-F]+$/.test(s)) return hexToBytes(s);
  try {
    const b64 = s.replace(/-/g, '+').replace(/_/g, '/');
    const padded = b64 + '='.repeat((4 - (b64.length % 4)) % 4);
    if (!/^[A-Za-z0-9+/]+=*$/.test(padded)) return null;
    const raw = base64ToBytes(padded);
    return raw.length === expectedLength ? raw : null;
  } catch {
    return null;
  }
}

/** 恒定时间字节数组比较（防侧信道时序泄漏） */
export function constantTimeEqualBytes(a: Uint8Array, b: Uint8Array): boolean {
  if (a.length !== b.length) return false;
  let diff = 0;
  for (let i = 0; i < a.length; i++) diff |= a[i]! ^ b[i]!;
  return diff === 0;
}

/** 恒定时间 SHA-256 十六进制摘要比对 */
export function constantTimeEqualHex(a: string, b: string): boolean {
  const ba = hexToBytes(a), bb = hexToBytes(b);
  return Boolean(ba && bb && ba.length === 32 && constantTimeEqualBytes(ba, bb));
}

function utf8Bytes(input: Uint8Array | string): Uint8Array {
  if (input instanceof Uint8Array) return input;
  if (typeof TextEncoder !== 'undefined') return new TextEncoder().encode(input);
  const out: number[] = [];
  for (let i = 0; i < input.length; i++) {
    let c = input.charCodeAt(i);
    if (c < 0x80) out.push(c);
    else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 0x3f));
    else if (c >= 0xd800 && c <= 0xdbff && i + 1 < input.length) {
      const c2 = input.charCodeAt(i + 1);
      if (c2 >= 0xdc00 && c2 <= 0xdfff) {
        c = 0x10000 + (((c & 0x3ff) << 10) | (c2 & 0x3ff));
        i++;
        out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 0x3f), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
      } else {
        out.push(0xef, 0xbf, 0xbd);
      }
    } else {
      out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
    }
  }
  return new Uint8Array(out);
}

// ---------- FIPS 180-4 增量流式 SHA-256 ----------
const K256 = new Uint32Array([
  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
  0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
  0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
  0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
  0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
  0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
  0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
  0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
]);

export class Sha256 {
  private readonly h = new Uint32Array([
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
  ]);
  private readonly buf = new Uint8Array(64);
  private readonly w = new Uint32Array(64);
  private bufLen = 0;
  private totalBytes = 0n;
  private finished = false;

  private compress(block: Uint8Array, offset: number): void {
    const w = this.w, h = this.h;
    for (let i = 0; i < 16; i++) {
      const j = offset + i * 4;
      w[i] = ((block[j]! << 24) | (block[j + 1]! << 16) | (block[j + 2]! << 8) | block[j + 3]!) >>> 0;
    }
    for (let i = 16; i < 64; i++) {
      const x = w[i - 15]!, y = w[i - 2]!;
      const s0 = (((x >>> 7) | (x << 25)) ^ ((x >>> 18) | (x << 14)) ^ (x >>> 3)) >>> 0;
      const s1 = (((y >>> 17) | (y << 15)) ^ ((y >>> 19) | (y << 13)) ^ (y >>> 10)) >>> 0;
      w[i] = (w[i - 16]! + s0 + w[i - 7]! + s1) >>> 0;
    }
    let a = h[0]!, b = h[1]!, c = h[2]!, d = h[3]!, e = h[4]!, f = h[5]!, g = h[6]!, hh = h[7]!;
    for (let i = 0; i < 64; i++) {
      const S1 = (((e >>> 6) | (e << 26)) ^ ((e >>> 11) | (e << 21)) ^ ((e >>> 25) | (e << 7))) >>> 0;
      const ch = ((e & f) ^ ((~e) & g)) >>> 0;
      const t1 = (hh + S1 + ch + K256[i]! + w[i]!) >>> 0;
      const S0 = (((a >>> 2) | (a << 30)) ^ ((a >>> 13) | (a << 19)) ^ ((a >>> 22) | (a << 10))) >>> 0;
      const maj = ((a & b) ^ (a & c) ^ (b & c)) >>> 0;
      const t2 = (S0 + maj) >>> 0;
      hh = g; g = f; f = e; e = (d + t1) >>> 0;
      d = c; c = b; b = a; a = (t1 + t2) >>> 0;
    }
    h[0] = (h[0]! + a) >>> 0; h[1] = (h[1]! + b) >>> 0; h[2] = (h[2]! + c) >>> 0; h[3] = (h[3]! + d) >>> 0;
    h[4] = (h[4]! + e) >>> 0; h[5] = (h[5]! + f) >>> 0; h[6] = (h[6]! + g) >>> 0; h[7] = (h[7]! + hh) >>> 0;
  }

  update(input: Uint8Array | string): this {
    if (this.finished) throw Error('Sha256 实例已完成摘要计算，不可继续追加');
    const data = utf8Bytes(input);
    let off = 0, rem = data.length;
    this.totalBytes += BigInt(rem);
    if (this.bufLen > 0) {
      const take = Math.min(64 - this.bufLen, rem);
      this.buf.set(data.subarray(0, take), this.bufLen);
      this.bufLen += take;
      off += take;
      rem -= take;
      if (this.bufLen === 64) {
        this.compress(this.buf, 0);
        this.bufLen = 0;
      }
    }
    while (rem >= 64) {
      this.compress(data, off);
      off += 64;
      rem -= 64;
    }
    if (rem > 0) {
      this.buf.set(data.subarray(off, off + rem), 0);
      this.bufLen = rem;
    }
    return this;
  }

  digest(): Uint8Array {
    if (this.finished) throw Error('Sha256.digest() 只能调用一次');
    this.finished = true;
    const bits = this.totalBytes * 8n;
    this.buf[this.bufLen++] = 0x80;
    if (this.bufLen > 56) {
      this.buf.fill(0, this.bufLen, 64);
      this.compress(this.buf, 0);
      this.bufLen = 0;
    }
    this.buf.fill(0, this.bufLen, 56);
    for (let i = 0; i < 8; i++) {
      this.buf[56 + i] = Number((bits >> BigInt((7 - i) * 8)) & 0xffn);
    }
    this.compress(this.buf, 0);
    const out = new Uint8Array(32);
    for (let i = 0; i < 8; i++) {
      const v = this.h[i]!;
      out[i * 4] = (v >>> 24) & 0xff;
      out[i * 4 + 1] = (v >>> 16) & 0xff;
      out[i * 4 + 2] = (v >>> 8) & 0xff;
      out[i * 4 + 3] = v & 0xff;
    }
    return out;
  }

  digestHex(): string {
    return bytesToHex(this.digest());
  }
}

export function sha256(input: Uint8Array | string): Uint8Array {
  return new Sha256().update(input).digest();
}

export function sha256Hex(input: Uint8Array | string): string {
  return new Sha256().update(input).digestHex();
}

// ---------- FIPS 180-4 SHA-512（供 RFC 8032 Ed25519 使用） ----------
const M64 = 0xffffffffffffffffn;
const K512: readonly bigint[] = [
  0x428a2f98d728ae22n, 0x7137449123ef65cdn, 0xb5c0fbcfec4d3b2fn, 0xe9b5dba58189dbbcn,
  0x3956c25bf348b538n, 0x59f111f1b605d019n, 0x923f82a4af194f9bn, 0xab1c5ed5da6d8118n,
  0xd807aa98a3030242n, 0x12835b0145706fben, 0x243185be4ee4b28cn, 0x550c7dc3d5ffb4e2n,
  0x72be5d74f27b896fn, 0x80deb1fe3b1696b1n, 0x9bdc06a725c71235n, 0xc19bf174cf692694n,
  0xe49b69c19ef14ad2n, 0xefbe4786384f25e3n, 0x0fc19dc68b8cd5b5n, 0x240ca1cc77ac9c65n,
  0x2de92c6f592b0275n, 0x4a7484aa6ea6e483n, 0x5cb0a9dcbd41fbd4n, 0x76f988da831153b5n,
  0x983e5152ee66dfabn, 0xa831c66d2db43210n, 0xb00327c898fb213fn, 0xbf597fc7beef0ee4n,
  0xc6e00bf33da88fc2n, 0xd5a79147930aa725n, 0x06ca6351e003826fn, 0x142929670a0e6e70n,
  0x27b70a8546d22ffcn, 0x2e1b21385c26c926n, 0x4d2c6dfc5ac42aedn, 0x53380d139d95b3dfn,
  0x650a73548baf63den, 0x766a0abb3c77b2a8n, 0x81c2c92e47edaee6n, 0x92722c851482353bn,
  0xa2bfe8a14cf10364n, 0xa81a664bbc423001n, 0xc24b8b70d0f89791n, 0xc76c51a30654be30n,
  0xd192e819d6ef5218n, 0xd69906245565a910n, 0xf40e35855771202an, 0x106aa07032bbd1b8n,
  0x19a4c116b8d2d0c8n, 0x1e376c085141ab53n, 0x2748774cdf8eeb99n, 0x34b0bcb5e19b48a8n,
  0x391c0cb3c5c95a63n, 0x4ed8aa4ae3418acbn, 0x5b9cca4f7763e373n, 0x682e6ff3d6b2b8a3n,
  0x748f82ee5defb2fcn, 0x78a5636f43172f60n, 0x84c87814a1f0ab72n, 0x8cc702081a6439ecn,
  0x90befffa23631e28n, 0xa4506cebde82bde9n, 0xbef9a3f7b2c67915n, 0xc67178f2e372532bn,
  0xca273eceea26619cn, 0xd186b8c721c0c207n, 0xeada7dd6cde0eb1en, 0xf57d4f7fee6ed178n,
  0x06f067aa72176fban, 0x0a637dc5a2c898a6n, 0x113f9804bef90daen, 0x1b710b35131c471bn,
  0x28db77f523047d84n, 0x32caab7b40c72493n, 0x3c9ebe0a15c9bebcn, 0x431d67c49c100d4cn,
  0x4cc5d4becb3e42b6n, 0x597f299cfc657e2an, 0x5fcb6fab3ad6faecn, 0x6c44198c4a475817n,
];

const ror64 = (x: bigint, n: bigint): bigint => ((x >> n) | ((x << (64n - n)) & M64)) & M64;

export function sha512(...chunks: Uint8Array[]): Uint8Array {
  let total = 0;
  for (const c of chunks) total += c.length;
  const padZero = (112 - ((total + 1) % 128) + 128) % 128;
  const msg = new Uint8Array(total + 1 + padZero + 16);
  let pos = 0;
  for (const c of chunks) {
    msg.set(c, pos);
    pos += c.length;
  }
  msg[pos] = 0x80;
  const bits = BigInt(total) * 8n;
  for (let i = 0; i < 16; i++) {
    msg[msg.length - 1 - i] = Number((bits >> BigInt(i * 8)) & 0xffn);
  }

  let h0 = 0x6a09e667f3bcc908n, h1 = 0xbb67ae8584caa73bn, h2 = 0x3c6ef372fe94f82bn, h3 = 0xa54ff53a5f1d36f1n;
  let h4 = 0x510e527fade682d1n, h5 = 0x9b05688c2b3e6c1fn, h6 = 0x1f83d9abfb41bd6bn, h7 = 0x5be0cd19137e2179n;
  const w = new Array<bigint>(80).fill(0n);

  for (let off = 0; off < msg.length; off += 128) {
    for (let i = 0; i < 16; i++) {
      let v = 0n;
      for (let b = 0; b < 8; b++) v = (v << 8n) | BigInt(msg[off + i * 8 + b]!);
      w[i] = v;
    }
    for (let i = 16; i < 80; i++) {
      const x = w[i - 15]!, y = w[i - 2]!;
      const s0 = ror64(x, 1n) ^ ror64(x, 8n) ^ (x >> 7n);
      const s1 = ror64(y, 19n) ^ ror64(y, 61n) ^ (y >> 6n);
      w[i] = (w[i - 16]! + s0 + w[i - 7]! + s1) & M64;
    }
    let a = h0, b = h1, c = h2, d = h3, e = h4, f = h5, g = h6, h = h7;
    for (let i = 0; i < 80; i++) {
      const S1 = ror64(e, 14n) ^ ror64(e, 18n) ^ ror64(e, 41n);
      const ch = (e & f) ^ ((~e & M64) & g);
      const t1 = (h + S1 + ch + K512[i]! + w[i]!) & M64;
      const S0 = ror64(a, 28n) ^ ror64(a, 34n) ^ ror64(a, 39n);
      const maj = (a & b) ^ (a & c) ^ (b & c);
      const t2 = (S0 + maj) & M64;
      h = g; g = f; f = e; e = (d + t1) & M64;
      d = c; c = b; b = a; a = (t1 + t2) & M64;
    }
    h0 = (h0 + a) & M64; h1 = (h1 + b) & M64; h2 = (h2 + c) & M64; h3 = (h3 + d) & M64;
    h4 = (h4 + e) & M64; h5 = (h5 + f) & M64; h6 = (h6 + g) & M64; h7 = (h7 + h) & M64;
  }

  const out = new Uint8Array(64);
  const words = [h0, h1, h2, h3, h4, h5, h6, h7];
  for (let i = 0; i < 8; i++) {
    const v = words[i]!;
    for (let b = 0; b < 8; b++) out[i * 8 + b] = Number((v >> BigInt((7 - b) * 8)) & 0xffn);
  }
  return out;
}

// ---------- RFC 8032 / ZIP-215 严格规范化 Ed25519 验签 ----------
const ED_P = 0x7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffedn; // 2^255 - 19
const ED_L = 0x1000000000000000000000000000000014def9dea2f79cd65812631a5cf5d3edn;
const ED_D = 0x52036cee2b6ffe738cc740797779e89800700a4d4141d8ab75eb4dca135978a3n;
const ED_SQRT_M1 = 0x2b8324804fc1df0b2b4d00993dfbd7a72f431806ad2fe478c4ee1b274a0ea0b0n;
const ED_BX = 0x216936d3cd6e53fec0a4e231fdd6dc5c692cc7609525a7b2c9562d608f25d51an;
const ED_BY = 0x6666666666666666666666666666666666666666666666666666666666666658n;

interface ExtPoint {
  readonly X: bigint;
  readonly Y: bigint;
  readonly Z: bigint;
  readonly T: bigint;
}

const ED_ZERO: ExtPoint = { X: 0n, Y: 1n, Z: 1n, T: 0n };
const ED_BASE: ExtPoint = { X: ED_BX, Y: ED_BY, Z: 1n, T: (ED_BX * ED_BY) % ED_P };

const modP = (a: bigint): bigint => {
  const r = a % ED_P;
  return r < 0n ? r + ED_P : r;
};

function powModP(base: bigint, exp: bigint): bigint {
  let res = 1n, b = modP(base), e = exp;
  while (e > 0n) {
    if (e & 1n) res = (res * b) % ED_P;
    b = (b * b) % ED_P;
    e >>= 1n;
  }
  return res;
}

function bytesToBigIntLE(b: Uint8Array): bigint {
  let v = 0n;
  for (let i = b.length - 1; i >= 0; i--) v = (v << 8n) | BigInt(b[i]!);
  return v;
}

function edAdd(p: ExtPoint, q: ExtPoint): ExtPoint {
  const A = modP((p.Y - p.X) * (q.Y - q.X));
  const B = modP((p.Y + p.X) * (q.Y + q.X));
  const C = modP(2n * ED_D * p.T * q.T);
  const D = modP(2n * p.Z * q.Z);
  const E = modP(B - A);
  const F = modP(D - C);
  const G = modP(D + C);
  const H = modP(B + A);
  return { X: modP(E * F), Y: modP(G * H), Z: modP(F * G), T: modP(E * H) };
}

function edDouble(p: ExtPoint): ExtPoint {
  const A = modP(p.X * p.X);
  const B = modP(p.Y * p.Y);
  const C = modP(2n * p.Z * p.Z);
  const H = modP(A + B);
  const E = modP(H - (p.X + p.Y) * (p.X + p.Y));
  const G = modP(A - B);
  const F = modP(C + G);
  return { X: modP(E * F), Y: modP(G * H), Z: modP(F * G), T: modP(E * H) };
}

function edMul(p: ExtPoint, scalar: bigint): ExtPoint {
  let r = ED_ZERO, acc = p, k = scalar;
  while (k > 0n) {
    if (k & 1n) r = edAdd(r, acc);
    acc = edDouble(acc);
    k >>= 1n;
  }
  return r;
}

function edEqual(p: ExtPoint, q: ExtPoint): boolean {
  return modP(p.X * q.Z - q.X * p.Z) === 0n && modP(p.Y * q.Z - q.Y * p.Z) === 0n;
}

function decodeEdPoint(enc: Uint8Array): ExtPoint | null {
  if (enc.length !== 32) return null;
  const copy = enc.slice();
  const x0 = (copy[31]! >>> 7) & 1;
  copy[31]! &= 0x7f;
  const y = bytesToBigIntLE(copy);
  if (y >= ED_P) return null;
  const y2 = (y * y) % ED_P;
  const u = modP(y2 - 1n);
  const v = modP(ED_D * y2 + 1n);
  const v3 = modP(v * v * v);
  const uv7 = modP(u * v3 * v3 * v);
  let x = modP(u * v3 * powModP(uv7, (ED_P - 5n) / 8n));
  const vx2 = modP(v * x * x);
  if (vx2 === u) {
    // 直接命中平方根
  } else if (vx2 === modP(-u)) {
    x = modP(x * ED_SQRT_M1);
  } else {
    return null;
  }
  if (x === 0n && x0 === 1) return null;
  if (Number(x & 1n) !== x0) x = ED_P - x;
  return { X: x, Y: y, Z: 1n, T: (x * y) % ED_P };
}

/** 验证 RFC 8032 Ed25519 签名（公钥 32 字节，签名 64 字节，支持 Uint8Array / Hex / Base64） */
export function ed25519Verify(
  publicKey: Uint8Array | string,
  message: Uint8Array | string,
  signature: Uint8Array | string,
): boolean {
  const pk = decodeFixedKeyBytes(publicKey, 32);
  const sig = decodeFixedKeyBytes(signature, 64);
  if (!pk || !sig) return false;
  const A = decodeEdPoint(pk);
  if (!A || edEqual(A, ED_ZERO)) return false;
  const R = decodeEdPoint(sig.subarray(0, 32));
  if (!R) return false;
  const S = bytesToBigIntLE(sig.subarray(32, 64));
  if (S >= ED_L) return false;

  const msgBytes = utf8Bytes(message);
  const digest = sha512(sig.subarray(0, 32), pk, msgBytes);
  const k = bytesToBigIntLE(digest) % ED_L;

  // 乘余因子 8 检验 [8](S * B) == [8](R + k * A)，严格对齐 RFC 8032 / ZIP-215
  const lhs = edDouble(edDouble(edDouble(edMul(ED_BASE, S))));
  const rhs = edDouble(edDouble(edDouble(edAdd(R, edMul(A, k)))));
  return edEqual(lhs, rhs);
}

// ---------- KUAW-UPDATE-V1 域隔离签名记录 ----------
export const UPDATE_SIGNATURE_DOMAIN = 'kuaw-update-v1';

export interface SignedUpdateRecordInput {
  appId?: string;
  version: string;
  platform: string;
  size: number;
  sha256: string;
}

/** 生成被 Ed25519 签名的规范化多字段记录（防止篡改版本号降级、串平台替换或伪造超大 size 耗尽磁盘） */
export function formatUpdateSigningRecord(rec: SignedUpdateRecordInput): string {
  const appId = (rec.appId ?? '').trim();
  const version = rec.version.trim();
  const platform = rec.platform.trim();
  const size = Math.trunc(rec.size);
  const sha = rec.sha256.trim().toLowerCase();
  if (!version || !platform || !Number.isFinite(size) || size <= 0 || !/^[0-9a-f]{64}$/.test(sha)) {
    throw Error('更新签名记录字段不合法（需提供非空 version/platform、正整数 size 与 64 位十六进制 sha256）');
  }
  if (/[\r\n]/.test(appId) || /[\r\n]/.test(version) || /[\r\n]/.test(platform)) {
    throw Error('更新签名记录字段不得包含换行符');
  }
  return `${UPDATE_SIGNATURE_DOMAIN}\n${appId}\n${version}\n${platform}\n${size}\n${sha}`;
}

export function verifyUpdatePlatformEntry(
  publicKey: Uint8Array | string,
  rec: SignedUpdateRecordInput,
  signature: Uint8Array | string,
): boolean {
  try {
    const payload = formatUpdateSigningRecord(rec);
    return ed25519Verify(publicKey, payload, signature);
  } catch {
    return false;
  }
}
