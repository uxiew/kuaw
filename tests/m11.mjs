// M11（v2.1 第二阶段）验收：内联富文本 <RichText> / <Span>、搜索和语法着色、等宽字体。
// 分段的字节区间、颜色、测量在无头宿主里看，同一套再在 ASan + UBSan 下跑一遍；画得对不对只有真窗口知道，在 macOS 宿主上数像素。
import { writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { encodeRichSpans, highlightCode, highlightMatches, spanRangesToRaw } from '../packages/runtime/src/rich.ts';
import { BUILD_DIR, check, finish, host, launch, note, ROOT, TMP } from './lib.mjs';

const FIX = join(ROOT, 'tests/fixtures/m11'), id = process.pid;
const hl = join(BUILD_DIR, 'bin', `m11-hl-${id}`), hlSan = join(BUILD_DIR, 'bin', `m11-hl-asan-${id}`);
const [mac] = await Promise.all([host('app'), buildNative({ kind: 'headless', out: hl }), buildNative({ kind: 'headless', sanitize: true, out: hlSan })]);
const entry = join(TMP, `m11-${id}.ts`);
writeFileSync(entry, `import { createApp } from '@kuaw/vue';\nimport A from ${JSON.stringify(join(FIX, 'Rich.vue'))};\ncreateApp(A).mount();`);
const js = (await bundleApp({ dir: FIX, entry, name: 'm11' }, join(TMP, `m11-${id}.mjs`))).outfile;

const MIX = '🚀 状态 OK：延迟 12ms 🎉', u8 = s => Buffer.byteLength(s);
/** 分段按字节切出来的文字，和从原文里按同一段字节切的一致，而且没有切坏的字 */
const exact = n => n.ok && n.spans.length > 0 && n.spans.every(s => Buffer.from(n.text).subarray(s.start, s.start + s.len).toString() === s.text && !s.text.includes('\ufffd'));
const pick = (n, t) => n.spans.find(s => s.text === t);

async function open(bin) {
  const h = launch(bin, [js, '--size', '900x700']), c = h.cmd;
  await c('start'); await c('wait 20');
  h.idle = async ok => { for (let i = 0; i < 4000; i++) { const v = await ok(); if (v) return v; await new Promise(r => setTimeout(r, 5)); } return ok(); };
  h.spans = t => c(`spans ${t}`);
  return h;
}
const suite = async (tag, bin) => {
  const h = await open(bin), c = h.cmd;
  { // 1. <Span> 不占原生节点
    const d0 = await c('dump');
    await c('click 二十段');
    const n = await h.idle(async () => { const x = await h.spans('段外1内1'); return x.ok && x; }), d1 = await c('dump');
    check(`20 个 <Span>（两层嵌套）只多 1 个原生节点${tag}`, d1.live - d0.live === 1 && n.spans.length === 20 && exact(n), [d1.live - d0.live, n.spans?.length]);
    const inner = pick(n, '内2'), outer = pick(n, '外2'), odd = pick(n, '内1');
    check(`嵌套：里层继承外层的加粗，再叠上自己的颜色和等宽${tag}`, inner.bold && inner.mono && inner.fg === '2563ebff' && outer.bold && !outer.mono && !odd.bold && odd.mono, [inner, outer, odd]);
    await c('click 二十段');
    check(`收起来节点数回到原位${tag}`, await h.idle(async () => (await c('dump')).live === d0.live), d0.live);
  }
  { // 2. 中英 Emoji 混排的字节区间
    const a = await h.spans(MIX), other = await h.spans(`数据 ${MIX}`);
    check(`声明式 <Span>：中英 Emoji 混排，字节区间和切片分毫不差${tag}`, exact(a) && a.spans.map(s => s.text).join('|') === '状态 |OK|12ms' && pick(a, 'OK').start === u8('🚀 状态 ') && pick(a, 'OK').bold && pick(a, 'OK').fg === 'ef4444ff' && pick(a, '12ms').mono && pick(a, '12ms').bg === 'fde047ff', a.spans);
    check(`数据驱动 :text + :spans：按 JS 下标给的区间换算成字节，落在 Emoji 中间的起点不会把它劈开${tag}`, exact(other) && other.spans.map(s => s.text).join('|') === '🚀|状态|12ms' && pick(other, '🚀').len === 4 && pick(other, '状态').start === u8('数据 🚀 ') && pick(other, '12ms').start === u8('数据 🚀 状态 OK：延迟 '), other.spans);
    const btn = await h.spans('按钮加粗');
    check(`<Button> 里也能写 <Span>${tag}`, btn.kind === 2 && exact(btn) && pick(btn, '加粗').bold && pick(btn, '加粗').fg === 'ef4444ff', btn.spans);
  }
  { // 3. 搜索框驱动高亮；语法着色
    await c('focus 0'); await c('type ERROR 超时');
    const n = await h.idle(async () => { const x = await h.spans('2026-12-25 ERROR 网关超时'); return x.spans?.length === 4 && x; });
    check(`搜索框边打边高亮：不分大小写、多个词，'İ' 后面的命中不错位${tag}`, n && exact(n) && n.spans.map(s => s.text).join('|') === 'ERROR|超时|error|Error' && n.spans.every(s => s.bold && s.bg === 'facc1544'), n?.spans);
    await c('clear');
    check(`搜索词清空：分段全部撤掉${tag}`, await h.idle(async () => (await h.spans('2026-12-25 ERROR 网关超时')).spans.length === 0));
    await c('blur');
    const j = await h.spans('{"ok":true'), key = pick(j, '"延迟"'), num = pick(j, '12.5');
    check(`highlightCode：JSON 在等宽文字上着色，键、数字、转义字符串各归各${tag}`, exact(j) && j.mono && key.bold && key.fg === '2563ebff' && key.mono && num.fg === 'd97706ff' && !num.bold && !!pick(j, '"a\\"b"') && pick(j, 'true').bold && pick(j, 'null').bold, j.spans);
    await c('click 看 HTTP');
    const p = await h.idle(async () => { const x = await h.spans('POST /v1/items'); return x.ok && x.spans.length && x; });
    check(`highlightCode：HTTP 的方法、路径、头、JSON 正文都着色${tag}`, exact(p) && ['POST', '/v1/items', 'Content-Type', 'application/json', '"id"', '7'].every(t => pick(p, t)), p.spans?.map(s => s.text));
  }
  { // 4. 换主题：不重发分段，颜色当场就换
    const a = await h.spans('主题 跟随常规'), x = pick(a, '跟随');
    await c('click 深色');
    const b = await h.idle(async () => { const n = await h.spans('主题 跟随常规'); return n.fg === 'f1f5f9ff' && n; }), y = pick(b, '跟随');
    check(`token 着色的分段跟着 setTheme 换色，分段表原样没动${tag}`, x.fg === '2563ebff' && x.bg === 'f1f5f9ff' && y.fg === '60a5faff' && y.bg === '334155ff' && ['sid', 'mask', 'start', 'len'].every(k => x[k] === y[k]), [x, y]);
    check(`粗体外层里 :bold="false" 变回常规${tag}`, a.bold && x.bold && pick(a, '常规').bold === false, a.spans);
    await c('click 浅色');
    await h.idle(async () => (await h.spans('主题 跟随常规')).fg === '0f172aff');
  }
  { // 5. 反复开关、增删
    const base = await c('dump');
    for (let i = 0; i < 200; i++) await c(i % 3 ? 'clickasync 增删' : 'clickasync 分段开关');
    await c('wait 60');
    const mid = await c('dump');
    for (let i = 0; i < 200; i++) await c(i % 3 ? 'clickasync 增删' : 'clickasync 分段开关');
    await c('wait 60');
    const end = await c('dump'), n = await h.spans('压力');
    check(`分段开关、增删 200 次再 200 次：节点数、样式编号都不涨，0 帧被拒收${tag}`, mid.live === base.live && end.live === base.live && end.styles === mid.styles && end.styles - base.styles <= 12 && !end.rejects && !h.err, { live: [base.live, mid.live, end.live], styles: [base.styles, mid.styles, end.styles], rejects: end.rejects, err: h.err });
    check(`折腾完分段还是对的${tag}`, n.ok && (!n.spans.length || exact(n)), n);
  }
  { // 6. 样式编号紧张时，同一段文字里的几种新颜色不能互相顶掉
    await c('click 挤满样式');
    const n = await h.idle(async () => { const x = await h.spans('甲乙丙丁'); return x.ok && x.spans.length && x; }), d = await c('dump');
    check(`1200 种样式在用时，4 种新颜色各是各的${tag}`, d.styles > 1024 && n.spans?.map(s => s.fg).join() === 'a0b0c0ff,a0b0c1ff,a0b0c2ff,a0b0c3ff' && !d.rejects, [d.styles, n.spans]);
  }
  await h.quit();
  check(`没有报错${tag}`, h.exited === 0 && !h.err, [h.exited, h.err]);
};

/** 真窗口：画得对不对，数像素 */
async function window_() {
  const h = await open(mac), c = h.cmd, hits = async (n, y0, y1, color, tol = 24) => (await c(`colorhits ${n.bx} ${n.by + n.h * y0} ${n.w} ${n.h * (y1 - y0)} ${color} ${tol}`)).hits;
  const red = await c('node 红字 ████'), wrap = await c('node 延迟偏高请检查上游网关'), cut = await c('node 截断延迟偏高请检查上游网关');
  const r = await hits(red, 0, 1, 'ef4444'), stray = await hits(wrap, 0, 1, 'ef4444');
  check('真窗口：<Span color="#ef4444"> 画出了红字，别处没有', r > 20 && stray === 0, [r, stray]);
  const top = await hits(wrap, 0, 0.5, 'fde047'), bot = await hits(wrap, 0.5, 1, 'fde047'), lines = Math.round(wrap.want / wrap.line);
  check('真窗口：折成两行的底色，两行都铺上了', lines === 2 && top > 50 && bot > 50, { lines, top, bot });
  const cutHits = await hits(cut, 0, 1, 'fde047');
  const tail = (await c(`colorhits ${cut.bx + cut.w - 11} ${cut.by} 11 ${cut.h} fde047 24`)).hits; // 省略号就在最右边这 11 个像素里
  check('真窗口：截断的那行，底色铺到省略号前面为止', cutHits > 50 && tail === 0, { cutHits, tail });
  const [mi, mm, si, sm] = await Promise.all(['iiiiiiii', 'mmmmmmmm', 'iiiiiiiI', 'mmmmmmmM'].map(t => c(`node ${t}`)));
  check('真窗口：等宽字体下 i 和 m 一样宽，常规字体差得远', Math.abs(mi.natural - mm.natural) <= 1 && sm.natural > si.natural * 1.8, [mi.natural, mm.natural, si.natural, sm.natural]);
  // 等宽输入框：点进去之前自己画，点进去之后系统控件画，字要落在同一个地方
  await c('focus 0'); await c('type mmiimm'); await c('blur'); await c('wait 60');
  const box = await c('kindbox 3'), ink = async () => { const a = []; for (let x = 0; x < 80; x += 4) a.push((await c(`colorhits ${box.x + x} ${box.y + 2} 4 ${box.h - 4} 0f172a 90`)).hits); return a; };
  const own = await ink();
  await c('focus 0'); await c('wait 60');
  const sys = await ink(), last = a => a.reduce((m, v, i) => (v ? i : m), -1), sum = a => a.reduce((s, v) => s + v, 0);
  // 光标在最后一个字后面，会多出一条
  check('真窗口：等宽输入框获焦前后，字的位置不跳', sum(own) > 30 && own.slice(0, last(own)).every((v, i) => Math.abs(v - sys[i]) <= Math.max(6, v * 0.35)), { own, sys });
  await c('clear'); await c('blur');
  await c('clickasync 半透明'); await c('wait 200'); // 黄 #fde047 叠一半在 #f8fafc 上
  const half = await hits(wrap, 0, 1, 'fbeda2', 8), full = await hits(wrap, 0, 1, 'fde047', 12);
  check('真窗口：节点半透明时，分段的底色跟着变淡', half > 100 && full === 0, { half, full });
  await c('click 深色'); await c('wait 60');
  const dark = await c('node 主题 跟随常规'), acc = await hits(dark, 0, 1, '60a5fa', 40), ctl = await hits(dark, 0, 1, '334155', 12);
  check('真窗口：换成深色主题，分段的字和底色跟着换', acc > 5 && ctl > 50, { acc, ctl });
  const d = await c('dump');
  await h.quit();
  check('真窗口：没有拒收、没有报错', !d.rejects && !h.err, [d.rejects, h.err]);
  note(`macOS 真窗口：红字 ${r} 像素，折行底色 ${top} + ${bot} 像素，等宽 i / m 宽 ${mi.natural} / ${mm.natural}，常规 ${si.natural} / ${sm.natural}`);
}

{ // 纯函数：不用开宿主
  const cut = (t, r) => r.map(s => t.slice(s.start, s.end)), T = 'abcABC xyz';
  check('highlightMatches：重叠、相接的命中合成一段', cut(T, highlightMatches(T, ['abc', 'cab', 'bca'])).join('|') === 'abcABC', highlightMatches(T, ['abc', 'cab', 'bca']));
  check('highlightMatches：空词、空数组、空文字都返回空', [highlightMatches(T, ''), highlightMatches(T, []), highlightMatches(T, ['', '']), highlightMatches('', 'a')].every(r => r.length === 0));
  check('highlightMatches：caseSensitive 只认一样的大小写', highlightMatches(T, 'abc', undefined, { caseSensitive: true }).length === 1 && highlightMatches(T, 'abc').length === 1 && highlightMatches('a.c abc', 'a.c').length === 1);
  const bad = ['{"a": "没写完', '"\\', '-', '{"a":-}', '\n\n', 'HTTP/1.1', 'GET', '"x\\\n[']; // 边打边着色时总会经过这些半截的状态
  check('highlightCode：写了一半的内容不报错，区间递增不重叠', bad.every(t => ['json', 'http', 'log'].every(l => highlightCode(t, l).every((s, i, a) => s.end > s.start && (!i || s.start >= a[i - 1].end)))));
  const log = '2026-12-25 10:00:00 ERROR 超时 cost=12ms "慢"', L = cut(log, highlightCode(log, 'log'));
  check('highlightCode：日志的时间、级别、key=、数字、字符串', ['ERROR', 'cost', '12ms', '"慢"'].every(x => L.includes(x)) && L[0].startsWith('2026-12-25'), L);
  globalThis.kuaw = { now: () => 0, cpu: () => 0, strs: () => 0, submit() {} }; // 编码会登记样式，提交时要有个宿主接着
  const big = JSON.stringify(Array.from({ length: 4000 }, (_, i) => ({ id: i, ok: i % 2 === 0, ms: i * 1.5 }))), raw = spanRangesToRaw(highlightCode(big, 'json')), t0 = performance.now(), n = encodeRichSpans(big, raw).sids.length, ms = performance.now() - t0;
  check('几万个分段的编码耗时和分段数成正比，不是平方', n > 40000 && ms < 1500, { n, ms }); // 平方的写法这里要几十秒；QuickJS 比 Node 还慢几十倍，32 KB 的 JSON 就会卡 3 秒
}
await Promise.all([suite('', hl), suite('（ASan + UBSan）', hlSan), window_()]);
finish();
