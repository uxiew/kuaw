import { createApp } from '@kuaw/vue';
import { defineComponent, h, nextTick, shallowRef } from 'vue';
import { RowH } from './rowH.ts';
import RowSfc from './RowSfc.vue';
// 这几个由 run.mjs 现编现拷，仓库里没有
import { kuavWrapper } from './gen/vue.ts';
import * as rt from './gen/runtime.mjs';
import { mountKList, mountKNested, mountKRow } from './gen/index.mjs';

const wrap = kuavWrapper(rt), KRow = wrap(mountKRow, 'KRow'), KList = wrap(mountKList, 'KList'), KNested = wrap(mountKNested, 'KNested');
interface Row { id: number; title: string; sub: string; tag: string; on: boolean; letter: string }
const N = 200, ROUNDS = 15, mk = (v: number): Row[] => Array.from({ length: N }, (_, id) => ({ id, title: `应用 ${id} v${v}`, sub: `com.example.app${id}`, tag: '工作', on: id % 3 === 0, letter: 'A' }));
const which = shallowRef(''), rows = shallowRef<Row[]>([]);
const each = (C: any) => () => rows.value.map(r => h(C, { key: r.id, title: r.title, sub: r.sub, tag: r.tag, on: r.on, letter: r.letter }));
const FORMS: Record<string, () => any> = { '手写 h()': each(RowH), 'Vue 单文件': each(RowSfc), 'Vue 里逐行包 kuav': each(KRow), 'kuav 列表套 kuav 行': () => h(KNested, { rows: rows.value }), 'kuav 整个列表': () => h(KList, { rows: rows.value }) };
createApp(defineComponent(() => () => h('view', { class: 'col grow' }, which.value ? FORMS[which.value]!() : []))).mount();
const K = (globalThis as any).kuaw, raw = K.submit; let bytes = 0; try { K.submit = (b: any, n: number) => { bytes += n; return raw.call(K, b, n); }; } catch {}
const settle = async () => { await nextTick(); for (let i = 0; i < 6; i++) await Promise.resolve(); };
const sleep = (ms: number) => new Promise(r => setTimeout(r, ms));
const med = (a: number[]) => [...a].sort((x, y) => x - y)[a.length >> 1]!;
async function time(f: () => void): Promise<[number, number]> { bytes = 0; const t = performance.now(); f(); await settle(); const d = performance.now() - t; await sleep(4); return [d, bytes]; }
async function main() {
  await sleep(300);
  const out: Record<string, Record<string, number[][]>> = {};
  for (let r = 0; r < ROUNDS; r++) for (const f of Object.keys(FORMS)) { // 交替着跑，机器忙闲对每种都一样
    const o = (out[f] ??= { 装上: [], 改一行: [], 全改: [], 不变: [], 拆掉: [] });
    rows.value = mk(0);
    o.装上!.push(await time(() => { which.value = f; }));
    o.改一行!.push(await time(() => { const c = [...rows.value]; c[7] = { ...c[7]!, on: !c[7]!.on, title: `改 ${r}` }; rows.value = c; }));
    o.全改!.push(await time(() => { rows.value = mk(r + 1); }));
    o.不变!.push(await time(() => { rows.value = [...rows.value]; }));
    o.拆掉!.push(await time(() => { which.value = ''; }));
  }
  for (const [f, o] of Object.entries(out)) console.log(`BENCH ${f} ` + Object.entries(o).map(([k, v]) => `${k} ${med(v.map(x => x[0]!)).toFixed(2)}ms/${(med(v.map(x => x[1]!)) / 1024).toFixed(1)}KB`).join(' | '));
  console.log('BENCH done');
}
void main();
