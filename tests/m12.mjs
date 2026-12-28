// M12（v2.1 第三阶段）验收：微内核细粒度脏矩形裁剪（KDamage 4 槽不相交归并）、持久帧缓冲增量局部重绘零像素误差（pixdiff）与黄金像素基线回归（golden）。
import { readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { BUILD_DIR, check, finish, host, launch, note, ROOT, TMP } from './lib.mjs';

const FIX = join(ROOT, 'tests/fixtures/m12'), id = process.pid;
const baseline = JSON.parse(readFileSync(join(FIX, 'golden-baseline.json'), 'utf8'));
const hl = join(BUILD_DIR, 'bin', `m12-hl-${id}`), hlSan = join(BUILD_DIR, 'bin', `m12-hl-asan-${id}`);
const [mac] = await Promise.all([
  host('app'),
  buildNative({ kind: 'headless', out: hl }),
  buildNative({ kind: 'headless', sanitize: true, out: hlSan }),
]);
const entry = join(TMP, `m12-${id}.ts`);
writeFileSync(entry, `import { createApp } from '@kuaw/vue';\nimport A from ${JSON.stringify(join(FIX, 'Golden.vue'))};\ncreateApp(A).mount();`);
const js = (await bundleApp({ dir: FIX, entry, name: 'm12' }, join(TMP, `m12-${id}.mjs`))).outfile;

// 1. 4K 视口（3840×2160）无头宿主 + ASan/UBSan 脏矩形面积、多角分离、5 点归并与整窗升级门禁
async function headlessSuite(tag, bin) {
  const h = launch(bin, [js, '--size', '3840x2160']), c = h.cmd;
  const st = await c('start');
  await c('wait 25');
  const dBoot = await c('damage');
  check(`4K 首帧冷启动标记为整窗重绘（3840×2160）${tag}`, st.ok && dBoot.full && dBoot.count === 1 && Math.abs(dBoot.ratio - 1) < 1e-4, dBoot);

  await c('damage reset');
  await c('click 单改A');
  const dSingle = await c('damage');
  check(`4K 单角徽章更新：仅 1 个局部脏矩形且面积占比 < 0.2%（实测 ${(dSingle.ratio * 100).toFixed(4)}%）${tag}`,
    !dSingle.full && dSingle.count === 1 && dSingle.ratio > 0 && dSingle.ratio < 0.002, dSingle);

  await c('click 双角AB');
  const dDual = await c('damage');
  check(`4K 左上 + 右下对角同时更新：保持 2 个不相交脏矩形，绝不退化为全屏大包围盒（占比 ${(dDual.ratio * 100).toFixed(4)}%）${tag}`,
    !dDual.full && dDual.count === 2 && dDual.ratio < 0.005, dDual);

  await c('click 五处并改');
  const dFive = await c('damage');
  check(`4K 单帧 5 处离散更新：按最小空白膨胀归并为 4 个不相交脏矩形（占比 ${(dFive.ratio * 100).toFixed(4)}%）${tag}`,
    !dFive.full && dFive.count === 4 && dFive.ratio < 0.02, dFive);

  const follow0 = await c('node 下方跟随节点');
  await c('click 文本扩行');
  const follow1 = await c('node 下方跟随节点');
  const dWrap = await c('damage');
  await c('click 文本扩行');
  const follow2 = await c('node 下方跟随节点');
  check(`多行折行扩容推挤兄弟节点并收起：几何位移与新旧包围盒完整纳入局部脏区${tag}`,
    follow1.by > follow0.by + 12 && follow2.by === follow0.by && !dWrap.full && dWrap.ratio < 0.05,
    { y: [follow0.by, follow1.by, follow2.by], dWrap });

  await c('hover 悬停测试块');
  const dHover = await c('damage');
  await c('leave');
  await c('click 显隐矢量');
  const dHide = await c('damage');
  await c('click 显隐矢量');
  const dShow = await c('damage');
  const sv = await c('kindbox 5 0');
  await c(`wheel ${sv.x + 20} ${sv.y + 20} 48`);
  const dScroll = await c('damage');
  check(`悬停热态切换、v-show 显隐矢量图像与 ScrollView 局部滚动全部走局部脏矩形裁剪（累计节省 ${(dScroll.savedRatio * 100).toFixed(2)}% 像素面积）${tag}`,
    !dHover.full && !dHide.full && !dShow.full && !dScroll.full && dScroll.savedRatio > 0.95,
    { dHover, dHide, dShow, dScroll });

  await c('click 切主题');
  const dTheme = await c('damage');
  await c('click 切主题');
  await c('scale 1.5');
  const dScale = await c('damage');
  await c('size 1280 800');
  const dResize = await c('damage');
  check(`页面主题底色切换、DPI 缩放变更与视口尺寸变更均自动升级为安全整窗重绘${tag}`,
    dTheme.full && dScale.full && dResize.full, { dTheme, dScale, dResize });

  const dump = await c('dump');
  await h.quit();
  check(`无头工作台全程 0 拒收帧、0 报错${tag}`, !dump.rejects && !h.err, [dump.rejects, h.err]);
  if (!tag) {
    note(`4K 视口（3840×2160）脏区占比：单角 ${(dSingle.ratio * 100).toFixed(4)}%，对角双更 ${(dDual.ratio * 100).toFixed(4)}%，5 处归并 ${(dFive.ratio * 100).toFixed(4)}%，局部交互累计节省 ${(dScroll.savedRatio * 100).toFixed(2)}%`);
  }
}

// 2. macOS 真窗口持久 sRGB 帧缓冲增量局部重绘 vs 全新整窗重绘逐像素精确等价（0 差异像素）+ 黄金像素基线与 2px 偏移负向检出
async function macWindowSuite() {
  const h = launch(mac, [js, '--size', '960x640']), c = h.cmd;
  await c('start');
  await c('wait 50');
  await c('pixdiff on');
  await c('damage reset');

  const zeroDiff = async stage => {
    const pd = await c('pixdiff');
    const ok = pd.ok && pd.diffOver1 === 0 && pd.maxDiff <= 1 && pd.canvasOver1 === 0; // canvasOver1 比的是真正上屏的那张画布：几张画布轮流用，漏补一块旧画面只有它看得出来
    if (!ok) check(`真窗口增量/全量零像素差失败（${stage}）`, false, pd);
    return { ok, pd };
  };

  const sInit = await zeroDiff('首帧');
  check(`macOS 真窗口首帧多原语画面（${sInit.pd.pw}×${sInit.pd.ph} @ ${sInit.pd.scale}x）增量画布与全量重绘 0 像素误差`, sInit.ok, sInit.pd);

  // 2.1 单角、对角双更、5 点归并、折行扩容与恢复
  await c('click 单改A');
  const dm1 = await c('damage'), p1 = await zeroDiff('单改A');
  await c('click 双角AB');
  const dm2 = await c('damage'), p2 = await zeroDiff('双角AB');
  await c('click 五处并改');
  const dm5 = await c('damage'), p5 = await zeroDiff('五处并改');
  await c('click 文本扩行');
  const pWrap1 = await zeroDiff('文本扩行展开');
  await c('click 文本扩行');
  const pWrap2 = await zeroDiff('文本扩行收起');
  check('真窗口局部徽章、对角双更、5 点归并与多行折行推挤往返：全程局部裁剪且 0 像素残影',
    !dm1.full && dm1.count === 1 && !dm2.full && dm2.count === 2 && !dm5.full && dm5.count === 4 &&
    p1.ok && p2.ok && p5.ok && pWrap1.ok && pWrap2.ok,
    { dm1, dm2, dm5 });

  // 2.2 悬停高亮、<Tooltip> 浮层淡入淡出、useAnimate 缩放着色脉冲动画中途与落定
  await c('hover 悬停测试块');
  const pHov = await zeroDiff('悬停进入');
  await c('hover 脉冲高亮');
  await c('wait 45');
  const pTipIn = await zeroDiff('Tooltip 淡入');
  await c('leave');
  await c('wait 180');
  const pTipOut = await zeroDiff('Tooltip 退场清零');
  void c('click 脉冲高亮');
  await c('wait 45');
  const pPulseMid = await zeroDiff('useAnimate 脉冲中途');
  await c('wait 160');
  const pPulseEnd = await zeroDiff('useAnimate 脉冲落定');
  check('真窗口悬停热态、<Tooltip> 半透明浮层进退场与 useAnimate 缩放/底色插值中途及落定：0 像素误差',
    pHov.ok && pTipIn.ok && pTipOut.ok && pPulseMid.ok && pPulseEnd.ok);

  // 2.3 v-show 显隐矢量与圆角位图、<Select> 弹出选单与关闭、<Dialog> 模态遮罩进退场 + 输入框聚焦打字
  await c('click 显隐矢量');
  const pHide = await zeroDiff('v-show 隐藏 SVG+Image');
  await c('click 显隐矢量');
  const pShow = await zeroDiff('v-show 恢复 SVG+Image');
  await c('click 通道甲');
  await c('wait 180');
  const pSelOpen = await zeroDiff('Select 浮层展开');
  await c('click 通道乙');
  await c('wait 200');
  const pSelPick = await zeroDiff('Select 选定收起');
  await c('click 弹窗');
  await c('wait 40');
  const pDlgMid = await zeroDiff('Dialog 缩放淡入中途');
  await c('wait 200');
  await c('type 零残影校验');
  const pDlgOpen = await zeroDiff('Dialog 落定与输入');
  await c('click 关闭弹窗');
  await c('wait 220');
  const pDlgClose = await zeroDiff('Dialog 退场拆解');
  check('真窗口 v-show 媒体显隐、<Select> 下拉弹层与 <Dialog> 模态遮罩进出场全周期：0 像素残影',
    pHide.ok && pShow.ok && pSelOpen.ok && pSelPick.ok && pDlgMid.ok && pDlgOpen.ok && pDlgClose.ok);

  // 2.4 <Split> 分栏拖拽、<ScrollView> 滚轮、<VirtualTable> 连续滚动、深浅主题热切与原生毛玻璃透明背景局部更新
  const sp = await c('kindbox 6 0');
  await c(`drag ${sp.x + sp.split + 2} ${sp.y + 80} ${sp.x + sp.split - 50} ${sp.y + 80} 5`);
  const pSplit = await zeroDiff('Split 分栏拖拽');
  await c(`drag ${sp.x + sp.split - 48} ${sp.y + 80} ${sp.x + sp.split + 2} ${sp.y + 80} 5`);
  const sv = await c('kindbox 5 0');
  await c(`wheel ${sv.x + 24} ${sv.y + 24} 60`);
  const pWheel = await zeroDiff('ScrollView 滚轮');
  await c(`wheel ${sv.x + 24} ${sv.y + 24} -60`);
  await c('scroll 52 15');
  const pTable = await zeroDiff('VirtualTable 连续滚动');
  await c('scroll -900 1');
  const dmSummary = await c('damage');

  await c('click 切主题');
  await c('wait 30');
  const pDark = await zeroDiff('切换深色主题');
  await c('click 切主题');
  await c('wait 30');
  const pLight = await zeroDiff('切回浅色主题');

  await c('click 切毛玻璃');
  await c('wait 40');
  await c('click 单改A');
  const pGlassPartial = await zeroDiff('毛玻璃透明背景局部徽章更新');
  await c('click 切毛玻璃');
  await c('wait 40');
  const pGlassOff = await zeroDiff('关闭毛玻璃恢复不透明背景');
  check(`真窗口 <Split> 拖拽、<ScrollView> / <VirtualTable> 滚动、深浅主题与毛玻璃透明合成局部刷新：全部 0 像素差异（综合节省 ${(dmSummary.savedRatio * 100).toFixed(1)}%）`,
    pSplit.ok && pWheel.ok && pTable.ok && pDark.ok && pLight.ok && pGlassPartial.ok && pGlassOff.ok,
    dmSummary);

  // 3. 黄金像素区域基线比对（sRGB 色彩均值、墨水占比、抗锯齿边缘能量）+ 负向偏移注入检出验证
  const rich = await c('node 状态 告警 · 延迟 12.5ms 🚀');
  const ax = (await c('axtree')).items;
  const svgItem = ax.find(x => x.label === '对勾矢量');
  const imgItem = ax.find(x => x.label === '黄金棋盘图');
  const tblHdr = await c('node 服务节点');

  const gRich = await c(`golden ${Math.floor(rich.bx - 4)} ${Math.floor(rich.by - 2)} ${Math.ceil(rich.w + 8)} ${Math.ceil(rich.h + 4)}`);
  const gSvg = await c(`golden ${Math.floor(svgItem.x)} ${Math.floor(svgItem.y)} ${Math.ceil(svgItem.w)} ${Math.ceil(svgItem.h)}`);
  const gImg = await c(`golden ${Math.floor(imgItem.x)} ${Math.floor(imgItem.y)} ${Math.ceil(imgItem.w)} ${Math.ceil(imgItem.h)}`);
  const gTbl = await c(`golden ${Math.floor(tblHdr.bx - 60)} ${Math.floor(tblHdr.by - 4)} 260 84`);

  const tol = baseline.tolerances;
  const winScale = Math.max(1, sInit.pd?.scale || 1);
  const matchGolden = (got, ref) =>
    got.ok &&
    Math.abs(got.meanR - ref.meanR) <= tol.meanRgb &&
    Math.abs(got.meanG - ref.meanG) <= tol.meanRgb &&
    Math.abs(got.meanB - ref.meanB) <= tol.meanRgb &&
    Math.abs(got.meanA - ref.meanA) <= tol.meanA &&
    Math.abs(got.inkRatio - ref.inkRatio) <= tol.inkRatio &&
    Math.min(
      Math.abs(got.edgeEnergy - ref.edgeEnergy),
      Math.abs(got.edgeEnergy * winScale - ref.edgeEnergy),
    ) <= Math.max(2.5, ref.edgeEnergy * tol.edgeEnergyRatio);

  check('黄金像素基线 — 内联富文本卡片（<RichText> 红字加粗 + 黄底等宽 <Span> + Emoji）特征吻合',
    matchGolden(gRich, baseline.regions.richCard), { got: gRich, ref: baseline.regions.richCard });
  check('黄金像素基线 — 硬件贝塞尔矢量（<Svg> 翠绿描边对勾）抗锯齿边缘与墨水占比吻合',
    matchGolden(gSvg, baseline.regions.vectorSvg), { got: gSvg, ref: baseline.regions.vectorSvg });
  check('黄金像素基线 — 圆角裁剪四象限位图（<Image fit="cover" rounded-8>）色彩与边界吻合',
    matchGolden(gImg, baseline.regions.roundedImage), { got: gImg, ref: baseline.regions.roundedImage });
  check('黄金像素基线 — <VirtualTable> 表头与首屏数据列抗锯齿排版特征吻合',
    matchGolden(gTbl, baseline.regions.tableHeader), { got: gTbl, ref: baseline.regions.tableHeader });

  // 负向突变检出：对四象限图像左半边界区与富文本分别注入水平像素偏移，断言 FNV-1a 指纹与区域色彩统计均立即报警
  const gQuadLeft0 = await c(`golden ${Math.floor(imgItem.x + 4)} ${Math.floor(imgItem.y + 4)} 20 24 0`);
  const gQuadLeftShift = await c(`golden ${Math.floor(imgItem.x + 4)} ${Math.floor(imgItem.y + 4)} 20 24 4`);
  const gRichShift2px = await c(`golden ${Math.floor(rich.bx - 4)} ${Math.floor(rich.by - 2)} ${Math.ceil(rich.w + 8)} ${Math.ceil(rich.h + 4)} 2`);
  check('黄金像素负向防漏检：2px 字形偏移与象限边界偏移均被 FNV-1a 哈希与色彩均值差（ΔR > 15）当场捕获',
    gRichShift2px.fnv1a !== gRich.fnv1a &&
    gQuadLeftShift.fnv1a !== gQuadLeft0.fnv1a &&
    Math.abs(gQuadLeftShift.meanR - gQuadLeft0.meanR) > 15,
    { richHash: [gRich.fnv1a, gRichShift2px.fnv1a], quadMeanR: [gQuadLeft0.meanR, gQuadLeftShift.meanR] });

  await c('pixdiff off');
  const dump = await c('dump');
  await h.quit();
  check('macOS 真窗口黄金像素回归全程 0 拒收帧、0 报错', !dump.rejects && !h.err, [dump.rejects, h.err]);
  note(`macOS 真窗口（${sInit.pd.pw}×${sInit.pd.ph}）：16 个交互阶段持久增量重绘 vs 全新整窗重绘全部 0 像素差异；黄金指纹 Rich=${gRich.fnv1a} Svg=${gSvg.fnv1a} Img=${gImg.fnv1a}`);
}

// 3. 附加样式（阴影、单边边框、四角圆角、z-index、绝对定位……）：点它、换主题、改窗口，增量重画和整窗重画逐像素一致
async function stylesSuite() {
  const src = join(TMP, `m12-styles-${id}.ts`);
  writeFileSync(src, `import { createApp } from '@kuaw/vue';\nimport A from ${JSON.stringify(join(FIX, 'Styles.vue'))};\ncreateApp(A).mount();`);
  const h = launch(mac, [(await bundleApp({ dir: FIX, entry: src, name: 'm12-styles' }, join(TMP, `m12-styles-${id}.mjs`))).outfile, '--size', '960x640']), c = h.cmd;
  await c('start'); await c('wait 60'); await c('pixdiff on');
  const bad = [], step = async (act, want) => {
    const r = await c(act); await c('wait 60');
    const p = await c('pixdiff'), t = (await h.text()).join('|');
    if (!r.ok || p.diffOver1 || (want && !t.includes(want))) bad.push([act, r.ok, p.diffOver1, t.slice(-60)]);
  };
  await step('hover 红 z-2');
  await step('click 红 z-2', '点中：红 z-2');
  await step('click 绿 z-1', '点中：绿 z-1');
  const nine = await c('node 9'), at = `${nine.x + nine.w - 3} ${nine.y + 4}`; // 角标伸到卡片外面的那个角
  await step(`drag ${at} ${at} 1`, '点中：角标');
  await step('hover 悬停出阴影'); await step('hover 切主题');
  const box = async () => { const b = await c('kindbox 2 0'), w = await c('kindbox 2 2'); return [b.x, b.y, w.x, w.y]; }, was = await box();
  await step('click 切主题');
  const now = await box();
  await step('size 800 500'); await step('leave');
  check('附加样式：叠着的按钮、伸到卡片外面的角标点中的都是看得见的那个；悬停出阴影再移开、点击、换主题、改窗口全程 0 像素残影', !bad.length, bad);
  check('换主题之后，绝对定位、负边距这些还在原位', was.every(Number.isFinite) && was.join() === now.join(), [was, now]);
  check('附加样式的写法都认得，0 拒收帧、0 报错', !(await c('dump')).rejects && !h.err, h.err);
  await h.quit();
}

await Promise.all([
  headlessSuite('', hl),
  headlessSuite('（ASan + UBSan）', hlSan),
  macWindowSuite(),
  stylesSuite(),
]);
finish();
