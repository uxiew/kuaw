import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, readdirSync, statSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { parseArgs } from 'node:util';
import { buildNative, resolveExtensions } from '../../../native/scripts/build-native.mjs';
import { audit } from './binary-audit.ts';
import { bundleApp, explain, readApp } from './compiler.ts';
import type { PackTarget, TargetArch } from './packer.ts';
import { BUILD_DIR, DIST, ensureDeps, ROOT } from './workspace.ts';

type BuildTarget = PackTarget | 'ios' | 'android';
const hostTarget = (): PackTarget => (process.platform === 'win32' ? 'windows' : process.platform === 'linux' ? 'linux' : 'macos');

const HELP = `用法：
  kuaw init <应用目录> [--title 标题]                                                  一键生成纯 ESM + Vue 3 + .tsx 跨端起始项目
  kuaw dev <应用目录> [--port 9229] [--ext sqlite,keychain]                            开窗口、热更新、可断点（支持按需挂载原生 C 扩展）
  kuaw pack <应用目录> [--target macos|windows|linux] [--arch x64|arm64] [--out 文件]   零 C 编译器秒级单文件封包（无扩展项目专用）
  kuaw build <应用目录> [--target macos|windows|linux|ios|android] [--arch x64|arm64] [--ext sqlite,keychain|./plugin.c]
                                                                                      从 C 源码全量编译单文件或原生库（支持按需静态编入 C 扩展）
  kuaw test [名字…]                                                                    跑全部门禁，或只跑几项
  kuaw doctor                                                                          检查本机编译器、跨编译链与预编译基底缓存
产物和缓存都在 ${BUILD_DIR}（用 KUAW_BUILD_DIR 改）`;
const LIMIT: Record<BuildTarget, number> = { macos: 1.2, windows: 1.5, linux: 1.2, ios: 4.0, android: 1.5 }; // 默认无扩展微内核体积红线（MB）

function extBudgetMb(resolved: { id: string }[]): number {
  let add = 0;
  for (const e of resolved) add += e.id === 'sqlite' ? 0.95 : 0.15;
  return add;
}

async function build(dir: string, target: BuildTarget, archOpt?: TargetArch, out?: string, cliExts: readonly string[] = []) {
  const app = readApp(dir), t = performance.now();
  const mergedExts = [...app.extensions, ...cliExts];
  const resolvedExts = resolveExtensions(mergedExts, app.dir);
  const arch: TargetArch = target === 'windows' ? 'x64' : (archOpt ?? ((target === 'ios' || target === 'android') ? 'arm64' : process.arch === 'arm64' ? 'arm64' : 'x64'));
  mkdirSync(DIST, { recursive: true });
  const ext = target === 'windows' ? '.exe' : target === 'ios' ? '.a' : target === 'android' ? '.so' : '';
  const tag = target === 'windows' ? 'win' : target;
  out = resolve(out ?? join(DIST, `${target === 'android' ? 'libkuaw-' : 'kuaw-'}${app.name}-${tag}-${arch}${ext}`));
  const js = await bundleApp(app, join(BUILD_DIR, 'gen', `${app.name}-${process.pid}-${target}-${arch}.mjs`)), t1 = performance.now();
  console.log(`JS 包 ${js.bytes} 字节（${Object.entries(js.by).map(([k, v]) => `${k} ${v}`).join('，')}），${Math.round(t1 - t)} ms`);
  if (resolvedExts.length) console.log(`静态编入原生 C 扩展（${resolvedExts.length} 个）：${resolvedExts.map(e => e.id).join(', ')}`);
  const r = await buildNative({ target, arch, kind: 'app', bundle: js.outfile, exts: mergedExts, extBaseDir: app.dir, out, window: app, log: console.log });
  console.log(`原生部分编译 ${r.compiled} 个文件（复用 ${r.reused}）${r.compileMs} ms，链接 ${r.linkMs} ms，中间文件 ${r.objBytes} 字节`);
  if (target === 'ios') {
    console.log(`${out}\n${r.bytes} 字节（iOS 静态库），总共 ${((performance.now() - t) / 1000).toFixed(1)} 秒`);
    return;
  }
  const limitMb = +(LIMIT[target] + extBudgetMb(resolvedExts)).toFixed(2);
  const a = audit(out), max = limitMb * 1024 * 1024;
  const bad = [
    a.bad.length && `依赖了非系统库 ${a.bad.join('、')}`,
    a.leak && '混进了本机家目录路径',
    a.bytes >= max && `体积超过 ${limitMb} MB`,
    target === 'android' && (a.pageAlign ?? 0) < 16384 && `ELF PT_LOAD 页对齐 ${a.pageAlign} < 16384（不满足 Android 15+ 16KB 页要求）`,
  ].filter(Boolean);
  console.log(`依赖 ${a.libs.length} 个${bad.length ? '' : '，全部系统自带'}：${a.libs.map(l => l.split('/').at(-1)).join(' ')}`);
  console.log(`${out}\n${a.bytes} 字节（${(a.bytes / 1024 / 1024).toFixed(2)} MB，上限 ${limitMb} MB），总共 ${((performance.now() - t) / 1000).toFixed(1)} 秒`);
  if (bad.length) throw Error(bad.join('；'));
}

function doctor() {
  const run = (c: string, a: string[]) => { const r = spawnSync(c, a, { encoding: 'utf8' }); return r.status === 0 ? (r.stdout || r.stderr).trim().split('\n')[0]! : null; };
  const rows: [string, boolean, string][] = [['Node ≥ 24', +process.versions.node.split('.')[0]! >= 24, process.version]];
  if (process.platform === 'darwin') {
    const c = run('clang', ['--version']);
    rows.push(['clang（编译 macOS / iOS 原生宿主）', !!c, c ?? '未安装，运行 xcode-select --install']);
  } else if (process.platform === 'linux') {
    const c = run('clang', ['--version']) ?? run('cc', ['--version']);
    rows.push(['clang / cc（编译 Linux 原生宿主）', !!c, c ?? '未安装（若仅用 kuaw pack 秒级封包可无需安装）']);
  }
  const z = run('zig', ['version']);
  rows.push(['zig（交叉编译 Windows / Linux x64 & arm64 / Android）', !!z?.startsWith('0.17'), z ?? '未安装，仅影响 kuaw build 跨系统交叉编译']);
  const stubDir = resolve(process.env.KUAW_STUB_DIR || join(BUILD_DIR, 'stub'));
  const cachedStubs = existsSync(stubDir) ? readdirSync(stubDir).filter(f => f.startsWith('kuaw-stub-')).sort() : [];
  const mirror = process.env.KUAW_STUB_URL?.trim();
  rows.push([
    '预编译封包基底（kuaw pack 零编译器）',
    cachedStubs.length > 0 || Boolean(mirror),
    cachedStubs.length > 0
      ? `${stubDir}（已就绪：${cachedStubs.join(', ')}）`
      : mirror
        ? `已配置远程镜像 KUAW_STUB_URL=${mirror}`
        : `尚未生成（首次 kuaw pack 时自动构建或经 KUAW_STUB_URL 拉取至 ${stubDir}）`,
  ]);
  rows.push(['依赖', true, ensureDeps()], ['构建目录', existsSync(BUILD_DIR), BUILD_DIR]);
  for (const [n, ok, d] of rows) console.log(`${ok ? '✓' : '✗'} ${n}：${d}`);
}

export async function main(argv: string[]) {
  const { values: v, positionals: [cmd, ...rest] } = parseArgs({
    args: argv,
    allowPositionals: true,
    options: {
      port: { type: 'string' },
      target: { type: 'string' },
      arch: { type: 'string' },
      out: { type: 'string' },
      stub: { type: 'string' },
      host: { type: 'string' },
      title: { type: 'string' },
      ext: { type: 'string', multiple: true },
      help: { type: 'boolean', short: 'h' },
    },
  });
  if (v.help || !cmd) return console.log(HELP);
  if (cmd === 'doctor') return doctor();
  if (cmd === 'test') { const r = spawnSync(process.execPath, [join(ROOT, 'tests/run.mjs'), ...rest], { stdio: 'inherit' }); process.exitCode = r.status ?? 1; return; }
  if (cmd === 'init') {
    const targetDir = rest[0];
    if (!targetDir) throw Error(`kuaw init 需要指定要创建的应用目录。\n${HELP}`);
    const res = (await import('./init.ts')).initProject({ dir: targetDir, title: v.title });
    console.log(`已初始化 kuaw 项目：${res.dir}（${res.files.length} 个文件）\n  开发调试：kuaw dev ${targetDir}\n  秒级封包：kuaw pack ${targetDir}`);
    return;
  }
  const dir = rest[0];
  if (!dir || !existsSync(dir) || !statSync(dir).isDirectory()) throw Error(`要给一个应用目录。\n${HELP}`);
  ensureDeps();
  if (cmd === 'dev') return (await import('./dev-server.ts')).dev(dir, { port: v.port === undefined ? undefined : +v.port, host: v.host, exts: v.ext });
  if (cmd !== 'build' && cmd !== 'pack') throw Error(HELP);
  if (v.arch !== undefined && v.arch !== 'x64' && v.arch !== 'arm64') throw Error('--arch 只能是 x64 或 arm64');
  const target = v.target ?? hostTarget();
  try {
    if (cmd === 'pack') {
      if (v.ext?.length && !v.stub) {
        throw Error(`kuaw pack 使用零膨胀预编译空壳基底，不包含可选原生 C 扩展（${v.ext.join(', ')}）。请改用：kuaw build ${dir} --target ${target} --ext ${v.ext.join(',')}`);
      }
      if (target !== 'macos' && target !== 'windows' && target !== 'linux') throw Error('kuaw pack 的 --target 要写 macos、windows 或 linux');
      await (await import('./packer.ts')).packApp({ dir, target, arch: v.arch, stub: v.stub, out: v.out });
    } else {
      if (target !== 'macos' && target !== 'windows' && target !== 'linux' && target !== 'ios' && target !== 'android') {
        throw Error('kuaw build 的 --target 要写 macos、windows、linux、ios 或 android');
      }
      await build(dir, target, v.arch, v.out, v.ext);
    }
  } catch (e) { throw Error(explain(e)); }
}
