// @kuaw/ui 导航与视图切换组件族：
// Tabs (TabsList / TabsTrigger / TabsContent) / SegmentedControl / Toggle / ToggleGroup / Breadcrumb。
import {
  computed, defineComponent, h, inject, nextTick, provide, ref, shallowRef, watch,
  type FunctionalComponent, type InjectionKey, type PropType, type SlotsType, type VNode, type VNodeChild,
} from '@vue/runtime-core';
import { getMotionProfile, type StyleProps } from '@kuaw/runtime';
import { useAnimate, type BaseProps, type ClickEvent, type KeyEvent, type NodeHandle } from '@kuaw/vue';
import { Badge } from './display.ts';
import { UiIcon, type UiIconName } from './icons.ts';
import { ensureUiTokens, SIZE_METRICS, type UiSize } from './tokens.ts';

interface TabsCtx {
  readonly active: () => string;
  readonly select: (val: string) => void;
  readonly register: (val: string, disabled?: boolean) => void;
  readonly step: (from: string, dir: 1 | -1) => void;
  readonly recordTriggerX: (val: string, x: number) => void;
  readonly lastActiveX: () => number | null;
}

const TABS_KEY: InjectionKey<TabsCtx> = Symbol('kuaw-ui-tabs');

export const Tabs = /* @__PURE__ */ defineComponent({
  name: 'Tabs',
  props: {
    modelValue: { type: String, default: undefined },
    defaultValue: { type: String, default: '' },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: ['update:modelValue', 'change'],
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { emit, slots }) {
    const inner = shallowRef(p.defaultValue);
    const items: { val: string; disabled?: boolean }[] = [];
    const triggerXs = new Map<string, number>();
    let prevActiveX: number | null = null;
    const active = () => (p.modelValue !== undefined ? p.modelValue : inner.value);
    const select = (val: string) => {
      const curVal = active();
      if (val === curVal) return;
      prevActiveX = triggerXs.get(curVal) ?? null;
      if (p.modelValue === undefined) inner.value = val;
      emit('update:modelValue', val);
      emit('change', val);
    };
    const register = (val: string, disabled?: boolean) => {
      const hit = items.find(x => x.val === val);
      if (hit) hit.disabled = disabled;
      else items.push({ val, disabled });
    };
    const step = (from: string, dir: 1 | -1) => {
      const enabled = items.filter(x => !x.disabled);
      if (!enabled.length) return;
      const cur = Math.max(0, enabled.findIndex(x => x.val === from));
      const next = enabled[(cur + dir + enabled.length) % enabled.length];
      if (next) select(next.val);
    };
    const recordTriggerX = (val: string, x: number) => { triggerXs.set(val, x); };
    const lastActiveX = () => prevActiveX;
    provide(TABS_KEY, { active, select, register, step, recordTriggerX, lastActiveX });
    return () => h('view', { class: `col gap-10 ${p.class ?? ''}`, style: p.style }, slots.default?.());
  },
});

export const TabsList = /* @__PURE__ */ defineComponent({
  name: 'TabsList',
  props: {
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { slots }) {
    return () =>
      h('view', {
        class: `row items-center gap-4 p-3 rounded-7 bg-control border-1 border-line ${p.class ?? ''}`,
        style: p.style,
      }, slots.default?.());
  },
});

export const TabsTrigger = /* @__PURE__ */ defineComponent({
  name: 'TabsTrigger',
  props: {
    value: { type: String, required: true },
    label: { type: String, default: undefined },
    icon: { type: String as PropType<UiIconName>, default: undefined },
    badge: { type: String, default: undefined },
    disabled: { type: Boolean, default: false },
    closable: { type: Boolean, default: false },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['close'],
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { emit, slots }) {
    const ctx = inject(TABS_KEY, null);
    const pillRef = ref<NodeHandle | null>(null);
    const anim = useAnimate();

    const cachePos = () => {
      void pillRef.value?.measure().then(r => {
        if (r) ctx?.recordTriggerX(p.value, r.x);
      });
    };

    watch(
      () => ctx?.active(),
      nowVal => {
        void nextTick(async () => {
          const rect = await pillRef.value?.measure();
          if (rect) ctx?.recordTriggerX(p.value, rect.x);
          if (nowVal === p.value && rect && getMotionProfile() !== 'off') {
            const fromX = ctx?.lastActiveX();
            if (fromX !== null && fromX !== undefined && Math.abs(fromX - rect.x) > 2) {
              const delta = Math.max(-180, Math.min(180, fromX - rect.x));
              void anim(pillRef, { from: { x: delta }, to: { x: 0 }, duration: 190, easing: 'spring' });
            }
          }
        });
      },
      { flush: 'post' },
    );

    return () => {
      ctx?.register(p.value, p.disabled);
      const isAct = ctx?.active() === p.value;
      void nextTick(cachePos);
      const cls = p.disabled
        ? 'text-muted'
        : isAct
          ? 'bg-panel border-1 border-line bold text-text'
          : 'text-muted';
      return h('view', {
        ref: pillRef,
        role: 'button',
        ariaLabel: p.label ?? p.value,
        class: `row items-center gap-6 px-10 h-26 rounded-5 ${cls} ${p.class ?? ''}`,
        hoverClass: p.disabled || isAct ? undefined : 'bg-panel text-text',
        onClick: (e: ClickEvent) => {
          e.stopPropagation();
          if (!p.disabled) ctx?.select(p.value);
        },
        onKeydown: (e: KeyEvent) => {
          if (e.key === 'ArrowRight') { e.stopPropagation(); ctx?.step(p.value, 1); }
          else if (e.key === 'ArrowLeft') { e.stopPropagation(); ctx?.step(p.value, -1); }
        },
      }, [
        p.icon ? h(UiIcon, { name: p.icon, size: 13, class: isAct ? 'text-accent' : 'text-muted' }) : null,
        h('text', { class: `text-12 ${isAct ? 'bold text-text' : 'text-muted'}` }, [p.label ?? slots.default?.()]),
        p.badge ? h(Badge, { label: p.badge, tone: isAct ? 'accent' : 'neutral' }) : null,
        p.closable
          ? h('view', {
              role: 'button',
              ariaLabel: `关闭 ${p.label ?? p.value}`,
              class: 'row items-center justify-center w-16 h-16 rounded-3',
              hoverClass: 'bg-control',
              onClick: (e: ClickEvent) => {
                e.stopPropagation();
                emit('close', p.value);
              },
            }, [h(UiIcon, { name: 'close', size: 10, class: 'text-muted' })])
          : null,
      ]);
    };
  },
});

export const TabsContent = /* @__PURE__ */ defineComponent({
  name: 'TabsContent',
  props: {
    value: { type: String, required: true },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { slots }) {
    const ctx = inject(TABS_KEY, null);
    return () => {
      if (ctx && ctx.active() !== p.value) return null;
      return h('view', { class: `col ${p.class ?? ''}`, style: p.style }, slots.default?.());
    };
  },
});

export interface SegmentOption<T extends string | number = string> {
  readonly label: string;
  readonly value: T;
  readonly icon?: UiIconName;
  readonly disabled?: boolean;
}

export interface SegmentedControlProps<T extends string | number = string> extends BaseProps {
  modelValue: T;
  'onUpdate:modelValue'?: (v: T) => void;
  onChange?: (v: T) => void;
  options: readonly SegmentOption<T>[];
  size?: UiSize;
  block?: boolean;
}

const SegmentedControlImpl = /* @__PURE__ */ defineComponent({
  name: 'SegmentedControl',
  props: ['modelValue', 'options', 'size', 'block', 'class', 'style', 'ariaLabel', 'onUpdate:modelValue', 'onChange'] as any,
  setup(p: SegmentedControlProps<any>) {
    const segRefs = new Map<string, NodeHandle>();
    const segXs = new Map<string, number>();
    let prevActiveX: number | null = null;
    const anim = useAnimate();

    const syncPositions = () => {
      for (const [k, node] of segRefs) {
        void node.measure().then(r => { if (r) segXs.set(k, r.x); });
      }
    };

    watch(
      () => String(p.modelValue),
      (nowKey, oldKey) => {
        if (nowKey === oldKey) return;
        const fromX = prevActiveX ?? segXs.get(oldKey) ?? null;
        void nextTick(async () => {
          syncPositions();
          const target = segRefs.get(nowKey);
          const rect = await target?.measure();
          if (rect) segXs.set(nowKey, rect.x);
          if (target && rect && fromX !== null && Math.abs(fromX - rect.x) > 2 && getMotionProfile() !== 'off') {
            const delta = Math.max(-220, Math.min(220, fromX - rect.x));
            void anim(target, { from: { x: delta }, to: { x: 0 }, duration: 190, easing: 'spring' });
          }
        });
      },
      { flush: 'post' },
    );

    const pick = (opt: SegmentOption<any>) => {
      if (opt.disabled || opt.value === p.modelValue) return;
      prevActiveX = segXs.get(String(p.modelValue)) ?? null;
      p['onUpdate:modelValue']?.(opt.value);
      p.onChange?.(opt.value);
    };
    return () => {
      const m = SIZE_METRICS[p.size ?? 'sm'];
      const innerH = Math.max(18, m.h - 4);
      void nextTick(syncPositions);
      return h('view', {
        ariaLabel: p.ariaLabel,
        class: `row items-center gap-2 p-2 rounded-${m.radius + 1} bg-control border-1 border-line ${p.block ? 'grow' : ''} ${p.class ?? ''}`,
        style: p.style,
      }, p.options.map(opt => {
        const active = opt.value === p.modelValue;
        const k = String(opt.value);
        return h('view', {
          key: k,
          ref: (el: any) => {
            if (el && typeof el.measure === 'function') segRefs.set(k, el as NodeHandle);
            else segRefs.delete(k);
          },
          role: 'button',
          ariaLabel: opt.label,
          class: `row items-center justify-center gap-5 px-${m.px} h-${innerH} rounded-${m.radius} ${p.block ? 'grow' : ''} ${active ? 'bg-panel border-1 border-line' : ''}`,
          hoverClass: opt.disabled || active ? undefined : 'bg-panel',
          onClick: (e: ClickEvent) => { e.stopPropagation(); pick(opt); },
        }, [
          opt.icon ? h(UiIcon, { name: opt.icon, size: m.icon - 1, class: active ? 'text-accent' : 'text-muted' }) : null,
          h('text', { class: `text-${m.font} ${active ? 'bold text-text' : 'text-muted'}` }, opt.label),
        ]);
      }));
    };
  },
});

export const SegmentedControl = SegmentedControlImpl as unknown as <T extends string | number = string>(
  props: SegmentedControlProps<T> & { ref?: any },
) => VNode & { __ctx?: { props: SegmentedControlProps<T> & { ref?: any } } }; // __ctx 是给模板检查看的，没有它，v-model 会被当成 string | number

export const Toggle = /* @__PURE__ */ defineComponent({
  name: 'Toggle',
  props: {
    modelValue: { type: Boolean, default: false },
    label: { type: String, default: undefined },
    icon: { type: String as PropType<UiIconName>, default: undefined },
    size: { type: String as PropType<UiSize>, default: 'sm' },
    disabled: { type: Boolean, default: false },
    ariaLabel: { type: String, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['update:modelValue', 'change'],
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { emit, slots }) {
    return () => {
      ensureUiTokens();
      const m = SIZE_METRICS[p.size];
      const cls = p.disabled
        ? 'bg-control border-1 border-line text-muted'
        : p.modelValue
          ? 'bg-select border-1 border-accent text-accent'
          : 'bg-panel border-1 border-line text-text';
      const body = p.label ?? slots.default?.();
      return h('view', {
        role: 'button',
        ariaLabel: p.ariaLabel ?? p.label,
        class: `row items-center justify-center gap-${m.gap} px-${m.px} h-${m.h} rounded-${m.radius} ${cls} ${p.class ?? ''}`,
        hoverClass: p.disabled ? undefined : 'bg-control border-accent',
        onClick: (e: ClickEvent) => {
          e.stopPropagation();
          if (p.disabled) return;
          const next = !p.modelValue;
          emit('update:modelValue', next);
          emit('change', next);
        },
      }, [
        p.icon ? h(UiIcon, { name: p.icon, size: m.icon, class: p.modelValue ? 'text-accent' : 'text-muted' }) : null,
        body !== undefined && body !== null
          ? h('text', { class: `text-${m.font} ${p.modelValue ? 'bold text-accent' : p.disabled ? 'text-muted' : 'text-text'}` }, [body])
          : null,
      ]);
    };
  },
});

export interface ToggleGroupItem<T extends string = string> {
  readonly value: T;
  readonly label?: string;
  readonly icon?: UiIconName;
  readonly ariaLabel?: string;
  readonly disabled?: boolean;
}

export const ToggleGroup = /* @__PURE__ */ defineComponent({
  name: 'ToggleGroup',
  props: {
    modelValue: { type: [String, Array] as PropType<string | readonly string[]>, required: true },
    items: { type: Array as PropType<readonly ToggleGroupItem[]>, required: true },
    multiple: { type: Boolean, default: false },
    size: { type: String as PropType<UiSize>, default: 'sm' },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['update:modelValue', 'change'],
  setup(p, { emit }) {
    const activeSet = computed(() =>
      new Set(Array.isArray(p.modelValue) ? p.modelValue : p.modelValue ? [p.modelValue] : []),
    );
    const toggle = (it: ToggleGroupItem) => {
      if (it.disabled) return;
      if (p.multiple) {
        const next = new Set(activeSet.value);
        if (next.has(it.value)) next.delete(it.value);
        else next.add(it.value);
        const arr = [...next];
        emit('update:modelValue', arr);
        emit('change', arr);
      } else {
        emit('update:modelValue', it.value);
        emit('change', it.value);
      }
    };
    return () =>
      h('view', { class: `row items-center gap-4 ${p.class ?? ''}` },
        p.items.map(it =>
          h(Toggle, {
            key: it.value,
            size: p.size,
            modelValue: activeSet.value.has(it.value),
            label: it.label,
            icon: it.icon,
            ariaLabel: it.ariaLabel ?? it.label ?? it.value,
            disabled: it.disabled,
            'onUpdate:modelValue': () => toggle(it),
          }),
        ),
      );
  },
});

export interface BreadcrumbItem {
  readonly key?: string;
  readonly label: string;
  readonly icon?: UiIconName;
  readonly onClick?: () => void;
}

export interface BreadcrumbProps extends BaseProps {
  items: readonly BreadcrumbItem[];
  onSelect?: (item: BreadcrumbItem, index: number) => void;
}

export const Breadcrumb: FunctionalComponent<BreadcrumbProps> = /* @__PURE__ */ Object.assign(
  ((p: BreadcrumbProps) => {
    const nodes: VNodeChild[] = [];
    p.items.forEach((it, idx) => {
      const isLast = idx === p.items.length - 1;
      if (idx > 0) {
        nodes.push(h(UiIcon, { key: `sep-${idx}`, name: 'chevronRight', size: 12, class: 'text-muted' }));
      }
      nodes.push(
        h('view', {
          key: it.key ?? `${idx}-${it.label}`,
          role: isLast && !it.onClick && !p.onSelect ? undefined : 'button',
          ariaLabel: it.label,
          class: 'row items-center gap-4 px-5 h-22 rounded-4',
          hoverClass: isLast ? undefined : 'bg-control',
          onClick: () => {
            it.onClick?.();
            p.onSelect?.(it, idx);
          },
        }, [
          it.icon ? h(UiIcon, { name: it.icon, size: 12, class: isLast ? 'text-text' : 'text-muted' }) : null,
          h('text', { class: isLast ? 'text-12 bold text-text' : 'text-12 text-muted' }, it.label),
        ]),
      );
    });
    return h('view', { class: `row items-center wrap gap-2 ${p.class ?? ''}`, style: p.style }, nodes);
  }) as FunctionalComponent<BreadcrumbProps>,
  { props: ['items', 'onSelect', 'class', 'style'] as any },
);
