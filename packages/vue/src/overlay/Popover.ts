// <Popover> 锚点跟随浮动卡片组件：基于 CMD_RECT 双阶段测量与视口碰撞自动翻转。
import {
  computed, defineComponent, h, nextTick, ref, shallowRef, watch,
  type PropType, type SlotsType,
} from '@vue/runtime-core';
import type { StyleProps } from '@kuaw/runtime';
import type { NodeHandle } from '../primitives.ts';
import type { TransitionPreset } from '../transition.ts';
import { useViewport } from '../viewport.ts';
import { Overlay, transitionProp } from './Overlay.ts';
import { clampPopoverPosition, type PopoverPlacement } from './position.ts';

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
  /** 进出场动画，默认缩放加淡入 120 毫秒；false 关掉 */
  transition?: boolean | TransitionPreset;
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
    transition: transitionProp(true),
  },
  emits: ['update:open', 'close'],
  slots: Object as SlotsType<{
    trigger: { open: boolean; toggle: () => void; close: () => void };
    default: { close: () => void };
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

    watch(
      () => [vp.width, vp.height, vp.scale, vp.insets.top, vp.insets.right, vp.insets.bottom, vp.insets.left] as const,
      () => { if (isOpen.value) void measureAndPlace(++token); },
    );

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
          transition: p.transition,
          duration: 120,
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
