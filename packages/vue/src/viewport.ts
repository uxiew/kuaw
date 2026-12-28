// 跨平台响应式视口、DPI 缩放因子与安全区（灵动岛 / 刘海 / 底部手势条）组合式状态。
// 由 C 微内核在 core_layout 单点统一派发 EV_VIEWPORT，macOS / Windows / Linux / iOS / Android / kuaw-headless 六端共用。
import { reactive, readonly } from '@vue/runtime-core';
import type { HostNode } from './renderer.ts';
import { useWindowScope } from './scope.ts';

export interface SafeInsets {
  readonly top: number;
  readonly right: number;
  readonly bottom: number;
  readonly left: number;
}

export interface ViewportState {
  /** 当前窗口或屏幕逻辑宽度（DIP） */
  readonly width: number;
  /** 当前窗口或屏幕逻辑高度（DIP） */
  readonly height: number;
  /** 物理像素密度缩放因子（如 1 / 1.25 / 1.5 / 2 / 2.75 / 3） */
  readonly scale: number;
  /** 移动端安全区内边距（桌面端恒为 0） */
  readonly insets: SafeInsets;
  /** 紧凑窄屏视口（width < 680 DIP，如手机竖屏或窄分屏） */
  readonly compact: boolean;
  /** 竖屏比例（height > width） */
  readonly portrait: boolean;
  /** 移动端软键盘当前遮挡高度（逻辑 DIP；收起或桌面端恒为 0） */
  readonly keyboardHeight: number;
  /** 移动端软键盘当前是否处于展开态（keyboardHeight > 0.5） */
  readonly keyboardOpen: boolean;
}

const COMPACT_WIDTH = 680;

type State = { -readonly [K in keyof Omit<ViewportState, 'insets'>]: ViewportState[K] } & { insets: { -readonly [K in keyof SafeInsets]: SafeInsets[K] } };
const fresh = (): State => reactive({ width: 960, height: 640, scale: 2, insets: { top: 0, right: 0, bottom: 0, left: 0 }, compact: false, portrait: false, keyboardHeight: 0, keyboardOpen: false });
const main = fresh(), mainView = readonly(main) as ViewportState, others = new WeakMap<HostNode, State>();
const stateOf = (win: HostNode | null): State => (win ? others.get(win) ?? others.set(win, fresh()).get(win)! : main);
/** 值没变就不写，免得白白触发重新渲染 */
const put = <T extends object, K extends keyof T>(o: T, k: K, v: T[K]) => { if (o[k] !== v) o[k] = v; };

/** 内部入口：接收 C 端 EV_VIEWPORT ("w,h,scale,top,right,bottom,left,键盘")。win 是 <Window> 节点，null = 主窗口 */
export function updateViewportFromNative(payload: string, win: HostNode | null): void {
  const v = payload.split(',').map(x => +x || 0), s = stateOf(win);
  if (v.length < 3) return;
  const w = v[0] || s.width, h = v[1] || s.height, kb = Math.max(0, v[7] ?? 0);
  put(s, 'width', w);
  put(s, 'height', h);
  put(s, 'scale', v[2] || s.scale);
  put(s.insets, 'top', v[3] ?? 0);
  put(s.insets, 'right', v[4] ?? 0);
  put(s.insets, 'bottom', v[5] ?? 0);
  put(s.insets, 'left', v[6] ?? 0);
  put(s, 'compact', w < COMPACT_WIDTH);
  put(s, 'portrait', h > w);
  put(s, 'keyboardHeight', kb);
  put(s, 'keyboardOpen', kb > 0.5);
}

/** 组件所在窗口的响应式大小、DPI 缩放与移动端安全区。在 <Window> 里用就是那个窗口的，在组件外面调就是主窗口的 */
export function useViewport(): ViewportState {
  const { node } = useWindowScope();
  return node ? readonly(stateOf(node)) as ViewportState : mainView;
}
