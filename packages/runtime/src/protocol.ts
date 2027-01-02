// 帧协议 v1 的编码器。一次事件里的全部改动合成一帧，在微任务里提交。参数含义见 native/include/kuaw.h。
export const MAGIC = 0x5741554b, VERSION = 1;
export const OP = {
  CREATE: 1, STYLE: 2, INSERT: 3, TEXT: 4, REMOVE: 5, DEFSTYLE: 6, DEFBP: 7, INST: 8,
  STAMP: 9, VLIST: 10, INDEX: 11, VDATA: 12, ROWS: 13, SCROLL: 14, HINT: 15, HOVER: 16, SPLIT: 17,
  SVG: 18, CMD: 19, ARIA: 20, IMAGE: 21, ANIM: 22, SPANS: 23, STYLE_MORE: 24, WINDOW: 25,
} as const;
export const KIND = { BOX: 0, TEXT: 1, BUTTON: 2, INPUT: 3, VLIST: 4, SCROLL: 5, SPLIT: 6, SVG: 7, IMAGE: 8, SURFACE: 9, WINDOW: 10 } as const;
export const EV = {
  PRESS: 1, INPUT: 2, RANGE: 3, ROW: 4, ENTER: 5, LEAVE: 6, CONTEXT: 7, SPLIT: 8, SCROLL: 9, ROW_CTX: 10,
  REPLY: 11, VIEWPORT: 12, KEY: 13, DRAG: 14, HTTP_STREAM: 15, TRAY: 16, GLOBAL_KEY: 17, EXT: 18, ANIM_DONE: 19,
  DROP: 20, LIFECYCLE: 21, APP_MENU: 22, SURFACE: 23, WINDOW: 24, WS: 25, LAUNCH: 26,
  BLOCK: 91, MEM: 92, TEST: 93,
} as const;
export const WS_OP = { OPEN: 0, TEXT: 1, BIN: 2, CLOSE: 3 } as const;
export const WS_EV = { OPEN: 1, TEXT: 2, BIN: 3, SENT: 4, CLOSE: 5 } as const;
export const WIN_EV = { CLOSE: 1, FOCUS: 2, BLUR: 3 } as const;
export const DROP_PHASE = { OVER: 1, LEAVE: 2, DROP: 3 } as const;
export const LIFE_STATE = { ACTIVE: 1, INACTIVE: 2, BACKGROUND: 3, MEMORY_WARNING: 4 } as const;
export const KMOD = { CTRL: 1, META: 2, ALT: 4, SHIFT: 8, PRIMARY: 16, BACK: 32 } as const;
export const FLAG = {
  CLICK: 1 << 16, HIDE: 2 << 16, HOVER: 4 << 16, CTX: 8 << 16, PASS: 16 << 16, MULTI: 32 << 16,
  FLOAT: 64 << 16, DRAG: 128 << 16, SELECT: 256 << 16, LAZY: 512 << 16,
} as const;
export const SVG_MODE = { STROKE: 1, FILL: 2, EVENODD: 4 } as const;
export const IMG_FIT = { CONTAIN: 0, COVER: 1, FILL: 2 } as const;
export const CMD = {
  CLIP_GET: 1, CLIP_SET: 2, MENU: 3, OPEN_FILE: 4, SAVE_FILE: 5, HTTP: 6,
  FOCUS: 7, TITLE: 8, RECT: 9, HTTP_STREAM: 10, HTTP_ABORT: 11, MODAL: 12,
  TRAY: 13, GLOBAL_KEY: 14, WINDOW: 15, EXT: 16, SEL_GET: 17, SHARE: 18,
  SHELL: 19, ALERT: 20, APP: 21, WS: 22,
} as const;
export const SHELL_OP = { OPEN_URL: 0, OPEN_PATH: 1, REVEAL_PATH: 2 } as const;
export const ALERT_OP = { MODAL: 0, NOTIFY: 1 } as const;
export const ALERT_KIND = { INFO: 0, WARN: 1, ERROR: 2 } as const;
export const APP_OP = { BADGE: 0, ATTENTION: 1, ICON: 2, SOUND: 3, MENU: 4, AUTO: 5, MOTION: 6, INTERACT: 7, BACK: 8 } as const;
export const INTERACT = { CURSOR: 1, HOVER: 2, ALL: 3 } as const;
export const LAUNCH = { FIRST: 1, LOGIN: 2 } as const;
export const AUTO = { GET: 0, ON: 1, OFF: 2 } as const;
export const AUTO_IS = { OFF: 1, ON: 2, BLOCKED: 3 } as const;
export const MENU_FLAG = { DISABLED: 1, CHECKED: 2, SEP: 4 } as const;
export const TRAY_FLAG = { ENABLE: 1, CLOSE_HIDE: 2 } as const;
export const TRAY_EV = { ACTIVATE: 0, MENU: 1, CLOSE_HIDE: 2 } as const;
export const GKEY = { MAX_SLOTS: 64, REG_BIT: 0x8000 } as const;
export const WIN_OP = {
  GET: 0, SET_BOUNDS: 1, SHOW: 2, HIDE: 3, MINIMIZE: 4, MAXIMIZE: 5, RESTORE: 6, QUIT: 7, SET_BACKDROP: 8,
  CENTER: 9, ALWAYS_ON_TOP: 10, MIN_SIZE: 11, TITLEBAR: 12, FULLSCREEN: 13, START_DRAG: 14,
} as const;
export const WIN_TITLEBAR = { DEFAULT: 0, HIDDEN_INSET: 1, FRAMELESS: 2 } as const;
export const KEASE = { LINEAR: 0, EASE_OUT: 1, EASE_IN: 2, EASE_IN_OUT: 3, SPRING: 4 } as const;
/** OP.ANIM 的通道（要左移 20 位）和标记（已经在位） */
export const KANIM = {
  OPACITY: 1, TX: 2, TY: 4, SCALE: 8, BG: 16, W: 32, H: 64, ROTATE: 128,
  HOLD_END: 0x10000000, FROM_CUR: 0x20000000, FORCE: 0x40000000, INERT: 0x80000000,
  DLY_LOOP: 0x40000000, DLY_PINGPONG: 0x80000000,
} as const;
export const KSPAN = { FG: 1, BG: 2, BOLD: 4, MONO: 8 } as const;
export const AX_ROLE = { AUTO: 0, NONE: 1, TEXT: 2, BUTTON: 3, INPUT: 4, IMAGE: 5, SPLITTER: 6 } as const;
export const SLOT = { TEXT: 1, STYLE: 2, STATIC: 4 } as const;
export const ACK_FORCE = 0xffffffff, ROOT = 1;

/** 宿主提供的接口：QuickJS 里由 js.c 注入，Node 子进程里由 node-host.ts 注入 */
export interface KuawHost {
  now(): number;
  cpu(): number;
  jsEngine?(): string;
  log(s: string): void;
  mem(): number;
  readFile(path: string): string | null;
  /** ownerOnly：文件只有本人能读写（0600；Windows 靠用户目录自己的权限） */
  writeFile(path: string, content: string, ownerOnly?: boolean): boolean;
  existsFile(path: string): boolean;
  mkdirp(path: string): boolean;
  removeFile(path: string): boolean;
  dataDir(appName?: string): string;
  statFile(path: string): string | null;
  listDir(path: string): string | null;
  renameFile(from: string, to: string): boolean;
  copyFile(from: string, to: string): boolean;
  osInfo(): string;
  getEnv(key: string): string | null;
  platformInfo(): string;
  exePath(): string;
  readBytes(path: string): ArrayBuffer | null;
  writeBytes(path: string, buf: ArrayBuffer, byteOffset?: number, byteLength?: number, append?: boolean): boolean;
  replaceExe(stagedPath: string, targetPath?: string): string;
  relaunch(targetPath?: string, argsNewline?: string): boolean;
  submit(buf: ArrayBuffer, bytes: number): void;
  strs(list: (number | string)[], buf: ArrayBuffer, n: number, offset: number): number;
  extList?(): string;
  extSync?: (
    ext: string,
    method: string,
    text: string,
    ab?: ArrayBuffer | null,
    byteOffset?: number,
    byteLength?: number,
    transfer?: boolean,
  ) => { ok: boolean; text: string; buffer?: ArrayBuffer };
  extAsync?: (
    reqId: number,
    ext: string,
    method: string,
    text: string,
    ab?: ArrayBuffer | null,
    byteOffset?: number,
    byteLength?: number,
    transfer?: boolean,
  ) => boolean;
  onevent?: (kind: number, node: number, seq: number, text: string) => void;
  onext?: (reqId: number, ok: number, text: string, buffer: ArrayBuffer | null) => void;
  ontimer?: () => number;
}
declare global { var kuaw: KuawHost; }

const f32 = new Float32Array(1), bits = new Uint32Array(f32.buffer);
export const f = (v: number): number => { f32[0] = v; return bits[0]!; };

export class FrameBatch {
  /** 提交前最后一刻跑，用来把攒着的改动（比如拼接文字、合并 SVG 属性）写进同一帧 */
  readonly beforeCommit: (() => void)[] = [];
  private buf = new ArrayBuffer(1 << 16);
  private u = new Uint32Array(this.buf);
  private p = 4;
  private ops = 0;
  private strs: (number | string)[] = [];
  private pending = false;
  private frame = 0;
  private cpu0 = 0;
  private wall0 = 0;

  private grow(min: number) {
    let n = this.buf.byteLength;
    while (n < min) n *= 2;
    const nb = new ArrayBuffer(n), nu = new Uint32Array(nb);
    nu.set(this.u.subarray(0, this.p));
    this.buf = nb;
    this.u = nu;
  }
  /** 有东西要在这一帧里交，但还没写指令 */
  schedule() {
    if (this.pending) return;
    this.pending = true;
    Promise.resolve().then(() => this.commit());
  }
  private open(words: number) {
    if ((this.p + words) * 4 > this.buf.byteLength) this.grow((this.p + words) * 4);
    this.schedule();
    this.ops++;
  }
  op(o: number, a: number, b?: number, c?: number) {
    this.open(4);
    const u = this.u;
    u[this.p++] = o;
    u[this.p++] = a;
    if (b !== undefined) u[this.p++] = b;
    if (c !== undefined) u[this.p++] = c;
  }
  text(id: number, s: string, ack: number) {
    this.open(5);
    const u = this.u, p = this.p;
    u[p] = OP.TEXT;
    u[p + 1] = id;
    this.strs.push(p + 2, s);
    u[p + 4] = ack;
    this.p = p + 5;
  }
  hint(id: number, s: string) {
    this.open(4);
    const u = this.u, p = this.p;
    u[p] = OP.HINT;
    u[p + 1] = id;
    this.strs.push(p + 2, s);
    this.p = p + 4;
  }
  aria(id: number, role: number, label: string) {
    this.open(5);
    const u = this.u, p = this.p;
    u[p] = OP.ARIA;
    u[p + 1] = id;
    u[p + 2] = role;
    this.strs.push(p + 3, label);
    this.p = p + 5;
  }
  /** 参数个数不定的指令。字符串占两个字（偏移、长度），提交时回填 */
  words(o: number, a: (number | string)[]) {
    this.open(a.length * 2 + 1);
    const u = this.u;
    let p = this.p;
    u[p++] = o;
    for (let i = 0; i < a.length; i++) {
      const v = a[i]!;
      if (typeof v === 'string') { this.strs.push(p, v); p += 2; } else u[p++] = v;
    }
    this.p = p;
  }
  /** 把攒着的文字、图标这些马上写进指令流，但不提交。后面紧跟的指令要用到它们时调，比如在同一帧里量自然高度 */
  settle() { for (const fn of this.beforeCommit) fn(); }
  /** 处理一个事件之前调，提交时把业务耗时写进帧里，只用于测量 */
  begin() { this.cpu0 = kuaw.cpu(); this.wall0 = kuaw.now(); }
  commit() {
    this.settle();
    this.pending = false;
    if (!this.ops) return;
    if (typeof kuaw === 'undefined') {
      this.p = 4;
      this.ops = 0;
      this.strs = [];
      return;
    }
    if ((this.p + 5) * 4 > this.buf.byteLength) this.grow((this.p + 5) * 4);
    this.ops++;
    const at = this.p;
    this.p += 5;
    this.u[at] = OP.STAMP;
    const so = this.p * 4;
    let n: number;
    while ((n = kuaw.strs(this.strs, this.buf, this.strs.length, so)) < 0) this.grow(this.buf.byteLength * 2);
    const u = this.u, w = kuaw.now();
    u[0] = MAGIC;
    u[1] = ((VERSION << 24) | (this.frame = (this.frame + 1) & 0xffffff)) >>> 0;
    u[2] = this.ops;
    u[3] = so;
    u[at + 1] = this.wall0 % 4294967296;
    u[at + 2] = this.wall0 / 4294967296;
    u[at + 3] = this.cpu0 ? kuaw.cpu() - this.cpu0 : 0;
    u[at + 4] = this.wall0 ? w - this.wall0 : 0;
    this.p = 4;
    this.ops = 0;
    this.strs = [];
    kuaw.submit(this.buf, so + n);
  }
  /** 攒了多少字节的指令（不含文字） */
  get size() { return this.p * 4; }
}
export const batch = new FrameBatch();

// 节点编号回收：C 端按编号开数组，只增不减会越长越大。按"连续几个"分开回收
let next = 100;
const pools: number[][] = [];
export function alloc(n = 1): number {
  const id = pools[n]?.pop();
  if (id !== undefined) return id;
  next += n;
  return next - n;
}
export function release(id: number, n = 1) { (pools[n] ??= []).push(id); }

// 蓝图编号全仓只从这里发：编译期静态蓝图和 VirtualTable 各数各的会撞号，C 端直接拒收整帧。C 端没有"删蓝图"，所以只增不减
let nextBlueprint = 0;
export function allocBlueprintId(): number {
  if (nextBlueprint > 0xffff) throw Error('蓝图超过 65536 个');
  return nextBlueprint++;
}
