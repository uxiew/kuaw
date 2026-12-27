// Nex 终端与工作台主题引擎：
// - 内置 8 套精选深浅色专业终端主题（含完整 16 色 ANSI 调色板与工作台外壳语义令牌）；
// - 支持 Ghostty 配置、iTerm2 (.itermcolors XML Plist)、Nex/SuperDesign JSON、Windows Terminal JSON 四种外部主题无损导入；
// - 基于 kuaw defineTheme + setTheme 实现工作台外壳与终端 ANSI 色槽毫秒级零重建实时预览。
import { defineTheme, setTheme, type Color } from '@kuaw/vue';
import { UI_DARK_TOKENS, UI_LIGHT_TOKENS } from '@kuaw/ui';

export interface NexTheme {
  readonly id: string;
  readonly name: string;
  readonly dark: boolean;
  readonly background: `#${string}`;
  readonly foreground: `#${string}`;
  readonly cursor: `#${string}`;
  readonly selection: `#${string}`;
  readonly accent: `#${string}`;
  readonly surface: `#${string}`;
  readonly panel: `#${string}`;
  readonly control: `#${string}`;
  readonly line: `#${string}`;
  readonly muted: `#${string}`;
  /** 标准 16 色 ANSI 调色板（0..7 标准色，8..15 高亮色） */
  readonly ansi: readonly `#${string}`[];
}

export const BUILTIN_THEMES: readonly NexTheme[] = [
  {
    id: 'nex-dark',
    name: 'Nex Dark',
    dark: true,
    background: '#0b101b',
    foreground: '#e2e8f0',
    cursor: '#38bdf8',
    selection: '#1e3a5f',
    accent: '#38bdf8',
    surface: '#080c14',
    panel: '#111827',
    control: '#1f2937',
    line: '#263244',
    muted: '#8b9bb4',
    ansi: [
      '#1e293b', '#f87171', '#4ade80', '#facc15', '#60a5fa', '#c084fc', '#22d3ee', '#cbd5e1',
      '#475569', '#fca5a5', '#86efac', '#fde047', '#93c5fd', '#d8b4fe', '#67e8f9', '#f8fafc',
    ],
  },
  {
    id: 'tokyo-night',
    name: 'Tokyo Night',
    dark: true,
    background: '#1a1b26',
    foreground: '#c0caf5',
    cursor: '#7aa2f7',
    selection: '#283457',
    accent: '#7aa2f7',
    surface: '#16161e',
    panel: '#1f2335',
    control: '#292e42',
    line: '#3b4261',
    muted: '#737aa2',
    ansi: [
      '#15161e', '#f7768e', '#9ece6a', '#e0af68', '#7aa2f7', '#bb9af7', '#7dcfff', '#a9b1d6',
      '#414868', '#f7768e', '#9ece6a', '#e0af68', '#7aa2f7', '#bb9af7', '#7dcfff', '#c0caf5',
    ],
  },
  {
    id: 'catppuccin-mocha',
    name: 'Catppuccin Mocha',
    dark: true,
    background: '#1e1e2e',
    foreground: '#cdd6f4',
    cursor: '#cba6f7',
    selection: '#313244',
    accent: '#89b4fa',
    surface: '#11111b',
    panel: '#181825',
    control: '#313244',
    line: '#45475a',
    muted: '#9399b2',
    ansi: [
      '#45475a', '#f38ba8', '#a6e3a1', '#f9e2af', '#89b4fa', '#f5c2e7', '#94e2d5', '#bac2de',
      '#585b70', '#f38ba8', '#a6e3a1', '#f9e2af', '#89b4fa', '#f5c2e7', '#94e2d5', '#a6adc8',
    ],
  },
  {
    id: 'ghostty-carbon',
    name: 'Ghostty Carbon',
    dark: true,
    background: '#121316',
    foreground: '#e5e7eb',
    cursor: '#34d399',
    selection: '#1f3a33',
    accent: '#34d399',
    surface: '#0c0d0f',
    panel: '#181a1f',
    control: '#23262e',
    line: '#2f333d',
    muted: '#8e95a5',
    ansi: [
      '#1f232a', '#ef4444', '#10b981', '#f59e0b', '#3b82f6', '#a855f7', '#06b6d4', '#d1d5db',
      '#4b5563', '#f87171', '#34d399', '#fbbf24', '#60a5fa', '#c084fc', '#22d3ee', '#ffffff',
    ],
  },
  {
    id: 'dracula',
    name: 'Dracula',
    dark: true,
    background: '#282a36',
    foreground: '#f8f8f2',
    cursor: '#ff79c6',
    selection: '#44475a',
    accent: '#bd93f9',
    surface: '#1e1f29',
    panel: '#21222c',
    control: '#343746',
    line: '#44475a',
    muted: '#8b95c9',
    ansi: [
      '#21222c', '#ff5555', '#50fa7b', '#f1fa8c', '#bd93f9', '#ff79c6', '#8be9fd', '#f8f8f2',
      '#6272a4', '#ff6e6e', '#69ff94', '#ffffa5', '#d6acff', '#ff92df', '#a4ffff', '#ffffff',
    ],
  },
  {
    id: 'solarized-dark',
    name: 'Solarized Dark',
    dark: true,
    background: '#002b36',
    foreground: '#93a1a1',
    cursor: '#2aa198',
    selection: '#073642',
    accent: '#268bd2',
    surface: '#00212b',
    panel: '#073642',
    control: '#0b4352',
    line: '#165363',
    muted: '#657b83',
    ansi: [
      '#073642', '#dc322f', '#859900', '#b58900', '#268bd2', '#d33682', '#2aa198', '#eee8d5',
      '#586e75', '#cb4b16', '#586e75', '#657b83', '#839496', '#6c71c4', '#93a1a1', '#fdf6e3',
    ],
  },
  {
    id: 'nex-light',
    name: 'Nex Light',
    dark: false,
    background: '#ffffff',
    foreground: '#0f172a',
    cursor: '#2563eb',
    selection: '#dbeafe',
    accent: '#2563eb',
    surface: '#f1f5f9',
    panel: '#ffffff',
    control: '#e2e8f0',
    line: '#cbd5e1',
    muted: '#64748b',
    ansi: [
      '#0f172a', '#dc2626', '#16a34a', '#ca8a04', '#2563eb', '#9333ea', '#0891b2', '#475569',
      '#64748b', '#ef4444', '#22c55e', '#eab308', '#3b82f6', '#a855f7', '#06b6d4', '#020617',
    ],
  },
  {
    id: 'github-light',
    name: 'GitHub Light',
    dark: false,
    background: '#ffffff',
    foreground: '#1f2328',
    cursor: '#0969da',
    selection: '#ddf4ff',
    accent: '#0969da',
    surface: '#f6f8fa',
    panel: '#ffffff',
    control: '#eaeef2',
    line: '#d0d7de',
    muted: '#59636e',
    ansi: [
      '#24292f', '#cf222e', '#116329', '#4d2d00', '#0969da', '#8250df', '#1b7c83', '#6e7781',
      '#57606a', '#a40e26', '#1a7f37', '#633c01', '#218bff', '#a475f9', '#3192aa', '#1f2328',
    ],
  },
];

function normHex(raw: string | undefined, fallback: `#${string}`): `#${string}` {
  if (!raw) return fallback;
  const s = raw.trim().replace(/^0x/i, '#');
  const h = s.startsWith('#') ? s.slice(1) : s;
  if (/^[\da-f]{3}$/i.test(h)) {
    return `#${h[0]}${h[0]}${h[1]}${h[1]}${h[2]}${h[2]}`.toLowerCase() as `#${string}`;
  }
  if (/^[\da-f]{6}$/i.test(h)) {
    return `#${h}`.toLowerCase() as `#${string}`;
  }
  if (/^[\da-f]{8}$/i.test(h)) {
    return `#${h.slice(0, 6)}`.toLowerCase() as `#${string}`;
  }
  return fallback;
}

function isDarkHex(hex: `#${string}`): boolean {
  const n = parseInt(hex.slice(1, 7), 16);
  const r = (n >> 16) & 255;
  const g = (n >> 8) & 255;
  const b = n & 255;
  return (r * 299 + g * 587 + b * 114) / 1000 < 140;
}

function shiftLum(hex: `#${string}`, delta: number): `#${string}` {
  const n = parseInt(hex.slice(1, 7), 16);
  const clamp = (v: number) => Math.max(0, Math.min(255, Math.round(v)));
  const r = clamp(((n >> 16) & 255) + delta);
  const g = clamp(((n >> 8) & 255) + delta);
  const b = clamp((n & 255) + delta);
  return `#${((1 << 24) | (r << 16) | (g << 8) | b).toString(16).slice(1)}` as `#${string}`;
}

function slugId(name: string): string {
  return name.toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/^-+|-+$/g, '') || `custom-${Date.now()}`;
}

/** 将 NexTheme 注册并立即切换为当前全局主题，同时注册 @0..@15 ANSI 令牌，换主题零终端快照重拉 */
export function applyNexTheme(theme: NexTheme): void {
  const ansiTokens: Record<string, `#${string}`> = {
    termBg: theme.background,
    termFg: theme.foreground,
    termCursor: theme.cursor,
    termSelect: theme.selection,
  };
  for (let i = 0; i < 16; i++) {
    ansiTokens[`ansi${i}`] = theme.ansi[i] ?? (theme.dark ? '#e2e8f0' : '#0f172a');
  }
  const key = `nex:${theme.id}`;
  defineTheme(key, {
    ...(theme.dark ? UI_DARK_TOKENS : UI_LIGHT_TOKENS),
    text: theme.foreground,
    muted: theme.muted,
    surface: theme.surface,
    panel: theme.panel,
    control: theme.control,
    field: theme.background,
    line: theme.line,
    accent: theme.accent,
    select: theme.selection,
    ...ansiTokens,
  });
  setTheme(key);
}

/** 将 C 引擎快照输出的紧凑色标（"@0".."@15" / "@fg" / "@bg" / "#rrggbb"）解析为 kuaw 主题令牌或颜色值 */
export function resolvePtyColorTag(tag: string): Color | undefined {
  if (!tag) return undefined;
  if (tag[0] === '#') return tag as `#${string}`;
  if (tag === '@fg') return 'termFg';
  if (tag === '@bg') return 'termBg';
  if (tag[0] === '@') {
    const idx = Number(tag.slice(1));
    if (Number.isInteger(idx) && idx >= 0 && idx < 16) return `ansi${idx}`;
  }
  return undefined;
}

/**
 * 四合一外部终端主题解析器：
 * 1. iTerm2 `.itermcolors` XML Plist
 * 2. Ghostty 纯文本配置（`background = #...`, `palette = 0=#...`）
 * 3. Nex / SuperDesignTokens JSON
 * 4. Windows Terminal / Alacritty JSON 色表
 */
export function parseExternalTheme(raw: string, fallbackName = 'Imported Theme'): NexTheme {
  const trimmed = raw.trim();
  if (!trimmed) throw Error('主题内容为空');

  const baseDark = BUILTIN_THEMES[0]!;
  const baseLight = BUILTIN_THEMES[6]!;

  // 1. iTerm2 .itermcolors XML Plist
  if (trimmed.includes('<plist') || trimmed.includes('Ansi 0 Color')) {
    const pickPlistColor = (keyName: string): `#${string}` | undefined => {
      const idx = trimmed.indexOf(`<key>${keyName}</key>`);
      if (idx < 0) return undefined;
      const dictStart = trimmed.indexOf('<dict>', idx);
      const dictEnd = trimmed.indexOf('</dict>', dictStart);
      if (dictStart < 0 || dictEnd < 0) return undefined;
      const block = trimmed.slice(dictStart, dictEnd);
      const comp = (c: string): number => {
        const m = new RegExp(`<key>${c} Component</key>\\s*<(?:real|integer)>([\\d.]+)</(?:real|integer)>`).exec(block);
        return m ? Math.max(0, Math.min(255, Math.round(parseFloat(m[1]!) * 255))) : 0;
      };
      const r = comp('Red'), g = comp('Green'), b = comp('Blue');
      return `#${((1 << 24) | (r << 16) | (g << 8) | b).toString(16).slice(1)}` as `#${string}`;
    };

    const bg = pickPlistColor('Background Color') ?? baseDark.background;
    const dark = isDarkHex(bg);
    const tpl = dark ? baseDark : baseLight;
    const fg = pickPlistColor('Foreground Color') ?? tpl.foreground;
    const ansi: `#${string}`[] = [];
    for (let i = 0; i < 16; i++) {
      ansi.push(pickPlistColor(`Ansi ${i} Color`) ?? tpl.ansi[i]!);
    }
    return {
      id: slugId(fallbackName),
      name: fallbackName,
      dark,
      background: bg,
      foreground: fg,
      cursor: pickPlistColor('Cursor Color') ?? ansi[4]!,
      selection: pickPlistColor('Selection Color') ?? shiftLum(bg, dark ? 26 : -24),
      accent: ansi[4]!,
      surface: shiftLum(bg, dark ? -6 : -10),
      panel: shiftLum(bg, dark ? 8 : 0),
      control: shiftLum(bg, dark ? 18 : -16),
      line: shiftLum(bg, dark ? 30 : -32),
      muted: ansi[8]!,
      ansi,
    };
  }

  // 2. JSON 格式（Nex / SuperDesignTokens / Windows Terminal）
  if (trimmed.startsWith('{')) {
    const obj = JSON.parse(trimmed) as Record<string, any>;
    const src = (obj.colors && typeof obj.colors === 'object' && !Array.isArray(obj.colors)) ? obj.colors : obj;
    const name = String(obj.name ?? fallbackName).trim() || fallbackName;
    const bg = normHex(src.background ?? src.bg, baseDark.background);
    const dark = typeof obj.dark === 'boolean' ? obj.dark : isDarkHex(bg);
    const tpl = dark ? baseDark : baseLight;
    const fg = normHex(src.foreground ?? src.fg ?? src.text, tpl.foreground);

    const wtKeys = [
      'black', 'red', 'green', 'yellow', 'blue', 'purple', 'cyan', 'white',
      'brightBlack', 'brightRed', 'brightGreen', 'brightYellow', 'brightBlue', 'brightPurple', 'brightCyan', 'brightWhite',
    ] as const;
    const ansiSrc = Array.isArray(obj.ansi) ? obj.ansi : Array.isArray(obj.palette) ? obj.palette : null;
    const ansi: `#${string}`[] = [];
    for (let i = 0; i < 16; i++) {
      const fromArr = ansiSrc?.[i];
      const wtKey = wtKeys[i]!;
      const altMagenta = i === 5 ? src.magenta : i === 13 ? src.brightMagenta : undefined;
      ansi.push(normHex(fromArr ?? src[wtKey] ?? altMagenta, tpl.ansi[i]!));
    }
    const accent = normHex(src.accent ?? src.primary ?? src.cursorColor ?? src.cursor, ansi[4]!);
    return {
      id: slugId(obj.id ?? name),
      name,
      dark,
      background: bg,
      foreground: fg,
      cursor: normHex(src.cursor ?? src.cursorColor, accent),
      selection: normHex(src.selection ?? src.selectionBackground, shiftLum(bg, dark ? 26 : -24)),
      accent,
      surface: normHex(src.surface, shiftLum(bg, dark ? -6 : -10)),
      panel: normHex(src.panel, shiftLum(bg, dark ? 8 : 0)),
      control: normHex(src.control, shiftLum(bg, dark ? 18 : -16)),
      line: normHex(src.line ?? src.border, shiftLum(bg, dark ? 30 : -32)),
      muted: normHex(src.muted, ansi[8]!),
      ansi,
    };
  }

  // 3. Ghostty 键值对格式（background = #..., foreground = #..., palette = N=#...）
  const kv = new Map<string, string>();
  const pal = new Map<number, string>();
  for (const rawLine of trimmed.split(/\r?\n/)) {
    const line = rawLine.trim();
    if (!line || line.startsWith('#') || line.startsWith('//')) continue;
    const eq = line.indexOf('=');
    if (eq <= 0) continue;
    const k = line.slice(0, eq).trim().toLowerCase();
    const v = line.slice(eq + 1).trim().replace(/^["']|["']$/g, '');
    if (k === 'palette') {
      const peq = v.indexOf('=');
      if (peq > 0) {
        const idx = Number(v.slice(0, peq).trim());
        if (Number.isInteger(idx) && idx >= 0 && idx < 16) pal.set(idx, v.slice(peq + 1).trim());
      }
    } else {
      kv.set(k, v);
    }
  }
  if (!kv.has('background') && !kv.has('foreground') && pal.size === 0) {
    throw Error('无法识别的主题格式（支持 Ghostty、iTerm2 .itermcolors、Nex JSON 与 Windows Terminal JSON）');
  }
  const bg = normHex(kv.get('background'), baseDark.background);
  const dark = isDarkHex(bg);
  const tpl = dark ? baseDark : baseLight;
  const fg = normHex(kv.get('foreground'), tpl.foreground);
  const ansi: `#${string}`[] = [];
  for (let i = 0; i < 16; i++) {
    ansi.push(normHex(pal.get(i), tpl.ansi[i]!));
  }
  const name = kv.get('name') ?? fallbackName;
  return {
    id: slugId(name),
    name,
    dark,
    background: bg,
    foreground: fg,
    cursor: normHex(kv.get('cursor-color'), ansi[4]!),
    selection: normHex(kv.get('selection-background'), shiftLum(bg, dark ? 26 : -24)),
    accent: ansi[4]!,
    surface: shiftLum(bg, dark ? -6 : -10),
    panel: shiftLum(bg, dark ? 8 : 0),
    control: shiftLum(bg, dark ? 18 : -16),
    line: shiftLum(bg, dark ? 30 : -32),
    muted: ansi[8]!,
    ansi,
  };
}
