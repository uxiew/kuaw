// 系统状态栏托盘菜单（useTray）与操作系统级全局唤醒热键（useGlobalHotkey）组合式封装：
// - useTray 支持静态配置或响应式工厂 () => UseTrayConfig，菜单勾选/禁用/文字变化时自动增量同步至 OS 状态栏，作用域销毁自动移除；
// - useGlobalHotkey 支持单键或组合数组与响应式 enabled 开关，窗口隐藏至托盘或后台失焦时仍可响应唤醒，卸载时自动释放系统热键槽位。
import { getCurrentScope, onScopeDispose, watchEffect } from '@vue/runtime-core';
import {
  onTrayEvent, registerGlobalHotkey, removeTray, setTray,
  type GlobalHotkeyHandle, type GlobalKeyEvent, type MenuItem, type TrayEvent, type TrayOptions,
} from '@kuaw/runtime';

export interface UseTrayConfig extends TrayOptions {
  /** 是否启用系统托盘（默认 true；传 false 时动态移除状态栏图标） */
  enabled?: boolean;
  /** 点击托盘主图标（无下拉菜单或左键激活）时回调 */
  onActivate?: () => void;
  /** 点击托盘下拉菜单项时回调，参数为菜单项 id */
  onMenu?: (itemId: string) => void;
  /** 用户点击主窗口关闭按钮 [X] 被 closeToTray 拦截隐藏至后台时回调 */
  onCloseToTray?: () => void;
  /** 统一托盘事件回调 */
  onEvent?: (ev: TrayEvent) => void;
}

function serializeTraySig(cfg: UseTrayConfig): string {
  if (cfg.enabled === false) return 'OFF';
  const items = (cfg.items ?? []).map((it: MenuItem) =>
    it.separator
      ? '-'
      : `${it.id}\t${it.disabled ? 1 : 0}\t${it.checked ? 1 : 0}\t${it.label}\t${it.shortcut ?? ''}`,
  );
  return `ON|${cfg.closeToTray ? 1 : 0}|${cfg.title ?? 'kuaw'}|${cfg.tooltip ?? ''}|${items.join('\n')}`;
}

/** 声明并响应式同步系统状态栏托盘图标、菜单及关闭隐藏拦截（返回手动销毁函数） */
export function useTray(source: UseTrayConfig | (() => UseTrayConfig)): () => void {
  let latest: UseTrayConfig | null = null;
  let lastSig = '';
  let stopped = false;

  const offEvent = onTrayEvent(ev => {
    if (stopped || !latest || latest.enabled === false) return;
    if (ev.action === 'activate') latest.onActivate?.();
    else if (ev.action === 'menu') latest.onMenu?.(ev.itemId);
    else if (ev.action === 'close-hidden') latest.onCloseToTray?.();
    latest.onEvent?.(ev);
  });

  const stopEffect = watchEffect(() => {
    if (stopped) return;
    const cfg = typeof source === 'function' ? source() : source;
    latest = cfg;
    const sig = serializeTraySig(cfg);
    if (sig === lastSig) return;
    lastSig = sig;
    if (cfg.enabled === false) void removeTray();
    else void setTray(cfg);
  });

  const stop = () => {
    if (stopped) return;
    stopped = true;
    stopEffect();
    offEvent();
    if (lastSig && lastSig !== 'OFF') {
      lastSig = 'OFF';
      void removeTray();
    }
  };

  if (getCurrentScope()) onScopeDispose(stop);
  return stop;
}

export interface GlobalHotkeyOptions {
  /** 动态启用条件（支持布尔值或响应式谓词 () => boolean；默认 true） */
  enabled?: boolean | (() => boolean);
}

/** 注册操作系统级全局唤醒热键（如 'Mod+Shift+K'，主窗口隐藏在托盘或后台时仍可触发），作用域销毁时自动注销 */
export function useGlobalHotkey(
  combo: string | readonly string[],
  handler: (ev: GlobalKeyEvent) => void,
  options?: GlobalHotkeyOptions,
): () => void {
  const specs = (typeof combo === 'string' ? [combo] : [...combo]).filter(Boolean);
  let activeHandles: GlobalHotkeyHandle[] = [];
  let isActive = false;
  let stopped = false;

  const clearHandles = () => {
    if (!activeHandles.length) return;
    const prev = activeHandles;
    activeHandles = [];
    isActive = false;
    for (const h of prev) void h.unregister();
  };

  const stopEffect = watchEffect(() => {
    if (stopped) return;
    const en = options?.enabled;
    const want = en === undefined ? true : (typeof en === 'function' ? Boolean(en()) : Boolean(en));
    if (want && !isActive) {
      isActive = true;
      activeHandles = specs.map(sp => registerGlobalHotkey(sp, ev => {
        if (!stopped && isActive) handler(ev);
      }));
    } else if (!want && isActive) {
      clearHandles();
    }
  });

  const stop = () => {
    if (stopped) return;
    stopped = true;
    stopEffect();
    clearHandles();
  };

  if (getCurrentScope()) onScopeDispose(stop);
  return stop;
}
