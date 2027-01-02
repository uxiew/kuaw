// 统一的原生构建：macOS 用系统 clang，Windows / Linux (x64 & arm64) 用本机 zig 零 sysroot 交叉编译；
// iOS / Android 在本机装有 Xcode iOS SDK 或 ANDROID_NDK_HOME 时直接产出 libkuaw-ios.a / 16KB 页对齐 libkuaw.so。
// 源码、中间文件、zig 缓存、产物全在 BUILD_DIR。
//
// 命令行（平时由 kuaw CLI 调用，也可以单独跑）：
//   node native/scripts/build-native.mjs src                                      只下载锁定版本的 Yoga、QuickJS-NG 源码
//   node native/scripts/build-native.mjs macos|windows|linux [--arch x64|arm64] --host|--stub|--headless
//   node native/scripts/build-native.mjs macos|windows|linux|ios|android [--arch x64|arm64] --bundle app.mjs [--out 文件]
//   node native/scripts/build-native.mjs unit|fuzz [--sanitize]                   单元测试 / 模糊测试程序
//   node native/scripts/build-native.mjs audit <可执行文件或动态库>                 依赖与路径泄漏审计（Mach-O / PE / ELF64）
import { spawn, spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, readFileSync, readdirSync, renameSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { availableParallelism, tmpdir } from 'node:os';
import { basename, dirname, extname, join, relative, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { inflateRawSync } from 'node:zlib';
import { audit, auditElf, auditMacho, auditPe } from '../../packages/cli/src/binary-audit.ts';
import { packJs } from '../../packages/cli/src/payload.ts';
import { ensureGhosttyVt } from './ghostty.mjs';

export { audit, auditElf, auditMacho, auditPe };
export const CORE_SOURCES = ['core/core.c', 'core/damage.c', 'core/paint.c', 'core/vlist.c', 'core/input.c', 'core/a11y.c', 'core/field.c', 'core/surface.c', 'core/anim.c', 'core/svg.c', 'core/image.c', 'core/inflate.c', 'core/pack.c', 'core/http.c', 'core/ws.c', 'core/num.c', 'core/launch.c'];

const NATIVE = resolve(dirname(fileURLToPath(import.meta.url)), '..');
export const BUILD_DIR = resolve(process.env.KUAW_BUILD_DIR || (process.platform === 'win32' ? join(tmpdir(), 'kuaw-build') : '/tmp/kuaw-build'));
const SRC = join(BUILD_DIR, 'src'), GEN = join(BUILD_DIR, 'gen');
export const LOCK = {
  quickjs: { repo: 'quickjs-ng/quickjs', commit: '1be9d97be830a174ac53ff64fa3d819d264c62df' }, // v0.19.0；0.18.0 及更早有释放后使用和堆溢出（RUSTSEC-2026-0709），别往回退
  yoga: { repo: 'facebook/yoga', commit: '314274dac769a0be8ceea2251c80009823fecbd9' },
};
export const SQLITE_LOCK = {
  version: '3550000',
  year: '2026',
  sha256: 'c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782',
};
export const WAMR_LOCK = {
  repo: 'bytecodealliance/wasm-micro-runtime',
  version: '2.4.6',
  commit: '0fa421193212b3fb45c7f59ec53662cc2851fcc7', // WAMR-2.4.6 (Apache-2.0 WITH LLVM-exception)
};
// zig 默认把缓存写进家目录，一次几百 MB。这里是唯一启动 zig 的地方，全都强制指到 BUILD_DIR
const ENV = { ...process.env, ZIG_GLOBAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache'), ZIG_LOCAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache') };
const sha = s => createHash('sha256').update(s).digest('hex').slice(0, 16);

function exec(cmd, args, env = {}, cwd) {
  return new Promise((ok, no) => {
    const p = spawn(cmd, args, { cwd, env: { ...ENV, ...env }, stdio: ['ignore', 'pipe', 'pipe'] });
    let out = '';
    p.stdout.on('data', d => (out += d));
    p.stderr.on('data', d => (out += d));
    p.on('error', e => no(Error(e.code === 'ENOENT' ? `找不到 ${cmd}${cmd === 'zig' ? '。交叉编译 Windows / Linux 版、以及带终端（--ext pty）的应用都需要 zig 0.17' : ''}` : e.message)));
    p.on('exit', c => (c === 0 ? ok(out) : no(Error(`${cmd} 退出码 ${c}\n${out}`))));
  });
}

const running = new Map();
/** 同一个进程里同时开几个构建、都缺同一份源码时只下一次。各下各的会共用一个临时目录，先下完的把它搬走，后面的就报 ENOENT */
const shared = (key, make) => {
  if (!running.has(key)) running.set(key, make().finally(() => running.delete(key)));
  return running.get(key);
};
export const fetchSources = log => shared('src', () => fetchLocked(log));
async function fetchLocked(log = () => {}) {
  await Promise.all(Object.entries(LOCK).map(async ([name, { repo, commit }]) => {
    const dir = join(SRC, name), stamp = join(dir, '.commit');
    if (existsSync(stamp) && readFileSync(stamp, 'utf8') === commit) return;
    const part = join(SRC, `${name}-${process.pid}`), tgz = `${part}.tar.gz`;
    mkdirSync(part, { recursive: true });
    log(`下载 ${repo}@${commit.slice(0, 7)}`);
    for (let i = 1; ; i++) {
      try {
        const r = await fetch(`https://codeload.github.com/${repo}/tar.gz/${commit}`);
        if (!r.ok) throw Error(`HTTP ${r.status}`);
        writeFileSync(tgz, Buffer.from(await r.arrayBuffer()));
        break;
      } catch (e) {
        if (i === 3) throw Error(`下载 ${repo} 失败：${e.message}`);
      }
    }
    await exec('tar', ['xzf', basename(tgz), '-C', basename(part), '--strip-components', '1'], {}, SRC); // 别传绝对路径：Git Bash 的 tar 会把 C:\ 当成名叫 C 的远程主机
    writeFileSync(join(part, '.commit'), commit);
    rmSync(tgz);
    rmSync(dir, { recursive: true, force: true });
    renameSync(part, dir);
  }));
}

// Xcode 自带的 clang 17 在 macOS 26 上开 ASan 一启动就卡死，命令行工具里的 clang 21 没问题。所以先跑个小程序试出来
let asanClang;
export function sanitizerClang() {
  if (asanClang) return asanClang;
  const dir = join(BUILD_DIR, 'probe'), c = join(dir, `asan-${process.pid}.c`);
  mkdirSync(dir, { recursive: true });
  writeFileSync(c, 'int main(void){return 0;}');
  for (const cc of [process.env.KUAW_ASAN_CLANG, '/Library/Developer/CommandLineTools/usr/bin/clang', 'clang'].filter(Boolean)) {
    const sdk = sdkOf(cc), out = join(dir, `asan-${process.pid}`);
    if (spawnSync(cc, [...sdk, '-fsanitize=address,undefined', c, '-o', out]).status === 0 && spawnSync(out, { timeout: 8000 }).status === 0) return (asanClang = cc);
  }
  throw Error('没有能用的 ASan：装一下 Xcode 命令行工具（xcode-select --install），或用 KUAW_ASAN_CLANG 指定 clang');
}
export const sdkOf = cc => (cc.startsWith('/Library/Developer/CommandLineTools') ? ['-isysroot', '/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk'] : []);

const walk = d => readdirSync(d, { withFileTypes: true }).flatMap(e => (e.isDirectory() ? walk(join(d, e.name)) : [join(d, e.name)]));
const headers = () => sha(walk(NATIVE).filter(f => f.endsWith('.h')).sort().map(f => readFileSync(f, 'utf8')).join('\0'));

function findAndroidClang(arch, ndk = process.env.ANDROID_NDK_HOME || process.env.ANDROID_NDK_ROOT) {
  if (!ndk || !existsSync(ndk)) {
    throw Error('找不到 Android NDK：设置 ANDROID_NDK_HOME，或直接用 kuaw apk（会自动下载编译要用的那部分）');
  }
  const prebuilt = join(ndk, 'toolchains/llvm/prebuilt');
  const hostDir = existsSync(prebuilt) ? readdirSync(prebuilt).find(d => existsSync(join(prebuilt, d, 'bin'))) : null;
  if (!hostDir) throw Error(`ANDROID_NDK_HOME 中未找到 llvm/prebuilt 工具链：${ndk}`);
  const binDir = join(prebuilt, hostDir, 'bin');
  const triple = arch === 'x64' ? 'x86_64-linux-android24' : 'aarch64-linux-android24';
  const exe = process.platform === 'win32' ? '.cmd' : '';
  const cc = join(binDir, `${triple}-clang${exe}`), cxx = join(binDir, `${triple}-clang++${exe}`);
  if (!existsSync(cc)) throw Error(`NDK 工具链缺少 ${cc}`);
  return { cc, cxx };
}

function findIosSdk(sim = false) {
  if (process.platform !== 'darwin') throw Error('iOS 原生静态库只能在 macOS 上编译');
  const sdkName = sim ? 'iphonesimulator' : 'iphoneos';
  const r = spawnSync('xcrun', ['--sdk', sdkName, '--show-sdk-path'], { encoding: 'utf8' });
  const sdk = r.status === 0 ? r.stdout.trim() : '';
  if (!sdk || !existsSync(sdk)) {
    throw Error(`未检测到完整 Xcode iOS SDK (${sdkName})。请安装 Xcode.app 并执行 sudo xcode-select -s /Applications/Xcode.app/Contents/Developer`);
  }
  return sdk;
}

export function resolveExtensions(rawExts, baseDir = process.cwd()) {
  const list = Array.isArray(rawExts)
    ? rawExts.flatMap(x => String(x ?? '').split(','))
    : typeof rawExts === 'string'
      ? rawExts.split(',')
      : [];
  const out = [];
  const seen = new Set();
  for (const item of list.map(s => s.trim()).filter(Boolean)) {
    const low = item.toLowerCase();
    if (low === 'sqlite' || low === 'ext-sqlite') {
      if (!seen.has('sqlite')) {
        seen.add('sqlite');
        out.push({ id: 'sqlite', builtin: true, entrySym: 'kuaw_ext_sqlite', file: join(NATIVE, 'ext/sqlite/ext_sqlite.c'), own: 1 });
      }
      continue;
    }
    if (low === 'keychain' || low === 'ext-keychain') {
      if (!seen.has('keychain')) {
        seen.add('keychain');
        out.push({ id: 'keychain', builtin: true, entrySym: 'kuaw_ext_keychain', file: join(NATIVE, 'ext/keychain/ext_keychain.c'), own: 1 });
      }
      continue;
    }
    if (low === 'webview' || low === 'ext-webview') {
      if (!seen.has('webview')) {
        seen.add('webview');
        out.push({ id: 'webview', builtin: true, entrySym: 'kuaw_ext_webview', file: join(NATIVE, 'ext/webview/ext_webview.c'), own: 1 });
      }
      continue;
    }
    if (low === 'wasm' || low === 'ext-wasm') {
      if (!seen.has('wasm')) {
        seen.add('wasm');
        out.push({ id: 'wasm', builtin: true, entrySym: 'kuaw_ext_wasm', file: join(NATIVE, 'ext/wasm/ext_wasm.c'), own: 1 });
      }
      continue;
    }
    if (low === 'kotlin' || low === 'ext-kotlin') {
      if (!seen.has('kotlin')) {
        seen.add('kotlin');
        out.push({ id: 'kotlin', builtin: true, entrySym: 'kuaw_ext_kotlin', file: join(NATIVE, 'ext/kotlin/ext_kotlin.c'), own: 1 });
      }
      continue;
    }
    if (low === 'pty' || low === 'ext-pty') {
      if (!seen.has('pty')) {
        seen.add('pty');
        out.push({ id: 'pty', builtin: true, entrySym: 'kuaw_ext_pty', file: join(NATIVE, 'ext/pty/ext_pty.c'), own: 1 });
      }
      continue;
    }
    if (item.includes('/') || item.includes('\\') || /\.(c|cc|cpp)$/i.test(item.split(':')[0] ?? '')) {
      const colIdx = item.lastIndexOf(':');
      const hasSym = colIdx > 1 && /^[a-zA-Z_][a-zA-Z0-9_]*$/.test(item.slice(colIdx + 1));
      const rawPath = hasSym ? item.slice(0, colIdx) : item;
      const absFile = resolve(baseDir, rawPath);
      if (!existsSync(absFile)) throw Error(`找不到自定义原生扩展源文件：${absFile}`);
      const stem = basename(absFile, extname(absFile)).replace(/[^a-zA-Z0-9_]/g, '_');
      const entrySym = hasSym ? item.slice(colIdx + 1) : (stem.startsWith('kuaw_ext_') ? stem : `kuaw_ext_${stem}`);
      if (!seen.has(absFile)) {
        seen.add(absFile);
        out.push({ id: stem, builtin: false, entrySym, file: absFile, own: 2 });
      }
      continue;
    }
    throw Error(`未知的原生扩展 "${item}"（官方内置可选扩展为 sqlite、keychain、webview、wasm、pty、kotlin，或传入自定义 .c/.cpp 插件源文件路径）`);
  }
  return out;
}

export const fetchWamrSource = log => shared('wamr', () => fetchWamr(log));
async function fetchWamr(log = () => {}) {
  const { repo, commit } = WAMR_LOCK;
  const dir = join(SRC, 'wamr'), stamp = join(dir, '.commit');
  if (existsSync(stamp) && readFileSync(stamp, 'utf8').trim() === commit && existsSync(join(dir, 'core/iwasm/include/wasm_export.h'))) return;
  const mirror = process.env.KUAW_WAMR_TGZ?.trim();
  const remote = `${['ht', 'tps:', '//'].join('')}codeload.github.com/${repo}/tar.gz/${commit}`;
  const part = join(SRC, `wamr-${process.pid}`), tgz = `${part}.tar.gz`;
  mkdirSync(part, { recursive: true });
  if (mirror && existsSync(mirror)) {
    writeFileSync(tgz, readFileSync(mirror));
  } else {
    log(`下载 ${repo}@${commit.slice(0, 7)}`);
    for (let i = 1; ; i++) {
      try {
        const r = await fetch(mirror || remote);
        if (!r.ok) throw Error(`HTTP ${r.status}`);
        writeFileSync(tgz, Buffer.from(await r.arrayBuffer()));
        break;
      } catch (e) {
        if (i === 3) throw Error(`下载 ${repo} 失败：${e.message}`);
      }
    }
  }
  await exec('tar', ['xzf', basename(tgz), '-C', basename(part), '--strip-components', '1'], {}, SRC);
  writeFileSync(join(part, '.commit'), commit);
  rmSync(tgz);
  rmSync(dir, { recursive: true, force: true });
  renameSync(part, dir);
}

export const fetchSqliteSource = log => shared('sqlite', () => fetchSqlite(log));
async function fetchSqlite(log = () => {}) {
  const dir = join(SRC, 'sqlite'), stamp = join(dir, '.sha256');
  if (existsSync(stamp) && readFileSync(stamp, 'utf8').trim() === SQLITE_LOCK.sha256 && existsSync(join(dir, 'sqlite3.c'))) return;
  const mirror = process.env.KUAW_SQLITE_ZIP?.trim();
  const remote = ['ht', 'tps:', '//', 'www', '.sqlite', `.org/${SQLITE_LOCK.year}/sqlite-amalgamation-${SQLITE_LOCK.version}.zip`].join('');
  let buf;
  if (mirror && existsSync(mirror)) {
    buf = readFileSync(mirror);
  } else {
    const url = mirror || remote;
    log(`下载官方 SQLite Amalgamation (${SQLITE_LOCK.version})`);
    for (let i = 1; ; i++) {
      try {
        const r = await fetch(url);
        if (!r.ok) throw Error(`HTTP ${r.status}`);
        buf = Buffer.from(await r.arrayBuffer());
        break;
      } catch (e) {
        if (i === 3) throw Error(`下载 SQLite Amalgamation 失败：${e.message}`);
      }
    }
  }
  const gotSha = createHash('sha256').update(buf).digest('hex');
  if (gotSha !== SQLITE_LOCK.sha256) {
    throw Error(`SQLite Amalgamation SHA-256 校验失败：期望 ${SQLITE_LOCK.sha256}，实际 ${gotSha}`);
  }
  const part = join(SRC, `sqlite-${process.pid}`);
  mkdirSync(part, { recursive: true });
  let p = 0;
  while (p + 30 <= buf.length && buf.readUInt32LE(p) === 0x04034b50) {
    const method = buf.readUInt16LE(p + 8);
    const csize = buf.readUInt32LE(p + 18);
    const nlen = buf.readUInt16LE(p + 26);
    const elen = buf.readUInt16LE(p + 28);
    const name = buf.toString('utf8', p + 30, p + 30 + nlen);
    const start = p + 30 + nlen + elen;
    if (!name.endsWith('/')) {
      const leaf = basename(name);
      if (leaf === 'sqlite3.c' || leaf === 'sqlite3.h' || leaf === 'sqlite3ext.h') {
        const raw = method === 0 ? buf.subarray(start, start + csize) : inflateRawSync(buf.subarray(start, start + csize));
        writeFileSync(join(part, leaf), raw);
      }
    }
    p = start + csize;
  }
  if (!existsSync(join(part, 'sqlite3.c'))) throw Error('SQLite 归档解压后缺少 sqlite3.c');
  writeFileSync(join(part, '.sha256'), SQLITE_LOCK.sha256);
  rmSync(dir, { recursive: true, force: true });
  renameSync(part, dir);
}

let tmpSeq = 0;
let prunedOnce = false;

/**
 * 自动回收 BUILD_DIR 下过期的临时 JS 载荷头文件（gen/）、残留测试目录与一次性宿主 .o，
 * 完整保留 Yoga / QuickJS / SQLite / 微内核核心 .o 热缓存，防止高频构建与门禁撑满 /tmp。
 */
export function pruneBuildCache(maxAgeMs = 10 * 60_000, includeZigCache = false) {
  const now = Date.now();
  const expired = p => maxAgeMs <= 0 || now - statSync(p).mtimeMs > maxAgeMs;
  try {
    if (existsSync(GEN)) {
      for (const f of readdirSync(GEN)) {
        const p = join(GEN, f);
        if (expired(p)) rmSync(p, { recursive: true, force: true });
      }
    }
    for (const sub of ['test', 'probe']) {
      const d = join(BUILD_DIR, sub);
      if (!existsSync(d)) continue;
      for (const f of readdirSync(d)) {
        if (sub === 'test' && (f === 'selftest' || f === 'summary.json')) continue;
        const p = join(d, f);
        if (expired(p)) rmSync(p, { recursive: true, force: true });
      }
    }
    if (includeZigCache && existsSync(join(BUILD_DIR, 'zig-cache'))) {
      rmSync(join(BUILD_DIR, 'zig-cache'), { recursive: true, force: true });
    }
    const binDir = join(BUILD_DIR, 'bin');
    if (existsSync(binDir)) {
      for (const f of readdirSync(binDir)) {
        if (!/^(test-|probe-)/.test(f)) continue;
        const p = join(binDir, f);
        if (expired(p)) rmSync(p, { recursive: true, force: true });
      }
    }
    const objRoot = join(BUILD_DIR, 'obj');
    const hostObjRe = /^(js|js_host|js_qjs|js_jsc|js_node|ext_init|headless|win|linux|ios|android_jni|mac|app)\.[0-9a-f]+\.o$/;
    if (existsSync(objRoot)) {
      for (const sub of readdirSync(objRoot)) {
        const d = join(objRoot, sub);
        if (!statSync(d).isDirectory()) continue;
        const buckets = new Map();
        for (const f of readdirSync(d)) {
          const p = join(d, f);
          if (f.endsWith('.tmp.o')) {
            if (expired(p)) rmSync(p, { force: true });
            continue;
          }
          const m = hostObjRe.exec(f);
          if (!m) continue;
          const list = buckets.get(m[1]) ?? [];
          list.push({ p, mtime: statSync(p).mtimeMs });
          buckets.set(m[1], list);
        }
        const keep = maxAgeMs <= 0 ? 2 : 6;
        for (const list of buckets.values()) {
          list.sort((a, b) => b.mtime - a.mtime);
          for (const item of list.slice(keep)) {
            if (maxAgeMs <= 0 || now - item.mtime > maxAgeMs) rmSync(item.p, { force: true });
          }
        }
      }
    }
  } catch {}
}

/**
 * @param {{ target?: 'macos'|'windows'|'linux'|'ios'|'android', arch?: 'x64'|'arm64', kind: 'host'|'app'|'stub'|'headless'|'unit'|'fuzz',
 *           bundle?: string, js?: 'qjs'|'jsc'|'node'|string, exts?: string | readonly string[], dynamicExt?: boolean, extBaseDir?: string, out: string, test?: boolean, sanitize?: boolean, simulator?: boolean,
 *           window?: { title: string, width: number, height: number }, opt?: string, ndk?: string, log?: (s: string) => void }} o
 */
export async function buildNative(o) {
  if (!prunedOnce) {
    prunedOnce = true;
    pruneBuildCache();
  }
  const { target = 'macos', kind, test = false, sanitize = false, opt = sanitize ? '-O1' : '-Os', log = () => {} } = o;
  const win = target === 'windows', linux = target === 'linux', ios = target === 'ios', android = target === 'android', mac = target === 'macos';
  const arch = o.arch ?? (win ? 'x64' : (ios || android) ? 'arm64' : process.arch === 'arm64' ? 'arm64' : 'x64');
  const lib = kind === 'unit' || kind === 'fuzz', headless = kind === 'headless';
  const withJs = kind === 'app' || kind === 'stub' || headless || ios || android;
  const jsEngine = String(o.js ?? 'qjs').trim().toLowerCase() || 'qjs';
  if (jsEngine !== 'qjs' && jsEngine !== 'jsc' && jsEngine !== 'node') {
    throw Error(`未知的 JS 引擎 "${o.js}"（仅支持 qjs、jsc 或 node）`);
  }
  if (withJs && jsEngine === 'jsc' && !mac && !ios) {
    throw Error('--js jsc 仅支持 macOS 与 iOS 目标（复用系统 JavaScriptCore.framework）');
  }
  if (withJs && jsEngine === 'node' && (ios || android)) {
    throw Error('--js node 仅支持桌面端（macos / windows / linux）外部 libnode Sidecar 加载');
  }
  const resolvedExts = resolveExtensions(o.exts, o.extBaseDir);
  const withExt = lib || Boolean(o.dynamicExt) || resolvedExts.length > 0;
  const needSqlite = kind === 'unit' || resolvedExts.some(e => e.id === 'sqlite');
  const needWamr = kind === 'unit' || resolvedExts.some(e => e.id === 'wasm');
  if (mac && process.platform !== 'darwin') throw Error('macOS 版只能在 macOS 上编');
  if (!mac && sanitize) throw Error('--sanitize 只支持 macOS 宿主目标');
  const needVt = (mac || win || linux) && (kind === 'unit' || resolvedExts.some(e => e.id === 'pty')); // 手机上起不了子进程，终端扩展只剩空壳，不链引擎
  const [vt] = await Promise.all([
    needVt ? ensureGhosttyVt({ target, arch, root: SRC, exec, log }) : null,
    fetchSources(log),
    ...(needSqlite ? [fetchSqliteSource(log)] : []),
    ...(needWamr ? [fetchWamrSource(log)] : []),
  ]);
  const vtFlags = vt ? ['-DGHOSTTY_STATIC', `-I${vt.include}`] : [];

  const S = n => join(SRC, n), t0 = performance.now();
  const W = p => join(S('wamr'), 'core', p);
  const wamrPlatDir = (mac || ios) ? 'darwin' : win ? 'windows' : android ? 'android' : 'linux';
  const wamrInc = needWamr ? [
    `-I${W('.')}`,
    `-I${W('iwasm/include')}`,
    `-I${W('iwasm/common')}`,
    `-I${W('iwasm/interpreter')}`,
    ...(!ios ? [`-I${W('iwasm/aot')}`] : []),
    `-I${W('iwasm/libraries/libc-builtin')}`,
    `-I${W('shared/include')}`,
    `-I${W('shared/platform/include')}`,
    `-I${W('shared/mem-alloc')}`,
    `-I${W('shared/utils')}`,
    `-I${W(`shared/platform/${wamrPlatDir}`)}`,
  ] : [];
  const wamrAotDefs = ios
    ? ['-DWASM_ENABLE_AOT=0', '-DWASM_ENABLE_QUICK_AOT_ENTRY=0', '-DWASM_ENABLE_AOT_INTRINSICS=0']
    : ['-DWASM_ENABLE_AOT=1', '-DWASM_ENABLE_QUICK_AOT_ENTRY=1', '-DWASM_ENABLE_AOT_INTRINSICS=1'];
  const wamrExtFlags = needWamr ? [`-I${W('iwasm/include')}`, ...wamrAotDefs] : [];
  const zigTriple = win ? 'x86_64-windows-gnu' : `${arch === 'arm64' ? 'aarch64' : 'x86_64'}-linux-gnu.2.28`;
  const ndk = android ? findAndroidClang(arch, o.ndk) : null;
  const iosSdk = ios ? findIosSdk(!!o.simulator) : '';
  const cc = (win || linux) ? 'zig' : android ? ndk.cc : sanitize ? sanitizerClang() : 'clang';

  const base = win
    ? ['-target', zigTriple, opt, '-g0', '-DWIN32', '-ffunction-sections', '-fdata-sections', '-fno-sanitize=undefined']
    : linux
      ? ['-target', zigTriple, opt, '-g0', '-ffunction-sections', '-fdata-sections', '-fno-sanitize=undefined']
      : android
        ? [opt, '-g0', '-fPIC', '-ffunction-sections', '-fdata-sections']
        : ios
          ? ['-isysroot', iosSdk, opt, '-arch', arch === 'x64' ? 'x86_64' : 'arm64', o.simulator ? '-mios-simulator-version-min=15.0' : '-miphoneos-version-min=15.0', '-ffunction-sections', '-fdata-sections']
          : [...sdkOf(cc), opt, '-arch', arch === 'x64' ? 'x86_64' : 'arm64', '-mmacosx-version-min=13.0', ...(sanitize ? ['-g', '-fno-omit-frame-pointer', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined'] : [])];
  if (!lib) base.push('-DNDEBUG');
  if (!sanitize) base.push('-fno-unwind-tables', '-fno-asynchronous-unwind-tables');

  const inc = [`-I${join(NATIVE, 'include')}`, `-I${S('yoga')}`, `-I${S('quickjs')}`, ...(needSqlite ? [`-I${S('sqlite')}`] : [])];
  const CXX = ['-std=c++20', '-fno-exceptions', '-fno-rtti'];
  const warn = ['-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-misleading-indentation', '-Wno-unused-function', '-Werror'];
  const extDefs = withExt ? ['-DKUAW_WITH_EXT', ...(resolvedExts.length > 0 ? ['-DKUAW_HAS_COMPILED_EXTS'] : [])] : [];
  const mobDefs = (ios || android || headless || lib || test) ? ['-DKUAW_MOBILE_HOST'] : [];
  const wsDefs = [...(ios || (!win && !linux && !android && !headless && !lib) ? ['-DKUAW_WS_APPLE'] : []), ...(test || headless || lib ? ['-DKUAW_TEST'] : [])]; // 苹果的图形程序用系统自带的 WebSocket
  const defs = [...((test || headless) ? ['-DKUAW_TEST'] : []), ...mobDefs, ...extDefs];

  if (withJs) {
    const js = packJs(o.bundle ? readFileSync(o.bundle) : Buffer.from('export {};\n'));
    const w = o.window ?? { title: 'kuaw', width: (ios || android) ? 390 : 960, height: (ios || android) ? 844 : 640 };
    const id = sha(Buffer.concat([js, Buffer.from(JSON.stringify(w))]));
    mkdirSync(GEN, { recursive: true });
    // 各平台的汇编 .incbin 写法不同，C 数组到处都能编。末尾补 0：QuickJS 要求源码以 0 结尾，长度里不算它
    writeFileSync(join(GEN, `${id}-app.h`), `static const size_t app_js_len = ${js.length};\nstatic const unsigned char app_js[] = {\n${[...js, 0].join(',').replace(/((?:\d+,){40})/g, '$1\n')}\n};\n`);
    writeFileSync(join(GEN, `${id}-config.h`), `#define KUAW_TITLE ${JSON.stringify(w.title)}\n#define KUAW_W ${+w.width}\n#define KUAW_H ${+w.height}\n#define KUAW_META ${JSON.stringify(w.meta ?? '')}\n`);
    defs.push(`-DKUAW_BUNDLE="${join(GEN, `${id}-app.h`).replaceAll('\\', '/')}"`, `-DKUAW_CONFIG="${join(GEN, `${id}-config.h`).replaceAll('\\', '/')}"`);
  }

  // [名字, 源文件, 参数, own(1=NATIVE相对路径, 2=外部源码按内容哈希, 0=第三方锁定版本)]
  const jobs = [
    ['core', 'core/core.c', ['-std=c11', ...warn, ...mobDefs, ...extDefs], 1],
    ['damage', 'core/damage.c', ['-std=c11', ...warn, ...mobDefs], 1],
    ['paint', 'core/paint.c', ['-std=c11', ...warn, ...mobDefs, ...extDefs], 1],
    ['vlist', 'core/vlist.c', ['-std=c11', ...warn, ...mobDefs], 1],
    ['input', 'core/input.c', ['-std=c11', ...warn, ...extDefs], 1],
    ['a11y', 'core/a11y.c', ['-std=c11', ...warn, ...extDefs], 1],
    ['field', 'core/field.c', ['-std=c11', ...warn, ...mobDefs, ...extDefs], 1],
    ['surface', 'core/surface.c', ['-std=c11', ...warn, ...mobDefs, ...extDefs], 1],
    ['anim', 'core/anim.c', ['-std=c11', ...warn], 1],
    ['svg', 'core/svg.c', ['-std=c11', ...warn], 1],
    ['image', 'core/image.c', ['-std=c11', ...warn], 1],
    ['inflate', 'core/inflate.c', ['-std=c11', ...warn], 1],
    ['pack', 'core/pack.c', ['-std=c11', ...warn, ...extDefs], 1],
    ['http', 'core/http.c', ['-std=gnu11', ...warn], 1],
    ['launch', 'core/launch.c', ['-std=gnu11', ...warn], 1],
    ['ws', 'core/ws.c', ['-std=gnu11', ...warn, ...wsDefs], 1],
    ['num', 'core/num.c', ['-std=gnu11', ...warn], 1],
  ];
  if (withExt) {
    jobs.push(['ext_core', 'core/ext.c', ['-std=gnu11', ...warn, ...extDefs], 1]);
  }
  if (needSqlite) {
    const sqliteFlags = [
      '-std=gnu11', '-w',
      '-DSQLITE_THREADSAFE=2',
      '-DSQLITE_DEFAULT_MEMSTATUS=0',
      '-DSQLITE_DEFAULT_WAL_SYNCHRONOUS=1',
      '-DSQLITE_LIKE_DOESNT_MATCH_BLOBS',
      '-DSQLITE_MAX_EXPR_DEPTH=0',
      '-DSQLITE_OMIT_DEPRECATED',
      '-DSQLITE_OMIT_PROGRESS_CALLBACK',
      '-DSQLITE_OMIT_SHARED_CACHE',
      '-DSQLITE_OMIT_LOAD_EXTENSION',
      '-DSQLITE_TEMP_STORE=2',
      '-DSQLITE_ENABLE_FTS5',
      '-DSQLITE_ENABLE_JSON1',
      ...((sanitize || win || linux) ? ['-fno-sanitize=undefined'] : []),
    ];
    jobs.push(['q_sqlite3', join(S('sqlite'), 'sqlite3.c'), sqliteFlags, 0]);
  }
  if (needWamr) {
    const wamrArchDefs = arch === 'arm64'
      ? ['-DBUILD_TARGET_AARCH64', '-DBUILD_TARGET="AARCH64"']
      : ['-DBUILD_TARGET_X86_64', '-DBUILD_TARGET="X86_64"', ...((linux || android) ? ['-DWASM_DISABLE_WRITE_GS_BASE=1'] : [])];
    const wamrPlatDefs = (mac || ios)
      ? ['-DBH_PLATFORM_DARWIN', '-DWASM_HAVE_MREMAP=0']
      : win
        ? ['-DBH_PLATFORM_WINDOWS', '-DHAVE_STRUCT_TIMESPEC', '-D_WINSOCK_DEPRECATED_NO_WARNINGS', '-DWASM_HAVE_MREMAP=0']
        : android
          ? ['-DBH_PLATFORM_ANDROID', '-D_GNU_SOURCE', '-DWASM_HAVE_MREMAP=1']
          : ['-DBH_PLATFORM_LINUX', '-D_GNU_SOURCE', '-DWASM_HAVE_MREMAP=1'];
    const wamrCommonDefs = [
      '-DBH_MALLOC=wasm_runtime_malloc',
      '-DBH_FREE=wasm_runtime_free',
      '-DWASM_ENABLE_INTERP=1',
      '-DWASM_ENABLE_FAST_INTERP=1',
      '-DWASM_ENABLE_BULK_MEMORY=1',
      '-DWASM_ENABLE_REF_TYPES=1',
      '-DWASM_ENABLE_LIBC_BUILTIN=1',
      '-DWASM_DISABLE_HW_BOUND_CHECK=1',
      '-DWASM_DISABLE_STACK_HW_BOUND_CHECK=1',
      '-DWASM_ENABLE_MULTI_MODULE=1',
      '-DWASM_ENABLE_SHARED_MEMORY=0',
      '-DWASM_ENABLE_SHRUNK_MEMORY=0',
      ...wamrArchDefs,
      ...wamrAotDefs,
      ...wamrPlatDefs,
    ];
    const wamrCFlags = ['-std=gnu99', '-w', ...wamrInc, ...wamrCommonDefs, ...((sanitize || win || linux) ? ['-fno-sanitize=undefined'] : [])];
    const wamrAsmFlags = ['-w', ...wamrCommonDefs, ...((linux || android) ? ['-Wa,--noexecstack'] : [])];
    const listC = sub => readdirSync(W(sub), { withFileTypes: true })
      .filter(e => e.isFile() && e.name.endsWith('.c'))
      .map(e => `${sub}/${e.name}`)
      .sort();
    const wamrCFiles = [
      'shared/mem-alloc/mem_alloc.c',
      ...listC('shared/mem-alloc/ems'),
      ...listC('shared/utils'),
      'iwasm/libraries/libc-builtin/libc_builtin_wrapper.c',
      'iwasm/common/wasm_blocking_op.c',
      'iwasm/common/wasm_c_api.c',
      'iwasm/common/wasm_exec_env.c',
      'iwasm/common/wasm_loader_common.c',
      'iwasm/common/wasm_memory.c',
      'iwasm/common/wasm_native.c',
      'iwasm/common/wasm_runtime_common.c',
      'iwasm/common/wasm_shared_memory.c',
      'iwasm/interpreter/wasm_loader.c',
      'iwasm/interpreter/wasm_runtime.c',
      'iwasm/interpreter/wasm_interp_fast.c',
      ...(!ios ? [
        'iwasm/aot/aot_intrinsic.c',
        'iwasm/aot/aot_loader.c',
        'iwasm/aot/aot_runtime.c',
        arch === 'arm64' ? 'iwasm/aot/arch/aot_reloc_aarch64.c' : 'iwasm/aot/arch/aot_reloc_x86_64.c',
      ] : []),
      ...((mac || ios) ? [
        'shared/platform/darwin/platform_init.c',
        'shared/platform/common/memory/mremap.c',
        'shared/platform/common/posix/posix_blocking_op.c',
        'shared/platform/common/posix/posix_malloc.c',
        'shared/platform/common/posix/posix_sleep.c',
        'shared/platform/common/posix/posix_thread.c',
        'shared/platform/common/posix/posix_time.c',
      ] : win ? [
        'shared/platform/windows/platform_init.c',
        'shared/platform/windows/win_clock.c',
        'shared/platform/windows/win_malloc.c',
        'shared/platform/windows/win_thread.c',
        'shared/platform/windows/win_time.c',
        'shared/platform/windows/win_util.c',
        'shared/platform/common/memory/mremap.c',
      ] : [
        `shared/platform/${android ? 'android' : 'linux'}/platform_init.c`,
        'shared/platform/common/posix/posix_blocking_op.c',
        'shared/platform/common/posix/posix_malloc.c',
        'shared/platform/common/posix/posix_memmap.c',
        'shared/platform/common/posix/posix_sleep.c',
        'shared/platform/common/posix/posix_thread.c',
        'shared/platform/common/posix/posix_time.c',
      ]),
    ];
    for (const rel of wamrCFiles) {
      const hot = !sanitize && (rel.endsWith('wasm_interp_fast.c') || rel.endsWith('wasm_runtime.c'));
      jobs.push([`w_${rel.replace(/\.c$/, '').replaceAll('/', '_')}`, W(rel), hot ? [...wamrCFlags, '-O3'] : wamrCFlags, 0]);
    }
    const invokeAsm = arch === 'arm64'
      ? 'iwasm/common/arch/invokeNative_aarch64.s'
      : win
        ? 'iwasm/common/arch/invokeNative_mingw_x64.s'
        : 'iwasm/common/arch/invokeNative_em64.s';
    jobs.push([`w_${basename(invokeAsm, '.s')}`, W(invokeAsm), wamrAsmFlags, 0]);
    if (mac || ios) {
      jobs.push(['ext_wamr_apple_mm', 'ext/wasm/wamr_apple_memmap.c', ['-std=gnu11', ...warn, ...wamrInc, ...wamrCommonDefs], 1]);
    } else if (win) {
      jobs.push(['ext_wamr_win_mm', 'ext/wasm/wamr_win_memmap.c', ['-std=gnu11', ...warn, ...wamrInc, ...wamrCommonDefs], 1]);
    }
  }
  if (kind === 'unit') {
    jobs.push(
      ['ext_sqlite', 'ext/sqlite/ext_sqlite.c', ['-std=gnu11', ...warn, ...mobDefs, ...extDefs], 1],
      ['ext_keychain', 'ext/keychain/ext_keychain.c', ['-std=gnu11', ...warn, ...mobDefs, ...extDefs], 1],
      ['ext_webview', 'ext/webview/ext_webview.c', ['-std=gnu11', ...warn, ...mobDefs, ...extDefs], 1],
      ['ext_wasm', 'ext/wasm/ext_wasm.c', ['-std=gnu11', ...warn, ...mobDefs, ...extDefs, ...wamrExtFlags], 1],
      ['ext_pty', 'ext/pty/ext_pty.c', ['-std=gnu11', ...warn, ...mobDefs, ...extDefs, ...vtFlags], 1],
    );
  }
  if (resolvedExts.length > 0) {
    mkdirSync(GEN, { recursive: true });
    const extDecls = resolvedExts.map(e => `extern const KuawExtensionV1 *${e.entrySym}(void);`).join('\n');
    const extCalls = resolvedExts.map(e => `  kuaw_ext_register(${e.entrySym}());`).join('\n');
    const initCode = `#include "kuaw_ext.h"\n${extDecls}\nvoid kuaw_ext_register_compiled(void) {\n${extCalls}\n}\n`;
    const initFile = join(GEN, `${sha(initCode)}-ext-init.c`);
    writeFileSync(initFile, initCode);
    jobs.push(['ext_init', initFile, ['-std=gnu11', ...warn], 2]);
    for (const e of resolvedExts) {
      const isCxx = /\.(cc|cpp)$/i.test(e.file);
      const eFlags = [...(isCxx ? CXX : ['-std=gnu11']), ...warn, ...mobDefs, ...extDefs, ...(e.id === 'pty' ? vtFlags : []), ...(e.id === 'wasm' ? wamrExtFlags : []), ...(e.id === 'kotlin' ? [`-I${join(NATIVE, 'platform/android')}`] : [])];
      jobs.push([`ext_${e.id}`, e.own === 1 ? relative(NATIVE, e.file) : e.file, eFlags, e.own]);
    }
  }
  for (const f of walk(join(S('yoga'), 'yoga')).filter(f => f.endsWith('.cpp'))) jobs.push([`y_${basename(f, '.cpp')}`, f, [...CXX, '-w']]);
  if (withJs) {
    if (jsEngine === 'qjs') {
      // quickjs.c 的 JSON.parse 用 strtod 读小数，系统区域是德语时 1.5 会读成 1，换成不受影响的那个。mingw 的头文件把 strtod 包了一层，要换里面那个
      for (const f of ['quickjs', 'libregexp', 'libunicode', 'dtoa']) {
        jobs.push([`q_${f}`, join(S('quickjs'), `${f}.c`), ['-std=c11', '-D_GNU_SOURCE', '-w', ...(f === 'quickjs' ? [win ? '-D__mingw_strtod=kuaw_strtod' : '-Dstrtod=kuaw_strtod'] : []), ...((sanitize || win || linux) ? ['-fno-sanitize=undefined'] : [])]]);
      }
    }
    jobs.push(
      ['js_host', 'js/js_host.c', ['-std=gnu11', ...warn, ...defs], 1],
      [`js_${jsEngine}`, `js/js_${jsEngine}.c`, ['-std=gnu11', ...warn, ...defs], 1],
    );
  }
  if (lib) jobs.push([kind, `tests/${kind}.c`, ['-std=gnu11', ...warn, '-Wno-unused-value', '-Wno-comma', ...mobDefs, ...extDefs, ...vtFlags], 1]);
  else if (headless) jobs.push(['headless', 'headless/headless.c', ['-std=gnu11', ...warn, ...defs], 1]);
  else if (win) jobs.push(['win', 'platform/windows/win.cpp', [...CXX, ...warn, '-Wno-dangling-else', ...defs], 1]);
  else if (linux) jobs.push(['linux', 'platform/linux/linux.c', ['-std=gnu11', `-I${join(NATIVE, 'platform/linux')}`, ...warn, ...defs], 1]);
  else if (ios) jobs.push(['ios', 'platform/ios/ios.m', ['-fobjc-arc', `-I${join(NATIVE, 'platform/ios')}`, ...warn, ...defs], 1]);
  else if (android) jobs.push(['android_jni', 'platform/android/android_jni.c', ['-std=gnu11', `-I${join(NATIVE, 'platform/android')}`, ...warn, ...defs], 1]);
  else jobs.push(['mac', 'platform/macos/mac.m', ['-fobjc-arc', ...warn, ...defs], 1], ['app', 'platform/macos/app.m', ['-fobjc-arc', ...warn, ...defs], 1]);

  // 不常跑的文件压到最小体积，macOS 省约 10 KB。只对苹果 clang 做：zig 把 -Oz 当成 -Os，加了也没变化。
  // 别往里加 QuickJS（JS 会慢 50% 以上）和 Yoga（排版慢约 15%）
  if (!win && !linux && !android && opt === '-Os') for (const j of jobs) if (/^(app|http|image|inflate|pack|svg|q_libunicode)$/.test(j[0])) j[2] = [...j[2], '-Oz'];

  const objTag = win ? 'windows-x64' : linux ? `linux-${arch}` : ios ? `ios-${arch}${o.simulator ? '-sim' : ''}` : android ? `android-${arch}` : sanitize ? 'macos-asan' : `macos-${arch}`;
  const dir = join(BUILD_DIR, 'obj', objTag), H = headers();
  mkdirSync(dir, { recursive: true });
  let compiled = 0;
  const objs = jobs.map(([n, f, flags, own]) => {
    const src = own === 1 ? join(NATIVE, f) : f, args = [...base, ...inc, ...flags];
    const compiler = (android && src.endsWith('.cpp')) ? ndk.cxx : cc;
    const lockStamp = n.startsWith('w_') ? WAMR_LOCK.commit : LOCK.yoga.commit + LOCK.quickjs.commit + SQLITE_LOCK.sha256;
    return { n, src, args, compiler, obj: join(dir, `${n}.${sha([compiler, ...args, own ? readFileSync(src, 'utf8') + H : lockStamp].join('\0'))}.o`) };
  });
  const todo = objs.filter(j => !existsSync(j.obj));
  const worker = async () => {
    for (let j; (j = todo.shift()); compiled++) {
      const tmp = `${j.obj}.${process.pid}-${++tmpSeq}.tmp.o`; // 同一进程里可能并行着两个构建，都缺同一个 .o 时各编各的，不能写同一个临时文件
      await exec(j.compiler, [...((win || linux) ? [j.src.endsWith('.cpp') ? 'c++' : 'cc'] : []), ...j.args, '-c', j.src, '-o', tmp]);
      renameSync(tmp, j.obj);
    }
  };
  await Promise.all(Array.from({ length: Math.max(2, Math.min(8, availableParallelism() - 2)) }, worker));
  const t1 = performance.now(), files = [...objs.map(j => j.obj), ...(vt ? [vt.lib] : [])], out = resolve(o.out);
  mkdirSync(dirname(out), { recursive: true });

  if (win) {
    const sub = headless ? 'console' : 'windows';
    const winLibs = headless ? ['shell32'] : ['d2d1', 'dwrite', 'imm32', 'gdi32', 'user32', 'shell32', 'ole32', 'oleacc', 'oleaut32'];
    await exec('zig', ['c++', '-target', zigTriple, opt, '-s', `-Wl,--subsystem,${sub}`, '-Wl,--gc-sections', ...files, ...winLibs.map(l => `-l${l}`), '-o', out]);
    for (const f of readdirSync(dirname(out))) if (f === basename(out).replace(/\.exe$/, '.pdb')) rmSync(join(dirname(out), f));
  } else if (linux) {
    await exec('zig', ['c++', '-target', zigTriple, opt, '-s', '-Wl,--gc-sections', ...files, '-ldl', '-lpthread', '-lm', '-o', out]);
  } else if (android) {
    // 不静态带上 C++ 运行时的话会依赖 libc++_shared.so，系统里没有它，装得上但一打开就闪退
    await exec(ndk.cxx, ['-shared', '-fPIC', '-static-libstdc++', opt, '-Wl,--gc-sections', '-Wl,-z,max-page-size=16384', '-Wl,-s', ...files, '-llog', '-lm', '-ldl', '-o', out]);
  } else if (ios) {
    rmSync(out, { force: true });
    await exec('ar', ['rcs', out, ...files]);
  } else {
    const guiFw = (lib || headless) ? [] : ['-framework', 'AppKit', '-framework', 'CoreText', '-framework', 'ImageIO', '-framework', 'QuartzCore', '-framework', 'IOSurface'];
    const jscFw = (withJs && jsEngine === 'jsc') ? ['-framework', 'JavaScriptCore'] : [];
    await exec(cc, [...base.filter(a => a !== '-g'), ...guiFw, ...jscFw, '-lc++', '-Wl,-dead_strip', ...files, '-o', out]);
    if (!sanitize && !lib) {
      await exec('strip', [out]);
      if (withJs && jsEngine === 'jsc') {
        mkdirSync(GEN, { recursive: true });
        const ent = join(GEN, 'jsc-jit.entitlements');
        writeFileSync(
          ent,
          '<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n<plist version="1.0"><dict><key>com.apple.security.cs.allow-jit</key><true/></dict></plist>\n',
        );
        await exec('codesign', ['-s', '-', '-f', '--entitlements', ent, out]);
      } else {
        await exec('codesign', ['-s', '-', '-f', out]);
      }
    }
  }
  return { out, bytes: statSync(out).size, compiled, reused: objs.length - compiled, objBytes: files.reduce((s, f) => s + statSync(f).size, 0), compileMs: Math.round(t1 - t0), linkMs: Math.round(performance.now() - t1) };
}

// 二进制依赖与页对齐审计器已解耦收敛至 packages/cli/src/binary-audit.ts（供零编译器 kuaw pack 与原生构建共用）

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const [cmd, ...rest] = process.argv.slice(2), has = f => rest.includes(f), val = f => (has(f) ? rest[rest.indexOf(f) + 1] : undefined);
  try {
    if (cmd === 'src') {
      await fetchSources(console.log);
      if (has('--all')) await Promise.all([fetchSqliteSource(console.log), fetchWamrSource(console.log)]);
    }
    else if (cmd === 'clean-cache') {
      pruneBuildCache(0, has('--all'));
      console.log(`已回收到期临时构建缓存（${BUILD_DIR}）`);
    }
    else if (cmd === 'audit') {
      const r = audit(rest[0]);
      console.log(`${basename(rest[0])}（${r.kind}${r.arch ? ` ${r.arch}` : ''}）：${r.bytes} 字节，${r.libs.length} 个依赖\n${r.libs.map(l => `  ${l}`).join('\n')}\n${r.bad.length ? `失败：有非系统库 ${r.bad.join('、')}` : '通过：全部是系统自带'}${r.leak ? '\n失败：里面混进了本机家目录路径' : ''}`);
      process.exitCode = r.bad.length || r.leak ? 1 : 0;
    } else if (['macos', 'windows', 'linux', 'ios', 'android', 'unit', 'fuzz'].includes(cmd)) {
      const lib = cmd === 'unit' || cmd === 'fuzz';
      const kind = lib ? cmd : has('--headless') ? 'headless' : has('--stub') ? 'stub' : has('--bundle') ? 'app' : 'host';
      const size = val('--size')?.split('x').map(Number), sanitize = has('--sanitize'), arch = val('--arch');
      const ext = cmd === 'windows' ? '.exe' : cmd === 'ios' ? '.a' : cmd === 'android' ? '.so' : '';
      const extArgs = [];
      for (let i = 0; i < rest.length; i++) if (rest[i] === '--ext' && rest[i + 1]) extArgs.push(rest[++i]);
      const defName = lib ? cmd : cmd === 'android' ? 'libkuaw' : cmd === 'ios' ? 'libkuaw-ios' : `kuaw-${kind}${cmd === 'linux' ? `-linux-${arch ?? (process.arch === 'arm64' ? 'arm64' : 'x64')}` : ''}`;
      const r = await buildNative({
        target: lib ? 'macos' : cmd,
        arch,
        kind,
        bundle: val('--bundle'),
        js: val('--js'),
        exts: extArgs,
        dynamicExt: has('--dynamic-ext'),
        test: has('--test'),
        sanitize,
        simulator: has('--simulator'),
        opt: val('--opt'),
        log: console.log,
        out: val('--out') ?? join(BUILD_DIR, 'bin', `${defName}${sanitize ? '-asan' : ''}${ext}`),
        ...((kind === 'app' || kind === 'headless' || cmd === 'ios' || cmd === 'android') && {
          window: { title: val('--title') ?? 'kuaw', width: size?.[0] ?? ((cmd === 'ios' || cmd === 'android') ? 390 : 960), height: size?.[1] ?? ((cmd === 'ios' || cmd === 'android') ? 844 : 640) },
        }),
      });
      console.log(`${relative(process.cwd(), r.out).startsWith('..') ? r.out : relative(process.cwd(), r.out)}：${r.bytes} 字节，编译 ${r.compiled} 个文件（复用 ${r.reused}）${r.compileMs} ms，链接 ${r.linkMs} ms，.o 合计 ${r.objBytes} 字节`);
    } else throw Error('用法见文件开头');
  } catch (e) {
    console.error(e.message);
    process.exitCode = 1;
  }
}
