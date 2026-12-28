// C 主线程 120Hz 托管的可拖拽双栏容器 <Split>（支持桌面 ±4 DIP 指针热区、触屏 ±12 DIP 手指热区、横纵自适应热切与 persistKey 跨重启零闪烁比例恢复）。
import {
  Comment, defineComponent, Fragment, h, isVNode, shallowRef, watch,
  type FunctionalComponent, type PropType, type SlotsType, type VNode, type VNodeChild, type VNodeRef,
} from '@vue/runtime-core';
import type { StyleProps } from '@kuaw/runtime';
import { readPersistedValue, writePersistedValue } from './persist.ts';

interface PersistedSplitSizes {
  horizontal?: number;
  vertical?: number;
}

export interface SplitProps {
  key?: string | number | symbol;
  ref?: VNodeRef;
  /** 分栏方向：horizontal 左右分栏（默认），vertical 上下分栏 */
  direction?: 'horizontal' | 'vertical';
  /** 受控第一栏宽/高（支持 v-model:size）。0 到 1 之间是占比，窗口变大小时两栏跟着按比例变；1 以上是像素，第一栏固定这么宽；0 或不传则对半平分 */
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
  /** 持久化存储键名（设置后按 horizontal / vertical 方向自动记忆分栏尺寸至 fs.dataDir()/ui-state.json，首帧同步水合 0 px 闪烁） */
  persistKey?: string;
  /** 持久化应用目录名（默认 'kuaw'，对应 fs.dataDir(persistApp)） */
  persistApp?: string;
  ariaLabel?: string;
  'aria-label'?: string;
  'onUpdate:size'?: (size: number) => void;
  onChange?: (size: number) => void;
  class?: any;
  style?: StyleProps;
}

/** 差不到这么多就当没变。占比和像素差着几百倍，不能用同一个尺子 */
const same = (a: number, b: number): boolean => Math.abs(a - b) <= (Math.min(a, b) < 1 ? 0.00005 : 0.25);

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
    persistKey: { type: String, default: undefined },
    persistApp: { type: String, default: 'kuaw' },
    onChange: { type: Function as PropType<(size: number) => void>, default: undefined },
  },
  emits: ['update:size'],
  slots: Object as SlotsType<{ default?: () => VNodeChild; first?: () => VNodeChild; second?: () => VNodeChild }>,
  setup(p, { slots, emit, attrs }) {
    const normDir = (d: string | undefined): 'horizontal' | 'vertical' => (d === 'vertical' ? 'vertical' : 'horizontal');
    const readSaved = (dir: 'horizontal' | 'vertical'): number | undefined => {
      if (!p.persistKey) return undefined;
      const rec = readPersistedValue<PersistedSplitSizes>(`split:${p.persistKey}`, p.persistApp);
      const val = rec?.[dir];
      return typeof val === 'number' && Number.isFinite(val) && val > 0 ? val : undefined;
    };
    const saveSize = (dir: 'horizontal' | 'vertical', sz: number) => {
      if (!p.persistKey || !Number.isFinite(sz) || sz <= 0) return;
      const storageKey = `split:${p.persistKey}`;
      const prev = readPersistedValue<PersistedSplitSizes>(storageKey, p.persistApp) ?? {};
      const rounded = Math.round(sz * 1e4) / 1e4;
      if (prev[dir] === rounded) return;
      writePersistedValue<PersistedSplitSizes>(storageKey, { ...prev, [dir]: rounded }, p.persistApp);
    };

    const initSaved = readSaved(normDir(p.direction));
    const own = shallowRef(initSaved ?? p.size ?? p.defaultSize ?? 0);
    let fromNative = initSaved ?? -1;
    let hydratedOverride = initSaved;

    if (initSaved !== undefined && p.size !== undefined && !same(initSaved, p.size)) {
      emit('update:size', initSaved);
    }

    watch(() => p.direction, dir => {
      const saved = readSaved(normDir(dir));
      if (saved !== undefined) {
        own.value = saved;
        fromNative = saved;
        hydratedOverride = saved;
        if (p.size !== undefined && !same(saved, p.size)) emit('update:size', saved);
      } else {
        hydratedOverride = undefined;
      }
    });

    watch(() => p.size, v => {
      hydratedOverride = undefined;
      if (v !== undefined && !same(v, fromNative)) own.value = v;
    });

    const onSplit = (sz: number) => {
      hydratedOverride = undefined;
      fromNative = sz;
      if (p.size === undefined) own.value = sz;
      saveSize(normDir(p.direction), sz);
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
      const sz = hydratedOverride !== undefined
        ? hydratedOverride
        : (p.size !== undefined && !same(p.size, fromNative) ? p.size : (p.size !== undefined ? fromNative : own.value));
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
