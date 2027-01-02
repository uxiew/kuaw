// kuav 组件在 kuaw 里：更新对不对、和普通 .vue 画出来是不是一样、读屏和按下变色有没有。
// 编译器在单独的 kuav 仓库，旁边没有就跳过：CI 上目前没有。
import { cpSync, mkdirSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import assert from 'node:assert/strict';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { KUAV, ready, stale, sync } from '../packages/kuav-target/src/sync.mjs';
import { check, finish, host, launch, note, ROOT, TMP } from './lib.mjs';

if (!ready()) { note(`跳过：旁边没有构建好的 kuav（${KUAV}）`); finish(); }
const W = join(TMP, `kuav-${process.pid}`), PURE = join(ROOT, 'tests/fixtures/kuav/pure'), load = f => import(pathToFileURL(join(W, 'pure', f)).href);
mkdirSync(W, { recursive: true });
process.on('exit', () => rmSync(W, { recursive: true, force: true }));
const attempt = async (name, fn) => { try { await fn(); check(name, true); } catch (e) { check(name, false, `${e.message}`.slice(0, 1500)); } };

// ---------- 假内核：随便改数据，每一步都和“照着数据重画一遍”的结果比 ----------
await sync(PURE, join(W, 'pure'));
const bps = new Map(); // 蓝图编号存在组件模块里，几个用例共用，所以放外面
/** 只认建、插、改字、删、蓝图这几条指令 */
function fakeHost(rt) {
  const nodes = new Map([[1, { kids: [], text: '', up: 0 }]]), free = [], h = { texts: 0, moves: 0 };
  let id = 100;
  const cut = n => { const u = nodes.get(nodes.get(n).up); if (u) u.kids.splice(u.kids.indexOf(n), 1); };
  const put = (p, n, before) => {
    assert.ok(nodes.has(p) && nodes.has(n), `插到不存在的节点：${n} → ${p}`);
    cut(n); nodes.get(n).up = p;
    const k = nodes.get(p).kids, at = before ? k.indexOf(before) : k.length;
    assert.ok(at >= 0, `锚点 ${before} 不在父节点 ${p} 里`);
    k.splice(at, 0, n);
  };
  const drop = n => { nodes.get(n).kids.slice().forEach(drop); cut(n); nodes.delete(n); };
  rt.connectKuawRuntimeBridge({
    batch: {
      op(o, a, b, c) { if (o === 1) nodes.set(a, { kids: [], text: '', up: 0 }); else if (o === 3) { h.moves++; put(a, b, c); } else if (o === 5) drop(a); },
      text(n, s) { assert.ok(nodes.has(n), `给已经删掉的节点写字：${s}`); h.texts++; nodes.get(n).text = s; },
      hint() {}, commit() {},
      words(o, w) {
        if (o === 7) bps.set(w[0], Array.from({ length: w[1] }, (_, i) => w.slice(2 + i * 5, 7 + i * 5)));
        if (o === 8) { const [b, base, p, a] = w, t = bps.get(b); t.forEach((n, i) => nodes.set(base + i, { kids: [], text: n[4], up: 0 })); t.forEach((n, i) => put(i ? base + n[1] : p, base + i, i ? 0 : a)); }
      },
    },
    alloc: (n = 1) => (n === 1 && free.pop()) || (id += n) - n, release: (n, s = 1) => { if (s === 1) free.push(n); }, allocBlueprintId: () => bps.size,
  });
  const walk = n => [nodes.get(n).text, ...nodes.get(n).kids.flatMap(walk)].filter(Boolean);
  return Object.assign(h, { seen: () => walk(1), live: () => nodes.size });
}
const seeded = s => () => (s = (s * 48271) % 2147483647) / 2147483647;
/** 换对象、改字段、增删、打乱，和真实页面里的改法一样 */
function shake(rows, rnd, next) {
  const r = rows.map(x => (rnd() < 0.3 ? { ...x, title: `t${Math.floor(rnd() * 1e6)}`, on: rnd() < 0.5 } : x));
  if (rnd() < 0.4) r.splice(Math.floor(rnd() * (r.length + 1)), 0, { id: next(), title: 'new', on: rnd() < 0.5 });
  if (r.length && rnd() < 0.3) r.splice(Math.floor(rnd() * r.length), 1);
  if (rnd() < 0.3) r.sort(() => rnd() - 0.5);
  if (rnd() < 0.03) r.length = 0;
  return r;
}
const rt = await load('runtime.mjs');
for (const [name, want] of [
  ['Rows', rows => rows.flatMap(r => [r.title, ...(r.on ? [`开${r.title}`] : [])])],
  ['Roots', rows => ['头', ...rows.flatMap((r, i) => [...(r.on ? [`开${r.title}`] : []), `${i}号${r.title}`]), '尾']],
]) {
  await attempt(`${name}：随机改 400 次，界面一直和数据对得上，拆掉后一个节点不剩`, async () => {
    const mount = (await load('index.mjs'))[`mount${name}`], h = fakeHost(rt), rnd = seeded(7);
    let id = 0, rows = Array.from({ length: 6 }, () => ({ id: ++id, title: `t${id}`, on: id % 2 === 0 }));
    const cell = rt.shallowRef(rows), b = mount({ get rows() { return cell.value; } });
    for (let i = 0; i < 400; i++) { assert.deepEqual(h.seen(), want(rows), `第 ${i} 步`); cell.value = rows = shake(rows, rnd, () => ++id); }
    b.dispose();
    assert.equal(h.live(), 1);
  });
}
await attempt('200 行里改一行，只发那一行变了的字，不挪别的行', async () => {
  const { mountRows } = await load('index.mjs'), h = fakeHost(rt), cell = rt.shallowRef(Array.from({ length: 200 }, (_, id) => ({ id, title: `t${id}`, on: false })));
  mountRows({ get rows() { return cell.value; } });
  h.texts = h.moves = 0;
  cell.value = cell.value.map(r => (r.id === 7 ? { ...r, title: '改了' } : { ...r }));
  assert.deepEqual([h.texts, h.moves, h.seen()[7]], [1, 0, '改了']);
});
await attempt('循环变量是解构、是字符串、名字叫 a 和 p，v-if 的条件跟着数据变，都不会停在旧值', async () => {
  const { mountPlain } = await load('index.mjs'), h = fakeHost(rt), rows = rt.shallowRef([{ id: 1, title: 'a' }]), names = rt.shallowRef(['x', 'y']), n = rt.shallowRef(0);
  mountPlain({ get rows() { return rows.value; }, get names() { return names.value; }, get n() { return n.value; } });
  assert.deepEqual(h.seen(), ['a', 'x', 'y', '没有']);
  rows.value = [{ id: 1, title: 'b' }]; names.value = ['y', 'z', 'x']; n.value = 1; n.value = 2;
  assert.deepEqual(h.seen(), ['b', 'y', 'z', 'x', '有2']);
});

// ---------- 编译期：做不到的当场说，不悄悄忽略 ----------
const one = async (name, body, css = '') => {
  const d = join(W, `one-${name}`), warns = []; mkdirSync(d, { recursive: true });
  writeFileSync(join(d, `${name}.vue`), `<script setup lang="ts">\ndefineOptions({ name: '${name}' })\nconst props = withDefaults(defineProps<{ w?: string }>(), { w: '' })\nconst emit = defineEmits<{ go: [n: number] }>()\n</script>\n<template>${body}</template>\n<style scoped>.a { display: flex; height: 20px; } .b { display: flex; height: 20px; } ${css}</style>\n`);
  try { await sync(d, join(d, 'out'), { warn: m => warns.push(m) }); } catch (e) { return { warns, error: e.message }; }
  return { warns, d };
};
const same = await one('Same', `<View><View class="a" @press="emit('go', 1)" /><View class="b" @press="emit('go', 2)" /></View>`, '.b:active { background-color: #ff0000; }');
const clash = await one('Clash', `<View><View class="a" @press="emit('go', 1)" /><View class="b" @press="emit('go', 2)" /></View>`, '.a:active { background-color: #00ff00; } .b:active { background-color: #ff0000; }');
const fine = await one('Fine', `<View><View class="a" /><View class="b" @press="emit('go', 2)" /></View>`, '.b:active { background-color: #ff0000; }');
check('两处能点的元素长得一样、按下的样式却不同：编译时报错，不猜', /Same.*分不清/.test(same.error) && /Clash.*分不清/.test(clash.error) && !fine.error, { same, clash, fine });
const lost = await one('Lost', `<View class="a" active-class="b" :style="{ width: props.w }" />`);
check('不支持的动态 style 和 active-class 会提醒', lost.warns.some(w => w.includes('style')) && lost.warns.some(w => w.includes(':active')), lost);
check('--check 看得出产物过期', (await stale(PURE, join(W, 'pure'))).length === 0 && (writeFileSync(join(W, 'pure/rows.mjs'), ''), (await stale(PURE, join(W, 'pure'))).join() === 'rows.mjs'));

// ---------- 真内核：同一块界面，普通 .vue 和 kuav 各画一遍 ----------
cpSync(join(ROOT, 'tests/fixtures/kuav/app'), join(W, 'app'), { recursive: true });
await sync(join(W, 'app/kuav'), join(W, 'app/gen'));
const js = join(W, 'app.mjs'), [bin] = await Promise.all([host('headless'), bundleApp({ dir: join(W, 'app'), name: 'kuav', entry: join(W, 'app/main.ts') }, js)]);
/** 起一个宿主，按 times 次 F1 切到要看的那种写法，做完同一套动作，把每一步看到的都记下来 */
async function run(times) {
  const h = launch(bin, ['--size', '360x420', js]), key = async k => { await h.cmd(`key ${k}`); await h.cmd('wait 40'); };
  await h.cmd('start'); await h.cmd('wait 40');
  const blank = (await h.cmd('tree')).live;
  for (let i = 0; i < times; i++) await key('F1');
  /** 画出来的每一块：位置、大小、颜色、文字。看不见的盒子（没底色、没边框、没字）不算，两种写法嵌套层数本来就不同 */
  const look = async () => (await h.cmd('tree')).nodes.filter(n => !(n[2] & 0x20000) && (n[10] !== null || !n[8].endsWith('00'))).map(n => [...n.slice(3, 7).map(Math.round), n[10] === null ? '' : n[7], n[8], n[10] ?? ''].join(' '));
  const ax = async () => (await h.cmd('axtree')).items.map(i => [i.role, i.label, ...[i.x, i.y, i.w, i.h].map(Math.round)].join(' '));
  /** 按住一行不放，看它的底色，再松手 */
  const hold = async label => {
    const b = (await h.cmd('axtree')).items.find(i => i.label === label), bg = async () => [...new Set((await h.cmd('tree')).nodes.filter(n => Math.abs(n[5] - b.w) < 1 && Math.abs(n[6] - b.h) < 1).map(n => n[8]))].join();
    const before = await bg();
    await h.cmd(`mousedown ${b.x + 30} ${b.y + 4}`); await h.cmd('tick 200');
    const down = await bg();
    await h.cmd(`mouseup ${b.x + 30} ${b.y + 4}`); await h.cmd('leave'); await h.cmd('tick 200'); await h.cmd('wait 30');
    return { before, down, after: await bg(), log: (await h.text())[0] };
  };
  const see = { 浅色: await look(), 读屏: await ax(), 按下: [await hold('打开微信'), await hold('打开一个名字特别特别长、放不下要省略的应用'), await hold('到底了')] };
  await key('F2'); see.深色 = await look(); see.按下.push(await hold('打开微信')); await key('F2');
  see.换回浅色 = await look();
  await key('F3'); see.换数据 = await look(); see.换数据后读屏 = await ax(); see.按下.push(await hold('打开LINE改'));
  for (let i = 0; i < 30 - times; i++) await key('F1'); // 反复开关 10 遍，停在什么都不显示
  const t = await h.cmd('tree');
  await h.quit();
  return { see, left: t.live - blank, rejects: t.rejects, err: h.err };
}
const [vue, kuav] = await Promise.all([run(1), run(2)]);
for (const k of Object.keys(vue.see)) check(`${k}：kuav 和普通 .vue 一模一样`, vue.see[k].length > 2 && JSON.stringify(vue.see[k]) === JSON.stringify(kuav.see[k]), { vue: vue.see[k], kuav: kuav.see[k] });
check('按下真的变了色、松手恢复，点击拿到的是原来那个对象', kuav.see.按下.every(x => x.down !== x.before && x.after === x.before) && kuav.see.按下[0].log === 'LOG 点了微信，是原来那个对象', kuav.see.按下);
check('反复开关后节点一个不剩，没有画面被拒收，没有报错', kuav.left === 0 && kuav.rejects === 0 && !kuav.err.trim(), { left: kuav.left, rejects: kuav.rejects, err: kuav.err.slice(0, 600) });
finish();
