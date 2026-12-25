// 内联富文本分段展平、UTF-16 → UTF-8 字节区间编码，以及零正则回溯风险的搜索命中染色（highlightMatches）与代码语法着色（highlightCode）。
import { drop, extractSpanPatch, hold, internSpanPatch, mergeSpanPatch, type Color, type SpanPatch, type StyleProps } from './style.ts';

export interface SpanStyle {
  class?: string;
  style?: StyleProps;
  color?: Color;
  backgroundColor?: Color;
  bold?: boolean;
  mono?: boolean;
}

/** 面向 JS/TS 业务的富文本区间：start / end 采用标准 JavaScript string 下标（UTF-16 码元），直接兼容 indexOf / slice / RegExp */
export interface SpanRange extends SpanStyle {
  start: number;
  end: number;
}

export interface RawPatchSpan {
  start: number; // JS string UTF-16 index
  end: number;   // JS string UTF-16 index
  patch: SpanPatch;
}

export interface EncodedSpans {
  /** OP.SPANS 负载词：[count, ...count × (startByte, byteLen, sid | mask << 16)] */
  words: number[];
  /** 本次分段表引用的驻留 sid 列表（供宿主节点成对 hold / drop，防止样式泄漏） */
  sids: number[];
  /** 用于脏比对的紧凑签名 */
  sig: string;
}

/** 将任意顺序、可能重叠或嵌套的 UTF-16 区间展平为严格递增不重叠区间（后出现的属性覆盖先出现的同名属性），再单遍换算为 UTF-8 字节区间 */
export function encodeRichSpans(text: string, raw: readonly RawPatchSpan[]): EncodedSpans {
  const n16 = text.length;
  if (!n16 || !raw.length) return { words: [0], sids: [], sig: '' };

  // 收集所有有效切分点，按扫描线合成不重叠分段
  const cutsSet = new Set<number>();
  const valid: { start: number; end: number; patch: SpanPatch }[] = [];
  for (const r of raw) {
    const st = Math.max(0, Math.min(n16, r.start | 0));
    const ed = Math.max(0, Math.min(n16, r.end | 0));
    if (ed <= st) continue;
    if (r.patch.fg === undefined && r.patch.bg === undefined && r.patch.bold === undefined && r.patch.mono === undefined) continue;
    cutsSet.add(st);
    cutsSet.add(ed);
    valid.push({ start: st, end: ed, patch: r.patch });
  }
  if (!valid.length) return { words: [0], sids: [], sig: '' };

  const cuts = [...cutsSet].sort((a, b) => a - b);
  // 确保切分点不劈开 UTF-16 高低代理对（例如 4 字节 Emoji）
  const safeCuts = cuts.map(pos => {
    if (pos > 0 && pos < n16) {
      const hi = text.charCodeAt(pos - 1), lo = text.charCodeAt(pos);
      if (hi >= 0xd800 && hi <= 0xdbff && lo >= 0xdc00 && lo <= 0xdfff) return pos - 1;
    }
    return pos;
  });

  const flat: { start: number; end: number; sid: number; mask: number }[] = [], held: number[] = [];
  // 从左往右扫，手里只留盖得住当前这一小段的区间。每一小段都去翻全部区间的话，32 KB 的 JSON 高亮要卡业务线程 3 秒
  const queue = valid.map((v, order) => ({ ...v, order })).sort((x, y) => x.start - y.start || x.order - y.order);
  let active: typeof queue = [], q = 0;
  for (let i = 0; i + 1 < safeCuts.length; i++) {
    const a = safeCuts[i]!, b = safeCuts[i + 1]!;
    if (b <= a) continue;
    active = active.filter(v => v.end >= b);
    const kept = active.length;
    for (; q < queue.length && queue[q]!.start <= a; q++) if (queue[q]!.end >= b) active.push(queue[q]!);
    if (kept && active.length > kept) active.sort((x, y) => x.order - y.order); // 谁盖谁看传进来的先后，不看起点
    let merged: SpanPatch | null = null;
    for (const v of active) merged = mergeSpanPatch(merged, v.patch);
    if (!merged) continue;
    const { sid, mask } = internSpanPatch(merged);
    if (!mask) continue;
    held.push(hold(sid)); // 后面几段还要申请编号，不占住会被回收掉重发，几种颜色就变成了同一种
    const prev = flat[flat.length - 1];
    if (prev && prev.end === a && prev.sid === sid && prev.mask === mask) {
      prev.end = b;
    } else {
      flat.push({ start: a, end: b, sid, mask });
    }
  }
  for (const sid of held) drop(sid); // 归还后排在回收队伍的最后，调用方马上 hold 就不会丢
  if (!flat.length) return { words: [0], sids: [], sig: '' };

  // 单遍线性扫描 text（UTF-16 → UTF-8 字节长度累计），O(text.length) 算出所有分段的 UTF-8 [startByte, byteLen]
  const words: number[] = [flat.length];
  const sids: number[] = [];
  let u16 = 0, u8 = 0;
  const advanceTo = (target16: number): number => {
    while (u16 < target16) {
      const c = text.charCodeAt(u16);
      if (c < 0x80) {
        u8 += 1;
        u16 += 1;
      } else if (c < 0x800) {
        u8 += 2;
        u16 += 1;
      } else if (c >= 0xd800 && c <= 0xdbff && u16 + 1 < n16) {
        const c2 = text.charCodeAt(u16 + 1);
        if (c2 >= 0xdc00 && c2 <= 0xdfff) {
          u8 += 4;
          u16 += 2;
          continue;
        }
        u8 += 3;
        u16 += 1;
      } else {
        u8 += 3;
        u16 += 1;
      }
    }
    return u8;
  };

  for (const seg of flat) {
    const b0 = advanceTo(seg.start);
    const b1 = advanceTo(seg.end);
    const blen = b1 - b0;
    if (blen <= 0) continue;
    const sm = (seg.sid | (seg.mask << 16)) >>> 0;
    words.push(b0, blen, sm);
    sids.push(seg.sid);
  }
  words[0] = sids.length;
  return { words, sids, sig: sids.length ? words.join(',') : '' };
}

export function spanRangesToRaw(ranges: readonly SpanRange[]): RawPatchSpan[] {
  const out: RawPatchSpan[] = [];
  for (const r of ranges) {
    if (r.end > r.start) out.push({ start: r.start, end: r.end, patch: extractSpanPatch(r) });
  }
  return out;
}

// ---------- 搜索关键字多词命中染色（零正则注入、支持大小写不敏感与重叠合并）----------
export interface HighlightMatchOptions {
  caseSensitive?: boolean;
}
const DEFAULT_MATCH_STYLE: SpanStyle = {
  color: 'accent',
  backgroundColor: '#facc1544',
  bold: true,
};

/** 转小写，但长度和原文一样。'İ' 转小写会变成两个码元，直接用 toLowerCase 的话它后面的下标全部错位 */
function fold(s: string): string {
  const low = s.toLowerCase();
  if (low.length === s.length) return low;
  let out = '';
  for (const ch of s) { const c = ch.toLowerCase(); out += c.length === ch.length ? c : ch; }
  return out;
}

export function highlightMatches(
  text: string,
  query: string | readonly string[],
  style: SpanStyle = DEFAULT_MATCH_STYLE,
  options?: HighlightMatchOptions,
): SpanRange[] {
  if (!text) return [];
  const list = (typeof query === 'string' ? [query] : query).filter(q => q.length > 0);
  if (!list.length) return [];
  const cs = !!options?.caseSensitive;
  const hay = cs ? text : fold(text);
  const hits: [number, number][] = [];

  for (const rawNeedle of list) {
    const needle = cs ? rawNeedle : fold(rawNeedle);
    if (!needle) continue;
    let from = 0;
    while (from <= hay.length - needle.length) {
      const at = hay.indexOf(needle, from);
      if (at < 0) break;
      hits.push([at, at + needle.length]);
      from = at + Math.max(1, needle.length);
    }
  }
  if (!hits.length) return [];
  hits.sort((a, b) => a[0] - b[0] || b[1] - a[1]);

  const merged: SpanRange[] = [];
  for (const [st, ed] of hits) {
    const last = merged[merged.length - 1];
    if (last && st <= last.end) {
      if (ed > last.end) last.end = ed;
    } else {
      merged.push({ start: st, end: ed, ...style });
    }
  }
  return merged;
}

// ---------- 轻量单遍代码与日志语法着色器（JSON / HTTP / 结构化日志，O(n) 零正则回溯）----------
export type CodeLanguage = 'json' | 'http' | 'log';
export interface CodePalette {
  key: Color;
  string: Color;
  number: Color;
  keyword: Color;
  punctuation: Color;
  method: Color;
  ok: Color;
  warn: Color;
  error: Color;
  muted: Color;
}
const DEFAULT_PALETTE: CodePalette = {
  key: 'accent',
  string: '#16a34a',
  number: '#d97706',
  keyword: '#9333ea',
  punctuation: 'muted',
  method: 'accent',
  ok: '#16a34a',
  warn: '#d97706',
  error: '#dc2626',
  muted: 'muted',
};

const isDigit = (c: number) => c >= 48 && c <= 57;
const isWord = (c: number) => (c >= 65 && c <= 90) || (c >= 97 && c <= 122) || (c >= 48 && c <= 57) || c === 95 || c === 45;

function lexJsonRange(text: string, from: number, to: number, p: CodePalette, out: SpanRange[]) {
  let i = from;
  while (i < to) {
    const c = text.charCodeAt(i);
    if (c <= 32) { i++; continue; }
    if (c === 34) { // '"'
      let j = i + 1;
      while (j < to) {
        const ch = text.charCodeAt(j);
        if (ch === 92) { j += 2; continue; }
        if (ch === 34) { j++; break; }
        j++;
      }
      let k = j;
      while (k < to && text.charCodeAt(k) <= 32) k++;
      const isKey = k < to && text.charCodeAt(k) === 58;
      out.push({ start: i, end: j, color: isKey ? p.key : p.string, bold: isKey });
      i = j;
      continue;
    }
    if (c === 45 || isDigit(c)) {
      let j = i + 1;
      while (j < to) {
        const ch = text.charCodeAt(j);
        if (isDigit(ch) || ch === 46 || ch === 101 || ch === 69 || ch === 43 || ch === 45) j++;
        else break;
      }
      if (j > i + (c === 45 ? 1 : 0)) {
        out.push({ start: i, end: j, color: p.number });
        i = j;
        continue;
      }
    }
    if ((c >= 97 && c <= 122) || (c >= 65 && c <= 90)) {
      let j = i + 1;
      while (j < to && isWord(text.charCodeAt(j))) j++;
      const kw = text.slice(i, j);
      if (kw === 'true' || kw === 'false' || kw === 'null') {
        out.push({ start: i, end: j, color: p.keyword, bold: true });
      }
      i = j;
      continue;
    }
    if (c === 123 || c === 125 || c === 91 || c === 93 || c === 58 || c === 44) {
      out.push({ start: i, end: i + 1, color: p.punctuation });
    }
    i++;
  }
}

function lexHttp(text: string, p: CodePalette, out: SpanRange[]) {
  const n = text.length;
  let lineStart = 0, firstLine = true;
  while (lineStart < n) {
    let nl = text.indexOf('\n', lineStart);
    if (nl < 0) nl = n;
    const lineEnd = nl > lineStart && text.charCodeAt(nl - 1) === 13 ? nl - 1 : nl;
    if (lineEnd === lineStart) {
      const bodyStart = Math.min(n, nl + 1);
      let k = bodyStart;
      while (k < n && text.charCodeAt(k) <= 32) k++;
      if (k < n && (text.charCodeAt(k) === 123 || text.charCodeAt(k) === 91)) {
        lexJsonRange(text, k, n, p, out);
      }
      break;
    }
    if (firstLine) {
      firstLine = false;
      const line = text.slice(lineStart, lineEnd);
      const sp1 = line.indexOf(' ');
      if (sp1 > 0) {
        if (line.startsWith('HTTP/')) {
          out.push({ start: lineStart, end: lineStart + sp1, color: p.muted });
          const sp2 = line.indexOf(' ', sp1 + 1);
          const codeEnd = sp2 > 0 ? sp2 : line.length;
          const code = +line.slice(sp1 + 1, codeEnd) || 0;
          const col = code >= 500 || code >= 400 ? p.error : code >= 300 ? p.warn : p.ok;
          out.push({ start: lineStart + sp1 + 1, end: lineStart + line.length, color: col, bold: true });
        } else {
          out.push({ start: lineStart, end: lineStart + sp1, color: p.method, bold: true });
          const sp2 = line.indexOf(' ', sp1 + 1);
          if (sp2 > sp1) {
            out.push({ start: lineStart + sp1 + 1, end: lineStart + sp2, color: p.string, bold: true });
            out.push({ start: lineStart + sp2 + 1, end: lineEnd, color: p.muted });
          } else {
            out.push({ start: lineStart + sp1 + 1, end: lineEnd, color: p.string, bold: true });
          }
        }
      }
    } else {
      const colIdx = text.indexOf(':', lineStart);
      if (colIdx > lineStart && colIdx < lineEnd) {
        out.push({ start: lineStart, end: colIdx, color: p.key, bold: true });
        out.push({ start: colIdx, end: colIdx + 1, color: p.punctuation });
        let vs = colIdx + 1;
        while (vs < lineEnd && text.charCodeAt(vs) === 32) vs++;
        if (vs < lineEnd) out.push({ start: vs, end: lineEnd, color: p.string });
      }
    }
    lineStart = nl + 1;
  }
}

function lexLog(text: string, p: CodePalette, out: SpanRange[]) {
  const n = text.length;
  let lineStart = 0;
  while (lineStart < n) {
    let nl = text.indexOf('\n', lineStart);
    if (nl < 0) nl = n;
    let i = lineStart;
    // 行首时间戳（如 2026-12-25 10:00:00.123 或 [10:00:00]）
    if (i < nl && (isDigit(text.charCodeAt(i)) || text.charCodeAt(i) === 91)) {
      let j = i;
      while (j < nl) {
        const c = text.charCodeAt(j);
        if (isDigit(c) || c === 45 || c === 58 || c === 46 || c === 84 || c === 90 || c === 91 || c === 93) j++;
        else if (c === 32 && j - i < 12 && j + 1 < nl && isDigit(text.charCodeAt(j + 1))) j++;
        else break;
      }
      if (j - i >= 8) {
        out.push({ start: i, end: j, color: p.muted });
        i = j;
      }
    }
    while (i < nl) {
      const c = text.charCodeAt(i);
      if (c === 34) {
        let j = i + 1;
        while (j < nl) {
          const ch = text.charCodeAt(j);
          if (ch === 92) { j += 2; continue; }
          if (ch === 34) { j++; break; }
          j++;
        }
        out.push({ start: i, end: j, color: p.string });
        i = j;
        continue;
      }
      if ((c >= 65 && c <= 90) || (c >= 97 && c <= 122)) {
        let j = i + 1;
        while (j < nl && isWord(text.charCodeAt(j))) j++;
        const w = text.slice(i, j), up = w.toUpperCase();
        if (up === 'ERROR' || up === 'FATAL' || up === 'ERR' || up === 'FAIL') {
          out.push({ start: i, end: j, color: p.error, backgroundColor: '#ef444426', bold: true });
        } else if (up === 'WARN' || up === 'WARNING') {
          out.push({ start: i, end: j, color: p.warn, backgroundColor: '#f59e0b26', bold: true });
        } else if (up === 'INFO' || up === 'OK') {
          out.push({ start: i, end: j, color: p.ok, bold: true });
        } else if (up === 'DEBUG' || up === 'TRACE') {
          out.push({ start: i, end: j, color: p.muted });
        } else if (j < nl && text.charCodeAt(j) === 61) { // key=value
          out.push({ start: i, end: j, color: p.key });
        }
        i = j;
        continue;
      }
      if (isDigit(c)) {
        let j = i + 1;
        while (j < nl && (isDigit(text.charCodeAt(j)) || text.charCodeAt(j) === 46)) j++;
        let u = j;
        while (u < nl && ((text.charCodeAt(u) >= 97 && text.charCodeAt(u) <= 122) || text.charCodeAt(u) === 37)) u++;
        out.push({ start: i, end: u, color: p.number });
        i = u;
        continue;
      }
      i++;
    }
    lineStart = nl + 1;
  }
}

export function highlightCode(text: string, lang: CodeLanguage = 'json', palette?: Partial<CodePalette>): SpanRange[] {
  if (!text) return [];
  const p: CodePalette = palette ? { ...DEFAULT_PALETTE, ...palette } : DEFAULT_PALETTE;
  const out: SpanRange[] = [];
  if (lang === 'json') lexJsonRange(text, 0, text.length, p, out);
  else if (lang === 'http') lexHttp(text, p, out);
  else lexLog(text, p, out);
  return out;
}
