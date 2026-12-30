// 纯 JS 二进制可执行文件与动态库审计器（PE64 / Mach-O 64 / ELF64）：
// 无需安装 Xcode otool、binutils readelf/objdump 或 dumpbin，在零编译器环境下直接校验系统库依赖、16KB 页对齐与家目录路径泄漏。
import { readFileSync } from 'node:fs';

export interface BinaryAuditResult {
  kind: 'PE' | 'Mach-O' | 'ELF';
  bytes: number;
  libs: string[];
  bad: string[];
  leak: boolean;
  arch?: string;
  x64?: boolean;
  arm64?: boolean;
  gui?: boolean;
  pageAlign?: number;
}

export function auditPe(file: string): Omit<BinaryAuditResult, 'leak'> {
  const b = readFileSync(file);
  const pe = b.readUInt32LE(0x3c);
  if (b.toString('latin1', pe, pe + 4) !== 'PE\0\0') throw Error('不是 PE 文件');
  const nsec = b.readUInt16LE(pe + 6);
  const optsz = b.readUInt16LE(pe + 20);
  const o = pe + 24;
  const secs: { vsize: number; va: number; size: number; off: number }[] = [];
  for (let i = 0; i < nsec; i++) {
    const s = o + optsz + i * 40;
    secs.push({
      vsize: b.readUInt32LE(s + 8),
      va: b.readUInt32LE(s + 12),
      size: b.readUInt32LE(s + 16),
      off: b.readUInt32LE(s + 20),
    });
  }
  const at = (rva: number) => {
    const s = secs.find(x => rva >= x.va && rva < x.va + Math.max(x.vsize, x.size));
    if (!s) throw Error(`地址 ${rva.toString(16)} 不在任何段里`);
    return rva - s.va + s.off;
  };
  const str = (p: number) => b.toString('latin1', p, b.indexOf(0, p));
  const dirAt = (i: number) => b.readUInt32LE(o + 112 + i * 8);
  const libs: string[] = [];
  if (dirAt(1)) for (let p = at(dirAt(1)); b.readUInt32LE(p + 12); p += 20) libs.push(str(at(b.readUInt32LE(p + 12))));
  if (dirAt(13)) for (let p = at(dirAt(13)); b.readUInt32LE(p + 4); p += 32) libs.push(str(at(b.readUInt32LE(p + 4))));
  const OK = /^(kernel32|user32|gdi32|shell32|ole32|oleaut32|oleacc|advapi32|imm32|d2d1|dwrite|d3d11|d3d12|dxgi|d3dcompiler_47|opengl32|ws2_32|bcrypt|bcryptprimitives|combase|rpcrt4|setupapi|userenv|propsys|api-ms-win-core-winrt-[\w-]+|ntdll|ucrtbase|msvcrt|api-ms-win-(crt|core)-[\w-]+)\.dll$/i;
  return {
    kind: 'PE',
    bytes: b.length,
    x64: b.readUInt16LE(pe + 4) === 0x8664,
    gui: b.readUInt16LE(o + 68) === 2,
    libs,
    bad: libs.filter(l => !OK.test(l)),
  };
}

export function auditMacho(file: string): Omit<BinaryAuditResult, 'leak'> {
  const b = readFileSync(file);
  if (b.length < 32 || b.readUInt32LE(0) !== 0xfeedfacf) throw Error('不是 64 位 Mach-O 文件');
  const cpu = b.readUInt32LE(4);
  const ncmds = b.readUInt32LE(16);
  const sizeofcmds = b.readUInt32LE(20);
  const libs: string[] = [];
  const DYLIB_CMDS = new Set([0x0c, 0x80000018, 0x8000001f, 0x20, 0x80000023]);
  let o = 32;
  for (let i = 0; i < ncmds && o + 8 <= 32 + sizeofcmds; i++) {
    const cmd = b.readUInt32LE(o);
    const sz = b.readUInt32LE(o + 4);
    if (sz < 8 || o + sz > 32 + sizeofcmds) break;
    if (DYLIB_CMDS.has(cmd) && sz >= 24) {
      const strOff = b.readUInt32LE(o + 8);
      if (strOff >= 8 && strOff < sz) {
        const p = o + strOff;
        const z = b.indexOf(0, p);
        libs.push(b.toString('utf8', p, z > p && z <= o + sz ? z : o + sz));
      }
    }
    o += sz;
  }
  return {
    kind: 'Mach-O',
    bytes: b.length,
    libs,
    bad: libs.filter(l => !/^(\/usr\/lib\/|\/System\/Library\/)/.test(l)),
    arch: cpu === 0x0100000c ? 'arm64' : cpu === 0x01000007 ? 'x64' : `cpu-${cpu}`,
  };
}

export function auditElf(file: string): Omit<BinaryAuditResult, 'leak'> {
  const b = readFileSync(file);
  if (b.length < 64 || b.readUInt32BE(0) !== 0x7f454c46 || b[4] !== 2 || b[5] !== 1) {
    throw Error('不是 64 位小端 ELF 文件');
  }
  const machine = b.readUInt16LE(18);
  const phoff = Number(b.readBigUInt64LE(32));
  const phentsize = b.readUInt16LE(54);
  const phnum = b.readUInt16LE(56);
  const loads: { off: number; vaddr: number; filesz: number; memsz: number; align: number }[] = [];
  let dynOff = -1, dynSz = 0, minLoadAlign = Infinity;
  for (let i = 0; i < phnum; i++) {
    const p = phoff + i * phentsize;
    if (p + 56 > b.length) break;
    const type = b.readUInt32LE(p);
    const off = Number(b.readBigUInt64LE(p + 8));
    const vaddr = Number(b.readBigUInt64LE(p + 16));
    const filesz = Number(b.readBigUInt64LE(p + 32));
    const memsz = Number(b.readBigUInt64LE(p + 40));
    const align = Number(b.readBigUInt64LE(p + 48));
    if (type === 1) {
      loads.push({ off, vaddr, filesz, memsz, align });
      if (align > 0 && align < minLoadAlign) minLoadAlign = align;
    } else if (type === 2) {
      dynOff = off;
      dynSz = filesz;
    }
  }
  const v2f = (va: number) => {
    const seg = loads.find(s => va >= s.vaddr && va < s.vaddr + Math.max(s.filesz, s.memsz));
    return seg ? va - seg.vaddr + seg.off : -1;
  };
  const neededOffs: number[] = [];
  let strTabVa = -1, strTabSz = 0;
  if (dynOff >= 0 && dynOff + dynSz <= b.length) {
    for (let p = dynOff; p + 16 <= dynOff + dynSz; p += 16) {
      const tag = Number(b.readBigInt64LE(p));
      const val = Number(b.readBigUInt64LE(p + 8));
      if (tag === 0) break;
      if (tag === 1) neededOffs.push(val);
      else if (tag === 5) strTabVa = val;
      else if (tag === 10) strTabSz = val;
    }
  }
  const libs: string[] = [];
  const strOff = strTabVa >= 0 ? v2f(strTabVa) : -1;
  if (strOff >= 0 && strOff < b.length) {
    const lim = strTabSz > 0 ? Math.min(b.length, strOff + strTabSz) : b.length;
    for (const noff of neededOffs) {
      const s = strOff + noff;
      if (s >= strOff && s < lim) {
        const z = b.indexOf(0, s);
        libs.push(b.toString('utf8', s, z > s && z <= lim ? z : lim));
      }
    }
  }
  const OK = /^(libc\.so\.6|libm\.so\.6|libdl\.so\.2|libpthread\.so\.0|librt\.so\.1|libgcc_s\.so\.1|ld-linux[\w-]*\.so\.[0-9]+|libc\.so|libm\.so|libdl\.so|liblog\.so)$/;
  const arch = machine === 62 ? 'x64' : machine === 183 ? 'arm64' : `machine-${machine}`;
  return {
    kind: 'ELF',
    bytes: b.length,
    arch,
    x64: machine === 62,
    arm64: machine === 183,
    pageAlign: Number.isFinite(minLoadAlign) ? minLoadAlign : 0,
    libs,
    bad: libs.filter(l => !OK.test(l)),
  };
}

/** js：放进去之前的 JS。程序里那份是压缩过的，直接搜程序文件查不出它带没带本机路径 */
export function audit(file: string, js?: Buffer): BinaryAuditResult {
  const raw = readFileSync(file);
  const r = raw.length >= 4 && raw.readUInt32BE(0) === 0x7f454c46
    ? auditElf(file)
    : raw.toString('latin1', 0, 2) === 'MZ'
      ? auditPe(file)
      : auditMacho(file);
  const home = Buffer.from(process.env.HOME || process.env.USERPROFILE || '\0\0none'), leak = raw.includes(home) || !!js?.includes(home);
  return { ...r, leak };
}
