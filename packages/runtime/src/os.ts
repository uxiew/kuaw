// 跨平台系统与环境信息 + 纯 JS 零 Node 依赖路径运算（QuickJS 单文件、kuaw-headless、6 端原生宿主与 kuaw dev 100% 同构）。
import './protocol.ts';

export type OsPlatform = 'macos' | 'windows' | 'linux' | 'ios' | 'android';
export type OsArch = 'arm64' | 'x64';

export interface OsRuntimeInfo {
  readonly platform: OsPlatform;
  readonly arch: OsArch;
  readonly target: string;
  readonly isDesktop: boolean;
  readonly isMobile: boolean;
  readonly sep: '/' | '\\';
  readonly homedir: string;
  readonly tmpdir: string;
  readonly cwd: string;
  readonly locale: string;
  readonly hostname: string;
  readonly pid: number;
}

function parseTarget(): { platform: OsPlatform; arch: OsArch; target: string } {
  const raw = (typeof kuaw !== 'undefined' && kuaw.platformInfo ? kuaw.platformInfo() : 'linux-x64') || 'linux-x64';
  const [p, a] = raw.split('-');
  const platform: OsPlatform =
    p === 'macos' || p === 'windows' || p === 'linux' || p === 'ios' || p === 'android' ? p : 'linux';
  const arch: OsArch = a === 'arm64' ? 'arm64' : 'x64';
  return { platform, arch, target: `${platform}-${arch}` };
}

function readRawOsInfo(): [string, string, string, string, string, number] {
  const raw = typeof kuaw !== 'undefined' && kuaw.osInfo ? kuaw.osInfo() : '.\n/tmp\n.\nen-US\nlocalhost\n0';
  const parts = raw.split('\n');
  return [
    parts[0] || '.',
    parts[1] || '/tmp',
    parts[2] || '.',
    parts[3] || 'en-US',
    parts[4] || 'localhost',
    Number(parts[5]) || 0,
  ];
}

function isWinPath(sep: '/' | '\\', sample?: string): boolean {
  if (sep === '\\') return true;
  return Boolean(sample && (/^[a-zA-Z]:[\\/]/.test(sample) || sample.startsWith('\\\\')));
}

export function normalizePath(input: string, forceSep?: '/' | '\\'): string {
  if (!input) return '.';
  const sep = forceSep ?? (parseTarget().platform === 'windows' || isWinPath('/', input) ? '\\' : '/');
  const unified = input.replace(/[\\/]+/g, '/');
  let prefix = '';
  let rest = unified;
  const drive = /^([a-zA-Z]:)(\/.*)?$/.exec(unified);
  if (drive) {
    prefix = drive[1]!;
    rest = drive[2] ?? '';
  } else if (unified.startsWith('//')) {
    prefix = '//';
    rest = unified.slice(2);
  }
  const absolute = rest.startsWith('/');
  const segs: string[] = [];
  for (const part of rest.split('/')) {
    if (!part || part === '.') continue;
    if (part === '..') {
      if (segs.length > 0 && segs[segs.length - 1] !== '..') segs.pop();
      else if (!absolute) segs.push('..');
    } else {
      segs.push(part);
    }
  }
  const joined = segs.join(sep);
  if (prefix === '//') return `${sep}${sep}${joined}`;
  if (prefix) return `${prefix}${absolute || joined ? sep : ''}${joined}`;
  if (absolute) return `${sep}${joined}`;
  return joined || '.';
}

export function joinPath(...parts: readonly string[]): string {
  const valid = parts.filter(p => typeof p === 'string' && p.length > 0);
  if (!valid.length) return '.';
  const sep: '/' | '\\' = isWinPath(parseTarget().platform === 'windows' ? '\\' : '/', valid[0]) ? '\\' : '/';
  let out = '';
  for (const p of valid) {
    if (!out) out = p;
    else out = `${out.replace(/[\\/]+$/, '')}/${p.replace(/^[\\/]+/, '')}`;
  }
  return normalizePath(out, sep);
}

export function dirname(path: string): string {
  if (!path) return '.';
  const sep: '/' | '\\' = isWinPath('/', path) ? '\\' : '/';
  const trimmed = path.length > 1 ? path.replace(/[\\/]+$/, '') : path;
  if (/^[a-zA-Z]:$/.test(trimmed)) return `${trimmed}${sep}`;
  const idx = Math.max(trimmed.lastIndexOf('/'), trimmed.lastIndexOf('\\'));
  if (idx < 0) return '.';
  if (idx === 0) return sep;
  const head = trimmed.slice(0, idx);
  return /^[a-zA-Z]:$/.test(head) ? `${head}${sep}` : head;
}

export function basename(path: string, suffix?: string): string {
  if (!path) return '';
  const trimmed = path.length > 1 ? path.replace(/[\\/]+$/, '') : path;
  const idx = Math.max(trimmed.lastIndexOf('/'), trimmed.lastIndexOf('\\'));
  const base = idx >= 0 ? trimmed.slice(idx + 1) : trimmed;
  return suffix && base.endsWith(suffix) ? base.slice(0, base.length - suffix.length) : base;
}

export function extname(path: string): string {
  const base = basename(path);
  const dot = base.lastIndexOf('.');
  return dot > 0 ? base.slice(dot) : '';
}

export const os = {
  platform: (): OsPlatform => parseTarget().platform,
  arch: (): OsArch => parseTarget().arch,
  target: (): string => parseTarget().target,
  isDesktop(): boolean {
    const p = parseTarget().platform;
    return p === 'macos' || p === 'windows' || p === 'linux';
  },
  isMobile(): boolean {
    const p = parseTarget().platform;
    return p === 'ios' || p === 'android';
  },
  sep: (): '/' | '\\' => (parseTarget().platform === 'windows' ? '\\' : '/'),
  homedir: (): string => readRawOsInfo()[0],
  tmpdir: (): string => readRawOsInfo()[1],
  cwd: (): string => readRawOsInfo()[2],
  locale: (): string => readRawOsInfo()[3],
  hostname: (): string => readRawOsInfo()[4],
  pid: (): number => readRawOsInfo()[5],
  info(): OsRuntimeInfo {
    const { platform, arch, target } = parseTarget();
    const [homedir, tmpdir, cwd, locale, hostname, pid] = readRawOsInfo();
    const isMobile = platform === 'ios' || platform === 'android';
    return {
      platform,
      arch,
      target,
      isDesktop: !isMobile,
      isMobile,
      sep: platform === 'windows' ? '\\' : '/',
      homedir,
      tmpdir,
      cwd,
      locale,
      hostname,
      pid,
    };
  },
  env(key: string): string | null {
    if (!key || typeof kuaw === 'undefined' || !kuaw.getEnv) return null;
    return kuaw.getEnv(key);
  },
  normalizePath,
  joinPath,
  dirname,
  basename,
  extname,
} as const;
