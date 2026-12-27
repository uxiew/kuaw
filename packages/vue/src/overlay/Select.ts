// <Select> 原生自绘键盘可导航下拉选择器组件。
import {
  computed, defineComponent, h, inject, nextTick, onBeforeUnmount, ref, shallowRef, watch,
  type VNode, type VNodeChild,
} from '@vue/runtime-core';
import { KUAW_MODAL_SCOPE, useHotkey } from '../hotkeys.ts';
import { Icon } from '../icons.ts';
import type { BaseProps, ClickEvent, NodeHandle } from '../primitives.ts';
import type { TransitionPreset } from '../transition.ts';
import { useViewport } from '../viewport.ts';
import { Overlay } from './Overlay.ts';
import { clampPopoverPosition } from './position.ts';

export interface SelectOption<T extends string | number = string> {
  label: string;
  value: T;
  disabled?: boolean;
}

export interface SelectProps<T extends string | number = string> extends Omit<BaseProps, 'onClick'> {
  modelValue?: T;
  'onUpdate:modelValue'?: (value: T) => void;
  onChange?: (value: T) => void;
  options: readonly SelectOption<T>[];
  placeholder?: string;
  disabled?: boolean;
  /** 下拉弹层宽度（缺省自动对齐触发器宽度，最小 96 DIP） */
  dropdownWidth?: number;
  /** 下拉弹层最大高度（超出自动启用 ScrollView 滚轮与触屏惯性滚动，默认 220 DIP） */
  maxHeight?: number;
  /** 进出场动画，默认缩放加淡入 120 毫秒；false 关掉 */
  transition?: boolean | TransitionPreset;
}

const SelectImpl = defineComponent({
  name: 'Select',
  props: ['modelValue', 'options', 'placeholder', 'disabled', 'dropdownWidth', 'maxHeight', 'transition', 'ariaLabel', 'aria-label', 'class', 'style', 'hoverClass', 'hoverStyle', 'onUpdate:modelValue', 'onChange'] as any,
  setup(p: SelectProps<any>) {
    const vp = useViewport();
    const inheritedScopeId = inject(KUAW_MODAL_SCOPE, 0);
    const open = shallowRef(false);
    const ready = shallowRef(false);
    const activeIdx = shallowRef(0);
    const posX = shallowRef(0), posY = shallowRef(0), trigW = shallowRef(96);
    const triggerEl = ref<NodeHandle | null>(null);
    const popupEl = ref<NodeHandle | null>(null);
    let token = 0;
    const keyStops: (() => void)[] = [];

    const clearKeys = () => {
      while (keyStops.length) keyStops.pop()!();
    };
    onBeforeUnmount(clearKeys);

    const selectedIdx = computed(() => p.options.findIndex(o => o.value === p.modelValue));
    const currentLabel = computed(() => {
      const idx = selectedIdx.value;
      return idx >= 0 ? p.options[idx]!.label : (p.placeholder ?? '请选择');
    });

    const close = () => {
      token++;
      open.value = false;
      ready.value = false;
      clearKeys();
    };

    const pick = (opt: SelectOption<any>) => {
      if (opt.disabled) return;
      p['onUpdate:modelValue']?.(opt.value);
      p.onChange?.(opt.value);
      close();
    };

    const stepCursor = (dir: 1 | -1) => {
      const len = p.options.length;
      if (!len) return;
      let cur = activeIdx.value;
      for (let k = 0; k < len; k++) {
        cur = (cur + dir + len) % len;
        if (!p.options[cur]?.disabled) {
          activeIdx.value = cur;
          return;
        }
      }
    };

    async function measureAndPlace(myToken: number) {
      const rect = await triggerEl.value?.measure();
      if (myToken !== token || !open.value) return;
      const maxH = p.maxHeight ?? 220;
      const estH = Math.min(maxH, p.options.length * 28 + 8);
      if (rect) {
        trigW.value = Math.max(88, Math.round(rect.width));
        const popW = p.dropdownWidth ?? trigW.value;
        const pos = clampPopoverPosition(rect, popW, estH, 'bottom-start', 4, vp);
        posX.value = pos.x;
        posY.value = pos.y;
      }
      ready.value = true;
      await nextTick();
      const pop = await popupEl.value?.measure();
      if (myToken !== token || !open.value || !rect || !pop) return;
      const refined = clampPopoverPosition(rect, pop.width, pop.height, 'bottom-start', 4, vp);
      posX.value = refined.x;
      posY.value = refined.y;
    }

    watch(
      () => [vp.width, vp.height, vp.scale, vp.insets.top, vp.insets.right, vp.insets.bottom, vp.insets.left] as const,
      () => { if (open.value) void measureAndPlace(++token); },
    );

    async function openMenu() {
      if (p.disabled || !p.options.length) return;
      if (open.value) {
        close();
        return;
      }
      const myToken = ++token;
      open.value = true;
      const idx = selectedIdx.value;
      activeIdx.value = idx >= 0 && !p.options[idx]?.disabled ? idx : Math.max(0, p.options.findIndex(o => !o.disabled));

      clearKeys();
      keyStops.push(
        useHotkey('ArrowDown', e => { e.stopPropagation(); stepCursor(1); }, { allowInInput: true, scopeId: inheritedScopeId }),
        useHotkey('ArrowUp', e => { e.stopPropagation(); stepCursor(-1); }, { allowInInput: true, scopeId: inheritedScopeId }),
        useHotkey(['Enter', 'Space'], e => {
          e.stopPropagation();
          const opt = p.options[activeIdx.value];
          if (opt && !opt.disabled) pick(opt);
        }, { allowInInput: true, scopeId: inheritedScopeId }),
      );

      await measureAndPlace(myToken);
    }

    return () => {
      const maxH = p.maxHeight ?? 220;
      const listH = p.options.length * 28;
      const needScroll = listH > maxH;
      const popW = p.dropdownWidth ?? trigW.value;
      const label = p.ariaLabel ?? (p as any)['aria-label'];

      const items: VNodeChild[] = p.options.map((opt, idx) => {
        const isSel = opt.value === p.modelValue;
        const isCur = idx === activeIdx.value;
        const rowCls = opt.disabled
          ? 'row items-center justify-between h-28 px-8 rounded-4 text-muted'
          : isSel || isCur
            ? 'row items-center justify-between h-28 px-8 rounded-4 bg-select'
            : 'row items-center justify-between h-28 px-8 rounded-4';
        return h('view', {
          key: String(opt.value),
          class: rowCls,
          hoverClass: opt.disabled ? undefined : 'bg-control',
          onMouseenter: () => { if (!opt.disabled) activeIdx.value = idx; },
          onClick: (e: ClickEvent) => {
            e.stopPropagation();
            pick(opt);
          },
        }, [
          h('text', { class: isSel ? 'text-12 text-accent bold ellipsis grow' : 'text-12 ellipsis grow' }, opt.label),
          isSel ? h(Icon, { name: 'check', size: 12, class: 'text-accent', ariaHidden: true }) : null,
        ]);
      });

      return h('view', {
        ref: triggerEl as any,
        role: 'button',
        ariaLabel: label,
        class: `row items-center justify-between gap-4 px-8 h-28 rounded-6 bg-control border-1 border-line ${p.class ?? 'w-96'}`,
        style: p.style,
        hoverClass: p.disabled ? undefined : (p.hoverClass ?? 'bg-panel border-accent'),
        hoverStyle: p.hoverStyle,
        onClick: () => { void openMenu(); },
      }, [
        h('text', { class: selectedIdx.value >= 0 ? 'text-12 ellipsis grow' : 'text-12 text-muted ellipsis grow' }, currentLabel.value),
        h(Icon, { name: open.value ? 'chevronUp' : 'chevronDown', size: 12, class: 'text-muted', ariaHidden: true }),
        h(Overlay, {
          open: open.value && ready.value,
          x: posX.value,
          y: posY.value,
          backdrop: true,
          transition: p.transition ?? true,
          duration: 120,
          'onUpdate:open': (v: boolean) => { if (!v) close(); },
        }, {
          default: () => h('view', {
            ref: popupEl as any,
            class: 'col p-4 gap-2 rounded-6 border-1 border-line bg-panel',
            style: { width: popW },
          }, [
            needScroll
              ? h('scroll', { class: 'col gap-2', style: { height: maxH } }, items)
              : h('view', { class: 'col gap-2' }, items),
          ]),
        }),
      ]);
    };
  },
});

export const Select = SelectImpl as unknown as <T extends string | number = string>(
  props: SelectProps<T> & { ref?: any },
) => VNode & { __ctx?: { props: SelectProps<T> & { ref?: any } } };
