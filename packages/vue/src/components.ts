// 内置组件。View / Text / Button / Input / ScrollView / Svg 就是原生标签，没有组件开销；Icon、Split 和两个虚拟列表是轻量 Vue 组件。
import {
  Comment, computed, defineComponent, Fragment, h, isVNode, onBeforeUnmount, shallowRef, watch,
  type DefineSetupFnComponent, type FunctionalComponent, type PropType, type SlotsType, type VNode, type VNodeChild, type VNodeRef,
} from '@vue/runtime-core';
import { alloc, batch, f, FLAG, hold, KIND, OP, release, sidOf, SLOT, type StyleProps } from '@kuaw/runtime';
import type { KeyEvent } from './hotkeys.ts';
import type { HostNode } from './renderer.ts';

export type AriaRole = 'none' | 'text' | 'button' | 'input' | 'image' | 'splitter';
export interface ClickEvent { type: 'click'; stopPropagation(): void }
export interface ContextEvent { type: 'contextmenu'; x: number; y: number; stopPropagation(): void }
export interface BaseProps {
  key?: string | number | symbol;
  ref?: VNodeRef;
  class?: any;
  style?: StyleProps;
  hoverClass?: string;
  hoverStyle?: StyleProps;
  /** 读屏语义标签（macOS VoiceOver / Windows UIA 通用） */
  ariaLabel?: string;
  'aria-label'?: string;
  /** 是否对读屏隐藏当前节点及其子树 */
  ariaHidden?: boolean;
  'aria-hidden'?: boolean;
  /** 显式覆盖无障碍角色 */
  role?: AriaRole;
  onClick?: (e: ClickEvent) => void;
  onContextmenu?: (e: ContextEvent) => void;
  onContextMenu?: (e: ContextEvent) => void;
  onMouseenter?: () => void;
  onMouseEnter?: () => void;
  onMouseleave?: () => void;
  onMouseLeave?: () => void;
  onKeydown?: (e: KeyEvent) => void;
  onKeyDown?: (e: KeyEvent) => void;
}
export interface ViewProps extends BaseProps {}
export interface TextProps extends BaseProps {}
export interface ButtonProps extends BaseProps {}
export interface ScrollViewProps extends BaseProps {
  /** 编程式跳到指定纵向偏移（DIP） */
  scrollTop?: number;
  /** 用户滚轮或拖拽滚动条时回调当前偏移 */
  onScroll?: (scrollTop: number) => void;
}
export interface InputHandle {
  readonly id: number;
  /** 编程式将系统原生输入框焦点切入当前 <Input> */
  focus(): Promise<boolean>;
  /** 编程式收起当前获焦的系统原生输入框 */
  blur(): Promise<boolean>;
}
export interface InputProps extends Omit<BaseProps, 'onClick'> {
  /** v-model，或 .tsx 里的 modelValue + onUpdate:modelValue */
  modelValue?: string;
  'onUpdate:modelValue'?: (v: string) => void;
  /** 简写：value + onInput，和上面是同一套防吞字逻辑 */
  value?: string;
  onInput?: (v: string) => void;
  /** 单行输入框在非输入法拼音组词态下敲击回车时回调当前文本 */
  onEnter?: (v: string) => void;
  /** 为空时的占位提示语（获焦且未输入时同样保留显示，敲字或拼音预编辑瞬间隐藏） */
  placeholder?: string;
  /** 密码遮罩态（圆点显示，系统级阻断明文复制） */
  password?: boolean;
  /** 多行文本域模式（回车换行、自动折行、顶对齐） */
  multiline?: boolean;
  type?: 'text' | 'password';
}
export interface SvgProps extends BaseProps {
  /** W3C SVG Path 路径串（M/L/H/V/C/S/Q/T/A/Z），颜色默认跟随当前 text-*（含主题热切与 hoverClass） */
  d?: string;
  /** 完整 <svg viewBox="...">...</svg> 矢量片段（支持 path / circle / rect / line / polyline / polygon） */
  content?: string;
  /** 视图坐标系尺寸，如 "0 0 24 24" 或 [24, 24]（默认 24×24） */
  viewBox?: string | readonly [number, number];
  /** 描边线宽（默认 1.85） */
  strokeWidth?: number;
  /** 是否填充路径内部 */
  fill?: boolean;
  /** 是否绘制描边（fill=false 时默认开启） */
  stroke?: boolean;
  /** 奇偶填充规则 */
  evenOdd?: boolean;
}
type Native<P> = FunctionalComponent<P, {}, { default?: () => VNodeChild }>;
export const View = 'view' as unknown as Native<ViewProps>;
export const Text = 'text' as unknown as Native<TextProps>;
export const Button = 'button' as unknown as Native<ButtonProps>;
export const ScrollView = 'scroll' as unknown as Native<ScrollViewProps>;
export const Svg = 'svg' as unknown as FunctionalComponent<SvgProps>;
export const Input = 'input' as unknown as FunctionalComponent<
  InputProps,
  {
    'update:modelValue': (v: string) => void;
    input: (v: string) => void;
    enter: (v: string) => void;
    keydown: (e: KeyEvent) => void;
    contextmenu: (e: ContextEvent) => void;
    mouseenter: () => void;
    mouseleave: () => void;
  }
>;

/** 内置高频桌面工作台 24×24 矢量图标路径（零外部图标包体积开销，全部走硬件矢量光栅化） */
export const ICONS = {
  search: 'M11 19a8 8 0 1 0 0-16 8 8 0 0 0 0 16zM21 21l-4.35-4.35',
  play: 'M6 4l14 8-14 8V4z',
  pause: 'M7 4h3v16H7zM14 4h3v16h-3z',
  plus: 'M12 5v14M5 12h14',
  trash: 'M3 6h18M8 6V4h8v2M6 6l1 14h10l1-14M10 11v6M14 11v6',
  sun: 'M12 16a4 4 0 1 0 0-8 4 4 0 0 0 0 8zM12 2v2M12 20v2M4.93 4.93l1.41 1.41M17.66 17.66l1.41 1.41M2 12h2M20 12h2M4.93 19.07l1.41-1.41M17.66 6.34l1.41-1.41',
  moon: 'M21 12.79A9 9 0 1 1 11.21 3 7 7 0 0 0 21 12.79z',
  upload: 'M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4M17 8l-5-5-5 5M12 3v12',
  download: 'M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4M7 10l5 5 5-5M12 15V3',
  copy: 'M9 9h10a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H9a2 2 0 0 1-2-2V11a2 2 0 0 1 2-2zM5 15H4a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2h9a2 2 0 0 1 2 2v1',
  filter: 'M22 3H2l8 9.46V19l4 2v-8.54L22 3z',
  activity: 'M22 12h-4l-3 9L9 3l-3 9H2',
  check: 'M20 6L9 17l-5-5',
  code: 'M16 18l6-6-6-6M8 6l-6 6 6 6',
  file: 'M14 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8zM14 2v6h6',
  refresh: 'M23 4v6h-6M1 20v-6h6M3.51 9a9 9 0 0 1 14.85-3.36L23 10M1 14l4.64 4.36A9 9 0 0 0 20.49 15',
} as const;
export type IconName = keyof typeof ICONS;
export interface IconProps extends BaseProps {
  /** 内置图标名（强类型校验，拼错编译期即报错） */
  name?: IconName;
  /** 自定义 24×24 SVG path d 字符串 */
  path?: string;
  /** 图标边长（DIP，默认 14） */
  size?: number;
  strokeWidth?: number;
  fill?: boolean;
}
export const Icon: FunctionalComponent<IconProps> = (p, { attrs }) => {
  const sz = p.size ?? 14;
  return h('svg', {
    ...attrs,
    class: `w-${sz} h-${sz} ${(p.class as string) ?? (attrs.class as string) ?? ''}`,
    style: p.style ?? (attrs.style as StyleProps | undefined),
    hoverClass: p.hoverClass,
    hoverStyle: p.hoverStyle,
    ariaLabel: p.ariaLabel ?? (attrs['aria-label'] as string | undefined),
    ariaHidden: p.ariaHidden ?? (attrs['aria-hidden'] as boolean | undefined),
    role: p.role ?? (attrs.role as AriaRole | undefined),
    onClick: p.onClick,
    onContextmenu: p.onContextmenu,
    d: p.path ?? (p.name ? ICONS[p.name] : ''),
    viewBox: [24, 24],
    strokeWidth: p.strokeWidth ?? 1.9,
    fill: p.fill,
  });
};
Icon.props = ['name', 'path', 'size', 'strokeWidth', 'fill', 'class', 'style', 'hoverClass', 'hoverStyle', 'ariaLabel', 'ariaHidden', 'role', 'onClick', 'onContextmenu'] as any;

export interface SplitProps {
  key?: string | number | symbol;
  ref?: VNodeRef;
  /** 分栏方向：horizontal 左右分栏（默认），vertical 上下分栏 */
  direction?: 'horizontal' | 'vertical';
  /** 受控第一栏宽/高（支持 v-model:size）；0 或不传则默认 50/50 对半平分 */
  size?: number;
  /** 非受控初始第一栏宽/高 */
  defaultSize?: number;
  /** 第一栏最小宽/高（默认 80） */
  min?: number;
  /** 第二栏最小宽/高（默认 80） */
  minSecond?: number;
  /** 分隔条视觉厚度（默认 4，C 端自动附带 ±4px 加宽抓取热区与原生缩放鼠标指针） */
  barSize?: number;
  barClass?: string;
  ariaLabel?: string;
  'aria-label'?: string;
  'onUpdate:size'?: (size: number) => void;
  onChange?: (size: number) => void;
  class?: any;
  style?: StyleProps;
}
function flattenPanes(nodes: VNode[] | undefined): VNode[] {
  if (!nodes) return [];
  const out: VNode[] = [];
  for (const v of nodes) {
    if (!isVNode(v) || v.type === Comment) continue;
    if (v.type === Fragment && Array.isArray(v.children)) out.push(...flattenPanes(v.children as VNode[]));
    else out.push(v);
  }
  return out;
}
/** C 主线程托管的可拖拽分栏容器：业务停在断点上照样 120Hz 丝滑拖动并实时夹紧最小尺寸 */
export const Split = defineComponent({
  name: 'Split',
  props: {
    direction: { type: String as PropType<'horizontal' | 'vertical'>, default: 'horizontal' },
    size: { type: Number, default: undefined },
    defaultSize: { type: Number, default: 0 },
    min: { type: Number, default: 80 },
    minSecond: { type: Number, default: 80 },
    barSize: { type: Number, default: 4 },
    barClass: { type: String, default: undefined },
    onChange: { type: Function as PropType<(size: number) => void>, default: undefined },
  },
  emits: ['update:size'],
  slots: Object as SlotsType<{ default?: () => VNodeChild; first?: () => VNodeChild; second?: () => VNodeChild }>,
  setup(p, { slots, emit, attrs }) {
    const own = shallowRef(p.size ?? p.defaultSize ?? 0);
    let fromNative = -1;
    watch(() => p.size, v => {
      if (v !== undefined && Math.abs(v - fromNative) > 0.25) own.value = v;
    });
    const onSplit = (sz: number) => {
      fromNative = sz;
      if (p.size === undefined) own.value = sz;
      emit('update:size', sz);
      p.onChange?.(sz);
    };
    return () => {
      const row = p.direction !== 'vertical';
      const bs = Math.max(1, Math.round(p.barSize));
      let first: VNodeChild, second: VNodeChild;
      if (slots.first || slots.second) {
        first = slots.first?.();
        second = slots.second?.();
      } else {
        const kids = flattenPanes(slots.default?.() as VNode[] | undefined);
        first = kids[0] ? [kids[0]] : [];
        second = kids.slice(1);
      }
      const sz = p.size !== undefined && Math.abs(p.size - fromNative) > 0.25 ? p.size : (p.size !== undefined ? fromNative : own.value);
      return h(
        'split',
        {
          class: `${row ? 'row' : 'col'} grow ${(attrs.class as string) ?? ''}`,
          style: attrs.style,
          ariaLabel: (attrs.ariaLabel ?? attrs['aria-label']) as string | undefined,
          splitCfg: [sz > 0 ? sz : 0, Math.max(0, p.min), Math.max(0, p.minSecond)],
          onSplit,
        },
        [
          h('view', { class: 'col' }, first as any),
          h('view', { class: `${row ? `w-${bs}` : `h-${bs}`} ${p.barClass ?? 'bg-line'}`, hoverClass: 'bg-accent', ariaHidden: true }),
          h('view', { class: 'col grow' }, second as any),
        ],
      );
    };
  },
}) as unknown as FunctionalComponent<SplitProps, { 'update:size': (size: number) => void }, { default?: () => VNodeChild; first?: () => VNodeChild; second?: () => VNodeChild }>;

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
const SLOTS = 256; // 视口最多多少行；每行 26 像素时够 6600 像素高
/** 首帧只带这么多行，其余等界面出来再补 */
const FIRST = 500;
const CHUNK = 2000;
let blueprints = 0;
const bpOf = new Map<string, number>();

/** 数据归 C 管的大表：滚动时由主线程直接换行，业务卡住、甚至停在断点上也不白屏。单元格只能是文字 */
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
