// @kuaw-ext/canvas：基于 ThorVG v1.1.4（MIT，零 OpenMP / 零渲染线程池）的零浏览器 2D 矢量画布、Lottie 与 ECharts / Chart.js 适配层。
// - 实现标准 OffscreenCanvas + CanvasRenderingContext2D + Path2D + 二进制指令流编码器（CV_OP_1..6）；
// - 支持多图层 DOM 容器合成（createChartContainer），让原生 Apache ECharts 5（ZRender 多 zlevel 图层 + 悬停 Tooltip）与 Chart.js 零浏览器直接运行并直贴 K_SURFACE。
import { defineComponent, h, onBeforeUnmount, onMounted, shallowRef, type PropType } from '@vue/runtime-core';
import { batch, callExtension, callExtensionSync, onExtensionEvent } from '@kuaw/runtime';
import type { BaseProps, InputHandle } from '@kuaw/vue';

let _rafSeq = 0;
const _pendingRafs = new Map<number, { timer: ReturnType<typeof setTimeout>; cb: (ts: number) => void }>();

export function flushPendingAnimationFrames(maxRounds = 4): number {
  let ran = 0;
  for (let round = 0; round < maxRounds && _pendingRafs.size > 0; round++) {
    const entries = [..._pendingRafs.entries()];
    _pendingRafs.clear();
    const now = Date.now();
    for (const [, item] of entries) {
      clearTimeout(item.timer);
      ran++;
      item.cb(now);
    }
  }
  return ran;
}

const CV_OP_CLEAR_ALL = 1;
const CV_OP_CLEAR_RECT = 2;
const CV_OP_PATH_SHAPE = 3;
const CV_OP_DRAW_TEXT = 4;
const CV_OP_DRAW_RAW_ARGB = 5;
const CV_OP_DRAW_SVG = 6;

export interface CanvasVersionInfo {
  readonly engine: 'thorvg';
  readonly version: string;
  readonly openmp: false;
}

export interface CanvasSubmitStats {
  readonly ok: boolean;
  readonly drawCalls: number;
  readonly nonZeroPixels: number;
}

export interface LottieLoadInfo {
  readonly ok: boolean;
  readonly totalFrames: number;
  readonly duration: number;
  readonly nonZeroPixels: number;
}

export interface CanvasPointerPayload {
  readonly canvasId: number;
  readonly phase: 'down' | 'move' | 'up';
  readonly rawPhase: number;
  readonly button: number;
  readonly x: number;
  readonly y: number;
  readonly mods: number;
}

export interface CanvasWheelPayload {
  readonly canvasId: number;
  readonly x: number;
  readonly y: number;
  readonly deltaY: number;
  readonly mods: number;
}

export interface CanvasImageData {
  readonly width: number;
  readonly height: number;
  readonly data: Uint8ClampedArray;
}

export interface CanvasTextMetrics {
  readonly width: number;
  readonly actualBoundingBoxAscent: number;
  readonly actualBoundingBoxDescent: number;
  readonly fontBoundingBoxAscent: number;
  readonly fontBoundingBoxDescent: number;
}

export interface Matrix2D {
  a: number;
  b: number;
  c: number;
  d: number;
  e: number;
  f: number;
}

interface RgbaTuple {
  readonly r: number;
  readonly g: number;
  readonly b: number;
  readonly a: number; // 0..255
}

function encodeUtf8(str: string): Uint8Array {
  const Enc = (globalThis as { TextEncoder?: new () => { encode(s: string): Uint8Array } }).TextEncoder;
  if (Enc) return new Enc().encode(str);
  const out: number[] = [];
  for (let i = 0; i < str.length; i++) {
    let c = str.charCodeAt(i);
    if (c < 0x80) out.push(c);
    else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 0x3f));
    else if (c >= 0xd800 && c <= 0xdbff && i + 1 < str.length) {
      const c2 = str.charCodeAt(++i);
      c = 0x10000 + (((c & 0x3ff) << 10) | (c2 & 0x3ff));
      out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 0x3f), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
    } else out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
  }
  return new Uint8Array(out);
}

const NAMED_COLORS: Record<string, RgbaTuple> = {
  transparent: { r: 0, g: 0, b: 0, a: 0 },
  none: { r: 0, g: 0, b: 0, a: 0 },
  black: { r: 0, g: 0, b: 0, a: 255 },
  white: { r: 255, g: 255, b: 255, a: 255 },
  red: { r: 255, g: 0, b: 0, a: 255 },
  green: { r: 0, g: 128, b: 0, a: 255 },
  lime: { r: 0, g: 255, b: 0, a: 255 },
  blue: { r: 0, g: 0, b: 255, a: 255 },
  yellow: { r: 255, g: 255, b: 0, a: 255 },
  cyan: { r: 0, g: 255, b: 255, a: 255 },
  aqua: { r: 0, g: 255, b: 255, a: 255 },
  magenta: { r: 255, g: 0, b: 255, a: 255 },
  fuchsia: { r: 255, g: 0, b: 255, a: 255 },
  gray: { r: 128, g: 128, b: 128, a: 255 },
  grey: { r: 128, g: 128, b: 128, a: 255 },
  silver: { r: 192, g: 192, b: 192, a: 255 },
  darkgray: { r: 169, g: 169, b: 169, a: 255 },
  darkgrey: { r: 169, g: 169, b: 169, a: 255 },
  lightgray: { r: 211, g: 211, b: 211, a: 255 },
  lightgrey: { r: 211, g: 211, b: 211, a: 255 },
  orange: { r: 255, g: 165, b: 0, a: 255 },
  purple: { r: 128, g: 0, b: 128, a: 255 },
  navy: { r: 0, g: 0, b: 128, a: 255 },
  teal: { r: 0, g: 128, b: 128, a: 255 },
  coral: { r: 255, g: 127, b: 80, a: 255 },
  gold: { r: 255, g: 215, b: 0, a: 255 },
};

function clampByte(v: number): number {
  if (!Number.isFinite(v)) return 0;
  return v <= 0 ? 0 : v >= 255 ? 255 : Math.round(v);
}

function hslToRgb(hDeg: number, sPct: number, lPct: number): [number, number, number] {
  const h = (((hDeg % 360) + 360) % 360) / 360;
  const s = Math.max(0, Math.min(1, sPct / 100));
  const l = Math.max(0, Math.min(1, lPct / 100));
  if (s === 0) {
    const v = clampByte(l * 255);
    return [v, v, v];
  }
  const q = l < 0.5 ? l * (1 + s) : l + s - l * s;
  const p = 2 * l - q;
  const hue2rgb = (t0: number) => {
    let t = t0;
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1 / 6) return p + (q - p) * 6 * t;
    if (t < 1 / 2) return q;
    if (t < 2 / 3) return p + (q - p) * (2 / 3 - t) * 6;
    return p;
  };
  return [clampByte(hue2rgb(h + 1 / 3) * 255), clampByte(hue2rgb(h) * 255), clampByte(hue2rgb(h - 1 / 3) * 255)];
}

export function parseCssColor(raw: unknown): RgbaTuple {
  if (typeof raw !== 'string') return { r: 0, g: 0, b: 0, a: 255 };
  const s = raw.trim().toLowerCase();
  if (!s) return { r: 0, g: 0, b: 0, a: 255 };
  const named = NAMED_COLORS[s];
  if (named) return named;
  if (s.startsWith('#')) {
    const hex = s.slice(1);
    if (hex.length === 3 || hex.length === 4) {
      const r = parseInt((hex[0] ?? '0') + (hex[0] ?? '0'), 16);
      const g = parseInt((hex[1] ?? '0') + (hex[1] ?? '0'), 16);
      const b = parseInt((hex[2] ?? '0') + (hex[2] ?? '0'), 16);
      const a = hex.length === 4 ? parseInt((hex[3] ?? 'f') + (hex[3] ?? 'f'), 16) : 255;
      return { r: clampByte(r), g: clampByte(g), b: clampByte(b), a: clampByte(a) };
    }
    if (hex.length === 6 || hex.length === 8) {
      const r = parseInt(hex.slice(0, 2), 16);
      const g = parseInt(hex.slice(2, 4), 16);
      const b = parseInt(hex.slice(4, 6), 16);
      const a = hex.length === 8 ? parseInt(hex.slice(6, 8), 16) : 255;
      return { r: clampByte(r), g: clampByte(g), b: clampByte(b), a: clampByte(a) };
    }
  }
  const rgbMatch = /^rgba?\(\s*([^)]+)\)$/.exec(s);
  if (rgbMatch && rgbMatch[1]) {
    const parts = rgbMatch[1].replace('/', ' ').split(/[\s,]+/).filter(Boolean);
    const parseChan = (tok: string | undefined) => {
      if (!tok) return 0;
      return tok.endsWith('%') ? clampByte((parseFloat(tok) / 100) * 255) : clampByte(parseFloat(tok));
    };
    const parseAlpha = (tok: string | undefined) => {
      if (!tok) return 255;
      return tok.endsWith('%') ? clampByte((parseFloat(tok) / 100) * 255) : clampByte(parseFloat(tok) * 255);
    };
    return {
      r: parseChan(parts[0]),
      g: parseChan(parts[1]),
      b: parseChan(parts[2]),
      a: parts[3] !== undefined ? parseAlpha(parts[3]) : 255,
    };
  }
  const hslMatch = /^hsla?\(\s*([^)]+)\)$/.exec(s);
  if (hslMatch && hslMatch[1]) {
    const parts = hslMatch[1].replace('/', ' ').split(/[\s,]+/).filter(Boolean);
    const [r, g, b] = hslToRgb(parseFloat(parts[0] ?? '0'), parseFloat(parts[1] ?? '0'), parseFloat(parts[2] ?? '0'));
    const aTok = parts[3];
    const a = aTok === undefined ? 255 : aTok.endsWith('%') ? clampByte((parseFloat(aTok) / 100) * 255) : clampByte(parseFloat(aTok) * 255);
    return { r, g, b, a };
  }
  return { r: 0, g: 0, b: 0, a: 255 };
}

function parseFontSpec(fontStr: string): { size: number; bold: boolean } {
  const m = /(\d+(?:\.\d+)?)px/i.exec(fontStr);
  const size = m && m[1] ? Math.max(6, parseFloat(m[1])) : 12;
  const bold = /\b(bold|[6-9]00)\b/i.test(fontStr);
  return { size, bold };
}

export function measureCanvasText(text: string, font = '12px sans-serif'): CanvasTextMetrics {
  const { size } = parseFontSpec(font);
  let width = 0;
  for (let i = 0; i < text.length; i++) {
    const code = text.charCodeAt(i);
    if (code >= 0xd800 && code <= 0xdbff) {
      i++;
      width += size * 1.0;
    } else if (code > 0x2e7f) {
      width += size * 1.0;
    } else if (code >= 65 && code <= 90) {
      width += size * 0.64;
    } else {
      width += size * 0.54;
    }
  }
  const ascent = size * 0.8;
  const descent = size * 0.22;
  return {
    width,
    actualBoundingBoxAscent: ascent,
    actualBoundingBoxDescent: descent,
    fontBoundingBoxAscent: ascent,
    fontBoundingBoxDescent: descent,
  };
}

class BinEncoder {
  private _buf: ArrayBuffer;
  private _view: DataView;
  private _u8: Uint8Array;
  private _len = 0;

  constructor(initialCap = 4096) {
    this._buf = new ArrayBuffer(initialCap);
    this._view = new DataView(this._buf);
    this._u8 = new Uint8Array(this._buf);
  }

  get byteLength(): number {
    return this._len;
  }

  reset(): void {
    this._len = 0;
  }

  private _ensure(extra: number): void {
    if (this._len + extra <= this._buf.byteLength) return;
    let nextCap = this._buf.byteLength * 2;
    while (nextCap < this._len + extra) nextCap *= 2;
    const next = new ArrayBuffer(nextCap);
    new Uint8Array(next).set(this._u8.subarray(0, this._len));
    this._buf = next;
    this._view = new DataView(this._buf);
    this._u8 = new Uint8Array(this._buf);
  }

  u32(v: number): void {
    this._ensure(4);
    this._view.setUint32(this._len, v >>> 0, true);
    this._len += 4;
  }

  f32(v: number): void {
    this._ensure(4);
    this._view.setFloat32(this._len, Number.isFinite(v) ? v : 0, true);
    this._len += 4;
  }

  str(s: string): void {
    const bytes = encodeUtf8(s);
    const pad = (4 - (bytes.byteLength & 3)) & 3;
    this._ensure(4 + bytes.byteLength + pad);
    this._view.setUint32(this._len, bytes.byteLength >>> 0, true);
    this._len += 4;
    this._u8.set(bytes, this._len);
    this._len += bytes.byteLength;
    for (let i = 0; i < pad; i++) this._u8[this._len++] = 0;
  }

  rawU32Words(words: Uint32Array): void {
    const bytes = new Uint8Array(words.buffer, words.byteOffset, words.byteLength);
    this._ensure(bytes.byteLength);
    this._u8.set(bytes, this._len);
    this._len += bytes.byteLength;
  }

  rawBytes(bytes: Uint8Array): void {
    this._ensure(bytes.byteLength);
    this._u8.set(bytes, this._len);
    this._len += bytes.byteLength;
  }

  toUint8Array(): Uint8Array {
    return this._u8.subarray(0, this._len);
  }
}

export class KuawCanvasGradient {
  readonly kind: 0 | 1;
  readonly coords: readonly [number, number, number, number, number, number];
  readonly stops: Array<{ readonly offset: number; readonly color: RgbaTuple }> = [];

  constructor(kind: 0 | 1, coords: readonly [number, number, number, number, number, number]) {
    this.kind = kind;
    this.coords = coords;
  }

  addColorStop(offset: number, color: string): void {
    const clamped = Math.max(0, Math.min(1, Number.isFinite(offset) ? offset : 0));
    this.stops.push({ offset: clamped, color: parseCssColor(color) });
    this.stops.sort((a, b) => a.offset - b.offset);
  }
}

export class KuawCanvasPattern {
  readonly fallbackColor: RgbaTuple;
  constructor(source?: unknown) {
    if (source instanceof OffscreenCanvas) {
      const px = source.peekRepresentativeColor();
      this.fallbackColor = px;
    } else {
      this.fallbackColor = { r: 120, g: 144, b: 156, a: 255 };
    }
  }
}

type PathCmd =
  | { readonly op: 0; readonly x: number; readonly y: number }
  | { readonly op: 1; readonly x: number; readonly y: number }
  | { readonly op: 2; readonly c1x: number; readonly c1y: number; readonly c2x: number; readonly c2y: number; readonly x: number; readonly y: number }
  | { readonly op: 3 };

export class Path2D {
  readonly _cmds: PathCmd[] = [];
  private _curX = 0;
  private _curY = 0;
  private _startX = 0;
  private _startY = 0;
  private _hasPt = false;

  constructor(path?: Path2D) {
    if (path instanceof Path2D) {
      this._cmds.push(...path._cmds);
      this._curX = path._curX;
      this._curY = path._curY;
      this._startX = path._startX;
      this._startY = path._startY;
      this._hasPt = path._hasPt;
    }
  }

  reset(): void {
    this._cmds.length = 0;
    this._hasPt = false;
    this._curX = 0;
    this._curY = 0;
  }

  addPath(path: Path2D): void {
    this._cmds.push(...path._cmds);
    if (path._hasPt) {
      this._curX = path._curX;
      this._curY = path._curY;
      this._hasPt = true;
    }
  }

  moveTo(x: number, y: number): void {
    this._cmds.push({ op: 0, x, y });
    this._curX = x;
    this._curY = y;
    this._startX = x;
    this._startY = y;
    this._hasPt = true;
  }

  lineTo(x: number, y: number): void {
    if (!this._hasPt) {
      this.moveTo(x, y);
      return;
    }
    this._cmds.push({ op: 1, x, y });
    this._curX = x;
    this._curY = y;
  }

  bezierCurveTo(c1x: number, c1y: number, c2x: number, c2y: number, x: number, y: number): void {
    if (!this._hasPt) this.moveTo(c1x, c1y);
    this._cmds.push({ op: 2, c1x, c1y, c2x, c2y, x, y });
    this._curX = x;
    this._curY = y;
  }

  quadraticCurveTo(cpx: number, cpy: number, x: number, y: number): void {
    if (!this._hasPt) this.moveTo(cpx, cpy);
    const x0 = this._curX;
    const y0 = this._curY;
    const c1x = x0 + (2 / 3) * (cpx - x0);
    const c1y = y0 + (2 / 3) * (cpy - y0);
    const c2x = x + (2 / 3) * (cpx - x);
    const c2y = y + (2 / 3) * (cpy - y);
    this.bezierCurveTo(c1x, c1y, c2x, c2y, x, y);
  }

  closePath(): void {
    if (!this._cmds.length) return;
    this._cmds.push({ op: 3 });
    this._curX = this._startX;
    this._curY = this._startY;
  }

  rect(x: number, y: number, w: number, h: number): void {
    this.moveTo(x, y);
    this.lineTo(x + w, y);
    this.lineTo(x + w, y + h);
    this.lineTo(x, y + h);
    this.closePath();
  }

  roundRect(x: number, y: number, w: number, h: number, radii?: number | readonly number[]): void {
    const rawR = typeof radii === 'number' ? radii : Array.isArray(radii) ? (radii[0] ?? 0) : 0;
    const r = Math.max(0, Math.min(rawR, Math.abs(w) * 0.5, Math.abs(h) * 0.5));
    if (r <= 0.01) {
      this.rect(x, y, w, h);
      return;
    }
    const k = 0.55228475 * r;
    this.moveTo(x + r, y);
    this.lineTo(x + w - r, y);
    this.bezierCurveTo(x + w - r + k, y, x + w, y + r - k, x + w, y + r);
    this.lineTo(x + w, y + h - r);
    this.bezierCurveTo(x + w, y + h - r + k, x + w - r + k, y + h, x + w - r, y + h);
    this.lineTo(x + r, y + h);
    this.bezierCurveTo(x + r - k, y + h, x, y + h - r + k, x, y + h - r);
    this.lineTo(x, y + r);
    this.bezierCurveTo(x, y + r - k, x + r - k, y, x + r, y);
    this.closePath();
  }

  arc(cx: number, cy: number, radius: number, startAngle: number, endAngle: number, counterclockwise = false): void {
    this.ellipse(cx, cy, radius, radius, 0, startAngle, endAngle, counterclockwise);
  }

  arcTo(x1: number, y1: number, x2: number, y2: number, radius: number): void {
    if (!this._hasPt) {
      this.moveTo(x1, y1);
      return;
    }
    if (radius <= 0) {
      this.lineTo(x1, y1);
      return;
    }
    const x0 = this._curX;
    const y0 = this._curY;
    const d0x = x0 - x1;
    const d0y = y0 - y1;
    const d2x = x2 - x1;
    const d2y = y2 - y1;
    const len0 = Math.hypot(d0x, d0y);
    const len2 = Math.hypot(d2x, d2y);
    if (len0 < 1e-5 || len2 < 1e-5) {
      this.lineTo(x1, y1);
      return;
    }
    const u0x = d0x / len0;
    const u0y = d0y / len0;
    const u2x = d2x / len2;
    const u2y = d2y / len2;
    const cross = u0x * u2y - u0y * u2x;
    if (Math.abs(cross) < 1e-5) {
      this.lineTo(x1, y1);
      return;
    }
    const cosA = Math.max(-1, Math.min(1, u0x * u2x + u0y * u2y));
    const halfA = Math.acos(cosA) * 0.5;
    const dist = radius / Math.tan(halfA);
    const t0x = x1 + u0x * dist;
    const t0y = y1 + u0y * dist;
    const t2x = x1 + u2x * dist;
    const t2y = y1 + u2y * dist;
    this.lineTo(t0x, t0y);
    this.quadraticCurveTo(x1, y1, t2x, t2y);
  }

  ellipse(
    cx: number,
    cy: number,
    rx: number,
    ry: number,
    rotation: number,
    startAngle: number,
    endAngle: number,
    counterclockwise = false,
  ): void {
    if (rx <= 0 || ry <= 0) {
      this.lineTo(cx, cy);
      return;
    }
    const tau = Math.PI * 2;
    let delta = endAngle - startAngle;
    if (!counterclockwise) {
      if (delta >= tau) delta = tau;
      else while (delta < 0) delta += tau;
    } else {
      if (delta <= -tau) delta = -tau;
      else while (delta > 0) delta -= tau;
    }
    const cosR = Math.cos(rotation);
    const sinR = Math.sin(rotation);
    const mapPt = (lx: number, ly: number): [number, number] => [
      cx + lx * cosR - ly * sinR,
      cy + lx * sinR + ly * cosR,
    ];
    const [sx, sy] = mapPt(rx * Math.cos(startAngle), ry * Math.sin(startAngle));
    if (this._hasPt) this.lineTo(sx, sy);
    else this.moveTo(sx, sy);
    if (Math.abs(delta) < 1e-6) return;

    const segs = Math.max(1, Math.ceil(Math.abs(delta) / (Math.PI * 0.5)));
    const step = delta / segs;
    const k = (4 / 3) * Math.tan(step * 0.25);
    let a0 = startAngle;
    for (let i = 0; i < segs; i++) {
      const a1 = a0 + step;
      const c0 = Math.cos(a0);
      const s0 = Math.sin(a0);
      const c1 = Math.cos(a1);
      const s1 = Math.sin(a1);
      const [p1x, p1y] = mapPt(rx * (c0 - k * s0), ry * (s0 + k * c0));
      const [p2x, p2y] = mapPt(rx * (c1 + k * s1), ry * (s1 - k * c1));
      const [ex, ey] = mapPt(rx * c1, ry * s1);
      this.bezierCurveTo(p1x, p1y, p2x, p2y, ex, ey);
      a0 = a1;
    }
  }
}

export type CanvasStyleValue = string | KuawCanvasGradient | KuawCanvasPattern;

interface CtxState {
  fillStyle: CanvasStyleValue;
  strokeStyle: CanvasStyleValue;
  lineWidth: number;
  lineCap: 'butt' | 'round' | 'square';
  lineJoin: 'miter' | 'round' | 'bevel';
  miterLimit: number;
  lineDash: number[];
  lineDashOffset: number;
  globalAlpha: number;
  globalCompositeOperation: string;
  font: string;
  textAlign: 'left' | 'right' | 'center' | 'start' | 'end';
  textBaseline: 'alphabetic' | 'top' | 'hanging' | 'middle' | 'ideographic' | 'bottom';
  shadowColor: string;
  shadowBlur: number;
  shadowOffsetX: number;
  shadowOffsetY: number;
  mat: Matrix2D;
  clip: { readonly x: number; readonly y: number; readonly w: number; readonly h: number } | null;
}

function cloneState(s: CtxState): CtxState {
  return {
    ...s,
    lineDash: [...s.lineDash],
    mat: { ...s.mat },
    clip: s.clip ? { ...s.clip } : null,
  };
}

function writeGradient(enc: BinEncoder, grad: KuawCanvasGradient, alphaMul: number): void {
  enc.u32(grad.kind);
  enc.f32(grad.coords[0]);
  enc.f32(grad.coords[1]);
  enc.f32(grad.coords[2]);
  enc.f32(grad.coords[3]);
  enc.f32(grad.coords[4]);
  enc.f32(grad.coords[5]);
  enc.u32(grad.stops.length);
  for (const st of grad.stops) {
    enc.f32(st.offset);
    enc.u32(st.color.r);
    enc.u32(st.color.g);
    enc.u32(st.color.b);
    enc.u32(clampByte(st.color.a * alphaMul));
  }
}

export class CanvasRenderingContext2D {
  readonly canvas: OffscreenCanvas;
  private _st: CtxState;
  private readonly _stack: CtxState[] = [];
  private _path = new Path2D();

  constructor(canvas: OffscreenCanvas) {
    this.canvas = canvas;
    this._st = {
      fillStyle: '#000000',
      strokeStyle: '#000000',
      lineWidth: 1,
      lineCap: 'butt',
      lineJoin: 'miter',
      miterLimit: 10,
      lineDash: [],
      lineDashOffset: 0,
      globalAlpha: 1,
      globalCompositeOperation: 'source-over',
      font: '12px sans-serif',
      textAlign: 'start',
      textBaseline: 'alphabetic',
      shadowColor: 'rgba(0,0,0,0)',
      shadowBlur: 0,
      shadowOffsetX: 0,
      shadowOffsetY: 0,
      mat: { a: 1, b: 0, c: 0, d: 1, e: 0, f: 0 },
      clip: null,
    };
  }

  get fillStyle(): CanvasStyleValue { return this._st.fillStyle; }
  set fillStyle(v: CanvasStyleValue) { this._st.fillStyle = v; }
  get strokeStyle(): CanvasStyleValue { return this._st.strokeStyle; }
  set strokeStyle(v: CanvasStyleValue) { this._st.strokeStyle = v; }
  get lineWidth(): number { return this._st.lineWidth; }
  set lineWidth(v: number) { if (Number.isFinite(v) && v >= 0) this._st.lineWidth = v; }
  get lineCap(): 'butt' | 'round' | 'square' { return this._st.lineCap; }
  set lineCap(v: 'butt' | 'round' | 'square') { this._st.lineCap = v; }
  get lineJoin(): 'miter' | 'round' | 'bevel' { return this._st.lineJoin; }
  set lineJoin(v: 'miter' | 'round' | 'bevel') { this._st.lineJoin = v; }
  get miterLimit(): number { return this._st.miterLimit; }
  set miterLimit(v: number) { if (Number.isFinite(v) && v > 0) this._st.miterLimit = v; }
  get lineDashOffset(): number { return this._st.lineDashOffset; }
  set lineDashOffset(v: number) { if (Number.isFinite(v)) this._st.lineDashOffset = v; }
  get globalAlpha(): number { return this._st.globalAlpha; }
  set globalAlpha(v: number) { if (Number.isFinite(v) && v >= 0 && v <= 1) this._st.globalAlpha = v; }
  get globalCompositeOperation(): string { return this._st.globalCompositeOperation; }
  set globalCompositeOperation(v: string) { this._st.globalCompositeOperation = v; }
  get font(): string { return this._st.font; }
  set font(v: string) { if (v) this._st.font = v; }
  get textAlign(): CtxState['textAlign'] { return this._st.textAlign; }
  set textAlign(v: CtxState['textAlign']) { this._st.textAlign = v; }
  get textBaseline(): CtxState['textBaseline'] { return this._st.textBaseline; }
  set textBaseline(v: CtxState['textBaseline']) { this._st.textBaseline = v; }
  get shadowColor(): string { return this._st.shadowColor; }
  set shadowColor(v: string) { this._st.shadowColor = v; }
  get shadowBlur(): number { return this._st.shadowBlur; }
  set shadowBlur(v: number) { this._st.shadowBlur = v; }
  get shadowOffsetX(): number { return this._st.shadowOffsetX; }
  set shadowOffsetX(v: number) { this._st.shadowOffsetX = v; }
  get shadowOffsetY(): number { return this._st.shadowOffsetY; }
  set shadowOffsetY(v: number) { this._st.shadowOffsetY = v; }

  save(): void {
    this._stack.push(cloneState(this._st));
  }

  restore(): void {
    const prev = this._stack.pop();
    if (prev) this._st = prev;
  }

  setLineDash(segments: readonly number[]): void {
    this._st.lineDash = segments.filter(n => Number.isFinite(n) && n >= 0);
  }

  getLineDash(): number[] {
    return [...this._st.lineDash];
  }

  resetTransform(): void {
    this._st.mat = { a: 1, b: 0, c: 0, d: 1, e: 0, f: 0 };
  }

  getTransform(): Matrix2D {
    return { ...this._st.mat };
  }

  setTransform(aOrMat?: number | Matrix2D, b = 0, c = 0, d = 1, e = 0, f = 0): void {
    if (aOrMat === undefined) {
      this.resetTransform();
    } else if (typeof aOrMat === 'object') {
      this._st.mat = { a: aOrMat.a, b: aOrMat.b, c: aOrMat.c, d: aOrMat.d, e: aOrMat.e, f: aOrMat.f };
    } else {
      this._st.mat = { a: aOrMat, b, c, d, e, f };
    }
  }

  transform(a: number, b: number, c: number, d: number, e: number, f: number): void {
    const m = this._st.mat;
    this._st.mat = {
      a: m.a * a + m.c * b,
      b: m.b * a + m.d * b,
      c: m.a * c + m.c * d,
      d: m.b * c + m.d * d,
      e: m.a * e + m.c * f + m.e,
      f: m.b * e + m.d * f + m.f,
    };
  }

  translate(tx: number, ty: number): void {
    this.transform(1, 0, 0, 1, tx, ty);
  }

  scale(sx: number, sy: number): void {
    this.transform(sx, 0, 0, sy, 0, 0);
  }

  rotate(angleRad: number): void {
    const cos = Math.cos(angleRad);
    const sin = Math.sin(angleRad);
    this.transform(cos, sin, -sin, cos, 0, 0);
  }

  createLinearGradient(x0: number, y0: number, x1: number, y1: number): KuawCanvasGradient {
    return new KuawCanvasGradient(0, [x0, y0, x1, y1, 0, 0]);
  }

  createRadialGradient(x0: number, y0: number, r0: number, x1: number, y1: number, r1: number): KuawCanvasGradient {
    return new KuawCanvasGradient(1, [x0, y0, r0, x1, y1, r1]);
  }

  createPattern(image: unknown, _repetition?: string | null): KuawCanvasPattern {
    return new KuawCanvasPattern(image);
  }

  beginPath(): void { this._path.reset(); }
  moveTo(x: number, y: number): void { this._path.moveTo(x, y); }
  lineTo(x: number, y: number): void { this._path.lineTo(x, y); }
  bezierCurveTo(c1x: number, c1y: number, c2x: number, c2y: number, x: number, y: number): void {
    this._path.bezierCurveTo(c1x, c1y, c2x, c2y, x, y);
  }
  quadraticCurveTo(cpx: number, cpy: number, x: number, y: number): void {
    this._path.quadraticCurveTo(cpx, cpy, x, y);
  }
  arc(cx: number, cy: number, r: number, sAngle: number, eAngle: number, ccw?: boolean): void {
    this._path.arc(cx, cy, r, sAngle, eAngle, ccw);
  }
  arcTo(x1: number, y1: number, x2: number, y2: number, r: number): void {
    this._path.arcTo(x1, y1, x2, y2, r);
  }
  ellipse(cx: number, cy: number, rx: number, ry: number, rot: number, sAngle: number, eAngle: number, ccw?: boolean): void {
    this._path.ellipse(cx, cy, rx, ry, rot, sAngle, eAngle, ccw);
  }
  rect(x: number, y: number, w: number, h: number): void { this._path.rect(x, y, w, h); }
  roundRect(x: number, y: number, w: number, h: number, radii?: number | readonly number[]): void {
    this._path.roundRect(x, y, w, h, radii);
  }
  closePath(): void { this._path.closePath(); }

  clip(pathOrRule?: Path2D | 'nonzero' | 'evenodd'): void {
    const p = pathOrRule instanceof Path2D ? pathOrRule : this._path;
    let minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;
    const m = this._st.mat;
    const addPt = (lx: number, ly: number) => {
      const gx = m.a * lx + m.c * ly + m.e;
      const gy = m.b * lx + m.d * ly + m.f;
      if (gx < minX) minX = gx;
      if (gy < minY) minY = gy;
      if (gx > maxX) maxX = gx;
      if (gy > maxY) maxY = gy;
    };
    for (const c of p._cmds) {
      if (c.op === 0 || c.op === 1) addPt(c.x, c.y);
      else if (c.op === 2) {
        addPt(c.c1x, c.c1y);
        addPt(c.c2x, c.c2y);
        addPt(c.x, c.y);
      }
    }
    if (!Number.isFinite(minX)) return;
    const next = { x: minX, y: minY, w: Math.max(0, maxX - minX), h: Math.max(0, maxY - minY) };
    if (!this._st.clip) {
      this._st.clip = next;
    } else {
      const ix0 = Math.max(this._st.clip.x, next.x);
      const iy0 = Math.max(this._st.clip.y, next.y);
      const ix1 = Math.min(this._st.clip.x + this._st.clip.w, next.x + next.w);
      const iy1 = Math.min(this._st.clip.y + this._st.clip.h, next.y + next.h);
      this._st.clip = { x: ix0, y: iy0, w: Math.max(0, ix1 - ix0), h: Math.max(0, iy1 - iy0) };
    }
  }

  clearRect(x: number, y: number, w: number, h: number): void {
    const m = this._st.mat;
    const x0 = m.a * x + m.c * y + m.e;
    const y0 = m.b * x + m.d * y + m.f;
    const x1 = m.a * (x + w) + m.c * (y + h) + m.e;
    const y1 = m.b * (x + w) + m.d * (y + h) + m.f;
    const rx = Math.min(x0, x1);
    const ry = Math.min(y0, y1);
    const rw = Math.abs(x1 - x0);
    const rh = Math.abs(y1 - y0);
    if (!this._st.clip && rx <= 0.5 && ry <= 0.5 && rw >= this.canvas.width - 1 && rh >= this.canvas.height - 1) {
      this.canvas._resetRecordedStream();
    }
    const enc = this.canvas._encoder;
    enc.u32(CV_OP_CLEAR_RECT);
    enc.f32(rx);
    enc.f32(ry);
    enc.f32(rw);
    enc.f32(rh);
    this.canvas._markDirty();
  }

  fillRect(x: number, y: number, w: number, h: number): void {
    const p = new Path2D();
    p.rect(x, y, w, h);
    this._emitShape(p, true, false, false);
  }

  strokeRect(x: number, y: number, w: number, h: number): void {
    const p = new Path2D();
    p.rect(x, y, w, h);
    this._emitShape(p, false, true, false);
  }

  fill(pathOrRule?: Path2D | 'nonzero' | 'evenodd', maybeRule?: 'nonzero' | 'evenodd'): void {
    const p = pathOrRule instanceof Path2D ? pathOrRule : this._path;
    const rule = typeof pathOrRule === 'string' ? pathOrRule : maybeRule;
    this._emitShape(p, true, false, rule === 'evenodd');
  }

  stroke(path?: Path2D): void {
    this._emitShape(path instanceof Path2D ? path : this._path, false, true, false);
  }

  private _resolveColor(style: CanvasStyleValue): RgbaTuple {
    if (typeof style === 'string') return parseCssColor(style);
    if (style instanceof KuawCanvasPattern) return style.fallbackColor;
    if (style instanceof KuawCanvasGradient && style.stops[0]) return style.stops[0].color;
    return { r: 0, g: 0, b: 0, a: 255 };
  }

  private _emitShape(path: Path2D, doFill: boolean, doStroke: boolean, evenOdd: boolean): void {
    if (path._cmds.length === 0) return;
    const st = this._st;
    const alpha = st.globalAlpha;
    if (alpha <= 0) return;
    const fillGrad = doFill && st.fillStyle instanceof KuawCanvasGradient ? st.fillStyle : null;
    const strokeGrad = doStroke && st.strokeStyle instanceof KuawCanvasGradient ? st.strokeStyle : null;
    const fc = this._resolveColor(st.fillStyle);
    const sc = this._resolveColor(st.strokeStyle);
    let flags = 0;
    if (doFill) flags |= 1;
    if (doStroke) flags |= 2;
    if (evenOdd) flags |= 4;
    if (fillGrad) flags |= 8;
    if (strokeGrad) flags |= 16;

    const enc = this.canvas._encoder;
    enc.u32(CV_OP_PATH_SHAPE);
    enc.u32(flags);
    enc.u32(fc.r);
    enc.u32(fc.g);
    enc.u32(fc.b);
    enc.u32(clampByte(fc.a * alpha));
    enc.u32(sc.r);
    enc.u32(sc.g);
    enc.u32(sc.b);
    enc.u32(clampByte(sc.a * alpha));
    enc.f32(st.lineWidth);
    enc.u32(st.lineCap === 'round' ? 1 : st.lineCap === 'square' ? 2 : 0);
    enc.u32(st.lineJoin === 'round' ? 1 : st.lineJoin === 'bevel' ? 2 : 0);
    enc.f32(st.miterLimit);
    enc.f32(st.mat.a);
    enc.f32(st.mat.b);
    enc.f32(st.mat.c);
    enc.f32(st.mat.d);
    enc.f32(st.mat.e);
    enc.f32(st.mat.f);
    if (st.clip) {
      enc.u32(1);
      enc.f32(st.clip.x);
      enc.f32(st.clip.y);
      enc.f32(st.clip.w);
      enc.f32(st.clip.h);
    } else {
      enc.u32(0);
      enc.f32(0);
      enc.f32(0);
      enc.f32(0);
      enc.f32(0);
    }
    enc.u32(st.lineDash.length);
    for (const d of st.lineDash) enc.f32(d);
    enc.f32(st.lineDashOffset);
    if (fillGrad) writeGradient(enc, fillGrad, alpha);
    if (strokeGrad) writeGradient(enc, strokeGrad, alpha);
    enc.u32(path._cmds.length);
    for (const c of path._cmds) {
      enc.u32(c.op);
      if (c.op === 0 || c.op === 1) {
        enc.f32(c.x);
        enc.f32(c.y);
      } else if (c.op === 2) {
        enc.f32(c.c1x);
        enc.f32(c.c1y);
        enc.f32(c.c2x);
        enc.f32(c.c2y);
        enc.f32(c.x);
        enc.f32(c.y);
      }
    }
    this.canvas._recordRepresentativeColor(doFill ? fc : sc);
    this.canvas._markDirty();
  }

  fillText(text: string, x: number, y: number, _maxWidth?: number): void {
    this._emitText(text, x, y, this._resolveColor(this._st.fillStyle));
  }

  strokeText(text: string, x: number, y: number, _maxWidth?: number): void {
    this._emitText(text, x, y, this._resolveColor(this._st.strokeStyle));
  }

  private _emitText(text: string, x: number, y: number, col: RgbaTuple): void {
    if (!text || this._st.globalAlpha <= 0) return;
    const { size, bold } = parseFontSpec(this._st.font);
    const align =
      this._st.textAlign === 'center' ? 1 : this._st.textAlign === 'right' || this._st.textAlign === 'end' ? 2 : 0;
    const baseline =
      this._st.textBaseline === 'top' || this._st.textBaseline === 'hanging'
        ? 1
        : this._st.textBaseline === 'middle'
          ? 2
          : this._st.textBaseline === 'bottom'
            ? 3
            : 0;
    const enc = this.canvas._encoder;
    enc.u32(CV_OP_DRAW_TEXT);
    enc.f32(x);
    enc.f32(y);
    enc.f32(size);
    enc.u32(bold ? 1 : 0);
    enc.u32(align);
    enc.u32(baseline);
    enc.u32(col.r);
    enc.u32(col.g);
    enc.u32(col.b);
    enc.u32(clampByte(col.a * this._st.globalAlpha));
    enc.f32(this._st.mat.a);
    enc.f32(this._st.mat.b);
    enc.f32(this._st.mat.c);
    enc.f32(this._st.mat.d);
    enc.f32(this._st.mat.e);
    enc.f32(this._st.mat.f);
    enc.str(text);
    this.canvas._markDirty();
  }

  measureText(text: string): CanvasTextMetrics {
    return measureCanvasText(String(text ?? ''), this._st.font);
  }

  drawSvg(svgMarkup: string, dx = 0, dy = 0, dw = 0, dh = 0): void {
    if (!svgMarkup) return;
    const m = this._st.mat;
    const tx = m.a * dx + m.c * dy + m.e;
    const ty = m.b * dx + m.d * dy + m.f;
    const sx = Math.hypot(m.a, m.b) || 1;
    const sy = Math.hypot(m.c, m.d) || 1;
    const enc = this.canvas._encoder;
    enc.u32(CV_OP_DRAW_SVG);
    enc.f32(tx);
    enc.f32(ty);
    enc.f32(dw > 0 ? dw * sx : 0);
    enc.f32(dh > 0 ? dh * sy : 0);
    enc.u32(clampByte(this._st.globalAlpha * 255));
    enc.str(svgMarkup);
    this.canvas._markDirty();
  }

  drawImage(
    source: OffscreenCanvas | CanvasImageData,
    a1: number,
    a2: number,
    a3?: number,
    a4?: number,
    a5?: number,
    a6?: number,
    a7?: number,
    a8?: number,
  ): void {
    let sx = 0, sy = 0, sw = source.width, sh = source.height;
    let dx = a1, dy = a2, dw = a3 ?? source.width, dh = a4 ?? source.height;
    if (a5 !== undefined && a6 !== undefined && a7 !== undefined && a8 !== undefined) {
      sx = a1; sy = a2; sw = a3 ?? source.width; sh = a4 ?? source.height;
      dx = a5; dy = a6; dw = a7; dh = a8;
    }
    const rgba =
      source instanceof OffscreenCanvas
        ? source.readPixels(Math.round(sx), Math.round(sy), Math.round(sw), Math.round(sh))
        : source.data;
    const rw = Math.max(1, Math.round(sw));
    const rh = Math.max(1, Math.round(sh));
    if (rgba.byteLength < rw * rh * 4) return;

    const words = new Uint32Array(rw * rh);
    for (let i = 0, p = 0; i < words.length; i++, p += 4) {
      const r = rgba[p] ?? 0;
      const g = rgba[p + 1] ?? 0;
      const b = rgba[p + 2] ?? 0;
      const a = rgba[p + 3] ?? 0;
      const pr = ((r * a + 127) / 255) | 0;
      const pg = ((g * a + 127) / 255) | 0;
      const pb = ((b * a + 127) / 255) | 0;
      words[i] = ((a << 24) | (pr << 16) | (pg << 8) | pb) >>> 0;
    }
    const m = this._st.mat;
    const tx = m.a * dx + m.c * dy + m.e;
    const ty = m.b * dx + m.d * dy + m.f;
    const tw = dw * (Math.hypot(m.a, m.b) || 1);
    const th = dh * (Math.hypot(m.c, m.d) || 1);
    const enc = this.canvas._encoder;
    enc.u32(CV_OP_DRAW_RAW_ARGB);
    enc.f32(tx);
    enc.f32(ty);
    enc.f32(tw);
    enc.f32(th);
    enc.u32(rw);
    enc.u32(rh);
    enc.u32(clampByte(this._st.globalAlpha * 255));
    enc.rawU32Words(words);
    this.canvas._markDirty();
  }

  createImageData(w: number, h: number): CanvasImageData {
    const iw = Math.max(1, Math.round(w));
    const ih = Math.max(1, Math.round(h));
    return { width: iw, height: ih, data: new Uint8ClampedArray(iw * ih * 4) };
  }

  getImageData(sx: number, sy: number, sw: number, sh: number): CanvasImageData {
    const iw = Math.max(1, Math.round(sw));
    const ih = Math.max(1, Math.round(sh));
    const bytes = this.canvas.readPixels(Math.round(sx), Math.round(sy), iw, ih);
    return {
      width: iw,
      height: ih,
      data: new Uint8ClampedArray(bytes.buffer, bytes.byteOffset, bytes.byteLength),
    };
  }

  putImageData(imageData: CanvasImageData, dx: number, dy: number): void {
    this.save();
    this.resetTransform();
    this.drawImage(imageData, dx, dy, imageData.width, imageData.height);
    this.restore();
  }

  isPointInPath(_x: number, _y: number): boolean { return false; }
  isPointInStroke(_x: number, _y: number): boolean { return false; }
}

type DomListener = (ev: Record<string, unknown>) => void;

export class CanvasDomElement {
  readonly nodeName: string;
  readonly tagName: string;
  readonly nodeType = 1;
  readonly style: Record<string, string> = {};
  readonly children: Array<CanvasDomElement | OffscreenCanvas> = [];
  parentNode: CanvasDomElement | null = null;
  ownerDocument: unknown = null;
  private _clientW: number;
  private _clientH: number;
  private readonly _dpr: number;
  private readonly _attrs = new Map<string, string>();
  private readonly _listeners = new Map<string, Set<DomListener>>();
  private _compositorCanvasId = 0;
  private _offCanvasEv: (() => void) | null = null;
  private _flushScheduled = false;
  private _lastStats: CanvasSubmitStats = { ok: true, drawCalls: 0, nonZeroPixels: 0 };

  constructor(tag = 'div', width = 600, height = 400, dpr = 1) {
    this.nodeName = tag.toUpperCase();
    this.tagName = this.nodeName;
    this._clientW = width;
    this._clientH = height;
    this._dpr = Math.max(0.5, dpr);
  }

  get clientWidth(): number { return this._clientW; }
  set clientWidth(w: number) { this._clientW = w; }
  get clientHeight(): number { return this._clientH; }
  set clientHeight(h: number) { this._clientH = h; }
  get offsetWidth(): number { return this._clientW; }
  get offsetHeight(): number { return this._clientH; }
  get firstChild(): CanvasDomElement | OffscreenCanvas | null { return this.children[0] ?? null; }
  get canvasId(): number {
    this._ensureCompositorSlot();
    return this._compositorCanvasId;
  }

  private _ensureCompositorSlot(): number {
    if (!this._compositorCanvasId) {
      const r = callExtensionSync(
        'canvas',
        'create',
        JSON.stringify({ width: this._clientW, height: this._clientH, dpr: this._dpr }),
      );
      this._compositorCanvasId = (JSON.parse(r.text) as { canvasId: number }).canvasId;
      this._bindNativeInput();
    }
    return this._compositorCanvasId;
  }

  private _bindNativeInput(): void {
    if (this._offCanvasEv) return;
    this._offCanvasEv = onExtensionEvent('canvas', (ev, data) => {
      if (!data || typeof data !== 'object') return;
      if (ev === 'pointer') {
        const p = data as CanvasPointerPayload;
        if (p.canvasId !== this._compositorCanvasId) return;
        const type = p.phase === 'down' ? 'mousedown' : p.phase === 'up' ? 'mouseup' : 'mousemove';
        this.dispatchPointer(type, p.x, p.y, p.button);
        if (p.phase === 'up') this.dispatchPointer('click', p.x, p.y, p.button);
      } else if (ev === 'wheel') {
        const w = data as CanvasWheelPayload;
        if (w.canvasId !== this._compositorCanvasId) return;
        this.dispatchWheel(w.x, w.y, w.deltaY);
      }
    });
  }

  attach(nodeId: number): void {
    const cid = this._ensureCompositorSlot();
    if (nodeId > 0) {
      batch.commit();
      callExtensionSync('canvas', 'attach', JSON.stringify({ canvasId: cid, nodeId }));
    }
    this.flushSync();
  }

  appendChild<T extends CanvasDomElement | OffscreenCanvas>(child: T): T {
    child.parentNode = this;
    this.children.push(child);
    if (child instanceof OffscreenCanvas) child._setCompositorHost(this._rootContainer());
    else child._propagateCompositorHost(this._rootContainer());
    this._rootContainer()._scheduleComposite();
    return child;
  }

  insertBefore<T extends CanvasDomElement | OffscreenCanvas>(child: T, refChild: CanvasDomElement | OffscreenCanvas | null): T {
    child.parentNode = this;
    const idx = refChild ? this.children.indexOf(refChild) : -1;
    if (idx >= 0) this.children.splice(idx, 0, child);
    else this.children.push(child);
    if (child instanceof OffscreenCanvas) child._setCompositorHost(this._rootContainer());
    else child._propagateCompositorHost(this._rootContainer());
    this._rootContainer()._scheduleComposite();
    return child;
  }

  removeChild<T extends CanvasDomElement | OffscreenCanvas>(child: T): T {
    const idx = this.children.indexOf(child);
    if (idx >= 0) this.children.splice(idx, 1);
    child.parentNode = null;
    if (child instanceof OffscreenCanvas) child._setCompositorHost(null);
    this._rootContainer()._scheduleComposite();
    return child;
  }

  _rootContainer(): CanvasDomElement {
    let cur: CanvasDomElement = this;
    while (cur.parentNode) cur = cur.parentNode;
    return cur;
  }

  _propagateCompositorHost(root: CanvasDomElement): void {
    for (const ch of this.children) {
      if (ch instanceof OffscreenCanvas) ch._setCompositorHost(root);
      else ch._propagateCompositorHost(root);
    }
  }

  _collectCanvases(out: OffscreenCanvas[] = []): OffscreenCanvas[] {
    for (const ch of this.children) {
      if (ch instanceof OffscreenCanvas) out.push(ch);
      else ch._collectCanvases(out);
    }
    return out;
  }

  _scheduleComposite(): void {
    if (this._flushScheduled) return;
    this._flushScheduled = true;
    queueMicrotask(() => {
      this._flushScheduled = false;
      if (this._compositorCanvasId || this._collectCanvases().length > 0) {
        this.flushSync();
      }
    });
  }

  /** 将容器内所有子图层（例如 ECharts zlevel 0 底图 + 悬停 Tooltip 图层）一次性合成提交到原生 ThorVG 缓冲区 */
  flushSync(): CanvasSubmitStats {
    const cid = this._ensureCompositorSlot();
    const layers = this._collectCanvases();
    const enc = new BinEncoder(8192);
    enc.u32(CV_OP_CLEAR_ALL);
    enc.u32(0);
    enc.u32(0);
    enc.u32(0);
    enc.u32(0);
    let pxW = Math.max(1, Math.round(this._clientW * this._dpr));
    let pxH = Math.max(1, Math.round(this._clientH * this._dpr));
    for (const cv of layers) {
      if (cv.style.display === 'none') continue;
      if (cv.width > pxW) pxW = cv.width;
      if (cv.height > pxH) pxH = cv.height;
      enc.rawBytes(cv._recordedBytes());
    }
    const r = callExtensionSync(
      'canvas',
      'submit',
      JSON.stringify({ canvasId: cid, pixelWidth: pxW, pixelHeight: pxH, dpr: this._dpr }),
      { input: enc.toUint8Array() },
    );
    this._lastStats = JSON.parse(r.text) as CanvasSubmitStats;
    return this._lastStats;
  }

  get lastStats(): CanvasSubmitStats {
    return this._lastStats;
  }

  readPixels(x = 0, y = 0, width = 0, height = 0): Uint8Array {
    this.flushSync();
    const r = callExtensionSync(
      'canvas',
      'readPixels',
      JSON.stringify({ canvasId: this._compositorCanvasId, x, y, width, height }),
    );
    return r.buffer ? new Uint8Array(r.buffer) : new Uint8Array(0);
  }

  setAttribute(k: string, v: string): void { this._attrs.set(k, String(v)); }
  getAttribute(k: string): string | null { return this._attrs.get(k) ?? null; }
  removeAttribute(k: string): void { this._attrs.delete(k); }

  getBoundingClientRect(): { left: number; top: number; width: number; height: number; right: number; bottom: number; x: number; y: number } {
    return {
      left: 0,
      top: 0,
      x: 0,
      y: 0,
      width: this._clientW,
      height: this._clientH,
      right: this._clientW,
      bottom: this._clientH,
    };
  }

  addEventListener(type: string, fn: DomListener): void {
    let set = this._listeners.get(type);
    if (!set) {
      set = new Set();
      this._listeners.set(type, set);
    }
    set.add(fn);
  }

  removeEventListener(type: string, fn: DomListener): void {
    this._listeners.get(type)?.delete(fn);
  }

  dispatchEvent(ev: Record<string, unknown>): boolean {
    const type = String(ev.type ?? '');
    const fns = this._listeners.get(type);
    if (fns) {
      for (const fn of [...fns]) fn(ev);
    }
    for (const ch of this.children) {
      if (ch instanceof CanvasDomElement) ch.dispatchEvent(ev);
      else ch.dispatchEvent(ev);
    }
    return true;
  }

  dispatchPointer(type: 'mousemove' | 'mousedown' | 'mouseup' | 'click' | 'mouseout', x: number, y: number, button = 0): void {
    const ev: Record<string, unknown> = {
      type,
      target: this.children[0] ?? this,
      currentTarget: this,
      clientX: x,
      clientY: y,
      pageX: x,
      pageY: y,
      offsetX: x,
      offsetY: y,
      zrX: x,
      zrY: y,
      button,
      which: button + 1,
      preventDefault() {},
      stopPropagation() {},
    };
    this.dispatchEvent(ev);
    flushPendingAnimationFrames();
    this.flushSync();
  }

  dispatchWheel(x: number, y: number, deltaY: number): void {
    const ev: Record<string, unknown> = {
      type: 'wheel',
      target: this.children[0] ?? this,
      currentTarget: this,
      clientX: x,
      clientY: y,
      offsetX: x,
      offsetY: y,
      zrX: x,
      zrY: y,
      deltaY,
      wheelDelta: -deltaY * 120,
      zrDelta: -deltaY,
      preventDefault() {},
      stopPropagation() {},
    };
    this.dispatchEvent(ev);
    flushPendingAnimationFrames();
    this.flushSync();
  }

  destroy(): void {
    this._offCanvasEv?.();
    this._offCanvasEv = null;
    for (const ch of this.children) {
      if (ch instanceof OffscreenCanvas) ch.destroy();
      else ch.destroy();
    }
    this.children.length = 0;
    if (this._compositorCanvasId) {
      try {
        callExtensionSync('canvas', 'destroy', JSON.stringify({ canvasId: this._compositorCanvasId }));
      } catch {}
      this._compositorCanvasId = 0;
    }
  }
}

export class OffscreenCanvas {
  readonly nodeName = 'CANVAS';
  readonly tagName = 'CANVAS';
  readonly nodeType = 1;
  readonly style: Record<string, string> = {};
  parentNode: CanvasDomElement | null = null;
  private _w: number;
  private _h: number;
  private _dpr = 1;
  private _ctx2d: CanvasRenderingContext2D | null = null;
  private _nativeId = 0;
  private _dirty = false;
  private _flushPending = false;
  private _compositorHost: CanvasDomElement | null = null;
  private _repColor: RgbaTuple = { r: 120, g: 144, b: 156, a: 255 };
  private _offNativeEv: (() => void) | null = null;
  private readonly _listeners = new Map<string, Set<DomListener>>();
  private _lastStats: CanvasSubmitStats = { ok: true, drawCalls: 0, nonZeroPixels: 0 };
  readonly _encoder = new BinEncoder(4096);

  constructor(width = 300, height = 150, dpr = 1) {
    this._w = Math.max(1, Math.round(width));
    this._h = Math.max(1, Math.round(height));
    this._dpr = Math.max(0.5, dpr);
  }

  get width(): number { return this._w; }
  set width(w: number) {
    this._w = Math.max(1, Math.round(w));
    this._resetRecordedStream();
    this._markDirty();
  }

  get height(): number { return this._h; }
  set height(h: number) {
    this._h = Math.max(1, Math.round(h));
    this._resetRecordedStream();
    this._markDirty();
  }

  get clientWidth(): number { return Math.round(this._w / this._dpr); }
  get clientHeight(): number { return Math.round(this._h / this._dpr); }

  get canvasId(): number {
    this._ensureNativeSlot();
    return this._nativeId;
  }

  get lastStats(): CanvasSubmitStats {
    return this._lastStats;
  }

  private _ensureNativeSlot(): number {
    if (!this._nativeId) {
      const r = callExtensionSync(
        'canvas',
        'create',
        JSON.stringify({ width: this._w, height: this._h, dpr: this._dpr }),
      );
      this._nativeId = (JSON.parse(r.text) as { canvasId: number }).canvasId;
      this._offNativeEv = onExtensionEvent('canvas', (ev, data) => {
        if (!data || typeof data !== 'object') return;
        if (ev === 'pointer') {
          const p = data as CanvasPointerPayload;
          if (p.canvasId !== this._nativeId) return;
          const type = p.phase === 'down' ? 'mousedown' : p.phase === 'up' ? 'mouseup' : 'mousemove';
          this.dispatchEvent({
            type,
            clientX: p.x,
            clientY: p.y,
            offsetX: p.x,
            offsetY: p.y,
            zrX: p.x,
            zrY: p.y,
            button: p.button,
            preventDefault() {},
            stopPropagation() {},
          });
          if (p.phase === 'up') {
            this.dispatchEvent({
              type: 'click',
              clientX: p.x,
              clientY: p.y,
              offsetX: p.x,
              offsetY: p.y,
              zrX: p.x,
              zrY: p.y,
              button: p.button,
              preventDefault() {},
              stopPropagation() {},
            });
          }
        } else if (ev === 'wheel') {
          const w = data as CanvasWheelPayload;
          if (w.canvasId !== this._nativeId) return;
          this.dispatchEvent({
            type: 'wheel',
            clientX: w.x,
            clientY: w.y,
            offsetX: w.x,
            offsetY: w.y,
            zrX: w.x,
            zrY: w.y,
            deltaY: w.deltaY,
            wheelDelta: -w.deltaY * 120,
            zrDelta: -w.deltaY,
            preventDefault() {},
            stopPropagation() {},
          });
        }
      });
    }
    return this._nativeId;
  }

  getContext(contextId: '2d' | string): CanvasRenderingContext2D | null {
    if (contextId !== '2d') return null;
    if (!this._ctx2d) this._ctx2d = new CanvasRenderingContext2D(this);
    return this._ctx2d;
  }

  attach(nodeId: number): void {
    const cid = this._ensureNativeSlot();
    if (nodeId > 0) {
      batch.commit();
      callExtensionSync('canvas', 'attach', JSON.stringify({ canvasId: cid, nodeId }));
    }
    this.flushSync();
  }

  _setCompositorHost(host: CanvasDomElement | null): void {
    this._compositorHost = host;
  }

  _recordRepresentativeColor(c: RgbaTuple): void {
    if (c.a > 0) this._repColor = c;
  }

  peekRepresentativeColor(): RgbaTuple {
    return this._repColor;
  }

  _resetRecordedStream(): void {
    this._encoder.reset();
  }

  _recordedBytes(): Uint8Array {
    return this._encoder.toUint8Array();
  }

  _markDirty(): void {
    this._dirty = true;
    if (this._compositorHost) {
      this._compositorHost._scheduleComposite();
      return;
    }
    if (!this._flushPending && this._nativeId > 0) {
      this._flushPending = true;
      queueMicrotask(() => {
        this._flushPending = false;
        if (this._dirty && this._nativeId > 0) this.flushSync();
      });
    }
  }

  flushSync(): CanvasSubmitStats {
    const cid = this._ensureNativeSlot();
    const enc = new BinEncoder(this._encoder.byteLength + 32);
    enc.u32(CV_OP_CLEAR_ALL);
    enc.u32(0);
    enc.u32(0);
    enc.u32(0);
    enc.u32(0);
    enc.rawBytes(this._encoder.toUint8Array());
    const r = callExtensionSync(
      'canvas',
      'submit',
      JSON.stringify({ canvasId: cid, pixelWidth: this._w, pixelHeight: this._h, dpr: this._dpr }),
      { input: enc.toUint8Array() },
    );
    this._dirty = false;
    this._lastStats = JSON.parse(r.text) as CanvasSubmitStats;
    return this._lastStats;
  }

  async flush(): Promise<CanvasSubmitStats> {
    const cid = this._ensureNativeSlot();
    const enc = new BinEncoder(this._encoder.byteLength + 32);
    enc.u32(CV_OP_CLEAR_ALL);
    enc.u32(0);
    enc.u32(0);
    enc.u32(0);
    enc.u32(0);
    enc.rawBytes(this._encoder.toUint8Array());
    const r = await callExtension(
      'canvas',
      'submitAsync',
      JSON.stringify({ canvasId: cid, pixelWidth: this._w, pixelHeight: this._h, dpr: this._dpr }),
      { input: enc.toUint8Array() },
    );
    this._dirty = false;
    this._lastStats = JSON.parse(r.text) as CanvasSubmitStats;
    return this._lastStats;
  }

  readPixels(x = 0, y = 0, width = 0, height = 0): Uint8Array {
    if (this._dirty || !this._nativeId) this.flushSync();
    const r = callExtensionSync(
      'canvas',
      'readPixels',
      JSON.stringify({ canvasId: this._nativeId, x, y, width, height }),
    );
    return r.buffer ? new Uint8Array(r.buffer) : new Uint8Array(0);
  }

  getBoundingClientRect(): { left: number; top: number; width: number; height: number; right: number; bottom: number; x: number; y: number } {
    const w = this.clientWidth;
    const h = this.clientHeight;
    return { left: 0, top: 0, x: 0, y: 0, width: w, height: h, right: w, bottom: h };
  }

  setAttribute(_k: string, _v: string): void {}
  getAttribute(_k: string): string | null { return null; }

  addEventListener(type: string, fn: DomListener): void {
    let set = this._listeners.get(type);
    if (!set) {
      set = new Set();
      this._listeners.set(type, set);
    }
    set.add(fn);
  }

  removeEventListener(type: string, fn: DomListener): void {
    this._listeners.get(type)?.delete(fn);
  }

  dispatchEvent(ev: Record<string, unknown>): boolean {
    const type = String(ev.type ?? '');
    const set = this._listeners.get(type);
    if (set) {
      for (const fn of [...set]) fn(ev);
    }
    return true;
  }

  destroy(): void {
    this._offNativeEv?.();
    this._offNativeEv = null;
    this._listeners.clear();
    if (this._nativeId) {
      try {
        callExtensionSync('canvas', 'destroy', JSON.stringify({ canvasId: this._nativeId }));
      } catch {}
      this._nativeId = 0;
    }
  }
}

export function canvasVersion(): CanvasVersionInfo {
  const r = callExtensionSync('canvas', 'version');
  return JSON.parse(r.text) as CanvasVersionInfo;
}

/** 创建可直接传给 echarts.init(container, null, { renderer: 'canvas', width, height }) 的原生多图层画布容器 */
export function createChartContainer(width = 600, height = 400, dpr = 1): CanvasDomElement {
  return new CanvasDomElement('div', width, height, dpr);
}

/**
 * 向无浏览器宿主注入最小 Canvas2D / OffscreenCanvas / Path2D 与轻量伪 DOM 桩，
 * 供 Apache ECharts、Chart.js 等第三方前端可视化库在零 WebView 原生环境中直接初始化。
 */
export function installCanvasGlobals(): {
  createCanvas: (width?: number, height?: number) => OffscreenCanvas;
  measureText: (text: string, font?: string) => CanvasTextMetrics;
  uninstall: () => void;
} {
  const g = globalThis as Record<string, unknown>;
  const saved = {
    global: g.global,
    self: g.self,
    OffscreenCanvas: g.OffscreenCanvas,
    Path2D: g.Path2D,
    HTMLCanvasElement: g.HTMLCanvasElement,
    CanvasRenderingContext2D: g.CanvasRenderingContext2D,
    document: g.document,
    window: g.window,
    requestAnimationFrame: g.requestAnimationFrame,
    cancelAnimationFrame: g.cancelAnimationFrame,
  };

  if (!g.global) g.global = g;
  if (!g.self) g.self = g;
  g.OffscreenCanvas = OffscreenCanvas;
  g.Path2D = Path2D;
  g.HTMLCanvasElement = OffscreenCanvas;
  g.CanvasRenderingContext2D = CanvasRenderingContext2D;

  if (!g.requestAnimationFrame) {
    g.requestAnimationFrame = (cb: (ts: number) => void) => {
      const id = ++_rafSeq;
      const timer = setTimeout(() => {
        _pendingRafs.delete(id);
        cb(Date.now());
      }, 16);
      _pendingRafs.set(id, { timer, cb });
      return id;
    };
    g.cancelAnimationFrame = (id: unknown) => {
      const n = Number(id);
      const entry = _pendingRafs.get(n);
      if (entry) {
        clearTimeout(entry.timer);
        _pendingRafs.delete(n);
      } else {
        clearTimeout(id as ReturnType<typeof setTimeout>);
      }
    };
  }

  if (!g.document) {
    const docBody = new CanvasDomElement('body', 1280, 800, 1);
    const fakeDoc = {
      nodeType: 9,
      body: docBody,
      documentElement: docBody,
      defaultView: null as unknown,
      createElement(tag: string) {
        const low = String(tag).toLowerCase();
        if (low === 'canvas') return new OffscreenCanvas(300, 150);
        return new CanvasDomElement(low, 300, 150);
      },
      createElementNS(_ns: string, tag: string) {
        return this.createElement(tag);
      },
      addEventListener() {},
      removeEventListener() {},
    };
    g.document = fakeDoc;
  }

  if (!g.window) {
    const navObj = (g.navigator as Record<string, unknown> | undefined) ?? { userAgent: 'Mozilla/5.0 (KuawNative) Chrome/120.0.0.0', platform: 'kuaw' };
    if (!g.navigator) g.navigator = navObj;
    const winObj: Record<string, unknown> = {
      devicePixelRatio: 1,
      document: g.document,
      navigator: navObj,
      OffscreenCanvas,
      Path2D,
      HTMLCanvasElement: OffscreenCanvas,
      requestAnimationFrame: g.requestAnimationFrame,
      cancelAnimationFrame: g.cancelAnimationFrame,
      setTimeout,
      clearTimeout,
      setInterval,
      clearInterval,
      addEventListener() {},
      removeEventListener() {},
      getComputedStyle: () => ({ getPropertyValue: () => '' }),
    };
    winObj.window = winObj;
    winObj.self = winObj;
    g.window = winObj;
    if (g.document && typeof g.document === 'object') {
      (g.document as { defaultView: unknown }).defaultView = winObj;
    }
  }

  return {
    createCanvas: (w = 300, h = 150) => new OffscreenCanvas(w, h),
    measureText: (text: string, font?: string) => measureCanvasText(text, font),
    uninstall() {
      for (const [k, v] of Object.entries(saved)) {
        if (v === undefined) delete g[k];
        else g[k] = v;
      }
    },
  };
}

if (typeof (globalThis as { kuaw?: unknown }).kuaw !== 'undefined' && typeof (globalThis as { window?: unknown }).window === 'undefined') {
  installCanvasGlobals();
}

export class LottiePlayer {
  readonly canvasId: number;
  readonly width: number;
  readonly height: number;
  private _totalFrames = 0;
  private _duration = 0;
  private _destroyed = false;

  constructor(width = 300, height = 300, dpr = 1) {
    this.width = Math.max(1, Math.round(width));
    this.height = Math.max(1, Math.round(height));
    const r = callExtensionSync(
      'canvas',
      'create',
      JSON.stringify({ width: this.width, height: this.height, dpr }),
    );
    this.canvasId = (JSON.parse(r.text) as { canvasId: number }).canvasId;
  }

  get totalFrames(): number { return this._totalFrames; }
  get duration(): number { return this._duration; }

  attach(nodeId: number): void {
    if (this._destroyed || !nodeId) return;
    batch.commit();
    callExtensionSync('canvas', 'attach', JSON.stringify({ canvasId: this.canvasId, nodeId }));
  }

  async load(lottieJson: string | Record<string, unknown> | Uint8Array): Promise<LottieLoadInfo> {
    if (this._destroyed) throw Error('LottiePlayer 已销毁');
    const bytes =
      lottieJson instanceof Uint8Array
        ? lottieJson
        : encodeUtf8(typeof lottieJson === 'string' ? lottieJson : JSON.stringify(lottieJson));
    const r = await callExtension('canvas', 'loadLottie', JSON.stringify({ canvasId: this.canvasId }), { input: bytes });
    const info = JSON.parse(r.text) as LottieLoadInfo;
    this._totalFrames = info.totalFrames;
    this._duration = info.duration;
    return info;
  }

  seek(frame: number): { ok: boolean; nonZeroPixels: number } {
    if (this._destroyed) throw Error('LottiePlayer 已销毁');
    const r = callExtensionSync('canvas', 'seekLottie', JSON.stringify({ canvasId: this.canvasId, frame }));
    return JSON.parse(r.text) as { ok: boolean; nonZeroPixels: number };
  }

  readPixels(x = 0, y = 0, width = 0, height = 0): Uint8Array {
    const r = callExtensionSync(
      'canvas',
      'readPixels',
      JSON.stringify({ canvasId: this.canvasId, x, y, width, height }),
    );
    return r.buffer ? new Uint8Array(r.buffer) : new Uint8Array(0);
  }

  destroy(): void {
    if (this._destroyed) return;
    this._destroyed = true;
    try {
      callExtensionSync('canvas', 'destroy', JSON.stringify({ canvasId: this.canvasId }));
    } catch {}
  }
}

export interface CanvasSurfaceProps extends Omit<BaseProps, 'onClick' | 'onDrag'> {
  width?: number;
  height?: number;
  dpr?: number;
  /** 组件挂载后回调，返回 2D 上下文、OffscreenCanvas 与用于 ECharts 的多图层容器 */
  onReady?: (payload: {
    ctx: CanvasRenderingContext2D;
    canvas: OffscreenCanvas;
    chartContainer?: CanvasDomElement;
  }) => void;
  /** 设为 true 时以多图层 Chart 容器模式挂载（专供 Apache ECharts 等多图层引擎） */
  chartMode?: boolean;
}

const CanvasSurfaceImpl = /* @__PURE__ */ defineComponent({
  name: 'CanvasSurface',
  props: {
    width: { type: Number, default: 600 },
    height: { type: Number, default: 400 },
    dpr: { type: Number, default: 1 },
    chartMode: { type: Boolean, default: false },
    onReady: {
      type: Function as PropType<NonNullable<CanvasSurfaceProps['onReady']>>,
      default: undefined,
    },
  },
  setup(p, { attrs, expose }) {
    const box = shallowRef<(InputHandle & { id: number }) | null>(null);
    const canvas = p.chartMode ? null : new OffscreenCanvas(p.width, p.height, p.dpr);
    const container = p.chartMode ? createChartContainer(p.width, p.height, p.dpr) : null;
    onMounted(() => {
      if (container) {
        if (box.value) container.attach(box.value.id);
        const dummy = new OffscreenCanvas(p.width, p.height, p.dpr);
        p.onReady?.({ ctx: dummy.getContext('2d')!, canvas: dummy, chartContainer: container });
      } else if (canvas) {
        const ctx = canvas.getContext('2d')!;
        if (box.value) canvas.attach(box.value.id);
        p.onReady?.({ ctx, canvas });
        canvas.flushSync();
      }
    });
    onBeforeUnmount(() => {
      canvas?.destroy();
      container?.destroy();
    });
    expose({
      canvas,
      container,
      readPixels: () => (container ? container.readPixels() : canvas?.readPixels() ?? new Uint8Array(0)),
      flushSync: () => (container ? container.flushSync() : canvas?.flushSync()),
    });
    return () => h('surface', { ...attrs, ref: box });
  },
});

export const CanvasSurface = CanvasSurfaceImpl as unknown as new () => { $props: CanvasSurfaceProps };
