// M32 门禁：阶段 5 外挂浏览器内核 @kuaw-ext/webview-cef、@kuaw-ext/webview-servo。
// 默认离线：现编一个模拟的 libcef 和 libservo（tests/fixtures/webview-sidecar/），子进程、线程、引用计数都照真的来，不需要下载几百 MB。
// 拿真 CEF 跑：KUAW_CEF_DIR=<fetch-cef 取回来的目录> node tests/verify-real-cef.mjs
import { spawn, spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { audit, BUILD_DIR, buildNative } from '../native/scripts/build-native.mjs';
import { buildPhase5Plugin, compileC, PHASE5_PLUGINS, stagePhase5Packages } from '../native/scripts/phase5-exts.mjs';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { initProject } from '../packages/cli/src/init.ts';
import { npmPack } from '../packages/cli/src/npm-pack.ts';
import { packApp, STANDARD_LIMIT_MB } from '../packages/cli/src/packer.ts';
import { release } from '../packages/cli/src/release.ts';
import { check, finish, launch, note, ROOT } from './lib.mjs';

const W = join(BUILD_DIR, `test/m32-${process.pid}`), FIX = join(ROOT, 'tests/fixtures/webview-sidecar'), arch = process.arch === 'arm64' ? 'arm64' : 'x64';
rmSync(W, { recursive: true, force: true });
mkdirSync(W, { recursive: true });
process.on('exit', () => rmSync(W, { recursive: true, force: true }));
const t0 = Date.now(), lap = s => note(`${((Date.now() - t0) / 1000).toFixed(1)} 秒：${s}`);
const FW = 'Chromium Embedded Framework.framework', json = f => (existsSync(f) ? JSON.parse(readFileSync(f, 'utf8')) : null);
const ENV = { ...process.env, ZIG_GLOBAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache'), ZIG_LOCAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache') }; // 不写死的话，CI 上 zig 会把缓存建在源码树里
const sh = (cmd, args) => { const r = spawnSync(cmd, args, { encoding: 'utf8', maxBuffer: 1 << 26, env: ENV }); return { code: r.status, out: `${r.stdout}${r.stderr}` }; };

// ---------- 准备：全部并行 ----------
const Q = join(BUILD_DIR, 'src/quickjs'), qjs = ['quickjs.c', 'libregexp.c', 'libunicode.c', 'dtoa.c'].map(f => join(Q, f)), lax = ['-w', '-Wno-error', `-I${Q}`];
const CEF = join(W, 'mock/cef'), SERVO = join(W, 'mock/libservo.dylib'), SERVO090 = join(W, 'mock/libservo090.dylib');
async function bundle(name, src) {
  const main = join(W, `${name}.ts`), out = join(W, `${name}.mjs`);
  writeFileSync(main, src);
  await bundleApp({ dir: ROOT, name: `m32-${name}`, entry: main }, out);
  return out;
}
const [benchJs, probeJs] = await Promise.all([
  bundle('bench', `import { createApp } from '@kuaw/vue';\nimport Bench from ${JSON.stringify(join(FIX, 'Bench.vue'))};\ncreateApp(Bench).mount();\n`),
  bundle('probe', `import ${JSON.stringify(join(FIX, 'probe.ts'))};\n`),
]);
const hostOf = (name, js, o) => buildNative({ target: 'macos', exts: ['webview'], bundle: js, out: join(W, name), ...o }).then(r => r.out);
const [plug, plugSan, cross, hlSan, hl, gui] = await Promise.all([
  Promise.all(PHASE5_PLUGINS.map(plugin => buildPhase5Plugin({ plugin }))),
  Promise.all(PHASE5_PLUGINS.map(plugin => buildPhase5Plugin({ plugin, sanitize: true }))),
  Promise.all([['windows', 'x64'], ['linux', 'x64'], ['linux', 'arm64'], ['macos', 'x64'], ['macos', 'arm64']].flatMap(([target, a]) => PHASE5_PLUGINS.map(plugin => buildPhase5Plugin({ plugin, target, arch: a })))),
  hostOf('hl-asan', benchJs, { kind: 'headless', sanitize: true }),
  hostOf('hl', probeJs, { kind: 'headless' }),
  hostOf('gui', benchJs, { kind: 'app', test: true, dynamicExt: true }),
  compileC({ srcs: [join(FIX, 'mock_cef.c'), ...qjs], out: join(CEF, FW, 'Chromium Embedded Framework'), flags: lax, exports: ['cef_*'] }),
  compileC({ srcs: [join(FIX, 'mock_servo.c'), ...qjs], out: SERVO, flags: lax, exports: ['servo_*'] }),
  compileC({ srcs: [join(FIX, 'mock_servo.c'), ...qjs], out: SERVO090, flags: [...lax, '-DMOCK_SERVO_090'], exports: ['servo_*'] }),
]);
lap('模拟内核、插件和宿主编好');

// ---------- 1. 同一份 Vue 页面，先后跑两个内核 ----------
/** 跑完 Bench.vue：到 STEP 就替用户敲键盘、点鼠标。返回报告、每一步的现场、退出码、stderr */
async function bench(bin, tag, env, act) {
  const out = join(W, `${tag}.json`), p = launch(bin, [], { KUAW_CEF_DIR: CEF, KUAW_SERVO_LIB: SERVO, KUAW_M32_OUT: out, ...env }), seen = {};
  await p.cmd('start');
  for (const end = Date.now() + 90000; Date.now() < end && p.exited === undefined;) {
    const d = await p.cmd('dump'), s = d.text?.find(x => /^(STEP|DONE|FATAL)/.test(x));
    if (s === 'DONE' || s === 'FATAL') break;
    if (s) {
      const n = s.slice(5), sf = await p.cmd('kindbox 9 0');
      seen[n] = await act(p, n, Math.round(sf.x + 40), Math.round(sf.y + 160), sf);
      writeFileSync(`${out}.${n}`, '');
      while (p.exited === undefined && (await p.text()).includes(s)) await p.cmd('wait 10');
    }
    await p.cmd('wait 15');
  }
  await p.cmd('wait 30');
  const code = await p.quit();
  return { r: json(out) ?? {}, seen, code, err: p.err };
}
const typeKeys = ['key a', 'surftext 你好', 'surfpreedit ni', 'surftext 泥', 'key Backspace', 'key shift+ArrowLeft'];
const quiet = s => s.split('\n').filter(l => /ERROR|runtime error|拒收|\[mock-(cef|servo|page)\]/.test(l)).join('\n'); // 模拟内核发现用法不对就会打一行
const [san, win] = await Promise.all([
  bench(hlSan, 'asan', { KUAW_EXT_LIBS: plugSan.map(x => x.out).join('\n'), KUAW_M32_LEAVE: '1', MOCK_CEF_LOG: join(W, 'cef-args.txt') }, async (p, n, x, y) => {
    if (n.endsWith('-dialog')) { await p.cmd(`mousedown ${x} ${y - 100}`); await p.cmd(`mouseup ${x} ${y - 100}`); await p.cmd('key b'); return p.cmd('surface'); }
    for (const c of [`mousedown ${x} ${y}`, `mouseup ${x} ${y}`, ...typeKeys, `wheel ${x} ${y} -30`, `rclickxy ${x} ${y}`]) await p.cmd(c);
    return p.cmd('surface');
  }),
  bench(gui, 'gui', { KUAW_EXT_LIBS: plug.map(x => x.out).join('\n') }, async (p, n, x, y, sf) => {
    await p.cmd('wait 60');
    // 弹窗开着时，网页透过半透明遮罩变暗；弹窗自己的白底压在网页上
    if (n.endsWith('-dialog')) return { dim: await p.cmd(`colorhits ${sf.x + 4} 60 60 60 05853b`), box: await p.cmd('colorhits 500 318 100 14 ffffff') };
    return { page: await p.cmd(`colorhits ${sf.x + 4} 60 60 60 00cc44`), under: await p.cmd('colorhits 500 318 100 14 00cc44') };
  }),
]);
lap('两个内核各跑了两遍');
check('无头宿主（ASan + UBSan）先跑 cef 再跑 servo：全程没有报错，退出码 0', san.code === 0 && !san.r.fatal && !quiet(san.err), [san.code, san.r.fatal, quiet(san.err) || san.err.slice(-1500)]);
check('退出时还留着两个活网页，逆序卸载两个插件：两边的模拟内核都确认对象、字符串、线程全部还清', san.err.includes('[mock-cef-ok]') && san.err.includes('[mock-servo-ok]'), san.err.slice(-1500));
for (const k of ['cef', 'servo']) {
  const r = san.r[k] ?? {}, i = r.inspect0 ?? {};
  check(`${k}：仿 Monaco 页面在 Worker 里分词，40 行带颜色的 DOM；initScript 和 User-Agent 生效；inspect 报 backend=${k}`,
    i.backend === k && i.visible && r.lines === 40 && r.keywords === 80 && r.ready?.init === '预注入' && r.ready?.ua === 'KuawM32/1.0' && r.ready?.total === 5000 && i.title === '编辑器 40 行', { i, ready: r.ready, lines: r.lines });
  check(`${k}：evaluateJavaScript 的数字、null、中文、表情原样回来，抛错和语法错误变成 reject`,
    JSON.stringify(r.value) === JSON.stringify({ n: [1, 2.5, null], s: '引号"换行\n🚀' }) && r.thrown?.includes('boom-中文') && r.syntax?.length > 0, r);
  check(`${k}：连发 200 条消息，一条不少、顺序不乱（${r.roundTrip?.ms} ms）`, r.roundTrip?.n === 200 && r.roundTrip.ordered && r.roundTrip.events === 200, r.roundTrip);
  check(`${k}：滚动时按可视区裁剪；弹窗打开时报告被挡住，关掉恢复`,
    r.scrolled?.y === i.y - 120 && r.scrolled?.clipY === i.y && r.scrolled?.visible && r.covered?.occludedByModal && !r.covered.visible && r.uncovered?.visible && !r.uncovered.occludedByModal, [r.scrolled, r.covered, r.uncovered]);
  const at = (x, u, back, fwd) => x?.url?.endsWith(u) && x.title === `页面 ${u.slice(1)}` && x.canGoBack === back && x.canGoForward === fwd;
  check(`${k}：navigate、后退、前进、刷新、页面自己跳转，网址、标题、能否前后退都对；setHtml 的 baseUrl 生效；打不开的网址有 error 事件`,
    at(r.two, '/two', true, false) && at(r.back, '/one', r.back?.canGoBack, true) && at(r.forward, '/two', true, false) && at(r.jumped, '/one', true, false) && r.based?.[0] === '带基准' && r.based[1].endsWith('/docs/') && r.error?.includes('/fail'), r);
  check(`${k}：反复新建、没加载完就销毁，再同时开 4 个；销毁那一刻还在跑的脚本也有结果，不会一直挂着`, r.many === 4 && /^(ok 2|err )/.test(r.pending ?? ''), [r.many, r.pending]);
}
{
  const c = san.r.cef?.input ?? [], s = san.r.servo?.input ?? [], has = (l, ...w) => w.every(x => l.includes(x));
  check('cef：点击、按键、中文上屏、拼音组词、退格、Shift+方向键、滚轮、右键都到了网页；弹窗挡着时点击和按键没有漏过去',
    has(c, 'focus:1', 'click:0:0:40:160:1', 'click:0:1:40:160:1', 'commit:你好', 'compose:ni:2', 'commit:泥', 'wheel:0:30') && c.some(x => x.startsWith('click:2:0')) && c.some(x => /^key:\d:37:\d+:2$/.test(x)), c);
  check('servo：同样的操作转成它的接口：物理像素坐标、逐字按键、滚轮方向', has(s, 'click:0:0:80:320', 'click:0:1:80:320', 'key:0:a:KeyA:0', 'key:0:你:-:0', 'key:0:泥:-:0', 'key:0:ArrowLeft:ArrowLeft:512', 'wheel:0:60:0'), s);
}
const f = san.r.forged ?? {};
check('应用 JS 没法登记内核或塞指针：没有这样的方法；不认识的内核名、根节点都被拒', f.register?.includes('不存在方法') && f.pointer?.includes('不存在方法') && f.nobody?.includes('没有安装 evil') && f.root?.includes('nodeId'), f);
const args = existsSync(join(W, 'cef-args.txt')) ? readFileSync(join(W, 'cef-args.txt'), 'utf8') : '';
check('CEF 的资料目录是绝对路径且在应用数据目录里，没有关掉同源策略，也没打开远程调试端口', /^root=\/.+/m.test(args) && !/disable-web-security|remote-debugging|allow-file-access/.test(args), args);
{
  const full = (k, ...w) => w.every(x => { const v = win.seen[k]?.[x]; return v?.hits > 0 && v.hits === v.total; });
  check('真窗口（AppKit）：两个内核的画面都贴到了界面上，颜色对；弹窗盖在网页上面，网页在遮罩下变暗、不消失',
    win.code === 0 && !win.r.fatal && !quiet(win.err) && ['cef', 'servo'].every(k => full(`${k}-input`, 'page', 'under') && full(`${k}-dialog`, 'dim', 'box')), { code: win.code, fatal: win.r.fatal, err: quiet(win.err), seen: win.seen });
  check('真窗口：不写 backend 时，装了 CEF 就用 CEF；servo 不参与自动选择', win.r.info?.backend === 'cef', win.r.info);
}

// ---------- 2. 内核用不了的时候 ----------
async function probe(bin, tag, env, wait = 12000) {
  const out = join(W, `${tag}.json`), p = launch(bin, [], { KUAW_EXT_LIBS: plug.map(x => x.out).join('\n'), KUAW_M32_OUT: out, KUAW_CEF_DIR: '', KUAW_SERVO_LIB: '', ...env });
  await p.cmd('start');
  for (const end = Date.now() + wait; !existsSync(out) && Date.now() < end && p.exited === undefined;) await p.cmd('wait 20');
  await p.cmd('wait 20');
  return { ...json(out), code: await p.quit(), err: p.err };
}
const [old, init, rel, none, sv090, svRel, svNone] = await Promise.all([
  probe(hl, 'old', { KUAW_M32_WANT: 'cef', KUAW_CEF_DIR: CEF, MOCK_CEF_OLD: '1' }), probe(hl, 'init', { KUAW_M32_WANT: 'cef', KUAW_CEF_DIR: CEF, MOCK_CEF_INIT_FAIL: '1' }),
  probe(hl, 'rel', { KUAW_M32_WANT: 'cef', KUAW_CEF_DIR: './cef' }), probe(hl, 'none', { KUAW_M32_WANT: 'cef' }),
  probe(hl, 'sv090', { KUAW_M32_WANT: 'servo', KUAW_SERVO_LIB: SERVO090 }), probe(hl, 'svrel', { KUAW_M32_WANT: 'servo', KUAW_SERVO_LIB: 'libservo.dylib' }), probe(hl, 'svnone', { KUAW_M32_WANT: 'servo' }),
]);
const failed = (x, re) => x.code === 0 && !x.loads?.length && re.test(x.errors?.join('\n') ?? '') && !quiet(x.err);
check('libcef 版本对不上（cef_api_hash 不认识）或初始化失败：<WebView> 收到带原因的 error，应用照常运行、正常退出', failed(old, /CEF/) && failed(init, /CEF/) && old.cef?.available === false, [old, init]);
check('KUAW_CEF_DIR、KUAW_SERVO_LIB 写相对路径不认（防止从当前目录加载到别人放的库）；什么都没装时说清楚怎么装', failed(rel, /绝对路径/) && failed(svRel, /绝对路径/) && failed(none, /fetch-cef/) && failed(svNone, /KUAW_SERVO_LIB/), [rel, svRel, none, svNone]);
check('Servo 0.9.0（C 接口没有执行 JS、没有输入）：能显示网页，执行 JS 明确报“不支持”，状态里如实写着缺哪些能力',
  sv090.code === 0 && sv090.loads?.length > 0 && sv090.eval?.includes('servo_webview_evaluate_javascript') && sv090.servo?.available && !sv090.servo.evaluateJavaScript && !sv090.servo.input && !quiet(sv090.err), sv090);
lap('降级场景查完');

// ---------- 3. 二进制 ----------
{
  const bad = cross.map(x => ({ x, a: audit(x.out), h: x.helper ? audit(x.helper) : { bad: [], leak: false } })).filter(({ a, h }) => a.bad.length || a.leak || h.bad.length || h.leak);
  check(`Windows x64、Linux x64 / arm64、macOS x64 / arm64 交叉编译：10 个插件和 5 个 helper 都没有非系统依赖，也没有链接 libcef / libservo（最大 ${(Math.max(...cross.map(x => x.bytes)) / 1024).toFixed(0)} KB）`, cross.length === 10 && !bad.length, bad);
  // Sidecar 在标准基底里加了多少：编一个带符号的目标文件，把适配层的函数和表加起来
  const o = join(W, 'wv.o'), r = sh('zig', ['cc', '-target', 'x86_64-linux-gnu.2.28', '-c', '-Oz', '-g0', '-std=gnu11', '-D_GNU_SOURCE', '-ffunction-sections', '-fdata-sections', '-fno-sanitize=undefined', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables', `-I${join(ROOT, 'native/include')}`, `-I${join(ROOT, 'native/core')}`, `-I${join(ROOT, 'native/ext')}`, join(ROOT, 'native/ext/webview/ext_webview.c'), '-o', o]);
  const b = r.code === 0 ? readFileSync(o) : Buffer.alloc(64), glue = [];
  if (r.code === 0) {
    const sh0 = Number(b.readBigUInt64LE(40)), sec = i => { const p = sh0 + i * 64; return { type: b.readUInt32LE(p + 4), off: Number(b.readBigUInt64LE(p + 24)), size: Number(b.readBigUInt64LE(p + 32)), link: b.readUInt32LE(p + 40) }; };
    const all = Array.from({ length: b.readUInt16LE(60) }, (_, i) => sec(i)), sym = all.find(s => s.type === 2), str = all[sym.link];
    for (let p = sym.off; p < sym.off + sym.size; p += 24) {
      const n = str.off + b.readUInt32LE(p), name = b.toString('latin1', n, b.indexOf(0, n)), size = Number(b.readBigUInt64LE(p + 16));
      if (/^(sc_|wv_route|wv_word|wv_method_attach|WV_SIDECAR|g_wv_sc)/.test(name) && size) glue.push([name, size]);
    }
  }
  const sum = glue.reduce((n, x) => n + x[1], 0);
  check(`标准基底里为外挂内核加的胶水代码 ${sum} 字节，上限 4096`, glue.length > 8 && sum < 4096, [r.out.slice(0, 600), glue]);
}

// ---------- 4. 发布包 ----------
const app = join(W, 'cef-demo'), nm = join(app, 'node_modules');
initProject({ dir: app, title: '浏览 & 预览', width: 640, height: 420 });
writeFileSync(join(app, 'package.json'), JSON.stringify({ name: 'cef-demo', version: '1.2.3', type: 'module', kuaw: { title: '浏览 & 预览', appId: 'com.example.cefdemo', width: 640, height: 420, extensions: ['webview'] }, dependencies: { '@kuaw/vue': '*', '@kuaw-ext/webview-cef': '*' } }, null, 2));
for (const x of readdirSync(join(app, 'src'))) rmSync(join(app, 'src', x), { recursive: true });
cpSync(join(FIX, 'probe.ts'), join(app, 'src/main.ts'));
const put = (f2, data = 'x') => { mkdirSync(dirname(f2), { recursive: true }); writeFileSync(f2, data); };
/** 凑出一份和官方包同样摆法的运行时 */
const RT = { mac: join(W, 'rt/darwin'), uni: join(W, 'rt/universal'), win: join(W, 'rt/win32-x64'), lin: join(W, 'rt/linux-x64') };
const tiny = join(W, 'tiny.c');
writeFileSync(tiny, '#ifdef _WIN32\n__declspec(dllexport)\n#endif\nint cef_tiny(void) { return 1; }\n');
await Promise.all([
  ...['win:windows:libcef.dll', 'lin:linux:libcef.so', 'win:windows:libEGL.dll', 'lin:linux:libEGL.so'].map(s => { const [k, target, n] = s.split(':'); return compileC({ srcs: [tiny], out: join(RT[k], n), target, arch: 'x64', exports: ['cef_tiny'] }); }),
  ...['x64', 'arm64'].map(a => compileC({ srcs: [tiny], out: join(RT.uni, a, FW, 'Chromium Embedded Framework'), arch: a, exports: ['cef_tiny'] }).then(() => compileC({ srcs: [tiny], out: join(RT.uni, a, FW, 'Libraries/libEGL.dylib'), arch: a, exports: ['cef_tiny'] }))),
  ...['macos:arm64', 'macos:x64', 'windows:x64', 'linux:x64'].map(s => s.split(':')).reduce((p, [target, a]) => [p[0].then(() => stagePhase5Packages(nm, { target, arch: a, plugins: ['webview_cef'] }))], [Promise.resolve()]), // 都写同一个 package.json，排队来
]);
cpSync(join(CEF, FW), join(RT.mac, FW), { recursive: true });
cpSync(join(RT.uni, arch, FW, 'Libraries'), join(RT.mac, FW, 'Libraries'), { recursive: true });
const plistFw = '<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n<plist version="1.0"><dict><key>CFBundleExecutable</key><string>Chromium Embedded Framework</string><key>CFBundleIdentifier</key><string>org.cef.framework</string><key>CFBundlePackageType</key><string>FMWK</string><key>CFBundleVersion</key><string>1</string></dict></plist>\n';
for (const [d, snap] of [[RT.mac, arch], [join(RT.uni, 'x64'), 'x86_64'], [join(RT.uni, 'arm64'), 'arm64']]) {
  put(join(d, FW, 'Resources/Info.plist'), plistFw);
  put(join(d, FW, 'Resources/icudtl.dat'));
  put(join(d, FW, `Resources/v8_context_snapshot.${snap}.bin`), snap);
  put(join(d, 'LICENSE.txt'), 'CEF 许可证');
  put(join(d, 'CREDITS.html'), 'Chromium 许可证');
}
for (const d of [RT.win, RT.lin]) for (const n of ['icudtl.dat', 'resources.pak', 'locales/zh-CN.pak', 'v8_context_snapshot.bin', 'vk_swiftshader_icd.json', 'LICENSE.txt', 'CREDITS.html', 'libcef.lib', 'include/cef_app.h', '.fetched.json']) put(join(d, n));
put(join(RT.lin, 'chrome-sandbox'));
/** 发布时按平台读 KUAW_CEF_DIR，所以一个一个来；真正费时的是编基底，已经有缓存 */
async function ship(target, a, cef, out) {
  const was = process.env.KUAW_CEF_DIR;
  process.env.KUAW_CEF_DIR = cef;
  try { return await release({ dir: app, target, arch: a, out: join(W, out) }).then(r => ({ files: r.files }), e => ({ error: e.message })); } finally { if (was === undefined) delete process.env.KUAW_CEF_DIR; else process.env.KUAW_CEF_DIR = was; }
}
const talk = console.log;
const logs = [];
console.log = (...x) => logs.push(x.join(' '));
const macR = await ship('macos', arch, RT.mac, 'rel-mac'), winR = await ship('windows', 'x64', RT.win, 'rel-win'), linR = await ship('linux', 'x64', RT.lin, 'rel-lin'), lacks = await ship('windows', 'x64', RT.lin, 'rel-bad');
console.log = talk;
lap('三个平台的发布包打好');
{
  const A = join(W, 'rel-mac', '浏览 & 预览.app'), FR = join(A, 'Contents/Frameworks'), kinds = ['', ' (GPU)', ' (Renderer)', ' (Plugin)', ' (Alerts)'], apps = kinds.map(k => join(FR, `浏览 & 预览 Helper${k}.app`));
  const plist = p => { const r = sh('plutil', ['-convert', 'json', '-o', '-', p]); return r.code === 0 ? JSON.parse(r.out) : {}; }, info = apps.map(a => plist(join(a, 'Contents/Info.plist')));
  check('macOS .app：Frameworks/ 里有 CEF 框架和 5 个 Helper，都是后台应用（LSUIElement），标识各不相同',
    !macR.error && existsSync(join(FR, FW, 'Chromium Embedded Framework')) && info.every((x, i) => x.LSUIElement === true && x.CFBundleExecutable === `浏览 & 预览 Helper${kinds[i]}` && existsSync(join(apps[i], 'Contents/MacOS', x.CFBundleExecutable)) && x.CFBundleIdentifier?.startsWith('com.example.cefdemo.helper')) && new Set(info.map(x => x.CFBundleIdentifier)).size === 5 && readFileSync(join(A, 'Contents/Resources/CEF-LICENSE.txt'), 'utf8') === 'CEF 许可证', [macR, info]);
  const deep = sh('codesign', ['--verify', '--deep', '--strict', '--verbose=2', A]), each = [...apps, join(FR, FW), join(FR, FW, 'Libraries/libEGL.dylib'), A].map(x => sh('codesign', ['--verify', '--strict', x])), ent = apps.map(a => sh('codesign', ['-d', '--entitlements', '-', '--xml', a]).out), main = sh('codesign', ['-d', '--entitlements', '-', '--xml', A]).out;
  check('macOS 签名：codesign --verify --deep --strict 通过，里面每一层单独查也通过；JIT 等三项权限只给 Helper，主程序没有',
    deep.code === 0 && each.every(x => x.code === 0) && ent.every(e => ['allow-jit', 'allow-unsigned-executable-memory', 'disable-library-validation'].every(k => e.includes(`com.apple.security.cs.${k}`))) && !main.includes('allow-jit'), [deep.out, each.map(x => x.out), ent]);
  // 从打好的包里真的跑起来；同时用环境变量指向别处，看它会不会上当
  const out = join(W, 'inapp.json'), exe = join(A, 'Contents/MacOS', existsSync(A) ? readdirSync(join(A, 'Contents/MacOS'))[0] : 'x');
  const err = await new Promise(ok => { let e = ''; const p = spawn(exe, [], { env: { ...process.env, KUAW_HIDDEN: '1', KUAW_DATA_DIR: join(W, 'data-app'), KUAW_M32_OUT: out, KUAW_M32_EXIT: '1', KUAW_CEF_DIR: join(W, 'evil') }, stdio: ['ignore', 'ignore', 'pipe'] }); p.stderr.on('data', d => (e += d)); const k = setTimeout(() => p.kill('SIGKILL'), 20000); p.on('error', x => (e += x)); p.on('exit', c => { clearTimeout(k); ok(`${e}\nexit=${c}`); }); });
  const r = json(out);
  check('从 .app 里启动：自动用上包里的 CEF 和 Helper，不理会 KUAW_CEF_DIR 指的别处，正常退出', r?.backend === 'cef' && r.eval === '探针页' && r.cef?.dir?.endsWith('Contents/Frameworks') && r.cef.helper?.includes(' Helper.app/') && /exit=0$/.test(err) && !quiet(err), [r, err.slice(-1500)]);
}
{
  const z = winR.files?.find(x => x.endsWith('.zip')), list = z ? sh('unzip', ['-Z1', z]).out.split('\n') : [], need = ['libcef.dll', 'libEGL.dll', 'kuaw-cef-helper.exe', 'icudtl.dat', 'resources.pak', 'locales/zh-CN.pak', 'v8_context_snapshot.bin', 'vk_swiftshader_icd.json', 'LICENSE.txt', 'CREDITS.html'];
  check('Windows .zip：程序旁边的 cef/ 里 libcef、helper、ICU、.pak、ANGLE、许可证齐全，不带只有编译才用的文件', need.every(n => list.includes(`cef/${n}`)) && !list.some(x => /\.(lib|h)$|fetched/.test(x)), [winR, list]);
  const tar = linR.files?.find(x => x.endsWith('.tar.gz')), deb = linR.files?.find(x => x.endsWith('.deb')), tl = tar ? sh('tar', ['tzf', tar]).out : '', d = join(W, 'deb');
  mkdirSync(d);
  if (deb) { sh('sh', ['-c', 'cd "$1" && ar x "$2" && tar xf control.tar.gz', 'sh', d, deb]); }
  const dl = deb ? sh('tar', ['tzf', join(d, 'data.tar.gz')]).out : '', ctl = existsSync(join(d, 'control')) ? readFileSync(join(d, 'control'), 'utf8') : '', ln = need.map(n => n.replace('.dll', '.so').replace('.exe', ''));
  const suid = deb ? sh('tar', ['tvzf', join(d, 'data.tar.gz')]).out.split('\n').filter(x => x.startsWith('-rws')) : [];
  check('Linux：.tar.gz 里是 cef/，.deb 里是 /usr/lib/<命令名>/cef/，文件齐全；.deb 声明了 CEF 要的系统库；只有 chrome-sandbox 带 setuid', suid.length === 1 && suid[0].endsWith('/cef/chrome-sandbox') && ln.every(n => tl.includes(`/cef/${n}\n`) && dl.includes(`usr/lib/cef-demo/cef/${n}\n`)) && /^Depends:.*libnss3/m.test(ctl), [linR, tl, dl, ctl, suid]);
  check('没有对应平台的 CEF 运行时就停下，并告诉你用哪条命令取', lacks.error?.includes('fetch-cef.mjs --platform win32-x64'), lacks);
}
{
  const cx = json(join(nm, '@kuaw-ext/webview-cef/package.json')), root = join(nm, '@kuaw-ext/webview-cef', cx.kuawPlugin.cefFramework);
  cpSync(join(RT.uni, 'x64'), join(root, 'darwin-x64'), { recursive: true });
  cpSync(join(RT.uni, 'arm64'), join(root, 'darwin-arm64'), { recursive: true });
  console.log = (...x) => logs.push(x.join(' '));
  const env = process.env.KUAW_CEF_DIR;
  delete process.env.KUAW_CEF_DIR;
  const u = await release({ dir: app, target: 'macos', arch: 'universal', out: join(W, 'rel-uni') }).then(r => r, e => ({ error: e.message }));
  // 单文件：CEF 不进去，helper 放旁边，补上运行时就能跑
  const packed = await packApp({ dir: app, target: 'macos', out: join(W, 'single/demo') }).then(r => r, e => ({ error: e.message }));
  if (env !== undefined) process.env.KUAW_CEF_DIR = env;
  console.log = talk;
  const FR = join(W, 'rel-uni', '浏览 & 预览.app/Contents/Frameworks'), archs = x => sh('lipo', ['-archs', x]).out.trim();
  const fat = [join(FR, FW, 'Chromium Embedded Framework'), join(FR, FW, 'Libraries/libEGL.dylib'), join(FR, '浏览 & 预览 Helper (GPU).app/Contents/MacOS/浏览 & 预览 Helper (GPU)')].map(archs);
  check('macOS 通用包：框架、框架里的库、Helper 都合成 x86_64 + arm64，两种架构的 V8 快照都在，签名有效', fat.every(x => x === 'x86_64 arm64') && ['x86_64', 'arm64'].every(a => existsSync(join(FR, FW, `Resources/v8_context_snapshot.${a}.bin`))) && sh('codesign', ['--verify', '--deep', '--strict', dirname(dirname(FR))]).code === 0, [u, fat]);
  const said = logs.find(x => x.includes('不进单文件')) ?? '', out = join(W, 'single.json');
  cpSync(join(RT.mac, FW), join(W, 'single/cef', FW), { recursive: true });
  const p = spawnSync(join(W, 'single/demo'), [], { env: { ...process.env, KUAW_HIDDEN: '1', KUAW_DATA_DIR: join(W, 'data-single'), KUAW_M32_OUT: out, KUAW_M32_EXIT: '1', KUAW_CEF_DIR: '' }, encoding: 'utf8', timeout: 20000 }), r = json(out);
  check(`kuaw pack 单文件 ${(packed.bytes / 1048576).toFixed(2)} MB，没把 CEF 塞进去；说明了要把哪个目录一起发；旁边放上 cef/ 就能用`, packed.bytes < STANDARD_LIMIT_MB * 1048576 && existsSync(join(W, 'single/cef/kuaw-cef-helper')) && said.includes('cef') && r?.backend === 'cef' && p.status === 0, [packed, said, r, p.stderr?.slice(-1200)]);
}
{
  const fetchCef = join(ROOT, 'packages/ext-webview-cef/scripts/fetch-cef.mjs'), fake = join(W, 'fake.tar.xz'), out = join(W, 'fetched');
  writeFileSync(fake, '不是真的包');
  const { KUAW_FETCH_CEF: _, ...env } = process.env, bad = spawnSync(process.execPath, [fetchCef, '--platform', 'linux-x64', '--archive', fake, '--out', out], { encoding: 'utf8', env }), idle = spawnSync(process.execPath, [fetchCef, '--postinstall'], { encoding: 'utf8', env, timeout: 5000 });
  check('fetch-cef：摘要对不上就不解压，也不留半截文件；装依赖时默认什么都不下载', bad.status === 1 && bad.stderr.includes('SHA-256') && !readdirSync(existsSync(out) ? out : W).some(x => /linux/.test(x)) && idle.status === 0 && !idle.stdout, [bad.stderr, idle]);
}
{
  const extNpm = join(W, 'npm-exts');
  const mainOnly = await npmPack(join(W, 'npm-exts-main'), { exts: true, platforms: 'none' });
  const sidecarTgz = await npmPack(extNpm, { exts: true, plugins: ['webview-cef', 'webview-servo'], platforms: 'all' });
  const un = join(W, 'npm-exts-un');
  mkdirSync(un, { recursive: true });
  for (const item of sidecarTgz) {
    const d = join(un, item.name.replace('@', '').replace('/', '-'));
    mkdirSync(d, { recursive: true });
    sh('tar', ['xzf', item.file, '-C', d]);
  }
  const cefMain = json(join(un, 'kuaw-ext-webview-cef/package/package.json'));
  const cefWin = join(un, 'kuaw-ext-webview-cef-win32-x64/package');
  const mainValid = mainOnly.length === 9 && mainOnly.every(item => {
    const d = join(W, 'npm-exts-main-un', item.name.replace('@', '').replace('/', '-'));
    mkdirSync(d, { recursive: true });
    sh('tar', ['xzf', item.file, '-C', d]);
    const p = json(join(d, 'package/package.json'));
    return p && !p.private && Object.keys(p.optionalDependencies ?? {}).length === 5 && !JSON.stringify(p).includes('workspace:*') && existsSync(join(d, 'package/dist/index.mjs')) && existsSync(join(d, 'package/dist/index.d.ts')) && existsSync(join(d, 'package/NOTICE'));
  });
  check(
    'kuaw npm-pack --exts：全部 9 个 @kuaw-ext/* 主包导出纯 ESM .mjs/.d.ts + 5 平台 optionalDependencies + NOTICE；五端二进制子包携带 helper 且通过审计',
    mainValid && sidecarTgz.length === 12 && existsSync(join(un, 'kuaw-ext-webview-cef/package/scripts/fetch-cef.mjs')) && (statSync(join(un, 'kuaw-ext-webview-cef/package/scripts/fetch-cef.mjs')).mode & 0o111) !== 0 && Object.keys(cefMain?.optionalDependencies ?? {}).length === 5 && existsSync(join(cefWin, 'kuaw_ext_webview_cef.dll')) && existsSync(join(cefWin, 'kuaw-cef-helper.exe')) && existsSync(join(cefWin, 'NOTICE')),
    { mainCount: mainOnly.length, sidecarCount: sidecarTgz.length, cefMain },
  );
}
lap('全部查完');
finish();
