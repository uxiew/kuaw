// 同一个列表（200 行，每行 8 个节点）用五种写法各跑 15 轮，量 JS 这边要花多久、发给内核多少数据。
// 跑在和正式包一样的 QuickJS 里；绝对毫秒数跟机器走，看比例。用法：在 packages/kuav-target 里 pnpm bench
import { spawn } from 'node:child_process';
import { cpSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { sync } from '../src/sync.mjs';

const HERE = fileURLToPath(new URL('.', import.meta.url)), KUAW = join(HERE, '../../..'), W = mkdtempSync(join(tmpdir(), 'kuav-bench-'));
process.on('exit', () => rmSync(W, { recursive: true, force: true }));
cpSync(HERE, join(W, 'src'), { recursive: true });
await sync(join(HERE, 'kuav'), join(W, 'src/gen'));
writeFileSync(join(W, 'package.json'), JSON.stringify({ name: 'bench', version: '1.0.0', type: 'module', kuaw: { title: 'bench', appId: 'dev.kuaw.bench' } }));
const load = f => import(pathToFileURL(join(KUAW, f)).href);
const { bundleApp, readApp } = await load('packages/cli/src/compiler.ts'), { buildNative } = await load('native/scripts/build-native.mjs');
const app = readApp(W), js = await bundleApp(app, join(W, 'app.mjs'));
const { out } = await buildNative({ target: 'macos', kind: 'headless', bundle: js.outfile, window: app, out: join(W, 'host') });
const p = spawn(out, ['--size', '412x900'], { env: { ...process.env, KUAW_REPL: '1', KUAW_DATA_DIR: join(W, 'data') } });
let err = '';
const tick = setInterval(() => p.stdin.write('wait 5\n'), 30), late = setTimeout(() => { console.error(`60 秒没跑完：\n${err.slice(-1500)}`); process.exit(1); }, 60000);
p.stdin.on('error', () => {});
p.stdout.resume();
p.stderr.on('data', d => {
  err += d;
  for (const l of String(d).split('\n')) if (/BENCH .*\|/.test(l)) console.log(l.slice(l.indexOf('BENCH') + 6));
  if (err.includes('BENCH done')) { clearInterval(tick); clearTimeout(late); p.kill(); }
});
p.stdin.write('start\n');
