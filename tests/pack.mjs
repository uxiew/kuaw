// M4 零 C 编译器秒级单文件封包（kuaw pack）验收：
// 1. 构造彻底剥离 clang / zig / cc / c++ / ld / strip / codesign 的纯 Node 沙箱 PATH（仅含 node 软链）；
// 2. 在无编译器沙箱内分别打包 macOS 与 Windows 单文件可执行程序，硬性验证单次耗时 < 3000 ms、体积 < 1.2 MB / < 1.5 MB；
// 3. 用系统 /usr/bin/codesign -vvv --strict 校验纯 JS 生成的 Mach-O SHA-256 代码签名；
// 4. 验证重复封包幂等性（二进制体积不膨胀），并直接运行封包产物（无任何命令行参数）验证 pack_load() 自解压执行与窗口元数据。
import { spawn, spawnSync } from 'node:child_process';
import { createHash, randomBytes } from 'node:crypto';
import { cpSync, existsSync, mkdirSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { basename, join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { audit, buildNative } from '../native/scripts/build-native.mjs';
import { ensureStub } from '../packages/cli/src/packer.ts';
import { APP, BUILD_DIR, check, finish, launch, note, ROOT, TMP } from './lib.mjs';

// 先确保两端的预编译基底与无头基底已就绪（模拟用户下载官方发布的预编译 stub）
const [macStub, winStub, stdMacStub] = await Promise.all([
  ensureStub('macos', undefined, () => {}),
  ensureStub('windows', undefined, () => {}),
  ensureStub('macos', undefined, () => {}, undefined, 'std'),
]);
const hlStub = join(BUILD_DIR, 'bin', `pack-hl-stub-${process.pid}`);
const hlExtStub = join(BUILD_DIR, 'bin', `pack-hl-ext-stub-${process.pid}`);
await Promise.all([
  buildNative({ target: 'macos', kind: 'headless', out: hlStub }),
  buildNative({ target: 'macos', kind: 'headless', exts: ['sqlite', 'keychain', 'webview'], out: hlExtStub }),
]);
void stdMacStub;

// 构造零 C 编译器、零系统 codesign 的隔离 PATH：目录里只有 node 一个可执行文件
const bareBin = join(TMP, `bare-path-${process.pid}`);
rmSync(bareBin, { recursive: true, force: true });
mkdirSync(bareBin, { recursive: true });
symlinkSync(process.execPath, join(bareBin, 'node'));
const bareEnv = {
  ...process.env,
  PATH: bareBin,
  KUAW_BUILD_DIR: BUILD_DIR,
};

// 确认隔离 PATH 下确实找不到 clang、zig 与 codesign
for (const tool of ['clang', 'zig', 'codesign']) {
  const probe = spawnSync(tool, ['--version'], { env: bareEnv });
  check(`无编译器沙箱 PATH 已彻底屏蔽 ${tool}`, probe.error?.code === 'ENOENT', probe.error?.code ?? probe.status);
}

const cli = join(ROOT, 'packages/cli/bin/kuaw.mjs');
function runPackCli(args) {
  const t0 = performance.now();
  const r = spawnSync(join(bareBin, 'node'), [cli, 'pack', ...args], { env: bareEnv, cwd: ROOT, encoding: 'utf8' });
  return { ok: r.status === 0, ms: Math.round(performance.now() - t0), out: `${r.stdout}${r.stderr}`.trim() };
}

// 1. 零编译器环境秒级封包 macOS 单文件
const macPacked = join(TMP, `packed-inspector-macos-${process.pid}`);
const rMac = runPackCli([APP, '--target', 'macos', '--stub', macStub, '--out', macPacked]);
const aMac = existsSync(macPacked) ? audit(macPacked) : null;
note(`无编译器 macOS 单文件封包：${rMac.ms} ms，体积 ${aMac ? (aMac.bytes / 1024 / 1024).toFixed(2) : '?'} MB`);
check('零编译器环境 kuaw pack --target macos 成功且耗时 < 3 秒', rMac.ok && rMac.ms < 3000, [rMac.ms, rMac.out]);
check('macOS 封包产物 < 1.2 MB、0 非系统库、0 本机路径泄漏',
  !!aMac && aMac.bytes < 1.2 * 1024 * 1024 && aMac.bad.length === 0 && !aMac.leak,
  aMac);

// 用苹果官方 /usr/bin/codesign --strict 校验纯 JS 生成的 SHA-256 代码签名
const csVerify = spawnSync('/usr/bin/codesign', ['-vvv', '--strict', macPacked], { encoding: 'utf8' });
check('纯 JS 生成的 Mach-O __LINKEDIT 载荷与 SHA-256 签名通过 Apple codesign --strict 严格校验',
  csVerify.status === 0,
  `${csVerify.stdout}${csVerify.stderr}`.trim());

// 2. 零编译器环境秒级封包 Windows 单文件
const winPacked = join(TMP, `packed-inspector-win-${process.pid}.exe`);
const rWin = runPackCli([APP, '--target', 'windows', '--stub', winStub, '--out', winPacked]);
const aWin = existsSync(winPacked) ? audit(winPacked) : null;
note(`无编译器 Windows 单文件封包：${rWin.ms} ms，体积 ${aWin ? (aWin.bytes / 1024 / 1024).toFixed(2) : '?'} MB`);
check('零编译器环境 kuaw pack --target windows 成功且耗时 < 3 秒', rWin.ok && rWin.ms < 3000, [rWin.ms, rWin.out]);
check('Windows 封包产物 < 1.5 MB、GUI 子系统、0 非系统 DLL、0 本机路径泄漏',
  !!aWin && aWin.x64 && aWin.gui && aWin.bytes < 1.5 * 1024 * 1024 && aWin.bad.length === 0 && !aWin.leak,
  aWin);

// 3. 幂等重封包验证：拿已经封包过的二进制直接当 --stub 再次封包，体积不累积膨胀
const macRepack = join(TMP, `repacked-macos-${process.pid}`);
const winRepack = join(TMP, `repacked-win-${process.pid}.exe`);
const rrMac = runPackCli([APP, '--target', 'macos', '--stub', macPacked, '--out', macRepack]);
const rrWin = runPackCli([APP, '--target', 'windows', '--stub', winPacked, '--out', winRepack]);
const csRepack = spawnSync('/usr/bin/codesign', ['-vvv', '--strict', macRepack], { encoding: 'utf8' });
check('对已封包产物再次执行 kuaw pack 保持严格幂等（字节数零膨胀且重签合法）',
  rrMac.ok && rrWin.ok && csRepack.status === 0 &&
  audit(macRepack).bytes === aMac.bytes && audit(winRepack).bytes === aWin.bytes,
  [aMac?.bytes, existsSync(macRepack) && audit(macRepack).bytes, aWin?.bytes, existsSync(winRepack) && audit(winRepack).bytes]);

// 4. 运行封包后的无头单文件（零命令行参数）：验证 pack_load() 自解压读取 JS 包与窗口标题/尺寸
const hlPacked = join(TMP, `packed-hl-inspector-${process.pid}`);
const rHl = runPackCli([APP, '--target', 'macos', '--stub', hlStub, '--out', hlPacked]);
const csHl = spawnSync('/usr/bin/codesign', ['-vvv', '--strict', hlPacked], { encoding: 'utf8' });
check('封包至无头基底同样 < 3 秒并通过 codesign --strict', rHl.ok && rHl.ms < 3000 && csHl.status === 0, [rHl.ms, rHl.out]);
{
  const h = launch(hlPacked, []), c = h.cmd;
  const st = await c('start');
  await c('wait 80');
  const txt0 = await h.text();
  const axPress = await c('axpress 清空');
  await c('wait 40');
  const txt1 = await h.text();
  const d = await c('dump');
  await h.quit();
  check('直接无参运行封包单文件：pack_load() 准确自解压窗口标题/尺寸与 Vue/TSX 2 万行抓包业务',
    st.ok && st.title === 'kuaw Inspector' && st.w === 960 && st.h === 640 &&
    txt0.includes('已匹配 20000 / 共 20000 条') && axPress.ok && txt1.includes('已匹配 0 / 共 0 条') &&
    d.rejects === 0 && h.err === '',
    { st, rejects: d.rejects, err: h.err });
}

// 5. 直接无参运行真实 GUI 生产基底（kuaw-stub-macos）封包产物，验证生产 AppKit 可执行文件自解压运行
const miniDir = join(TMP, `pack-mini-app-${process.pid}`);
const proofFile = join(TMP, `pack-gui-proof-${process.pid}.json`);
mkdirSync(join(miniDir, 'src'), { recursive: true });
writeFileSync(join(miniDir, 'package.json'), JSON.stringify({
  name: 'pack-proof',
  type: 'module',
  kuaw: { title: '封包真机自检', width: 520, height: 360 },
  dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' },
}));
writeFileSync(join(miniDir, 'src/main.ts'), [
  "import { h, onMounted } from 'vue';",
  "import { createApp, fs, Text, View } from '@kuaw/vue';",
  `const out = ${JSON.stringify(proofFile)};`,
  'const App = {',
  '  setup() {',
  "    onMounted(() => { setTimeout(() => { fs.writeText(out, JSON.stringify({ ok: true, engine: 'quickjs-pack' })); }, 30); });",
  "    return () => h(View, { class: 'p-12' }, () => [h(Text, null, () => '封包已启动')]);",
  '  },',
  '};',
  'createApp(App).mount();',
].join('\n'));
const guiProofBin = join(TMP, `packed-gui-proof-${process.pid}`);
const rGui = runPackCli([miniDir, '--target', 'macos', '--stub', macStub, '--out', guiProofBin]);
if (rGui.ok) {
  const child = spawn(guiProofBin, [], { env: { ...process.env, KUAW_HIDDEN: '1' }, stdio: 'ignore' });
  const deadline = Date.now() + 8000;
  while ((!existsSync(proofFile) || !readFileSync(proofFile, 'utf8').trim().endsWith('}')) && Date.now() < deadline) await new Promise(r => setTimeout(r, 25));
  child.kill('SIGTERM');
  await new Promise(r => child.once('exit', r));
}
const proof = existsSync(proofFile) ? JSON.parse(readFileSync(proofFile, 'utf8')) : null;
check('生产级 GUI 封包单文件（kuaw-stub-macos）无参启动并完成 QuickJS + Vue 挂载自证',
  rGui.ok && proof?.ok === true && proof?.engine === 'quickjs-pack',
  [rGui.out, proof]);

// 6. 无编译器沙箱通过 KUAW_STUB_URL 镜像拉取预编译基底 + KUAW_STUB_SHA256 完整性校验（含篡改拦截）
const mirrorDir = join(TMP, `pack-mirror-${process.pid}`);
const freshStubDir = join(TMP, `pack-fresh-stubs-${process.pid}`);
const mirrorPacked = join(TMP, `packed-from-mirror-${process.pid}`);
mkdirSync(mirrorDir, { recursive: true });
cpSync(macStub, join(mirrorDir, basename(macStub)));
const macSha = createHash('sha256').update(readFileSync(macStub)).digest('hex');
const rBadSha = spawnSync(join(bareBin, 'node'), [cli, 'pack', miniDir, '--slim', '--target', 'macos', '--out', mirrorPacked], {
  env: { ...bareEnv, KUAW_STUB_DIR: freshStubDir, KUAW_STUB_URL: pathToFileURL(mirrorDir).href, KUAW_STUB_SHA256: '0'.repeat(64) },
  cwd: ROOT, encoding: 'utf8',
});
check('KUAW_STUB_SHA256 摘要不匹配时严密拒收预编译基底且不落盘污染缓存',
  rBadSha.status !== 0 && !existsSync(join(freshStubDir, basename(macStub))),
  `${rBadSha.stdout}${rBadSha.stderr}`.trim());

const rGoodSha = spawnSync(join(bareBin, 'node'), [cli, 'pack', miniDir, '--slim', '--target', 'macos', '--out', mirrorPacked], {
  env: { ...bareEnv, KUAW_STUB_DIR: freshStubDir, KUAW_STUB_URL: pathToFileURL(mirrorDir).href, KUAW_STUB_SHA256: macSha },
  cwd: ROOT, encoding: 'utf8',
});
check('无编译器沙箱在不传 --stub 时通过 KUAW_STUB_URL + SHA-256 自动拉取预编译基底并完成封包',
  rGoodSha.status === 0 && existsSync(join(freshStubDir, basename(macStub))) && existsSync(mirrorPacked),
  `${rGoodSha.stdout}${rGoodSha.stderr}`.trim());

// 7. 双档预编译基底（默认标准档 vs --slim 裸核护栏）与自定义扩展基底（--stub <sqlite+keychain+webview>）秒级封包回归门禁
const extAppDir = join(TMP, `pack-ext-app-${process.pid}`);
mkdirSync(join(extAppDir, 'src'), { recursive: true });
writeFileSync(join(extAppDir, 'package.json'), JSON.stringify({
  name: 'pack-ext-app',
  type: 'module',
  kuaw: {
    title: '定制扩展基底封包',
    width: 640,
    height: 420,
    extensions: ['sqlite', 'keychain', 'webview'],
  },
  dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' },
}, null, 2));
writeFileSync(join(extAppDir, 'src/main.ts'), [
  "import { h, onMounted, ref } from 'vue';",
  "import { createApp, hasExtension, openDatabase, sqliteVersion, Text, View, webview } from '@kuaw/vue';",
  'const App = {',
  '  setup() {',
  "    const status = ref('BOOT');",
  '    onMounted(async () => {',
  '      const db = await openDatabase(":memory:");',
  '      await db.exec("CREATE VIRTUAL TABLE docs USING fts5(body); INSERT INTO docs VALUES (\'kuaw pack custom ext stub\');");',
  '      const rows = await db.query<{ body: string }>("SELECT body FROM docs WHERE docs MATCH \'custom\'");',
  '      await db.close();',
  '      const wv = webview.info();',
  '      status.value = `EXT_PACK_OK:${sqliteVersion()}:${rows.length}:${hasExtension("keychain")}:${wv.backend}`;',
  '    });',
  "    return () => h(View, { class: 'p-12' }, () => [h(Text, null, () => status.value)]);",
  '  },',
  '};',
  'createApp(App).mount();',
].join('\n'));
const extPacked = join(TMP, `packed-hl-ext-${process.pid}`);
const extRepacked = join(TMP, `repacked-hl-ext-${process.pid}`);
const extStdPacked = join(TMP, `packed-std-ext-${process.pid}`);
const rExtSlimGuard = runPackCli([extAppDir, '--target', 'macos', '--slim', '--out', extPacked]);
const rExtStdPack = runPackCli([extAppDir, '--target', 'macos', '--out', extStdPacked]);
const aExtStd = existsSync(extStdPacked) ? audit(extStdPacked) : null;
const rExtPack = runPackCli([extAppDir, '--target', 'macos', '--stub', hlExtStub, '--out', extPacked]);
const rExtRepack = runPackCli([extAppDir, '--target', 'macos', '--stub', extPacked, '--out', extRepacked]);
const csExt = existsSync(extPacked) ? spawnSync('/usr/bin/codesign', ['-vvv', '--strict', extPacked], { encoding: 'utf8' }) : { status: 1 };
let extRunTxt = [];
if (rExtPack.ok) {
  const h = launch(extPacked, []);
  await h.cmd('start');
  for (let i = 0; i < 40 && !(await h.text()).some(t => t.startsWith('EXT_PACK_OK:')); i++) {
    await h.cmd('wait 25');
  }
  extRunTxt = await h.text();
  await h.quit();
}
check('kuaw pack 默认标准档零编译器直封 sqlite+keychain+webview (< 3.5 MB)，--slim 严密阻断可选扩展，传入定制 --stub 幂等零膨胀且驱动 SQLite FTS5 + WebView',
  !rExtSlimGuard.ok &&
  rExtStdPack.ok && !!aExtStd && aExtStd.bytes < 3.5 * 1024 * 1024 && aExtStd.bad.length === 0 &&
  rExtPack.ok && rExtPack.ms < 3000 &&
  rExtRepack.ok && audit(extRepacked).bytes === audit(extPacked).bytes &&
  csExt.status === 0 &&
  extRunTxt.some(t => /^EXT_PACK_OK:3\.\d+\.\d+:1:true:headless$/.test(t)),
  { slimGuard: rExtSlimGuard.out, stdPack: rExtStdPack.out, aExtStd, packOut: rExtPack.out, extRunTxt });

const bloatDir = join(TMP, `pack-bloat-app-${process.pid}`);
const bloatBin = join(TMP, `packed-bloat-${process.pid}`);
mkdirSync(join(bloatDir, 'src'), { recursive: true });
writeFileSync(join(bloatDir, 'package.json'), JSON.stringify({
  name: 'pack-bloat',
  type: 'module',
  kuaw: { title: '体积红线拦截验证', width: 480, height: 320 },
  dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' },
}));
writeFileSync(
  join(bloatDir, 'src/main.ts'),
  `const PAYLOAD = ${JSON.stringify(randomBytes(260 * 1024).toString('base64'))};\nconsole.log(PAYLOAD.length);\n`,
);
const rBloat = runPackCli([bloatDir, '--target', 'macos', '--stub', macStub, '--out', bloatBin]);
check('默认裸基底（即使显式传入 --stub 裸基底）仍严格死守 1.2 MB 体积红线，超标 JS 载荷被准确拦截',
  !rBloat.ok && rBloat.out.includes('体积超过 1.2 MB'),
  rBloat.out);

rmSync(extAppDir, { recursive: true, force: true });
rmSync(bloatDir, { recursive: true, force: true });
rmSync(mirrorDir, { recursive: true, force: true });
rmSync(freshStubDir, { recursive: true, force: true });
rmSync(mirrorPacked, { force: true });
rmSync(bareBin, { recursive: true, force: true });
rmSync(miniDir, { recursive: true, force: true });
rmSync(proofFile, { force: true });
for (const f of [macPacked, winPacked, macRepack, winRepack, hlPacked, guiProofBin, hlStub, hlExtStub, extPacked, extRepacked, extStdPacked, bloatBin]) rmSync(f, { force: true });
finish();
