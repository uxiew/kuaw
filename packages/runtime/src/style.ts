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
  width?: number; height?: number; minWidth?: number; minHeight?: number; maxWidth?: number;
  padding?: number; paddingX?: number; paddingY?: number; paddingLeft?: number; paddingRight?: number; paddingTop?: number; paddingBottom?: number;
  margin?: number; marginX?: number; marginY?: number; marginLeft?: number; marginRight?: number; marginTop?: number; marginBottom?: number;
  gap?: number;
  fontSize?: number;
  backgroundColor?: Color; color?: Color; borderColor?: Color;
  borderWidth?: number;
  borderRadius?: number;
}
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
interface Spec { flags: number; w: number; h: number; minW: number; minH: number; maxW: number; pad: number[]; mar: number[]; gap: number; font: number; bw: number; rad: number; bg: number | string; fg: number | string; line: number | string }
const blank = (): Spec => ({ flags: 0, w: 0, h: 0, minW: 0, minH: 0, maxW: 0, pad: [0, 0, 0, 0], mar: [0, 0, 0, 0], gap: 0, font: 0, bw: 0, rad: 0, bg: 0, fg: 'text', line: 'line' });

const warned = new Set<string>();
function warn(s: string) { if (!warned.has(s)) { warned.add(s); console.warn(`[kuaw] ${s}`); } }
/** 协议里这几样只有 8 位（内外边距、边框、圆角）或 16 位（间距、字号） */
function fit(v: number, max: number, what: string): number {
  if (!(v >= 0 && v <= max)) { warn(`${what} 只能是 0～${max}，写的是 ${v}`); return v > max ? max : 0; }
  return Math.round(v);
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
const edges = (a: number[], side: string, v: number) => { for (const i of SIDES[side]!) a[i] = v; };

const WORDS: Record<string, (s: Spec) => void> = {
  row: s => bits(s, 0, 1, 1), col: s => bits(s, 0, 1, 0), column: s => bits(s, 0, 1, 0), wrap: s => bits(s, 1, 1, 1), grow: s => bits(s, 2, 1, 1),
  bold: s => bits(s, 9, 1, 1), 'font-normal': s => bits(s, 9, 1, 0),
  'font-mono': s => bits(s, 13, 1, 1), mono: s => bits(s, 13, 1, 1), 'font-sans': s => bits(s, 13, 1, 0),
  ellipsis: s => bits(s, 10, 1, 1), truncate: s => bits(s, 10, 1, 1),
  'text-left': s => bits(s, 11, 2, 3), 'text-center': s => bits(s, 11, 2, 1), 'text-right': s => bits(s, 11, 2, 2),
  border: s => { s.bw = 1; },
};
for (const k of ['start', 'center', 'end', 'between', 'around', 'evenly'] as const) WORDS[`justify-${k}`] = s => bits(s, 3, 3, JUSTIFY[k]);
for (const k of ['start', 'center', 'end', 'stretch'] as const) WORDS[`items-${k}`] = s => bits(s, 6, 3, ALIGN[k]);
/** 解析一个原子类。带数字的都是像素：px-12 就是左右内边距 12 */
function atom(s: Spec, c: string) {
  const word = WORDS[c];
  if (word) return word(s);
  const i = c.startsWith('min-') || c.startsWith('max-') ? c.indexOf('-', 4) : c.indexOf('-'), k = c.slice(0, i), v = c.slice(i + 1), n = +v, num = i > 0 && v !== '' && !Number.isNaN(n);
  if (num) {
    const m = /^([pm])([xylrtb]?)$/.exec(k);
    if (m) return edges(m[1] === 'p' ? s.pad : s.mar, m[2]!, fit(n, 255, c));
    switch (k) {
      case 'w': s.w = size(n, c); return;
      case 'h': s.h = size(n, c); return;
      case 'min-w': s.minW = size(n, c); return;
      case 'min-h': s.minH = size(n, c); return;
      case 'max-w': s.maxW = size(n, c); return;
      case 'gap': s.gap = fit(n, 65535, c); return;
      case 'text': s.font = fit(n, 126, c); return;
      case 'border': s.bw = fit(n, 255, c); return;
      case 'rounded': s.rad = fit(n, 255, c); return;
    }
  } else if (i > 0 && v) {
    if (k === 'bg') { s.bg = color(v); return; }
    if (k === 'text') { s.fg = color(v); return; }
    if (k === 'border') { s.line = color(v); s.bw ||= 1; return; }
  }
  warn(`不认识的样式类 "${c}"`);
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
  padding: (s, v) => edges(s.pad, '', fit(px(v), 255, 'padding')), paddingX: (s, v) => edges(s.pad, 'x', fit(px(v), 255, 'paddingX')), paddingY: (s, v) => edges(s.pad, 'y', fit(px(v), 255, 'paddingY')),
  paddingLeft: (s, v) => edges(s.pad, 'l', fit(px(v), 255, 'paddingLeft')), paddingRight: (s, v) => edges(s.pad, 'r', fit(px(v), 255, 'paddingRight')), paddingTop: (s, v) => edges(s.pad, 't', fit(px(v), 255, 'paddingTop')), paddingBottom: (s, v) => edges(s.pad, 'b', fit(px(v), 255, 'paddingBottom')),
  margin: (s, v) => edges(s.mar, '', fit(px(v), 255, 'margin')), marginX: (s, v) => edges(s.mar, 'x', fit(px(v), 255, 'marginX')), marginY: (s, v) => edges(s.mar, 'y', fit(px(v), 255, 'marginY')),
  marginLeft: (s, v) => edges(s.mar, 'l', fit(px(v), 255, 'marginLeft')), marginRight: (s, v) => edges(s.mar, 'r', fit(px(v), 255, 'marginRight')), marginTop: (s, v) => edges(s.mar, 't', fit(px(v), 255, 'marginTop')), marginBottom: (s, v) => edges(s.mar, 'b', fit(px(v), 255, 'marginBottom')),
  gap: (s, v) => { s.gap = fit(px(v), 65535, 'gap'); }, fontSize: (s, v) => { s.font = fit(px(v), 126, 'fontSize'); },
  backgroundColor: (s, v) => { s.bg = color(v); }, color: (s, v) => { s.fg = color(v); }, borderColor: (s, v) => { s.line = color(v); s.bw ||= 1; },
  borderWidth: (s, v) => { s.bw = fit(px(v), 255, 'borderWidth'); }, borderRadius: (s, v) => { s.rad = fit(px(v), 255, 'borderRadius'); },
};

/** 一个样式的 12 个字（不含编号）。颜色按当前主题算 */
function encode(s: Spec): number[] {
  const four = (a: number[]) => (a[0]! | a[1]! << 8 | a[2]! << 16 | a[3]! << 24) >>> 0;
  return [(s.flags | s.bw << 16 | s.rad << 24) >>> 0, f(s.w), f(s.h), f(s.minW), f(s.minH), f(s.maxW), four(s.pad), four(s.mar), (s.gap | (s.font || 13) << 16) >>> 0, resolve(s.bg), resolve(s.fg), resolve(s.line)];
}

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
  const w = encode(spec), col = (c: number | string) => (typeof c === 'string' ? c : '');
  // token 名也算进内容：两个样式在浅色下恰好同色，深色下可能不同
  const key = `${w.join()}|${col(spec.bg)}|${col(spec.fg)}|${col(spec.line)}`, known = byKey.get(key);
  if (known) return known;
  const themed = [spec.bg, spec.fg, spec.line].some(c => typeof c === 'string'), e: Entry = { key, sid: reclaim(), spec, themed, refs: 0 };
  byKey.set(key, e);
  bySid[e.sid] = e;
  free.add(e);
  batch.words(OP.DEFSTYLE, [e.sid, ...w]);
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
  const spec = parseSpec(base, cls, style), w = encode(spec);
  const themed = [spec.bg, spec.fg, spec.line].some(c => typeof c === 'string');
  const sid = reclaim(), e: Entry = { key: '', sid, spec, themed, refs: 1, mutable: true };
  bySid[sid] = e;
  batch.words(OP.DEFSTYLE, [sid, ...w]);
  return sid;
}
/** 原地覆写已分配的可变样式槽位，C 端 flush_redo 自动重排并重绘所有引用该 sid 的节点 */
export function updateMutableSid(sid: number, base: string, cls?: string | null, style?: StyleProps | null) {
  const e = bySid[sid];
  if (!e?.mutable) return;
  const spec = parseSpec(base, cls, style), w = encode(spec);
  e.spec = spec;
  e.themed = [spec.bg, spec.fg, spec.line].some(c => typeof c === 'string');
  batch.words(OP.DEFSTYLE, [sid, ...w]);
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
/** 对已有编号重发颜色，C 端会找出用到它们的节点重画 */
function retheme() {
  for (const e of bySid) {
    if (!e?.themed) continue;
    const w = encode(e.spec);
    if (!e.mutable) {
      byKey.delete(e.key);
      e.key = `${w.join()}|${[e.spec.bg, e.spec.fg, e.spec.line].map(c => (typeof c === 'string' ? c : '')).join('|')}`;
      byKey.set(e.key, e);
    }
    batch.words(OP.DEFSTYLE, [e.sid, ...w]);
  }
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
