// <Tooltip> 悬停延迟气泡提示组件：无遮罩空白穿透 + 边缘自动翻转钳制。
import {
  computed, defineComponent, h, nextTick, onBeforeUnmount, ref, shallowRef, watch,
  type PropType, type SlotsType,
} from '@vue/runtime-core';
import type { StyleProps } from '@kuaw/runtime';
import type { NodeHandle } from '../primitives.ts';
import type { TransitionPreset } from '../transition.ts';
import { useViewport } from '../viewport.ts';
import { Overlay, transitionProp } from './Overlay.ts';
import { clampPopoverPosition, type TooltipPlacement } from './position.ts';

export interface TooltipProps {
  /** 悬停气泡提示文字（也可通过 #content 插槽自定义富文本/快捷键徽章） */
  content?: string;
  /** 弹出方位（默认 'top'，靠近窗口边缘或安全区时自动翻转并钳制在屏幕内） */
  placement?: TooltipPlacement;
  /** 鼠标移入后延迟显示毫秒数（默认 180 ms；传 0 立即显示） */
  delay?: number;
  /** 气泡与触发器之间的间距（默认 6 DIP） */
  offset?: number;
  disabled?: boolean;
  open?: boolean;
  'onUpdate:open'?: (open: boolean) => void;
  class?: any;
  popupClass?: string;
  popupStyle?: StyleProps;
  /** 进出场动画，默认淡入淡出 100 毫秒；false 关掉 */
  transition?: boolean | TransitionPreset;
}

export const Tooltip = defineComponent({
  name: 'Tooltip',
  props: {
    content: { type: String, default: undefined },
    placement: { type: String as PropType<TooltipPlacement>, default: 'top' },
    delay: { type: Number, default: 180 },
    offset: { type: Number, default: 6 },
    disabled: { type: Boolean, default: false },
    open: { type: Boolean, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
    popupClass: { type: String, default: 'row items-center px-8 py-4 rounded-5 border-1 border-line bg-panel' },
    popupStyle: { type: Object as PropType<StyleProps>, default: undefined },
    transition: transitionProp(true),
  },
  emits: ['update:open'],
  slots: Object as SlotsType<{
    default: Record<string, never>;
    content: Record<string, never>;
  }>,
  setup(p, { emit, slots }) {
    const vp = useViewport();
    const innerOpen = shallowRef(false);
    const ready = shallowRef(false);
    const posX = shallowRef(0), posY = shallowRef(0);
    const anchorEl = ref<NodeHandle | null>(null);
    const popupEl = ref<NodeHandle | null>(null);
    let timer: ReturnType<typeof setTimeout> | null = null;
    let token = 0;

    const clearTimer = () => {
      if (timer !== null) {
        clearTimeout(timer);
        timer = null;
      }
    };
    onBeforeUnmount(clearTimer);

    const isOpen = computed(() => !p.disabled && (p.open !== undefined ? p.open : innerOpen.value));
    const setOpen = (next: boolean) => {
      if (p.open === undefined) innerOpen.value = next;
      emit('update:open', next);
    };

    const onEnter = () => {
      if (p.disabled || (!p.content && !slots.content)) return;
      clearTimer();
      const d = Math.max(0, Math.round(p.delay ?? 180));
      if (d === 0) {
        setOpen(true);
      } else {
        timer = setTimeout(() => {
          timer = null;
          if (!p.disabled) setOpen(true);
        }, d);
      }
    };

    const onLeave = () => {
      clearTimer();
      if (isOpen.value || innerOpen.value) setOpen(false);
    };

    async function measureAndPlace(myToken: number) {
      const a = await anchorEl.value?.measure();
      if (myToken !== token || !isOpen.value) return;
      if (a) {
        const pos = clampPopoverPosition(a, 120, 26, p.placement, p.offset, vp);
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

    watch(() => p.disabled, dis => {
      if (dis) {
        clearTimer();
        ready.value = false;
        innerOpen.value = false;
      }
    });

    watch(
      () => [vp.width, vp.height, vp.scale, vp.insets.top, vp.insets.right, vp.insets.bottom, vp.insets.left] as const,
      () => { if (isOpen.value) void measureAndPlace(++token); },
    );

    return () => {
      const hasBody = !!slots.content || (p.content !== undefined && p.content !== '');
      return h('view', {
        ref: anchorEl as any,
        class: p.class ?? 'row items-center',
        onMouseenter: onEnter,
        onMouseleave: onLeave,
      }, [
        slots.default?.({}),
        hasBody
          ? h(Overlay, {
              open: isOpen.value && ready.value,
              x: posX.value,
              y: posY.value,
              backdrop: false,
              closeOnEscape: false,
              transition: p.transition === true ? 'fade' : p.transition,
              duration: 100,
            }, {
              default: () => h('view', {
                ref: popupEl as any,
                class: p.popupClass,
                style: p.popupStyle,
              }, slots.content ? slots.content({}) : [
                h('text', { class: 'text-11' }, p.content ?? ''),
              ]),
            })
          : null,
      ]);
    };
  },
});
