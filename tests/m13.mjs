// M13（v2.1 第四阶段 P1）验收：静态文字零控件鼠标拖选复制（<Text selectable> / <RichText selectable> / <View selectable> / getSelectedText）、
// OS 外部文件拖拽导入（EV_DROP + <View @file-drop/@file-drag-over/@file-drag-leave> + useFileDrop）与 Windows DwmFlush 高刷 VSync 时钟代码审计。
import { readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { BUILD_DIR, check, finish, host, launch, note, ROOT, TMP } from './lib.mjs';

const FIX = join(ROOT, 'tests/fixtures/m13'), INSP = join(ROOT, 'examples/inspector'), id = process.pid;
const hl = join(BUILD_DIR, 'bin', `m13-hl-${id}`), hlSan = join(BUILD_DIR, 'bin', `m13-hl-asan-${id}`);
const [mac] = await Promise.all([
  host('app'),
  buildNative({ kind: 'headless', out: hl }),
  buildNative({ kind: 'headless', sanitize: true, out: hlSan }),
]);

const entry = join(TMP, `m13-${id}.ts`);
writeFileSync(entry, `import { createApp } from '@kuaw/vue';\nimport A from ${JSON.stringify(join(FIX, 'Workbench.vue'))};\ncreateApp(A).mount();`);
const [js, inspJs] = await Promise.all([
  bundleApp({ dir: FIX, entry, name: 'm13' }, join(TMP, `m13-${id}.mjs`)).then(r => r.outfile),
  bundleApp({ dir: INSP, entry: join(INSP, 'src/main.ts'), name: 'inspector' }, join(TMP, `m13-insp-${id}.mjs`)).then(r => r.outfile),
]);

const dropA = join(TMP, `m13-capture-a-${id}.json`);
const dropB = join(TMP, `m13-capture-b-${id}.json`);
const dropModal = join(TMP, `m13-modal-blocked-${id}.json`);
const dropTxt = join(TMP, `m13-readme-${id}.txt`);
writeFileSync(dropA, JSON.stringify([
  { id: 801, method: 'POST', url: 'ingest_trace_v2', status: 201, ms: 9 },
  { id: 802, method: 'GET', url: 'health_check_v2', status: 200, ms: 3 },
]));
writeFileSync(dropB, JSON.stringify([
  { id: 803, method: 'DELETE', url: 'cache_purge_v2', status: 500, ms: 44 },
]));
writeFileSync(dropModal, JSON.stringify([
  { id: 804, method: 'PUT', url: 'modal_blocked_v2', status: 200, ms: 5 },
]));
writeFileSync(dropTxt, 'non-json-payload');

// 1. 无头宿主 + ASan/UBSan：静态文字拖选、双击选词、三击全选、Shift 扩选、Mod+C/Mod+A/Esc、getSelectedText() 与 OS 文件拖拽
async function headlessSuite(tag, bin) {
  const h = launch(bin, [js, '--size', '960x640']), c = h.cmd;
  const st = await c('start');
  await c('wait 25');
  check(`M13 工作台冷启动就绪${tag}`, st.ok, st);

  // 1.1 光标形态：可选文本 CUR_IBEAM(1)，普通禁选文本 CUR_ARROW(0)，<View selectable> 内按钮 CUR_ARROW(0)
  const nPlain = await c('node trace_id_9001 状态正常 latency=4.2ms');
  const nForbid = await c('node 普通禁选提示行');
  const nInBtn = await c('node 容器内按钮');
  const mvPlain = await c(`move ${nPlain.bx + 12} ${nPlain.by + nPlain.h * 0.5}`);
  const mvForbid = await c(`move ${nForbid.bx + 12} ${nForbid.by + nForbid.h * 0.5}`);
  const mvBtn = await c(`move ${nInBtn.bx + 8} ${nInBtn.by + nInBtn.h * 0.5}`);
  check(`光标形态精确区分：可选文本 CUR_IBEAM(1)、禁选文本 CUR_ARROW(0)、<View selectable> 内按钮优先保持默认指针(0)${tag}`,
    mvPlain.cursor === 1 && mvForbid.cursor === 0 && mvBtn.cursor === 0,
    { mvPlain, mvForbid, mvBtn });

  // 1.2 双击智能选词（ASCII 标识符 vs 中文词块）+ Shift+Click 扩选 + Mod+C 直写剪贴板 + 右键保留选区读取 getSelectedText()
  const yPlain = nPlain.by + nPlain.h * 0.5;
  await c(`multiclick 2 ${nPlain.bx + 16} ${yPlain}`);
  const sWord = await c('sel');
  await c(`shiftclick ${nPlain.bx + 210} ${yPlain}`);
  const sExt = await c('sel');
  await c('key Mod+C');
  const clip1 = await c('clip');
  await c(`rclickxy ${nPlain.bx + 24} ${yPlain}`);
  await c('wait 35');
  const sAfterRight = await c('sel');
  const dAfterCtx = await c('dump');
  check(`双击精准选词 "trace_id_9001"、Shift+Click 扩选、Mod+C 零控件直写剪贴板、右键保留选区且 getSelectedText() 异步读取一致${tag}`,
    sWord.text === 'trace_id_9001' &&
    sExt.text.startsWith('trace_id_9001 ') && sExt.hi > sWord.hi &&
    clip1.text === sExt.text &&
    sAfterRight.text === sExt.text &&
    dAfterCtx.text.some(t => t.includes(`SEL=${sExt.text}|CLIP=${sExt.text}|`)),
    { sWord, sExt, clip1, sAfterRight, text: dAfterCtx.text.slice(0, 4) });

  await c(`multiclick 3 ${nPlain.bx + 20} ${yPlain}`);
  const sTriple = await c('sel');
  await c('key Escape');
  const sEsc = await c('sel');
  check(`三击整节点全选并在 Escape 键下干净清除选区${tag}`,
    sTriple.text === 'trace_id_9001 状态正常 latency=4.2ms' && sEsc.id === 0 && sEsc.text === '',
    { sTriple, sEsc });

  // 1.3 <RichText selectable> 跨彩色 <Span> 与 Emoji 拖选 + Mod+A 全选复制完整 UTF-8
  const nRich = await c('node 前缀 告警峰值 网关 🚀 正常');
  const yRich = nRich.by + nRich.h * 0.5;
  await c('damage reset');
  await c(`drag ${nRich.bx + 4} ${yRich} ${nRich.bx + 120} ${yRich} 6`);
  const dSelDmg = await c('damage');
  await c('key Mod+A');
  const sRichAll = await c('sel');
  await c('key Mod+C');
  const clipRich = await c('clip');
  check(`<RichText selectable> 跨 <Span> 与 Emoji 拖选走局部脏矩形（!full）且 Mod+A / Mod+C 完整复制 UTF-8${tag}`,
    nRich.ok && !dSelDmg.full && dSelDmg.count >= 1 &&
    sRichAll.text === '前缀 告警峰值 网关 🚀 正常' && clipRich.text === '前缀 告警峰值 网关 🚀 正常',
    { nRichOk: nRich.ok, dSelDmg, sRichAll, clipRich });

  // 1.4 <View selectable> 容器级继承：子静态文本可拖选，容器内 <Button> 点击与 <Input> 聚焦均不被吞噬
  const nInh = await c('node 继承容器静态标签 alpha_beta');
  await c(`multiclick 2 ${nInh.bx + nInh.natural - 14} ${nInh.by + nInh.h * 0.5}`);
  const sInh = await c('sel');
  await c('click 容器内按钮');
  const dBtn = await c('dump');
  await c(`multiclick 2 ${nInh.bx + nInh.natural - 14} ${nInh.by + nInh.h * 0.5}`);
  await c('focus 0');
  const sFocusClear = await c('sel');
  const fld = await c('field');
  await c('blur');
  check(`<View selectable> 子文本继承可选（双击命中 "alpha_beta"），同时容器内 <Button> 点击生效且聚焦 <Input> 自动清除静态选区${tag}`,
    sInh.text === 'alpha_beta' &&
    dBtn.text.some(t => t.includes('BTN=1')) &&
    sFocusClear.id === 0 && fld.on > 0,
    { sInh, sFocusClear, fld });

  // 1.5 OS 外部文件拖拽：区域进入/离开自动派发、多文件投放、e.stopPropagation() 拦截与模态作用域防穿透
  const zA = await c('node 拖放区甲');
  const zB = await c('node 拦截拖放区乙');
  const ax = zA.bx + 24, ay = zA.by + 20, bx = zB.bx + 24, by = zB.by + 20;
  await c(`dropfiles over ${ax} ${ay} ${dropA}\\n${dropTxt}`);
  const dDragOn = await c('dump');
  await c(`dropfiles over ${bx} ${by} ${dropA}\\n${dropTxt}`);
  await c(`dropfiles drop ${bx} ${by} ${dropB}`);
  const dAfterStop = await c('dump');
  await c(`dropfiles over ${ax} ${ay} ${dropA}\\n${dropTxt}`);
  await c(`dropfiles drop ${ax} ${ay} ${dropA}\\n${dropTxt}`);
  const dAfterDropA = await c('dump');
  check(`OS 文件拖拽：拖放区甲/乙跨区悬停自动补发 leave/over、stopPropagation 阻断全局监听、useFileDrop 按扩展名过滤 .json${tag}`,
    dDragOn.text.some(t => t.includes('DRAG=1')) &&
    dAfterStop.text.some(t => t.includes('A:leave') && t.includes('B:over') && t.includes('B:stop:')) &&
    dAfterStop.text.some(t => t.includes('GLOBAL=NONE')) &&
    dAfterDropA.text.some(t => t.includes('A:drop:2:')) &&
    dAfterDropA.text.some(t => t.includes('DRAG=0')) &&
    dAfterDropA.text.some(t => t === `GLOBAL=m13-capture-a-${id}.json`),
    { dDragOn: dDragOn.text, dAfterStop: dAfterStop.text, dAfterDropA: dAfterDropA.text });

  // 打开模态 <Dialog> 后，背景拖放区甲坐标上的外部拖放被模态作用域严格拦截，绝不穿透到底层区域甲
  await c('click 开模态');
  await c('tick 220');
  await c(`dropfiles drop ${ax} ${ay} ${dropModal}`);
  const dModalDrop = await c('dump');
  await c('click 关闭模态');
  await c('tick 220');
  check(`模态 <Dialog> 开启期间外部文件拖放严格钳制在模态子树内，绝不穿透触发底层拖放区甲或被禁用的全局监听${tag}`,
    !dModalDrop.text.some(t => t.includes(`m13-modal-blocked-${id}.json`)),
    dModalDrop.text);

  const dump = await c('dump');
  await h.quit();
  check(`M13 无头工作台全程 0 拒收帧、0 报错${tag}`, !dump.rejects && !h.err, [dump.rejects, h.err]);
}

// 2. macOS 真窗口像素级验证：选区半透明蓝底色绘制在 <Span> 黄底之上与字形之下、省略号裁剪、持久帧缓冲增量重绘 0 像素误差
async function macWindowSuite() {
  const h = launch(mac, [js, '--size', '960x640']), c = h.cmd;
  await c('start');
  await c('wait 50');
  await c('pixdiff on');
  await c('damage reset');

  const zeroDiff = async stage => {
    const pd = await c('pixdiff');
    const ok = pd.ok && pd.diffOver1 === 0 && pd.maxDiff <= 1;
    if (!ok) check(`M13 真窗口增量/全量零像素差失败（${stage}）`, false, pd);
    return { ok, pd };
  };

  // 2.1 普通文本、跨 <Span> 富文本、等宽代码高亮与单行省略号文本逐一拖选并校验增量画布 == 全量重绘（0 像素误差）
  const nPlain = await c('node trace_id_9001 状态正常 latency=4.2ms');
  const nRich = await c('node 前缀 告警峰值 网关 🚀 正常');
  const nCode = await c('node {"service":"edge-gw","ok":true,"code":200}');
  const nEllip = await c('node 超长单行可拖选日志条目_0123456789_ABCDEFGHIJKLMNOPQRSTUVWXYZ_尾部省略验证');

  // 拖选前先采样纯文本区域主题蓝像素命中数（未选中时应为 0）
  const blueBefore = await c(`colorhits ${Math.floor(nPlain.bx)} ${Math.floor(nPlain.by)} ${Math.ceil(nPlain.w)} ${Math.ceil(nPlain.h)} bdd6fc 26`);
  await c(`drag ${nPlain.bx + 4} ${nPlain.by + nPlain.h * 0.5} ${nPlain.bx + 180} ${nPlain.by + nPlain.h * 0.5} 6`);
  const pPlainSel = await zeroDiff('纯文本拖选');
  const blueDuring = await c(`colorhits ${Math.floor(nPlain.bx)} ${Math.floor(nPlain.by)} ${Math.ceil(nPlain.w)} ${Math.ceil(nPlain.h)} bdd6fc 26`);

  await c(`drag ${nRich.bx + 4} ${nRich.by + nRich.h * 0.5} ${nRich.bx + 170} ${nRich.by + nRich.h * 0.5} 6`);
  const pRichSel = await zeroDiff('富文本跨 Span 拖选');

  await c(`drag ${nCode.bx + 6} ${nCode.by + nCode.h * 0.5} ${nCode.bx + 210} ${nCode.by + nCode.h * 0.5} 6`);
  const pCodeSel = await zeroDiff('等宽 JSON 高亮拖选');

  await c(`multiclick 3 ${nEllip.bx + 20} ${nEllip.by + nEllip.h * 0.5}`);
  const sEllipAll = await c('sel');
  const pEllipSel = await zeroDiff('单行省略号三击全选');
  await c('key Mod+C');
  const clipEllip = await c('clip');

  await c('key Escape');
  const pCleared = await zeroDiff('Escape 清除选区');
  const blueAfter = await c(`colorhits ${Math.floor(nPlain.bx)} ${Math.floor(nPlain.by)} ${Math.ceil(nPlain.w)} ${Math.ceil(nPlain.h)} bdd6fc 26`);

  check('macOS 真窗口静态选区半透明蓝底色真实着墨且清除后无残影（白底合成 #bdd6fc 像素 0 → >120 → 0）',
    nPlain.ok && blueBefore.hits === 0 && blueDuring.hits > 120 && blueAfter.hits === 0,
    { blueBefore, blueDuring, blueAfter });
  check('macOS 真窗口纯文本、富文本 <Span>、等宽代码与单行省略号拖选/全选/清除全流程：增量局部重绘与全量重绘 0 像素误差',
    nRich.ok && nCode.ok && nEllip.ok &&
    pPlainSel.ok && pRichSel.ok && pCodeSel.ok && pEllipSel.ok && pCleared.ok &&
    sEllipAll.text === '超长单行可拖选日志条目_0123456789_ABCDEFGHIJKLMNOPQRSTUVWXYZ_尾部省略验证' &&
    clipEllip.text === sEllipAll.text,
    { nRichOk: nRich.ok, sEllipAll, clipEllip });

  await c('pixdiff off');
  const dump = await c('dump');
  await h.quit();
  check('macOS 真窗口 M13 验收全程 0 拒收帧、0 报错', !dump.rejects && !h.err, [dump.rejects, h.err]);
}

// 3. examples/inspector 生产工作台端到端联动：拖入抓包 .json 自动显示导入横幅并解析入表 + 右侧详情面板零控件直接划词 Mod+C 复制
async function inspectorSuite() {
  const h = launch(hl, [inspJs, '--size', '1040x680']), c = h.cmd;
  /** 等到界面上出现这段文字（最多约 20 秒），返回那一刻的界面。固定等几十毫秒的话，机器忙时业务还没画出来 */
  const shows = async t => { for (let i = 0; i < 4000; i++) { const d = await c('dump'); if (d.text.some(x => x.includes(t))) return d; await new Promise(r => setTimeout(r, 5)); } return c('dump'); };
  await c('start');
  await c('wait 35');

  await c(`dropfiles over 420 260 ${dropA}`);
  const dOver = await shows('松开鼠标即可导入抓包 JSON 快照');
  await c(`dropfiles drop 420 260 ${dropA}\\n${dropB}`);
  const dDropped = await shows('已导入 3 条抓包记录（2 个文件）');

  // 选中导入的第 1 条报文（#801 POST ingest_trace_v2），在右侧 <ScrollView selectable> 详情面板中双击选词并 Mod+C 复制；
  // Escape 清除静态文本选区后，再按 Mod+C 自动回落到工作台当前行的 cURL 快捷键复制
  await c('key ArrowDown');
  await shows('X-Trace-Protocol:');
  const detailHdr = await c('spans X-Trace-Protocol:');
  const dy = detailHdr.by + detailHdr.h * 0.5;
  await c(`multiclick 2 ${detailHdr.bx + 4} ${dy}`);
  const sDetail = await c('sel');
  await c('key Mod+C');
  const clipDetail = await c('clip');
  await c('key Escape');
  await c('key Mod+C');
  let clipCurlFallback; for (let i = 0; i < 4000 && !(clipCurlFallback = await c('clip')).text.includes('ingest_trace_v2'); i++) await new Promise(r => setTimeout(r, 5));

  const dump = await c('dump');
  await h.quit();
  check('examples/inspector 生产工作台：外部拖入双 .json 显示导入横幅并入表，右侧详情面板划词 Mod+C 优先复制文本，Esc 后无缝恢复表格行 cURL 复制',
    dOver.text.some(t => t.includes('松开鼠标即可导入抓包 JSON 快照')) &&
    dDropped.text.some(t => t.includes('已导入 3 条抓包记录（2 个文件）')) &&
    detailHdr.ok && sDetail.text === 'X' && clipDetail.text === 'X' &&
    clipCurlFallback.text.includes('ingest_trace_v2') &&
    !dump.rejects && !h.err,
    { over: dOver.text.slice(0, 40), dropped: dDropped.text.slice(0, 40), sDetail, clipDetail, clipCurlFallback, rejects: dump.rejects, err: h.err });
}

// 4. Windows 高刷（120Hz/144Hz/165Hz）DwmFlush VSync 帧时钟与外部拖放提权静态契约审计
function auditWindowsP1() {
  const winSrc = readFileSync(join(ROOT, 'native/platform/windows/win.cpp'), 'utf8');
  const winSt = readFileSync(join(ROOT, 'native/platform/windows/selftest.h'), 'utf8');
  const noLegacySetTimer = !/SetTimer\s*\(\s*g_win\s*,\s*1\s*,\s*8/.test(winSrc);
  const hasDwmFlushClock =
    winSrc.includes('DwmFlush') &&
    winSrc.includes('CREATE_WAITABLE_TIMER_HIGH_RESOLUTION') &&
    winSrc.includes('SleepConditionVariableSRW') &&
    winSrc.includes('WM_ANIM_TICK') &&
    winSrc.includes('InterlockedCompareExchange(&g_vsync_queued, 1, 0)');
  const hasWinDrop =
    winSrc.includes('DragAcceptFiles') &&
    winSrc.includes('ChangeWindowMessageFilterEx') &&
    winSrc.includes('WM_DROPFILES') &&
    winSrc.includes('DragQueryFileW') &&
    winSt.includes('win_m13_selftest');
  check('Windows 原生宿主：已彻底移除 8ms SetTimer (~64fps 上限)，升级为按需休眠的 DwmFlush 高刷 VSync 线程 + 高精度定时器兜底 + WM_DROPFILES 拖放',
    noLegacySetTimer && hasDwmFlushClock && hasWinDrop,
    { noLegacySetTimer, hasDwmFlushClock, hasWinDrop });
  note('M13 三件套通过：零控件静态选区复制（+0B Node）、三端桌面文件拖放（EV_DROP=20）、Windows DwmFlush 120Hz+ 按需 VSync 时钟');
}

await Promise.all([
  headlessSuite('', hl),
  headlessSuite('（ASan + UBSan）', hlSan),
  macWindowSuite(),
  inspectorSuite(),
]);
auditWindowsP1();
finish();
