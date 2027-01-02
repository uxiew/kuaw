// 样式：原子类字符串、类型化对象 → KStyle 的 12 个字 → 16 位编号。
// 内容相同的样式只分配一个编号、只发一次；颜色写成 token 的，换主题时对同一个编号重发，不用重建组件树。
import { batch, f, KIND, KSPAN, OP } from './protocol.ts';

export type Token = 'text' | 'muted' | 'surface' | 'panel' | 'control' | 'field' | 'line' | 'accent' | 'select' | (string & {});
/** `#rgb`、`#rrggbb`、`#rrggbbaa`，或主题 token 名 */
export type Color = `#${string}` | Token;
export interface StyleProps {
  flexDirection?: 'row' | 'column';
  flexWrap?: 'wrap' | 'nowrap';
  flexGrow?: number | boolean;
  justifyContent?: keyof typeof JUSTIFY;
  alignItems?: keyof typeof ALIGN;
  fontWeight?: 'bold' | 'normal';
  fontFamily?: 'sans' | 'mono' | 'monospace';
  textOverflow?: 'ellipsis' | 'clip';
  textAlign?: 'left' | 'center' | 'right';
  width?: number; height?: number; minWidth?: number; minHeight?: number; maxWidth?: number; maxHeight?: number;
  /** 宽 / 高。`1.5`，或 `'16/9'` */
  aspectRatio?: number | string;
  padding?: number; paddingX?: number; paddingY?: number; paddingLeft?: number; paddingRight?: number; paddingTop?: number; paddingBottom?: number;
  margin?: number; marginX?: number; marginY?: number; marginLeft?: number; marginRight?: number; marginTop?: number; marginBottom?: number;
  gap?: number;
  fontSize?: number;
  backgroundColor?: Color; color?: Color; borderColor?: Color;
  borderWidth?: number; borderLeftWidth?: number; borderRightWidth?: number; borderTopWidth?: number; borderBottomWidth?: number;
  borderRadius?: number; borderTopLeftRadius?: number; borderTopRightRadius?: number; borderBottomRightRadius?: number; borderBottomLeftRadius?: number;
  boxShadow?: Shadow | null;
  /** absolute：不参与排版，按 left / right / top / bottom 摆在父节点里 */
  position?: 'absolute' | 'relative';
  left?: number; right?: number; top?: number; bottom?: number;
  /** 兄弟之间谁盖着谁，-32768～32767，没写是 0 */
  zIndex?: number;
}
export interface Shadow { x?: number; y?: number; /** 模糊半径，0～256 */ blur?: number; color?: Color }
/** 标签自带的样子，全用主题 token，class 和 style 可以覆盖 */
export const TAG_STYLE: Record<number, string> = { [KIND.BUTTON]: 'bg-control border-1 border-line rounded-5', [KIND.INPUT]: 'bg-field border-1 border-line rounded-5' };
const JUSTIFY = { 'flex-start': 0, start: 0, center: 1, 'flex-end': 2, end: 2, 'space-between': 3, between: 3, 'space-around': 4, around: 4, 'space-evenly': 5, evenly: 5 };
const ALIGN = { stretch: 0, 'flex-start': 1, start: 1, center: 2, 'flex-end': 3, end: 3 };
const TEXT_ALIGN = { center: 1, right: 2, left: 3 } as const;

/** 主题。内置 token 有默认值，可以覆盖，也可以加自己的 */
export type Theme = Record<string, `#${string}`>;
const themes: Record<string, Theme> = {
  light: { text: '#0f172a', muted: '#64748b', surface: '#f8fafc', panel: '#ffffff', control: '#f1f5f9', field: '#ffffff', line: '#e2e8f0', accent: '#2563eb', select: '#dbeafe' },
  dark: { text: '#f1f5f9', muted: '#94a3b8', surface: '#0f172a', panel: '#1e293b', control: '#334155', field: '#0b1120', line: '#334155', accent: '#60a5fa', select: '#1e3a5f' },
};
let current = 'light';

// 布局 9 个字 + 3 个颜色。颜色是数字（定值）或 token 名（随主题变）；0 表示透明
// pad、mar、bw、pos 按左右上下，rad 按左上、右上、右下、左下。more 里是 12 个字放不下的，用到才有
interface Spec { flags: number; w: number; h: number; minW: number; minH: number; maxW: number; pad: number[]; mar: number[]; gap: number; font: number; bw: number[]; rad: number[]; bg: number | string; fg: number | string; line: number | string; more?: More }
interface More { maxH?: number; aspect?: number; z?: number; shadow?: [number, number, number, number | string]; pos?: number[]; abs?: boolean }
const blank = (): Spec => ({ flags: 0, w: 0, h: 0, minW: 0, minH: 0, maxW: 0, pad: [0, 0, 0, 0], mar: [0, 0, 0, 0], gap: 0, font: 0, bw: [0, 0, 0, 0], rad: [0, 0, 0, 0], bg: 0, fg: 'text', line: 'line' });
const more = (s: Spec): More => (s.more ??= {});

const warned = new Set<string>();
let sink: ((s: string) => void) | null = null;
function warn(s: string) { if (sink) return sink(s); if (!warned.has(s)) { warned.add(s); console.warn(`[kuaw] ${s}`); } }
/** 协议里这几样只有 8 位（边框、圆角）或 16 位（间距、字号） */
function fit(v: number, max: number, what: string): number {
  if (!(v >= 0 && v <= max)) { warn(`${what} 只能是 0～${max}，写的是 ${v}`); return v > max ? max : 0; }
  return Math.round(v);
}
/** 内外边距和绝对定位的偏移：取整，外边距和偏移可以是负数 */
function dist(v: number, what: string, neg = false): number { if (Math.abs(v) <= 1e6 && (neg || v >= 0)) return Math.round(v); warn(`${what} 不能是 ${v}`); return 0; }
function ratio(v: number | string, what: string): number {
  const [a, b = '1'] = String(v).split('/'), r = +a! / +b;
  if (r > 0 && r <= 1e6) return r;
  warn(`${what} 要写成大于 0 的数，或者 16/9 这样的比`);
  return 0;
}
function size(v: number, what: string): number { if (v >= 0 && v <= 1e6) return v; warn(`${what} 不能是 ${v}`); return 0; }
function color(v: string): number | string {
  if (v[0] !== '#') return v === 'transparent' ? 0 : v;
  let h = v.slice(1);
  if (h.length === 3) h = h[0]! + h[0] + h[1] + h[1] + h[2] + h[2];
  if (h.length === 6) h += 'ff';
  if (!/^[\da-f]{8}$/i.test(h)) { warn(`颜色写错了：${v}`); return 0xff00ffff; }
  return parseInt(h, 16);
}
function resolve(c: number | string): number {
  if (typeof c === 'number') return c;
  const v = themes[current]?.[c] ?? themes.light![c];
  if (!v) { warn(`主题里没有颜色 ${c}`); return 0xff00ffff; }
  return color(v) as number;
}
/** 颜色写法 → RGBA 数值，token 按当前主题算 */
export const colorOf = (c: Color | number): number => (typeof c === 'number' ? c : resolve(color(c)));
/** 某个样式编号现在的底色 */
export const bgOf = (sid: number): number => resolve(bySid[sid]?.spec.bg ?? 0);
const bits = (s: Spec, at: number, width: number, v: number) => { s.flags = (s.flags & ~(((1 << width) - 1) << at)) | (v << at); };
const SIDES: Record<string, number[]> = { '': [0, 1, 2, 3], x: [0, 1], y: [2, 3], l: [0], r: [1], t: [2], b: [3] };
const CORNERS: Record<string, number[]> = { t: [0, 1], r: [1, 2], b: [2, 3], l: [0, 3], tl: [0], tr: [1], br: [2], bl: [3] };
const thin = (s: Spec) => { if (!s.bw.some(Boolean)) s.bw = [1, 1, 1, 1]; }; // 只写了边框颜色，就当是 1 像素
const place = (s: Spec, side: string, v: number) => { edges(more(s).pos ??= [NaN, NaN, NaN, NaN], side, v); };
const SHADOWS = { '-sm': [1, 2, 0x0d], '': [1, 3, 0x1a], '-md': [4, 6, 0x1a], '-lg': [10, 15, 0x1a], '-xl': [20, 25, 0x1a], '-2xl': [25, 50, 0x40] } as const; // 下移、模糊、黑色的浓度
const edges = (a: number[], side: string, v: number) => { for (const i of SIDES[side]!) a[i] = v; };

const WORDS: Record<string, (s: Spec) => void> = {
  row: s => bits(s, 0, 1, 1), col: s => bits(s, 0, 1, 0), column: s => bits(s, 0, 1, 0), wrap: s => bits(s, 1, 1, 1), grow: s => bits(s, 2, 1, 1),
  bold: s => bits(s, 9, 1, 1), 'font-normal': s => bits(s, 9, 1, 0),
  'font-mono': s => bits(s, 13, 1, 1), mono: s => bits(s, 13, 1, 1), 'font-sans': s => bits(s, 13, 1, 0),
  ellipsis: s => bits(s, 10, 1, 1), truncate: s => bits(s, 10, 1, 1),
  'text-left': s => bits(s, 11, 2, 3), 'text-center': s => bits(s, 11, 2, 1), 'text-right': s => bits(s, 11, 2, 2),
  border: s => { s.bw = [1, 1, 1, 1]; }, absolute: s => { more(s).abs = true; }, relative: s => { more(s).abs = false; }, 'shadow-none': s => { delete more(s).shadow; },
};
for (const [k, [y, blur, a]] of Object.entries(SHADOWS)) WORDS[`shadow${k}`] = s => { more(s).shadow = [0, y, blur, a]; };
for (const k of ['start', 'center', 'end', 'between', 'around', 'evenly'] as const) WORDS[`justify-${k}`] = s => bits(s, 3, 3, JUSTIFY[k]);
for (const k of ['start', 'center', 'end', 'stretch'] as const) WORDS[`items-${k}`] = s => bits(s, 6, 3, ALIGN[k]);
/** 可以是负数的那几样 */
function offset(s: Spec, k: string, n: number, what: string): void {
  if (k === 'z') { if (n >= -32768 && n <= 32767) more(s).z = Math.round(n); else warn(`${what} 超出 -32768～32767`); return; }
  const v = dist(n, what, true);
  if (k[0] === 'm') return edges(s.mar, k.slice(1), v);
  place(s, k === 'inset' ? '' : k[0]!, v);
}
/** 解析一个原子类。带数字的都是像素：px-12 就是左右内边距 12 */
function atom(s: Spec, c: string) {
  const word = WORDS[c];
  if (word) return word(s);
  const part = /^(border|rounded)-([xylrtb]|[tb][lr])(?:-(\d+(?:\.\d+)?))?$/.exec(c); // border-b、border-t-2、rounded-tl-8
  if (part) {
    const [, what, at, v] = part, to = (what === 'border' ? SIDES : CORNERS)[at!];
    if (to && (v || what === 'border')) { for (const i of to) s[what === 'border' ? 'bw' : 'rad'][i] = fit(+(v ?? 1), 255, c); return; }
  }
  if (c[0] === '-') { // -mt-8、-top-4、-z-1
    const neg = /^-(m[xylrtb]?|z|left|right|top|bottom|inset)-(\d+(?:\.\d+)?)$/.exec(c);
    if (neg) return offset(s, neg[1]!, -neg[2]!, c);
  }
  const i = c.startsWith('min-') || c.startsWith('max-') ? c.indexOf('-', 4) : c.indexOf('-'), k = c.slice(0, i), v = c.slice(i + 1), n = +v, num = i > 0 && v !== '' && !Number.isNaN(n);
  if (num) {
    const m = /^([pm])([xylrtb]?)$/.exec(k);
    if (m) return edges(m[1] === 'p' ? s.pad : s.mar, m[2]!, dist(n, c));
    switch (k) {
      case 'w': s.w = size(n, c); return;
      case 'h': s.h = size(n, c); return;
      case 'min-w': s.minW = size(n, c); return;
      case 'min-h': s.minH = size(n, c); return;
      case 'max-w': s.maxW = size(n, c); return;
      case 'max-h': more(s).maxH = size(n, c); return;
      case 'aspect': more(s).aspect = ratio(n, c); return;
      case 'z': case 'left': case 'right': case 'top': case 'bottom': case 'inset': return offset(s, k, n, c);
      case 'gap': s.gap = fit(n, 65535, c); return;
      case 'text': s.font = fit(n, 126, c); return;
      case 'border': edges(s.bw, '', fit(n, 255, c)); return;
      case 'rounded': edges(s.rad, '', fit(n, 255, c)); return;
    }
  } else if (i > 0 && v) {
    if (k === 'bg') { s.bg = color(v); return; }
    if (k === 'text') { s.fg = color(v); return; }
    if (k === 'border') { s.line = color(v); thin(s); return; }
    if (k === 'aspect') { more(s).aspect = ratio(v, c); return; }
  }
  warn(`不认识的样式类 "${c}"`);
}
/** 这个样式类有没有写错，写错了返回说明。给编译器用：不等那块界面显示出来就能发现。规则就是运行时这一份，不会两边对不上 */
export function classProblem(c: string): string | undefined {
  let bad: string | undefined;
  sink = s => { bad ??= s; };
  try { atom(blank(), c); } finally { sink = null; }
  return bad;
}
const px = (v: unknown) => (typeof v === 'string' ? parseFloat(v) : (v as number)); // 模板里写 style="width: 10px" 时拿到的是字符串
const PROPS: { [K in keyof Required<StyleProps>]: (s: Spec, v: never) => void } = {
  flexDirection: (s, v: string) => bits(s, 0, 1, v === 'row' ? 1 : 0),
  flexWrap: (s, v: string) => bits(s, 1, 1, v === 'wrap' ? 1 : 0),
  flexGrow: (s, v: unknown) => bits(s, 2, 1, Number(v) ? 1 : 0),
  justifyContent: (s, v: keyof typeof JUSTIFY) => bits(s, 3, 3, JUSTIFY[v] ?? 0),
  alignItems: (s, v: keyof typeof ALIGN) => bits(s, 6, 3, ALIGN[v] ?? 0),
  fontWeight: (s, v: string) => bits(s, 9, 1, v === 'bold' ? 1 : 0),
  fontFamily: (s, v: string) => bits(s, 13, 1, v === 'mono' || v === 'monospace' ? 1 : 0),
  textOverflow: (s, v: string) => bits(s, 10, 1, v === 'ellipsis' ? 1 : 0),
  textAlign: (s, v: keyof typeof TEXT_ALIGN) => bits(s, 11, 2, TEXT_ALIGN[v] ?? 0),
  width: (s, v) => { s.w = size(px(v), 'width'); }, height: (s, v) => { s.h = size(px(v), 'height'); },
  minWidth: (s, v) => { s.minW = size(px(v), 'minWidth'); }, minHeight: (s, v) => { s.minH = size(px(v), 'minHeight'); }, maxWidth: (s, v) => { s.maxW = size(px(v), 'maxWidth'); },
  maxHeight: (s, v) => { more(s).maxH = size(px(v), 'maxHeight'); }, aspectRatio: (s, v: number | string) => { more(s).aspect = ratio(v, 'aspectRatio'); },
  padding: (s, v) => edges(s.pad, '', dist(px(v), 'padding')), paddingX: (s, v) => edges(s.pad, 'x', dist(px(v), 'paddingX')), paddingY: (s, v) => edges(s.pad, 'y', dist(px(v), 'paddingY')),
  paddingLeft: (s, v) => edges(s.pad, 'l', dist(px(v), 'paddingLeft')), paddingRight: (s, v) => edges(s.pad, 'r', dist(px(v), 'paddingRight')), paddingTop: (s, v) => edges(s.pad, 't', dist(px(v), 'paddingTop')), paddingBottom: (s, v) => edges(s.pad, 'b', dist(px(v), 'paddingBottom')),
  margin: (s, v) => offset(s, 'm', px(v), 'margin'), marginX: (s, v) => offset(s, 'mx', px(v), 'marginX'), marginY: (s, v) => offset(s, 'my', px(v), 'marginY'),
  marginLeft: (s, v) => offset(s, 'ml', px(v), 'marginLeft'), marginRight: (s, v) => offset(s, 'mr', px(v), 'marginRight'), marginTop: (s, v) => offset(s, 'mt', px(v), 'marginTop'), marginBottom: (s, v) => offset(s, 'mb', px(v), 'marginBottom'),
  position: (s, v: string) => { more(s).abs = v === 'absolute'; }, zIndex: (s, v) => offset(s, 'z', px(v), 'zIndex'),
  left: (s, v) => offset(s, 'left', px(v), 'left'), right: (s, v) => offset(s, 'right', px(v), 'right'), top: (s, v) => offset(s, 'top', px(v), 'top'), bottom: (s, v) => offset(s, 'bottom', px(v), 'bottom'),
  boxShadow: (s, v: Shadow) => { more(s).shadow = [dist(v.x ?? 0, 'boxShadow.x', true), dist(v.y ?? 0, 'boxShadow.y', true), fit(v.blur ?? 0, 256, 'boxShadow.blur'), v.color === undefined ? 0x40 : color(v.color)]; },
  gap: (s, v) => { s.gap = fit(px(v), 65535, 'gap'); }, fontSize: (s, v) => { s.font = fit(px(v), 126, 'fontSize'); },
  backgroundColor: (s, v) => { s.bg = color(v); }, color: (s, v) => { s.fg = color(v); }, borderColor: (s, v) => { s.line = color(v); thin(s); },
  borderWidth: (s, v) => edges(s.bw, '', fit(px(v), 255, 'borderWidth')), borderRadius: (s, v) => edges(s.rad, '', fit(px(v), 255, 'borderRadius')),
  borderLeftWidth: (s, v) => { s.bw[0] = fit(px(v), 255, 'borderLeftWidth'); }, borderRightWidth: (s, v) => { s.bw[1] = fit(px(v), 255, 'borderRightWidth'); }, borderTopWidth: (s, v) => { s.bw[2] = fit(px(v), 255, 'borderTopWidth'); }, borderBottomWidth: (s, v) => { s.bw[3] = fit(px(v), 255, 'borderBottomWidth'); },
  borderTopLeftRadius: (s, v) => { s.rad[0] = fit(px(v), 255, 'borderTopLeftRadius'); }, borderTopRightRadius: (s, v) => { s.rad[1] = fit(px(v), 255, 'borderTopRightRadius'); }, borderBottomRightRadius: (s, v) => { s.rad[2] = fit(px(v), 255, 'borderBottomRightRadius'); }, borderBottomLeftRadius: (s, v) => { s.rad[3] = fit(px(v), 255, 'borderBottomLeftRadius'); },
};

const same = (a: number[]) => a[0] === a[1] && a[1] === a[2] && a[2] === a[3];
/** 一个样式的 12 个字（不含编号）。颜色按当前主题算 */
function encode(s: Spec): number[] {
  const four = (a: number[]) => { const [l, r, t, b] = a.map(v => Math.min(255, Math.max(0, v))); return (l! | r! << 8 | t! << 16 | b! << 24) >>> 0; };
  const one = (a: number[]) => (same(a) ? a[0]! : 0); // 四边不一样的放 more 里
  return [(s.flags | one(s.bw) << 16 | one(s.rad) << 24) >>> 0, f(s.w), f(s.h), f(s.minW), f(s.minH), f(s.maxW), four(s.pad), four(s.mar), (s.gap | (s.font || 13) << 16) >>> 0, resolve(s.bg), resolve(s.fg), resolve(s.line)];
}
/** 12 个字放不下的那些：掩码加数值，顺序见 kuaw.h 的 KX_*。绝大多数样式没有，返回 null */
function encodeMore(s: Spec): number[] | null {
  const e = s.more ?? {}, w = [0], add = (bit: number, v: number[]) => { w[0]! |= bit; w.push(...v); }, wide = (a: number[]) => a.some(v => v < 0 || v > 255);
  if (e.maxH) add(1, [f(e.maxH)]);
  if (e.aspect) add(2, [f(e.aspect)]);
  if (e.z) add(4, [e.z >>> 0]);
  if (e.shadow) add(8, [f(e.shadow[0]), f(e.shadow[1]), f(e.shadow[2]), resolve(e.shadow[3])]);
  if (!same(s.bw)) add(16, s.bw.map(f));
  if (!same(s.rad)) add(32, s.rad.map(f));
  if (wide(s.pad)) add(64, s.pad.map(f));
  if (wide(s.mar)) add(128, s.mar.map(f));
  if (e.pos) add(256, e.pos.map(f));
  if (e.abs) w[0]! |= 512;
  return w[0] ? w : null;
}
function define(sid: number, w: number[], x: number[] | null) {
  batch.words(OP.DEFSTYLE, [sid, ...w]);
  if (x) batch.words(OP.STYLE_MORE, [sid, ...x]);
}
/** 随主题变的颜色。token 名也算进内容：两个样式在浅色下恰好同色，深色下可能不同 */
const tokens = (s: Spec) => [s.bg, s.fg, s.line, s.more?.shadow?.[3] ?? 0].map(c => (typeof c === 'string' ? c : ''));
const keyOf = (s: Spec, w: number[], x: number[] | null) => `${w.join()}|${x ? x.join() : ''}|${tokens(s).join('|')}`;

interface Entry { key: string; sid: number; spec: Spec; themed: boolean; refs: number; mutable?: boolean }
const byKey = new Map<string, Entry>(), bySid: (Entry | undefined)[] = [], cache = new Map<string, Entry>();
/** 没人用的，按空下来的先后排 */
const free = new Set<Entry>();
/** 编号发到这么多之后，优先回收没人用的，免得逐帧变化的样式（拖动、动画）把 65535 个编号用光 */
const SOFT = 1024;
function ensureZeroSid() {
  if (!bySid.length) { byKey.clear(); intern(blank()); hold(0); } // 0 号是默认样式：没写样式的节点用它
}
function parseSpec(base: string, cls?: string | null, style?: StyleProps | null): Spec {
  const s = blank(), name = `${base} ${cls ?? ''}`;
  for (const c of name.split(/\s+/)) if (c) atom(s, c);
  if (style) for (const k in style) {
    const v = style[k as keyof StyleProps], set = PROPS[k as keyof StyleProps] as ((s: Spec, v: unknown) => void) | undefined;
    if (v == null) continue;
    if (set) set(s, v); else warn(`不支持的样式属性 ${k}`);
  }
  return s;
}
function reclaim(): number {
  const e = bySid.length >= SOFT ? free.values().next().value : undefined;
  if (e) {
    const sid = e.sid;
    free.delete(e);
    if (!e.mutable && e.key) byKey.delete(e.key);
    e.sid = -1;
    return sid;
  }
  if (bySid.length > 65535) throw Error('同时在用的样式超过 65535 个');
  return bySid.length;
}
function intern(spec: Spec): Entry {
  const w = encode(spec), x = encodeMore(spec), key = keyOf(spec, w, x), known = byKey.get(key);
  if (known) return known;
  const themed = tokens(spec).some(Boolean), e: Entry = { key, sid: reclaim(), spec, themed, refs: 0 };
  byKey.set(key, e);
  bySid[e.sid] = e;
  free.add(e);
  define(e.sid, w, x);
  return e;
}
/** 样式 → 编号。base 是标签自带的默认样式，会被 cls、style 覆盖 */
export function sidOf(base: string, cls?: string | null, style?: StyleProps | null): number {
  ensureZeroSid();
  const name = `${base} ${cls ?? ''}`, hit = style ? undefined : cache.get(name);
  if (hit && hit.sid >= 0) return hit.sid;
  const s = parseSpec(base, cls, style);
  const e = intern(s);
  if (!style) { if (cache.size > 8192) cache.clear(); cache.set(name, e); }
  return e.sid;
}
/** 分配独占可变样式槽位（如 VirtualTable 120Hz 实时列宽拖拽）：原地 OP.DEFSTYLE 更新，0 新蓝图、0 样式泄漏、0 行数据重传 */
export function allocMutableSid(base: string, cls?: string | null, style?: StyleProps | null): number {
  ensureZeroSid();
  const spec = parseSpec(base, cls, style), themed = tokens(spec).some(Boolean);
  const sid = reclaim(), e: Entry = { key: '', sid, spec, themed, refs: 1, mutable: true };
  bySid[sid] = e;
  define(sid, encode(spec), encodeMore(spec));
  return sid;
}
/** 原地覆写已分配的可变样式槽位，C 端 flush_redo 自动重排并重绘所有引用该 sid 的节点 */
export function updateMutableSid(sid: number, base: string, cls?: string | null, style?: StyleProps | null) {
  const e = bySid[sid];
  if (!e?.mutable) return;
  const spec = parseSpec(base, cls, style);
  e.spec = spec;
  e.themed = tokens(spec).some(Boolean);
  define(sid, encode(spec), encodeMore(spec));
}
export function freeMutableSid(sid: number) {
  const e = bySid[sid];
  if (e?.mutable && e.refs > 0 && !--e.refs) free.add(e);
}
/** 记着谁在用这个编号，没人用的才能回收。拿到编号要马上 hold，否则下一个新样式可能把它回收掉。
 *  蓝图和数据表引用的样式只 hold 不 drop，因为 C 端一直留着编号 */
export function hold(sid: number): number { const e = bySid[sid]!; if (!e.refs++) free.delete(e); return sid; }
export function drop(sid: number) { const e = bySid[sid]!; if (!--e.refs) free.add(e); }

export function defineTheme(name: string, theme: Theme) { themes[name] = { ...themes[name], ...theme }; if (name === current) retheme(); }
export function setTheme(name: string) {
  if (!themes[name]) throw Error(`没有叫 ${name} 的主题`);
  if (name === current) return;
  current = name;
  retheme();
}
export const currentTheme = () => current;
/** 当前主题里一个 token 的颜色。给不走这里的样式用（kuav 组件的样式是提前编好的），没有这个 token 就返回 undefined */
export const themeColor = (token: string): string | undefined => themes[current]?.[token];
const themeWatchers = new Set<() => void>();
/** 换主题、改 token 之后都会叫。返回取消函数 */
export function onThemeChange(fn: () => void): () => void { themeWatchers.add(fn); return () => { themeWatchers.delete(fn); }; }
/** 对已有编号重发颜色，C 端会找出用到它们的节点重画 */
function retheme() {
  for (const e of bySid) {
    if (!e?.themed) continue;
    const w = encode(e.spec), x = encodeMore(e.spec);
    if (!e.mutable) {
      byKey.delete(e.key);
      e.key = keyOf(e.spec, w, x);
      byKey.set(e.key, e);
    }
    define(e.sid, w, x);
  }
  for (const fn of themeWatchers) fn();
}
export const styleStats = () => ({ total: bySid.length, idle: free.size });

/** 内联富文本 <Span> 的显式覆盖属性集合（未显式指定的字段继承外层文本样式） */
export interface SpanPatch {
  fg?: number | string;
  bg?: number | string;
  bold?: boolean;
  mono?: boolean;
}
export interface SpanShorthand {
  class?: string | null;
  style?: StyleProps | null;
  color?: Color;
  backgroundColor?: Color;
  bold?: boolean;
  mono?: boolean;
}
/** 从 <Span> 的 class / style / 简写属性提取显式覆盖项，不把 blank().fg 默认值误算为覆盖 */
export function extractSpanPatch(src: SpanShorthand): SpanPatch {
  const p: SpanPatch = {};
  if (src.class) {
    const dummy = blank();
    for (const c of src.class.split(/\s+/)) {
      if (!c) continue;
      if (c === 'bold') { p.bold = true; continue; }
      if (c === 'font-normal') { p.bold = false; continue; }
      if (c === 'font-mono' || c === 'mono') { p.mono = true; continue; }
      if (c === 'font-sans') { p.mono = false; continue; }
      if (c.startsWith('bg-') && c.length > 3) { p.bg = color(c.slice(3)); continue; }
      if (c.startsWith('text-') && c.length > 5) {
        const v = c.slice(5);
        if (v !== 'left' && v !== 'center' && v !== 'right' && Number.isNaN(+v)) { p.fg = color(v); continue; }
      }
      atom(dummy, c);
    }
  }
  if (src.style) {
    if (src.style.color != null) p.fg = color(src.style.color);
    if (src.style.backgroundColor != null) p.bg = color(src.style.backgroundColor);
    if (src.style.fontWeight != null) p.bold = src.style.fontWeight === 'bold';
    if (src.style.fontFamily != null) p.mono = src.style.fontFamily === 'mono' || src.style.fontFamily === 'monospace';
  }
  if (src.color != null) p.fg = color(src.color);
  if (src.backgroundColor != null) p.bg = color(src.backgroundColor);
  if (src.bold !== undefined) p.bold = !!src.bold;
  if (src.mono !== undefined) p.mono = !!src.mono;
  return p;
}
export function mergeSpanPatch(base: SpanPatch | null | undefined, over: SpanPatch | undefined): SpanPatch | null {
  if (!over || (over.fg === undefined && over.bg === undefined && over.bold === undefined && over.mono === undefined)) {
    return base ? { ...base } : null;
  }
  return base
    ? {
        fg: over.fg !== undefined ? over.fg : base.fg,
        bg: over.bg !== undefined ? over.bg : base.bg,
        bold: over.bold !== undefined ? over.bold : base.bold,
        mono: over.mono !== undefined ? over.mono : base.mono,
      }
    : { ...over };
}
/** 将 SpanPatch 驻留到全局样式表并返回 { sid, mask }，自动享受 setTheme 零重绘颜色热切与引用计数回收 */
export function internSpanPatch(p: SpanPatch): { sid: number; mask: number } {
  ensureZeroSid();
  let mask = 0;
  const s = blank();
  if (p.fg !== undefined) { s.fg = p.fg; mask |= KSPAN.FG; }
  if (p.bg !== undefined) { s.bg = p.bg; mask |= KSPAN.BG; }
  if (p.bold !== undefined) { bits(s, 9, 1, p.bold ? 1 : 0); mask |= KSPAN.BOLD; }
  if (p.mono !== undefined) { bits(s, 13, 1, p.mono ? 1 : 0); mask |= KSPAN.MONO; }
  if (!mask) return { sid: 0, mask: 0 };
  return { sid: intern(s).sid, mask };
}
