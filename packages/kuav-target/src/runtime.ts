// kuav 组件在 kuaw 里跑起来要的那点东西：攒指令、分配节点编号、主题色、v-if / v-for。会和 alien-signals 一起打进产物。

import {
  computed as rawComputed,
  effect,
  effectScope as rawEffectScope,
  setActiveSub,
  signal as rawSignal,
} from 'alien-signals';

export interface CallableSignal<T> {
  (): T;
  set(next: T): void;
  update(updater: (prev: T) => T): void;
}

export { effect };
export interface KuawRef<T> {
  value: T;
}
export interface ReadonlyKuawRef<T> {
  readonly value: T;
}

export const KUAW_ROOT = 1;
const HIDE = 2 << 16;

export interface NativeKuawHost {
  now(): number;
  cpu(): number;
  submit(buf: ArrayBuffer, bytes: number): void;
  strs(list: (number | string)[], buf: ArrayBuffer, n: number, offset: number): number;
  onevent?: (kind: number, node: number, seq: number, text: string) => void;
}

export interface ExternalKuawBridge {
  readonly batch: {
    op(o: number, a: number, b?: number, c?: number): void;
    text(id: number, s: string, ack: number): void;
    hint(id: number, s: string): void;
    words(o: number, a: (number | string)[]): void;
    commit(): void;
  };
  alloc(span?: number): number;
  release(id: number, span?: number): void;
  allocBlueprintId(): number;
  /** 当前主题里一个颜色的值（#rrggbb），没有就返回 undefined。传进来的是 CSS 变量名，如 --ui-line */
  color?(cssName: string): string | undefined;
}

const f32 = new Float32Array(1);
const u32 = new Uint32Array(f32.buffer);
export const f32Bits = (v: number): number => ((f32[0] = v), u32[0]!);
const getHost = () => (globalThis as { kuaw?: NativeKuawHost }).kuaw;

let buf = new ArrayBuffer(1 << 15);
let view = new Uint32Array(buf);
let pos = 4;
let ops = 0;
let strs: (number | string)[] = [];
let queued = false;
let frame = 0;
let ext: ExternalKuawBridge | null = null;
let eb: ExternalKuawBridge['batch'] | undefined;
let nextId = 100;
const pools: number[][] = [];
let nextBp = 0;
const owned = new Set<number>();
const ls = new Map<number, Record<string, any>>();

function grow(min: number): void {
  let n = buf.byteLength;
  if (min > n) {
    while (n < min) n *= 2;
    const nv = new Uint32Array((buf = new ArrayBuffer(n)));
    nv.set(view);
    view = nv;
  }
}

function write(o: number, a: readonly (number | string | undefined)[]): void {
  grow((pos + a.length * 2 + 2) * 4);
  if (!queued) ((queued = true), Promise.resolve().then(flush));
  ops++;
  view[pos++] = o;
  for (const v of a) {
    if (v !== undefined) typeof v === 'string' ? (strs.push(pos, v), (pos += 2)) : (view[pos++] = v);
  }
}

function flush(): void {
  queued = false;
  if (!ops) return;
  const h = getHost();
  if (h) {
    grow((pos + 5) * 4);
    ops++;
    const at = pos;
    const so = (pos += 5) * 4;
    let n: number;
    while ((n = h.strs(strs, buf, strs.length, so)) < 0) grow(buf.byteLength * 2);
    const now = h.now();
    view[0] = 0x5741554b;
    view[1] = (1 << 24) | (frame = (frame + 1) & 0xffffff);
    view[2] = ops;
    view[3] = so;
    view[at] = 9;
    view[at + 1] = now;
    view[at + 2] = now / 2 ** 32;
    view[at + 3] = view[at + 4] = 0;
    h.submit(buf, so + n);
  }
  pos = 4;
  ops = 0;
  strs = [];
}

export const kBatch = {
  op: (o: number, a: number, b?: number, c?: number): void =>
    eb ? eb.op(o, a, b, c) : write(o, [a, b, c]),
  text: (id: number, s: string, ack = ~0 >>> 0): void =>
    eb ? eb.text(id, s, ack) : write(4, [id, s, ack]),
  hint: (id: number, s: string): void => (eb ? eb.hint(id, s) : write(15, [id, s])),
  words: (o: number, a: (number | string)[]): void => (eb ? eb.words(o, a) : write(o, a)),
  commit: (): void => (eb ? eb.commit() : flush()),
};

export const allocNodeSpan = (s = 1): number => {
  const id = ext ? ext.alloc(s) : (pools[s]?.pop() ?? (nextId += s) - s);
  for (let i = 0; i < s; i++) owned.add(id + i);
  return id;
};

export const releaseNodeSpan = (id: number, s = 1): void => {
  for (let i = 0; i < s; i++) (owned.delete(id + i), ls.delete(id + i));
  ext ? ext.release(id, s) : (pools[s] ??= []).push(id);
};

export const withPropDefaults = <T extends Record<string, unknown>>(
  raw: T,
  defs: Record<string, unknown>,
): T => new Proxy(raw, { get: (t, k: string) => (t[k] !== undefined ? t[k] : defs[k]) });

export function signal<T>(v: T): CallableSignal<T> {
  const s = rawSignal<T>(v);
  const f = (() => s()) as CallableSignal<T>;
  f.set = x => s(x);
  f.update = u => s(u(s()));
  return f;
}

export const shallowRef = <T>(v: T): KuawRef<T> => {
  const s = rawSignal<T>(v);
  return { get value() { return s(); }, set value(x: T) { s(x); } };
};
export const ref = shallowRef;
export const computed = <T>(g: () => T): ReadonlyKuawRef<T> => {
  const c = rawComputed<T>(g);
  return { get value() { return c(); } };
};

/** 记住上次的值，没变就不发。列表刷新时多半是换了一批内容相同的新对象，不挡的话每行每个字都要重发一遍 */
export const bindText = (id: number, get: () => string): void => {
  let last: string | undefined;
  effect(() => { const s = get(); if (s !== last) kBatch.text(id, (last = s)); });
};
export const bindStyle = (id: number, get: () => number): void => {
  let last: number | undefined;
  effect(() => { const s = get(); if (s !== last) kBatch.op(2, id, (last = s)); });
};

/** 悬停样式和按下样式，各占 16 位 */
export const bindStates = (id: number, get: () => number): void => {
  let last: number | undefined;
  effect(() => { const s = get(); if (s !== last) kBatch.op(16, id, (last = s)); });
};

const AX: Record<string, number> = { none: 1, presentation: 1, text: 2, button: 3, input: 4, textbox: 4, image: 5, img: 5, splitter: 6, separator: 6 };
const truthy = (v: unknown) => v === true || v === '' || v === 'true';
/** 读屏用的角色和名称。和 @kuaw/vue 的 role、aria-label、aria-hidden 是同一套 */
export const setAria = (id: number, role: unknown, label: unknown, hidden: unknown): void =>
  kBatch.words(20, [id, truthy(hidden) ? 1 : (AX[String(role ?? '')] ?? 0), label == null ? '' : String(label)]);
export const bindAria = (id: number, role: () => unknown, label: () => unknown, hidden: () => unknown): void => {
  let last: string | undefined;
  effect(() => {
    const r = role(), l = label(), h = hidden(), key = `${r}|${h}|${l}`;
    if (key !== last) ((last = key), setAria(id, r, l, h));
  });
};

let ctx: Record<PropertyKey, any> = { __proto__: null } as any;
const inCtx = <T>(c: Record<PropertyKey, any>, f: () => T): T => {
  const p = ctx;
  ctx = c;
  try { return f(); } finally { ctx = p; }
};
/** 在监听里挂子树要包这一层。不包的话子树里的监听算外层的孩子，外层下次一重跑就全被注销，界面从此不再更新 */
const detached = <T>(f: () => T): T => {
  const sub = setActiveSub(undefined);
  try { return f(); } finally { setActiveSub(sub); }
};
const fx = (f: () => void) => {
  const s = ctx;
  effect(() => inCtx(s, f));
};
export const provide = <T>(k: PropertyKey, v: T): void => { ctx[k] = v; };
export const inject = <T>(k: PropertyKey, d?: T): T => (k in ctx ? ctx[k] : (d as T));

export function createEffectScope(): { run<T>(fn: () => T): T; stop(): void } {
  let sp: (() => void) | undefined;
  let r!: any;
  return {
    run: <T>(fn: () => T): T =>
      inCtx({ __proto__: ctx }, () => ((sp = rawEffectScope(() => (r = fn()))), r)),
    stop: () => (sp?.(), (sp = undefined)),
  };
}

export interface PreEncodedTokenSlot {
  readonly wordIndex: 9 | 10 | 11 | -1;
  readonly moreIndex?: number;
  readonly cssName: string;
  readonly fallbackRgba: number;
}

export interface PreEncodedKStyle {
  readonly words: readonly number[];
  readonly more?: readonly number[] | null;
  readonly tokens?: readonly PreEncodedTokenSlot[];
}

export type PreEncodedVariantRule = readonly [
  number,
  number,
  readonly (readonly [number, number])[],
  (readonly number[] | null)?,
  (readonly PreEncodedTokenSlot[])?,
];

/** 基础样式编号、按动态 class 打的补丁、按下时再打的补丁 */
export type PreEncodedVariantGroup = readonly [number, readonly PreEncodedVariantRule[], PreEncodedVariantRule?];

const themes: Record<string, Record<string, number>> = {
  light: {},
  dark: {
    '--fmp-ui-primary-color': 0x63e2b7ff,
    '--kuav-primary': 0x63e2b7ff,
    '--kuav-surface': 0x1e293bff,
    '--kuav-text': 0xf1f5f9ff,
    '--kuav-border': 0x334155ff,
  },
};
let curTheme = 'light';

export const parseHexRgba = (hex: string): number => {
  const s = hex.trim();
  let h = s.slice(1);
  if (h.length === 3) h = h.replace(/./g, '$&$&');
  if (h.length === 6) h += 'ff';
  return s[0] === '#' && h.length === 8 ? +`0x${h}` >>> 0 : 0;
};

type LiveSid = readonly [number, number[], number[] | null, readonly PreEncodedTokenSlot[]];
let nextSid = 1 << 15;
const sidCache = new Map<string, number>();
const themedSids: LiveSid[] = [];
let s0 = false;

function pushSid([sid, bw, bm, toks]: LiveSid): void {
  const w = [...bw];
  const m = bm && [...bm];
  for (const t of toks) {
    const host = ext?.color?.(t.cssName);
    const c = themes[curTheme]?.[t.cssName] ?? themes.light![t.cssName] ?? (host ? parseHexRgba(host) : t.fallbackRgba);
    if (t.wordIndex >= 9) w[t.wordIndex] = c;
    else if (m) m[t.moreIndex!] = c;
  }
  kBatch.words(6, [sid, ...w]);
  if (m) kBatch.words(24, [sid, ...m]);
}

export function internPreEncodedStyle({ words: w, more: m, tokens: k = [] }: PreEncodedKStyle): number {
  if (!s0 && !ext) ((s0 = true), kBatch.words(6, [0, 0, 0, 0, 0, 0, 0, 0, 0, 13 << 16, 0, 0x0f172aff, 0xe2e8f0ff]));
  const sig = JSON.stringify([w, m, k]);
  let sid = sidCache.get(sig);
  if (sid === undefined) {
    sidCache.set(sig, (sid = nextSid++));
    const e: LiveSid = [sid, w as number[], (m as number[]) ?? null, k];
    if (k.length) themedSids.push(e);
    pushSid(e);
  }
  return sid;
}

export function createStyleTableRuntime(
  statics: readonly PreEncodedKStyle[],
  groups: readonly PreEncodedVariantGroup[],
) {
  let sids: number[] | undefined;
  const getSids = () => (sids ??= statics.map(internPreEncodedStyle));
  const cache = new Map<string, number>();

  return {
    sid: (i: number): number => getSids()[i] ?? 0,
    variantSid(gi: number, mask: number, pressed = false): number {
      const list = getSids();
      const key = `${gi}:${mask}:${pressed}`;
      let out = cache.get(key);
      if (out === undefined) {
        const [baseIdx, rules, down] = groups[gi]!;
        const b = statics[baseIdx]!;
        const words = [...b.words];
        let more = b.more && [...b.more];
        let toks = b.tokens ?? [];
        let hit = false;
        for (const [gm, fm, patches, rm, rt] of pressed && down ? [...rules, down] : rules) {
          if ((mask & gm) === gm && !(mask & fm)) {
            hit = true;
            for (const [wi, val] of patches) ((words[wi] = val), (toks = toks.filter(t => t.wordIndex !== wi)));
            if (rm) more = [...rm];
            if (rt) toks = [...toks, ...rt];
          }
        }
        cache.set(
          key,
          (out = hit
            ? internPreEncodedStyle({ words, more, tokens: toks })
            : (list[baseIdx] ?? 0)),
        );
      }
      return out;
    },
  };
}

/** 主题变了：已经发过的样式按新颜色重发一遍，用到它们的节点会自己重画 */
export const retheme = (): void => themedSids.forEach(pushSid);
export function defineKuavTheme(name: string, vars: Readonly<Record<string, string | number>>): void {
  const dst = (themes[name] ??= {});
  for (const k in vars) {
    const v = vars[k]!;
    dst[k] = typeof v === 'number' ? v >>> 0 : parseHexRgba(v);
  }
  if (name === curTheme) retheme();
}

export function setKuavTheme(name: string): void {
  if (name !== curTheme) ((themes[name] ??= {}), (curTheme = name), retheme());
}
export const currentKuavTheme = (): string => curTheme;

export type KuawCompiledBpNode = readonly [number, number, number, number, string];
export type KuawBlueprintHandle = [number, readonly KuawCompiledBpNode[]];

export const createBlueprintHandle = (nodes: readonly KuawCompiledBpNode[]): KuawBlueprintHandle => [
  -1,
  nodes,
];

export function mountBlueprint(
  h: KuawBlueprintHandle,
  p: number,
  a: number,
  slots: readonly (number | string)[] = [],
): number {
  if (h[0] < 0) kBatch.words(7, [(h[0] = ext ? ext.allocBlueprintId() : nextBp++), h[1].length, ...h[1].flat()]);
  const base = allocNodeSpan(h[1].length);
  kBatch.words(8, [h[0], base, p, a, ...slots]);
  return base;
}

const ovs: [number, (() => void) | undefined, boolean][] = [];
let csq = 1;
let hooked: ((kind: number, node: number, seq: number, text: string) => void) | null = null;

function hookHost(): void {
  const h = getHost();
  if (!h || h.onevent === hooked) return;
  const pe = h.onevent;
  h.onevent = hooked = (k, id, q, txt) => {
    if (k === 13 && txt === 'Escape' && ovs.length) return ovs.at(-1)![1]?.();
    const r = ls.get(id);
    if (k === 1) {
      for (let p = id, fn; p > 0 && id - p < 256 && (!ext || owned.has(p)); p--)
        if ((fn = ls.get(p)?.press)) return fn({ type: 'press' });
    } else if (k === 2 && r) return ((r.q = q), (r.t = txt), r.input?.({ value: txt }));
    else if (k === 13 && r && txt === 'Enter') return r.submit?.({ value: r.t });
    else if (k === 7 && r?.contextMenu) {
      const [x, y] = txt.split(',');
      return r.contextMenu({ x: +x! || 0, y: +y! || 0 });
    } else if (k === 9 && r?.scroll) return r.scroll({ scrollTop: +txt || 0, scrollLeft: 0 });
    pe?.(k, id, q, txt);
  };
}

export function syncKuawOverlay(
  id: number,
  open: boolean,
  sf = -1,
  modal = true,
  onEsc?: () => void,
): void {
  hookHost();
  if (sf >= 0) kBatch.op(2, id, sf | (open ? 0 : HIDE));
  const ix = ovs.findIndex(e => e[0] === id);
  if (open) ovs[ix < 0 ? ovs.length : ix] = [id, onEsc, modal];
  else if (ix >= 0) ovs.splice(ix, 1);
  else return;
  const m = ovs.findLast(e => e[2])?.[0] ?? 0;
  kBatch.words(19, [csq++, 12, m, +!m, 0, 0]);
}

export function listenKuawNode(
  id: number,
  ev: 'press' | 'contextMenu' | 'input' | 'submit' | 'scroll',
  fn: (payload: any) => void,
): void {
  hookHost();
  const r = ls.get(id) ?? { q: 0, t: '' };
  ls.set(id, ((r[ev] = fn), r));
}

export function setKuawInputValue(id: number, val: string): void {
  const r = ls.get(id);
  if (r?.t !== val) (r && (r.t = val), kBatch.text(id, val, r ? r.q : ~0 >>> 0));
}

export interface MountedBlock {
  /** v-for 的一行：key 没变，数据或位置变了 */
  update?(item: unknown, index: number): void;
  /** 现在挂在父节点下面的顶层节点，按先后排。v-if、v-for 会变，所以每次现算：挪一行时漏掉一个，它就留在原地 */
  readonly rootIds: number[];
  dispose(): void;
}
export const liveRoots = (roots: readonly (number | MountedBlock)[]): number[] =>
  roots.flatMap(r => (typeof r === 'number' ? r : r.rootIds));

function mkBlk(p: number, a: number, run: (mk: number) => { roots(): number[]; clean(): void }): MountedBlock {
  const mk = allocNodeSpan();
  kBatch.op(1, mk, 0, HIDE);
  kBatch.op(3, p, mk, a);
  let inner!: { roots(): number[]; clean(): void };
  const stop = rawEffectScope(() => (inner = run(mk)));
  return {
    get rootIds() { return [...inner.roots(), mk]; },
    dispose: () => (stop(), inner.clean(), kBatch.op(5, mk), releaseNodeSpan(mk)),
  };
}

export const mountConditionalBlock = (
  p: number,
  a: number,
  cond: () => boolean,
  pos: (p: number, a: number) => MountedBlock,
  neg?: (p: number, a: number) => MountedBlock,
): MountedBlock =>
  mkBlk(p, a, mk => {
    let br: boolean | null = null;
    let cur: MountedBlock | null = null;
    fx(() => {
      const v = !!cond();
      if (v !== br) detached(() => ((br = v), cur?.dispose(), (cur = v ? pos(p, mk) : neg ? neg(p, mk) : null)));
    });
    return { roots: () => cur?.rootIds ?? [], clean: () => cur?.dispose() };
  });

interface ForRow { blk: MountedBlock; item: unknown; at: number }

export const mountForBlock = <T>(
  p: number,
  a: number,
  list: () => readonly T[],
  keyFn: (it: T, i: number) => string | number,
  row: (it: T, i: number, p: number, a: number) => MountedBlock,
): MountedBlock =>
  mkBlk(p, a, mk => {
    let map = new Map<string | number, ForRow>(), order: ForRow[] = [];
    fx(() => {
      const arr = list() ?? [];
      detached(() => {
        const n = arr.length, next = new Map<string | number, ForRow | undefined>(), keys = new Array(n), rows = new Array<ForRow>(n);
        for (let i = 0; i < n; i++) next.set((keys[i] = keyFn(arr[i]!, i)), undefined);
        if (next.size !== n) throw new Error('v-for 的 key 有重复，没法分清哪一行是哪一行');
        for (const [k, r] of map) if (!next.has(k)) r.blk.dispose();
        let anchor = mk, last = Infinity; // 从后往前排：相对顺序没乱的不用动，只挪乱了的
        for (let i = n - 1; i >= 0; i--) {
          const it = arr[i]!, old = map.get(keys[i]), r = old ?? { blk: row(it, i, p, anchor), item: it, at: i };
          if (old) {
            if (old.at > last) for (const id of old.blk.rootIds) kBatch.op(3, p, id, anchor);
            else last = old.at;
            if (old.item !== it || old.at !== i) old.blk.update?.((old.item = it), i);
          }
          next.set(keys[i], r);
          rows[i] = r;
          anchor = r.blk.rootIds[0] ?? anchor;
        }
        rows.forEach((r, i) => { r.at = i; });
        map = next as Map<string | number, ForRow>;
        order = rows;
      });
    });
    return { roots: () => order.flatMap(r => r.blk.rootIds), clean: () => order.forEach(r => r.blk.dispose()) };
  });

export function connectKuawRuntimeBridge(b: ExternalKuawBridge | null): void {
  ext = b;
  eb = b?.batch;
  if (b) hookHost();
}
