// M4 跨平台纯 C 无头测试宿主（kuaw-headless）全链路验收：
// 1. 编译 macOS arm64/x64 与 Windows x64 两端无头宿主，审计零 GUI 动态库依赖、零本机路径泄漏；
// 2. 在无 AppKit / WindowServer 参与下跑完 25 项 Vue/TSX 特性矩阵 + inspector 工作台 + mix 混写 + kuaw dev --host 子进程管道；
// 3. 验证 stderr 100% 干净（0 字节系统 XPC/WindowServer 噪音）、冷启动首帧耗时、统一无障碍树（axtree/axpress/密码圆点脱敏）。
import { existsSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { audit, buildNative } from '../native/scripts/build-native.mjs';
import { aliasPlugin, baseOptions, bundleApp, esbuild, readApp, vuePlugin } from '../packages/cli/src/compiler.ts';
import { APP, BUILD_DIR, check, finish, launch, med, note, ROOT, SAN, TMP } from './lib.mjs';

const slow = SAN ? 5 : 1;
const macOut = join(BUILD_DIR, 'bin', `test-headless${SAN ? '-asan' : ''}-${process.pid}`);
const macBuild = await buildNative({ target: 'macos', kind: 'headless', sanitize: SAN, out: macOut });
if (!SAN) {
  const macAudit = audit(macBuild.out);
  const hasGuiFw = macAudit.libs.some(l => /AppKit|CoreText|QuartzCore/.test(l));
  check('macOS kuaw-headless 二进制审计：0 GUI 框架依赖、0 非系统库、0 路径泄漏',
    !hasGuiFw && macAudit.bad.length === 0 && !macAudit.leak && macBuild.bytes < 1.1 * 1024 * 1024,
    macAudit);

  const winOut = join(BUILD_DIR, 'bin', `test-headless-win-${process.pid}.exe`);
  const winBuild = await buildNative({ target: 'windows', kind: 'headless', out: winOut });
  const winAudit = audit(winBuild.out);
  const hasWinGui = winAudit.libs.some(l => /^(user32|gdi32|d2d1|dwrite|imm32|oleacc)\.dll$/i.test(l));
  check('Windows kuaw-headless.exe 交叉编译审计：控制台子系统、0 GUI 库、0 非系统 DLL',
    winAudit.x64 && !winAudit.gui && !hasWinGui && winAudit.bad.length === 0 && !winAudit.leak && winBuild.bytes < 1.3 * 1024 * 1024,
    winAudit);
  note(`无头宿主单文件体积：macOS ${(macBuild.bytes / 1024).toFixed(0)} KB，Windows ${(winBuild.bytes / 1024).toFixed(0)} KB`);
}

// 1. 25 项 Vue / TSX 特性矩阵在纯 C 无头宿主上并发回归（断言 stderr 0 字节）
const featDir = join(ROOT, 'tests/fixtures/features');
const feats = readdirSync(featDir).filter(f => /^\d\d-/.test(f)).sort();
const bootTimes = [];
async function runFeature(f) {
  const n = f.slice(0, 2);
  const entry = join(TMP, `hl-feat-${n}-${process.pid}.ts`);
  const out = join(TMP, `hl-feat-${n}-${process.pid}.mjs`);
  writeFileSync(entry, `import { createApp } from '@kuaw/vue';\nimport A from ${JSON.stringify(join(featDir, f))};\ncreateApp(A).mount();`);
  await bundleApp({ dir: featDir, entry, name: n }, out);
  const h = launch(macBuild.out, [out]), c = h.cmd;
  const st = await c('start');
  if (!st.ok) { await h.quit(); return `启动失败：${h.err}`; }
  bootTimes.push(st.ms);
  await c(`wait ${80 * slow}`);
  if (n === '01') { await c('type 你好'); await c(`wait ${50 * slow}`); }
  if (n === '07') { await c('click 点我 1'); await c(`wait ${40 * slow}`); }
  const u = await c('dump'), d = u.text;
  await h.quit();
  if (h.err.trim()) return `stderr 非空：${h.err.trim()}`;
  if (u.rejects) return `拒收 ${u.rejects} 帧`;
  const join_ = d.join('|');
  if (n === '21' && join_ !== '头|甲|2|3|1|中|乙|OK') return `顺序不对：${join_}`;
  if (n === '22' && u.shown) return '离树输入框未收起';
  if (n === '23' && join_ !== '前缀 2巴,8,9,7|暂停 (2)|OK') return `文字拼接不对：${join_}`;
  if (n === '25' && join_ !== '散在容器里的 |3|插槽|+3|OK') return `插槽不对：${join_}`;
  return d.includes('OK') && !d.some(x => x.startsWith('NO')) ? '' : `结果异常：${join_}`;
}
const featRes = new Array(feats.length);
let cursor = 0;
await Promise.all([0, 1, 2, 3].map(async () => {
  for (let i; (i = cursor++) < feats.length;) featRes[i] = await runFeature(feats[i]);
}));
const badFeats = feats.map((f, i) => (featRes[i] ? `${f}: ${featRes[i]}` : '')).filter(Boolean);
check(`无头宿主跑完 ${feats.length} 项 Vue/TSX 特性矩阵：全部 OK 且 stderr 0 警告`, badFeats.length === 0, badFeats);
if (bootTimes.length) note(`无头宿主首帧冷启动中位数 ${med(bootTimes).toFixed(2)} ms`);

// 2. 示例工作台（examples/inspector）M1–M4 全流程 + axtree 完整无障碍树审计
const inspBundle = (await bundleApp(readApp(APP), join(TMP, `hl-insp-${process.pid}.mjs`))).outfile;
{
  const h = launch(macBuild.out, ['--size', '960x600', '--title', '无头抓包工作台', inspBundle]), c = h.cmd;
  const has = async s => (await h.text()).some(x => x.includes(s));
  const st = await c('start');
  await c(`wait ${80 * slow}`);
  check('无头宿主加载 inspector 首帧：2 万行数据表、标题与尺寸准确',
    st.ok && st.title === '无头抓包工作台' && st.w === 960 && st.h === 600 && await has('已匹配 20000 / 共 20000 条') && await has('/v1/items/0'),
    st);

  // 完整 axtree 结构化校验
  const tree = await c('axtree');
  const searchIcon = tree.items.find(x => x.role === 'image' && x.label === '搜索图标');
  const searchInput = tree.items.find(x => x.role === 'input' && x.label === '过滤请求 URL');
  const splitter = tree.items.find(x => x.role === 'splitter' && x.label === '抓包列表与报文详情分栏');
  const errPill = tree.items.find(x => x.role === 'button' && x.label === '仅异常');
  check('axtree 完整暴露语义图标(image)、搜索框(input)、分栏器(splitter)与胶囊按钮(button)',
    tree.ok && !!searchIcon && !!searchInput && searchInput.hint === '过滤请求 URL…' && !!splitter && splitter.value === '600' && !!errPill,
    { count: tree.count, searchIcon, searchInput, splitter, errPill });

  // Split 拖拽后无障碍树 splitter.value 实时同步
  const sp0 = await c('kindbox 6 0');
  await c(`drag ${sp0.x + sp0.split + 2} ${sp0.y + 60} ${sp0.x + sp0.split - 100} ${sp0.y + 60} 5`);
  await c(`wait ${40 * slow}`);
  const tree2 = await c('axtree');
  const spItem2 = tree2.items.find(x => x.role === 'splitter');
  check('无头拖拽 Split 分栏条 100 px：布局宽度与无障碍 splitter.value 同步变为 500',
    spItem2 && Math.abs(+spItem2.value - 500) <= 2,
    spItem2);

  // 输入法预编辑与中文过滤
  await c('type 图片');
  await c(`wait ${80 * slow}`);
  await c('mark jie kou');
  const fld = await c('field');
  check('无头输入法预编辑：拼音未上屏前不污染过滤结果，field.marked 为 true',
    fld.marked && fld.value === '图片jie kou' && await has('已匹配 6666 / 共 20000 条'),
    fld);
  await c('clear');
  await c(`wait ${60 * slow}`);
  await c('type 接口');
  await c('frame 3');
  await c(`wait ${120 * slow}`);
  check('无头输入法选字上屏：精确匹配 6667 条', await has('已匹配 6667 / 共 20000 条'), (await h.text()).slice(0, 8));
  await c('clear');
  await c(`wait ${80 * slow}`);

  // 2 万行无头极限快甩 + 右键菜单 + 文件导入导出 + axpress
  const fling = await c('scroll 260 100');
  check('无头宿主 2 万行快甩 100 步：0 白屏行', fling.ok && fling.worstBlank === 0, fling);

  await c('mockmenu copy-curl');
  await c('rclick /v1/items/');
  await c(`wait ${60 * slow}`);
  const cp = await c('clip');
  check('无头宿主右键菜单与剪贴板隔离模拟：准确写入 cURL 命令', cp.text.includes('curl -X ') && cp.text.includes('/v1/items/'), cp);

  const impFile = join(TMP, `hl-imp-${process.pid}.json`);
  writeFileSync(impFile, JSON.stringify([
    { id: 1, method: 'GET', url: 'gw.internal/v1/ping', status: 200, ms: 3 },
    { id: 2, method: 'POST', url: 'gw.internal/v1/fail', status: 503, ms: 88 },
  ]));
  await c(`mockdialog ${impFile}`);
  await c('axpress 导入');
  await c(`wait ${80 * slow}`);
  await c('axpress 仅异常');
  await c(`wait ${50 * slow}`);
  check('通过 axpress 连续驱动「导入」与「仅异常」胶囊按钮：准确筛出 503 异常报文',
    await has('已匹配 1 / 共 2 条') && await has('gw.internal/v1/fail'));
  rmSync(impFile, { force: true });

  const d = await c('dump');
  await h.quit();
  check('inspector 无头全流程：0 拒收帧、0 stderr 输出', d.rejects === 0 && h.err === '', [d.rejects, h.err]);
}

// 3. mix 混写应用 M2 密码无障碍脱敏 + 150% DPI 缩放对齐 + kuaw dev --host 无头子进程管道
const mixBundle = (await bundleApp({ dir: join(ROOT, 'tests/fixtures/mix'), name: 'mix', entry: join(ROOT, 'tests/fixtures/mix/main.ts') }, join(TMP, `hl-mix-${process.pid}.mjs`))).outfile;
{
  const h = launch(macBuild.out, ['--scale', '1.5', mixBundle]), c = h.cmd;
  await c('start');
  await c('ask 93 4 0 m2');
  await c(`wait ${60 * slow}`);
  const tree = await c('axtree');
  const passItem = tree.items.find(x => x.role === 'input' && x.pass);
  check('无头宿主 150% 缩放 + 密码框无障碍审计：axtree 中 pass=true 且 value 严格圆点脱敏',
    !!passItem && passItem.value === '•••' && !passItem.value.includes('秘') && !passItem.label.includes('秘'),
    passItem);
  const d = await c('dump');
  await h.quit();
  check('mix 无头运行：0 拒收帧、0 stderr 输出', d.rejects === 0 && h.err === '', [d.rejects, h.err]);
}

// 4. kuaw-headless --child node 子进程双管道（fd 0 事件 + fd 3 二进制帧）无头联调
{
  const app = readApp(APP);
  const nodeBundle = join(TMP, `hl-node-child-${process.pid}.mjs`);
  const es = await esbuild();
  await es.build({
    ...baseOptions(false),
    platform: 'node',
    outfile: nodeBundle,
    absWorkingDir: ROOT,
    stdin: { contents: `import '@kuaw/runtime/node-host';\nimport ${JSON.stringify(app.entry)};`, resolveDir: app.dir, sourcefile: 'node-entry.ts', loader: 'ts' },
    plugins: [aliasPlugin(), vuePlugin(false)],
  });
  const h = launch(macBuild.out, ['--child', process.execPath, nodeBundle]), c = h.cmd;
  const st = await c('start');
  await c(`wait ${80 * slow}`);
  const txt = await h.text();
  await c('axpress 清空');
  await c(`wait ${50 * slow}`);
  const txtAfter = await h.text();
  const d = await c('dump');
  await h.quit();
  rmSync(nodeBundle, { force: true });
  check('kuaw-headless --child node 子进程双管道模式：首帧 2 万行 + axpress 往返正常且 0 拒收帧、0 stderr',
    st.ok && txt.includes('暂停') && txt.includes('已匹配 20000 / 共 20000 条') && txtAfter.includes('已匹配 0 / 共 0 条') && d.rejects === 0 && h.err === '',
    { st, rejects: d.rejects, err: h.err });
}

finish();
