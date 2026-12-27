// 真断点测试：跑 kuaw dev，用浏览器同款协议（CDP）连进业务进程，在 .vue 的 <script setup>、<template>、.tsx 三处各下一个断点，
// 停住时拖窗口、打字、滚表格，看界面卡不卡。做的事和 VS Code 一样：拿源码行号，查 sourcemap，换算成编译后的位置。
import { readFileSync } from 'node:fs';
import { SourceMap } from 'node:module';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { check, copyApp, devApp, finish, host, note } from './lib.mjs';
const bin = await host('host'), a = copyApp('dbg'), h = await devApp(a.dir, bin), c = h.cmd, busy = +process.argv[2] || 4000;
const url = (await h.until(/ws:\/\/\S+/))[0]; await h.until(/界面就绪/); await c('wait 200');
const ws = new WebSocket(url); await new Promise((r, j) => { ws.onopen = r; ws.onerror = () => j(Error('连不上调试端口')); });
let seq = 0; const pend = new Map(), scripts = [], waits = [];
ws.onmessage = e => { const m = JSON.parse(e.data); if (m.id) { const [r, j] = pend.get(m.id); pend.delete(m.id); m.error ? j(Error(m.error.message)) : r(m.result); } else { if (m.method === 'Debugger.scriptParsed') scripts.push(m.params); const i = waits.findIndex(w => w[0] === m.method); if (i >= 0) waits.splice(i, 1)[0][1](m.params); } };
const cdp = (method, params = {}) => new Promise((r, j) => { pend.set(++seq, [r, j]); ws.send(JSON.stringify({ id: seq, method, params })); });
const event = (name, ms = 5000) => new Promise((r, j) => { const t = setTimeout(() => j(Error(`${ms} ms 内没等到 ${name}`)), ms); waits.push([name, p => { clearTimeout(t); r(p); }]); });
await cdp('Runtime.enable'); await cdp('Debugger.enable');
const maps = scripts.filter(s => s.sourceMapURL && s.url.includes('/src/')).map(s => { const f = fileURLToPath(s.url), m = JSON.parse(readFileSync(join(dirname(f), decodeURIComponent(s.sourceMapURL)), 'utf8')); return { s, gen: readFileSync(f, 'utf8').split('\n'), map: new SourceMap(m) }; });
check('调试器看得到业务脚本和 sourcemap', maps.length >= 5, scripts.map(s => s.url).slice(-4));
function locate(file, text) { // 源码里含有 text 的那一行 → 编译后的位置
  const line = a.read(file).split('\n').findIndex(l => l.includes(text)), base = file.split('/').at(-1); if (line < 0) throw Error(`${file} 里没有 ${text}`);
  for (const { s, gen, map } of maps) for (let l = 0; l < gen.length; l++) for (let k = 0; k < gen[l].length; k++) { const e = map.findEntry(l, k); if (e.generatedLine === l && e.generatedColumn === k && e.originalSource?.endsWith(`/${base}`) && e.originalLine === line) return { line, url: s.url, at: { lineNumber: l, columnNumber: k } }; }
}
const back = f => { const m = maps.find(x => x.s.scriptId === f.location.scriptId), e = m?.map.findEntry(f.location.lineNumber, f.location.columnNumber); return { file: e?.originalSource?.split('/').at(-1), line: e?.originalLine }; };
async function bp(file, text, act) {
  const p = locate(file, text); if (!p) { check(`${file} "${text}" 能映射到编译产物`, false); return null; }
  const b = await cdp('Debugger.setBreakpointByUrl', { url: p.url, ...p.at }), hit = event('Debugger.paused'), t = performance.now(); await act(); const e = await hit, took = performance.now() - t, w = back(e.callFrames[0]);
  check(`断点命中 ${file}:${p.line + 1}（${took.toFixed(0)} ms）`, w.line === p.line && file.endsWith(w.file), w);
  return { top: e.callFrames[0], off: () => cdp('Debugger.removeBreakpoint', { breakpointId: b.breakpointId }) };
}
const read = async (f, e) => (await cdp('Debugger.evaluateOnCallFrame', { callFrameId: f.callFrameId, expression: e, returnByValue: true })).result.value;
let p = await bp('src/App.vue', 'paused.value = !before', () => c('clickasync 暂停'));
const v = { before: await read(p.top, 'before'), paused: await read(p.top, 'paused.value') }; check(`读得到局部变量和 ref ${JSON.stringify(v)}`, v.before === false && v.paused === false, v);
const idle = await c('gap 500'), g = await c(`gap ${busy} busy`), gapLimit = Math.min(120, Math.round(Math.max(50, idle.maxGap + 45)));
check(`断点停住 ${busy / 1000} 秒，期间改了 ${g.resizes} 次窗口大小：主线程最长间隔 ${g.maxGap.toFixed(1)} ms < ${gapLimit}（空闲基线 ${idle.maxGap.toFixed(1)}）`, g.maxGap < gapLimit && g.resizes > 50, { ...g, idleGap: idle.maxGap, gapLimit });
const s = await c('scroll 260 100'); check(`断点停住时快甩表格：白屏 ${s.worstBlank} 行，每步最长 ${s.max.toFixed(1)} ms`, s.worstBlank === 0, s);
const spA = await c('kindbox 6 0'); await c(`drag ${spA.x + spA.split + 2} ${spA.y + 80} ${spA.x + spA.split - 60} ${spA.y + 80} 5`); const spB = await c('kindbox 6 0');
check('断点停住 JS 进程期间拖拽 Split 分隔条：C 主线程照样实时跟手改变分栏宽度', Math.abs(spB.split - (spA.split - 60)) < 3, [spA.split, spB.split]);
const tbA = await c('kindbox 4 0'); await c(`drag ${tbA.x + tbA.w - 4} ${tbA.ty + 8} ${tbA.x + tbA.w - 4} ${tbA.y + tbA.h - 12} 5`); const tbB = await c('kindbox 4 0');
check('断点停住 JS 进程期间按住滚动条滑块拖拽：C 主线程实时滚到底部零白屏', tbB.scroll > tbA.scroll + 5000, [tbA.scroll, tbB.scroll]);
await c('mark ni hao'); await c('type 图片'); check('断点停住时输入框照常打字', (await c('field')).value === '图片'); let d = await h.text(); check('业务没跑，界面保持原样', d.includes('暂停') && d.includes('已匹配 20000 / 共 20000 条'), d.slice(0, 8));
const next = event('Debugger.paused'); await cdp('Debugger.stepOver'); const q = await next; check('单步走一行，变量变了', (await read(q.callFrames[0], 'paused.value')) === true); await p.off(); await cdp('Debugger.resume'); await c('wait 300');
d = await h.text(); check('放行后：按钮、过滤都补上，事件一个没丢', d.includes('继续') && d.includes('已匹配 6666 / 共 20000 条') && (await c('use')).dropped === 0, d.slice(0, 10));
p = await bp('src/App.vue', "paused ? '继续' : '暂停'", () => c('clickasync 继续')); if (p) { await p.off(); await cdp('Debugger.resume'); await c('wait 100'); }
p = await bp('src/SummaryBar.tsx', 'const percent =', () => c('clickasync 暂停')); if (p) { check('.tsx 里读得到 props', (await read(p.top, 'props.total')) === 20000); await p.off(); await cdp('Debugger.resume'); await c('wait 100'); }
p = await bp('src/App.vue', 'paused.value = !before', () => c('clickasync 继续')); ws.close(); await c('wait 300'); d = await h.text(); check('停在断点时直接关掉调试器：业务自动继续', d.includes('暂停'), d.slice(0, 6));
note('这里用 CDP 直连代替 VS Code；.vscode/launch.json 本身没有在 VS Code 里点过'); await h.quit(); finish();
