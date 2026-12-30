// kuaw dev：编译、盯文件、热替换。
//
// 每个源文件单独编译成一个 .mjs，由业务子进程（真的 node，带 --inspect）直接 import。
// 改了哪个就只重编哪个，再让子进程换掉对应的组件，所以窗口不关、状态不丢，断点也按源文件对得上。
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, readdirSync, readFileSync, rmSync, statSync, watch, writeFileSync, type FSWatcher } from 'node:fs';
import { createServer, type Socket } from 'node:net';
import { tmpdir } from 'node:os';
import { basename, dirname, extname, join, relative } from 'node:path';
import { createInterface } from 'node:readline';
import { fileURLToPath, pathToFileURL } from 'node:url';
import type * as Esbuild from 'esbuild';
import { buildNative, resolveExtensions } from '../../../native/scripts/build-native.mjs';
import { ALIAS, aliasPlugin, baseOptions, compileVue, esbuild, explain, readApp, withMap, type AppConfig, type Compiled, type VueScriptCache } from './compiler.ts';
import type { ToChild, ToServer } from './dev-client.ts';
import { ensureStub, normalizeExtId, resolveArch, STANDARD_STUB_EXTS } from './packer.ts';
import { findCef } from './cef.ts';
import { discoverPlugins, formatPluginEnvSpecs } from './plugins.ts';
import { BUILD_DIR, IN_REPO, ROOT } from './workspace.ts';

const hash = (s: string) => createHash('sha256').update(s).digest('hex').slice(0, 10);
const isComponent = (f: string) => /\.(vue|tsx|jsx)$/.test(f);
interface Mod {
  id: string;
  text: string;
  version: number;
  epoch: number;
  locals: string[];
  script?: string;
  scriptCache?: VueScriptCache;
  exports?: string[];
  importMap?: Record<string, string>;
}

class Graph {
  readonly mods = new Map<string, Mod>();
  private epoch = 1;
  private readonly deps = new Map<string, Promise<void>>();
  private readonly out: string;
  private readonly es: typeof Esbuild;
  private readonly app: AppConfig;
  constructor(es: typeof Esbuild, app: AppConfig, out: string) { this.es = es; this.app = app; this.out = out; }

  lib(name: string) { return join(this.out, 'lib', `${name}.mjs`); }
  private slug(file: string) { return `${basename(file).replace(/[^\w.-]/g, '_')}.${hash(file)}`; }
  /** 别的模块 import 它时用的地址：同一轮里不变，所以组件对象始终是同一个 */
  private entryOf(file: string) { return join(this.out, 'src', `${this.slug(file)}.e${this.epoch}.mjs`); }
  private implOf(file: string, v: number) { return join(this.out, 'src', `${this.slug(file)}.v${v}.mjs`); }

  /** Vue 和框架自己：只能有一份实例，一次打好，公共部分拆成共享块 */
  async vendor() {
    const A = ALIAS();
    const entryPoints: Record<string, string> = {
      vue: A.vue!, 'kuaw-vue': A['@kuaw/vue']!, jsx: A['@kuaw/vue/jsx-runtime']!, hmr: A['@kuaw/vue/hmr']!,
      runtime: A['@kuaw/runtime']!, core: A['@vue/runtime-core']!,
      client: fileURLToPath(new URL(`dev-client${extname(import.meta.url)}`, import.meta.url)),
      'node-host': A['@kuaw/runtime/node-host']!,
    };
    if (A['@kuaw/ui']) entryPoints.ui = A['@kuaw/ui'];
    if (A['@kuaw/charts']) entryPoints.charts = A['@kuaw/charts'];
    if (A['@kuaw/updater']) entryPoints.updater = A['@kuaw/updater'];
    await this.es.build({
      ...baseOptions(true), platform: 'node', splitting: true, outdir: join(this.out, 'lib'), outExtension: { '.js': '.mjs' }, chunkNames: 'chunk-[hash]', absWorkingDir: ROOT, plugins: [aliasPlugin()],
      entryPoints,
    });
    // 启动期与原生宿主检查并行预热 @vue/compiler-sfc（含 Babel TS 表达式解析）与 esbuild.transform，
    // 避免开发者前几次保存 .vue / .tsx 时撞上 V8 首次 JIT 编译与 Major GC 尖峰（~60–120 ms → ~15–30 ms）。
    const warmFile = join(this.app.dir, '__warmup__.vue');
    const warmBase = (n: number) =>
      `<script setup lang="ts">\nconst label = 'warm';\nconst count = ${10};\n</script>\n<template><View class="row gap-4"><Text>{{ label }} {{ count + ${n} }}</Text><Button @click="() => {}">OK ${n}</Button></View></template>\n`;
    let warmCache: VueScriptCache | undefined;
    for (let i = 0; i < 6; i++) {
      const w = await compileVue(warmFile, warmBase(i), true, undefined, warmCache);
      warmCache = w.scriptCache;
      const wt = w.template?.();
      if (wt) {
        await this.es.transform(withMap(wt.code, wt.map), {
          loader: 'ts', format: 'esm', target: 'es2023', sourcemap: 'inline', sourcesContent: true, sourcefile: warmFile,
        });
      }
    }
    await this.es.transform(
      `import { Text, View } from '@kuaw/vue';\nexport function WarmTsx(p: { n: number }) { return <View><Text>{p.n}</Text></View>; }\n`,
      {
        loader: 'tsx', jsx: 'automatic', jsxImportSource: '__kuaw_jsx__',
        format: 'esm', target: 'es2023', sourcemap: 'inline', sourcesContent: true,
        sourcefile: join(this.app.dir, '__warmup__.tsx'),
      },
    );
  }
  private vendorName(id: string): string | undefined {
    const A = ALIAS();
    if ((id === '@kuaw/ui' || id === '@kuaw/charts' || id === '@kuaw/updater') && !A[id]) return undefined;
    return ({ vue: 'vue', '@vue/runtime-core': 'core', '@kuaw/vue': 'kuaw-vue', '@kuaw/ui': 'ui', '@kuaw/charts': 'charts', '@kuaw/updater': 'updater', '@kuaw/vue/jsx-runtime': 'jsx', '@kuaw/vue/jsx-dev-runtime': 'jsx', '@kuaw/runtime': 'runtime' } as Record<string, string>)[id];
  }
  /** 第三方包（pinia 之类）：每个包打一份，互相之间也走外部引用，保证单例 */
  private async dep(id: string, from: string): Promise<string> {
    const v = this.vendorName(id);
    if (v) return this.lib(v);
    const file = this.lib(`dep-${id.replace(/[^\w.-]/g, '_')}`);
    if (!this.deps.has(id)) this.deps.set(id, this.es.build({
      ...baseOptions(true), platform: 'node', outfile: file, absWorkingDir: ROOT, stdin: { contents: `export * from ${JSON.stringify(id)}; export * as default from ${JSON.stringify(id)};`, resolveDir: from },
      plugins: [{ name: 'dep', setup: b => { b.onResolve({ filter: /^[@\w]/ }, async a => (a.path === id || a.path.startsWith('node:') || a.path === '@vue/devtools-api' ? undefined : { path: pathToFileURL(await this.dep(a.path, a.resolveDir)).href, external: true })); } }, aliasPlugin()],
    }).then(() => {}));
    await this.deps.get(id);
    return file;
  }

  /** 编译一个源文件。返回它引用的本地文件，以及"只有模板变了"没有 */
  private async compile(file: string, version: number): Promise<{ locals: string[]; templateOnly: boolean }> {
    const old = this.mods.get(file), text = readFileSync(file, 'utf8'), id = relative(this.app.dir, file).replaceAll('\\', '/'), locals = new Set<string>();
    const prevCache = old?.epoch === this.epoch ? old.scriptCache : undefined;
    const vue: Compiled | null = file.endsWith('.vue') ? await compileVue(file, text, true, undefined, prevCache) : null, tpl = vue?.template?.();
    const templateOnly = !!vue && old?.epoch === this.epoch && old.script === vue.code;
    if (templateOnly && old) for (const l of old.locals) locals.add(l);
    const impl = isComponent(file) ? this.implOf(file, version) : this.entryOf(file), T = `${file}?template`;
    if (templateOnly && tpl && old?.exports?.length === 1 && old.exports[0] === 'default' && /\bexport\s+function\s+render\s*\(/.test(tpl.code)) {
      const tplImports = [...tpl.code.matchAll(/\bfrom\s+["']([^"']+)["']/g)].map(m => m[1]);
      if (tplImports.every(s => s === 'vue')) {
        const vueHref = JSON.stringify(pathToFileURL(this.lib('vue')).href);
        const fastCode =
          tpl.code
            .replace(/\bfrom\s+["']vue["']/g, `from ${vueHref}`)
            .replace(/\bexport\s+function\s+render\s*\(/, 'function render(') +
          '\nexport default { render };\n';
        const tf = await this.es.transform(withMap(fastCode, tpl.map), {
          loader: 'ts', format: 'esm', target: 'es2023', sourcemap: 'external', sourcesContent: false, sourcefile: file,
        });
        mkdirSync(dirname(impl), { recursive: true });
        writeFileSync(`${impl}.map`, tf.map);
        writeFileSync(impl, `${tf.code}\n//# sourceMappingURL=${basename(impl)}.map\n`);
        this.mods.set(file, {
          id, text, version, epoch: this.epoch, locals: old.locals,
          script: vue!.code, scriptCache: vue!.scriptCache, exports: old.exports, importMap: old.importMap,
        });
        return { locals: old.locals, templateOnly: true };
      }
    }
    if ((file.endsWith('.tsx') || file.endsWith('.jsx')) && old?.epoch === this.epoch && old.importMap && old.exports) {
      const tf = await this.es.transform(text, {
        loader: file.endsWith('.tsx') ? 'tsx' : 'jsx',
        jsx: 'automatic',
        jsxImportSource: '__kuaw_jsx__',
        format: 'esm',
        target: 'es2023',
        sourcemap: 'external',
        sourcesContent: false,
        sourcefile: file,
      });
      const jsxHref = pathToFileURL(this.lib('jsx')).href;
      let allKnown = true;
      const rewritten = tf.code.replace(/(\bfrom\s+|\bimport\s*\(\s*|\bimport\s+)(["'])([^"']+)\2/g, (full, kw, _q, spec: string) => {
        if (spec === '__kuaw_jsx__/jsx-runtime' || spec === '__kuaw_jsx__/jsx-dev-runtime') {
          return `${kw}${JSON.stringify(jsxHref)}`;
        }
        if (spec.startsWith('node:')) return full;
        const mapped = old.importMap![spec] ?? (this.vendorName(spec) ? pathToFileURL(this.lib(this.vendorName(spec)!)).href : undefined);
        if (!mapped) {
          allKnown = false;
          return full;
        }
        return `${kw}${JSON.stringify(mapped)}`;
      });
      if (allKnown && !/\bexport\s+type\b/.test(rewritten)) {
        mkdirSync(dirname(impl), { recursive: true });
        writeFileSync(`${impl}.map`, tf.map);
        writeFileSync(impl, `${rewritten}\n//# sourceMappingURL=${basename(impl)}.map\n`);
        this.mods.set(file, {
          id, text, version, epoch: this.epoch, locals: old.locals,
          exports: old.exports, importMap: old.importMap,
        });
        return { locals: old.locals, templateOnly: false };
      }
    }
    const importMap: Record<string, string> = { ...(old?.epoch === this.epoch ? old.importMap : undefined) };
    const entries = templateOnly && tpl
      ? [{ in: T, out: `${basename(impl, '.mjs')}.tpl` }]
      : [{ in: file, out: basename(impl, '.mjs') }, ...(tpl ? [{ in: T, out: `${basename(impl, '.mjs')}.tpl` }] : [])];
    const r = await this.es.build({
      ...baseOptions(true), platform: 'node', sourcemap: 'linked', sourcesContent: true, write: false, outdir: dirname(impl), outExtension: { '.js': '.mjs' }, absWorkingDir: ROOT, minify: false,
      entryPoints: entries,
      plugins: [{ name: 'one-file', setup: b => {
        b.onResolve({ filter: /./ }, async a => {
          if (a.path === T) return a.kind === 'entry-point' ? { path: T, namespace: 'tpl' } : { path: `./${basename(impl, '.mjs')}.tpl.mjs`, external: true };
          if (a.kind === 'entry-point' || a.path.startsWith('node:')) return;
          if (!/^[./]/.test(a.path)) {
            const depHref = pathToFileURL(await this.dep(a.path, a.resolveDir)).href;
            importMap[a.path] = depHref;
            return { path: depHref, external: true };
          }
          if (a.pluginData === 'probe') return;
          // 记住解析过的路径：少和 esbuild 进程来回一趟，机器忙的时候一趟能要十几毫秒
          const key = `${a.resolveDir}|${a.path}`;
          let hit = this.found.get(key);
          if (!hit || !existsSync(hit)) {
            const f = await b.resolve(a.path, { kind: a.kind, resolveDir: a.resolveDir, importer: a.importer, pluginData: 'probe' });
            if (f.errors.length) return { errors: f.errors };
            this.found.set(key, (hit = f.path));
          }
          locals.add(hit);
          const localHref = pathToFileURL(this.entryOf(hit)).href;
          importMap[a.path] = localHref;
          return { path: localHref, external: true };
        });
        b.onLoad({ filter: /./, namespace: 'tpl' }, () => ({ contents: withMap(tpl!.code, tpl!.map), loader: 'ts', resolveDir: dirname(file) }));
        b.onLoad({ filter: /\.vue$/ }, () => ({ contents: withMap(vue!.code, vue!.map), loader: 'ts', resolveDir: dirname(file) }));
      } }],
    });
    mkdirSync(dirname(impl), { recursive: true });
    for (const f of r.outputFiles!) writeFileSync(f.path, f.contents);
    if (templateOnly && tpl) {
      writeFileSync(impl, `import { render } from './${basename(impl, '.mjs')}.tpl.mjs';\nexport default { render };\n`);
    }
    let exportsList = old?.epoch === this.epoch ? old.exports : undefined;
    if (isComponent(file) && old?.epoch !== this.epoch) { // 外面套一层：登记组件、给函数式组件包壳
      const names = Object.values(r.metafile!.outputs).find(o => o.entryPoint && !o.entryPoint.endsWith('?template') && o.exports)!.exports;
      exportsList = names;
      writeFileSync(this.entryOf(file), `import * as m from './${basename(impl)}';\nimport { track } from ${JSON.stringify(pathToFileURL(this.lib('hmr')).href)};\nconst x = track(${JSON.stringify(id)}, m);\n${names.map((n, i) => `const _${i} = x[${JSON.stringify(n)}]; export { _${i} as ${n} };`).join('\n')}\n`);
    }
    const localList = [...locals];
    this.mods.set(file, {
      id, text, version, epoch: this.epoch, locals: localList,
      script: vue?.code, scriptCache: vue?.scriptCache, exports: exportsList, importMap,
    });
    return { locals: localList, templateOnly };
  }
  private readonly found = new Map<string, string>();
  private readonly busy = new Map<string, Promise<void>>();
  /** 从 file 开始，把这一轮还没编过的都编出来 */
  private crawl(file: string): Promise<void> {
    const key = `${this.epoch}|${file}`;
    let p = this.busy.get(key);
    if (!p) {
      p = this.compile(file, (this.mods.get(file)?.version ?? 0) + 1).catch(e => { throw Object.assign(e, { file }); }).then(r => Promise.all(r.locals.map(f => this.crawl(f))).then(() => {}));
      this.busy.set(key, p);
    }
    return p;
  }
  /** 整个应用重来一轮：所有模块换新地址，Node 才会重新执行它们 */
  async all(): Promise<string> {
    this.epoch++;
    this.found.clear();
    await this.crawl(this.app.entry);
    return pathToFileURL(this.entryOf(this.app.entry)).href;
  }
  /** 只重编一个组件文件。null = 内容没变 */
  async one(file: string): Promise<ToChild | null> {
    const m = this.mods.get(file)!;
    let text = readFileSync(file, 'utf8');
    if (!text) { await new Promise(r => setTimeout(r, 15)); text = readFileSync(file, 'utf8'); } // 编辑器先清空再写，可能读到一半
    if (text === m.text) return null;
    const r = await this.compile(file, m.version + 1);
    await Promise.all(r.locals.map(f => (this.mods.get(f)?.epoch === this.epoch ? undefined : this.crawl(f))));
    return { type: 'swap', file: m.id, url: pathToFileURL(this.implOf(file, m.version + 1)).href, templateOnly: r.templateOnly };
  }
}

const freePort = (port: number) => new Promise<boolean>(ok => { const s = createServer().once('error', () => ok(false)).listen(port, '127.0.0.1', () => s.close(() => ok(true))); });
export async function dev(dir: string, { port = 9229, host: given, exts = [], plugins = [] }: { port?: number; host?: string; exts?: readonly string[]; plugins?: readonly string[] }) {
  const app = readApp(dir), id = `${app.name}-${hash(app.dir)}-${process.pid}`, out = join(BUILD_DIR, 'dev', id), t0 = performance.now(), color = process.stderr.isTTY ? (n: number, s: string) => `\x1b[${n}m${s}\x1b[0m` : (_: number, s: string) => s;
  const log = (s: string) => console.error(`${color(36, '[kuaw]')} ${s}`), ms = (n: number) => `${n.toFixed(1)} ms`;
  mkdirSync(out, { recursive: true });
  const mergedExts = [...app.extensions, ...exts];
  const normExts = [...new Set(mergedExts.flatMap(x => String(x).split(',')).map(normalizeExtId).filter(Boolean))];
  const resolvedExts = resolveExtensions(mergedExts, app.dir);
  const hostTarget = process.platform === 'win32' ? 'windows' : process.platform === 'linux' ? 'linux' : 'macos';
  const resolvedPlugins = discoverPlugins(app.dir, hostTarget, resolveArch(hostTarget), [...app.plugins, ...plugins]);
  if (resolvedPlugins.length) log(`动态挂载 ${resolvedPlugins.length} 个原生插件：${resolvedPlugins.map(p => p.id).join(', ')}`);
  const needDynamicExt = resolvedPlugins.length > 0;
  const extSuffix = resolvedExts.length ? `-ext-${hash(resolvedExts.map(e => e.file).join('|'))}` : needDynamicExt ? '-dyn' : '';
  const canUsePrebuiltStd = !IN_REPO && normExts.every(e => STANDARD_STUB_EXTS.has(e));
  const es = await esbuild(), g = new Graph(es, app, out);
  const hostBin = process.platform === 'win32' ? `kuaw-host${extSuffix}.exe` : `kuaw-host${extSuffix}`;
  const [host] = await Promise.all([
    // 装成 npm 包时优先复用发布版的预编译空壳当宿主（标准档已内置 sqlite/keychain/webview 与动态插件加载器），用户机器零 C 编译器也能 kuaw dev
    given ?? (canUsePrebuiltStd ? ensureStub(hostTarget, undefined, log, undefined, (normExts.length || needDynamicExt) ? 'std' : 'slim') : undefined) ?? buildNative({ target: hostTarget, kind: 'host', exts: mergedExts, dynamicExt: needDynamicExt, extBaseDir: app.dir, out: join(BUILD_DIR, 'bin', hostBin), log }).then(r => { if (r.compiled) log(`原生宿主编译了 ${r.compiled} 个文件，${ms(r.compileMs + r.linkMs)}`); return r.out; }),
    g.vendor(),
  ]);

  let sock: Socket | undefined, broken = false, saved = 0;
  let lastBrokenKey = '';
  const send = (m: ToChild) => sock?.write(`${JSON.stringify(m)}\n`);
  const fail = (e: any) => { broken = true; const text = explain(e, e.file); log(`${color(31, '编译失败，界面保持原样')}\n${text}`); send({ type: 'error', title: '编译失败，改好存盘会自动恢复', detail: text }); };
  let syncFastMtimes = () => {};
  async function full(why: string) { try { const url = await g.all(); broken = false; lastBrokenKey = ''; syncFastMtimes(); log(why); send({ type: 'load', url }); } catch (e) { fail(e); } }
  async function changed(file: string) {
    if (!existsSync(file)) return;
    saved = performance.now();
    if (broken || !isComponent(file)) {
      const cur = readFileSync(file, 'utf8');
      if (!cur) return;
      if (broken) {
        const bKey = `${file}\0${cur}`;
        if (bKey === lastBrokenKey) return;
        lastBrokenKey = bKey;
      }
      if (broken || cur !== g.mods.get(file)!.text) await full(`${relative(app.dir, file)} 变了，重新加载整个应用`);
      return;
    }
    try { const m = await g.one(file); syncFastMtimes(); if (m) send(m); } catch (e) { lastBrokenKey = `${file}\0${readFileSync(file, 'utf8')}`; fail(Object.assign(e as object, { file })); }
  }

  // 用本地套接字和业务子进程说话；名字太长时系统不接受，换到临时目录
  let pipe = process.platform === 'win32' ? `\\\\.\\pipe\\kuaw-${id}` : join(out, 'dev.sock');
  if (process.platform !== 'win32' && pipe.length > 100) pipe = join(tmpdir(), `kuaw-${process.pid}.sock`);
  const server = createServer(s => {
    sock = s;
    s.on('error', () => {});
    createInterface({ input: s }).on('line', l => {
      const m = JSON.parse(l) as ToServer;
      if (m.type === 'hello') void full('加载应用');
      else if (m.type === 'loaded') log(`界面就绪 ${ms(m.ms)}${t0 && first ? `（从敲下命令起 ${ms(performance.now() - t0)}）` : ''}`), (first = false);
      else if (m.type === 'swapped') log(`热替换 ${m.file}，存盘后 ${ms(performance.now() - saved)}（子进程内 ${ms(m.ms)}）`);
      else void full(`${m.file} 除了组件还导出了别的，重新加载整个应用`);
    });
  });
  let first = true;
  await new Promise<void>(ok => server.listen(pipe, ok));

  if (port && !(await freePort(port))) { log(`调试端口 ${port} 被占用，改用随机端口`); port = 0; }
  // process.execPath 就是正在跑这段代码的真 node，不会是 mise、nvm 的 .cmd 垫片
  const repl = !!process.env.KUAW_REPL;
  const childEnv: NodeJS.ProcessEnv = { ...process.env, KUAW_DEV_PIPE: pipe };
  if (resolvedPlugins.length) childEnv.KUAW_EXT_LIBS = formatPluginEnvSpecs(resolvedPlugins, process.env.KUAW_EXT_LIBS);
  const cef = findCef(resolvedPlugins, hostTarget, resolveArch(hostTarget));
  if (cef?.dir) childEnv.KUAW_CEF_DIR = cef.dir; // pnpm 把主包和平台子包放在两处，插件自己找不到
  else if (cef) log('装了 @kuaw-ext/webview-cef，但还没有 CEF 运行时，先用系统 WebView。要用 CEF 就运行它的 scripts/fetch-cef.mjs');
  const p = spawn(host, ['--title', app.title, '--size', `${app.width}x${app.height}`, '--child', process.execPath, '--enable-source-maps', `--inspect=127.0.0.1:${port}`, '--import', pathToFileURL(g.lib('node-host')).href, g.lib('client')], { stdio: [repl ? 'inherit' : 'ignore', 'inherit', 'pipe'], env: childEnv });
  createInterface({ input: p.stderr! }).on('line', l => {
    const ws = /Debugger listening on (ws:\S+)/.exec(l)?.[1];
    if (ws) { log(`调试地址 ${color(33, ws)}\n       VS Code：按 F5 选"附加到 kuaw"；Chrome：打开 chrome://inspect${process.stdin.isTTY ? '\n       快捷键：r 重新加载，q 退出' : ''}`); return; }
    if (!/^For help, see: https:\/\/nodejs|^Debugger attached|^Waiting for the debugger/.test(l)) console.error(l);
  });

  const queue = new Map<string, NodeJS.Timeout>();
  let chain = Promise.resolve();
  const schedule = (file: string) => {
    if (!g.mods.has(file) && !(broken && extname(file))) return;
    if (!broken) {
      const mod = g.mods.get(file);
      if (mod) {
        try {
          const cur = readFileSync(file, 'utf8');
          if (cur.length === 0 || cur === mod.text) return;
          clearTimeout(queue.get(file));
          queue.delete(file);
          chain = chain.then(() => changed(file));
          return;
        } catch {}
      }
    }
    clearTimeout(queue.get(file));
    queue.set(file, setTimeout(() => { queue.delete(file); chain = chain.then(() => changed(file)); }, 2)); // 存一次盘会触发好几个事件，合并一下
  };
  let watcher: FSWatcher | undefined, poller: NodeJS.Timeout | undefined, fastTicker: NodeJS.Timeout | undefined;
  const fastMtimes = new Map<string, number>();
  syncFastMtimes = () => {
    for (const f of g.mods.keys()) {
      try { fastMtimes.set(f, statSync(f).mtimeMs); } catch {}
    }
  };
  const startPoll = () => {
    if (poller) return;
    if (fastTicker) { clearInterval(fastTicker); fastTicker = undefined; }
    try { watcher?.close(); } catch {}
    watcher = undefined;
    const mtimes = new Map<string, number>();
    const scan = (d: string): string[] => existsSync(d) ? readdirSync(d, { withFileTypes: true }).flatMap(e => e.isDirectory() ? (e.name === 'node_modules' || e.name.startsWith('.') ? [] : scan(join(d, e.name))) : [join(d, e.name)]) : [];
    for (const f of scan(app.dir)) try { mtimes.set(f, statSync(f).mtimeMs); } catch {}
    poller = setInterval(() => {
      for (const f of new Set([...g.mods.keys(), ...(broken ? scan(app.dir) : [])])) {
        try {
          const mt = statSync(f).mtimeMs, prev = mtimes.get(f);
          mtimes.set(f, mt);
          if (prev !== undefined && mt !== prev) schedule(f);
        } catch {}
      }
    }, 20);
  };
  try {
    watcher = watch(app.dir, { recursive: true }, (_, f) => { if (f) schedule(join(app.dir, f.toString())); });
    watcher.on('error', startPoll);
    // 补充对已加载模块的 8ms 轻量 mtime 探针，彻底规避 macOS FSEvents 50~100ms 聚合抖动
    fastTicker = setInterval(() => {
      for (const f of g.mods.keys()) {
        try {
          const st = statSync(f);
          const prev = fastMtimes.get(f);
          if (st.size > 0 && prev !== undefined && st.mtimeMs !== prev) {
            fastMtimes.set(f, st.mtimeMs);
            schedule(f);
          } else if (prev === undefined) {
            fastMtimes.set(f, st.mtimeMs);
          }
        } catch {}
      }
    }, 4);
    fastTicker.unref();
  } catch { startPoll(); }
  let done = false;
  const stop = (code: number) => {
    if (done) return;
    done = true;
    if (poller) clearInterval(poller);
    if (fastTicker) clearInterval(fastTicker);
    try { watcher?.close(); } catch {}
    server.close();
    p.kill();
    rmSync(out, { recursive: true, force: true });
    process.exit(code);
  };
  p.on('error', e => { log(`启动不了宿主：${e.message}`); stop(1); });
  p.on('exit', c => stop(c ?? 0));
  for (const s of ['SIGINT', 'SIGTERM', 'SIGHUP'] as const) process.on(s, () => stop(0));
  if (process.stdin.isTTY && !repl) {
    process.stdin.setRawMode(true).resume().on('data', d => {
      const k = d.toString();
      if (k === 'q' || k === '\x03') stop(0);
      else if (k === 'r') chain = chain.then(() => full('重新加载'));
    });
  }
}
