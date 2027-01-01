// @kuaw/ui 导航与视图切换组件族：
// Tabs (TabsList / TabsTrigger / TabsContent) / SegmentedControl / Toggle / ToggleGroup / Breadcrumb。
import {
  computed, defineComponent, h, inject, nextTick, onMounted, provide, queuePostFlushCb, ref, shallowRef, watch,
  type FunctionalComponent, type InjectionKey, type PropType, type SlotsType, type VNode, type VNodeChild,
} from '@vue/runtime-core';
import { getMotionProfile, type StyleProps } from '@kuaw/runtime';
import { useAnimate, type BaseProps, type ClickEvent, type KeyEvent, type NodeHandle } from '@kuaw/vue';
import { Badge } from './display.ts';
import { UiIcon, type UiIconName } from './icons.ts';
import { ensureUiTokens, SIZE_METRICS, type UiSize } from './tokens.ts';

interface PillBox {
  readonly x: number;
  readonly y: number;
  readonly w: number;
  readonly h: number;
}

function glideDuration(base = 195): number {
  const prof = getMotionProfile();
  if (prof === 'off') return 0;
  return prof === 'natural' ? Math.round(base * 1.3) : base;
}

interface TabsCtx {
  readonly active: () => string;
  readonly select: (val: string) => void;
  readonly register: (val: string, disabled?: boolean) => void;
  readonly step: (from: string, dir: 1 | -1) => void;
  readonly bindTrigger: (val: string, el: NodeHandle | null) => void;
  readonly syncLayout: () => void;
  readonly hasIndicator: () => boolean;
  readonly switchTick: () => number;
  readonly attachList: (
    measureAll: () => Promise<Map<string, PillBox> | null>,
    glideTo: (box: PillBox, animate: boolean) => void,
  ) => void;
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
    const indicatorReady = shallowRef(false);
    const switchedCount = shallowRef(0);
    const items: { val: string; disabled?: boolean }[] = [];
    const triggerHandles = new Map<string, NodeHandle>();
    let cachedBoxes = new Map<string, PillBox>();
    let listMeasure: (() => Promise<Map<string, PillBox> | null>) | null = null;
    let listGlide: ((box: PillBox, animate: boolean) => void) | null = null;
    let appliedBox: PillBox | null = null;
    let measuring = false;

    const active = () => (p.modelValue !== undefined ? p.modelValue : inner.value);

    const applyPill = (box: PillBox, animate: boolean) => {
      appliedBox = box;
      listGlide?.(box, animate);
    };

    const refreshBoxes = async (snapActive: boolean) => {
      if (!listMeasure || measuring) return;
      measuring = true;
      try {
        const boxes = await listMeasure();
        if (!boxes) return;
        cachedBoxes = boxes;
        const curBox = boxes.get(active());
        if (curBox && listGlide) {
          if (!indicatorReady.value) {
            indicatorReady.value = true;
            queuePostFlushCb(() => applyPill(curBox, false));
          } else if (snapActive) {
            applyPill(curBox, false);
          } else if (
            !appliedBox ||
            Math.abs(appliedBox.x - curBox.x) >= 1 ||
            Math.abs(appliedBox.w - curBox.w) >= 1
          ) {
            applyPill(curBox, getMotionProfile() !== 'off');
          }
        }
      } finally {
        measuring = false;
      }
    };

    const moveIndicatorTo = (val: string) => {
      const nextBox = cachedBoxes.get(val);
      if (nextBox && indicatorReady.value && listGlide) {
        queuePostFlushCb(() => applyPill(nextBox, getMotionProfile() !== 'off'));
        void nextTick(() => refreshBoxes(false));
      } else {
        void nextTick(async () => {
          if (!listMeasure) return;
          const boxes = await listMeasure();
          if (!boxes) return;
          cachedBoxes = boxes;
          const hit = boxes.get(active());
          if (hit && listGlide) {
            const wasReady = indicatorReady.value;
            indicatorReady.value = true;
            queuePostFlushCb(() => applyPill(hit, wasReady && getMotionProfile() !== 'off'));
          }
        });
      }
    };

    const select = (val: string) => {
      const curVal = active();
      if (val === curVal) return;
      switchedCount.value++;
      if (p.modelValue === undefined) inner.value = val;
      emit('update:modelValue', val);
      emit('change', val);
      moveIndicatorTo(val);
    };

    watch(
      () => p.modelValue,
      (now, old) => {
        if (now !== undefined && old !== undefined && now !== old) {
          moveIndicatorTo(now);
        }
      },
    );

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
    const bindTrigger = (val: string, el: NodeHandle | null) => {
      if (el) triggerHandles.set(val, el);
      else triggerHandles.delete(val);
    };
    const syncLayout = () => {
      void nextTick(() => refreshBoxes(!indicatorReady.value));
    };
    const attachList = (
       _measureFn: () => Promise<Map<string, PillBox> | null>,
      glideFn: (box: PillBox, animate: boolean) => void,
    ) => {
      listMeasure = async () => {
        const entries = [...triggerHandles.entries()];
        if (!entries.length) return null;
        const baseMap = await _measureFn();
        if (!baseMap) return null;
        const listOrigin = baseMap.get('__list__');
        if (!listOrigin) return null;
        const measured = await Promise.all(entries.map(async ([k, hdl]) => [k, await hdl.measure()] as const));
        const out = new Map<string, PillBox>();
        for (const [k, r] of measured) {
          if (r && r.width > 0 && r.height > 0) {
            out.set(k, {
              x: Math.round(r.x - listOrigin.x),
              y: Math.round(r.y - listOrigin.y),
              w: Math.round(r.width),
              h: Math.round(r.height),
            });
          }
        }
        return out;
      };
      listGlide = glideFn;
      syncLayout();
    };

    provide(TABS_KEY, {
      active,
      select,
      register,
      step,
      bindTrigger,
      syncLayout,
      hasIndicator: () => indicatorReady.value,
      switchTick: () => switchedCount.value,
      attachList,
    });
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
    const ctx = inject(TABS_KEY, null);
    const listRef = ref<NodeHandle | null>(null);
    const indicatorRef = ref<NodeHandle | null>(null);
    const pillBox = shallowRef<PillBox | null>(null);
    const anim = useAnimate();
    let lastBox: PillBox | null = null;

    onMounted(() => {
      ctx?.attachList(
        async () => {
          const lr = await listRef.value?.measure();
          if (!lr || lr.width <= 0) return null;
          return new Map([['__list__', { x: lr.x, y: lr.y, w: lr.width, h: lr.height }]]);
        },
        (box, animate) => {
          const prev = lastBox;
          lastBox = box;
          pillBox.value = box;
          queuePostFlushCb(() => {
            if (!indicatorRef.value) return;
            const dur = animate && prev ? glideDuration(195) : 0;
            void anim(indicatorRef, {
              from: { x: prev ? prev.x : box.x, width: prev ? prev.w : box.w },
              to: { x: box.x, width: box.w },
              fromCurrent: animate && Boolean(prev),
              duration: dur,
              easing: 'ease-out',
              hold: true,
              force: dur === 0,
            });
          });
        },
      );
    });

    return () => {
      const box = pillBox.value;
      return h('view', {
        ref: listRef,
        class: `relative row items-center gap-2 p-3 rounded-8 bg-control border-1 border-line ${p.class ?? ''}`,
        style: p.style,
      }, [
        ctx?.hasIndicator() && box
          ? h('view', {
              key: '__tabs_pill__',
              ref: indicatorRef,
              ariaHidden: true,
              class: 'absolute rounded-6 bg-panel border-1 border-line shadow-sm',
              style: { left: 0, top: box.y, width: box.w, height: box.h, zIndex: 0 },
            })
          : null,
        ...(slots.default?.() ?? []),
      ]);
    };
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
    onMounted(() => ctx?.syncLayout());

    return () => {
      ctx?.register(p.value, p.disabled);
      const isAct = ctx?.active() === p.value;
      const useStaticPill = isAct && !ctx?.hasIndicator();
      const cls = p.disabled
        ? 'text-muted'
        : isAct
          ? `${useStaticPill ? 'bg-panel border-1 border-line ' : ''}text-text`
          : 'text-muted';
      return h('view', {
        ref: (el: unknown) => {
          ctx?.bindTrigger(p.value, el && typeof (el as NodeHandle).measure === 'function' ? (el as NodeHandle) : null);
        },
        role: 'button',
        ariaLabel: p.label ?? p.value,
        class: `row items-center gap-6 px-11 h-26 rounded-6 ${cls} ${p.class ?? ''}`,
        style: { zIndex: 1 },
        hoverClass: p.disabled || isAct ? undefined : 'text-text',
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
        h('text', { class: `text-12 ${isAct ? 'text-text' : 'text-muted'}` }, [p.label ?? slots.default?.()]),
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
    const contentRef = ref<NodeHandle | null>(null);
    const anim = useAnimate();
    let lastAnimatedTick = 0;

    return () => {
      if (ctx && ctx.active() !== p.value) return null;
      const tick = ctx?.switchTick() ?? 0;
      if (tick > 0 && tick !== lastAnimatedTick) {
        lastAnimatedTick = tick;
        queuePostFlushCb(() => {
          if (contentRef.value && getMotionProfile() !== 'off') {
            void anim(contentRef, {
              from: { opacity: 0.72 },
              to: { opacity: 1 },
              duration: glideDuration(135),
              easing: 'ease-out',
            });
          }
        });
      }
      return h('view', { ref: contentRef, class: `col ${p.class ?? ''}`, style: p.style }, slots.default?.());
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
    const trackRef = ref<NodeHandle | null>(null);
    const indicatorRef = ref<NodeHandle | null>(null);
    const segRefs = new Map<string, NodeHandle>();
    const indicatorReady = shallowRef(false);
    const pillBox = shallowRef<PillBox | null>(null);
    const anim = useAnimate();
    let cachedBoxes = new Map<string, PillBox>();
    let lastBox: PillBox | null = null;
    let measuring = false;

    const applyGlide = (box: PillBox, animate: boolean) => {
      const prev = lastBox;
      lastBox = box;
      pillBox.value = box;
      queuePostFlushCb(() => {
        if (!indicatorRef.value) return;
        const dur = animate && prev ? glideDuration(185) : 0;
        void anim(indicatorRef, {
          from: { x: prev ? prev.x : box.x, width: prev ? prev.w : box.w },
          to: { x: box.x, width: box.w },
          fromCurrent: animate && Boolean(prev),
          duration: dur,
          easing: 'ease-out',
          hold: true,
          force: dur === 0,
        });
      });
    };

    const measureBoxes = async (): Promise<Map<string, PillBox> | null> => {
      const tr = await trackRef.value?.measure();
      if (!tr || tr.width <= 0) return null;
      const entries = [...segRefs.entries()];
      const measured = await Promise.all(entries.map(async ([k, hdl]) => [k, await hdl.measure()] as const));
      const out = new Map<string, PillBox>();
      for (const [k, r] of measured) {
        if (r && r.width > 0 && r.height > 0) {
          out.set(k, {
            x: Math.round(r.x - tr.x),
            y: Math.round(r.y - tr.y),
            w: Math.round(r.width),
            h: Math.round(r.height),
          });
        }
      }
      return out;
    };

    const syncPositions = async (snapActive: boolean) => {
      if (measuring) return;
      measuring = true;
      try {
        const boxes = await measureBoxes();
        if (!boxes) return;
        cachedBoxes = boxes;
        const cur = boxes.get(String(p.modelValue));
        if (cur) {
          if (!indicatorReady.value) {
            indicatorReady.value = true;
            applyGlide(cur, false);
          } else if (snapActive) {
            applyGlide(cur, false);
          } else if (!lastBox || Math.abs(lastBox.x - cur.x) >= 1 || Math.abs(lastBox.w - cur.w) >= 1) {
            applyGlide(cur, getMotionProfile() !== 'off');
          }
        }
      } finally {
        measuring = false;
      }
    };

    onMounted(() => {
      void nextTick(() => syncPositions(true));
    });

    watch(
      () => String(p.modelValue),
      (nowKey, oldKey) => {
        if (nowKey === oldKey) return;
        const nextBox = cachedBoxes.get(nowKey);
        if (nextBox && indicatorReady.value) {
          applyGlide(nextBox, getMotionProfile() !== 'off');
          void nextTick(() => syncPositions(false));
        } else {
          void nextTick(async () => {
            const boxes = await measureBoxes();
            if (!boxes) return;
            cachedBoxes = boxes;
            const hit = boxes.get(String(p.modelValue));
            if (hit) {
              const wasReady = indicatorReady.value;
              indicatorReady.value = true;
              applyGlide(hit, wasReady && getMotionProfile() !== 'off');
            }
          });
        }
      },
    );

    const pick = (opt: SegmentOption<any>) => {
      if (opt.disabled || opt.value === p.modelValue) return;
      p['onUpdate:modelValue']?.(opt.value);
      p.onChange?.(opt.value);
    };

    return () => {
      const m = SIZE_METRICS[p.size ?? 'sm'];
      const innerH = Math.max(18, m.h - 4);
      const box = pillBox.value;
      return h('view', {
        ref: trackRef,
        ariaLabel: p.ariaLabel,
        class: `relative row items-center gap-2 p-2 rounded-${m.radius + 1} bg-control border-1 border-line ${p.block ? 'grow' : ''} ${p.class ?? ''}`,
        style: p.style,
      }, [
        indicatorReady.value && box
          ? h('view', {
              key: '__seg_pill__',
              ref: indicatorRef,
              ariaHidden: true,
              class: `absolute rounded-${m.radius} bg-panel border-1 border-line shadow-sm`,
              style: { left: 0, top: box.y, width: box.w, height: box.h, zIndex: 0 },
            })
          : null,
        ...p.options.map(opt => {
          const active = opt.value === p.modelValue;
          const useStatic = active && !indicatorReady.value;
          const k = String(opt.value);
          return h('view', {
            key: k,
            ref: (el: any) => {
              if (el && typeof el.measure === 'function') segRefs.set(k, el as NodeHandle);
              else segRefs.delete(k);
            },
            role: 'button',
            ariaLabel: opt.label,
            class: `row items-center justify-center gap-5 px-${m.px} h-${innerH} rounded-${m.radius} ${p.block ? 'grow' : ''} ${useStatic ? 'bg-panel border-1 border-line' : ''}`,
            style: { zIndex: 1 },
            hoverClass: opt.disabled || active ? undefined : 'text-text',
            onClick: (e: ClickEvent) => { e.stopPropagation(); pick(opt); },
          }, [
            opt.icon ? h(UiIcon, { name: opt.icon, size: m.icon - 1, class: active ? 'text-accent' : 'text-muted' }) : null,
            h('text', { class: `text-${m.font} ${active ? 'text-text' : 'text-muted'}` }, opt.label),
          ]);
        }),
      ]);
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
