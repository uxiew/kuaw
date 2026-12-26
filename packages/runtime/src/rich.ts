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

/** 微内核 OP_SPANS 单节点分段数硬上限（C 端超过 65536 会拒收整帧，编码层在此上限内安全截断） */
export const MAX_RICH_SPANS = 65536;

/** <RichText> 单节点默认最大渲染字符数保护上限（64K UTF-16 码元，防止百 KB 级单行无换行 JSON 阻塞系统原生排版引擎） */
export const MAX_RICH_TEXT_CHARS = 65536;

export interface RichTextTruncateResult {
  text: string;
  raw: RawPatchSpan[];
  truncated: boolean;
  originalLength: number;
}

/** 在不劈开 UTF-16 代理对（如 4 字节 Emoji）的前提下安全截断超长富文本，并追加静音提示段 */
export function truncateRichText(
  text: string,
  raw: readonly RawPatchSpan[],
  maxChars = MAX_RICH_TEXT_CHARS,
): RichTextTruncateResult {
  const fullLen = text.length;
  if (!(maxChars > 0 && Number.isFinite(maxChars)) || fullLen <= maxChars) {
    return { text, raw: raw as RawPatchSpan[], truncated: false, originalLength: fullLen };
  }
  let cut = Math.max(1, Math.trunc(maxChars));
  if (cut < fullLen) {
    const hi = text.charCodeAt(cut - 1), lo = text.charCodeAt(cut);
    if (hi >= 0xd800 && hi <= 0xdbff && lo >= 0xdc00 && lo <= 0xdfff) cut--;
  }
  const suffix = `\n… [已截断，共 ${fullLen} 字符]`;
  const outText = text.slice(0, cut) + suffix;
  const outRaw: RawPatchSpan[] = [];
  for (const r of raw) {
    if (r.start >= cut) continue;
    const ed = Math.min(cut, r.end);
    if (ed > r.start) outRaw.push(ed === r.end ? r : { start: r.start, end: ed, patch: r.patch });
  }
  outRaw.push({ start: cut + 1, end: outText.length, patch: { fg: 'muted', bold: false } });
  return { text: outText, raw: outRaw, truncated: true, originalLength: fullLen };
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

  // 确保切分点不劈开 UTF-16 高低代理对（例如 4 字节 Emoji）
  const snapSafe = (pos: number): number => {
    if (pos > 0 && pos < n16) {
      const hi = text.charCodeAt(pos - 1), lo = text.charCodeAt(pos);
      if (hi >= 0xd800 && hi <= 0xdbff && lo >= 0xdc00 && lo <= 0xdfff) return pos - 1;
    }
    return pos;
  };
  const snapStart = (pos: number): number => {
    if (pos > 0 && pos < n16) {
      const hi = text.charCodeAt(pos - 1), lo = text.charCodeAt(pos);
      if (hi >= 0xd800 && hi <= 0xdbff && lo >= 0xdc00 && lo <= 0xdfff) return pos + 1;
    }
    return pos;
  };

  // 单遍检测输入是否已按严格递增且不重叠排列（highlightCode / highlightMatches 的输出 100% 命中此快路径，省去 Set + 双重排序）
  const valid: { start: number; end: number; patch: SpanPatch }[] = [];
  let monotonic = true, prevValidEnd = 0;
  for (let i = 0; i < raw.length; i++) {
    const r = raw[i]!;
    const st = Math.max(0, Math.min(n16, r.start | 0));
    const ed = Math.max(0, Math.min(n16, r.end | 0));
    if (ed <= st) continue;
    if (r.patch.fg === undefined && r.patch.bg === undefined && r.patch.bold === undefined && r.patch.mono === undefined) continue;
    if (st < prevValidEnd) monotonic = false;
    prevValidEnd = ed;
    valid.push({ start: st, end: ed, patch: r.patch });
  }
  if (!valid.length) return { words: [0], sids: [], sig: '' };

  const flat: { start: number; end: number; sid: number; mask: number }[] = [], held: number[] = [];
  const patchCache = new Map<string, { sid: number; mask: number }>();
  const internCached = (p: SpanPatch): { sid: number; mask: number } => {
    const pkey = `${p.fg ?? ''}|${p.bg ?? ''}|${p.bold ?? ''}|${p.mono ?? ''}`;
    let hit = patchCache.get(pkey);
    if (!hit) {
      hit = internSpanPatch(p);
      patchCache.set(pkey, hit);
      if (hit.mask) held.push(hold(hit.sid)); // 占住本批用到的每种样式，防止扫描中途触发 SOFT 回收撞号
    }
    return hit;
  };

  if (monotonic) {
    for (let i = 0; i < valid.length; i++) {
      const v = valid[i]!;
      const a = snapStart(v.start), b = snapSafe(v.end);
      if (b <= a) continue;
      const { sid, mask } = internCached(v.patch);
      if (!mask) continue;
      const prev = flat[flat.length - 1];
      if (prev && prev.end === a && prev.sid === sid && prev.mask === mask) {
        prev.end = b;
      } else {
        if (flat.length >= MAX_RICH_SPANS) break;
        flat.push({ start: a, end: b, sid, mask });
      }
    }
  } else {
    // 收集所有有效切分点，按扫描线合成不重叠分段
    const cutsSet = new Set<number>();
    for (let i = 0; i < valid.length; i++) {
      cutsSet.add(valid[i]!.start);
      cutsSet.add(valid[i]!.end);
    }
    const safeCuts = [...cutsSet].sort((a, b) => a - b).map(snapSafe);
    // 从左往右扫，手里只留盖得住当前这一小段的区间；原地紧缩 active + 样式指纹缓存
    const queue = valid.map((v, order) => ({ ...v, order })).sort((x, y) => x.start - y.start || x.order - y.order);
    const active: typeof queue = [];
    let q = 0;
    for (let i = 0; i + 1 < safeCuts.length; i++) {
      const a = safeCuts[i]!, b = safeCuts[i + 1]!;
      if (b <= a) continue;
      let w = 0;
      for (let k = 0; k < active.length; k++) {
        const it = active[k]!;
        if (it.end >= b) active[w++] = it;
      }
      active.length = w;
      const kept = w;
      for (; q < queue.length && queue[q]!.start <= a; q++) if (queue[q]!.end >= b) active.push(queue[q]!);
      if (!active.length) continue;
      if (kept && active.length > kept) active.sort((x, y) => x.order - y.order); // 谁盖谁看传进来的先后，不看起点
      let merged: SpanPatch | null = active.length === 1 ? active[0]!.patch : null;
      if (active.length > 1) {
        for (let k = 0; k < active.length; k++) merged = mergeSpanPatch(merged, active[k]!.patch);
      }
      if (!merged) continue;
      const { sid, mask } = internCached(merged);
      if (!mask) continue;
      const prev = flat[flat.length - 1];
      if (prev && prev.end === a && prev.sid === sid && prev.mask === mask) {
        prev.end = b;
      } else {
        if (flat.length >= MAX_RICH_SPANS) break;
        flat.push({ start: a, end: b, sid, mask });
      }
    }
  }
  for (const sid of held) drop(sid); // 归还后排在回收队伍的最后，调用方马上 hold 就不会丢
  if (!flat.length) return { words: [0], sids: [], sig: '' };

  // 单遍线性扫描 text（UTF-16 → UTF-8 字节长度累计），O(text.length) 算出所有分段的 UTF-8 [startByte, byteLen]
  const words: number[] = [flat.length];
  const sids: number[] = [];
  let h1 = 0x811c9dc5, h2 = 0x9e3779b1;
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
    h1 = Math.imul(h1 ^ b0, 0x01000193);
    h1 = Math.imul(h1 ^ blen, 0x01000193);
    h1 = Math.imul(h1 ^ sm, 0x01000193);
    h2 = Math.imul(h2 ^ (b0 + 0x9e3779b9), 0x85ebca6b);
    h2 = Math.imul(h2 ^ blen, 0xc2b2ae35);
    h2 = Math.imul(h2 ^ sm, 0x27d4eb2f);
  }
  words[0] = sids.length;
  const sig = !sids.length ? '' : (words.length <= 64 ? words.join(',') : `${words.length}#${h1 >>> 0}#${h2 >>> 0}`);
  return { words, sids, sig };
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
  /** 最大命中高亮分段数（默认 MAX_RICH_SPANS = 65536，超出后安全截断以对齐 OP_SPANS 上限） */
  maxMatches?: number;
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
  const cap = Math.max(1, Math.min(MAX_RICH_SPANS, Math.trunc(options?.maxMatches ?? MAX_RICH_SPANS)));
  const cs = !!options?.caseSensitive;
  const hay = cs ? text : fold(text);
  const hits: [number, number][] = [];

  for (const rawNeedle of list) {
    const needle = cs ? rawNeedle : fold(rawNeedle);
    if (!needle) continue;
    let from = 0, found = 0;
    while (from <= hay.length - needle.length && found < cap) {
      const at = hay.indexOf(needle, from);
      if (at < 0) break;
      hits.push([at, at + needle.length]);
      found++;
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
      if (merged.length >= cap) break;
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

export interface HighlightCodeOptions {
  /** 最大语法着色分段数（默认 MAX_RICH_SPANS = 65536；超出部分保留纯文本，防止超出 OP_SPANS 上限） */
  maxSpans?: number;
}

function lexJsonRange(text: string, from: number, to: number, p: CodePalette, out: SpanRange[], cap: number) {
  let i = from;
  while (i < to && out.length < cap) {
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

function lexHttp(text: string, p: CodePalette, out: SpanRange[], cap: number) {
  const n = text.length;
  let lineStart = 0, firstLine = true;
  while (lineStart < n && out.length < cap) {
    let nl = text.indexOf('\n', lineStart);
    if (nl < 0) nl = n;
    const lineEnd = nl > lineStart && text.charCodeAt(nl - 1) === 13 ? nl - 1 : nl;
    if (lineEnd === lineStart) {
      const bodyStart = Math.min(n, nl + 1);
      let k = bodyStart;
      while (k < n && text.charCodeAt(k) <= 32) k++;
      if (k < n && (text.charCodeAt(k) === 123 || text.charCodeAt(k) === 91)) {
        lexJsonRange(text, k, n, p, out, cap);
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
          if (out.length < cap) {
            const sp2 = line.indexOf(' ', sp1 + 1);
            const codeEnd = sp2 > 0 ? sp2 : line.length;
            const code = +line.slice(sp1 + 1, codeEnd) || 0;
            const col = code >= 400 ? p.error : code >= 300 ? p.warn : p.ok;
            out.push({ start: lineStart + sp1 + 1, end: lineStart + line.length, color: col, bold: true });
          }
        } else {
          out.push({ start: lineStart, end: lineStart + sp1, color: p.method, bold: true });
          const sp2 = line.indexOf(' ', sp1 + 1);
          if (sp2 > sp1) {
            if (out.length < cap) out.push({ start: lineStart + sp1 + 1, end: lineStart + sp2, color: p.string, bold: true });
            if (out.length < cap) out.push({ start: lineStart + sp2 + 1, end: lineEnd, color: p.muted });
          } else if (out.length < cap) {
            out.push({ start: lineStart + sp1 + 1, end: lineEnd, color: p.string, bold: true });
          }
        }
      }
    } else {
      const colIdx = text.indexOf(':', lineStart);
      if (colIdx > lineStart && colIdx < lineEnd) {
        out.push({ start: lineStart, end: colIdx, color: p.key, bold: true });
        if (out.length < cap) out.push({ start: colIdx, end: colIdx + 1, color: p.punctuation });
        let vs = colIdx + 1;
        while (vs < lineEnd && text.charCodeAt(vs) === 32) vs++;
        if (vs < lineEnd && out.length < cap) out.push({ start: vs, end: lineEnd, color: p.string });
      }
    }
    lineStart = nl + 1;
  }
}

function lexLog(text: string, p: CodePalette, out: SpanRange[], cap: number) {
  const n = text.length;
  let lineStart = 0;
  while (lineStart < n && out.length < cap) {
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
    while (i < nl && out.length < cap) {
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

export function highlightCode(
  text: string,
  lang: CodeLanguage = 'json',
  palette?: Partial<CodePalette>,
  options?: HighlightCodeOptions,
): SpanRange[] {
  if (!text) return [];
  const cap = Math.max(1, Math.min(MAX_RICH_SPANS, Math.trunc(options?.maxSpans ?? MAX_RICH_SPANS)));
  const p: CodePalette = palette ? { ...DEFAULT_PALETTE, ...palette } : DEFAULT_PALETTE;
  const out: SpanRange[] = [];
  if (lang === 'json') lexJsonRange(text, 0, text.length, p, out, cap);
  else if (lang === 'http') lexHttp(text, p, out, cap);
  else lexLog(text, p, out, cap);
  if (out.length > cap) out.length = cap;
  return out;
}
