// 装上这个包并用 KUAW_SERVO_LIB 指定 libservo 之后，写 <WebView backend="servo"> 就会用 Servo 渲染。不写 backend 的 <WebView> 不受影响。
import { callExtension, hasExtension } from '@kuaw/runtime';

export interface ServoStatus {
  readonly available: boolean;
  readonly started: boolean;
  /** libservo 导出了执行 JS 的接口。为 false 时 evaluateJavaScript、window.kuaw 消息、标题都用不了，只能显示网页。Servo 0.9.0 就是 false */
  readonly evaluateJavaScript: boolean;
  /** 能不能把键盘鼠标转给网页。Servo 0.9.0 是 false */
  readonly input: boolean;
  /** 网页发来的消息能不能立刻收到。false 时每 250 毫秒取一次 */
  readonly instantMessages: boolean;
  readonly library: string;
  /** 用不了的原因 */
  readonly reason: string;
}

export async function servoStatus(): Promise<ServoStatus> {
  if (!hasExtension('webview_servo')) {
    return { available: false, started: false, evaluateJavaScript: false, input: false, instantMessages: false, library: '', reason: '宿主没有加载 webview_servo 插件' };
  }
  return JSON.parse((await callExtension('webview_servo', 'info')).text) as ServoStatus;
}
