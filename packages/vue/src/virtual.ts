// 双层虚拟化组件：插槽型 <VirtualList> 与 C 微内核主线程零白屏托管的万行级数据表 <VirtualTable>。
import {
  computed, defineComponent, h, onBeforeUnmount, shallowRef, watch,
  type DefineSetupFnComponent, type PropType, type SlotsType, type VNode,
} from '@vue/runtime-core';
import { alloc, batch, f, FLAG, hold, KIND, OP, release, sidOf, SLOT, type StyleProps } from '@kuaw/runtime';
import type { HostNode } from './renderer.ts';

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
      for (let s = 0; s < m; s++) {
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
  /** 这一格的样式类，叠加在 class 上（如异常状态码标红） */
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
  onRowClick?: (index: number, row: NoInfer<T>) => void;
  onRowContext?: (index: number, row: NoInfer<T>, pos: { x: number; y: number }) => void;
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

const SLOTS = 256;
const FIRST = 500;
const CHUNK = 2000;
let blueprints = 0;
const bpOf = new Map<string, number>();

export const VirtualTable = defineComponent({
  name: 'VirtualTable',
  props: ['columns', 'rows', 'rowHeight', 'rowClass', 'selected', 'selectedClass', 'onRowClick', 'onRowContext'] as any,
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
        if (batch.size > 1 << 23) batch.commit();
      }
    }
    let rest: [number, number] | null = null, timer: any;
    function later(from: number, to: number) {
      rest = [from, to];
      timer = setTimeout(() => { const [a, b] = rest!; rest = null; send(a, data.slice(a, b)); }, 0);
    }
    const resize = (n: number) => { if (el?.id) batch.op(OP.VLIST, el.id, n, rh()); };
    function setRows(rows: readonly any[]) {
      const old = rest ? data.slice(0, rest[0]) : data;
      if (rest) { clearTimeout(timer); rest = null; }
      const was = data.length;
      data = rows.slice();
      if (was !== data.length) resize(data.length);
      for (let i = 0; i < data.length;) {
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
      send(0, data.slice(0, FIRST));
      if (data.length > FIRST) later(FIRST, data.length);
    }
    onBeforeUnmount(() => { clearTimeout(timer); rest = null; const b = base; base = 0; el = null; if (b) Promise.resolve().then(() => release(b, SLOTS * bn)); });
    watch(() => p.rows, r => { if (r && el) setRows(r); });
    watch(() => p.selected, (now, was) => { for (const i of [was, now]) if (i !== undefined && i >= 0 && i < data.length) send(i, [data[i]]); });
    return () => h('vlist', {
      ref: attach as any,
      class: 'grow',
      onRow: (i: number) => { if (i < data.length) p.onRowClick?.(i, data[i]); },
      onRowContext: p.onRowContext ? (i: number, pos: { x: number; y: number }) => { if (i < data.length) p.onRowContext?.(i, data[i], pos); } : undefined,
    });
  },
}) as unknown as <T>(props: VirtualTableProps<T> & { ref?: any }) => VNode & { __ctx?: { props: VirtualTableProps<T> & { ref?: any }; expose(e: VirtualTableHandle<T>): void } };

export type { DefineSetupFnComponent };
