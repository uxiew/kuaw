// RFC 4180 CSV 与制表符安全 TSV 纯函数导出格式化器（零 Vue 运行时耦合，独立可测）。
export type DelimitedFormat = 'tsv' | 'csv';

export interface DelimitedExportOptions {
  /** 是否包含表头首行（默认：任一列存在 title 时为 true） */
  includeHeader?: boolean;
  /** 为 true 时忽略当前选中集，导出当前视图全部行 */
  allRows?: boolean;
}

export interface DelimitedColumnLike<T> {
  readonly title?: string;
  readonly key?: keyof T & string;
  readonly text?: (row: T, index: number) => string;
}

export function escapeCsvCell(raw: string): string {
  return /[",\r\n]/.test(raw) ? `"${raw.replace(/"/g, '""')}"` : raw;
}

export function escapeTsvCell(raw: string): string {
  return raw.replace(/\r\n|\r|\n|\t/g, ' ');
}

export function serializeDelimitedRows<T>(
  data: readonly T[],
  indices: readonly number[],
  visualCols: readonly number[],
  cols: readonly DelimitedColumnLike<T>[],
  hasHeader: boolean,
  format: DelimitedFormat = 'tsv',
  options?: DelimitedExportOptions,
): string {
  if (!indices.length) return '';
  const sep = format === 'csv' ? ',' : '\t';
  const esc = format === 'csv' ? escapeCsvCell : escapeTsvCell;
  const lines: string[] = [];
  if (options?.includeHeader ?? hasHeader) {
    lines.push(visualCols.map(k => esc(String(cols[k]!.title ?? cols[k]!.key ?? ''))).join(sep));
  }
  for (const at of indices) {
    const r = data[at];
    if (r === undefined) continue;
    lines.push(
      visualCols.map(k => {
        const c = cols[k]!;
        const val = c.text ? c.text(r, at) : String((r as any)[c.key!] ?? '');
        return esc(val);
      }).join(sep),
    );
  }
  return lines.join('\n');
}
