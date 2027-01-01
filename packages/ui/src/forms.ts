// @kuaw/ui 表单与高频交互控件组件族：
// UiButton / Label / Field / Checkbox (含 indeterminate) / Switch / RadioGroup / Slider / NumberInput / Textarea / InputGroup / Combobox。
import {
  computed, defineComponent, h, inject, nextTick, onBeforeUnmount, ref, shallowRef, watch,
  type FunctionalComponent, type PropType, type SlotsType, type VNode, type VNodeChild,
} from '@vue/runtime-core';
import { getMotionProfile, type StyleProps } from '@kuaw/runtime';
import {
  Input, KUAW_MODAL_SCOPE, Overlay, useAnimate, useHotkey, useViewport,
  type BaseProps, type ClickEvent, type DragEvent, type InputHandle, type NodeHandle,
} from '@kuaw/vue';
import { Spinner } from './display.ts';
import { UiIcon, type UiIconName } from './icons.ts';
import { ensureUiTokens, SIZE_METRICS, type UiButtonVariant, type UiSize } from './tokens.ts';

export interface UiButtonProps extends BaseProps {
  variant?: UiButtonVariant;
  size?: UiSize;
  icon?: UiIconName;
  trailingIcon?: UiIconName;
  loading?: boolean;
  disabled?: boolean;
  block?: boolean;
  label?: string;
}

export const UiButton = /* @__PURE__ */ defineComponent({
  name: 'UiButton',
  props: {
    variant: { type: String as PropType<UiButtonVariant>, default: 'secondary' },
    size: { type: String as PropType<UiSize>, default: 'md' },
    icon: { type: String as PropType<UiIconName>, default: undefined },
    trailingIcon: { type: String as PropType<UiIconName>, default: undefined },
    loading: { type: Boolean, default: false },
    disabled: { type: Boolean, default: false },
    block: { type: Boolean, default: false },
    label: { type: String, default: undefined },
    ariaLabel: { type: String, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
    hoverClass: { type: String, default: undefined },
    activeClass: { type: String, default: undefined },
  },
  emits: ['click'],
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { emit, slots }) {
    const btnRef = ref<NodeHandle | null>(null);
    const anim = useAnimate();
    return () => {
      ensureUiTokens();
      const m = SIZE_METRICS[p.size];
      const off = p.disabled || p.loading;
      let vCls = 'bg-control border-1 border-line text-text';
      let hCls: string | undefined = 'bg-panel border-accent';
      let aCls: string | undefined = 'bg-select border-accent';
      if (p.variant === 'primary') {
        vCls = 'bg-accent border-1 border-accent text-accentFg';
        hCls = 'bg-accent border-text';
        aCls = 'bg-accent border-accentFg';
      } else if (p.variant === 'outline') {
        vCls = 'bg-panel border-1 border-line text-text';
        hCls = 'bg-control border-accent';
        aCls = 'bg-select border-accent';
      } else if (p.variant === 'ghost') {
        vCls = 'bg-transparent text-text';
        hCls = 'bg-control';
        aCls = 'bg-select';
      } else if (p.variant === 'destructive') {
        vCls = 'bg-danger border-1 border-danger text-dangerFg';
        hCls = 'bg-danger border-text';
        aCls = 'bg-danger border-dangerFg';
      }
      if (off) {
        vCls = 'bg-control border-1 border-line text-muted';
        hCls = undefined;
        aCls = undefined;
      }
      const textCls = p.variant === 'primary' && !off
        ? `text-${m.font} bold text-accentFg`
        : p.variant === 'destructive' && !off
          ? `text-${m.font} bold text-dangerFg`
          : off
            ? `text-${m.font} text-muted`
            : `text-${m.font} bold text-text`;
      const iconToneCls = p.variant === 'primary' && !off
        ? 'text-accentFg'
        : p.variant === 'destructive' && !off
          ? 'text-dangerFg'
          : off
            ? 'text-muted'
            : 'text-text';
      const children: VNodeChild[] = [];
      if (p.loading) children.push(h(Spinner, { size: m.icon, class: iconToneCls }));
      else if (p.icon) children.push(h(UiIcon, { name: p.icon, size: m.icon, class: iconToneCls }));
      const body = p.label ?? slots.default?.();
      if (body !== undefined && body !== null) {
        children.push(h('text', { class: textCls }, [body]));
      }
      if (p.trailingIcon) children.push(h(UiIcon, { name: p.trailingIcon, size: m.icon, class: iconToneCls }));
      return h('view', {
        ref: btnRef,
        role: 'button',
        ariaLabel: p.ariaLabel ?? p.label,
        class: `row items-center justify-center gap-${m.gap} px-${m.px} h-${m.h} rounded-${m.radius} ${vCls} ${p.block ? 'grow' : ''} ${p.class ?? ''}`,
        style: p.style,
        hoverClass: off ? undefined : (p.hoverClass ?? hCls),
        activeClass: off ? undefined : (p.activeClass ?? aCls),
        onClick: (e: ClickEvent) => {
          if (!off) {
            if (getMotionProfile() !== 'off') {
              void anim(btnRef, { from: { scale: 0.965 }, to: { scale: 1 }, duration: 135, easing: 'spring' });
            }
            emit('click', e);
          }
        },
      }, children);
    };
  },
});

export interface LabelProps extends BaseProps {
  text?: string;
  required?: boolean;
  hint?: string;
}

export const Label: FunctionalComponent<LabelProps> = /* @__PURE__ */ Object.assign(
  ((p: LabelProps, { slots }: { slots: { default?: () => VNodeChild } }) => {
    ensureUiTokens();
    return h('view', { class: `row items-center justify-between gap-6 ${p.class ?? ''}`, style: p.style }, [
      h('view', { class: 'row items-center gap-3' }, [
        h('text', { class: 'text-12 bold text-text' }, [p.text ?? slots.default?.()]),
        p.required ? h('text', { class: 'text-12 bold text-danger' }, '*') : null,
      ]),
      p.hint ? h('text', { class: 'text-11 text-muted' }, p.hint) : null,
    ]);
  }) as FunctionalComponent<LabelProps>,
  { props: ['text', 'required', 'hint', 'class', 'style'] as any },
);

export interface FieldProps extends BaseProps {
  label?: string;
  description?: string;
  error?: string;
  required?: boolean;
  hint?: string;
}

export const Field = /* @__PURE__ */ defineComponent({
  name: 'Field',
  props: {
    label: { type: String, default: undefined },
    description: { type: String, default: undefined },
    error: { type: String, default: undefined },
    required: { type: Boolean, default: false },
    hint: { type: String, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { slots }) {
    return () => {
      ensureUiTokens();
      return h('view', { class: `col gap-5 ${p.class ?? ''}`, style: p.style }, [
        p.label ? h(Label, { text: p.label, required: p.required, hint: p.hint }) : null,
        slots.default?.(),
        p.error
          ? h('text', { class: 'text-11 text-danger wrap' }, p.error)
          : (p.description ? h('text', { class: 'text-11 text-muted wrap' }, p.description) : null),
      ]);
    };
  },
});

export const Checkbox = /* @__PURE__ */ defineComponent({
  name: 'Checkbox',
  props: {
    modelValue: { type: Boolean, default: false },
    indeterminate: { type: Boolean, default: false },
    label: { type: String, default: undefined },
    description: { type: String, default: undefined },
    disabled: { type: Boolean, default: false },
    ariaLabel: { type: String, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['update:modelValue', 'change'],
  setup(p, { emit }) {
    const toggle = () => {
      if (p.disabled) return;
      const next = p.indeterminate ? true : !p.modelValue;
      emit('update:modelValue', next);
      emit('change', next);
    };
    return () => {
      ensureUiTokens();
      const active = p.indeterminate || p.modelValue;
      const boxCls = p.disabled
        ? 'bg-control border-1 border-line'
        : active
          ? 'bg-accent border-1 border-accent'
          : 'bg-field border-1 border-line';
      return h('view', {
        role: 'button',
        ariaLabel: p.ariaLabel ?? p.label,
        class: `row items-start gap-8 ${p.class ?? ''}`,
        onClick: (e: ClickEvent) => { e.stopPropagation(); toggle(); },
      }, [
        h('view', {
          class: `row items-center justify-center w-16 h-16 rounded-4 mt-1 ${boxCls}`,
          hoverClass: p.disabled ? undefined : 'border-accent',
        }, [
          p.indeterminate
            ? h(UiIcon, { name: 'minus', size: 11, strokeWidth: 2.5, class: p.disabled ? 'text-muted' : 'text-accentFg' })
            : p.modelValue
              ? h(UiIcon, { name: 'check', size: 11, strokeWidth: 2.5, class: p.disabled ? 'text-muted' : 'text-accentFg' })
              : null,
        ]),
        p.label || p.description
          ? h('view', { class: 'col gap-2' }, [
              p.label ? h('text', { class: `text-13 ${p.disabled ? 'text-muted' : 'text-text'}` }, p.label) : null,
              p.description ? h('text', { class: 'text-11 text-muted wrap' }, p.description) : null,
            ])
          : null,
      ]);
    };
  },
});

export const Switch = /* @__PURE__ */ defineComponent({
  name: 'Switch',
  props: {
    modelValue: { type: Boolean, default: false },
    label: { type: String, default: undefined },
    disabled: { type: Boolean, default: false },
    size: { type: String as PropType<'sm' | 'md'>, default: 'md' },
    ariaLabel: { type: String, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['update:modelValue', 'change'],
  setup(p, { emit }) {
    const knobRef = ref<NodeHandle | null>(null);
    const anim = useAnimate();
    watch(
      () => p.modelValue,
      (now, was) => {
        if (now === was || getMotionProfile() === 'off') return;
        const travel = p.size === 'sm' ? 12 : 16;
        void nextTick(() => {
          void anim(knobRef, {
            from: { x: now ? -travel : travel, scale: 0.92 },
            to: { x: 0, scale: 1 },
            duration: 185,
            easing: 'spring',
          });
        });
      },
    );
    const toggle = () => {
      if (p.disabled) return;
      const next = !p.modelValue;
      emit('update:modelValue', next);
      emit('change', next);
    };
    return () => {
      const w = p.size === 'sm' ? 30 : 36;
      const hgt = p.size === 'sm' ? 18 : 20;
      const knob = p.size === 'sm' ? 14 : 16;
      const rad = Math.round(hgt / 2);
      const kRad = Math.round(knob / 2);
      const trackCls = p.disabled
        ? 'bg-control border-1 border-line'
        : p.modelValue
          ? 'bg-accent border-1 border-accent'
          : 'bg-control border-1 border-line';
      return h('view', {
        role: 'button',
        ariaLabel: p.ariaLabel ?? p.label,
        class: `row items-center gap-8 ${p.class ?? ''}`,
        onClick: (e: ClickEvent) => { e.stopPropagation(); toggle(); },
      }, [
        h('view', {
          class: `row items-center px-2 w-${w} h-${hgt} rounded-${rad} ${p.modelValue ? 'justify-end' : 'justify-start'} ${trackCls}`,
          hoverClass: p.disabled ? undefined : 'border-accent',
        }, [
          h('view', { ref: knobRef, class: `w-${knob} h-${knob} rounded-${kRad} bg-panel` }),
        ]),
        p.label ? h('text', { class: `text-13 ${p.disabled ? 'text-muted' : 'text-text'}` }, p.label) : null,
      ]);
    };
  },
});

export interface RadioOption<T extends string | number = string> {
  readonly label: string;
  readonly value: T;
  readonly description?: string;
  readonly disabled?: boolean;
}

export interface RadioGroupProps<T extends string | number = string> extends BaseProps {
  modelValue?: T;
  'onUpdate:modelValue'?: (v: T) => void;
  onChange?: (v: T) => void;
  options: readonly RadioOption<T>[];
  direction?: 'row' | 'column';
  disabled?: boolean;
}

const RadioGroupImpl = /* @__PURE__ */ defineComponent({
  name: 'RadioGroup',
  props: ['modelValue', 'options', 'direction', 'disabled', 'class', 'style', 'ariaLabel', 'onUpdate:modelValue', 'onChange'] as any,
  setup(p: RadioGroupProps<any>) {
    const pick = (opt: RadioOption<any>) => {
      if (p.disabled || opt.disabled) return;
      p['onUpdate:modelValue']?.(opt.value);
      p.onChange?.(opt.value);
    };
    return () =>
      h('view', {
        class: `${p.direction === 'row' ? 'row items-center wrap gap-12' : 'col gap-8'} ${p.class ?? ''}`,
        style: p.style,
        ariaLabel: p.ariaLabel,
      }, p.options.map(opt => {
        const checked = opt.value === p.modelValue;
        const off = p.disabled || opt.disabled;
        return h('view', {
          key: String(opt.value),
          role: 'button',
          ariaLabel: opt.label,
          class: 'row items-start gap-8',
          onClick: (e: ClickEvent) => { e.stopPropagation(); pick(opt); },
        }, [
          h('view', {
            class: `row items-center justify-center w-16 h-16 rounded-8 mt-1 border-1 ${checked && !off ? 'border-accent bg-select' : 'border-line bg-field'}`,
            hoverClass: off ? undefined : 'border-accent',
          }, [
            checked ? h('view', { class: `w-8 h-8 rounded-4 ${off ? 'bg-muted' : 'bg-accent'}` }) : null,
          ]),
          h('view', { class: 'col gap-2' }, [
            h('text', { class: `text-13 ${off ? 'text-muted' : 'text-text'}` }, opt.label),
            opt.description ? h('text', { class: 'text-11 text-muted wrap' }, opt.description) : null,
          ]),
        ]);
      }));
  },
});

export const RadioGroup = RadioGroupImpl as unknown as <T extends string | number = string>(
  props: RadioGroupProps<T> & { ref?: any },
) => VNode & { __ctx?: { props: RadioGroupProps<T> & { ref?: any } } }; // __ctx 是给模板检查看的，没有它，v-model 会被当成 string | number

export const Slider = /* @__PURE__ */ defineComponent({
  name: 'Slider',
  props: {
    modelValue: { type: Number, required: true },
    min: { type: Number, default: 0 },
    max: { type: Number, default: 100 },
    step: { type: Number, default: 1 },
    disabled: { type: Boolean, default: false },
    label: { type: String, default: undefined },
    showValue: { type: Boolean, default: false },
    ariaLabel: { type: String, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['update:modelValue', 'change'],
  setup(p, { emit }) {
    const trackEl = ref<NodeHandle | null>(null);
    let rectCache: { x: number; width: number } | null = null;

    const clampStep = (raw: number): number => {
      const lo = Math.min(p.min, p.max);
      const hi = Math.max(p.min, p.max);
      const st = p.step > 0 ? p.step : 1;
      const snapped = lo + Math.round((raw - lo) / st) * st;
      const decimals = (String(st).split('.')[1] ?? '').length;
      const fixed = decimals > 0 ? Number(snapped.toFixed(decimals)) : snapped;
      return Math.min(hi, Math.max(lo, fixed));
    };

    const applyX = (winX: number, rect: { x: number; width: number }, final: boolean) => {
      if (p.disabled || rect.width <= 0) return;
      const ratio = Math.min(1, Math.max(0, (winX - rect.x) / rect.width));
      const next = clampStep(p.min + ratio * (p.max - p.min));
      if (next !== p.modelValue) emit('update:modelValue', next);
      if (final) emit('change', next);
    };

    const onDrag = async (e: DragEvent) => {
      if (p.disabled) return;
      if (e.phase === 0 || !rectCache) {
        const m = await trackEl.value?.measure();
        if (m) rectCache = { x: m.x, width: m.width };
      }
      if (rectCache) applyX(e.x, rectCache, e.phase === 2);
      if (e.phase === 2) rectCache = null;
    };

    const stepBy = (delta: number) => {
      if (p.disabled) return;
      const next = clampStep(p.modelValue + delta * (p.step > 0 ? p.step : 1));
      if (next !== p.modelValue) {
        emit('update:modelValue', next);
        emit('change', next);
      }
    };

    return () => {
      const span = Math.max(1e-9, p.max - p.min);
      const ratio = Math.min(1, Math.max(0, (p.modelValue - p.min) / span));
      const fillGrow = Math.max(0, Math.round(ratio * 1000));
      const restGrow = Math.max(0, 1000 - fillGrow);
      return h('view', { class: `col gap-5 ${p.class ?? ''}` }, [
        p.label || p.showValue
          ? h('view', { class: 'row items-center justify-between' }, [
              p.label ? h('text', { class: 'text-12 text-text' }, p.label) : h('view'),
              p.showValue ? h('text', { class: 'text-11 mono text-muted' }, String(p.modelValue)) : null,
            ])
          : null,
        h('view', {
          ref: trackEl as any,
          role: 'button',
          ariaLabel: p.ariaLabel ?? p.label ?? '滑块',
          class: 'row items-center h-20',
          onDrag: (e: DragEvent) => { void onDrag(e); },
        }, [
          h('view', { class: 'row items-center h-6 rounded-3 bg-control border-1 border-line grow' }, [
            fillGrow > 0
              ? h('view', {
                  class: `h-6 rounded-3 ${p.disabled ? 'bg-muted' : 'bg-accent'}`,
                  style: { flexGrow: fillGrow },
                })
              : null,
            h('view', {
              class: `w-14 h-14 rounded-7 bg-panel border-2 ${p.disabled ? 'border-line' : 'border-accent'}`,
            }),
            restGrow > 0 ? h('view', { style: { flexGrow: restGrow } }) : null,
          ]),
        ]),
        h('view', { class: 'row items-center justify-between' }, [
          h('view', {
            role: 'button',
            ariaLabel: '减小滑块值',
            class: 'px-4 py-1 rounded-3',
            hoverClass: p.disabled ? undefined : 'bg-control',
            onClick: () => stepBy(-1),
          }, [h('text', { class: 'text-10 mono text-muted' }, String(p.min))]),
          h('view', {
            role: 'button',
            ariaLabel: '增大滑块值',
            class: 'px-4 py-1 rounded-3',
            hoverClass: p.disabled ? undefined : 'bg-control',
            onClick: () => stepBy(1),
          }, [h('text', { class: 'text-10 mono text-muted' }, String(p.max))]),
        ]),
      ]);
    };
  },
});

export const NumberInput = /* @__PURE__ */ defineComponent({
  name: 'NumberInput',
  props: {
    modelValue: { type: Number, required: true },
    min: { type: Number, default: -Infinity },
    max: { type: Number, default: Infinity },
    step: { type: Number, default: 1 },
    disabled: { type: Boolean, default: false },
    ariaLabel: { type: String, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['update:modelValue', 'change'],
  setup(p, { emit }) {
    const clamp = (v: number): number => {
      if (!Number.isFinite(v)) return p.modelValue;
      return Math.min(p.max, Math.max(p.min, v));
    };
    const bump = (dir: 1 | -1) => {
      if (p.disabled) return;
      const st = p.step > 0 ? p.step : 1;
      const decimals = (String(st).split('.')[1] ?? '').length;
      const raw = p.modelValue + dir * st;
      const next = clamp(decimals > 0 ? Number(raw.toFixed(decimals)) : raw);
      if (next !== p.modelValue) {
        emit('update:modelValue', next);
        emit('change', next);
      }
    };
    const onText = (txt: string) => {
      if (p.disabled) return;
      const parsed = Number(txt.trim());
      if (txt.trim() !== '' && Number.isFinite(parsed)) {
        const next = clamp(parsed);
        emit('update:modelValue', next);
      }
    };
    return () =>
      h('view', {
        class: `row items-center h-30 rounded-6 bg-field border-1 border-line ${p.class ?? 'w-120'}`,
      }, [
        h('view', {
          role: 'button',
          ariaLabel: '减少数值',
          class: 'row items-center justify-center w-28 h-28 rounded-5',
          hoverClass: p.disabled ? undefined : 'bg-control',
          onClick: () => bump(-1),
        }, [h(UiIcon, { name: 'minus', size: 12, class: p.disabled ? 'text-muted' : 'text-text' })]),
        h(Input, {
          class: 'grow h-28 px-6 text-12 mono text-center bg-transparent border-0',
          ariaLabel: p.ariaLabel,
          modelValue: String(p.modelValue),
          'onUpdate:modelValue': onText,
          onEnter: v => {
            onText(v);
            emit('change', p.modelValue);
          },
        }),
        h('view', {
          role: 'button',
          ariaLabel: '增加数值',
          class: 'row items-center justify-center w-28 h-28 rounded-5',
          hoverClass: p.disabled ? undefined : 'bg-control',
          onClick: () => bump(1),
        }, [h(UiIcon, { name: 'plus', size: 12, class: p.disabled ? 'text-muted' : 'text-text' })]),
      ]);
  },
});

export const Textarea = /* @__PURE__ */ defineComponent({
  name: 'Textarea',
  props: {
    modelValue: { type: String, default: '' },
    placeholder: { type: String, default: undefined },
    rows: { type: Number, default: 4 },
    mono: { type: Boolean, default: false },
    ariaLabel: { type: String, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: ['update:modelValue', 'input'],
  setup(p, { emit }) {
    return () => {
      const hgt = Math.max(56, Math.round(p.rows * 20 + 14));
      return h(Input, {
        multiline: true,
        modelValue: p.modelValue,
        placeholder: p.placeholder,
        ariaLabel: p.ariaLabel,
        class: `p-8 rounded-6 bg-field border-1 border-line text-13 ${p.mono ? 'mono' : ''} ${p.class ?? ''}`,
        style: { height: hgt, ...p.style },
        'onUpdate:modelValue': (v: string) => {
          emit('update:modelValue', v);
          emit('input', v);
        },
      });
    };
  },
});

export const InputGroup = /* @__PURE__ */ defineComponent({
  name: 'InputGroup',
  props: {
    modelValue: { type: String, default: '' },
    placeholder: { type: String, default: undefined },
    prefixIcon: { type: String as PropType<UiIconName>, default: undefined },
    prefixText: { type: String, default: undefined },
    suffixText: { type: String, default: undefined },
    clearable: { type: Boolean, default: false },
    password: { type: Boolean, default: false },
    mono: { type: Boolean, default: false },
    ariaLabel: { type: String, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['update:modelValue', 'enter', 'clear'],
  slots: Object as SlotsType<{
    prefix?: Record<string, never>;
    suffix?: Record<string, never>;
  }>,
  setup(p, { emit, slots, expose }) {
    const inputRef = ref<InputHandle | null>(null);
    expose({ focus: () => inputRef.value?.focus(), blur: () => inputRef.value?.blur() });
    return () =>
      h('view', {
        class: `row items-center gap-6 px-8 h-30 rounded-6 bg-field border-1 border-line ${p.class ?? ''}`,
      }, [
        slots.prefix?.(),
        p.prefixIcon ? h(UiIcon, { name: p.prefixIcon, size: 14, class: 'text-muted' }) : null,
        p.prefixText ? h('text', { class: 'text-12 text-muted' }, p.prefixText) : null,
        h(Input, {
          ref: inputRef as any,
          modelValue: p.modelValue,
          placeholder: p.placeholder,
          password: p.password,
          ariaLabel: p.ariaLabel ?? p.placeholder,
          class: `grow h-28 bg-transparent border-0 text-13 ${p.mono ? 'mono' : ''}`,
          'onUpdate:modelValue': (v: string) => emit('update:modelValue', v),
          onEnter: (v: string) => emit('enter', v),
        }),
        p.clearable && p.modelValue
          ? h('view', {
              role: 'button',
              ariaLabel: '清空输入',
              class: 'row items-center justify-center w-18 h-18 rounded-4',
              hoverClass: 'bg-control',
              onClick: () => {
                emit('update:modelValue', '');
                emit('clear');
              },
            }, [h(UiIcon, { name: 'close', size: 11, class: 'text-muted' })])
          : null,
        p.suffixText ? h('text', { class: 'text-12 text-muted' }, p.suffixText) : null,
        slots.suffix?.(),
      ]);
  },
});

export interface ComboboxOption<T extends string | number = string> {
  readonly label: string;
  readonly value: T;
  readonly hint?: string;
  readonly keywords?: readonly string[];
  readonly disabled?: boolean;
}

export interface ComboboxProps<T extends string | number = string> extends BaseProps {
  modelValue?: T;
  'onUpdate:modelValue'?: (v: T) => void;
  onChange?: (v: T) => void;
  options: readonly ComboboxOption<T>[];
  placeholder?: string;
  searchPlaceholder?: string;
  emptyText?: string;
  disabled?: boolean;
  dropdownWidth?: number;
}

const ComboboxImpl = /* @__PURE__ */ defineComponent({
  name: 'Combobox',
  props: ['modelValue', 'options', 'placeholder', 'searchPlaceholder', 'emptyText', 'disabled', 'dropdownWidth', 'ariaLabel', 'class', 'style', 'onUpdate:modelValue', 'onChange'] as any,
  setup(p: ComboboxProps<any>) {
    const vp = useViewport();
    const scopeId = inject(KUAW_MODAL_SCOPE, 0);
    const open = shallowRef(false);
    const query = shallowRef('');
    const cursor = shallowRef(0);
    const posX = shallowRef(0);
    const posY = shallowRef(0);
    const trigW = shallowRef(180);
    const trigRef = ref<NodeHandle | null>(null);
    const searchRef = ref<InputHandle | null>(null);
    const stops: (() => void)[] = [];

    const clearKeys = () => { while (stops.length) stops.pop()!(); };
    onBeforeUnmount(clearKeys);

    const filtered = computed(() => {
      const q = query.value.trim().toLowerCase();
      if (!q) return p.options;
      return p.options.filter(o =>
        o.label.toLowerCase().includes(q)
        || String(o.value).toLowerCase().includes(q)
        || (o.hint?.toLowerCase().includes(q) ?? false)
        || (o.keywords?.some(k => k.toLowerCase().includes(q)) ?? false),
      );
    });

    const current = computed(() => p.options.find(o => o.value === p.modelValue));

    const close = () => {
      open.value = false;
      clearKeys();
    };

    const pick = (opt: ComboboxOption<any>) => {
      if (opt.disabled) return;
      p['onUpdate:modelValue']?.(opt.value);
      p.onChange?.(opt.value);
      close();
    };

    const move = (dir: 1 | -1) => {
      const list = filtered.value;
      if (!list.length) return;
      let idx = cursor.value;
      for (let i = 0; i < list.length; i++) {
        idx = (idx + dir + list.length) % list.length;
        if (!list[idx]?.disabled) {
          cursor.value = idx;
          return;
        }
      }
    };

    const toggleOpen = async () => {
      if (p.disabled) return;
      if (open.value) {
        close();
        return;
      }
      query.value = '';
      const selIdx = p.options.findIndex(o => o.value === p.modelValue);
      cursor.value = selIdx >= 0 ? selIdx : 0;
      const rect = await trigRef.value?.measure();
      if (rect) {
        trigW.value = Math.max(160, Math.round(rect.width));
        const popW = p.dropdownWidth ?? trigW.value;
        posX.value = Math.max(8, Math.min(Math.round(rect.x), vp.width - popW - 8));
        const below = Math.round(rect.y + rect.height + 4);
        posY.value = below + 220 > vp.height ? Math.max(8, Math.round(rect.y - 224)) : below;
      }
      open.value = true;
      clearKeys();
      stops.push(
        useHotkey('ArrowDown', e => { e.stopPropagation(); move(1); }, { allowInInput: true, scopeId }),
        useHotkey('ArrowUp', e => { e.stopPropagation(); move(-1); }, { allowInInput: true, scopeId }),
      );
      await nextTick();
      void searchRef.value?.focus();
    };

    return () => {
      const popW = p.dropdownWidth ?? trigW.value;
      const list = filtered.value;
      return h('view', {
        ref: trigRef as any,
        role: 'button',
        ariaLabel: p.ariaLabel ?? p.placeholder ?? '可搜索选择器',
        class: `row items-center justify-between gap-6 px-10 h-30 rounded-6 bg-control border-1 border-line ${p.class ?? 'w-180'}`,
        style: p.style,
        hoverClass: p.disabled ? undefined : 'bg-panel border-accent',
        onClick: () => { void toggleOpen(); },
      }, [
        h('text', {
          class: current.value ? 'text-12 text-text ellipsis grow' : 'text-12 text-muted ellipsis grow',
        }, current.value?.label ?? p.placeholder ?? '选择选项…'),
        h(UiIcon, { name: 'chevronsUpDown', size: 13, class: 'text-muted' }),
        h(Overlay, {
          open: open.value,
          x: posX.value,
          y: posY.value,
          backdrop: true,
          transition: true,
          duration: 120,
          'onUpdate:open': (v: boolean) => { if (!v) close(); },
        }, {
          default: () =>
            h('view', {
              class: 'col gap-6 p-6 rounded-7 border-1 border-line bg-panel',
              style: { width: popW },
            }, [
              h('view', { class: 'row items-center gap-6 px-8 h-28 rounded-5 bg-field border-1 border-line' }, [
                h(UiIcon, { name: 'search', size: 13, class: 'text-muted' }),
                h(Input, {
                  ref: searchRef as any,
                  modelValue: query.value,
                  placeholder: p.searchPlaceholder ?? '输入关键字筛选…',
                  ariaLabel: p.searchPlaceholder ?? '筛选选项',
                  class: 'grow h-26 bg-transparent border-0 text-12',
                  'onUpdate:modelValue': (v: string) => {
                    query.value = v;
                    cursor.value = 0;
                  },
                  onEnter: () => {
                    const hit = list[cursor.value];
                    if (hit && !hit.disabled) pick(hit);
                  },
                }),
              ]),
              list.length === 0
                ? h('view', { class: 'row items-center justify-center py-12' }, [
                    h('text', { class: 'text-12 text-muted' }, p.emptyText ?? '无匹配项'),
                  ])
                : h('scroll', { class: 'col gap-2', style: { height: Math.min(196, list.length * 28 + 4) } },
                    list.map((opt, idx) => {
                      const sel = opt.value === p.modelValue;
                      const active = idx === cursor.value;
                      return h('view', {
                        key: String(opt.value),
                        role: 'button',
                        ariaLabel: opt.label,
                        class: `row items-center justify-between gap-6 px-8 h-28 rounded-4 ${opt.disabled ? 'text-muted' : active || sel ? 'bg-select' : ''}`,
                        hoverClass: opt.disabled ? undefined : 'bg-control',
                        onMouseenter: () => { if (!opt.disabled) cursor.value = idx; },
                        onClick: (e: ClickEvent) => { e.stopPropagation(); pick(opt); },
                      }, [
                        h('text', { class: sel ? 'text-12 bold text-accent ellipsis grow' : 'text-12 ellipsis grow' }, opt.label),
                        opt.hint ? h('text', { class: 'text-11 mono text-muted' }, opt.hint) : null,
                        sel ? h(UiIcon, { name: 'check', size: 12, class: 'text-accent' }) : null,
                      ]);
                    }),
                  ),
            ]),
        }),
      ]);
    };
  },
});

export const Combobox = ComboboxImpl as unknown as <T extends string | number = string>(
  props: ComboboxProps<T> & { ref?: any },
) => VNode & { __ctx?: { props: ComboboxProps<T> & { ref?: any } } }; // __ctx 是给模板检查看的，没有它，v-model 会被当成 string | number
