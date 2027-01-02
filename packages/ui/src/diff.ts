// @kuaw/ui 原生零 WebView 代码变更对比视图（<DiffView>）：
// - 支持 Unified 单栏与 Split 双栏并排两种对比模式实时切换；
// - 内置单遍线性 Unified Git Diff 解析、词元级 LCS 行内词级差异高亮、长未改动上下文折叠/展开、文件筛选与行点击跳转；
// - 模块顶层零副作用执行，未引用时 100% 树摇剥离。
import {
  computed, defineComponent, h, shallowRef, watch,
  type PropType, type SlotsType, type VNodeChild,
} from '@vue/runtime-core';
import type { SpanRange, StyleProps } from '@kuaw/runtime';
import { highlightMatches, type BaseProps, type ClickEvent } from '@kuaw/vue';
import { Badge, Empty } from './display.ts';
import { UiButton } from './forms.ts';
import { UiIcon } from './icons.ts';
import { SegmentedControl, type SegmentOption } from './navigation.ts';
import { ensureUiTokens } from './tokens.ts';

export type DiffViewMode = 'unified' | 'split';

export interface DiffLine {
  readonly kind: 'add' | 'del' | 'ctx';
  readonly oldNo: number | null;
  readonly newNo: number | null;
  readonly text: string;
  readonly spans?: readonly SpanRange[];
}

export interface DiffSplitRow {
  readonly left: DiffLine | null;
  readonly right: DiffLine | null;
}

export type DiffRenderChunk =
  | { readonly kind: 'line'; readonly index: number; readonly line: DiffLine }
  | {
      readonly kind: 'fold';
      readonly id: string;
      readonly count: number;
      readonly startOldNo: number;
      readonly endOldNo: number;
      readonly startNewNo: number;
      readonly endNewNo: number;
      readonly lines: readonly DiffLine[];
    };

export type DiffSplitChunk =
  | { readonly kind: 'row'; readonly index: number; readonly row: DiffSplitRow }
  | {
      readonly kind: 'fold';
      readonly id: string;
      readonly count: number;
      readonly startOldNo: number;
      readonly endOldNo: number;
      readonly startNewNo: number;
      readonly endNewNo: number;
      readonly rows: readonly DiffSplitRow[];
    };

export interface DiffHunk {
  readonly header: string;
  readonly startNewLine: number;
  readonly lines: readonly DiffLine[];
}

export interface DiffFileCard {
  readonly path: string;
  readonly oldPath: string;
  readonly status: 'modified' | 'added' | 'deleted' | 'renamed';
  readonly adds: number;
  readonly dels: number;
  readonly hunks: readonly DiffHunk[];
}

export interface ParsedDiffDocument {
  readonly preamble: string;
  readonly files: readonly DiffFileCard[];
  readonly totalAdds: number;
  readonly totalDels: number;
}

export interface DiffLineClickPayload {
  readonly file: DiffFileCard;
  readonly line: DiffLine;
  readonly side: 'old' | 'new';
  readonly lineNumber: number;
}

export interface DiffViewProps extends Pick<BaseProps, 'class' | 'style' | 'ariaLabel'> {
  /** Unified Git Diff 原始补丁文本（若已预先解析也可直接传 document） */
  diff?: string;
  /** 预解析的 Diff 文档结构（优先于 diff 字符串，避免工具栏与正文重复解析） */
  document?: ParsedDiffDocument | null;
  /** 对比视图模式：'unified' 单栏（默认）或 'split' 双栏并排（支持 v-model:mode） */
  mode?: DiffViewMode;
  /** 非受控初始对比视图模式 */
  defaultMode?: DiffViewMode;
  /** 是否在顶部显示内置 单栏/双栏 模式切换器（默认 true） */
  showModeSwitch?: boolean;
  /** 多文件补丁是否显示文件筛选胶囊栏（默认 true） */
  showFileFilter?: boolean;
  /** 搜索/过滤关键字（自动过滤不匹配文件并对命中文本做高亮着色） */
  searchQuery?: string;
  /** 未改动上下文保留半径（默认 3，连续未改动行数 >= 2*radius+2 时自动折叠） */
  contextRadius?: number;
  /** 文件卡片右上角外部打开按钮文案（传入如 "打开文件" 时渲染按钮并触发 @open-file） */
  openFileLabel?: string;
  /** 无匹配或工作区干净时的空状态主标题 */
  emptyTitle?: string;
  /** 空状态补充说明 */
  emptyDescription?: string;
  /** 是否使用内置 ScrollView 包裹（默认 true；外层已有滚动容器时可传 false） */
  scrollable?: boolean;
}

interface WordToken {
  readonly start: number;
  readonly end: number;
  readonly tok: string;
}

const isIdentChar = (c: number) =>
  (c >= 65 && c <= 90) || (c >= 97 && c <= 122) || (c >= 48 && c <= 57) || c === 95 || c === 36;

function fileBaseName(filePath: string): string {
  const idx = Math.max(filePath.lastIndexOf('/'), filePath.lastIndexOf('\\'));
  return idx >= 0 ? filePath.slice(idx + 1) : filePath;
}

function tokenizeDiffWords(text: string): WordToken[] {
  const out: WordToken[] = [];
  const n = text.length;
  let i = 0;
  while (i < n) {
    const c = text.charCodeAt(i);
    if (isIdentChar(c)) {
      let j = i + 1;
      while (j < n && isIdentChar(text.charCodeAt(j))) j++;
      out.push({ start: i, end: j, tok: text.slice(i, j) });
      i = j;
      continue;
    }
    if (c === 32 || c === 9) {
      let j = i + 1;
      while (j < n && (text.charCodeAt(j) === 32 || text.charCodeAt(j) === 9)) j++;
      out.push({ start: i, end: j, tok: text.slice(i, j) });
      i = j;
      continue;
    }
    const step = c >= 0xd800 && c <= 0xdbff && i + 1 < n ? 2 : 1;
    out.push({ start: i, end: i + step, tok: text.slice(i, i + step) });
    i += step;
  }
  return out;
}

function buildChangedTokenSpans(
  tokens: readonly WordToken[],
  keptMask: Uint8Array,
  bgColor: `#${string}`,
): { spans: SpanRange[]; changedChars: number } {
  const spans: SpanRange[] = [];
  let changedChars = 0;
  let runStart = -1;
  let runEnd = -1;
  for (let i = 0; i < tokens.length; i++) {
    if (keptMask[i]) {
      if (runStart >= 0) {
        spans.push({ start: runStart, end: runEnd, backgroundColor: bgColor, bold: true });
        runStart = -1;
      }
      continue;
    }
    const t = tokens[i]!;
    changedChars += t.end - t.start;
    if (runStart < 0) runStart = t.start;
    runEnd = t.end;
  }
  if (runStart >= 0) {
    spans.push({ start: runStart, end: runEnd, backgroundColor: bgColor, bold: true });
  }
  return { spans, changedChars };
}

function computeWordDiffPair(
  delText: string,
  addText: string,
): { delSpans: SpanRange[]; addSpans: SpanRange[] } | null {
  if (!delText || !addText || delText === addText || delText.length > 600 || addText.length > 600) return null;
  const dToks = tokenizeDiffWords(delText);
  const aToks = tokenizeDiffWords(addText);
  let pre = 0;
  const minLen = Math.min(dToks.length, aToks.length);
  while (pre < minLen && dToks[pre]!.tok === aToks[pre]!.tok) pre++;
  let suf = 0;
  while (
    suf < dToks.length - pre &&
    suf < aToks.length - pre &&
    dToks[dToks.length - 1 - suf]!.tok === aToks[aToks.length - 1 - suf]!.tok
  ) {
    suf++;
  }
  const dKept = new Uint8Array(dToks.length);
  const aKept = new Uint8Array(aToks.length);
  for (let i = 0; i < pre; i++) { dKept[i] = 1; aKept[i] = 1; }
  for (let i = 0; i < suf; i++) {
    dKept[dToks.length - 1 - i] = 1;
    aKept[aToks.length - 1 - i] = 1;
  }
  const dMidLen = dToks.length - pre - suf;
  const aMidLen = aToks.length - pre - suf;
  if (dMidLen > 0 && aMidLen > 0 && dMidLen <= 80 && aMidLen <= 80) {
    const cols = aMidLen + 1;
    const dp = new Uint16Array((dMidLen + 1) * cols);
    for (let i = dMidLen - 1; i >= 0; i--) {
      const dTok = dToks[pre + i]!.tok;
      for (let j = aMidLen - 1; j >= 0; j--) {
        dp[i * cols + j] = dTok === aToks[pre + j]!.tok
          ? (dp[(i + 1) * cols + (j + 1)]! + 1)
          : Math.max(dp[(i + 1) * cols + j]!, dp[i * cols + (j + 1)]!);
      }
    }
    let i = 0;
    let j = 0;
    while (i < dMidLen && j < aMidLen) {
      if (dToks[pre + i]!.tok === aToks[pre + j]!.tok) {
        dKept[pre + i] = 1;
        aKept[pre + j] = 1;
        i++;
        j++;
      } else if (dp[(i + 1) * cols + j]! >= dp[i * cols + (j + 1)]!) {
        i++;
      } else {
        j++;
      }
    }
  }
  const delRes = buildChangedTokenSpans(dToks, dKept, '#ef44444d');
  const addRes = buildChangedTokenSpans(aToks, aKept, '#22c55e4d');
  const sharedDel = delText.length - delRes.changedChars;
  const sharedAdd = addText.length - addRes.changedChars;
  const minLine = Math.min(delText.length, addText.length);
  if (Math.min(sharedDel, sharedAdd) < minLine * 0.22 && pre + suf < 2) return null;
  return { delSpans: delRes.spans, addSpans: addRes.spans };
}

function annotateHunkWordDiffs(lines: DiffLine[]): void {
  let i = 0;
  while (i < lines.length) {
    if (lines[i]!.kind !== 'del') { i++; continue; }
    const delStart = i;
    while (i < lines.length && lines[i]!.kind === 'del') i++;
    const delEnd = i;
    const addStart = i;
    while (i < lines.length && lines[i]!.kind === 'add') i++;
    const addEnd = i;
    const pairs = Math.min(delEnd - delStart, addEnd - addStart);
    for (let p = 0; p < pairs; p++) {
      const dIdx = delStart + p;
      const aIdx = addStart + p;
      const dLine = lines[dIdx]!;
      const aLine = lines[aIdx]!;
      const pair = computeWordDiffPair(dLine.text, aLine.text);
      if (!pair) continue;
      if (pair.delSpans.length > 0) lines[dIdx] = { ...dLine, spans: pair.delSpans };
      if (pair.addSpans.length > 0) lines[aIdx] = { ...aLine, spans: pair.addSpans };
    }
  }
}

/** 将单栏 Diff Hunk 内超过阈值的连续未改动上下文折叠为可一键展开的片段 */
export function segmentDiffHunkLines(
  lines: readonly DiffLine[],
  hunkKey: string,
  contextRadius = 3,
): DiffRenderChunk[] {
  const out: DiffRenderChunk[] = [];
  const radius = Math.max(0, Math.round(contextRadius));
  const minFoldRun = radius * 2 + 2;
  let i = 0;
  while (i < lines.length) {
    if (lines[i]!.kind !== 'ctx') {
      out.push({ kind: 'line', index: i, line: lines[i]! });
      i++;
      continue;
    }
    const runStart = i;
    while (i < lines.length && lines[i]!.kind === 'ctx') i++;
    const runEnd = i;
    const runLen = runEnd - runStart;
    if (runLen >= minFoldRun) {
      for (let k = runStart; k < runStart + radius; k++) {
        out.push({ kind: 'line', index: k, line: lines[k]! });
      }
      const foldStart = runStart + radius;
      const foldEnd = runEnd - radius;
      const folded = lines.slice(foldStart, foldEnd);
      const first = folded[0]!;
      const last = folded[folded.length - 1]!;
      out.push({
        kind: 'fold',
        id: `${hunkKey}:${foldStart}`,
        count: folded.length,
        startOldNo: first.oldNo ?? 0,
        endOldNo: last.oldNo ?? 0,
        startNewNo: first.newNo ?? 0,
        endNewNo: last.newNo ?? 0,
        lines: folded,
      });
      for (let k = foldEnd; k < runEnd; k++) {
        out.push({ kind: 'line', index: k, line: lines[k]! });
      }
    } else {
      for (let k = runStart; k < runEnd; k++) {
        out.push({ kind: 'line', index: k, line: lines[k]! });
      }
    }
  }
  return out;
}

/** 将单个 Hunk 的行序列对齐为双栏并排（Split Side-by-Side）左右对照行 */
export function buildSplitDiffRows(lines: readonly DiffLine[]): DiffSplitRow[] {
  const rows: DiffSplitRow[] = [];
  let i = 0;
  while (i < lines.length) {
    const cur = lines[i]!;
    if (cur.kind === 'ctx') {
      rows.push({ left: cur, right: cur });
      i++;
      continue;
    }
    const dels: DiffLine[] = [];
    const adds: DiffLine[] = [];
    while (i < lines.length && lines[i]!.kind === 'del') dels.push(lines[i++]!);
    while (i < lines.length && lines[i]!.kind === 'add') adds.push(lines[i++]!);
    const count = Math.max(dels.length, adds.length);
    for (let k = 0; k < count; k++) {
      rows.push({ left: dels[k] ?? null, right: adds[k] ?? null });
    }
  }
  return rows;
}

/** 对双栏并排（Split）对照行做连续未改动上下文折叠分段 */
export function segmentSplitDiffRows(
  rows: readonly DiffSplitRow[],
  hunkKey: string,
  contextRadius = 3,
): DiffSplitChunk[] {
  const out: DiffSplitChunk[] = [];
  const radius = Math.max(0, Math.round(contextRadius));
  const minFoldRun = radius * 2 + 2;
  const isCtxRow = (r: DiffSplitRow) => r.left?.kind === 'ctx' && r.right?.kind === 'ctx';
  let i = 0;
  while (i < rows.length) {
    if (!isCtxRow(rows[i]!)) {
      out.push({ kind: 'row', index: i, row: rows[i]! });
      i++;
      continue;
    }
    const runStart = i;
    while (i < rows.length && isCtxRow(rows[i]!)) i++;
    const runEnd = i;
    if (runEnd - runStart >= minFoldRun) {
      for (let k = runStart; k < runStart + radius; k++) {
        out.push({ kind: 'row', index: k, row: rows[k]! });
      }
      const foldStart = runStart + radius;
      const foldEnd = runEnd - radius;
      const folded = rows.slice(foldStart, foldEnd);
      const first = folded[0]!.left!;
      const last = folded[folded.length - 1]!.left!;
      out.push({
        kind: 'fold',
        id: `${hunkKey}:s:${foldStart}`,
        count: folded.length,
        startOldNo: first.oldNo ?? 0,
        endOldNo: last.oldNo ?? 0,
        startNewNo: first.newNo ?? 0,
        endNewNo: last.newNo ?? 0,
        rows: folded,
      });
      for (let k = foldEnd; k < runEnd; k++) {
        out.push({ kind: 'row', index: k, row: rows[k]! });
      }
    } else {
      for (let k = runStart; k < runEnd; k++) {
        out.push({ kind: 'row', index: k, row: rows[k]! });
      }
    }
  }
  return out;
}

/** 解析 Unified Git Diff 或 git show 输出，生成带行内词级差异高亮与行号定位的文件变更卡片 */
export function parseUnifiedDiff(raw: string): ParsedDiffDocument {
  const lines = raw.replace(/\r\n/g, '\n').split('\n');
  const preambleLines: string[] = [];
  const files: {
    path: string;
    oldPath: string;
    status: 'modified' | 'added' | 'deleted' | 'renamed';
    adds: number;
    dels: number;
    hunks: { header: string; startNewLine: number; lines: DiffLine[] }[];
  }[] = [];

  let curFile: (typeof files)[number] | null = null;
  let curHunk: { header: string; startNewLine: number; lines: DiffLine[] } | null = null;
  let oldLine = 0;
  let newLine = 0;
  let totalAdds = 0;
  let totalDels = 0;

  for (const line of lines) {
    if (line.startsWith('diff --git ')) {
      const m = /^diff --git a\/(.+?) b\/(.+)$/.exec(line);
      curFile = {
        oldPath: m?.[1] ?? '',
        path: m?.[2] ?? line.slice(11).trim(),
        status: 'modified',
        adds: 0,
        dels: 0,
        hunks: [],
      };
      files.push(curFile);
      curHunk = null;
      continue;
    }
    if (!curFile) {
      if (line.trim()) preambleLines.push(line);
      continue;
    }
    if (line.startsWith('new file mode')) { curFile.status = 'added'; continue; }
    if (line.startsWith('deleted file mode')) { curFile.status = 'deleted'; continue; }
    if (line.startsWith('rename from ')) { curFile.status = 'renamed'; curFile.oldPath = line.slice(12).trim(); continue; }
    if (line.startsWith('rename to ')) { curFile.path = line.slice(10).trim(); continue; }
    if (line.startsWith('index ') || line.startsWith('--- ') || line.startsWith('+++ ')) {
      if (line.startsWith('+++ b/')) curFile.path = line.slice(6).trim();
      continue;
    }
    const hm = /^@@ -(\d+)(?:,\d+)? \+(\d+)(?:,\d+)? @@(.*)$/.exec(line);
    if (hm) {
      oldLine = Number(hm[1]) || 1;
      newLine = Number(hm[2]) || 1;
      curHunk = { header: line, startNewLine: newLine, lines: [] };
      curFile.hunks.push(curHunk);
      continue;
    }
    if (!curHunk) continue;
    if (line.startsWith('+')) {
      curHunk.lines.push({ kind: 'add', oldNo: null, newNo: newLine++, text: line.slice(1) });
      curFile.adds++;
      totalAdds++;
    } else if (line.startsWith('-')) {
      curHunk.lines.push({ kind: 'del', oldNo: oldLine++, newNo: null, text: line.slice(1) });
      curFile.dels++;
      totalDels++;
    } else if (line.startsWith(' ')) {
      curHunk.lines.push({ kind: 'ctx', oldNo: oldLine++, newNo: newLine++, text: line.slice(1) });
    }
  }

  for (const f of files) {
    for (const hk of f.hunks) annotateHunkWordDiffs(hk.lines);
  }

  return {
    preamble: preambleLines.slice(0, 12).join('\n'),
    files,
    totalAdds,
    totalDels,
  };
}

const MODE_OPTIONS: readonly SegmentOption<DiffViewMode>[] = [
  { label: '单栏', value: 'unified', icon: 'list' },
  { label: '双栏', value: 'split', icon: 'columns' },
];

export const DiffView = /* @__PURE__ */ defineComponent({
  name: 'DiffView',
  props: {
    diff: { type: String, default: '' },
    document: { type: Object as PropType<ParsedDiffDocument | null>, default: undefined },
    mode: { type: String as PropType<DiffViewMode>, default: undefined },
    defaultMode: { type: String as PropType<DiffViewMode>, default: 'unified' },
    showModeSwitch: { type: Boolean, default: true },
    showFileFilter: { type: Boolean, default: true },
    searchQuery: { type: String, default: '' },
    contextRadius: { type: Number, default: 3 },
    openFileLabel: { type: String, default: undefined },
    emptyTitle: { type: String, default: '无差异变更' },
    emptyDescription: { type: String, default: undefined },
    scrollable: { type: Boolean, default: true },
    ariaLabel: { type: String, default: '代码差异对比视图' },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: {
    'update:mode': (_mode: DiffViewMode) => true,
    'line-click': (_payload: DiffLineClickPayload) => true,
    'open-file': (_file: DiffFileCard) => true,
  },
  slots: Object as SlotsType<{
    fileActions?: { file: DiffFileCard };
  }>,
  setup(p, { emit, slots }) {
    ensureUiTokens();
    const innerMode = shallowRef<DiffViewMode>(p.defaultMode);
    const fileFilter = shallowRef('');
    const expandedFolds = shallowRef<Record<string, boolean>>({});

    const curMode = computed<DiffViewMode>(() => (p.mode !== undefined ? p.mode : innerMode.value));
    const parsedDoc = computed<ParsedDiffDocument>(() => p.document ?? parseUnifiedDiff(p.diff ?? ''));

    watch(
      () => [p.diff, p.document],
      () => {
        if (fileFilter.value && !parsedDoc.value.files.some(f => f.path === fileFilter.value)) {
          fileFilter.value = '';
        }
        expandedFolds.value = {};
      },
    );

    const visibleFiles = computed(() => {
      const q = p.searchQuery.trim().toLowerCase();
      return parsedDoc.value.files.filter(f => {
        if (fileFilter.value && f.path !== fileFilter.value) return false;
        if (!q) return true;
        return (
          f.path.toLowerCase().includes(q) ||
          f.hunks.some(hk => hk.lines.some(ln => ln.text.toLowerCase().includes(q)))
        );
      });
    });

    function setMode(next: DiffViewMode) {
      if (next === curMode.value) return;
      if (p.mode === undefined) innerMode.value = next;
      emit('update:mode', next);
    }

    function toggleFold(id: string) {
      expandedFolds.value = { ...expandedFolds.value, [id]: !expandedFolds.value[id] };
    }

    function buildSpans(ln: DiffLine): SpanRange[] | undefined {
      const q = p.searchQuery.trim();
      if (!ln.spans && !q) return undefined;
      const out = [...(ln.spans ?? []), ...(q && ln.text ? highlightMatches(ln.text, q) : [])];
      return out.length > 0 ? out : undefined;
    }

    function emitLineClick(file: DiffFileCard, ln: DiffLine, preferredSide: 'old' | 'new') {
      const lineNumber = preferredSide === 'old'
        ? (ln.oldNo ?? ln.newNo ?? 1)
        : (ln.newNo ?? ln.oldNo ?? 1);
      emit('line-click', { file, line: ln, side: preferredSide, lineNumber });
    }

    function renderUnifiedRow(file: DiffFileCard, ln: DiffLine, key: string | number): VNodeChild {
      const rowBg = ln.kind === 'add' ? 'bg-#22c55e1f' : ln.kind === 'del' ? 'bg-#ef44441f' : '';
      const sign = ln.kind === 'add' ? '+' : ln.kind === 'del' ? '-' : ' ';
      const textCol = ln.kind === 'add' ? 'text-success' : ln.kind === 'del' ? 'text-danger' : 'text-text';
      const spans = buildSpans(ln);
      const side: 'old' | 'new' = ln.kind === 'del' ? 'old' : 'new';
      return h('view', {
        key,
        role: 'button',
        hoverClass: 'bg-select',
        activeClass: 'bg-control',
        class: `row items-start px-8 py-1 gap-6 ${rowBg}`,
        onClick: () => emitLineClick(file, ln, side),
      }, [
        h('text', { class: 'w-32 text-11 mono text-muted text-right' }, ln.oldNo !== null ? String(ln.oldNo) : ''),
        h('text', { class: 'w-32 text-11 mono text-muted text-right' }, ln.newNo !== null ? String(ln.newNo) : ''),
        h('text', { class: `w-10 text-12 mono bold ${textCol}` }, sign),
        spans
          ? h('richtext', { text: ln.text || ' ', spans, class: `text-12 mono ${textCol} wrap grow` })
          : h('text', { class: `text-12 mono ${textCol} wrap grow` }, ln.text || ' '),
      ]);
    }

    function renderSplitCell(file: DiffFileCard, ln: DiffLine | null, side: 'old' | 'new'): VNodeChild {
      if (!ln) {
        return h('view', { class: 'row w-1 grow bg-control px-6 py-1' }, [
          h('text', { class: 'text-11 mono text-muted' }, ' '),
        ]);
      }
      const rowBg = ln.kind === 'add' ? 'bg-#22c55e1f' : ln.kind === 'del' ? 'bg-#ef44441f' : '';
      const sign = ln.kind === 'add' ? '+' : ln.kind === 'del' ? '-' : ' ';
      const textCol = ln.kind === 'add' ? 'text-success' : ln.kind === 'del' ? 'text-danger' : 'text-text';
      const lineNo = side === 'old' ? ln.oldNo : ln.newNo;
      const spans = buildSpans(ln);
      return h('view', {
        role: 'button',
        hoverClass: 'bg-select',
        activeClass: 'bg-control',
        class: `row items-start w-1 grow px-6 py-1 gap-6 ${rowBg}`,
        onClick: () => emitLineClick(file, ln, side),
      }, [
        h('text', { class: 'w-30 text-11 mono text-muted text-right' }, lineNo !== null ? String(lineNo) : ''),
        h('text', { class: `w-10 text-12 mono bold ${textCol}` }, sign),
        spans
          ? h('richtext', { text: ln.text || ' ', spans, class: `text-12 mono ${textCol} wrap grow` })
          : h('text', { class: `text-12 mono ${textCol} wrap grow` }, ln.text || ' '),
      ]);
    }

    function renderSplitRow(file: DiffFileCard, row: DiffSplitRow, key: string | number): VNodeChild {
      return h('view', { key, class: 'row items-stretch' }, [
        renderSplitCell(file, row.left, 'old'),
        h('view', { class: 'w-1 bg-line', ariaHidden: true }),
        renderSplitCell(file, row.right, 'new'),
      ]);
    }

    function renderFoldBanner(
      id: string,
      count: number,
      startNewNo: number,
      endNewNo: number,
      expanded: boolean,
    ): VNodeChild {
      const label = expanded
        ? `收起 ${count} 行未改动上下文`
        : `展开 ${count} 行未改动上下文 (L${startNewNo}–L${endNewNo})`;
      return h('view', {
        role: 'button',
        ariaLabel: label,
        hoverClass: 'bg-select',
        activeClass: 'bg-control',
        class: `row items-center gap-8 px-10 ${expanded ? 'py-2' : 'py-3'} bg-panel border-y`,
        onClick: (e: ClickEvent) => {
          e.stopPropagation();
          toggleFold(id);
        },
      }, [
        h(UiIcon, { name: expanded ? 'chevronUp' : 'chevronDown', size: 11, class: expanded ? 'text-muted' : 'text-accent' }),
        h('text', { class: 'text-11 mono text-muted' }, label),
      ]);
    }

    return () => {
      ensureUiTokens();
      const doc = parsedDoc.value;
      const mode = curMode.value;
      const hasMultiFiles = p.showFileFilter && doc.files.length > 1;
      const showTopBar = p.showModeSwitch || hasMultiFiles;
      const children: VNodeChild[] = [];

      if (doc.preamble) {
        children.push(
          h('view', { class: 'p-10 rounded-6 bg-panel border-1 border-line' }, [
            h('text', { class: 'text-11 mono text-muted wrap' }, doc.preamble),
          ]),
        );
      }

      if (showTopBar) {
        children.push(
          h('view', { class: 'row items-center justify-between wrap gap-8' }, [
            hasMultiFiles
              ? h('view', { class: 'row items-center wrap gap-6 grow' }, [
                  h(UiButton, {
                    variant: fileFilter.value === '' ? 'secondary' : 'outline',
                    size: 'xs',
                    label: `全部文件 (${doc.files.length})`,
                    onClick: () => { fileFilter.value = ''; },
                  }),
                  ...doc.files.map(f =>
                    h(UiButton, {
                      key: f.path,
                      variant: fileFilter.value === f.path ? 'secondary' : 'outline',
                      size: 'xs',
                      label: `${fileBaseName(f.path)} (+${f.adds}/-${f.dels})`,
                      onClick: () => { fileFilter.value = fileFilter.value === f.path ? '' : f.path; },
                    }),
                  ),
                ])
              : h('view', { class: 'row items-center gap-6' }, [
                  h(Badge, { tone: 'success', mono: true, label: `+${doc.totalAdds}` }),
                  h(Badge, { tone: 'danger', mono: true, label: `-${doc.totalDels}` }),
                ]),
            p.showModeSwitch
              ? h(SegmentedControl, {
                  modelValue: mode,
                  options: MODE_OPTIONS as SegmentOption<string>[],
                  size: 'xs',
                  ariaLabel: '切换单栏或双栏对比模式',
                  'onUpdate:modelValue': (v: string | number) => setMode(v as DiffViewMode),
                })
              : null,
          ]),
        );
      }

      if (visibleFiles.value.length === 0) {
        children.push(
          h(Empty, {
            icon: 'checkCircle',
            title: p.emptyTitle,
            description: p.emptyDescription,
          }),
        );
      } else {
        for (const file of visibleFiles.value) {
          const hasQuery = p.searchQuery.trim().length > 0;
          children.push(
            h('view', { key: file.path, class: 'col rounded-6 border-1 border-line bg-panel' }, [
              h('view', { class: 'row items-center justify-between px-10 h-28 bg-control border-b' }, [
                h('view', { class: 'row items-center gap-6 grow' }, [
                  h(Badge, {
                    tone: file.status === 'added' ? 'success' : file.status === 'deleted' ? 'danger' : 'accent',
                    mono: true,
                    label: file.status.toUpperCase(),
                  }),
                  h('text', { class: 'text-12 mono bold text-text ellipsis grow' },
                    file.status === 'renamed' && file.oldPath ? `${file.oldPath} → ${file.path}` : file.path),
                ]),
                h('view', { class: 'row items-center gap-6' }, [
                  h('text', { class: 'text-11 mono text-success' }, `+${file.adds}`),
                  h('text', { class: 'text-11 mono text-danger' }, `-${file.dels}`),
                  slots.fileActions?.({ file }),
                  p.openFileLabel
                    ? h(UiButton, {
                        variant: 'ghost',
                        size: 'xs',
                        icon: 'externalLink',
                        label: p.openFileLabel,
                        onClick: () => emit('open-file', file),
                      })
                    : null,
                ]),
              ]),
              ...file.hunks.map((hk, hi) => {
                const hunkKey = `${file.path}:${hi}`;
                if (mode === 'split') {
                  const splitRows = buildSplitDiffRows(hk.lines);
                  const chunks: DiffSplitChunk[] = hasQuery
                    ? splitRows.map((row, index) => ({ kind: 'row', index, row }))
                    : segmentSplitDiffRows(splitRows, hunkKey, p.contextRadius);
                  return h('view', { key: hi, class: 'col' }, [
                    h('view', { class: 'px-10 py-3 bg-surface border-b' }, [
                      h('text', { class: 'text-11 mono text-accent' }, hk.header),
                    ]),
                    ...chunks.map(chunk => {
                      if (chunk.kind === 'row') {
                        return renderSplitRow(file, chunk.row, chunk.index);
                      }
                      const isOpen = Boolean(expandedFolds.value[chunk.id]);
                      if (!isOpen) {
                        return h('view', { key: chunk.id }, [
                          renderFoldBanner(chunk.id, chunk.count, chunk.startNewNo, chunk.endNewNo, false),
                        ]);
                      }
                      return h('view', { key: chunk.id, class: 'col' }, [
                        renderFoldBanner(chunk.id, chunk.count, chunk.startNewNo, chunk.endNewNo, true),
                        ...chunk.rows.map((r, fi) => renderSplitRow(file, r, `${chunk.id}:${fi}`)),
                      ]);
                    }),
                  ]);
                }

                const chunks: DiffRenderChunk[] = hasQuery
                  ? hk.lines.map((line, index) => ({ kind: 'line', index, line }))
                  : segmentDiffHunkLines(hk.lines, hunkKey, p.contextRadius);
                return h('view', { key: hi, class: 'col' }, [
                  h('view', { class: 'px-10 py-3 bg-surface border-b' }, [
                    h('text', { class: 'text-11 mono text-accent' }, hk.header),
                  ]),
                  ...chunks.map(chunk => {
                    if (chunk.kind === 'line') {
                      return renderUnifiedRow(file, chunk.line, chunk.index);
                    }
                    const isOpen = Boolean(expandedFolds.value[chunk.id]);
                    if (!isOpen) {
                      return h('view', { key: chunk.id }, [
                        renderFoldBanner(chunk.id, chunk.count, chunk.startNewNo, chunk.endNewNo, false),
                      ]);
                    }
                    return h('view', { key: chunk.id, class: 'col' }, [
                      renderFoldBanner(chunk.id, chunk.count, chunk.startNewNo, chunk.endNewNo, true),
                      ...chunk.lines.map((ln, fi) => renderUnifiedRow(file, ln, `${chunk.id}:${fi}`)),
                    ]);
                  }),
                ]);
              }),
            ]),
          );
        }
      }

      const tag = p.scrollable ? 'scroll' : 'view';
      return h(tag, {
        selectable: true,
        ariaLabel: p.ariaLabel,
        class: `col grow p-12 gap-10 ${p.class ?? ''}`,
        style: p.style,
      }, children);
    };
  },
});
