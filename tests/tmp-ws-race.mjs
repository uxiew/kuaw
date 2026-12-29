// 临时实验，用完就删：同一台机器上轮流启动几种版本，数“第一轮 40 条并发”各坏几次
import { spawn, spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { build } from '../packages/cli/src/build.ts';
import { prepare } from './fixtures/ws/run.mjs';
import { ROOT, TMP } from './lib.mjs';
const N = Number(process.argv[2] ?? 20), first = Number(process.argv[3] ?? 0), OLD = 'beec2e1685759e3d985f78a418610ef9d262f76a', core = ['native/core/ws.c', 'native/core/http.c', 'native/core/net.h'];
const git = (...a) => { const r = spawnSync('git', a, { cwd: ROOT, encoding: 'utf8' }); if (r.status) throw Error(r.stderr); return r.stdout; };
const edit = (f, a, b) => { const p = join(ROOT, f), s = readFileSync(p, 'utf8').replaceAll('\r\n', '\n'); if (!s.includes(a)) throw Error(`${f} 里没有 ${a}`); writeFileSync(p, s.replace(a, b)); };
git('fetch', '--depth=1', 'origin', OLD);
const app = 'tests/fixtures/ws/app.ts';
edit(app, 'round < 5', 'round < 1'); edit(app, 'await churn();', '');
edit(app, "const state = ref('跑着');", "for (const k of (globalThis as any).__ws.skip) delete jobs[k];\nconst state = ref('跑着');");
const dir = join(TMP, 'race'), out = join(dir, 'ws.json'), p = await prepare('race', { out: out.replaceAll('\\', '/'), system: true });
const old = noProxy => { git('checkout', OLD, '--', ...core); edit(core[0], 'H.SendRequest(req, NULL, 0, NULL, 0, 0, 0) && H.ReceiveResponse(req, NULL)', '(c->open_n = 1, H.SendRequest(req, NULL, 0, NULL, 0, 0, 0)) && (c->open_n = 2, H.ReceiveResponse(req, NULL))'); edit(core[0], '连不上服务端（WinHTTP 错误 %lu）', '连不上服务端（WinHTTP 错误 %lu，第 %u 步）'); edit(core[0], '(unsigned long)e);\n  H.CloseHandle(req);', '(unsigned long)e, c->open_n);\n  H.CloseHandle(req);'); if (noProxy) edit(core[0], '4 /* 跟着系统代理走 */', '1'); };
const kinds = [
  ['旧代码', () => old(false), []],
  ['旧代码，去掉中途反悔的那条', () => old(false), ['quit']],
  ['旧代码，不找代理', () => old(true), []],
  ['新代码', () => git('checkout', 'HEAD', '--', ...core), []],
];
for (const [i, k] of kinds.entries()) {
  const d = join(dir, String(i));
  rmSync(d, { recursive: true, force: true }); mkdirSync(join(d, 'src'), { recursive: true });
  k[1]();
  writeFileSync(join(d, 'src/main.ts'), `(globalThis as any).__skip = 1;\n${readFileSync(p.src, 'utf8')}`);
  const set = /import "([^"]+-set\.ts)"/.exec(readFileSync(p.src, 'utf8'))[1], mine = join(d, 'src/set.ts');
  writeFileSync(mine, `${readFileSync(set, 'utf8')}\n(globalThis as any).__ws.skip = ${JSON.stringify(['deaf', ...k[2]])};`);
  writeFileSync(join(d, 'src/main.ts'), readFileSync(p.src, 'utf8').replace(/import "[^"]+-set\.ts";/, "import './set.ts';"));
  writeFileSync(join(d, 'package.json'), JSON.stringify({ name: 'ws', version: '0.0.1', type: 'module', dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' } }));
  k.push(join(d, 'ws.exe'), 0, 0);
  await build(d, 'windows', 'x64', k[3]);
}
for (let n = 0; n < N; n++) for (let v = 0; v < 4; v++) {
  const k = kinds[(v + first + n) % 4];
  rmSync(out, { force: true });
  p.log.trace = {};
  const t0 = Date.now(), kid = spawn(k[3], [], { cwd: dir });
  while (!existsSync(out) && Date.now() - t0 < 20000) await new Promise(ok => setTimeout(ok, 30));
  const r = existsSync(out) ? JSON.parse(readFileSync(out, 'utf8')) : null;
  kid.kill();
  k[4]++;
  const odd = r ? Object.entries(r).filter(([a, l]) => JSON.stringify(l).includes('12152') && !['garbage', 'forged', 'drip', 'multi'].includes(a)) : [['没跑完', []]];
  if (r?.many?.[0]?.[1] === 40 && !odd.length) continue;
  k[5]++;
  console.log(`坏了：${k[0]}，第 ${n} 遍，${Date.now() - t0} ms：${JSON.stringify(odd)}`);
  for (const x of (r?.many ?? []).slice(1)) console.log('  服务端：', JSON.stringify(p.log.trace[x[0]] ?? '没见过这条'));
  if (r) console.log('  那时候：', JSON.stringify(Object.fromEntries(['quit', 'garbage', 'forged', 'order', 'drop'].map(a => [a, r[a]?.at(-1)]))));
}
for (const k of kinds) console.log(`合计 ${k[0]}：${k[4]} 遍，坏 ${k[5]} 遍`);
p.close();
process.exit(0);
