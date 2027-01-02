// 跨平台桌面与外接键盘工作台快捷键引擎（useHotkey）：
// - 统一由 C 微内核 core_key 过滤掉输入法拼音组词期按键与系统输入框原生复制/粘贴/撤销热键后通过 EV_KEY 下发；
// - 支持 'Mod+K'（macOS/iOS 映射 ⌘，Windows/Linux/Android 映射 Ctrl）、'Ctrl+Shift+P'、'Mod++'、'ArrowDown'、'Escape'、'/' 等单键或多组合数组；
// - 输入框获焦时默认自动屏蔽无修饰符单键（如 '/'、'ArrowDown'），确保正常打字零干扰；
// - <Dialog> 模态框打开期间自动将快捷键作用域隔离至栈顶模态子树（除非显式声明 global: true），防止穿透误触背景页面；组件卸载时自动注销监听。
import { getCurrentInstance, inject, onBeforeUnmount, type InjectionKey } from '@vue/runtime-core';
import { KMOD } from '@kuaw/runtime';
import type { HostNode } from './renderer.ts';
import { useWindowScope, type WindowScope } from './scope.ts';

export const KUAW_MODAL_SCOPE: InjectionKey<number> = Symbol('kuaw-modal-scope');
interface ModalScopeEntry {
  scopeId: number;
  win: WindowScope;
  wrapperUid: number;
}
const activeModalScopes: ModalScopeEntry[] = [];
let nextModalScope = 1;

export function allocHotkeyModalScope(): number {
  return nextModalScope++;
}

export function pushHotkeyModalScope(scopeId: number, win: WindowScope, wrapperUid = -1): void {
  if (!scopeId) return;
  const idx = activeModalScopes.findIndex(x => x.scopeId === scopeId);
  if (idx >= 0) activeModalScopes.splice(idx, 1);
  activeModalScopes.push({ scopeId, win, wrapperUid });
}

export function popHotkeyModalScope(scopeId: number): void {
  if (!scopeId) return;
  const idx = activeModalScopes.findIndex(x => x.scopeId === scopeId);
  if (idx >= 0) activeModalScopes.splice(idx, 1);
}

export function topHotkeyModalScope(): number {
  return activeModalScopes[activeModalScopes.length - 1]?.scopeId ?? 0;
}

/** 这个窗口里最上面的对话框。别的窗口开着对话框，不影响这个窗口的快捷键 */
const topHotkeyModalEntry = (win: HostNode | null) => activeModalScopes.findLast(x => x.win.node === win);

export interface KeyEvent {
  readonly type: 'keydown';
  readonly key: string;
  readonly mods: number;
  readonly ctrlKey: boolean;
  readonly metaKey: boolean;
  readonly altKey: boolean;
  readonly shiftKey: boolean;
  /** 跨平台主修饰键：macOS / iOS 为 ⌘ Command，Windows / Linux / Android 为 Ctrl */
  readonly modKey: boolean;
  /** 触发瞬间是否有 <Input> 处于获焦态 */
  readonly inputFocused: boolean;
  stopPropagation(): void;
}

export interface HotkeyOptions {
  /** 输入框获焦时是否仍响应无主修饰键的按键（如 Escape / F5；默认 false） */
  allowInInput?: boolean;
  /** 动态启用条件（支持布尔值或响应式谓词 () => boolean） */
  enabled?: boolean | (() => boolean);
  /** 为 true 时不管在哪个窗口、有没有开着 <Dialog> 都响应（默认 false：只在组件自己的窗口里响应，对话框打开时暂停背景层的快捷键） */
  global?: boolean;
  /** 显式绑定所属模态作用域编号（供异步事件或 watch 回调中使用 setup 期捕获的作用域） */
  scopeId?: number;
  /** 同上，所属的窗口 */
  win?: WindowScope;
}

interface ParsedChord {
  key: string;
  mod: boolean;
  ctrl: boolean;
  meta: boolean;
  alt: boolean;
  shift: boolean;
  hasCommandMod: boolean;
}

const KEY_ALIASES: Record<string, string> = {
  esc: 'escape',
  escape: 'escape',
  return: 'enter',
  enter: 'enter',
  tab: 'tab',
  space: 'space',
  ' ': 'space',
  up: 'arrowup',
  down: 'arrowdown',
  left: 'arrowleft',
  right: 'arrowright',
  arrowup: 'arrowup',
  arrowdown: 'arrowdown',
  arrowleft: 'arrowleft',
  arrowright: 'arrowright',
  pgup: 'pageup',
  pageup: 'pageup',
  pgdn: 'pagedown',
  pagedown: 'pagedown',
  home: 'home',
  end: 'end',
  backspace: 'backspace',
  del: 'delete',
  delete: 'delete',
  plus: '+',
};

function normKey(raw: string): string {
  const low = raw.toLowerCase();
  return KEY_ALIASES[low] ?? low;
}

function splitChordParts(spec: string): string[] {
  const t = spec.trim();
  if (!t) return [];
  if (t === '+') return ['+'];
  const plusTail = /^(.*?)\+\s*\+$/.exec(t);
  if (plusTail) {
    const head = plusTail[1]!.split('+').map(s => s.trim()).filter(Boolean);
    return [...head, '+'];
  }
  return t.split('+').map(s => s.trim()).filter(Boolean);
}

function parseChord(spec: string): ParsedChord {
  const parts = splitChordParts(spec);
  let mod = false, ctrl = false, meta = false, alt = false, shift = false, key = '';
  for (let i = 0; i < parts.length; i++) {
    const p = parts[i]!, low = p.toLowerCase();
    const isLast = i === parts.length - 1;
    if (!isLast && (low === 'mod' || low === 'primary' || low === 'cmdorctrl')) mod = true;
    else if (!isLast && (low === 'ctrl' || low === 'control')) ctrl = true;
    else if (!isLast && (low === 'cmd' || low === 'command' || low === 'meta' || low === 'super')) meta = true;
    else if (!isLast && (low === 'alt' || low === 'opt' || low === 'option')) alt = true;
    else if (!isLast && low === 'shift') shift = true;
    else key = normKey(p);
  }
  return { key, mod, ctrl, meta, alt, shift, hasCommandMod: mod || ctrl || meta || alt };
}

function matchChord(c: ParsedChord, e: KeyEvent): boolean {
  const ek = normKey(e.key);
  const keyOk = ek === c.key || (c.key === '+' && c.hasCommandMod && ek === '=');
  if (!c.key || !keyOk) return false;
  if (c.alt !== ((e.mods & KMOD.ALT) !== 0)) return false;
  // 符号键（如 '?' / '+'）在不同键盘布局可能自带 Shift，仅当组合显式声明 Shift 或为字母/功能键时强校验 Shift
  const checkShift = c.shift || c.key.length > 1 || (c.key >= 'a' && c.key <= 'z');
  if (checkShift && c.shift !== ((e.mods & KMOD.SHIFT) !== 0)) return false;
  if (c.mod) {
    if ((e.mods & KMOD.PRIMARY) === 0) return false;
    const bothCtrlMeta = (e.mods & (KMOD.CTRL | KMOD.META)) === (KMOD.CTRL | KMOD.META);
    if (bothCtrlMeta && !c.ctrl && !c.meta) return false;
    if (c.ctrl && (e.mods & KMOD.CTRL) === 0) return false;
    if (c.meta && (e.mods & KMOD.META) === 0) return false;
    return true;
  }
  return c.ctrl === ((e.mods & KMOD.CTRL) !== 0) && c.meta === ((e.mods & KMOD.META) !== 0);
}

interface Entry {
  chords: ParsedChord[];
  handler: (e: KeyEvent) => void;
  scopeId: number;
  win: WindowScope;
  ownerUid: number;
  opts?: HotkeyOptions;
}
const listeners: Entry[] = [];

/** win：按键发生在哪个窗口，null = 主窗口。返回有没有人接这个键 */
export function dispatchGlobalKey(e: KeyEvent, isStopped: () => boolean, win: HostNode | null): boolean {
  let used = false;
  const top = topHotkeyModalEntry(win);
  for (let i = listeners.length - 1; i >= 0 && !isStopped(); i--) {
    const it = listeners[i]!;
    if (it.win.node !== win && !it.opts?.global) continue;
    if (top && !it.opts?.global) {
      const inTop = it.scopeId === top.scopeId || (top.wrapperUid >= 0 && it.ownerUid === top.wrapperUid);
      if (!inTop) continue;
    }
    const en = it.opts?.enabled;
    if (en === false || (typeof en === 'function' && !en())) continue;
    for (let k = 0; k < it.chords.length; k++) {
      const ch = it.chords[k]!;
      if (e.inputFocused && !ch.hasCommandMod && !it.opts?.allowInInput) continue;
      if (matchChord(ch, e)) {
        used = true;
        it.handler(e);
        break;
      }
    }
  }
  return used;
}

/** 注册组件作用域快捷键（如 useHotkey(['Mod+K', '/'], () => inputRef.value?.focus())），返回手动注销函数 */
export function useHotkey(
  combo: string | readonly string[],
  handler: (e: KeyEvent) => void,
  options?: HotkeyOptions,
): () => void {
  const inst = getCurrentInstance();
  const scopeId = options?.scopeId !== undefined ? options.scopeId : (inst ? inject(KUAW_MODAL_SCOPE, 0) : 0);
  const ownerUid = inst ? inst.uid : -1;
  const specs = typeof combo === 'string' ? [combo] : combo;
  const entry: Entry = { chords: specs.map(parseChord), handler, scopeId, win: options?.win ?? useWindowScope(), ownerUid, opts: options };
  listeners.push(entry);
  const stop = () => {
    const idx = listeners.indexOf(entry);
    if (idx >= 0) listeners.splice(idx, 1);
  };
  if (inst) onBeforeUnmount(stop);
  return stop;
}
