// 应用图标：读用户给的 PNG，或者现画一个默认的，再转成 .icns、.ico 要的各种尺寸。
// 自己解 PNG 是因为各平台要的尺寸不同（Windows 任务栏 16～32，macOS 程序坞 512），直接塞一张大图，小尺寸会糊；
// 又不想为这一件事拖进一个图像库，所以只支持最常见的那种：8 位、非交错。别的格式报错说清楚怎么转。
import { readFileSync } from 'node:fs';
import { crc32, deflateSync, inflateSync } from 'node:zlib';

interface Image { size: number; /** RGBA，每像素 4 字节 */ px: Uint8Array }
export interface IconSet { /** 某个边长的 PNG */ png(size: number): Buffer; /** 某个边长的 RGBA 像素，没有乘过透明度 */ rgba(size: number): Uint8Array; /** 原图边长：再大就是硬放大，没有意义 */ max: number }

const SIG = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
function encode({ size, px }: Image): Buffer {
  const raw = Buffer.alloc((size * 4 + 1) * size);
  for (let y = 0; y < size; y++) raw.set(px.subarray(y * size * 4, (y + 1) * size * 4), y * (size * 4 + 1) + 1); // 每行第一个字节 0 = 不做行滤波
  const chunk = (type: string, data: Buffer) => {
    const b = Buffer.alloc(12 + data.length);
    b.writeUInt32BE(data.length, 0);
    b.write(type, 4, 'latin1');
    data.copy(b, 8);
    b.writeUInt32BE(crc32(b.subarray(4, 8 + data.length)), 8 + data.length);
    return b;
  };
  const head = Buffer.alloc(13);
  head.writeUInt32BE(size, 0);
  head.writeUInt32BE(size, 4);
  head[8] = 8; // 每通道 8 位
  head[9] = 6; // RGBA
  return Buffer.concat([SIG, chunk('IHDR', head), chunk('IDAT', deflateSync(raw, { level: 9 })), chunk('IEND', Buffer.alloc(0))]);
}

/**
 * 生成无 Alpha 通道的 24 位不透明 RGB PNG（IHDR colorType = 2）。
 * Apple App Store Connect（ITMS-90717）强制要求 1024×1024 商店主图标不得包含透明通道。
 */
export function opaquePng(icon: IconSet, size: number, bg: readonly [number, number, number] = [15, 23, 42]): Buffer {
  const src = icon.rgba(size);
  const stride = size * 3;
  const raw = Buffer.alloc((stride + 1) * size);
  for (let y = 0; y < size; y++) {
    const rowOff = y * (stride + 1);
    raw[rowOff] = 0;
    for (let x = 0; x < size; x++) {
      const s = (y * size + x) * 4;
      const d = rowOff + 1 + x * 3;
      const a = src[s + 3]! / 255;
      raw[d] = Math.round(src[s]! * a + bg[0] * (1 - a));
      raw[d + 1] = Math.round(src[s + 1]! * a + bg[1] * (1 - a));
      raw[d + 2] = Math.round(src[s + 2]! * a + bg[2] * (1 - a));
    }
  }
  const chunk = (type: string, data: Buffer) => {
    const b = Buffer.alloc(12 + data.length);
    b.writeUInt32BE(data.length, 0);
    b.write(type, 4, 'latin1');
    data.copy(b, 8);
    b.writeUInt32BE(crc32(b.subarray(4, 8 + data.length)), 8 + data.length);
    return b;
  };
  const head = Buffer.alloc(13);
  head.writeUInt32BE(size, 0);
  head.writeUInt32BE(size, 4);
  head[8] = 8; // 每通道 8 位
  head[9] = 2; // 24 位 RGB（无 Alpha 通道）
  return Buffer.concat([SIG, chunk('IHDR', head), chunk('IDAT', deflateSync(raw, { level: 9 })), chunk('IEND', Buffer.alloc(0))]);
}

function decode(file: string): Image {
  const b = readFileSync(file), fail = (why: string) => Error(`图标 ${file} ${why}`);
  if (!b.subarray(0, 8).equals(SIG)) throw fail('不是 PNG');
  const w = b.readUInt32BE(16), h = b.readUInt32BE(20), depth = b[24]!, type = b[25]!, interlace = b[28]!;
  if (w !== h) throw fail(`要是正方形，现在是 ${w}×${h}`);
  if (w < 256) throw fail(`至少 256×256，现在是 ${w}×${h}`);
  if (w > 4096) throw fail(`最大 4096×4096，现在是 ${w}×${h}`);
  const ch = { 0: 1, 2: 3, 3: 1, 4: 2, 6: 4 }[type];
  if (depth !== 8 || interlace || !ch) throw fail('要存成每通道 8 位、非交错的 PNG（用任意图片工具重新导出一次即可）');
  const idat: Buffer[] = [];
  let pal: Buffer | undefined, trns: Buffer | undefined;
  for (let p = 8; p + 12 <= b.length;) {
    const len = b.readUInt32BE(p), id = b.toString('latin1', p + 4, p + 8), data = b.subarray(p + 8, p + 8 + len);
    if (id === 'IDAT') idat.push(data); else if (id === 'PLTE') pal = data; else if (id === 'tRNS') trns = data;
    p += 12 + len;
  }
  const raw = inflateSync(Buffer.concat(idat)), stride = w * ch, px = new Uint8Array(w * w * 4);
  if (raw.length < (stride + 1) * w || (type === 3 && !pal)) throw fail('数据不完整');
  let prev = new Uint8Array(stride);
  for (let y = 0; y < w; y++) {
    const at = y * (stride + 1), filter = raw[at]!, row = Uint8Array.from(raw.subarray(at + 1, at + 1 + stride));
    for (let i = 0; i < stride; i++) {
      const a = i >= ch ? row[i - ch]! : 0, up = prev[i]!, c = i >= ch ? prev[i - ch]! : 0;
      if (filter === 1) row[i]! += a;
      else if (filter === 2) row[i]! += up;
      else if (filter === 3) row[i]! += (a + up) >> 1;
      else if (filter === 4) { const p = a + up - c, pa = Math.abs(p - a), pb = Math.abs(p - up), pc = Math.abs(p - c); row[i]! += pa <= pb && pa <= pc ? a : pb <= pc ? up : c; }
    }
    for (let x = 0; x < w; x++) {
      const s = x * ch, d = (y * w + x) * 4, v = row[s]!;
      if (type === 3) px.set([pal![v * 3]!, pal![v * 3 + 1]!, pal![v * 3 + 2]!, trns?.[v] ?? 255], d);
      else if (ch <= 2) px.set([v, v, v, ch === 2 ? row[s + 1]! : 255], d);
      else px.set([v, row[s + 1]!, row[s + 2]!, ch === 4 ? row[s + 3]! : 255], d);
    }
    prev = row;
  }
  return { size: w, px };
}

/** 按覆盖面积平均着缩小。颜色先乘透明度再平均，否则透明边缘会带出一圈黑边 */
function shrink(src: Image, size: number): Image {
  if (size === src.size) return src;
  const k = src.size / size, px = new Uint8Array(size * size * 4);
  for (let y = 0; y < size; y++) for (let x = 0; x < size; x++) {
    let r = 0, g = 0, b = 0, a = 0, area = 0;
    for (let sy = Math.floor(y * k); sy < Math.ceil((y + 1) * k); sy++) for (let sx = Math.floor(x * k); sx < Math.ceil((x + 1) * k); sx++) {
      const w = (Math.min(sx + 1, (x + 1) * k) - Math.max(sx, x * k)) * (Math.min(sy + 1, (y + 1) * k) - Math.max(sy, y * k));
      const s = (sy * src.size + sx) * 4, wa = w * src.px[s + 3]!;
      r += src.px[s]! * wa; g += src.px[s + 1]! * wa; b += src.px[s + 2]! * wa; a += wa; area += w;
    }
    if (a) px.set([Math.round(r / a), Math.round(g / a), Math.round(b / a), Math.round(a / area)], (y * size + x) * 4);
  }
  return { size, px };
}

/** 默认图标：蓝色圆角方块，里面是一个窗口轮廓的三块白色面板。每个尺寸都直接按坐标画，不缩放 */
function draw(size: number): Image {
  const px = new Uint8Array(size * size * 4), u = size / 256;
  const cover = (x: number, y: number, [l, t, r, b, rad]: number[]) => { // 像素中心到圆角矩形边缘的距离 → 0～1 的覆盖率
    const dx = Math.max(l! + rad! - x, x - (r! - rad!), 0), dy = Math.max(t! + rad! - y, y - (b! - rad!), 0);
    const inside = Math.min(x - l!, r! - x, y - t!, b! - y);
    return Math.max(0, Math.min(1, (dx && dy ? rad! - Math.hypot(dx, dy) : inside) * u + 0.5));
  };
  for (let j = 0; j < size; j++) for (let i = 0; i < size; i++) {
    const x = (i + 0.5) / u, y = (j + 0.5) / u, body = cover(x, y, [16, 16, 240, 240, 50]);
    if (!body) continue;
    const t = y / 256, white = Math.max(cover(x, y, [60, 64, 108, 192, 12]), cover(x, y, [122, 64, 196, 120, 12]), 0.72 * cover(x, y, [122, 134, 196, 192, 12]));
    const mix = (a: number, b: number) => { const c = a + (b - a) * t; return Math.round(c + (255 - c) * white); };
    px.set([mix(0x3b, 0x1d), mix(0x82, 0x4e), mix(0xf6, 0xd8), Math.round(body * 255)], (j * size + i) * 4);
  }
  return { size, px };
}

export function loadIcon(file?: string): IconSet {
  const src = file ? decode(file) : undefined, images = new Map<number, Image>(), pngs = new Map<number, Buffer>();
  const once = <T>(m: Map<number, T>, k: number, make: () => T): T => { if (!m.has(k)) m.set(k, make()); return m.get(k)!; };
  const image = (size: number) => once(images, size, () => (src ? shrink(src, size) : draw(size)));
  return { max: src?.size ?? 1024, rgba: size => image(size).px, png: size => once(pngs, size, () => encode(image(size))) };
}

/** macOS 图标。同一张图按"逻辑尺寸 @ 倍率"登记多次，访达和程序坞各取所需 */
export function icns(icon: IconSet): Buffer {
  const kinds: [string, number][] = [['ic11', 32], ['ic12', 64], ['ic07', 128], ['ic13', 256], ['ic08', 256], ['ic14', 512], ['ic09', 512], ['ic10', 1024]];
  const body = kinds.filter(([, size]) => size <= Math.max(256, icon.max)).flatMap(([type, size]) => {
    const data = icon.png(size), h = Buffer.alloc(8);
    h.write(type, 0, 'latin1');
    h.writeUInt32BE(data.length + 8, 4);
    return [h, data];
  });
  const head = Buffer.alloc(8), len = body.reduce((s, b) => s + b.length, 8);
  head.write('icns', 0, 'latin1');
  head.writeUInt32BE(len, 4);
  return Buffer.concat([head, ...body]);
}

/** Windows 图标里的一张小图：32 位位图。40 字节头 + 颜色 + 透明掩码，都是从最下面一行往上存 */
function dib(size: number, px: Uint8Array): Buffer {
  const maskRow = Math.ceil(size / 32) * 4, colors = size * size * 4, b = Buffer.alloc(40 + colors + maskRow * size); // 掩码每像素 1 位，每行补齐到 4 字节
  b.writeUInt32LE(40, 0);
  b.writeInt32LE(size, 4);
  b.writeInt32LE(size * 2, 8); // 高度要写两倍：格式规定它是颜色和掩码叠在一起的总高度，写一倍图标只剩上半截
  b.writeUInt16LE(1, 12);
  b.writeUInt16LE(32, 14);
  b.writeUInt32LE(b.length - 40, 20);
  for (let y = 0; y < size; y++) for (let x = 0; x < size; x++) {
    const s = ((size - 1 - y) * size + x) * 4, a = px[s + 3]!;
    if (a) b.set([px[s + 2]!, px[s + 1]!, px[s]!, a], 40 + (y * size + x) * 4); // BGRA
    else b[40 + colors + y * maskRow + (x >> 3)]! |= 0x80 >> (x & 7); // 全透明：颜色留 0、掩码置 1，不认透明度的老接口才不会画出黑底
  }
  return b;
}
/** Windows 图标要的几档，大的在前。和微软 rc.exe 一样：256 存 PNG（位图要 260 KB），小的存位图，签名和改资源的老工具不认 PNG 小图 */
export const icoImages = (icon: IconSet) => [256, 64, 48, 32, 24, 16].map(size => ({ size, data: size === 256 ? icon.png(size) : dib(size, icon.rgba(size)) }));
