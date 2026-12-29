// 临时实验，用完就删：同一台机器上轮流启动几种版本，数“第一轮 40 条并发”各坏几次
import { spawn, spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { build } from '../packages/cli/src/build.ts';
import { prepare } from './fixtures/ws/run.mjs';
import { ROOT, TMP } from './lib.mjs';
const N = Number(process.argv[2] ?? 20), first = Number(process.argv[3] ?? 0), core = ['native/core/ws.c', 'native/core/http.c', 'native/core/net.h'];
const git = (...a) => { const r = spawnSync('git', a, { cwd: ROOT, encoding: 'utf8' }); if (r.status) throw Error(r.stderr); return r.stdout; };
const edit = (f, a, b) => { const p = join(ROOT, f), s = readFileSync(p, 'utf8').replaceAll('\r\n', '\n'); if (!s.includes(a)) throw Error(`${f} 里没有 ${a}`); writeFileSync(p, s.replace(a, b)); };
const app = 'tests/fixtures/ws/app.ts';
edit(app, "const state = ref('跑着');", "for (const k of Object.keys(jobs)) if (k !== 'many') delete jobs[k];\nconst state = ref('跑着');");
const dir = join(TMP, 'race'), out = join(dir, 'ws.json'), p = await prepare('race', { out: out.replaceAll('\\', '/'), system: true });
const kinds = [
  ['修好的', () => git('checkout', 'HEAD', '--', ...core), []],
  ['老 Windows 10 的退路', () => { git('checkout', 'HEAD', '--', ...core); edit(core[1], 'if (!H->SetOption(s, WINHTTP_OPTION_DISABLE_GLOBAL_POOLING, &on, sizeof on)) ', '(void)on; '); }, []],
];
const ports = () => Number(spawnSync('netstat', ['-an', '-p', 'tcp'], { encoding: 'utf8', maxBuffer: 1 << 28 }).stdout.split('\n').filter(l => l.includes('TIME_WAIT')).length);
console.log('合计 端口范围：', spawnSync('netsh', ['int', 'ipv4', 'show', 'dynamicport', 'tcp'], { encoding: 'utf8' }).stdout?.replace(/\s+/g, ' '));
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
for (const k of kinds) k.push([0, 0, 0, 0, 0]);
for (let n = 0; n < N; n++) for (let v = 0; v < 2; v++) {
  const k = kinds[(v + first + n) % 2];
  rmSync(out, { force: true });
  p.log.trace = {}; p.log.stray = [];
  const t0 = Date.now(), kid = spawn(k[3], [], { cwd: dir });
  while (!existsSync(out) && Date.now() - t0 < 20000) await new Promise(ok => setTimeout(ok, 30));
  const r = existsSync(out) ? JSON.parse(readFileSync(out, 'utf8')) : null, c = r?.churn?.[0] ?? ['', 0, 0, 0];
  kid.kill();
  k[4]++;
  [200 - c[1], 200 - c[2], 200 - c[3], p.log.stray.length, r?.churn ? 0 : 1].forEach((x, i) => { k[6][i] += x; });
  const why = {}; for (const m of JSON.stringify(r?.churn ?? '没跑完').matchAll(/WinHTTP 错误 \d+|没跑完|连接断开了|响应超时或中断/g)) why[m[0]] = (why[m[0]] ?? 0) + 1;
  console.log(`合计 ${k[0]}，第 ${n} 遍，${Date.now() - t0} ms：${JSON.stringify(c)}，串 ${p.log.stray.length}，错误 ${JSON.stringify(why)}，占着没放的端口 ${ports()}`);
}
for (const k of kinds) console.log(`合计 ${k[0]}：${k[4]} 遍，每遍 200：正常连接坏 ${k[6][0]}，反悔的坏 ${k[6][1]}，fetch 坏 ${k[6][2]}，走到旧连接上的请求 ${k[6][3]}，没跑完 ${k[6][4]} 遍`);
p.close();
process.exit(0);
