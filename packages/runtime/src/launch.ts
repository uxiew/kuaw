// 启动：应用是怎么被打开的、被再次打开、点了自定义链接，以及开机自启。单实例和自定义链接在 package.json 的 kuaw 里开（singleInstance、protocols），
// 判断和转交都在 native/core/launch.c，第二个进程不会走到 JS。
import { bindLaunchDispatcher, sendRawCmd } from './desktop.ts';
import { APP_OP, AUTO, AUTO_IS, CMD, LAUNCH } from './protocol.ts';

export interface Launch {
  /** 命令行参数，不含程序自己。双击打开的是空的 */
  readonly args: readonly string[];
  /** args 里的链接，如 kex://open?id=1。**谁都能发，当成不可信的输入**：先解析、核对，再动手 */
  readonly urls: readonly string[];
  /** 从哪个目录启动的，用来把相对路径补全。macOS 上点链接、从访达打开时是空串 */
  readonly cwd: string;
  /** true = 这次启动本身；false = 已经开着，又被打开了一次 */
  readonly first: boolean;
  /** 开机时系统带起来的，可以先不显示窗口 */
  readonly atLogin: boolean;
}

const listeners = new Set<(l: Launch) => void>(), early: Launch[] = [];
bindLaunchDispatcher((flags, text) => {
  const [cwd = '', ...args] = text.split('\x1f');
  const l: Launch = { args, urls: args.filter(a => /^[a-z][a-z0-9+.-]+:/i.test(a)), cwd, first: (flags & LAUNCH.FIRST) !== 0, atLogin: (flags & LAUNCH.LOGIN) !== 0 }; // 至少两个字母，不然 C:\ 也算链接
  if (!listeners.size) early.push(l); // 还没人听，先留着
  else for (const fn of [...listeners]) fn(l);
});

/** 应用每被打开一次就调一次，包括这一次。返回取消函数 */
export function onLaunch(fn: (l: Launch) => void): () => void {
  listeners.add(fn);
  const missed = early.splice(0);
  if (missed.length) queueMicrotask(() => { for (const l of missed) if (listeners.has(fn)) fn(l); });
  return () => { listeners.delete(fn); };
}

/** on：开着；off：没开；blocked：登记了，但用户在系统设置里关着，要他自己去打开；unsupported：这里做不了，原因见 autoLaunch.why */
export type AutoLaunchState = 'on' | 'off' | 'blocked' | 'unsupported';
const STATE: Record<number, AutoLaunchState> = { [AUTO_IS.OFF]: 'off', [AUTO_IS.ON]: 'on', [AUTO_IS.BLOCKED]: 'blocked' };
async function auto(op: number): Promise<AutoLaunchState> {
  const r = await sendRawCmd(CMD.APP, APP_OP.AUTO, op, '');
  autoLaunch.why = STATE[r.code] ? '' : r.text || '这个平台不支持';
  return STATE[r.code] ?? 'unsupported';
}
/** 开机自启。macOS 上只有打成 .app 才行（kuaw release） */
export const autoLaunch = {
  why: '',
  get: () => auto(AUTO.GET),
  /** 改完返回实际的状态，不一定如愿：用户可能在系统设置里关着 */
  set: (on: boolean) => auto(on ? AUTO.ON : AUTO.OFF),
};
