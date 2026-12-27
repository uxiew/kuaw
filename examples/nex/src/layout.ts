// 不可变递归二分分屏树模型（对标 Nex 水平/垂直任意嵌套分屏、空间方向寻路与动态拖拽比例）：
export type SplitDirection = 'horizontal' | 'vertical';
export type NavDirection = 'left' | 'right' | 'up' | 'down';

export interface PaneLeaf {
  readonly kind: 'leaf';
  readonly paneId: number;
}

export interface PaneSplit {
  readonly kind: 'split';
  readonly id: string;
  readonly direction: SplitDirection;
  /** 首栏像素尺寸（由 <Split> 拖拽动态更新；默认按 0.5 比例在渲染层自适应） */
  readonly ratio: number;
  readonly first: LayoutNode;
  readonly second: LayoutNode;
}

export type LayoutNode = PaneLeaf | PaneSplit;

let nextSplitSeq = 1;

export function makeLeaf(paneId: number): PaneLeaf {
  return { kind: 'leaf', paneId };
}

export function collectPaneIds(node: LayoutNode, out: number[] = []): number[] {
  if (node.kind === 'leaf') {
    out.push(node.paneId);
  } else {
    collectPaneIds(node.first, out);
    collectPaneIds(node.second, out);
  }
  return out;
}

export function hasPaneId(node: LayoutNode, paneId: number): boolean {
  if (node.kind === 'leaf') return node.paneId === paneId;
  return hasPaneId(node.first, paneId) || hasPaneId(node.second, paneId);
}

export function splitLeaf(
  node: LayoutNode,
  targetPaneId: number,
  newPaneId: number,
  direction: SplitDirection,
): LayoutNode {
  if (node.kind === 'leaf') {
    if (node.paneId !== targetPaneId) return node;
    return {
      kind: 'split',
      id: `sp-${nextSplitSeq++}`,
      direction,
      ratio: 0.5,
      first: node,
      second: makeLeaf(newPaneId),
    };
  }
  const f = splitLeaf(node.first, targetPaneId, newPaneId, direction);
  if (f !== node.first) return { ...node, first: f };
  const s = splitLeaf(node.second, targetPaneId, newPaneId, direction);
  if (s !== node.second) return { ...node, second: s };
  return node;
}

export function removeLeaf(node: LayoutNode, targetPaneId: number): LayoutNode | null {
  if (node.kind === 'leaf') {
    return node.paneId === targetPaneId ? null : node;
  }
  const f = removeLeaf(node.first, targetPaneId);
  const s = removeLeaf(node.second, targetPaneId);
  if (!f && !s) return null;
  if (!f) return s;
  if (!s) return f;
  if (f === node.first && s === node.second) return node;
  return { ...node, first: f, second: s };
}

export function updateSplitRatio(node: LayoutNode, splitId: string, ratio: number): LayoutNode {
  if (node.kind === 'leaf') return node;
  const clamped = Math.min(0.85, Math.max(0.15, ratio));
  if (node.id === splitId) {
    return { ...node, ratio: clamped };
  }
  const f = updateSplitRatio(node.first, splitId, clamped);
  if (f !== node.first) return { ...node, first: f };
  const s = updateSplitRatio(node.second, splitId, clamped);
  if (s !== node.second) return { ...node, second: s };
  return node;
}

interface NormBox {
  readonly paneId: number;
  readonly x: number;
  readonly y: number;
  readonly w: number;
  readonly h: number;
}

function projectBoxes(node: LayoutNode, x = 0, y = 0, w = 1, h = 1, out: NormBox[] = []): NormBox[] {
  if (node.kind === 'leaf') {
    out.push({ paneId: node.paneId, x, y, w, h });
    return out;
  }
  if (node.direction === 'horizontal') {
    const w1 = w * node.ratio;
    projectBoxes(node.first, x, y, w1, h, out);
    projectBoxes(node.second, x + w1, y, w - w1, h, out);
  } else {
    const h1 = h * node.ratio;
    projectBoxes(node.first, x, y, w, h1, out);
    projectBoxes(node.second, x, y + h1, w, h - h1, out);
  }
  return out;
}

/** 归一化空间几何邻接寻路：按方向（左/右/上/下）定位距离最近的目标分屏窗格 */
export function findAdjacentPane(root: LayoutNode, currentPaneId: number, dir: NavDirection): number | null {
  const boxes = projectBoxes(root);
  const cur = boxes.find(b => b.paneId === currentPaneId);
  if (!cur || boxes.length <= 1) return null;

  const cx = cur.x + cur.w * 0.5;
  const cy = cur.y + cur.h * 0.5;
  let bestId: number | null = null;
  let bestDist = Infinity;

  for (const cand of boxes) {
    if (cand.paneId === currentPaneId) continue;
    const tx = cand.x + cand.w * 0.5;
    const ty = cand.y + cand.h * 0.5;
    if (dir === 'left' && tx >= cur.x + 1e-4) continue;
    if (dir === 'right' && tx <= cur.x + cur.w - 1e-4) continue;
    if (dir === 'up' && ty >= cur.y + 1e-4) continue;
    if (dir === 'down' && ty <= cur.y + cur.h - 1e-4) continue;

    const primary = (dir === 'left' || dir === 'right') ? Math.abs(tx - cx) : Math.abs(ty - cy);
    const cross = (dir === 'left' || dir === 'right') ? Math.abs(ty - cy) * 2.2 : Math.abs(tx - cx) * 2.2;
    const score = primary + cross;
    if (score < bestDist) {
      bestDist = score;
      bestId = cand.paneId;
    }
  }
  return bestId;
}
