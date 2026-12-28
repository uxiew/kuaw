// M25 多窗口（<Window>）。无头宿主里每个窗口有自己的尺寸、缩放、输入框，用 win 命令切；普通版和 ASan + UBSan 版各跑一遍。
import { writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { BUILD_DIR, check, finish, launch, ROOT, TMP } from './lib.mjs';

const id = process.pid, FIX = join(ROOT, 'tests/fixtures/m25'), hl = join(BUILD_DIR, 'bin', `m25-hl-${id}`), hlSan = join(BUILD_DIR, 'bin', `m25-hl-asan-${id}`);
await Promise.all([buildNative({ kind: 'headless', out: hl }), buildNative({ kind: 'headless', sanitize: true, out: hlSan })]);
const entry = join(TMP, `m25-${id}.ts`);
writeFileSync(entry, `import { createApp } from '@kuaw/vue';\nimport A from ${JSON.stringify(join(FIX, 'App.vue'))};\ncreateApp(A).mount();`);
const js = (await bundleApp({ dir: FIX, entry, name: 'm25' }, join(TMP, `m25-${id}.mjs`))).outfile;

async function suite(tag, bin) {
  const h = launch(bin, [js, '--size', '900x600', '--scale', '2']), c = h.cmd;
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
await Promise.all([suite('', hl), suite('（ASan + UBSan）', hlSan)]);
finish();
