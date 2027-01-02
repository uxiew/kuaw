// M9（v2.0）验收：
// 1. 编译期静态子树下沉：同一份界面分别用"下沉开 / 关"两种方式编译，跑同一套操作，每一步都逐节点比整棵树（位置、大小、颜色、文字），再在 ASan + UBSan 下重跑；
// 2. npm 包：打出 5 个 tgz，解到仓库外的 node_modules，在没有 C 编译器的 PATH 里用装好的 @kuaw/cli 封包、开发、做类型检查；
// 3. kuaw release：五个平台的产物逐个拆开检查，macOS 的真的启动，Windows 的模拟签名后确认 JS 载荷还找得到。
import { spawn, spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { chmodSync, cpSync, existsSync, mkdirSync, readdirSync, readFileSync, rmSync, statSync, symlinkSync, writeFileSync } from 'node:fs';
import { join, relative } from 'node:path';
import { pathToFileURL } from 'node:url';
import { audit, auditPe, buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp, compileVue } from '../packages/cli/src/compiler.ts';
import { loadIcon } from '../packages/cli/src/icon.ts';
import { ensureStub } from '../packages/cli/src/packer.ts';
import { injectPeResources } from '../packages/cli/src/pe-resource.ts';
import { CLI_VERSION, modulesDir } from '../packages/cli/src/workspace.ts';
import { APP, BUILD_DIR, check, drive, finish, jsIn, launch, med, note, ROOT, TMP } from './lib.mjs';

const W = join(TMP, `m9-${process.pid}`), cli = join(ROOT, 'packages/cli/bin/kuaw.mjs'), FIX = join(ROOT, 'tests/fixtures/m9');
rmSync(W, { recursive: true, force: true });
mkdirSync(W, { recursive: true });
const sh = (cmd, args, opts = {}) => new Promise(ok => { // 异步跑，好让互不相干的几组并行
  const p = spawn(cmd, args, { cwd: ROOT, ...opts }), t0 = performance.now(); let out = '';
  for (const s of [p.stdout, p.stderr]) s?.on('data', d => (out += d));
  p.on('error', e => ok({ code: -1, out: String(e), ms: 0 }));
  p.on('exit', code => ok({ code, out, ms: Math.round(performance.now() - t0) }));
});
const kuaw = (args, opts) => sh(process.execPath, [cli, ...args], opts);
const walk = d => readdirSync(d, { withFileTypes: true }).flatMap(e => (e.isDirectory() ? walk(join(d, e.name)) : [join(d, e.name)])).sort();
const sha = b => createHash('sha256').update(b).digest('hex');
const hlBin = join(BUILD_DIR, 'bin', `m9-hl-${process.pid}`), hlSan = join(BUILD_DIR, 'bin', `m9-hl-asan-${process.pid}`);
const [macStub, stdMacStub, winStub, linStub] = await Promise.all([
  ensureStub('macos', undefined, () => {}),
  ensureStub('macos', undefined, () => {}, undefined, 'std'),
  ensureStub('windows', undefined, () => {}),
  ensureStub('linux', undefined, () => {}, 'arm64'),
  buildNative({ kind: 'headless', out: hlBin }),
]);
await buildNative({ kind: 'headless', sanitize: true, out: hlSan });

// ============================================================================
// 1. 静态子树下沉
// ============================================================================
{ // 1.1 资格判断：该收的收，拿不准的一律不收
  const T = 2, compile = async (tpl, script = '', split = false) => { // T：基准模板 <View><Text>甲</Text></View> 的节点数
    const s = { blueprints: 0, nodes: 0, slots: 0 }, c = await compileVue(join(W, 'Probe.vue'), `<script setup lang="ts">\nimport { ref } from 'vue'\nconst n = ref(1), xs = [1], obj = { class: 'a' }, vFoo = {}\n${script}\n</script>\n<template>${tpl}</template>`, split, s);
    return { ...s, code: c.code };
  };
  const yes = [
    ['写死的文字', '<View><Text>甲</Text></View>', T, 0], ['小写标签', '<view><text>甲</text><button>乙</button></view>', 3, 0],
    ['插值和文字混排', '<View><Text>共 {{ n }} 条</Text><Text>{{ n }}</Text></View>', 3, 2], ['中间夹注释', '<View><!-- 说明 --><Text>甲<!-- 说明 --></Text></View>', T, 0],
    ['根上带 key', '<View :key="n"><Text>甲</Text></View>', T, 0], ['没有内容的文字、按钮', '<View><Text /><Button /></View>', 3, 0],
    ['根上有 v-if', '<View v-if="n"><Text>甲</Text></View>', T, 0], ['根上有 v-for', '<View v-for="x in xs" :key="x"><Text>{{ x }}</Text></View>', T, 1], ['v-for 解构加序号', '<View v-for="({ a }, i) in [obj]"><Text>{{ a }}{{ i }}</Text></View>', T, 1],
    ['v-if / v-else-if / v-else 三个分支内容相同，共用一份', '<View><View v-if="n === 1"><Text>甲</Text></View><View v-else-if="n === 2"><Text>甲</Text></View><View v-else><Text>甲</Text></View></View>', 3 * T, 0],
    ['v-if 和 v-for 写在同一个元素上', '<View v-if="n" v-for="x in xs" :key="x"><Text>{{ x }}</Text></View>', T, 1], ['动态 class', '<View><Text :class="n">甲</Text></View>', T, 1], ['动态 style', '<View><Text :style="{ width: n }">甲</Text></View>', T, 1], ['class、:class、:style 都有，文字也会变', '<View><View class="a" :class="{ b: n }" :style="{ width: n }"><Text :class="[n]">{{ n }}</Text></View></View>', 3, 3],
    ['根上动态 class 和 style（不占槽）', '<View v-if="n" class="a" :class="n" :style="{ width: n }"><Text>甲</Text></View>', T, 0], ['循环变量用在 :class 里', '<View v-for="x in xs" :key="x"><Text :class="x ? \'a\' : \'b\'">{{ x }}</Text></View>', T, 2],
    ['混着普通分支时只收合格的', '<View><View v-if="n"><Text>甲</Text></View><View v-else @click="n++"><Text>甲</Text></View></View>', T, 0],
  ];
  const no = [
    ['只有一个元素', '<View />'], ['点击事件', '<View><Text @click="n++">甲</Text></View>'], ['根上有点击事件', '<View @click="n++"><Text>甲</Text></View>'], ['其他事件', '<View><Text @contextmenu="n++">甲</Text></View>'],
    ['ref', '<View><Text ref="a">甲</Text></View>'], ['内层 key', '<View><Text key="a">甲</Text></View>'], ['内层 v-if', '<View><Text v-if="n">甲</Text></View>'], ['内层 v-else', '<View><Text v-if="n">甲</Text><Text v-else>乙</Text></View>'],
    ['内层 v-for', '<View><Text v-for="x in xs">甲</Text></View>'], ['根上 v-for 还带点击', '<View v-for="x in xs" @click="n++"><Text>甲</Text></View>'], ['根上 v-if 还带动态 class 和点击', '<View v-if="n" :class="n" @click="n++"><Text>甲</Text></View>'],
    ['v-show', '<View><Text v-show="n">甲</Text></View>'], ['根上有 v-show', '<View v-show="n"><Text>甲</Text></View>'], ['根上有 v-memo', '<View v-for="x in xs" v-memo="[x]"><Text>甲</Text></View>'], ['v-text', '<View><Text v-text="n" /></View>'],
    ['v-model', '<View><Text>甲</Text><Input v-model="n" /></View>'], ['自定义指令', '<View><Text v-foo>甲</Text></View>'], ['v-bind 整个对象', '<View v-bind="obj"><Text>甲</Text></View>'],
    ['简写 :class', '<View><Text :class>甲</Text></View>'], ['动态属性名', '<View><Text :[n]="n">甲</Text></View>'], ['带修饰符的 :class', '<View><Text :class.prop="n">甲</Text></View>'], ['动态 hover-class', '<View><Text :hover-class="n">甲</Text></View>'], ['行内 style', '<View><Text style="width: 10px">甲</Text></View>'],
    ['hover-class', '<View hover-class="bg-panel"><Text>甲</Text></View>'], ['floating', '<View floating><Text>甲</Text></View>'], ['role', '<View><Text role="none">甲</Text></View>'], ['aria-label', '<View><Text aria-label="a">甲</Text></View>'],
    ['容器里散着的文字', '<View>散字<Text>甲</Text></View>'], ['文字里套标签', '<View><Text>甲<Text>乙</Text></Text></View>'], ['别的原生标签', '<View><Text>甲</Text><Svg d="M0 0" /></View>'], ['组件', '<View><Text>甲</Text><VirtualList :items="xs" :row-height="9" /></View>'],
  ];
  const bad = [];
  for (const [name, tpl, nodes, slots] of yes) { const r = await compile(tpl); if (r.blueprints !== 1 || r.nodes !== nodes || r.slots !== slots) bad.push([name, r]); }
  check(`该下沉的 ${yes.length} 种写法都下沉了，节点数和动态槽数正确`, !bad.length, bad);
  bad.length = 0;
  for (const [name, tpl] of no) { const r = await compile(tpl); if (r.blueprints || r.code.includes('__bp')) bad.push([name, r.blueprints]); }
  check(`不该下沉的 ${no.length} 种写法一个都没收`, !bad.length, bad);
  const own = await compile('<View><Text>甲</Text><Button>乙</Button></View>', "import Button from './Mine.vue'"), dev = await compile(yes[0][1], '', true);
  check('用户自己叫 Button 的组件不会被当成原生按钮；开发态（要逐行断点）完全不下沉', !own.blueprints && !dev.blueprints && !dev.code.includes('__bp'), [own.blueprints, dev.blueprints]);
  const big = await compile(`<View>${`<View>${'<Text>甲</Text>'.repeat(120)}</View>`.repeat(3)}</View>`), twice = await compile(yes[2][1]), again = await compile(yes[2][1]);
  check('超过 256 个节点：拆成里面的几块各自下沉，内容相同的只登记一份', big.blueprints === 1 && big.nodes === 363, [big.blueprints, big.nodes]);
  const said = [], warn = console.warn;
  console.warn = s => said.push(s);
  try { await compile('<View class="row gap-4\n item-center"><Text v-if="n" class="text-12 bold" hover-class="undrline bg-panel">甲</Text><Text class="w-abc undrline bg-#12zz text-自定义色">乙</Text></View>'); } finally { console.warn = warn; }
  check('写死的样式类拼错了，编译时就指出在第几行第几列；对的、主题里自定义的颜色名不误报', said.length === 4 && ['item-center', 'undrline', 'w-abc', '#12zz'].every((c, i) => said[i].includes(c)) && /Probe\.vue:7:2 /.test(said[0]), said);
  check('同一个文件编译两次，结果逐字节相同', twice.code === again.code && twice.blueprints === 1);
}

const entryOf = (name, dir = FIX) => { const f = join(W, `${name}.ts`); writeFileSync(f, `import { createApp } from '@kuaw/vue';\nimport A from ${JSON.stringify(join(dir, `${name}.vue`))};\ncreateApp(A).mount();`); return f; };
async function bundle(name, off, dir) { // 编译开关读的是环境变量，必须一个一个来，不能并行
  if (off) process.env.KUAW_NO_BP = '1'; else delete process.env.KUAW_NO_BP;
  try { return await bundleApp({ dir: FIX, entry: entryOf(name, dir), name }, join(W, `${name}${off ? '-off' : ''}.mjs`)); } finally { delete process.env.KUAW_NO_BP; }
}
const open = async (bin, file) => { const h = launch(bin, ['--size', '1000x1400', file]); h.first = await h.cmd('start'); await h.cmd('wait 40'); return h; };
const dash = [await bundle('Dashboard', false), await bundle('Dashboard', true)], edge = [await bundle('Edges', false), await bundle('Edges', true)], inline = [await bundle('InlineCards', false), await bundle('InlineCards', true)], styled = [await bundle('StyledCards', false), await bundle('StyledCards', true)];
/** 两种产物跑同一套操作，返回第一处不一样的地方 */
async function compare(bin, [a, b], acts) {
  const [x, y] = await Promise.all([open(bin, a.outfile), open(bin, b.outfile)]);
  let diff = null, steps = 0;
  for (const act of ['', ...acts]) {
    let [tx, ty] = await Promise.all([x, y].map(async h => { if (act) { await h.cmd(act); await h.cmd('wait 25'); } return h.cmd('tree'); }));
    // 有的按钮点完还要去量一次尺寸，多一个来回才落定。机器忙时两边快慢不一，先等它们都停下来再比
    for (let i = 0; i < 20 && JSON.stringify(tx.nodes) !== JSON.stringify(ty.nodes); i++) [tx, ty] = await Promise.all([x, y].map(async h => { await h.cmd('wait 50'); return h.cmd('tree'); }));
    if (tx.rejects || ty.rejects) diff ??= { act, 拒收: [tx.rejects, ty.rejects], err: x.err };
    const i = tx.nodes?.findIndex((n, k) => JSON.stringify(n) !== JSON.stringify(ty.nodes[k]));
    if (i !== -1 || tx.nodes.length !== ty.nodes.length) diff ??= { act: act || '首帧', 第几个节点: i, 开: tx.nodes?.[i], 关: ty.nodes?.[i] };
    steps++;
  }
  return { x, y, diff, steps };
}
const EDGE_ACTS = [...Array.from({ length: 9 }, (_, i) => `click 步 ${i + 1}`), 'click 步 3', 'click 步 4', 'click 步 2', 'click 里层按钮', 'click 透传', 'click 步 1', 'click 步 6', 'hover 透传', 'leave',
  // 10 换分支（4 个状态一圈），11 删一个加一个改一个，12 倒序
  'click 步 11', 'click 步 10', 'click 步 12', 'click 步 7', 'click 步 10', 'click 步 11', 'click 步 9', 'click 步 10', 'click 步 12', 'click 步 1', 'click 步 10', 'click 步 11',
  // 样式会变的：先变宽再换主题、倒序、藏起来再放出来，中间点一下蓝图里会变色的按钮
  'click 步 7', 'click 步 6', 'click 步 12', 'click 变色按钮', 'click 步 2', 'click 步 10', 'click 步 2', 'click 步 7', 'click 步 6', 'click 步 10'];
await Promise.all([['', hlBin], ['（ASan + UBSan）', hlSan]].map(async ([tag, bin]) => {
  { // 1.2 一百张卡片
    const { x, y, diff, steps } = await compare(bin, dash, ['click 加一', 'click 换主题', 'click 换主题', 'click 开关', 'click 开关', 'click 换主题', 'click 加一']);
    const cut = 1 - x.first.ops / y.first.ops, less = 1 - x.first.bytes / y.first.bytes;
    if (!tag) note(`100 张卡片（${x.first.live} 个原生节点）首帧：指令 ${y.first.ops} → ${x.first.ops}（−${(cut * 100).toFixed(1)}%），字节 ${y.first.bytes} → ${x.first.bytes}（−${(less * 100).toFixed(1)}%）`);
    check(`首帧指令数减少 ≥ 70%${tag}`, cut >= 0.7 && x.first.live === y.first.live && x.first.live > 700, [x.first, y.first]);
    check(`改数字、来回换主题、整块拆掉重建，${steps} 步里两种产物的 ${x.first.live} 个节点位置、大小、颜色、文字逐个相同${tag}`, !diff, diff);
    const f = await x.cmd('click 加一'); // 10 张卡片，每张 2 处用到这个数
    check(`改 10 张卡片的数字：只发 20 条文字指令 + 1 条计时${tag}`, f.ops === 21, f);
    const on = [[], []];
    await x.cmd('click 开关'); await y.cmd('click 开关');
    const base = await x.cmd('tree');
    let peak;
    for (let i = 0; i < 50; i++) {
      for (const [k, h] of [x, y].entries()) { const r = await h.cmd('click 开关'); on[k].push(r.js + r.decode); if (k === 0 && !i) peak = await h.cmd('tree'); if (k === 0 && i === 49) h.last = await h.cmd('tree'); await h.cmd('click 开关'); }
    }
    const end = await x.cmd('tree');
    check(`v-if 装上、拆掉 50 轮：节点一个不漏，编号整段归还（最大编号一直是 ${peak.top}），0 帧被拒收${tag}`, end.live === base.live && x.last.top === peak.top && x.last.live === peak.live && end.bps === base.bps && !end.rejects, { base: [base.live, base.top], end: [end.live, end.top], peak: peak.top, last: x.last.top, rejects: end.rejects });
    if (!tag) note(`装上 100 张卡片（业务 + 解码，50 次中位）：${med(on[1]).toFixed(2)} → ${med(on[0]).toFixed(2)} ms，${(med(on[1]) / med(on[0])).toFixed(1)} 倍`);
    check(`没有报错和警告${tag}`, !x.err && !y.err, [x.err, y.err]);
    await x.quit(); await y.quit();
  }
  { // 1.3 容易出错的写法
    const { x, y, diff, steps } = await compare(bin, edge, EDGE_ACTS), t = await x.text(), b = await y.text();
    check(`透传 class / 事件 / v-show / 悬停、KeepAlive、列表倒序、蓝图互换、套进文字里，${steps} 步逐节点相同${tag}`, !diff, diff);
    check(`点蓝图里的按钮能冒泡到外层 @click，透传的 @click 也收得到，和不下沉时一样${tag}`, t.includes('命中 2 点 1 量到了') && b.includes('命中 2 点 1 量到了'), [t.slice(9, 11), b.slice(9, 11)]);
    const lap = async () => { for (const k of [10, 11, 10, 12, 10, 11, 10]) await x.cmd(`click 步 ${k}`); return x.cmd('tree'); };
    await lap(); const l0 = await lap(); let l1; for (let i = 0; i < 30; i++) l1 = await lap();
    check(`根上的 v-if / v-else-if / v-else 来回切、v-for 增删倒序 30 圈：节点数和最大编号（${l0.top}）都不涨，0 帧被拒收${tag}`, l1.top === l0.top && l1.live === l0.live && !l1.rejects, [l0.top, l1.top, l0.live, l1.live, l1.rejects]);
    check(`两种产物的警告完全相同（只有"文字里套组件"那两条）${tag}`, x.err === y.err && x.err.split('\n').filter(Boolean).length === 2 && x.err.split('只取文字').length === 3, [x.err, y.err]);
    await x.quit(); await y.quit();
  }
}));
{ // 1.4 同样 100 张卡片，不拆组件、直接写在 v-for 里
  const { x, y, diff, steps } = await compare(hlBin, inline, ['click 加一', 'click 倒序', 'click 开关', 'click 开关', 'click 加一']), ms = [[], []];
  for (let i = 0; i < 30; i++) for (const [k, h] of [x, y].entries()) { await h.cmd('click 开关'); const r = await h.cmd('click 开关'); ms[k].push(r.js + r.decode); }
  note(`100 张内联卡片首帧：指令 ${y.first.ops} → ${x.first.ops}（−${((1 - x.first.ops / y.first.ops) * 100).toFixed(1)}%）；装上（30 次中位）${med(ms[1]).toFixed(2)} → ${med(ms[0]).toFixed(2)} ms，${(med(ms[1]) / med(ms[0])).toFixed(1)} 倍`);
  check(`内联 v-for 的 100 张卡片整张下沉：每张只剩 1 条建节点指令，${steps} 步逐节点相同`, !diff && inline[0].lowered.nodes === 7 && x.first.ops <= y.first.ops * 0.3 && !x.err && !y.err, [diff, inline[0].lowered, x.first.ops, y.first.ops, x.err]);
  await x.quit(); await y.quit();
}
await Promise.all([['', hlBin], ['（ASan + UBSan）', hlSan]].map(async ([tag, bin]) => { // 1.4b 样式会变的卡片
  const { x, y, diff, steps } = await compare(bin, styled, ['click 加一', 'click 变长', 'click 倒序', 'click 开关', 'click 开关', 'click 加一', 'click 变长']), ms = [[], []], up = [[], []];
  for (let i = 0; i < 30; i++) for (const [k, h] of [x, y].entries()) { await h.cmd('click 开关'); const r = await h.cmd('click 开关'); ms[k].push(r.js + r.decode); const g = await h.cmd('click 变长'); up[k].push(g.js + g.decode); }
  if (!tag) note(`100 张样式会变的卡片首帧：指令 ${y.first.ops} → ${x.first.ops}（−${((1 - x.first.ops / y.first.ops) * 100).toFixed(1)}%）；装上（30 次中位）${med(ms[1]).toFixed(2)} → ${med(ms[0]).toFixed(2)} ms，${(med(ms[1]) / med(ms[0])).toFixed(1)} 倍；一百条进度条一起变长 ${med(up[1]).toFixed(2)} → ${med(up[0]).toFixed(2)} ms`);
  check(`样式会变的 100 张卡片也整张下沉，${steps} 步逐节点相同${tag}`, !diff && styled[0].lowered.nodes === 10 && styled[1].lowered.nodes === 0 && x.first.ops <= y.first.ops * 0.3 && !x.err && !y.err, [diff, styled[0].lowered, x.first.ops, y.first.ops, x.err, y.err]);
  const s0 = (await x.cmd('dump')).styles;
  for (let i = 0; i < 40; i++) for (const k of ['变长', '开关', '开关']) await x.cmd(`click ${k}`); // 每次都是新宽度，再整块拆掉重建。换样式、拆掉时只要有一处没把编号还回去，这里就涨几千个
  const s1 = await x.cmd('dump');
  check(`反复换成没用过的样式：样式编号会还回去，不会一直涨${tag}`, s1.styles <= s0 + 110 && !s1.rejects, [s0, s1.styles, s1.rejects]);
  await x.quit(); await y.quit();
}));
{ // 1.5 300 份蓝图 + 表格：编号不撞；独占蓝图的表反复开关 300 次不耗编号
  writeFileSync(join(W, 'Many.vue'), `<script setup lang="ts">
import { ref } from 'vue'
import { VirtualTable, type Column } from '@kuaw/vue'
interface Row { a: string; b: string }
const cols: Column<Row>[] = [{ title: '甲列', key: 'a', width: 100, resizable: true }, { title: '乙列', key: 'b' }]
const rows: Row[] = Array.from({ length: 50 }, (_, i) => ({ a: '行' + i, b: '值' + i })), on = ref(true), n = ref(0)
async function churn() { for (let i = 0; i < 600; i++) { on.value = !on.value; await new Promise(r => setTimeout(r)) } n.value++ }
</script>
<template><View class="col grow">
  <View class="row"><Button @click="churn">折腾</Button><Text>完成 {{ n }}</Text></View>
  <VirtualTable v-if="on" :columns="cols" :rows="rows" />
  <View class="row wrap">${Array.from({ length: 300 }, (_, i) => `<View><Text>第 ${i} 块</Text></View>`).join('')}</View>
</View></template>`);
  const b = await bundle('Many', false, W), h = await open(hlBin, b.outfile), t0 = await h.cmd('tree'), text = await h.text();
  check('300 份不同的静态蓝图 + 数据表同屏：编号超过 256 也不撞，全部画出来，0 帧被拒收', b.lowered.blueprints === 300 && t0.bps === 301 && !t0.rejects && text.includes('第 299 块') && text.includes('行0') && text.includes('值3'), [b.lowered, t0.bps, t0.rejects, text.slice(0, 8)]);
  const s0 = (await h.cmd('dump')).styles;
  await h.cmd('click 折腾');
  for (let i = 0; i < 100 && !(await h.text()).includes('完成 1'); i++) await h.cmd('wait 50');
  check('没有任何用户输入时，await setTimeout 的循环也能一直跑完 600 轮', (await h.text()).includes('完成 1'), (await h.text()).slice(0, 3));
  const t1 = await h.cmd('tree'), s1 = (await h.cmd('dump')).styles, w0 = await h.cmd('node 行1');
  const hdr = await h.cmd('node 甲列'); // 拖拽手柄在表头单元格右边缘
  await h.cmd(`drag ${hdr.bx + hdr.w - 3} ${hdr.by + 8} ${hdr.bx + hdr.w + 47} ${hdr.by + 8} 5`); await h.cmd('wait 40');
  const w1 = await h.cmd('node 行1');
  check('带可拖列宽的表拆装 300 次：蓝图编号、样式编号都不涨，最后一张表的列宽照样能拖', t1.bps === t0.bps && s1 === s0 && !t1.rejects && (await h.text()).includes('完成 1') && w0.w === 100 && w1.w === 150, { bps: [t0.bps, t1.bps], styles: [s0, s1], w: [w0.w, w1.w], hdr });
  await h.quit();
}

// ============================================================================
// 2. npm 包与脱离仓库独立使用
// ============================================================================
const NAMES = ['kuaw-runtime', 'kuaw-native', 'kuaw-vue', 'kuaw-ui', 'kuaw-charts', 'kuaw-updater', 'kuaw-cli', 'create-kuaw'], tgzOf = (d, n) => join(d, `${n}-${CLI_VERSION}.tgz`);
async function npmPart() {
  const p1 = join(W, 'npm1'), p2 = join(W, 'npm2'), r1 = await kuaw(['npm-pack', '--out', p1]), r2 = await kuaw(['npm-pack', '--out', p2]);
  check('kuaw npm-pack 打出 8 个包，重复打逐字节相同', r1.code === 0 && r2.code === 0 && NAMES.every(n => existsSync(tgzOf(p1, n)) && sha(readFileSync(tgzOf(p1, n))) === sha(readFileSync(tgzOf(p2, n)))), [r1.out, r2.out]);
  note(`npm 包（${r1.ms} ms）：${NAMES.map(n => `${n} ${(statSync(tgzOf(p1, n)).size / 1024).toFixed(1)} KB`).join('，')}`);
  const x = join(W, 'unpacked'), bad = [];
  for (const n of NAMES) {
    const d = join(x, n); mkdirSync(d, { recursive: true });
    spawnSync('tar', ['xzf', tgzOf(p1, n), '-C', d]);
    const all = walk(join(d, 'package')), rel = all.map(f => relative(join(d, 'package'), f)), pkg = JSON.parse(readFileSync(join(d, 'package/package.json'), 'utf8'));
    const targets = Object.values(pkg.exports ?? {}).flatMap(v => Object.values(v)).concat(Object.values(pkg.bin ?? {}));
    if (!rel.some(f => f.endsWith('.mjs')) || !rel.some(f => /\.d\.ts$/.test(f))) bad.push(`${n} 缺 .mjs 或 .d.ts`);
    if (rel.some(f => /\.cjs$|(?<!\.d)\.ts$/.test(f))) bad.push(`${n} 混进了 .cjs 或 .ts 源码`);
    if (all.some(f => readFileSync(f).includes('workspace:*'))) bad.push(`${n} 还有工作区引用`);
    if (all.some(f => readFileSync(f).includes(ROOT))) bad.push(`${n} 带着本机路径`);
    if (pkg.private || pkg.type !== 'module' || pkg.version !== CLI_VERSION || pkg.license !== 'MIT' || pkg.engines?.node !== '>=24') bad.push(`${n} 的 package.json 不对`);
    for (const t of targets) if (!existsSync(join(d, 'package', t))) bad.push(`${n} 声明了不存在的 ${t}`);
    for (const f of all.filter(f => /\.(mjs|d\.m?ts)$/.test(f))) for (const [, s] of readFileSync(f, 'utf8').matchAll(/(?:from\s*|import\s*\(\s*)["'](\.[^"'$]+\.m?js)["']/g)) { // 相对引用必须都落在包里
      if (s === './npm-pack.mjs') continue; // 只在仓库里用，不发布；cli.mjs 走到它之前就拦下了，下面有一条专门测
      const at = join(f, '..', s); if (![at, at.replace(/\.js$/, '.d.ts'), at.replace(/\.mjs$/, '.d.mts')].some(existsSync)) bad.push(`${relative(x, f)} 引用了 ${s}`);
    }
    if (!rel.includes('LICENSE')) bad.push(`${n} 缺 LICENSE`);
    if (n === 'create-kuaw' && Object.keys(pkg.dependencies ?? {}).length) bad.push('create-kuaw 有依赖');
    if (n === 'kuaw-cli' && !(rel.includes('README.md') && rel.includes('NOTICE') && rel.includes('native/core/core.c') && rel.includes('native/scripts/build-native.mjs'))) bad.push('kuaw-cli 缺 native/、README 或 NOTICE');
  }
  check('包内容：只有 .mjs + .d.ts，没有 .cjs、.ts 源码、工作区引用、本机路径，引用和导出全部指得到文件', !bad.length, bad);

  // 仓库外的独立项目。第三方依赖从已装好的目录复制一份依赖闭包，@kuaw/* 用刚打的包
  const home = join(W, 'alone'), bare = join(W, 'bare'), mirror = join(W, 'mirror'), app = join(home, 'my-app');
  for (const d of [home, bare, mirror]) mkdirSync(d);
  symlinkSync(process.execPath, join(bare, 'node'));
  cpSync(macStub, join(mirror, `kuaw-stub-macos-${process.arch}`));
  cpSync(stdMacStub, join(mirror, `kuaw-stub-std-macos-${process.arch}`));
  const env = { HOME: process.env.HOME, PATH: bare, KUAW_BUILD_DIR: join(W, 'alone-build'), KUAW_STUB_URL: pathToFileURL(mirror).href }, node = join(bare, 'node');
  const made = await sh(node, [join(x, 'create-kuaw/package/bin/create-kuaw.mjs'), 'my-app', '--title', '独立应用'], { cwd: home, env }), pj = JSON.parse(readFileSync(join(app, 'package.json'), 'utf8'));
  check('create-kuaw 生成独立项目：依赖写正式版本号，带 dev / pack / build / release 脚本', made.code === 0 && pj.type === 'module' && pj.kuaw.title === '独立应用' && pj.dependencies['@kuaw/vue'] === `^${CLI_VERSION}` && pj.dependencies['@kuaw/cli'] === `^${CLI_VERSION}` && pj.dependencies.vue === '^3.5.48' && ['dev', 'pack', 'build', 'release'].every(k => pj.scripts[k] === `kuaw ${k} .`), [made.out, pj]);
  const nm = join(app, 'node_modules'), seen = new Set(), from = modulesDir();
  const need = n => { if (seen.has(n) || n.startsWith('@kuaw/')) return; const src = join(from, n); if (!existsSync(src)) return; seen.add(n); cpSync(src, join(nm, n), { recursive: true, mode: 2 }); const p = JSON.parse(readFileSync(join(src, 'package.json'), 'utf8')); for (const d of Object.keys({ ...p.dependencies, ...p.optionalDependencies })) need(d); };
  for (const n of NAMES.filter(k => k !== 'create-kuaw')) { const src = join(x, n, 'package'), p = JSON.parse(readFileSync(join(src, 'package.json'), 'utf8')); cpSync(src, join(nm, p.name), { recursive: true }); Object.keys(p.dependencies ?? {}).forEach(need); }
  need('vue');
  const inst = join(nm, '@kuaw/cli/bin/kuaw.mjs'), out = join(W, 'alone-app'), stdOut = join(W, 'alone-std-app');
  const no = spawnSync('clang', ['--version'], { env }).error?.code;
  const r = await sh(node, [inst, 'pack', '.', '--slim', '--target', 'macos', '--out', out], { cwd: app, env }), a = existsSync(out) ? audit(out) : null;
  const rStd = await sh(node, [inst, 'pack', '.', '--target', 'macos', '--out', stdOut], { cwd: app, env }), aStd = existsSync(stdOut) ? audit(stdOut) : null;
  note(`独立项目封包（无编译器，镜像拉取）：--slim ${r.ms} ms ${(a ? a.bytes / 1048576 : 0).toFixed(2)} MB，默认标准档 ${rStd.ms} ms ${(aStd ? aStd.bytes / 1048576 : 0).toFixed(2)} MB`);
  check('装好的 @kuaw/cli 在没有 C 编译器的环境里 < 3 秒封包（--slim < 1.2 MB、默认标准档 < 3.5 MB），依赖、路径泄漏全部过关', no === 'ENOENT' && r.code === 0 && r.ms < 3000 && !/TYPE_STRIPPING/.test(r.out) && !!a && a.bytes < 1.2 * 1048576 && !a.bad.length && !a.leak && rStd.code === 0 && !!aStd && aStd.bytes < 3.5 * 1048576 && !aStd.bad.length && !aStd.leak, [no, r, a, rStd, aStd]);
  { // 装成 npm 包时，样式规则读的是编译好的 .mjs，路径和仓库里不一样
    const f = join(app, 'src/App.vue'), was = readFileSync(f, 'utf8');
    writeFileSync(f, was.replace(/ class="/, ' class="colll '));
    const t = await sh(node, [inst, 'pack', '.', '--target', 'macos', '--out', join(W, 'alone-typo')], { cwd: app, env });
    writeFileSync(f, was);
    check('独立项目里样式类拼错了也指得出来，正常的项目一条警告都没有', t.code === 0 && /src\/App\.vue:\d+:\d+ 不认识的样式类 "colll"/.test(t.out) && !r.out.includes('不认识'), [t.out, r.out]);
  }
  const hlOut = join(W, 'alone-hl'), rh = await sh(node, [inst, 'pack', '.', '--target', 'macos', '--stub', hlBin, '--out', hlOut], { cwd: app, env }), h = launch(hlOut), st = await h.cmd('start');
  await h.cmd('wait 40');
  const t0 = await h.text(); await h.cmd('click 新增记录'); await h.cmd('wait 30'); const t1 = await h.text(), d = await h.cmd('dump'); await h.quit();
  check('封好的独立应用跑起来：首帧完整、点击有反应、0 帧拒收、没有报错', rh.code === 0 && st.ok && st.title === '独立应用' && t0.includes('4 条') && t1.includes('5 条') && !d.rejects && !h.err, [rh.out, st, t0.slice(0, 6), h.err]);

  await Promise.all([
    (async () => { // 装好的包给出的类型能用：正确的代码 0 错误，写错的查得出来
      const tsc = join(from, 'vue-tsc/bin/vue-tsc.js'), good = await sh(process.execPath, [tsc, '-p', app, '--noEmit', '--pretty', 'false']), src = join(app, 'src/App.vue'), was = readFileSync(src, 'utf8');
      writeFileSync(src, was.replace(':row-height="28"', ':row-height="\'高\'"').replace('icon="activity"', 'icon="没有这个图标"'));
      const wrong = await sh(process.execPath, [tsc, '-p', app, '--noEmit', '--pretty', 'false']); writeFileSync(src, was);
      check('独立项目用包里的 .d.ts 做严格类型检查：0 错误；故意写错两处都查得出来', good.code === 0 && (wrong.out.match(/error TS/g) ?? []).length === 2, [good.out.slice(0, 1500), wrong.out.slice(0, 800)]);
    })(),
    (async () => {
      const p = spawn(node, [inst, 'dev', app, '--host', hlBin, '--port', '0'], { env: { ...env, KUAW_REPL: '1' }, stdio: 'pipe' }), dv = drive(p), ready = await dv.until(/界面就绪[^\n]*/).catch(e => [e.message]);
      await dv.cmd('wait 100'); const t = await dv.text();
      check('装好的 kuaw dev 能开发独立项目', t.includes('4 条') && /界面就绪/.test(ready[0]), [ready[0], t.slice(0, 5)]); await dv.quit();
    })(),
    (async () => { // 不给镜像地址：默认去 GitHub Release 拿同版本的空壳。拦下请求，不真的联网
      const hook = join(W, 'hook.mjs'); writeFileSync(hook, "globalThis.fetch = async u => { console.error('请求 ' + u); return new Response(null, { status: 404 }); };");
      const { KUAW_STUB_URL: _, ...rest } = env, r = await sh(node, ['--import', pathToFileURL(hook).href, inst, 'pack', '.', '--target', 'linux', '--arch', 'x64'], { cwd: app, env: { ...rest, KUAW_BUILD_DIR: join(W, 'alone-empty') } });
      check('没设 KUAW_STUB_URL、又没有编译器：默认取 GitHub Release 上同版本的标准档空壳，拿不到时说清楚怎么办', r.code !== 0 && r.out.includes(`请求 https://github.com/uxiew/kuaw/releases/download/v${CLI_VERSION}/kuaw-stub-std-linux-x64`) && r.out.includes('KUAW_STUB_URL'), r.out);
    })(),
    (async () => {
      const r = await sh(node, [inst, 'init', 'second'], { cwd: home, env }), a = JSON.parse(readFileSync(join(home, 'second/package.json'), 'utf8'));
      const s = await kuaw(['init', join(home, 'third'), '--standalone']), b = JSON.parse(readFileSync(join(home, 'third/package.json'), 'utf8')), t = await sh(node, [inst, 'npm-pack'], { env });
      const verCli = await sh(node, [inst, '--version'], { env }), verCreate = await sh(node, [join(x, 'create-kuaw/package/bin/create-kuaw.mjs'), '-v'], { env });
      const inspVer = JSON.parse(readFileSync(join(APP, 'package.json'), 'utf8')).version;
      check('kuaw init --standalone 与装好的 CLI 直接 init，都生成独立项目；--version 与标杆应用版本对齐，仓库专用命令明确拒绝', r.code === 0 && s.code === 0 && a.dependencies['@kuaw/cli'] === `^${CLI_VERSION}` && b.dependencies['@kuaw/cli'] === `^${CLI_VERSION}` && verCli.out.trim() === CLI_VERSION && verCreate.out.trim() === CLI_VERSION && inspVer === CLI_VERSION && t.code !== 0 && t.out.includes('只能在 kuaw 仓库里用'), [r.out, s.out, verCli.out, verCreate.out, inspVer, t.out]);
    })(),
  ]);
}

// ============================================================================
// 3. kuaw release
// ============================================================================
const proof = join(W, 'proof-app'), proofFile = join(W, 'proof.txt'), REL = join(W, 'rel');
mkdirSync(join(proof, 'src'), { recursive: true });
writeFileSync(join(proof, 'icon.png'), loadIcon().png(512));
writeFileSync(join(proof, 'package.json'), JSON.stringify({ name: 'proof-app', version: '1.2.3', type: 'module', author: 'Demo <demo@example.com>', description: '发布自检', kuaw: { title: '发布 & 自检', appId: 'com.example.proof', icon: 'icon.png', copyright: '版权所有 (c) 示例', width: 520, height: 360 } }));
writeFileSync(join(proof, 'src/main.ts'), `import { h, onMounted } from 'vue';\nimport { createApp, fs, Text, View } from '@kuaw/vue';\ncreateApp({ setup() { onMounted(() => { setTimeout(() => fs.writeText(${JSON.stringify(proofFile)}, 'js-ok'), 20); }); return () => h(View, null, () => [h(Text, null, () => '发布载荷标记')]); } }).mount();`);
const footerAt = (b, at) => (at >= 0 && b.toString('latin1', at, at + 8) === 'KUAWPACK' ? { js: b.readUInt32LE(at + 8), len: b.readUInt32LE(at + 12), w: b.readUInt16LE(at + 16), meta: b.readUInt16LE(at + 18), title: b.toString('utf8', at + 24, b.indexOf(0, at + 24)) } : null);
const payloadOk = (b, f) => !!f && f.w === 520 && f.title === '发布 & 自检' && b[f.js + f.len] === 0 && b.toString('utf8', f.js + f.len + 1, f.js + f.len + 1 + f.meta) === 'com.example.proof\n0\n' && jsIn(b.subarray(f.js, f.js + f.len + 1)).includes('发布载荷标记');
const checkSums = d => { const l = readFileSync(join(d, 'SHA256SUMS.txt'), 'utf8').trimEnd().split('\n').map(s => [s.slice(0, 64), s.slice(66)]); return { ok: l.length > 0 && l.every(([h, f]) => sha(readFileSync(join(d, f))) === h), names: l.map(x => x[1]) }; };

const NOTICE = readFileSync(join(ROOT, 'NOTICE')), noticed = {};
/** 每种包里都要有第三方许可证，和仓库里那份一字不差 */
const sameNotice = f => existsSync(f) && readFileSync(f).equals(NOTICE);
const inZip = f => spawnSync('unzip', ['-p', f, 'NOTICE.txt'], { maxBuffer: 1 << 24 }).stdout?.equals(NOTICE);
async function macPart() {
  const out = join(REL, 'mac'), r = await kuaw(['release', proof, '--slim', '--target', 'macos', '--arch', 'universal', '--out', out]), app = join(out, '发布 & 自检.app');
  const plist = existsSync(app) ? JSON.parse(spawnSync('plutil', ['-convert', 'json', '-o', '-', join(app, 'Contents/Info.plist')], { encoding: 'utf8' }).stdout) : {};
  const bin = join(app, 'Contents/MacOS/proof-app'), b = existsSync(bin) ? readFileSync(bin) : Buffer.alloc(8), slices = [];
  if (b.readUInt32BE(0) === 0xcafebabe) for (let i = 0; i < b.readUInt32BE(4); i++) { const e = 8 + i * 20, off = b.readUInt32BE(e + 8), len = b.readUInt32BE(e + 12); slices.push({ cpu: b.readUInt32BE(e), off, len, align: b.readUInt32BE(e + 16), thin: b.subarray(off, off + len) }); }
  const dmg = join(out, 'proof-app-1.2.3-macos-universal.dmg'), tar = dmg.replace(/dmg$/, 'app.tar.gz'), icon = existsSync(app) ? readFileSync(join(app, 'Contents/Resources/AppIcon.icns')) : Buffer.alloc(8);
  if (r.code === 0) note(`macOS universal（${r.ms} ms）：.app 主程序 ${(b.length / 1048576).toFixed(2)} MB，${existsSync(dmg) ? '.dmg' : '.app.tar.gz'} ${(statSync(existsSync(dmg) ? dmg : tar).size / 1048576).toFixed(2)} MB`);
  check('macOS .app：Info.plist 字段、icns 图标、可执行权限齐全，另出 .dmg（或 .app.tar.gz）', r.code === 0 && plist.CFBundleIdentifier === 'com.example.proof' && plist.CFBundleShortVersionString === '1.2.3' && plist.CFBundleVersion === '1.2.3' && plist.CFBundleExecutable === 'proof-app' && plist.CFBundleName === '发布 & 自检' && plist.NSHighResolutionCapable === true && plist.LSMinimumSystemVersion === '13.0' && icon.toString('latin1', 0, 4) === 'icns' && icon.readUInt32BE(4) === icon.length && icon.includes('ic08') && (statSync(bin).mode & 0o111) !== 0 && (existsSync(dmg) || existsSync(tar)), [r.out, plist]);
  noticed.app = sameNotice(join(app, 'Contents/Resources/NOTICE.txt'));
  check('通用二进制：0xcafebabe，x86_64 + arm64 两片，都从 16 KB 边界开始，每片 < 1.2 MB、签名有效', slices.length === 2 && slices[0].cpu === 0x01000007 && slices[1].cpu === 0x0100000c && slices.every(s => s.align === 14 && s.off % 16384 === 0 && s.thin.readUInt32LE(0) === 0xfeedfacf && s.len < 1.2 * 1048576) && spawnSync('codesign', ['--verify', '--deep', '--strict', app]).status === 0, slices.map(({ thin, ...s }) => s));
  for (const arch of ['arm64', 'x86_64']) {
    if (spawnSync('arch', [`-${arch}`, '/usr/bin/true']).status !== 0) { note(`这台机器跑不了 ${arch}，这一片没有实际启动过`); continue; }
    rmSync(proofFile, { force: true });
    const p = spawn('arch', [`-${arch}`, bin], { env: { ...process.env, KUAW_HIDDEN: '1' }, stdio: 'ignore' });
    for (let i = 0; i < 400 && !existsSync(proofFile); i++) await new Promise(r => setTimeout(r, 25));
    p.kill(); await new Promise(r => (p.exitCode === null && p.signalCode === null ? p.once('exit', r) : r()));
    check(`从签过名的通用 .app 里以 ${arch} 启动，真的读到自己那一片的 JS 并跑起来`, existsSync(proofFile) && readFileSync(proofFile, 'utf8') === 'js-ok');
  }
  const s = checkSums(out); check('macOS SHA256SUMS.txt 覆盖 .app 里每个文件和安装包，摘要全部对得上', s.ok && s.names.some(n => n.endsWith('/Contents/MacOS/proof-app')) && s.names.some(n => /\.(dmg|tar\.gz)$/.test(n)), s.names);
}

/** 不借用被测代码，按 PE 规范自己走一遍资源目录 */
function peResources(b) {
  const pe = b.readUInt32LE(0x3c), o = pe + 24, secs = Array.from({ length: b.readUInt16LE(pe + 6) }, (_, i) => { const s = o + b.readUInt16LE(pe + 20) + i * 40; return { name: b.toString('latin1', s, s + 8).replace(/\0+$/, ''), vs: b.readUInt32LE(s + 8), va: b.readUInt32LE(s + 12), raw: b.readUInt32LE(s + 16), at: b.readUInt32LE(s + 20) }; });
  const rva = b.readUInt32LE(o + 112 + 16), s = secs.find(x => x.name === '.rsrc'), res = {};
  const kids = off => Array.from({ length: b.readUInt16LE(off + 12) + b.readUInt16LE(off + 14) }, (_, i) => [b.readUInt32LE(off + 16 + i * 8), b.readUInt32LE(off + 20 + i * 8)]);
  if (s && rva === s.va) for (const [type, t] of kids(s.at)) for (const [id, l] of kids(s.at + (t & 0x7fffffff))) for (const [, e] of kids(s.at + (l & 0x7fffffff))) { const p = s.at + e, at = b.readUInt32LE(p) - s.va + s.at; (res[type] ??= {})[id] = b.subarray(at, at + b.readUInt32LE(p + 4)); }
  const last = secs.at(-1);
  return { res, rsrc: s, imageOk: b.readUInt32LE(o + 56) === Math.ceil((last.va + last.vs) / 4096) * 4096 && secs.every((x, i) => !i || x.va >= secs[i - 1].va + secs[i - 1].vs), cert: b.readUInt32LE(o + 112 + 32) };
}
async function winPart() {
  const out = join(REL, 'win'), exe = join(out, 'proof-app-1.2.3-windows-x64.exe'), z = exe.replace(/exe$/, 'zip');
  const r = await kuaw(['release', proof, '--slim', '--target', 'windows', '--out', out]), b = existsSync(exe) ? readFileSync(exe) : Buffer.alloc(256), a = r.code === 0 ? auditPe(exe) : {}, p = r.code === 0 ? peResources(b) : { res: {} }, f = footerAt(b, b.length - 128);
  if (r.code === 0) note(`Windows（${r.ms} ms）：.exe ${(b.length / 1048576).toFixed(2)} MB，.zip ${(statSync(z).size / 1048576).toFixed(2)} MB`);
  const u16 = s => Buffer.from(s, 'utf16le'), ver = p.res[16]?.[1] ?? Buffer.alloc(0), icons = Object.values(p.res[3] ?? {}), grp = p.res[14]?.[1];
  check('Windows .exe 通过 PE 审计：x64、GUI、只依赖系统 DLL、< 1.5 MB，段表和映像大小自洽', a.x64 && a.gui && !a.bad.length && b.length < 1.5 * 1048576 && p.imageOk, [r.out, a]);
  check('.rsrc 资源段：版本信息（UTF-16）、6 种尺寸的图标、每显示器 DPI 清单都在', ['VS_VERSION_INFO', 'FileDescription', 'ProductName', '发布 & 自检', 'FileVersion', 'ProductVersion', '1.2.3', 'LegalCopyright', '版权所有 (c) 示例', 'OriginalFilename', 'proof-app.exe'].every(s => ver.includes(u16(s))) && ver.readUInt32LE(40) === 0xfeef04bd && icons.length === 6 && grp?.readUInt16LE(4) === 6 && grp[6] === 0 && p.res[24]?.[1]?.includes('PerMonitorV2'), { ver: ver.toString('utf16le').slice(0, 200), icons: icons.length });
  { // 256 存 PNG，其余按微软 rc.exe 的惯例存 32 位位图。像素逐个对回去：从下往上存、BGRA、全透明的点掩码置 1
    const want = loadIcon(join(proof, 'icon.png')), wrong = [];
    icons.forEach((d, i) => {
      const size = [256, 64, 48, 32, 24, 16][i], e = 6 + i * 14;
      if (grp[e] !== size % 256 || grp[e + 1] !== size % 256 || grp.readUInt16LE(e + 6) !== 32 || grp.readUInt32LE(e + 8) !== d.length) wrong.push([size, '目录项']);
      if (size === 256) { if (!d.subarray(0, 8).equals(Buffer.from('\x89PNG\r\n\x1a\n', 'latin1'))) wrong.push([size, '不是 PNG']); return; }
      const row = Math.ceil(size / 32) * 4, px = want.rgba(size);
      if (d.readUInt32LE(0) !== 40 || d.readInt32LE(4) !== size || d.readInt32LE(8) !== size * 2 || d.readUInt16LE(12) !== 1 || d.readUInt16LE(14) !== 32 || d.readUInt32LE(16) !== 0 || d.length !== 40 + size * size * 4 + row * size) return wrong.push([size, '位图头或长度']);
      for (let y = 0; y < size; y++) for (let x = 0; x < size; x++) {
        const s = (y * size + x) * 4, up = size - 1 - y, c = 40 + (up * size + x) * 4, masked = d[40 + size * size * 4 + up * row + (x >> 3)] >> (7 - (x & 7)) & 1;
        if (masked !== (px[s + 3] ? 0 : 1) || d[c + 3] !== px[s + 3] || (px[s + 3] && (d[c] !== px[s + 2] || d[c + 1] !== px[s + 1] || d[c + 2] !== px[s]))) return wrong.push([size, x, y]);
      }
    });
    check('RT_ICON：256 是 PNG，64 / 48 / 32 / 24 / 16 是 40 字节头的 32 位位图（高度记两倍），每个像素和透明掩码都对得上', icons.length === 6 && !wrong.length, wrong);
  }
  check('写完资源之后 JS 载荷完好：footer 在文件末尾，偏移指着 .rsrc 之后的完整 JS 包', payloadOk(b, f) && f.js >= p.rsrc.at + p.rsrc.raw, f);
  const un = join(W, 'unzip'); check('.zip 能正常解开，里面的 .exe 和单独那个逐字节相同', spawnSync('unzip', ['-tq', z]).status === 0 && spawnSync('unzip', ['-q', z, '-d', un]).status === 0 && sha(readFileSync(join(un, 'proof-app.exe'))) === sha(b));
  noticed.win = inZip(z);

  // 模拟 signtool：补齐到 8 字节、把证书追加到末尾、登记进数据目录第 4 项
  const signer = join(W, 'fake-sign.mjs'), out2 = join(REL, 'win-signed');
  writeFileSync(signer, "import { readFileSync, writeFileSync } from 'node:fs';\nconst f = process.argv.at(-1); let b = readFileSync(f);\nb = Buffer.concat([b, Buffer.alloc(-b.length & 7)]); const at = b.length, d = b.readUInt32LE(0x3c) + 24 + 112 + 32;\nb = Buffer.concat([b, Buffer.alloc(4096, 0xcd)]); b.writeUInt32LE(at, d); b.writeUInt32LE(4096, d + 4); writeFileSync(f, b);\n");
  const rs = await kuaw(['release', proof, '--slim', '--target', 'windows', '--out', out2], { env: { ...process.env, KUAW_WIN_SIGN_CMD: `"${process.execPath}" "${signer}" {file}` } }), sb = rs.code === 0 ? readFileSync(join(out2, 'proof-app-1.2.3-windows-x64.exe')) : b, cert = peResources(sb).cert;
  check('KUAW_WIN_SIGN_CMD 签名后证书在文件末尾，footer 紧挨在证书前面（pack.c 就是从那里找，单元测试已覆盖）', rs.code === 0 && cert === sb.length - 4096 && payloadOk(sb, footerAt(sb, cert - 128)), [rs.out, cert, sb.length]);
  const res = { icons: [{ size: 256, data: loadIcon().png(256) }], version: [9, 0, 0, 0], strings: { FileDescription: 'x', ProductName: 'x', FileVersion: '9', ProductVersion: '9', LegalCopyright: 'x', OriginalFilename: 'x.exe' } };
  const once = injectPeResources(sb, res), again = injectPeResources(once, res);
  check('对封过包、签过名的 .exe 再写资源：旧载荷和旧证书先切掉，重复写不会越写越大', once.equals(again) && !once.includes('KUAWPACK') && !peResources(once).cert && Object.keys(peResources(once).res[3]).length === 1, [once.length, again.length]);
  const s = checkSums(out); check('Windows SHA256SUMS.txt 摘要对得上', s.ok && s.names.length === 2, s.names);
}
async function extPart() { // --ext keychain 由标准档预编译基底直接满足，无需源码重编译也能写资源并把 JS 封在末尾
  const out = join(REL, 'win-ext'), r = await kuaw(['release', proof, '--target', 'windows', '--ext', 'keychain', '--out', out]), f = join(out, 'proof-app-1.2.3-windows-x64.exe'), b = existsSync(f) ? readFileSync(f) : null, p = b && peResources(b);
  check('带 C 扩展的 Windows 发布包：写入图标和版本信息，JS 完好地封在末尾', r.code === 0 && !!b && !auditPe(f).bad.length && payloadOk(b, footerAt(b, b.length - 128)) && p.imageOk && Object.keys(p.res[3]).length === 6, r.out.slice(-600));
}
async function linuxPart() {
  const out = join(REL, 'linux'), r = [await kuaw(['release', proof, '--slim', '--target', 'linux', '--arch', 'arm64', '--out', out]), await kuaw(['release', proof, '--slim', '--target', 'linux', '--arch', 'x64', '--out', out])], ok = [];
  for (const [deb, arch] of [['arm64', 'arm64'], ['amd64', 'x64']]) {
    const file = join(out, `proof-app_1.2.3_${deb}.deb`), tar = join(out, `proof-app-1.2.3-linux-${arch}.tar.gz`); if (!existsSync(file) || !existsSync(tar)) { ok.push([deb, '没有产物', r.map(x => x.out)]); continue; }
    const b = readFileSync(file), mem = {}; let at = 8;
    while (at < b.length) { const h = b.toString('latin1', at, at + 60), n = +h.slice(48, 58); if (h.slice(58) !== '`\n') break; mem[h.slice(0, 16).trim()] = b.subarray(at + 60, at + 60 + n); at += 60 + n + (n % 2); }
    const dir = join(W, `deb-${deb}`), un = n => { const d = join(dir, n), t = join(dir, `${n}.tgz`); mkdirSync(d, { recursive: true }); writeFileSync(t, mem[`${n}.tar.gz`] ?? ''); spawnSync('tar', ['xpzf', t, '-C', d]); return d; }, C = un('control'), D = un('data');
    const control = readFileSync(join(C, 'control'), 'utf8'), bin = join(D, 'usr/bin/proof-app'), el = audit(bin), eb = readFileSync(bin), desk = readFileSync(join(D, 'usr/share/applications/com.example.proof.desktop'), 'utf8'), png = readFileSync(join(D, 'usr/share/icons/hicolor/256x256/apps/proof-app.png'));
    const md5 = readFileSync(join(C, 'md5sums'), 'utf8').trim().split('\n').every(l => createHash('md5').update(readFileSync(join(D, l.slice(34)))).digest('hex') === l.slice(0, 32)), list = spawnSync('tar', ['tzvf', tar], { encoding: 'utf8' }).stdout;
    const pass = b.toString('latin1', 0, 8) === '!<arch>\n' && Object.keys(mem).join() === 'debian-binary,control.tar.gz,data.tar.gz' && mem['debian-binary'].toString() === '2.0\n' && at === b.length && /^Package: proof-app$/m.test(control) && /^Version: 1\.2\.3$/m.test(control) && control.includes(`\nArchitecture: ${deb}\n`) && control.includes('\nDepends: libc6 (>= 2.28), libgtk-4-1\n') && control.includes('\nMaintainer: Demo <demo@example.com>\n') && (statSync(bin).mode & 0o777) === 0o755 && el.kind === 'ELF' && el.arch === arch && !el.bad.length && !el.leak && el.bytes < 1.2 * 1048576 && payloadOk(eb, footerAt(eb, eb.length - 128)) && desk.includes('\nExec=proof-app\n') && desk.includes('\nName=发布 & 自检\n') && png.readUInt32BE(16) === 256 && md5 && /-rwxr-xr-x[^\n]*\/proof-app\n/.test(list);
    noticed[deb] = sameNotice(join(D, 'usr/share/doc/proof-app/NOTICE.txt')); noticed[`tar-${arch}`] = spawnSync('tar', ['xzOf', tar, `proof-app-1.2.3-linux-${arch}/NOTICE.txt`], { maxBuffer: 1 << 24 }).stdout?.equals(NOTICE);
    if (!pass) ok.push([deb, control, el, desk, list]); note(`Linux ${arch}：.deb ${(b.length / 1024).toFixed(0)} KB，.tar.gz ${(statSync(tar).size / 1024).toFixed(0)} KB`);
  }
  check('Linux .deb（amd64 / arm64）：三个成员顺序正确，0755 的 ELF64、.desktop、图标、md5 全对，便携 .tar.gz 能解', !ok.length, ok);
  const s = checkSums(out); check('分两次往同一个目录出包：SHA256SUMS.txt 两次的产物都在', s.ok && s.names.length === 4, s.names);
}
async function mobilePart() {
  const so = join(W, 'so'); mkdirSync(so); writeFileSync(join(so, 'x.c'), 'int JNI_OnLoad(void *v, void *r) { return 0x10006; }\n');
  const zigEnv = { ...process.env, ZIG_GLOBAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache'), ZIG_LOCAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache') };
  for (const n of [16384, 4096]) await sh('zig', ['cc', '-target', 'aarch64-linux-gnu', '-shared', `-Wl,-z,max-page-size=${n}`, join(so, 'x.c'), '-o', join(so, `p${n}.so`)], { env: zigEnv });
  const out = join(REL, 'android'), r = await kuaw(['release', proof, '--target', 'android', '--prebuilt-android', join(so, 'p16384.so'), '--out', out]), aar = join(out, 'proof-app-1.2.3.aar'), d = join(W, 'aar');
  spawnSync('unzip', ['-q', aar, '-d', d]);
  const has = f => existsSync(join(d, f)), xml = has('AndroidManifest.xml') ? readFileSync(join(d, 'AndroidManifest.xml'), 'utf8') : '';
  check('Android .aar：清单、R.txt、proguard.txt、classes.jar、KuawView.kt、arm64 的 .so 齐全，段对齐 16384', r.code === 0 && xml.includes('package="com.example.proof"') && ['R.txt', 'proguard.txt', 'KuawView.kt'].every(has) && spawnSync('unzip', ['-tq', join(d, 'classes.jar')]).status === 0 && audit(join(d, 'jni/arm64-v8a/libkuaw.so')).pageAlign === 16384 && checkSums(out).ok, r.out);
  noticed.aar = inZip(aar);
  const thin = await kuaw(['release', proof, '--target', 'android', '--prebuilt-android', join(so, 'p4096.so'), '--out', out]), noNdk = { ...process.env, ANDROID_NDK_HOME: join(W, 'no-ndk'), ANDROID_NDK_ROOT: '' }, none = await kuaw(['release', proof, '--target', 'android', '--out', out], { env: noNdk });
  check('4 KB 对齐的 .so 拒收；没有 NDK 又没给现成的库时明确报错，不出一个装上跑不起来的包', thin.code !== 0 && thin.out.includes('16384') && none.code !== 0 && none.out.includes('--prebuilt-android'), [thin.out, none.out]);

  const sdk = spawnSync('xcrun', ['--sdk', 'iphoneos', '--show-sdk-path']).status === 0, io = join(REL, 'ios'), pre = join(W, 'ios-pre');
  if (!sdk) for (const id of ['ios-arm64', 'ios-arm64-simulator']) { mkdirSync(join(pre, id), { recursive: true }); spawnSync('ar', ['rcs', join(pre, id, 'libkuaw.a'), join(so, 'x.c')]); }
  note(`iOS：${sdk ? '本机有 SDK，从源码编译' : '本机没有 iOS SDK，用 --prebuilt-ios 只验打包结构'}`);
  const ri = await kuaw(['release', proof, '--target', 'ios', ...(sdk ? [] : ['--prebuilt-ios', pre]), '--out', io]), xc = join(io, '发布 & 自检.xcframework'), info = existsSync(xc) ? JSON.parse(spawnSync('plutil', ['-convert', 'json', '-o', '-', join(xc, 'Info.plist')], { encoding: 'utf8' }).stdout) : { AvailableLibraries: [] };
  check('iOS .xcframework：Info.plist 登记的每个架构都有静态库和三个头文件，另出 .zip', ri.code === 0 && info.XCFrameworkFormatVersion === '1.0' && info.AvailableLibraries.some(l => l.LibraryIdentifier === 'ios-arm64') && info.AvailableLibraries.every(l => readFileSync(join(xc, l.LibraryIdentifier, l.LibraryPath)).toString('latin1', 0, 8) === '!<arch>\n' && ['kuaw.h', 'kuaw_ext.h', 'ios.h'].every(h => existsSync(join(xc, l.LibraryIdentifier, l.HeadersPath, h)))) && ['kuaw.h', 'kuaw_ext.h', 'ios.h'].every(h => existsSync(join(xc, 'Headers', h))) && spawnSync('unzip', ['-tq', join(io, 'proof-app-1.2.3.xcframework.zip')]).status === 0 && checkSums(io).ok, [ri.out.slice(-800), info]);
  noticed.ios = inZip(join(io, 'proof-app-1.2.3.xcframework.zip'));
}
async function metaPart() {
  const d = join(W, 'meta'); cpSync(proof, d, { recursive: true });
  const pj = JSON.parse(readFileSync(join(d, 'package.json'), 'utf8')), tryWith = async (k, args = ['--target', 'linux']) => { writeFileSync(join(d, 'package.json'), JSON.stringify({ ...pj, ...k, kuaw: { ...pj.kuaw, ...k.kuaw } })); return kuaw(['release', d, ...args, '--out', join(REL, 'meta')]); };
  writeFileSync(join(d, 'wide.png'), Buffer.concat([loadIcon().png(256).subarray(0, 20), Buffer.from([0, 0, 0, 9]), loadIcon().png(256).subarray(24)]));
  const res = [[await tryWith({ version: '1.2' }), '版本号'], [await tryWith({ kuaw: { appId: 'bad id' } }), 'appId'], [await tryWith({ kuaw: { icon: 'wide.png' } }), '正方形'], [await tryWith({}, ['--target', 'windows', '--arch', 'arm64']), 'x64'], [await tryWith({}, ['--target', 'linux', '--arch', 'universal']), 'macOS'], [await tryWith({}, ['--target', 'plan9']), '--target']];
  check('版本号、appId、图标、架构、平台写错时，都在动手之前报清楚', res.every(([r, s]) => r.code !== 0 && r.out.includes(s)), res.map(([r, s]) => [s, r.code, r.out.slice(0, 160)]));
  const bareApp = join(W, '默认'); mkdirSync(join(bareApp, 'src'), { recursive: true }); cpSync(join(proof, 'src'), join(bareApp, 'src'), { recursive: true }); writeFileSync(join(bareApp, 'package.json'), '{"type":"module"}');
  const o = join(REL, 'def'), r = await kuaw(['release', bareApp, '--target', 'linux', '--arch', 'arm64', '--out', o]);
  check('package.json 什么都不写也能出包：版本 0.1.0，中文目录名换成安全的包名', r.code === 0 && existsSync(join(o, 'kuaw-app_0.1.0_arm64.deb')), [r.out, existsSync(o) && readdirSync(o)]);
}
await npmPart(); // 有封包耗时要求，单独跑
await Promise.all([macPart(), winPart(), linuxPart(), mobilePart()]);
check('每种发布包里都带着第三方许可证 NOTICE', Object.keys(noticed).length === 8 && Object.values(noticed).every(Boolean), noticed);
await Promise.all([extPart(), metaPart()]);
finish();
