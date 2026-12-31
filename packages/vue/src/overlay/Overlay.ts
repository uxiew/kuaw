// <Overlay> 顶层浮动传送门原语：基于微内核 NF_FLOAT（顶层绝对定位平面 + 透明空白区穿透 + 下层 Split 防误抢）
// 与 <Teleport :to="overlayRoot"> 将浮层挂载到窗口最顶层。
import {
  defineComponent, h, inject, onBeforeUnmount, shallowRef, Teleport, watch,
  type PropType, type SlotsType, type VNode,
} from '@vue/runtime-core';
import type { Easing, StyleProps } from '@kuaw/runtime';
import { KUAW_MODAL_SCOPE, useHotkey } from '../hotkeys.ts';
import type { ClickEvent } from '../primitives.ts';
import { root as overlayRoot } from '../renderer.ts';
import { useWindowScope } from '../scope.ts';
import { KuawTransition, type TransitionPreset } from '../transition.ts';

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
  /** 进出场动画：预设名，或 true（缩放加淡入）。遮罩固定用淡入淡出。默认没有 */
  transition?: boolean | TransitionPreset;
  /** 动画时长（毫秒，支持进退场分别指定，默认 150） */
  duration?: number | { enter: number; leave: number };
  /** 内容面板进出场缓动曲线（默认 'ease-out'，侧滑抽屉与浮层可设为 'spring'） */
  easing?: Easing;
}

export const transitionProp = (dflt: boolean | TransitionPreset) => ({
  type: [Boolean, String] as unknown as PropType<boolean | TransitionPreset>,
  default: dflt,
});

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
    transition: transitionProp(false),
    duration: { type: [Number, Object] as PropType<number | { enter: number; leave: number }>, default: 150 },
    easing: { type: String as PropType<Easing>, default: 'ease-out' },
  },
  emits: ['update:open', 'close'],
  slots: Object as SlotsType<{ default: { close: () => void } }>,
  setup(p, { emit, slots }) {
    const inheritedScopeId = inject(KUAW_MODAL_SCOPE, 0), win = useWindowScope();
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
          }, { allowInInput: true, scopeId: inheritedScopeId, win });
        }
      },
      { immediate: true },
    );
    onBeforeUnmount(clearEsc);

    // 关掉之后等退场播完再拆。每次打开都重新挂 Teleport（而不是一直留着），后打开的才会叠在上面
    const leaving = shallowRef(0);
    watch(() => p.open, (now, was) => { leaving.value = !now && was && p.transition ? (p.backdrop ? 2 : 1) : 0; });
    const wrap = (preset: TransitionPreset, body: () => VNode | null, isBackdrop = false) => (p.transition
      ? h(KuawTransition, { preset, duration: p.duration, easing: isBackdrop ? 'ease-out' : p.easing, appear: true, onAfterLeave: () => { if (leaving.value) leaving.value--; } }, { default: body })
      : body());

    return () => {
      if (!p.open && !leaving.value) return null;
      const positioned = p.x !== undefined || p.y !== undefined;
      const ox = Math.max(0, Math.round(p.x ?? 0));
      const oy = Math.max(0, Math.round(p.y ?? 0));
      const preset = typeof p.transition === 'string' && p.transition ? p.transition : 'scale';
      // 定位的弹层只让内容那一块动：外面这层铺满窗口，拿它来缩放的话内容会往窗口中间漂
      const plane = positioned
        ? h('view', { floating: true, class: 'col' }, [
            oy > 0 ? h('view', { style: { height: oy } }) : null,
            h('view', { class: 'row' }, [
              ox > 0 ? h('view', { style: { width: ox, height: 1 } }) : null,
              wrap(preset, () => (p.open ? h('view', {
                class: p.class,
                style: p.style,
                onClick: p.backdrop ? (e: ClickEvent) => e.stopPropagation() : undefined,
              }, slots.default?.({ close })) : null)),
            ]),
          ])
        : wrap(preset, () => (p.open ? h('view', {
            floating: true,
            class: `col ${p.class ?? 'justify-center items-center'}`,
            style: p.style,
          }, slots.default?.({ close })) : null));

      return h(Teleport, { to: (win.node ?? overlayRoot) as any }, [
        p.backdrop
          ? wrap('fade', () => (p.open ? h('view', {
              floating: true,
              ariaHidden: true,
              class: p.backdropClass,
              onClick: p.closeOnBackdrop ? () => close() : () => {},
            }) : null), true)
          : null,
        plane,
      ]);
    };
  },
});
