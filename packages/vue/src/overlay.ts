// 顶层浮动平面组件族（<Overlay> / <Popover> / <Select> / <Tooltip> / <Dialog>）：
// 基于微内核 NF_FLOAT（顶层绝对定位平面 + 透明空白区穿透 + 下层 Split 防误抢）、CMD_RECT（measureNode 视口几何查询）
// 与 CMD_MODAL（微内核模态键盘焦点陷阱 + 读屏无障碍树隔离），通过 <Teleport :to="overlayRoot"> 将浮层挂载到窗口最顶层。
import {
  Comment, computed, defineComponent, getCurrentInstance, h, inject, nextTick, onBeforeUnmount, provide, ref, shallowRef, Teleport, watch,
  type ComponentInternalInstance, type PropType, type SlotsType, type VNode, type VNodeChild,
} from '@vue/runtime-core';
import { FLAG, KIND, setModalRoot, type NodeRect, type StyleProps } from '@kuaw/runtime';
import { allocHotkeyModalScope, KUAW_MODAL_SCOPE, popHotkeyModalScope, pushHotkeyModalScope, useHotkey } from './hotkeys.ts';
import { Icon } from './icons.ts';
import type { BaseProps, ClickEvent, InputHandle, NodeHandle } from './primitives.ts';
import { root as overlayRoot, type HostNode } from './renderer.ts';
import { KuawTransition, type TransitionPreset } from './transition.ts';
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
  /** 进出场动画：预设名，或 true（缩放加淡入）。遮罩固定用淡入淡出。默认没有 */
  transition?: boolean | TransitionPreset;
  /** 动画时长（毫秒，默认 150） */
  duration?: number;
}
const transitionProp = (dflt: boolean | TransitionPreset) => ({ type: [Boolean, String] as unknown as PropType<boolean | TransitionPreset>, default: dflt });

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
    duration: { type: Number, default: 150 },
  },
  emits: ['update:open', 'close'],
  slots: Object as SlotsType<{ default: { close: () => void } }>,
  setup(p, { emit, slots }) {
    const inheritedScopeId = inject(KUAW_MODAL_SCOPE, 0);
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
          }, { allowInInput: true, scopeId: inheritedScopeId });
        }
      },
      { immediate: true },
    );
    onBeforeUnmount(clearEsc);

    // 关掉之后等退场播完再拆。每次打开都重新挂 Teleport（而不是一直留着），后打开的才会叠在上面
    const leaving = shallowRef(0);
    watch(() => p.open, (now, was) => { leaving.value = !now && was && p.transition ? (p.backdrop ? 2 : 1) : 0; });
    const wrap = (preset: TransitionPreset, body: () => VNode | null) => (p.transition
      ? h(KuawTransition, { preset, duration: p.duration, appear: true, onAfterLeave: () => { if (leaving.value) leaving.value--; } }, { default: body })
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

      return h(Teleport, { to: overlayRoot as any }, [
        p.backdrop
          ? wrap('fade', () => (p.open ? h('view', {
              floating: true,
              ariaHidden: true,
              class: p.backdropClass,
              onClick: p.closeOnBackdrop ? () => close() : () => {},
            }) : null))
          : null,
        plane,
      ]);
    };
  },
});

export type PopoverPlacement = 'bottom-start' | 'bottom-end' | 'top-start' | 'top-end';
export type TooltipPlacement = 'top' | 'bottom' | PopoverPlacement;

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

function clampPopoverPosition(
  anchor: NodeRect,
  popW: number,
  popH: number,
  placement: TooltipPlacement,
  gap: number,
  vp: { width: number; height: number; insets: { top: number; right: number; bottom: number; left: number } },
): { x: number; y: number } {
  const minX = vp.insets.left + 6;
  const maxX = Math.max(minX, vp.width - vp.insets.right - popW - 6);
  const minY = vp.insets.top + 6;
  const maxY = Math.max(minY, vp.height - vp.insets.bottom - popH - 6);

  const rawX = placement.endsWith('-end')
    ? anchor.x + anchor.width - popW
    : placement.endsWith('-start')
      ? anchor.x
      : anchor.x + (anchor.width - popW) * 0.5;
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

const modalStack: number[] = [];

function pushModalRoot(id: number) {
  if (!id) return;
  const idx = modalStack.indexOf(id);
  if (idx >= 0) modalStack.splice(idx, 1);
  modalStack.push(id);
  void setModalRoot(id);
}

function popModalRoot(id: number) {
  if (!id) return;
  const wasTop = modalStack[modalStack.length - 1] === id;
  const idx = modalStack.indexOf(id);
  if (idx >= 0) modalStack.splice(idx, 1);
  if (wasTop) {
    const nextTop = modalStack[modalStack.length - 1] ?? 0;
    void setModalRoot(nextTop);
  }
}

function findFirstInput(node: HostNode | null): HostNode | null {
  if (!node || (node.flags & FLAG.HIDE)) return null;
  if (node.kind === KIND.INPUT && node.id) return node;
  for (let c = node.first; c; c = c.next) {
    const hit = findFirstInput(c);
    if (hit) return hit;
  }
  return null;
}

function detectDialogWrapperUid(inst: ComponentInternalInstance | null): number {
  const parent = inst?.parent;
  if (!parent) return -1;
  const sub = parent.subTree;
  if (!sub) return -1;
  if (sub === inst.vnode || sub.component === inst) return parent.uid;
  if (Array.isArray(sub.children)) {
    const real = sub.children.filter((c: any) => c && typeof c === 'object' && c.type !== Comment);
    if (real.length === 1 && (real[0] === inst.vnode || (real[0] as any).component === inst)) return parent.uid;
  }
  return -1;
}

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
      if (wasLocked) popModalRoot(wasLocked);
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
        pushHotkeyModalScope(modalScopeId, detectDialogWrapperUid(selfInst));
        await nextTick();
        if (mySeq !== openSeq || !p.open) return;
        pushHotkeyModalScope(modalScopeId, detectDialogWrapperUid(selfInst));
        const el = dialogEl.value;
        if (el?.id) {
          if (lockedId && lockedId !== el.id) popModalRoot(lockedId);
          lockedId = el.id;
          pushModalRoot(el.id);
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
