// 跨平台安全外链/本地文件操作与系统原生警告框、确认框及系统通知（CMD_SHELL / CMD_ALERT）。
// 双重纵深防御：JS 层与 C 微内核层均强制执行 https:// | http:// | mailto: 协议白名单，杜绝 javascript: / file: / 命令注入。
import { sendRawCmd } from './desktop.ts';
import { ALERT_KIND, ALERT_OP, CMD, SHELL_OP } from './protocol.ts';

export type AlertLevel = 'info' | 'warning' | 'error';

export interface AlertDialogOptions {
  title?: string;
  message: string;
  okLabel?: string;
  level?: AlertLevel;
}

export interface ConfirmDialogOptions {
  title?: string;
  message: string;
  okLabel?: string;
  cancelLabel?: string;
  level?: AlertLevel;
}

export interface NotifyOptions {
  title: string;
  body?: string;
  subtitle?: string;
  level?: AlertLevel;
}

function levelCode(level?: AlertLevel): number {
  return level === 'error' ? ALERT_KIND.ERROR : level === 'warning' ? ALERT_KIND.WARN : ALERT_KIND.INFO;
}

function oneLine(s: string | undefined): string {
  return (s ?? '').replace(/[\r\n]+/g, ' ').trim();
}

/** 校验外链是否属于安全放行协议（仅允许 https://、http://、mailto:，且不含控制字符或引号） */
export function isSafeExternalUrl(url: string): boolean {
  if (typeof url !== 'string' || url.length < 7 || url.length > 4096) return false;
  for (let i = 0; i < url.length; i++) {
    const c = url.charCodeAt(i);
    if (c <= 0x20 || c === 0x7f || c === 0x22 || c === 0x27 || c === 0x60) return false;
  }
  const low = url.slice(0, 8).toLowerCase();
  return (url.length > 8 && low === 'https://') ||
         (url.length > 7 && low.startsWith('http://')) ||
         (url.length > 7 && low.startsWith('mailto:'));
}

function isCleanLocalPath(path: string): boolean {
  if (typeof path !== 'string' || !path || path.length >= 4096) return false;
  for (let i = 0; i < path.length; i++) {
    if (path.charCodeAt(i) < 0x20) return false;
  }
  return true;
}

export const shell = {
  isSafeExternalUrl,
  /** 使用系统默认浏览器或邮件客户端打开安全外链（仅放行 https://、http://、mailto:） */
  async openExternal(url: string): Promise<boolean> {
    const trimmed = String(url ?? '').trim();
    if (!isSafeExternalUrl(trimmed)) return false;
    const r = await sendRawCmd(CMD.SHELL, SHELL_OP.OPEN_URL, 0, trimmed);
    return r.ok;
  },
  /** 使用系统默认关联应用打开本地文件或目录（不存在或移动端返回 false） */
  async openPath(path: string): Promise<boolean> {
    const trimmed = String(path ?? '').trim();
    if (!isCleanLocalPath(trimmed)) return false;
    const r = await sendRawCmd(CMD.SHELL, SHELL_OP.OPEN_PATH, 0, trimmed);
    return r.ok;
  },
  /** 在系统文件管理器（Finder / Explorer / Linux 文件管理器）中高亮定位指定本地文件或目录 */
  async revealItem(path: string): Promise<boolean> {
    const trimmed = String(path ?? '').trim();
    if (!isCleanLocalPath(trimmed)) return false;
    const r = await sendRawCmd(CMD.SHELL, SHELL_OP.REVEAL_PATH, 0, trimmed);
    return r.ok;
  },
} as const;

/** 弹出系统原生单按钮模态提示框（NSAlert / MessageBoxW / UIAlertController / Android AlertDialog） */
export async function alertDialog(options: AlertDialogOptions | string): Promise<boolean> {
  const opt: AlertDialogOptions = typeof options === 'string' ? { message: options } : options;
  const payload = [oneLine(opt.title), oneLine(opt.okLabel) || '确定', '', String(opt.message ?? '')].join('\n');
  const r = await sendRawCmd(CMD.ALERT, ALERT_OP.MODAL, levelCode(opt.level), payload);
  return r.ok;
}

/** 弹出系统原生双按钮模态确认框，用户点击确认返回 true，取消或关闭返回 false */
export async function confirmDialog(options: ConfirmDialogOptions | string): Promise<boolean> {
  const opt: ConfirmDialogOptions = typeof options === 'string' ? { message: options } : options;
  const payload = [
    oneLine(opt.title),
    oneLine(opt.okLabel) || '确定',
    oneLine(opt.cancelLabel) || '取消',
    String(opt.message ?? ''),
  ].join('\n');
  const r = await sendRawCmd(CMD.ALERT, ALERT_OP.MODAL, levelCode(opt.level), payload);
  return r.ok;
}

/** 发送系统级桌面或移动端轻量通知（macOS Notification / Windows 托盘气泡 / Linux notify-send / Android Toast） */
export async function notify(options: NotifyOptions | string): Promise<boolean> {
  const opt: NotifyOptions = typeof options === 'string' ? { title: options } : options;
  const payload = [oneLine(opt.title), '', oneLine(opt.subtitle), String(opt.body ?? '')].join('\n');
  const r = await sendRawCmd(CMD.ALERT, ALERT_OP.NOTIFY, levelCode(opt.level), payload);
  return r.ok;
}
