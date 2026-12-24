// .vue / .tsx → JS。生产态打成一个文件嵌进可执行程序；开发态一个源文件对应一个模块，方便只换改过的那个。
import { existsSync, readFileSync, realpathSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { basename, dirname, join, relative, resolve } from 'node:path';
import type * as Esbuild from 'esbuild';
import type * as Sfc from '@vue/compiler-sfc';
import { load, modulesDir, ROOT } from './workspace.ts';

export const esbuild = async (): Promise<typeof Esbuild> => { const m = await load<any>('esbuild/lib/main.js'); return m.default ?? m; };
let sfc: typeof Sfc | undefined;
async function compilerSfc(): Promise<typeof Sfc> {
  if (!sfc) { const m = await load<any>('@vue/compiler-sfc/dist/compiler-sfc.cjs.js'); sfc = (m.default ?? m) as typeof Sfc; }
  return sfc;
}
const pkg = (p: string) => join(ROOT, 'packages', p);
/** 框架自己的包，以及全仓只能有一份的 Vue 核心 */
export const ALIAS = (): Record<string, string> => ({
  vue: pkg('vue/src/vue.ts'),
  '@kuaw/vue': pkg('vue/src/index.ts'), '@kuaw/vue/jsx-runtime': pkg('vue/src/jsx-runtime.ts'), '@kuaw/vue/jsx-dev-runtime': pkg('vue/src/jsx-runtime.ts'), '@kuaw/vue/hmr': pkg('vue/src/hmr.ts'),
  '@kuaw/charts': pkg('charts/src/index.ts'),
  '@kuaw/runtime': pkg('runtime/src/index.ts'), '@kuaw/runtime/node-host': pkg('runtime/src/node-host.ts'), '@kuaw/runtime/qjs-prelude': pkg('runtime/src/qjs-prelude.ts'),
  '@vue/runtime-core': join(modulesDir(), '@vue/runtime-core/dist/runtime-core.esm-bundler.js'),
});
export const baseOptions = (dev: boolean): Esbuild.BuildOptions => ({
  bundle: true, format: 'esm', target: 'es2023', logLevel: 'silent', metafile: true, legalComments: 'none', charset: 'utf8',
  jsx: 'automatic', jsxImportSource: '@kuaw/vue', mainFields: ['module', 'main'], conditions: ['import', 'module'], nodePaths: [modulesDir()],
  tsconfigRaw: { compilerOptions: { verbatimModuleSyntax: false } as Record<string, unknown> },
  define: { 'process.env.NODE_ENV': dev ? '"development"' : '"production"', __VUE_OPTIONS_API__: 'false', __VUE_PROD_DEVTOOLS__: 'false', __VUE_PROD_HYDRATION_MISMATCH_DETAILS__: 'false' },
});

const NATIVE = ['view', 'text', 'button', 'input', 'scroll', 'svg', 'image'], TAGS = new Set([...NATIVE, 'img', 'vlist', 'split', 'View', 'Text', 'Button', 'Input', 'ScrollView', 'Svg', 'Image']);
const idOf = (f: string) => createHash('sha1').update(relative(ROOT, f)).digest('hex').slice(0, 8);
export interface Compiled { code: string; map: any; template?: () => { code: string; map: any } }

/** 一个 .vue 文件。split（开发态）时模板单独成一个模块、带自己的 sourcemap，这样模板行上也能打断点 */
export async function compileVue(file: string, source: string, split: boolean): Promise<Compiled> {
  const S = await compilerSfc();
  const opts = (native: (t: string) => boolean) => ({ isNativeTag: (t: string) => TAGS.has(t), isCustomElement: (t: string) => /^[A-Z]/.test(t) && native(t), isVoidTag: (t: string) => t === 'input' || t === 'img', hoistStatic: false, whitespace: 'condense' as const }); // hoistStatic 会把静态块变成 innerHTML，原生端没有
  // tag 只为区分缓存：compiler-sfc 按选项的文本算缓存键，函数闭包里的差别它看不出来，会拿回上一次的解析结果
  const parse = (src: string, native: (t: string) => boolean, tag = '') => S.parse(src, { filename: file, sourceMap: true, templateParseOptions: { ...opts(native), tag } as any });
  let src = source, r = parse(src, t => TAGS.has(t));
  if (r.errors.length) throw r.errors[0];
  if (!r.descriptor.script && !r.descriptor.scriptSetup) r = parse((src = `${source}\n<script setup lang="ts">/**/</script>`), t => TAGS.has(t)); // 只有模板的组件；补在末尾，行号不变
  if (r.descriptor.styles.length) console.warn(`${relative(ROOT, file)}：<style> 不起作用，样式写在 class 或 style 上`);
  const id = idOf(file), script = async (d: Sfc.SFCDescriptor, o: Partial<Sfc.SFCScriptCompileOptions>) => {
    const go = () => S.compileScript(d, { id, sourceMap: true, isProd: !split, inlineTemplate: false, ...o });
    try { return go(); } catch (e) {
      if (!/typescript/i.test((e as Error).message)) throw e;
      const ts = await load<any>('typescript/lib/typescript.js'); // defineProps<从别的文件引来的类型>() 才需要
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
    return {
      code: `${S.rewriteDefault(s.content, '_c', ['typescript'])}\nimport { render as _r } from ${JSON.stringify(render)};\n_c.render = _r;\n_c.__file = ${JSON.stringify(relative(ROOT, file))};\nexport default _c;`, map: s.map,
      template: () => {
        const t = S.compileTemplate({ source: d.template?.content ?? '', inMap: d.template?.map, filename: file, id, compilerOptions: { ...compilerOptions, bindingMetadata: s.bindings, expressionPlugins: ['typescript'] } });
        if (t.errors.length) throw t.errors[0];
        return { code: t.code, map: { ...t.map, sources: [file] } };
      },
    };
  }
  const p = own.size ? parse(src, native, [...own].join()) : r;
  const c = await script(p.descriptor, { inlineTemplate: true, templateOptions: { compilerOptions } });
  return { code: c.content, map: c.map };
}
export const withMap = (code: string, map: any) => (map ? `${code}\n//# sourceMappingURL=data:application/json;base64,${Buffer.from(JSON.stringify(map)).toString('base64')}` : code);
/** 编译器的报错 → 带文件名、行号的一段话 */
export function explain(e: any, file?: string): string {
  if (e?.errors?.length) return e.errors.map((x: Esbuild.Message) => `${x.location ? `${x.location.file}:${x.location.line}:${x.location.column + 1} ` : ''}${x.text}${x.location ? `\n  ${x.location.lineText}` : ''}`).join('\n');
  const at = e?.loc?.start, name = file ? relative(process.cwd(), file) : '';
  return `${name}${at ? `:${at.line}:${at.column}` : ''} ${e?.message ?? e}`;
}
export function vuePlugin(split: boolean): Esbuild.Plugin {
  return { name: 'vue', setup(b) {
    b.onLoad({ filter: /\.vue$/ }, async a => {
      try { const c = await compileVue(a.path, readFileSync(a.path, 'utf8'), split); return { contents: withMap(c.code, c.map), loader: 'ts', resolveDir: dirname(a.path) }; }
      catch (e: any) { const l = e.loc?.start; return { errors: [{ text: e.message.split('\n')[0], location: l ? { file: relative(process.cwd(), a.path), line: l.line, column: l.column - 1, lineText: readFileSync(a.path, 'utf8').split('\n')[l.line - 1] } : { file: relative(process.cwd(), a.path) } }] }; }
    });
  } };
}
export const aliasPlugin = (): Esbuild.Plugin => ({ name: 'alias', setup(b) {
  const A = ALIAS();
  b.onResolve({ filter: /^(vue|@vue\/runtime-core|@kuaw\/.*)$/ }, a => (A[a.path] ? { path: A[a.path], sideEffects: a.path.includes('/node-host') || a.path.includes('/qjs-prelude') || undefined } : undefined));
  b.onResolve({ filter: /^@vue\/devtools-api$/ }, () => ({ path: 'devtools', namespace: 'stub' })); // 只在浏览器里有用
  b.onLoad({ filter: /./, namespace: 'stub' }, () => ({ contents: 'export const setupDevtoolsPlugin = () => {};' }));
} });

export interface AppConfig { dir: string; name: string; entry: string; title: string; width: number; height: number; extensions: string[] }
export function readApp(dir: string): AppConfig {
  dir = realpathSync(resolve(dir)); // 目录可能是符号链接，esbuild 和文件监听给的都是真实路径
  const file = join(dir, 'package.json'), p = existsSync(file) ? JSON.parse(readFileSync(file, 'utf8')) : {}, k = p.kuaw ?? {};
  const entry = [k.entry, 'src/main.ts', 'src/main.tsx'].filter(Boolean).map((f: string) => join(dir, f)).find(existsSync);
  if (!entry) throw Error(`${dir} 里没有 src/main.ts`);
  const extensions = Array.isArray(k.extensions) ? k.extensions.map((x: unknown) => String(x).trim()).filter(Boolean) : [];
  return { dir, name: basename(dir), entry, title: k.title ?? basename(dir), width: k.width ?? 960, height: k.height ?? 640, extensions };
}
/** 生产态打包。返回 JS 文件路径和体积构成 */
export async function bundleApp(app: AppConfig, outfile: string, { dev = false, entry = app.entry } = {}) {
  const es = await esbuild();
  const r = await es.build({
    ...baseOptions(dev), platform: 'neutral', minify: !dev, sourcemap: 'external', outfile, absWorkingDir: ROOT,
    stdin: { contents: `import '@kuaw/runtime/qjs-prelude';\nimport ${JSON.stringify(entry)};`, resolveDir: app.dir, sourcefile: 'entry.ts', loader: 'ts' },
    plugins: [aliasPlugin(), vuePlugin(false)],
  });
  const o = Object.entries(r.metafile!.outputs).find(([f]) => f.endsWith('.mjs'))![1], by: Record<string, number> = {};
  for (const [f, i] of Object.entries(o.inputs)) { const k = /@vue|\/vue\//.test(f) && f.includes('node_modules') ? 'Vue 核心' : f.includes('node_modules') ? '第三方库' : f.startsWith('packages/') ? 'kuaw 运行时' : '业务'; by[k] = (by[k] ?? 0) + i.bytesInOutput; }
  return { outfile, bytes: o.bytes, by };
}
