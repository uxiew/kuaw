// M28 按 Kex 的需要补的组件：拖着换顺序（<Sortable>）。
import { mkdirSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { check, finish, host, launch, TMP } from './lib.mjs';

const W = join(TMP, `m28-${process.pid}`);
mkdirSync(W, { recursive: true });
process.on('exit', () => rmSync(W, { recursive: true, force: true }));
writeFileSync(join(W, 'App.vue'), `<script setup lang="ts">
import { ref } from 'vue';
import { batch, OP } from '@kuaw/runtime';
import { ScrollView, setMotionProfile, Text, useHotkey, View } from '@kuaw/vue';
import { moveItem, Sortable } from '@kuaw/ui';

const tabs = ref([{ id: 'a', w: 60 }, { id: 'b', w: 120 }, { id: 'c', w: 80 }, { id: 'd', w: 100 }]);
const rows = ref(Array.from({ length: 12 }, (_, i) => 'r' + i));
const log = ref<string[]>([]), refuse = ref(false);
// 换位置和动画复位必须在同一帧里：记下每一帧各有几条
let ins = 0, anims = 0;
const frames: string[] = [], op = batch.op.bind(batch), words = batch.words.bind(batch), commit = batch.commit.bind(batch);
batch.op = (o, ...r) => { if (o === OP.INSERT) ins++; op(o, ...r); };
batch.words = (o, w) => { if (o === OP.ANIM) anims++; words(o, w); };
batch.commit = () => { if (ins) frames.push(ins + '/' + anims); ins = anims = 0; commit(); };
const say = (s: string) => { log.value = [...log.value, s]; };
const move = (f: number, t: number) => { say('move' + f + '>' + t); if (!refuse.value) tabs.value = moveItem(tabs.value, f, t); };
useHotkey('F2', () => { tabs.value = tabs.value.slice(0, 3); });
useHotkey('F3', () => { refuse.value = !refuse.value; });
useHotkey('F4', () => { setMotionProfile('off'); });
useHotkey('F5', () => { frames.length = 0; });
useHotkey('F6', () => { say('frames:' + frames.join()); });
useHotkey('F7', () => { log.value = []; });
</script>
<template>
  <View class="col p-10 gap-10 grow">
    <Text>{{ 'LOG ' + log.join('|') }}</Text>
    <Text>{{ 'ORDER ' + tabs.map(t => t.id).join('') + ' ' + rows.map(r => r.slice(1)).join('.') }}</Text>
    <Sortable class="gap-4" direction="row" :items="tabs" :item-key="t => t.id" @move="move">
      <template #default="{ item, dragging }">
        <View :style="{ width: item.w, height: 30 }" class="row items-center" @click="say('open-' + item.id)">
          <Text>{{ 'tab-' + item.id }}</Text>
          <View class="w-14 h-14" @click="e => { e.stopPropagation(); say('close-' + item.id); }"><Text>×</Text></View>
          <Text v-if="dragging">held</Text>
        </View>
      </template>
    </Sortable>
    <ScrollView :style="{ height: 120 }">
      <Sortable :items="rows" :item-key="r => r" @move="(f, t) => { say('row' + f + '>' + t); rows = moveItem(rows, f, t); }">
        <template #default="{ item }"><View class="h-30"><Text>{{ 'row-' + item }}</Text></View></template>
      </Sortable>
    </ScrollView>
  </View>
</template>
`);
writeFileSync(join(W, 'main.ts'), `import { createApp } from '@kuaw/vue';\nimport App from './App.vue';\ncreateApp(App).mount();\n`);
const js = join(W, 'app.mjs');
const [bin] = await Promise.all([host('headless'), bundleApp({ dir: W, name: 'm28', entry: join(W, 'main.ts') }, js)]);

const h = launch(bin, ['--size', '600x400', js]);
await h.cmd('start'); await h.cmd('wait 60');
const pause = () => h.cmd('wait 40');
const rest = () => h.cmd('wait 220'); // 等动画播完。不能用 tick：它只推进画面的时钟，组件那边估算位置看的是真实时间
/** 只把已经发来的画面收下，不让动画往前走：看的就是这一刻 */
const still = async () => { while ((await h.cmd('frame 0.05')).ok); };
const line = async p => (await h.text()).find(s => s.startsWith(p))?.slice(p.length) ?? '';
const box = async t => { const b = await h.cmd(`box ${t}`); if (!b.ok) throw Error(`找不到“${t}”：${h.err}`); return b; };
const all = async () => Object.fromEntries(await Promise.all(['a', 'b', 'c', 'd'].map(async k => [k, (await h.cmd(`box tab-${k}`)).x])));
const near = (p, q, by = 1) => Object.keys(p).every(k => Math.abs((p[k] ?? -1) - (q[k] ?? -2)) <= by);
const fresh = async () => { await h.cmd('key F7'); await h.cmd('key F5'); await pause(); };
/** 按住 t，分几步拖过去，停在那里不松手。返回鼠标现在的位置 */
const grab = async (t, dx, dy = 0) => {
  const b = await box(t), x = b.x + 5, y = b.y + 5;
  await h.cmd(`mousedown ${x} ${y}`);
  await h.cmd(`move ${x + Math.sign(dx) * 6} ${y + Math.sign(dy) * 6}`); await pause();
  await h.cmd(`move ${x + dx} ${y + dy}`); await rest();
  return [x + dx, y + dy];
};

const home = await all();
{
  const b = await box('tab-b'), c = await box('×');
  await h.cmd(`mousedown ${b.x + 3} ${b.y + 3}`); await h.cmd(`move ${b.x + 6} ${b.y + 4}`); await h.cmd(`mouseup ${b.x + 6} ${b.y + 4}`); await pause();
  await h.cmd(`mousedown ${c.x + 3} ${c.y + 3}`); await h.cmd(`mouseup ${c.x + 3} ${c.y + 3}`); await pause();
  check('能拖的东西照样能点，里面的关闭按钮也能点，手抖 3 像素不算拖', (await line('LOG ')) === 'open-b|close-a', await line('LOG '));
}
await fresh();
{
  const [x, y] = await grab('tab-a', 150), mid = await all(), held = (await h.text()).includes('held');
  // a 宽 60、间隔 4：b 往左让 64；a 跟着鼠标走 150
  check('拖着的跟手，压过一半的让位，没压到的不动，顺序还没变', held && near(mid, { a: home.a + 150, b: home.b - 64, c: home.c, d: home.d }) && (await line('ORDER ')).startsWith('abcd'), { home, mid, held });
  await h.cmd('key F5'); await still();
  await h.cmd(`mouseup ${x} ${y}`); await still();
  const now = await all();
  check('松手的那一刻画面不跳：谁都还在松手前的位置', near(now, mid), { mid, now });
  await rest();
  const end = await all();
  check('随后落到新位置，新顺序交给了业务，没有误触发点击', near(end, { b: home.a, a: home.a + 124, c: home.c, d: home.d }) && (await line('ORDER ')).startsWith('bacd') && (await line('LOG ')) === 'move0>1' && !(await h.cmd('anim')).animating, { end, log: await line('LOG ') });
  await h.cmd('key F6'); await pause();
  const f = (await line('LOG ')).split('frames:')[1]?.split(',') ?? [];
  check('换位置和动画复位在同一帧里，不会闪一下', f.length === 1 && f[0].split('/').every(n => +n > 0), f);
}
await fresh();
{
  const at = await all(), [x, y] = await grab('tab-d', -400), mid = await all();
  await h.cmd('key Escape'); await rest();
  const back = await all();
  await h.cmd(`mouseup ${x} ${y}`); await pause();
  check('最多拖到头，拖不出去；按 Esc 全部回原位，松手也不算数', Math.abs(mid.d - at.b) <= 1 && near(back, at) && (await line('LOG ')) === '' && !(await h.text()).includes('held'), { at, mid, back, log: await line('LOG ') });
}
{
  await h.cmd('key F3');
  const at = await all(), [x, y] = await grab('tab-c', -300), mid = await all();
  await h.cmd(`mouseup ${x} ${y}`); await still();
  const now = await all(); await rest();
  check('业务不收新顺序：从手里的位置滑回原位，也不跳', near(now, mid) && near(await all(), at) && (await line('LOG ')).startsWith('move2>0') && (await line('ORDER ')).startsWith('bacd'), { at, mid, now });
  await h.cmd('key F3'); await pause();
}
await fresh();
{
  const [x, y] = await grab('tab-b', 200);
  await h.cmd('key F2'); await rest();
  const one = await all();
  await h.cmd(`move ${x + 9} ${y}`); await h.cmd(`mouseup ${x + 9} ${y}`); await pause();
  const d = await h.cmd('dump');
  check('拖到一半列表变了：这次作废，剩下的各就各位，不报错', near({ b: one.b, a: one.a, c: one.c }, { b: home.a, a: home.a + 124, c: home.c }) && (await line('LOG ')) === '' && d.rejects === 0, { one, log: await line('LOG '), rejects: d.rejects });
}
await fresh();
{
  const [x, y] = await grab('row-r0', 0, 70);
  await h.cmd(`wheel ${x} ${y} 90`); await rest();
  const r = await box('row-r0');
  await h.cmd(`mouseup ${x} ${y}`); await rest();
  check('拖着的时候能滚滚轮：东西还在鼠标底下，落点把滚过的算进去', Math.abs(r.y + 5 - y) <= 1.5 && (await line('LOG ')) === 'row0>5' && (await line('ORDER ')).endsWith(' 1.2.3.4.5.0.6.7.8.9.10.11'), { r, y, log: await line('LOG '), order: await line('ORDER ') });
}
await fresh();
{
  await h.cmd('key F4');
  const at = await all(), [x, y] = await grab('tab-b', 90);
  await h.cmd(`mouseup ${x} ${y}`); await pause();
  const d = await h.cmd('dump'), end = await all();
  check('关掉动效也能用，松手直接到位', (await line('LOG ')) === 'move0>1' && Math.abs(end.a - at.b) <= 1 && d.rejects === 0 && h.err === '', { at, end, log: await line('LOG '), err: h.err });
}
await h.quit();
finish();
