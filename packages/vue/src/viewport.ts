// 跨平台响应式视口、DPI 缩放因子与安全区（灵动岛 / 刘海 / 底部手势条）组合式状态。
// 由 C 微内核在 core_layout 单点统一派发 EV_VIEWPORT，macOS / Windows / Linux / iOS / Android / kuaw-headless 六端共用。
import { reactive, readonly } from '@vue/runtime-core';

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

const insetsState = reactive({
  top: 0,
  right: 0,
  bottom: 0,
  left: 0,
});

const state = reactive({
  width: 960,
  height: 640,
  scale: 2,
  insets: insetsState,
  compact: false,
  portrait: false,
  keyboardHeight: 0,
  keyboardOpen: false,
});

const view = readonly(state) as ViewportState;

/** 内部入口：接收 C 端 EV_VIEWPORT ("w,h,scale,top,right,bottom,left") 并原地更新响应式字段 */
export function updateViewportFromNative(payload: string): void {
  const parts = payload.split(',');
  if (parts.length < 3) return;
  const w = +(parts[0] ?? 0) || state.width;
  const h = +(parts[1] ?? 0) || state.height;
  const sc = +(parts[2] ?? 0) || state.scale;
  const tp = +(parts[3] ?? 0) || 0;
  const rt = +(parts[4] ?? 0) || 0;
  const bt = +(parts[5] ?? 0) || 0;
  const lf = +(parts[6] ?? 0) || 0;
  const kb = Math.max(0, +(parts[7] ?? 0) || 0);
  const kbOpen = kb > 0.5;
  if (state.width !== w) state.width = w;
  if (state.height !== h) state.height = h;
  if (state.scale !== sc) state.scale = sc;
  if (insetsState.top !== tp) insetsState.top = tp;
  if (insetsState.right !== rt) insetsState.right = rt;
  if (insetsState.bottom !== bt) insetsState.bottom = bt;
  if (insetsState.left !== lf) insetsState.left = lf;
  const compact = w < COMPACT_WIDTH;
  const portrait = h > w;
  if (state.compact !== compact) state.compact = compact;
  if (state.portrait !== portrait) state.portrait = portrait;
  if (state.keyboardHeight !== kb) state.keyboardHeight = kb;
  if (state.keyboardOpen !== kbOpen) state.keyboardOpen = kbOpen;
}

/** 读取跨平台实时响应式视口尺寸、DPI 缩放与移动端安全区状态 */
export function useViewport(): ViewportState {
  return view;
}
