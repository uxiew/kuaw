// 虚拟表格列契约、16 位可变样式与蓝图复用池（防止可拖拽/可横向平移表格反复挂载耗尽 65535 样式编号）。
import type { StyleProps } from '@kuaw/runtime';
import type { PointerModifiers } from '../primitives.ts';

export type SortOrder = 'asc' | 'desc' | null;
export type ColumnPin = 'left' | 'right';

export interface SortState {
  /** 当前排序列在 columns 中的原始下标（未激活排序时为 -1） */
  readonly column: number;
  readonly key?: string;
  readonly order: SortOrder;
}

export interface Column<T> {
  /** 列标题（任一列提供 title 时，VirtualTable 自动渲染与数据列宽实时同步的内置表头栏） */
  title?: string;
  /** 表头文字附加样式类（默认自动继承列上的 text-right / text-center 对齐） */
  headerClass?: string;
  /** 取哪个字段；要加工就用 text */
  key?: keyof T & string;
  text?: (row: T, index: number) => string;
  /** 初始列宽（DIP）；不写就自动伸缩填满剩余空间（grow） */
  width?: number;
  /** 拖拽调整列宽时的最小宽度（默认 40 DIP） */
  minWidth?: number;
  /** 拖拽调整列宽时的最大宽度（默认 640 DIP） */
  maxWidth?: number;
  /** 是否允许拖拽表头列右侧手柄实时调整列宽（原地更新 sid，2 万行表 0 行数据重传） */
  resizable?: boolean;
  /** 是否支持点击表头三态排序（asc ↑ → desc ↓ → null 恢复原序），支持传入自定义比较函数 */
  sortable?: boolean | ((a: T, b: T) => number);
  /** 首尾冻结列（'left' 固定左侧、'right' 固定右侧，与非冻结区之间自动生成 1px 分隔竖线，横向平移列时稳固不动） */
  pinned?: ColumnPin;
  class?: string;
  /** 这一格的样式类，叠加在 class 上（如异常状态码标红） */
  cellClass?: (row: T, index: number) => string | undefined;
}

export type BpPart =
  | { kind: 'col'; origIdx: number; centerPos: number; isLast: boolean }
  | { kind: 'div'; id: 'left' | 'right'; isLast: boolean }
  | { kind: 'spacer'; isLast: boolean };

export interface DedicatedBlueprint {
  bp: number;
  colSids: number[];
  spacerSid: number;
  extra: Map<string, number>[];
}

export const SLOTS = 256;
export const FIRST = 500;
export const CHUNK = 2000;
export const GAP_PX = 8;

export const COLLAPSED_STYLE: StyleProps = {
  width: 0.001,
  maxWidth: 0.001,
  minWidth: 0,
  padding: 0,
  margin: 0,
  color: '#00000000',
  backgroundColor: '#00000000',
};

export const EMPTY_MODS: PointerModifiers = {
  mods: 0, ctrlKey: false, metaKey: false, altKey: false, shiftKey: false, modKey: false,
};

const NUM_UNIT_RE = /^\s*-?\d+(?:\.\d+)?(?:\s*(?:ms|s|%|b|kb|mb|gb))?\s*$/i;
const sharedBlueprints = new Map<string, number>();
const idleDedicated = new Map<string, DedicatedBlueprint[]>();

export function getSharedBlueprint(shape: string): number | undefined {
  return sharedBlueprints.get(shape);
}

export function setSharedBlueprint(shape: string, bp: number): void {
  sharedBlueprints.set(shape, bp);
}

export function acquireDedicatedBlueprint(shape: string): DedicatedBlueprint | undefined {
  return idleDedicated.get(shape)?.pop();
}

export function recycleDedicatedBlueprint(shape: string, use: DedicatedBlueprint): void {
  const list = idleDedicated.get(shape);
  if (list) list.push(use);
  else idleDedicated.set(shape, [use]);
}

export function defaultCompare<T>(col: Column<T>, a: T, b: T): number {
  if (col.key) {
    const va = (a as any)?.[col.key], vb = (b as any)?.[col.key];
    if (typeof va === 'number' && typeof vb === 'number') return va - vb;
  }
  const sa = col.text ? col.text(a, 0) : String((a as any)?.[col.key!] ?? '');
  const sb = col.text ? col.text(b, 0) : String((b as any)?.[col.key!] ?? '');
  if (NUM_UNIT_RE.test(sa) && NUM_UNIT_RE.test(sb)) {
    const na = parseFloat(sa), nb = parseFloat(sb);
    if (Number.isFinite(na) && Number.isFinite(nb)) return na - nb;
  }
  return sa < sb ? -1 : sa > sb ? 1 : 0;
}

export function headerAlignOf(cls?: string): string {
  if (!cls) return '';
  if (/\btext-right\b/.test(cls)) return 'text-right';
  if (/\btext-center\b/.test(cls)) return 'text-center';
  return '';
}
