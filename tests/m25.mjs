// M25 多窗口（<Window>）。每个窗口有自己的尺寸、缩放、输入框，用 win 命令切。同一套步骤跑三遍：无头、无头 ASan + UBSan、macOS 真窗口。
import { writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { BUILD_DIR, check, finish, host, launch, ROOT, TMP } from './lib.mjs';

const id = process.pid, FIX = join(ROOT, 'tests/fixtures/m25'), hl = join(BUILD_DIR, 'bin', `m25-hl-${id}`), hlSan = join(BUILD_DIR, 'bin', `m25-hl-asan-${id}`);
const [mac] = await Promise.all([host('app'), buildNative({ kind: 'headless', out: hl }), buildNative({ kind: 'headless', sanitize: true, out: hlSan })]);
const entry = join(TMP, `m25-${id}.ts`);
writeFileSync(entry, `import { createApp } from '@kuaw/vue';\nimport A from ${JSON.stringify(join(FIX, 'App.vue'))};\ncreateApp(A).mount();`);
const js = (await bundleApp({ dir: FIX, entry, name: 'm25' }, join(TMP, `m25-${id}.mjs`))).outfile;

async function suite(tag, bin, args = ['--scale', '2']) {
  const h = launch(bin, [js, '--size', '900x600', ...args]), c = h.cmd;
  /** 切到 win 号窗口，等到它的文字满足条件（最多约 20 秒）。返回那一刻的文字 */
  const sees = async (win, ...want) => {
    let t = [];
    for (let i = 0; i < 4000; i++) {
      if ((await c(`win ${win}`)).ok) { t = await h.text(); if (want.every(w => t.some(x => x.includes(w)))) return { ok: true, t }; }
      await new Promise(r => setTimeout(r, 5));
    }
    return { ok: false, want, t };
  };
  const wins = async n => { let w; for (let i = 0; i < 4000 && (w = await c('win')).count !== n; i++) await new Promise(r => setTimeout(r, 5)); return w; };
  const on = async (win, cmd) => { await c(`win ${win}`); return c(cmd); };
  await c('start');
  const m0 = await sees(0, '主视口 900×600', '面板 第 1 次建');
  await on(0, 'click 开关窗口');
  await wins(2);
  const w1 = await sees(1, '副窗口 次数 0', '副视口 420×320'), info = await c('win'), back = await on(0, 'dump');
  check(`挂上 <Window> 就开一个窗口：标题、大小对，两边的内容互不混进来${tag}`, m0.ok && w1.ok && info.title === '日志' && info.w === 420 && info.h === 320 && !back.text.some(x => x.includes('副窗口')) && !w1.t.some(x => x.includes('主窗口')), [m0, w1, info]);

  await on(1, 'click 副窗口加一');
  const a1 = await sees(0, '次数 1'), a2 = await sees(1, '副窗口 次数 1');
  await on(0, 'click 改标题');
  await sees(0, '次数 2');
  let t; for (let i = 0; i < 4000 && (t = await on(1, 'win')).title !== '日志 2'; i++) await new Promise(r => setTimeout(r, 5));
  check(`同一份数据：副窗口里点按钮主窗口跟着变，主窗口改标题副窗口跟着改，大小不动${tag}`, a1.ok && a2.ok && t.title === '日志 2' && t.w === 420, [a1, a2, t]);

  await on(1, 'size 300 280');
  const v1 = await sees(1, '副视口 300×280'), v0 = await sees(0, '主视口 900×600');
  await on(1, 'click 副改大小');
  const v2 = await sees(1, '副视口 500×360', '500×360');
  check(`useViewport 给自己窗口的大小；useWindow 只改自己的窗口${tag}`, v1.ok && v0.ok && v2.ok && (await on(0, 'win')).w === 900, [v1, v0, v2]);
  await on(1, 'click 副挪位置');
  const mv = await sees(1, '挪后 500×360'), after = await on(1, 'win');
  check(`setBounds 只给位置：大小不动${tag}`, mv.ok && after.w === 500 && after.h === 360, [mv, after]); // macOS 曾经缩到最小，Windows 曾经变成 960×640

  await on(1, 'click 副弹窗');
  const d1 = await sees(1, '副对话框内容'), d0 = await on(0, 'dump');
  await on(0, 'click 改标题');
  const free = await sees(0, '次数 3');
  await on(1, 'key F5'); await on(0, 'key F5');
  const key0 = await sees(0, '记录 主刷新');
  check(`副窗口开对话框：弹在副窗口里，主窗口照样能点、快捷键照样灵${tag}`, d1.ok && !d0.text.some(x => x.includes('对话框内容')) && free.ok && key0.ok, [d1, free, key0]);
  await on(1, 'click 副知道了');
  for (let i = 0; i < 4000 && (await on(1, 'dump')).text.some(x => x.includes('副对话框内容')); i++) await new Promise(r => setTimeout(r, 5));
  await on(1, 'key F5');
  const key1 = await sees(0, '记录 副刷新');
  await on(1, 'key F6');
  const g = await sees(0, '记录 主全局'); // 两份都注册了 global，先注册的后叫，所以留下的是主窗口那份
  check(`快捷键只在按下的那个窗口里响；写了 global 的到处都响${tag}`, key1.ok && g.ok, [key1, g]);
  await on(1, 'click 副甲');
  const s1 = await sees(1, '副乙'), s0 = await on(0, 'dump');
  check(`下拉菜单弹在自己的窗口里${tag}`, s1.ok && !s0.text.some(x => x.includes('副乙')), s1);
  await on(1, 'key Escape');

  await on(0, 'focus 0'); await on(0, 'type 甲');
  await on(1, 'focus 0'); await on(1, 'type 乙');
  const f0 = (await on(0, 'dump')).field, f1 = (await on(1, 'dump')).field;
  check(`两个窗口的输入框各开各的，互不抢${tag}`, f0 > 0 && f1 > 0 && f0 !== f1, [f0, f1]);
  await on(1, 'winfocus');
  const fo = await sees(0, '键盘在副');
  await on(0, 'winfocus');
  check(`窗口切到前台、切走：@focus、@blur 都来${tag}`, fo.ok && (await sees(0, '键盘在主')).ok, fo);

  // 面板搬过去、搬回来
  await on(0, 'click 搬面板');
  const p1 = await sees(1, '面板 第 1 次建'), p0 = await on(0, 'dump');
  await on(0, 'click 切主题');
  await on(1, 'winclose');
  const w = await wins(1), p2 = await sees(0, '面板 第 1 次建');
  check(`面板搬到副窗口、再随着关窗口收回主窗口：一次都没重建${tag}`, p1.ok && !p0.text.some(x => x.includes('面板 第')) && w.count === 1 && p2.ok, [p1, w, p2]);

  await on(0, 'click 拦住关闭'); await on(0, 'click 开关窗口');
  await wins(2); await sees(1, '副窗口');
  await on(1, 'winclose');
  const kept = await sees(0, '问过 1');
  check(`写了 :open 的窗口：点关闭只通知，不会自己关${tag}`, kept.ok && (await on(0, 'win')).count === 2, kept);
  const live = [];
  for (let i = 0; i < 30; i++) { // 反复开关
    await on(0, 'click 开关窗口'); await wins(1);
    if (i % 10 === 9) live.push((await on(0, 'tree')).live);
    await on(0, 'click 开关窗口'); await wins(2);
  }
  await on(0, 'click 开关窗口'); await wins(1);
  check(`反复开关 30 次：节点一个不漏，0 帧被拒收，0 报错${tag}`, new Set(live).size === 1 && !(await on(0, 'dump')).rejects && !h.err, [live, h.err]);
  await h.quit();
}
// 真窗口上画得对不对：两个窗口来回操作，每一步都拿增量画出来的和整窗重画的逐像素比
async function pixels() {
  const h = launch(mac, [js, '--size', '900x600']), c = h.cmd, bad = [];
  const on = async (win, cmd) => { await c(`win ${win}`); return c(cmd); };
  await c('start'); await c('wait 60');
  await on(0, 'click 开关窗口'); await c('wait 120');
  const two = await on(1, 'win');
  await on(0, 'pixdiff on'); await on(1, 'pixdiff on');
  for (const [win, act] of [[1, 'click 副窗口加一'], [0, 'click 改标题'], [1, 'hover 副窗口加一'], [0, 'hover 切主题'], [1, 'click 副弹窗'], [0, 'click 搬面板'], [0, 'click 切主题'], [1, 'click 副知道了'], [1, 'focus 0'], [1, 'type 你好'], [0, 'click 搬面板'], [1, 'size 520 400'], [0, 'click 切主题']]) {
    const r = await on(win, act); await c('wait 60');
    const a = await on(0, 'pixdiff'), b = await on(1, 'pixdiff');
    if (!r.ok || a.diffOver1 || b.diffOver1 || a.canvasOver1 || b.canvasOver1) bad.push([win, act, r.ok, a.diffOver1, a.canvasOver1, b.diffOver1, b.canvasOver1]);
  }
  await on(1, 'hover 副弹窗'); await c('wait 30'); // 先把鼠标移进副窗口：主窗口里原来悬停的按钮要变回去，那一次重画是应该的
  await on(0, 'damage reset'); await on(1, 'damage reset');
  await on(1, 'hover 副窗口加一'); await c('wait 30');
  const quiet = await on(0, 'damage'), busy = await on(1, 'damage');
  check('macOS 真窗口：开出来的是两个系统窗口；13 步操作里两个窗口都和整窗重画一个像素不差', two.system && two.count === 2 && !bad.length, [two, bad]);
  check('macOS 真窗口：在副窗口里动鼠标，主窗口一次都不重画', quiet.batches === 0 && busy.batches > 0, [quiet.batches, busy.batches]);
  await h.quit();
}
// 真 WKWebView 跟着面板搬窗口
async function web() {
  const src = join(TMP, `m25-web-${id}.ts`), out = join(BUILD_DIR, 'bin', `m25-web-${id}`);
  writeFileSync(src, `import { createApp } from '@kuaw/vue';\nimport A from ${JSON.stringify(join(FIX, 'Web.vue'))};\ncreateApp(A).mount();`);
  const bundle = (await bundleApp({ dir: FIX, entry: src, name: 'm25-web' }, join(TMP, `m25-web-${id}.mjs`))).outfile;
  await buildNative({ kind: 'app', test: true, exts: ['webview'], bundle, out });
  const h = launch(out, ['--size', '700x500']), c = h.cmd;
  const on = async (win, cmd) => { await c(`win ${win}`); return c(cmd); };
  const wait = async (win, ok) => { let r; for (let i = 0; i < 1000; i++) { r = await on(win, 'win'); if (r.ok && await ok(r)) return r; await c('wait 20'); } return { ...r, timeout: true }; };
  /** 点“读页面”，直到读出来的结果是想要的 */
  const page = async want => { for (let i = 0; i < 200; i++) { await on(0, 'click 读页面'); await c('wait 60'); if ((await on(0, 'dump')).text.some(t => t.includes(want))) return true; } return false; };
  await c('start'); await c('wait 100');
  const a = [await wait(0, r => r.count === 2 && r.views === 2), await page('还是那一个')];
  await on(0, 'click 搬网页');
  const b = [await wait(1, r => r.views === 2), await on(0, 'win'), await page('还是那一个')];
  await on(1, 'winclose');
  const d = [await wait(0, r => r.count === 1 && r.views === 2), await page('还是那一个')];
  check('真 WKWebView 跟着面板搬到副窗口，再随着关窗口收回来：视图真的换了窗口，页面没有重新加载', !a[0].timeout && a[1] && !b[0].timeout && b[1].views === 1 && b[2] && !d[0].timeout && d[1] && !h.err, { a, b, d, err: h.err });
  await h.quit();
}
await Promise.all([web(), suite('', hl), suite('（ASan + UBSan）', hlSan), suite('（macOS 真窗口）', mac, []), pixels()]);
finish();
