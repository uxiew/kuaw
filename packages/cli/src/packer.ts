// 无 C 编译器环境的秒级单文件封包器（kuaw pack）：
// 仅用 Node.js（esbuild + Buffer + node:crypto SHA-256），把编译好的 Vue/TSX JS 包、窗口元数据与可选 KUAWEXT1 原生动态插件表直接注入预编译基底：
// - 双档预编译基底：
//   1) 默认标准档（kuaw-stub-std-*，~2.2 MB，甜点上限 < 10.0 MB）：预编入 sqlite、keychain、webview、wasm（WAMR 2.4.6）、K_SURFACE 与动态插件加载器，
//      前端开发者无需安装任何 C/Zig/Rust 编译器，即可秒级封包常见桌面应用、WebAssembly 原生算力模块及 npm 多语言动态插件（kuawPlugin）；
//   2) 极简裸核档（--slim -> kuaw-stub-*，~1.1 MB，红线 < 1.2 MB / 1.5 MB）：零可选扩展，微内核零膨胀。
// - Windows PE64 / Linux ELF64：写入文件末尾 16 字节对齐 Overlay；
// - macOS Mach-O 64：注入 __LINKEDIT 段并由纯 JS 生成 Apple Silicon CS_SuperBlob + CS_CodeDirectory (SHA-256 4KB 页哈希) ad-hoc 签名。
import { createHash } from 'node:crypto';
import { spawnSync } from 'node:child_process';
import { chmodSync, copyFileSync, existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { buildNative, resolveExtensions } from '../../../native/scripts/build-native.mjs';
import { audit } from './binary-audit.ts';
import { extBudgetMb } from './build.ts';
import { bundleApp, loweredNote, normalizeJsEngine, readApp } from './compiler.ts';
import { packJs } from './payload.ts';
import { cefHelperName, findCef } from './cef.ts';
import { discoverPlugins, encodePluginsOverlay } from './plugins.ts';
import { BUILD_DIR, CLI_VERSION, DIST, IN_REPO, ROOT } from './workspace.ts';

const MAGIC0 = 0x5741554b; // 'KUAW'
const MAGIC1 = 0x4b434150; // 'PACK'
const LIMIT = { macos: 1.2, windows: 1.5, linux: 1.2 };
export const STANDARD_LIMIT_MB = 10.0;
export const STANDARD_STUB_EXT_LIST = ['sqlite', 'keychain', 'webview', 'wasm'] as const;
export const STANDARD_STUB_EXTS = new Set<string>(STANDARD_STUB_EXT_LIST);

// 无扩展裸空壳原生代码段基线（MB）：当用户显式通过 --stub 传入预编入 sqlite/webview 等扩展的定制基底时，
// 仅对超出裸基底的原生 C 扩展增量放行预算，--slim 极简裸核档仍严格锁死 1.2 MB / 1.5 MB 红线。
const BARE_NATIVE_CEIL: Record<PackTarget, number> = { macos: 1.05, windows: 1.22, linux: 1.05 };
const SQLITE_HEADER_MAGIC = Buffer.from('SQLite format 3\0', 'latin1');

export type PackTarget = 'macos' | 'windows' | 'linux';
export type TargetArch = 'x64' | 'arm64';
export type StubTier = 'slim' | 'std';

export interface PackWindow {
  title: string;
  width: number;
  height: number;
  /** 见 AppConfig.meta */
  meta?: string;
}

export function normalizeExtId(raw: string): string {
  const low = raw.trim().toLowerCase();
  return low === 'ext-sqlite' || low === 'sqlite' ? 'sqlite'
    : low === 'ext-keychain' || low === 'keychain' ? 'keychain'
    : low === 'ext-webview' || low === 'webview' ? 'webview'
    : low === 'ext-wasm' || low === 'wasm' ? 'wasm'
    : low === 'ext-pty' || low === 'pty' ? 'pty'
    : raw.trim();
}

/** JS、结尾的 0、再跟着 meta。QuickJS 要求源码以 0 结尾 */
const withMeta = (js: Buffer, win: PackWindow) => Buffer.concat([js, Buffer.from([0]), Buffer.from(win.meta ?? '')]);
function makeFooter(jsOff: number, jsLen: number, win: PackWindow): Buffer {
  const ft = Buffer.alloc(128, 0);
  ft.writeUInt32LE(MAGIC0, 0);
  ft.writeUInt32LE(MAGIC1, 4);
  ft.writeUInt32LE(jsOff >>> 0, 8);
  ft.writeUInt32LE(jsLen >>> 0, 12);
  ft.writeUInt16LE(Math.min(win.width || 960, 65535), 16);
  ft.writeUInt16LE(Buffer.byteLength(win.meta ?? ''), 18);
  ft.writeUInt32LE((win.height || 640) >>> 0, 20);
  const tb = Buffer.from(win.title || 'kuaw', 'utf8');
  tb.copy(ft, 24, 0, Math.min(tb.length, 103));
  return ft;
}

/** 已经封过包的文件里，原来那个空壳在哪结束；没封过包就是文件长度 */
export function overlayStart(exe: Buffer): number {
  if (exe.length >= 192 && exe.readUInt32LE(exe.length - 128) === MAGIC0 && exe.readUInt32LE(exe.length - 124) === MAGIC1) {
    const off = exe.readUInt32LE(exe.length - 120);
    if (off >= 64 && off <= exe.length - 128) return off;
  }
  return exe.length;
}

function packOverlayBuffer(stub: Buffer, source: Buffer, win: PackWindow, pluginsOverlay?: Buffer): Buffer {
  const js = packJs(source), body = withMeta(js, win);
  const baseEnd = overlayStart(stub), jsOff = (baseEnd + 15) & ~15;
  const hasPlugins = Boolean(pluginsOverlay && pluginsOverlay.length > 0);
  if (!hasPlugins) {
    // 后面补 0，补到 footer 落在 16 的倍数上。
    // signtool 追加证书前会把文件补齐到 8 字节，长度不齐的话 footer 和证书之间就多出几个字节，签名后找不到载荷
    const tail = Buffer.alloc(-body.length & 15);
    return Buffer.concat([stub.subarray(0, baseEnd), Buffer.alloc(jsOff - baseEnd), body, tail, makeFooter(jsOff, js.length, win)]);
  }
  const afterMeta = jsOff + body.length;
  const extPos = (afterMeta + 7) & ~7;
  const afterExt = extPos + pluginsOverlay!.length;
  const footerOff = (afterExt + 15) & ~15;
  return Buffer.concat([
    stub.subarray(0, baseEnd),
    Buffer.alloc(jsOff - baseEnd),
    body,
    Buffer.alloc(extPos - afterMeta),
    pluginsOverlay!,
    Buffer.alloc(footerOff - afterExt),
    makeFooter(jsOff, js.length, win),
  ]);
}

export function packPeBuffer(stub: Buffer, js: Buffer, win: PackWindow, pluginsOverlay?: Buffer): Buffer {
  if (stub.length < 64 || stub.toString('latin1', 0, 2) !== 'MZ') throw Error('基底文件不是合法的 Windows PE 可执行文件');
  return packOverlayBuffer(stub, js, win, pluginsOverlay);
}

export function packElfBuffer(stub: Buffer, js: Buffer, win: PackWindow, pluginsOverlay?: Buffer): Buffer {
  if (stub.length < 64 || stub.readUInt32BE(0) !== 0x7f454c46 || stub[4] !== 2) {
    throw Error('基底文件不是合法的 64 位 Linux ELF 可执行文件');
  }
  return packOverlayBuffer(stub, js, win, pluginsOverlay);
}

export function machoBaseEnd(stub: Buffer): number {
  if (stub.length < 32 || stub.readUInt32LE(0) !== 0xfeedfacf) throw Error('基底文件不是 64 位 Mach-O 可执行文件');
  const ncmds = stub.readUInt32LE(16), sizeofcmds = stub.readUInt32LE(20);
  if (32 + sizeofcmds > stub.length) throw Error('Mach-O 加载命令头越界');
  let leOff = -1, origSigOff = -1, off = 32;
  for (let i = 0; i < ncmds && off + 8 <= 32 + sizeofcmds; i++) {
    const cmd = stub.readUInt32LE(off), cmdsz = stub.readUInt32LE(off + 4);
    if (cmdsz < 8 || off + cmdsz > 32 + sizeofcmds) throw Error('Mach-O 加载命令损坏');
    if (cmd === 0x19 && cmdsz >= 72) {
      const seg = stub.toString('latin1', off + 8, off + 24).replace(/\0.*$/, '');
      if (seg === '__LINKEDIT') leOff = Number(stub.readBigUInt64LE(off + 40));
    } else if (cmd === 0x1d && cmdsz >= 16) {
      origSigOff = stub.readUInt32LE(off + 8);
    }
    off += cmdsz;
  }
  if (leOff < 0 || origSigOff < leOff) return stub.length;
  if (origSigOff >= leOff + 128 && stub.readUInt32LE(origSigOff - 128) === MAGIC0 && stub.readUInt32LE(origSigOff - 124) === MAGIC1) {
    const prevOff = stub.readUInt32LE(origSigOff - 120);
    if (prevOff >= leOff && prevOff <= origSigOff - 128) return prevOff;
  }
  return origSigOff;
}

function stubNativeBytes(target: PackTarget, stub: Buffer): number {
  return target === 'macos' ? machoBaseEnd(stub) : overlayStart(stub);
}

/** 封过包的程序里，哪一段是不随业务代码变的原生部分。同一版 kuaw 打出来的两个版本，这一段位置和内容都一样，自更新就不用再下它。
 *  文件头不算：里面记着载荷大小、签名位置。没封过包（kuaw build 把 JS 编进了代码段）返回 null */
export function nativeSpan(b: Buffer): [from: number, to: number] | null {
  if (b.length < 1024) return null;
  if (b.readUInt32BE(0) === 0xcafebabe) { // 通用二进制只管第一片：后面几片的位置会被前一片的 JS 撑着走
    const at = b.readUInt32BE(16), span = nativeSpan(b.subarray(at, at + b.readUInt32BE(20)));
    return span && [at + span[0], at + span[1]];
  }
  if (b.readUInt32LE(0) === 0xfeedfacf) {
    const to = machoBaseEnd(b);
    return b.indexOf('KUAWPACK', to, 'latin1') < 0 ? null : [Math.ceil((32 + b.readUInt32LE(20)) / 4096) * 4096, to];
  }
  if (b.readUInt32BE(0) === 0x7f454c46) { const to = overlayStart(b); return to === b.length ? null : [0, to]; }
  if (b.toString('latin1', 0, 2) !== 'MZ') return null;
  const pe = b.readUInt32LE(0x3c), opt = pe + 24, cert = b.readUInt32LE(opt + 144), body = cert ? b.subarray(0, cert) : b, end = overlayStart(body);
  if (end === body.length) return null;
  const last = opt + b.readUInt16LE(pe + 20) + (b.readUInt16LE(pe + 6) - 1) * 40; // 资源段在最后，里面有版本号
  return [b.readUInt32LE(opt + 60), b.toString('latin1', last, last + 6) === '.rsrc\0' ? b.readUInt32LE(last + 20) : end];
}

export function packMachoBuffer(
  stub: Buffer,
  source: Buffer,
  win: PackWindow,
  ident = 'kuaw-app',
  pluginsOverlay?: Buffer,
): Buffer {
  const js = packJs(source), body = withMeta(js, win);
  if (stub.length < 32 || stub.readUInt32LE(0) !== 0xfeedfacf) throw Error('基底文件不是 64 位 Mach-O 可执行文件');
  const ncmds = stub.readUInt32LE(16), sizeofcmds = stub.readUInt32LE(20);
  if (32 + sizeofcmds > stub.length) throw Error('Mach-O 加载命令头越界');

  let textOff = -1, textSz = -1, leCmdOff = -1, leOff = -1, sigCmdOff = -1, origSigOff = -1;
  let off = 32;
  for (let i = 0; i < ncmds && off + 8 <= 32 + sizeofcmds; i++) {
    const cmd = stub.readUInt32LE(off), cmdsz = stub.readUInt32LE(off + 4);
    if (cmdsz < 8 || off + cmdsz > 32 + sizeofcmds) throw Error('Mach-O 加载命令损坏');
    if (cmd === 0x19 && cmdsz >= 72) { // LC_SEGMENT_64
      const seg = stub.toString('latin1', off + 8, off + 24).replace(/\0.*$/, '');
      const foff = Number(stub.readBigUInt64LE(off + 40)), fsz = Number(stub.readBigUInt64LE(off + 48));
      if (seg === '__TEXT') { textOff = foff; textSz = fsz; }
      else if (seg === '__LINKEDIT') { leCmdOff = off; leOff = foff; }
    } else if (cmd === 0x1d && cmdsz >= 16) { // LC_CODE_SIGNATURE
      sigCmdOff = off;
      origSigOff = stub.readUInt32LE(off + 8);
    }
    off += cmdsz;
  }
  if (textOff < 0 || leCmdOff < 0 || sigCmdOff < 0 || origSigOff < leOff) {
    throw Error('Mach-O 基底缺少 __TEXT / __LINKEDIT / LC_CODE_SIGNATURE 段，无法执行纯 JS 重签封包');
  }

  const baseEnd = machoBaseEnd(stub);
  const jsOff = (baseEnd + 15) & ~15;
  const afterMeta = jsOff + body.length;
  const hasPlugins = Boolean(pluginsOverlay && pluginsOverlay.length > 0);
  const extPos = hasPlugins ? ((afterMeta + 7) & ~7) : afterMeta;
  const afterExt = hasPlugins ? extPos + pluginsOverlay!.length : afterMeta;
  const footerOff = (afterExt + 15) & ~15;
  const newSigOff = footerOff + 128;

  // 计算 Apple CS_SuperBlob + CS_CodeDirectory v0x20400（SHA-256 4KB 页哈希）精确尺寸
  const idBytes = Buffer.concat([Buffer.from(ident || 'kuaw-app', 'utf8'), Buffer.from([0])]);
  const cdHdrLen = 88;
  const hashOff = (cdHdrLen + idBytes.length + 3) & ~3;
  const nSlots = Math.ceil(newSigOff / 4096);
  const cdLen = hashOff + nSlots * 32;
  const sbLen = 12 + 8 + cdLen;
  const totalLen = newSigOff + sbLen;

  const out = Buffer.alloc(totalLen, 0);
  stub.copy(out, 0, 0, baseEnd);
  body.copy(out, jsOff);
  if (hasPlugins) pluginsOverlay!.copy(out, extPos);
  makeFooter(jsOff, js.length, win).copy(out, footerOff);

  // 先更新第 0 页里的 __LINKEDIT 大小与 LC_CODE_SIGNATURE 偏移，再算全部 4KB 页的 SHA-256
  const newLeFileSz = totalLen - leOff;
  const newLeVmSz = Math.ceil(newLeFileSz / 16384) * 16384;
  out.writeBigUInt64LE(BigInt(newLeVmSz), leCmdOff + 32);
  out.writeBigUInt64LE(BigInt(newLeFileSz), leCmdOff + 48);
  out.writeUInt32LE(newSigOff >>> 0, sigCmdOff + 8);
  out.writeUInt32LE(sbLen >>> 0, sigCmdOff + 12);

  // Big-Endian CS_SuperBlob + CS_CodeDirectory
  const sb = out.subarray(newSigOff, totalLen);
  sb.writeUInt32BE(0xfade0cc0, 0); // CSMAGIC_EMBEDDED_SIGNATURE
  sb.writeUInt32BE(sbLen >>> 0, 4);
  sb.writeUInt32BE(1, 8);
  sb.writeUInt32BE(0, 12);         // CSSLOT_CODEDIRECTORY
  sb.writeUInt32BE(20, 16);

  const cd = sb.subarray(20);
  cd.writeUInt32BE(0xfade0c02, 0); // CSMAGIC_CODEDIRECTORY
  cd.writeUInt32BE(cdLen >>> 0, 4);
  cd.writeUInt32BE(0x00020400, 8); // Supports execSegBase / execSegLimit / execSegFlags
  cd.writeUInt32BE(0x00000002, 12); // CS_ADHOC
  cd.writeUInt32BE(hashOff >>> 0, 16);
  cd.writeUInt32BE(cdHdrLen >>> 0, 20);
  cd.writeUInt32BE(0, 24);         // nSpecialSlots
  cd.writeUInt32BE(nSlots >>> 0, 28);
  cd.writeUInt32BE(newSigOff >>> 0, 32);
  cd[36] = 32;                     // SHA-256 摘要长度
  cd[37] = 2;                      // CS_HASHTYPE_SHA256
  cd[38] = 0;                      // platform
  cd[39] = 12;                     // log2(4096)
  cd.writeUInt32BE(0, 40);
  cd.writeUInt32BE(0, 44);
  cd.writeUInt32BE(0, 48);
  cd.writeUInt32BE(0, 52);
  cd.writeBigUInt64BE(0n, 56);
  cd.writeBigUInt64BE(BigInt(textOff), 64);
  cd.writeBigUInt64BE(BigInt(textSz), 72);
  cd.writeBigUInt64BE(1n, 80);     // CS_EXECSEG_MAIN_BINARY
  idBytes.copy(cd, cdHdrLen);

  for (let p = 0; p < nSlots; p++) {
    const s = p * 4096, e = Math.min(s + 4096, newSigOff);
    createHash('sha256').update(out.subarray(s, e)).digest().copy(cd, hashOff + p * 32);
  }
  return out;
}

export function resolveArch(target: PackTarget, arch?: TargetArch): TargetArch {
  if (target === 'windows') return 'x64';
  if (arch === 'x64' || arch === 'arm64') return arch;
  return process.arch === 'arm64' ? 'arm64' : 'x64';
}

export function stubFileName(target: PackTarget, arch: TargetArch, tier: StubTier = 'slim'): string {
  const prefix = tier === 'std' ? 'kuaw-stub-std' : 'kuaw-stub';
  return target === 'windows' ? `${prefix}-windows-x64.exe` : `${prefix}-${target}-${arch}`;
}

function verifyStubBytes(target: PackTarget, buf: Buffer, expectedSha256?: string) {
  if (expectedSha256) {
    const got = createHash('sha256').update(buf).digest('hex').toLowerCase();
    if (got !== expectedSha256.trim().toLowerCase()) {
      throw Error(`预编译基底 SHA-256 校验失败：期望 ${expectedSha256}，实际 ${got}`);
    }
  }
  if (target === 'windows') {
    if (buf.length < 64 || buf.toString('latin1', 0, 2) !== 'MZ') throw Error('获取的基底不是合法的 Windows PE64 可执行文件');
  } else if (target === 'linux') {
    if (buf.length < 64 || buf.readUInt32BE(0) !== 0x7f454c46 || buf[4] !== 2) throw Error('获取的基底不是合法的 Linux ELF64 可执行文件');
  } else {
    if (buf.length < 32 || buf.readUInt32LE(0) !== 0xfeedfacf) throw Error('获取的基底不是合法的 macOS Mach-O 64 可执行文件');
  }
}

/** 基底放哪：按内核版本分目录。只按文件名缓存的话，升级 CLI 或改了 C 代码之后还在用旧内核封包 */
export function stubDir(): string {
  if (process.env.KUAW_STUB_DIR) return resolve(process.env.KUAW_STUB_DIR);
  if (!IN_REPO) return join(BUILD_DIR, 'stub', `v${CLI_VERSION}`);
  const h = createHash('sha256');
  for (const d of ['core', 'ext', 'include', 'js', 'platform', 'scripts'])
    for (const f of (readdirSync(join(ROOT, 'native', d), { recursive: true, withFileTypes: true })).filter(e => e.isFile()).map(e => join(e.parentPath, e.name)).sort()) h.update(readFileSync(f));
  return join(BUILD_DIR, 'stub', `src-${h.digest('hex').slice(0, 10)}`);
}
/** 本机有没有能编这个目标的编译器。macOS 先问 xcode-select：没装命令行工具时直接跑 clang 会弹出系统安装框 */
export function hasCompiler(target: PackTarget): boolean {
  const run = (c: string, a: string[]) => { const r = spawnSync(c, a, { encoding: 'utf8' }); return r.status === 0 ? r.stdout : ''; };
  return target === 'macos' ? process.platform === 'darwin' && !!run('xcode-select', ['-p']) && !!run('clang', ['--version']) : run('zig', ['version']).startsWith('0.17');
}

async function fetchPrebuiltStub(
  mirror: string,
  name: string,
  target: PackTarget,
  dest: string,
  tier: StubTier,
  log: (s: string) => void,
): Promise<string> {
  const cleanBase = mirror.replace(/\/+$/, '');
  const full = `${cleanBase}/${name}`;
  log(`从镜像获取预编译空壳基底 ${full} …`);
  let bytes: Buffer;
  if (full.startsWith('file:')) {
    const localPath = fileURLToPath(full);
    if (!existsSync(localPath)) throw Error(`本地镜像不存在基底文件：${localPath}`);
    bytes = readFileSync(localPath);
  } else if (/^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(full)) {
    const res = await fetch(full, { redirect: 'follow' });
    if (!res.ok) throw Error(`拉取预编译基底失败（HTTP ${res.status}）：${full}\n可以用 KUAW_STUB_URL 换一个镜像（网址或本地目录），或者装好 C 编译器在本机编`);
    bytes = Buffer.from(await res.arrayBuffer());
  } else {
    const localPath = resolve(cleanBase, name);
    if (!existsSync(localPath)) throw Error(`镜像目录不存在基底文件：${localPath}`);
    bytes = readFileSync(localPath);
  }
  const wantSha = tier === 'std'
    ? (process.env.KUAW_STUB_STD_SHA256 ?? process.env.KUAW_STUB_SHA256)
    : process.env.KUAW_STUB_SHA256;
  verifyStubBytes(target, bytes, wantSha);
  mkdirSync(dirname(dest), { recursive: true });
  const tmp = `${dest}.tmp-${process.pid}`;
  writeFileSync(tmp, bytes);
  if (target === 'macos' || target === 'linux') chmodSync(tmp, 0o755);
  renameSync(tmp, dest);
  return dest;
}

export async function ensureStub(
  target: PackTarget,
  explicitStub?: string,
  log: (s: string) => void = console.log,
  arch?: TargetArch,
  tier: StubTier = 'slim',
): Promise<string> {
  if (explicitStub) {
    const p = resolve(explicitStub);
    if (!existsSync(p)) throw Error(`找不到指定的基底可执行文件：${p}`);
    return p;
  }
  const a = resolveArch(target, arch);
  const name = stubFileName(target, a, tier);
  const p = join(stubDir(), name);
  if (existsSync(p)) return p;
  const mirror = process.env.KUAW_STUB_URL?.trim() || (!IN_REPO && !hasCompiler(target) ? `https://github.com/uxiew/kuaw/releases/download/v${CLI_VERSION}` : '');
  if (mirror) return fetchPrebuiltStub(mirror, name, target, p, tier, log);
  log(`首次初始化 ${target}-${a} ${tier === 'std' ? '标准' : '极简'}预编译基底 ${p}（后续 kuaw pack 无需 C 编译器）…`);
  mkdirSync(stubDir(), { recursive: true });
  const part = mkdtempSync(join(stubDir(), 'part-')); // 编完再挪过去：并行的另一次封包不会读到写了一半的文件。每次一个新目录，几个平台同时编时才不会互相删。文件名不变，因为 codesign 拿它当签名标识
  await buildNative({
    target,
    arch: a,
    kind: 'stub',
    ...(tier === 'std' ? { exts: [...STANDARD_STUB_EXT_LIST], dynamicExt: true } : {}),
    out: join(part, name),
    log,
  });
  renameSync(join(part, name), p);
  rmSync(part, { recursive: true, force: true });
  return p;
}

export interface PackOptions {
  dir: string;
  target: PackTarget;
  arch?: TargetArch;
  stub?: string;
  slim?: boolean;
  js?: string;
  exts?: readonly string[];
  plugins?: readonly string[];
  /** 是否把发现的动态插件以 KUAWEXT1 格式内嵌进单文件（默认 true；macOS .app 发行包将其放入 Contents/PlugIns/ 时设为 false） */
  embedPlugins?: boolean;
  out?: string;
  skipAudit?: boolean;
  quiet?: boolean;
}

export async function packApp(opts: PackOptions) {
  const { dir, target, quiet = false } = opts;
  const arch = resolveArch(target, opts.arch);
  const log = quiet ? () => {} : console.log;
  if (opts.slim && opts.stub) throw Error('--slim 与 --stub 不能同时使用');

  const app = readApp(dir);
  const jsEngine = opts.js ? normalizeJsEngine(opts.js) : app.js;
  if (jsEngine !== 'qjs' && !opts.stub) {
    throw Error(
      `预编译空壳基底默认搭载 QuickJS-NG（qjs），切换 --js ${jsEngine} 请使用 kuaw build ${dir} --target ${target} --js ${jsEngine}，或通过 --stub 传入已编译好 ${jsEngine} 驱动的定制基底`,
    );
  }
  const mergedExts = [...new Set(
    [...app.extensions, ...(opts.exts ?? [])]
      .flatMap(x => String(x ?? '').split(','))
      .map(s => normalizeExtId(s))
      .filter(Boolean),
  )];
  const resolvedPlugins = discoverPlugins(app.dir, target, arch, [...app.plugins, ...(opts.plugins ?? [])]);
  const tier: StubTier = opts.slim ? 'slim' : 'std';

  if (opts.slim) {
    if (mergedExts.length) {
      throw Error(
        `应用声明了原生 C 扩展（${mergedExts.join(', ')}），--slim 极简裸核基底不包含任何可选扩展以锁死 < ${LIMIT[target]} MB 红线。请去掉 --slim 改用默认标准基底（< ${STANDARD_LIMIT_MB} MB），或使用 kuaw build ${dir} --target ${target} 编译`,
      );
    }
    if (resolvedPlugins.length) {
      throw Error(
        `应用挂载了原生动态插件（${resolvedPlugins.map(p => p.id).join(', ')}），--slim 极简裸核基底不包含动态加载器。请去掉 --slim 使用默认标准基底`,
      );
    }
  } else if (!opts.stub) {
    const unsupported = mergedExts.filter(e => !STANDARD_STUB_EXTS.has(e));
    if (unsupported.length) {
      throw Error(
        `默认标准预编译基底已内置 sqlite, keychain, webview, wasm 与动态插件加载器，但不包含静态 C 扩展（${unsupported.join(', ')}）。请改用 kuaw build ${dir} --target ${target} --ext ${mergedExts.join(',')}，将其封装为 kuawPlugin 动态包，或通过 --stub 指定定制基底`,
      );
    }
  }

  const stubPath = await ensureStub(target, opts.stub, log, arch, tier);

  // 从已就绪的基底起算纯封包耗时（esbuild 打包 + 二进制注入 + 纯 JS 签名）
  const t0 = performance.now();
  mkdirSync(DIST, { recursive: true });
  const tag = target === 'windows' ? 'win' : target;
  const out = resolve(opts.out ?? join(DIST, `kuaw-${app.name}-${tag}-${arch}${target === 'windows' ? '.exe' : ''}`));

  const jsOut = join(BUILD_DIR, 'gen', `pack-${app.name}-${process.pid}-${target}-${arch}.mjs`);
  mkdirSync(dirname(jsOut), { recursive: true });
  const jsRes = await bundleApp(app, jsOut);
  const jsBytes = readFileSync(jsRes.outfile);
  const stubBytes = readFileSync(stubPath);
  const tBundle = performance.now();

  const shouldEmbedPlugins = (opts.embedPlugins ?? true) && resolvedPlugins.length > 0;
  const pluginsOverlay = shouldEmbedPlugins ? encodePluginsOverlay(resolvedPlugins) : undefined;

  const packed = target === 'windows'
    ? packPeBuffer(stubBytes, jsBytes, app, pluginsOverlay)
    : target === 'linux'
      ? packElfBuffer(stubBytes, jsBytes, app, pluginsOverlay)
      : packMachoBuffer(stubBytes, jsBytes, app, `kuaw.${app.name}`, pluginsOverlay);
  mkdirSync(dirname(out), { recursive: true });
  writeFileSync(out, packed);
  if (target === 'macos' || target === 'linux') chmodSync(out, 0o755);
  const cef = quiet ? undefined : findCef(resolvedPlugins, target, arch); // 发布包由 release.ts 自己摆，它会传 quiet
  if (cef) {
    const beside = join(dirname(out), 'cef');
    mkdirSync(beside, { recursive: true });
    copyFileSync(cef.helper, join(beside, cefHelperName(target)));
    chmodSync(join(beside, cefHelperName(target)), 0o755);
    log(`CEF 有几百 MB，不进单文件。子进程程序已放到 ${beside}，还要把 CEF 运行时${cef.dir ? `（${cef.dir} 里的全部文件）` : '（先用 fetch-cef 取）'}也拷进这个目录，和程序一起发；缺了它会退回系统 WebView。kuaw release 会自动带上`);
  }
  const packMs = Math.round(performance.now() - t0);
  const injectMs = Math.round(performance.now() - tBundle);

  const pluginNote = shouldEmbedPlugins
    ? `，内嵌 ${resolvedPlugins.length} 个原生动态插件（${resolvedPlugins.map(p => p.fileName).join(', ')}，共 ${pluginsOverlay!.length} 字节）`
    : '';
  log(`JS 包 ${jsRes.bytes} 字节（${Math.round(tBundle - t0)} ms）${loweredNote(jsRes.lowered)}${pluginNote}，纯 JS 注入${target === 'macos' ? '与重签' : ''} ${injectMs} ms，总计 ${packMs} ms`);

  let auditRes: ReturnType<typeof audit> | undefined;
  if (!opts.skipAudit) {
    auditRes = audit(out, jsBytes);
    let limitMb: number;
    if (opts.stub) {
      const declaredMb = mergedExts.length ? extBudgetMb(resolveExtensions(mergedExts, app.dir), target) : 0;
      const nativeLen = stubNativeBytes(target, stubBytes);
      const nativeSlice = stubBytes.subarray(0, nativeLen);
      const hasEmbeddedSqlite = nativeSlice.includes(SQLITE_HEADER_MAGIC);
      const nativeMb = nativeLen / (1024 * 1024);
      const bareBaseMb = target === 'windows' ? 1.15 : arch === 'arm64' ? 0.88 : 0.98;
      const stubDeltaMb = nativeMb > BARE_NATIVE_CEIL[target]
        ? Math.max(0, Math.min(extBudgetMb(['sqlite', 'keychain', 'webview', 'wasm', 'pty'].map(id => ({ id })), target), nativeMb - bareBaseMb))
        : 0;
      const pluginMb = (pluginsOverlay?.length ?? 0) / (1024 * 1024);
      const extraMb = Math.max(declaredMb, hasEmbeddedSqlite ? 0.95 : 0, stubDeltaMb) + (pluginMb > 0 ? pluginMb + 0.15 : 0);
      limitMb = +(resolvedPlugins.length ? Math.max(STANDARD_LIMIT_MB, LIMIT[target] + extraMb) : LIMIT[target] + extraMb).toFixed(2);
    } else if (opts.slim) {
      limitMb = LIMIT[target];
    } else {
      limitMb = STANDARD_LIMIT_MB;
    }
    const max = limitMb * 1024 * 1024;
    const bad = [
      auditRes.bad.length && `依赖了非系统库 ${auditRes.bad.join('、')}`,
      auditRes.leak && '混进了本机家目录路径',
      auditRes.bytes >= max && `体积超过 ${limitMb} MB`,
    ].filter(Boolean);
    log(`${out}\n${auditRes.bytes} 字节（${(auditRes.bytes / 1024 / 1024).toFixed(2)} MB，上限 ${limitMb} MB），封包耗时 ${(packMs / 1000).toFixed(2)} 秒`);
    if (bad.length) throw Error(bad.join('；'));
  }
  return {
    out,
    bytes: packed.length,
    jsBytes: jsBytes.length,
    pluginCount: resolvedPlugins.length,
    pluginBytes: pluginsOverlay?.length ?? 0,
    tier: opts.stub ? ('custom' as const) : tier,
    packMs,
    injectMs,
    stubPath,
    audit: auditRes,
  };
}
