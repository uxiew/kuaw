// kuaw test：一键跑全部门禁。用法：kuaw test [名字…]；失败的步骤会把输出整段打出来。
// 互不相干的并行；量耗时的（热更新、断点、滚动）单独排在最后，免得被别的步骤拖慢。
import { spawn } from 'node:child_process';
import { existsSync, mkdirSync, readdirSync, statSync, writeFileSync } from 'node:fs';
import { homedir } from 'node:os';
import { join } from 'node:path';
import { BUILD_DIR, ROOT } from './lib.mjs';
const N = process.execPath, nat = join(ROOT, 'native/scripts/build-native.mjs'), cli = join(ROOT, 'packages/cli/bin/kuaw.mjs'), bin = f => join(BUILD_DIR, 'bin', f), dist = f => join(BUILD_DIR, 'dist', f), t = f => join(ROOT, 'tests', f);
const walk = d => readdirSync(d, { withFileTypes: true }).reduce((s, e) => s + (e.isDirectory() ? walk(join(d, e.name)) : e.isSymbolicLink() ? 0 : statSync(join(d, e.name)).size), 0), zig = join(homedir(), '.cache/zig'), base = String(existsSync(zig) ? walk(zig) : 0);
const st = join(BUILD_DIR, 'test/selftest'); mkdirSync(st, { recursive: true }); const san = { KUAW_SAN: '1' };
// [名字, 说明, 命令序列, 环境变量]；同一组里的并行
const groups = [
  [['build-native', '编译单元测试、模糊测试（ASan + UBSan）', [[N, nat, 'unit', '--sanitize'], [N, nat, 'fuzz', '--sanitize'], [N, nat, 'fuzz']]], ['build-macos', '打 macOS 单文件 + 审计', [[N, cli, 'build', 'examples/inspector', '--target', 'macos']]], ['types', '类型检查', [[N, t('types.mjs')]]]],
  [['unit', '微内核单元测试', [[bin('unit-asan')]]]],
  [['build-windows', '交叉编译 Windows 单文件 + PE 审计', [[N, cli, 'build', 'examples/inspector', '--target', 'windows']]], ['build-linux', '交叉编译 Linux 单文件 + ELF 审计', [[N, cli, 'build', 'examples/inspector', '--target', 'linux']]]],
  [['fuzz-1', '乱帧 20 万（种子 11）', [[bin('fuzz-asan'), '200000', '11']]], ['fuzz-2', '乱帧 20 万（种子 22）', [[bin('fuzz-asan'), '200000', '22']]], ['fuzz-leaks', '乱帧 4 万 + leaks', [['leaks', '--atExit', '--', bin('fuzz'), '40000', '33']]]],
  [['features', 'Vue 特性矩阵', [[N, t('features.mjs')]]], ['func', '示例应用 + 混写', [[N, t('func.mjs'), 'inspector', 'mix']]], ['headless', '跨平台纯 C 无头测试器', [[N, t('headless.mjs')]]], ['leaks', '整个应用的泄漏检查', [[N, t('func.mjs'), 'leaks']]]],
  [['init', '零样板项目脚手架端到端门禁', [[N, t('init.mjs')]]]],
  [['pack', '零编译器秒级单文件封包', [[N, t('pack.mjs')]]]],
  [['m5', 'Linux 双架构与 iOS/Android 移动端门禁', [[N, t('m5.mjs')]]]],
  [['android', 'kuaw apk、安卓定制与 Kotlin 插件', [[N, t('android.mjs')]]]],
  [['kuav', 'kuav 组件编译到 kuaw：更新、读屏、按下变色（旁边要有 kuav 仓库）', [[N, t('kuav.mjs')]]]],
  [['linux-desktop', 'Linux 桌面实测（Docker 里的真 GTK4、真键鼠、拼音输入法）', [[N, t('linux-desktop.mjs')]]]],
  [['asan-func', '功能回归（ASan + UBSan）', [[N, t('func.mjs'), 'inspector', 'mix', 'table']], san], ['asan-features', 'Vue 特性矩阵（ASan + UBSan）', [[N, t('features.mjs')]], san], ['asan-headless', '无头测试器（ASan + UBSan）', [[N, t('headless.mjs')]], san]],
  [['input', '受控输入防吞字', [[N, t('func.mjs'), 'input']]]],
  [['asan-input', '受控输入防吞字（ASan + UBSan）', [[N, t('func.mjs'), 'input']], san]],
  [['selftest', '发布版自检', [[dist(`kuaw-inspector-macos-${process.arch}`), '--self-test']], { KUAW_HIDDEN: '1' }, st]],
  [['table', '2 万行滚动、内存', [[N, t('func.mjs'), 'table']]]], [['m8', '原生 C 扩展 ABI 与 SQLite/Keychain 百万行门禁', [[N, t('m8.mjs')]]]], [['m9', '静态蓝图下沉、npm 包与五端发布包', [[N, t('m9.mjs')]]]], [['m10', '动画引擎、进出场过渡与窗口毛玻璃', [[N, t('m10.mjs')]]]], [['m11', '原生内联富文本、语法着色与等宽排版', [[N, t('m11.mjs')]]]], [['m12', '细粒度脏矩形裁剪与黄金像素对比回归', [[N, t('m12.mjs')]]]], [['m13', '静态文本选区复制、外部文件拖放与高刷同步', [[N, t('m13.mjs')]]]], [['m14', '主力代理工作台吃狗粮实战与长尾缺陷回归', [[N, t('m14.mjs')]]]], [['m15', '单文件安全自更新（Ed25519 + SHA-256 原子替换与重启）', [[N, t('m15.mjs')]]]], [['m16', '可选系统 WebView 逃生舱（--ext webview 挂载与双向桥）', [[N, t('m16.mjs')]]]], [['m17', '移动端独立上架壳工程与软键盘避让/生命周期/系统分享', [[N, t('m17.mjs')]]]], [['m21', '跨平台系统 API 与 @kuaw/ui 基础组件库门禁', [[N, t('m21_api_ui.mjs')]]]], [['m22', '原生 PTY 终端引擎、kex CLI 与轻量示例门禁', [[N, t('m22_nex.mjs')]]]], [['m24', 'Rex/Kex 协议对齐、系统原生应用 API 与 C11 循环旋转动效门禁', [[N, t('m24_rex_native_motion.mjs')]]]], [['m25', '多窗口：排版、弹窗、快捷键、输入框各管各的，面板搬家不重建', [[N, t('m25.mjs')]]]], [['m26', 'WebSocket：坏帧、粘包、断线、加密、并发', [[N, t('m26.mjs')]]]], [['m27', '启动：单实例、自定义链接、开机自启', [[N, t('m27.mjs')]]]], [['m28', '拖着换顺序、选日期', [[N, t('m28.mjs')]]]], [['m29', '双档预编译基底与多语言 npm 原生动态插件门禁', [[N, t('m29.mjs')]]]], [['m30', 'JS 引擎解耦（QuickJS / JSC / Node-API）与 WAMR 原生算力层门禁', [[N, t('m30.mjs')]]]], [['m31', '官方画布、3D、编辑器与富文档包（@kuaw-ext/*）门禁', [[N, t('m31.mjs')]]]], [['m32', '外挂浏览器内核 CEF、Servo（离线，用模拟库）', [[N, t('m32.mjs')]]]], [['hmr', '热更新', [[N, t('hmr.mjs')]]]], [['debug', '源码断点', [[N, t('debug.mjs')]]]], [['hygiene', '仓库洁癖', [[N, t('hygiene.mjs')]], { KUAW_ZIG_BASE: base }]],
];
const only = process.argv.slice(2), sum = [], LIMIT = process.env.CI ? 600000 : 180000; // GitHub 的机器慢，又没有编译缓存，m17 光编译就要三分多钟
const liveChildren = new Set();
const killChild = (p, sig = 'SIGKILL') => {
  if (!p?.pid) return;
  try { if (process.platform !== 'win32') process.kill(-p.pid, sig); else p.kill(sig); } catch { try { p.kill(sig); } catch {} }
};
for (const sig of ['SIGINT', 'SIGTERM', 'SIGHUP']) {
  process.on(sig, () => { for (const p of liveChildren) killChild(p, 'SIGKILL'); process.exit(130); });
}
process.on('exit', () => { for (const p of liveChildren) killChild(p, 'SIGKILL'); });
const run = ([cmd, ...args], env, cwd) => new Promise(ok => {
  if (cwd) mkdirSync(cwd, { recursive: true });
  let out = '';
  const p = spawn(cmd, args, { cwd: cwd ?? ROOT, env: { ...process.env, ...env }, detached: process.platform !== 'win32' });
  liveChildren.add(p);
  const kill = setTimeout(() => { out += `\n超过 ${LIMIT / 60000} 分钟，强制结束`; killChild(p, 'SIGKILL'); }, LIMIT);
  for (const s of [p.stdout, p.stderr]) s.on('data', d => (out += d));
  p.on('error', e => { clearTimeout(kill); liveChildren.delete(p); ok([1, String(e)]); });
  p.on('exit', c => { clearTimeout(kill); liveChildren.delete(p); ok([c ?? 1, out]); });
});
async function step([name, what, cmds, env, cwd]) {
  const t0 = performance.now(); let code = 0, out = ''; for (const c of cmds) { const [r, o] = await run(c, env, cwd); out += o; code ||= r; if (r) break; }
  const s = (performance.now() - t0) / 1000, passed = (out.match(/^通过 /gm) ?? []).length; sum.push({ name, what, ok: !code, seconds: +s.toFixed(1), passed, out }); console.log(`${code ? '✗' : '✓'} ${what}（${name}）${passed ? ` ${passed} 项` : ''} ${s.toFixed(1)} 秒`);
  if (code) console.log(out.split('\n').filter(l => !l.startsWith('通过 ')).join('\n').slice(-6000)); else for (const l of out.split('\n')) if (/^ {3}\S|灌了|leaks for|字节（/.test(l)) console.log(`    ${l.trim().slice(0, 260)}`);
}
const t0 = performance.now(); for (const g of groups) await Promise.all(g.filter(s => !only.length || only.includes(s[0])).map(step));
writeFileSync(join(BUILD_DIR, 'test/summary.json'), JSON.stringify(sum, null, 1)); const bad = sum.filter(s => !s.ok);
console.log(`\n${bad.length ? `失败：${bad.map(s => s.name).join('、')}` : '全部通过'}。${sum.length} 步，逐项检查 ${sum.reduce((n, s) => n + s.passed, 0)} 项，${((performance.now() - t0) / 1000).toFixed(0)} 秒`); process.exitCode = bad.length || !sum.length ? 1 : 0;
