// 多语言（Rust / Go / C++ / Zig / C）原生动态插件（kuaw_ext_v1）发现、架构校验、KUAWEXT1 单文件封包与 kuaw plugin-init 脚手架：
// - 自动扫描应用 package.json 依赖中的 "kuawPlugin" 声明（兼容 optionalDependencies 平台子包与单包 prebuilds/<platform>/ 双模式）；
// - 纯 JS 校验 Mach-O 64（含 Universal Fat）/ PE64 DLL / ELF64 ET_DYN 目标架构与动态库格式，零外部工具依赖；
// - 生成与 native/core/pack.c 字节级对齐的 KUAWEXT1 单文件插件载荷段（附 SHA-256 摘要，启动期流式校验解压）。
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, readdirSync, readFileSync, realpathSync, statSync, writeFileSync } from 'node:fs';
import { basename, dirname, extname, join, resolve } from 'node:path';
import { deflateRawSync } from 'node:zlib';
import type { PackTarget, TargetArch } from './packer.ts';
import { ROOT } from './workspace.ts';

export type PluginPlatformKey = 'darwin-arm64' | 'darwin-x64' | 'win32-x64' | 'linux-x64' | 'linux-arm64';
export type PluginLang = 'rust' | 'go' | 'cpp' | 'zig' | 'c' | 'wasm';

export interface KuawPluginManifest {
  name?: string;
  abi?: number;
  entry?: string;
  main?: string;
  platforms?: Record<string, string>;
  /** 插件要带 CEF 运行时：这个目录（相对包目录）下按 <平台>-<架构>/ 放着 libcef。发布时会一起打进安装包，见 cef.ts */
  cefFramework?: string;
}

export interface ResolvedPlugin {
  /** 声明了 cefFramework 的插件：那个目录的绝对路径（不一定存在） */
  readonly cefRoot?: string;
  readonly id: string;
  readonly pkgName?: string;
  readonly filePath: string;
  readonly fileName: string;
  readonly entrySymbol: string;
  readonly bytes: Buffer;
  readonly sha256: Buffer;
  readonly sha256Hex: string;
}

const EXT_MAGIC0 = 0x5741554b; // 'KUAW'
const EXT_MAGIC1 = 0x31545845; // 'EXT1'
const MAX_PLUGINS = 32;
const C_IDENT_RE = /^[A-Za-z_][A-Za-z0-9_]{0,119}$/;
const ALLOWED_EXISTING = new Set(['.git', '.gitignore', '.DS_Store']);

export function pluginPlatformKey(target: PackTarget, arch: TargetArch): PluginPlatformKey {
  if (target === 'windows') return 'win32-x64';
  if (target === 'macos') return arch === 'arm64' ? 'darwin-arm64' : 'darwin-x64';
  return arch === 'arm64' ? 'linux-arm64' : 'linux-x64';
}

export function pluginSharedExt(target: PackTarget): '.dylib' | '.dll' | '.so' {
  return target === 'macos' ? '.dylib' : target === 'windows' ? '.dll' : '.so';
}

function findNodeModuleDir(pkgName: string, searchRoots: readonly string[]): string | undefined {
  const parts = pkgName.split('/');
  for (const start of searchRoots) {
    let cur = resolve(start);
    for (;;) {
      const candidate = join(cur, 'node_modules', ...parts);
      if (existsSync(join(candidate, 'package.json'))) return realpathSync(candidate);
      const parent = dirname(cur);
      if (parent === cur) break;
      cur = parent;
    }
  }
  return undefined;
}

function parseFileSpec(spec: string): { rawPath: string; entrySymbol?: string } {
  const idx = spec.lastIndexOf(':');
  // 跳过 Windows 盘符（如 C:\foo.dll）后的冒号
  if (idx > 2) {
    const sym = spec.slice(idx + 1).trim();
    if (C_IDENT_RE.test(sym)) {
      return { rawPath: spec.slice(0, idx), entrySymbol: sym };
    }
  }
  return { rawPath: spec };
}

function checkEntrySymbol(sym: string, label: string): string {
  const clean = sym.trim() || 'kuaw_ext_entry';
  if (!C_IDENT_RE.test(clean)) {
    throw Error(`动态插件 ${label} 的入口符号 "${clean}" 不合法（需为合法 C 标识符，如 kuaw_ext_entry）`);
  }
  return clean;
}

/** 纯 JS 校验动态插件二进制格式与目标平台/CPU 架构匹配性 */
export function validatePluginBinary(bytes: Buffer, label: string, target: PackTarget, arch: TargetArch): void {
  if (bytes.length < 64) {
    throw Error(`动态插件 ${label} 文件过小（${bytes.length} 字节），不是合法的原生动态库`);
  }
  if (target === 'macos') {
    const wantCpu = arch === 'arm64' ? 0x0100000c : 0x01000007;
    const checkSlice = (slice: Buffer) => {
      if (slice.length < 32 || slice.readUInt32LE(0) !== 0xfeedfacf) {
        throw Error(`动态插件 ${label} 不是 64 位 macOS Mach-O 动态库（.dylib）`);
      }
      const cpu = slice.readUInt32LE(4);
      const filetype = slice.readUInt32LE(12);
      if (cpu !== wantCpu) {
        const got = cpu === 0x0100000c ? 'arm64' : cpu === 0x01000007 ? 'x64' : `0x${cpu.toString(16)}`;
        throw Error(`动态插件 ${label} 架构不匹配：目标 macos-${arch}，实际为 ${got}`);
      }
      if (filetype !== 6 && filetype !== 8) {
        throw Error(`动态插件 ${label} 不是 Mach-O 动态库（MH_DYLIB/MH_BUNDLE，实际 filetype=${filetype}）`);
      }
    };
    if (bytes.readUInt32BE(0) === 0xcafebabe) {
      const nfat = bytes.readUInt32BE(4);
      let matched = false;
      for (let i = 0; i < nfat && 8 + (i + 1) * 20 <= bytes.length; i++) {
        const e = 8 + i * 20;
        const cpu = bytes.readUInt32BE(e);
        const off = bytes.readUInt32BE(e + 8);
        const len = bytes.readUInt32BE(e + 12);
        if (cpu === wantCpu && off + len <= bytes.length) {
          checkSlice(bytes.subarray(off, off + len));
          matched = true;
          break;
        }
      }
      if (!matched) {
        throw Error(`通用二进制动态插件 ${label} 未包含 macos-${arch} 架构切片`);
      }
      return;
    }
    checkSlice(bytes);
    return;
  }

  if (target === 'windows') {
    if (bytes.toString('latin1', 0, 2) !== 'MZ') {
      throw Error(`动态插件 ${label} 不是 Windows PE64 动态库（.dll）`);
    }
    const pe = bytes.readUInt32LE(0x3c);
    if (pe + 26 > bytes.length || bytes.toString('latin1', pe, pe + 4) !== 'PE\0\0') {
      throw Error(`动态插件 ${label} PE 头损坏`);
    }
    const machine = bytes.readUInt16LE(pe + 4);
    const characteristics = bytes.readUInt16LE(pe + 22);
    const optMagic = bytes.readUInt16LE(pe + 24);
    if (optMagic !== 0x20b || machine !== 0x8664) {
      throw Error(`动态插件 ${label} 架构不匹配：目标 windows-x64 PE64，实际 machine=0x${machine.toString(16)}`);
    }
    if ((characteristics & 0x2000) === 0) {
      throw Error(`动态插件 ${label} 不是 DLL 动态链接库（缺少 IMAGE_FILE_DLL 标志）`);
    }
    return;
  }

  if (bytes.readUInt32BE(0) !== 0x7f454c46 || bytes[4] !== 2 || bytes[5] !== 1) {
    throw Error(`动态插件 ${label} 不是 64 位小端 Linux ELF 动态库（.so）`);
  }
  const eType = bytes.readUInt16LE(16);
  const machine = bytes.readUInt16LE(18);
  const wantMachine = arch === 'arm64' ? 183 : 62;
  if (eType !== 3) {
    throw Error(`动态插件 ${label} 不是 ELF 共享库（期望 ET_DYN=3，实际 e_type=${eType}）`);
  }
  if (machine !== wantMachine) {
    const got = machine === 183 ? 'arm64' : machine === 62 ? 'x64' : `machine-${machine}`;
    throw Error(`动态插件 ${label} 架构不匹配：目标 linux-${arch}，实际为 ${got}`);
  }
}

/** 若动态库为 macOS Universal Fat 二进制，按目标单架构切片提取；单架构直接原样返回 */
export function extractMachoArchSlice(bytes: Buffer, arch: TargetArch): Buffer {
  if (bytes.length >= 28 && bytes.readUInt32BE(0) === 0xcafebabe) {
    const wantCpu = arch === 'arm64' ? 0x0100000c : 0x01000007;
    const nfat = bytes.readUInt32BE(4);
    for (let i = 0; i < nfat && 8 + (i + 1) * 20 <= bytes.length; i++) {
      const e = 8 + i * 20;
      if (bytes.readUInt32BE(e) === wantCpu) {
        const off = bytes.readUInt32BE(e + 8);
        const len = bytes.readUInt32BE(e + 12);
        if (off + len <= bytes.length) return bytes.subarray(off, off + len);
      }
    }
  }
  return bytes;
}

function resolveBinaryFromPackageDir(
  pkgDir: string,
  appDir: string,
  target: PackTarget,
  arch: TargetArch,
  overrideSym?: string,
): { id: string; pkgName: string; filePath: string; entrySymbol: string; cefRoot?: string } {
  const r = resolveBinary(pkgDir, appDir, target, arch, overrideSym);
  const cef = (JSON.parse(readFileSync(join(pkgDir, 'package.json'), 'utf8')) as { kuawPlugin?: KuawPluginManifest }).kuawPlugin?.cefFramework;
  return cef ? { ...r, cefRoot: resolve(pkgDir, cef) } : r;
}
function resolveBinary(
  pkgDir: string,
  appDir: string,
  target: PackTarget,
  arch: TargetArch,
  overrideSym?: string,
): { id: string; pkgName: string; filePath: string; entrySymbol: string } {
  const pkgFile = join(pkgDir, 'package.json');
  const pkg = JSON.parse(readFileSync(pkgFile, 'utf8')) as {
    name?: string;
    main?: string;
    kuawPlugin?: KuawPluginManifest;
  };
  const pkgName = String(pkg.name || basename(pkgDir));
  const kp = pkg.kuawPlugin;
  if (!kp || typeof kp !== 'object') {
    throw Error(`包 ${pkgName}（${pkgFile}）缺少 "kuawPlugin" 字段声明`);
  }
  if (kp.abi !== undefined && kp.abi !== 1) {
    throw Error(`动态插件 ${pkgName} 声明了不支持的 kuaw_ext ABI v${kp.abi}（当前宿主支持 ABI v1）`);
  }
  const id = String(kp.name || pkgName.replace(/^@[^/]+\//, '').replace(/^kuaw-plugin-/, '')).trim();
  const entrySymbol = checkEntrySymbol(overrideSym ?? kp.entry ?? 'kuaw_ext_entry', pkgName);
  const platKey = pluginPlatformKey(target, arch);
  const ext = pluginSharedExt(target);

  const mapped = kp.platforms?.[platKey]?.trim();
  if (mapped) {
    if (mapped.startsWith('.') || mapped.startsWith('/')) {
      const p = resolve(pkgDir, mapped);
      if (!existsSync(p)) {
        throw Error(`动态插件 ${pkgName} 缺少目标平台 ${platKey} 的预编译库文件：${p}\n请先运行插件构建脚本生成 ${platKey} 产物`);
      }
      return { id, pkgName, filePath: realpathSync(p), entrySymbol };
    }
    const subDir = findNodeModuleDir(mapped, [pkgDir, appDir]);
    if (!subDir) {
      throw Error(
        `动态插件 ${pkgName} 在目标平台 ${platKey} 需要平台子包 "${mapped}"，但当前 node_modules 中未安装。\n` +
        `跨平台打包时可在插件包内提供 ./prebuilds/${platKey}/*${ext}，或安装目标平台包后重试`,
      );
    }
    const subPkg = JSON.parse(readFileSync(join(subDir, 'package.json'), 'utf8')) as {
      main?: string;
      kuawPlugin?: KuawPluginManifest;
    };
    const relBin = subPkg.kuawPlugin?.main ?? subPkg.main;
    if (relBin) {
      const p = resolve(subDir, relBin);
      if (!existsSync(p)) throw Error(`动态插件子包 ${mapped} 中找不到二进制文件：${p}`);
      return { id, pkgName, filePath: realpathSync(p), entrySymbol };
    }
    const found = readdirSync(subDir).filter(f => f.toLowerCase().endsWith(ext)).sort();
    if (found.length === 1) {
      return { id, pkgName, filePath: realpathSync(join(subDir, found[0]!)), entrySymbol };
    }
    throw Error(`动态插件子包 ${mapped} 未在 package.json 中声明 main 动态库路径`);
  }

  if (kp.main) {
    const p = resolve(pkgDir, kp.main);
    if (!existsSync(p)) throw Error(`动态插件 ${pkgName} 声明的二进制不存在：${p}`);
    return { id, pkgName, filePath: realpathSync(p), entrySymbol };
  }

  const prebuildDir = join(pkgDir, 'prebuilds', platKey);
  if (existsSync(prebuildDir) && statSync(prebuildDir).isDirectory()) {
    const candidates = readdirSync(prebuildDir).filter(f => f.toLowerCase().endsWith(ext)).sort();
    if (candidates.length >= 1) {
      return { id, pkgName, filePath: realpathSync(join(prebuildDir, candidates[0]!)), entrySymbol };
    }
  }

  throw Error(
    `动态插件 ${pkgName} 未配置目标平台 ${platKey} 的二进制入口（请在 package.json 的 kuawPlugin.platforms["${platKey}"] 或 prebuilds/${platKey}/ 下提供 ${ext} 动态库）`,
  );
}

function safePluginFileName(id: string, rawFile: string, target: PackTarget, taken: Set<string>): string {
  const ext = pluginSharedExt(target);
  const rawBase = basename(rawFile);
  const stemRaw = rawBase.toLowerCase().endsWith(ext) ? rawBase.slice(0, -ext.length) : basename(rawBase, extname(rawBase));
  const cleanStem = (stemRaw || id || 'plugin')
    .replace(/[^A-Za-z0-9._-]+/g, '_')
    .replace(/^[._-]+|[._-]+$/g, '')
    .slice(0, 80) || 'plugin';
  let candidate = `${cleanStem}${ext}`;
  let seq = 2;
  while (taken.has(candidate.toLowerCase())) {
    candidate = `${cleanStem}_${seq++}${ext}`;
  }
  taken.add(candidate.toLowerCase());
  return candidate;
}

/** 自动发现应用 node_modules 中的 kuawPlugin 动态插件包及显式 --plugin / kuaw.plugins 声明 */
export function discoverPlugins(
  appDir: string,
  target: PackTarget,
  arch: TargetArch,
  extraSpecs: readonly string[] = [],
): ResolvedPlugin[] {
  const root = realpathSync(resolve(appDir));
  const pkgPath = join(root, 'package.json');
  const rawCandidates: { id: string; pkgName?: string; filePath: string; entrySymbol: string; cefRoot?: string }[] = [];

  if (existsSync(pkgPath)) {
    const pkg = JSON.parse(readFileSync(pkgPath, 'utf8')) as {
      dependencies?: Record<string, string>;
      optionalDependencies?: Record<string, string>;
    };
    const depNames = [
      ...Object.keys(pkg.dependencies ?? {}),
      ...Object.keys(pkg.optionalDependencies ?? {}),
    ];
    const visitedDeps = new Set<string>();
    for (const dep of depNames) {
      if (visitedDeps.has(dep) || dep.startsWith('@kuaw/') || dep === 'vue') continue;
      visitedDeps.add(dep);
      const depDir = findNodeModuleDir(dep, [root]);
      if (!depDir) continue;
      const depPkg = JSON.parse(readFileSync(join(depDir, 'package.json'), 'utf8')) as { kuawPlugin?: unknown };
      if (!depPkg.kuawPlugin || typeof depPkg.kuawPlugin !== 'object') continue;
      rawCandidates.push(resolveBinaryFromPackageDir(depDir, root, target, arch));
    }
  }

  for (const item of extraSpecs.flatMap(s => String(s ?? '').split(',')).map(s => s.trim()).filter(Boolean)) {
    const { rawPath, entrySymbol } = parseFileSpec(item);
    const asLocal = resolve(root, rawPath);
    if (existsSync(asLocal)) {
      const st = statSync(asLocal);
      if (st.isDirectory()) {
        rawCandidates.push(resolveBinaryFromPackageDir(realpathSync(asLocal), root, target, arch, entrySymbol));
      } else {
        const real = realpathSync(asLocal);
        const sym = checkEntrySymbol(entrySymbol ?? 'kuaw_ext_entry', item);
        const stem = basename(real, extname(real)).replace(/^lib/, '') || 'plugin';
        rawCandidates.push({ id: stem, filePath: real, entrySymbol: sym });
      }
      continue;
    }
    const modDir = findNodeModuleDir(rawPath, [root]);
    if (modDir) {
      rawCandidates.push(resolveBinaryFromPackageDir(modDir, root, target, arch, entrySymbol));
      continue;
    }
    throw Error(`找不到指定的原生动态插件：${item}（既不是存在的文件/目录，也不是已安装的 node_modules 包）`);
  }

  const seenKey = new Set<string>();
  const takenNames = new Set<string>();
  const out: ResolvedPlugin[] = [];

  for (const c of rawCandidates) {
    const dedup = `${c.filePath}|${c.entrySymbol}`;
    if (seenKey.has(dedup)) continue;
    seenKey.add(dedup);
    if (out.length >= MAX_PLUGINS) {
      throw Error(`单个应用最多挂载 ${MAX_PLUGINS} 个动态原生插件`);
    }
    const fullBytes = readFileSync(c.filePath);
    const label = c.pkgName ? `${c.pkgName} (${c.filePath})` : c.filePath;
    validatePluginBinary(fullBytes, label, target, arch);
    const bytes = target === 'macos' ? Buffer.from(extractMachoArchSlice(fullBytes, arch)) : fullBytes;
    const sha256 = createHash('sha256').update(bytes).digest();
    const fileName = safePluginFileName(c.id, c.filePath, target, takenNames);
    out.push({
      id: c.id,
      pkgName: c.pkgName,
      ...(c.cefRoot ? { cefRoot: c.cefRoot } : {}),
      filePath: c.filePath,
      fileName,
      entrySymbol: c.entrySymbol,
      bytes,
      sha256,
      sha256Hex: sha256.toString('hex'),
    });
  }

  return out;
}

/** 格式化为 KUAW_EXT_LIBS 环境变量值（换行分隔的 "绝对路径:入口符号"） */
export function formatPluginEnvSpecs(plugins: readonly ResolvedPlugin[], inherited?: string): string {
  const lines = [
    ...(inherited ? inherited.split('\n').map(s => s.trim()).filter(Boolean) : []),
    ...plugins.map(p => (p.entrySymbol === 'kuaw_ext_entry' ? p.filePath : `${p.filePath}:${p.entrySymbol}`)),
  ];
  return lines.join('\n');
}

/** 编码为与 native/core/pack.c pack_extract_plugins 严格对齐的 KUAWEXT1 二进制表（flags=1 开启 Deflate 压缩，冷启动 SHA-256 校验落盘后热启动 0 ms 复用） */
export function encodePluginsOverlay(plugins: readonly ResolvedPlugin[]): Buffer {
  if (!plugins.length) return Buffer.alloc(0);
  if (plugins.length > MAX_PLUGINS) throw Error(`KUAWEXT1 最多封装 ${MAX_PLUGINS} 个动态插件`);

  const hdr = Buffer.alloc(16, 0);
  hdr.writeUInt32LE(EXT_MAGIC0, 0);
  hdr.writeUInt32LE(EXT_MAGIC1, 4);
  hdr.writeUInt32LE(plugins.length >>> 0, 8);
  hdr.writeUInt32LE(1, 12); // bit0 = EXT_FLAG_DEFLATE（44 字节条目头，携带 raw_len + stored_len）

  const chunks: Buffer[] = [hdr];
  for (const p of plugins) {
    const fnBuf = Buffer.from(p.fileName, 'utf8');
    const symBuf = Buffer.from(p.entrySymbol, 'utf8');
    if (!fnBuf.length || fnBuf.length > 120) throw Error(`动态插件文件名长度越界：${p.fileName}`);
    if (!symBuf.length || symBuf.length > 120) throw Error(`动态插件入口符号长度越界：${p.entrySymbol}`);
    if (p.bytes.length < 64 || p.bytes.length > (64 << 20)) {
      throw Error(`动态插件 ${p.fileName} 体积越界（${p.bytes.length} 字节，单插件上限 64 MB）`);
    }
    const deflated = deflateRawSync(p.bytes, { level: 6 });
    const payload = deflated.length < p.bytes.length ? deflated : p.bytes;
    const eh = Buffer.alloc(44, 0);
    eh.writeUInt16LE(fnBuf.length, 0);
    eh.writeUInt16LE(symBuf.length, 2);
    eh.writeUInt32LE(p.bytes.length >>> 0, 4);
    eh.writeUInt32LE(payload.length >>> 0, 8);
    p.sha256.copy(eh, 12, 0, 32);
    const entryLen = 44 + fnBuf.length + symBuf.length + payload.length;
    const padLen = -entryLen & 7;
    chunks.push(eh, fnBuf, symBuf, payload);
    if (padLen) chunks.push(Buffer.alloc(padLen, 0));
  }
  return Buffer.concat(chunks);
}

// ---------- kuaw plugin-init 多语言（Rust / Go / C++ / Zig / C）原生动态插件脚手架 ----------

export interface PluginInitOptions {
  dir: string;
  name?: string;
  lang?: string;
  version?: string;
}

function normalizePluginId(raw: string): string {
  const s = raw
    .trim()
    .toLowerCase()
    .replace(/^@[^/]+\//, '')
    .replace(/^kuaw-plugin-/, '')
    .replace(/[^a-z0-9_]+/g, '_')
    .replace(/^[^a-z]+/, '')
    .replace(/_+$/g, '');
  return (s || 'sample_ext').slice(0, 48);
}

function normalizeNpmName(raw: string, pluginId: string): string {
  const base = raw
    .trim()
    .toLowerCase()
    .replace(/^@[^/]+\//, '')
    .replace(/[^a-z0-9._-]+/g, '-')
    .replace(/^-+|-+$/g, '');
  if (base.startsWith('kuaw-plugin-')) return base;
  return `kuaw-plugin-${(base || pluginId).replace(/_/g, '-')}`;
}

function rustTemplate(pluginId: string, crateName: string): Record<string, string> {
  return {
    'Cargo.toml': `[package]
name = "${crateName}"
version = "0.1.0"
edition = "2021"

[lib]
crate-type = ["cdylib"]

[profile.release]
opt-level = "z"
lto = true
codegen-units = 1
panic = "abort"
strip = true
`,
    'src/lib.rs': `// ${pluginId}：基于 kuaw_ext_v1 纯 C ABI 的零 Cargo 宿主耦合 Rust 原生动态插件
use std::ffi::{c_char, c_void};
use std::ptr;
use std::slice;

pub const KUAW_EXT_ABI_V1: u32 = 1;
pub const KUAW_EXT_ASYNC: u32 = 0;
pub const KUAW_EXT_SYNC: u32 = 1 << 0;

pub type KuawExtFreeFn = Option<unsafe extern "C" fn(data: *mut c_void, len: usize, opaque: *mut c_void)>;

#[repr(C)]
pub struct KuawExtBuffer {
    pub data: *mut u8,
    pub len: usize,
    pub free_fn: KuawExtFreeFn,
    pub opaque: *mut c_void,
    pub present: bool,
}

#[repr(C)]
pub struct KuawExtHostApi {
    pub abi_version: u32,
    pub alloc: unsafe extern "C" fn(size: usize) -> *mut c_void,
    pub free_mem: unsafe extern "C" fn(ptr: *mut c_void),
    pub now_ns: unsafe extern "C" fn() -> u64,
    pub data_dir: unsafe extern "C" fn(app_name: *const c_char, out_utf8: *mut c_char, cap: usize) -> usize,
    pub log: unsafe extern "C" fn(msg_utf8: *const c_char),
    pub emit_event: unsafe extern "C" fn(ext_name: *const c_char, event_name: *const c_char, json_utf8: *const c_char, json_len: usize),
    pub get_ui_bridge: Option<unsafe extern "C" fn() -> *const c_void>,
    pub add_ui_hooks: Option<unsafe extern "C" fn(on_sync: *const c_void, on_node_drop: *const c_void)>,
    pub surface_bind: Option<unsafe extern "C" fn(id: u32, ops: *const c_void, ud: *mut c_void) -> bool>,
    pub surface_focus: Option<unsafe extern "C" fn(id: u32)>,
    pub surface_damage: Option<unsafe extern "C" fn(id: u32, rect: *const f32)>,
    pub query_service: Option<unsafe extern "C" fn(name: *const c_char, version: u32) -> *const c_void>,
    pub surface_cursor: Option<unsafe extern "C" fn(id: u32, cursor: u32)>,
}

#[repr(C)]
pub struct KuawExtCall {
    pub host: *const KuawExtHostApi,
    pub ext_state: *mut c_void,
    pub text: *const c_char,
    pub text_len: usize,
    pub input: *const u8,
    pub input_len: usize,
}

#[repr(C)]
pub struct KuawExtResult {
    pub ok: bool,
    pub text: *mut c_char,
    pub text_len: usize,
    pub text_free: KuawExtFreeFn,
    pub text_opaque: *mut c_void,
    pub output: KuawExtBuffer,
}

#[repr(C)]
pub struct KuawExtMethod {
    pub name: *const c_char,
    pub fn_ptr: unsafe extern "C" fn(call: *mut KuawExtCall, res: *mut KuawExtResult),
    pub flags: u32,
}

#[repr(C)]
pub struct KuawExtensionV1 {
    pub abi_version: u32,
    pub name: *const c_char,
    pub version: *const c_char,
    pub on_init: Option<unsafe extern "C" fn(host: *const KuawExtHostApi, out_state: *mut *mut c_void) -> bool>,
    pub on_cleanup: Option<unsafe extern "C" fn(host: *const KuawExtHostApi, state: *mut c_void)>,
    pub methods: *const KuawExtMethod,
    pub method_count: usize,
}

unsafe impl Sync for KuawExtMethod {}
unsafe impl Sync for KuawExtensionV1 {}

const EXT_NAME_C: &[u8] = b"${pluginId}\\0";
const EXT_VER_C: &[u8] = b"0.1.0\\0";
const EV_TRANSFORMED_C: &[u8] = b"transformed\\0";

unsafe extern "C" fn host_free_cb(data: *mut c_void, _len: usize, opaque: *mut c_void) {
    if !data.is_null() && !opaque.is_null() {
        let host = &*(opaque as *const KuawExtHostApi);
        (host.free_mem)(data);
    }
}

unsafe fn set_text(res: &mut KuawExtResult, host: *const KuawExtHostApi, ok: bool, s: &str) {
    let bytes = s.as_bytes();
    let dst = ((*host).alloc)(bytes.len() + 1) as *mut u8;
    if dst.is_null() {
        res.ok = false;
        return;
    }
    ptr::copy_nonoverlapping(bytes.as_ptr(), dst, bytes.len());
    *dst.add(bytes.len()) = 0;
    res.ok = ok;
    res.text = dst as *mut c_char;
    res.text_len = bytes.len();
    res.text_free = Some(host_free_cb);
    res.text_opaque = host as *mut c_void;
}

unsafe extern "C" fn on_init(host: *const KuawExtHostApi, out_state: *mut *mut c_void) -> bool {
    let st = ((*host).alloc)(8);
    if st.is_null() {
        return false;
    }
    *(st as *mut u64) = ((*host).now_ns)();
    *out_state = st;
    true
}

unsafe extern "C" fn on_cleanup(host: *const KuawExtHostApi, state: *mut c_void) {
    if !state.is_null() {
        ((*host).free_mem)(state);
    }
}

unsafe extern "C" fn method_ping(call: *mut KuawExtCall, res: *mut KuawExtResult) {
    let c = &*call;
    let msg = if c.text.is_null() || c.text_len == 0 {
        ""
    } else {
        std::str::from_utf8(slice::from_raw_parts(c.text as *const u8, c.text_len)).unwrap_or("")
    };
    set_text(&mut *res, c.host, true, &format!("pong:${pluginId}:{msg}"));
}

unsafe extern "C" fn method_xor_transform(call: *mut KuawExtCall, res: *mut KuawExtResult) {
    let c = &*call;
    let r = &mut *res;
    let key: u8 = if !c.text.is_null() && c.text_len > 0 {
        std::str::from_utf8(slice::from_raw_parts(c.text as *const u8, c.text_len))
            .ok()
            .and_then(|s| {
                let t = s.trim();
                if let Some(hex) = t.strip_prefix("0x").or_else(|| t.strip_prefix("0X")) {
                    u8::from_str_radix(hex, 16).ok()
                } else {
                    t.parse::<u8>().ok()
                }
            })
            .unwrap_or(0x5a)
    } else {
        0x5a
    };
    let n = c.input_len;
    let buf = ((*c.host).alloc)(if n > 0 { n } else { 1 }) as *mut u8;
    if buf.is_null() {
        set_text(r, c.host, false, "alloc failed");
        return;
    }
    if n > 0 && !c.input.is_null() {
        let src = slice::from_raw_parts(c.input, n);
        let dst = slice::from_raw_parts_mut(buf, n);
        for i in 0..n {
            dst[i] = src[i] ^ key;
        }
    }
    let ev = format!("{{\\"bytes\\":{n},\\"key\\":{key}}}");
    ((*c.host).emit_event)(
        EXT_NAME_C.as_ptr() as *const c_char,
        EV_TRANSFORMED_C.as_ptr() as *const c_char,
        ev.as_ptr() as *const c_char,
        ev.len(),
    );
    r.ok = true;
    r.output = KuawExtBuffer {
        data: buf,
        len: n,
        free_fn: Some(host_free_cb),
        opaque: c.host as *mut c_void,
        present: true,
    };
}

static METHODS: [KuawExtMethod; 2] = [
    KuawExtMethod { name: b"ping\\0".as_ptr() as *const c_char, fn_ptr: method_ping, flags: KUAW_EXT_SYNC },
    KuawExtMethod { name: b"xorTransform\\0".as_ptr() as *const c_char, fn_ptr: method_xor_transform, flags: KUAW_EXT_ASYNC },
];

static EXT_DEF: KuawExtensionV1 = KuawExtensionV1 {
    abi_version: KUAW_EXT_ABI_V1,
    name: EXT_NAME_C.as_ptr() as *const c_char,
    version: EXT_VER_C.as_ptr() as *const c_char,
    on_init: Some(on_init),
    on_cleanup: Some(on_cleanup),
    methods: METHODS.as_ptr(),
    method_count: METHODS.len(),
};

#[no_mangle]
pub unsafe extern "C" fn kuaw_ext_entry() -> *const KuawExtensionV1 {
    &EXT_DEF
}
`,
    'scripts/build.mjs': `import { execFileSync } from 'node:child_process';
import { copyFileSync, mkdirSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const stem = '${crateName.replace(/-/g, '_')}';
const key = \`\${process.platform}-\${process.arch}\`;
const ext = process.platform === 'win32' ? '.dll' : process.platform === 'darwin' ? '.dylib' : '.so';
const prefix = process.platform === 'win32' ? '' : 'lib';

execFileSync('cargo', ['build', '--release'], { cwd: root, stdio: 'inherit' });
const built = join(root, 'target', 'release', \`\${prefix}\${stem}\${ext}\`);
const outDir = join(root, 'prebuilds', key);
mkdirSync(outDir, { recursive: true });
const dest = join(outDir, \`\${prefix}${pluginId}\${ext}\`);
copyFileSync(built, dest);
console.log(\`Built \${dest}\`);
`,
  };
}

function goTemplate(pluginId: string, npmName: string): Record<string, string> {
  return {
    'go.mod': `module example.com/${npmName}

go 1.23
`,
    'bridge.c': `// C 桥接桩：将 Go 导出的桥接函数组装为 kuaw_ext_v1 静态描述符表
#include "include/kuaw_ext.h"
#include <stdio.h>
#include <stdlib.h>

extern void goKuawPing(const char *text, size_t text_len, char *out, size_t cap);

static bool ext_init(const KuawExtHostApi *host, void **out_state) {
  uint64_t *ts = (uint64_t *)host->alloc(sizeof(uint64_t));
  if (!ts) return false;
  *ts = host->now_ns();
  *out_state = ts;
  return true;
}

static void ext_cleanup(const KuawExtHostApi *host, void *state) {
  if (state) host->free_mem(state);
}

static void m_ping(KuawExtCall *call, KuawExtResult *res) {
  char buf[512];
  goKuawPing(call->text, call->text_len, buf, sizeof buf);
  kuaw_ext_ok_cstr(res, call->host, buf);
}

static void m_xor_transform(KuawExtCall *call, KuawExtResult *res) {
  uint8_t key = 0x5au;
  if (call->text && call->text_len > 0) {
    char *end = NULL;
    long parsed = strtol(call->text, &end, 0);
    if (end && end != call->text) key = (uint8_t)(parsed & 0xff);
  }
  uint8_t *out = kuaw_ext_ok_alloc_buf(res, call->host, call->input_len);
  if (!out) return;
  for (size_t i = 0; i < call->input_len; i++) out[i] = call->input[i] ^ key;
  char ev[96];
  int el = snprintf(ev, sizeof ev, "{\\"bytes\\":%zu,\\"key\\":%u}", call->input_len, (unsigned)key);
  if (el > 0) call->host->emit_event("${pluginId}", "transformed", ev, (size_t)el);
}

static const KuawExtMethod METHODS[] = {
  {"ping", m_ping, KUAW_EXT_SYNC},
  {"xorTransform", m_xor_transform, KUAW_EXT_ASYNC},
};

static const KuawExtensionV1 DEF = {
  KUAW_EXT_ABI_V1,
  "${pluginId}",
  "0.1.0",
  ext_init,
  ext_cleanup,
  METHODS,
  sizeof(METHODS) / sizeof(METHODS[0]),
};

KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_entry(void) {
  return &DEF;
}
`,
    'plugin.go': `package main

/*
#include <stddef.h>
*/
import "C"
import "unsafe"

//export goKuawPing
func goKuawPing(text *C.char, textLen C.size_t, out *C.char, cap C.size_t) {
	msg := ""
	if text != nil && textLen > 0 {
		msg = C.GoStringN(text, C.int(textLen))
	}
	reply := "pong:${pluginId}:" + msg
	b := []byte(reply)
	limit := int(cap) - 1
	if len(b) > limit {
		b = b[:limit]
	}
	dst := unsafe.Slice((*byte)(unsafe.Pointer(out)), int(cap))
	copy(dst, b)
	dst[len(b)] = 0
}

func main() {}
`,
    'scripts/build.mjs': `import { execFileSync } from 'node:child_process';
import { mkdirSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const key = \`\${process.platform}-\${process.arch}\`;
const ext = process.platform === 'win32' ? '.dll' : process.platform === 'darwin' ? '.dylib' : '.so';
const prefix = process.platform === 'win32' ? '' : 'lib';
const outDir = join(root, 'prebuilds', key);
mkdirSync(outDir, { recursive: true });
const dest = join(outDir, \`\${prefix}${pluginId}\${ext}\`);

execFileSync('go', ['build', '-buildmode=c-shared', '-ldflags=-s -w', '-o', dest, '.'], {
  cwd: root,
  stdio: 'inherit',
  env: { ...process.env, CGO_ENABLED: '1' },
});
console.log(\`Built \${dest}\`);
`,
  };
}

function cppOrCTemplate(pluginId: string, isCpp: boolean): Record<string, string> {
  const srcFile = isCpp ? 'native/plugin.cpp' : 'native/plugin.c';
  const code = isCpp
    ? `// ${pluginId}：基于 kuaw_ext_v1 纯 C ABI 的 C++20 原生动态插件（异常与内存分配严锁插件边界内）
#include "../include/kuaw_ext.h"
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

struct PluginState {
  uint64_t boot_ns = 0;
  uint32_t calls = 0;
};

bool on_init(const KuawExtHostApi *host, void **out_state) {
  auto *st = static_cast<PluginState *>(host->alloc(sizeof(PluginState)));
  if (!st) return false;
  st->boot_ns = host->now_ns();
  st->calls = 0;
  *out_state = st;
  return true;
}

void on_cleanup(const KuawExtHostApi *host, void *state) {
  if (state) host->free_mem(state);
}

void m_ping(KuawExtCall *call, KuawExtResult *res) {
  auto *st = static_cast<PluginState *>(call->ext_state);
  if (st) st->calls++;
  std::string reply = "pong:${pluginId}:";
  if (call->text && call->text_len > 0) reply.append(call->text, call->text_len);
  kuaw_ext_ok_text(res, call->host, reply.data(), reply.size());
}

void m_xor_transform(KuawExtCall *call, KuawExtResult *res) {
  uint8_t key = 0x5au;
  if (call->text && call->text_len > 0) {
    char *end = nullptr;
    long parsed = std::strtol(call->text, &end, 0);
    if (end && end != call->text) key = static_cast<uint8_t>(parsed & 0xff);
  }
  uint8_t *out = kuaw_ext_ok_alloc_buf(res, call->host, call->input_len);
  if (!out) return;
  for (size_t i = 0; i < call->input_len; i++) {
    out[i] = static_cast<uint8_t>(call->input[i] ^ key);
  }
  char ev[96];
  int el = std::snprintf(ev, sizeof ev, "{\\"bytes\\":%zu,\\"key\\":%u}", call->input_len, static_cast<unsigned>(key));
  if (el > 0) call->host->emit_event("${pluginId}", "transformed", ev, static_cast<size_t>(el));
}

const KuawExtMethod METHODS[] = {
  {"ping", m_ping, KUAW_EXT_SYNC},
  {"xorTransform", m_xor_transform, KUAW_EXT_ASYNC},
};

const KuawExtensionV1 EXT_DEF = {
  KUAW_EXT_ABI_V1,
  "${pluginId}",
  "0.1.0",
  on_init,
  on_cleanup,
  METHODS,
  sizeof(METHODS) / sizeof(METHODS[0]),
};

} // namespace

extern "C" KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_entry(void) {
  return &EXT_DEF;
}
`
    : `// ${pluginId}：基于 kuaw_ext_v1 纯 C11 ABI 的零外部依赖原生动态插件
#include "../include/kuaw_ext.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct {
  uint64_t boot_ns;
  uint32_t calls;
} PluginState;

static bool on_init(const KuawExtHostApi *host, void **out_state) {
  PluginState *st = (PluginState *)host->alloc(sizeof(PluginState));
  if (!st) return false;
  st->boot_ns = host->now_ns();
  st->calls = 0;
  *out_state = st;
  return true;
}

static void on_cleanup(const KuawExtHostApi *host, void *state) {
  if (state) host->free_mem(state);
}

static void m_ping(KuawExtCall *call, KuawExtResult *res) {
  PluginState *st = (PluginState *)call->ext_state;
  if (st) st->calls++;
  char buf[512];
  int n = snprintf(buf, sizeof buf, "pong:${pluginId}:%.*s", (int)call->text_len, call->text ? call->text : "");
  kuaw_ext_ok_text(res, call->host, buf, n > 0 ? (size_t)n : 0u);
}

static void m_xor_transform(KuawExtCall *call, KuawExtResult *res) {
  uint8_t key = 0x5au;
  if (call->text && call->text_len > 0) {
    char *end = NULL;
    long parsed = strtol(call->text, &end, 0);
    if (end && end != call->text) key = (uint8_t)(parsed & 0xff);
  }
  uint8_t *out = kuaw_ext_ok_alloc_buf(res, call->host, call->input_len);
  if (!out) return;
  for (size_t i = 0; i < call->input_len; i++) out[i] = (uint8_t)(call->input[i] ^ key);
  char ev[96];
  int el = snprintf(ev, sizeof ev, "{\\"bytes\\":%zu,\\"key\\":%u}", call->input_len, (unsigned)key);
  if (el > 0) call->host->emit_event("${pluginId}", "transformed", ev, (size_t)el);
}

static const KuawExtMethod METHODS[] = {
  {"ping", m_ping, KUAW_EXT_SYNC},
  {"xorTransform", m_xor_transform, KUAW_EXT_ASYNC},
};

static const KuawExtensionV1 EXT_DEF = {
  KUAW_EXT_ABI_V1,
  "${pluginId}",
  "0.1.0",
  on_init,
  on_cleanup,
  METHODS,
  sizeof(METHODS) / sizeof(METHODS[0]),
};

KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_entry(void) {
  return &EXT_DEF;
}
`;

  const stdFlag = isCpp ? '-std=c++20' : '-std=c11';
  const zigSub = isCpp ? 'c++' : 'cc';
  const hostComp = isCpp ? 'clang++' : 'clang';

  return {
    [srcFile]: code,
    'scripts/build.mjs': `import { execFileSync, spawnSync } from 'node:child_process';
import { mkdirSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const src = join(root, '${srcFile}');
const inc = join(root, 'include');
const all = process.argv.includes('--all');
const hasZig = spawnSync('zig', ['version'], { encoding: 'utf8' }).status === 0;

const MATRIX = [
  { key: 'darwin-arm64', zig: 'aarch64-macos', macArch: 'arm64', file: 'lib${pluginId}.dylib' },
  { key: 'darwin-x64', zig: 'x86_64-macos', macArch: 'x86_64', file: 'lib${pluginId}.dylib' },
  { key: 'win32-x64', zig: 'x86_64-windows-gnu', file: '${pluginId}.dll' },
  { key: 'linux-x64', zig: 'x86_64-linux-gnu.2.28', file: 'lib${pluginId}.so' },
  { key: 'linux-arm64', zig: 'aarch64-linux-gnu.2.28', file: 'lib${pluginId}.so' },
];

const hostKey = \`\${process.platform}-\${process.arch}\`;
const targets = all ? MATRIX : MATRIX.filter(m => m.key === hostKey);

for (const t of targets) {
  const outDir = join(root, 'prebuilds', t.key);
  mkdirSync(outDir, { recursive: true });
  const dest = join(outDir, t.file);
  if (t.macArch && process.platform === 'darwin') {
    execFileSync('${hostComp}', ['${stdFlag}', '-O2', '-shared', '-fPIC', '-arch', t.macArch, '-I', inc, src, '-o', dest], { stdio: 'inherit' });
  } else if (hasZig) {
    execFileSync('zig', ['${zigSub}', '-target', t.zig, '${stdFlag}', '-O2', '-Wl,-s', '-shared', '-fPIC', '-I', inc, src, '-o', dest], { stdio: 'inherit' });
  } else {
    execFileSync('${hostComp}', ['${stdFlag}', '-O2', '-shared', '-fPIC', '-I', inc, src, '-o', dest], { stdio: 'inherit' });
  }
  console.log(\`Built \${dest}\`);
}
`,
  };
}

function zigTemplate(pluginId: string): Record<string, string> {
  return {
    'native/plugin.zig': `// ${pluginId}：基于 kuaw_ext_v1 纯 C ABI 的 Zig 0.17 原生动态插件（支持单机交叉编译五大桌面平台）
const std = @import("std");

pub const KUAW_EXT_ABI_V1: u32 = 1;
pub const KUAW_EXT_ASYNC: u32 = 0;
pub const KUAW_EXT_SYNC: u32 = 1 << 0;

pub const KuawExtFreeFn = ?*const fn (data: ?*anyopaque, len: usize, opaque_ptr: ?*anyopaque) callconv(.c) void;

pub const KuawExtBuffer = extern struct {
    data: ?[*]u8,
    len: usize,
    free_fn: KuawExtFreeFn,
    opaque_ptr: ?*anyopaque,
    present: bool,
};

pub const KuawExtHostApi = extern struct {
    abi_version: u32,
    alloc: *const fn (size: usize) callconv(.c) ?*anyopaque,
    free_mem: *const fn (ptr: ?*anyopaque) callconv(.c) void,
    now_ns: *const fn () callconv(.c) u64,
    data_dir: *const fn (app_name: [*:0]const u8, out_utf8: [*]u8, cap: usize) callconv(.c) usize,
    log: *const fn (msg_utf8: [*:0]const u8) callconv(.c) void,
    emit_event: *const fn (ext_name: [*:0]const u8, event_name: [*:0]const u8, json_utf8: [*]const u8, json_len: usize) callconv(.c) void,
    get_ui_bridge: ?*const fn () callconv(.c) ?*const anyopaque,
    add_ui_hooks: ?*const fn (on_sync: ?*const anyopaque, on_node_drop: ?*const anyopaque) callconv(.c) void,
    surface_bind: ?*const fn (id: u32, ops: ?*const anyopaque, ud: ?*anyopaque) callconv(.c) bool,
    surface_focus: ?*const fn (id: u32) callconv(.c) void,
    surface_damage: ?*const fn (id: u32, rect: ?[*]const f32) callconv(.c) void,
    query_service: ?*const fn (name: [*:0]const u8, version: u32) callconv(.c) ?*const anyopaque,
    surface_cursor: ?*const fn (id: u32, cursor: u32) callconv(.c) void,
};

pub const KuawExtCall = extern struct {
    host: *const KuawExtHostApi,
    ext_state: ?*anyopaque,
    text: ?[*]const u8,
    text_len: usize,
    input: ?[*]const u8,
    input_len: usize,
};

pub const KuawExtResult = extern struct {
    ok: bool,
    text: ?[*]u8,
    text_len: usize,
    text_free: KuawExtFreeFn,
    text_opaque: ?*anyopaque,
    output: KuawExtBuffer,
};

pub const KuawExtMethod = extern struct {
    name: [*:0]const u8,
    fn_ptr: *const fn (call: *KuawExtCall, res: *KuawExtResult) callconv(.c) void,
    flags: u32,
};

pub const KuawExtensionV1 = extern struct {
    abi_version: u32,
    name: [*:0]const u8,
    version: [*:0]const u8,
    on_init: ?*const fn (host: *const KuawExtHostApi, out_state: *?*anyopaque) callconv(.c) bool,
    on_cleanup: ?*const fn (host: *const KuawExtHostApi, state: ?*anyopaque) callconv(.c) void,
    methods: [*]const KuawExtMethod,
    method_count: usize,
};

fn hostFreeCb(data: ?*anyopaque, _: usize, opaque_ptr: ?*anyopaque) callconv(.c) void {
    if (data != null and opaque_ptr != null) {
        const host: *const KuawExtHostApi = @ptrCast(@alignCast(opaque_ptr));
        host.free_mem(data);
    }
}

fn setOkText(res: *KuawExtResult, host: *const KuawExtHostApi, msg: []const u8) void {
    const raw = host.alloc(msg.len + 1) orelse {
        res.ok = false;
        return;
    };
    const dst: [*]u8 = @ptrCast(raw);
    if (msg.len > 0) @memcpy(dst[0..msg.len], msg);
    dst[msg.len] = 0;
    res.ok = true;
    res.text = dst;
    res.text_len = msg.len;
    res.text_free = hostFreeCb;
    res.text_opaque = @constCast(@ptrCast(host));
}

fn onInit(host: *const KuawExtHostApi, out_state: *?*anyopaque) callconv(.c) bool {
    const st = host.alloc(8) orelse return false;
    const ts: *align(1) u64 = @ptrCast(st);
    ts.* = host.now_ns();
    out_state.* = st;
    return true;
}

fn onCleanup(host: *const KuawExtHostApi, state: ?*anyopaque) callconv(.c) void {
    if (state != null) host.free_mem(state);
}

fn methodPing(call: *KuawExtCall, res: *KuawExtResult) callconv(.c) void {
    const prefix = "pong:${pluginId}:";
    const tail: []const u8 = if (call.text) |t| t[0..call.text_len] else "";
    var stack_buf: [512]u8 = undefined;
    const total = @min(prefix.len + tail.len, stack_buf.len);
    @memcpy(stack_buf[0..prefix.len], prefix);
    if (total > prefix.len) {
        @memcpy(stack_buf[prefix.len..total], tail[0 .. total - prefix.len]);
    }
    setOkText(res, call.host, stack_buf[0..total]);
}

fn methodXorTransform(call: *KuawExtCall, res: *KuawExtResult) callconv(.c) void {
    var key: u8 = 0x5a;
    if (call.text) |t| {
        if (call.text_len > 0) {
            const txt = std.mem.trim(u8, t[0..call.text_len], " \\t\\r\\n");
            key = std.fmt.parseInt(u8, txt, 0) catch 0x5a;
        }
    }
    const n = call.input_len;
    const raw = call.host.alloc(if (n > 0) n else 1) orelse {
        res.ok = false;
        return;
    };
    const out: [*]u8 = @ptrCast(raw);
    if (n > 0) {
        if (call.input) |src| {
            for (0..n) |i| out[i] = src[i] ^ key;
        }
    } else {
        out[0] = 0;
    }
    var ev_buf: [96]u8 = undefined;
    const ev = std.fmt.bufPrint(&ev_buf, "{{\\"bytes\\":{d},\\"key\\":{d}}}", .{ n, key }) catch "{}";
    call.host.emit_event("${pluginId}", "transformed", ev.ptr, ev.len);
    res.ok = true;
    res.output = .{
        .data = out,
        .len = n,
        .free_fn = hostFreeCb,
        .opaque_ptr = @constCast(@ptrCast(call.host)),
        .present = true,
    };
}

const METHODS = [_]KuawExtMethod{
    .{ .name = "ping", .fn_ptr = methodPing, .flags = KUAW_EXT_SYNC },
    .{ .name = "xorTransform", .fn_ptr = methodXorTransform, .flags = KUAW_EXT_ASYNC },
};

const EXT_DEF = KuawExtensionV1{
    .abi_version = KUAW_EXT_ABI_V1,
    .name = "${pluginId}",
    .version = "0.1.0",
    .on_init = onInit,
    .on_cleanup = onCleanup,
    .methods = &METHODS,
    .method_count = METHODS.len,
};

export fn kuaw_ext_entry() callconv(.c) *const KuawExtensionV1 {
    return &EXT_DEF;
}
`,
    'scripts/build.mjs': `import { execFileSync } from 'node:child_process';
import { mkdirSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const src = join(root, 'native', 'plugin.zig');
const all = process.argv.includes('--all');

const MATRIX = [
  { key: 'darwin-arm64', zig: 'aarch64-macos', file: 'lib${pluginId}.dylib' },
  { key: 'darwin-x64', zig: 'x86_64-macos', file: 'lib${pluginId}.dylib' },
  { key: 'win32-x64', zig: 'x86_64-windows-gnu', file: '${pluginId}.dll' },
  { key: 'linux-x64', zig: 'x86_64-linux-gnu', file: 'lib${pluginId}.so' },
  { key: 'linux-arm64', zig: 'aarch64-linux-gnu', file: 'lib${pluginId}.so' },
];

const hostKey = \`\${process.platform}-\${process.arch}\`;
const targets = all ? MATRIX : MATRIX.filter(m => m.key === hostKey);

for (const t of targets) {
  const outDir = join(root, 'prebuilds', t.key);
  mkdirSync(outDir, { recursive: true });
  const dest = join(outDir, t.file);
  execFileSync('zig', ['build-lib', src, '-dynamic', '-O', 'ReleaseSmall', '-fstrip', \`-target\`, t.zig, \`-femit-bin=\${dest}\`], {
    cwd: root,
    stdio: 'inherit',
  });
  console.log(\`Built \${dest}\`);
}
`,
  };
}

function wasmTemplate(pluginId: string, pkgName: string, kuawPeerRange: string): Record<string, string> {
  return {
    'native/module.c': `// ${pluginId}：零平台矩阵耦合的纯 WebAssembly 原生算力模块（一次编译 .wasm，跨 macOS / Windows / Linux / iOS / Android 五端同跑）
#include <stddef.h>
#include <stdint.h>

#define WASM_EXPORT(name) __attribute__((export_name(name)))

WASM_EXPORT("add_i32")
int32_t add_i32(int32_t a, int32_t b) {
  return a + b;
}

// 适配 WasmModuleHandle.callBuffer(fn, input, { outCap: input.byteLength, returnLength: true, extraI32: [key] })
WASM_EXPORT("xor_transform")
uint32_t xor_transform(uint32_t in_off, uint32_t in_len, uint32_t out_off, uint32_t out_cap, int32_t key) {
  if (in_len > out_cap) in_len = out_cap;
  const uint8_t *src = (const uint8_t *)(uintptr_t)in_off;
  uint8_t *dst = (uint8_t *)(uintptr_t)out_off;
  uint8_t k = (uint8_t)(key & 0xff);
  for (uint32_t i = 0; i < in_len; i++) {
    dst[i] = src[i] ^ k;
  }
  return in_len;
}

// 50 MB+ 字节流零拷贝吞吐摘要示例（FNV-1a 32-bit 折叠签名）
WASM_EXPORT("stream_digest32")
uint32_t stream_digest32(uint32_t in_off, uint32_t in_len) {
  const uint8_t *src = (const uint8_t *)(uintptr_t)in_off;
  uint32_t h = 2166136261u;
  for (uint32_t i = 0; i < in_len; i++) {
    h ^= (uint32_t)src[i];
    h *= 16777619u;
  }
  return h;
}
`,
    'scripts/build.mjs': `import { spawnSync } from 'node:child_process';
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const src = join(root, 'native', 'module.c');
const distDir = join(root, 'dist');
mkdirSync(distDir, { recursive: true });
const wasmOut = join(distDir, '${pluginId}.wasm');

const zig = spawnSync('zig', [
  'cc', '-target', 'wasm32-freestanding', '-O3', '-nostdlib',
  '-Wl,--no-entry', '-Wl,--export-dynamic', '-Wl,-z,stack-size=32768', '-Wl,--initial-memory=131072', '-Wl,--max-memory=268435456',
  src, '-o', wasmOut,
], { cwd: root, stdio: 'inherit' });

if (zig.status !== 0) {
  const clang = spawnSync('clang', [
    '--target=wasm32', '-O3', '-nostdlib',
    '-Wl,--no-entry', '-Wl,--export-all', '-Wl,-z,stack-size=32768', '-Wl,--initial-memory=131072', '-Wl,--max-memory=268435456',
    src, '-o', wasmOut,
  ], { cwd: root, stdio: 'inherit' });
  if (clang.status !== 0) {
    throw Error('编译 .wasm 失败：请安装 zig 0.17+ 或带 wasm32 目标的 clang/lld');
  }
}

const bytes = readFileSync(wasmOut);
const arrLiteral = [...bytes].join(',');
writeFileSync(
  join(root, 'src', 'wasm-binary.ts'),
  \`// 由 scripts/build.mjs 自动生成（\${bytes.length} 字节），供 esbuild 单文件零路径依赖直嵌\\nexport const WASM_BYTES = new Uint8Array([\${arrLiteral}]);\\n\`,
  'utf8',
);
console.log(\`Built \${wasmOut} (\${bytes.length} bytes) -> src/wasm-binary.ts\`);
`,
    'src/wasm-binary.ts': `// 初始最小合法空 Wasm 头占位；执行 node scripts/build.mjs 后自动替换为编译产物
export const WASM_BYTES = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0]);
`,
    'src/index.ts': `// ${pkgName}：基于 kuaw 内置 WAMR 2.4.6 的跨五端纯 ESM WebAssembly 算力包
import { openWasm, type WasmModule } from '@kuaw/vue';
import { WASM_BYTES } from './wasm-binary.ts';

export const MODULE_NAME = '${pluginId}';

let modPromise: Promise<WasmModule> | null = null;

export function getModule(): Promise<WasmModule> {
  if (!modPromise) {
    modPromise = openWasm(WASM_BYTES).catch(err => {
      modPromise = null;
      throw err;
    });
  }
  return modPromise;
}

export async function addI32(a: number, b: number): Promise<number> {
  const mod = await getModule();
  return Number(await mod.call('add_i32', [a | 0, b | 0]));
}

export async function xorTransform(input: Uint8Array | ArrayBuffer, key = 0x5a): Promise<Uint8Array> {
  const mod = await getModule();
  const len = input instanceof ArrayBuffer ? input.byteLength : input.byteLength;
  const r = await mod.callBuffer('xor_transform', input, {
    outputBytes: len,
    returnValueIsOutputLength: true,
    extraArgs: [key & 0xff],
  });
  return r.output ?? new Uint8Array(0);
}

export async function streamDigest32(input: Uint8Array | ArrayBuffer): Promise<number> {
  const mod = await getModule();
  const r = await mod.callBuffer('stream_digest32', input);
  return Number(BigInt.asUintN(32, BigInt(r.rawReturn)));
}

export async function dispose(): Promise<void> {
  if (!modPromise) return;
  const mod = await modPromise;
  modPromise = null;
  await mod.close();
}
`,
    'package.json': `${JSON.stringify(
      {
        name: pkgName,
        version: '0.1.0',
        type: 'module',
        exports: { '.': './src/index.ts' },
        files: ['src', 'dist'],
        scripts: {
          'build:wasm': 'node scripts/build.mjs',
        },
        peerDependencies: {
          '@kuaw/vue': kuawPeerRange,
        },
      },
      null,
      2,
    )}\n`,
    'tsconfig.json': `${JSON.stringify(
      {
        compilerOptions: {
          target: 'ES2023',
          lib: ['ES2023', 'DOM'],
          module: 'ESNext',
          moduleResolution: 'bundler',
          strict: true,
          noUncheckedIndexedAccess: true,
          verbatimModuleSyntax: true,
          allowImportingTsExtensions: true,
          noEmit: true,
          skipLibCheck: true,
        },
        include: ['src'],
      },
      null,
      2,
    )}\n`,
    '.gitignore': `node_modules/\ndist/\n.DS_Store\n`,
  };
}

export function initPluginProject(opts: PluginInitOptions): {
  dir: string;
  pluginId: string;
  pkgName: string;
  lang: PluginLang;
  files: string[];
} {
  const langRaw = (opts.lang?.trim().toLowerCase() || 'rust');
  const normalizedLang: PluginLang =
    langRaw === 'rs' || langRaw === 'rust' ? 'rust'
    : langRaw === 'go' || langRaw === 'golang' ? 'go'
    : langRaw === 'cpp' || langRaw === 'c++' || langRaw === 'cxx' ? 'cpp'
    : langRaw === 'zig' ? 'zig'
    : langRaw === 'c' ? 'c'
    : langRaw === 'wasm' || langRaw === 'webassembly' ? 'wasm'
    : (() => { throw Error(`--lang 只支持 rust、go、cpp、zig、c 或 wasm，当前为 "${opts.lang}"`); })();

  const targetDir = resolve(opts.dir);
  if (existsSync(targetDir)) {
    if (!statSync(targetDir).isDirectory()) throw Error(`目标路径 ${targetDir} 已存在且不是目录`);
    const blocking = readdirSync(targetDir).filter(f => !ALLOWED_EXISTING.has(f));
    if (blocking.length > 0) {
      throw Error(`目标目录 ${targetDir} 非空（含 ${blocking.slice(0, 3).join('、')}），请指定空目录或新目录`);
    }
  } else {
    mkdirSync(targetDir, { recursive: true });
  }

  const folder = basename(targetDir);
  const pluginId = normalizePluginId(opts.name?.trim() || folder);
  const pkgName = normalizeNpmName(opts.name?.trim() || folder, pluginId);
  const kuawPeerRange = opts.version ? `^${opts.version}` : '>=0.7.0';

  if (normalizedLang === 'wasm') {
    const wasmFiles = wasmTemplate(pluginId, pkgName, kuawPeerRange);
    const writtenWasm: string[] = [];
    for (const [relPath, content] of Object.entries(wasmFiles)) {
      const abs = join(targetDir, relPath);
      mkdirSync(dirname(abs), { recursive: true });
      writeFileSync(abs, content, 'utf8');
      writtenWasm.push(relPath);
    }
    return { dir: targetDir, pluginId, pkgName, lang: normalizedLang, files: writtenWasm };
  }

  const headerText = readFileSync(join(ROOT, 'native/include/kuaw_ext.h'), 'utf8');

  const langFiles =
    normalizedLang === 'rust' ? rustTemplate(pluginId, pkgName)
    : normalizedLang === 'go' ? goTemplate(pluginId, pkgName)
    : normalizedLang === 'zig' ? zigTemplate(pluginId)
    : cppOrCTemplate(pluginId, normalizedLang === 'cpp');

  const files: Record<string, string> = {
    'include/kuaw_ext.h': headerText,
    ...langFiles,
    'package.json': `${JSON.stringify(
      {
        name: pkgName,
        version: '0.1.0',
        type: 'module',
        exports: { '.': './src/index.ts' },
        files: ['src', 'prebuilds', 'include'],
        scripts: {
          'build:native': 'node scripts/build.mjs',
        },
        kuawPlugin: {
          name: pluginId,
          abi: 1,
          entry: 'kuaw_ext_entry',
          platforms: {
            'darwin-arm64': `./prebuilds/darwin-arm64/lib${pluginId}.dylib`,
            'darwin-x64': `./prebuilds/darwin-x64/lib${pluginId}.dylib`,
            'win32-x64': `./prebuilds/win32-x64/${pluginId}.dll`,
            'linux-x64': `./prebuilds/linux-x64/lib${pluginId}.so`,
            'linux-arm64': `./prebuilds/linux-arm64/lib${pluginId}.so`,
          },
        },
        peerDependencies: {
          '@kuaw/vue': opts.version ? `^${opts.version}` : '>=0.7.0',
        },
      },
      null,
      2,
    )}\n`,
    'tsconfig.json': `${JSON.stringify(
      {
        compilerOptions: {
          target: 'ES2023',
          lib: ['ES2023', 'DOM'],
          module: 'ESNext',
          moduleResolution: 'bundler',
          strict: true,
          noUncheckedIndexedAccess: true,
          verbatimModuleSyntax: true,
          allowImportingTsExtensions: true,
          noEmit: true,
          skipLibCheck: true,
        },
        include: ['src'],
      },
      null,
      2,
    )}\n`,
    '.gitignore': `node_modules/\ntarget/\nprebuilds/\n.DS_Store\n`,
    'src/index.ts': `// ${pkgName}：强类型纯 ESM 前端调用包装（自动对接 QuickJS 零拷贝直通桥与 kuaw dev 跨进程管道）
import { callExtension, callExtensionSync, hasExtension, onExtensionEvent } from '@kuaw/vue';

export const PLUGIN_NAME = '${pluginId}';

export interface TransformEvent {
  readonly bytes: number;
  readonly key: number;
}

export function isLoaded(): boolean {
  return hasExtension(PLUGIN_NAME);
}

/** 微秒级同步健康探测（QuickJS 单文件模式下零拷贝直调；kuaw dev 跨进程模式下自动回退异步） */
export async function ping(message = ''): Promise<string> {
  try {
    return callExtensionSync(PLUGIN_NAME, 'ping', message).text;
  } catch {
    const res = await callExtension(PLUGIN_NAME, 'ping', message);
    return res.text;
  }
}

/** 后台 C Worker 线程池异步零拷贝二进制变换（不阻塞 120Hz UI 主线程，0 memcpy 返回 ArrayBuffer） */
export async function xorTransform(input: Uint8Array | ArrayBuffer, key = 0x5a): Promise<Uint8Array> {
  const res = await callExtension(PLUGIN_NAME, 'xorTransform', String(key & 0xff), { input });
  return res.buffer ? new Uint8Array(res.buffer) : new Uint8Array(0);
}

/** 订阅原生插件通过 host->emit_event 主动推送的异步完成事件 */
export function onTransformed(listener: (ev: TransformEvent) => void): () => void {
  return onExtensionEvent(PLUGIN_NAME, (event, data) => {
    if (event === 'transformed' && data && typeof data === 'object') {
      listener(data as TransformEvent);
    }
  });
}
`,
    '.github/workflows/publish.yml': `name: Build & Publish kuawPlugin

on:
  push:
    tags: ['v*']
  workflow_dispatch:

jobs:
  prebuild:
    strategy:
      matrix:
        include:
          - os: macos-15
            key: darwin-arm64
          - os: macos-13
            key: darwin-x64
          - os: windows-2025
            key: win32-x64
          - os: ubuntu-24.04
            key: linux-x64
    runs-on: \${{ matrix.os }}
    steps:
      - uses: actions/checkout@v4
      - uses: actions/setup-node@v4
        with:
          node-version: '24'
      - name: Build native kuaw_ext_v1 shared library
        run: node scripts/build.mjs
      - uses: actions/upload-artifact@v4
        with:
          name: prebuild-\${{ matrix.key }}
          path: prebuilds/\${{ matrix.key }}/*

  publish:
    if: startsWith(github.ref, 'refs/tags/v')
    needs: [prebuild]
    runs-on: ubuntu-24.04
    permissions:
      contents: read
      id-token: write
    steps:
      - uses: actions/checkout@v4
      - uses: actions/setup-node@v4
        with:
          node-version: '24'
          registry-url: 'https://registry.npmjs.org'
      - uses: actions/download-artifact@v4
        with:
          pattern: prebuild-*
          path: prebuilds-dl
      - run: |
          mkdir -p prebuilds
          for d in prebuilds-dl/prebuild-*; do
            k="\${d#prebuilds-dl/prebuild-}"
            mkdir -p "prebuilds/\$k"
            cp "\$d"/* "prebuilds/\$k/"
          done
      - run: npm publish --provenance --access public
        env:
          NODE_AUTH_TOKEN: \${{ secrets.NPM_TOKEN }}
`,
  };

  const written: string[] = [];
  for (const [relPath, content] of Object.entries(files)) {
    const abs = join(targetDir, relPath);
    mkdirSync(dirname(abs), { recursive: true });
    writeFileSync(abs, content, 'utf8');
    written.push(relPath);
  }

  return { dir: targetDir, pluginId, pkgName, lang: normalizedLang, files: written };
}
