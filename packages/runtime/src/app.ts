// 应用级跨平台原生桌面与移动端集成（对标 Superlogical Rex / huacnlee Nex / Longbridge NSH）：
// - Dock / 应用图标数字或文本角标（setAppBadge）与后台注意力弹跳/闪烁唤醒（requestUserAttention）；
// - 运行时动态切换应用图标（setAppIcon + 零静态文件膨胀的 15 套高对比矢量栅格化 PNG 配色方案 generateAppIconPngUri）；
// - 原生系统顶部菜单栏（setAppMenu / onAppMenu，保留系统原生复制粘贴/撤销 FirstResponder 通道）；
// - 零静态音频资产膨胀的 44.1kHz 16-bit PCM 程序化耳标音效合成与原生播放（playSoundCue / playSound，内置 7 种 Rex/Nex 状态音）。
// 模块顶层零副作用，未引用的默认应用经 esbuild Tree-Shaking 后体积增量为 +0 B。
import { bindAppMenuDispatcher, sendRawCmd, type MenuItem } from './desktop.ts';
import { bytesToBase64 } from './prelude/encoding.ts';
import { APP_OP, CMD, MENU_FLAG } from './protocol.ts';

/** 设置或清空操作系统 Dock / 启动器应用角标（传 null / 0 / '' 清空角标） */
export async function setAppBadge(badge: string | number | null | undefined): Promise<boolean> {
  const label = badge === null || badge === undefined || badge === '' || badge === 0
    ? ''
    : String(badge).replace(/[\r\n\t]/g, '').slice(0, 16);
  const r = await sendRawCmd(CMD.APP, APP_OP.BADGE, 0, label);
  return r.ok;
}

/** 请求操作系统向用户发起注意力提醒（macOS Dock 弹跳 NSCriticalRequest/NSInformationalRequest；Windows 任务栏 FlashWindowEx） */
export async function requestUserAttention(critical = false): Promise<boolean> {
  const r = await sendRawCmd(CMD.APP, APP_OP.ATTENTION, critical ? 1 : 0, '');
  return r.ok;
}

/** 运行时动态更换应用 Dock / 窗口图标（支持本地 PNG/ICO 路径或 data:image/png;base64,...；传 null 恢复默认图标） */
export async function setAppIcon(source: string | null): Promise<boolean> {
  const r = await sendRawCmd(CMD.APP, APP_OP.ICON, 0, source ? String(source).trim() : '');
  return r.ok;
}

// ---------- 零静态资源膨胀的 15 套应用图标配色生成器（对标 Nex 5 色 × 3 底色方案） ----------
export type AppIconAccent = 'green' | 'blue' | 'purple' | 'red' | 'amber';
export type AppIconBase = 'graphite' | 'black' | 'white';
export type AppIconVariantId = `${AppIconAccent}-${AppIconBase}`;

const ICON_ACCENTS: Record<AppIconAccent, readonly [number, number, number]> = {
  green: [34, 197, 94],
  blue: [56, 189, 248],
  purple: [168, 85, 247],
  red: [248, 113, 113],
  amber: [251, 191, 36],
};

const ICON_BASES: Record<AppIconBase, { bg0: readonly [number, number, number]; bg1: readonly [number, number, number]; border: readonly [number, number, number] }> = {
  graphite: { bg0: [30, 41, 59], bg1: [15, 23, 42], border: [71, 85, 105] },
  black: { bg0: [18, 18, 23], bg1: [7, 7, 10], border: [52, 52, 64] },
  white: { bg0: [250, 251, 254], bg1: [226, 232, 240], border: [148, 163, 184] },
};

let crcTable: Uint32Array | null = null;
function crc32(buf: Uint8Array, start: number, len: number): number {
  if (!crcTable) {
    crcTable = new Uint32Array(256);
    for (let i = 0; i < 256; i++) {
      let c = i;
      for (let k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
      crcTable[i] = c >>> 0;
    }
  }
  let c = 0xffffffff;
  for (let i = 0; i < len; i++) c = crcTable[(c ^ buf[start + i]!) & 0xff]! ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

function adler32(buf: Uint8Array): number {
  let a = 1, b = 0;
  for (let i = 0; i < buf.length; i++) {
    a = (a + buf[i]!) % 65521;
    b = (b + a) % 65521;
  }
  return ((b << 16) | a) >>> 0;
}

function writeU32BE(dst: Uint8Array, off: number, val: number): void {
  dst[off] = (val >>> 24) & 0xff;
  dst[off + 1] = (val >>> 16) & 0xff;
  dst[off + 2] = (val >>> 8) & 0xff;
  dst[off + 3] = val & 0xff;
}

function encodeRgbaPng(width: number, height: number, rgba: Uint8Array): Uint8Array {
  const rowRaw = 1 + width * 4;
  const raw = new Uint8Array(rowRaw * height);
  for (let y = 0; y < height; y++) {
    const ro = y * rowRaw;
    raw[ro] = 0;
    raw.set(rgba.subarray(y * width * 4, (y + 1) * width * 4), ro + 1);
  }
  const blocks: Uint8Array[] = [];
  for (let off = 0; off < raw.length; off += 65535) {
    const chunk = raw.subarray(off, Math.min(raw.length, off + 65535));
    const last = off + chunk.length >= raw.length ? 1 : 0;
    const blk = new Uint8Array(5 + chunk.length);
    blk[0] = last;
    blk[1] = chunk.length & 0xff;
    blk[2] = (chunk.length >>> 8) & 0xff;
    const nlen = (~chunk.length) & 0xffff;
    blk[3] = nlen & 0xff;
    blk[4] = (nlen >>> 8) & 0xff;
    blk.set(chunk, 5);
    blocks.push(blk);
  }
  const zBodyLen = blocks.reduce((s, b) => s + b.length, 0);
  const zdat = new Uint8Array(2 + zBodyLen + 4);
  zdat[0] = 0x78;
  zdat[1] = 0x01;
  let zo = 2;
  for (const b of blocks) { zdat.set(b, zo); zo += b.length; }
  writeU32BE(zdat, zo, adler32(raw));

  const total = 8 + (12 + 13) + (12 + zdat.length) + 12;
  const out = new Uint8Array(total);
  out.set([137, 80, 78, 71, 13, 10, 26, 10], 0);
  let p = 8;
  const writeChunk = (fourcc: string, data: Uint8Array) => {
    writeU32BE(out, p, data.length);
    for (let i = 0; i < 4; i++) out[p + 4 + i] = fourcc.charCodeAt(i);
    out.set(data, p + 8);
    writeU32BE(out, p + 8 + data.length, crc32(out, p + 4, 4 + data.length));
    p += 12 + data.length;
  };
  const ihdr = new Uint8Array(13);
  writeU32BE(ihdr, 0, width);
  writeU32BE(ihdr, 4, height);
  ihdr[8] = 8;
  ihdr[9] = 6;
  writeChunk('IHDR', ihdr);
  writeChunk('IDAT', zdat);
  writeChunk('IEND', new Uint8Array(0));
  return out;
}

function sdSegment(px: number, py: number, ax: number, ay: number, bx: number, by: number): number {
  const vx = px - ax, vy = py - ay, ux = bx - ax, uy = by - ay;
  const h = Math.min(1, Math.max(0, (vx * ux + vy * uy) / (ux * ux + uy * uy)));
  const dx = vx - ux * h, dy = vy - uy * h;
  return Math.hypot(dx, dy);
}

function sdRRect(px: number, py: number, cx: number, cy: number, hx: number, hy: number, r: number): number {
  const dx = Math.abs(px - cx) - (hx - r);
  const dy = Math.abs(py - cy) - (hy - r);
  return Math.hypot(Math.max(dx, 0), Math.max(dy, 0)) + Math.min(Math.max(dx, dy), 0) - r;
}

function sdSquircle(px: number, py: number, cx: number, cy: number, h: number, r: number): number {
  const dr = sdRRect(px, py, cx, cy, h, h, r);
  const nx = Math.max(Math.abs(px - cx) / h, 1e-5);
  const ny = Math.max(Math.abs(py - cy) / h, 1e-5);
  const dse = (Math.pow(Math.pow(nx, 4.7) + Math.pow(ny, 4.7), 1 / 4.7) - 1) * h;
  return 0.62 * dr + 0.38 * dse;
}

function sstep(e0: number, e1: number, x: number): number {
  const t = Math.min(1, Math.max(0, (x - e0) / (e1 - e0)));
  return t * t * (3 - 2 * t);
}

const iconCache = new Map<string, string>();

/** 按指定配色（如 'green-graphite' | 'blue-black' | 'amber-white'）即时合成高对比分屏智能体工作台图标 PNG data URI */
export function generateAppIconPngUri(variant: AppIconVariantId = 'green-graphite', size = 192): string {
  const n = Math.max(32, Math.min(256, Math.round(size)));
  const key = `${variant}:${n}`;
  const hit = iconCache.get(key);
  if (hit) return hit;
  const [accKey, baseKey] = variant.split('-') as [AppIconAccent, AppIconBase];
  const acc = ICON_ACCENTS[accKey] ?? ICON_ACCENTS.green;
  const base = ICON_BASES[baseKey] ?? ICON_BASES.graphite;
  const isLight = baseKey === 'white';
  const rgba = new Uint8Array(n * n * 4);
  const aa = 1.15 / n;
  const bodyH = 0.415;
  const bodyR = 0.184;
  const bezel = 0.036;

  for (let y = 0; y < n; y++) {
    const v = (y + 0.5) / n;
    for (let x = 0; x < n; x++) {
      const u = (x + 0.5) / n;
      const idx = (y * n + x) * 4;
      const dBody = sdSquircle(u, v, 0.5, 0.5, bodyH, bodyR);
      if (dBody > aa * 1.5) continue;
      const alpha = 1 - sstep(-aa, aa, dBody);
      const diag = Math.min(1, Math.max(0, u * 0.42 + v * 0.78));
      let r = base.bg0[0] * (1 - diag) + base.bg1[0] * diag;
      let g = base.bg0[1] * (1 - diag) + base.bg1[1] * diag;
      let b = base.bg0[2] * (1 - diag) + base.bg1[2] * diag;

      // 阳极氧化倒角高光边
      const rim = (1 - sstep(0, 0.014, Math.abs(dBody + 0.005))) * Math.min(1, Math.max(0, 1.16 - (u * 0.85 + v * 1.05)));
      r += (base.border[0] - r) * rim * 0.85 + (isLight ? 16 : 38) * rim;
      g += (base.border[1] - g) * rim * 0.85 + (isLight ? 18 : 48) * rim;
      b += (base.border[2] - b) * rim * 0.85 + (isLight ? 20 : 66) * rim;

      // 同心内嵌工作台玻璃面板
      const dStage = dBody + bezel;
      if (dStage < aa) {
        const sm = 1 - sstep(-aa, aa, dStage);
        const g1 = Math.exp(-((u - 0.37) ** 2 + (v - 0.56) ** 2) / 0.072);
        let sr = (isLight ? 244 - 10 * v : 7 + 9 * v) + acc[0] * 0.14 * g1;
        let sg = (isLight ? 247 - 12 * v : 10 + 13 * v) + acc[1] * 0.16 * g1;
        let sb = (isLight ? 252 - 14 * v : 17 + 23 * v) + acc[2] * 0.18 * g1;

        // 顶部胶囊栏与分屏线
        if (v < 0.246) {
          const hm = 1 - sstep(0.246 - aa, 0.246 + aa, v);
          sr += ((isLight ? 215 : 38) - sr) * hm * 0.28;
          sg += ((isLight ? 224 : 52) - sg) * hm * 0.28;
          sb += ((isLight ? 236 : 78) - sb) * hm * 0.28;
        }
        if (v > 0.25 && Math.abs(u - 0.636) < 0.012) {
          const sl = (1 - sstep(0, 0.0045, Math.abs(u - 0.636))) * 0.32;
          sr += (acc[0] - sr) * sl;
          sg += (acc[1] - sg) * sl;
          sb += (acc[2] - sb) * sl;
        }

        // 右栏四角智能体星芒 (✦) 与代码节奏条
        const ax = Math.hypot((u - 0.744) / 0.056, 0.085) - 0.085;
        const ay = Math.hypot((v - 0.382) / 0.056, 0.085) - 0.085;
        const dStar = (Math.pow(Math.pow(Math.max(ax, 1e-4), 0.7) + Math.pow(Math.max(ay, 1e-4), 0.7), 1 / 0.7) - 0.86) * 0.035;
        if (dStar < aa) {
          const stm = (1 - sstep(-aa, aa, dStar)) * 0.95;
          sr += ((isLight ? acc[0] : Math.min(255, acc[0] + 95)) - sr) * stm;
          sg += ((isLight ? acc[1] : Math.min(255, acc[1] + 95)) - sg) * stm;
          sb += ((isLight ? acc[2] : Math.min(255, acc[2] + 95)) - sb) * stm;
        }
        if (u > 0.66 && v > 0.49 && v < 0.66) {
          const db1 = sdRRect(u, v, 0.744, 0.525, 0.062, 0.012, 0.012);
          const db2 = sdRRect(u, v, 0.732, 0.585, 0.050, 0.012, 0.012);
          const dbm = 1 - sstep(-aa, aa, Math.min(db1, db2));
          if (dbm > 0) {
            sr += (acc[0] - sr) * dbm * 0.65;
            sg += (acc[1] - sg) * dbm * 0.65;
            sb += (acc[2] - sb) * dbm * 0.65;
          }
        }

        // 左栏主视觉 `>_` 终端提示符
        const dChev = Math.min(
          sdSegment(u, v, 0.258, 0.412, 0.406, 0.540),
          sdSegment(u, v, 0.406, 0.540, 0.258, 0.668),
        ) - 0.036;
        const dCur = sdRRect(u, v, 0.496, 0.658, 0.072, 0.029, 0.024);
        const dGlyph = Math.min(dChev, dCur);
        if (dGlyph < 0.035) {
          const bloom = Math.exp(-Math.max(0, dGlyph) / 0.024) * (isLight ? 0.14 : 0.26);
          sr += (acc[0] - sr) * bloom;
          sg += (acc[1] - sg) * bloom;
          sb += (acc[2] - sb) * bloom;
        }
        if (dGlyph < aa) {
          const gm = 1 - sstep(-aa, aa, dGlyph);
          const gt = Math.min(1, Math.max(0, (u - 0.23) * 1.8 + (v - 0.39) * 1.1));
          const gr = Math.min(255, acc[0] * (1 - gt * 0.15) + 38 * gt);
          const gg = Math.min(255, acc[1] * (1 - gt * 0.1) + 46 * gt);
          const gb = Math.min(255, acc[2] * (1 - gt * 0.18) + 28 * (1 - gt));
          sr += (gr - sr) * gm;
          sg += (gg - sg) * gm;
          sb += (gb - sb) * gm;
        }

        r += (sr - r) * sm;
        g += (sg - g) * sm;
        b += (sb - b) * sm;
      }

      rgba[idx] = Math.min(255, Math.max(0, Math.round(r)));
      rgba[idx + 1] = Math.min(255, Math.max(0, Math.round(g)));
      rgba[idx + 2] = Math.min(255, Math.max(0, Math.round(b)));
      rgba[idx + 3] = Math.min(255, Math.max(0, Math.round(alpha * 255)));
    }
  }
  const uri = `data:image/png;base64,${bytesToBase64(encodeRgbaPng(n, n, rgba))}`;
  iconCache.set(key, uri);
  return uri;
}

export const APP_ICON_VARIANTS: readonly { id: AppIconVariantId; label: string; accent: string; base: string }[] = [
  { id: 'green-graphite', label: '翡翠石墨', accent: '#22c55e', base: '#1e293b' },
  { id: 'green-black', label: '翡翠曜黑', accent: '#22c55e', base: '#09090b' },
  { id: 'green-white', label: '翡翠霜白', accent: '#16a34a', base: '#f8fafc' },
  { id: 'blue-graphite', label: '天青石墨', accent: '#38bdf8', base: '#1e293b' },
  { id: 'blue-black', label: '天青曜黑', accent: '#38bdf8', base: '#09090b' },
  { id: 'blue-white', label: '天青霜白', accent: '#0284c7', base: '#f8fafc' },
  { id: 'purple-graphite', label: '极光紫墨', accent: '#a855f7', base: '#1e293b' },
  { id: 'purple-black', label: '极光曜黑', accent: '#a855f7', base: '#09090b' },
  { id: 'purple-white', label: '极光霜白', accent: '#9333ea', base: '#f8fafc' },
  { id: 'amber-graphite', label: '琥珀石墨', accent: '#fbbf24', base: '#1e293b' },
  { id: 'amber-black', label: '琥珀曜黑', accent: '#fbbf24', base: '#09090b' },
  { id: 'amber-white', label: '琥珀霜白', accent: '#d97706', base: '#f8fafc' },
  { id: 'red-graphite', label: '珊瑚石墨', accent: '#f87171', base: '#1e293b' },
  { id: 'red-black', label: '珊瑚曜黑', accent: '#f87171', base: '#09090b' },
  { id: 'red-white', label: '珊瑚霜白', accent: '#dc2626', base: '#f8fafc' },
];

// ---------- 零音频文件膨胀的 44.1kHz 16-bit PCM 耳标音效合成与原生播放 ----------
export type SystemSoundCue = 'attention' | 'ready' | 'success' | 'warning' | 'error' | 'loading' | 'tap';

interface ToneNote {
  readonly freq: number;
  readonly startMs: number;
  readonly durMs: number;
  readonly gain: number;
}

const CUE_RECIPES: Record<SystemSoundCue, readonly ToneNote[]> = {
  attention: [
    { freq: 587.33, startMs: 0, durMs: 95, gain: 0.42 },
    { freq: 880.0, startMs: 85, durMs: 140, gain: 0.48 },
  ],
  ready: [
    { freq: 523.25, startMs: 0, durMs: 90, gain: 0.36 },
    { freq: 659.25, startMs: 75, durMs: 120, gain: 0.40 },
  ],
  success: [
    { freq: 523.25, startMs: 0, durMs: 75, gain: 0.34 },
    { freq: 659.25, startMs: 65, durMs: 80, gain: 0.38 },
    { freq: 783.99, startMs: 130, durMs: 140, gain: 0.44 },
  ],
  warning: [
    { freq: 440.0, startMs: 0, durMs: 100, gain: 0.42 },
    { freq: 349.23, startMs: 105, durMs: 130, gain: 0.42 },
  ],
  error: [
    { freq: 311.13, startMs: 0, durMs: 110, gain: 0.46 },
    { freq: 233.08, startMs: 100, durMs: 160, gain: 0.48 },
  ],
  loading: [
    { freq: 493.88, startMs: 0, durMs: 70, gain: 0.24 },
  ],
  tap: [
    { freq: 1046.5, startMs: 0, durMs: 28, gain: 0.22 },
  ],
};

const cueWavCache = new Map<SystemSoundCue, string>();

/** 合成指定语义提示音的标准 RIFF WAVE（22050Hz 16-bit 单声道）data URI */
export function synthesizeCueWavUri(cue: SystemSoundCue): string {
  const hit = cueWavCache.get(cue);
  if (hit) return hit;
  const notes = CUE_RECIPES[cue] ?? CUE_RECIPES.tap;
  const sr = 22050;
  let endMs = 60;
  for (const n of notes) endMs = Math.max(endMs, n.startMs + n.durMs + 15);
  const samples = Math.ceil((endMs / 1000) * sr);
  const dataBytes = samples * 2;
  const wav = new Uint8Array(44 + dataBytes);
  const dv = new DataView(wav.buffer);
  const put4 = (off: number, s: string) => {
    for (let i = 0; i < 4; i++) wav[off + i] = s.charCodeAt(i);
  };
  put4(0, 'RIFF');
  dv.setUint32(4, 36 + dataBytes, true);
  put4(8, 'WAVE');
  put4(12, 'fmt ');
  dv.setUint32(16, 16, true);
  dv.setUint16(20, 1, true);
  dv.setUint16(22, 1, true);
  dv.setUint32(24, sr, true);
  dv.setUint32(28, sr * 2, true);
  dv.setUint16(32, 2, true);
  dv.setUint16(34, 16, true);
  put4(36, 'data');
  dv.setUint32(40, dataBytes, true);

  for (let i = 0; i < samples; i++) {
    const tMs = (i / sr) * 1000;
    let v = 0;
    for (const n of notes) {
      const dt = tMs - n.startMs;
      if (dt < 0 || dt > n.durMs) continue;
      const attack = Math.min(1, dt / 6);
      const decay = Math.exp((-3.2 * dt) / n.durMs);
      const phase = 2 * Math.PI * n.freq * (dt / 1000);
      v += (Math.sin(phase) + 0.18 * Math.sin(phase * 2)) * attack * decay * n.gain;
    }
    const clamped = Math.max(-0.98, Math.min(0.98, v));
    dv.setInt16(44 + i * 2, Math.round(clamped * 32767), true);
  }
  const uri = `data:audio/wav;base64,${bytesToBase64(wav)}`;
  cueWavCache.set(cue, uri);
  return uri;
}

/** 播放本地 .wav 文件或内存 data:audio/wav;base64,...（volume 范围 0..1，默认 0.75） */
export async function playSound(source: string, volume = 0.75): Promise<boolean> {
  if (!source) return false;
  const volPct = Math.max(0, Math.min(100, Math.round(volume * 100)));
  if (volPct === 0) return true;
  const r = await sendRawCmd(CMD.APP, APP_OP.SOUND, volPct, source);
  return r.ok;
}

/** 播放内置 7 种编程智能体 / 工作台状态耳标提示音（零外部音频资产依赖） */
export async function playSoundCue(cue: SystemSoundCue, volume = 0.75): Promise<boolean> {
  if (volume <= 0) return true;
  return playSound(synthesizeCueWavUri(cue), volume);
}

// ---------- 操作系统顶部原生菜单栏（macOS NSApp.mainMenu / Windows HMENU） ----------
export type AppMenuRole = 'hide' | 'quit' | 'undo' | 'redo' | 'cut' | 'copy' | 'paste' | 'selectAll' | 'minimize' | 'close';

export type AppMenuEntry =
  | MenuItem
  | { role: AppMenuRole; label: string; shortcut?: string; disabled?: boolean; separator?: false };

export interface AppMenuSection {
  readonly title: string;
  readonly items: readonly AppMenuEntry[];
}

const appMenuListeners = new Set<(itemId: string) => void>();
let menuHookBound = false;

function ensureAppMenuHook(): void {
  if (menuHookBound) return;
  menuHookBound = true;
  bindAppMenuDispatcher(itemId => {
    for (const fn of [...appMenuListeners]) fn(itemId);
  });
}

const cleanCell = (s: string) => s.replace(/[\r\n\t]/g, ' ');

/** 设置操作系统顶部原生应用菜单栏（传空数组恢复宿主默认菜单） */
export async function setAppMenu(sections: readonly AppMenuSection[]): Promise<boolean> {
  ensureAppMenuHook();
  if (!sections.length) {
    const r = await sendRawCmd(CMD.APP, APP_OP.MENU, 0, '');
    return r.ok;
  }
  const lines: string[] = [];
  for (const sec of sections) {
    const secTitle = cleanCell(sec.title || 'App');
    for (const it of sec.items) {
      if ('separator' in it && it.separator) {
        lines.push(`${secTitle}\t-\t${MENU_FLAG.SEP}\t-`);
      } else if ('role' in it) {
        const fl = it.disabled ? MENU_FLAG.DISABLED : 0;
        lines.push(`${secTitle}\t@role:${it.role}\t${fl}\t${cleanCell(it.label)}${it.shortcut ? `\t${cleanCell(it.shortcut)}` : ''}`);
      } else {
        const fl = (it.disabled ? MENU_FLAG.DISABLED : 0) | (it.checked ? MENU_FLAG.CHECKED : 0);
        lines.push(`${secTitle}\t${cleanCell(it.id)}\t${fl}\t${cleanCell(it.label)}${it.shortcut ? `\t${cleanCell(it.shortcut)}` : ''}`);
      }
    }
  }
  const r = await sendRawCmd(CMD.APP, APP_OP.MENU, 0, lines.join('\n'));
  return r.ok;
}

/** 订阅系统顶部原生应用菜单栏自定义菜单项点击事件，返回取消订阅函数 */
export function onAppMenu(listener: (itemId: string) => void): () => void {
  ensureAppMenuHook();
  appMenuListeners.add(listener);
  return () => { appMenuListeners.delete(listener); };
}
