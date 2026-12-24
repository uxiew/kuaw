// C 主线程 120Hz 托管的可拖拽双栏容器 <Split>（支持桌面 ±4 DIP 指针热区、触屏 ±12 DIP 手指热区与横纵自适应热切）。
import {
  Comment, defineComponent, Fragment, h, isVNode, shallowRef, watch,
  type FunctionalComponent, type PropType, type SlotsType, type VNode, type VNodeChild, type VNodeRef,
} from '@vue/runtime-core';
import type { StyleProps } from '@kuaw/runtime';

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
  /** 分隔条视觉厚度（默认 4，C 端自动附带加宽抓取热区与原生缩放鼠标指针） */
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
