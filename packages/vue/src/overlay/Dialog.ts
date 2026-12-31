// <Dialog> 模态对话框组件：微内核 CMD_MODAL 焦点陷阱与无障碍隔离、快捷键模态作用域栈、首输入框自动聚焦与关闭焦点归还。
import {
  defineComponent, getCurrentInstance, h, nextTick, onBeforeUnmount, provide, ref, watch,
  type PropType, type SlotsType,
} from '@vue/runtime-core';
import type { Easing, StyleProps } from '@kuaw/runtime';
import { allocHotkeyModalScope, KUAW_MODAL_SCOPE, popHotkeyModalScope, pushHotkeyModalScope } from '../hotkeys.ts';
import { useWindowScope } from '../scope.ts';
import { Icon } from '../icons.ts';
import type { InputHandle } from '../primitives.ts';
import type { HostNode } from '../renderer.ts';
import type { TransitionPreset } from '../transition.ts';
import { useViewport } from '../viewport.ts';
import { detectDialogWrapperUid, findFirstInput, popModalRoot, pushModalRoot } from './modal.ts';
import { Overlay, transitionProp } from './Overlay.ts';

export interface DialogProps {
  open?: boolean;
  'onUpdate:open'?: (open: boolean) => void;
  onClose?: () => void;
  /** 对话框标题（也可通过 #header 插槽自定义头部） */
  title?: string;
  /** 标题下方的辅助说明文案 */
  description?: string;
  /** 对话框目标宽度（默认 420 DIP，紧凑小屏自动按安全区内缩钳制） */
  width?: number;
  /** 点击半透明暗色遮罩是否自动关闭（默认 true） */
  closeOnBackdrop?: boolean;
  /** 按下 Escape 键是否自动关闭（默认 true） */
  closeOnEscape?: boolean;
  /** 打开后是否自动聚焦对话框内首个可见 <Input>（默认 true） */
  autoFocus?: boolean;
  /** 关闭后自动恢复焦点的目标 <Input>（支持传入 ref 模板引用或其当前值） */
  returnFocus?: InputHandle | { readonly value: InputHandle | null | undefined } | null;
  /** 是否显示右上角关闭按钮（默认 true） */
  showClose?: boolean;
  backdropClass?: string;
  class?: any;
  style?: StyleProps;
  /** 进出场动画，默认缩放加淡入 150 毫秒，遮罩淡入淡出；false 关掉 */
  transition?: boolean | TransitionPreset;
  duration?: number | { enter: number; leave: number };
  easing?: Easing;
}

export const Dialog = defineComponent({
  name: 'Dialog',
  props: {
    open: { type: Boolean, default: false },
    title: { type: String, default: undefined },
    description: { type: String, default: undefined },
    width: { type: Number, default: 420 },
    closeOnBackdrop: { type: Boolean, default: true },
    closeOnEscape: { type: Boolean, default: true },
    autoFocus: { type: Boolean, default: true },
    returnFocus: {
      type: Object as PropType<InputHandle | { readonly value: InputHandle | null | undefined } | null>,
      default: null,
    },
    showClose: { type: Boolean, default: true },
    backdropClass: { type: String, default: 'bg-#0f172a66' },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
    transition: transitionProp(true),
    duration: { type: [Number, Object] as PropType<number | { enter: number; leave: number }>, default: () => ({ enter: 150, leave: 110 }) },
    easing: { type: String as PropType<Easing>, default: 'ease-out' },
  },
  emits: ['update:open', 'close'],
  slots: Object as SlotsType<{
    header: { close: () => void };
    default: { close: () => void };
    footer: { close: () => void };
  }>,
  setup(p, { emit, slots }) {
    const vp = useViewport();
    const selfInst = getCurrentInstance();
    const dialogEl = ref<HostNode | null>(null);
    const modalScopeId = allocHotkeyModalScope();
    const win = useWindowScope();
    provide(KUAW_MODAL_SCOPE, modalScopeId);
    let lockedId = 0;
    let openSeq = 0;

    const close = () => {
      emit('update:open', false);
      emit('close');
    };

    const resolveReturnTarget = (): InputHandle | null => {
      const rf = p.returnFocus;
      if (!rf) return null;
      if (typeof (rf as InputHandle).focus === 'function') return rf as InputHandle;
      return (rf as { readonly value: InputHandle | null | undefined }).value ?? null;
    };

    const unlockModal = (restore: boolean) => {
      popHotkeyModalScope(modalScopeId);
      const wasLocked = lockedId;
      lockedId = 0;
      if (wasLocked) popModalRoot(wasLocked, win.node?.id ?? 0);
      if (restore) {
        const target = resolveReturnTarget();
        if (target) void target.focus();
      }
    };

    watch(
      () => p.open,
      async (now, was) => {
        const mySeq = ++openSeq;
        if (!now) {
          popHotkeyModalScope(modalScopeId);
          if (was || lockedId) unlockModal(!!was);
          return;
        }
        pushHotkeyModalScope(modalScopeId, win, detectDialogWrapperUid(selfInst));
        await nextTick();
        if (mySeq !== openSeq || !p.open) return;
        pushHotkeyModalScope(modalScopeId, win, detectDialogWrapperUid(selfInst));
        const el = dialogEl.value;
        if (el?.id) {
          if (lockedId && lockedId !== el.id) popModalRoot(lockedId, win.node?.id ?? 0);
          lockedId = el.id;
          pushModalRoot(el.id, win.node?.id ?? 0);
          if (p.autoFocus) {
            const firstInput = findFirstInput(el);
            if (firstInput) void firstInput.focus();
          }
        }
      },
      { immediate: true },
    );

    onBeforeUnmount(() => {
      openSeq++;
      popHotkeyModalScope(modalScopeId);
      if (lockedId) unlockModal(false);
    });

    return () => {
      const availW = Math.max(200, vp.width - vp.insets.left - vp.insets.right - 24);
      const cardW = Math.round(Math.min(Math.max(200, p.width ?? 420), availW));
      const hasHeader = !!slots.header || !!p.title || !!p.description || p.showClose;

      return h(Overlay, {
        open: p.open,
        backdrop: true,
        backdropClass: p.backdropClass,
        closeOnBackdrop: p.closeOnBackdrop,
        closeOnEscape: p.closeOnEscape,
        transition: p.transition,
        duration: p.duration,
        easing: p.easing,
        'onUpdate:open': (v: boolean) => { if (!v) close(); },
      }, {
        default: () => h('view', {
          ref: dialogEl as any,
          class: p.class ?? 'col gap-12 p-16 rounded-8 border-1 border-line bg-panel',
          style: { ...p.style, width: cardW },
        }, [
          hasHeader
            ? (slots.header
                ? slots.header({ close })
                : h('view', { class: 'row items-start justify-between gap-8' }, [
                    h('view', { class: 'col gap-4 grow' }, [
                      p.title ? h('text', { class: 'text-14 bold' }, p.title) : null,
                      p.description ? h('text', { class: 'text-12 text-muted wrap' }, p.description) : null,
                    ]),
                    p.showClose
                      ? h('view', {
                          role: 'button',
                          ariaLabel: '关闭对话框',
                          class: 'row items-center justify-center w-24 h-24 rounded-5 bg-control border-1 border-line',
                          hoverClass: 'bg-panel border-accent',
                          onClick: () => close(),
                        }, [
                          h(Icon, { name: 'close', size: 12, class: 'text-muted', ariaHidden: true }),
                        ])
                      : null,
                  ]))
            : null,
          slots.default?.({ close }),
          slots.footer
            ? h('view', { class: 'row items-center justify-end gap-8' }, slots.footer({ close }))
            : null,
        ]),
      });
    };
  },
});
