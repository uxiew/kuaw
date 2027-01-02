// 跨平台原生系统服务：剪贴板、原生弹出菜单、状态栏托盘与菜单、全局唤醒热键、窗口几何与显隐控制、单/多文件及目录选择框、本地 UTF-8 文件读写、异步整包与实时流式 HTTP/HTTPS 请求。
// 所有调用经 OP.CMD 走宿主，在 QuickJS 单文件发布态、kuaw-headless 与 kuaw dev（Node --inspect 子进程）下 100% 同构。
import { dispatchAnimDone } from './anim.ts';
import { base64ToBytes } from './prelude/encoding.ts';
import { batch, CMD, EV, f, GKEY, KMOD, MENU_FLAG, OP, TRAY_EV, TRAY_FLAG, WIN_OP, WIN_TITLEBAR } from './protocol.ts';

let nextReq = 1;
const pending = new Map<number, (res: { ok: boolean; code: number; text: string }) => void>();

interface ActiveStreamEntry {
  readonly method: string;
  readonly url: string;
  readonly onHeaders: (info: { status: number; ok: boolean; headers: Record<string, string> }) => void;
  readonly onChunk: (chunk: Uint8Array) => void;
  readonly onEnd: () => void;
  readonly onError: (err: unknown) => void;
  readonly cleanup: () => void;
}
const streams = new Map<number, ActiveStreamEntry>();

function allocReqId(): number {
  const id = nextReq++;
  if (nextReq > 0x3fffffff) nextReq = 1;
  return id;
}

let wsHook: ((id: number, seq: number, text: string) => void) | null = null;
/** 嵌入式引擎里的 WebSocket（prelude/websocket.ts）用它收事件；开发时用 Node 自带的，不走这里 */
export function bindWsDispatcher(fn: (id: number, seq: number, text: string) => void) { wsHook = fn; ensureFallbackEventHook(); }
export function dispatchWsFromNative(id: number, seq: number, text: string) { wsHook?.(id, seq, text); }

let launchHook: ((flags: number, raw: string) => void) | null = null;
const launchEarly: [number, string][] = []; // 用不到 onLaunch 的应用不会带上 launch.ts，攒着也就一条
export function bindLaunchDispatcher(fn: (flags: number, raw: string) => void) { launchHook = fn; for (const l of launchEarly.splice(0)) fn(...l); }
export function dispatchLaunchFromNative(flags: number, raw: string) { if (launchHook) launchHook(flags, raw); else launchEarly.push([flags, raw]); }

let extEventHook: ((raw: string) => void) | null = null;
export function bindExtEventDispatcher(fn: (raw: string) => void) { extEventHook = fn; }
export function dispatchExtEventFromNative(raw: string) { extEventHook?.(raw); }

const lifecycleHooks = new Set<(seq: number, raw: string) => void>();
export function bindLifecycleDispatcher(fn: (seq: number, raw: string) => void) { lifecycleHooks.add(fn); ensureFallbackEventHook(); }
export function dispatchLifecycleFromNative(seq: number, raw: string) { for (const fn of lifecycleHooks) fn(seq, raw); }

let appMenuHook: ((itemId: string) => void) | null = null;
export function bindAppMenuDispatcher(fn: (itemId: string) => void) { appMenuHook = fn; }
export function dispatchAppMenuFromNative(itemId: string) { appMenuHook?.(itemId); }

function ensureFallbackEventHook() {
  if (typeof kuaw !== 'undefined' && !kuaw.onevent) {
    kuaw.onevent = (kind, id, seq, text) => {
      if (kind === EV.REPLY) resolveCmdReply(id, seq, text);
      else if (kind === EV.HTTP_STREAM) dispatchHttpStream(id, seq, text);
      else if (kind === EV.WS) wsHook?.(id, seq, text);
      else if (kind === EV.LAUNCH) dispatchLaunchFromNative(id, text);
      else if (kind === EV.TRAY) dispatchTrayEvent(seq, text);
      else if (kind === EV.GLOBAL_KEY) dispatchSystemGlobalKey(id, seq, text);
      else if (kind === EV.EXT) extEventHook?.(text);
      else if (kind === EV.ANIM_DONE) dispatchAnimDone(id, seq);
      else if (kind === EV.LIFECYCLE) dispatchLifecycleFromNative(seq, text);
      else if (kind === EV.APP_MENU) appMenuHook?.(text);
    };
  }
}

export function resolveCmdReply(reqId: number, seq: number, text: string) {
  const fn = pending.get(reqId);
  if (fn) {
    pending.delete(reqId);
    fn({ ok: seq !== 0, code: seq, text });
    return;
  }
  if (streams.has(reqId)) {
    dispatchHttpStream(reqId, 0, text || '当前宿主拒绝流式 HTTP 请求');
  }
}

function parseRawHeaders(rawHdr: string): Record<string, string> {
  const headers: Record<string, string> = {};
  for (const line of rawHdr.split('\n')) {
    const col = line.indexOf(':');
    if (col > 0) {
      const k = line.slice(0, col).trim().toLowerCase();
      const v = line.slice(col + 1).trim();
      headers[k] = headers[k] ? `${headers[k]}, ${v}` : v;
    }
  }
  return headers;
}

function makeAbortError(reason?: unknown): unknown {
  return reason !== undefined ? reason : Object.assign(Error('请求已中止'), { name: 'AbortError' });
}

export function dispatchHttpStream(reqId: number, seq: number, text: string) {
  const st = streams.get(reqId);
  if (!st) return;
  if (seq >= 100) {
    st.onHeaders({ status: seq, ok: seq >= 200 && seq < 300, headers: parseRawHeaders(text) });
    return;
  }
  if (seq === 1) {
    if (text) st.onChunk(base64ToBytes(text));
    return;
  }
  streams.delete(reqId);
  st.cleanup();
  if (seq === 2) {
    st.onEnd();
  } else {
    const err = text === 'ABORTED'
      ? makeAbortError()
      : TypeError(text || `流式网络请求失败: ${st.method} ${st.url}`);
    st.onError(err);
  }
}

export function sendRawCmd(cmd: number, a: number, b: number, payload: string): Promise<{ ok: boolean; code: number; text: string }> {
  ensureFallbackEventHook();
  const id = allocReqId();
  return new Promise(resolve => {
    pending.set(id, resolve);
    batch.words(OP.CMD, [id, cmd, a, b, payload]);
  });
}
const sendCmd = sendRawCmd;

const cleanMenuCell = (s: string) => s.replace(/[\r\n\t]/g, ' ');

/** 跨平台系统剪贴板（UTF-8 纯文本） */
export const clipboard = {
  async readText(): Promise<string> {
    const r = await sendCmd(CMD.CLIP_GET, 0, 0, '');
    return r.text;
  },
  async writeText(text: string): Promise<boolean> {
    const r = await sendCmd(CMD.CLIP_SET, 0, 0, String(text));
    return r.ok;
  },
};

/** 查询当前静态文本选区的 UTF-8 内容（供自定义右键菜单等读取；当前无选区时返回空字符串） */
export async function getSelectedText(): Promise<string> {
  const r = await sendCmd(CMD.SEL_GET, 0, 0, '');
  return r.ok ? r.text : '';
}

export type MenuItem =
  | { separator: true; id?: never; label?: never; disabled?: never; checked?: never; shortcut?: never }
  | { id: string; label: string; disabled?: boolean; checked?: boolean; shortcut?: string; separator?: false };

function encodeMenuLines(items: readonly MenuItem[]): string[] {
  return items.map(it => {
    if (it.separator) return `-\t${MENU_FLAG.SEP}\t-`;
    const fl = (it.disabled ? MENU_FLAG.DISABLED : 0) | (it.checked ? MENU_FLAG.CHECKED : 0);
    return `${cleanMenuCell(it.id)}\t${fl}\t${cleanMenuCell(it.label)}${it.shortcut ? `\t${cleanMenuCell(it.shortcut)}` : ''}`;
  });
}

/** 在指定布局坐标（缺省为当前鼠标指针处）弹出系统原生菜单，返回点中项的 id；取消返回 null */
export async function showMenu(items: readonly MenuItem[], pos?: { x: number; y: number }): Promise<string | null> {
  const ax = pos && pos.x >= 0 ? f(pos.x) : 0xffffffff;
  const ay = pos && pos.y >= 0 ? f(pos.y) : 0xffffffff;
  const r = await sendCmd(CMD.MENU, ax, ay, encodeMenuLines(items).join('\n'));
  return r.ok && r.text ? r.text : null;
}

// ---------- 系统状态栏托盘图标与菜单（CMD_TRAY / EV_TRAY） ----------
export type TrayAction = 'activate' | 'menu' | 'close-hidden';

export interface TrayEvent {
  readonly action: TrayAction;
  /** 当 action === 'menu' 时为被点击的菜单项 id，其余为空字符串 */
  readonly itemId: string;
}

export interface TrayOptions {
  /** 状态栏标题（macOS NSStatusItem 文本；Windows/Linux 作为默认回退提示） */
  title?: string;
  /** 鼠标悬停提示语（Tooltip） */
  tooltip?: string;
  /** 点击主窗口关闭按钮 [X] 时是否拦截并隐藏至托盘常驻而非退出进程（默认 false） */
  closeToTray?: boolean;
  /** 托盘菜单项列表（支持勾选态 checked、禁用态 disabled、分隔线 separator 与快捷键提示 shortcut） */
  items?: readonly MenuItem[];
}

const trayListeners = new Set<(ev: TrayEvent) => void>();

export function dispatchTrayEvent(seq: number, text: string): void {
  const action: TrayAction = seq === TRAY_EV.MENU ? 'menu' : seq === TRAY_EV.CLOSE_HIDE ? 'close-hidden' : 'activate';
  const ev: TrayEvent = { action, itemId: action === 'menu' ? text : '' };
  for (const fn of [...trayListeners]) fn(ev);
}

/** 订阅系统状态栏托盘点击、菜单项点选与关闭隐藏事件，返回取消订阅函数 */
export function onTrayEvent(listener: (ev: TrayEvent) => void): () => void {
  trayListeners.add(listener);
  return () => { trayListeners.delete(listener); };
}

/** 创建或实时热更新系统状态栏托盘图标、Tooltip、菜单与关闭隐藏策略（移动端优雅返回 false） */
export async function setTray(options: TrayOptions): Promise<boolean> {
  const flags = TRAY_FLAG.ENABLE | (options.closeToTray ? TRAY_FLAG.CLOSE_HIDE : 0);
  const head = `${cleanMenuCell(options.title ?? 'kuaw')}\t${cleanMenuCell(options.tooltip ?? '')}`;
  const lines = [head, ...encodeMenuLines(options.items ?? [])];
  const r = await sendCmd(CMD.TRAY, flags, 0, lines.join('\n'));
  return r.ok;
}

/** 移除系统状态栏托盘图标并恢复常规窗口关闭退出行为 */
export async function removeTray(): Promise<boolean> {
  const r = await sendCmd(CMD.TRAY, 0, 0, '');
  return r.ok;
}

// ---------- 系统级全局唤醒热键（CMD_GLOBAL_KEY / EV_GLOBAL_KEY） ----------
export interface GlobalKeyEvent {
  readonly slot: number;
  readonly combo: string;
  readonly key: string;
  readonly mods: number;
}

export interface GlobalHotkeyHandle {
  readonly slot: number;
  readonly combo: string;
  readonly ready: Promise<boolean>;
  unregister(): Promise<boolean>;
}

const GLOBAL_KEY_ALIASES: Record<string, string> = {
  esc: 'Escape',
  escape: 'Escape',
  return: 'Enter',
  enter: 'Enter',
  tab: 'Tab',
  space: 'Space',
  ' ': 'Space',
  up: 'ArrowUp',
  arrowup: 'ArrowUp',
  down: 'ArrowDown',
  arrowdown: 'ArrowDown',
  left: 'ArrowLeft',
  arrowleft: 'ArrowLeft',
  right: 'ArrowRight',
  arrowright: 'ArrowRight',
  pgup: 'PageUp',
  pageup: 'PageUp',
  pgdn: 'PageDown',
  pagedown: 'PageDown',
  home: 'Home',
  end: 'End',
  backspace: 'Backspace',
  del: 'Delete',
  delete: 'Delete',
  plus: '=',
  '+': '=',
};

function splitGlobalChordParts(trimmed: string): string[] {
  if (trimmed === '+') return ['+'];
  const plusTail = /^(.*?)\+\s*\+$/.exec(trimmed);
  if (plusTail) {
    const head = plusTail[1]!.split('+').map(s => s.trim()).filter(Boolean);
    return [...head, '+'];
  }
  return trimmed.split('+').map(s => s.trim()).filter(Boolean);
}

export function parseHotkeyChord(spec: string): { mods: number; key: string } | null {
  const trimmed = String(spec ?? '').trim();
  if (!trimmed) return null;
  const parts = splitGlobalChordParts(trimmed);
  if (!parts.length) return null;
  let mods = 0;
  let rawKey = '';
  for (let i = 0; i < parts.length; i++) {
    const p = parts[i]!, low = p.toLowerCase();
    const isLast = i === parts.length - 1;
    if (!isLast && (low === 'mod' || low === 'primary' || low === 'cmdorctrl')) mods |= KMOD.PRIMARY;
    else if (!isLast && (low === 'ctrl' || low === 'control')) mods |= KMOD.CTRL;
    else if (!isLast && (low === 'cmd' || low === 'command' || low === 'meta' || low === 'super')) mods |= KMOD.META;
    else if (!isLast && (low === 'alt' || low === 'opt' || low === 'option')) mods |= KMOD.ALT;
    else if (!isLast && low === 'shift') mods |= KMOD.SHIFT;
    else rawKey = p;
  }
  if (!rawKey) return null;
  const lowKey = rawKey.toLowerCase();
  const alias = GLOBAL_KEY_ALIASES[lowKey];
  if (alias) return { mods, key: alias };
  if (/^f(?:[1-9]|1[0-2])$/i.test(rawKey)) return { mods, key: `F${rawKey.slice(1)}` };
  if (rawKey.length === 1 && /^[a-z0-9/.,-=]$/i.test(rawKey)) return { mods, key: lowKey };
  return null;
}

interface GlobalKeyEntry {
  readonly token: symbol;
  readonly combo: string;
  readonly handler: (ev: GlobalKeyEvent) => void;
}
const globalKeySlots = new Map<number, GlobalKeyEntry>();

export function dispatchSystemGlobalKey(slot: number, mods: number, key: string): void {
  const entry = globalKeySlots.get(slot);
  if (entry) entry.handler({ slot, combo: entry.combo, key, mods });
}

/** 注册操作系统级全局唤醒热键（1..64 槽位，窗口隐藏在托盘或失焦后台时仍可触发） */
export function registerGlobalHotkey(combo: string, handler: (ev: GlobalKeyEvent) => void): GlobalHotkeyHandle {
  const parsed = parseHotkeyChord(combo);
  let slot = 0;
  if (parsed) {
    for (let i = 1; i <= GKEY.MAX_SLOTS; i++) {
      if (!globalKeySlots.has(i)) { slot = i; break; }
    }
  }
  if (!parsed || !slot) {
    return { slot: 0, combo, ready: Promise.resolve(false), unregister: () => Promise.resolve(false) };
  }
  const token = Symbol(combo);
  globalKeySlots.set(slot, { token, combo, handler });
  const ready = sendCmd(CMD.GLOBAL_KEY, slot, GKEY.REG_BIT | parsed.mods, parsed.key).then(r => {
    if (!r.ok && globalKeySlots.get(slot)?.token === token) globalKeySlots.delete(slot);
    return r.ok;
  });
  return {
    slot,
    combo,
    ready,
    async unregister(): Promise<boolean> {
      if (globalKeySlots.get(slot)?.token !== token) return false;
      globalKeySlots.delete(slot);
      const r = await sendCmd(CMD.GLOBAL_KEY, slot, 0, '');
      return r.ok;
    },
  };
}

/** 清空当前进程已注册的全部系统级全局热键 */
export async function unregisterAllGlobalHotkeys(): Promise<boolean> {
  globalKeySlots.clear();
  const r = await sendCmd(CMD.GLOBAL_KEY, 0, 0, '');
  return r.ok;
}

// ---------- 原生窗口几何与显隐控制（CMD_WINDOW） ----------
// 下面各函数最后的 win 是 <Window> 的节点编号，0 = 主窗口。一般不用自己传，在 <Window> 里用 useWindow()
const at = (op: number, win: number) => op | ((win | 0) << 8); // 直接写 @click="minimizeWindow" 时 win 收到的是事件对象，| 0 之后就是主窗口
export interface WindowBounds {
  readonly x: number;
  readonly y: number;
  /** 内容区逻辑宽度（DIP） */
  readonly width: number;
  /** 内容区逻辑高度（DIP） */
  readonly height: number;
  readonly visible: boolean;
  readonly maximized: boolean;
}

export interface WindowBoundsPatch {
  x?: number;
  y?: number;
  width?: number;
  height?: number;
}

export type WindowTitlebarStyle = 'default' | 'hiddenInset' | 'frameless';

export interface WindowExtendedBounds extends WindowBounds {
  readonly fullscreen: boolean;
  readonly titlebar: WindowTitlebarStyle;
}

function parseWindowBounds(raw: string): WindowBounds | null {
  if (!raw) return null;
  const [x, y, width, height, vis, max] = raw.split(',').map(Number);
  if (![x, y, width, height].every(Number.isFinite)) return null;
  return { x: x!, y: y!, width: width!, height: height!, visible: vis !== 0, maximized: max === 1 };
}

function parseWindowExtendedBounds(raw: string): WindowExtendedBounds | null {
  const base = parseWindowBounds(raw);
  if (!base) return null;
  const parts = raw.split(',').map(Number);
  const full = parts[6] === 1;
  const tbNum = parts[7] ?? 0;
  const titlebar: WindowTitlebarStyle = tbNum === 1 ? 'hiddenInset' : tbNum === 2 ? 'frameless' : 'default';
  return { ...base, fullscreen: full, titlebar };
}

/** 查询当前主窗口屏幕坐标、内容区逻辑尺寸（DIP）、可见态与最大化状态 */
export async function getWindowBounds(win = 0): Promise<WindowBounds | null> {
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.GET, win), 0, '');
  return r.ok ? parseWindowBounds(r.text) : null;
}

/** 查询包含全屏状态与标题栏形态的主窗口完整状态 */
export async function getWindowState(win = 0): Promise<WindowExtendedBounds | null> {
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.GET, win), 1, '');
  return r.ok ? parseWindowExtendedBounds(r.text) : null;
}

/** 设置主窗口屏幕位置与内容区逻辑尺寸（x/y 缺省保持原位置；各桌面端自动执行离屏显示器边界钳制） */
export async function setWindowBounds(patch: WindowBoundsPatch, win = 0): Promise<WindowBounds | null> {
  const fmt = (v: number | undefined) => (typeof v === 'number' && Number.isFinite(v) ? String(Math.round(v)) : 'nan');
  const payload = `${fmt(patch.x)},${fmt(patch.y)},${fmt(patch.width)},${fmt(patch.height)}`;
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.SET_BOUNDS, win), 0, payload);
  return r.ok ? parseWindowBounds(r.text) : null;
}

/** 显示并激活主窗口（从后台托盘隐藏或最小化态拉回前台） */
export async function showWindow(win = 0): Promise<boolean> {
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.SHOW, win), 0, '');
  return r.ok;
}

/** 隐藏主窗口至后台/托盘（不退出宿主进程） */
export async function hideWindow(win = 0): Promise<boolean> {
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.HIDE, win), 0, '');
  return r.ok;
}

/** 切换主窗口前台显示/后台隐藏状态（常用于全局热键一键唤起或收起工作台），返回切换后的可见态 */
export async function toggleWindow(): Promise<boolean> {
  const b = await getWindowBounds();
  if (b?.visible) {
    await hideWindow();
    return false;
  }
  await showWindow();
  return true;
}

export async function minimizeWindow(win = 0): Promise<boolean> {
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.MINIMIZE, win), 0, '');
  return r.ok;
}

export async function maximizeWindow(win = 0): Promise<boolean> {
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.MAXIMIZE, win), 0, '');
  return r.ok;
}

export async function restoreWindow(win = 0): Promise<boolean> {
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.RESTORE, win), 0, '');
  return r.ok;
}

export type WindowBackdrop = 'none' | 'mica' | 'acrylic' | 'tabbed';
const BACKDROPS: Record<WindowBackdrop, number> = { none: 0, mica: 1, acrylic: 2, tabbed: 3 };
/** 窗口背后的系统毛玻璃材质（macOS、Windows 11 22H2 起）。页面底色要带透明度才透得出来，比如 bg-#ffffffb0。
 *  返回 false = 这个系统没有，界面照常显示，底色别只靠它撑着 */
export async function setWindowBackdrop(backdrop: WindowBackdrop, win = 0): Promise<boolean> {
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.SET_BACKDROP, win), BACKDROPS[backdrop] ?? 0, '');
  return r.ok;
}

/** 将主窗口在当前所在显示器工作区内居中，并返回最新几何信息 */
export async function centerWindow(win = 0): Promise<WindowBounds | null> {
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.CENTER, win), 0, '');
  return r.ok ? parseWindowBounds(r.text) : null;
}

/** 设置主窗口置顶（Always-on-Top / Floating）状态 */
export async function setWindowAlwaysOnTop(alwaysOnTop: boolean, win = 0): Promise<boolean> {
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.ALWAYS_ON_TOP, win), alwaysOnTop ? 1 : 0, '');
  return r.ok;
}

/** 设置主窗口最小内容区逻辑尺寸（DIP） */
export async function setWindowMinSize(minWidth: number, minHeight: number, win = 0): Promise<boolean> {
  if (!Number.isFinite(minWidth) || !Number.isFinite(minHeight)) return false;
  const payload = `${Math.max(100, Math.round(minWidth))},${Math.max(80, Math.round(minHeight))}`;
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.MIN_SIZE, win), 0, payload);
  return r.ok;
}

const TITLEBAR_MAP: Record<WindowTitlebarStyle, number> = {
  default: WIN_TITLEBAR.DEFAULT,
  hiddenInset: WIN_TITLEBAR.HIDDEN_INSET,
  frameless: WIN_TITLEBAR.FRAMELESS,
};

export interface WindowTitlebarOptions {
  /** 目标窗口槽位（默认 0 为主窗口） */
  win?: number;
  /** macOS hiddenInset 沉浸式顶栏高度（pt，原生红绿灯将在此高度内精确垂直居中，默认 40） */
  height?: number;
  /** macOS hiddenInset 最左侧关闭红灯距窗口左边缘间距（pt，默认 14） */
  trafficLightX?: number;
}

/** 切换窗口原生标题栏形态（macOS hiddenInset 原生红绿灯垂直居中沉浸式顶栏 / Windows & Linux 无边框自定义顶栏） */
export async function setWindowTitlebar(
  style: WindowTitlebarStyle,
  winOrOptions: number | WindowTitlebarOptions = 0,
): Promise<boolean> {
  const code = TITLEBAR_MAP[style] ?? WIN_TITLEBAR.DEFAULT;
  const win = typeof winOrOptions === 'number' ? winOrOptions : (winOrOptions.win ?? 0);
  const opts = typeof winOrOptions === 'object' && winOrOptions !== null ? winOrOptions : undefined;
  const hasGeom = opts !== undefined && (opts.height !== undefined || opts.trafficLightX !== undefined);
  const payload = hasGeom
    ? `${opts?.height !== undefined ? opts.height : 'nan'},${opts?.trafficLightX !== undefined ? opts.trafficLightX : 'nan'}`
    : '';
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.TITLEBAR, win), code, payload);
  return r.ok;
}

/** 进入、退出或切换主窗口系统原生全屏模式（不传参数时自动切换） */
export async function setWindowFullscreen(fullscreen?: boolean, win = 0): Promise<boolean> {
  const mode = fullscreen === undefined ? 2 : fullscreen ? 1 : 0;
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.FULLSCREEN, win), mode, '');
  return r.ok;
}

/** 切换主窗口系统原生全屏模式并返回切换后的最新全屏布尔状态 */
export async function toggleWindowFullscreen(): Promise<boolean> {
  await setWindowFullscreen(undefined);
  const st = await getWindowState();
  return Boolean(st?.fullscreen);
}

/** 在自定义沉浸式顶栏（如 <WindowDragRegion>）按下鼠标时触发操作系统原生窗口拖拽移动 */
export async function startWindowDrag(win = 0): Promise<boolean> {
  const r = await sendCmd(CMD.WINDOW, at(WIN_OP.START_DRAG, win), 0, '');
  return r.ok;
}

/** 忽略 closeToTray 关闭拦截，立即干净退出宿主进程 */
export async function quitApp(): Promise<boolean> {
  const r = await sendCmd(CMD.WINDOW, WIN_OP.QUIT, 0, '');
  return r.ok;
}

export const windowControl = {
  getBounds: getWindowBounds,
  getState: getWindowState,
  setBounds: setWindowBounds,
  center: centerWindow,
  setAlwaysOnTop: setWindowAlwaysOnTop,
  setMinSize: setWindowMinSize,
  setTitlebar: setWindowTitlebar,
  setFullscreen: setWindowFullscreen,
  toggleFullscreen: toggleWindowFullscreen,
  startDrag: startWindowDrag,
  show: showWindow,
  hide: hideWindow,
  toggle: toggleWindow,
  minimize: minimizeWindow,
  maximize: maximizeWindow,
  restore: restoreWindow,
  setBackdrop: setWindowBackdrop,
  quit: quitApp,
} as const;

export interface OpenFileOptions {
  title?: string;
  defaultName?: string;
  /** 允许的扩展名（不带点，如 ['json', 'har']） */
  extensions?: readonly string[];
  directory?: boolean;
}
export interface SaveFileOptions {
  title?: string;
  defaultName?: string;
  /** 允许的扩展名（不带点，如 ['json']） */
  extensions?: readonly string[];
}
const encodeDialog = (o?: { title?: string; defaultName?: string; extensions?: readonly string[] }) =>
  [o?.title ?? '', o?.defaultName ?? '', (o?.extensions ?? []).map(e => e.replace(/^\./, '')).join(',')].map(s => s.replace(/[\r\n]/g, ' ')).join('\n');

/** 拉起系统原生打开单文件/目录选择框（macOS NSOpenPanel / Windows IFileOpenDialog / Linux Portal），取消返回 null */
export async function openFileDialog(options?: OpenFileOptions): Promise<string | null> {
  const flags = options?.directory ? 2 : 0;
  const r = await sendCmd(CMD.OPEN_FILE, flags, 0, encodeDialog(options));
  return r.ok && r.text ? r.text : null;
}

/** 拉起系统原生多文件选择框（macOS / Windows / Linux 三端统一返回选中的文件路径数组；取消返回空数组） */
export async function openFilesDialog(options?: Omit<OpenFileOptions, 'directory'>): Promise<string[]> {
  const r = await sendCmd(CMD.OPEN_FILE, 1, 0, encodeDialog(options));
  return r.ok && r.text ? r.text.split('\n').filter(Boolean) : [];
}

/** 拉起系统原生保存文件选择框（macOS NSSavePanel / Windows IFileSaveDialog / Linux Portal），取消返回 null */
export async function saveFileDialog(options?: SaveFileOptions): Promise<string | null> {
  const r = await sendCmd(CMD.SAVE_FILE, 0, 0, encodeDialog(options));
  return r.ok && r.text ? r.text : null;
}

export interface FileStat {
  readonly isFile: boolean;
  readonly isDirectory: boolean;
  readonly size: number;
  readonly mtimeMs: number;
}

export interface DirEntry extends FileStat {
  readonly name: string;
  readonly path: string;
}

let atomicSeq = 0;
function joinChildPath(dir: string, name: string): string {
  const sep = dir.includes('\\') && !dir.includes('/') ? '\\' : '/';
  const cleanDir = dir.length > 1 ? dir.replace(/[\\/]+$/, '') : dir;
  return `${cleanDir}${sep}${name}`;
}
function parentDirOf(p: string): string {
  const idx = Math.max(p.lastIndexOf('/'), p.lastIndexOf('\\'));
  return idx > 0 ? p.slice(0, idx) : '';
}

/** 跨平台本地文件系统（QuickJS 单文件与 Node 开发态 100% 同构） */
export const fs = {
  readText: (path: string): string | null => kuaw.readFile(path),
  writeText: (path: string, content: string): boolean => kuaw.writeFile(path, content),
  readBytes: (path: string): Uint8Array | null => {
    const ab = kuaw.readBytes(path);
    return ab ? new Uint8Array(ab) : null;
  },
  writeBytes: (path: string, data: Uint8Array | ArrayBuffer, options?: { append?: boolean }): boolean => {
    if (data instanceof ArrayBuffer) return kuaw.writeBytes(path, data, 0, data.byteLength, Boolean(options?.append));
    return kuaw.writeBytes(path, data.buffer as ArrayBuffer, data.byteOffset, data.byteLength, Boolean(options?.append));
  },
  exists: (path: string): boolean => kuaw.existsFile(path),
  mkdir: (path: string): boolean => kuaw.mkdirp(path),
  remove: (path: string): boolean => kuaw.removeFile(path),
  dataDir: (appName = 'kuaw'): string => kuaw.dataDir(appName),
  stat(path: string): FileStat | null {
    const raw = kuaw.statFile(path);
    if (!raw) return null;
    const [kind, sz, mt] = raw.split('\t');
    const isDirectory = kind === 'd';
    return {
      isFile: !isDirectory,
      isDirectory,
      size: Number(sz) || 0,
      mtimeMs: Number(mt) || 0,
    };
  },
  listDir(path: string): DirEntry[] | null {
    const raw = kuaw.listDir(path);
    if (raw === null) return null;
    if (!raw) return [];
    const entries: DirEntry[] = [];
    for (const line of raw.split('\n')) {
      if (!line) continue;
      const [name, kind, sz, mt] = line.split('\t');
      if (!name) continue;
      const isDirectory = kind === 'd';
      entries.push({
        name,
        path: joinChildPath(path, name),
        isFile: !isDirectory,
        isDirectory,
        size: Number(sz) || 0,
        mtimeMs: Number(mt) || 0,
      });
    }
    entries.sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0));
    return entries;
  },
  rename: (from: string, to: string): boolean => kuaw.renameFile(from, to),
  copyFile: (from: string, to: string): boolean => kuaw.copyFile(from, to),
  /** 先写临时文件再改名，断电也不会留下半截。ownerOnly 只对文本有效：文件只有本人能读写 */
  writeAtomic(path: string, data: string | Uint8Array | ArrayBuffer, ownerOnly = false): boolean {
    if (!path) return false;
    const dir = parentDirOf(path);
    if (dir && !kuaw.existsFile(dir) && !kuaw.mkdirp(dir)) return false;
    const tag = `${Math.trunc(kuaw.now() % 1e9).toString(36)}.${(++atomicSeq).toString(36)}`;
    const tmp = `${path}.kuaw-tmp.${tag}`;
    const wrote = typeof data === 'string'
      ? kuaw.writeFile(tmp, data, ownerOnly)
      : fs.writeBytes(tmp, data);
    if (!wrote) {
      kuaw.removeFile(tmp);
      return false;
    }
    if (!kuaw.renameFile(tmp, path)) {
      kuaw.removeFile(tmp);
      return false;
    }
    return true;
  },
};

/** 返回当前单文件可执行程序的磁盘绝对路径（kuaw dev 开发态默认返回空串以保护系统 node，可通过 KUAW_UPDATER_EXE 指定测试目标） */
export const getExecutablePath = (): string => (typeof kuaw !== 'undefined' && kuaw.exePath ? kuaw.exePath() : '');

/** 返回当前原生宿主的平台架构标识（如 'macos-arm64' | 'macos-x64' | 'windows-x64' | 'linux-x64' | 'linux-arm64'） */
export const getPlatformTarget = (): string => (typeof kuaw !== 'undefined' && kuaw.platformInfo ? kuaw.platformInfo() : '');

/** 编程式将系统原生输入焦点切入指定 <Input> 节点（nodeId = 0 时收起当前输入框焦点） */
export async function focusNode(nodeId: number): Promise<boolean> {
  const r = await sendCmd(CMD.FOCUS, Math.max(0, nodeId | 0) >>> 0, 0, '');
  return r.ok;
}

/** 编程式收起当前获焦的系统原生输入框（软键盘/光标失焦并提交未决输入） */
export const blurField = (): Promise<boolean> => focusNode(0);

/** 动态更新系统原生窗口标题（macOS NSWindow / Windows HWND / Linux GtkWindow / iOS UIViewController / Android Activity） */
export async function setWindowTitle(title: string, win = 0): Promise<boolean> {
  const clean = String(title ?? '').replace(/[\r\n]+/g, ' ').trim();
  const r = await sendCmd(CMD.TITLE, win | 0, 0, clean);
  return r.ok;
}

export interface NodeRect {
  readonly x: number;
  readonly y: number;
  readonly width: number;
  readonly height: number;
}

/** 查询已挂载节点在当前窗口视口中的滚动后实际包围盒（DIP）；隐藏或离树节点返回 null */
export async function measureNode(nodeId: number): Promise<NodeRect | null> {
  const id = Math.max(0, nodeId | 0) >>> 0;
  if (!id) return null;
  const r = await sendCmd(CMD.RECT, id, 0, '');
  if (!r.ok || !r.text) return null;
  const [x, y, width, height] = r.text.split(',').map(Number);
  if (![x, y, width, height].every(Number.isFinite)) return null;
  return { x: x!, y: y!, width: width!, height: height! };
}

/** 设定或解除微内核模态焦点陷阱与读屏隔离根节点（nodeId = 0 时解除模态锁定，这时 win 说明是哪个 <Window>，0 = 主窗口） */
export async function setModalRoot(nodeId: number, win = 0): Promise<boolean> {
  const id = Math.max(0, nodeId | 0) >>> 0;
  const r = await sendCmd(CMD.MODAL, id, win | 0, '');
  return r.ok;
}

export interface HttpRequestOptions {
  url: string;
  method?: string;
  headers?: Record<string, string>;
  body?: string;
  /** 超时毫秒数（默认整包 30000，流式同样支持；传 0 使用底层默认） */
  timeoutMs?: number;
  signal?: AbortSignal;
}

export interface HttpResponse {
  readonly status: number;
  readonly ok: boolean;
  readonly headers: Record<string, string>;
  readonly text: string;
}

export interface HttpStreamCallbacks {
  onHeaders?: (info: { status: number; ok: boolean; headers: Record<string, string> }) => void;
  onChunk?: (chunk: Uint8Array) => void;
  onEnd?: () => void;
  onError?: (err: unknown) => void;
}

export interface HttpStreamController {
  readonly reqId: number;
  abort(reason?: unknown): void;
}

/** 一行请求头。标准不许带中文，Node 和浏览器都当场报错；这里不拦的话，开发时报错、打包后 macOS 和 Linux 能发、Windows 又不行 */
export function headerLine(k: string, v: unknown): string {
  const name = String(k).replace(/[\r\n:]/g, '').trim(), line = `${name}: ${String(v).replace(/[\r\n]/g, ' ')}`;
  if (/[^\x00-\xff]/.test(line)) throw TypeError(`请求头 ${name} 里不能有中文这类字符，先用 encodeURIComponent 转一下`);
  return name ? line : '';
}

function buildHttpEnvelope(options: HttpRequestOptions): { method: string; url: string; timeout: number; envelope: string } {
  const method = (options.method ?? 'GET').trim().toUpperCase() || 'GET';
  const url = String(options.url ?? '').trim();
  if (!url) throw TypeError('httpRequest: url 不能为空');
  const hdrLines: string[] = [];
  if (options.headers) {
    for (const [k, v] of Object.entries(options.headers)) {
      const line = v != null && headerLine(k, v);
      if (line) hdrLines.push(line);
    }
  }
  const envelope = `${method} ${url}\n${hdrLines.join('\n')}${hdrLines.length ? '\n' : ''}\n${options.body ?? ''}`;
  const timeout = Math.max(0, Math.round(options.timeoutMs ?? 30000));
  return { method, url, timeout, envelope };
}

/** 立即中止底层正在传输的原生 HTTP/HTTPS 连接（触发套接字 shutdown / WinHttpCloseHandle / libcurl 中断） */
export async function httpAbort(reqId: number): Promise<boolean> {
  const id = Math.max(0, reqId | 0) >>> 0;
  if (!id) return false;
  const r = await sendCmd(CMD.HTTP_ABORT, id, 0, '');
  return r.ok;
}

/** 跨平台底层实时分块流式 HTTP/HTTPS 请求（响应头一到达立即回调 onHeaders，分块零缓冲直推 onChunk，abort 即时掐断连接） */
export function httpStream(options: HttpRequestOptions & HttpStreamCallbacks): HttpStreamController {
  const { method, url, timeout, envelope } = buildHttpEnvelope(options);
  ensureFallbackEventHook();
  const sig = options.signal as any;
  if (sig?.aborted) {
    const err = makeAbortError(sig.reason);
    Promise.resolve().then(() => options.onError?.(err));
    return { reqId: 0, abort() {} };
  }

  const reqId = allocReqId();
  let finished = false;
  const onSignalAbort = () => abort(sig?.reason);
  const cleanup = () => {
    finished = true;
    sig?.removeEventListener?.('abort', onSignalAbort);
  };
  const abort = (reason?: unknown) => {
    if (finished) return;
    streams.delete(reqId);
    cleanup();
    void httpAbort(reqId);
    options.onError?.(makeAbortError(reason));
  };

  sig?.addEventListener?.('abort', onSignalAbort);
  streams.set(reqId, {
    method,
    url,
    onHeaders: info => { if (!finished) options.onHeaders?.(info); },
    onChunk: chunk => { if (!finished) options.onChunk?.(chunk); },
    onEnd: () => options.onEnd?.(),
    onError: err => options.onError?.(err),
    cleanup,
  });
  batch.words(OP.CMD, [reqId, CMD.HTTP_STREAM, timeout, 0, envelope]);
  batch.commit();
  return { reqId, abort };
}

/** 底层跨平台异步整包 HTTP/HTTPS 请求（支持 AbortSignal 即时断开底层连接） */
export async function httpRequest(options: HttpRequestOptions): Promise<HttpResponse> {
  const { method, url, timeout, envelope } = buildHttpEnvelope(options);
  const sig = options.signal as any;
  if (sig?.aborted) throw makeAbortError(sig.reason);

  ensureFallbackEventHook();
  const reqId = allocReqId();
  const r = await new Promise<{ ok: boolean; code: number; text: string }>((resolve, reject) => {
    const onAbort = () => {
      if (!pending.delete(reqId)) return;
      void httpAbort(reqId);
      reject(makeAbortError(sig?.reason));
    };
    sig?.addEventListener?.('abort', onAbort);
    pending.set(reqId, res => {
      sig?.removeEventListener?.('abort', onAbort);
      resolve(res);
    });
    batch.words(OP.CMD, [reqId, CMD.HTTP, timeout, 0, envelope]);
    batch.commit();
  });

  if (r.code === 0) {
    if (r.text === 'ABORTED') throw makeAbortError(sig?.reason);
    throw TypeError(r.text || `网络请求失败: ${method} ${url}`);
  }
  const sep = r.text.indexOf('\n\n');
  const rawHdr = sep >= 0 ? r.text.slice(0, sep) : (r.text.startsWith('\n') ? '' : r.text);
  const bodyText = sep >= 0 ? r.text.slice(sep + 2) : (r.text.startsWith('\n') ? r.text.slice(1) : '');
  return { status: r.code, ok: r.code >= 200 && r.code < 300, headers: parseRawHeaders(rawHdr), text: bodyText };
}
