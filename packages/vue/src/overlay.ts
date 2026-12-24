// 顶层浮动平面组件族（<Overlay> / <Popover> / <Select>）：
// 基于微内核 NF_FLOAT（顶层绝对定位平面 + 透明空白区穿透 + 下层 Split 防误抢）与 CMD_RECT（measureNode 视口几何查询），
// 通过 <Teleport :to="overlayRoot"> 将下拉框、气泡卡片与模态对话框挂载到窗口最顶层，彻底逃逸 <ScrollView> 与 <Split> 裁剪区。
import {
  computed, defineComponent, h, nextTick, onBeforeUnmount, ref, shallowRef, Teleport, watch,
  type PropType, type SlotsType, type VNode, type VNodeChild,
} from '@vue/runtime-core';
import type { NodeRect, StyleProps } from '@kuaw/runtime';
import { useHotkey } from './hotkeys.ts';
import { Icon } from './icons.ts';
import type { BaseProps, ClickEvent, NodeHandle } from './primitives.ts';
import { root as overlayRoot } from './renderer.ts';
import { useViewport } from './viewport.ts';

export { overlayRoot };

export interface OverlayProps {
  open?: boolean;
  'onUpdate:open'?: (open: boolean) => void;
  onClose?: () => void;
  /** 浮动内容相对窗口左上角的 X 坐标（DIP）；省略时由 class 控制对齐（如模态居中 justify-center items-center） */
  x?: number;
  /** 浮动内容相对窗口左上角的 Y 坐标（DIP） */
  y?: number;
  /** 是否渲染全屏点击收起遮罩层（默认 true；设为 false 时透明空白区点击自动穿透到下层界面） */
  backdrop?: boolean;
  /** 遮罩附加样式类（如模态半透明暗色 'bg-#0f172a66'；下拉菜单默认全透明） */
  backdropClass?: string;
  /** 点击遮罩空白处是否自动关闭（默认 true） */
  closeOnBackdrop?: boolean;
  /** 按下 Escape 键是否自动关闭并阻断下层快捷键（默认 true） */
  closeOnEscape?: boolean;
  class?: any;
  style?: StyleProps;
}

export const Overlay = defineComponent({
  name: 'Overlay',
  props: {
    open: { type: Boolean, default: false },
    x: { type: Number, default: undefined },
    y: { type: Number, default: undefined },
    backdrop: { type: Boolean, default: true },
    backdropClass: { type: String, default: '' },
    closeOnBackdrop: { type: Boolean, default: true },
    closeOnEscape: { type: Boolean, default: true },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: ['update:open', 'close'],
  slots: Object as SlotsType<{ default?: { close: () => void } }>,
  setup(p, { emit, slots }) {
    let stopEsc: (() => void) | null = null;
    const close = () => {
      emit('update:open', false);
      emit('close');
    };
    const clearEsc = () => {
      if (stopEsc) {
        stopEsc();
        stopEsc = null;
      }
    };
    watch(
      () => p.open && p.closeOnEscape,
      active => {
        clearEsc();
        if (active) {
          stopEsc = useHotkey('Escape', e => {
            e.stopPropagation();
            close();
          }, { allowInInput: true });
        }
      },
      { immediate: true },
    );
    onBeforeUnmount(clearEsc);

    return () => {
      if (!p.open) return null;
      const positioned = p.x !== undefined || p.y !== undefined;
      const ox = Math.max(0, Math.round(p.x ?? 0));
      const oy = Math.max(0, Math.round(p.y ?? 0));
      const content = slots.default?.({ close });

      const plane = positioned
        ? h('view', { floating: true, class: 'col' }, [
            oy > 0 ? h('view', { style: { height: oy } }) : null,
            h('view', { class: 'row' }, [
              ox > 0 ? h('view', { style: { width: ox, height: 1 } }) : null,
              h('view', {
                class: p.class,
                style: p.style,
                onClick: (e: ClickEvent) => e.stopPropagation(),
              }, content),
            ]),
          ])
        : h('view', {
            floating: true,
            class: `col ${p.class ?? 'justify-center items-center'}`,
            style: p.style,
          }, content);

      return h(Teleport, { to: overlayRoot as any }, [
        p.backdrop
          ? h('view', {
              floating: true,
              ariaHidden: true,
              class: p.backdropClass,
              onClick: p.closeOnBackdrop ? () => close() : () => {},
            })
          : null,
        plane,
      ]);
    };
  },
});

export type PopoverPlacement = 'bottom-start' | 'bottom-end' | 'top-start' | 'top-end';

export interface PopoverProps {
  open?: boolean;
  'onUpdate:open'?: (open: boolean) => void;
  onClose?: () => void;
  placement?: PopoverPlacement;
  /** 弹出卡片与触发器之间的间距（默认 4 DIP） */
  offset?: number;
  /** 显式指定弹层宽度；省略时若 matchTriggerWidth=true 则自动对齐触发器宽度 */
  width?: number;
  matchTriggerWidth?: boolean;
  closeOnBackdrop?: boolean;
  closeOnEscape?: boolean;
  class?: any;
  popupClass?: string;
  popupStyle?: StyleProps;
}

function clampPopoverPosition(
  anchor: NodeRect,
  popW: number,
  popH: number,
  placement: PopoverPlacement,
  gap: number,
  vp: { width: number; height: number; insets: { top: number; right: number; bottom: number; left: number } },
): { x: number; y: number } {
  const minX = vp.insets.left + 6;
  const maxX = Math.max(minX, vp.width - vp.insets.right - popW - 6);
  const minY = vp.insets.top + 6;
  const maxY = Math.max(minY, vp.height - vp.insets.bottom - popH - 6);

  const rawX = placement.endsWith('-end') ? anchor.x + anchor.width - popW : anchor.x;
  const belowY = anchor.y + anchor.height + gap;
  const aboveY = anchor.y - popH - gap;
  const wantTop = placement.startsWith('top');
  let rawY = wantTop ? aboveY : belowY;
  if (!wantTop && belowY + popH > vp.height - vp.insets.bottom - 6 && aboveY >= minY) {
    rawY = aboveY;
  } else if (wantTop && aboveY < minY && belowY + popH <= vp.height - vp.insets.bottom - 6) {
    rawY = belowY;
  }
  return {
    x: Math.round(Math.min(maxX, Math.max(minX, rawX))),
    y: Math.round(Math.min(maxY, Math.max(minY, rawY))),
  };
}

export const Popover = defineComponent({
  name: 'Popover',
  props: {
    open: { type: Boolean, default: undefined },
    placement: { type: String as PropType<PopoverPlacement>, default: 'bottom-start' },
    offset: { type: Number, default: 4 },
    width: { type: Number, default: undefined },
    matchTriggerWidth: { type: Boolean, default: false },
    closeOnBackdrop: { type: Boolean, default: true },
    closeOnEscape: { type: Boolean, default: true },
    class: { type: null as unknown as PropType<any>, default: undefined },
    popupClass: { type: String, default: 'col p-6 rounded-6 border-1 border-line bg-panel' },
    popupStyle: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: ['update:open', 'close'],
  slots: Object as SlotsType<{
    trigger?: { open: boolean; toggle: () => void; close: () => void };
    default?: { close: () => void };
  }>,
  setup(p, { emit, slots }) {
    const vp = useViewport();
    const innerOpen = shallowRef(false);
    const ready = shallowRef(false);
    const posX = shallowRef(0), posY = shallowRef(0), anchorW = shallowRef(120);
    const anchorEl = ref<NodeHandle | null>(null);
    const popupEl = ref<NodeHandle | null>(null);
    let token = 0;

    const isOpen = computed(() => (p.open !== undefined ? p.open : innerOpen.value));
    const setOpen = (next: boolean) => {
      if (p.open === undefined) innerOpen.value = next;
      emit('update:open', next);
      if (!next) emit('close');
    };
    const close = () => setOpen(false);
    const toggle = () => setOpen(!isOpen.value);

    async function measureAndPlace(myToken: number) {
      const a = await anchorEl.value?.measure();
      if (myToken !== token || !isOpen.value) return;
      if (a) {
        anchorW.value = Math.round(a.width);
        const estW = p.width ?? (p.matchTriggerWidth ? a.width : 160);
        const pos = clampPopoverPosition(a, estW, 140, p.placement, p.offset, vp);
        posX.value = pos.x;
        posY.value = pos.y;
      }
      ready.value = true;
      await nextTick();
      const pop = await popupEl.value?.measure();
      if (myToken !== token || !isOpen.value || !a || !pop) return;
      const refined = clampPopoverPosition(a, pop.width, pop.height, p.placement, p.offset, vp);
      posX.value = refined.x;
      posY.value = refined.y;
    }

    watch(isOpen, now => {
      const t = ++token;
      if (!now) {
        ready.value = false;
        return;
      }
      void measureAndPlace(t);
    }, { immediate: true });

    watch([() => vp.width, () => vp.height], () => {
      if (isOpen.value) void measureAndPlace(++token);
    });

    return () => {
      const w = p.width ?? (p.matchTriggerWidth ? anchorW.value : undefined);
      const mergedStyle: StyleProps | undefined = w ? { ...p.popupStyle, width: w } : p.popupStyle;
      return h('view', { ref: anchorEl as any, class: p.class ?? 'row items-center' }, [
        slots.trigger?.({ open: isOpen.value, toggle, close }),
        h(Overlay, {
          open: isOpen.value && ready.value,
          x: posX.value,
          y: posY.value,
          backdrop: true,
          closeOnBackdrop: p.closeOnBackdrop,
          closeOnEscape: p.closeOnEscape,
          'onUpdate:open': (v: boolean) => { if (!v) close(); },
        }, {
          default: () => h('view', {
            ref: popupEl as any,
            class: p.popupClass,
            style: mergedStyle,
          }, slots.default?.({ close })),
        }),
      ]);
    };
  },
});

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
}

const SelectImpl = defineComponent({
  name: 'Select',
  props: ['modelValue', 'options', 'placeholder', 'disabled', 'dropdownWidth', 'maxHeight', 'ariaLabel', 'aria-label', 'class', 'style', 'hoverClass', 'hoverStyle', 'onUpdate:modelValue', 'onChange'] as any,
  setup(p: SelectProps<any>) {
    const vp = useViewport();
    const open = shallowRef(false);
    const ready = shallowRef(false);
    const activeIdx = shallowRef(0);
    const posX = shallowRef(0), posY = shallowRef(0), trigW = shallowRef(96);
    const triggerEl = ref<NodeHandle | null>(null);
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
        useHotkey('ArrowDown', e => { e.stopPropagation(); stepCursor(1); }, { allowInInput: true }),
        useHotkey('ArrowUp', e => { e.stopPropagation(); stepCursor(-1); }, { allowInInput: true }),
        useHotkey(['Enter', 'Space'], e => {
          e.stopPropagation();
          const opt = p.options[activeIdx.value];
          if (opt && !opt.disabled) pick(opt);
        }, { allowInInput: true }),
      );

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
          'onUpdate:open': (v: boolean) => { if (!v) close(); },
        }, {
          default: () => h('view', {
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
