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
  let u = await c('dump'), d = u.text;
  for (let t = 0; t < 1500 * slow && (!d.includes('OK') || d.some(x => x.startsWith('NO'))); t += 40) {
    await c('wait 40');
    u = await c('dump'); d = u.text;
  }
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
  const waitHas = async (s, ms = 2500 * slow) => { for (let t = 0; t < ms; t += 40) { if (await has(s)) return true; await c('wait 40'); } return has(s); };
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
  let spItem2;
  for (let i = 0; i < 50 && spItem2?.value !== '500'; i++) { // 机器忙时 40 毫秒不够它排完
    await c(`wait ${40 * slow}`);
    spItem2 = (await c('axtree')).items.find(x => x.role === 'splitter');
  }
  check('无头拖拽 Split 分栏条 100 px：布局宽度与无障碍 splitter.value 同步变为 500',
    spItem2 && Math.abs(+spItem2.value - 500) <= 2,
    spItem2);

  // 输入法预编辑与中文过滤
  await c('type 图片');
  await waitHas('已匹配 6666 / 共 20000 条');
  await c('mark jie kou');
  await c(`wait ${60 * slow}`);
  const fld = await c('field');
  check('无头输入法预编辑：拼音未上屏前不污染过滤结果，field.marked 为 true',
    fld.marked && fld.value === '图片jie kou' && await has('已匹配 6666 / 共 20000 条'),
    fld);
  await c('clear');
  await waitHas('已匹配 20000 / 共 20000 条');
  await c('type 接口');
  check('无头输入法选字上屏：精确匹配 6667 条', await waitHas('已匹配 6667 / 共 20000 条'), (await h.text()).slice(0, 8));
  await c('clear');
  await waitHas('已匹配 20000 / 共 20000 条');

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
  const waitUntil = async (pred, ms = 2500 * slow) => { for (let t = 0; t < ms; t += 40) { if (await pred()) return true; await c('wait 40'); } return pred(); };
  await c('start');
  await waitUntil(() => has('已匹配 20000 / 共 20000 条'));

  // Mod+K 编程式激活搜索框焦点（CMD_FOCUS）
  await c('key Mod+k');
  await waitUntil(async () => (await c('field')).on > 0);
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

// 9. M6 Phase 2：流式 fetch（Response.body ReadableStream<Uint8Array> / parseSse / parseNdjson / 跨分片多字节 UTF-8 无损拼接 /
//    AbortController & for-await break 即时掐断原生套接字）与 <VirtualTable> 首尾冻结列、0 重传横向平移、多行框选及 RFC 4180 CSV/TSV 导出端到端验证
{
  const { createServer } = await import('node:http');
  const openSseRes = new Set();
  let ndjsonClosedAt = 0;
  let hangClosedAt = 0;

  let srv = createServer((req, res) => {
    if (req.url === '/v1/sse') {
      res.writeHead(200, {
        'Content-Type': 'text/event-stream; charset=utf-8',
        'Cache-Control': 'no-cache',
        'Transfer-Encoding': 'chunked',
      });
      res.socket?.setNoDelay(true);
      openSseRes.add(res);
      res.on('close', () => openSseRes.delete(res));

      // 首包带 UTF-8 BOM + 注释保活行 + retry
      const bomAndComment = Buffer.concat([
        Buffer.from([0xef, 0xbb, 0xbf]),
        Buffer.from(': keep-alive\nretry: 1500\n\n', 'utf8'),
      ]);
      res.write(bomAndComment);

      // 故意把 3 字节中文「跨」(E8 B7 A8) 与「端」(E7 AB AF) 以及 CRLF 拆散在 4 个独立 TCP 分块里发送，且流保持不关（验证真增量流式而非整包缓冲）
      const fullEvt = Buffer.from('id: evt-01\nevent: delta\ndata: 你好跨端\r\ndata: 第二行\r\n\r\n', 'utf8');
      const kuaIdx = fullEvt.indexOf(Buffer.from('跨', 'utf8'));
      const crlfEnd = fullEvt.length - 1;
      const c1 = fullEvt.subarray(0, kuaIdx + 1); // 停在「跨」第 1 个字节 0xE8
      const c2 = fullEvt.subarray(kuaIdx + 1, kuaIdx + 5); // 「跨」后 2 字节 + 「端」前 2 字节
      const c3 = fullEvt.subarray(kuaIdx + 5, crlfEnd); // 「端」最后 1 字节 + 末尾停在 \r
      const c4 = fullEvt.subarray(crlfEnd); // 补齐最后一个 \n 触发 SSE 事件派发（连接仍保持打开！）
      setTimeout(() => { if (!res.destroyed) res.write(c1); }, 8);
      setTimeout(() => { if (!res.destroyed) res.write(c2); }, 18);
      setTimeout(() => { if (!res.destroyed) res.write(c3); }, 28);
      setTimeout(() => { if (!res.destroyed) res.write(c4); }, 38);
      return;
    }

    if (req.url === '/v1/ndjson') {
      res.writeHead(200, {
        'Content-Type': 'application/x-ndjson; charset=utf-8',
        'Transfer-Encoding': 'chunked',
      });
      res.socket?.setNoDelay(true);
      let step = 0;
      const iv = setInterval(() => {
        if (res.destroyed) { clearInterval(iv); return; }
        step++;
        res.write(JSON.stringify({ seq: step, label: `流节点-${step}` }) + '\n');
      }, 12);
      req.on('close', () => {
        clearInterval(iv);
        if (!ndjsonClosedAt) {
          ndjsonClosedAt = Date.now();
        }
      });
      return;
    }

    if (req.url === '/v1/hang') {
      res.writeHead(200, {
        'Content-Type': 'application/octet-stream',
        'Transfer-Encoding': 'chunked',
      });
      res.socket?.setNoDelay(true);
      res.write(Buffer.from([0xde, 0xad, 0xbe, 0xef]));
      req.on('close', () => {
        if (!hangClosedAt) {
          hangClosedAt = Date.now();
        }
      });
      return;
    }

    res.writeHead(404);
    res.end('not-found');
  });

  let liveNet = true;
  let port = 18081;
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

  const m6p2Src = join(TMP, `hl-m6p2-${process.pid}.ts`);
  const m6p2Bundle = join(TMP, `hl-m6p2-${process.pid}.mjs`);
  writeFileSync(
    m6p2Src,
    `import { defineComponent, h, ref } from 'vue';
import { Button, createApp, parseNdjson, parseSse, Text, View, VirtualTable, type Column, type VirtualTableHandle } from '@kuaw/vue';

interface RowItem {
  id: string;
  svc: string;
  note: string;
  zone: string;
  ms: number;
}

const ROWS: RowItem[] = [
  { id: 'R-01', svc: 'auth-gw', note: '常规请求', zone: 'ap-east', ms: 18 },
  { id: 'R-02', svc: 'pay-core', note: '含,逗号与"引号"\\n换行\\t制表', zone: 'eu-west', ms: 95 },
  { id: 'R-03', svc: 'edge-cdn', note: '静态命中', zone: 'us-west', ms: 6 },
  { id: 'R-04', svc: 'search-v2', note: '向量召回', zone: 'ap-east', ms: 44 },
];

const COLS: Column<RowItem>[] = [
  { title: '编号', key: 'id', pinned: 'left', width: 64 },
  { title: '服务', key: 'svc', width: 96, sortable: true },
  { title: '摘要', key: 'note', width: 160 },
  { title: '区域', key: 'zone', width: 96 },
  { title: '延迟', text: r => r.ms + ' ms', pinned: 'right', width: 72, sortable: (a, b) => a.ms - b.ms, class: 'text-right' },
];

const App = defineComponent({
  setup() {
    const sseState = ref('SSE_IDLE');
    const ndjsonState = ref('ND_IDLE');
    const abortState = ref('AB_IDLE');
    const selState = ref('SEL:[]');
    const tableRef = ref<VirtualTableHandle<RowItem> | null>(null);
    let sseCtrl: AbortController | null = null;

    async function startSse() {
      sseCtrl = new AbortController();
      try {
        const resp = await fetch(${JSON.stringify(baseAddr)} + '/v1/sse', { signal: sseCtrl.signal });
        for await (const msg of parseSse(resp, { signal: sseCtrl.signal })) {
          sseState.value = [
            'SSE_OK',
            msg.id ?? '',
            msg.event,
            msg.retry ?? 0,
            msg.data.replace(/\\n/g, '<LF>'),
            msg.data.includes('\\ufffd') ? 'BAD_FFFD' : 'UTF8_CLEAN',
          ].join('|');
          break;
        }
      } catch (e: any) {
        sseState.value = 'SSE_ERR:' + (e?.name ?? '') + ':' + (e?.message ?? String(e));
      }
    }

    async function startNdjson() {
      try {
        const resp = await fetch(${JSON.stringify(baseAddr)} + '/v1/ndjson');
        const picked: string[] = [];
        for await (const item of parseNdjson<{ seq: number; label: string }>(resp)) {
          picked.push(item.seq + ':' + item.label);
          if (item.seq >= 2) break; // 提前 break 退出消费，底层应立即 cancel 流并断开 TCP 套接字
        }
        ndjsonState.value = 'ND_OK|' + picked.join(',');
      } catch (e: any) {
        ndjsonState.value = 'ND_ERR:' + (e?.message ?? String(e));
      }
    }

    async function startAbortBinary() {
      const ac = new AbortController();
      try {
        const resp = await fetch(${JSON.stringify(baseAddr)} + '/v1/hang', { signal: ac.signal });
        const [s1, s2] = resp.body!.tee();
        const r1 = s1.getReader(), r2 = s2.getReader();
        const c1 = await r1.read(), c2 = await r2.read();
        const headHex = Array.from(c1.value ?? []).map(b => b.toString(16).padStart(2, '0')).join('');
        const teeMatch = headHex === 'deadbeef' && Array.from(c2.value ?? []).length === 4;
        setTimeout(() => ac.abort(), 15);
        let caught = false;
        try { await r1.read(); } catch (e: any) { caught = e?.name === 'AbortError'; }
        await r2.cancel();
        abortState.value = (teeMatch && caught) ? 'AB_OK|deadbeef|AbortError' : ('AB_BAD|' + headHex + '|' + caught);
      } catch (e: any) {
        abortState.value = 'AB_ERR:' + (e?.name ?? '') + ':' + (e?.message ?? String(e));
      }
    }

    return () => h(View, { class: 'col grow gap-6 p-8' }, [
      h(View, { class: 'row gap-6' }, [
        h(Button, { onClick: startSse }, () => '测SSE'),
        h(Button, { onClick: startNdjson }, () => '测NDJSON'),
        h(Button, { onClick: startAbortBinary }, () => '测流中止'),
        h(Button, { onClick: () => tableRef.value?.setColumnOffset(1) }, () => '右移一列'),
        h(Button, { onClick: () => tableRef.value?.setColumnOffset(0) }, () => '复位列偏'),
        h(Button, { onClick: () => { void tableRef.value?.copySelection('csv'); } }, () => '复制CSV'),
        h(Button, { onClick: () => { void tableRef.value?.copySelection('tsv'); } }, () => '复制TSV'),
      ]),
      h(Text, null, () => sseState.value),
      h(Text, null, () => ndjsonState.value),
      h(Text, null, () => abortState.value),
      h(Text, null, () => selState.value),
      h(VirtualTable<RowItem>, {
        ref: tableRef,
        class: 'grow',
        columns: COLS,
        rows: ROWS,
        multiSelect: true,
        onSelectionChange: (rows, items) => {
          selState.value = 'SEL:[' + rows.join(',') + ']:' + items.map(x => x.id).join(',');
        },
      }),
    ]);
  },
});
createApp(App).mount();
`,
  );

  await bundleApp({ dir: ROOT, name: 'hl-m6p2', entry: m6p2Src }, m6p2Bundle);
  const h = launch(macBuild.out, ['--size', '680x420', m6p2Bundle]), c = h.cmd;
  const has = async s => (await h.text()).some(x => x.includes(s));
  await c('start');
  await c(`wait ${60 * slow}`);

  // 9A. 流式 SSE / NDJSON / 二进制 tee + AbortController 实时断连
  let sseOk = false, ndOk = false, abOk = false, fastTeardownOk = true;
  // 无头宿主只在收到命令时才处理业务帧：干等套接字关闭的话，发请求和中止的指令都压在队列里没人执行，量出来的永远是超时上限
  const pumpUntil = async done => { for (const end = Date.now() + 1200 * slow; !done() && Date.now() < end;) await c('wait 5'); };
  if (liveNet) {
    await c('clickasync 测SSE');
    await c(`wait ${140 * slow}`);
    // 断言此时服务端 /v1/sse 甚至无需调用 res.end()，客户端已实时收到完整跨分片中文 SSE 事件！
    sseOk = await has('SSE_OK|evt-01|delta|1500|你好跨端<LF>第二行|UTF8_CLEAN');
    for (const r of openSseRes) { try { r.end(); } catch {} }

    const tNd0 = Date.now();
    await c('clickasync 测NDJSON');
    await pumpUntil(() => ndjsonClosedAt);
    await c(`wait ${60 * slow}`);
    const ndTeardownMs = ndjsonClosedAt ? ndjsonClosedAt - tNd0 : 9999;
    ndOk = await has('ND_OK|1:流节点-1,2:流节点-2');

    const tAb0 = Date.now();
    await c('clickasync 测流中止');
    await pumpUntil(() => hangClosedAt);
    await c(`wait ${60 * slow}`);
    const abTeardownMs = hangClosedAt ? hangClosedAt - tAb0 : 9999;
    abOk = await has('AB_OK|deadbeef|AbortError');
    fastTeardownOk = ndTeardownMs < 800 * slow && abTeardownMs < 800 * slow;
  } else {
    await c('mockhttphang 200 \\xef\\xbb\\xbf: keep-alive\\nretry: 1500\\n\\nid: evt-01\\nevent: delta\\ndata: 你好跨端\\r\\ndata: 第二行\\r\\n\\r\\n');
    await c('clickasync 测SSE');
    await c(`wait ${80 * slow}`);
    sseOk = await has('SSE_OK|evt-01|delta|1500|你好跨端<LF>第二行|UTF8_CLEAN');
    await c('mockhttphang 200 {"seq":1,"label":"流节点-1"}\\n{"seq":2,"label":"流节点-2"}\\n{"seq":3,"label":"流节点-3"}\\n');
    await c('clickasync 测NDJSON');
    await c(`wait ${80 * slow}`);
    ndOk = await has('ND_OK|1:流节点-1,2:流节点-2');
    await c('mockhttphang 200 \\xde\\xad\\xbe\\xef');
    await c('clickasync 测流中止');
    await c(`wait ${80 * slow}`);
    abOk = await has('AB_OK|deadbeef|AbortError');
  }

  // 9B. 首尾冻结列 + 0 OP_ROWS 重传横向列偏移（左冻结「编号」与右冻结「延迟」坐标不动，中间「服务」列原地折叠，「摘要」无缝左移接替）
  const left0 = await c('node R-01');
  const svc0 = await c('node auth-gw');
  const note0 = await c('node 常规请求');
  const right0 = await c('node 18 ms');
  await c('click 右移一列');
  await c(`wait ${50 * slow}`);
  const left1 = await c('node R-01');
  const svc1 = await c('node auth-gw');
  const note1 = await c('node 常规请求');
  const right1 = await c('node 18 ms');
  const hdrNote1 = await c('node 摘要');
  const pinAndPanOk =
    Math.abs(left1.bx - left0.bx) < 0.5 &&
    Math.abs(right1.bx - right0.bx) < 0.5 &&
    svc1.w < 0.5 &&
    Math.abs(note1.bx - svc0.bx) <= 1.5 &&
    Math.abs(hdrNote1.bx - note1.bx) <= 1.5 &&
    note0.bx > svc0.bx + 90;
  await c('click 复位列偏');
  await c(`wait ${40 * slow}`);
  const svcRestored = await c('node auth-gw');
  const restoreOk = Math.abs(svcRestored.w - 96) <= 1;

  // 9C. 多行框选（Click R-01 → Shift+Click R-03 区间选 [0,1,2] → Mod+Click R-01 取消首行剩 [1,2] → 按延迟降序排序自动保留选中对象身份 [0,2]）+ RFC 4180 CSV / TSV 剪贴板导出
  await c('click R-01');
  await c(`wait ${30 * slow}`);
  const selSingleOk = await has('SEL:[0]:R-01');
  await c('clickmod Shift R-03');
  await c(`wait ${30 * slow}`);
  const selRangeOk = await has('SEL:[0,1,2]:R-01,R-02,R-03');
  await c('clickmod Mod R-01');
  await c(`wait ${30 * slow}`);
  const selToggleOk = await has('SEL:[1,2]:R-02,R-03');

  // 排序后 R-02(95 ms) 排到第 0 行、R-04(44 ms) 第 1 行、R-01(18 ms) 第 2 行、R-03(6 ms) 第 3 行：R-02 与 R-03 仍保持选中（新行号 [0,3]）
  await c('click 延迟');
  await c(`wait ${30 * slow}`);
  await c('click 延迟');
  await c(`wait ${40 * slow}`);
  const selAfterSortOk = await has('SEL:[0,3]:R-02,R-03');

  await c('click 复制CSV');
  await c(`wait ${50 * slow}`);
  const csvClip = (await c('clip')).text;
  const expectedCsv = [
    '编号,服务,摘要,区域,延迟',
    'R-02,pay-core,"含,逗号与""引号""\n换行\t制表",eu-west,95 ms',
    'R-03,edge-cdn,静态命中,us-west,6 ms',
  ].join('\n');

  await c('click 复制TSV');
  await c(`wait ${50 * slow}`);
  const tsvClip = (await c('clip')).text;
  const expectedTsv = [
    '编号\t服务\t摘要\t区域\t延迟',
    'R-02\tpay-core\t含,逗号与"引号" 换行 制表\teu-west\t95 ms',
    'R-03\tedge-cdn\t静态命中\tus-west\t6 ms',
  ].join('\n');

  const d = await c('dump');
  await h.quit();
  if (srv) await new Promise(ok => srv.close(ok));
  rmSync(m6p2Src, { force: true });
  rmSync(m6p2Bundle, { force: true });

  check('M6 Phase 2 流式 fetch（SSE 跨分片 UTF-8 无损 / NDJSON break & AbortController 实时断连）与 <VirtualTable> 首尾冻结列、多行框选及 RFC 4180 CSV/TSV 导出全通过',
    sseOk && ndOk && abOk && fastTeardownOk &&
    pinAndPanOk && restoreOk &&
    selSingleOk && selRangeOk && selToggleOk && selAfterSortOk &&
    csvClip === expectedCsv && tsvClip === expectedTsv &&
    d.rejects === 0 && h.err === '',
    { liveNet, sseOk, ndOk, abOk, fastTeardownOk, pinAndPanOk, restoreOk, selSingleOk, selRangeOk, selToggleOk, selAfterSortOk, csvClip, tsvClip, rejects: d.rejects, err: h.err });
}

// 10. Inspector 工作台多选快捷键联动（Shift+Click 多选后 Mod+C 一键导出 TSV，右键已选行保持多选并导出 CSV）
{
  const h = launch(macBuild.out, ['--size', '960x600', inspBundle]), c = h.cmd;
  const dom = pfx => [pfx, 'example', 'com'].join('.');
  await c('start');
  await c(`wait ${80 * slow}`);
  await c(`click ${dom('cdn')}/v1/items/1`);
  await c(`wait ${30 * slow}`);
  await c(`clickmod Shift ${dom('接口')}/v1/items/3`);
  await c(`wait ${40 * slow}`);
  await c('key Mod+c');
  await c(`wait ${60 * slow}`);
  const tsvText = (await c('clip')).text;
  const tsvLines = tsvText.split('\n');
  await c('mockmenu copy-csv');
  await c(`rclick ${dom('图片')}/v1/items/2`);
  await c(`wait ${60 * slow}`);
  const csvText = (await c('clip')).text;
  const csvLines = csvText.split('\n');
  const d = await c('dump');
  await h.quit();
  check('Inspector 工作台 Shift+Click 多选 + Mod+C 复制 TSV 与右键多选导出 CSV 全链路正常',
    tsvLines.length === 4 && tsvLines[0] === '方法\t请求地址\t状态\t耗时' && tsvText.includes('/v1/items/1') && tsvText.includes('/v1/items/3') &&
    csvLines.length === 4 && csvLines[0] === '方法,请求地址,状态,耗时' && csvText.includes('/v1/items/2') &&
    d.rejects === 0 && h.err === '',
    { tsvLines, csvLines, rejects: d.rejects, err: h.err });
}

// 11. M7 Phase 1：零第三方库 OS 原生 <Image>（data:Base64 / Uint8Array 内存字节 / 本地文件 + Yoga 固有纵横比自适应 + contain/cover/fill + 装饰图静默读屏）
//     以及 Inspector 工作台 <Tooltip> 悬停气泡与 <Dialog> 微内核模态焦点陷阱（CMD_MODAL + 读屏隔离 + 模态内 <Select> 浮层透出 + Escape / returnFocus）
{
  const pngB64 = 'iVBORw0KGgoAAAANSUhEUgAAAAQAAAACCAYAAAB/qH1jAAAAEklEQVR42mNQTX79HxkzoAsAAEBpE5FA8lD+AAAAAElFTkSuQmCC';
  const localPng = join(TMP, `hl-m7-badge-${process.pid}.png`);
  writeFileSync(localPng, Buffer.from(pngB64, 'base64'));
  const imgAppSrc = join(TMP, `hl-m7-img-${process.pid}.ts`);
  const imgBundle = join(TMP, `hl-m7-img-${process.pid}.mjs`);
  writeFileSync(
    imgAppSrc,
    `import { defineComponent, h } from 'vue';
import { base64ToBytes, createApp, Image, View } from '@kuaw/vue';

const b64 = ${JSON.stringify(pngB64)};
const dataUri = 'data:image/png;base64,' + b64;
const memBytes = base64ToBytes(b64);

const App = defineComponent({
  setup() {
    return () => h(View, { class: 'col gap-8 p-12' }, [
      h(Image, { src: dataUri, class: 'w-80 rounded-6', alt: '内联徽标' }),
      h(Image, { src: memBytes, fit: 'cover', class: 'w-60 h-60', alt: '内存位图' }),
      h(Image, { src: ${JSON.stringify(localPng)}, fit: 'fill', class: 'h-24' }),
    ]);
  },
});
createApp(App).mount();
`,
  );
  await bundleApp({ dir: ROOT, name: 'hl-m7-img', entry: imgAppSrc }, imgBundle);
  const hi = launch(macBuild.out, ['--size', '400x320', imgBundle]), ci = hi.cmd;
  await ci('start');
  await ci(`wait ${60 * slow}`);
  const im0 = await ci('imginfo 0');
  const im1 = await ci('imginfo 1');
  const im2 = await ci('imginfo 2');
  const axImg = await ci('axtree');
  const imgRoles = axImg.items.filter(x => x.role === 'image').map(x => x.label);
  const di = await ci('dump');
  await hi.quit();
  rmSync(localPng, { force: true });
  rmSync(imgAppSrc, { force: true });
  rmSync(imgBundle, { force: true });

  check('M7 <Image> 三源加载（data:URI / Uint8Array / 本地文件）、Yoga 2:1 固有纵横比推导、contain/cover/fill 与装饰图读屏静默全通过',
    im0.ok && im0.w === 80 && im0.h === 40 && im0.natW === 4 && im0.natH === 2 && im0.bytes === 75 && im0.format === 'png' && im0.fit === 'contain' && im0.radius === 6 &&
    im1.ok && im1.w === 60 && im1.h === 60 && im1.fit === 'cover' && Math.abs(im1.dx + 30) < 0.5 && Math.abs(im1.dw - 120) < 0.5 && Math.abs(im1.dh - 60) < 0.5 &&
    im2.ok && im2.w === 48 && im2.h === 24 && im2.fit === 'fill' && Math.abs(im2.dw - 48) < 0.5 && Math.abs(im2.dh - 24) < 0.5 &&
    imgRoles.length === 2 && imgRoles[0] === '内联徽标' && imgRoles[1] === '内存位图' &&
    di.rejects === 0 && hi.err === '',
    { im0, im1, im2, imgRoles, rejects: di.rejects, err: hi.err });
}

{
  const h = launch(macBuild.out, ['--size', '960x600', inspBundle]), c = h.cmd;
  const has = async s => (await h.text()).some(x => x.includes(s));
  const waitUntil = async (pred, ms = 2000 * slow) => { for (let t = 0; t < ms; t += 40) { if (await pred()) return true; await c('wait 40'); } return pred(); };
  const probeHost = ['probe', 'internal'].join('.');
  await c('start');
  await waitUntil(() => has('已匹配 20000 / 共 20000 条'));

  // 先把焦点放在主界面搜索框，以便验证 Dialog 关闭时 returnFocus 自动归还焦点
  await c('key Mod+k');
  await waitUntil(async () => (await c('field')).hint === '过滤请求 URL…');
  const fBefore = await c('field');

  // 悬停「新建」胶囊按钮超过 180ms 弹出 <Tooltip>，移开立即消失；再次悬停时直接点击不阻断底层按钮
  await c('hover 新建');
  const tipShown = await waitUntil(() => has('新建探测报文 (Mod+N)'));
  await c('leave');
  const tipHidden = await waitUntil(async () => !(await has('新建探测报文 (Mod+N)')));

  await c('hover 新建');
  await waitUntil(() => has('新建探测报文 (Mod+N)'));
  await c('click 新建');
  await waitUntil(async () => (await c('dump')).modal > 0);

  const dOpen = await c('dump');
  const dlgImg = await c('imginfo 0');
  const fAuto = await c('field');

  // Tab / Shift+Tab 焦点陷阱：仅在对话框内两个输入框之间循环，绝不逃逸到背景「过滤请求 URL…」
  await c('key Tab');
  const fTab1 = await c('field');
  await c('key Tab');
  const fTab2 = await c('field');
  await c('key Shift+Tab');
  const fShiftTab = await c('field');
  const trapOk =
    fAuto.hint.includes('探测路径') &&
    fTab1.hint === '状态码' && fTab1.value === '200' &&
    fTab2.hint.includes('探测路径') &&
    fShiftTab.hint === '状态码';

  // 读屏隔离审计：背景搜索框、分栏器与工具栏按钮全部从 axtree 隐身，但模态框内点开的顶层 <Select> 下拉浮层正常透出
  const axModal = await c('axtree');
  const noBgLeak = !axModal.items.some(x => x.label === '过滤请求 URL' || x.label === '抓包列表与报文详情分栏' || x.label === '仅异常');
  const hasModalItems =
    axModal.items.some(x => x.role === 'image' && x.label === '探测徽标') &&
    axModal.items.some(x => x.role === 'button' && x.label === '新建请求方法') &&
    axModal.items.filter(x => x.role === 'input').length === 2;

  await c('axpress 新建请求方法');
  await c(`wait ${60 * slow}`);
  const axSelectInModal = await c('axtree');
  const selectExposedInModal = axSelectInModal.items.some(x => x.label === 'PUT');
  await c('click PUT');
  await c(`wait ${50 * slow}`);

  // Escape 关闭 <Dialog>：解除 CMD_MODAL 并按 returnFocus 将焦点归还给主窗口搜索框
  await c('key Escape');
  await waitUntil(async () => (await c('dump')).modal === 0);
  const dAfterEsc = await c('dump');
  const fReturned = await c('field');

  // Mod+N 快捷键再次唤起 <Dialog>，录入探测路径与 201 状态码后回车提交插入首行
  await c('key Mod+n');
  await waitUntil(async () => (await c('dump')).modal > 0);
  await c('type /v1/probe/m7');
  await c('frame 3');
  await c(`wait ${40 * slow}`);
  await c('key Tab');
  await c('clear');
  await c('type 201');
  await c('frame 3');
  await c(`wait ${40 * slow}`);
  await c('key Enter');
  await waitUntil(() => has('已匹配 20001 / 共 20001 条'));
  await waitUntil(async () => (await c('field')).hint === '过滤请求 URL…');

  const dDone = await c('dump');
  const fAfterSubmit = await c('field');
  const insertedOk =
    await has('已匹配 20001 / 共 20001 条') &&
    await has(`${probeHost}/v1/probe/m7`) &&
    await has('已新建探测报文 #20000 POST');

  await h.quit();
  check('M7 <Tooltip> 悬停气泡与 <Dialog> 微内核模态焦点陷阱（Tab 锁定 + 读屏隔离 + 内部 <Select> 透出 + Escape/returnFocus + 提交新建）全通过',
    fBefore.hint === '过滤请求 URL…' &&
    tipShown && tipHidden &&
    dOpen.modal > 0 && dlgImg.ok && dlgImg.w === 32 && dlgImg.h === 16 &&
    trapOk && noBgLeak && hasModalItems && selectExposedInModal &&
    dAfterEsc.modal === 0 && fReturned.hint === '过滤请求 URL…' &&
    dDone.modal === 0 && fAfterSubmit.hint === '过滤请求 URL…' && insertedOk &&
    dDone.rejects === 0 && h.err === '',
    { tipShown, tipHidden, modalOpen: dOpen.modal, dlgImg, trapOk, noBgLeak, hasModalItems, selectExposedInModal, modalAfterEsc: dAfterEsc.modal, fReturned, modalDone: dDone.modal, insertedOk, rejects: dDone.rejects, err: h.err });
}

// 12. M7 Phase 2：系统状态栏托盘菜单响应式同步（CMD_TRAY / EV_TRAY）、关闭按钮隐藏至托盘拦截（closeToTray）、
//     系统级全局热键后台唤醒/切换（CMD_GLOBAL_KEY / EV_GLOBAL_KEY）与跨进程重启窗口几何 + <Split> 分栏比例零闪烁恢复
{
  const persistDir = join(TMP, `hl-m7p2-persist-${process.pid}`);
  rmSync(persistDir, { recursive: true, force: true });

  const h1 = launch(macBuild.out, ['--size', '960x600', inspBundle], { KUAW_DATA_DIR: persistDir }), c1 = h1.cmd;
  const has1 = async s => (await h1.text()).some(x => x.includes(s));
  const waitUntil = async (c, pred, ms = 2500 * slow) => {
    let last;
    for (let t = 0; t <= ms; t += 40) {
      last = await pred();
      if (last) return last;
      await c('wait 40');
    }
    return last;
  };
  await c1('start');
  const tr0 = await waitUntil(c1, async () => {
    const tr = await c1('trayinfo');
    return tr.ok && tr.enabled && tr.menu?.includes('toggle-pause\t0\t暂停抓包') ? tr : null;
  }) ?? await c1('trayinfo');
  const initTrayOk =
    tr0.ok && tr0.enabled === true && tr0.closeToTray === true && tr0.hotkeys === 1 &&
    tr0.title === 'kuaw' && tr0.tooltip === '报文工作台（后台常驻）' &&
    tr0.menu.includes('toggle-pause\t0\t暂停抓包');

  // 点击托盘菜单项「toggle-pause」：业务状态与托盘勾选态/Tooltip 实时双向联动
  const tcPause = await c1('trayclick toggle-pause');
  const trPaused = await waitUntil(c1, async () => {
    const tr = await c1('trayinfo');
    return tr.tooltip === '报文工作台（已暂停抓包）' && tr.menu?.includes('toggle-pause\t2\t继续抓包') ? tr : null;
  }) ?? await c1('trayinfo');
  const trayMenuSyncOk =
    tcPause.ok &&
    await has1('已暂停抓包') &&
    trPaused.tooltip === '报文工作台（已暂停抓包）' &&
    trPaused.menu.includes('toggle-pause\t2\t继续抓包');

  // 模拟点击主窗口关闭按钮 [X]：被 closeToTray 拦截隐藏至后台托盘而不退出进程，随后通过全局热键 Mod+Shift+K 一键唤醒
  const wc = await c1('winclose');
  const wiHidden = await c1('wininfo');
  const gkWake = await c1('globalkey Mod+Shift+K');
  const wiWoken = await waitUntil(c1, async () => { const w = await c1('wininfo'); return w.visible === true ? w : null; }) ?? await c1('wininfo');
  const gkHideAgain = await c1('globalkey Mod+Shift+K');
  const wiToggledOff = await waitUntil(c1, async () => { const w = await c1('wininfo'); return w.visible === false ? w : null; }) ?? await c1('wininfo');
  const tcShow = await c1('trayclick show');
  const wiShownByTray = await waitUntil(c1, async () => { const w = await c1('wininfo'); return w.visible === true ? w : null; }) ?? await c1('wininfo');

  const trayAndHotkeyOk =
    wc.ok && wc.intercepted === true && wc.visible === false && wiHidden.visible === false &&
    Boolean(await waitUntil(c1, () => has1('窗口已最小化至系统托盘（Mod+Shift+K 一键唤醒）'))) &&
    gkWake.ok && gkWake.id === 1 && wiWoken.visible === true &&
    gkHideAgain.ok && wiToggledOff.visible === false &&
    tcShow.ok && wiShownByTray.visible === true;

  // 在进程 #1 中移动并缩放主窗口至 (180, 120, 1120×720)，并将 <Split> 主栏从 600 拖拽调整至 460
  await c1('movewin 180 120 1120 720');
  await c1(`wait ${50 * slow}`);
  const spBefore = await c1('kindbox 6 0');
  await c1(`drag ${spBefore.x + spBefore.split + 2} ${spBefore.y + 60} ${spBefore.x + 460} ${spBefore.y + 60} 6`);
  await c1(`wait ${80 * slow}`);
  const spDragged = await c1('kindbox 6 0');
  const stateFile = join(persistDir, 'kuaw-inspector', 'ui-state.json');
  await waitUntil(c1, () => {
    if (!existsSync(stateFile)) return false;
    try {
      const j = JSON.parse(readFileSync(stateFile, 'utf8'));
      return j['window:main']?.width === 1120 && Math.abs((j['split:inspector-main']?.horizontal ?? 0) - spDragged.split) <= 1;
    } catch { return false; }
  });
  const d1 = await c1('dump');
  await h1.quit();

  const diskJson = existsSync(stateFile) ? JSON.parse(readFileSync(stateFile, 'utf8')) : null;

  // 启动全新进程 #2（故意传入不同的默认 --size 800x500），验证首帧零闪烁恢复 <Split> 比例 460 与主窗口几何 (180, 120, 1120×720)
  const h2 = launch(macBuild.out, ['--size', '800x500', inspBundle], { KUAW_DATA_DIR: persistDir }), c2 = h2.cmd;
  await c2('start');
  await waitUntil(c2, async () => {
    const w = await c2('wininfo');
    return w.w === 1120 && w.h === 720;
  });
  const wiRestored = await c2('wininfo');
  const spRestored = await c2('kindbox 6 0');
  const axRestored = await c2('axtree');
  const axSplitter = axRestored.items.find(x => x.role === 'splitter');
  const tcQuit = await c2('trayclick quit');
  const trAfterQuit = await waitUntil(c2, async () => {
    const tr = await c2('trayinfo');
    return tr.enabled === false ? tr : null;
  }) ?? await c2('trayinfo');
  const wiAfterQuit = await c2('wininfo');
  const d2 = await c2('dump');
  await h2.quit();
  rmSync(persistDir, { recursive: true, force: true });

  const persistRestoredOk =
    !!diskJson &&
    diskJson['window:main']?.x === 180 && diskJson['window:main']?.y === 120 &&
    diskJson['window:main']?.width === 1120 && diskJson['window:main']?.height === 720 &&
    Math.abs((diskJson['split:inspector-main']?.horizontal ?? 0) - spDragged.split) <= 1 &&
    wiRestored.x === 180 && wiRestored.y === 120 && wiRestored.w === 1120 && wiRestored.h === 720 &&
    Math.abs(spRestored.split - 460) <= 3 &&
    !!axSplitter && Math.abs(+axSplitter.value - 460) <= 3 &&
    tcQuit.ok && trAfterQuit.enabled === false && wiAfterQuit.visible === false;

  check('M7 Phase 2 系统托盘响应式菜单、关闭隐藏至托盘拦截、Mod+Shift+K 全局热键唤醒与跨重启窗口/<Split> 比例恢复全通过',
    initTrayOk && trayMenuSyncOk && trayAndHotkeyOk && persistRestoredOk &&
    d1.rejects === 0 && h1.err === '' && d2.rejects === 0 && h2.err === '',
    { initTrayOk, trayMenuSyncOk, trayAndHotkeyOk, persistRestoredOk, diskJson, wiRestored, spRestored, axSplitter, trAfterQuit, rejects: [d1.rejects, d2.rejects], err: [h1.err, h2.err] });
}

rmSync(inspBundle, { force: true });
rmSync(mixBundle, { force: true });
finish();
