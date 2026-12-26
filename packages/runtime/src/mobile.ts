// 移动端系统原生能力与生命周期：
// - 应用前后台与系统内存告警状态流（EV.LIFECYCLE：iOS UIApplication/SceneDelegate、Android Activity、kuaw-headless 同构）；
// - 系统原生分享面板（CMD.SHARE：iOS UIActivityViewController 含 iPad Popover 锚点、Android Intent.createChooser）。
// 模块保持零顶层副作用：未引用应用的打包产物通过 esbuild 100% 摇树剥离（+0 B）。
import { bindLifecycleDispatcher, sendRawCmd } from './desktop.ts';
import { CMD, f, LIFE_STATE } from './protocol.ts';

export type AppLifecycleState = 'active' | 'inactive' | 'background' | 'memory-warning';

export interface AppLifecycleEvent {
  /** 本次到达的生命周期状态 */
  readonly state: AppLifecycleState;
  /** 变更前的稳态前后台阶段（'active' | 'inactive' | 'background'） */
  readonly previous: Exclude<AppLifecycleState, 'memory-warning'>;
  /** 是否为操作系统低内存回收告警 */
  readonly isMemoryWarning: boolean;
}

export interface ShareOptions {
  /** 分享标题或邮件主题（iOS subject / Android EXTRA_SUBJECT） */
  title?: string;
  /** 分享纯文本正文（完整保留多行换行与 Emoji） */
  text?: string;
  /** 分享链接 URL */
  url?: string;
  /** 附加分享的本地文件路径或 Android content: URI 列表 */
  files?: readonly string[];
  /** iPad 分享气泡锚点坐标（逻辑 DIP；省略时默认居中锚定根视图） */
  anchor?: { x: number; y: number };
}

export interface ShareResult {
  /** 用户是否完成分享（取消、空载荷或当前平台不支持时为 false） */
  readonly shared: boolean;
  /** 系统回传的目标分享活动标识（如 com.apple.UIKit.activity.AirDrop / android.intent.action.SEND） */
  readonly activity: string;
}

let steadyState: Exclude<AppLifecycleState, 'memory-warning'> = 'active';
let lifecycleBound = false;
let listeners: Set<(ev: AppLifecycleEvent) => void> | null = null;

function decodeState(seq: number, raw: string): AppLifecycleState | null {
  if (seq === LIFE_STATE.ACTIVE || raw === 'active') return 'active';
  if (seq === LIFE_STATE.INACTIVE || raw === 'inactive') return 'inactive';
  if (seq === LIFE_STATE.BACKGROUND || raw === 'background') return 'background';
  if (seq === LIFE_STATE.MEMORY_WARNING || raw === 'memory-warning') return 'memory-warning';
  return null;
}

function ensureLifecycleBound(): void {
  if (lifecycleBound) return;
  lifecycleBound = true;
  bindLifecycleDispatcher((seq, raw) => {
    const next = decodeState(seq, raw);
    if (!next) return;
    const prev = steadyState;
    const isMemoryWarning = next === 'memory-warning';
    if (!isMemoryWarning) steadyState = next;
    if (!listeners || listeners.size === 0) return;
    const ev: AppLifecycleEvent = { state: next, previous: prev, isMemoryWarning };
    for (const fn of [...listeners]) fn(ev);
  });
}

/** 读取当前应用稳态前后台阶段（'active' | 'inactive' | 'background'） */
export function getAppLifecycleState(): Exclude<AppLifecycleState, 'memory-warning'> {
  ensureLifecycleBound();
  return steadyState;
}

/** 订阅应用前后台切换与系统内存告警事件，返回取消订阅函数 */
export function onAppLifecycle(listener: (event: AppLifecycleEvent) => void): () => void {
  ensureLifecycleBound();
  if (!listeners) listeners = new Set();
  listeners.add(listener);
  return () => {
    listeners?.delete(listener);
  };
}

const cleanLine = (s: string | undefined): string => (s ? String(s).replace(/[\r\n]+/g, ' ').trim() : '');

/**
 * 调起系统原生分享面板（iOS UIActivityViewController / Android Intent.createChooser）。
 * 前三行固定编码单行元数据（title / url / tab 分隔 files），第 4 行起原样透传多行 UTF-8 正文。
 */
export async function share(options: ShareOptions): Promise<ShareResult> {
  const title = cleanLine(options.title);
  const url = cleanLine(options.url);
  const files = (options.files ?? [])
    .map(x => String(x).replace(/[\r\n\t]+/g, '').trim())
    .filter(Boolean)
    .join('\t');
  const text = options.text !== undefined ? String(options.text) : '';
  if (!title && !url && !files && !text) {
    return { shared: false, activity: '' };
  }
  const ax = options.anchor && Number.isFinite(options.anchor.x) ? f(options.anchor.x) : 0xffffffff;
  const ay = options.anchor && Number.isFinite(options.anchor.y) ? f(options.anchor.y) : 0xffffffff;
  const wire = `${title}\n${url}\n${files}\n${text}`;
  const r = await sendRawCmd(CMD.SHARE, ax, ay, wire);
  return { shared: r.ok, activity: r.text };
}
