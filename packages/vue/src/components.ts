// 内置组件。View / Text / Button / Input 就是原生标签，没有组件开销；两个列表是普通 Vue 组件。
import { computed, defineComponent, h, onBeforeUnmount, shallowRef, watch, type DefineSetupFnComponent, type FunctionalComponent, type PropType, type SlotsType, type VNodeChild } from '@vue/runtime-core';
import { alloc, batch, f, FLAG, hold, KIND, OP, release, sidOf, SLOT, type StyleProps } from '@kuaw/runtime';
import type { HostNode } from './renderer.ts';

export interface BaseProps { class?: any; style?: StyleProps; onClick?: (e: ClickEvent) => void }
export interface ClickEvent { type: 'click'; stopPropagation(): void }
export interface ViewProps extends BaseProps {}
export interface TextProps extends BaseProps {}
export interface ButtonProps extends BaseProps {}
export interface InputProps extends Omit<BaseProps, 'onClick'> {
  /** v-model，或 .tsx 里的 modelValue + onUpdate:modelValue */
  modelValue?: string;
  'onUpdate:modelValue'?: (v: string) => void;
  /** 简写：value + onInput，和上面是同一套防吞字逻辑 */
  value?: string;
  onInput?: (v: string) => void;
}
type Native<P> = FunctionalComponent<P, {}, { default?: () => VNodeChild }>;
export const View = 'view' as unknown as Native<ViewProps>;
export const Text = 'text' as unknown as Native<TextProps>;
export const Button = 'button' as unknown as Native<ButtonProps>;
export const Input = 'input' as unknown as FunctionalComponent<InputProps, { 'update:modelValue': (v: string) => void; input: (v: string) => void }>;

/** 行里能放任意组件的列表。只渲染看得见的行，槽位循环使用；业务卡住时快速滚动可能短暂露白 */
export const VirtualList = defineComponent({
  name: 'VirtualList',
  props: { items: { type: Array as PropType<readonly any[]>, required: true }, rowHeight: { type: Number, required: true }, overscan: { type: Number, default: 8 } },
  slots: Object as SlotsType<{ default: { item: any; index: number } }>,
  setup(p, { slots }) {
    const first = shallowRef(0), count = shallowRef(0);
    const n = computed(() => Math.min(count.value + p.overscan * 2, p.items.length));
    const top = computed(() => Math.max(0, Math.min(first.value - p.overscan, p.items.length - n.value)));
    const range = (a: number, c: number) => { first.value = a; count.value = c; };
    return () => {
      const rows = [], m = n.value, t = top.value;
      for (let s = 0; s < m; s++) { // 槽位按"行号 % 槽位数"复用，滚一行只改一个槽位
        const index = t + (((s - t) % m) + m) % m;
        rows.push(h('view', { key: s, class: `row items-center h-${p.rowHeight}`, index }, slots.default?.({ item: p.items[index], index })));
      }
      return h('vlist', { class: 'grow', total: p.items.length, row: p.rowHeight, onRange: range }, rows);
    };
  },
});

export interface Column<T> {
  /** 取哪个字段；要加工就用 text */
  key?: keyof T & string;
  text?: (row: T, index: number) => string;
  /** 宽度，像素；不写就占满剩下的 */
  width?: number;
  class?: string;
  /** 这一格的样式类，叠加在 class 上。比如出错的状态码标红 */
  cellClass?: (row: T, index: number) => string | undefined;
}
export interface VirtualTableProps<T> {
  columns: Column<T>[];
  /** 整表数据。换成新数组时逐行比对，只重发变了的行；高频追加请用 ref 上的 appendRows */
  rows?: readonly T[];
  rowHeight?: number;
  rowClass?: string;
  selected?: number;
  selectedClass?: string;
  onRowClick?: (index: number, row: T) => void;
  class?: any;
  style?: StyleProps;
}
export interface VirtualTableHandle<T> {
  setRows(rows: readonly T[]): void;
  appendRows(rows: readonly T[]): void;
  updateRows(start: number, rows: readonly T[]): void;
  scrollTo(index: number): void;
  readonly length: number;
}
const SLOTS = 256; // 视口最多多少行；每行 26 像素时够 6600 像素高
/** 首帧只带这么多行，其余等界面出来再补 */
const FIRST = 500;
const CHUNK = 2000;
let blueprints = 0;
const bpOf = new Map<string, number>();

/** 数据归 C 管的大表：滚动时由主线程直接换行，业务卡住、甚至停在断点上也不白屏。单元格只能是文字 */
export const VirtualTable = defineComponent({
  name: 'VirtualTable',
  props: ['columns', 'rows', 'rowHeight', 'rowClass', 'selected', 'selectedClass', 'onRowClick'] as any,
  setup(p: VirtualTableProps<any>, { expose }: any) {
    let el: HostNode | null = null, base = 0, data: any[] = [];
    const rh = () => p.rowHeight ?? 26, cols = p.columns, bn = cols.length + 1;
    const cellBase = cols.map(c => `ellipsis ${c.width ? `w-${c.width}` : 'grow'} ${c.class ?? ''}`), sid = (a: string, b?: string) => sidOf(a, b);
    const rowBase = `row items-center h-${rh()} px-8 gap-8 ${p.rowClass ?? ''}`;
    const pinned = new Set<number>(), pin = (s: number) => { if (!pinned.has(s)) { hold(s); pinned.add(s); } return s; };

    function send(start: number, rows: readonly any[]) {
      if (!el?.id) return;
      for (let o = 0; o < rows.length; o += CHUNK) {
        const part = rows.slice(o, o + CHUNK), w: (number | string)[] = [el.id, start + o, part.length, cols.length];
        for (let i = 0; i < part.length; i++) {
          const r = part[i], at = start + o + i;
          w.push(at === p.selected ? pin(sid(rowBase, p.selectedClass ?? 'bg-#5b9bff40')) : 0);
          for (let k = 0; k < cols.length; k++) {
            const c = cols[k]!, extra = c.cellClass?.(r, at);
            w.push(c.text ? c.text(r, at) : String(r[c.key!] ?? ''), extra ? pin(sid(cellBase[k]!, extra)) : 0);
          }
        }
        batch.words(OP.ROWS, w);
        if (batch.size > 1 << 23) batch.commit(); // 平时整批一起生效；几十万行才拆开，免得主线程解一帧停太久
      }
    }
    /** 首帧没带上的行 [from, to)。发的时候才取数据，所以中途改过的行也是对的 */
    let rest: [number, number] | null = null, timer: any;
    function later(from: number, to: number) {
      rest = [from, to];
      timer = setTimeout(() => { const [a, b] = rest!; rest = null; send(a, data.slice(a, b)); }, 0);
    }
    const resize = (n: number) => { if (el?.id) batch.op(OP.VLIST, el.id, n, rh()); };
    function setRows(rows: readonly any[]) {
      const old = rest ? data.slice(0, rest[0]) : data; // 还没补完就换数据：没补的部分当作没发过
      if (rest) { clearTimeout(timer); rest = null; }
      const was = data.length;
      data = rows.slice();
      if (was !== data.length) resize(data.length);
      for (let i = 0; i < data.length;) { // 只发变了的几段
        if (data[i] === old[i]) { i++; continue; }
        let j = i + 1;
        while (j < data.length && data[j] !== old[j]) j++;
        send(i, data.slice(i, j));
        i = j;
      }
    }
    const api: VirtualTableHandle<any> = {
      setRows,
      appendRows(rows) { const at = data.length; for (const r of rows) data.push(r); resize(data.length); send(at, rows); },
      updateRows(start, rows) { rows = rows.slice(0, Math.max(0, data.length - start)); for (let i = 0; i < rows.length; i++) data[start + i] = rows[i]; send(start, rows); },
      scrollTo(index) { if (el?.id) batch.op(OP.SCROLL, el.id, f(Math.max(0, index * rh()))); },
      get length() { return data.length; },
    };
    expose(api);

    function attach(n: HostNode | null) {
      if (!n || el === n) return;
      el = n;
      // 列一样的表共用一份蓝图；C 端蓝图定义后不能改，总数 256
      const key = [pin(sid(rowBase)), ...cellBase.map(c => pin(sid(c)))].join();
      let bp = bpOf.get(key);
      if (bp === undefined) {
        if (blueprints > 255) throw Error('不同列结构的 VirtualTable 超过 256 种');
        bpOf.set(key, (bp = blueprints++));
        batch.words(OP.DEFBP, [bp, bn, KIND.BOX, 0, sid(rowBase) | FLAG.CLICK, 0, 0, 0, ...cellBase.flatMap(c => [KIND.TEXT, 0, sid(c), SLOT.TEXT, 0, 0])]);
      }
      resize(0);
      batch.words(OP.VDATA, [n.id, bp, (base = alloc(SLOTS * bn)), SLOTS]);
      data = (p.rows ?? data).slice();
      resize(data.length);
      send(0, data.slice(0, FIRST)); // 这时外层还没挂到窗口上，提前提交会让第一帧是空白
      if (data.length > FIRST) later(FIRST, data.length);
    }
    onBeforeUnmount(() => { clearTimeout(timer); rest = null; const b = base; base = 0; el = null; if (b) Promise.resolve().then(() => release(b, SLOTS * bn)); }); // 等列表节点删掉之后，编号才能给别人用
    watch(() => p.rows, r => { if (r && el) setRows(r); });
    watch(() => p.selected, (now, was) => { for (const i of [was, now]) if (i !== undefined && i >= 0 && i < data.length) send(i, [data[i]]); });
    return () => h('vlist', { ref: attach as any, class: 'grow', onRow: (i: number) => { if (i < data.length) p.onRowClick?.(i, data[i]); } });
  },
}) as unknown as <T>(props: VirtualTableProps<T> & { ref?: any }) => any;
export type { DefineSetupFnComponent };
