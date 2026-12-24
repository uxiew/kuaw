// 双层虚拟化组件：插槽型 <VirtualList> 与 C 微内核主线程零白屏托管的万行级数据表 <VirtualTable>（内置同步表头、三态列排序与 120Hz 零泄漏拖拽列宽）。
import {
  computed, defineComponent, h, onBeforeUnmount, ref, shallowRef, watch,
  type DefineSetupFnComponent, type PropType, type SlotsType, type VNode,
} from '@vue/runtime-core';
import { alloc, allocMutableSid, batch, f, FLAG, hold, KIND, OP, release, sidOf, SLOT, updateMutableSid, type StyleProps } from '@kuaw/runtime';
import type { ClickEvent, DragEvent } from './primitives.ts';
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

export type SortOrder = 'asc' | 'desc' | null;
export interface SortState {
  /** 当前排序列下标（未激活排序时为 -1） */
  readonly column: number;
  readonly key?: string;
  readonly order: SortOrder;
}

export interface Column<T> {
  /** 列标题（任一列提供 title 时，VirtualTable 自动渲染与数据列宽实时同步的内置表头栏） */
  title?: string;
  /** 表头文字附加样式类（默认自动继承列上的 text-right / text-center 对齐） */
  headerClass?: string;
  /** 取哪个字段；要加工就用 text */
  key?: keyof T & string;
  text?: (row: T, index: number) => string;
  /** 初始列宽（DIP）；不写就自动伸缩填满剩余空间（grow） */
  width?: number;
  /** 拖拽调整列宽时的最小宽度（默认 40 DIP） */
  minWidth?: number;
  /** 拖拽调整列宽时的最大宽度（默认 640 DIP） */
  maxWidth?: number;
  /** 是否允许拖拽表头列右侧手柄实时调整列宽（原地更新 sid，2 万行表 0 行数据重传） */
  resizable?: boolean;
  /** 是否支持点击表头三态排序（asc ↑ → desc ↓ → null 恢复原序），支持传入自定义比较函数 */
  sortable?: boolean | ((a: T, b: T) => number);
  class?: string;
  /** 这一格的样式类，叠加在 class 上（如异常状态码标红） */
  cellClass?: (row: T, index: number) => string | undefined;
}

export interface VirtualTableProps<T> {
  columns: Column<T>[];
  /** 整表数据。换成新数组时逐行比对，只重发变了的行；高频追加请用 ref 上的 appendRows */
  rows?: readonly T[];
  rowHeight?: number;
  headerHeight?: number;
  headerClass?: string;
  rowClass?: string;
  selected?: number;
  selectedClass?: string;
  onRowClick?: (index: number, row: NoInfer<T>) => void;
  onRowContext?: (index: number, row: NoInfer<T>, pos: { x: number; y: number }) => void;
  onSortChange?: (state: SortState) => void;
  onColumnResize?: (column: number, width: number) => void;
  class?: any;
  style?: StyleProps;
}

export interface VirtualTableHandle<T> {
  setRows(rows: readonly T[]): void;
  appendRows(rows: readonly T[]): void;
  updateRows(start: number, rows: readonly T[]): void;
  scrollTo(index: number): void;
  /** 读取当前视觉行号（含排序后视图）对应的数据项 */
  rowAt(index: number): NoInfer<T> | undefined;
  /** 编程式设置列排序状态 */
  sortBy(column: number, order: SortOrder): void;
  /** 编程式调整指定定宽列的宽度（DIP） */
  setColumnWidth(column: number, width: number): void;
  /** 读取指定列当前宽度（自适应列返回 0） */
  columnWidth(column: number): number;
  readonly length: number;
}

const SLOTS = 256;
const FIRST = 500;
const CHUNK = 2000;
const NUM_UNIT_RE = /^\s*-?\d+(?:\.\d+)?(?:\s*(?:ms|s|%|b|kb|mb|gb))?\s*$/i;
let blueprints = 0;
const bpOf = new Map<string, number>();

function defaultCompare<T>(col: Column<T>, a: T, b: T): number {
  if (col.key) {
    const va = (a as any)?.[col.key], vb = (b as any)?.[col.key];
    if (typeof va === 'number' && typeof vb === 'number') return va - vb;
  }
  const sa = col.text ? col.text(a, 0) : String((a as any)?.[col.key!] ?? '');
  const sb = col.text ? col.text(b, 0) : String((b as any)?.[col.key!] ?? '');
  if (NUM_UNIT_RE.test(sa) && NUM_UNIT_RE.test(sb)) {
    const na = parseFloat(sa), nb = parseFloat(sb);
    if (Number.isFinite(na) && Number.isFinite(nb)) return na - nb;
  }
  return sa < sb ? -1 : sa > sb ? 1 : 0;
}

function headerAlignOf(cls?: string): string {
  if (!cls) return '';
  if (/\btext-right\b/.test(cls)) return 'text-right';
  if (/\btext-center\b/.test(cls)) return 'text-center';
  return '';
}

export const VirtualTable = defineComponent({
  name: 'VirtualTable',
  props: [
    'columns', 'rows', 'rowHeight', 'headerHeight', 'headerClass', 'rowClass',
    'selected', 'selectedClass', 'onRowClick', 'onRowContext', 'onSortChange', 'onColumnResize',
  ] as any,
  setup(p: VirtualTableProps<any>, { expose }: any) {
    let el: HostNode | null = null, base = 0, rawData: any[] = [], data: any[] = [];
    const rh = () => p.rowHeight ?? 26, cols = p.columns, bn = cols.length + 1;
    const hasHeader = cols.some(c => c.title !== undefined);
    const hasResizable = cols.some(c => c.resizable && (c.width ?? 0) > 0);
    const widths = ref<number[]>(cols.map(c => (c.width && c.width > 0 ? Math.round(c.width) : 0)));
    const sortCol = shallowRef(-1);
    const sortOrder = shallowRef<SortOrder>(null);
    const dragOriginW = new Map<number, number>();

    const sid = (a: string, b?: string) => sidOf(a, b);
    const cellSpec = (k: number, w = widths.value[k] ?? 0) => `ellipsis ${w > 0 ? `w-${w}` : 'grow'} ${cols[k]!.class ?? ''}`;
    const rowBase = `row items-center h-${rh()} px-8 gap-8 ${p.rowClass ?? ''}`;
    const pinned = new Set<number>(), pin = (s: number) => { if (!pinned.has(s)) { hold(s); pinned.add(s); } return s; };

    const colSids: number[] = [];
    const extraMutable: Map<string, number>[] = cols.map(() => new Map());

    function cellExtraSid(k: number, extra: string): number {
      const c = cols[k]!;
      if (hasResizable && c.resizable && (widths.value[k] ?? 0) > 0) {
        let m = extraMutable[k]!.get(extra);
        if (m === undefined) {
          m = allocMutableSid(cellSpec(k), extra);
          extraMutable[k]!.set(extra, m);
        }
        return m;
      }
      return pin(sid(cellSpec(k), extra));
    }

    function computeView(src: readonly any[]): any[] {
      const sc = sortCol.value, ord = sortOrder.value;
      if (sc < 0 || sc >= cols.length || !ord || src.length <= 1) return src.slice();
      const col = cols[sc]!;
      if (!col.sortable) return src.slice();
      const cmp = typeof col.sortable === 'function' ? col.sortable : (a: any, b: any) => defaultCompare(col, a, b);
      const dir = ord === 'asc' ? 1 : -1;
      return src
        .map((item, idx) => ({ item, idx }))
        .sort((a, b) => {
          const d = cmp(a.item, b.item) * dir;
          return d !== 0 ? d : a.idx - b.idx;
        })
        .map(x => x.item);
    }

    function send(start: number, rows: readonly any[]) {
      if (!el?.id) return;
      for (let o = 0; o < rows.length; o += CHUNK) {
        const part = rows.slice(o, o + CHUNK), w: (number | string)[] = [el.id, start + o, part.length, cols.length];
        for (let i = 0; i < part.length; i++) {
          const r = part[i], at = start + o + i;
          w.push(at === p.selected ? pin(sid(rowBase, p.selectedClass ?? 'bg-#5b9bff40')) : 0);
          for (let k = 0; k < cols.length; k++) {
            const c = cols[k]!, extra = c.cellClass?.(r, at);
            w.push(c.text ? c.text(r, at) : String(r[c.key!] ?? ''), extra ? cellExtraSid(k, extra) : 0);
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
    function applyView(nextView: any[]) {
      const old = rest ? data.slice(0, rest[0]) : data;
      if (rest) { clearTimeout(timer); rest = null; }
      const was = data.length;
      data = nextView;
      if (was !== data.length) resize(data.length);
      for (let i = 0; i < data.length;) {
        if (data[i] === old[i]) { i++; continue; }
        let j = i + 1;
        while (j < data.length && data[j] !== old[j]) j++;
        send(i, data.slice(i, j));
        i = j;
      }
    }
    function setRows(rows: readonly any[]) {
      rawData = rows.slice();
      applyView(computeView(rawData));
    }

    function setColumnWidth(k: number, rawW: number) {
      const c = cols[k];
      if (!c || !(widths.value[k] ?? 0)) return;
      const minW = Math.max(24, c.minWidth ?? 40);
      const maxW = Math.max(minW, c.maxWidth ?? 640);
      const nextW = Math.round(Math.min(maxW, Math.max(minW, rawW)));
      if (nextW === widths.value[k]) return;
      const nextArr = widths.value.slice();
      nextArr[k] = nextW;
      widths.value = nextArr;
      if (hasResizable && c.resizable && colSids[k] !== undefined) {
        const spec = cellSpec(k, nextW);
        updateMutableSid(colSids[k]!, spec);
        for (const [extra, esid] of extraMutable[k]!) updateMutableSid(esid, spec, extra);
      }
      p.onColumnResize?.(k, nextW);
    }

    function sortBy(k: number, order: SortOrder) {
      if (k < 0 || k >= cols.length || !order || !cols[k]?.sortable) {
        sortCol.value = -1;
        sortOrder.value = null;
      } else {
        sortCol.value = k;
        sortOrder.value = order;
      }
      if (el) applyView(computeView(rawData));
      p.onSortChange?.({
        column: sortCol.value,
        key: sortCol.value >= 0 ? cols[sortCol.value]?.key : undefined,
        order: sortOrder.value,
      });
    }

    function toggleSort(k: number) {
      if (!cols[k]?.sortable) return;
      if (sortCol.value !== k) return sortBy(k, 'asc');
      if (sortOrder.value === 'asc') return sortBy(k, 'desc');
      sortBy(-1, null);
    }

    function onColDrag(k: number, e: DragEvent) {
      if (e.phase === 0) {
        dragOriginW.set(k, widths.value[k] ?? cols[k]?.width ?? 80);
        return;
      }
      const w0 = dragOriginW.get(k) ?? widths.value[k] ?? 80;
      setColumnWidth(k, w0 + e.dx);
      if (e.phase === 2) dragOriginW.delete(k);
    }

    const api: VirtualTableHandle<any> = {
      setRows,
      appendRows(rows) {
        for (const r of rows) rawData.push(r);
        if (sortCol.value >= 0 && sortOrder.value) {
          applyView(computeView(rawData));
          return;
        }
        const at = data.length;
        for (const r of rows) data.push(r);
        resize(data.length);
        send(at, rows);
      },
      updateRows(start, rows) {
        rows = rows.slice(0, Math.max(0, rawData.length - start));
        for (let i = 0; i < rows.length; i++) rawData[start + i] = rows[i];
        if (sortCol.value >= 0 && sortOrder.value) {
          applyView(computeView(rawData));
          return;
        }
        for (let i = 0; i < rows.length; i++) data[start + i] = rows[i];
        send(start, rows);
      },
      scrollTo(index) { if (el?.id) batch.op(OP.SCROLL, el.id, f(Math.max(0, index * rh()))); },
      rowAt(index) { return index >= 0 && index < data.length ? data[index] : undefined; },
      sortBy,
      setColumnWidth,
      columnWidth(k) { return widths.value[k] ?? 0; },
      get length() { return data.length; },
    };
    expose(api);

    function attach(n: HostNode | null) {
      if (!n || el === n) return;
      el = n;
      const rSid = pin(sid(rowBase));
      for (let k = 0; k < cols.length; k++) {
        const c = cols[k]!;
        colSids[k] = hasResizable && c.resizable && (widths.value[k] ?? 0) > 0
          ? allocMutableSid(cellSpec(k))
          : pin(sid(cellSpec(k)));
      }
      let bp: number | undefined;
      if (hasResizable && blueprints <= 255) {
        bp = blueprints++;
        batch.words(OP.DEFBP, [bp, bn, KIND.BOX, 0, rSid | FLAG.CLICK, 0, 0, 0, ...colSids.flatMap(cs => [KIND.TEXT, 0, cs, SLOT.TEXT, 0, 0])]);
      } else {
        const key = [rSid, ...colSids].join();
        bp = bpOf.get(key);
        if (bp === undefined) {
          if (blueprints > 255) throw Error('不同列结构的 VirtualTable 超过 256 种');
          bpOf.set(key, (bp = blueprints++));
          batch.words(OP.DEFBP, [bp, bn, KIND.BOX, 0, rSid | FLAG.CLICK, 0, 0, 0, ...colSids.flatMap(cs => [KIND.TEXT, 0, cs, SLOT.TEXT, 0, 0])]);
        }
      }
      resize(0);
      batch.words(OP.VDATA, [n.id, bp, (base = alloc(SLOTS * bn)), SLOTS]);
      rawData = (p.rows ?? rawData).slice();
      data = computeView(rawData);
      resize(data.length);
      send(0, data.slice(0, FIRST));
      if (data.length > FIRST) later(FIRST, data.length);
    }
    onBeforeUnmount(() => { clearTimeout(timer); rest = null; const b = base; base = 0; el = null; if (b) Promise.resolve().then(() => release(b, SLOTS * bn)); });
    watch(() => p.rows, r => { if (r && el) setRows(r); });
    watch(() => p.selected, (now, was) => { for (const i of [was, now]) if (i !== undefined && i >= 0 && i < data.length) send(i, [data[i]]); });
    return () => {
      const vlist = h('vlist', {
        ref: attach as any,
        class: 'grow',
        onRow: (i: number) => { if (i < data.length) p.onRowClick?.(i, data[i]); },
        onRowContext: p.onRowContext ? (i: number, pos: { x: number; y: number }) => { if (i < data.length) p.onRowContext?.(i, data[i], pos); } : undefined,
      });
      if (!hasHeader) return vlist;
      const hh = p.headerHeight ?? 28;
      const ws = widths.value;
      const headerCells = cols.map((c, k) => {
        const w = ws[k] ?? 0;
        const isSorted = sortCol.value === k && !!sortOrder.value;
        const align = headerAlignOf(c.class);
        const txtCls = `grow ellipsis text-12 bold ${isSorted ? 'text-accent' : 'text-muted'} ${align} ${c.headerClass ?? ''}`;
        return h('view', {
          key: k,
          class: `row items-center h-${hh} ${w > 0 ? '' : 'grow'} ${c.sortable ? 'rounded-4' : ''}`,
          style: w > 0 ? { width: w } : undefined,
          hoverClass: c.sortable ? 'bg-panel' : undefined,
          onClick: c.sortable ? () => toggleSort(k) : undefined,
        }, [
          isSorted && align === 'text-right'
            ? h('text', { class: 'text-11 text-accent bold', ariaHidden: true }, sortOrder.value === 'asc' ? '↑' : '↓')
            : null,
          h('text', { class: txtCls }, c.title ?? ''),
          isSorted && align !== 'text-right'
            ? h('text', { class: 'text-11 text-accent bold', ariaHidden: true }, sortOrder.value === 'asc' ? '↑' : '↓')
            : null,
          c.resizable && w > 0
            ? h('view', { floating: true, class: 'row justify-end items-center', ariaHidden: true }, [
                h('view', {
                  class: 'w-6 h-18 rounded-2',
                  hoverClass: 'bg-accent',
                  ariaHidden: true,
                  onDrag: (e: DragEvent) => onColDrag(k, e),
                  onClick: (e: ClickEvent) => e.stopPropagation(),
                }),
              ])
            : null,
        ]);
      });
      return h('view', { class: 'col grow' }, [
        h('view', { class: `row items-center h-${hh} px-8 gap-8 bg-control ${p.headerClass ?? ''}` }, headerCells),
        vlist,
      ]);
    };
  },
}) as unknown as <T>(props: VirtualTableProps<T> & { ref?: any }) => VNode & { __ctx?: { props: VirtualTableProps<T> & { ref?: any }; expose(e: VirtualTableHandle<T>): void } };

export type { DefineSetupFnComponent };
