// 纯 Node 写归档：tar.gz（npm 包、Linux 便携包）、ar（.deb 外壳）、zip（Windows、.aar、.xcframework.zip）。
// 不调系统的 tar / zip / dpkg-deb：macOS 和 Windows 上没有 dpkg-deb，各家 tar 又会往包里塞自己的扩展头。
// 时间一律写死，同样的输入在同一台机器上打出来逐字节相同。
import { crc32, deflateRawSync, gzipSync, inflateRawSync } from 'node:zlib';

export interface Entry {
  name: string;
  data: Buffer;
  /** 默认 0644 */
  mode?: number;
  /** 强制使用 STORE 不压缩存储（Android 16KB 页对齐 APK 的 resources.arsc 与 lib/*.so 必须不压缩） */
  store?: boolean;
  /** 未压缩条目的文件数据在归档内的字节对齐边界（如 resources.arsc 传 4，Android 15+ lib/*.so 传 16384） */
  align?: number;
}
/** 1985-10-26，npm 自己打包也用这个时间。不能用 0：有的解包工具把 0 当成"没有时间" */
const MTIME = 499162500;

function header(name: string, size: number, mode: number, type: string): Buffer {
  const h = Buffer.alloc(512);
  let n = Buffer.from(name), prefix: Buffer = Buffer.alloc(0);
  if (n.length > 100) { // ustar：放不下就在某个 / 处拆成"前缀 + 名字"
    const cut = n.indexOf('/', n.length - 101);
    if (cut <= 0 || cut > 155) throw Error(`路径太长，tar 放不下：${name}`);
    prefix = n.subarray(0, cut);
    n = n.subarray(cut + 1);
  }
  const oct = (v: number, at: number, len: number) => h.write(v.toString(8).padStart(len - 1, '0'), at, 'latin1');
  n.copy(h, 0);
  oct(mode, 100, 8);
  oct(0, 108, 8); // uid、gid 都是 root：.deb 装出来的文件不能归某个普通用户
  oct(0, 116, 8);
  oct(size, 124, 12);
  oct(MTIME, 136, 12);
  h.fill(' ', 148, 156); // 算校验和时，校验和字段自己当空格
  h.write(type, 156, 'latin1');
  h.write('ustar\0' + '00', 257, 'latin1');
  h.write('root', 265, 'latin1');
  h.write('root', 297, 'latin1');
  prefix.copy(h, 345);
  h.write(`${h.reduce((s, b) => s + b, 0).toString(8).padStart(6, '0')}\0 `, 148, 'latin1');
  return h;
}
const pad = (n: number, to: number) => Buffer.alloc((to - (n % to)) % to);

/** 名字以 / 结尾的是目录 */
export function tar(entries: Entry[]): Buffer {
  const out: Buffer[] = [];
  for (const { name, data, mode } of entries) {
    const dir = name.endsWith('/');
    out.push(header(name, dir ? 0 : data.length, mode ?? (dir ? 0o755 : 0o644), dir ? '5' : '0'));
    if (!dir) out.push(data, pad(data.length, 512));
  }
  return Buffer.concat([...out, Buffer.alloc(1024)]);
}
export function tgz(entries: Entry[]): Buffer {
  const z = gzipSync(tar(entries), { level: 9 });
  z[9] = 0xff; // 这一字节记的是打包机的操作系统，抹掉，免得换台机器字节就不一样
  return z;
}

export function ar(entries: Entry[]): Buffer {
  const out: Buffer[] = [Buffer.from('!<arch>\n')];
  for (const { name, data, mode = 0o644 } of entries) {
    if (name.length > 16) throw Error(`ar 成员名太长：${name}`);
    out.push(Buffer.from(`${name.padEnd(16)}${String(MTIME).padEnd(12)}${'0'.padEnd(6)}${'0'.padEnd(6)}${`100${mode.toString(8)}`.padEnd(8)}${String(data.length).padEnd(10)}\`\n`));
    out.push(data);
    if (data.length % 2) out.push(Buffer.from('\n'));
  }
  return Buffer.concat(out);
}

export function zip(entries: Entry[]): Buffer {
  const out: Buffer[] = [], dir: Buffer[] = [];
  let at = 0;
  for (const { name, data, mode = 0o644, store = false, align = 0 } of entries) {
    const n = Buffer.from(name);
    const deflated = store || align > 1 ? null : deflateRawSync(data, { level: 9 });
    const stored = store || align > 1 || !deflated || deflated.length >= data.length;
    const body = stored ? data : deflated;
    let extra: Buffer = Buffer.alloc(0);
    if (stored && align > 1) {
      // 安卓的对齐标记：编号 0xD935、后面有几个字节、按多少对齐，再用 0 填满。已经对齐了也要写。
      // apksigner 签名时会挪动文件，靠“按多少对齐”重新对齐；漏写或写 0 它就不管了，.so 错开之后过不了谷歌商店的 16 KB 检查
      const len = 6 + ((align - ((at + 30 + n.length + 6) % align)) % align);
      extra = Buffer.alloc(len);
      extra.writeUInt16LE(0xd935, 0);
      extra.writeUInt16LE(len - 4, 2);
      extra.writeUInt16LE(align, 4);
    }
    const h = Buffer.alloc(26);
    h.writeUInt16LE(20, 0); // 解压要求的版本 2.0
    h.writeUInt16LE(0x0800, 2); // 文件名是 UTF-8
    h.writeUInt16LE(stored ? 0 : 8, 4);
    h.writeUInt16LE(((1985 - 1980) << 9) | (10 << 5) | 26, 8); // DOS 日期 1985-10-26，时间 0 点
    h.writeUInt32LE(crc32(data), 10);
    h.writeUInt32LE(body.length, 14);
    h.writeUInt32LE(data.length, 18);
    h.writeUInt16LE(n.length, 22);
    h.writeUInt16LE(extra.length, 24);
    const c = Buffer.alloc(46);
    c.write('PK\x01\x02', 0, 'latin1');
    c.writeUInt16LE((3 << 8) | 20, 4); // 3 = Unix，这样解包工具才认下面的权限位
    h.copy(c, 6);
    c.writeUInt16LE(0, 30); // 对齐填充只写入 Local File Header，Central Directory 保持 extra=0（与官方 zipalign 一致）
    c.writeUInt32LE(((0o100000 | mode) << 16) >>> 0, 38);
    c.writeUInt32LE(at, 42);
    dir.push(c, n);
    out.push(Buffer.from('PK\x03\x04', 'latin1'), h, n, extra, body);
    at += 30 + n.length + extra.length + body.length;
  }
  const size = dir.reduce((s, b) => s + b.length, 0), end = Buffer.alloc(22);
  end.write('PK\x05\x06', 0, 'latin1');
  end.writeUInt16LE(entries.length, 8);
  end.writeUInt16LE(entries.length, 10);
  end.writeUInt32LE(size, 12);
  end.writeUInt32LE(at, 16);
  return Buffer.concat([...out, ...dir, end]);
}

export interface ZipItem { name: string; method: number; dataOffset: number; size: number; readonly data: Buffer }
/** 只读解析 zip（.aar、.apk）。dataOffset 是内容在整个文件里的位置，查对齐用 */
export function unzip(b: Buffer): ZipItem[] {
  let e = b.length - 22;
  while (e >= 0 && b.readUInt32LE(e) !== 0x06054b50) e--;
  if (e < 0) throw Error('不是 zip 文件');
  const out: ZipItem[] = [];
  for (let i = 0, p = b.readUInt32LE(e + 16); i < b.readUInt16LE(e + 10); i++) {
    const nl = b.readUInt16LE(p + 28), el = b.readUInt16LE(p + 30), cl = b.readUInt16LE(p + 32), csize = b.readUInt32LE(p + 20), at = b.readUInt32LE(p + 42);
    const method = b.readUInt16LE(p + 10), dataOffset = at + 30 + b.readUInt16LE(at + 26) + b.readUInt16LE(at + 28), raw = b.subarray(dataOffset, dataOffset + csize);
    out.push({ name: b.toString('utf8', p + 46, p + 46 + nl), method, dataOffset, size: b.readUInt32LE(p + 24), get data() { return method === 0 ? raw : inflateRawSync(raw); } });
    p += 46 + nl + el + cl;
  }
  return out;
}
