#!/usr/bin/env node
// 把一个目录里的 kuav 组件（.vue）编成 kuaw 应用能直接引的模块，产物要提交进应用仓库，这样出包时不需要 kuav：
//   node <kuaw>/packages/kuav-target/src/sync.mjs <放 .vue 的目录> <输出目录> [--ui badge,progress] [--check]
// --ui 另外带上 @kuav/ui 里的组件；--check 不写文件，只看产物是不是最新的，不是就退出码 1。
// 编译器在单独的 kuav 仓库，要和 kuaw 并排放、并且先构建过（在 kuav 里跑 pnpm build）；放在别处用 KUAV_ROOT 指过去。
import { existsSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { dirname, join, relative, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createKuawTargetAdapter } from './index.mjs';

const HERE = dirname(fileURLToPath(import.meta.url)), KUAW = resolve(HERE, '../../..');
export const KUAV = resolve(process.env.KUAV_ROOT || join(KUAW, '../kuav'));
export const ready = () => existsSync(join(KUAV, 'packages/ir/dist/index.js'));
const NOTE = '// 由 @kuaw/kuav-target 的 sync.mjs 生成，不要手改：下次生成会盖掉。\n';

/** 返回 文件名 → 内容，不落盘。warn 收到的是“写了但不会生效”的地方 */
export async function build(from, { ui = [], warn = m => console.warn(`提醒：${m}`) } = {}) {
  if (!ready()) throw Error(`找不到构建好的 kuav：${KUAV}。把 kuav 仓库放到 kuaw 旁边并跑一次 pnpm build，或者用 KUAV_ROOT 指到它`);
  const pkg = n => import(pathToFileURL(join(KUAV, 'packages', n, 'dist/index.js')).href);
  const [ir, { extractSetupAstBindings }, { compileVueSfc }] = await Promise.all(['ir', 'style', 'compiler-vue'].map(pkg));
  const compile = (filename, componentName) => {
    const source = readFileSync(filename, 'utf8'), r = compileVueSfc(source, { filename, target: 'kuaw', compatWechatTags: true, ...(componentName && { componentName }) });
    const bad = r.diagnostics.filter(d => d.severity === 'error');
    if (bad.length) throw Error(bad.map(d => ir.formatDiagnostic(d, source)).join('\n'));
    return r.ir;
  };
  const irs = readdirSync(from).filter(f => f.endsWith('.vue')).sort().map(f => compile(resolve(from, f)));
  if (ui.length) {
    const { resolveComponentFile, slugToExportName } = await pkg('ui');
    for (const slug of ui) {
      const hit = resolveComponentFile(join(KUAV, 'packages/ui/components', slug), { target: 'kuaw' });
      if (!hit) throw Error(`@kuav/ui 里没有 ${slug} 这个组件`);
      irs.push(compile(hit.filePath, slugToExportName(slug)));
    }
  }
  const { ensureDeps, modulesDir } = await import('../../cli/src/workspace.ts');
  ensureDeps();
  const esbuild = (await import(pathToFileURL(join(modulesDir(), 'esbuild/lib/main.js')).href)).default;
  const rt = await esbuild.build({ entryPoints: [join(HERE, 'runtime.ts')], absWorkingDir: HERE, bundle: true, format: 'esm', target: 'es2023', charset: 'utf8', legalComments: 'none', write: false, nodePaths: [modulesDir()] });
  const seen = new Set(), onWarn = m => { if (!seen.has(m)) { seen.add(m); warn(m); } };
  const out = ir.buildVirtualProjectWithTarget(createKuawTargetAdapter({ ...ir, extractSetupAstBindings, onWarn }), irs, { runtimeImport: './runtime.mjs' });
  const files = new Map(out.files.map(f => [f.relativePath, f.relativePath.endsWith('.json') ? f.content : NOTE + f.content]));
  files.set('runtime.mjs', NOTE + rt.outputFiles[0].text.replace(/^\/\/ .*[\\/].*\n/gm, '')); // 去掉 esbuild 写的来源路径：每台机器不一样，会让 --check 误报
  files.set('runtime.d.mts', `${NOTE}export interface KuavCell<T = unknown> { value: T }
export interface MountedBlock { readonly rootIds: number[]; dispose(): void }
export function shallowRef<T>(v: T): KuavCell<T>;
export function connectKuawRuntimeBridge(b: unknown): void;
export function retheme(): void;
/** 自己起一套颜色，不跟 kuaw 的主题走 */
export function defineKuavTheme(name: string, vars: Readonly<Record<string, string | number>>): void;
export function setKuavTheme(name: string): void;
`);
  files.set('index.d.mts', `${NOTE}import type { KuavMount } from './vue.ts';\n${out.emittedComponents.map(m => `export declare const ${m.artifact.exportName}: KuavMount;\n`).join('')}`);
  files.set('vue.ts', NOTE + readFileSync(join(HERE, 'vue.ts'), 'utf8'));
  return files;
}
export async function sync(from, to, opts) {
  const files = await build(from, opts);
  mkdirSync(to, { recursive: true });
  for (const [f, s] of files) writeFileSync(join(to, f), s);
  return files;
}
/** 产物里过期、缺少的文件名 */
export async function stale(from, to, opts) {
  const same = (f, s) => existsSync(join(to, f)) && readFileSync(join(to, f), 'utf8') === s;
  return [...await build(from, { warn() {}, ...opts })].filter(([f, s]) => !same(f, s)).map(([f]) => f);
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const args = process.argv.slice(2), at = args.indexOf('--ui'), ui = at < 0 ? [] : args.splice(at, 2)[1].split(','), check = args.includes('--check'), [from, to] = args.filter(a => a !== '--check');
  if (!from || !to) { console.error('用法：node sync.mjs <放 .vue 的目录> <输出目录> [--ui badge,progress] [--check]'); process.exit(1); }
  if (check) {
    const old = await stale(from, to, { ui });
    if (old.length) { console.error(`产物不是最新的，重新生成一次再提交：${old.join('、')}`); process.exit(1); }
  } else console.log(`生成 ${(await sync(from, to, { ui })).size} 个文件 -> ${relative(process.cwd(), resolve(to)) || '.'}`);
}
