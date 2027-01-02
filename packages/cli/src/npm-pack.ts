// kuaw npm-pack：把 packages/* 变成可发布的 npm 包。仓库里仍然直接跑 .ts 源码，编译产物只落在 BUILD_DIR/npm。
// 每个 src/x.ts → dist/x.mjs + dist/x.d.ts，一一对应不合并：@kuaw/runtime 有几个入口共用同一份状态，各打一包会变成好几份。
// 加 --exts 时打 9 个官方 @kuaw-ext/* 主包（纯 ESM .mjs + .d.ts）与五平台预编译动态库子包（含二进制依赖与路径泄漏审计）。
import { existsSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { basename, dirname, join, relative, resolve } from 'node:path';
import type * as Ts from 'typescript';
import { buildPhase4Plugin, PHASE4_PLUGINS } from '../../../native/scripts/phase4-exts.mjs';
import { buildPhase5Plugin, PHASE5_PLUGINS } from '../../../native/scripts/phase5-exts.mjs';
import { tgz, type Entry } from './archive.ts';
import { audit } from './binary-audit.ts';
import { esbuild } from './compiler.ts';
import type { PackTarget, TargetArch } from './packer.ts';
import { validatePluginBinary, type KuawPluginManifest, type PluginPlatformKey } from './plugins.ts';
import { BUILD_DIR, CLI_VERSION, load, modulesDir, pkgDir, ROOT } from './workspace.ts';

/** 发布顺序：被依赖的在前 */
const PACKAGES = ['runtime', 'native', 'vue', 'ui', 'charts', 'updater', 'cli', 'create-kuaw'];
/** 9 个官方按需动态插件包（阶段 4 重渲染/编辑器/富文档 + 阶段 5 外挂浏览器内核） */
export const EXT_PACKAGES = [
  'ext-canvas',
  'ext-markdown',
  'ext-htmlview',
  'ext-editor',
  'ext-lang-ts',
  'ext-gpu',
  'ext-webgpu',
  'ext-webview-cef',
  'ext-webview-servo',
] as const;

const EXT_PLATFORMS: readonly {
  key: PluginPlatformKey;
  target: PackTarget;
  arch: TargetArch;
  os: string;
  cpu: string;
}[] = [
  { key: 'darwin-arm64', target: 'macos', arch: 'arm64', os: 'darwin', cpu: 'arm64' },
  { key: 'darwin-x64', target: 'macos', arch: 'x64', os: 'darwin', cpu: 'x64' },
  { key: 'win32-x64', target: 'windows', arch: 'x64', os: 'win32', cpu: 'x64' },
  { key: 'linux-x64', target: 'linux', arch: 'x64', os: 'linux', cpu: 'x64' },
  { key: 'linux-arm64', target: 'linux', arch: 'arm64', os: 'linux', cpu: 'arm64' },
];

export interface NpmPackItem {
  name: string;
  file: string;
  bytes: number;
  files: number;
}

export interface NpmPackOptions {
  /** 为 true 时打包 9 个 @kuaw-ext/* 主包及对应五平台原生动态库子包 */
  exts?: boolean;
  /** 仅打包指定的扩展名（如 ['canvas', 'webview-cef']），默认全部 9 个 */
  plugins?: readonly string[];
  /** 逗号分隔的目标平台键（如 'darwin-arm64,win32-x64'，传 'none' 仅打纯 JS 主包，默认 'all' 五平台） */
  platforms?: string;
}

const P = join(ROOT, 'packages'), UI = pkgDir('ui'), NATIVE = join(ROOT, 'native');
const posix = (p: string) => p.replaceAll('\\', '/');
/** 只在仓库里用的模块，不发布 */
const REPO_ONLY = /\/cli\/src\/npm-pack\.ts$/;
const walk = (d: string): string[] => readdirSync(d, { withFileTypes: true }).filter(e => !e.name.startsWith('.')).flatMap(e => (e.isDirectory() ? walk(join(d, e.name)) : [join(d, e.name)])).sort();

/** 仓库里的文件 → 它在自己那个包里的位置。native/ 归 @kuaw/cli */
function staged(file: string, ext: string): string {
  const n = posix(relative(NATIVE, file));
  if (!n.startsWith('..')) return `native/${n}`;
  const ui = posix(relative(UI, file)), [, pkg, rest] = /^([^/]+)\/(.+)$/.exec(ui.startsWith('..') ? posix(relative(P, file)) : `ui/${ui}`)!;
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
  const src = join(pkgDir(pkg), 'src'), files = walk(src).filter(f => f.endsWith('.ts') && !f.endsWith('.d.ts') && !REPO_ONLY.test(posix(f)));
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

/** 两个目录共同的上级。tsc 要求所有源文件都在 rootDir 下面，而 @kuaw/ui 在仓库外面 */
const common = (a: string, b: string): string => (posix(relative(a, b)).startsWith('..') ? common(dirname(a), b) : a);
/** 全仓一次生成类型声明。返回 源文件 → .d.ts 内容 */
async function declarations(pkgs: readonly string[]): Promise<Map<string, string>> {
  const m = await load<any>('typescript/lib/typescript.js'), ts = (m.default ?? m) as typeof Ts, N = modulesDir();
  const base = JSON.parse(readFileSync(join(ROOT, 'tsconfig.json'), 'utf8')).compilerOptions;
  const { options, errors } = ts.convertCompilerOptionsFromJson({
    ...base, noEmit: false, declaration: true, emitDeclarationOnly: true, rootDir: common(ROOT, UI), outDir: join(ROOT, '__virtual__'), typeRoots: [join(N, '@types')], // outDir 只是个名字，文件全被下面接走，不落盘
    paths: { ...Object.fromEntries(Object.entries<string[]>(base.paths).map(([k, v]) => [k, v.map(x => join(ROOT, x))])), '*': [join(N, '*'), join(N, '@types/*')] },
  }, ROOT);
  const roots = [...new Set([...PACKAGES, ...pkgs])];
  const program = ts.createProgram(roots.flatMap(p => walk(join(pkgDir(p), 'src')).filter(f => f.endsWith('.ts') && !REPO_ONLY.test(posix(f)))), options), out = new Map<string, string>();
  const emit = program.emit(undefined, (_, text, __, ___, sources) => { if (sources?.length) out.set(resolve(sources[0]!.fileName), text); });
  const bad = [...errors, ...ts.getPreEmitDiagnostics(program), ...emit.diagnostics];
  if (bad.length) throw Error(`生成类型声明失败：\n${ts.formatDiagnostics(bad.slice(0, 20), { getCanonicalFileName: f => f, getCurrentDirectory: () => ROOT, getNewLine: () => '\n' })}`);
  return out;
}

function manifest(pkg: string): Buffer {
  const { private: _, ...m } = JSON.parse(readFileSync(join(pkgDir(pkg), 'package.json'), 'utf8'));
  if (pkg === 'ui') delete m.scripts; // 它的脚本要靠旁边的 kuaw 仓库，装成 npm 包用不了
  if (m.version !== CLI_VERSION) throw Error(`${m.name} 的版本是 ${m.version}，和 @kuaw/cli 的 ${CLI_VERSION} 不一致：几个包必须同版本发布`);
  const path = (v: string, ext: string) => v.replace(/^\.\/src\/(.+?)(?:\.d)?\.ts$/, `./dist/$1${ext}`);
  if (m.exports) m.exports = Object.fromEntries(Object.entries<string>(m.exports).map(([k, v]) => [k, { types: path(v, '.d.ts'), ...(!v.endsWith('.d.ts') && { default: path(v, '.mjs') }) }]));
  for (const k in m.dependencies) if (/^(workspace|link):/.test(m.dependencies[k])) m.dependencies[k] = CLI_VERSION; // kuaw-ui 在工作区外面也要能单独装，用的是 link:
  const kp = m.kuawPlugin as KuawPluginManifest | undefined;
  if (kp?.platforms && typeof kp.platforms === 'object') {
    const platDeps = Object.fromEntries(
      Object.values(kp.platforms)
        .filter((v): v is string => typeof v === 'string' && !v.startsWith('.') && !v.startsWith('/'))
        .map(v => [v, CLI_VERSION]),
    );
    if (Object.keys(platDeps).length) {
      m.optionalDependencies = { ...(m.optionalDependencies ?? {}), ...platDeps };
    }
  }
  return Buffer.from(`${JSON.stringify({ ...m, license: 'MIT', engines: { node: '>=24' }, repository: pkg === 'ui' ? { type: 'git', url: 'git+https://github.com/uxiew/kuaw-ui.git' } : { type: 'git', url: 'git+https://github.com/uxiew/kuaw.git', directory: `packages/${pkg}` }, publishConfig: { access: 'public' } }, null, 2)}\n`);
}

function writeTarball(stageDir: string, outDir: string, stageKey: string, pkgName: string, files: Entry[]): NpmPackItem {
  files.sort((a, b) => (a.name < b.name ? -1 : 1));
  const at = join(stageDir, stageKey); // 展开的目录也留一份，方便直接看里面有什么
  rmSync(at, { recursive: true, force: true });
  for (const f of files) {
    mkdirSync(dirname(join(at, f.name)), { recursive: true });
    writeFileSync(join(at, f.name), f.data, { mode: f.mode });
  }
  const file = join(outDir, `${pkgName.replace('@', '').replace('/', '-')}-${CLI_VERSION}.tgz`);
  const data = tgz(files.map(f => ({ ...f, name: `package/${f.name}` })));
  writeFileSync(file, data);
  return { name: pkgName, file, bytes: data.length, files: files.length };
}

async function packJsPackage(pkg: string, dts: Map<string, string>, stage: string, out: string): Promise<NpmPackItem> {
  const dir = pkgDir(pkg), files = await transpile(pkg), isExt = pkg.startsWith('ext-');
  const own = (f: string) => (f.startsWith(dir + '/') && !REPO_ONLY.test(posix(f))) || (pkg === 'cli' && f.startsWith(NATIVE + '/'));
  for (const [src, text] of dts) if (own(src)) files.push({ name: staged(src, '.d.ts').replace(/\.mjs$/, '.d.mts'), data: Buffer.from(rewrite(text, src, '.js')) });
  for (const f of walk(join(dir, 'src'))) if (f.endsWith('.d.ts')) files.push({ name: staged(f, '.d.ts'), data: Buffer.from(rewrite(readFileSync(f, 'utf8'), f, '.js')) }); // 手写的声明 tsc 不会输出
  const extraDirs = [join(dir, 'bin'), ...(isExt ? [join(dir, 'scripts')] : []), ...(pkg === 'cli' ? [NATIVE] : [])].filter(d => existsSync(d));
  for (const f of extraDirs.flatMap(walk)) {
    const execMode = f.startsWith(join(dir, 'bin')) || (f.startsWith(join(dir, 'scripts')) && /\.(mjs|sh)$/.test(f));
    files.push({
      name: staged(f, ''),
      data: /\.mjs$/.test(f) ? Buffer.from(rewrite(readFileSync(f, 'utf8'), f, '.mjs')) : readFileSync(f),
      mode: execMode ? 0o755 : 0o644,
    });
  }
  if (pkg === 'cli') {
    for (const name of ['README.md', 'NOTICE']) files.push({ name, data: readFileSync(join(ROOT, name)) });
  } else {
    if (existsSync(join(dir, 'README.md'))) files.push({ name: 'README.md', data: readFileSync(join(dir, 'README.md')) });
    if (isExt) files.push({ name: 'NOTICE', data: readFileSync(join(ROOT, 'NOTICE')) });
  }
  files.push({ name: 'LICENSE', data: readFileSync(join(ROOT, 'LICENSE')) });
  files.push({ name: 'package.json', data: manifest(pkg) });
  const { name } = JSON.parse(readFileSync(join(dir, 'package.json'), 'utf8')) as { name: string };
  return writeTarball(stage, out, pkg, name, files);
}

function resolveExtSelection(raw?: readonly string[]): string[] {
  const items = (raw ?? []).flatMap(s => s.split(',')).map(s => s.trim()).filter(Boolean);
  if (!items.length) return [...EXT_PACKAGES];
  return items.map(item => {
    const norm = item.replace(/^@kuaw-ext\//, '').replace(/^ext-/, '').replaceAll('_', '-');
    const dirName = `ext-${norm}`;
    if (!(EXT_PACKAGES as readonly string[]).includes(dirName)) {
      throw Error(`未知的官方扩展包 "${item}"，可选：${EXT_PACKAGES.map(x => `@kuaw-ext/${x.slice(4)}`).join('、')}`);
    }
    return dirName;
  });
}

function resolvePlatformSelection(raw?: string) {
  const spec = raw?.trim() || 'all';
  if (spec === 'none') return [];
  if (spec === 'all') return [...EXT_PLATFORMS];
  const keys = spec.split(',').map(s => s.trim()).filter(Boolean);
  return keys.map(k => {
    const hit = EXT_PLATFORMS.find(p => p.key === k);
    if (!hit) throw Error(`未知的扩展平台 "${k}"，可选：${EXT_PLATFORMS.map(p => p.key).join('、')}、all、none`);
    return hit;
  });
}

function auditBinaryOrThrow(filePath: string, label: string): void {
  const a = audit(filePath);
  const bad = [
    a.bad.length && `依赖了非系统库 ${a.bad.join('、')}`,
    a.leak && '混进了本机家目录路径',
  ].filter(Boolean);
  if (bad.length) throw Error(`${label} 二进制审计未通过（${filePath}）：${bad.join('；')}`);
}

interface BuiltExtArtifact {
  out: string;
  fileName: string;
  helper?: string;
}

async function packExtPlatformPackage(
  pkgDirName: string,
  plat: (typeof EXT_PLATFORMS)[number],
  stage: string,
  out: string,
): Promise<NpmPackItem> {
  const pkgJson = JSON.parse(readFileSync(join(P, pkgDirName, 'package.json'), 'utf8')) as {
    name: string;
    kuawPlugin?: KuawPluginManifest;
  };
  const pluginId = pkgJson.kuawPlugin?.name;
  const platPkgName = pkgJson.kuawPlugin?.platforms?.[plat.key];
  if (!pluginId || !platPkgName) {
    throw Error(`${pkgJson.name} 缺少 kuawPlugin.name 或 kuawPlugin.platforms["${plat.key}"] 声明`);
  }
  const built: BuiltExtArtifact = (PHASE4_PLUGINS as readonly string[]).includes(pluginId)
    ? await buildPhase4Plugin({ plugin: pluginId, target: plat.target, arch: plat.arch })
    : (PHASE5_PLUGINS as readonly string[]).includes(pluginId)
      ? await buildPhase5Plugin({ plugin: pluginId, target: plat.target, arch: plat.arch })
      : (() => { throw Error(`未注册构建器的官方动态插件 "${pluginId}"`); })();

  auditBinaryOrThrow(built.out, `${platPkgName} (${built.fileName})`);
  const libBytes = readFileSync(built.out);
  validatePluginBinary(libBytes, `${platPkgName}/${built.fileName}`, plat.target, plat.arch);

  const files: Entry[] = [
    { name: built.fileName, data: libBytes, mode: 0o755 },
    { name: 'LICENSE', data: readFileSync(join(ROOT, 'LICENSE')) },
    { name: 'NOTICE', data: readFileSync(join(ROOT, 'NOTICE')) },
  ];
  if (built.helper) {
    const helperName = basename(built.helper);
    auditBinaryOrThrow(built.helper, `${platPkgName} (${helperName})`);
    files.push({ name: helperName, data: readFileSync(built.helper), mode: 0o755 });
  }
  const platManifest = {
    name: platPkgName,
    version: CLI_VERSION,
    type: 'module',
    main: `./${built.fileName}`,
    os: [plat.os],
    cpu: [plat.cpu],
    license: 'MIT',
    engines: { node: '>=24' },
    repository: {
      type: 'git',
      url: 'git+https://github.com/uxiew/kuaw.git',
      directory: `packages/${pkgDirName}`,
    },
    publishConfig: { access: 'public' },
  };
  files.push({ name: 'package.json', data: Buffer.from(`${JSON.stringify(platManifest, null, 2)}\n`) });
  return writeTarball(stage, out, `${pkgDirName}-${plat.key}`, platPkgName, files);
}

export async function npmPack(outDir?: string, opts: NpmPackOptions = {}): Promise<NpmPackItem[]> {
  const stage = join(BUILD_DIR, 'npm'), out = resolve(outDir ?? stage);
  mkdirSync(out, { recursive: true });
  if (!opts.exts) {
    const dts = await declarations(PACKAGES);
    return Promise.all(PACKAGES.map(pkg => packJsPackage(pkg, dts, stage, out)));
  }

  const extPkgs = resolveExtSelection(opts.plugins);
  const plats = resolvePlatformSelection(opts.platforms);
  const dts = await declarations(extPkgs);
  // 发布顺序：平台二进制子包在前（消除 optionalDependencies 刚发主包时的瞬时 404），纯 ESM 主包在后
  const platItems: NpmPackItem[] = [];
  for (const plat of plats) {
    for (const pkg of extPkgs) {
      platItems.push(await packExtPlatformPackage(pkg, plat, stage, out));
    }
  }
  const mainItems = await Promise.all(extPkgs.map(pkg => packJsPackage(pkg, dts, stage, out)));
  return [...platItems, ...mainItems];
}
