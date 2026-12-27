// 双层虚拟化组件族聚合出口（插槽型 <VirtualList> 与 C 微内核托管零白屏 <VirtualTable>）。
import type { DefineSetupFnComponent } from '@vue/runtime-core';

export {
  escapeCsvCell, escapeTsvCell, serializeDelimitedRows,
  type DelimitedColumnLike, type DelimitedExportOptions, type DelimitedFormat,
} from './virtual/delimited.ts';
export { type Column, type ColumnPin, type SortOrder, type SortState } from './virtual/pool.ts';
export { VirtualList } from './virtual/VirtualList.ts';
export { VirtualTable, type VirtualTableHandle, type VirtualTableProps } from './virtual/VirtualTable.ts';
export type { DefineSetupFnComponent };
