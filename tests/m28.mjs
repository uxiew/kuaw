// M28 组件：拖着换顺序（<Sortable>）、日历和选日期（<Calendar>、<DatePicker>）。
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
writeFileSync(join(W, 'Date.vue'), `<script setup lang="ts">
import { ref } from 'vue';
import { Text, useHotkey, View } from '@kuaw/vue';
import { Calendar, DatePicker } from '@kuaw/ui';
const a = ref('2024-01-31'), b = ref('2026-12-28'), bad = ref('2026-02-30'), n = ref(0);
const weekend = (d: string) => [0, 6].includes(new Date(d + 'T00:00:00Z').getUTCDay());
useHotkey('F2', () => { a.value = '1999-12-31'; });
</script>
<template>
  <View class="col p-10 gap-8 grow">
    <Text>{{ 'A=' + a + ' B=' + b + ' N=' + n }}</Text>
    <DatePicker v-model="a" aria-label="开始" @change="n++" />
    <DatePicker v-model="b" aria-label="结束" min="2026-12-10" max="2027-01-15" :disabled-date="weekend" :clearable="false" :format="d => d.replaceAll('-', '/')" />
    <DatePicker v-model="bad" aria-label="坏的" />
    <View class="row h-60"><DatePicker model-value="" placeholder="横排里" /></View>
    <Calendar model-value="" :week-start="0" />
  </View>
</template>
`);
writeFileSync(join(W, 'date.ts'), `import { createApp } from '@kuaw/vue';\nimport App from './Date.vue';\ncreateApp(App).mount();\n`);
writeFileSync(join(W, 'Back.vue'), `<script setup lang="ts">
import { ref } from 'vue';
import { Input, Text, View } from '@kuaw/vue';
import { AlertDialog, Sheet } from '@kuaw/ui';
const a = ref(true), b = ref(false), t = ref('');
</script>
<template>
  <View class="col p-10 gap-8 grow">
    <Text>{{ 'SHEET=' + a + ' ASK=' + b }}</Text>
    <Input v-model="t" class="h-30" />
    <View @click="b = true"><Text>再问一句</Text></View>
    <Sheet side="bottom" title="面板" :open="a" @update:open="a = $event" />
    <AlertDialog title="确认" :open="b" @update:open="b = $event" />
  </View>
</template>
`);
writeFileSync(join(W, 'back.ts'), `import { createApp } from '@kuaw/vue';\nimport App from './Back.vue';\ncreateApp(App).mount();\n`);
writeFileSync(join(W, 'bar.ts'), `import { createApp, useHotkey, View } from '@kuaw/vue';
import { Progress, Slider } from '@kuaw/ui';
import { h, ref } from 'vue';
const v = ref(0);
createApp({ setup() { useHotkey('F1', () => { v.value += 20; }); return () => h(View, { class: 'col p-10 gap-10' }, () => [h(Progress, { value: v.value }), h(Slider, { modelValue: v.value, label: '音量' })]); } }).mount();
`);
const js = join(W, 'app.mjs'), js2 = join(W, 'date.mjs'), js3 = join(W, 'back.mjs'), js4 = join(W, 'bar.mjs');
const [bin] = await Promise.all([host('headless'), bundleApp({ dir: W, name: 'm28', entry: join(W, 'main.ts') }, js), bundleApp({ dir: W, name: 'm28d', entry: join(W, 'date.ts') }, js2), bundleApp({ dir: W, name: 'm28b', entry: join(W, 'back.ts') }, js3), bundleApp({ dir: W, name: 'm28p', entry: join(W, 'bar.ts') }, js4)]);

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

// ---------- 选日期。换几个时区各跑一遍：值不能因为时区差一天，"今天"要跟着当地走 ----------
await Promise.all(['Asia/Shanghai', 'America/Los_Angeles', 'Pacific/Kiritimati', 'America/Sao_Paulo'].map(async (zone, z) => {
  const d = launch(bin, ['--size', '700x900', js2], { TZ: zone });
  await d.cmd('start'); await d.cmd('wait 60');
  const ax = async () => (await d.cmd('axtree')).items ?? [], find = async t => (await ax()).find(x => x.label === t), wait = () => d.cmd('wait 180');
  const tap = async t => { const b = await find(t); if (!b) throw Error(`${zone}：找不到“${t}”`); await d.cmd(`multiclick 1 ${b.x + b.w / 2} ${b.y + b.h / 2}`); await wait(); };
  const keys = async (...ks) => { for (const k of ks) await d.cmd(`key ${k}`); await wait(); }, val = async () => (await d.text()).find(x => x.startsWith('A='));
  const local = new Intl.DateTimeFormat('en-CA', { timeZone: zone }).format(new Date()), [ty, tm, td] = local.split('-').map(Number), zh = '日一二三四五六'[new Date(`${local}T00:00:00Z`).getUTCDay()];
  await tap(`${ty} 年 ${tm} 月 ${td} 日 星期${zh}，今天`).catch(e => { throw Error(`"今天"不对：${e.message}`); }); // 铺在页面上的那个日历
  const boxed = await find('横排里'), inline = (await val()) === 'A=2024-01-31 B=2026-12-28 N=0' && boxed.h === 30 && boxed.w === 150; // 曾经在横排里被拉成一根柱子

  await tap('开始，2024-01-31');
  const opened = !!(await find('2024 年 1 月 31 日 星期三，已选')) && !!(await find('2023 年 12 月 31 日 星期日')) === false && !!(await find('2024 年 1 月 1 日 星期一'));
  await keys('PageDown', 'Enter');
  const leap = await val(); // 闰年：1 月 31 日往后一个月是 2 月 29 日
  await tap('开始，2024-02-29'); await keys('ArrowRight', 'ArrowDown', 'ArrowLeft', 'ArrowUp', 'ArrowRight', 'Enter');
  const arrows = await val();
  await tap('开始，2024-03-01'); await keys('PageUp', 'PageUp', 'Escape');
  const esc = await val();
  check(`${zone}：点开看到选中的日子，方向键和翻月都对，闰年不出错，Esc 不改`, inline && opened && leap === 'A=2024-02-29 B=2026-12-28 N=1' && arrows === 'A=2024-03-01 B=2026-12-28 N=2' && esc === arrows, { inline, boxed, opened, leap, arrows, esc });

  await tap('开始，2024-03-01'); await tap('2024 年 3 月'); await tap('2024 年'); await tap('2016 年').catch(() => {});
  const label = (await ax()).filter(x => /年/.test(x.label)).map(x => x.label);
  await tap('2016 年 2 月'); await tap('2016 年 2 月 29 日 星期一');
  const jump = await val();
  await tap('开始，2016-02-29'); await tap('清除');
  const cleared = await val();
  await tap('开始，选择日期'); await tap('今天');
  check(`${zone}：先点年再点月，三下跳到 2016 年；能清空；“今天”是当地的今天`, jump === 'A=2016-02-29 B=2026-12-28 N=3' && cleared === 'A= B=2026-12-28 N=4' && (await val()) === `A=${local} B=2026-12-28 N=5`, { jump, label, cleared, today: await val(), local });

  if (z === 0) {
    await tap('结束，2026/12/28');
    const all = await ax(), role = n => all.filter(x => x.label.startsWith(n)).at(-1)?.role, // 页面上平铺的那个也在 12 月，弹层里的排在后面
      hasClear = all.some(x => x.label === '清除');
    const roles = [role('2026 年 12 月 9 日'), role('2026 年 12 月 10 日'), role('2026 年 12 月 12 日'), role('2026 年 12 月 14 日')];
    await keys('PageDown', 'PageDown', 'PageDown', 'Enter'); // 翻不过 1 月 15 日（星期五）
    const max = await val();
    await tap('结束，2027/01/15'); await keys('PageUp', 'PageUp', 'ArrowRight', 'ArrowRight', 'Enter'); // 停在 12 日，星期六，不让选
    const off = await val(); await keys('Escape');
    check('上下限和不让选的日子：点不了，翻月也翻不过去，回车不收；显示格式能换，不许清空就没有清除', roles.join() === 'text,button,text,button' && !hasClear && max.includes('B=2027-01-15') && off.includes('B=2027-01-15'), { roles, hasClear, max, off });
    const bad = !!(await find('坏的，选择日期'));
    await keys('F2'); await tap('开始，1999-12-31');
    const sat = !!(await find('1999 年 12 月 31 日 星期五，已选')); await keys('ArrowRight', 'Enter');
    const dump = await d.cmd('dump');
    check('2026-02-30 这种假日期当成没选；外面改了值日历跟着走；跨年不出错', bad && sat && (await val()).startsWith('A=2000-01-01') && dump.rejects === 0 && d.err === '', { bad, sat, v: await val(), rejects: dump.rejects, err: d.err });
  }
  await d.quit();
}));

// 安卓返回键：有弹层时一次关一层，都关完了才交还给系统退到后台。以前不管开没开弹层，按返回都直接退出应用
{
  const k = launch(bin, ['--size', '420x600', js3]), at = async () => (await k.text()).find(x => x.startsWith('SHEET='));
  await k.cmd('start'); await k.cmd('wait 260');
  const seen = [];
  const back = async () => { const r = await k.cmd('key back+Escape'); await k.cmd('wait 260'); seen.push(`${await at()} 还给系统=${r.backs}`); };
  await back(); await back();
  await k.cmd('axpress 再问一句'); await k.cmd('wait 260'); seen.push(await at()); await back();
  await k.cmd('focus 0'); const typing = (await k.cmd('key F9')).field > 0; await back();
  const esc = (await k.cmd('key Escape')).backs; // 接了键盘时按 Esc 不该退出应用
  check('安卓返回键：弹层开着先关弹层，没有弹层才退到后台；普通 Esc 不受影响',
    seen.join() === ['SHEET=false ASK=false 还给系统=0', 'SHEET=false ASK=false 还给系统=1', 'SHEET=false ASK=true', 'SHEET=false ASK=false 还给系统=1', 'SHEET=false ASK=false 还给系统=2'].join() && typing && esc === 2, { seen, typing, esc });
}

// 进度条和滑块的填充要按比例。以前不管多少都画成一半
{
  const k = launch(bin, ['--size', '420x200', js4]), seen = [];
  await k.cmd('start'); await k.cmd('wait 40');
  for (let v = 0; v <= 100; v += 20) {
    const fills = (await k.cmd('tree')).nodes.filter(n => n[8] === '2563ebff').map(n => Math.round(n[5])); // 两条填充都是主色
    seen.push(fills);
    await k.cmd('key F1'); await k.cmd('wait 30');
  }
  const full = seen.at(-1);
  check('进度条和滑块的填充宽度跟着数值走', seen[0].length === 0 && full.length === 2 && seen.slice(1).every((f, i) => f.every((w, n) => Math.abs(w / full[n] - (i + 1) / 5) < 0.01)), seen);
}
finish();
