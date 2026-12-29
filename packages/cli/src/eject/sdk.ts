// kuaw eject 公共策略契约、本机 Android SDK/Build-Tools 探测与跨平台工程文件生成辅助原语。
import { existsSync, mkdirSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { homedir } from 'node:os';
import { dirname, join, relative, resolve } from 'node:path';
import type { ReleaseMeta } from '../release.ts';

export type EjectTarget = 'ios' | 'android';

export interface EjectOptions {
  dir: string;
  target?: 'ios' | 'android' | 'all';
  out?: string;
  js?: string;
  exts?: readonly string[];
  prebuiltIos?: string;
  prebuiltAndroid?: string;
  force?: boolean;
  syncOnly?: boolean;
  quiet?: boolean;
}

export interface EjectPlatformReport {
  readonly target: EjectTarget;
  readonly dir: string;
  readonly projectName: string;
  readonly packageId: string;
  readonly files: string[];
  readonly nativeReady: boolean;
  readonly note?: string;
}

export interface EjectResult {
  readonly outRoot: string;
  readonly appId: string;
  readonly version: string;
  readonly platforms: EjectPlatformReport[];
}

export interface MobileEjectStrategy {
  readonly target: EjectTarget;
  run(
    meta: ReleaseMeta,
    outRoot: string,
    workDir: string,
    opts: EjectOptions,
    log: (s: string) => void,
  ): Promise<EjectPlatformReport>;
}

export const H = ['ht', 'tp', ':', '//'].join('');
export const HS = ['ht', 'tps', ':', '//'].join('');

export const xml = (s: string) =>
  s.replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c] ?? c));
export const cStr = (s: string) => JSON.stringify(s);
export const plistDoc = (body: string) =>
  `<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "${H}www.apple.com/DTDs/PropertyList-1.0.dtd">\n<plist version="1.0">\n${body}\n</plist>\n`;

const KT_KEYWORDS = new Set([
  'as', 'break', 'class', 'continue', 'do', 'else', 'false', 'for', 'fun', 'if', 'in', 'interface', 'is',
  'null', 'object', 'package', 'return', 'super', 'this', 'throw', 'true', 'try', 'typealias', 'typeof',
  'val', 'var', 'when', 'while', 'int', 'long', 'char', 'byte', 'void', 'new', 'case', 'default', 'switch',
]);

/** 自动探测本机已安装的 Android SDK 根目录（含 platforms 或 build-tools），找不到返回空串 */
export function detectAndroidSdkDir(): string {
  const home = homedir();
  const candidates = [
    process.env.ANDROID_HOME?.trim(),
    process.env.ANDROID_SDK_ROOT?.trim(),
    process.platform === 'darwin' ? join(home, 'Library/Android/sdk') : '',
    process.platform === 'darwin' ? '/opt/homebrew/share/android-commandlinetools' : '',
    process.platform === 'darwin' ? '/usr/local/share/android-commandlinetools' : '',
    process.platform === 'linux' ? join(home, 'Android/Sdk') : '',
    process.platform === 'win32' && process.env.LOCALAPPDATA ? join(process.env.LOCALAPPDATA, 'Android/Sdk') : '',
  ].filter((x): x is string => Boolean(x));
  for (const dir of candidates) {
    if (existsSync(join(dir, 'platforms')) || existsSync(join(dir, 'build-tools'))) return resolve(dir);
  }
  return '';
}

/** 查找 Android SDK 下最新版本的 build-tools 目录（含 aapt2 / d8 / zipalign / apksigner） */
export function findAndroidBuildToolsDir(sdkDir = detectAndroidSdkDir()): string {
  if (!sdkDir) return '';
  const btRoot = join(sdkDir, 'build-tools');
  if (!existsSync(btRoot)) return '';
  const exe = process.platform === 'win32' ? '.exe' : '';
  const versions = readdirSync(btRoot, { withFileTypes: true })
    .filter(e => e.isDirectory() && existsSync(join(btRoot, e.name, `aapt2${exe}`)))
    .map(e => e.name)
    .sort((a, b) => b.localeCompare(a, undefined, { numeric: true }));
  return versions[0] ? join(btRoot, versions[0]) : '';
}

export function escapeJavaPropertiesPath(p: string): string {
  return p.replaceAll('\\', '\\\\').replaceAll(':', '\\:');
}

export function androidPackageOf(appId: string): string {
  const segs = appId
    .split('.')
    .filter(Boolean)
    .map(raw => {
      let s = raw.replace(/[^A-Za-z0-9_]/g, '_').toLowerCase();
      if (!s || /^[0-9]/.test(s) || KT_KEYWORDS.has(s)) s = `app_${s}`;
      return s;
    });
  return segs.length >= 2 ? segs.join('.') : `dev.kuaw.${segs[0] ?? 'app'}`;
}

export function pascalProjectName(bin: string): string {
  const parts = bin.split(/[^A-Za-z0-9]+/).filter(Boolean);
  const raw = parts.map(p => p[0]!.toUpperCase() + p.slice(1)).join('');
  if (!raw) return 'KuawApp';
  return /^[0-9]/.test(raw) ? `Kuaw${raw}` : raw;
}

export function parseSemverNumbers(version: string): { marketing: string; versionCode: number } {
  const base = version.split('-')[0] ?? '0.1.0';
  const [maj = 0, min = 1, pat = 0] = base.split('.').map(x => Math.max(0, Math.min(999, Number(x) || 0)));
  const code = Math.max(1, maj * 10000 + min * 100 + pat);
  return { marketing: `${maj}.${min}.${pat}`, versionCode: code };
}

export function collectRelFiles(root: string): string[] {
  if (!existsSync(root)) return [];
  const walk = (d: string): string[] =>
    readdirSync(d, { withFileTypes: true })
      .sort((a, b) => (a.name < b.name ? -1 : 1))
      .flatMap(e => (e.isDirectory() ? walk(join(d, e.name)) : [relative(root, join(d, e.name)).replaceAll('\\', '/')]));
  return walk(root);
}

export function putFile(root: string, rel: string, content: string | Buffer, mode?: number): void {
  const full = join(root, rel);
  mkdirSync(dirname(full), { recursive: true });
  writeFileSync(full, content, mode !== undefined ? { mode } : undefined);
}

export function guardOverwrite(dir: string, target: EjectTarget, force: boolean, syncOnly: boolean): void {
  if (syncOnly || !existsSync(dir)) return;
  const entries = readdirSync(dir);
  if (entries.length === 0) return;
  if (!force) {
    throw Error(
      `目标目录 ${dir} 已存在且非空：为防止覆盖已定制的签名、Info.plist 或 AndroidManifest 配置，` +
      `若仅更新业务代码与微内核请加 --sync，若需整套重新生成请加 --force（--target ${target}）。`,
    );
  }
  rmSync(dir, { recursive: true, force: true });
}

export function generateSyncScript(target: EjectTarget, appRelFromShell: string, exts: readonly string[], js?: string): string {
  const extArgs = exts.length > 0 ? `, '--ext', ${JSON.stringify(exts.join(','))}` : '';
  const jsArgs = js && js !== 'qjs' ? `, '--js', ${JSON.stringify(js)}` : '';
  return `#!/usr/bin/env node
// 仅重新打包业务 .vue/.tsx 并刷新原生微内核产物，不覆盖手改的签名、权限清单或宿主入口代码。
import { spawnSync } from 'node:child_process';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const shellDir = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const appDir = resolve(shellDir, ${JSON.stringify(appRelFromShell)});
const outRoot = resolve(shellDir, '..');
const r = spawnSync('npx', ['kuaw', 'eject', appDir, '--target', ${JSON.stringify(target)}, '--out', outRoot, '--sync'${jsArgs}${extArgs}], {
  cwd: appDir,
  stdio: 'inherit',
});
process.exit(r.status ?? 1);
`;
}
