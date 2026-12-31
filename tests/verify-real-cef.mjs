// 拿真的 CEF 跑一遍 @kuaw-ext/webview-cef。只能在 macOS 上跑，要先取好 CEF：
//   node packages/ext-webview-cef/scripts/fetch-cef.mjs
//   KUAW_CEF_DIR=<它打印的目录> node tests/verify-real-cef.mjs
// 第一次会从 npm 下载 Monaco 编辑器（14 MB，核对摘要后缓存在构建目录）。设 KUAW_VERIFY_OUT=<目录> 会留下截图和指标。
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, readFileSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { dirname, extname, join, normalize } from 'node:path';
import { BUILD_DIR, buildNative } from '../native/scripts/build-native.mjs';
import { buildPhase5Plugin } from '../native/scripts/phase5-exts.mjs';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { check, finish, launch, note, ROOT } from './lib.mjs';

const CEF = process.env.KUAW_CEF_DIR;
if (process.platform !== 'darwin' || !CEF) { console.log('跳过：要在 macOS 上跑，并用 KUAW_CEF_DIR 指向真的 CEF'); process.exit(process.env.KUAW_CEF_DIR ? 1 : 0); }
const W = join(BUILD_DIR, `test/real-cef-${process.pid}`), FIX = join(ROOT, 'tests/fixtures/webview-sidecar'), SHOTS = process.env.KUAW_VERIFY_OUT || W;
for (const d of [W, SHOTS]) mkdirSync(d, { recursive: true });
process.on('exit', () => rmSync(W, { recursive: true, force: true }));
const metrics = {};

// ---------- Monaco ----------
const MONACO = ['0.58.0', 'Lj5hlfT4zdM5GSG9VxTHslWnwibGBvO6d9Mq/+9zmb1CkTZnib4+uAZUKl1zg+tMHRgY2OGax6hHKZNBtldR1g=='], depDir = join(BUILD_DIR, 'test-deps', `monaco-${MONACO[0]}`);
if (!existsSync(join(depDir, 'package/min/vs/loader.js'))) {
  const tgz = join(BUILD_DIR, `test-deps/monaco-${MONACO[0]}.tgz`), tmp = `${depDir}.${process.pid}`;
  mkdirSync(tmp, { recursive: true });
  const good = () => existsSync(tgz) && createHash('sha512').update(readFileSync(tgz)).digest('base64') === MONACO[1];
  if (!good() && spawnSync('curl', ['-fL', '-C', '-', '--retry', '4', '--connect-timeout', '20', '-o', tgz, `https://registry.npmjs.org/monaco-editor/-/monaco-editor-${MONACO[0]}.tgz`], { stdio: 'inherit' }).status !== 0) throw Error('下载 Monaco 失败');
  if (!good()) { rmSync(tgz, { force: true }); throw Error('Monaco 的摘要对不上'); }
  if (spawnSync('tar', ['xzf', tgz, '-C', tmp]).status !== 0) throw Error('解压 Monaco 失败');
  rmSync(depDir, { recursive: true, force: true });
  renameSync(tmp, depDir);
}

// ---------- 结构布局和官方头文件逐字段比对 ----------
const inc = [dirname(CEF), CEF].find(d => existsSync(join(d, 'include/cef_api_hash.h')));
if (inc) {
  const abi = readFileSync(join(ROOT, 'native/ext/webview_cef/cef_abi.h'), 'utf8'), out = ['#define CEF_API_VERSION 14000', ...['cef_api_hash', ...['app', 'client', 'v8', 'render_process_handler', 'resource_request_handler', 'resource_handler', 'devtools_message_observer', 'registration'].map(x => `capi/cef_${x}_capi`)].map(x => `#include "include/${x}.h"`), '#include "cef_abi.h"', '#include <stddef.h>'];
  let n = 0;
  const same = (a, b, what) => { out.push(`_Static_assert(${a} == ${b}, "${what}");`); n++; };
  for (const [, name, body] of abi.matchAll(/struct KCef_(\w+) \{(.*?)\n\}/gs)) {
    if (name === 'main_args' || name === 'window_info') continue; // 这两个三个平台各不相同
    for (const d of body.replace(/\/\/.*/g, '').split(';').map(x => x.trim()).filter(Boolean)) {
      const fn = /\(\*(\w+)\)\(/.exec(d)?.[1];
      for (const f of fn ? [fn] : d.split(',').map(x => x.trim().replace(/.*[\s*]/s, ''))) same(`offsetof(KCef_${name}, ${f})`, `offsetof(cef_${name}_t, ${f})`, `${name}.${f}`);
    }
    same(`sizeof(KCef_${name})`, `sizeof(cef_${name}_t)`, `sizeof ${name}`);
  }
  same('sizeof(KCef_main_args)', 'sizeof(cef_main_args_t)', 'sizeof main_args');
  same('sizeof(KCef_window_info)', 'sizeof(cef_window_info_t)', 'sizeof window_info');
  same('offsetof(KCef_window_info, windowless_rendering_enabled)', 'offsetof(cef_window_info_t, windowless_rendering_enabled)', 'window_info.windowless_rendering_enabled');
  same('offsetof(KCef_window_info, runtime_style)', 'offsetof(cef_window_info_t, runtime_style)', 'window_info.runtime_style');
  writeFileSync(join(W, 'abi.c'), `${out.join('\n')}\n`);
  const r = spawnSync('clang', ['-std=c11', '-fsyntax-only', `-I${inc}`, `-I${join(ROOT, 'native/ext/webview_cef')}`, join(W, 'abi.c')], { encoding: 'utf8' });
  check(`cef_abi.h 的 ${n} 处字段偏移和结构大小与官方头文件一致`, r.status === 0 && n > 500, r.stderr.slice(0, 3000));
} else note(`${CEF} 旁边没有 include/，跳过和官方头文件的比对（用官方原包就有）`);

// ---------- 网页 ----------
const PAGE = `<!doctype html><html><head><meta charset="utf-8"><title>加载中</title><style>
html,body{margin:0;height:100%;font:13px system-ui}
#app{display:grid;grid-template-columns:180px 1fr 220px;grid-template-rows:32px 1fr;height:100%}
#bar{grid-column:1/-1;display:flex;align-items:center;justify-content:space-between;background:#1f2937;color:#fff;padding:0 10px}
#side{background:#f3f4f6;display:flex;flex-direction:column;gap:4px;padding:8px}#ed{min-width:0}#art{background:#111827}canvas{display:block}
</style></head><body><div id="app"><div id="bar"><b>工作台</b><span id="st">…</span></div><div id="side"><i>a.ts</i><i>b.ts</i></div><div id="ed"></div><div id="art"><canvas id="c2" width="220" height="120"></canvas><canvas id="gl" width="220" height="160"></canvas></div></div>
<script src="/monaco/vs/loader.js"></script><script>
var R=window.R={};var log=window.log=[];['keydown','beforeinput','input','compositionstart','compositionend','textupdate','focusin'].forEach(function(t){document.addEventListener(t,function(e){log.push(t+':'+(e.key||e.data||e.target.className||''))},true)});
var g=c2.getContext('2d');g.fillStyle='#ff8800';g.fillRect(0,0,220,120);g.fillStyle='#fff';g.font='20px sans-serif';g.fillText('Canvas 中文',20,60);R.canvas2d=Array.from(g.getImageData(3,3,1,1).data);
var gl=document.getElementById('gl').getContext('webgl2',{preserveDrawingBuffer:true});
if(gl){var S=function(t,s){var x=gl.createShader(t);gl.shaderSource(x,s);gl.compileShader(x);return x},p=gl.createProgram();
gl.attachShader(p,S(gl.VERTEX_SHADER,'#version 300 es\\nin vec2 a;void main(){gl_Position=vec4(a,0.,1.);}'));gl.attachShader(p,S(gl.FRAGMENT_SHADER,'#version 300 es\\nprecision mediump float;out vec4 o;void main(){o=vec4(0.,.6,1.,1.);}'));gl.linkProgram(p);gl.useProgram(p);
gl.bindBuffer(gl.ARRAY_BUFFER,gl.createBuffer());gl.bufferData(gl.ARRAY_BUFFER,new Float32Array([-1,-1,1,-1,0,1]),gl.STATIC_DRAW);gl.enableVertexAttribArray(0);gl.vertexAttribPointer(0,2,gl.FLOAT,false,0,0);
gl.clearColor(0,0,0,1);gl.clear(gl.COLOR_BUFFER_BIT);gl.drawArrays(gl.TRIANGLES,0,3);var px=new Uint8Array(4);gl.readPixels(110,60,1,1,gl.RGBA,gl.UNSIGNED_BYTE,px);R.webgl=Array.from(px);var di=gl.getExtension('WEBGL_debug_renderer_info');R.renderer=di?gl.getParameter(di.UNMASKED_RENDERER_WEBGL):''}
var bx=function(e){var r=e.getBoundingClientRect();return [r.x,r.y,r.width,r.height]};R.layout={side:bx(side),ed:bx(ed),art:bx(art),bar:bx(bar),w:innerWidth,h:innerHeight,dpr:devicePixelRatio};
require.config({paths:{vs:'/monaco/vs'}});
require(['vs/editor/editor.main'],function(){
var lines=['// 真的 Monaco'];for(var i=0;i<20000;i++)lines.push('export const value'+i+': number = compute('+i+', "中文 '+i+'");');
var t0=performance.now();window.ed1=monaco.editor.create(ed,{value:lines.join('\\n'),language:'typescript',automaticLayout:true,theme:'vs-dark',minimap:{enabled:true}});R.createMs=performance.now()-t0;R.lineCount=ed1.getModel().getLineCount();
var n=0,iv=setInterval(function(){n++;var kinds=new Set();document.querySelectorAll('.view-line span[class^=mtk]').forEach(function(e){kinds.add(e.className)});
if(kinds.size>2||n>300){clearInterval(iv);R.tokenKinds=kinds.size;R.viewLines=document.querySelectorAll('.view-line').length;document.title='Monaco 就绪';kuaw.postMessage('monaco-ready')}},20);
});
window.scrollTest=function(){(function(ok){var n=0,t=performance.now(),worst=0,last=t;(function f(now){if(now-last>worst)worst=now-last;last=now;ed1.setScrollTop(n*400);if(++n<60)requestAnimationFrame(f);else ok({fps:+(60000/(performance.now()-t)).toFixed(1),worst:+worst.toFixed(1),top:ed1.getVisibleRanges()[0].startLineNumber})})(t)})(function(v){window.scrolled=v})};
window.got=0;window.bad=0;kuaw.onMessage(function(s){if(s[0]!=='#')return;if(+s.slice(1)!==got)bad++;got++;kuaw.postMessage(s)});
</script></body></html>`;
const TYPES = { '.js': 'text/javascript', '.css': 'text/css', '.html': 'text/html; charset=utf-8', '.ttf': 'font/ttf' }, web = join(depDir, 'package/min');
const srv = createServer((q, r) => {
  const u = q.url.split('?')[0], file = u.startsWith('/monaco/') ? join(web, normalize(u.slice(8))) : '';
  if (file.startsWith(web) && existsSync(file)) { r.writeHead(200, { 'content-type': TYPES[extname(file)] ?? 'application/octet-stream' }); return r.end(readFileSync(file)); }
  if (u === '/app') { r.writeHead(200, { 'content-type': TYPES['.html'] }); return r.end(PAGE); }
  if (/^\/(one|two|blue\d)$/.test(u)) { r.writeHead(200, { 'content-type': TYPES['.html'] }); return r.end(`<!doctype html><title>页面 ${u.slice(1)}</title><body style="background:#0000ff"><script>kuaw.postMessage('opened '+location.href)</script>`); }
  r.writeHead(404); r.end();
});
await new Promise(ok => srv.listen(0, '127.0.0.1', ok));
const base = `http://127.0.0.1:${srv.address().port}`;

// ---------- 应用 ----------
const mk = async (name, src) => { const f = join(W, `${name}.ts`), o = join(W, `${name}.mjs`); writeFileSync(f, src); await bundleApp({ dir: ROOT, name: `real-${name}`, entry: f }, o); return o; };
const DESK = `import { defineComponent, h, onMounted, ref } from 'vue';
import { callExtension, createApp, Dialog, Text, View, WebView, webview } from '@kuaw/vue';
declare const kuaw: any;
const out = kuaw.getEnv('KUAW_M32_OUT'), sleep = (n: number) => new Promise(r => setTimeout(r, n));
createApp(defineComponent({ setup() {
  const wv = ref<any>(null), step = ref('BOOT'), open = ref(false), r: any = {}, errs: string[] = [];
  let ready = false, echo = 0, wrong = 0;
  const hand = async (n: string) => { step.value = 'STEP:' + n; while (!kuaw.readFile(out + '.' + n)) await sleep(10); };
  onMounted(async () => { try {
    const t0 = Date.now();
    while (!ready) { await sleep(5); if (Date.now() - t0 > 40000) throw Error('Monaco 没起来 ' + errs.join('|')); }
    r.readyMs = Date.now() - t0; r.page = await wv.value.evaluateJavaScript('window.R'); await wv.value.evaluateJavaScript('(scrollTest(),1)'); while (!(r.scroll = await wv.value.evaluateJavaScript('window.scrolled||null'))) await sleep(20);
    await wv.value.evaluateJavaScript('(ed1.setScrollTop(0),ed1.setPosition({lineNumber:1,column:1}),1)');
    await hand('focus'); for (let i = 0; i < 300 && !(await wv.value.evaluateJavaScript('ed1.hasTextFocus()')); i++) await sleep(10); // 点击要先经过 Chromium 异步的命中测试，焦点到位之前打的字没有去处
    await hand('type'); for (let i = 0; i < 100 && !(await wv.value.evaluateJavaScript('ed1.getModel().getLineContent(1)')).startsWith('你好泥ab/'); i++) await sleep(10); r.line1 = await wv.value.evaluateJavaScript('ed1.getModel().getLineContent(1)'); r.focused = await wv.value.evaluateJavaScript('ed1.hasTextFocus()'); r.log = await wv.value.evaluateJavaScript('[log,document.activeElement.className,ed1.getOption(monaco.editor.EditorOption.effectiveEditContext)]');
    const N = 3000, t1 = Date.now(); for (let i = 0; i < N; i++) void wv.value.postMessage('#' + i);
    while (echo < N && Date.now() - t1 < 20000) await sleep(5);
    r.flood = { n: echo, wrong, ms: Date.now() - t1, page: await wv.value.evaluateJavaScript('[got,bad]') };
    open.value = true; await sleep(150); await hand('dialog'); open.value = false;
    r.cef = JSON.parse((await callExtension('webview_cef', 'info')).text); r.info = webview.info(); step.value = 'DONE';
  } catch (e: any) { r.fatal = String(e?.message ?? e); step.value = 'FATAL'; } kuaw.writeFile(out, JSON.stringify(r), false); });
  return () => h(View, { class: 'col grow p-12 gap-8' }, () => [h(Text, null, () => step.value),
    h(WebView, { ref: wv, class: 'grow', url: '${base}/app', onMessage: (d: string) => { if (d === 'monaco-ready') ready = true; else if (d[0] === '#') { if (+d.slice(1) !== echo) wrong++; echo++; } }, onError: (e: any) => errs.push(e.error) } as any),
    h(Dialog, { open: open.value, 'onUpdate:open': (v: boolean) => (open.value = v), title: '盖在 Monaco 上面', width: 360, transition: false } as any, () => h(Text, null, () => '弹窗内容'))]);
} })).mount();\n`;
const [deskJs, benchJs] = await Promise.all([mk('desk', DESK), mk('bench', `import { createApp } from '@kuaw/vue';\nimport Bench from ${JSON.stringify(join(FIX, 'Bench.vue'))};\ncreateApp(Bench).mount();\n`)]);
// 官方的 libcef 没法放进开着 ASan 的进程：它自带内存分配器，和 ASan 抢着替换 malloc，一加载就断言退出。内存错误由 m32 用模拟内核查，这里查行为
const host = (name, js) => buildNative({ target: 'macos', kind: 'app', test: true, exts: ['webview'], dynamicExt: true, bundle: js, out: join(W, name) }).then(x => x.out);
const [desk, benchBin, plug] = await Promise.all([host('desk', deskJs), host('bench', benchJs), buildPhase5Plugin({ plugin: 'webview_cef' })]);
async function drive(bin, tag, env, act) {
  const out = join(W, `${tag}.json`), t0 = performance.now(), p = launch(bin, [], { KUAW_CEF_DIR: CEF, KUAW_CEF_LOG: '1', KUAW_M32_OUT: out, KUAW_M32_URL: base, ...env });
  await p.cmd('start');
  for (const end = Date.now() + 80000; Date.now() < end && p.exited === undefined;) {
    const s = (await p.cmd('dump')).text?.find(x => /^(STEP|DONE|FATAL)/.test(x));
    if (s === 'DONE' || s === 'FATAL') break;
    if (s) { const n = s.slice(5), sf = await p.cmd('kindbox 9 0'); await act(p, n, sf); writeFileSync(`${out}.${n}`, '1'); while (p.exited === undefined && (await p.text()).includes(s)) await p.cmd('wait 10'); }
    await p.cmd('wait 15');
  }
  await p.cmd('wait 50');
  const kids = pid => spawnSync('ps', ['-Ao', 'pid=,ppid=,rss='], { encoding: 'utf8' }).stdout.trim().split('\n').map(l => l.trim().split(/\s+/).map(Number)).reduce((a, x, _, all) => { if (x[0] === pid || x[1] === pid || all.some(y => y[0] === x[1] && y[1] === pid)) a.push(x[2] / 1024); return a; }, []);
  const mem = kids(p.p.pid), tq = performance.now(), code = await p.quit();
  return { sig: p.p.signalCode, r: existsSync(out) ? JSON.parse(readFileSync(out, 'utf8')) : {}, code, err: p.err, procs: mem.length, mb: Math.round(mem.reduce((a, b) => a + b, 0)), quitMs: Math.round(performance.now() - tq), totalMs: Math.round(performance.now() - t0) };
}

// ---------- 1. 工作台：Monaco + Grid/Flex + Worker + Canvas + WebGL ----------
const seen = {};
const d = await drive(desk, 'desk', { KUAW_EXT_LIBS: plug.out }, async (p, n, sf) => {
  const x = sf.x + 180 + 120, y = sf.y + 32 + 10;
  if (n === 'focus') { await p.cmd(`mousedown ${x} ${y}`); await p.cmd(`mouseup ${x} ${y}`); return; }
  if (n === 'type') { for (const c of ['key Home', 'type 你好', 'mark ni', 'type 泥', 'type abc', 'key Backspace', 'wait 60']) await p.cmd(c); }
  else { seen.dialog = await p.cmd('colorhits 440 300 60 10 ffffff'); }
  await p.cmd(`shot ${join(SHOTS, `real-cef-${n}.png`)}`);
  if (n === 'type') seen.orange = await p.cmd(`colorhits ${sf.x + sf.w - 200} ${sf.y + 34} 60 12 ff8800`), seen.gl = await p.cmd(`colorhits ${sf.x + sf.w - 118} ${sf.y + 32 + 120 + 100} 16 30 0099ff 40`);
});
const r = d.r, pg = r.page ?? {}, L = pg.layout ?? {};
Object.assign(metrics, { firstReadyMs: r.readyMs, monacoCreateMs: Math.round(pg.createMs), scroll: r.scroll, flood3000: r.flood?.ms, processes: d.procs, memoryMB: d.mb, quitMs: d.quitMs, renderer: pg.renderer, sandbox: r.cef?.sandbox });
check('真 CEF 起来了，不写 backend 就自动用它，正常退出', d.code === 0 && !r.fatal && r.info?.backend === 'cef' && r.cef?.started, [d.code, r.fatal, d.err.slice(-3000)]);
check(`Monaco ${MONACO[0]} 打开 2 万行 TypeScript，分词上色（Worker 正常），滚动 60 帧`, r.page && pg.lineCount === 20001 && pg.tokenKinds > 2 && pg.viewLines > 10 && r.scroll?.top > 1000, [pg, r.scroll]);
check('CSS Grid 和 Flex 排版尺寸正确，按屏幕缩放渲染', L.side?.[2] === 180 && L.art?.[2] === 220 && Math.abs(L.ed?.[2] - (L.w - 400)) < 1 && L.bar?.[3] === 32 && L.dpr >= 1, L);
check('Canvas 2D 和 WebGL2 画出来的颜色对，也真的显示在界面上', String(pg.canvas2d) === '255,136,0,255' && pg.webgl?.[2] > 240 && seen.orange?.hits === seen.orange?.total && seen.gl?.hits > 0, [pg.canvas2d, pg.webgl, seen, pg.renderer]);
check('在 Monaco 里打字：中文上屏、拼音组词、英文、退格', r.focused && r.line1?.startsWith('你好泥ab//'), [r.line1, r.focused, r.log]);
check(`来回各 3000 条消息，不丢不乱（${r.flood?.ms} ms）`, r.flood?.n === 3000 && r.flood.wrong === 0 && String(r.flood.page) === '3000,0', r.flood);
check('弹窗盖在 Monaco 上面', seen.dialog?.hits > 0 && seen.dialog.hits === seen.dialog.total, seen.dialog);

// ---------- 2. m32 那份业务页面，跑在真 CEF 上 ----------
const b = await drive(benchBin, 'bench', { KUAW_EXT_LIBS: plug.out, KUAW_M32_BACKENDS: 'cef', KUAW_M32_BAD: 'http://127.0.0.1:1/fail', KUAW_M32_LEAVE: '1' }, async () => {}), c = b.r.cef ?? {};
check('和模拟内核跑的是同一份业务页面，换成真 CEF 也全程跑通；退出时还开着两个网页，正常收尾', b.code === 0 && !b.r.fatal, [b.code, b.sig, b.r.fatal, b.err.slice(-3000)]);
const want = {
  初始脚本: c.ready?.init === '预注入', UA: c.ready?.ua === 'KuawM32/1.0', 返回值: c.value?.s === '引号"换行\n🚀', 异常: c.thrown?.includes('boom-中文'), 消息: c.roundTrip?.ordered && c.roundTrip.n === 200,
  裁剪: c.scrolled?.visible && c.scrolled.clipH === 300, 遮挡: c.covered?.occludedByModal && !c.covered.visible, 打开: c.two?.title === '页面 two', 后退: c.back?.url.endsWith('/one') && c.back.canGoForward,
  前进: c.forward?.title === '页面 two', 自己跳转: c.jumped?.title === '页面 one', baseUrl: c.based?.[1]?.endsWith('/docs/'), 错误事件: c.error?.includes('/fail'), 多实例: c.many === 4, 销毁时的脚本: Boolean(c.pending) && c.pending !== 'HANG',
};
check('真 CEF：初始脚本、UA、返回值、异常、200 条消息、裁剪、遮挡、历史、baseUrl、错误事件都符合约定', Object.values(want).every(Boolean), [Object.keys(want).filter(k => !want[k]), c]);
metrics.benchQuitMs = b.quitMs;
for (const [k, v] of [d, b].entries()) metrics[`shutdown${k}`] = /关网页.*/.exec(v.err)?.[0];
check('没有往外连：setHtml 的假网址不会被拿去走代理、发 TLS 请求', !/handshake failed/.test(d.err + b.err), (d.err + b.err).slice(-1500));
note(`指标：${JSON.stringify(metrics)}`);
if (SHOTS !== W) writeFileSync(join(SHOTS, 'metrics.json'), `${JSON.stringify(metrics, null, 2)}\n`);
srv.close();
finish();
