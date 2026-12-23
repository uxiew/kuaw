import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, statSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { parseArgs } from 'node:util';
import { audit, buildNative } from '../../../native/scripts/build-native.mjs';
import { bundleApp, explain, readApp } from './compiler.ts';
import { BUILD_DIR, DIST, ensureDeps, ROOT } from './workspace.ts';

const HELP = `用法：
  kuaw dev <应用目录> [--port 9229]                                  开窗口、热更新、可断点
  kuaw pack <应用目录> --target macos|windows [--stub 基底] [--out 文件]  零 C 编译器秒级单文件封包
  kuaw build <应用目录> --target macos|windows [--out 文件]              从 C 源码全量编译单文件
  kuaw test [名字…]                                                 跑全部门禁，或只跑几项
  kuaw doctor                                                       检查本机环境
产物和缓存都在 ${BUILD_DIR}（用 KUAW_BUILD_DIR 改）`;
const LIMIT = { macos: 1.2, windows: 1.5 }; // 单文件体积门禁，MB

async function build(dir: string, target: 'macos' | 'windows', out?: string) {
  const app = readApp(dir), t = performance.now(), arch = target === 'windows' ? 'x64' : process.arch;
  mkdirSync(DIST, { recursive: true });
  out = resolve(out ?? join(DIST, `kuaw-${app.name}-${target === 'windows' ? 'win' : 'macos'}-${arch}${target === 'windows' ? '.exe' : ''}`));
  const js = await bundleApp(app, join(BUILD_DIR, 'gen', `${app.name}-${process.pid}-${target}.mjs`)), t1 = performance.now();
  console.log(`JS 包 ${js.bytes} 字节（${Object.entries(js.by).map(([k, v]) => `${k} ${v}`).join('，')}），${Math.round(t1 - t)} ms`);
  const r = await buildNative({ target, kind: 'app', bundle: js.outfile, out, window: app, log: console.log });
  console.log(`原生部分编译 ${r.compiled} 个文件（复用 ${r.reused}）${r.compileMs} ms，链接 ${r.linkMs} ms，中间文件 ${r.objBytes} 字节`);
  const a = audit(out), max = LIMIT[target] * 1024 * 1024, bad = [a.bad.length && `依赖了非系统库 ${a.bad.join('、')}`, a.leak && '混进了本机家目录路径', a.bytes >= max && `体积超过 ${LIMIT[target]} MB`].filter(Boolean);
  console.log(`依赖 ${a.libs.length} 个${bad.length ? '' : '，全部系统自带'}：${a.libs.map(l => l.split('/').at(-1)).join(' ')}`);
  console.log(`${out}\n${a.bytes} 字节（${(a.bytes / 1024 / 1024).toFixed(2)} MB，上限 ${LIMIT[target]} MB），总共 ${((performance.now() - t) / 1000).toFixed(1)} 秒`);
  if (bad.length) throw Error(bad.join('；'));
}
function doctor() {
  const run = (c: string, a: string[]) => { const r = spawnSync(c, a, { encoding: 'utf8' }); return r.status === 0 ? (r.stdout || r.stderr).trim().split('\n')[0]! : null; };
  const rows: [string, boolean, string][] = [['Node ≥ 24', +process.versions.node.split('.')[0]! >= 24, process.version]];
  if (process.platform === 'darwin') { const c = run('clang', ['--version']); rows.push(['clang（编 macOS 版）', !!c, c ?? '没有，运行 xcode-select --install']); }
  const z = run('zig', ['version']);
  rows.push(['zig（编 Windows 版）', !!z?.startsWith('0.17'), z ?? '没有，只影响 --target windows']);
  rows.push(['依赖', true, ensureDeps()], ['构建目录', existsSync(BUILD_DIR), BUILD_DIR]);
  for (const [n, ok, d] of rows) console.log(`${ok ? '✓' : '✗'} ${n}：${d}`);
}
export async function main(argv: string[]) {
  const { values: v, positionals: [cmd, ...rest] } = parseArgs({ args: argv, allowPositionals: true, options: { port: { type: 'string' }, target: { type: 'string' }, out: { type: 'string' }, stub: { type: 'string' }, host: { type: 'string' }, help: { type: 'boolean', short: 'h' } } });
  if (v.help || !cmd) return console.log(HELP);
  if (cmd === 'doctor') return doctor();
  if (cmd === 'test') { const r = spawnSync(process.execPath, [join(ROOT, 'tests/run.mjs'), ...rest], { stdio: 'inherit' }); process.exitCode = r.status ?? 1; return; }
  const dir = rest[0];
  if (!dir || !existsSync(dir) || !statSync(dir).isDirectory()) throw Error(`要给一个应用目录。\n${HELP}`);
  ensureDeps();
  if (cmd === 'dev') return (await import('./dev-server.ts')).dev(dir, { port: v.port === undefined ? undefined : +v.port, host: v.host });
  if (cmd !== 'build' && cmd !== 'pack') throw Error(HELP);
  if (v.target !== 'macos' && v.target !== 'windows') throw Error('--target 要写 macos 或 windows');
  try {
    if (cmd === 'pack') await (await import('./packer.ts')).packApp({ dir, target: v.target, stub: v.stub, out: v.out });
    else await build(dir, v.target, v.out);
  } catch (e) { throw Error(explain(e)); }
}
