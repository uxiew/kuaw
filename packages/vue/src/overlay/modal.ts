// 微内核模态焦点陷阱 LIFO 栈（CMD_MODAL）、首输入框检索与包装组件 UID 探测。
import { Comment, type ComponentInternalInstance } from '@vue/runtime-core';
import { FLAG, KIND, setModalRoot } from '@kuaw/runtime';
import type { HostNode } from '../renderer.ts';

const stacks = new Map<number, number[]>(); // 每个窗口一摞（键是 <Window> 的编号，0 = 主窗口）：一个窗口里弹对话框，不能挡住别的窗口
const stackOf = (win: number) => stacks.get(win) ?? stacks.set(win, []).get(win)!;

export function pushModalRoot(id: number, win = 0): void {
  if (!id) return;
  const modalStack = stackOf(win), idx = modalStack.indexOf(id);
  if (idx >= 0) modalStack.splice(idx, 1);
  modalStack.push(id);
  void setModalRoot(id, win);
}

export function popModalRoot(id: number, win = 0): void {
  if (!id) return;
  const modalStack = stackOf(win), wasTop = modalStack[modalStack.length - 1] === id, idx = modalStack.indexOf(id);
  if (idx >= 0) modalStack.splice(idx, 1);
  if (wasTop) {
    const nextTop = modalStack[modalStack.length - 1] ?? 0;
    void setModalRoot(nextTop, win);
  }
  if (!modalStack.length) stacks.delete(win);
}

export function findFirstInput(node: HostNode | null): HostNode | null {
  if (!node || (node.flags & FLAG.HIDE)) return null;
  if (node.kind === KIND.INPUT && node.id) return node;
  for (let c = node.first; c; c = c.next) {
    const hit = findFirstInput(c);
    if (hit) return hit;
  }
  return null;
}

export function detectDialogWrapperUid(inst: ComponentInternalInstance | null): number {
  const parent = inst?.parent;
  if (!parent) return -1;
  const sub = parent.subTree;
  if (!sub) return -1;
  if (sub === inst.vnode || sub.component === inst) return parent.uid;
  if (Array.isArray(sub.children)) {
    const real = sub.children.filter((c: any) => c && typeof c === 'object' && c.type !== Comment);
    if (real.length === 1 && (real[0] === inst.vnode || (real[0] as any).component === inst)) return parent.uid;
  }
  return -1;
}
