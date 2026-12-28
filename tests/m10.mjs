// M10（v2.1 第一阶段）验收：C 主线程动画引擎、<Transition> / useAnimate、浮层默认过渡、窗口毛玻璃。
// 数值类的检查都在无头宿主里用虚拟时钟（tick 毫秒数）走，机器忙不忙结果都一样；同一套再在 ASan + UBSan 下跑一遍。
// 帧时钟的启停只有真窗口里才有，在 macOS 宿主上看。
import { writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { ease } from '../packages/runtime/src/anim.ts';
import { BUILD_DIR, check, finish, host, launch, note, ROOT, TMP } from './lib.mjs';

const FIX = join(ROOT, 'tests/fixtures/m10'), id = process.pid;
const hl = join(BUILD_DIR, 'bin', `m10-hl-${id}`), hlSan = join(BUILD_DIR, 'bin', `m10-hl-asan-${id}`);
const [mac] = await Promise.all([host('app'), buildNative({ kind: 'headless', out: hl }), buildNative({ kind: 'headless', sanitize: true, out: hlSan })]);
const entry = join(TMP, `m10-${id}.ts`);
writeFileSync(entry, `import { createApp } from '@kuaw/vue';\nimport A from ${JSON.stringify(join(FIX, 'Motion.vue'))};\ncreateApp(A).mount();`);
const js = (await bundleApp({ dir: FIX, entry, name: 'm10' }, join(TMP, `m10-${id}.mjs`))).outfile;

const close = (a, b, tol = 0.011) => Math.abs(a - b) <= tol;
/** 起一个宿主，等开场动画播完再交出来 */
async function open(bin, env) {
  const h = launch(bin, [js, '--size', '900x700'], env), c = h.cmd;
  h.first = await c('start');
  await c('tick 200');
  await c('wait 10');
  h.anims = async () => (await c('anim')).items;
  h.y = async t => (await c(`node ${t}`)).y;
  /** 等业务把手头的事做完、帧也收完。不推进虚拟时钟 */
  h.idle = async ok => { for (let i = 0; i < 4000; i++) { const d = await c('dump'); if (ok(d)) return d; await new Promise(r => setTimeout(r, 5)); } return c('dump'); };
  h.has = async (t, want = true) => (await h.idle(d => d.text.includes(t) === want)).text.includes(t) === want;
  /** 点一下，等动画状态变成想要的样子再读。click 只保证等到"一帧"，业务手头还有别的更新时等到的可能不是这次点击的那一帧 */
  h.act = async (cmd, ok) => { await c(cmd); for (let i = 0; i < 4000; i++) { const a = await h.anims(); if (ok(a)) return a; await new Promise(r => setTimeout(r, 5)); } return h.anims(); };
  h.logged = async s => { await h.idle(d => d.text.some(x => x === `日志 ${s}`)); return await h.log() === s; };
  h.log = async () => (await h.text()).find(x => x.startsWith('日志')).slice(3);
  return h;
}
// 每个场景各起一个宿主，互不相干，一起跑
const suite = (tag, bin) => Promise.all([
  (async () => { // 1. 进场、退场
    const h = await open(bin), c = h.cmd, base = await c('dump');
    const f = await c('click 开关'), [a0] = await h.anims();
    check(`进场：和插入节点在同一帧里只多一条动画指令，画出来的第一眼就是起点${tag}`, f.ops === 6 && a0?.opacity === 0 && a0.tx === 24 && a0.box[0] === a0.rest[0] + 24, [f.ops, a0]);
    const fr = await c('wait 50'), [a1] = await h.anims();
    check(`播的过程中业务一帧都不用发${tag}`, fr.frames === 0 && a1.opacity > 0.3 && a1.opacity < 0.7, [fr, a1]);
    const t = await c('tick 100');
    check(`播完状态全部释放，回调按顺序来${tag}`, t.done === 1 && !(await h.anims()).length && await h.logged('要进，进了'), [t, await h.log()]);
    const d0 = await c('dump'), [b0] = await h.act('click 开关', a => a[0]?.inert), gone = await c('dump'), ax = (await c('axtree')).items.some(x => x.label === '条件内容');
    check(`退场：从下令那一刻起就点不到、读屏读不到、找不到，但还画着${tag}`, !gone.text.includes('条件内容') && !ax && b0.inert && b0.opacity === 1 && gone.live === d0.live, [b0, gone.live, d0.live]);
    await c('tick 40');
    const [b1] = await h.anims();
    await c('tick 70');
    const end = await h.idle(d => d.live === base.live);
    check(`退场播完业务才删节点，删之前停在终点不闪回${tag}`, close(b1.opacity, 0.6) && end.live === base.live && !(await h.anims()).length && await h.logged('要进，进了，要退，退了'), [b1, end.live, base.live, await h.log()]);

    await h.act('click 显隐', a => a[0]?.inert); await c('tick 30');
    const [s0] = await h.anims(), [s1] = await h.act('click 显隐', a => a[0] && !a[0].inert);
    await c('tick 50');
    const [s2] = await h.anims();
    check(`v-show 退到一半又打开：从当前位置接着走，一点不跳${tag}`, close(s0.opacity, 0.7) && s1.opacity === s0.opacity && s1.ty === s0.ty && !s1.inert && close(s2.opacity, 0.85), [s0, s1, s2]);
    await c('tick 60');
    await h.act('click 显隐', a => a[0]?.inert); await c('tick 110');
    await h.idle(d => !d.text.includes('显隐内容'));
    for (let i = 0; i < 400 && (await h.anims())[0]?.active; i++);
    check(`v-show 退完：藏起来了，不占位置${tag}`, (await c('node 显隐内容')).ok === false, await c('node 显隐内容'));
    await h.act('click 显隐', a => a[0] && !a[0].inert); await c('tick 110');

    // v-if 打断时 Vue 会换一个新节点，走到哪了由 JS 按真实时间估；无头宿主的动画走虚拟时钟，机器忙时两边会差几十毫秒。
    // 所以用一段 4 秒的动画，差 400 毫秒以内都算对（真窗口里两边是同一个钟，没有这个差）
    await h.act('click 慢开关', a => a[0]?.inert); await c('wait 1600');
    const [v0] = await h.anims(), [v1] = await h.act('click 慢开关', a => a[0] && !a[0].inert);
    check(`v-if 退到一半又打开：新节点接着旧节点的样子走，不从头开始${tag}`, close(v0.opacity, 0.6) && !v1.inert && close(v1.opacity, v0.opacity, 0.1) && close(v1.tx, v0.tx, 2.4), [v0, v1]);
    await c('tick 4000');
    check(`没有报错、没有拒收${tag}`, !h.err && !(await c('dump')).rejects, h.err);
    await h.quit();
  })(),
  (async () => { // 2. 折叠面板、互换、子随父走
    const h = await open(bin), c = h.cmd, y0 = await h.y('面板下面');
    await c('click 折叠');
    const y1 = await h.y('面板下面');
    await h.idle(d => d.text.includes('面板一'));
    let mid; for (let i = 0; i < 200 && !(mid = (await h.anims())[0])?.active; i++) await new Promise(r => setTimeout(r, 5));
    await c('tick 50');
    const y2 = await h.y('面板下面'), txt = await c('node 面板一');
    await c('tick 60');
    const y3 = await h.y('面板下面'), full = y3 - y0;
    check(`折叠面板展开：从 0 高度起步，一半时间走一半路，落定正好是自然高度，折行的文字也算进去了${tag}`, y1 - y0 < 5 && close(y2 - y0 - 2, full / 2, 3) && full > 80 && !(await h.anims()).length && txt.h > 15, { y0, y1, y2, y3, txt });
    await h.act('click 折叠', a => a[0]?.inert); await c('tick 50');
    const y4 = await h.y('面板下面');
    await c('tick 60');
    let y5; for (let i = 0; i < 4000 && (y5 = await h.y('面板下面')) !== y0; i++) await new Promise(r => setTimeout(r, 5)); // 播完之后业务还要把它藏起来，那道间距才收掉
    check(`收起：下面的内容跟着上来，收完回到原位${tag}`, close(y4 - y0 - 2, full / 2, 3) && y5 === y0, [y0, y4, y5]);
    const [out] = await h.act('click 互换', a => a[0]?.inert); await c('tick 50');
    const both = await c('dump');
    await c('tick 60');
    const swapped = await h.has('乙面');
    const [into] = await h.act('wait 0', a => a[0]);
    check(`out-in：旧的退完新的才进，进退时长可以分开写${tag}`, out.dur === 60 && into?.dur === 100 && !both.text.includes('乙面') && swapped && (await c('dump')).live === both.live, both.text);
    await c('tick 110');
    const b0 = await c('dump');
    await h.act('click 子退场', a => a[0]?.inert); await c('tick 20');
    await h.act('click 父开关', a => !a.length);
    const left = await c('anim');
    await c('tick 200'); await c('wait 20');
    const after = await c('dump');
    check(`子节点退到一半，父节点整个没了：动画跟着释放，不来迟到的通知，也不报错${tag}`, !left.items.length && !left.animating && after.live < b0.live && !after.rejects && !h.err, [left, after.rejects, h.err]);
    await h.quit();
  })(),
  (async () => { // 3. 连续快速开关
    const h = await open(bin), c = h.cmd, base = await c('tree');
    /** 等退场的节点都收完。边等边让虚拟时钟往前走：机器慢时业务的最后几帧来得晚，时钟停着的话动画永远播不完 */
    const settle = async () => { let d; for (let i = 0; i < 800 && (d = await c('dump')).live !== base.live; i++) await c('wait 25'); return d; };
    for (let i = 0; i < 100; i++) { await c('clickasync 开关'); await c('clickasync 显隐'); await c('clickasync 折叠'); await c(`tick ${i % 7 * 9}`); }
    await c('wait 400'); await c('wait 100');
    const first = await settle();
    const top1 = (await c('tree')).top;
    for (let i = 0; i < 100; i++) { await c('clickasync 开关'); await c('clickasync 显隐'); await c('clickasync 折叠'); await c(`tick ${i % 5 * 13}`); }
    await c('wait 400'); await c('wait 100');
    const second = await settle(), top2 = (await c('tree')).top;
    check(`三种过渡同时连点 100 次、再 100 次：节点一个不漏，最大编号不涨（${top1} → ${top2}），0 帧被拒收${tag}`, first.live === base.live && second.live === base.live && top2 <= top1 && !second.rejects && !h.err && !(await h.anims()).length, { live: [base.live, first.live, second.live], top: [top1, top2], rejects: second.rejects, err: h.err });
    await h.quit();
  })(),
  (async () => { // 4. 浮层
    const h = await open(bin), c = h.cmd, base = await c('dump');
    await c('focus 0'); await c('blur');
    await c('click 弹窗');
    const up = await h.idle(d => d.field && d.modal), a = await h.anims();
    await c('type 快手'); await c('mark ni');
    const fMid = await c('field'), dMid = await c('dump');
    await c('tick 160');
    const fEnd = await c('field'), dEnd = await c('dump');
    check(`<Dialog> 打开：遮罩淡入、卡片缩放，两段都由宿主播；焦点马上就有${tag}`, a.length === 2 && a.some(x => x.mask === 1) && a.some(x => x.mask === 9) && up.modal > 0, [a, up.modal]);
    check(`弹窗还在淡入时系统输入框先遮着，但敲的字、半截拼音都没丢，落定后露出来${tag}`, !dMid.shown && dEnd.shown && fMid.value === '快手ni' && fEnd.value === '快手ni' && fEnd.marked, [dMid.shown, dEnd.shown, fMid, fEnd]);
    await c('key Escape'); await c('type 快手'); // 第一下 Esc 归输入法
    await c('click 确定');
    const now = await h.idle(d => !d.modal), back = await c('field');
    check(`<Dialog> 关掉的当帧就解除模态、归还焦点，不等退场播完${tag}`, now.modal === 0 && back.hint === '搜索' && (await c('anim')).animating && !now.text.includes('对话框'), [now.modal, back]);
    const under = await c('click 清空');
    check(`退场中的弹窗不挡点击${tag}`, under.ok, under);
    await c('tick 200');
    const closed = await h.idle(d => d.live === base.live);
    check(`退场播完全部拆掉${tag}`, closed.live === base.live && !(await h.anims()).length, [closed.live, base.live]);
    for (let i = 0; i < 20; i++) { await c('clickasync 弹窗'); await c('wait 25'); await c('key Escape'); await c('key Escape'); await c(`wait ${i % 3 * 20}`); }
    await c('wait 300');
    const many = await h.idle(d => d.live === base.live);
    check(`弹窗连开连关 20 次：不留残骸、模态已解除${tag}`, many.live === base.live && !many.modal && !many.rejects && !h.err, [many.live, base.live, many.modal, h.err]);

    const trig = await c('node 弹层');
    await c('click 弹层'); await h.has('弹层内容'); await c('wait 20'); await c('tick 200');
    const pop = await c('node 弹层内容');
    check(`<Popover> 缩放着进来也不影响定位：贴着触发按钮${tag}`, pop.ok && close(pop.bx - 7, trig.bx, 20) && Math.abs(pop.by - trig.by) < 120, [trig, pop]);
    await c('clickasync 弹层内容'); await c('wait 20'); // 文字不响应点击，不会有新帧，用 click 会干等到超时
    const still = (await c('dump')).text.includes('弹层内容');
    await c('key Escape'); await c('tick 150'); check(`点弹层里面不会关掉它，Esc 才关${tag}`, still && await h.has('弹层内容', false), still);
    await c('click 甲'); await h.has('乙项'); await c('tick 60'); await c('click 乙项');
    const picked = await h.idle(d => d.text.includes('乙项') && d.live <= base.live + 12);
    await c('tick 200');
    const sel = await h.idle(d => d.live === base.live);
    check(`<Select> 弹出途中就能选，选完收起${tag}`, picked.text.includes('乙项') && sel.live === base.live && sel.text.filter(x => x === '乙项').length === 1, [picked.text.slice(-4), sel.live]);
    await c('hover 悬停这里'); const tip = await h.has('提示文字'), ta = await h.anims();
    await c('leave'); const off = await h.has('提示文字', false);
    await h.act('wait 0', a => a[0]?.inert);
    await c('tick 150');
    check(`<Tooltip> 只淡入淡出${tag}`, tip && off && ta.length === 1 && ta[0].mask === 1 && (await h.idle(d => d.live === base.live)).live === base.live, ta);
    await c('click 裸浮层'); const rawIn = await h.has('裸浮层内容'), ra = await h.anims();
    check(`直接用 <Overlay> 默认没有动画，和以前一样${tag}`, rawIn && !ra.length, ra);
    await h.quit();
  })(),
  (async () => { // 5. useAnimate、毛玻璃、业务线程卡住
    const h = await open(bin), c = h.cmd, wait = async s => (await h.idle(d => d.text.some(x => x.startsWith('日志') && x.includes(s)))).text.find(x => x.startsWith('日志'));
    await h.act('click 高亮', a => a[0]); await c('tick 50');
    const [hi] = await h.anims();
    await c('tick 60'); await wait('闪');
    check(`useAnimate 高亮：底色从黄渐变回自己的颜色，播完释放${tag}`, hi.bg === '99b34dff' && !(await h.anims()).length, hi);
    await h.act('click 放大', a => a[0]); await c('tick 100'); await wait('停 true');
    for (let i = 0; i < 400 && !(await h.anims())[0]?.active; i++);
    const [big] = await h.anims();
    await c('tick 110'); await wait('回 true');
    check(`hold 停在终点，下一段从那里接着走${tag}`, big.scale > 1.4 && !(await h.anims()).length, big);
    await h.act('click 打断', a => a[0]?.active); await c('tick 110');
    check(`同一节点来了新的一段：旧的 await 得到 false，新的得到 true${tag}`, (await wait('断')).includes('断 false true'), await h.log());
    await h.act('click 抖动', a => a[0]); await h.act('click 取消', a => !a.length);
    check(`取消：当场回到原位，await 得到 false${tag}`, (await wait('抖')).includes('抖 false') && !(await h.anims()).length, await h.log());
    await c('click 毛玻璃');
    const g = await h.idle(d => d.text.includes('材质 1111'));
    check(`setWindowBackdrop 四种材质都送到了宿主，切回 none 复位${tag}`, g.text.includes('材质 1111') && (await c('wininfo')).backdrop === 0, g.text.find(x => x.startsWith('材质')));
    await h.act('click 开关', a => a[0]);
    await c('post 91 0 1200'); // 业务线程空转 1.2 秒
    const t0 = Date.now(), stuck = await c('tick 120'), took = Date.now() - t0;
    check(`业务线程卡死时动画照样播完${tag}`, stuck.done === 1 && !stuck.animating && took < 600, [stuck, took]);
    await h.quit();
  })(),
  (async () => { // 6. 减弱动态效果
    const h = await open(bin, { KUAW_REDUCE_MOTION: '1' }), c = h.cmd, base = await c('dump');
    await c('click 开关');
    const on = await h.has('条件内容'), a = await c('anim');
    await c('click 弹窗');
    const dlg = await h.idle(d => d.modal && d.shown);
    await c('click 确定'); await c('click 开关'); await c('click 折叠');
    await h.has('面板一');
    let y; for (let i = 0; i < 400 && !((y = await h.y('面板下面')) > 250); i++) await new Promise(r => setTimeout(r, 5));
    await c('click 折叠');
    const end = await h.idle(d => d.live === base.live);
    check(`减弱动态效果：全部直接到位，回调、焦点、卸载一样不少${tag}`, on && a.reduce && !a.items.length && dlg.shown && y > 250 && end.live === base.live && !end.rejects && !h.err, [a, dlg.shown, y, end.live, base.live, h.err]);
    await h.quit();
  })(),
]);
await Promise.all([suite('', hl), suite('（ASan + UBSan）', hlSan)]);

{ // 7. JS 那份缓动曲线和 C 端的一样：同一条动画，C 端走到哪、JS 算出来在哪，逐点比
  const h = await open(hl), c = h.cmd, worst = [];
  await h.act('click 抖动', a => a[0]); // 弹簧，80 毫秒，x 从 -8 回到 0
  for (let i = 1; i < 16; i++) { await c('tick 5'); const [a] = await h.anims(); worst.push(Math.abs(a.tx - (-8 + 8 * ease('spring', i * 5 / 80)))); }
  await h.quit();
  check('JS 估算用的缓动曲线和 C 端一致，最大误差 < 0.01 像素', Math.max(...worst) < 0.01, worst);
}
{ // 网页写法搬过来：说清楚为什么没反应，只说一次
  const web = join(TMP, `m10-web-${id}.ts`);
  writeFileSync(web, "import { createApp, h, Transition } from 'vue';\nconst T = (p: any) => h(Transition as any, p, () => h('view', [h('text', '好')]));\ncreateApp({ render: () => h('view', [T({ name: 'fade', enterActiveClass: 'x' }), T({ name: 'slide' })]) }).mount();");
  const h = launch(hl, [(await bundleApp({ dir: FIX, entry: web, name: 'm10-web' }, join(TMP, `m10-web-${id}.mjs`))).outfile]);
  await h.cmd('start'); await h.cmd('wait 20');
  const said = h.err.match(/不起作用/g) ?? [];
  check('写了 CSS 类名：内容照常显示，并提醒一次换成 preset', (await h.text()).includes('好') && said.length === 1 && h.err.includes('name、enterActiveClass'), h.err);
  await h.quit();
}
{ // 8. macOS 真窗口：帧时钟有动画才开，播完就停
  const h = launch(mac, [js]), c = h.cmd;
  await c('start'); await c('wait 500');
  const s0 = await c('anim'); await c('wait 400');
  const s1 = await c('anim');
  check('静止时帧时钟是关的，400 毫秒里一次都没醒', !s0.clock && !s0.animating && s1.steps === s0.steps && s1.draws === s0.draws, [s0, s1]);
  void c('click 弹窗'); await c('wait 40');
  const run = await c('anim');
  await c('wait 400');
  const done = await c('anim'), n = done.steps - s1.steps, avg = (done.totalMs - s1.totalMs) / n;
  check('来了动画帧时钟跟着显示器走，播完自己停', run.clock && run.vsync && run.items.length === 2 && !done.clock && !done.items.length && n >= 5, [run, done]);
  note(`macOS 真窗口：弹窗 150 毫秒走了 ${n} 步，每步（算动画 + 重画）平均 ${avg.toFixed(2)} ms，最长 ${done.maxMs.toFixed(2)} ms`);
  const d = await c('dump');
  check('弹窗落定后系统输入框露出来，可以直接打字', d.shown && (await c('type 你好')).ok && (await c('field')).value === '你好', d.shown);
  await c('click 确定'); await c('wait 300'); // 弹窗开着时点不到后面的按钮
  await c('click 毛玻璃'); await c('wait 200');
  const g = await c('dump');
  check('四种材质切一圈：每次都成功，切回来窗口恢复不透明', g.text.includes('材质 1111') && (await c('anim')).glass === 0 && !h.err, [g.text.find(x => x.startsWith('材质')), h.err]);
  await h.quit();
}
finish();
