// <VirtualTable> C 微内核主线程零白屏托管的万行级数据表格组件
// （内置同步表头、三态列排序、120Hz 零泄漏拖拽列宽、首尾冻结列与 0 行数据重传横向平移、多行选择及 RFC 4180 CSV/TSV 导出）。
import {
  defineComponent, h, onBeforeUnmount, ref, shallowRef, watch,
  type VNode,
} from '@vue/runtime-core';
import {
  alloc, allocBlueprintId, allocMutableSid, batch, clipboard, f, FLAG, hold, KIND, OP, release, sidOf, SLOT, updateMutableSid,
  type StyleProps,
} from '@kuaw/runtime';
import type { ClickEvent, DragEvent, PointerModifiers } from '../primitives.ts';
import type { HostNode } from '../renderer.ts';
import { serializeDelimitedRows, type DelimitedExportOptions, type DelimitedFormat } from './delimited.ts';
import {
  acquireDedicatedBlueprint, CHUNK, COLLAPSED_STYLE, defaultCompare, EMPTY_MODS, FIRST, GAP_PX,
  getSharedBlueprint, headerAlignOf, recycleDedicatedBlueprint, setSharedBlueprint, SLOTS,
  type BpPart, type Column, type DedicatedBlueprint, type SortOrder, type SortState,
} from './pool.ts';

export interface VirtualTableProps<T> {
  columns: Column<T>[];
  /** 整表数据。换成新数组时逐行比对，只重发变了的行；高频追加请用 ref 上的 appendRows */
  rows?: readonly T[];
  rowHeight?: number;
  headerHeight?: number;
  headerClass?: string;
  rowClass?: string;
  /** 单行高亮索引（与 multiSelect 可同时工作） */
  selected?: number;
  /** 开启桌面级多行选择（Click 单选并设锚点、Shift+Click 连续区间选择、Cmd/Ctrl+Click 增删切换） */
  multiSelect?: boolean;
  /** 受控多行选中索引集合（视觉行号） */
  selectedRows?: readonly number[];
  'onUpdate:selectedRows'?: (rows: number[]) => void;
  onSelectionChange?: (rows: number[], items: NoInfer<T>[]) => void;
  selectedClass?: string;
  /** 非冻结中间列的起始水平列偏移（0 表示从首列显示，增大时原地折叠前序非冻结列，2 万行 0 行数据重传） */
  columnOffset?: number;
  'onUpdate:columnOffset'?: (offset: number) => void;
  onColumnOffsetChange?: (offset: number) => void;
  onRowClick?: (index: number, row: NoInfer<T>, mods: PointerModifiers) => void;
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
  /** 编程式设置列排序状态（column 为 columns 原始下标） */
  sortBy(column: number, order: SortOrder): void;
  /** 编程式调整指定定宽列的宽度（DIP） */
  setColumnWidth(column: number, width: number): void;
  /** 读取指定列当前宽度（自适应列返回 0） */
  columnWidth(column: number): number;
  /** 编程式设置非冻结列水平列偏移（0 行数据重传） */
  setColumnOffset(offset: number): void;
  /** 读取当前非冻结列水平列偏移 */
  columnOffset(): number;
  /** 读取当前升序排列的选中行视觉下标数组 */
  selectedIndices(): number[];
  /** 读取当前选中行对应的数据项数组（按视觉行升序） */
  selectedItems(): NoInfer<T>[];
  /** 编程式覆盖多行选中集 */
  setSelection(indices: readonly number[]): void;
  /** 全选当前视图全部行 */
  selectAll(): void;
  /** 清空多行选中集 */
  clearSelection(): void;
  /** 将当前选中行（或 allRows=true 时整表）格式化为 RFC 4180 CSV 或制表符安全的 TSV 文本 */
  formatDelimited(format?: DelimitedFormat, options?: DelimitedExportOptions): string;
  /** 将当前选中行格式化为 TSV/CSV 并直接写入系统原生剪贴板，返回导出的记录行数 */
  copySelection(format?: DelimitedFormat, options?: DelimitedExportOptions): Promise<number>;
  readonly length: number;
}

export const VirtualTable = defineComponent({
  name: 'VirtualTable',
  props: {
    columns: { type: Array, required: true },
    rows: Array,
    rowHeight: Number,
    headerHeight: Number,
    headerClass: String,
    rowClass: String,
    selected: Number,
    multiSelect: Boolean,
    selectedRows: Array,
    onSelectionChange: Function,
    selectedClass: String,
    columnOffset: Number,
    onColumnOffsetChange: Function,
    onRowClick: Function,
    onRowContext: Function,
    onSortChange: Function,
    onColumnResize: Function,
  } as any,
  emits: ['update:selectedRows', 'update:columnOffset'],
  setup(p: VirtualTableProps<any>, { expose, emit }: any) {
    let el: HostNode | null = null, base = 0, rawData: any[] = [], data: any[] = [];
    const rh = () => p.rowHeight ?? 26, cols = p.columns;
    const hasHeader = cols.some(c => c.title !== undefined);

    // 稳定划分 [左冻结列, 非冻结中间列, 右冻结列]，保留每列在 props.columns 中的原始下标
    const leftCols: number[] = [], centerCols: number[] = [], rightCols: number[] = [];
    for (let k = 0; k < cols.length; k++) {
      const pinSide = cols[k]!.pinned;
      if (pinSide === 'left') leftCols.push(k);
      else if (pinSide === 'right') rightCols.push(k);
      else centerCols.push(k);
    }
    const visualCols: number[] = [...leftCols, ...centerCols, ...rightCols];
    const centerPosOf = new Int32Array(cols.length).fill(-1);
    centerCols.forEach((origIdx, pos) => { centerPosOf[origIdx] = pos; });

    const hasLeftDivider = leftCols.length > 0 && (centerCols.length > 0 || rightCols.length > 0);
    const hasRightDivider = rightCols.length > 0 && centerCols.length > 0;
    const hasRightSpacer = rightCols.length > 0;
    const rawParts: Array<{ kind: 'col'; origIdx: number; centerPos: number } | { kind: 'div'; id: 'left' | 'right' } | { kind: 'spacer' }> = [];
    for (const k of leftCols) rawParts.push({ kind: 'col', origIdx: k, centerPos: -1 });
    if (hasLeftDivider) rawParts.push({ kind: 'div', id: 'left' });
    for (let pos = 0; pos < centerCols.length; pos++) rawParts.push({ kind: 'col', origIdx: centerCols[pos]!, centerPos: pos });
    if (hasRightSpacer) rawParts.push({ kind: 'spacer' });
    if (hasRightDivider) rawParts.push({ kind: 'div', id: 'right' });
    for (const k of rightCols) rawParts.push({ kind: 'col', origIdx: k, centerPos: -1 });

    const parts: BpPart[] = rawParts.map((pt, idx) => ({ ...pt, isLast: idx === rawParts.length - 1 }));
    const isLastByOrig = new Uint8Array(cols.length);
    for (const pt of parts) if (pt.kind === 'col' && pt.isLast) isLastByOrig[pt.origIdx] = 1;
    const bn = 1 + parts.length;

    const maxColOffset = Math.max(0, centerCols.length - 1);
    const clampOffset = (v: number) => Math.max(0, Math.min(maxColOffset, Math.trunc(Number.isFinite(v) ? v : 0)));
    const colOffset = shallowRef(clampOffset(p.columnOffset ?? 0));

    const canPanCols = centerCols.length > 1;
    const hasResizable = cols.some(c => c.resizable && (c.width ?? 0) > 0);
    const isMutableCol = (k: number) =>
      (hasResizable && !!cols[k]!.resizable && (widths.value[k] ?? 0) > 0) ||
      (canPanCols && centerPosOf[k]! >= 0 && centerPosOf[k]! < maxColOffset);
    let dedicatedBp = false, dedicated: { shape: string; use: DedicatedBlueprint } | null = null;

    const widths = ref<number[]>(cols.map(c => (c.width && c.width > 0 ? Math.round(c.width) : 0)));
    const sortCol = shallowRef(-1);
    const sortOrder = shallowRef<SortOrder>(null);
    const dragOriginW = new Map<number, number>();

    // 多行选中状态（O(1) Set 查询 + 差量行样式重发）
    const selectedSet = new Set<number>(
      (p.selectedRows ?? []).filter(i => Number.isInteger(i) && i >= 0),
    );
    let anchorIdx = p.selected !== undefined && p.selected >= 0 ? p.selected : -1;
    const selVersion = shallowRef(0);

    const sid = (a: string, b?: string, st?: StyleProps) => sidOf(a, b, st);
    const isColCollapsed = (k: number, off = colOffset.value) => {
      const pos = centerPosOf[k]!;
      return pos >= 0 && pos < off;
    };
    const cellSpec = (k: number, w = widths.value[k] ?? 0) => {
      const mr = isLastByOrig[k] ? '' : `mr-${GAP_PX}`;
      return `ellipsis ${w > 0 ? `w-${w}` : 'grow'} ${mr} ${cols[k]!.class ?? ''}`;
    };
    const cellStyleObj = (k: number, off = colOffset.value): StyleProps | undefined =>
      isColCollapsed(k, off) ? COLLAPSED_STYLE : undefined;
    const cellBaseFor = (k: number, w = widths.value[k] ?? 0, off = colOffset.value): string =>
      isColCollapsed(k, off) ? 'ellipsis' : cellSpec(k, w);

    // 使用子项 mr-8 替代容器 gap-8：常态下 border-box 坐标与 gap-8 逐像素完全一致，折叠前序非冻结列时 0 幽灵间距
    const rowBase = `row items-center h-${rh()} px-8 ${p.rowClass ?? ''}`;
    const pinnedSids = new Set<number>();
    const pin = (s: number) => { if (!pinnedSids.has(s)) { hold(s); pinnedSids.add(s); } return s; };

    let colSids: number[] = [];
    let spacerSid = 0;
    let extraMutable: Map<string, number>[] = cols.map(() => new Map());
    const needsRightSpacer = (off = colOffset.value) => {
      if (!hasRightSpacer) return false;
      for (let pos = off; pos < centerCols.length; pos++) {
        const k = centerCols[pos]!;
        if ((widths.value[k] ?? 0) <= 0) return false;
      }
      for (const k of leftCols) if ((widths.value[k] ?? 0) <= 0) return false;
      for (const k of rightCols) if ((widths.value[k] ?? 0) <= 0) return false;
      return true;
    };
    const refreshSpacerSid = () => {
      if (!dedicatedBp || !spacerSid) return;
      if (needsRightSpacer()) updateMutableSid(spacerSid, 'grow');
      else updateMutableSid(spacerSid, '', undefined, COLLAPSED_STYLE);
    };

    function cellExtraSid(k: number, extra: string): number {
      if (dedicatedBp && isMutableCol(k)) {
        let m = extraMutable[k]!.get(extra);
        if (m === undefined) {
          m = allocMutableSid(cellBaseFor(k), isColCollapsed(k) ? '' : extra, cellStyleObj(k));
          extraMutable[k]!.set(extra, m);
        }
        return m;
      }
      return pin(sid(cellBaseFor(k), isColCollapsed(k) ? '' : extra, cellStyleObj(k)));
    }

    function refreshMutableColSid(k: number) {
      if (!dedicatedBp || colSids[k] === undefined || !isMutableCol(k)) return;
      const baseSpec = cellBaseFor(k);
      const collapsed = isColCollapsed(k);
      const st = cellStyleObj(k);
      updateMutableSid(colSids[k]!, baseSpec, undefined, st);
      for (const [extra, esid] of extraMutable[k]!) {
        updateMutableSid(esid, baseSpec, collapsed ? '' : extra, st);
      }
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

    let paintedSelected = p.selected !== undefined && p.selected >= 0 ? p.selected : -1;
    const isRowHighlighted = (at: number) => selectedSet.has(at) || at === p.selected;

    function send(start: number, rows: readonly any[]) {
      if (!el?.id || !rows.length) return;
      const selSid = pin(sid(rowBase, p.selectedClass ?? 'bg-#5b9bff40'));
      for (let o = 0; o < rows.length; o += CHUNK) {
        const part = rows.slice(o, o + CHUNK), w: (number | string)[] = [el.id, start + o, part.length, cols.length];
        for (let i = 0; i < part.length; i++) {
          const r = part[i], at = start + o + i;
          w.push(isRowHighlighted(at) ? selSid : 0);
          for (let vk = 0; vk < visualCols.length; vk++) {
            const k = visualCols[vk]!;
            const c = cols[k]!, extra = c.cellClass?.(r, at);
            w.push(c.text ? c.text(r, at) : String(r[c.key!] ?? ''), extra ? cellExtraSid(k, extra) : 0);
          }
        }
        batch.words(OP.ROWS, w);
        if (batch.size > 1 << 23) batch.commit();
      }
    }

    function resendChangedIndices(indices: Iterable<number>) {
      if (!el?.id || !data.length) return;
      const limit = rest ? rest[0] : data.length;
      const sorted = Array.from(indices).filter(i => i >= 0 && i < limit).sort((a, b) => a - b);
      for (let p0 = 0; p0 < sorted.length;) {
        const start = sorted[p0]!;
        let end = start + 1;
        p0++;
        while (p0 < sorted.length && sorted[p0]! <= end) {
          if (sorted[p0]! === end) end++;
          p0++;
        }
        send(start, data.slice(start, end));
      }
    }

    function sortedSelectedIndices(): number[] {
      if (selectedSet.size > 0) {
        return Array.from(selectedSet).filter(i => i >= 0 && i < data.length).sort((a, b) => a - b);
      }
      if (p.selected !== undefined && p.selected >= 0 && p.selected < data.length) {
        return [p.selected];
      }
      return [];
    }

    function emitSelection() {
      selVersion.value++;
      const list = Array.from(selectedSet).filter(i => i >= 0 && i < data.length).sort((a, b) => a - b);
      emit('update:selectedRows', list);
      p.onSelectionChange?.(list, list.map(i => data[i]));
    }

    function commitSelection(nextIndices: Iterable<number>, notify = true) {
      const next = new Set<number>();
      for (const raw of nextIndices) {
        const idx = Math.trunc(raw);
        if (idx >= 0 && idx < data.length) next.add(idx);
      }
      const diff: number[] = [];
      for (const oldIdx of selectedSet) if (!next.has(oldIdx)) diff.push(oldIdx);
      for (const newIdx of next) if (!selectedSet.has(newIdx)) diff.push(newIdx);
      if (!diff.length) return;
      selectedSet.clear();
      for (const idx of next) selectedSet.add(idx);
      resendChangedIndices(diff);
      if (notify) emitSelection();
      else selVersion.value++;
    }

    let rest: [number, number] | null = null, timer: any;
    function later(from: number, to: number) {
      rest = [from, to];
      timer = setTimeout(() => { const [a, b] = rest!; rest = null; send(a, data.slice(a, b)); }, 0);
    }
    const resize = (n: number) => { if (el?.id) batch.op(OP.VLIST, el.id, n, rh()); };

    function applyView(nextView: any[], preserveSelectedObjects = false) {
      const old = rest ? data.slice(0, rest[0]) : data;
      const prevData = data;
      if (rest) { clearTimeout(timer); rest = null; }

      let selectionRemapped = false;
      const prevHighlighted = new Set<number>(selectedSet);
      if (selectedSet.size > 0) {
        if (preserveSelectedObjects && prevData.length === nextView.length) {
          const pickedObjects = new Set<any>();
          for (const idx of selectedSet) if (idx >= 0 && idx < prevData.length) pickedObjects.add(prevData[idx]);
          selectedSet.clear();
          for (let i = 0; i < nextView.length; i++) if (pickedObjects.has(nextView[i])) selectedSet.add(i);
          anchorIdx = selectedSet.size > 0 ? Math.min(...selectedSet) : -1;
          selectionRemapped = true;
        } else if (p.selectedRows === undefined) {
          for (const idx of Array.from(selectedSet)) {
            if (idx >= nextView.length) { selectedSet.delete(idx); selectionRemapped = true; }
          }
          if (anchorIdx >= nextView.length) anchorIdx = nextView.length - 1;
        }
      }

      const prevPaintedSel = paintedSelected;
      const curSel = p.selected !== undefined && p.selected >= 0 ? p.selected : -1;
      paintedSelected = curSel;
      const was = data.length;
      data = nextView;
      if (was !== data.length) resize(data.length);
      const isSameRow = (k: number) =>
        data[k] === old[k] &&
        (prevHighlighted.has(k) || k === prevPaintedSel) === (selectedSet.has(k) || k === curSel);
      for (let i = 0; i < data.length;) {
        if (isSameRow(i)) { i++; continue; }
        let j = i + 1;
        while (j < data.length && !isSameRow(j)) j++;
        send(i, data.slice(i, j));
        i = j;
      }
      if (selectionRemapped) emitSelection();
    }

    function setRows(rows: readonly any[]) {
      rawData = rows.slice();
      applyView(computeView(rawData), false);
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
      refreshMutableColSid(k);
      p.onColumnResize?.(k, nextW);
    }

    function setColumnOffset(rawOff: number, notify = true) {
      const nextOff = clampOffset(rawOff);
      const prevOff = colOffset.value;
      if (nextOff === prevOff) return;
      colOffset.value = nextOff;
      const lo = Math.min(prevOff, nextOff), hi = Math.max(prevOff, nextOff);
      for (let pos = lo; pos < hi; pos++) {
        const origIdx = centerCols[pos];
        if (origIdx !== undefined) refreshMutableColSid(origIdx);
      }
      refreshSpacerSid();
      if (notify) {
        emit('update:columnOffset', nextOff);
        p.onColumnOffsetChange?.(nextOff);
      }
    }

    function sortBy(k: number, order: SortOrder) {
      if (k < 0 || k >= cols.length || !order || !cols[k]?.sortable) {
        sortCol.value = -1;
        sortOrder.value = null;
      } else {
        sortCol.value = k;
        sortOrder.value = order;
      }
      if (el) applyView(computeView(rawData), true);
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

    function handleRowClick(i: number, mods: PointerModifiers = EMPTY_MODS) {
      if (i < 0 || i >= data.length) return;
      if (p.multiSelect) {
        if (mods.shiftKey) {
          const anchor = anchorIdx >= 0 && anchorIdx < data.length
            ? anchorIdx
            : (p.selected !== undefined && p.selected >= 0 && p.selected < data.length ? p.selected : i);
          if (anchorIdx < 0) anchorIdx = anchor;
          const lo = Math.min(anchor, i), hi = Math.max(anchor, i);
          const next = new Set<number>(mods.modKey ? selectedSet : []);
          for (let r = lo; r <= hi; r++) next.add(r);
          commitSelection(next, true);
        } else if (mods.modKey) {
          const next = new Set<number>(selectedSet);
          if (next.size === 0 && p.selected !== undefined && p.selected >= 0 && p.selected < data.length && p.selected !== i) {
            next.add(p.selected);
          }
          if (next.has(i)) next.delete(i);
          else next.add(i);
          anchorIdx = i;
          commitSelection(next, true);
        } else {
          anchorIdx = i;
          commitSelection([i], true);
        }
      } else {
        anchorIdx = i;
      }
      p.onRowClick?.(i, data[i], mods);
    }

    function handleRowContext(i: number, pos: { x: number; y: number }) {
      if (i < 0 || i >= data.length) return;
      if (p.multiSelect && !selectedSet.has(i)) {
        anchorIdx = i;
        commitSelection([i], true);
      }
      p.onRowContext?.(i, data[i], pos);
    }

    function formatDelimited(format: DelimitedFormat = 'tsv', options?: DelimitedExportOptions): string {
      const indices = options?.allRows
        ? Array.from({ length: data.length }, (_, i) => i)
        : sortedSelectedIndices();
      return serializeDelimitedRows(data, indices, visualCols, cols, hasHeader, format, options);
    }

    async function copySelection(format: DelimitedFormat = 'tsv', options?: DelimitedExportOptions): Promise<number> {
      const indices = options?.allRows
        ? Array.from({ length: data.length }, (_, i) => i)
        : sortedSelectedIndices();
      if (!indices.length) return 0;
      const payload = serializeDelimitedRows(data, indices, visualCols, cols, hasHeader, format, options);
      if (!payload) return 0;
      const ok = await clipboard.writeText(payload);
      return ok ? indices.length : 0;
    }

    const api: VirtualTableHandle<any> = {
      setRows,
      appendRows(rows) {
        for (const r of rows) rawData.push(r);
        if (sortCol.value >= 0 && sortOrder.value) {
          applyView(computeView(rawData), true);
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
          applyView(computeView(rawData), true);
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
      setColumnOffset: (off: number) => setColumnOffset(off, true),
      columnOffset: () => colOffset.value,
      selectedIndices: sortedSelectedIndices,
      selectedItems() { return sortedSelectedIndices().map(i => data[i]); },
      setSelection(indices) {
        const list = Array.from(indices);
        if (list.length > 0) anchorIdx = Math.trunc(list[0]!);
        commitSelection(list, true);
      },
      selectAll() {
        anchorIdx = data.length > 0 ? 0 : -1;
        commitSelection(Array.from({ length: data.length }, (_, i) => i), true);
      },
      clearSelection() {
        anchorIdx = -1;
        commitSelection([], true);
      },
      formatDelimited,
      copySelection,
      get length() { return data.length; },
    };
    expose(api);

    function attach(n: HostNode | null) {
      if (!n || el === n) return;
      el = n;
      const rSid = pin(sid(rowBase));
      dedicatedBp = hasResizable || canPanCols || hasRightSpacer;
      const divMidSid = pin(sid(`w-1 h-${rh()} mr-${GAP_PX} bg-line`));
      const divEndSid = pin(sid(`w-1 h-${rh()} bg-line`));
      const fixedSids = cols.map((_, k) => (dedicatedBp && isMutableCol(k) ? -1 : pin(sid(cellBaseFor(k), undefined, cellStyleObj(k)))));
      // 列结构：写进蓝图改不了的那部分。-1 是可变样式，换一张表用只要改内容
      const shape = [rSid, ...parts.map(pt => (pt.kind === 'div' ? `d:${pt.isLast ? divEndSid : divMidSid}` : pt.kind === 'spacer' ? 's' : `c:${fixedSids[pt.origIdx]}`))].join();
      const reuse = dedicatedBp ? acquireDedicatedBlueprint(shape) : undefined;
      if (reuse) ({ colSids, spacerSid, extra: extraMutable } = reuse);
      else colSids = fixedSids.map((s, k) => (s < 0 ? allocMutableSid(cellBaseFor(k), undefined, cellStyleObj(k)) : s));
      if (hasRightSpacer && !reuse) spacerSid = allocMutableSid('');
      if (reuse) for (let k = 0; k < cols.length; k++) refreshMutableColSid(k);
      refreshSpacerSid();
      const bpNodes = parts.flatMap(pt => {
        if (pt.kind === 'div') {
          return [KIND.BOX, 0, pt.isLast ? divEndSid : divMidSid, 0, 0, 0];
        }
        if (pt.kind === 'spacer') {
          return [KIND.BOX, 0, spacerSid, 0, 0, 0];
        }
        return [KIND.TEXT, 0, colSids[pt.origIdx]!, SLOT.TEXT, 0, 0];
      });

      let bp = dedicatedBp ? reuse?.bp : getSharedBlueprint(shape);
      if (bp === undefined) {
        bp = allocBlueprintId();
        if (!dedicatedBp) setSharedBlueprint(shape, bp);
        batch.words(OP.DEFBP, [bp, bn, KIND.BOX, 0, rSid | FLAG.CLICK, 0, 0, 0, ...bpNodes]);
      }
      if (dedicatedBp) dedicated = { shape, use: { bp, colSids, spacerSid, extra: extraMutable } };
      resize(0);
      batch.words(OP.VDATA, [n.id, bp, (base = alloc(SLOTS * bn)), SLOTS]);
      rawData = (p.rows ?? rawData).slice();
      data = computeView(rawData);
      if (p.selectedRows === undefined) {
        for (const idx of Array.from(selectedSet)) if (idx >= data.length) selectedSet.delete(idx);
      }
      paintedSelected = p.selected !== undefined && p.selected >= 0 ? p.selected : -1;
      resize(data.length);
      send(0, data.slice(0, FIRST));
      if (data.length > FIRST) later(FIRST, data.length);
    }

    onBeforeUnmount(() => {
      clearTimeout(timer);
      rest = null;
      const b = base;
      base = 0;
      el = null;
      if (b) Promise.resolve().then(() => release(b, SLOTS * bn));
      if (dedicated) {
        recycleDedicatedBlueprint(dedicated.shape, dedicated.use);
      }
    });
    watch(() => p.rows, r => { if (r && el) setRows(r); });
    watch(() => p.selected, now => {
      const nextSel = now !== undefined && now >= 0 ? now : -1;
      if (nextSel === paintedSelected) return;
      const prevSel = paintedSelected;
      paintedSelected = nextSel;
      const changed: number[] = [];
      for (const i of [prevSel, nextSel]) if (i >= 0 && i < data.length) changed.push(i);
      resendChangedIndices(changed);
    });
    watch(() => p.selectedRows, next => {
      if (next) commitSelection(next, false);
    });
    watch(() => p.columnOffset, next => {
      if (next !== undefined) setColumnOffset(next, false);
    });

    return () => {
      void selVersion.value;
      const vlist = h('vlist', {
        ref: attach as any,
        class: 'grow',
        onRow: handleRowClick,
        onRowContext: (p.onRowContext || p.multiSelect) ? handleRowContext : undefined,
      });
      if (!hasHeader) return vlist;
      const hh = p.headerHeight ?? 28;
      const ws = widths.value;
      const curOff = colOffset.value;

      const headerChildren = parts.map((pt, idx) => {
        if (pt.kind === 'div') {
          return h('view', {
            key: `div-${pt.id}`,
            class: `w-1 h-${hh} ${pt.isLast ? '' : `mr-${GAP_PX}`} bg-line`,
            ariaHidden: true,
          });
        }
        if (pt.kind === 'spacer') {
          return needsRightSpacer(curOff)
            ? h('view', { key: 'pin-right-spacer', class: 'grow', ariaHidden: true })
            : null;
        }
        const k = pt.origIdx;
        if (isColCollapsed(k, curOff)) return null;
        const c = cols[k]!;
        const w = ws[k] ?? 0;
        const mrCls = pt.isLast ? '' : `mr-${GAP_PX}`;
        const isSorted = sortCol.value === k && !!sortOrder.value;
        const align = headerAlignOf(c.class);
        const txtCls = `grow ellipsis text-12 bold ${isSorted ? 'text-accent' : 'text-muted'} ${align} ${c.headerClass ?? ''}`;
        return h('view', {
          key: `col-${k}-${idx}`,
          class: `row items-center h-${hh} ${mrCls} ${w > 0 ? '' : 'grow'} ${c.sortable ? 'rounded-4' : ''}`,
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
        h('view', { class: `row items-center h-${hh} px-8 bg-control ${p.headerClass ?? ''}` }, headerChildren),
        vlist,
      ]);
    };
  },
}) as unknown as <T>(props: VirtualTableProps<T> & { ref?: any }) => VNode & { __ctx?: { props: VirtualTableProps<T> & { ref?: any }; expose(e: VirtualTableHandle<T>): void } };
