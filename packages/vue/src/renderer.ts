// 官方 @vue/runtime-core 的 createRenderer 适配器。
//
// Vue 要求能问"父节点是谁、下一个兄弟是谁"，C 端在另一个线程问不了，所以 JS 侧留一棵影子树。
// 影子节点的 id 为 0 表示它没有对应的原生节点：v-if 的注释、v-for 的首尾锚点、<Text> 和 <Button> 里的文字片段。
// 后者很要紧：.tsx 里写 <Text>共 {n} 条</Text> 会产生三段文字，C 端不允许文字节点有子节点，
// 所以在这里拼成一整段，只发一条 OP_TEXT。
import { createRenderer, normalizeClass, normalizeStyle, type App, type Component, type ObjectDirective, type VNode } from '@vue/runtime-core';
import { ACK_FORCE, alloc, APP_OP, AX_ROLE, batch, blurField, bytesToBase64, CMD, dispatchAnimDone, dispatchAppMenuFromNative, dispatchExtEventFromNative, dispatchHttpStream, dispatchLifecycleFromNative, dispatchSystemGlobalKey, dispatchTrayEvent, dispatchLaunchFromNative, dispatchWsFromNative, drop, dropAnimation, encodeRichSpans, ensureBlueprint, EV, extractSpanPatch, f, FLAG, focusNode, hold, IMG_FIT, KIND, KMOD, MAX_RICH_TEXT_CHARS, measureNode, OP, release, resolveCmdReply, ROOT, sidOf, spanRangesToRaw, staticBlueprint, SVG_MODE, TAG_STYLE, truncateRichText, WIN_EV, type Color, type NodeRect, type RawPatchSpan, type SpanPatch, type SpanRange, type BlueprintSlot, type StaticBlueprint, type StyleProps } from '@kuaw/runtime';
import { dispatchFileDropFromNative, resetFileDropState } from './drop.ts';
import { dispatchGlobalKey, type KeyEvent } from './hotkeys.ts';
import type { PointerModifiers } from './primitives.ts';
import type { Motion } from './transition.ts';
import { updateViewportFromNative } from './viewport.ts';

type Handler = ((...a: any[]) => void) | ((...a: any[]) => void)[];
interface SvgState {
  src: string;
  vw: number;
  vh: number;
  sw: number;
  fill?: boolean;
  stroke?: boolean;
  evenOdd?: boolean;
}
interface ImgState {
  src: string;
  fit: number;
  iw: number;
  ih: number;
  sentSrc?: string;
  sentFit?: number;
  sentIw?: number;
  sentIh?: number;
}
interface WinState { title: string; width: number; height: number; minWidth: number; minHeight: number }
interface AriaState {
  role: number;
  label?: string;
  alt?: string;
  hidden: boolean;
  sentRole?: number;
  sentLabel?: string;
}
export interface HostNode {
  id: number;
  /** 占几个连续编号。静态蓝图的一整棵子树只有根有影子节点，编号却占了 id～id+span-1，卸载时要整段还 */
  span: number;
  kind: number;
  parent: HostNode | null; prev: HostNode | null; next: HostNode | null; first: HostNode | null; last: HostNode | null;
  tag: string;
  sid: number;
  hsid: number;
  psid: number;
  flags: number;
  cls: string | null;
  style: StyleProps | null;
  hcls: string | null;
  hstyle: StyleProps | null;
  acls: string | null;
  astyle: StyleProps | null;
  /** 文字节点、文字片段、按钮自己的文字 */
  str: string;
  /** 已经发给 C 的文字或输入框内容 */
  sent: string | undefined;
  /** 已经发给 C 的输入框占位提示语 */
  hint: string | undefined;
  /** 输入框：见过的最新编辑版本号 */
  seq: number;
  on: Record<string, Handler | null | undefined> | null;
  total?: number;
  row?: number;
  svg?: SvgState;
  img?: ImgState;
  win?: WinState;
  aria?: AriaState;
  bp?: StaticBlueprint;
  /** 蓝图各动态文字槽当前的内容 */
  bpSlots?: readonly BlueprintSlot[];
  /** 每个样式槽此刻用着的样式编号 */
  bpSids?: number[];
  /** 正在播的动画，和动画开始前的大小 */
  motion?: Motion;
  size?: { width: number; height: number };
  /** 数据驱动富文本属性（<RichText :text :spans :max-chars>）与 <Span> 影子属性 */
  propText?: string;
  propSpans?: readonly SpanRange[];
  maxChars?: number;
  spanColor?: Color;
  spanBg?: Color;
  spanBold?: boolean;
  spanMono?: boolean;
  spanPatch?: SpanPatch;
  spanSig?: string;
  spanSids?: number[];
  focus(): Promise<boolean>;
  blur(): Promise<boolean>;
  measure(): Promise<NodeRect | null>;
}
const STR = -1, SPAN = -2;
const TAGS: Record<string, number> = {
  view: KIND.BOX, text: KIND.TEXT, richtext: KIND.TEXT, span: SPAN, button: KIND.BUTTON, input: KIND.INPUT, vlist: KIND.VLIST, scroll: KIND.SCROLL, split: KIND.SPLIT, svg: KIND.SVG,
  image: KIND.IMAGE, img: KIND.IMAGE, surface: KIND.SURFACE, window: KIND.WINDOW,
  View: KIND.BOX, Text: KIND.TEXT, RichText: KIND.TEXT, Span: SPAN, Button: KIND.BUTTON, Input: KIND.INPUT, ScrollView: KIND.SCROLL, Svg: KIND.SVG, Image: KIND.IMAGE,
};
const leaf = (n: HostNode | null) => !!n && (n.kind === KIND.TEXT || n.kind === KIND.BUTTON);
const inlineBox = (n: HostNode | null) => !!n && (n.kind === KIND.TEXT || n.kind === KIND.BUTTON || n.kind === SPAN);
const boolAttr = (v: unknown) => v === '' || (!!v && v !== 'false');
function refreshSpanPatch(n: HostNode) {
  n.spanPatch = extractSpanPatch({ class: n.cls, style: n.style, color: n.spanColor, backgroundColor: n.spanBg, bold: n.spanBold, mono: n.spanMono });
}

const byId: (HostNode | undefined)[] = [];
const hostProto = {
  focus(this: HostNode): Promise<boolean> { return this.id ? focusNode(this.id) : Promise.resolve(false); },
  blur(): Promise<boolean> { return blurField(); },
  measure(this: HostNode): Promise<NodeRect | null> { return this.id ? measureNode(this.id) : Promise.resolve(null); },
};
const make = (id: number, kind: number, tag = '', str = ''): HostNode => Object.assign(Object.create(hostProto) as HostNode, {
  id, span: 1, kind, tag, str, parent: null, prev: null, next: null, first: null, last: null,
  sid: 0, hsid: 0, psid: 0, flags: 0, cls: null, style: null, hcls: null, hstyle: null, acls: null, astyle: null, sent: undefined, hint: undefined, seq: 0, on: null,
});
export const root = make(ROOT, KIND.BOX);

// ---------- 影子树 ----------
function link(c: HostNode, p: HostNode, a: HostNode | null) {
  c.parent = p;
  c.next = a;
  c.prev = a ? a.prev : p.last;
  if (c.prev) c.prev.next = c; else p.first = c;
  if (a) a.prev = c; else p.last = c;
}
function unlink(c: HostNode) {
  const p = c.parent;
  if (!p) return;
  if (c.prev) c.prev.next = c.next; else p.first = c.next;
  if (c.next) c.next.prev = c.prev; else p.last = c.prev;
  c.parent = c.prev = c.next = null;
}
/** KeepAlive、Suspense 写死了用 createElement('div') 建树外容器，用完就丢，不会通知我们。
 *  所以不管要几个，原生这边都共用同一个，否则每次漏一个节点 */
let attic = 0;
function shelf(): HostNode {
  if (!attic) batch.op(OP.CREATE, (attic = alloc()), KIND.BOX, hold(sidOf('')));
  return make(attic, KIND.BOX, 'div');
}
function forget(n: HostNode) { // 原生节点没了：编号、样式引用都还回去
  if (!n.id || n.id === attic) return;
  dropAnimation(n.id);
  release(n.id, n.span);
  byId[n.id] = undefined;
  drop(n.sid);
  if (n.hsid) { drop(n.hsid); n.hsid = 0; }
  if (n.psid) { drop(n.psid); n.psid = 0; }
  if (n.spanSids) { for (const sid of n.spanSids) drop(sid); n.spanSids = undefined; }
  if (n.bpSids) { for (const sid of n.bpSids) drop(sid); n.bpSids = undefined; }
  n.spanSig = undefined;
  n.id = 0;
}
function recycle(n: HostNode) {
  forget(n);
  for (let c = n.first; c; c = c.next) recycle(c);
}
function create(n: HostNode) {
  n.id = alloc();
  byId[n.id] = n;
  hold(n.sid);
  batch.op(OP.CREATE, n.id, n.kind === STR ? KIND.TEXT : n.kind, n.sid | n.flags);
}
/** c 后面第一个有原生节点的兄弟，0 = 插到末尾。窗口不算：在 C 那边它不是根的子节点，拿它定位会被拒收 */
function anchorOf(c: HostNode): number {
  if (c.kind === KIND.WINDOW) return 0;
  let a = c.next;
  while (a && (!a.id || a.kind === KIND.WINDOW)) a = a.next;
  return a ? a.id : 0;
}
function attach(c: HostNode) { batch.op(OP.INSERT, c.parent!.id, c.id, anchorOf(c)); }
/** 静态蓝图第一次插进树里才建：OP_INST 要同时给出父节点和位置，createElement 时还不知道。
 *  在这之前 id 是 0，class、事件这些只记在影子节点上；父组件透传给根节点的，建好之后再补一条改样式 */
function stamp(n: HostNode) {
  const bp = n.bp!, id = ensureBlueprint(bp);
  n.id = alloc(n.span);
  byId[n.id] = n;
  n.sid = hold((n.cls ?? '') === bp.nodes[0]![2] && !n.style ? bp.sid : styleOf(n));
  const sids: number[] = [], words = n.bpSlots!.map((v, i) => { // 拿到编号要马上 hold，下一个新样式可能把没人用的回收掉
    const s = bp.slots[i]!;
    return s.nth < 0 ? v as string : (sids[s.nth] = hold(slotSid(bp, s.at, v))) | slotFlag(bp, s.at);
  });
  if (sids.length) n.bpSids = sids;
  batch.words(OP.INST, [id, n.id, n.parent!.id, anchorOf(n), ...words]);
  if (n.sid !== bp.sid || n.flags) batch.op(OP.STYLE, n.id, n.sid | n.flags);
  rehover(n);
}
const slotSid = (bp: StaticBlueprint, at: number, v: BlueprintSlot) => { const tag = TAG_STYLE[bp.nodes[at]![0]] ?? ''; return typeof v === 'string' ? sidOf(tag, v) : sidOf(tag, v[0], v[1]); };
const slotFlag = (bp: StaticBlueprint, at: number) => (bp.nodes[at]![0] === KIND.BUTTON ? FLAG.CLICK : 0);
/** 只给编译产物用：<Text class="a" :class="b"> 的那几段合成一个字符串，规则就用 Vue 自己的 */
export const blueprintClass = (parts: unknown[]): string => normalizeClass(parts);
/** 同上，还带 :style 的 */
export const blueprintStyle = (parts: unknown[], style: unknown): BlueprintSlot => { const s = normalizeStyle(style); return [normalizeClass(parts), s && typeof s === 'object' ? s as StyleProps : null]; };
function setSlots(n: HostNode, next: readonly BlueprintSlot[]) {
  const was = n.bpSlots!;
  n.bpSlots = next;
  if (!n.id) return changed(n); // 套在文字里的蓝图没有原生节点，由外面那个文字节点重拼
  const bp = n.bp!;
  for (let i = 0; i < next.length; i++) {
    const v = next[i]!, { at, nth } = bp.slots[i]!;
    if (v === was[i]) continue;
    if (nth < 0) { batch.text(n.id + at, v as string, ACK_FORCE); continue; }
    const s = slotSid(bp, at, v), old = n.bpSids![nth]!; // 带 style 的每次都是新对象，算出来编号一样就不发
    if (s === old) continue;
    hold(s);
    drop(old);
    n.bpSids![nth] = s;
    batch.op(OP.STYLE, n.id + at, s | slotFlag(bp, at));
  }
}
/** 散在容器里的文字（<View>你好</View>）：有内容才建原生节点 */
function materialize(n: HostNode) {
  if (!n.str || n.id || !n.parent?.id) return;
  n.sid = sidOf('');
  create(n);
  send(n, n.str);
  attach(n);
}

// ---------- 文字拼接、SVG、位图与无障碍属性合并 ----------
const dirty = new Set<HostNode>(), dirtySvg = new Set<HostNode>(), dirtyImg = new Set<HostNode>(), dirtyWin = new Set<HostNode>(), dirtyAria = new Set<HostNode>();
function touch(n: HostNode) { dirty.add(n); batch.schedule(); }
function touchSvg(n: HostNode) { dirtySvg.add(n); batch.schedule(); }
function touchImg(n: HostNode) { dirtyImg.add(n); batch.schedule(); }
function touchAria(n: HostNode) { dirtyAria.add(n); batch.schedule(); }
function send(n: HostNode, s: string) { if (s !== n.sent) { n.sent = s; batch.text(n.id, s, ACK_FORCE); } }
function hasSpanChild(n: HostNode): boolean {
  for (let c = n.first; c; c = c.next) if (c.kind === SPAN || hasSpanChild(c)) return true;
  return false;
}
/** 蓝图里的文字按顺序连起来 */
function bpText(n: HostNode): string {
  if (!n.bp) return '';
  const live = n.bpSlots!.filter((_, i) => n.bp!.slots[i]!.nth < 0);
  let k = 0;
  return n.bp.nodes.map(([, , , t]) => (t === 0 ? live[k++] : t ?? '')).join('');
}
function collectPlain(n: HostNode): string {
  let s = (n.propText ?? n.str) + bpText(n);
  for (let c = n.first; c; c = c.next) s += collectPlain(c);
  return s;
}
function collectRich(n: HostNode): { text: string; raw: RawPatchSpan[] } {
  let text = '';
  const raw: RawPatchSpan[] = [];
  const walk = (cur: HostNode) => {
    let slot: RawPatchSpan | null = null;
    if (cur.kind === SPAN && cur.spanPatch) {
      slot = { start: text.length, end: 0, patch: cur.spanPatch };
      raw.push(slot);
    }
    text += cur.propText ?? cur.str;
    text += bpText(cur);
    for (let c = cur.first; c; c = c.next) walk(c);
    if (slot) slot.end = text.length;
  };
  walk(n);
  if (n.propSpans?.length) raw.push(...spanRangesToRaw(n.propSpans));
  return { text, raw };
}
function flushLeaf(n: HostNode) {
  const isRich = n.tag === 'richtext' || n.tag === 'RichText';
  const effMax = n.maxChars !== undefined ? n.maxChars : (isRich ? MAX_RICH_TEXT_CHARS : 0);
  if (!n.propSpans?.length && !hasSpanChild(n)) {
    const plain = collectPlain(n);
    if (!(effMax > 0 && Number.isFinite(effMax) && plain.length > effMax)) {
      send(n, plain);
      if (n.spanSig) {
        if (n.spanSids) { for (const sid of n.spanSids) drop(sid); n.spanSids = undefined; }
        n.spanSig = '';
        batch.op(OP.SPANS, n.id, 0);
      }
      return;
    }
  }
  let { text, raw } = collectRich(n);
  if (effMax > 0 && Number.isFinite(effMax) && text.length > effMax) {
    ({ text, raw } = truncateRichText(text, raw, effMax));
  }
  send(n, text);
  const enc = raw.length ? encodeRichSpans(text, raw) : null;
  const nextSig = enc ? enc.sig : '';
  if (nextSig !== (n.spanSig ?? '')) {
    if (enc) for (const sid of enc.sids) hold(sid);
    if (n.spanSids) for (const sid of n.spanSids) drop(sid);
    n.spanSids = enc && enc.sids.length ? enc.sids : undefined;
    n.spanSig = nextSig;
    if (enc && enc.words[0]! > 0) batch.words(OP.SPANS, [n.id, ...enc.words]);
    else batch.op(OP.SPANS, n.id, 0);
  }
}
const closing = new Set<HostNode>();
batch.beforeCommit.push(() => {
  for (const w of closing) { batch.op(OP.REMOVE, w.id); recycle(w); }
  closing.clear();
  for (const n of dirty) if (n.id) flushLeaf(n);
  dirty.clear();
  for (const n of dirtySvg) {
    if (!n.id || !n.svg) continue;
    const s = n.svg;
    const mode = (s.fill ? SVG_MODE.FILL : 0) | ((s.stroke ?? !s.fill) ? SVG_MODE.STROKE : 0) | (s.evenOdd ? SVG_MODE.EVENODD : 0);
    batch.words(OP.SVG, [n.id, mode || SVG_MODE.STROKE, f(s.vw), f(s.vh), f(s.sw), s.src]);
  }
  dirtySvg.clear();
  for (const n of dirtyImg) {
    if (!n.id || !n.img) continue;
    const im = n.img;
    if (im.sentSrc === im.src && im.sentFit === im.fit && im.sentIw === im.iw && im.sentIh === im.ih) continue;
    im.sentSrc = im.src;
    im.sentFit = im.fit;
    im.sentIw = im.iw;
    im.sentIh = im.ih;
    batch.words(OP.IMAGE, [n.id, im.fit, f(im.iw), f(im.ih), im.src]);
  }
  dirtyImg.clear();
  for (const n of dirtyWin) {
    if (n.id) batch.words(OP.WINDOW, [n.id, f(n.win!.width), f(n.win!.height), f(n.win!.minWidth), f(n.win!.minHeight), n.win!.title]);
  }
  dirtyWin.clear();
  for (const n of dirtyAria) {
    if (!n.id || !n.aria) continue;
    const a = n.aria, role = a.hidden ? AX_ROLE.NONE : a.role;
    const effLabel = a.label !== undefined ? a.label : (a.alt ?? '');
    if (a.sentRole === role && a.sentLabel === effLabel) continue;
    a.sentRole = role;
    a.sentLabel = effLabel;
    batch.aria(n.id, role, effLabel);
  }
  dirtyAria.clear();
});
/** n 的文字变了：找到真正画出来的那个文字节点（套在别的文字里的没有原生节点），提交前统一重拼一次 */
function changed(n: HostNode | null) { for (; n; n = n.parent) if (leaf(n) && n.id) return touch(n); }

// ---------- 属性 ----------
const styleOf = (n: HostNode) => sidOf(TAG_STYLE[n.kind] ?? '', n.cls, n.style);
const hoverStyleOf = (n: HostNode) => (n.hcls || n.hstyle ? sidOf(TAG_STYLE[n.kind] ?? '', `${n.cls ?? ''} ${n.hcls ?? ''}`, n.hstyle ? { ...n.style, ...n.hstyle } : n.style) : 0);
const pressStyleOf = (n: HostNode) => (n.acls || n.astyle ? sidOf(TAG_STYLE[n.kind] ?? '', `${n.cls ?? ''} ${n.hcls ?? ''} ${n.acls ?? ''}`, (n.hstyle || n.astyle) ? { ...n.style, ...n.hstyle, ...n.astyle } : n.style) : 0);
function rehover(n: HostNode) {
  if (!n.id) return;
  const h = hoverStyleOf(n), p = pressStyleOf(n);
  if (h === n.hsid && p === n.psid) return;
  if (h) hold(h);
  if (p) hold(p);
  if (n.hsid) drop(n.hsid);
  if (n.psid) drop(n.psid);
  n.hsid = h;
  n.psid = p;
  batch.op(OP.HOVER, n.id, (h | (p << 16)) >>> 0);
}
function restyle(n: HostNode) {
  if (!n.id) return;
  const s = styleOf(n);
  if (s !== n.sid) {
    hold(s);
    drop(n.sid);
    n.sid = s;
    batch.op(OP.STYLE, n.id, s | n.flags);
  }
  if (n.hsid || n.psid || n.hcls || n.hstyle || n.acls || n.astyle) rehover(n);
}
function reflag(n: HostNode, bit: number, on: boolean) {
  const fl = on ? n.flags | bit : n.flags & ~bit;
  if (fl === n.flags) return;
  n.flags = fl;
  if (n.id) batch.op(OP.STYLE, n.id, n.sid | fl);
}
function syncEventFlags(n: HostNode) {
  const o = n.on;
  if (n.kind !== KIND.BUTTON) reflag(n, FLAG.CLICK, !!o?.onClick);
  reflag(n, FLAG.HOVER, !!(o?.onMouseenter || o?.onMouseEnter || o?.onMouseleave || o?.onMouseLeave));
  reflag(n, FLAG.CTX, !!(o?.onContextmenu || o?.onContextMenu || o?.onRowContext));
  reflag(n, FLAG.DRAG, !!o?.onDrag);
}
/** 回写输入框时带上"我见过的最新编辑版本"，C 端对不上就丢掉，不会吞字 */
function setValue(n: HostNode, v: unknown) {
  const s = v == null ? '' : String(v);
  if (s === n.sent) return;
  n.sent = s;
  if (n.id) batch.text(n.id, s, n.seq);
}
function setHint(n: HostNode, v: unknown) {
  const s = v == null ? '' : String(v);
  if (s === (n.hint ?? '')) return;
  n.hint = s;
  if (n.id) batch.hint(n.id, s);
}
function ensureSvg(n: HostNode): SvgState {
  return (n.svg ??= { src: '', vw: 0, vh: 0, sw: 1.85 });
}
function ensureImg(n: HostNode): ImgState {
  return (n.img ??= { src: '', fit: IMG_FIT.CONTAIN, iw: 0, ih: 0 });
}
function ensureAria(n: HostNode): AriaState {
  return (n.aria ??= { role: AX_ROLE.AUTO, hidden: false });
}
function encodeImageSrc(v: unknown): string {
  if (v == null || v === '') return '';
  if (typeof v === 'string') return v;
  if (v instanceof Uint8Array) return v.byteLength ? `data:application/octet-stream;base64,${bytesToBase64(v)}` : '';
  if (v instanceof ArrayBuffer) return v.byteLength ? `data:application/octet-stream;base64,${bytesToBase64(new Uint8Array(v))}` : '';
  if (ArrayBuffer.isView(v)) {
    const u8 = new Uint8Array(v.buffer, v.byteOffset, v.byteLength);
    return u8.byteLength ? `data:application/octet-stream;base64,${bytesToBase64(u8)}` : '';
  }
  return String(v);
}
const FIT_MODES: Record<string, number> = {
  contain: IMG_FIT.CONTAIN,
  cover: IMG_FIT.COVER,
  fill: IMG_FIT.FILL,
};
const ROLES: Record<string, number> = {
  none: AX_ROLE.NONE, presentation: AX_ROLE.NONE,
  text: AX_ROLE.TEXT, button: AX_ROLE.BUTTON,
  input: AX_ROLE.INPUT, textbox: AX_ROLE.INPUT,
  image: AX_ROLE.IMAGE, img: AX_ROLE.IMAGE,
  splitter: AX_ROLE.SPLITTER, separator: AX_ROLE.SPLITTER,
};
const IGNORED = new Set(['key', 'ref', 'modelModifiers', 'bind']);

const options = {
  createElement(tag: string, _ns?: unknown, _is?: unknown, props?: Record<string, any> | null): HostNode {
    if (tag === 'div') return shelf();
    const own = TAGS[tag], bp = own === undefined ? staticBlueprint(tag) : undefined, kind = bp ? KIND.BOX : own; // 蓝图的根一定是 <View>，编译器保证
    if (kind === undefined) throw Error(`不认识的标签 <${tag}>，能用的有 View Text RichText Span Button Input ScrollView Split Svg Image Icon Overlay Popover Select Tooltip Dialog VirtualList VirtualTable`);
    const n = make(0, kind, bp ? 'View' : tag);
    if (props) { // 样式和标记位在建节点时一起带上，省一条指令
      if (typeof props.class === 'string') n.cls = props.class;
      if (props.style && typeof props.style === 'object') n.style = props.style;
      if (kind === SPAN) {
        if (props.color !== undefined) n.spanColor = props.color || undefined;
        if (props.backgroundColor !== undefined || props['background-color'] !== undefined) n.spanBg = (props.backgroundColor ?? props['background-color']) || undefined;
        if (props.bold !== undefined) n.spanBold = boolAttr(props.bold);
        if (props.mono !== undefined) n.spanMono = boolAttr(props.mono);
        refreshSpanPatch(n);
        return n;
      }
      if (props.onClick) n.flags |= FLAG.CLICK;
      if (props.onMouseenter || props.onMouseEnter || props.onMouseleave || props.onMouseLeave) n.flags |= FLAG.HOVER;
      if (props.onContextmenu || props.onContextMenu || props.onRowContext) n.flags |= FLAG.CTX;
      if (props.onDrag) n.flags |= FLAG.DRAG;
      if (boolAttr(props.floating)) n.flags |= FLAG.FLOAT;
      if (boolAttr(props.selectable)) n.flags |= FLAG.SELECT;
      if (boolAttr(props.draggable)) n.flags |= FLAG.LAZY;
      if (kind === KIND.INPUT) {
        if (boolAttr(props.password) || props.type === 'password') n.flags |= FLAG.PASS;
        if (boolAttr(props.multiline)) n.flags |= FLAG.MULTI;
      }
    } else if (kind === SPAN) {
      refreshSpanPatch(n);
      return n;
    }
    if (bp) {
      n.bp = bp;
      n.span = bp.nodes.length;
      n.bpSlots = props?.bpSlots ?? [];
      return n;
    }
    if (kind === KIND.BUTTON) n.flags |= FLAG.CLICK; // 按钮总是接住点击，不会漏给后面的
    n.sid = styleOf(n);
    create(n);
    if (kind === KIND.WINDOW) { props?.bind?.(n); dirtyWin.add(n); n.win = { title: '', width: 0, height: 0, minWidth: 0, minHeight: 0 }; }
    if (leaf(n) && props) {
      if (props.text !== undefined) { n.propText = props.text == null ? '' : String(props.text); touch(n); }
      if (props.spans !== undefined) { n.propSpans = Array.isArray(props.spans) ? props.spans : undefined; touch(n); }
      if (props.maxChars !== undefined || props['max-chars'] !== undefined) {
        const mc = props.maxChars ?? props['max-chars'];
        n.maxChars = mc == null ? undefined : +mc;
        touch(n);
      }
    }
    return n;
  },
  createText: (s: string) => make(0, STR, '', s),
  createComment: () => make(0, STR),
  setText(n: HostNode, s: string) {
    if (n.str === s) return;
    n.str = s;
    if (inlineBox(n.parent)) changed(n.parent);
    else if (n.id) send(n, s);
    else materialize(n);
  },
  setElementText(n: HostNode, s: string) {
    while (n.first) options.remove(n.first);
    if (inlineBox(n)) { n.str = s; changed(n); } else if (s) options.insert(make(0, STR, '', s), n, null);
  },
  insert(c: HostNode, p: HostNode, a: HostNode | null = null) {
    const from = c.parent;
    if (from) unlink(c);
    link(c, p, a);
    if (inlineBox(p)) {
      if (c.id || c.bp) { // 富文本里只允许套 <Span> 和文字片段，不允许套有独立盒子的原生节点
        console.warn(`[kuaw] <${p.tag}> 里面的 <${c.tag}> 只取文字，样式和事件不生效`);
        if (c.id) batch.op(OP.REMOVE, c.id);
        recycle(c); // 里面各层的编号都要清掉，否则以后更新会往已经删掉的节点发文字，整帧被拒收
      }
      changed(p);
    } else if (c.kind === SPAN) {
      console.warn('[kuaw] <Span> 应放在 <RichText>、<Text> 或 <Button> 内部');
    } else if (c.id) attach(c);
    else if (c.bp) stamp(c);
    else materialize(c);
    if (inlineBox(from)) changed(from);
  },
  remove(c: HostNode) {
    if (c.kind === KIND.WINDOW) { // 关窗口的同时把里面的面板搬回主窗口：Vue 先删窗口、后搬面板。等这一轮都改完再真删，不然面板的编号已经作废了
      unlink(c);
      closing.add(c);
      return batch.schedule();
    }
    const p = c.parent;
    if (c.id && p) batch.op(OP.REMOVE, c.id);
    unlink(c);
    recycle(c);
    if (inlineBox(p)) changed(p);
  },
  parentNode: (n: HostNode) => n.parent,
  nextSibling: (n: HostNode) => n.next,
  patchProp(n: HostNode, key: string, _prev: any, next: any) {
    if (n.kind === SPAN) {
      if (key === 'class') { n.cls = next || null; refreshSpanPatch(n); return changed(n); }
      if (key === 'style') { n.style = next && typeof next === 'object' ? next : null; refreshSpanPatch(n); return changed(n); }
      if (key === 'color') { n.spanColor = next || undefined; refreshSpanPatch(n); return changed(n); }
      if (key === 'backgroundColor' || key === 'background-color') { n.spanBg = next || undefined; refreshSpanPatch(n); return changed(n); }
      if (key === 'bold') { n.spanBold = next === undefined || next === null ? undefined : boolAttr(next); refreshSpanPatch(n); return changed(n); }
      if (key === 'mono') { n.spanMono = next === undefined || next === null ? undefined : boolAttr(next); refreshSpanPatch(n); return changed(n); }
      if (next != null && next !== '' && !IGNORED.has(key)) console.warn(`[kuaw] <${n.tag}> 不支持属性 ${key}`);
      return;
    }
    if (key === 'bpSlots') return next === n.bpSlots ? undefined : setSlots(n, next);
    if (key === 'class') { n.cls = next || null; return restyle(n); }
    if (key === 'style') { n.style = next && typeof next === 'object' ? next : null; return restyle(n); }
    if (key === 'hoverClass' || key === 'hover-class') { n.hcls = next || null; return rehover(n); }
    if (key === 'hoverStyle' || key === 'hover-style') { n.hstyle = next && typeof next === 'object' ? next : null; return rehover(n); }
    if (key === 'activeClass' || key === 'active-class') { n.acls = next || null; return rehover(n); }
    if (key === 'activeStyle' || key === 'active-style') { n.astyle = next && typeof next === 'object' ? next : null; return rehover(n); }
    if (key === 'floating') return reflag(n, FLAG.FLOAT, boolAttr(next));
    if (key === 'selectable') return reflag(n, FLAG.SELECT, boolAttr(next));
    if (key === 'draggable') return reflag(n, FLAG.LAZY, boolAttr(next));
    if (key === 'ariaLabel' || key === 'aria-label') { ensureAria(n).label = next == null ? undefined : String(next); return touchAria(n); }
    if (key === 'ariaHidden' || key === 'aria-hidden') { ensureAria(n).hidden = boolAttr(next); return touchAria(n); }
    if (key === 'role') { ensureAria(n).role = next == null || next === '' ? AX_ROLE.AUTO : (ROLES[String(next)] ?? AX_ROLE.AUTO); return touchAria(n); }
    if (leaf(n)) {
      if (key === 'text') { n.propText = next == null ? undefined : String(next); return touch(n); }
      if (key === 'spans') { n.propSpans = Array.isArray(next) ? next : undefined; return touch(n); }
      if (key === 'maxChars' || key === 'max-chars') { n.maxChars = next == null ? undefined : +next; return touch(n); }
    }
    if (key.charCodeAt(0) === 111 && key.charCodeAt(1) === 110) { // onXxx
      (n.on ??= {})[key] = next;
      syncEventFlags(n);
      return;
    }
    if (n.win && key in n.win) { (n.win as any)[key] = key === 'title' ? String(next ?? '') : Math.max(0, +next || 0); dirtyWin.add(n); return batch.schedule(); }
    if (n.kind === KIND.INPUT) {
      if (key === 'value' || key === 'modelValue') return setValue(n, next);
      if (key === 'placeholder') return setHint(n, next);
      if (key === 'password') return reflag(n, FLAG.PASS, boolAttr(next));
      if (key === 'type') return reflag(n, FLAG.PASS, next === 'password');
      if (key === 'multiline') return reflag(n, FLAG.MULTI, boolAttr(next));
    }
    if (n.kind === KIND.SVG) {
      const s = ensureSvg(n);
      if (key === 'd' || key === 'content') { s.src = next == null ? '' : String(next); return touchSvg(n); }
      if (key === 'viewBox' || key === 'view-box') {
        if (Array.isArray(next)) { s.vw = +next[0] || 24; s.vh = +next[1] || 24; }
        else if (typeof next === 'string') {
          const ns = next.trim().split(/[\s,]+/).map(Number);
          s.vw = (ns.length >= 4 ? ns[2] : ns[0]) || 0;
          s.vh = (ns.length >= 4 ? ns[3] : ns[1]) || 0;
        } else { s.vw = 0; s.vh = 0; }
        return touchSvg(n);
      }
      if (key === 'strokeWidth' || key === 'stroke-width') { s.sw = next == null ? 1.85 : Math.max(0, +next || 0); return touchSvg(n); }
      if (key === 'fill') { s.fill = next == null ? undefined : boolAttr(next); return touchSvg(n); }
      if (key === 'stroke') { s.stroke = next == null ? undefined : boolAttr(next); return touchSvg(n); }
      if (key === 'evenOdd' || key === 'even-odd') { s.evenOdd = next == null ? undefined : boolAttr(next); return touchSvg(n); }
    }
    if (n.kind === KIND.IMAGE) {
      if (key === 'alt') { ensureAria(n).alt = next == null ? undefined : String(next); return touchAria(n); }
      const im = ensureImg(n);
      if (key === 'src') { im.src = encodeImageSrc(next); return touchImg(n); }
      if (key === 'fit') { im.fit = next == null ? IMG_FIT.CONTAIN : (FIT_MODES[String(next)] ?? IMG_FIT.CONTAIN); return touchImg(n); }
      if (key === 'intrinsicWidth' || key === 'intrinsic-width') { im.iw = next == null ? 0 : Math.max(0, +next || 0); return touchImg(n); }
      if (key === 'intrinsicHeight' || key === 'intrinsic-height') { im.ih = next == null ? 0 : Math.max(0, +next || 0); return touchImg(n); }
    }
    if (n.kind === KIND.SCROLL && (key === 'scrollTop' || key === 'scroll-top')) {
      if (typeof next === 'number' && n.id) batch.op(OP.SCROLL, n.id, f(Math.max(0, next)));
      return;
    }
    if (n.kind === KIND.SPLIT && key === 'splitCfg') {
      if (Array.isArray(next) && n.id) {
        if (Array.isArray(_prev) && next[0] === _prev[0] && next[1] === _prev[1] && next[2] === _prev[2]) return;
        batch.words(OP.SPLIT, [n.id, f(next[0] ?? 0), f(next[1] ?? 48), f(next[2] ?? 48)]);
      }
      return;
    }
    if (n.kind === KIND.VLIST) {
      if (key === 'total' || key === 'row') { n[key] = next; if (n.total !== undefined && n.row) batch.op(OP.VLIST, n.id, n.total, n.row); return; }
    }
    if (key === 'index') { if (n.id) batch.op(OP.INDEX, n.id, next); return; }
    if (next != null && next !== '' && !IGNORED.has(key)) console.warn(`[kuaw] <${n.tag}> 不支持属性 ${key}`);
  },
};
const renderer = createRenderer<HostNode, HostNode>(options as any);
export const render = renderer.render as (v: VNode | null, c: HostNode) => void;

/** 小写 <input v-model>、以及模板里直接写 <Input v-model> 时，编译器会用这个指令 */
export const vModelText: ObjectDirective<HostNode> = {
  created(n, { value }, vnode) { (n.on ??= {})['onUpdate:modelValue'] = vnode.props!['onUpdate:modelValue']; setValue(n, value); },
  beforeUpdate(n, { value }, vnode) { (n.on ??= {})['onUpdate:modelValue'] = vnode.props!['onUpdate:modelValue']; setValue(n, value); },
};
const show = (n: HostNode, value: unknown) => reflag(n, FLAG.HIDE, !value);
export const vShow: ObjectDirective<HostNode> = {
  // persisted：编译器看到 <Transition> 里是 v-show 就会加上，表示挂载时由指令来触发进场；没有它的话渲染器自己会触发，不能重复
  beforeMount(n, { value }, { transition: t }) { if (value && t?.persisted) t.beforeEnter(n as any); show(n, value); },
  mounted(n, { value }, { transition: t }) { if (value && t?.persisted) t.enter(n as any); },
  updated(n, { value, oldValue }, { transition: t }) {
    if (!t) return show(n, value);
    if (!value === !oldValue) return; // 正在退场，父组件又渲染了一遍：不能提前藏起来
    if (value) { t.beforeEnter(n as any); show(n, true); t.enter(n as any); } else t.leave(n as any, () => show(n, false));
  },
};

// ---------- 事件 ----------
let onError: (e: unknown) => void = e => { throw e; }, dev = false;
/** 开发态：所有出错都交给 f，不往外抛 */
export const setErrorSink = (f: (e: unknown) => void) => { onError = f; dev = true; };
function call(h: Handler | null | undefined, ...a: unknown[]) { if (Array.isArray(h)) for (const fn of h) fn(...a); else h?.(...a); }
const parseXY = (text: string) => { const [a, b] = text.split(','); return { x: +(a ?? 0) || 0, y: +(b ?? 0) || 0 }; };
const decodeMods = (raw: string): PointerModifiers => {
  const m = raw ? (+raw || 0) : 0;
  return {
    mods: m,
    ctrlKey: (m & KMOD.CTRL) !== 0,
    metaKey: (m & KMOD.META) !== 0,
    altKey: (m & KMOD.ALT) !== 0,
    shiftKey: (m & KMOD.SHIFT) !== 0,
    modKey: (m & (KMOD.PRIMARY | KMOD.CTRL | KMOD.META)) !== 0,
  };
};
/** 节点在哪个 <Window> 里，null = 主窗口 */
function windowOf(n: HostNode | null | undefined): HostNode | null {
  for (let t = n; t; t = t.parent) if (t.kind === KIND.WINDOW) return t;
  return null;
}
/** 测试用：宿主发来 EV.TEST 时调 */
export const testHooks: Record<number, (seq: number, text: string) => void> = {};
/** 按钮编号 → 影子节点。蓝图里的按钮没有自己的影子节点，往前找到包着它的蓝图根，点击才能照常冒泡给外层。
 *  一段编号最多 256 个（C 端对蓝图的限制），所以最多往前看 255 个 */
function ownerOf(id: number): HostNode | undefined {
  let at = id, n = byId[id];
  while (!n && --at > 0 && id - at < 256) n = byId[at];
  return n && n.id + n.span > id ? n : undefined;
}
kuaw.onevent = (kind, id, seq, text) => {
  batch.begin();
  const n = kind === EV.PRESS || kind === EV.DROP ? ownerOf(id) ?? byId[id] : byId[id];
  try {
    switch (kind) {
      case EV.PRESS: { // 从点中的节点往上找第一个有处理函数的
        let stop = false;
        const e = { type: 'click' as const, ...decodeMods(text), stopPropagation: () => { stop = true; } };
        for (let t = n; t && !stop; t = t.parent ?? undefined) if (t.on?.onClick) call(t.on.onClick, e);
        return;
      }
      case EV.CONTEXT: {
        let stop = false;
        const { x, y } = parseXY(text);
        const e = { type: 'contextmenu' as const, x, y, stopPropagation: () => { stop = true; } };
        for (let t = n; t && !stop; t = t.parent ?? undefined) {
          if (t.on?.onContextmenu) call(t.on.onContextmenu, e);
          if (!stop && t.on?.onContextMenu) call(t.on.onContextMenu, e);
        }
        return;
      }
      case EV.ENTER:
        call(n?.on?.onMouseenter);
        call(n?.on?.onMouseEnter);
        return;
      case EV.LEAVE:
        call(n?.on?.onMouseleave);
        call(n?.on?.onMouseLeave);
        return;
      case EV.INPUT:
        if (!n) return;
        n.seq = seq;
        n.sent = text;
        call(n.on?.['onUpdate:modelValue'], text);
        call(n.on?.onInput, text);
        return;
      case EV.RANGE: return call(n?.on?.onRange, seq, +text);
      case EV.ROW: return call(n?.on?.onRow, seq, decodeMods(text));
      case EV.ROW_CTX: return call(n?.on?.onRowContext, seq, parseXY(text));
      case EV.SPLIT: return call(n?.on?.onSplit, +text);
      case EV.SCROLL: return call(n?.on?.onScroll, +text);
      case EV.DRAG: {
        const [dx, dy, x, y] = text.split(',').map(Number);
        const phase = (seq <= 3 ? seq : 1) as 0 | 1 | 2 | 3;
        call(n?.on?.onDrag, { type: 'drag' as const, phase, dx: dx || 0, dy: dy || 0, x: x || 0, y: y || 0 });
        return;
      }
      case EV.REPLY: return resolveCmdReply(id, seq, text);
      case EV.HTTP_STREAM: return dispatchHttpStream(id, seq, text);
      case EV.WS: return dispatchWsFromNative(id, seq, text);
      case EV.LAUNCH: return dispatchLaunchFromNative(id, text);
      case EV.TRAY: return dispatchTrayEvent(seq, text);
      case EV.GLOBAL_KEY: return dispatchSystemGlobalKey(id, seq, text);
      case EV.EXT: return dispatchExtEventFromNative(text);
      case EV.ANIM_DONE: return dispatchAnimDone(id, seq);
      case EV.DROP: return dispatchFileDropFromNative(n ?? root, seq, text);
      case EV.LIFECYCLE: return dispatchLifecycleFromNative(seq, text);
      case EV.APP_MENU: return dispatchAppMenuFromNative(text);
      case EV.SURFACE: return call(seq ? n?.on?.onFocus : n?.on?.onBlur);
      case EV.VIEWPORT: return updateViewportFromNative(text, windowOf(n));
      case EV.WINDOW: return call(seq === WIN_EV.CLOSE ? n?.on?.onClose : seq === WIN_EV.FOCUS ? n?.on?.onFocus : n?.on?.onBlur);
      case EV.KEY: {
        let stop = false;
        const e: KeyEvent = {
          type: 'keydown',
          key: text,
          mods: seq,
          ctrlKey: (seq & KMOD.CTRL) !== 0,
          metaKey: (seq & KMOD.META) !== 0,
          altKey: (seq & KMOD.ALT) !== 0,
          shiftKey: (seq & KMOD.SHIFT) !== 0,
          modKey: (seq & KMOD.PRIMARY) !== 0,
          inputFocused: id !== 0 && n?.kind !== KIND.WINDOW, // 别的窗口里没有焦点时，编号给的是窗口自己
          stopPropagation: () => { stop = true; },
        };
        if (n && n.kind === KIND.INPUT && text === 'Enter' && (seq & (KMOD.CTRL | KMOD.META | KMOD.ALT)) === 0) {
          call(n.on?.onEnter, n.sent ?? '');
        }
        for (let t = n; t && !stop; t = t.parent ?? undefined) {
          if (t.on?.onKeydown) call(t.on.onKeydown, e);
          if (!stop && t.on?.onKeyDown) call(t.on.onKeyDown, e);
        }
        const used = stop || dispatchGlobalKey(e, () => stop, windowOf(n));
        if (!used && seq & KMOD.BACK) batch.words(OP.CMD, [0xffffffff, CMD.APP, APP_OP.BACK, 0, '']); // 没有弹层要关，返回键还给系统
        return;
      }
      case EV.BLOCK: { const end = kuaw.now() + seq * 1e6; while (kuaw.now() < end); return; }
      case EV.MEM: return kuaw.log(`JS堆 ${kuaw.mem()}`);
      case EV.TEST: return testHooks[id]?.(seq, text);
    }
  } catch (e) { onError(e); }
};

// ---------- 应用 ----------
const apps = new Set<App>();
export const mounted = () => apps;
export function createAppWith(globals: Record<string, Component>, comp: Component, props?: Record<string, unknown> | null): Omit<App<HostNode>, 'mount'> & { mount(at?: HostNode): any } {
  const app = renderer.createApp(comp as any, props), mount = app.mount, unmount = app.unmount;
  for (const k in globals) app.component(k, globals[k]!);
  if (dev) app.config.errorHandler = e => onError(e);
  app.mount = ((at: HostNode = root) => { apps.add(app as App); return mount(at); }) as typeof app.mount;
  app.unmount = () => { apps.delete(app as App); unmount(); };
  return app as any;
}
/** 整个应用重来之前清场。正常卸载后根下面已经空了，这里兜住卸载半路出错的情况 */
export function clearRoot() { bar = null; resetFileDropState(); while (root.first) options.remove(root.first); batch.commit(); }
/** 开发态的错误提示条：插在窗口最上面，不经过 Vue，因为这时 Vue 可能正卡在出错的状态里 */
let bar: HostNode | null = null;
export function banner(text: string | null) {
  if (bar) options.remove(bar);
  bar = null;
  if (!text) return batch.commit();
  bar = options.createElement('view', 0, 0, { class: 'col gap-4 px-12 py-8 bg-#7f1d1d' });
  const t = options.createElement('text', 0, 0, { class: 'text-#ffffff text-12 wrap' });
  options.setElementText(t, text);
  options.insert(t, bar, null);
  options.insert(bar, root, root.first);
  batch.commit();
}
