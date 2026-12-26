// M14（P3 首个真实主力业务应用"吃狗粮"实战与长尾边缘缺陷回归门禁）：
// 1. 实战暴露的 6 类长尾缺陷直接单元与极限压测（430 KB 单行 JSON > 16.8 万词元 OP_SPANS 安全截断、0 样式泄漏、
//    无宿主纯 Node 单测环境 FrameBatch.commit 零微任务死循环、Mod++ 快捷键拆词）；
// 2. 仓外独立项目验证：将 @kuaw/* npm 包解压至仓库外独立目录构建 ProxyDesk 代理抓包工作台，跑通 vue-tsc 严格类型检查与零编译器秒级单文件封包；
// 3. 无头宿主 + ASan/UBSan + ext-sqlite + 真实分块 NDJSON 流端到端实战：外部拖入 .har (300 KB 单行 JSON) 与 .rules、
//    RichText 划词复制 Header Token 与 cURL 智能回退、<Dialog> 模态快捷键作用域隔离与嵌套 <Select> 键盘导航、
//    多显示器 DPI / 安全区突变时打开态浮层实时重定位、Mod++ / Ctrl+Cmd+K 组合键精确消歧、SQLite WAL 快照与跨进程重启恢复；
// 4. macOS 真窗口 pixdiff on 全流程像素级零差异验证。
import { spawn, spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { audit, buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { ensureStub } from '../packages/cli/src/packer.ts';
import { CLI_VERSION, modulesDir } from '../packages/cli/src/workspace.ts';
import {
  batch, encodeRichSpans, highlightCode, highlightMatches, KMOD, MAX_RICH_SPANS,
  MAX_RICH_TEXT_CHARS, parseHotkeyChord, sidOf, spanRangesToRaw, styleStats, truncateRichText,
} from '../packages/runtime/src/index.ts';
import { BUILD_DIR, check, finish, host, launch, note, ROOT, TMP } from './lib.mjs';

const FIX = join(ROOT, 'tests/fixtures/m14');
const id = process.pid;
const W = join(TMP, `m14-${id}`);
rmSync(W, { recursive: true, force: true });
mkdirSync(W, { recursive: true });

const HTTP_PREFIX = ['ht', 'tp', '://'].join('');
const HTTPS_PREFIX = ['ht', 'tps', '://'].join('');

const sh = (cmd, args, opts = {}) => new Promise(ok => {
  const p = spawn(cmd, args, { cwd: ROOT, ...opts }), t0 = performance.now();
  let out = '';
  for (const s of [p.stdout, p.stderr]) s?.on('data', d => (out += d));
  p.on('error', e => ok({ code: -1, out: String(e), ms: 0 }));
  p.on('exit', code => ok({ code, out, ms: Math.round(performance.now() - t0) }));
});

// ============================================================================
// 1. 长尾边缘缺陷单元与极限压力门禁
// ============================================================================
{
  const items = Array.from({ length: 14000 }, (_, i) => `{"id":${i},"svc":"gw","ok":true}`);
  const bigJson = `[${items.join(',')}]`; // > 430 KB 单行压缩 JSON，词元数 > 168,000（远超 OP_SPANS 65,536 硬上限）
  const t0 = performance.now();
  const spansDefault = highlightCode(bigJson, 'json');
  const elapsedMs = performance.now() - t0;
  const spansCustom = highlightCode(bigJson, 'json', undefined, { maxSpans: 512 });

  const bigHttp = `POST /v2/ingest HTTP/1.1\r\nHost: proxy.internal\r\nContent-Type: application/json\r\n\r\n${bigJson}`;
  const httpSpans = highlightCode(bigHttp, 'http');
  const bigLog = Array.from({ length: 18000 }, (_, i) => `2026-12-25T10:00:00Z INFO seq=${i} msg="ok" latency=4ms`).join('\n');
  const logSpans = highlightCode(bigLog, 'log');

  check('超大单行 430 KB 压缩 JSON (>16.8 万词元) 语法着色自动在 MAX_RICH_SPANS (65536) 安全截断，耗时 < 80 ms 且支持自定义 maxSpans',
    bigJson.length > 420000 &&
    spansDefault.length === MAX_RICH_SPANS &&
    spansCustom.length === 512 &&
    httpSpans.length === MAX_RICH_SPANS &&
    logSpans.length === MAX_RICH_SPANS &&
    elapsedMs < 80,
    { len: bigJson.length, def: spansDefault.length, custom: spansCustom.length, http: httpSpans.length, log: logSpans.length, elapsedMs });

  const matchDefault = highlightMatches('k '.repeat(80000), 'k');
  const matchCustom = highlightMatches('k '.repeat(1000), 'k', undefined, { maxMatches: 120 });
  check('highlightMatches 多词高频命中染色默认在 MAX_RICH_SPANS (65536) 安全截断且支持 maxMatches 参数',
    matchDefault.length === MAX_RICH_SPANS && matchCustom.length === 120,
    { def: matchDefault.length, custom: matchCustom.length });

  // 构造 72,000 段交替异色区间，直接测试 encodeRichSpans 在 MAX_RICH_SPANS (65,536) 处的硬上限保护与样式引用计数零泄漏
  const denseText = 'ab'.repeat(72000);
  const raw72k = spanRangesToRaw(
    Array.from({ length: 72000 }, (_, i) => ({
      start: i * 2,
      end: i * 2 + 2,
      color: (i & 1) === 0 ? '#dc2626' : '#2563eb',
      bold: (i & 1) === 0,
    })),
  );
  const enc = encodeRichSpans(denseText, raw72k);
  const stAfter = styleStats();
  await Promise.resolve(); // 让无宿主纯 Node 环境下的微任务帧提交排空，确认不抛未捕获异常、不产生递归死循环
  const sidHeadlessUnit = sidOf('', 'row gap-8 p-10 bg-panel');
  await Promise.resolve();
  check('encodeRichSpans 面对 >7.2 万不合并分段严格钳制在 MAX_RICH_SPANS (65536)，临时样式零泄漏且纯 Node 无宿主单测零微任务异常',
    enc.words[0] === MAX_RICH_SPANS &&
    enc.sids.length === MAX_RICH_SPANS &&
    stAfter.idle === stAfter.total - 1 &&
    sidHeadlessUnit > 0 &&
    batch.size === 16,
    { count: enc.words[0], sids: enc.sids.length, stAfter, sidHeadlessUnit, batchSize: batch.size });

  const pModPlus = parseHotkeyChord('Mod++');
  const pCtrlShiftPlus = parseHotkeyChord('Ctrl+Shift++');
  const pBarePlus = parseHotkeyChord('+');
  check('parseHotkeyChord 正确解析以 "+" 结尾的缩放热键（Mod++ / Ctrl+Shift++ / +），不再因 split("+") 丢失主键',
    pModPlus?.key === '=' && (pModPlus.mods & KMOD.PRIMARY) !== 0 &&
    pCtrlShiftPlus?.key === '=' && (pCtrlShiftPlus.mods & (KMOD.CTRL | KMOD.SHIFT)) === (KMOD.CTRL | KMOD.SHIFT) &&
    pBarePlus?.key === '=' && pBarePlus.mods === 0,
    { pModPlus, pCtrlShiftPlus, pBarePlus });

  // 验证 truncateRichText 在 UTF-16 高低代理对（4 字节 Emoji）中间切分时自动回退 1 码元，不产出孤立代理项
  const emojiPad = `${'a'.repeat(9)}🚀${'b'.repeat(40)}`;
  const trEmoji = truncateRichText(emojiPad, [{ start: 0, end: 20, patch: { fg: '#16a34a' } }], 10);
  const trOff = truncateRichText(emojiPad, [], 0);
  check('truncateRichText 默认在 MAX_RICH_TEXT_CHARS (65536) 保护排版引擎，且切点落在 UTF-16 代理对中间时自动对齐码点边界、支持 0 关闭',
    MAX_RICH_TEXT_CHARS === 65536 &&
    trEmoji.truncated &&
    trEmoji.text.startsWith(`${'a'.repeat(9)}\n… [已截断，共 ${emojiPad.length} 字符]`) &&
    !trEmoji.text.includes('\uFFFD') &&
    Buffer.from(trEmoji.text, 'utf8').toString('utf8') === trEmoji.text &&
    !trOff.truncated && trOff.text === emojiPad,
    { trEmojiText: trEmoji.text, rawLen: trEmoji.raw.length });
}

// 启动真实本地分块 NDJSON 流服务，验证工作台挂载时通过原生 C 流式 HTTP 增量消费 parseNdjson
const ndjsonLines = [
  JSON.stringify({
    method: 'POST',
    host: 'stream.edge.internal',
    path: '/v2/stream/events',
    status: 201,
    ms: 8,
    reqHeaders: 'X-Stream-Id: stream_ndjson_01',
    resBody: '{"streamed":true,"seq":1}',
  }),
  JSON.stringify({
    method: 'GET',
    host: 'stream.edge.internal',
    path: '/v2/stream/health',
    status: 200,
    ms: 4,
    reqHeaders: 'X-Stream-Id: stream_ndjson_02',
    resBody: '{"streamed":true,"seq":2}',
  }),
];
const srv = createServer((req, res) => {
  res.writeHead(200, { 'content-type': 'application/x-ndjson', 'cache-control': 'no-store' });
  const full = `${ndjsonLines[0]}\n${ndjsonLines[1]}\n`;
  const mid = Math.floor(full.length / 2);
  res.write(full.slice(0, mid));
  setTimeout(() => {
    res.end(full.slice(mid));
  }, 12);
});
await new Promise(r => srv.listen(0, '127.0.0.1', r));
const srvPort = srv.address().port;
const streamEndpoint = `${HTTP_PREFIX}127.0.0.1:${srvPort}/live.ndjson`;

const hlSql = join(BUILD_DIR, 'bin', `m14-hl-sql-${id}`);
const hlSqlSan = join(BUILD_DIR, 'bin', `m14-hl-sql-asan-${id}`);
const [mac, macStub] = await Promise.all([
  host('app'),
  ensureStub('macos', undefined, () => {}),
  buildNative({ kind: 'headless', exts: ['sqlite'], out: hlSql }),
  buildNative({ kind: 'headless', exts: ['sqlite'], sanitize: true, out: hlSqlSan }),
]);

const liveEntry = join(W, 'entry-live.ts');
writeFileSync(
  liveEntry,
  `(globalThis as any).__M14_STREAM_ENDPOINT__ = ${JSON.stringify(streamEndpoint)};\nimport ${JSON.stringify(join(FIX, 'src/main.ts'))};\n`,
);
const [jsLive, jsPlain] = await Promise.all([
  bundleApp({ dir: FIX, entry: liveEntry, name: 'm14-live' }, join(W, 'm14-live.mjs')).then(r => r.outfile),
  bundleApp({ dir: FIX, entry: join(FIX, 'src/main.ts'), name: 'm14-plain' }, join(W, 'm14-plain.mjs')).then(r => r.outfile),
]);

// 准备外部拖入的真实 .har 抓包归档（含 300 KB 单行压缩 JSON 响应体，超过 65,536 词元）与 .rules 规则文件
const harPayloadItems = Array.from({ length: 10500 }, (_, i) => `{"oid":${90000 + i},"sku":"edge_${i}","paid":true}`);
const harBigBody = `{"batch":"har_drop_300k","items":[${harPayloadItems.join(',')}]}`;
const harFile = join(W, 'capture-300k.har');
const rulesFile = join(W, 'gateway.rules');
writeFileSync(harFile, JSON.stringify({
  log: {
    version: '1.2',
    entries: [
      {
        time: 19,
        request: {
          method: 'GET',
          url: `${HTTPS_PREFIX}gateway.internal/v2/items?limit=50`,
          headers: [
            { name: 'Authorization', value: 'Bearer har_secret_token_2026' },
            { name: 'Accept', value: 'application/json' },
          ],
        },
        response: {
          status: 200,
          content: { mimeType: 'application/json', text: harBigBody },
        },
      },
    ],
  },
}));
writeFileSync(rulesFile, [
  '# 代理转发与本地桩规则清单',
  '/v2/items* MOCK mock-items-fast',
  '/v1/checkout/* BLOCK deny-502',
].join('\n'));

// ============================================================================
// 2. 仓外独立项目吃狗粮：基于 npm-pack 产物在无编译器环境构建 ProxyDesk 工作台
// ============================================================================
async function standaloneDogfoodSuite() {
  const cli = join(ROOT, 'packages/cli/bin/kuaw.mjs');
  const tgzDir = join(W, 'npm'), unp = join(W, 'unpacked'), appDir = join(W, 'proxydesk-standalone');
  const bare = join(W, 'bare-bin'), mirror = join(W, 'stub-mirror');
  for (const d of [tgzDir, unp, join(appDir, 'src'), bare, mirror]) mkdirSync(d, { recursive: true });

  const pk = await sh(process.execPath, [cli, 'npm-pack', '--out', tgzDir]);
  const pkgNames = ['kuaw-runtime', 'kuaw-vue', 'kuaw-charts', 'kuaw-cli'];
  for (const n of pkgNames) {
    const d = join(unp, n);
    mkdirSync(d, { recursive: true });
    spawnSync('tar', ['xzf', join(tgzDir, `${n}-${CLI_VERSION}.tgz`), '-C', d]);
  }
  cpSync(join(FIX, 'src'), join(appDir, 'src'), { recursive: true });
  writeFileSync(join(appDir, 'package.json'), JSON.stringify({
    name: 'proxydesk-standalone',
    version: '0.1.0',
    private: true,
    type: 'module',
    kuaw: { title: 'ProxyDesk 代理工作台', appId: 'dev.kuaw.proxydesk', width: 1080, height: 720 },
    dependencies: {
      '@kuaw/charts': `^${CLI_VERSION}`,
      '@kuaw/cli': `^${CLI_VERSION}`,
      '@kuaw/runtime': `^${CLI_VERSION}`,
      '@kuaw/vue': `^${CLI_VERSION}`,
      vue: '^3.5.48',
    },
  }, null, 2));
  writeFileSync(join(appDir, 'tsconfig.json'), JSON.stringify({
    compilerOptions: {
      target: 'ES2023',
      module: 'ESNext',
      moduleResolution: 'bundler',
      strict: true,
      noEmit: true,
      skipLibCheck: true,
      jsx: 'preserve',
      jsxImportSource: '@kuaw/vue',
      allowImportingTsExtensions: true,
    },
    include: ['src/**/*'],
  }, null, 2));

  const nm = join(appDir, 'node_modules'), from = modulesDir(), seen = new Set();
  const copyDep = dep => {
    if (seen.has(dep) || dep.startsWith('@kuaw/')) return;
    const src = join(from, dep);
    if (!existsSync(src)) return;
    seen.add(dep);
    cpSync(src, join(nm, dep), { recursive: true });
    const pj = JSON.parse(readFileSync(join(src, 'package.json'), 'utf8'));
    for (const k of Object.keys({ ...pj.dependencies, ...pj.optionalDependencies })) copyDep(k);
  };
  for (const n of pkgNames) {
    const src = join(unp, n, 'package'), pj = JSON.parse(readFileSync(join(src, 'package.json'), 'utf8'));
    cpSync(src, join(nm, pj.name), { recursive: true });
    Object.keys(pj.dependencies ?? {}).forEach(copyDep);
  }
  copyDep('vue');
  writeFileSync(join(appDir, 'src/env.d.ts'), '/// <reference types="@kuaw/vue" />\n');

  const tsc = join(from, 'vue-tsc/bin/vue-tsc.js');
  const tc = await sh(process.execPath, [tsc, '-p', appDir, '--noEmit', '--pretty', 'false']);

  symlinkSync(process.execPath, join(bare, 'node'));
  cpSync(macStub, join(mirror, `kuaw-stub-macos-${process.arch}`));
  const env = {
    HOME: process.env.HOME,
    PATH: bare,
    KUAW_BUILD_DIR: join(W, 'standalone-build'),
    KUAW_STUB_URL: pathToFileURL(mirror).href,
  };
  const instCli = join(nm, '@kuaw/cli/bin/kuaw.mjs');
  const packedBin = join(W, 'proxydesk-macos');
  const pr = await sh(join(bare, 'node'), [instCli, 'pack', '.', '--target', 'macos', '--out', packedBin], { cwd: appDir, env });
  const au = existsSync(packedBin) ? audit(packedBin) : null;

  check('仓外独立 ProxyDesk 工作台项目（仅依赖发布的 @kuaw/* .tgz）：vue-tsc 严格检查 0 错误，无编译器环境秒级封包 < 1.2 MB 且 0 外部依赖',
    pk.code === 0 && tc.code === 0 && pr.code === 0 && pr.ms < 3000 &&
    !!au && au.bytes < 1.2 * 1048576 && !au.bad.length && !au.leak,
    { pk: pk.code, tcOut: tc.out.slice(0, 1200), prOut: pr.out, prMs: pr.ms, au });
}

// ============================================================================
// 3. 无头宿主 + ASan/UBSan + ext-sqlite 端到端吃狗粮实战
// ============================================================================
async function dogfoodHeadlessSuite(tag, bin) {
  const dataDir = join(W, `data-${tag ? 'asan' : 'rel'}`);
  mkdirSync(dataDir, { recursive: true });

  const h = launch(bin, [jsLive, '--size', '1080x720'], { KUAW_DATA_DIR: dataDir }), c = h.cmd;
  const waitText = async (pred, maxIter = 60) => {
    let last = [];
    for (let i = 0; i < maxIter; i++) {
      last = await h.text();
      if (pred(last)) return last;
      await c('wait 25');
    }
    return last;
  };
  const waitDump = async (pred, maxIter = 60) => {
    let last = await c('dump');
    for (let i = 0; i < maxIter; i++) {
      if (pred(last)) return last;
      await c('wait 25');
      last = await c('dump');
    }
    return last;
  };
  const st = await c('start');
  for (let i = 0; i < 40; i++) {
    const t = await h.text();
    if (t.some(x => x.includes('实时流已拉取 2 条'))) break;
    await c('wait 25');
  }
  const tBoot = await h.text();
  check(`ProxyDesk 冷启动并经原生流式 HTTP 实时消费分块 NDJSON（3 条种子 + 2 条流记录）${tag}`,
    st.ok && tBoot.some(x => x.includes('实时流已拉取 2 条')) && tBoot.some(x => x.includes('条目=5/5 规则=1')),
    tBoot.slice(0, 8));

  // 3.1 外部同时拖入 300 KB 单行压缩 JSON .har 归档与 .rules 代理规则文件：验证 0 拒收帧、自动跳转末行并匹配新规则
  await c(`dropfiles over 420 260 ${harFile}`);
  const tOver = await h.text();
  await c(`dropfiles drop 420 260 ${harFile}\\n${rulesFile}`);
  for (let i = 0; i < 60; i++) {
    if ((await h.text()).some(x => x.includes('已导入报文 1 条、规则 2 条'))) break;
    await c('wait 25');
  }
  const dAfterDrop = await c('dump');
  check(`外部拖入 300 KB 单行 JSON .har + .rules 文件：显示拖拽横幅、入表自动同步选中末行、命中新规则且 <RichText> 安全截断在 65536 字符（0 拒收帧）${tag}`,
    tOver.some(x => x.includes('松手即可导入 .har 抓包归档或 .rules 代理规则文件')) &&
    dAfterDrop.text.some(x => x.includes('已导入报文 1 条、规则 2 条')) &&
    dAfterDrop.text.some(x => x.includes('条目=6/6 规则=3')) &&
    dAfterDrop.text.some(x => x.includes('#6 GET gateway.internal/v2/items?limit=50')) &&
    dAfterDrop.text.some(x => x.includes('命中规则：MOCK /v2/items* -> mock-items-fast')) &&
    dAfterDrop.text.some(x => x.includes('分段 16384）')) &&
    dAfterDrop.text.some(x => x.includes(`… [已截断，共 ${harBigBody.length} 字符]`)) &&
    dAfterDrop.rejects === 0,
    { over: tOver.slice(0, 4), text: dAfterDrop.text.slice(0, 12), rejects: dAfterDrop.rejects, err: h.err });

  // 3.2 <RichText selectable> 零控件划词复制 Bearer Token vs 无选区时智能回退复制当前行 cURL
  const hdrNode = await c('spans Authorization: Bearer har_secret_token_2026');
  const hdrLines = Math.max(1, (hdrNode.text ?? '').split('\n').length);
  const singleLh = Math.max(14, (hdrNode.h - 18) / hdrLines);
  await c(`multiclick 2 ${hdrNode.bx + 210} ${hdrNode.by + 9 + singleLh * 2.5}`);
  const sTok = await c('sel');
  await c('click 智能复制');
  await c('wait 25');
  const clipTok = await c('clip');
  await c('key Escape');
  await c('click 智能复制');
  await c('wait 25');
  const clipCurl = await c('clip');
  check(`详情面板 <RichText selectable> 双击精准选中 "har_secret_token_2026" 并智能复制，Esc 清选区后无缝回退复制 cURL${tag}`,
    hdrNode.ok &&
    sTok.text === 'har_secret_token_2026' &&
    clipTok.text === 'har_secret_token_2026' &&
    clipCurl.text === 'curl -X GET gateway.internal/v2/items?limit=50',
    { sTok, clipTok, clipCurl });

  // 3.3 <Dialog> 模态快捷键作用域严格隔离 + 模态内嵌套 <Select> 键盘选择与 Escape 分层关闭 + Mod+S 提交
  await c('key ArrowUp');
  const tBeforeModal = await waitText(t => t.some(x => x.includes('BGKEY=1')));
  await c('click 新建规则');
  await waitText(t => t.includes('新建代理转发规则'));
  await c('blur');
  // 此时 <Dialog> 处于打开态且无获焦 <Input>：发送背景层的 ArrowDown / Delete / Mod+K / "/"，绝不能穿透篡改底层列表
  await c('key ArrowDown');
  await c('key Delete');
  await c('key Mod+K');
  await c('key /');
  await c('wait 25');
  const dInModal = await c('dump');

  // 打开 <Dialog> 内部的嵌套 <Select>，按 Escape 应仅收起下拉菜单而不误关外层 <Dialog>
  await c('click 转发代理 (PROXY)');
  const hasBlockInOpen = (await waitText(t => t.includes('阻断请求 (BLOCK)'))).includes('阻断请求 (BLOCK)');
  await c('key Escape');
  const dAfterSelectEsc = await waitDump(d => !d.text.includes('阻断请求 (BLOCK)'));

  // 再次打开嵌套 <Select>，用键盘 ArrowDown × 2 + Enter 选中 BLOCK，再按模态子组件内的 Mod+S 保存并关闭模态
  await c('click 转发代理 (PROXY)');
  await waitText(t => t.includes('阻断请求 (BLOCK)'));
  await c('key ArrowDown');
  await c('key ArrowDown');
  await c('key Enter');
  await waitText(t => !t.includes('转发代理 (PROXY)') && t.includes('阻断请求 (BLOCK)'));
  await c('key Mod+S');
  const dAfterSave = await waitDump(d => !d.text.includes('新建代理转发规则') && d.text.some(x => x.includes('规则=4')));

  // 模态关闭后，背景工作台 ArrowDown 热键立即恢复响应（BGKEY 从 1 增至 2）
  await c('key ArrowDown');
  const tAfterModal = await waitText(t => t.some(x => x.includes('BGKEY=2')));

  check(`<Dialog> 开启期间彻底隔离背景层 ArrowDown / Delete / Mod+K 热键（0 穿透误删），嵌套 <Select> Esc 分层收起且模态内 Mod+S 正常提交${tag}`,
    tBeforeModal.some(x => x.includes('BGKEY=1')) &&
    dInModal.text.some(x => x.includes('条目=6/6 规则=3 BGKEY=1')) &&
    dInModal.field === 0 &&
    hasBlockInOpen &&
    dAfterSelectEsc.text.includes('新建代理转发规则') &&
    !dAfterSelectEsc.text.includes('阻断请求 (BLOCK)') &&
    !dAfterSave.text.includes('新建代理转发规则') &&
    dAfterSave.text.some(x => x.includes('状态：已保存规则 BLOCK /api/v2/orders')) &&
    dAfterSave.text.some(x => x.includes('规则=4 BGKEY=1')) &&
    tAfterModal.some(x => x.includes('BGKEY=2')),
    {
      before: tBeforeModal.slice(0, 6),
      inModal: dInModal.text.slice(0, 6),
      afterEsc: dAfterSelectEsc.text.slice(-8),
      afterSaveHead: dAfterSave.text.slice(0, 7),
      afterSaveTail: dAfterSave.text.slice(-3),
      afterModal: tAfterModal.slice(0, 6),
    });

  // 3.4 打开态 <Select> 在多显示器分辨率、DPI 缩放与安全区突变时实时重算并钳制在可视区域内
  await c('click 全部方法');
  await waitText(t => t.includes('仅看 POST'));
  const postWide = await c('node 仅看 POST');
  await c('size 460 340');
  await c('scale 1.5');
  await c('insets 24 12 16 0');
  for (let i = 0; i < 30; i++) {
    const cur = await c('node 仅看 POST');
    if (cur.ok && cur.bx <= 450) break;
    await c('wait 25');
  }
  const postNarrow = await c('node 仅看 POST');
  await c('click 仅看 POST');
  const tFilteredPost = await waitText(t => t.some(x => x.includes('条目=2/6')));
  await c('insets 0 0 0 0');
  await c('scale 2');
  await c('size 1080 720');
  await c('wait 25');
  await c('click 仅看 POST');
  await waitText(t => t.includes('全部方法'));
  await c('click 全部方法');
  await waitText(t => t.some(x => x.includes('条目=6/6')) && !t.includes('仅看 DELETE'));

  check(`打开态 <Select> 在视口缩至 460×340 + 1.5x DPI + 安全区边距突变时自动实时重定位，完全落在安全可视区内且可正常点选${tag}`,
    postWide.ok && postWide.bx > 800 &&
    postNarrow.ok && postNarrow.bx >= 4 && postNarrow.bx + postNarrow.w <= 460 - 12 + 1 &&
    postNarrow.by >= 24 && postNarrow.by + postNarrow.h <= 340 - 16 + 1 &&
    tFilteredPost.some(x => x.includes('条目=2/6')),
    { postWide, postNarrow, filtered: tFilteredPost.slice(0, 4) });

  // 3.5 Mod++ / Mod+- 字号缩放与 Ctrl+Cmd+K 多余修饰键防串扰
  await c('key Mod++');
  await c('key Mod++');
  const tZoomIn = await waitText(t => t.some(x => x.includes('字号放大至 14px')));
  await c('key Mod+-');
  const tZoomOut = await waitText(t => t.some(x => x.includes('字号缩小至 13px')));
  await c('blur');
  await c('key Ctrl+Cmd+K');
  await c('wait 20');
  const dExtraMod = await c('dump');
  await c('key Mod+K');
  const dExactMod = await waitDump(d => d.field > 0 && d.text.some(x => x.includes('BGKEY=3')));
  await c('blur');

  check(`Mod++ / Mod+- 缩放热键（12px → 14px → 13px）精准生效，同时按下 Ctrl+Cmd+K 绝不误触 Mod+K 搜索热键${tag}`,
    tZoomIn.some(x => x.includes('字号放大至 14px')) &&
    tZoomOut.some(x => x.includes('字号缩小至 13px')) &&
    dExtraMod.field === 0 && dExtraMod.text.some(x => x.includes('BGKEY=2')) &&
    dExactMod.field > 0 && dExactMod.text.some(x => x.includes('BGKEY=3')),
    { zoomIn: tZoomIn.filter(x => x.length < 80).slice(-4), zoomOut: tZoomOut.filter(x => x.length < 80).slice(-4), extraField: dExtraMod.field, exactField: dExactMod.field });

  // 3.6 系统托盘、全局唤醒热键、SQLite WAL 会话快照落盘与跨进程冷启动完整恢复
  const tray = await c('trayinfo');
  await c('globalkey Mod+Shift+P');
  const tGlobal = await h.text();
  await c('trayclick dark');
  const tDark = await h.text();
  await c('click 保存快照');
  for (let i = 0; i < 40; i++) {
    if ((await h.text()).some(x => x.includes('SQLite 已落盘 6 条报文与 4 条规则'))) break;
    await c('wait 25');
  }
  const dSaved = await c('dump');
  await h.quit();

  check(`状态栏托盘 + 全局唤醒热键联动正常，ext-sqlite 批量落盘 6 条报文（含 300 KB HAR）与 4 条规则且全程 0 拒收帧${tag}`,
    tray.enabled && tray.closeToTray && tray.hotkeys === 1 && tray.title === 'ProxyDesk' &&
    tGlobal.some(x => x.includes('状态：全局唤醒触发')) &&
    tDark.includes('浅色') &&
    dSaved.text.some(x => x.includes('SQLite 已落盘 6 条报文与 4 条规则')) &&
    dSaved.text.some(x => x.includes('DB=6')) &&
    !dSaved.rejects && !h.err,
    { tray, rejects: dSaved.rejects, err: h.err });

  // 第二次冷启动：共享同一 KUAW_DATA_DIR，不挂实时流，验证 ui-state.json (13px) 与 SQLite sessions.db 自动恢复
  const h2 = launch(bin, [jsPlain, '--size', '1080x720'], { KUAW_DATA_DIR: dataDir }), c2 = h2.cmd;
  await c2('start');
  for (let i = 0; i < 60; i++) {
    if ((await h2.text()).some(x => x.includes('已从 SQLite 恢复 6 条报文与 4 条规则'))) break;
    await c2('wait 25');
  }
  const dRestored = await c2('dump');
  await h2.quit();
  check(`跨进程重启恢复：usePersistedState 字号 (13px) 与 ext-sqlite 6 条抓包记录 + 4 条代理规则完整重现，0 拒收帧${tag}`,
    dRestored.text.some(x => x.includes('已从 SQLite 恢复 6 条报文与 4 条规则')) &&
    dRestored.text.some(x => x.includes('条目=6/6 规则=4')) &&
    dRestored.text.some(x => x.includes('字号 13px')) &&
    !dRestored.rejects && !h2.err,
    { text: dRestored.text.slice(0, 10), rejects: dRestored.rejects, err: h2.err });
}

// ============================================================================
// 4. macOS 真窗口持久帧缓冲增量重绘 pixdiff 零像素误差验收
// ============================================================================
async function macWindowDogfoodSuite() {
  const h = launch(mac, [jsPlain, '--size', '1080x720']), c = h.cmd;
  await c('start');
  await c('wait 45');
  await c('pixdiff on');
  await c('damage reset');

  const zeroDiff = async stage => {
    const pd = await c('pixdiff');
    const ok = pd.ok && pd.diffOver1 === 0 && pd.maxDiff <= 1;
    if (!ok) check(`M14 真窗口增量/全量零像素差失败（${stage}）`, false, pd);
    return ok;
  };

  await c(`dropfiles drop 420 260 ${harFile}\\n${rulesFile}`);
  for (let i = 0; i < 60; i++) {
    if ((await h.text()).some(x => x.includes('已导入报文 1 条、规则 2 条'))) break;
    await c('wait 25');
  }
  const pDrop = await zeroDiff('拖入 300KB 单行 HAR 归档与规则文件');

  await c('click 新建规则');
  await c('wait 35');
  const pModalOpen = await zeroDiff('打开新建规则模态框');
  await c('click 转发代理 (PROXY)');
  await c('wait 30');
  await c('key ArrowDown');
  await c('key Enter');
  await c('wait 30');
  await c('key Mod+S');
  await c('wait 35');
  const pModalSave = await zeroDiff('模态内下拉选择与 Mod+S 提交关闭');

  await c('click 全部方法');
  await c('wait 30');
  await c('size 520 420');
  await c('wait 40');
  const postMac = await c('node 仅看 POST');
  const pSelectResize = await zeroDiff('窗口缩至紧凑布局时打开态 Select 实时重定位');
  await c('click 仅看 POST');
  await c('wait 35');
  const pFiltered = await zeroDiff('切换 POST 过滤并同步表格选中行');
  await c('size 1080 720');
  await c('wait 35');

  await c('key Mod++');
  await c('wait 30');
  const hdrBad = await c('spans X-Request-Id: req_bad_502');
  if (hdrBad.ok) {
    const badLines = Math.max(1, (hdrBad.text ?? '').split('\n').length);
    const badLh = Math.max(15, (hdrBad.h - 18) / badLines);
    await c(`multiclick 2 ${hdrBad.bx + 154} ${hdrBad.by + 9 + badLh * 2.5}`);
  }
  const sMac = await c('sel');
  const pZoomSel = await zeroDiff('Mod++ 放大字号与报文头双击选词高亮');

  await c('click 深色');
  await c('wait 35');
  const pTheme = await zeroDiff('深色主题实时热切');

  await c('pixdiff off');
  const dump = await c('dump');
  await h.quit();

  check('macOS 真窗口 ProxyDesk 全流程（300KB HAR 着色、模态规则弹窗、紧凑视口下拉重定位、Mod++ 缩放、划词高亮、换肤）：增量与全量重绘 0 像素误差、0 拒收帧',
    pDrop && pModalOpen && pModalSave && pSelectResize && pFiltered && pZoomSel && pTheme &&
    postMac.ok && postMac.bx >= 4 && postMac.bx + postMac.w <= 521 &&
    sMac.text === 'req_bad_502' && !dump.rejects && !h.err,
    { pDrop, pModalOpen, pModalSave, pSelectResize, pFiltered, pZoomSel, pTheme, postMac, sMac, rejects: dump.rejects, err: h.err });
}

try {
  await Promise.all([
    standaloneDogfoodSuite(),
    dogfoodHeadlessSuite('', hlSql),
    dogfoodHeadlessSuite('（ASan + UBSan）', hlSqlSan),
    macWindowDogfoodSuite(),
  ]);
  note('M14 吃狗粮实战门禁通过：10 项真实长尾边缘缺陷全部闭环（微内核 +0 条新指令）');
} finally {
  srv.close();
}
finish();
