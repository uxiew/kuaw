// @kuaw/ui 跨平台沉浸式原生窗口顶栏与快捷键序列提示浮层组件（对标 Superlogical Rex / huacnlee Nex）：
// - <WindowDragRegion>：空白顶栏拖拽区，移动 >= 2px 立即接管操作系统原生窗口移动（performWindowDragWithEvent / WM_NCLBUTTONDOWN），原地双击切换最大化/还原；
// - <WindowTitlebar>：自动同步 macOS hiddenInset 原生红绿灯垂直居中高度与紧凑左侧安全间距（trafficLightX + 68）及 Windows/Linux 无边框窗口右上角控制按钮；
// - <KeySequenceHud>：which-key 风格前缀键序列与模态按键（如 Ctrl+B / Resize Mode）实时提示胶囊。
import { defineComponent, h, watch, type PropType, type SlotsType } from '@vue/runtime-core';
import {
  os, quitApp,
  type StyleProps, type WindowTitlebarStyle,
} from '@kuaw/runtime';
import { Overlay, useViewport, useWindow, type DragEvent } from '@kuaw/vue';
import { Badge, Kbd } from './display.ts';
import { UiIcon } from './icons.ts';
import { ensureUiTokens } from './tokens.ts';

export const WindowDragRegion = /* @__PURE__ */ defineComponent({
  name: 'WindowDragRegion',
  props: {
    doubleClickZoom: { type: Boolean, default: true },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { slots }) {
    const win = useWindow();
    const isMac = os.platform() === 'macos';
    let lastTapAt = 0;
    let maxTravel = 0;
    let dragTriggered = false;

    const onDrag = (e: DragEvent) => {
      if (e.phase === 0) {
        maxTravel = 0;
        dragTriggered = false;
        return;
      }
      if (e.phase === 1) {
        const dist = Math.abs(e.dx) + Math.abs(e.dy);
        if (dist > maxTravel) maxTravel = dist;
        if (!dragTriggered && dist >= 2) {
          dragTriggered = true;
          void win.startDrag();
        }
        return;
      }
      if (e.phase === 2 && !dragTriggered && maxTravel < 4 && p.doubleClickZoom) {
        const now = Date.now();
        if (now - lastTapAt <= 320) {
          lastTapAt = 0;
          void win.getBounds().then(b => {
            if (b?.maximized) void win.restore();
            else void win.maximize();
          });
        } else {
          lastTapAt = now;
        }
      }
    };

    return () =>
      h('view', {
        class: `row items-center ${p.class ?? 'grow h-28'}`,
        style: p.style,
        // macOS 沉浸顶栏在 -[KView mouseDown:] 同帧同步直调 performWindowDragWithEvent / 双击 zoom，免除跨线程往返并保持箭头光标
        onDrag: isMac ? undefined : onDrag,
      }, slots.default?.());
  },
});

export const WindowTitlebar = /* @__PURE__ */ defineComponent({
  name: 'WindowTitlebar',
  props: {
    height: { type: Number, default: 40 },
    /** macOS hiddenInset 最左侧红灯起点 x（pt，默认 14；内容区自动留出 trafficLightX + 68 的紧凑避让宽度） */
    trafficLightX: { type: Number, default: 14 },
    /** 窗口标题栏原生样式（传入时自动同步 macOS 原生红绿灯居中几何与 Windows/Linux 无边框控制按钮） */
    titlebarStyle: { type: String as PropType<WindowTitlebarStyle>, default: undefined },
    /** 当前是否启用了沉浸式标题栏（macOS hiddenInset / Windows & Linux frameless） */
    immersive: { type: Boolean, default: true },
    /** 当前窗口是否处于全屏态（全屏时 macOS 红绿灯收起，无需左侧避让留白） */
    fullscreen: { type: Boolean, default: false },
    /** Windows / Linux 无边框模式下是否渲染右侧窗口控制按钮组 */
    showWindowControls: { type: Boolean, default: true },
    /** 是否显示外框线（沉浸式一体顶栏可设为 false） */
    bordered: { type: Boolean, default: true },
    onCloseWindow: { type: Function as PropType<() => void>, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  slots: Object as SlotsType<{
    left?: Record<string, never>;
    center?: Record<string, never>;
    right?: Record<string, never>;
  }>,
  setup(p, { slots }) {
    const win = useWindow();
    const plat = os.platform();
    const isMac = plat === 'macos';
    const isDeskOther = plat === 'windows' || plat === 'linux';

    watch(
      () => [p.titlebarStyle, p.height, p.trafficLightX] as const,
      ([st, h, x]) => {
        if (isMac && (st === 'hiddenInset' || st === 'frameless')) {
          void win.setTitlebar(st, { height: h, trafficLightX: x });
        }
      },
      { immediate: true },
    );

    const toggleMax = async () => {
      const b = await win.getBounds();
      if (b?.maximized) await win.restore();
      else await win.maximize();
    };

    return () => {
      ensureUiTokens();
      const effImmersive = p.titlebarStyle ? p.titlebarStyle !== 'default' : p.immersive;
      const showControls = p.titlebarStyle
        ? p.titlebarStyle === 'frameless' && p.showWindowControls
        : effImmersive && p.showWindowControls;
      const leftPad = isMac && effImmersive && !p.fullscreen ? Math.round(p.trafficLightX + 68) : 10;
      const borderCls = p.bordered ? 'border-1 border-line' : 'border-0';
      return h('view', {
        class: `row items-center justify-between gap-6 pr-10 bg-panel ${borderCls} ${p.class ?? ''}`,
        style: { height: p.height, paddingLeft: leftPad, ...p.style },
      }, [
        h('view', { class: 'row items-center gap-6 grow' }, [
          slots.left?.(),
          slots.center?.(),
          h(WindowDragRegion, { class: 'grow', style: { height: Math.max(24, p.height - 6) } }),
        ]),
        h('view', { class: 'row items-center gap-6' }, [
          slots.right?.(),
          isDeskOther && showControls
            ? h('view', { class: 'row items-center gap-2 pl-4' }, [
                h('view', {
                  role: 'button',
                  ariaLabel: '最小化窗口',
                  class: 'row items-center justify-center w-28 h-26 rounded-5',
                  hoverClass: 'bg-control',
                  onClick: () => { void win.minimize(); },
                }, [h(UiIcon, { name: 'minus', size: 12, class: 'text-muted' })]),
                h('view', {
                  role: 'button',
                  ariaLabel: '最大化或还原窗口',
                  class: 'row items-center justify-center w-28 h-26 rounded-5',
                  hoverClass: 'bg-control',
                  onClick: () => { void toggleMax(); },
                }, [h(UiIcon, { name: 'maximize', size: 11, class: 'text-muted' })]),
                h('view', {
                  role: 'button',
                  ariaLabel: '关闭窗口',
                  class: 'row items-center justify-center w-28 h-26 rounded-5',
                  hoverClass: 'bg-dangerBg',
                  onClick: () => {
                    if (p.onCloseWindow) p.onCloseWindow();
                    else void quitApp();
                  },
                }, [h(UiIcon, { name: 'close', size: 12, class: 'text-muted' })]),
              ])
            : null,
        ]),
      ]);
    };
  },
});

export interface KeyHintEntry {
  readonly key: string;
  readonly label: string;
  readonly group?: string;
}

export const KeySequenceHud = /* @__PURE__ */ defineComponent({
  name: 'KeySequenceHud',
  props: {
    open: { type: Boolean, default: false },
    modeLabel: { type: String, required: true },
    prefixShortcut: { type: String, default: undefined },
    chord: { type: String, default: undefined },
    title: { type: String, default: undefined },
    persistent: { type: Boolean, default: false },
    hints: { type: Array as PropType<readonly KeyHintEntry[]>, required: true },
    width: { type: Number, default: 440 },
  },
  emits: ['cancel'],
  setup(p, { emit }) {
    const vp = useViewport();
    return () => {
      ensureUiTokens();
      const w = Math.min(p.width, Math.max(260, vp.width - 32));
      const rows = Math.ceil(p.hints.length / 2);
      const estH = 48 + rows * 26;
      const x = Math.max(16, Math.round((vp.width - w) * 0.5));
      const y = Math.max(16, vp.height - estH - 36);
      const effChord = p.chord ?? p.prefixShortcut;
      return h(Overlay, {
        open: p.open,
        x,
        y,
        backdrop: false,
        closeOnEscape: false,
        transition: 'slide-up',
        duration: { enter: 150, leave: 105 },
        easing: 'ease-out',
      }, {
        default: () =>
          h('view', {
            ariaLabel: p.modeLabel,
            class: 'col gap-8 p-12 rounded-9 border-1 border-accent bg-panel',
            style: { width: w },
          }, [
            h('view', { class: 'row items-center justify-between' }, [
              h('view', { class: 'row items-center gap-6' }, [
                h(Badge, { tone: 'accent', pulse: true, label: p.persistent ? 'MODE' : 'PREFIX' }),
                h('text', { class: 'text-12 bold text-text' }, p.title ? `${p.modeLabel} · ${p.title}` : p.modeLabel),
                effChord ? h(Kbd, { shortcut: effChord }) : null,
              ]),
              h('view', {
                role: 'button',
                ariaLabel: '退出按键模式',
                class: 'row items-center gap-4 px-6 h-20 rounded-4 bg-control border-1 border-line',
                hoverClass: 'border-accent',
                onClick: () => emit('cancel'),
              }, [
                h('text', { class: 'text-10 text-muted' }, '退出'),
                h(Kbd, { shortcut: 'Esc' }),
              ]),
            ]),
            h('view', { class: 'row wrap gap-6' },
              p.hints.map(item =>
                h('view', {
                  key: item.key,
                  class: 'row items-center gap-6 px-7 h-24 rounded-5 bg-surface border-1 border-line',
                  style: { width: Math.floor((w - 32) / 2) },
                }, [
                  h(Kbd, { shortcut: item.key }),
                  h('text', { class: 'text-11 text-text ellipsis grow' }, item.label),
                ]),
              ),
            ),
          ]),
      });
    };
  },
});
