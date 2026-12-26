// Vue 特性矩阵：每个 fixtures/features/* 单独打包，放进真宿主里跑，看界面上有没有出现 OK。
import { readdirSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { check, finish, host, launch, ROOT, TMP } from './lib.mjs';
const dir = join(ROOT, 'tests/fixtures/features'), bin = await host('app');
async function one(f) {
  const n = f.slice(0, 2), entry = join(TMP, `feat-${n}-${process.pid}.ts`), out = join(TMP, `feat-${n}-${process.pid}.mjs`);
  writeFileSync(entry, `import { createApp } from '@kuaw/vue';\nimport A from ${JSON.stringify(join(dir, f))};\ncreateApp(A).mount();`);
  try { await bundleApp({ dir, entry, name: n }, out); } catch (e) { return `编译失败：${e.message}`; }
  const h = launch(bin, [out]), c = h.cmd;
  if (!(await c('start')).ok) return `起不来：${h.err}`;
  await c('wait 150');
  if (n === '01') { await c('type 你好'); await c('wait 80'); }
  if (n === '07') { await c('click 点我 1'); await c('wait 50'); }
  let u = await c('dump'), d = u.text;
  for (let t = 0; t < 1500 && (!d.includes('OK') || d.some(x => x.startsWith('NO'))); t += 40) {
    await c('wait 40');
    u = await c('dump'); d = u.text;
  }
  await h.quit();
  const err = h.err.trim().split('\n')[0], join_ = d.join('|');
  if (err) return err;
  if (u.rejects) return `拒收 ${u.rejects} 帧`;
  if (n === '21' && join_ !== '头|甲|2|3|1|中|乙|OK') return `顺序不对：${d}`;
  if (n === '22' && u.shown) return '输入框没藏起来';
  if (n === '23' && join_ !== '前缀 2巴,8,9,7|暂停 (2)|OK') return `文字拼错：${join_}`;
  if (n === '25' && join_ !== '散在容器里的 |3|插槽|+3|OK') return `不对：${join_}`;
  return d.includes('OK') && !d.some(x => x.startsWith('NO')) ? '' : `不对：${join_}`;
}
const all = readdirSync(dir).filter(f => /^\d\d-/.test(f)).sort(), res = [];
await Promise.all([0, 1, 2, 3].map(async () => { for (let f; (f = all[res.length]) !== undefined;) { const i = res.push(null) - 1; res[i] = await one(f); } }));
all.forEach((f, i) => check(f, !res[i], res[i]));
finish();
