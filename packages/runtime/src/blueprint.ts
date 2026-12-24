// 编译期静态蓝图：kuaw 的 SFC 编译器把"结构和样式都写死、只有文字会变"的子树提成一份蓝图（见 packages/cli/src/blueprint.ts）。
// 蓝图第一次用到时发一条 OP_DEFBP，之后每挂载一份只要一条 OP_INST，C 端自己展开整棵子树。
import { allocBlueprintId, batch, FLAG, KIND, OP, SLOT } from './protocol.ts';
import { hold, sidOf, TAG_STYLE } from './style.ts';

/** [节点种类, 父节点在蓝图里的序号, 样式类, 文字]。文字是字符串 = 写死的；0 = 动态槽，每份实例自己给；不写 = 没有文字 */
export type BlueprintNode = readonly [kind: number, parent: number, cls: string, text?: string | 0];
export interface StaticBlueprint {
  readonly nodes: readonly BlueprintNode[];
  /** 第 i 个动态文字槽落在蓝图里的第几个节点 */
  readonly slots: readonly number[];
  /** 根节点的样式编号，发过 OP_DEFBP 之后才有效 */
  sid: number;
  /** -1 = 还没发给 C */
  id: number;
}
const known = new Map<string, StaticBlueprint>();

/** 登记一份蓝图，只记账不发指令：没用到的页面不该占启动时间。tag 带内容哈希，内容相同的几处共用一份 */
export function defineStaticBlueprint(tag: string, nodes: readonly BlueprintNode[]) {
  if (!known.has(tag)) known.set(tag, { nodes, slots: nodes.flatMap((n, i) => (n[3] === 0 ? [i] : [])), sid: 0, id: -1 });
}
export const staticBlueprint = (tag: string): StaticBlueprint | undefined => known.get(tag);

/** 确保 C 端已经有这份蓝图，返回编号。样式编号永久 hold：蓝图定义后不能改，C 端会一直拿着它们。
 *  换主题不用管这里，C 端按样式编号重画 */
export function ensureBlueprint(bp: StaticBlueprint): number {
  if (bp.id >= 0) return bp.id;
  const words: (number | string)[] = [allocBlueprintId(), bp.nodes.length];
  bp.nodes.forEach(([kind, parent, cls, text], i) => {
    const sid = hold(sidOf(TAG_STYLE[kind] ?? '', cls));
    if (!i) bp.sid = sid;
    words.push(kind, parent, sid | (kind === KIND.BUTTON ? FLAG.CLICK : 0), text === undefined ? 0 : text === 0 ? SLOT.TEXT : SLOT.STATIC, text || '');
  });
  batch.words(OP.DEFBP, words);
  return (bp.id = words[0] as number);
}
