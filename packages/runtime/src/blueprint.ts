// 编译期静态蓝图：kuaw 的 SFC 编译器把"结构写死、只有文字和样式会变"的子树提成一份蓝图（见 packages/cli/src/blueprint.ts）。
// 蓝图第一次用到时发一条 OP_DEFBP，之后每挂载一份只要一条 OP_INST，C 端自己展开整棵子树。
import { allocBlueprintId, batch, FLAG, KIND, OP, SLOT } from './protocol.ts';
import { hold, sidOf, TAG_STYLE, type StyleProps } from './style.ts';

/** [节点种类, 父节点在蓝图里的序号, 样式类, 文字, 样式会变]。文字是字符串 = 写死的；0 = 动态槽，每份实例自己给；null 或不写 = 没有文字。
 *  最后一项是 1 = 样式也由每份实例自己给，样式类那一项就是空的 */
export type BlueprintNode = readonly [kind: number, parent: number, cls: string, text?: string | 0 | null, dyn?: 1];
/** 样式槽的值：只有 class 时是拼好的字符串，带 style 时是一对 */
export type BlueprintSlot = string | readonly [cls: string, style: StyleProps | null];
export interface StaticBlueprint {
  readonly nodes: readonly BlueprintNode[];
  /** 第 i 个动态槽落在蓝图里的第几个节点；nth 是第几个样式槽，-1 = 文字槽 */
  readonly slots: readonly { at: number; nth: number }[];
  /** 根节点的样式编号，发过 OP_DEFBP 之后才有效 */
  sid: number;
  /** -1 = 还没发给 C */
  id: number;
}
const known = new Map<string, StaticBlueprint>();

/** 登记一份蓝图，只记账不发指令：没用到的页面不该占启动时间。tag 带内容哈希，内容相同的几处共用一份 */
export function defineStaticBlueprint(tag: string, nodes: readonly BlueprintNode[]) {
  if (known.has(tag)) return;
  const slots: { at: number; nth: number }[] = [];
  let nth = 0;
  nodes.forEach((n, at) => { if (n[3] === 0) slots.push({ at, nth: -1 }); if (n[4]) slots.push({ at, nth: nth++ }); });
  known.set(tag, { nodes, slots, sid: 0, id: -1 });
}
export const staticBlueprint = (tag: string): StaticBlueprint | undefined => known.get(tag);

/** 确保 C 端已经有这份蓝图，返回编号。样式编号永久 hold：蓝图定义后不能改，C 端会一直拿着它们。
 *  换主题不用管这里，C 端按样式编号重画 */
export function ensureBlueprint(bp: StaticBlueprint): number {
  if (bp.id >= 0) return bp.id;
  const words: (number | string)[] = [allocBlueprintId(), bp.nodes.length];
  bp.nodes.forEach(([kind, parent, cls, text, dyn], i) => {
    const sid = hold(sidOf(TAG_STYLE[kind] ?? '', cls));
    if (!i) bp.sid = sid;
    words.push(kind, parent, sid | (kind === KIND.BUTTON ? FLAG.CLICK : 0), (text == null ? 0 : text === 0 ? SLOT.TEXT : SLOT.STATIC) | (dyn ? SLOT.STYLE : 0), text || '');
  });
  batch.words(OP.DEFBP, words);
  return (bp.id = words[0] as number);
}
