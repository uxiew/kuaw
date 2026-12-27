// @kuaw/ui 数据展示与版式容器组件族：
// Badge / Kbd / Separator / Card (+Header/Title/Description/Content/Footer) / Alert / Avatar / Empty / Progress / Spinner / Skeleton / Collapsible / Accordion。
import {
  computed, defineComponent, h, nextTick, onBeforeUnmount, onMounted, ref, shallowRef, watch,
  type FunctionalComponent, type PropType, type SlotsType, type VNodeChild,
} from '@vue/runtime-core';
import { animateNode, cancelAnimation, os, type AnimSpec, type StyleProps } from '@kuaw/runtime';
import { KuawTransition, type BaseProps, type ClickEvent } from '@kuaw/vue';
import { UiIcon, type UiIconName } from './icons.ts';
import { ensureUiTokens, toneDotClass, toneSurfaceClass, type UiTone } from './tokens.ts';

function syncLoopAnim(target: { value: { id?: number } | null }, active: boolean, spec: AnimSpec): void {
  const id = target.value?.id;
  if (!id) return;
  if (active) animateNode(id, spec);
  else cancelAnimation(id);
}

export interface BadgeProps extends BaseProps {
  tone?: UiTone;
  dot?: boolean;
  /** 开启后圆点或徽章在 C11 VSync 主线程做柔和呼吸闪烁（零 JS 定时器，用于 blocked/attention 提醒） */
  pulse?: boolean;
  mono?: boolean;
  label?: string;
}

const PulseDot = /* @__PURE__ */ defineComponent({
  props: { cls: String },
  setup(p) {
    const r = ref<{ id?: number } | null>(null);
    onMounted(() =>
      nextTick(() => {
        if (r.value?.id) {
          animateNode(r.value.id, {
            from: { opacity: 0.35, scale: 0.85 },
            to: { opacity: 1, scale: 1.15 },
            duration: 720,
            easing: 'ease-in-out',
            loop: true,
            alternate: true,
          });
        }
      }),
    );
    onBeforeUnmount(() => { if (r.value?.id) cancelAnimation(r.value.id); });
    return () => h('view', { ref: r, class: p.cls });
  },
});

export const Badge: FunctionalComponent<BadgeProps> = /* @__PURE__ */ Object.assign(
  ((p: BadgeProps, { slots }: { slots: { default?: () => VNodeChild } }) => {
    const tone = p.tone ?? 'neutral';
    const dotCls = `w-6 h-6 rounded-3 ${toneDotClass(tone)}`;
    return h('view', {
      class: `row items-center gap-4 px-6 h-20 rounded-10 border-1 ${toneSurfaceClass(tone)} ${p.class ?? ''}`,
      style: p.style,
      ariaLabel: p.ariaLabel,
      onClick: p.onClick,
    }, [
      p.pulse ? h(PulseDot, { cls: dotCls }) : p.dot ? h('view', { class: dotCls }) : null,
      h('text', { class: `text-11 ${p.mono ? 'mono' : 'bold'}` }, [p.label ?? slots.default?.()]),
    ]);
  }) as FunctionalComponent<BadgeProps>,
  { props: ['tone', 'dot', 'pulse', 'mono', 'label', 'ariaLabel', 'class', 'style', 'onClick'] as any },
);

export interface KbdProps extends BaseProps {
  /** 快捷键表达式，例如 "Mod+Shift+P" 会按当前平台自动渲染为 "⌘⇧P" 或 "Ctrl+Shift+P" */
  shortcut?: string;
}

export function formatShortcutLabel(shortcut: string): string {
  const plat = os.platform();
  const isMac = plat === 'macos' || plat === 'ios';
  const parts = shortcut.split('+').map(s => s.trim()).filter(Boolean);
  if (isMac) {
    return parts.map(p => {
      const low = p.toLowerCase();
      if (low === 'mod' || low === 'cmd' || low === 'meta' || low === 'command') return '⌘';
      if (low === 'shift') return '⇧';
      if (low === 'alt' || low === 'opt' || low === 'option') return '⌥';
      if (low === 'ctrl' || low === 'control') return '⌃';
      if (low === 'enter' || low === 'return') return '↵';
      if (low === 'escape' || low === 'esc') return 'Esc';
      if (low === 'backspace') return '⌫';
      return p.length === 1 ? p.toUpperCase() : p;
    }).join('');
  }
  return parts.map(p => {
    const low = p.toLowerCase();
    if (low === 'mod') return 'Ctrl';
    if (low === 'cmd' || low === 'meta') return 'Win';
    if (low === 'alt' || low === 'opt') return 'Alt';
    if (low === 'shift') return 'Shift';
    if (low === 'ctrl' || low === 'control') return 'Ctrl';
    return p.length === 1 ? p.toUpperCase() : p;
  }).join('+');
}

export const Kbd: FunctionalComponent<KbdProps> = /* @__PURE__ */ Object.assign(
  ((p: KbdProps, { slots }: { slots: { default?: () => VNodeChild } }) => {
    const text = p.shortcut ? formatShortcutLabel(p.shortcut) : undefined;
    return h('view', {
      class: `row items-center justify-center px-5 h-18 rounded-4 bg-control border-1 border-line ${p.class ?? ''}`,
      style: p.style,
    }, [
      h('text', { class: 'text-10 mono text-muted' }, [text ?? slots.default?.()]),
    ]);
  }) as FunctionalComponent<KbdProps>,
  { props: ['shortcut', 'class', 'style'] as any },
);

export interface SeparatorProps extends BaseProps {
  orientation?: 'horizontal' | 'vertical';
  label?: string;
}

export const Separator: FunctionalComponent<SeparatorProps> = /* @__PURE__ */ Object.assign(
  ((p: SeparatorProps) => {
    if (p.orientation === 'vertical') {
      return h('view', {
        ariaHidden: true,
        class: `w-1 bg-line ${p.class ?? ''}`,
        style: p.style,
      });
    }
    if (p.label) {
      return h('view', { class: `row items-center gap-8 ${p.class ?? ''}`, style: p.style }, [
        h('view', { class: 'h-1 bg-line grow' }),
        h('text', { class: 'text-11 text-muted' }, p.label),
        h('view', { class: 'h-1 bg-line grow' }),
      ]);
    }
    return h('view', {
      ariaHidden: true,
      class: `h-1 bg-line ${p.class ?? ''}`,
      style: p.style,
    });
  }) as FunctionalComponent<SeparatorProps>,
  { props: ['orientation', 'label', 'class', 'style'] as any },
);

function boxSlot(name: string, defaultClass: string): FunctionalComponent<BaseProps> {
  const fn: FunctionalComponent<BaseProps> = (p, { slots }) =>
    h('view', {
      class: `${defaultClass} ${p.class ?? ''}`,
      style: p.style,
      hoverClass: p.hoverClass,
      hoverStyle: p.hoverStyle,
      ariaLabel: p.ariaLabel,
      role: p.role,
      onClick: p.onClick,
      onContextmenu: p.onContextmenu,
    }, slots.default?.());
  fn.displayName = name;
  fn.props = ['class', 'style', 'hoverClass', 'hoverStyle', 'ariaLabel', 'role', 'onClick', 'onContextmenu'] as any;
  return fn;
}

function textSlot(name: string, defaultClass: string): FunctionalComponent<BaseProps> {
  const fn: FunctionalComponent<BaseProps> = (p, { slots }) =>
    h('text', {
      class: `${defaultClass} ${p.class ?? ''}`,
      style: p.style,
      selectable: p.selectable,
      ariaLabel: p.ariaLabel,
      onClick: p.onClick,
    }, slots.default?.());
  fn.displayName = name;
  fn.props = ['class', 'style', 'selectable', 'ariaLabel', 'onClick'] as any;
  return fn;
}

export const Card = /* @__PURE__ */ boxSlot('Card', 'col gap-10 p-14 rounded-8 border-1 border-line bg-panel');
export const CardHeader = /* @__PURE__ */ boxSlot('CardHeader', 'col gap-4');
export const CardTitle = /* @__PURE__ */ textSlot('CardTitle', 'text-14 bold text-text');
export const CardDescription = /* @__PURE__ */ textSlot('CardDescription', 'text-12 text-muted wrap');
export const CardContent = /* @__PURE__ */ boxSlot('CardContent', 'col gap-8');
export const CardFooter = /* @__PURE__ */ boxSlot('CardFooter', 'row items-center justify-end gap-8 pt-4');

export interface AlertProps extends BaseProps {
  tone?: UiTone;
  title?: string;
  description?: string;
  icon?: UiIconName;
  closable?: boolean;
  onClose?: () => void;
}

const TONE_ICONS: Record<UiTone, UiIconName> = {
  neutral: 'info',
  accent: 'spark',
  info: 'info',
  success: 'checkCircle',
  warning: 'alertTriangle',
  danger: 'alertCircle',
};

export const Alert = /* @__PURE__ */ defineComponent({
  name: 'Alert',
  props: {
    tone: { type: String as PropType<UiTone>, default: 'info' },
    title: { type: String, default: undefined },
    description: { type: String, default: undefined },
    icon: { type: String as PropType<UiIconName>, default: undefined },
    closable: { type: Boolean, default: false },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: ['close'],
  slots: Object as SlotsType<{ default?: Record<string, never>; action?: Record<string, never> }>,
  setup(p, { emit, slots }) {
    return () => {
      const surface = toneSurfaceClass(p.tone);
      const ic = p.icon ?? TONE_ICONS[p.tone];
      return h('view', {
        class: `row items-start gap-10 p-12 rounded-7 border-1 ${surface} ${p.class ?? ''}`,
        style: p.style,
      }, [
        h(UiIcon, { name: ic, size: 16, class: 'mt-1' }),
        h('view', { class: 'col gap-3 grow' }, [
          p.title ? h('text', { class: 'text-13 bold' }, p.title) : null,
          p.description ? h('text', { class: 'text-12 text-text wrap' }, p.description) : null,
          slots.default?.(),
        ]),
        slots.action?.(),
        p.closable
          ? h('view', {
              role: 'button',
              ariaLabel: '关闭提示',
              class: 'row items-center justify-center w-20 h-20 rounded-4',
              hoverClass: 'bg-control',
              onClick: () => emit('close'),
            }, [h(UiIcon, { name: 'close', size: 12 })])
          : null,
      ]);
    };
  },
});

export interface AvatarProps extends BaseProps {
  name?: string;
  src?: string;
  size?: number;
  tone?: UiTone;
}

export const Avatar: FunctionalComponent<AvatarProps> = /* @__PURE__ */ Object.assign(
  ((p: AvatarProps) => {
    const sz = Math.max(18, Math.round(p.size ?? 28));
    const r = Math.round(sz / 2);
    const initials = (p.name ?? '?')
      .trim()
      .split(/\s+/)
      .slice(0, 2)
      .map(s => [...s][0] ?? '')
      .join('')
      .toUpperCase() || '?';
    if (p.src) {
      return h('image', {
        src: p.src,
        fit: 'cover',
        alt: p.name,
        class: `w-${sz} h-${sz} rounded-${r} border-1 border-line ${p.class ?? ''}`,
        style: p.style,
      });
    }
    const surface = toneSurfaceClass(p.tone ?? 'accent');
    return h('view', {
      ariaLabel: p.name,
      class: `row items-center justify-center w-${sz} h-${sz} rounded-${r} border-1 ${surface} ${p.class ?? ''}`,
      style: p.style,
    }, [
      h('text', { class: `text-${Math.max(10, Math.round(sz * 0.42))} bold` }, initials),
    ]);
  }) as FunctionalComponent<AvatarProps>,
  { props: ['name', 'src', 'size', 'tone', 'class', 'style'] as any },
);

export interface EmptyProps extends BaseProps {
  icon?: UiIconName;
  title: string;
  description?: string;
}

export const Empty = /* @__PURE__ */ defineComponent({
  name: 'Empty',
  props: {
    icon: { type: String as PropType<UiIconName>, default: 'layers' },
    title: { type: String, required: true },
    description: { type: String, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { slots }) {
    return () =>
      h('view', {
        class: `col items-center justify-center gap-8 p-24 rounded-8 border-1 border-line bg-panel ${p.class ?? ''}`,
        style: p.style,
      }, [
        h('view', { class: 'row items-center justify-center w-36 h-36 rounded-18 bg-control border-1 border-line' }, [
          h(UiIcon, { name: p.icon, size: 18, class: 'text-muted' }),
        ]),
        h('text', { class: 'text-13 bold text-text text-center' }, p.title),
        p.description ? h('text', { class: 'text-12 text-muted text-center wrap max-w-360' }, p.description) : null,
        slots.default ? h('view', { class: 'row items-center gap-8 pt-4' }, slots.default()) : null,
      ]);
  },
});

export interface ProgressProps extends BaseProps {
  value: number;
  max?: number;
  tone?: UiTone;
  height?: number;
  showValue?: boolean;
  label?: string;
}

export const Progress: FunctionalComponent<ProgressProps> = /* @__PURE__ */ Object.assign(
  ((p: ProgressProps) => {
    ensureUiTokens();
    const max = p.max && p.max > 0 ? p.max : 100;
    const ratio = Math.min(1, Math.max(0, p.value / max));
    const pct = Math.round(ratio * 100);
    const barH = Math.max(4, Math.round(p.height ?? 8));
    const rad = Math.round(barH / 2);
    const fillCls = toneDotClass(p.tone ?? 'accent');
    const fillGrow = Math.max(0, Math.round(ratio * 1000));
    const restGrow = Math.max(0, 1000 - fillGrow);
    return h('view', { class: `col gap-4 ${p.class ?? ''}`, style: p.style }, [
      p.label || p.showValue
        ? h('view', { class: 'row items-center justify-between' }, [
            p.label ? h('text', { class: 'text-12 text-text' }, p.label) : h('view'),
            p.showValue ? h('text', { class: 'text-11 mono text-muted' }, `${pct}%`) : null,
          ])
        : null,
      h('view', {
        ariaLabel: p.ariaLabel ?? `${p.label ?? '进度'} ${pct}%`,
        class: `row h-${barH} rounded-${rad} bg-control border-1 border-line`,
      }, [
        fillGrow > 0 ? h('view', { class: `rounded-${rad} ${fillCls}`, style: { flexGrow: fillGrow } }) : null,
        restGrow > 0 ? h('view', { style: { flexGrow: restGrow } }) : null,
      ]),
    ]);
  }) as FunctionalComponent<ProgressProps>,
  { props: ['value', 'max', 'tone', 'height', 'showValue', 'label', 'class', 'style', 'ariaLabel'] as any },
);

const SPINNER_ARC_PATH = 'M12 2.5a9.5 9.5 0 1 1-6.72 2.78';

export const Spinner = /* @__PURE__ */ defineComponent({
  name: 'Spinner',
  props: {
    size: { type: Number, default: 14 },
    animated: { type: Boolean, default: true },
    class: { type: null as unknown as PropType<any>, default: undefined },
    ariaLabel: { type: String, default: '加载中' },
  },
  setup(p) {
    const svgRef = ref<{ id?: number } | null>(null);
    // 由 C11 VSync 主线程连续旋转（KANIM_ROTATE + KANIM_DLY_LOOP + KANIM_FORCE），零 JS 定时器唤醒
    const syncSpin = () =>
      syncLoopAnim(svgRef, p.animated, {
        from: { rotate: 0 },
        to: { rotate: 360 },
        duration: 860,
        easing: 'linear',
        loop: true,
        force: true,
      });
    onMounted(() => { void nextTick(syncSpin); });
    watch(() => p.animated, () => { void nextTick(syncSpin); });
    onBeforeUnmount(() => { if (svgRef.value?.id) cancelAnimation(svgRef.value.id); });
    return () =>
      h('svg', {
        ref: svgRef,
        ariaLabel: p.ariaLabel,
        class: `w-${p.size} h-${p.size} ${p.class ?? 'text-accent'}`,
        viewBox: [24, 24],
        d: SPINNER_ARC_PATH,
        strokeWidth: 2.3,
      });
  },
});

export interface SkeletonProps extends BaseProps {
  width?: number;
  height?: number;
  rounded?: number;
  animated?: boolean;
}

export const Skeleton = /* @__PURE__ */ defineComponent({
  name: 'Skeleton',
  props: {
    width: { type: Number, default: undefined },
    height: { type: Number, default: 16 },
    rounded: { type: Number, default: 6 },
    animated: { type: Boolean, default: true },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  setup(p) {
    const boxRef = ref<{ id?: number } | null>(null);
    const syncBreath = () =>
      syncLoopAnim(boxRef, p.animated, {
        from: { opacity: 0.38 },
        to: { opacity: 0.9 },
        duration: 880,
        easing: 'ease-in-out',
        loop: true,
        alternate: true,
      });
    onMounted(() => { void nextTick(syncBreath); });
    watch(() => p.animated, () => { void nextTick(syncBreath); });
    onBeforeUnmount(() => { if (boxRef.value?.id) cancelAnimation(boxRef.value.id); });
    return () =>
      h('view', {
        ref: boxRef,
        ariaHidden: true,
        class: `bg-control border-1 border-line rounded-${p.rounded} ${p.class ?? ''}`,
        style: {
          ...p.style,
          ...(p.width !== undefined ? { width: p.width } : {}),
          height: p.height,
        },
      });
  },
});

export const Collapsible = /* @__PURE__ */ defineComponent({
  name: 'Collapsible',
  props: {
    open: { type: Boolean, default: undefined },
    defaultOpen: { type: Boolean, default: false },
    title: { type: String, default: undefined },
    disabled: { type: Boolean, default: false },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: ['update:open', 'toggle'],
  slots: Object as SlotsType<{
    trigger?: { open: boolean; toggle: () => void };
    default?: Record<string, never>;
  }>,
  setup(p, { emit, slots }) {
    const inner = shallowRef(p.defaultOpen);
    const isOpen = computed(() => (p.open !== undefined ? p.open : inner.value));
    const toggle = () => {
      if (p.disabled) return;
      const next = !isOpen.value;
      if (p.open === undefined) inner.value = next;
      emit('update:open', next);
      emit('toggle', next);
    };
    return () =>
      h('view', { class: `col gap-6 ${p.class ?? ''}`, style: p.style }, [
        slots.trigger
          ? slots.trigger({ open: isOpen.value, toggle })
          : h('view', {
              role: 'button',
              ariaLabel: p.title,
              class: 'row items-center justify-between px-8 h-28 rounded-6 bg-control border-1 border-line',
              hoverClass: p.disabled ? undefined : 'bg-panel border-accent',
              onClick: () => toggle(),
            }, [
              h('text', { class: 'text-12 bold text-text ellipsis grow' }, p.title ?? ''),
              h(UiIcon, { name: isOpen.value ? 'chevronDown' : 'chevronRight', size: 13, class: 'text-muted' }),
            ]),
        h(KuawTransition, { preset: 'collapse', duration: 150 }, {
          default: () => (isOpen.value ? h('view', { class: 'col' }, slots.default?.()) : null),
        }),
      ]);
  },
});

export interface AccordionItem {
  readonly key: string;
  readonly title: string;
  readonly content?: string;
  readonly badge?: string;
  readonly disabled?: boolean;
}

export const Accordion = /* @__PURE__ */ defineComponent({
  name: 'Accordion',
  props: {
    items: { type: Array as PropType<readonly AccordionItem[]>, required: true },
    modelValue: { type: [String, Array] as PropType<string | readonly string[]>, default: undefined },
    multiple: { type: Boolean, default: false },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['update:modelValue'],
  slots: Object as SlotsType<{ item?: { item: AccordionItem; open: boolean } }>,
  setup(p, { emit, slots }) {
    const inner = shallowRef<string[]>([]);
    const openSet = computed(() => {
      const mv = p.modelValue;
      if (mv === undefined) return new Set(inner.value);
      return new Set(Array.isArray(mv) ? mv : mv ? [mv] : []);
    });
    const toggle = (it: AccordionItem) => {
      if (it.disabled) return;
      const cur = new Set(openSet.value);
      if (cur.has(it.key)) cur.delete(it.key);
      else {
        if (!p.multiple) cur.clear();
        cur.add(it.key);
      }
      const arr = [...cur];
      if (p.modelValue === undefined) inner.value = arr;
      emit('update:modelValue', p.multiple ? arr : (arr[0] ?? ''));
    };
    return () =>
      h('view', { class: `col rounded-8 border-1 border-line bg-panel ${p.class ?? ''}` },
        p.items.map((it, idx) => {
          const open = openSet.value.has(it.key);
          return h('view', { key: it.key, class: 'col' }, [
            idx > 0 ? h('view', { class: 'h-1 bg-line' }) : null,
            h('view', {
              role: 'button',
              ariaLabel: it.title,
              class: `row items-center justify-between px-12 h-34 ${it.disabled ? 'text-muted' : ''}`,
              hoverClass: it.disabled ? undefined : 'bg-control',
              onClick: (e: ClickEvent) => { e.stopPropagation(); toggle(it); },
            }, [
              h('view', { class: 'row items-center gap-8 grow' }, [
                h(UiIcon, { name: open ? 'chevronDown' : 'chevronRight', size: 13, class: 'text-muted' }),
                h('text', { class: 'text-13 bold ellipsis grow' }, it.title),
                it.badge ? h(Badge, { label: it.badge, tone: 'neutral' }) : null,
              ]),
            ]),
            h(KuawTransition, { preset: 'collapse', duration: 150 }, {
              default: () =>
                open
                  ? h('view', { class: 'col px-14 pb-12 pt-2 gap-6' }, [
                      slots.item
                        ? slots.item({ item: it, open })
                        : (it.content ? h('text', { class: 'text-12 text-muted wrap' }, it.content) : null),
                    ])
                  : null,
            }),
          ]);
        }),
      );
  },
});
