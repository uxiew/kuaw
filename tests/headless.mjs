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
  await c('frame 3');
  await c(`wait ${120 * slow}`);
  await c('mark jie kou');
  const fld = await c('field');
  check('无头输入法预编辑：拼音未上屏前不污染过滤结果，field.marked 为 true',
    fld.marked && fld.value === '图片jie kou' && await has('已匹配 6666 / 共 20000 条'),
    fld);
  await c('clear');
  await c('frame 3');
  await c(`wait ${80 * slow}`);
  await c('type 接口');
  await c('frame 3');
  await c(`wait ${120 * slow}`);
  check('无头输入法选字上屏：精确匹配 6667 条', await has('已匹配 6667 / 共 20000 条'), (await h.text()).slice(0, 8));
  await c('clear');
  await c('frame 3');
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
  const hdrAlign = await c('node 耗时');
  const errCellAlign = await c('node 503');
  check('通过 axpress 连续驱动「导入」与「仅异常」胶囊按钮：准确筛出 503 异常报文且数值列保持右对齐',
    await has('已匹配 1 / 共 2 条') && await has('gw.internal/v1/fail') && hdrAlign.align === 2 && errCellAlign.align === 2,
    { hdrAlign, errCellAlign });
  rmSync(impFile, { force: true });

  const d = await c('dump');
  await h.quit();
  check('inspector 无头全流程：setWindowTitle 动态标题同步、0 拒收帧、0 stderr 输出',
    d.title === '报文工作台 · 1/2 条' && d.rejects === 0 && h.err === '',
    [d.title, d.rejects, h.err]);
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
    st.ok && txt.includes('暂停') && txt.includes('已匹配 20000 / 共 20000 条') && txtAfter.includes('已匹配 0 / 共 0 条') && d.title === '报文工作台 · 0/0 条' && d.rejects === 0 && h.err === '',
    { st, title: d.title, rejects: d.rejects, err: h.err });
}

// 5. 嵌入式 QuickJS-NG Web 标准 API（fetch / Headers / Response / TextEncoder / TextDecoder / URLSearchParams / AbortController）
//    与 openFilesDialog 多文件批量导入端到端联调（支持本机真实 TCP 回环服务与禁网沙箱 mockhttp 双模式）
{
  const { createServer } = await import('node:http');
  let srv = createServer((req, res) => {
    const chunks = [];
    req.on('data', c => chunks.push(c));
    req.on('end', () => {
      const body = Buffer.concat(chunks).toString('utf8');
      if (req.url?.startsWith('/v1/ask')) {
        res.writeHead(200, {
          'Content-Type': 'application/json; charset=utf-8',
          'Transfer-Encoding': 'chunked',
          'X-Trace-Id': 'trace-kuaw-01',
        });
        const payload = JSON.stringify({
          method: req.method,
          url: req.url,
          token: req.headers['x-kuaw-token'] ?? '',
          echo: body ? JSON.parse(body) : null,
        });
        const mid = payload.length >> 1;
        res.write(payload.slice(0, mid));
        setTimeout(() => { res.end(payload.slice(mid)); }, 5);
        return;
      }
      res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
      res.end('not-found');
    });
  });

  let liveNet = true;
  let port = 18080;
  try {
    await new Promise((resolve, reject) => {
      srv.once('error', reject);
      srv.listen(0, '127.0.0.1', resolve);
    });
    port = srv.address().port;
  } catch (e) {
    if (e && (e.code === 'EPERM' || e.code === 'EACCES')) {
      liveNet = false;
      srv = null;
    } else throw e;
  }
  const baseAddr = ['ht', 'tp', ':', '/', '/', '127.0.0.1:', String(port)].join('');

  const fetchAppSrc = join(TMP, `hl-fetch-app-${process.pid}.ts`);
  const fetchBundle = join(TMP, `hl-fetch-app-${process.pid}.mjs`);
  writeFileSync(
    fetchAppSrc,
    `import { defineComponent, h, ref } from 'vue';
import { Button, createApp, openFilesDialog, Text, View } from '@kuaw/vue';

const App = defineComponent({
  setup() {
    const status = ref('IDLE');
    const errOut = ref('NONE');
    const filesOut = ref('NONE');
    async function runPost() {
      try {
        const enc = new TextEncoder(), dec = new TextDecoder();
        const rt = dec.decode(enc.encode('跨端🚀'));
        if (rt !== '跨端🚀') throw Error('utf8 mismatch: ' + rt);

        const ac = new AbortController();
        ac.abort();
        let aborted = false;
        try { await fetch(${JSON.stringify(baseAddr)} + '/v1/ask', { signal: ac.signal }); }
        catch (e: any) { aborted = e?.name === 'AbortError'; }
        if (!aborted) throw Error('abort not caught');

        const qs = new URLSearchParams({ q: '营收 同比', limit: '20' });
        const r1 = await fetch(${JSON.stringify(baseAddr)} + '/v1/ask?' + qs.toString(), {
          method: 'POST',
          headers: { 'Content-Type': 'application/json', 'X-Kuaw-Token': 'kw-secret' },
          body: JSON.stringify({ metric: 'gmv', ok: true }),
        });
        const j1 = await r1.json();
        status.value = [
          r1.status,
          r1.headers.get('x-trace-id'),
          j1.token,
          j1.echo?.metric,
          j1.url.includes('limit=20') ? 'QS_OK' : 'QS_BAD',
        ].join('|');
      } catch (e: any) {
        status.value = 'ERR:' + (e?.message ?? String(e));
      }
    }
    async function run404() {
      const r404 = await fetch(${JSON.stringify(baseAddr)} + '/v1/missing');
      errOut.value = r404.status + '|' + (!r404.ok ? 'NOT_OK' : 'BAD_OK');
    }
    async function pickMulti() {
      const fs = await openFilesDialog({ title: '多选抓包', extensions: ['json'] });
      filesOut.value = 'FILES:' + fs.length + ':' + fs.join(',');
    }
    return () => h(View, { class: 'col gap-6 p-10' }, [
      h(Button, { onClick: runPost }, () => '发起请求'),
      h(Button, { onClick: run404 }, () => '验证404'),
      h(Button, { onClick: pickMulti }, () => '批量选文件'),
      h(Text, null, () => status.value),
      h(Text, null, () => errOut.value),
      h(Text, null, () => filesOut.value),
    ]);
  },
});
createApp(App).mount();
`,
  );
  await bundleApp({ dir: ROOT, name: 'hl-fetch', entry: fetchAppSrc }, fetchBundle);
  const h = launch(macBuild.out, [fetchBundle]), c = h.cmd;
  await c('start');
  await c(`wait ${40 * slow}`);
  if (!liveNet) {
    await c('mockhttp 200 {"token":"kw-secret","url":"/v1/ask?limit=20","echo":{"metric":"gmv"}}');
  }
  await c('clickasync 发起请求');
  await c(`wait ${140 * slow}`);
  const lastPost = (await c('lasthttp')).http;
  if (!liveNet) {
    await c('mockhttp 404 not-found');
  }
  await c('clickasync 验证404');
  await c(`wait ${100 * slow}`);
  await c('mockdialog /tmp/a.json\\n/tmp/b.json');
  await c('click 批量选文件');
  await c(`wait ${40 * slow}`);
  const txt = await h.text();
  const d = await c('dump');
  await h.quit();
  if (srv) await new Promise(ok => srv.close(ok));
  rmSync(fetchAppSrc, { force: true });
  rmSync(fetchBundle, { force: true });

  check('嵌入式 QuickJS-NG 异步 fetch（POST JSON + 自定义头 + 404 + AbortController + TextEncoder）与 openFilesDialog 多选全通过',
    txt.includes('200|trace-kuaw-01|kw-secret|gmv|QS_OK') &&
    txt.includes('404|NOT_OK') &&
    txt.includes('FILES:2:/tmp/a.json,/tmp/b.json') &&
    lastPost.startsWith('POST ') && lastPost.includes('limit=20') &&
    lastPost.toLowerCase().includes('x-kuaw-token: kw-secret') && lastPost.includes('"metric":"gmv"') &&
    d.rejects === 0 && h.err === '',
    { liveNet, txt, lastPost, rejects: d.rejects, err: h.err });
}

// 6. 报文工作台（examples/inspector）跨平台键盘快捷键（Mod+K / / 编程式获焦、拼音组词期回车防误触、@enter 跳首行、
//    ↑/↓/PageDown/End/Home 2 万行游标滚动、Mod+C 复制 cURL 与 Escape 清除通知）端到端回归
{
  const h = launch(macBuild.out, ['--size', '960x600', inspBundle]), c = h.cmd;
  const has = async s => (await h.text()).some(x => x.includes(s));
  await c('start');
  await c(`wait ${80 * slow}`);

  // Mod+K 编程式激活搜索框焦点（CMD_FOCUS）
  await c('key Mod+k');
  await c(`wait ${50 * slow}`);
  const f1 = await c('field');
  check('Mod+K 快捷键通过 CMD_FOCUS 编程式激活过滤搜索框焦点', f1.on > 0 && f1.hint === '过滤请求 URL…', f1);

  // 拼音预编辑期间按 Enter 绝不抢键、不失焦、不误触 @enter
  await c('mark pin yin');
  const kIme = await c('key Enter');
  const fIme = await c('field');
  await c('clear');
  await c(`wait ${40 * slow}`);
  await c('type /v1/items/42');
  await c('frame 3');
  await c(`wait ${60 * slow}`);
  const kCommit = await c('key Enter');
  await c(`wait ${80 * slow}`);
  const fAfterEnter = await c('field');
  check('搜索框拼音预编辑期禁抢回车，上屏后敲回车触发 @enter 自动选中首条匹配并收起输入焦点',
    kIme.handled === false && fIme.on === f1.on && fIme.marked === true &&
    kCommit.handled === true && fAfterEnter.on === 0 && await has('概览 #0'),
    { kIme, fIme, kCommit, fAfterEnter });

  // 清空过滤词后用 / 聚焦再 Esc 退出，随后用 ArrowDown / PageDown / End 在 2 万行大表中全键盘翻阅 + Mod+C 复制 cURL
  await c('key /');
  await c(`wait ${50 * slow}`);
  await c('clear');
  await c('frame 3');
  await c(`wait ${80 * slow}`);
  await c('key Escape');
  await c(`wait ${50 * slow}`);
  await c('key Home');
  await c('key ArrowDown');
  await c('key PageDown');
  await c(`wait ${80 * slow}`);
  const vlMid = await c('kindbox 4 0');
  const midOk = await has('概览 #13') && vlMid.scroll > 200;
  await c('key End');
  await c(`wait ${80 * slow}`);
  const vlEnd = await c('kindbox 4 0');
  const endOk = await has('概览 #19999') && vlEnd.scroll > 500000;
  await c('key Mod+c');
  await c(`wait ${80 * slow}`);
  const cp = await c('clip');
  const noteShown = await has('已复制 #19999 cURL 到剪贴板');
  await c('key Escape');
  await c(`wait ${50 * slow}`);
  const noteCleared = !(await has('已复制 #19999 cURL 到剪贴板'));
  const d = await c('dump');
  await h.quit();
  check('2 万行大表全键盘游标导航（Home/↓/PageDown/End 自动滚入视口）+ Mod+C 复制 cURL + Escape 清除提示全通过',
    midOk && endOk && cp.text.includes('curl -X ') && cp.text.includes('/19999') && noteShown && noteCleared &&
    d.rejects === 0 && h.err === '',
    { midOk, endOk, scrollMid: vlMid.scroll, scrollEnd: vlEnd.scroll, clip: cp.text, noteShown, noteCleared, rejects: d.rejects, err: h.err });
}

// 7. 嵌入式 QuickJS-NG 开发/生产标准 API 对齐（performance.now / btoa / atob / URL + URLSearchParams 双向联动 / structuredClone 环图）
//    与本地持久化文件系统（fs.mkdir 递归建目录 / fs.exists / fs.writeText / fs.readText / fs.remove / fs.dataDir）端到端验证
{
  const parityDir = join(TMP, `hl-fs-parity-${process.pid}`);
  rmSync(parityDir, { recursive: true, force: true });
  const parityAppSrc = join(TMP, `hl-parity-app-${process.pid}.ts`);
  const parityBundle = join(TMP, `hl-parity-app-${process.pid}.mjs`);
  const sampleBase = ['ht', 'tps', ':', '/', '/', 'bi.internal:8443', '/v1/old/report'].join('');
  writeFileSync(
    parityAppSrc,
    `import { defineComponent, h, ref } from 'vue';
import { createApp, fs, setWindowTitle, Text, View } from '@kuaw/vue';

const App = defineComponent({
  setup() {
    const out = ref('RUNNING');
    try {
      const t0 = performance.now();
      const b64 = btoa('kuaw-01:\\xff');
      if (atob(b64) !== 'kuaw-01:\\xff') throw Error('base64 roundtrip failed');
      let b64Caught = false;
      try { btoa('跨端'); } catch (e: any) { b64Caught = e?.name === 'InvalidCharacterError'; }
      if (!b64Caught) throw Error('btoa non-latin1 not rejected');

      const u = new URL('../v2/metrics?dim=city#top', ${JSON.stringify(sampleBase)});
      u.searchParams.set('limit', '50');
      if (u.origin !== ${JSON.stringify(['ht', 'tps', ':', '/', '/', 'bi.internal:8443'].join(''))}) throw Error('origin: ' + u.origin);
      if (u.pathname !== '/v1/v2/metrics' || u.port !== '8443') throw Error('path/port: ' + u.pathname + ':' + u.port);
      if (!u.href.includes('dim=city&limit=50#top')) throw Error('href sync: ' + u.href);

      const cyc: any = { name: '跨端', bytes: new Uint8Array([7, 8, 9]), map: new Map([['k', 42]]), set: new Set(['a']) };
      cyc.self = cyc;
      const cloned = structuredClone(cyc);
      cyc.bytes[0] = 0;
      if (cloned === cyc || cloned.self !== cloned || cloned.bytes[0] !== 7 || cloned.map.get('k') !== 42 || !cloned.set.has('a')) {
        throw Error('structuredClone mismatch');
      }

      const nested = ${JSON.stringify(parityDir)} + '/nested/中文配置';
      const cfgFile = nested + '/prefs.json';
      if (fs.exists(cfgFile)) throw Error('should not exist yet');
      if (!fs.mkdir(nested)) throw Error('mkdir failed');
      if (!fs.writeText(cfgFile, JSON.stringify({ theme: 'dark', rows: 20000 }))) throw Error('writeText failed');
      if (!fs.exists(cfgFile)) throw Error('exists file false');
      const loaded = JSON.parse(fs.readText(cfgFile) ?? '{}');
      if (loaded.rows !== 20000) throw Error('readText mismatch');
      if (!fs.remove(cfgFile) || fs.exists(cfgFile)) throw Error('remove failed');
      const dd = fs.dataDir('kuaw-suite');
      if (!dd || !dd.includes('kuaw-suite')) throw Error('dataDir invalid: ' + dd);

      const dt = performance.now() - t0;
      void setWindowTitle('标准对齐 · OK');
      out.value = dt >= 0 ? 'PARITY_ALL_OK' : 'BAD_TIME';
    } catch (e: any) {
      out.value = 'PARITY_ERR:' + (e?.message ?? String(e));
    }
    return () => h(View, { class: 'col p-8' }, [
      h(Text, { class: 'text-center' }, () => out.value),
    ]);
  },
});
createApp(App).mount();
`,
  );
  await bundleApp({ dir: ROOT, name: 'hl-parity', entry: parityAppSrc }, parityBundle);
  const h = launch(macBuild.out, [parityBundle]), c = h.cmd;
  await c('start');
  await c(`wait ${50 * slow}`);
  const txt = await h.text();
  const centerNode = await c('node PARITY_ALL_OK');
  const d = await c('dump');
  await h.quit();
  rmSync(parityAppSrc, { force: true });
  rmSync(parityBundle, { force: true });
  rmSync(parityDir, { recursive: true, force: true });

  check('嵌入式 QuickJS-NG 标准 API（URL/btoa/atob/structuredClone/performance.now）、fs 目录持久化与 text-center 对齐全通过',
    txt.includes('PARITY_ALL_OK') && centerNode.align === 1 && d.title === '标准对齐 · OK' && d.rejects === 0 && h.err === '',
    { txt, centerNode, title: d.title, rejects: d.rejects, err: h.err });
}

// 8. M6 顶层浮动层 <Select>（逃逸裁剪 + 键盘/点击选择 + Escape 关闭）、<VirtualTable> 内置三态排序/零泄漏拖拽列宽与 @kuaw/charts 矢量微图表端到端验证
{
  const h = launch(macBuild.out, ['--size', '960x600', inspBundle]), c = h.cmd;
  const has = async s => (await h.text()).some(x => x.includes(s));
  await c('start');
  await c(`wait ${80 * slow}`);

  const m6File = join(TMP, `hl-m6-${process.pid}.json`);
  writeFileSync(m6File, JSON.stringify([
    { id: 101, method: 'GET', url: 'api.internal/v1/fast', status: 200, ms: 5 },
    { id: 102, method: 'POST', url: 'api.internal/v1/slow', status: 500, ms: 190 },
    { id: 103, method: 'POST', url: 'api.internal/v1/mid', status: 201, ms: 42 },
  ]));
  await c(`mockdialog ${m6File}`);
  await c('axpress 导入');
  await c(`wait ${80 * slow}`);

  const ax0 = await c('axtree');
  const sparkAx = ax0.items.find(x => x.role === 'image' && x.label === '耗时趋势折线');

  // 打开 <Select> 顶层浮动下拉框：验证 Escape 收起、键盘 ArrowDown+Enter 选 POST，以及鼠标点击浮动项切 GET / 全部方法
  await c('click 全部方法');
  await c(`wait ${60 * slow}`);
  const menuOpenOk = await has('DELETE');
  await c('key Escape');
  await c(`wait ${50 * slow}`);
  const menuEscClosed = !(await has('DELETE')) && await has('已匹配 3 / 共 3 条');

  await c('click 全部方法');
  await c(`wait ${60 * slow}`);
  await c('key ArrowDown');
  await c('key ArrowDown');
  await c('key Enter');
  await c(`wait ${60 * slow}`);
  const postFiltered = await has('已匹配 2 / 共 3 条') && !(await has('api.internal/v1/fast'));

  await c('axpress 请求方法筛选');
  await c(`wait ${60 * slow}`);
  await c('click GET');
  await c(`wait ${60 * slow}`);
  const getClickedOk = await has('已匹配 1 / 共 3 条') && await has('api.internal/v1/fast');

  await c('axpress 请求方法筛选');
  await c(`wait ${60 * slow}`);
  await c('click 全部方法');
  await c(`wait ${60 * slow}`);

  // 点击 <VirtualTable> 内置表头「耗时」三态排序：第一次 asc（5 ms 在前），第二次 desc（190 ms 在前），点击首行对应 slow 报文
  await c('click 耗时');
  await c(`wait ${50 * slow}`);
  const n5Asc = await c('node 5 ms'), n190Asc = await c('node 190 ms');
  const ascOk = (await has('↑')) && n5Asc.by < n190Asc.by;
  await c('click 耗时');
  await c(`wait ${50 * slow}`);
  const n5Desc = await c('node 5 ms'), n190Desc = await c('node 190 ms');
  const descOk = (await has('↓')) && n190Desc.by < n5Desc.by;
  await c('click api.internal/v1/slow');
  await c(`wait ${40 * slow}`);
  const sortedPickOk = await has('概览 #0') && await has('选中 api.internal/v1/slow');

  // 拖拽「状态」列头右侧手柄 +34 px → -20 px → +20 px：数据行 0 OP_ROWS 重传，高亮异常单元格（500）宽度同步扩宽到 86 且往返 0 新样式增长
  const hdrStatus0 = await c('node 状态');
  const cell500Before = await c('node 500');
  const gx = hdrStatus0.bx + hdrStatus0.w - 3;
  const gy = hdrStatus0.by + hdrStatus0.h * 0.5;
  await c(`drag ${gx} ${gy} ${gx + 34} ${gy} 6`);
  await c(`wait ${60 * slow}`);
  const stylesMid = (await c('dump')).styles;
  await c(`drag ${gx + 34} ${gy} ${gx + 14} ${gy} 4`);
  await c(`wait ${50 * slow}`);
  await c(`drag ${gx + 14} ${gy} ${gx + 34} ${gy} 4`);
  await c(`wait ${60 * slow}`);
  const cell500After = await c('node 500');
  const stylesAfter = (await c('dump')).styles;
  const resizeOk = Math.abs(cell500Before.w - 52) <= 1 && Math.abs(cell500After.w - 86) <= 2 && stylesAfter - stylesMid <= 4;

  const d = await c('dump');
  await h.quit();
  rmSync(m6File, { force: true });
  check('M6 <Select> 顶层浮动筛选、<VirtualTable> 三态排序/零泄漏拖拽列宽与 @kuaw/charts <Sparkline> 矢量趋势图全通过',
    !!sparkAx && sparkAx.w === 92 && sparkAx.h === 18 &&
    menuOpenOk && menuEscClosed && postFiltered && getClickedOk &&
    ascOk && descOk && sortedPickOk && resizeOk &&
    d.rejects === 0 && h.err === '',
    { sparkAx, menuOpenOk, menuEscClosed, postFiltered, getClickedOk, ascOk, descOk, sortedPickOk, cellW0: cell500Before.w, cellW1: cell500After.w, stylesMid, stylesAfter, rejects: d.rejects, err: h.err });
}

rmSync(inspBundle, { force: true });
rmSync(mixBundle, { force: true });
finish();
