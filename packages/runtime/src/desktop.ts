// 跨平台桌面系统服务：剪贴板、原生弹出菜单（NSMenu / TrackPopupMenuEx）、原生文件选择框（NSOpenPanel / IFileDialog）与本地 UTF-8 文件读写。
// 所有 UI 相关调用经 OP.CMD 走主线程，在 QuickJS 单文件发布态与 kuaw dev（Node --inspect 子进程）下 100% 行为一致。
import { batch, CMD, f, MENU_FLAG, OP } from './protocol.ts';

let nextReq = 1;
const pending = new Map<number, (res: { ok: boolean; text: string }) => void>();

export function resolveCmdReply(reqId: number, ok: number, text: string) {
  const fn = pending.get(reqId);
  if (!fn) return;
  pending.delete(reqId);
  fn({ ok: ok !== 0, text });
}

function sendCmd(cmd: number, a: number, b: number, payload: string): Promise<{ ok: boolean; text: string }> {
  const id = nextReq++;
  if (nextReq > 0x3fffffff) nextReq = 1;
  return new Promise(resolve => {
    pending.set(id, resolve);
    batch.words(OP.CMD, [id, cmd, a, b, payload]);
    batch.commit();
  });
}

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

export type MenuItem =
  | { separator: true; id?: never; label?: never; disabled?: never; checked?: never; shortcut?: never }
  | { id: string; label: string; disabled?: boolean; checked?: boolean; shortcut?: string; separator?: false };

/** 在指定布局坐标（缺省为当前鼠标指针处）弹出系统原生菜单，返回点中项的 id；取消返回 null */
export async function showMenu(items: readonly MenuItem[], pos?: { x: number; y: number }): Promise<string | null> {
  const lines = items.map(it => {
    if (it.separator) return `-\t${MENU_FLAG.SEP}\t-`;
    const fl = (it.disabled ? MENU_FLAG.DISABLED : 0) | (it.checked ? MENU_FLAG.CHECKED : 0);
    const clean = (s: string) => s.replace(/[\r\n\t]/g, ' ');
    return `${clean(it.id)}\t${fl}\t${clean(it.label)}${it.shortcut ? `\t${clean(it.shortcut)}` : ''}`;
  });
  const ax = pos && pos.x >= 0 ? f(pos.x) : 0xffffffff;
  const ay = pos && pos.y >= 0 ? f(pos.y) : 0xffffffff;
  const r = await sendCmd(CMD.MENU, ax, ay, lines.join('\n'));
  return r.ok && r.text ? r.text : null;
}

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

/** 拉起系统原生打开文件/目录选择框（macOS NSOpenPanel / Windows IFileOpenDialog），取消返回 null */
export async function openFileDialog(options?: OpenFileOptions): Promise<string | null> {
  const flags = options?.directory ? 2 : 0;
  const r = await sendCmd(CMD.OPEN_FILE, flags, 0, encodeDialog(options));
  return r.ok && r.text ? r.text : null;
}

/** 拉起系统原生保存文件选择框（macOS NSSavePanel / Windows IFileSaveDialog），取消返回 null */
export async function saveFileDialog(options?: SaveFileOptions): Promise<string | null> {
  const r = await sendCmd(CMD.SAVE_FILE, 0, 0, encodeDialog(options));
  return r.ok && r.text ? r.text : null;
}

/** 跨平台 UTF-8 文本文件读写（QuickJS 与 Node 双端直通） */
export const fs = {
  readText: (path: string): string | null => kuaw.readFile(path),
  writeText: (path: string, content: string): boolean => kuaw.writeFile(path, content),
};
