// 装上这个包（并取好 CEF 运行时）之后，<WebView> 会自动改用 Chromium，业务代码不用改，也不用 import 这个文件。
// 这里只有一个查询函数：想知道为什么没生效时用。
import { callExtension, hasExtension } from '@kuaw/runtime';

export interface CefStatus {
  /** 找到了 libcef 和子进程程序。为 false 时看 reason，<WebView> 会用系统内核 */
  readonly available: boolean;
  /** Chromium 已经启动（第一个 <WebView> 创建时才启动） */
  readonly started: boolean;
  /** offscreen：画面贴在自绘界面里；windowed：原生子视图（KUAW_CEF_WINDOWED=1） */
  readonly mode: 'offscreen' | 'windowed';
  /** 网页进程有没有关在系统沙盒里。启动之后才准 */
  readonly sandbox: boolean;
  readonly apiVersion: number;
  readonly dir: string;
  readonly helper: string;
  /** 用不了的原因 */
  readonly reason: string;
}

export async function cefStatus(): Promise<CefStatus> {
  if (!hasExtension('webview_cef')) {
    return { available: false, started: false, mode: 'offscreen', sandbox: false, apiVersion: 0, dir: '', helper: '', reason: '宿主没有加载 webview_cef 插件' };
  }
  return JSON.parse((await callExtension('webview_cef', 'info')).text) as CefStatus;
}
