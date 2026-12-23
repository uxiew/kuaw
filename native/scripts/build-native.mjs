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
import { basename, dirname, join, relative, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const NATIVE = resolve(dirname(fileURLToPath(import.meta.url)), '..');
export const BUILD_DIR = resolve(process.env.KUAW_BUILD_DIR || (process.platform === 'win32' ? join(tmpdir(), 'kuaw-build') : '/tmp/kuaw-build'));
const SRC = join(BUILD_DIR, 'src'), GEN = join(BUILD_DIR, 'gen');
const LOCK = {
  quickjs: { repo: 'quickjs-ng/quickjs', commit: 'd7215b0ad3fc2c562e8317fd9bca058fd4863804' }, // v0.18.0
  yoga: { repo: 'facebook/yoga', commit: '314274dac769a0be8ceea2251c80009823fecbd9' },
};
// zig 默认把缓存写进家目录，一次几百 MB。这里是唯一启动 zig 的地方，全都强制指到 BUILD_DIR
const ENV = { ...process.env, ZIG_GLOBAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache'), ZIG_LOCAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache') };
const sha = s => createHash('sha256').update(s).digest('hex').slice(0, 16);

function exec(cmd, args) {
  return new Promise((ok, no) => {
    const p = spawn(cmd, args, { env: ENV, stdio: ['ignore', 'pipe', 'pipe'] });
    let out = '';
    p.stdout.on('data', d => (out += d));
    p.stderr.on('data', d => (out += d));
    p.on('error', e => no(Error(e.code === 'ENOENT' ? `找不到 ${cmd}${cmd === 'zig' ? '。交叉编译 Windows / Linux 版需要 zig 0.17' : ''}` : e.message)));
    p.on('exit', c => (c === 0 ? ok(out) : no(Error(`${cmd} 退出码 ${c}\n${out}`))));
  });
}

export async function fetchSources(log = () => {}) {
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
    await exec('tar', ['xzf', tgz, '-C', part, '--strip-components', '1']);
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

function findAndroidClang(arch) {
  const ndk = process.env.ANDROID_NDK_HOME || process.env.ANDROID_NDK_ROOT;
  if (!ndk || !existsSync(ndk)) {
    throw Error('未设置 ANDROID_NDK_HOME（或使用 native/platform/android/CMakeLists.txt 接入 Android Gradle 构建）');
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

/**
 * @param {{ target?: 'macos'|'windows'|'linux'|'ios'|'android', arch?: 'x64'|'arm64', kind: 'host'|'app'|'stub'|'headless'|'unit'|'fuzz',
 *           bundle?: string, out: string, test?: boolean, sanitize?: boolean, simulator?: boolean,
 *           window?: { title: string, width: number, height: number }, opt?: string, log?: (s: string) => void }} o
 */
export async function buildNative(o) {
  const { target = 'macos', kind, test = false, sanitize = false, opt = sanitize ? '-O1' : '-Os', log = () => {} } = o;
  const win = target === 'windows', linux = target === 'linux', ios = target === 'ios', android = target === 'android', mac = target === 'macos';
  const arch = o.arch ?? (win ? 'x64' : (ios || android) ? 'arm64' : process.arch === 'arm64' ? 'arm64' : 'x64');
  const lib = kind === 'unit' || kind === 'fuzz', headless = kind === 'headless';
  const withJs = kind === 'app' || kind === 'stub' || headless || ios || android;
  if (mac && process.platform !== 'darwin') throw Error('macOS 版只能在 macOS 上编');
  if (!mac && sanitize) throw Error('--sanitize 只支持 macOS 宿主目标');
  await fetchSources(log);

  const S = n => join(SRC, n), t0 = performance.now();
  const zigTriple = win ? 'x86_64-windows-gnu' : `${arch === 'arm64' ? 'aarch64' : 'x86_64'}-linux-gnu.2.28`;
  const ndk = android ? findAndroidClang(arch) : null;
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

  const inc = [`-I${join(NATIVE, 'include')}`, `-I${S('yoga')}`, `-I${S('quickjs')}`];
  const CXX = ['-std=c++20', '-fno-exceptions', '-fno-rtti'];
  const warn = ['-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-misleading-indentation', '-Wno-unused-function', '-Werror'];
  const defs = (test || headless) ? ['-DKUAW_TEST'] : [];

  if (withJs) {
    const js = o.bundle ? readFileSync(o.bundle) : Buffer.from('export {};\n');
    const w = o.window ?? { title: 'kuaw', width: (ios || android) ? 390 : 960, height: (ios || android) ? 844 : 640 };
    const id = sha(Buffer.concat([js, Buffer.from(JSON.stringify(w))]));
    mkdirSync(GEN, { recursive: true });
    // 各平台的汇编 .incbin 写法不同，C 数组到处都能编。末尾补 0：QuickJS 要求源码以 0 结尾，长度里不算它
    writeFileSync(join(GEN, `${id}-app.h`), `static const size_t app_js_len = ${js.length};\nstatic const unsigned char app_js[] = {\n${[...js, 0].join(',').replace(/((?:\d+,){40})/g, '$1\n')}\n};\n`);
    writeFileSync(join(GEN, `${id}-config.h`), `#define KUAW_TITLE ${JSON.stringify(w.title)}\n#define KUAW_W ${+w.width}\n#define KUAW_H ${+w.height}\n`);
    defs.push(`-DKUAW_BUNDLE="${join(GEN, `${id}-app.h`).replaceAll('\\', '/')}"`, `-DKUAW_CONFIG="${join(GEN, `${id}-config.h`).replaceAll('\\', '/')}"`);
  }

  // [名字, 源文件, 参数, 是不是自己的代码]
  const jobs = [
    ['core', 'core/core.c', ['-std=c11', ...warn], 1],
    ['field', 'core/field.c', ['-std=c11', ...warn], 1],
    ['svg', 'core/svg.c', ['-std=c11', ...warn], 1],
    ['pack', 'core/pack.c', ['-std=c11', ...warn], 1],
    ['http', 'core/http.c', ['-std=gnu11', ...warn], 1],
  ];
  for (const f of walk(join(S('yoga'), 'yoga')).filter(f => f.endsWith('.cpp'))) jobs.push([`y_${basename(f, '.cpp')}`, f, [...CXX, '-w']]);
  if (withJs) {
    for (const f of ['quickjs', 'libregexp', 'libunicode', 'dtoa']) {
      jobs.push([`q_${f}`, join(S('quickjs'), `${f}.c`), ['-std=c11', '-D_GNU_SOURCE', '-w', ...((sanitize || win || linux) ? ['-fno-sanitize=undefined'] : [])]]);
    }
    jobs.push(['js', 'js/js.c', ['-std=gnu11', ...warn, ...defs], 1]);
  }
  if (lib) jobs.push([kind, `tests/${kind}.c`, ['-std=gnu11', ...warn, '-Wno-unused-value', '-Wno-comma'], 1]);
  else if (headless) jobs.push(['headless', 'headless/headless.c', ['-std=gnu11', ...warn, ...defs], 1]);
  else if (win) jobs.push(['win', 'platform/windows/win.cpp', [...CXX, ...warn, '-Wno-dangling-else', ...defs], 1]);
  else if (linux) jobs.push(['linux', 'platform/linux/linux.c', ['-std=gnu11', `-I${join(NATIVE, 'platform/linux')}`, ...warn, ...defs], 1]);
  else if (ios) jobs.push(['ios', 'platform/ios/ios.m', ['-fobjc-arc', `-I${join(NATIVE, 'platform/ios')}`, ...warn, ...defs], 1]);
  else if (android) jobs.push(['android_jni', 'platform/android/android_jni.c', ['-std=gnu11', `-I${join(NATIVE, 'platform/android')}`, ...warn, ...defs], 1]);
  else jobs.push(['mac', 'platform/macos/mac.m', ['-fobjc-arc', ...warn, ...defs], 1], ['app', 'platform/macos/app.m', ['-fobjc-arc', ...warn, ...defs], 1]);

  const objTag = win ? 'windows-x64' : linux ? `linux-${arch}` : ios ? `ios-${arch}${o.simulator ? '-sim' : ''}` : android ? `android-${arch}` : sanitize ? 'macos-asan' : `macos-${arch}`;
  const dir = join(BUILD_DIR, 'obj', objTag), H = headers();
  mkdirSync(dir, { recursive: true });
  let compiled = 0;
  const objs = jobs.map(([n, f, flags, own]) => {
    const src = own ? join(NATIVE, f) : f, args = [...base, ...inc, ...flags];
    const compiler = (android && src.endsWith('.cpp')) ? ndk.cxx : cc;
    return { n, src, args, compiler, obj: join(dir, `${n}.${sha([compiler, ...args, own ? readFileSync(src, 'utf8') + H : LOCK.yoga.commit + LOCK.quickjs.commit].join('\0'))}.o`) };
  });
  const todo = objs.filter(j => !existsSync(j.obj));
  const worker = async () => {
    for (let j; (j = todo.shift()); compiled++) {
      const tmp = `${j.obj}.${process.pid}.tmp.o`;
      await exec(j.compiler, [...((win || linux) ? [j.src.endsWith('.cpp') ? 'c++' : 'cc'] : []), ...j.args, '-c', j.src, '-o', tmp]);
      renameSync(tmp, j.obj);
    }
  };
  await Promise.all(Array.from({ length: Math.max(2, Math.min(8, availableParallelism() - 2)) }, worker));
  const t1 = performance.now(), files = objs.map(j => j.obj), out = resolve(o.out);
  mkdirSync(dirname(out), { recursive: true });

  if (win) {
    const sub = headless ? 'console' : 'windows';
    const winLibs = headless ? ['shell32'] : ['d2d1', 'dwrite', 'imm32', 'gdi32', 'user32', 'shell32', 'ole32', 'oleacc', 'oleaut32'];
    await exec('zig', ['c++', '-target', zigTriple, opt, '-s', `-Wl,--subsystem,${sub}`, '-Wl,--gc-sections', ...files, ...winLibs.map(l => `-l${l}`), '-o', out]);
    for (const f of readdirSync(dirname(out))) if (f === basename(out).replace(/\.exe$/, '.pdb')) rmSync(join(dirname(out), f));
  } else if (linux) {
    await exec('zig', ['c++', '-target', zigTriple, opt, '-s', '-Wl,--gc-sections', ...files, '-ldl', '-lpthread', '-lm', '-o', out]);
  } else if (android) {
    await exec(ndk.cxx, ['-shared', '-fPIC', opt, '-Wl,--gc-sections', '-Wl,-z,max-page-size=16384', '-Wl,-s', ...files, '-llog', '-lm', '-ldl', '-o', out]);
  } else if (ios) {
    rmSync(out, { force: true });
    await exec('ar', ['rcs', out, ...files]);
  } else {
    const guiFw = (lib || headless) ? [] : ['-framework', 'AppKit', '-framework', 'CoreText', '-framework', 'QuartzCore'];
    await exec(cc, [...base.filter(a => a !== '-g'), ...guiFw, '-lc++', '-Wl,-dead_strip', ...files, '-o', out]);
    if (!sanitize && !lib) {
      await exec('strip', [out]);
      await exec('codesign', ['-s', '-', '-f', out]);
    }
  }
  return { out, bytes: statSync(out).size, compiled, reused: files.length - compiled, objBytes: files.reduce((s, f) => s + statSync(f).size, 0), compileMs: Math.round(t1 - t0), linkMs: Math.round(performance.now() - t1) };
}

// ---------- 依赖审计：只许依赖系统自带的库（PE64 / Mach-O 64 / ELF64）----------
export function auditPe(file) { // 解析 PE 导入表（含延迟导入）
  const b = readFileSync(file), pe = b.readUInt32LE(0x3c);
  if (b.toString('latin1', pe, pe + 4) !== 'PE\0\0') throw Error('不是 PE 文件');
  const nsec = b.readUInt16LE(pe + 6), optsz = b.readUInt16LE(pe + 20), o = pe + 24, secs = [];
  for (let i = 0; i < nsec; i++) {
    const s = o + optsz + i * 40;
    secs.push({ vsize: b.readUInt32LE(s + 8), va: b.readUInt32LE(s + 12), size: b.readUInt32LE(s + 16), off: b.readUInt32LE(s + 20) });
  }
  const at = rva => {
    const s = secs.find(x => rva >= x.va && rva < x.va + Math.max(x.vsize, x.size));
    if (!s) throw Error(`地址 ${rva.toString(16)} 不在任何段里`);
    return rva - s.va + s.off;
  };
  const str = p => b.toString('latin1', p, b.indexOf(0, p)), dirAt = i => b.readUInt32LE(o + 112 + i * 8), libs = [];
  if (dirAt(1)) for (let p = at(dirAt(1)); b.readUInt32LE(p + 12); p += 20) libs.push(str(at(b.readUInt32LE(p + 12))));
  if (dirAt(13)) for (let p = at(dirAt(13)); b.readUInt32LE(p + 4); p += 32) libs.push(str(at(b.readUInt32LE(p + 4))));
  const OK = /^(kernel32|user32|gdi32|shell32|ole32|oleaut32|oleacc|advapi32|imm32|d2d1|dwrite|ntdll|ucrtbase|msvcrt|api-ms-win-(crt|core)-[\w-]+)\.dll$/i;
  return { kind: 'PE', bytes: b.length, x64: b.readUInt16LE(pe + 4) === 0x8664, gui: b.readUInt16LE(o + 68) === 2, libs, bad: libs.filter(l => !OK.test(l)) };
}

export function auditMacho(file) { // 纯 JS 解析 64 位 Mach-O 动态库加载表（LC_LOAD_*_DYLIB），无需安装 Xcode otool
  const b = readFileSync(file);
  if (b.length < 32 || b.readUInt32LE(0) !== 0xfeedfacf) throw Error('不是 64 位 Mach-O 文件');
  const ncmds = b.readUInt32LE(16), sizeofcmds = b.readUInt32LE(20), libs = [];
  const DYLIB_CMDS = new Set([0x0c, 0x80000018, 0x8000001f, 0x20, 0x80000023]);
  let o = 32;
  for (let i = 0; i < ncmds && o + 8 <= 32 + sizeofcmds; i++) {
    const cmd = b.readUInt32LE(o), sz = b.readUInt32LE(o + 4);
    if (sz < 8 || o + sz > 32 + sizeofcmds) break;
    if (DYLIB_CMDS.has(cmd) && sz >= 24) {
      const strOff = b.readUInt32LE(o + 8);
      if (strOff >= 8 && strOff < sz) {
        const p = o + strOff, z = b.indexOf(0, p);
        libs.push(b.toString('utf8', p, z > p && z <= o + sz ? z : o + sz));
      }
    }
    o += sz;
  }
  return { kind: 'Mach-O', bytes: b.length, libs, bad: libs.filter(l => !/^(\/usr\/lib\/|\/System\/Library\/)/.test(l)) };
}

export function auditElf(file) { // 纯 JS 解析 64 位小端 ELF 动态段（PT_DYNAMIC / DT_NEEDED）与 PT_LOAD 页对齐，无需 readelf / objdump
  const b = readFileSync(file);
  if (b.length < 64 || b.readUInt32BE(0) !== 0x7f454c46 || b[4] !== 2 || b[5] !== 1) throw Error('不是 64 位小端 ELF 文件');
  const machine = b.readUInt16LE(18), phoff = Number(b.readBigUInt64LE(32)), phentsize = b.readUInt16LE(54), phnum = b.readUInt16LE(56);
  const loads = [];
  let dynOff = -1, dynSz = 0, minLoadAlign = Infinity;
  for (let i = 0; i < phnum; i++) {
    const p = phoff + i * phentsize;
    if (p + 56 > b.length) break;
    const type = b.readUInt32LE(p), off = Number(b.readBigUInt64LE(p + 8)), vaddr = Number(b.readBigUInt64LE(p + 16));
    const filesz = Number(b.readBigUInt64LE(p + 32)), memsz = Number(b.readBigUInt64LE(p + 40)), align = Number(b.readBigUInt64LE(p + 48));
    if (type === 1) { // PT_LOAD
      loads.push({ off, vaddr, filesz, memsz, align });
      if (align > 0 && align < minLoadAlign) minLoadAlign = align;
    } else if (type === 2) { // PT_DYNAMIC
      dynOff = off;
      dynSz = filesz;
    }
  }
  const v2f = va => {
    const seg = loads.find(s => va >= s.vaddr && va < s.vaddr + Math.max(s.filesz, s.memsz));
    return seg ? va - seg.vaddr + seg.off : -1;
  };
  const neededOffs = [];
  let strTabVa = -1, strTabSz = 0;
  if (dynOff >= 0 && dynOff + dynSz <= b.length) {
    for (let p = dynOff; p + 16 <= dynOff + dynSz; p += 16) {
      const tag = Number(b.readBigInt64LE(p)), val = Number(b.readBigUInt64LE(p + 8));
      if (tag === 0) break; // DT_NULL
      if (tag === 1) neededOffs.push(val); // DT_NEEDED
      else if (tag === 5) strTabVa = val;  // DT_STRTAB
      else if (tag === 10) strTabSz = val; // DT_STRSZ
    }
  }
  const libs = [];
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
  // 只允许 Linux 基础 glibc / 动态加载器或 Android NDK 基础系统库（GTK4/Pango/Cairo 全部走运行时 dlopen，不锁死编译期 SONAME）
  const OK = /^(libc\.so\.6|libm\.so\.6|libdl\.so\.2|libpthread\.so\.0|librt\.so\.1|libgcc_s\.so\.1|ld-linux[\w-]*\.so\.[0-9]+|libc\.so|libm\.so|libdl\.so|liblog\.so)$/;
  const arch = machine === 62 ? 'x64' : machine === 183 ? 'arm64' : `machine-${machine}`;
  return { kind: 'ELF', bytes: b.length, arch, x64: machine === 62, arm64: machine === 183, pageAlign: Number.isFinite(minLoadAlign) ? minLoadAlign : 0, libs, bad: libs.filter(l => !OK.test(l)) };
}

/** @param {string} file @returns {{ kind: string, bytes: number, libs: string[], bad: string[], leak: boolean, [k: string]: any }} */
export function audit(file) {
  const raw = readFileSync(file);
  const r = raw.length >= 4 && raw.readUInt32BE(0) === 0x7f454c46
    ? auditElf(file)
    : raw.toString('latin1', 0, 2) === 'MZ'
      ? auditPe(file)
      : auditMacho(file);
  // 本机路径不该混进发布产物
  const leak = raw.includes(Buffer.from(process.env.HOME || process.env.USERPROFILE || '\0\0none'));
  return { ...r, leak };
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const [cmd, ...rest] = process.argv.slice(2), has = f => rest.includes(f), val = f => (has(f) ? rest[rest.indexOf(f) + 1] : undefined);
  try {
    if (cmd === 'src') await fetchSources(console.log);
    else if (cmd === 'audit') {
      const r = audit(rest[0]);
      console.log(`${basename(rest[0])}（${r.kind}${r.arch ? ` ${r.arch}` : ''}）：${r.bytes} 字节，${r.libs.length} 个依赖\n${r.libs.map(l => `  ${l}`).join('\n')}\n${r.bad.length ? `失败：有非系统库 ${r.bad.join('、')}` : '通过：全部是系统自带'}${r.leak ? '\n失败：里面混进了本机家目录路径' : ''}`);
      process.exitCode = r.bad.length || r.leak ? 1 : 0;
    } else if (['macos', 'windows', 'linux', 'ios', 'android', 'unit', 'fuzz'].includes(cmd)) {
      const lib = cmd === 'unit' || cmd === 'fuzz';
      const kind = lib ? cmd : has('--headless') ? 'headless' : has('--stub') ? 'stub' : has('--bundle') ? 'app' : 'host';
      const size = val('--size')?.split('x').map(Number), sanitize = has('--sanitize'), arch = val('--arch');
      const ext = cmd === 'windows' ? '.exe' : cmd === 'ios' ? '.a' : cmd === 'android' ? '.so' : '';
      const defName = lib ? cmd : cmd === 'android' ? 'libkuaw' : cmd === 'ios' ? 'libkuaw-ios' : `kuaw-${kind}${cmd === 'linux' ? `-linux-${arch ?? (process.arch === 'arm64' ? 'arm64' : 'x64')}` : ''}`;
      const r = await buildNative({
        target: lib ? 'macos' : cmd,
        arch,
        kind,
        bundle: val('--bundle'),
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
