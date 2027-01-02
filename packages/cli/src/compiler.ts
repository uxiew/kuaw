// .vue / .tsx → JS。生产态打成一个文件嵌进可执行程序；开发态一个源文件对应一个模块，方便只换改过的那个。
import { existsSync, readFileSync, realpathSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { basename, dirname, join, relative, resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import type * as Esbuild from 'esbuild';
import type * as Sfc from '@vue/compiler-sfc';
import { staticBlueprints, type LowerStats } from './blueprint.ts';
import { depFile, IN_REPO, load, modulesDir, pkgDir, ROOT } from './workspace.ts';

export const esbuild = async (): Promise<typeof Esbuild> => { const m = await load<any>('esbuild/lib/main.js'); return m.default ?? m; };
let sfc: typeof Sfc | undefined;
async function compilerSfc(): Promise<typeof Sfc> {
  if (!sfc) { const m = await load<any>('@vue/compiler-sfc/dist/compiler-sfc.cjs.js'); sfc = (m.default ?? m) as typeof Sfc; }
  return sfc;
}
/** 框架模块 → 仓库里的源码位置（第一段是包名，目录由 pkgDir 定）。装成 npm 包时按同样的名字去 node_modules 里找编译好的 .mjs */
const SOURCES: Record<string, string> = {
  '@kuaw/vue': 'vue/src/index.ts', '@kuaw/vue/vue': 'vue/src/vue.ts', '@kuaw/vue/jsx-runtime': 'vue/src/jsx-runtime.ts', '@kuaw/vue/jsx-dev-runtime': 'vue/src/jsx-runtime.ts', '@kuaw/vue/hmr': 'vue/src/hmr.ts',
  '@kuaw/native': 'native/src/index.ts', '@kuaw/native/fs': 'native/src/fs.ts', '@kuaw/native/os': 'native/src/os.ts', '@kuaw/native/window': 'native/src/window.ts', '@kuaw/native/net': 'native/src/net.ts', '@kuaw/native/ext': 'native/src/ext.ts', '@kuaw/native/pty': 'native/src/pty.ts', '@kuaw/native/sqlite': 'native/src/sqlite.ts', '@kuaw/native/keychain': 'native/src/keychain.ts', '@kuaw/native/wasm': 'native/src/wasm.ts', '@kuaw/native/webview': 'native/src/webview.ts',
  '@kuaw/ui': 'ui/src/index.ts', '@kuaw/ui/tokens': 'ui/src/tokens.ts', '@kuaw/ui/icons': 'ui/src/icons.ts', '@kuaw/ui/display': 'ui/src/display.ts', '@kuaw/ui/forms': 'ui/src/forms.ts', '@kuaw/ui/navigation': 'ui/src/navigation.ts', '@kuaw/ui/overlays': 'ui/src/overlays.ts', '@kuaw/ui/feedback': 'ui/src/feedback.ts', '@kuaw/ui/data': 'ui/src/data.ts', '@kuaw/ui/date': 'ui/src/date.ts', '@kuaw/ui/sortable': 'ui/src/sortable.ts', '@kuaw/ui/tree': 'ui/src/tree.ts', '@kuaw/ui/window': 'ui/src/window.ts', '@kuaw/ui/diff': 'ui/src/diff.ts', '@kuaw/ui/dock': 'ui/src/dock.ts',
  '@kuaw/charts': 'charts/src/index.ts',
  '@kuaw/updater': 'updater/src/index.ts',
  '@kuaw/runtime': 'runtime/src/index.ts', '@kuaw/runtime/wasm': 'runtime/src/wasm.ts', '@kuaw/runtime/node-host': 'runtime/src/node-host.ts', '@kuaw/runtime/qjs-prelude': 'runtime/src/qjs-prelude.ts',
  '@kuaw-ext/canvas': 'ext-canvas/src/index.ts',
  '@kuaw-ext/markdown': 'ext-markdown/src/index.ts',
  '@kuaw-ext/htmlview': 'ext-htmlview/src/index.ts',
  '@kuaw-ext/editor': 'ext-editor/src/index.ts',
  '@kuaw-ext/lang-ts': 'ext-lang-ts/src/index.ts',
  '@kuaw-ext/gpu': 'ext-gpu/src/index.ts',
  '@kuaw-ext/webgpu': 'ext-webgpu/src/index.ts',
  '@kuaw-ext/webview-cef': 'ext-webview-cef/src/index.ts',
  '@kuaw-ext/webview-servo': 'ext-webview-servo/src/index.ts',
};
let alias: Record<string, string> | undefined;
/** 框架自己的包，以及全仓只能有一份的 Vue 核心 */
export const ALIAS = (): Record<string, string> => {
  if (alias) return alias;
  const A: Record<string, string> = {};
  for (const [id, src] of Object.entries(SOURCES)) {
    if (IN_REPO) { const cut = src.indexOf('/'), f = join(pkgDir(src.slice(0, cut)), src.slice(cut + 1)); if (!id.startsWith('@kuaw/ui') || existsSync(f)) A[id] = f; } // 没有 kuaw-ui 仓库时，不用它的应用照样能编
    else { try { A[id] = depFile(id); } catch {} }
  }
  return (alias = { ...A, vue: A['@kuaw/vue/vue']!, '@vue/runtime-core': depFile('@vue/runtime-core/dist/runtime-core.esm-bundler.js') });
};
export const baseOptions = (dev: boolean): Esbuild.BuildOptions => ({
  bundle: true, format: 'esm', target: 'es2023', logLevel: 'silent', metafile: true, legalComments: 'none', charset: 'utf8',
  jsx: 'automatic', jsxImportSource: '@kuaw/vue', mainFields: ['module', 'main'], conditions: ['import', 'module'], nodePaths: IN_REPO ? [modulesDir()] : [],
  tsconfigRaw: { compilerOptions: { verbatimModuleSyntax: false } as Record<string, unknown> },
  define: { 'process.env.NODE_ENV': dev ? '"development"' : '"production"', __VUE_OPTIONS_API__: 'false', __VUE_PROD_DEVTOOLS__: 'false', __VUE_PROD_HYDRATION_MISMATCH_DETAILS__: 'false' },
});

const NATIVE = ['view', 'text', 'richtext', 'span', 'button', 'input', 'scroll', 'svg', 'image', 'surface'], TAGS = new Set([...NATIVE, 'img', 'vlist', 'split', 'View', 'Text', 'RichText', 'Span', 'Button', 'Input', 'ScrollView', 'Svg', 'Image']);
const idOf = (f: string) => createHash('sha1').update(relative(ROOT, f)).digest('hex').slice(0, 8);
export interface VueScriptCache { key: string; code: string; map: any; bindings: any; own: string[] }
export interface Compiled { code: string; map: any; scriptCache?: VueScriptCache; template?: () => { code: string; map: any } }

let classProblem: ((c: string) => string | undefined) | undefined;
/** 模板里写死的 class、hover-class 有没有拼错。运行时也会警告，但要等那块界面真的显示出来；藏在少用的分支里就一直没人知道。
 *  :class 里的和 .tsx 里的查不到，仍靠运行时。样式解析坏了不该拦住编译，所以加载不到就跳过 */
async function checkClasses(file: string, source: string, ast: any) {
  const main = ALIAS()['@kuaw/runtime'];
  if (!main) return;
  classProblem ??= (await import(pathToFileURL(main.replace(/index(\.\w+)$/, 'style$1')).href)).classProblem;
  const seen = new Set<string>();
  const visit = (n: any) => {
    for (const p of n.props ?? []) if (p.type === 6 && (p.name === 'class' || p.name === 'hover-class' || p.name === 'active-class') && p.value) for (const c of p.value.content.split(/\s+/)) {
      const why = c && !seen.has(c) && classProblem!(c);
      if (!why) continue;
      seen.add(c);
      const at = Math.max(p.loc.start.offset, source.indexOf(c, p.loc.start.offset)), head = source.slice(0, at);
      console.warn(`${relative(process.cwd(), file)}:${head.split('\n').length}:${at - head.lastIndexOf('\n')} ${why}`);
    }
    for (const c of n.children ?? []) visit(c);
  };
  visit(ast);
}

/** 一个 .vue 文件。split（开发态）时模板单独成一个模块、带自己的 sourcemap，这样模板行上也能打断点。
 *  给了 stats 就做静态子树下沉（见 blueprint.ts），只在非 split 时有效：下沉后模板行和代码对不上，断点会失准 */
export async function compileVue(file: string, source: string, split: boolean, stats?: LowerStats, prevScript?: VueScriptCache): Promise<Compiled> {
  const S = await compilerSfc();
  const opts = (native: (t: string) => boolean) => ({ isNativeTag: (t: string) => TAGS.has(t), isCustomElement: (t: string) => /^[A-Z]/.test(t) && native(t), isVoidTag: (t: string) => t === 'input' || t === 'img', hoistStatic: false, whitespace: 'condense' as const }); // hoistStatic 会把静态块变成 innerHTML，原生端没有
  // tag 只为区分缓存：compiler-sfc 按选项的文本算缓存键，函数闭包里的差别它看不出来，会拿回上一次的解析结果
  const parse = (src: string, native: (t: string) => boolean, tag = '') => S.parse(src, { filename: file, sourceMap: true, templateParseOptions: { ...opts(native), tag } as any });
  let src = source, r = parse(src, t => TAGS.has(t));
  if (r.errors.length) throw r.errors[0];
  if (!r.descriptor.script && !r.descriptor.scriptSetup) r = parse((src = `${source}\n<script setup lang="ts">/**/</script>`), t => TAGS.has(t)); // 只有模板的组件；补在末尾，行号不变
  if (r.descriptor.styles.length) console.warn(`${relative(ROOT, file)}：<style> 不起作用，样式写在 class 或 style 上`);
  if (r.descriptor.template?.ast) await checkClasses(file, source, r.descriptor.template.ast);
  const id = idOf(file);
  const scriptKey = `${r.descriptor.script?.loc.start.line ?? 0}:${r.descriptor.script?.lang ?? ''}:${r.descriptor.script?.content ?? ''}\0${r.descriptor.scriptSetup?.loc.start.line ?? 0}:${r.descriptor.scriptSetup?.lang ?? ''}:${r.descriptor.scriptSetup?.content ?? ''}`;
  if (split && prevScript && prevScript.key === scriptKey) {
    const d = r.descriptor, ownSet = new Set(prevScript.own);
    const compilerOptions = opts(t => TAGS.has(t) && !ownSet.has(t));
    return {
      code: prevScript.code,
      map: prevScript.map,
      scriptCache: prevScript,
      template: () => {
        const t = S.compileTemplate({ source: d.template?.content ?? '', inMap: d.template?.map, filename: file, id, compilerOptions: { ...compilerOptions, bindingMetadata: prevScript.bindings, expressionPlugins: ['typescript'] } });
        if (t.errors.length) throw t.errors[0];
        return { code: t.code, map: { ...t.map, sources: [file] } };
      },
    };
  }
  const script = async (d: Sfc.SFCDescriptor, o: Partial<Sfc.SFCScriptCompileOptions>) => {
    const go = () => S.compileScript(d, { id, sourceMap: true, isProd: !split, inlineTemplate: false, ...o });
    try { return go(); } catch (e) {
      if (!/typescript/i.test((e as Error).message)) throw e;
      const ts = await load<any>('typescript/lib/typescript.js').catch(() => { throw Error(`${file}：defineProps 用了从别的文件引来的类型，需要 TypeScript 才能展开，请先安装：npm i -D typescript`); });
      S.registerTS(() => ts.default ?? ts);
      return go();
    }
  };
  const s = await script(r.descriptor, {});
  // 用户自己有个叫 Button 的组件时，<Button> 该是他的，不能当原生标签
  const own = new Set([...Object.entries(s.imports ?? {}).filter(([, i]) => i.source !== '@kuaw/vue').map(([k]) => k), ...Object.keys(s.bindings ?? {}).filter(k => !s.imports?.[k])].filter(k => TAGS.has(k)));
  const native = (t: string) => TAGS.has(t) && !own.has(t), compilerOptions = opts(native);
  if (split) {
    const d = r.descriptor, render = `${file}?template`;
    const code = `${S.rewriteDefault(s.content, '_c', ['typescript'])}\nimport { render as _r } from ${JSON.stringify(render)};\n_c.render = _r;\n_c.__file = ${JSON.stringify(relative(ROOT, file))};\nexport default _c;`;
    const scriptCache: VueScriptCache = { key: scriptKey, code, map: s.map, bindings: s.bindings, own: [...own] };
    return {
      code, map: s.map, scriptCache,
      template: () => {
        const t = S.compileTemplate({ source: d.template?.content ?? '', inMap: d.template?.map, filename: file, id, compilerOptions: { ...compilerOptions, bindingMetadata: s.bindings, expressionPlugins: ['typescript'] } });
        if (t.errors.length) throw t.errors[0];
        return { code: t.code, map: { ...t.map, sources: [file] } };
      },
    };
  }
  const p = own.size ? parse(src, native, [...own].join()) : r;
  const bp = stats && staticBlueprints(stats);
  const c = await script(p.descriptor, { inlineTemplate: true, templateOptions: { compilerOptions: bp ? { ...compilerOptions, nodeTransforms: [bp.transform] } : compilerOptions } });
  return { code: c.content + (bp?.epilogue() ?? ''), map: c.map };
}
export const withMap = (code: string, map: any) => (map ? `${code}\n//# sourceMappingURL=data:application/json;base64,${Buffer.from(JSON.stringify(map)).toString('base64')}` : code);
/** 编译器的报错 → 带文件名、行号的一段话 */
export function explain(e: any, file?: string): string {
  if (e?.errors?.length) return e.errors.map((x: Esbuild.Message) => `${x.location ? `${x.location.file}:${x.location.line}:${x.location.column + 1} ` : ''}${x.text}${x.location ? `\n  ${x.location.lineText}` : ''}`).join('\n');
  const at = e?.loc?.start, name = file ? relative(process.cwd(), file) : '';
  return `${name}${at ? `:${at.line}:${at.column}` : ''} ${e?.message ?? e}`;
}
export function vuePlugin(split: boolean, stats?: LowerStats): Esbuild.Plugin {
  return { name: 'vue', setup(b) {
    b.onLoad({ filter: /\.vue$/ }, async a => {
      try { const c = await compileVue(a.path, readFileSync(a.path, 'utf8'), split, stats); return { contents: withMap(c.code, c.map), loader: 'ts', resolveDir: dirname(a.path) }; }
      catch (e: any) { const l = e.loc?.start; return { errors: [{ text: e.message.split('\n')[0], location: l ? { file: relative(process.cwd(), a.path), line: l.line, column: l.column - 1, lineText: readFileSync(a.path, 'utf8').split('\n')[l.line - 1] } : { file: relative(process.cwd(), a.path) } }] }; }
    });
  } };
}
export const aliasPlugin = (): Esbuild.Plugin => ({ name: 'alias', setup(b) {
  const A = ALIAS();
  b.onResolve({ filter: /^(vue|@vue\/runtime-core|@kuaw(?:-ext)?\/.*)$/ }, a => (A[a.path] ? { path: A[a.path], sideEffects: a.path.includes('/node-host') || a.path.includes('/qjs-prelude') || a.path === '@kuaw-ext/canvas' || undefined } : undefined));
  b.onResolve({ filter: /^@vue\/devtools-api$/ }, () => ({ path: 'devtools', namespace: 'stub' })); // 只在浏览器里有用
  b.onLoad({ filter: /./, namespace: 'stub' }, () => ({ contents: 'export const setupDevtoolsPlugin = () => {};' }));
} });

export type JsEngine = 'qjs' | 'jsc' | 'node';
export function normalizeJsEngine(raw: unknown): JsEngine {
  const s = String(raw ?? 'qjs').trim().toLowerCase() || 'qjs';
  if (s === 'qjs' || s === 'quickjs') return 'qjs';
  if (s === 'jsc' || s === 'javascriptcore') return 'jsc';
  if (s === 'node' || s === 'libnode' || s === 'napi') return 'node';
  throw Error(`未知的 JS 引擎 "${raw}"（仅支持 qjs、jsc 或 node）`);
}

export interface AppConfig {
  dir: string; name: string; entry: string; title: string; width: number; height: number; extensions: string[];
  /** 显式声明的动态原生插件包名或本地动态库路径（未声明时也会自动发现 node_modules 中的 kuawPlugin 依赖） */
  plugins: string[];
  /** 原生宿主 JS 引擎驱动：默认 qjs（QuickJS-NG），可选 jsc（macOS/iOS 系统 JavaScriptCore）或 node（桌面外部 libnode N-API） */
  js: JsEngine;
  /** 命令名，也是 Debian 包名 */
  bin: string;
  appId: string; protocols: string[];
  /** 编进程序里给 native/core/launch.c 用的：应用编号、要不要单实例、自定义链接。都没配就是空串 */
  meta: string;
  android: AndroidConfig;
}
/** package.json 里的 kuaw.android。导出的安卓工程每次 --sync 都按它刷新，不用手改工程 */
export interface AndroidConfig {
  minSdk: number; targetSdk: number;
  /** 应用自己的安卓代码目录（绝对路径），没有就是空串。里面可以放 AndroidManifest.xml 片段、java/、res/、proguard-rules.pro */
  overlay: string;
  /** Kotlin 插件类的全名，见 native/platform/android/KuawPlugins.kt */
  plugins: string[];
  /** Maven 坐标 → 文件的 SHA-256 */
  dependencies: Record<string, string>;
}
function readAndroid(dir: string, k: any): AndroidConfig {
  const sdk = (name: string, v: unknown, def: number) => {
    if (v === undefined) return def;
    if (!Number.isInteger(v) || (v as number) < 24 || (v as number) > 99) throw Error(`kuaw.android.${name} 要写成 24 以上的整数，现在是 ${JSON.stringify(v)}`);
    return v as number;
  };
  const named = k.overlay !== undefined, overlay = resolve(dir, named ? String(k.overlay) : 'android-overlay');
  if (named && !existsSync(overlay)) throw Error(`kuaw.android.overlay 指的目录不存在：${overlay}`);
  const plugins = (Array.isArray(k.plugins) ? k.plugins : []).map(String), dependencies = (k.dependencies ?? {}) as Record<string, string>;
  for (const c of plugins) if (!/^[A-Za-z_]\w*(\.[A-Za-z_]\w*)+$/.test(c)) throw Error(`kuaw.android.plugins 要写类的全名，如 com.example.app.SensorPlugin，现在是 "${c}"`);
  for (const c of Object.keys(dependencies)) if (!/^[\w.-]+:[\w.-]+:[\w.-]+$/.test(c)) throw Error(`kuaw.android.dependencies 要写 Maven 坐标，如 com.example:lib:1.0.0，现在是 "${c}"`);
  return { minSdk: sdk('minSdk', k.minSdk, 24), targetSdk: sdk('targetSdk', k.targetSdk, 35), overlay: existsSync(overlay) ? overlay : '', plugins, dependencies };
}
export function checkAppId(id: string): string {
  if (!/^[A-Za-z][A-Za-z0-9-]*(\.[A-Za-z0-9][A-Za-z0-9-]*)+$/.test(id) || id.length > 120) throw Error(`kuaw.appId 要写成倒过来的域名，如 com.example.app，现在是 "${id}"`);
  return id;
}
const TAKEN = new Set(['http', 'https', 'file', 'ftp', 'mailto', 'javascript', 'data', 'about', 'blob', 'ws', 'wss', 'tel', 'sms', 'ssh', 'ms-settings']);
export function readApp(dir: string): AppConfig {
  dir = realpathSync(resolve(dir)); // 目录可能是符号链接，esbuild 和文件监听给的都是真实路径
  const file = join(dir, 'package.json'), p = existsSync(file) ? JSON.parse(readFileSync(file, 'utf8')) : {}, k = p.kuaw ?? {};
  const entry = [k.entry, 'src/main.ts', 'src/main.tsx'].filter(Boolean).map((f: string) => join(dir, f)).find(existsSync);
  if (!entry) throw Error(`${dir} 里没有 src/main.ts`);
  const extensions = Array.isArray(k.extensions) ? k.extensions.map((x: unknown) => String(x).trim()).filter(Boolean) : [];
  const plugins = Array.isArray(k.plugins) ? k.plugins.map((x: unknown) => String(x).trim()).filter(Boolean) : [];
  const js = normalizeJsEngine(k.js);
  const slug = (s: unknown) => String(s ?? '').replace(/^@[^/]+\//, '').toLowerCase().replace(/[^a-z0-9.-]+/g, '-').replace(/^[^a-z0-9]+|[^a-z0-9]+$/g, '');
  const bin = [slug(basename(dir)), slug(p.name)].find(s => s.length > 1) ?? 'kuaw-app'; // Debian 包名至少两个字符
  const protocols = (Array.isArray(k.protocols) ? k.protocols : []).map((s: unknown) => String(s).toLowerCase());
  for (const s of protocols) if (!/^[a-z][a-z0-9+.-]{1,30}$/.test(s) || TAKEN.has(s)) throw Error(`kuaw.protocols 里的 "${s}" 不能用：只写协议名（kex，不是 kex://），小写字母开头，也不能是 http 这种系统在用的`);
  if (protocols.join().length > 250) throw Error('kuaw.protocols 太多了，加起来不能超过 250 个字符');
  const appId = String(k.appId ?? `dev.kuaw.${bin}`), single = k.singleInstance ?? protocols.length > 0; // 有自定义链接就默认单实例：不然点一次链接多开一个
  const meta = single || protocols.length || k.appId ? `${checkAppId(appId)}\n${single ? 1 : 0}\n${protocols.join()}` : '';
  return { dir, name: basename(dir), entry, title: k.title ?? basename(dir), width: k.width ?? 960, height: k.height ?? 640, extensions, plugins, js, bin, appId, protocols, meta, android: readAndroid(dir, k.android ?? {}) };
}
export const loweredNote = (l: LowerStats) => (l.blueprints ? `，${l.nodes} 个静态节点收成 ${l.blueprints} 份蓝图` : '');
/** 生产态打包。返回 JS 文件路径、体积构成和静态蓝图下沉的统计。KUAW_NO_BP=1 关掉下沉，用来对照 */
export async function bundleApp(app: AppConfig, outfile: string, { dev = false, entry = app.entry } = {}) {
  const es = await esbuild(), lowered: LowerStats = { blueprints: 0, nodes: 0, slots: 0 };
  const pkgPath = join(app.dir, 'package.json');
  const usesCanvas = existsSync(pkgPath) && readFileSync(pkgPath, 'utf8').includes('"@kuaw-ext/canvas"');
  const prelude = usesCanvas ? `import '@kuaw/runtime/qjs-prelude';\nimport '@kuaw-ext/canvas';\n` : `import '@kuaw/runtime/qjs-prelude';\n`;
  const r = await es.build({
    ...baseOptions(dev), platform: 'neutral', minify: !dev, sourcemap: 'external', outfile, absWorkingDir: ROOT,
    stdin: { contents: `${prelude}import ${JSON.stringify(entry)};`, resolveDir: app.dir, sourcefile: 'entry.ts', loader: 'ts' },
    plugins: [aliasPlugin(), vuePlugin(false, process.env.KUAW_NO_BP === '1' ? undefined : lowered)],
  });
  const o = Object.entries(r.metafile!.outputs).find(([f]) => f.endsWith('.mjs'))![1], by: Record<string, number> = {};
  for (const [f, i] of Object.entries(o.inputs)) {
    const p = resolve(ROOT, f).replaceAll('\\', '/');
    const k = /\/node_modules\/@kuaw(?:-ext)?\/(?:.*\/)?dist\//.test(p) || f.startsWith('packages/') ? 'kuaw 运行时' : !p.includes('/node_modules/') ? '业务' : /@vue|\/vue\//.test(p) ? 'Vue 核心' : '第三方库';
    by[k] = (by[k] ?? 0) + i.bytesInOutput;
  }
  return { outfile, bytes: o.bytes, by, lowered };
}
