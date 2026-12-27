// M5 Linux 桌面（x64 / arm64）与 iOS / Android 扩展全量门禁：
// 1. 零 sysroot 交叉编译 Linux x64 / arm64 生产单文件与无头宿主，纯 JS ELF64 审计（< 1.2 MB、仅依赖基础 glibc、0 路径泄漏）；
// 2. 无 C 编译器沙箱内执行 kuaw pack --target linux --arch x64|arm64 秒级封包（< 3 秒、幂等重封包零膨胀）；
// 3. 以 ASan + UBSan（-Wall -Wextra -Werror）编译并运行 Linux GTK4、iOS UIKit/CoreText/CoreGraphics 与 Android 单缓冲 JNI 宿主冒烟测试；
// 4. 校验 Android 16KB 页对齐配置与 Kotlin JNI 签名一致性，并在移动端视口（390×844 @ 3x + 灵动岛安全区）实测：
//    同一套零修改 examples/inspector .vue/.tsx 代码在无 JIT QuickJS-NG 下冷启动 < 200 ms、2 万行 120Hz 触屏惯性飞滚 < 8.33 ms/帧且 0 白屏。
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync, readdirSync, rmSync, symlinkSync } from 'node:fs';
import { join } from 'node:path';
import { audit, auditElf, buildNative, CORE_SOURCES, sanitizerClang, sdkOf } from '../native/scripts/build-native.mjs';
import { bundleApp, readApp } from '../packages/cli/src/compiler.ts';
import { ensureStub } from '../packages/cli/src/packer.ts';
import { APP, BUILD_DIR, check, finish, launch, note, ROOT, TMP } from './lib.mjs';

const median = a => [...a].sort((x, y) => x - y)[a.length >> 1] ?? 0;
const cli = join(ROOT, 'packages/cli/bin/kuaw.mjs');

// ---------- 1. Linux x64 & arm64 单文件交叉编译与 ELF64 审计 ----------
for (const arch of ['x64', 'arm64']) {
  const out = join(TMP, `kuaw-inspector-linux-${arch}-${process.pid}`);
  const t0 = performance.now();
  const r = spawnSync(process.execPath, [cli, 'build', APP, '--target', 'linux', '--arch', arch, '--out', out], {
    cwd: ROOT,
    encoding: 'utf8',
  });
  const ms = Math.round(performance.now() - t0);
  const a = existsSync(out) ? audit(out) : null;
  note(`Linux ${arch} 单文件交叉编译：${ms} ms，体积 ${a ? (a.bytes / 1024 / 1024).toFixed(2) : '?'} MB，依赖 [${a ? a.libs.join(', ') : ''}]`);
  check(`Linux ${arch} 单文件构建成功、< 1.2 MB、ELF64 架构匹配、0 非系统库、0 本机路径泄漏`,
    r.status === 0 && !!a && a.kind === 'ELF' && a.arch === arch &&
    a.bytes < 1.2 * 1024 * 1024 && a.bad.length === 0 && !a.leak &&
    !a.libs.some(l => /gtk|pango|cairo/i.test(l)),
    { status: r.status, out: `${r.stdout}${r.stderr}`.trim(), audit: a });

  const hlOut = join(TMP, `kuaw-headless-linux-${arch}-${process.pid}`);
  await buildNative({ target: 'linux', arch, kind: 'headless', out: hlOut });
  const aHl = auditElf(hlOut);
  check(`Linux ${arch} 纯 C 无头宿主交叉编译成功（${(aHl.bytes / 1024).toFixed(0)} KB，仅依赖基础 glibc）`,
    aHl.kind === 'ELF' && aHl.arch === arch && aHl.bad.length === 0 && aHl.bytes < 1.1 * 1024 * 1024,
    aHl);
  rmSync(out, { force: true });
  rmSync(hlOut, { force: true });
}

// ---------- 2. 零 C 编译器沙箱 kuaw pack --target linux (x64 & arm64) ----------
const stubX64 = await ensureStub('linux', undefined, () => {}, 'x64');
const stubArm64 = await ensureStub('linux', undefined, () => {}, 'arm64');
const bareBin = join(TMP, `bare-linux-pack-${process.pid}`);
rmSync(bareBin, { recursive: true, force: true });
mkdirSync(bareBin, { recursive: true });
symlinkSync(process.execPath, join(bareBin, 'node'));
const bareEnv = { ...process.env, PATH: bareBin, KUAW_BUILD_DIR: BUILD_DIR };

for (const [arch, stub] of [['x64', stubX64], ['arm64', stubArm64]]) {
  const packed = join(TMP, `packed-linux-${arch}-${process.pid}`);
  const repacked = join(TMP, `repacked-linux-${arch}-${process.pid}`);
  const t0 = performance.now();
  const r1 = spawnSync(join(bareBin, 'node'), [cli, 'pack', APP, '--target', 'linux', '--arch', arch, '--stub', stub, '--out', packed], {
    env: bareEnv,
    cwd: ROOT,
    encoding: 'utf8',
  });
  const ms1 = Math.round(performance.now() - t0);
  const a1 = existsSync(packed) ? audit(packed) : null;
  const r2 = spawnSync(join(bareBin, 'node'), [cli, 'pack', APP, '--target', 'linux', '--arch', arch, '--stub', packed, '--out', repacked], {
    env: bareEnv,
    cwd: ROOT,
    encoding: 'utf8',
  });
  const a2 = existsSync(repacked) ? audit(repacked) : null;
  note(`无编译器 Linux ${arch} 单文件封包：${ms1} ms，体积 ${a1 ? (a1.bytes / 1024 / 1024).toFixed(2) : '?'} MB`);
  check(`零编译器 kuaw pack --target linux --arch ${arch} < 3 秒、< 1.2 MB 且重复封包幂等零膨胀`,
    r1.status === 0 && ms1 < 3000 && !!a1 && a1.bytes < 1.2 * 1024 * 1024 && a1.bad.length === 0 && !a1.leak &&
    r2.status === 0 && !!a2 && a2.bytes === a1.bytes,
    { ms1, a1, a2, err1: r1.stderr, err2: r2.stderr });
  rmSync(packed, { force: true });
  rmSync(repacked, { force: true });
}
rmSync(bareBin, { recursive: true, force: true });

// ---------- 3. Linux GTK4 / iOS UIKit+CoreText / Android 单缓冲 JNI 三大宿主 ASan + UBSan 全路径实跑 ----------
await buildNative({ target: 'macos', kind: 'unit', sanitize: true, out: join(BUILD_DIR, 'bin', 'unit-asan') });
const asanObjDir = join(BUILD_DIR, 'obj', 'macos-asan');
const yogaMap = new Map();
for (const f of readdirSync(asanObjDir)) {
  if (f.startsWith('y_') && f.endsWith('.o')) yogaMap.set(f.split('.')[0], join(asanObjDir, f));
}
const yogaObjs = [...yogaMap.values()];
const cc = sanitizerClang();
const commonFlags = [
  ...sdkOf(cc),
  '-O1', '-g', '-fno-omit-frame-pointer',
  '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
  '-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-misleading-indentation', '-Wno-unused-function', '-Werror',
  `-I${join(ROOT, 'native/include')}`,
  `-I${join(BUILD_DIR, 'src/yoga')}`,
];
const coreSrcs = CORE_SOURCES.map(f => join(ROOT, 'native', f));

function buildAndRunAsanHost(name, extraArgs) {
  const binOut = join(TMP, `m5-${name}-asan-${process.pid}`);
  const comp = spawnSync(cc, [...commonFlags, ...coreSrcs, ...extraArgs, ...yogaObjs, '-lc++', '-o', binOut], { encoding: 'utf8' });
  if (comp.status !== 0) {
    rmSync(binOut, { force: true });
    return { ok: false, out: `编译失败:\n${comp.stdout}${comp.stderr}` };
  }
  const run = spawnSync(binOut, [], { encoding: 'utf8', timeout: 20000 });
  rmSync(binOut, { force: true });
  return { ok: run.status === 0, out: `${run.status ? `退出码 ${run.status}（对应冒烟程序里的 return ${run.status}）\n` : ''}${run.stdout}${run.stderr}`.trim() };
}

const rLinuxAsan = buildAndRunAsanHost('linux-gtk4', [
  '-std=gnu11', '-DKUAW_TEST', '-DKUAW_LINUX_NO_MAIN',
  `-I${join(ROOT, 'native/platform/linux')}`,
  join(ROOT, 'native/platform/linux/linux.c'),
  join(ROOT, 'native/tests/m5_linux_smoke.c'),
]);
if (rLinuxAsan.ok) note(rLinuxAsan.out);
check('Linux GTK4 + PangoCairo + Wayland IME + Portal 宿主通过 ASan + UBSan 全路径检验', rLinuxAsan.ok, rLinuxAsan.out);

const rIosAsan = buildAndRunAsanHost('ios-uikit', [
  '-fobjc-arc',
  '-DKUAW_IOS_STUB_HEADER="../tests/ios_uikit_stub.h"',
  `-I${join(ROOT, 'native/platform/ios')}`,
  '-framework', 'Foundation', '-framework', 'CoreGraphics', '-framework', 'CoreText', '-framework', 'ImageIO', '-framework', 'QuartzCore',
  join(ROOT, 'native/platform/ios/ios.m'),
  join(ROOT, 'native/tests/m5_ios_smoke.m'),
]);
if (rIosAsan.ok) note(rIosAsan.out);
check('iOS UIKit + 真 CoreGraphics/CoreText 光栅化 + 120Hz 惯性 + VoiceOver 宿主通过 ASan + UBSan 检验', rIosAsan.ok, rIosAsan.out);

const rAndroidAsan = buildAndRunAsanHost('android-jni', [
  '-std=gnu11',
  '-DKUAW_MOBILE_HOST',
  `-I${join(ROOT, 'native/platform/android')}`,
  join(ROOT, 'native/platform/android/android_jni.c'),
  join(ROOT, 'native/tests/m5_android_smoke.c'),
]);
if (rAndroidAsan.ok) note(rAndroidAsan.out);
check('Android 单 DirectByteBuffer 显示列表 + 512 槽测量缓存 + TalkBack JNI 宿主通过 ASan + UBSan 检验', rAndroidAsan.ok, rAndroidAsan.out);

const rAndroidWvAsan = buildAndRunAsanHost('android-jni-webview', [
  '-std=gnu11',
  '-DKUAW_MOBILE_HOST',
  '-DKUAW_WITH_EXT',
  `-I${join(ROOT, 'native/platform/android')}`,
  join(ROOT, 'native/core/ext.c'),
  join(ROOT, 'native/ext/webview/ext_webview.c'),
  join(ROOT, 'native/platform/android/android_jni.c'),
  join(ROOT, 'native/tests/m5_android_smoke.c'),
]);
check('Android --ext webview（WV_ANDROID_OPS 多线程主从调度 / Emoji MUTF-8 双向消息桥 / JSON 代理对求值 / 模态遮挡）通过 ASan + UBSan 检验',
  rAndroidWvAsan.ok, rAndroidWvAsan.out);

// 静态校验 Android 15–17 16KB 页大小对齐配置与 Kotlin external JNI 方法 1:1 对齐
const cmakeTxt = readFileSync(join(ROOT, 'native/platform/android/CMakeLists.txt'), 'utf8');
const ktTxt = readFileSync(join(ROOT, 'native/platform/android/KuawView.kt'), 'utf8');
const jniTxt = readFileSync(join(ROOT, 'native/platform/android/android_jni.c'), 'utf8');
const ktExternals = [...ktTxt.matchAll(/external fun (\w+)\(/g)].map(m => m[1]);
const allJniMatched = ktExternals.length >= 11 && ktExternals.every(fn => jniTxt.includes(`Java_dev_kuaw_KuawView_${fn}(`));
check('Android CMake 强制 16KB 页对齐（max-page-size=16384）且 KuawView.kt 全部 external 方法与 C JNI 1:1 对齐',
  cmakeTxt.includes('max-page-size=16384') && allJniMatched,
  { ktExternals });
// 这台机器上没有 Kotlin 编译器，签名和版本号两头对不上的话，编译、冒烟都发现不了，要到手机上才崩
const JTYPE = {
  String: 'Ljava/lang/String;',
  'String?': 'Ljava/lang/String;',
  Float: 'F',
  Boolean: 'Z',
  Int: 'I',
  'IntArray?': '[I',
  FloatArray: '[F',
  'FloatArray?': '[F',
};
const ktMeasure = /fun measureText\(([^)]*)\)/.exec(ktTxt)?.[1].split(',').map(x => JTYPE[x.split(':')[1].trim()]).join('');
const cMeasure = /"measureText", "\(([^)]*)\)V"/.exec(jniTxt)?.[1];
const ktWvOp = /fun webViewOp\(([^)]*)\)\s*:\s*String\?/.exec(ktTxt)?.[1].split(',').map(x => JTYPE[x.split(':')[1].trim()]).join('');
const cWvOp = /"webViewOp", "\(([^)]*)\)Ljava\/lang\/String;"/.exec(jniTxt)?.[1];
const hasSchedMain = /fun scheduleMainTasks\(\)/.test(ktTxt) && jniTxt.includes('"scheduleMainTasks", "()V"');
const abiTxt = readFileSync(join(ROOT, 'native/platform/android/jni_abi.h'), 'utf8');
const kuawHdrTxt = readFileSync(join(ROOT, 'native/include/kuaw.h'), 'utf8');
const ktConst = Object.fromEntries([...ktTxt.matchAll(/const val ((?:K(?:DL|DS|AX)|WV_(?:OP|EV))_\w+) = (0x[0-9A-Fa-f]+|\d+)/g)].map(m => [m[1], +m[2]]));
const cConst = Object.fromEntries([...abiTxt.matchAll(/\b((?:K(?:DL|DS|AX)|WV_(?:OP|EV))_\w+) = (0x[0-9A-Fa-f]+|\d+)u?/g)].map(m => [m[1], +m[2]]));
const ktCmds = Object.fromEntries([...ktTxt.matchAll(/const val ((?:CMD|LIFE)_\w+) = (\d+)/g)].map(m => [m[1], +m[2]]));
const cCmds = Object.fromEntries([...kuawHdrTxt.matchAll(/\b((?:CMD|LIFE)_\w+)\s*=\s*(\d+)/g)].map(m => [m[1], +m[2]]));
check('KuawView.kt 与 jni_abi.h / kuaw.h 的显示指令、WebView 操作码（WV_OP_* / WV_EV_*）、平台命令（CMD_* / LIFE_*）及 JNI 回调签名全部 1:1 对齐',
  !!ktMeasure && ktMeasure === cMeasure && !!ktWvOp && ktWvOp === cWvOp && hasSchedMain &&
  ktConst.KDL_VERSION === 3 && Object.keys(cConst).length >= 30 &&
  Object.entries(cConst).every(([k, v]) => ktConst[k] === v) &&
  Object.keys(ktCmds).length >= 14 && Object.entries(ktCmds).every(([k, v]) => cCmds[k] === v),
  { ktMeasure, cMeasure, ktWvOp, cWvOp, hasSchedMain, diff: Object.entries(cConst).filter(([k, v]) => ktConst[k] !== v), cmdDiff: Object.entries(ktCmds).filter(([k, v]) => cCmds[k] !== v) });

// ---------- 4. 同一套 examples/inspector 移动端无 JIT 冷启动 (< 200 ms)、自适应布局与 2 万行 120Hz 惯性满帧 ----------
const appMeta = readApp(APP);
const mobileBundle = join(BUILD_DIR, 'gen', `m5-mobile-inspector-${process.pid}.mjs`);
await bundleApp(appMeta, mobileBundle);
const mobileHl = join(BUILD_DIR, 'bin', `kuaw-mobile-hl-${process.pid}`);
await buildNative({
  target: 'macos',
  kind: 'headless',
  bundle: mobileBundle,
  out: mobileHl,
  window: { title: appMeta.title, width: 390, height: 844 },
});

const coldSamples = [];
for (let i = 0; i < 5; i++) {
  const h = launch(mobileHl, ['--size', '390x844', '--scale', '3']);
  const st = await h.cmd('start');
  if (st.ok) coldSamples.push(st.ms);
  await h.quit();
}
const coldMed = median(coldSamples);
note(`移动端视口（390×844 @ 3x）无 JIT QuickJS-NG 2 万行工作台冷启动中位数：${coldMed.toFixed(2)} ms（门禁 < 200 ms）`);
check('无 JIT QuickJS-NG 模式下 2 万行工作台冷启动 < 200 ms', coldSamples.length === 5 && coldMed < 200, coldSamples);

{
  const h = launch(mobileHl, ['--size', '390x844', '--scale', '3']), c = h.cmd;
  const st = await c('start');
  await c('wait 60');
  // 注入 iPhone 灵动岛 + 底部手势条安全区（59 / 0 / 34 / 0）
  await c('insets 59 0 34 0');
  const topBtn = await c('node 暂停');
  const exportPill = await c('node 导出');
  const mobileTree = await c('axtree');
  const mobileSplit = mobileTree.items?.find(x => x.role === 'splitter');
  // 执行 120Hz (8.33 ms/帧) 触屏高初速快划惯性飞滚直至自然停稳（约 205 帧）
  const fling = await c('touchfling 180 340 -3400 240');
  // 触屏轻点顶栏「暂停」与「仅异常」胶囊，验证手机窄屏下所有操作项均可见可点无横向溢出
  const tapPause = await c('touchtap 暂停');
  const tapErr = await c('touchtap 仅异常');
  await c('wait 40');
  const txtAfterTap = await h.text();
  // 动态旋转/扩宽回 960×640 桌面视口，验证 useViewport() 自动将 Split 切回左右分栏（600 DIP）
  await c('size 960 640');
  await c('wait 40');
  const deskTree = await c('axtree');
  const deskSplit = deskTree.items?.find(x => x.role === 'splitter');
  const ax = await c('ax');
  const d = await c('dump');
  await h.quit();

  note(`移动端 2 万行 120Hz 触屏惯性滑行：${fling.frames} 帧，平均 ${fling.avg.toFixed(3)} ms/帧，峰值 ${fling.max.toFixed(3)} ms/帧，白屏 ${fling.worstBlank} 行，滚至 ${fling.scroll.toFixed(0)} DIP`);
  check('灵动岛安全区内边距生效，顶部工具栏自动下移至 y >= 59 DIP 不被遮挡',
    st.ok && topBtn.ok && topBtn.by >= 59,
    topBtn);
  check('useViewport() 响应式适配：390×844 手机屏工具栏零横向溢出且自动切为上下分栏（340 DIP），切回 960×640 秒切左右分栏（600 DIP）',
    exportPill.ok && exportPill.bx >= 0 && exportPill.bx + exportPill.w <= 390 &&
    !!mobileSplit && mobileSplit.value === '340' && !!deskSplit && deskSplit.value === '600',
    { exportPill, mobileSplit, deskSplit });
  check('2 万行虚拟表格 120Hz 触屏惯性飞滚满帧（平均与峰值均 < 8.33 ms/帧）且全程 0 白屏',
    fling.ok && fling.frames >= 40 && fling.avg < 8.33 && fling.max < 8.33 && fling.worstBlank === 0 && fling.scroll > 1000,
    fling);
  check('移动端触屏轻点（暂停 + 仅异常过滤）精准触发响应式状态切换、无障碍树完整且全程 0 拒收 / 0 stderr',
    tapPause.ok && tapErr.ok && txtAfterTap.includes('继续') && !txtAfterTap.includes('已匹配 20000 /') &&
    ax.ok && ax.button >= 6 && d.rejects === 0 && h.err === '',
    { tapPause, tapErr, ax, rejects: d.rejects, err: h.err });
}

rmSync(mobileBundle, { force: true });
rmSync(mobileHl, { force: true });
finish();
