// kuaw npm-pack：把 packages/* 变成可发布的 npm 包。仓库里仍然直接跑 .ts 源码，编译产物只落在 BUILD_DIR/npm。
// 每个 src/x.ts → dist/x.mjs + dist/x.d.ts，一一对应不合并：@kuaw/runtime 有几个入口共用同一份状态，各打一包会变成好几份。
import { mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, extname, join, relative, resolve } from 'node:path';
import type * as Ts from 'typescript';
import { tgz, type Entry } from './archive.ts';
import { esbuild } from './compiler.ts';
import { BUILD_DIR, CLI_VERSION, load, modulesDir, ROOT } from './workspace.ts';

/** 发布顺序：被依赖的在前 */
const PACKAGES = ['runtime', 'vue', 'ui', 'charts', 'updater', 'cli', 'create-kuaw'];
const P = join(ROOT, 'packages'), NATIVE = join(ROOT, 'native');
const posix = (p: string) => p.replaceAll('\\', '/');
/** 只在仓库里用的模块，不发布 */
const REPO_ONLY = /\/cli\/src\/npm-pack\.ts$/;
const walk = (d: string): string[] => readdirSync(d, { withFileTypes: true }).filter(e => !e.name.startsWith('.')).flatMap(e => (e.isDirectory() ? walk(join(d, e.name)) : [join(d, e.name)])).sort();

/** 仓库里的文件 → 它在自己那个包里的位置。native/ 归 @kuaw/cli */
function staged(file: string, ext: string): string {
  const n = posix(relative(NATIVE, file));
  if (!n.startsWith('..')) return `native/${n}`;
  const [, pkg, rest] = /^([^/]+)\/(.+)$/.exec(posix(relative(P, file)))!;
  const s = /^src\/(.+?)(?:\.d)?\.ts$/.exec(rest!);
  return s ? `dist/${s[1]}${ext}` : pkg! && rest!;
}
/** 相对引用改写成发布后的位置，比如 '../../../native/x.mjs' → '../native/x.mjs' */
function respell(spec: string, from: string, ext: string): string {
  const r = posix(relative(dirname(staged(from, ext)), staged(resolve(dirname(from), spec), ext)));
  return r.startsWith('.') ? r : `./${r}`;
}
const rewrite = (code: string, from: string, ext: string) => code.replace(/(\bfrom\s*|\bimport\s*\(\s*|\bimport\s+)(['"])(\.\.?\/[^'"]+)\2/g, (_, head, q, spec) => `${head}${q}${respell(spec, from, ext)}${q}`);

async function transpile(pkg: string): Promise<Entry[]> {
  const src = join(P, pkg, 'src'), files = walk(src).filter(f => f.endsWith('.ts') && !f.endsWith('.d.ts') && !REPO_ONLY.test(posix(f)));
  const r = await (await esbuild()).build({
    entryPoints: files, outbase: src, outdir: 'dist', outExtension: { '.js': '.mjs' }, write: false, bundle: true, format: 'esm', platform: 'neutral', target: 'es2023', charset: 'utf8', logLevel: 'silent',
    plugins: [{ name: 'one-to-one', setup(b) {
      b.onResolve({ filter: /./ }, a => {
        if (a.kind === 'entry-point') return;
        if (pkg === 'create-kuaw') return a.path.startsWith('node:') ? { path: a.path, external: true } : undefined; // 它不许有依赖，引用的模板直接打进来
        return { path: a.path.startsWith('.') ? respell(a.path, a.importer, '.mjs') : a.path, external: true };
      });
    } }],
  });
  return r.outputFiles!.map(f => ({ name: posix(relative(resolve('.'), f.path)), data: Buffer.from(f.contents) }));
}

/** 全仓一次生成类型声明。返回 源文件 → .d.ts 内容 */
async function declarations(): Promise<Map<string, string>> {
  const m = await load<any>('typescript/lib/typescript.js'), ts = (m.default ?? m) as typeof Ts, N = modulesDir();
  const base = JSON.parse(readFileSync(join(ROOT, 'tsconfig.json'), 'utf8')).compilerOptions;
  const { options, errors } = ts.convertCompilerOptionsFromJson({
    ...base, noEmit: false, declaration: true, emitDeclarationOnly: true, rootDir: ROOT, outDir: join(ROOT, '__virtual__'), typeRoots: [join(N, '@types')], // outDir 只是个名字，文件全被下面接走，不落盘
    paths: { ...Object.fromEntries(Object.entries<string[]>(base.paths).map(([k, v]) => [k, v.map(x => join(ROOT, x))])), '*': [join(N, '*'), join(N, '@types/*')] },
  }, ROOT);
  const program = ts.createProgram(PACKAGES.flatMap(p => walk(join(P, p, 'src')).filter(f => f.endsWith('.ts'))), options), out = new Map<string, string>();
  const emit = program.emit(undefined, (_, text, __, ___, sources) => { if (sources?.length) out.set(resolve(sources[0]!.fileName), text); });
  const bad = [...errors, ...ts.getPreEmitDiagnostics(program), ...emit.diagnostics];
  if (bad.length) throw Error(`生成类型声明失败：\n${ts.formatDiagnostics(bad.slice(0, 20), { getCanonicalFileName: f => f, getCurrentDirectory: () => ROOT, getNewLine: () => '\n' })}`);
  return out;
}

function manifest(pkg: string): Buffer {
  const { private: _, ...m } = JSON.parse(readFileSync(join(P, pkg, 'package.json'), 'utf8'));
  if (m.version !== CLI_VERSION) throw Error(`${m.name} 的版本是 ${m.version}，和 @kuaw/cli 的 ${CLI_VERSION} 不一致：几个包必须同版本发布`);
  const path = (v: string, ext: string) => v.replace(/^\.\/src\/(.+?)(?:\.d)?\.ts$/, `./dist/$1${ext}`);
  if (m.exports) m.exports = Object.fromEntries(Object.entries<string>(m.exports).map(([k, v]) => [k, { types: path(v, '.d.ts'), ...(!v.endsWith('.d.ts') && { default: path(v, '.mjs') }) }]));
  for (const k in m.dependencies) if (m.dependencies[k] === 'workspace:*') m.dependencies[k] = CLI_VERSION;
  return Buffer.from(`${JSON.stringify({ ...m, license: 'MIT', engines: { node: '>=24' }, repository: { type: 'git', url: 'git+https://github.com/uxiew/kuaw.git', directory: `packages/${pkg}` }, publishConfig: { access: 'public' } }, null, 2)}\n`);
}

export async function npmPack(outDir?: string): Promise<{ name: string; file: string; bytes: number; files: number }[]> {
  const stage = join(BUILD_DIR, 'npm'), out = resolve(outDir ?? stage), dts = await declarations();
  mkdirSync(out, { recursive: true });
  return Promise.all(PACKAGES.map(async pkg => {
    const dir = join(P, pkg), files = await transpile(pkg);
    const own = (f: string) => (f.startsWith(dir + '/') && !REPO_ONLY.test(posix(f))) || (pkg === 'cli' && f.startsWith(NATIVE + '/'));
    for (const [src, text] of dts) if (own(src)) files.push({ name: staged(src, '.d.ts').replace(/\.mjs$/, '.d.mts'), data: Buffer.from(rewrite(text, src, '.js')) });
    for (const f of walk(join(dir, 'src'))) if (f.endsWith('.d.ts')) files.push({ name: staged(f, '.d.ts'), data: Buffer.from(rewrite(readFileSync(f, 'utf8'), f, '.js')) }); // 手写的声明 tsc 不会输出
    const sources = [join(dir, 'bin'), ...(pkg === 'cli' ? [NATIVE] : [])].filter(d => readdirSync(dirname(d)).includes(d.split(/[\\/]/).at(-1)!)).flatMap(walk);
    for (const f of sources) files.push({ name: staged(f, ''), data: /\.mjs$/.test(f) ? Buffer.from(rewrite(readFileSync(f, 'utf8'), f, '.mjs')) : readFileSync(f), mode: f.startsWith(join(dir, 'bin')) ? 0o755 : 0o644 });
    if (pkg === 'cli') for (const name of ['README.md', 'NOTICE']) files.push({ name, data: readFileSync(join(ROOT, name)) });
    files.push({ name: 'LICENSE', data: readFileSync(join(ROOT, 'LICENSE')) });
    files.push({ name: 'package.json', data: manifest(pkg) });
    files.sort((a, b) => (a.name < b.name ? -1 : 1));

    const at = join(stage, pkg); // 展开的目录也留一份，方便直接看里面有什么
    rmSync(at, { recursive: true, force: true });
    for (const f of files) { mkdirSync(dirname(join(at, f.name)), { recursive: true }); writeFileSync(join(at, f.name), f.data, { mode: f.mode }); }
    const { name } = JSON.parse(readFileSync(join(dir, 'package.json'), 'utf8')), file = join(out, `${name.replace('@', '').replace('/', '-')}-${CLI_VERSION}.tgz`), data = tgz(files.map(f => ({ ...f, name: `package/${f.name}` })));
    writeFileSync(file, data);
    return { name, file, bytes: data.length, files: files.length };
  }));
}
