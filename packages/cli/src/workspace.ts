// 仓库在哪、产物放哪、第三方包从哪找。所有构建产物和下载都在 BUILD_DIR，仓库里不落东西。
import { cpSync, existsSync, mkdirSync, readFileSync, readdirSync, writeFileSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

export const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '../../..');
export const BUILD_DIR = resolve(process.env.KUAW_BUILD_DIR || (process.platform === 'win32' ? join(tmpdir(), 'kuaw-build') : '/tmp/kuaw-build'));
export const DIST = join(BUILD_DIR, 'dist');

// 第三方包：在仓库里跑过 pnpm install 就用仓库的；没有就在 BUILD_DIR/deps 里装一份（同一个锁文件）
const external = join(BUILD_DIR, 'deps');
export function modulesDir(): string {
  const local = join(ROOT, 'node_modules');
  return existsSync(join(local, '@vue/compiler-sfc')) ? local : join(external, 'node_modules');
}
export function ensureDeps(log: (s: string) => void = console.error): string {
  if (modulesDir().startsWith(ROOT)) return modulesDir();
  const manifests = ['package.json', 'pnpm-workspace.yaml', 'pnpm-lock.yaml', ...['packages', 'examples'].flatMap(d => readdirSync(join(ROOT, d)).map(p => `${d}/${p}/package.json`))].filter(f => existsSync(join(ROOT, f)));
  const key = createHash('sha256').update(manifests.map(f => readFileSync(join(ROOT, f), 'utf8')).join('\0')).digest('hex'), stamp = join(external, '.installed');
  if (existsSync(stamp) && readFileSync(stamp, 'utf8') === key) return modulesDir();
  log(`安装依赖到 ${external}`);
  for (const f of manifests) { mkdirSync(dirname(join(external, f)), { recursive: true }); cpSync(join(ROOT, f), join(external, f)); }
  const locked = existsSync(join(external, 'pnpm-lock.yaml'));
  const r = spawnSync('pnpm', ['install', locked ? '--frozen-lockfile' : '--no-frozen-lockfile', '--store-dir', join(BUILD_DIR, 'pnpm-store'), '--reporter', 'append-only'], { cwd: external, stdio: ['ignore', 2, 2], shell: process.platform === 'win32', env: { ...process.env, CI: '1' } });
  if (r.status !== 0) throw Error(`依赖安装失败（pnpm 退出码 ${r.status ?? r.error?.message}）`);
  writeFileSync(stamp, key);
  return modulesDir();
}
// 用绝对路径 import 第三方包，因为它们可能不在仓库的 node_modules 里
export async function load<T>(file: string): Promise<T> { return import(pathToFileURL(join(modulesDir(), file)).href) as Promise<T>; }
