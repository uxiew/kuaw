// 官方可选原生伪终端与编程智能体协作 SDK（对接 ext-pty，需 kuaw build --ext pty 或 kuaw dev --ext pty）：
// - 跨平台桌面伪终端：macOS / Linux 对接 POSIX PTY，Windows 对接动态 ConPTY；
// - 终端引擎 libghostty-vt：主/备双屏幕、历史回滚、重新折行、中日韩/Emoji 双宽对齐，取 24-bit 真彩行快照；
// - 原生感知 OSC 0/2/7/9/9;4/133/777/7501 编程智能体（Claude Code / Codex / Gemini CLI）状态、命令耗时与监听端口，并驱动本地认证 kex CLI。
import { callExtension, callExtensionSync, onExtensionEvent } from './ext.ts';
import { batch } from './protocol.ts';

export type PtyBackend = 'posix-pty' | 'windows-conpty' | 'unsupported-mobile';
export type AgentState = 'idle' | 'working' | 'blocked' | 'attention' | 'done' | 'error';
export type AgentBlockKind = '' | 'permission' | 'question' | 'auth';

export interface PtyRuntimeInfo {
  readonly backend: PtyBackend;
  readonly serverRunning: boolean;
  readonly serverPort: number;
  readonly maxPanes: number;
  readonly nexHome: string;
}

export interface PtyServerInfo {
  readonly ok: boolean;
  readonly port: number;
  readonly nexHome: string;
  readonly cliBin: string;
}

export interface PtySpawnOptions {
  readonly cols?: number;
  readonly rows?: number;
  readonly scrollback?: number;
  readonly cwd?: string;
  readonly shell?: string;
  readonly cmd?: string;
  /**
   * 开一个正常的 shell，等它出现第一个提示符时，替用户敲进这行命令再回车。和 cmd 的区别：命令退出后还留在 shell 里，
   * 用户在 shell 配置里定义的别名、函数、环境变量也都有效。Windows 上不支持，写了等于没写
   */
  readonly typeAtPrompt?: string;
  readonly sessionId?: string;
  readonly windowId?: string;
  readonly title?: string;
}

/** RLE 着色区间元组：[startUtf16, endUtf16, fgTag, bgTag, styleBits(1=bold,2=dim,4=underline,8=cursor)] */
export type PtySpanTuple = readonly [number, number, string, string, number];

export interface PtySnapshotLine {
  readonly text: string;
  readonly spans: readonly PtySpanTuple[];
}

/** 窗格里正在前台跑的程序。没跑别的程序时，就是 shell 自己 */
export interface PtyForeground {
  readonly pid: number;
  /** 启动参数，第一个是程序名 */
  readonly argv: readonly string[];
  /** 启动它的时候所在的目录 */
  readonly cwd: string;
  /** 它和窗格的 shell 之间夹着别的程序（沙箱、nix develop 之类）：只重跑它自己，就等于脱掉那一层 */
  readonly wrapped: boolean;
  /** 程序自己用 OSC 7577 报的"重启后这样把我带回来"，已经验过签名。没报过是 null */
  readonly report: { readonly argv: readonly string[]; readonly cwd?: string } | null;
}

export interface PtyPaneMeta {
  readonly id: number;
  readonly seq: number;
  readonly cols: number;
  readonly rows: number;
  readonly scrollbackLen: number;
  readonly scrollOffset: number;
  readonly altScreen: boolean;
  readonly appCursor: boolean;
  readonly bracketedPaste: boolean;
  /** 程序要不要鼠标事件：0 不要；1 按下松开；2 加拖动；3 加移动 */
  readonly mouseMode: number;
  readonly cursorRow: number;
  readonly cursorCol: number;
  readonly cursorVisible: boolean;
  readonly alive: boolean;
  readonly exitCode: number;
  readonly pid: number;
  readonly sessionId: string;
  readonly windowId: string;
  readonly title: string;
  readonly cwd: string;
  readonly gitBranch: string;
  readonly shell: string;
  readonly agentName: string;
  readonly agentState: AgentState;
  readonly agentKind: AgentBlockKind;
  readonly agentId: string;
  readonly agentTitle: string;
  readonly agentSummary: string;
  readonly progressState: number;
  readonly progressPct: number;
  readonly unreadAlerts: number;
  readonly lastAlert: string;
  readonly promptRows: readonly number[];
  /** 最近一次经 OSC 133 语义提示符记录的命令执行耗时（毫秒，未记录时为 0） */
  readonly lastCommandMs: number;
  /** 当前窗格子进程树正在监听的本地 TCP 端口号列表（升序去重，最多 8 个） */
  readonly ports: readonly number[];
  readonly nexHome?: string;
  /** 只有 pty.list() 会给。Windows 上、或者读不到时（比如 sudo 起的程序）是 null */
  readonly foreground?: PtyForeground | null;
}

export interface PtySnapshot extends PtyPaneMeta {
  readonly lines: readonly PtySnapshotLine[];
  /** 光标形状（DECSCUSR 编号）：1/2 方块，3/4 下划线，5/6 竖线；奇数闪烁 */
  readonly cursorStyle: number;
}

export interface PtySearchMatch {
  readonly virtualLine: number;
  readonly scrollOffset: number;
  readonly byteCol: number;
  readonly preview: string;
}

export interface PtySearchResult {
  readonly matches: readonly PtySearchMatch[];
  readonly count: number;
}

/** 配色都写 #rrggbb；没给的用默认深色 */
export interface PtyTheme {
  readonly foreground?: string;
  readonly background?: string;
  readonly cursor?: string;
  readonly selection?: string;
  /** 16 个基本色：黑红绿黄蓝紫青白，再来一组亮色 */
  readonly palette?: readonly string[];
}

export type PtyCursorShape = 'auto' | 'block' | 'bar' | 'underline';

export interface PtyAttachOptions {
  readonly fontFamily?: string;
  readonly fontSize?: number;
  readonly lineHeight?: number;
  readonly padding?: number;
  /** 压暗几成，0～1，默认 0 */
  readonly dim?: number;
  readonly theme?: PtyTheme;
  readonly leader?: string;
  readonly appKeys?: readonly string[];
  /** 光标形态：默认 'auto' 跟随程序 DECSCUSR 请求，也可强制为 block / bar / underline */
  readonly cursorShape?: PtyCursorShape;
  /** 聚焦时是否开启 600ms 光标闪烁（持续输入期间自动常亮，默认 false） */
  readonly cursorBlink?: boolean;
  /** 聚焦窗格光标跨格临界阻尼弹簧滑行响应时长（毫秒，0 表示瞬移，推荐 95ms；默认 0） */
  readonly cursorGlide?: number;
  /** 主屏幕历史回滚是否开启触控板亚行像素级平滑滚动（默认 true） */
  readonly smoothScroll?: boolean;
}

export interface PtyEventMap {
  /** 没显示在 <Terminal> 里的窗格有新输出。发一次后，要等你调过 pty.snapshot() 才会再发 */
  dirty: { readonly paneId: number; readonly seq: number };
  /** 标题、目录、智能体状态、前台程序或监听端口变了，用 pty.list() 取新的 */
  meta: { readonly paneId: number; readonly seq: number; readonly agentState?: AgentState };
  alert: { readonly paneId: number; readonly seq: number; readonly message: string };
  /** OSC 133 命令执行完毕事件（附带命令耗时毫秒数与当前窗格标题，可用于后台长耗时命令完成提醒） */
  command_done: { readonly paneId: number; readonly seq: number; readonly durationMs: number; readonly title: string };
  clipboard: { readonly paneId: number; readonly seq: number; readonly text: string };
  bell: { readonly paneId: number; readonly seq: number };
  /** 在 <Terminal> 里按住 ⌘ / Ctrl 点了链接或文件:行:列路径（附带点击时刻的窗格工作目录） */
  link: { readonly paneId: number; readonly seq: number; readonly url: string; readonly cwd?: string };
  exit: { readonly paneId: number; readonly seq: number; readonly exitCode: number };
  cli_spawn: {
    readonly paneId: number;
    readonly parentPaneId: number;
    readonly focus?: boolean;
    readonly split: 'right' | 'left' | 'above' | 'below' | 'down' | 'window' | 'tab' | 'session' | string;
    readonly sessionId: string;
    readonly windowId?: string;
    readonly title?: string;
  };
  cli_action: {
    readonly action: string;
    readonly paneId: number;
    readonly target: string;
    readonly name?: string;
    readonly mode?: string;
    readonly dir?: string;
    readonly delta?: number;
  };
  cli_close: { readonly paneId: number };
}

export const pty = {
  /** 查询当前平台生效的 PTY 后端与本地控制面目录信息（同步方法仅限嵌入式 QuickJS 模式） */
  info(): PtyRuntimeInfo {
    const r = callExtensionSync('pty', 'info');
    return JSON.parse(r.text) as PtyRuntimeInfo;
  },

  /** 确保本地回环认证控制服务与 $KUAW_NEX_HOME/bin/kex CLI 已就绪 */
  async ensureServer(nexHome?: string): Promise<PtyServerInfo> {
    const r = await callExtension('pty', 'ensureServer', JSON.stringify({ nexHome: nexHome ?? '' }));
    return JSON.parse(r.text) as PtyServerInfo;
  },

  /** 启动一个新的伪终端窗格进程并返回初始元数据 */
  async spawn(options: PtySpawnOptions = {}): Promise<PtyPaneMeta> {
    const r = await callExtension('pty', 'spawn', JSON.stringify(options));
    return JSON.parse(r.text) as PtyPaneMeta;
  },

  /** 向指定终端窗格写入 UTF-8 文本或原始字节流（paste=true 时按终端 ?2004h 状态自动包裹括号粘贴序列） */
  async write(paneId: number, data: string | Uint8Array | ArrayBuffer, options?: { paste?: boolean }): Promise<void> {
    const paste = options?.paste ?? false;
    if (typeof data === 'string') {
      await callExtension('pty', 'write', JSON.stringify({ paneId, data, paste }));
      return;
    }
    await callExtension('pty', 'write', JSON.stringify({ paneId, paste }), { input: data });
  },

  /** 发送命名功能键（如 Enter / Escape / Tab / Shift+Tab / ArrowUp / Ctrl+C / F1..F12，自动感知 ?1h 应用光标模式） */
  async sendKey(paneId: number, key: string): Promise<void> {
    await callExtension('pty', 'sendKey', JSON.stringify({ paneId, key }));
  },

  /** 调整终端网格行列数并向子进程组发送 TIOCSWINSZ + SIGWINCH / ResizePseudoConsole */
  async resize(paneId: number, cols: number, rows: number): Promise<{ cols: number; rows: number }> {
    const r = await callExtension('pty', 'resize', JSON.stringify({ paneId, cols, rows }));
    return JSON.parse(r.text) as { cols: number; rows: number };
  },

  /** 拉取指定窗格当前视口（含历史回滚偏移）的预合并 RLE 富文本快照与智能体元数据 */
  async snapshot(paneId: number, options?: { scrollOffset?: number; focused?: boolean }): Promise<PtySnapshot> {
    const r = await callExtension('pty', 'snapshot', JSON.stringify({
      paneId,
      scrollOffset: options?.scrollOffset ?? 0,
      focused: options?.focused ?? true,
    }));
    return JSON.parse(r.text) as PtySnapshot;
  },

  /** 抓取终端纯文本输出（支持历史回滚与行尾空白裁剪） */
  async capture(paneId: number, options?: { lines?: number; scrollback?: boolean; trim?: boolean }): Promise<string> {
    const r = await callExtension('pty', 'capture', JSON.stringify({
      paneId,
      lines: options?.lines ?? 0,
      scrollback: options?.scrollback ?? true,
      trim: options?.trim ?? true,
    }));
    return r.text;
  },

  /** 在整个回滚历史与当前屏幕中检索关键字，返回命中行与对应 scrollOffset */
  async search(paneId: number, query: string, options?: { caseSensitive?: boolean; maxHits?: number }): Promise<PtySearchResult> {
    const r = await callExtension('pty', 'search', JSON.stringify({
      paneId,
      query,
      caseSensitive: options?.caseSensitive ?? false,
      maxHits: options?.maxHits ?? 200,
    }));
    return JSON.parse(r.text) as PtySearchResult;
  },

  /**
   * 把窗格显示到一个 <surface> 节点上，之后画面、键盘、鼠标都由 C 直接处理，这个窗格不再发 dirty 事件。
   * 平时用 <Terminal> 组件就行，不用直接调它。返回 false 表示没有界面（无头环境）。
   */
  async attach(paneId: number, node: number, o: PtyAttachOptions = {}): Promise<boolean> {
    batch.commit(); // 绑定走另一个线程，不等这一帧。不先把节点交出去就会扑空，终端一片空白，还没有任何报错
    const t = o.theme ?? {};
    const r = await callExtension('pty', 'attach', JSON.stringify({
      paneId, node, fontFamily: o.fontFamily ?? '', fontSize: Math.round(o.fontSize ?? 13), linePct: Math.round((o.lineHeight ?? 1) * 100), padding: Math.round(o.padding ?? 8), dimPct: Math.round((o.dim ?? 0) * 100), leader: o.leader ?? '', appKeys: o.appKeys?.join(' ').replaceAll('Mod+', 'Ctrl+'), // macOS 上带 ⌘ 的本来就归应用
      cursorShape: o.cursorShape ?? 'auto', cursorBlink: Boolean(o.cursorBlink), cursorGlide: Math.max(0, Math.round(o.cursorGlide ?? 0)), smoothScroll: o.smoothScroll ?? true,
      fg: t.foreground, bg: t.background, cursor: t.cursor, selection: t.selection, palette: t.palette?.map(c => c.slice(1, 7)).join(','),
    }));
    return (JSON.parse(r.text) as { ok: boolean }).ok;
  },

  /** 有焦点的 <Terminal>，键盘归应用（true）还是归终端（false）。按下前缀键会自动变成 true，处理完要自己还回去；终端失去焦点时自动还原 */
  async holdKeys(paneId: number, on: boolean): Promise<void> {
    await callExtension('pty', 'holdKeys', JSON.stringify({ paneId, on }));
  },

  /** 滚动 <Terminal>：到底、到顶，或按行数、按提示符条数滚（负数是往回翻） */
  async scroll(paneId: number, to: 'bottom' | 'top' | 'rows' | 'prompt', delta = 0): Promise<void> {
    await callExtension('pty', 'scroll', JSON.stringify({ paneId, to, delta }));
  },

  /** 在 <Terminal> 里查找：选中一处并滚过去。step 为 1 往更早找，-1 往更新找，0 是刚改了关键词；空关键词结束查找。index 从 1 起 */
  async find(paneId: number, query: string, step: -1 | 0 | 1 = 0): Promise<{ count: number; index: number }> {
    const r = await callExtension('pty', 'find', JSON.stringify({ paneId, query, step }));
    return JSON.parse(r.text) as { count: number; index: number };
  },

  /** <Terminal> 里选中的文字，没选是空串 */
  async selection(paneId: number): Promise<string> {
    return (await callExtension('pty', 'selection', JSON.stringify({ paneId }))).text;
  },

  /** 列出当前所有活跃或已退出的终端窗格元数据 */
  async list(): Promise<PtyPaneMeta[]> {
    const r = await callExtension('pty', 'list', '{}');
    return JSON.parse(r.text) as PtyPaneMeta[];
  },

  /** 立即扫描并返回指定窗格子进程树正在监听的本地 TCP 端口列表 */
  async ports(paneId = 0): Promise<number[]> {
    const r = await callExtension('pty', 'ports', JSON.stringify({ paneId }));
    return ((JSON.parse(r.text) as { ports?: number[] }).ports ?? []);
  },

  /** 清除指定窗格的未读智能体提醒计数 */
  async clearAlerts(paneId: number): Promise<void> {
    await callExtension('pty', 'clearAlerts', JSON.stringify({ paneId }));
  },

  /** 同步窗格所属的会话、窗口标签或标题元数据供 kex / rex CLI 查询 */
  async setMeta(paneId: number, meta: { sessionId?: string; windowId?: string; title?: string }): Promise<void> {
    await callExtension('pty', 'setMeta', JSON.stringify({ paneId, ...meta }));
  },

  /** 向指定窗格直接注入合成 VT/OSC 字节流（用于离线测试与终端状态回放） */
  async feedSynthetic(paneId: number, data: string | Uint8Array): Promise<void> {
    if (typeof data === 'string') {
      await callExtension('pty', 'feedSynthetic', JSON.stringify({ paneId, data }));
      return;
    }
    await callExtension('pty', 'feedSynthetic', JSON.stringify({ paneId }), { input: data });
  },

  /** 读取系统剪贴板中的 PNG 图像字节（macOS 自动兼容 TIFF 截图转 PNG；剪贴板无图像时返回 null） */
  async readClipboardImage(): Promise<Uint8Array | null> {
    const r = await callExtension('pty', 'readClipboardImage', '');
    return r.buffer && r.buffer.byteLength > 0 ? new Uint8Array(r.buffer) : null;
  },

  /** 将 PNG 图像字节写入系统剪贴板（传 null 或空字节清空剪贴板图像） */
  async writeClipboardImage(png: Uint8Array | ArrayBuffer | null): Promise<boolean> {
    const r = await callExtension('pty', 'writeClipboardImage', '', { input: png });
    return (JSON.parse(r.text) as { ok: boolean }).ok;
  },

  /** 调用 libghostty-vt ghostty_paste_is_safe 校验粘贴文本是否安全（含换行或 \x1b[201~ 括号逃逸序列时返回 false） */
  async isPasteSafe(text: string): Promise<boolean> {
    const r = await callExtension('pty', 'isPasteSafe', text);
    return (JSON.parse(r.text) as { safe: boolean }).safe;
  },

  /** 终止并释放指定终端窗格 */
  async close(paneId: number): Promise<boolean> {
    const r = await callExtension('pty', 'close', JSON.stringify({ paneId }));
    return (JSON.parse(r.text) as { ok: boolean }).ok;
  },

  /** 订阅底层 PTY 引擎事件（dirty / meta / alert / command_done / exit / cli_spawn / cli_close），返回取消订阅函数 */
  on<K extends keyof PtyEventMap>(event: K, handler: (payload: PtyEventMap[K]) => void): () => void {
    return onExtensionEvent('pty', (eventName, data, rawText) => {
      if (eventName !== event) return;
      if (data && typeof data === 'object') {
        handler(data as PtyEventMap[K]);
        return;
      }
      try {
        handler(JSON.parse(rawText) as PtyEventMap[K]);
      } catch {}
    });
  },
} as const;
