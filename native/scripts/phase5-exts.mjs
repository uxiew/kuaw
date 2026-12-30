// 阶段 5：把两个外挂浏览器内核插件（@kuaw-ext/webview-cef、@kuaw-ext/webview-servo）编成动态库，外加 CEF 的子进程程序 kuaw-cef-helper。
// 只编我们自己的 C 代码，不下载、不链接 libcef / libservo，所以没有它们的机器和 CI 也能编。产物全在 BUILD_DIR。
//   node native/scripts/phase5-exts.mjs build [--target macos|windows|linux] [--arch arm64|x64] [--plugins webview_cef,webview_servo] [--sanitize]
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { cpSync, existsSync, mkdirSync, readFileSync, readdirSync, renameSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { audit, BUILD_DIR, sanitizerClang, sdkOf } from './build-native.mjs';
import { CLI_VERSION } from '../../packages/cli/src/workspace.ts';
import { pluginPlatformKey, pluginSharedExt } from '../../packages/cli/src/plugins.ts';

const NATIVE = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const ENV = { ...process.env, ZIG_GLOBAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache'), ZIG_LOCAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache') };
export const PHASE5_PLUGINS = ['webview_cef', 'webview_servo'];
const hostArch = process.arch === 'arm64' ? 'arm64' : 'x64';

function exec(cmd, args) {
  return new Promise((ok, no) => {
    const p = spawn(cmd, args, { env: ENV, stdio: ['ignore', 'pipe', 'pipe'] });
    let out = '';
    p.stdout.on('data', d => (out += d));
    p.stderr.on('data', d => (out += d));
    p.on('error', e => no(Error(`${cmd}: ${e.message}`)));
    p.on('exit', c => (c === 0 ? ok(out) : no(Error(`${cmd} 退出码 ${c}\n${out}`))));
  });
}
const walk = d => readdirSync(d, { withFileTypes: true }).flatMap(e => (e.isDirectory() ? walk(join(d, e.name)) : [join(d, e.name)]));

/** 三个平台通用的编译入口：kind 是 lib（动态库）或 exe。m32 用它编模拟的 libcef / libservo */
export async function compileC({ srcs, out, kind = 'lib', target = 'macos', arch = target === 'windows' ? 'x64' : hostArch, sanitize = false, flags = [], libs = [], exports = ['kuaw_ext_entry'] }) {
  const win = target === 'windows', mac = target === 'macos';
  if (sanitize && !mac) throw Error('sanitize 仅支持 macOS 目标');
  const triple = win ? 'x86_64-windows-gnu' : `${arch === 'arm64' ? 'aarch64' : 'x86_64'}-linux-gnu.2.28`;
  const cc = mac ? (sanitize ? sanitizerClang() : 'clang') : 'zig', opt = sanitize ? '-O1' : '-Os';
  const args = [
    ...(mac ? [...sdkOf(cc), '-arch', arch === 'x64' ? 'x86_64' : 'arm64', '-mmacosx-version-min=13.0'] : ['cc', '-target', triple, '-g0', '-fno-sanitize=undefined']),
    opt, '-std=gnu11', '-DNDEBUG', '-D_GNU_SOURCE', '-ffunction-sections', '-fdata-sections', '-Wall', '-Wextra', '-Wno-unused-function', '-Werror',
    ...(sanitize ? ['-g', '-fno-omit-frame-pointer', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined'] : win ? [] : ['-fno-unwind-tables', '-fno-asynchronous-unwind-tables']), // Windows 的启动代码自己要用展开表，关了编不过
    `-I${join(NATIVE, 'include')}`, `-I${join(NATIVE, 'ext')}`, ...flags,
  ];
  if (kind === 'lib') args.push(...(win ? [] : ['-fPIC']), '-fvisibility=hidden');
  mkdirSync(dirname(out), { recursive: true });
  const tmp = `${out}.${process.pid}.tmp${win ? (kind === 'lib' ? '.dll' : '.exe') : ''}`, link = [];
  if (kind === 'lib' && mac) link.push('-dynamiclib', '-Wl,-dead_strip', `-Wl,-install_name,@rpath/${out.split('/').pop()}`, ...(sanitize ? [] : exports.map(s => `-Wl,-exported_symbol,_${s}`)));
  else if (kind === 'lib' && !win) {
    const map = `${tmp}.map`;
    writeFileSync(map, `{ global: ${exports.map(s => `${s};`).join(' ')} local: *; };\n`);
    link.push('-shared', '-s', '-Wl,--gc-sections', `-Wl,--version-script=${map}`);
  } else if (kind === 'lib') link.push('-shared', '-s', '-Wl,--gc-sections');
  else link.push(...(mac ? ['-Wl,-dead_strip'] : ['-s', '-Wl,--gc-sections', ...(win ? ['-Wl,--subsystem,windows'] : ['-Wl,-z,relro,-z,now'])]));
  await exec(cc, [...args, ...srcs, ...link, ...libs, ...(target === 'linux' ? ['-ldl', '-lpthread', '-lm'] : []), '-o', tmp]);
  rmSync(`${tmp}.map`, { force: true });
  for (const junk of [tmp.replace(/\.(dll|exe)$/, '.pdb'), tmp.replace(/\.dll$/, '.lib')]) if (win && junk !== tmp) rmSync(junk, { force: true });
  if (mac && !sanitize) {
    if (kind === 'lib') await exec('strip', ['-x', tmp]);
    else await exec('strip', [tmp]);
    await exec('codesign', ['-s', '-', '-f', tmp]);
  }
  renameSync(tmp, out);
  return { out, bytes: statSync(out).size };
}

const inflight = new Map();
/** @param {{ plugin: string, target?: 'macos'|'windows'|'linux', arch?: 'arm64'|'x64', sanitize?: boolean }} o */
export function buildPhase5Plugin(o) {
  const { plugin, target = 'macos', sanitize = false } = o, arch = o.arch ?? (target === 'windows' ? 'x64' : hostArch), win = target === 'windows';
  if (!PHASE5_PLUGINS.includes(plugin)) throw Error(`未知的阶段 5 插件 "${plugin}"`);
  const dir = join(NATIVE, 'ext', plugin), salt = [dir, join(NATIVE, 'ext/webview_sidecar')].flatMap(walk).concat(join(NATIVE, 'ext/ext_num.h'), join(NATIVE, 'include/kuaw_ext.h'), join(NATIVE, 'include/kuaw_webview_sidecar.h'), fileURLToPath(import.meta.url));
  const key = createHash('sha256').update(salt.sort().map(f => readFileSync(f)).join('\0')).digest('hex').slice(0, 12);
  const outDir = join(BUILD_DIR, 'phase5', `${target}-${arch}${sanitize ? '-asan' : ''}`, `${plugin}-${key}`);
  const fileName = `${win ? '' : 'lib'}kuaw_ext_${plugin}${pluginSharedExt(target)}`, out = join(outDir, fileName);
  const helper = plugin === 'webview_cef' ? join(outDir, `kuaw-cef-helper${win ? '.exe' : ''}`) : undefined;
  const done = () => ({ plugin, pkgName: `@kuaw-ext/${plugin.replace('_', '-')}`, target, arch, out, fileName, helper, bytes: statSync(out).size, helperBytes: helper ? statSync(helper).size : 0 });
  if (!inflight.has(outDir)) {
    inflight.set(outDir, (async () => {
      const macLibs = target === 'macos' && plugin === 'webview_cef' ? ['-lobjc', '-framework', 'AppKit'] : [];
      const winLibs = win ? ['-luser32', '-lgdi32', '-lshell32'] : [];
      await Promise.all([
        existsSync(out) ? null : compileC({ srcs: [join(dir, `ext_${plugin}.c`)], out, target, arch, sanitize, libs: [...macLibs, ...winLibs] }),
        !helper || existsSync(helper) ? null : compileC({ srcs: [join(dir, 'cef_helper.c'), ...(win ? [join(dir, 'cef_helper.rc')] : [])], out: helper, kind: 'exe', target, arch, libs: winLibs }), // helper 不开 ASan：它跑在 Chromium 的沙盒里
      ]);
    })().finally(() => inflight.delete(outDir)));
  }
  return inflight.get(outDir).then(done);
}

/** 按 npm 装好之后的样子摆进某个项目的 node_modules：主包 + 平台子包（动态库和 helper 在一起） */
export async function stagePhase5Packages(nodeModulesDir, o = {}) {
  const target = o.target ?? 'macos', arch = o.arch ?? (target === 'windows' ? 'x64' : hostArch), platKey = pluginPlatformKey(target, arch), staged = [];
  for (const b of await Promise.all((o.plugins ?? PHASE5_PLUGINS).map(plugin => buildPhase5Plugin({ plugin, target, arch, sanitize: Boolean(o.sanitize) })))) {
    const short = b.pkgName.split('/')[1], platPkg = `${b.pkgName}-${platKey}`, mainDir = join(nodeModulesDir, b.pkgName), platDir = join(nodeModulesDir, platPkg);
    const src = JSON.parse(readFileSync(join(NATIVE, '..', 'packages', `ext-${short}`, 'package.json'), 'utf8'));
    mkdirSync(platDir, { recursive: true });
    mkdirSync(mainDir, { recursive: true });
    cpSync(b.out, join(platDir, b.fileName));
    if (b.helper) cpSync(b.helper, join(platDir, b.helper.split(/[\\/]/).pop()));
    writeFileSync(join(platDir, 'package.json'), `${JSON.stringify({ name: platPkg, version: CLI_VERSION, type: 'module', main: `./${b.fileName}`, os: [platKey.split('-')[0]], cpu: [arch] }, null, 2)}\n`);
    cpSync(join(NATIVE, '..', 'packages', `ext-${short}`, 'src'), join(mainDir, 'src'), { recursive: true });
    const at = join(mainDir, 'package.json'), prev = existsSync(at) ? JSON.parse(readFileSync(at, 'utf8')) : {};
    writeFileSync(at, `${JSON.stringify({
      name: b.pkgName, version: CLI_VERSION, type: 'module', sideEffects: false, exports: { '.': './src/index.ts' },
      optionalDependencies: { ...prev.optionalDependencies, [platPkg]: CLI_VERSION },
      kuawPlugin: { ...src.kuawPlugin, platforms: { ...prev.kuawPlugin?.platforms, [platKey]: platPkg } },
    }, null, 2)}\n`);
    staged.push({ ...b, platKey, platPkg, mainDir, platDir });
  }
  return staged;
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const [cmd, ...rest] = process.argv.slice(2), val = f => (rest.includes(f) ? rest[rest.indexOf(f) + 1] : undefined);
  if (cmd !== 'build') throw Error('用法：node native/scripts/phase5-exts.mjs build [--target macos|windows|linux] [--arch arm64|x64] [--plugins …] [--sanitize]');
  const target = val('--target') ?? 'macos', arch = val('--arch'), sanitize = rest.includes('--sanitize');
  for (const plugin of val('--plugins')?.split(',') ?? PHASE5_PLUGINS) {
    const r = await buildPhase5Plugin({ plugin, target, arch, sanitize }), a = sanitize ? { bad: [], leak: false } : audit(r.out);
    console.log(`${r.pkgName} (${r.target}-${r.arch}${sanitize ? ' ASan' : ''})：${(r.bytes / 1024).toFixed(1)} KB${r.helper ? `，helper ${(r.helperBytes / 1024).toFixed(1)} KB` : ''}，非系统依赖 ${a.bad.length}，路径泄漏 ${a.leak}\n  ${r.out}`);
  }
}
