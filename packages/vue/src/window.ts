// <Window>：在桌面上再开一个系统窗口，内容还是同一棵 Vue 组件树，数据、样式、主题直接共用。
//   <Window v-if="show" title="日志" :width="640" :height="400" @close="show = false">…</Window>
// 放在模板哪里都行：它用 <Teleport> 挂到根下，不占位置。挂载就开窗口，卸载就关。
import { defineComponent, h, nextTick, provide, ref, Teleport, type SlotsType } from '@vue/runtime-core';
import {
  centerWindow, getPlatformTarget, getWindowBounds, getWindowState, hideWindow, maximizeWindow, minimizeWindow, restoreWindow, setWindowAlwaysOnTop, setWindowBackdrop, setWindowBounds,
  setWindowFullscreen, setWindowMinSize, setWindowTitle, setWindowTitlebar, showWindow, startWindowDrag, type StyleProps, type WindowBackdrop, type WindowBoundsPatch, type WindowTitlebarOptions, type WindowTitlebarStyle,
} from '@kuaw/runtime';
import { root, type HostNode } from './renderer.ts';
import { useWindowScope, WINDOW_SCOPE, type WindowScope } from './scope.ts';

export interface WindowProps {
  title?: string;
  /** 内容区宽高，默认 640×480。打开之后再改就是改窗口大小；用户自己拖过的大小不会写回来 */
  width?: number;
  height?: number;
  minWidth?: number;
  minHeight?: number;
  /** 不写：点关闭就关。写了（v-model:open）：开不开由它说了算，点关闭只发事件，可以先问要不要保存 */
  open?: boolean;
  class?: string;
  style?: StyleProps;
}
let warned = false;
export const Window = defineComponent({
  name: 'Window',
  inheritAttrs: false,
  props: {
    title: { type: String, default: '' },
    width: { type: Number, default: 640 },
    height: { type: Number, default: 480 },
    minWidth: { type: Number, default: 0 },
    minHeight: { type: Number, default: 0 },
    open: { type: Boolean, default: undefined },
  },
  emits: { 'update:open': (_: boolean) => true, close: () => true, focus: () => true, blur: () => true },
  slots: Object as SlotsType<{ default: {} }>,
  setup(p, { emit, slots, attrs }) {
    const scope: WindowScope = { node: null }, shut = ref(false);
    provide(WINDOW_SCOPE, scope);
    const phone = /^(ios|android)/.test(getPlatformTarget());
    if (phone && !warned) { warned = true; console.warn('[kuaw] 手机上没有多窗口，<Window> 不会显示'); }
    const close = () => {
      emit('update:open', false);
      emit('close');
      void nextTick(() => { if (p.open === undefined) shut.value = true; }); // 外面用 v-if 关掉的话，这时已经卸载了
    };
    return () => (phone || shut.value || p.open === false ? null : h(Teleport, { to: root as any }, [
      h('window', {
        ...attrs, bind: (n: HostNode) => { scope.node = n; },
        title: p.title, width: p.width, height: p.height, minWidth: p.minWidth, minHeight: p.minHeight,
        onClose: close, onFocus: () => emit('focus'), onBlur: () => emit('blur'),
      }, slots.default?.({})),
    ]));
  },
});

/** 操作组件所在的窗口；在主窗口里用就是主窗口。要在 setup 里调 */
export function useWindow() {
  const scope = useWindowScope(), id = () => scope.node?.id ?? 0;
  return {
    /** 主窗口是 0 */
    get id() { return id(); },
    setTitle: (title: string) => setWindowTitle(title, id()),
    getBounds: () => getWindowBounds(id()),
    getState: () => getWindowState(id()),
    setBounds: (b: WindowBoundsPatch) => setWindowBounds(b, id()),
    setMinSize: (width: number, height: number) => setWindowMinSize(width, height, id()),
    show: () => showWindow(id()),
    hide: () => hideWindow(id()),
    minimize: () => minimizeWindow(id()),
    maximize: () => maximizeWindow(id()),
    restore: () => restoreWindow(id()),
    center: () => centerWindow(id()),
    setAlwaysOnTop: (on: boolean) => setWindowAlwaysOnTop(on, id()),
    setBackdrop: (b: WindowBackdrop) => setWindowBackdrop(b, id()),
    setTitlebar: (s: WindowTitlebarStyle, opts?: Omit<WindowTitlebarOptions, 'win'>) =>
      setWindowTitlebar(s, opts ? { ...opts, win: id() } : id()),
    setFullscreen: (on?: boolean) => setWindowFullscreen(on, id()),
    startDrag: () => startWindowDrag(id()),
  };
}
