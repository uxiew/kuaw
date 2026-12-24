// 编译期静态子树下沉：结构和样式都写死、只有文字会变的一片 <View>/<Text>/<Button>，编译成一份蓝图加一个节点。
// 挂载时一条 OP_INST 顶替每个节点各一条 CREATE + INSERT + TEXT；更新时只比对几个字符串，没有子 VNode 也没有子影子节点。
//
// 只做能证明"和不做一模一样"的情况，拿不准就跳过，跳过只是慢一点。判断条件用白名单写：
// 元素上除了静态 class 出现任何别的东西（指令、事件、ref、aria-*、以后新加的属性）都不下沉。只有最外层例外，可以带 key 和 v-if / v-for：
// 这几样说的是"这一片放不放、放几份"，Vue 会先把它们剥下来，变成包在外面的条件和循环，不影响里面的结构。
// 做法是挂一个 Vue 编译器的 nodeTransform：进根节点时改写还没处理过的语法树，插值表达式留给 Vue 自己翻译，
// 所以 v-for 的局部变量、<script setup> 的 ref 解包、v-if 自动加的 key 都和平常一样。
import { createHash } from 'node:crypto';
import type { CompilerOptions } from '@vue/compiler-sfc';

type NodeTransform = NonNullable<CompilerOptions['nodeTransforms']>[number];
/** Vue 语法树节点。只用到这几种，编号是 Vue 编译器 NodeTypes 的值 */
type Ast = any;
const ROOT = 0, ELEMENT = 1, TEXT = 2, COMMENT = 3, SIMPLE = 4, INTERPOLATION = 5, ATTR = 6, DIRECTIVE = 7, COMPOUND = 8;
/** 标签 → 节点种类，和 native/include/kuaw.h 的 K_BOX / K_TEXT / K_BUTTON 一致 */
const KIND: Record<string, number> = { View: 0, view: 0, Text: 1, text: 1, Button: 2, button: 2 };
/** C 端一份蓝图最多 256 个节点，超过就把里面的几块分别下沉 */
const MAX_NODES = 256;

export interface LowerStats {
  /** 提出了几份蓝图（同一个文件里内容相同的算一份） */
  blueprints: number;
  /** 收进蓝图的原生节点数 */
  nodes: number;
  /** 其中会变的文字槽 */
  slots: number;
}
type Spec = [kind: number, parent: number, cls: string, text?: string | 0];
interface Lowered { spec: Spec[]; slots: (string | Ast)[][] }

const real = (n: Ast): Ast[] => n.children.filter((c: Ast) => c.type !== COMMENT);
const isNative = (n: Ast) => n.type === ELEMENT && n.tagType === 0 && KIND[n.tag] !== undefined; // tagType 0 = 原生标签；用户自己叫 Button 的组件是 1
const isKey = (p: Ast) => (p.type === ATTR ? p.name === 'key' : p.name === 'bind' && p.arg?.type === SIMPLE && p.arg.isStatic && p.arg.content === 'key' && !p.modifiers.length);

/** 最外层可以带的指令。内层带上的话，蓝图里的节点数就不固定了 */
const PLACEMENT = new Set(['if', 'else-if', 'else', 'for']);
const isPlacement = (p: Ast) => isKey(p) || (p.type === DIRECTIVE && PLACEMENT.has(p.name));

/** 整棵子树都合格就返回蓝图内容，有一处不合格就返回 null */
function lower(root: Ast): Lowered | null {
  const spec: Spec[] = [], slots: Lowered['slots'] = [];
  const visit = (n: Ast, parent: number): boolean => {
    if (!isNative(n) || spec.length >= MAX_NODES) return false;
    let cls = '';
    for (const p of n.props) {
      if (p.type === ATTR && p.name === 'class') cls = p.value?.content ?? '';
      else if (!(n === root && isPlacement(p))) return false;
    }
    const at = spec.length, kids = real(n), me: Spec = [KIND[n.tag]!, parent, cls];
    spec.push(me);
    if (!me[0]) return kids.every(k => visit(k, at)); // 容器里散着的文字不收：内容为空时它根本没有原生节点，节点数会变
    if (!kids.every(k => k.type === TEXT || k.type === INTERPOLATION)) return false;
    if (kids.some(k => k.type === INTERPOLATION)) { me.push(0); slots.push(kids.map(k => (k.type === TEXT ? k.content : k))); }
    else if (kids.length) me.push(kids.map(k => k.content).join(''));
    return true;
  };
  return visit(root, 0) && spec.length > 1 ? { spec, slots } : null;
}

/** 返回一个 Vue 编译插件和收尾函数。收尾函数给出要追加到模块末尾的登记代码：import 会被提升，追加在末尾不影响行号和断点 */
export function staticBlueprints(stats: LowerStats): { transform: NodeTransform; epilogue(): string } {
  const found = new Map<string, Spec[]>(), pending = new WeakMap<object, Lowered>();
  const rewrite = (parent: Ast) => {
    parent.children.forEach((n: Ast, i: number) => {
      if (n.type !== ELEMENT) return;
      const hit = lower(n);
      if (!hit) { if (!isNative(n) || !KIND[n.tag]) rewrite(n); return; } // <Text>、<Button> 里面只取文字，不往里找
      const tag = `__bp:${createHash('sha1').update(JSON.stringify(hit.spec)).digest('hex').slice(0, 10)}`;
      if (!found.has(tag)) { found.set(tag, hit.spec); stats.blueprints++; }
      stats.nodes += hit.spec.length;
      stats.slots += hit.slots.length;
      // 标签名带内容哈希：两份不同的蓝图在 Vue 眼里是两种元素，绝不会就地复用。插值先当子节点放着，等 Vue 翻译完再收进 bpSlots
      const next = { ...n, tag, isSelfClosing: false, children: hit.slots.flat().filter(p => typeof p !== 'string') };
      if (hit.slots.length) pending.set(next, hit);
      parent.children[i] = next;
    });
  };
  return {
    transform: node => {
      if ((node as Ast).type === ROOT) rewrite(node);
      const hit = pending.get(node);
      if (!hit) return;
      return () => { // 子节点已经翻译完，自己还没生成代码
        const el = node as Ast, loc = el.loc, exp: Ast[] = ['['];
        hit.slots.forEach((parts, i) => {
          if (i) exp.push(', ');
          parts.forEach((p, k) => { if (k) exp.push(' + '); exp.push(typeof p === 'string' ? JSON.stringify(p) : p); }); // 插值节点生成 _toDisplayString(…)，一定是字符串
        });
        exp.push(']');
        el.children = [];
        el.props.push({
          type: DIRECTIVE, name: 'bind', rawName: ':bpSlots', modifiers: [], loc,
          arg: { type: SIMPLE, content: 'bpSlots', isStatic: true, constType: 3, loc },
          exp: { type: COMPOUND, children: exp, loc },
        });
      };
    },
    epilogue: () => (found.size
      ? `\nimport { defineStaticBlueprint as _bp } from 'vue';\n${[...found].map(([tag, spec]) => `_bp(${JSON.stringify(tag)}, ${JSON.stringify(spec)});`).join('\n')}`
      : ''),
  };
}
