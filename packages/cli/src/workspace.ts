// 仓库在哪、产物放哪、第三方包从哪找。所有构建产物和下载都在 BUILD_DIR，仓库里不落东西。
//
// CLI 有两种跑法：在 kuaw 仓库里直接跑 .ts 源码；或者装成 npm 包（@kuaw/cli）跑编译好的 .mjs。
// 后一种不能碰 .ts：Node 24 起不肯给 node_modules 里的文件去类型，会报 ERR_UNSUPPORTED_NODE_MODULES_TYPE_STRIPPING。
import { cpSync, existsSync, mkdirSync, readFileSync, readdirSync, writeFileSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

/** @kuaw/cli 自己的目录：仓库里是 packages/cli，装成 npm 包时是 node_modules/@kuaw/cli */
const CLI_DIR = resolve(dirname(fileURLToPath(import.meta.url)), '..');
export const CLI_VERSION: string = JSON.parse(readFileSync(join(CLI_DIR, 'package.json'), 'utf8')).version;
export const IN_REPO = existsSync(join(CLI_DIR, '../../packages/vue/src/index.ts'));
/** 仓库里是仓库根，装成 npm 包时是 @kuaw/cli 的目录。两种情况下 native/ 都在它下面 */
export const ROOT = IN_REPO ? resolve(CLI_DIR, '../..') : CLI_DIR;
/** 仓库里一个包的目录。@kuaw/ui 是单独的仓库，和 kuaw 并排放；放在别处就用 KUAW_UI_DIR 指过去 */
export const pkgDir = (pkg: string): string => (pkg === 'ui' ? resolve(process.env.KUAW_UI_DIR || join(ROOT, '../kuaw-ui')) : join(ROOT, 'packages', pkg));
export const BUILD_DIR = resolve(process.env.KUAW_BUILD_DIR || (process.platform === 'win32' ? join(tmpdir(), 'kuaw-build') : '/tmp/kuaw-build'));
export const DIST = join(BUILD_DIR, 'dist');

// 第三方包：在仓库里跑过 pnpm install 就用仓库的；没有就在 BUILD_DIR/deps 里装一份（同一个锁文件）
const external = join(BUILD_DIR, 'deps');
export function modulesDir(): string {
  const local = join(ROOT, 'node_modules');
  return existsSync(join(local, '@vue/compiler-sfc')) ? local : join(external, 'node_modules');
}
export function ensureDeps(log: (s: string) => void = console.error): string {
  if (!IN_REPO) return CLI_DIR; // 依赖由 npm / pnpm 装好了
  if (modulesDir().startsWith(ROOT)) return modulesDir();
  const manifests = ['package.json', 'pnpm-workspace.yaml', 'pnpm-lock.yaml', ...['packages', 'examples'].flatMap(d => readdirSync(join(ROOT, d)).map(p => `${d}/${p}/package.json`))].filter(f => existsSync(join(ROOT, f)));
  const key = createHash('sha256').update(manifests.map(f => readFileSync(join(ROOT, f), 'utf8')).join('\0')).digest('hex'), stamp = join(external, '.installed');
  if (existsSync(stamp) && readFileSync(stamp, 'utf8') === key) return modulesDir();
  log(`安装依赖到 ${external}`);
  if (!existsSync(join(pkgDir('ui'), 'package.json'))) throw Error(`找不到 @kuaw/ui：它是单独的仓库，要和 kuaw 并排放在 ${pkgDir('ui')}，或者用环境变量 KUAW_UI_DIR 指到它`);
  for (const f of manifests) { mkdirSync(dirname(join(external, f)), { recursive: true }); cpSync(join(ROOT, f), join(external, f)); }
  mkdirSync(join(external, '../kuaw-ui'), { recursive: true }); cpSync(join(pkgDir('ui'), 'package.json'), join(external, '../kuaw-ui/package.json'));
  const locked = existsSync(join(external, 'pnpm-lock.yaml'));
  const r = spawnSync('pnpm', ['install', locked ? '--frozen-lockfile' : '--no-frozen-lockfile', '--store-dir', join(BUILD_DIR, 'pnpm-store'), '--reporter', 'append-only'], { cwd: external, stdio: ['ignore', 2, 2], shell: process.platform === 'win32', env: { ...process.env, CI: '1' } });
  if (r.status !== 0) throw Error(`依赖安装失败（pnpm 退出码 ${r.status ?? r.error?.message}）`);
  writeFileSync(stamp, key);
  return modulesDir();
}
/** 已安装的包里某个模块的文件路径，如 '@vue/runtime-core/dist/x.js'。仓库里直接拼路径，因为依赖可能装在仓库外面 */
export const depFile = (spec: string): string => (IN_REPO ? join(modulesDir(), spec) : fileURLToPath(import.meta.resolve(spec)));
export async function load<T>(file: string): Promise<T> { return import(pathToFileURL(depFile(file)).href) as Promise<T>; }
