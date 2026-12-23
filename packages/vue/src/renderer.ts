// 官方 @vue/runtime-core 的 createRenderer 适配器。
//
// Vue 要求能问"父节点是谁、下一个兄弟是谁"，C 端在另一个线程问不了，所以 JS 侧留一棵影子树。
// 影子节点的 id 为 0 表示它没有对应的原生节点：v-if 的注释、v-for 的首尾锚点、<Text> 和 <Button> 里的文字片段。
// 后者很要紧：.tsx 里写 <Text>共 {n} 条</Text> 会产生三段文字，C 端不允许文字节点有子节点，
// 所以在这里拼成一整段，只发一条 OP_TEXT。
import { createRenderer, type App, type Component, type ObjectDirective, type VNode } from '@vue/runtime-core';
import { ACK_FORCE, alloc, batch, drop, EV, FLAG, hold, KIND, OP, release, ROOT, sidOf, type StyleProps } from '@kuaw/runtime';

type Handler = ((...a: any[]) => void) | ((...a: any[]) => void)[];
export interface HostNode {
  id: number;
  kind: number;
  parent: HostNode | null; prev: HostNode | null; next: HostNode | null; first: HostNode | null; last: HostNode | null;
  tag: string;
  sid: number;
  flags: number;
  cls: string | null;
  style: StyleProps | null;
  /** 文字节点、文字片段、按钮自己的文字 */
  str: string;
  /** 已经发给 C 的文字或输入框内容 */
  sent: string | undefined;
  /** 输入框：见过的最新编辑版本号 */
  seq: number;
  on: Record<string, Handler | null | undefined> | null;
  total?: number;
  row?: number;
}
const STR = -1;
const TAGS: Record<string, number> = { view: KIND.BOX, text: KIND.TEXT, button: KIND.BUTTON, input: KIND.INPUT, vlist: KIND.VLIST, View: KIND.BOX, Text: KIND.TEXT, Button: KIND.BUTTON, Input: KIND.INPUT };
/** 标签自带的样子，全用主题 token，class 和 style 可以覆盖 */
const BASE: Record<number, string> = { [KIND.BUTTON]: 'bg-control border-1 border-line rounded-5', [KIND.INPUT]: 'bg-field border-1 border-line rounded-5' };
const leaf = (n: HostNode | null) => !!n && (n.kind === KIND.TEXT || n.kind === KIND.BUTTON);

const byId: (HostNode | undefined)[] = [];
const make = (id: number, kind: number, tag = '', str = ''): HostNode => ({ id, kind, tag, str, parent: null, prev: null, next: null, first: null, last: null, sid: 0, flags: 0, cls: null, style: null, sent: undefined, seq: 0, on: null });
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
  release(n.id);
  byId[n.id] = undefined;
  drop(n.sid);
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
function attach(c: HostNode) {
  let a = c.next;
  while (a && !a.id) a = a.next;
  batch.op(OP.INSERT, c.parent!.id, c.id, a ? a.id : 0);
}
/** 散在容器里的文字（<View>你好</View>）：有内容才建原生节点 */
function materialize(n: HostNode) {
  if (!n.str || n.id || !n.parent?.id) return;
  n.sid = sidOf('');
  create(n);
  send(n, n.str);
  attach(n);
}

// ---------- 文字拼接 ----------
const dirty = new Set<HostNode>();
function touch(n: HostNode) { dirty.add(n); batch.schedule(); }
function send(n: HostNode, s: string) { if (s !== n.sent) { n.sent = s; batch.text(n.id, s, ACK_FORCE); } }
function collect(n: HostNode): string { let s = n.str; for (let c = n.first; c; c = c.next) s += collect(c); return s; }
batch.beforeCommit.push(() => { for (const n of dirty) if (n.id) send(n, collect(n)); dirty.clear(); });
/** n 的文字变了：找到最外面那个文字节点，提交前统一重拼一次 */
function changed(n: HostNode | null) { for (; n; n = n.parent) if (leaf(n) && !leaf(n.parent)) return touch(n); }

// ---------- 属性 ----------
const styleOf = (n: HostNode) => sidOf(BASE[n.kind] ?? '', n.cls, n.style);
function restyle(n: HostNode) {
  if (!n.id) return;
  const s = styleOf(n);
  if (s === n.sid) return;
  hold(s);
  drop(n.sid);
  n.sid = s;
  batch.op(OP.STYLE, n.id, s | n.flags);
}
function reflag(n: HostNode, bit: number, on: boolean) {
  const f = on ? n.flags | bit : n.flags & ~bit;
  if (f === n.flags) return;
  n.flags = f;
  if (n.id) batch.op(OP.STYLE, n.id, n.sid | f);
}
/** 回写输入框时带上"我见过的最新编辑版本"，C 端对不上就丢掉，不会吞字 */
function setValue(n: HostNode, v: unknown) {
  const s = v == null ? '' : String(v);
  if (s === n.sent) return;
  n.sent = s;
  if (n.id) batch.text(n.id, s, n.seq);
}
const IGNORED = new Set(['key', 'ref', 'modelModifiers']);

const options = {
  createElement(tag: string, _ns?: unknown, _is?: unknown, props?: Record<string, any> | null): HostNode {
    if (tag === 'div') return shelf();
    const kind = TAGS[tag];
    if (kind === undefined) throw Error(`不认识的标签 <${tag}>，能用的有 View Text Button Input VirtualList VirtualTable`);
    const n = make(0, kind, tag);
    if (props) { // 样式和点击标记在建节点时一起带上，省一条指令
      if (typeof props.class === 'string') n.cls = props.class;
      if (props.style && typeof props.style === 'object') n.style = props.style;
      if (props.onClick) n.flags = FLAG.CLICK;
    }
    if (kind === KIND.BUTTON) n.flags |= FLAG.CLICK; // 按钮总是接住点击，不会漏给后面的
    n.sid = styleOf(n);
    create(n);
    return n;
  },
  createText: (s: string) => make(0, STR, '', s),
  createComment: () => make(0, STR),
  setText(n: HostNode, s: string) {
    if (n.str === s) return;
    n.str = s;
    if (leaf(n.parent)) changed(n.parent);
    else if (n.id) send(n, s);
    else materialize(n);
  },
  setElementText(n: HostNode, s: string) {
    while (n.first) options.remove(n.first);
    if (leaf(n)) { n.str = s; changed(n); } else if (s) options.insert(make(0, STR, '', s), n, null);
  },
  insert(c: HostNode, p: HostNode, a: HostNode | null = null) {
    const from = c.parent;
    if (from) unlink(c);
    link(c, p, a);
    if (leaf(p)) {
      if (c.id) { // <Text> 里套 <Text>：v1 没有富文本，只取它的文字
        console.warn(`[kuaw] <${p.tag}> 里面的 <${c.tag}> 只取文字，样式和事件不生效`);
        batch.op(OP.REMOVE, c.id);
        forget(c);
      }
      changed(p);
    } else if (c.id) attach(c);
    else materialize(c);
    if (leaf(from)) changed(from);
  },
  remove(c: HostNode) {
    const p = c.parent;
    if (c.id && p) batch.op(OP.REMOVE, c.id);
    unlink(c);
    recycle(c);
    if (leaf(p)) changed(p);
  },
  parentNode: (n: HostNode) => n.parent,
  nextSibling: (n: HostNode) => n.next,
  patchProp(n: HostNode, key: string, _prev: any, next: any) {
    if (key === 'class') { n.cls = next || null; return restyle(n); }
    if (key === 'style') { n.style = next && typeof next === 'object' ? next : null; return restyle(n); }
    if (key.charCodeAt(0) === 111 && key.charCodeAt(1) === 110) { // onXxx
      (n.on ??= {})[key] = next;
      if (key === 'onClick' && n.kind !== KIND.BUTTON) reflag(n, FLAG.CLICK, !!next);
      return;
    }
    if (n.kind === KIND.INPUT && (key === 'value' || key === 'modelValue')) return setValue(n, next);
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
const show = (n: HostNode, { value }: { value: unknown }) => reflag(n, FLAG.HIDE, !value);
export const vShow: ObjectDirective<HostNode> = { beforeMount: show, updated: show };

// ---------- 事件 ----------
let onError: (e: unknown) => void = e => { throw e; }, dev = false;
/** 开发态：所有出错都交给 f，不往外抛 */
export const setErrorSink = (f: (e: unknown) => void) => { onError = f; dev = true; };
function call(h: Handler | null | undefined, ...a: unknown[]) { if (Array.isArray(h)) for (const f of h) f(...a); else h?.(...a); }
/** 测试用：宿主发来 EV.TEST 时调 */
export const testHooks: Record<number, (seq: number, text: string) => void> = {};
kuaw.onevent = (kind, id, seq, text) => {
  batch.begin();
  const n = byId[id];
  try {
    switch (kind) {
      case EV.PRESS: { // 从点中的节点往上找第一个有处理函数的
        let stop = false;
        const e = { type: 'click', stopPropagation: () => { stop = true; } };
        for (let t = n; t && !stop; t = t.parent ?? undefined) if (t.on?.onClick) call(t.on.onClick, e);
        return;
      }
      case EV.INPUT:
        if (!n) return;
        n.seq = seq;
        n.sent = text;
        call(n.on?.['onUpdate:modelValue'], text);
        call(n.on?.onInput, text);
        // 业务可能没接受这个值（比如过滤掉了数字）：下次渲染时 sent 和它的值不同，就会写回来
        return;
      case EV.RANGE: return call(n?.on?.onRange, seq, +text);
      case EV.ROW: return call(n?.on?.onRow, seq);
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
  // 不接住的话，开发版 Vue 会把渲染错误直接抛出来，组件树停在半截；接住了它会用占位节点代替，改好代码还能接着用
  if (dev) app.config.errorHandler = e => onError(e);
  app.mount = ((at: HostNode = root) => { apps.add(app as App); return mount(at); }) as typeof app.mount;
  app.unmount = () => { apps.delete(app as App); unmount(); };
  return app as any;
}
/** 整个应用重来之前清场。正常卸载后根下面已经空了，这里兜住卸载半路出错的情况 */
export function clearRoot() { bar = null; while (root.first) options.remove(root.first); batch.commit(); }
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
