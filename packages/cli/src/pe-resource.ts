// 往 Windows .exe 里写资源段（.rsrc）：图标、版本信息、清单。纯 TypeScript，不需要 rc.exe、rcedit。
//
// 顺序不能反：必须先写资源、再封 JS 包（packPeBuffer）。JS 载荷在文件末尾，位置是写死的绝对偏移；
// 封完包再插一个段，后面的内容整体后移，程序启动时就读不到 JS，窗口是空白的。
// 传进来的如果已经封过包，这里会先把旧载荷切掉，返回的一定是干净的空壳。
import { overlayStart } from './packer.ts';

export interface PeResources {
  icons: { size: number; data: Buffer }[];
  /** 四段版本号，如 [2, 0, 0, 0] */
  version: [number, number, number, number];
  /** 资源管理器"属性 → 详细信息"里显示的那些字段 */
  strings: { FileDescription: string; ProductName: string; FileVersion: string; ProductVersion: string; LegalCopyright: string; OriginalFilename: string; CompanyName?: string };
}
const RT = { ICON: 3, GROUP_ICON: 14, VERSION: 16, MANIFEST: 24 };
const EN_US = 0x0409, UTF16 = 0x04b0;
const align = (n: number, a: number) => Math.ceil(n / a) * a;

// 按显示器各自的缩放比绘制（不写的话系统会先按 100% 画再拉伸，高分屏上发糊）；supportedOS 是 Windows 10 / 11 共用的那个编号
const MANIFEST = `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3"><security><requestedPrivileges><requestedExecutionLevel level="asInvoker" uiAccess="false"/></requestedPrivileges></security></trustInfo>
  <compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1"><application><supportedOS Id="{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"/></application></compatibility>
  <application xmlns="urn:schemas-microsoft-com:asm.v3"><windowsSettings>
    <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true/pm</dpiAware>
    <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2</dpiAwareness>
  </windowsSettings></application>
</assembly>
`;

/** 版本信息里的一个节点：长度、值长度、类型、UTF-16 名字、值、子节点，各部分按 4 字节对齐 */
function node(key: string, text: boolean, value: Buffer, kids: Buffer[] = []): Buffer {
  const k = Buffer.from(`${key}\0`, 'utf16le'), parts: Buffer[] = [];
  let at = 0;
  const put = (b: Buffer) => { const p = align(at, 4) - at; parts.push(Buffer.alloc(p), b); at += p + b.length; };
  const head = Buffer.alloc(6);
  head.writeUInt16LE(text ? value.length / 2 : value.length, 2); // 文字的长度按字符数算，二进制按字节数算
  head.writeUInt16LE(text ? 1 : 0, 4);
  put(Buffer.concat([head, k]));
  if (value.length) put(value);
  for (const c of kids) put(c);
  const out = Buffer.concat(parts);
  out.writeUInt16LE(out.length, 0);
  return out;
}
function versionInfo({ version: [a, b, c, d], strings }: PeResources): Buffer {
  const none = Buffer.alloc(0), fixed = Buffer.alloc(52), ms = ((a << 16) | b) >>> 0, ls = ((c << 16) | d) >>> 0;
  [0xfeef04bd, 0x00010000, ms, ls, ms, ls, 0x3f, 0, 0x00040004, 1, 0, 0, 0].forEach((v, i) => fixed.writeUInt32LE(v, i * 4)); // 签名、结构版本、文件版本、产品版本、标志掩码、标志、NT 系统、应用程序
  const table = Object.entries(strings).filter(([, v]) => v).map(([k, v]) => node(k, true, Buffer.from(`${v}\0`, 'utf16le'))), lang = Buffer.alloc(4);
  lang.writeUInt16LE(EN_US, 0);
  lang.writeUInt16LE(UTF16, 2);
  return node('VS_VERSION_INFO', false, fixed, [
    node('StringFileInfo', true, none, [node('040904b0', true, none, table)]),
    node('VarFileInfo', true, none, [node('Translation', false, lang)]),
  ]);
}

/** 资源段内容。三层目录：类型 → 编号 → 语言，最后指向数据。数据地址是相对整个程序映像的，所以要先知道段放在哪（va） */
function buildSection(res: PeResources, va: number): Buffer {
  const group = Buffer.alloc(6 + res.icons.length * 14);
  group.writeUInt16LE(1, 2);
  group.writeUInt16LE(res.icons.length, 4);
  res.icons.forEach(({ size, data }, i) => {
    const o = 6 + i * 14;
    group[o] = group[o + 1] = size % 256; // 256 记作 0
    group.writeUInt16LE(1, o + 4);
    group.writeUInt16LE(32, o + 6);
    group.writeUInt32LE(data.length, o + 8);
    group.writeUInt16LE(i + 1, o + 12);
  });
  const items: [type: number, id: number, data: Buffer][] = [ // 类型、编号都必须从小到大，系统是二分查找的
    ...res.icons.map(({ data }, i): [number, number, Buffer] => [RT.ICON, i + 1, data]),
    [RT.GROUP_ICON, 1, group], [RT.VERSION, 1, versionInfo(res)], [RT.MANIFEST, 1, Buffer.from(MANIFEST)],
  ];
  const types = [...new Set(items.map(i => i[0]))], dirSize = (n: number) => 16 + n * 8;
  const idDirs = dirSize(types.length), langDirs = idDirs + types.reduce((s, t) => s + dirSize(items.filter(i => i[0] === t).length), 0);
  const entries = langDirs + items.length * dirSize(1), dataAt = align(entries + items.length * 16, 8);
  let end = dataAt;
  const at = items.map(([, , d]) => { const p = end; end = align(end + d.length, 8); return p; });
  const out = Buffer.alloc(end), SUB = 0x80000000;
  const dir = (o: number, list: [id: number, target: number][]) => {
    out.writeUInt16LE(list.length, o + 14); // 全是数字编号，没有用名字的
    list.forEach(([id, target], i) => { out.writeUInt32LE(id, o + 16 + i * 8); out.writeUInt32LE(target >>> 0, o + 20 + i * 8); });
  };
  let idDir = idDirs, k = 0;
  dir(0, types.map(t => {
    const mine = items.filter(i => i[0] === t), o = idDir;
    idDir += dirSize(mine.length);
    dir(o, mine.map(([, id, data]) => {
      const lang = langDirs + k * dirSize(1), entry = entries + k * 16;
      dir(lang, [[EN_US, entry]]);
      out.writeUInt32LE(va + at[k]!, entry);
      out.writeUInt32LE(data.length, entry + 4);
      data.copy(out, at[k]!);
      k++;
      return [id, lang + SUB];
    }));
    return [t, o + SUB];
  }));
  return out;
}

export function injectPeResources(exe: Buffer, res: PeResources): Buffer {
  const pe = exe.length >= 64 && exe.toString('latin1', 0, 2) === 'MZ' ? exe.readUInt32LE(0x3c) : -1, opt = pe + 24;
  if (pe < 0 || opt + 240 > exe.length || exe.toString('latin1', pe, pe + 4) !== 'PE\0\0' || exe.readUInt16LE(opt) !== 0x20b) throw Error('不是 64 位的 Windows 可执行文件');
  const secAlign = exe.readUInt32LE(opt + 32), fileAlign = exe.readUInt32LE(opt + 36), headers = exe.readUInt32LE(opt + 60), table = opt + exe.readUInt16LE(pe + 20);
  const dataDir = (i: number) => opt + 112 + i * 8, sec = (i: number) => table + i * 40, last = exe.readUInt16LE(pe + 6) - 1;
  const cert = exe.readUInt32LE(dataDir(4));
  let end = cert ? overlayStart(exe.subarray(0, cert)) : overlayStart(exe), n = last + 1; // 改过内容，旧签名一定失效，连证书一起丢掉
  if (exe.toString('latin1', sec(last), sec(last) + 8) === '.rsrc\0\0\0') { end = exe.readUInt32LE(sec(last) + 20); n = last; } // 已经有资源段而且在最后：换掉它，重复执行不会越写越大
  if (sec(n) + 40 > headers) throw Error('PE 文件头没有空位再加一个段');
  const prev = sec(n - 1), va = align(exe.readUInt32LE(prev + 12) + Math.max(exe.readUInt32LE(prev + 8), exe.readUInt32LE(prev + 16)), secAlign);
  const data = buildSection(res, va), rawAt = align(end, fileAlign), rawSize = align(data.length, fileAlign);
  const out = Buffer.alloc(rawAt + rawSize);
  exe.copy(out, 0, 0, end);
  data.copy(out, rawAt);

  const h = sec(n), replaced = n === last ? exe.readUInt32LE(sec(last) + 16) : 0;
  out.fill(0, h, h + 40);
  out.write('.rsrc', h, 'latin1');
  out.writeUInt32LE(data.length, h + 8);
  out.writeUInt32LE(va, h + 12);
  out.writeUInt32LE(rawSize, h + 16);
  out.writeUInt32LE(rawAt, h + 20);
  out.writeUInt32LE(0x40000040, h + 36); // 已初始化数据，只读
  out.writeUInt16LE(n + 1, pe + 6);
  out.writeUInt32LE(exe.readUInt32LE(opt + 8) - replaced + rawSize, opt + 8); // 已初始化数据总大小
  out.writeUInt32LE(align(va + data.length, secAlign), opt + 56); // 整个映像占的地址空间，少算了系统拒绝加载
  out.writeUInt32LE(0, opt + 64); // 校验和：普通程序不检查，0 表示没算
  out.writeUInt32LE(va, dataDir(2));
  out.writeUInt32LE(data.length, dataDir(2) + 4);
  out.writeBigUInt64LE(0n, dataDir(4));
  return out;
}
