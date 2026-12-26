// M17（P6：移动端独立上架壳工程 kuaw eject ios|android + 软键盘避让 / 前后台生命周期 / 系统分享）端到端门禁：
// 1. 零默认膨胀门禁：未引用 share / useAppLifecycle 的桌面应用（examples/inspector）100% 摇树剥离移动端模块（+0 B）；
// 2. 无头 + ASan+UBSan 全链路门禁：useViewport().keyboardHeight / keyboardOpen 响应式同步、短表单 <ScrollView> 聚焦 <Input>
//    双向自动滚入可见区与收起键盘归位、useAppLifecycle 前后台/内存告警状态流与进后台打断未闭合触屏手势、share() 多行 UTF-8 与多附件透传；
// 3. kuaw dev（--child node 子进程双管道）与嵌入式 QuickJS-NG 100% 行为同构；
// 4. kuaw eject ios 上架合规门禁：Xcode project.pbxproj / Info.plist / PrivacyInfo.xcprivacy 全部通过 Apple plutil -lint，
//    1024×1024 AppIcon 为 24 位无透明通道 RGB（colorType=2，防 ITMS-90717），含隐私清单（35F9.1 / C617.1，防 ITMS-91053）、
//    --prebuilt-ios 静态库封入 KuawCore.xcframework，以及防误覆盖护栏（默认拒覆盖、--sync 保手改配置、--force 重建）；
// 5. kuaw eject android 上架合规门禁：compileSdk/targetSdk 35、16KB 页对齐（useLegacyPackaging=false + extractNativeLibs=false +
//    max-page-size=16384）、adjustResize 软键盘模式、包名关键字清洗、KuawView.kt 零漂移同步与 16KB ELF64 预编译库校验；
// 6. 独立 npm 包（kuaw npm-pack）外部沙箱执行 kuaw eject all 端到端验证。
import { spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { buildNative } from '../native/scripts/build-native.mjs';
import { aliasPlugin, baseOptions, bundleApp, esbuild, vuePlugin } from '../packages/cli/src/compiler.ts';
import { androidPackageOf, eject } from '../packages/cli/src/eject.ts';
import { npmPack } from '../packages/cli/src/npm-pack.ts';
import { modulesDir } from '../packages/cli/src/workspace.ts';
import { APP, BUILD_DIR, check, finish, launch, note, ROOT, TMP } from './lib.mjs';

const W = join(TMP, `m17-${process.pid}`);
const cli = join(ROOT, 'packages/cli/bin/kuaw.mjs');
rmSync(W, { recursive: true, force: true });
mkdirSync(W, { recursive: true });

/** 构造最小合法 64 位 arm64 ELF 动态库（指定 PT_LOAD p_align 用于测试 4KB 拒收与 16KB 放行） */
function makeMockArm64ElfSo(pageAlign) {
  const buf = Buffer.alloc(256, 0);
  buf[0] = 0x7f; buf[1] = 0x45; buf[2] = 0x4c; buf[3] = 0x46; // \x7fELF
  buf[4] = 2; // ELFCLASS64
  buf[5] = 1; // ELFDATA2LSB
  buf[6] = 1; // EV_CURRENT
  buf.writeUInt16LE(3, 16); // ET_DYN
  buf.writeUInt16LE(183, 18); // EM_AARCH64
  buf.writeUInt32LE(1, 20);
  buf.writeBigUInt64LE(64n, 32); // e_phoff = 64
  buf.writeUInt16LE(64, 52); // e_ehsize
  buf.writeUInt16LE(56, 54); // e_phentsize
  buf.writeUInt16LE(1, 56); // e_phnum = 1
  // Program Header #0: PT_LOAD (p_type = 1)
  buf.writeUInt32LE(1, 64);
  buf.writeUInt32LE(5, 68); // PF_R | PF_X
  buf.writeBigUInt64LE(0n, 72);
  buf.writeBigUInt64LE(0n, 80);
  buf.writeBigUInt64LE(0n, 88);
  buf.writeBigUInt64LE(256n, 96);
  buf.writeBigUInt64LE(256n, 104);
  buf.writeBigUInt64LE(BigInt(pageAlign), 112); // p_align
  return buf;
}

try {
  // ==========================================================================
  // 1. 默认应用 100% 摇树剥离移动端 share / useAppLifecycle 代码（+0 B）
  // ==========================================================================
  {
    const inspOut = join(W, 'inspector-default.mjs');
    await bundleApp({ dir: APP, name: 'inspector', entry: join(APP, 'src/main.ts') }, inspOut);
    const code = readFileSync(inspOut, 'utf8');
    const shaken = !code.includes('ensureLifecycleBound') && !code.includes('memoryWarnings') && !code.includes('isMemoryWarning');
    check('未引用 share / useAppLifecycle 的默认桌面应用（examples/inspector）100% 摇树剥离移动端模块（+0 B）', shaken);
  }

  // ==========================================================================
  // 2. 无头 QuickJS + ASan+UBSan + --child node 全链路验收（软键盘避让 / 前后台生命周期 / 系统分享）
  // ==========================================================================
  const appEntry = join(W, 'm17-entry.ts');
  const appNodeEntry = join(W, 'm17-node-entry.ts');
  const appBundle = join(W, 'm17-bundle.mjs');
  const appNodeBundle = join(W, 'm17-node-bundle.mjs');
  const mobileShellPath = join(ROOT, 'tests/fixtures/m17/MobileShell.vue').replaceAll('\\', '/');
  writeFileSync(
    appEntry,
    `import { createApp } from '@kuaw/vue';\nimport MobileShell from '${mobileShellPath}';\ncreateApp(MobileShell).mount();\n`,
  );
  writeFileSync(
    appNodeEntry,
    `import '@kuaw/runtime/node-host';\nimport { createApp } from '@kuaw/vue';\nimport MobileShell from '${mobileShellPath}';\ncreateApp(MobileShell).mount();\n`,
  );
  const es = await esbuild();
  await Promise.all([
    bundleApp({ dir: ROOT, name: 'm17-qjs', entry: appEntry }, appBundle),
    es.build({
      ...baseOptions(false),
      platform: 'node',
      outfile: appNodeBundle,
      absWorkingDir: ROOT,
      entryPoints: [appNodeEntry],
      plugins: [aliasPlugin(), vuePlugin(false)],
    }),
  ]);

  const hlBin = join(W, 'hl-m17');
  const hlSanBin = join(W, 'hl-m17-asan');
  await Promise.all([
    buildNative({ target: 'macos', kind: 'headless', out: hlBin }),
    buildNative({ target: 'macos', kind: 'headless', sanitize: true, out: hlSanBin }),
  ]);

  async function runMobileFlow(label, bin, args) {
    const h = launch(bin, ['--size', '390x844', '--scale', '3', ...args]);
    const c = h.cmd;
    await c('start');
    await c('insets 59 0 34 0');
    await c('wait 40');

    // (a) 聚焦底部输入框并弹出 320 DIP 软键盘：验证短表单 ScrollView 自动上滚，使底部输入框处于 844 - 320 - 12 = 512 DIP 之上
    await c('click 聚焦底部');
    await c('wait 30');
    const preKb = await c('kindbox 3 1');
    await c('keyboard 320');
    await c('wait 40');
    const openKb = await c('kindbox 3 1');
    const scOpen = await c('kindbox 5 0');
    const txtOpen = (await h.text()).join(' | ');

    // (b) 软键盘保持展开态下切换焦点至顶部输入框，再切回底部输入框：双向即时滚入可见区
    await c('click 聚焦顶部');
    await c('wait 35');
    const scTop = await c('kindbox 5 0');
    await c('click 聚焦底部');
    await c('wait 35');
    const openKbAgain = await c('kindbox 3 1');

    // (c) 收起软键盘：短表单自动归位 scroll = 0，useViewport().keyboardOpen 恢复 false
    await c('keyboard 0');
    await c('wait 40');
    const scClosed = await c('kindbox 5 0');
    const txtClosed = (await h.text()).join(' | ');

    // (d) 触屏按下按钮未抬起时切入后台：自动取消未闭合触屏手势（不误触按钮点击）并触发 inactive -> background -> memory-warning -> active
    const testBtn = await c('node 长按测试按钮');
    const downRes = await c(`touchbegin ${Math.round(testBtn.bx + 16)} ${Math.round(testBtn.by + 10)}`);
    await c('lifecycle inactive');
    await c('lifecycle background');
    await c('lifecycle memory-warning');
    await c('lifecycle active');
    await c('wait 40');
    const txtAfterLife = (await h.text()).join(' | ');

    // (e) 系统原生分享面板：指定目标活动与取消分享两轮往返，完整保留多行 UTF-8 与多文件列表
    await c('mockshare com.apple.UIKit.activity.AirDrop');
    await c('click 系统分享');
    await c('wait 45');
    const lastShare = await c('lastshare');
    const txtAfterShare = (await h.text()).join(' | ');

    await c('mockshare cancel');
    await c('click 系统分享');
    await c('wait 45');
    const txtAfterCancel = (await h.text()).join(' | ');

    await h.quit();

    const kbOk =
      preKb.ok && openKb.ok && scOpen.ok &&
      preKb.y + preKb.h > 560 &&
      scOpen.scroll > 100 &&
      openKb.y + openKb.h <= 844 - 320 - 11.5 &&
      txtOpen.includes('KB_OPEN:true|KB_H:320') &&
      scTop.ok && scTop.scroll === 0 &&
      openKbAgain.ok && openKbAgain.y + openKbAgain.h <= 844 - 320 - 11.5 &&
      scClosed.ok && scClosed.scroll === 0 &&
      txtClosed.includes('KB_OPEN:false|KB_H:0|SC:0');

    const lifeOk =
      downRes.ok &&
      txtAfterLife.includes('PRESS:0') &&
      txtAfterLife.includes('LIFE:active|BG:1|MEM:1') &&
      txtAfterLife.includes('active->inactive,inactive->background,background->memory-warning,background->active');

    const shareOk =
      lastShare.ok &&
      lastShare.title === '移动端巡检摘要' &&
      lastShare.files === '/tmp/inspect-a.json\t/tmp/inspect-b.csv' &&
      lastShare.text.includes('第一行：状态=active\n第二行：备注=默认巡检备注') &&
      txtAfterShare.includes('SHARE:true:com.apple.UIKit.activity.AirDrop') &&
      txtAfterCancel.includes('SHARE:false:none');

    check(`${label}：软键盘高度同步、短表单 ScrollView 双向自动避让与收起归位全准确`, kbOk && !h.err, {
      preKb, openKb, scOpen, scTop, openKbAgain, scClosed, err: h.err,
    });
    check(`${label}：useAppLifecycle 前后台/低内存状态流与进后台自动取消未闭合触屏手势通过`, lifeOk && !h.err, {
      downRes, txtAfterLife, err: h.err,
    });
    check(`${label}：share() 多行 UTF-8 正文、多附件路径与系统分享目标/取消回传准确`, shareOk && !h.err, {
      lastShare, txtAfterShare, txtAfterCancel, err: h.err,
    });
  }

  await runMobileFlow('嵌入式 QuickJS-NG 无头宿主', hlBin, [appBundle]);
  await runMobileFlow('ASan + UBSan 内存消毒宿主', hlSanBin, [appBundle]);
  await runMobileFlow('kuaw dev 双管道 Node 子进程宿主（--child node）', hlBin, ['--child', process.execPath, appNodeBundle]);

  // ==========================================================================
  // 3. kuaw eject ios & android 商店合规性、防覆盖护栏与 --sync 增量同步验证
  // ==========================================================================
  check(
    'Android 包名规范化自动清洗连字符、数字开头段与 Kotlin/Java 保留字',
    androidPackageOf('com.2fa.in-app.when') === 'com.app_2fa.in_app.app_when',
    androidPackageOf('com.2fa.in-app.when'),
  );

  const ejApp = join(W, 'mobile-demo');
  const initRes = spawnSync(process.execPath, [cli, 'init', ejApp, '--title', '巡检助手 Pro'], {
    cwd: ROOT,
    encoding: 'utf8',
  });
  check('初始化用于 eject 验证的示例应用成功', initRes.status === 0, initRes.stderr);
  const demoPkgPath = join(ejApp, 'package.json');
  const demoPkg = JSON.parse(readFileSync(demoPkgPath, 'utf8'));
  demoPkg.version = '2.4.1';
  demoPkg.kuaw = { ...demoPkg.kuaw, appId: 'com.acme.field-ops', title: '巡检助手 Pro' };
  writeFileSync(demoPkgPath, JSON.stringify(demoPkg, null, 2) + '\n');

  // 准备模拟预编译静态库（!<arch>\n）与 4KB / 16KB arm64 ELF 动态库
  const mockIosLib = join(W, 'libkuaw-mock.a');
  writeFileSync(mockIosLib, Buffer.from('!<arch>\n'));
  const bad4kSo = join(W, 'libkuaw-4k.so');
  const good16kSo = join(W, 'libkuaw-16k.so');
  writeFileSync(bad4kSo, makeMockArm64ElfSo(4096));
  writeFileSync(good16kSo, makeMockArm64ElfSo(16384));

  // 4KB 页对齐 .so 必须被明确拦截
  let rejected4k = false;
  try {
    await eject({ dir: ejApp, target: 'android', out: join(W, 'bad-4k-out'), prebuiltAndroid: bad4kSo, quiet: true });
  } catch (e) {
    rejected4k = String(e.message ?? e).includes('16384');
  }
  check('kuaw eject android 严密拦截未满足 16KB 页对齐（p_align=4096）的预编译 libkuaw.so', rejected4k);

  // 执行 kuaw eject ios & android（含 --ext sqlite,webview）
  const ejOut = join(W, 'ejected');
  const ejRes = await eject({
    dir: ejApp,
    target: 'all',
    out: ejOut,
    exts: ['sqlite', 'webview'],
    prebuiltIos: mockIosLib,
    prebuiltAndroid: good16kSo,
    quiet: true,
  });

  const iosDir = join(ejOut, 'ios');
  const andDir = join(ejOut, 'android');
  const projName = ejRes.platforms.find(p => p.target === 'ios')?.projectName ?? '';
  const pbxPath = join(iosDir, `${projName}.xcodeproj/project.pbxproj`);
  const infoPlistPath = join(iosDir, 'App/Info.plist');
  const privacyPath = join(iosDir, 'App/PrivacyInfo.xcprivacy');
  const xcfPlistPath = join(iosDir, 'Frameworks/KuawCore.xcframework/Info.plist');
  const iconPath = join(iosDir, 'App/Assets.xcassets/AppIcon.appiconset/AppIcon-1024.png');

  if (process.platform === 'darwin') {
    const lintFiles = [pbxPath, infoPlistPath, privacyPath, xcfPlistPath];
    const lintOk = lintFiles.every(f => existsSync(f) && spawnSync('plutil', ['-lint', f], { encoding: 'utf8' }).status === 0);
    check('kuaw eject ios 生成的 project.pbxproj、Info.plist、PrivacyInfo.xcprivacy 与 XCFramework Info.plist 全部通过 Apple plutil -lint', lintOk);
  }

  const iconBuf = readFileSync(iconPath);
  const iconW = iconBuf.readUInt32BE(16);
  const iconH = iconBuf.readUInt32BE(20);
  const iconDepth = iconBuf[24];
  const iconColorType = iconBuf[25]; // 2 = 24-bit RGB（无 Alpha）
  const privacyTxt = readFileSync(privacyPath, 'utf8');
  const infoTxt = readFileSync(infoPlistPath, 'utf8');
  const pbxTxt = readFileSync(pbxPath, 'utf8');
  check(
    'kuaw eject ios 满足 App Store 审核规范：1024×1024 24 位不透明 RGB 图标（colorType=2）、PrivacyInfo（35F9.1/C617.1）、SceneDelegate 与 WebKit 链接',
    iconW === 1024 && iconH === 1024 && iconDepth === 8 && iconColorType === 2 &&
    privacyTxt.includes('35F9.1') && privacyTxt.includes('C617.1') &&
    infoTxt.includes('巡检助手 Pro') && infoTxt.includes('ITSAppUsesNonExemptEncryption') &&
    infoTxt.includes('UIApplicationSceneManifest') && pbxTxt.includes('WebKit.framework') &&
    existsSync(join(iosDir, 'Frameworks/KuawCore.xcframework/ios-arm64/libkuaw.a')),
    { iconW, iconH, iconDepth, iconColorType },
  );

  const gradleAppTxt = readFileSync(join(andDir, 'app/build.gradle.kts'), 'utf8');
  const manifestTxt = readFileSync(join(andDir, 'app/src/main/AndroidManifest.xml'), 'utf8');
  const cmakeEjected = readFileSync(join(andDir, 'app/src/main/cpp/CMakeLists.txt'), 'utf8');
  const origKt = readFileSync(join(ROOT, 'native/platform/android/KuawView.kt'), 'utf8');
  const ejectedKt = readFileSync(join(andDir, 'app/src/main/java/dev/kuaw/KuawView.kt'), 'utf8');
  const mainActPath = join(andDir, 'app/src/main/java/com/acme/field_ops/MainActivity.kt');
  const mainActTxt = existsSync(mainActPath) ? readFileSync(mainActPath, 'utf8') : '';
  check(
    'kuaw eject android 满足 Google Play 规范：SDK 35、16KB 页对齐（useLegacyPackaging=false + max-page-size=16384）、adjustResize、扩展源码舞台化与 KuawView.kt 零漂移',
    gradleAppTxt.includes('compileSdk = 35') &&
    gradleAppTxt.includes('targetSdk = 35') &&
    gradleAppTxt.includes('versionCode = 20401') &&
    gradleAppTxt.includes('useLegacyPackaging = false') &&
    manifestTxt.includes('android:extractNativeLibs="false"') &&
    manifestTxt.includes('android:windowSoftInputMode="adjustResize"') &&
    cmakeEjected.includes('max-page-size=16384') &&
    cmakeEjected.includes('ext_sqlite.c') &&
    cmakeEjected.includes('ext_webview.c') &&
    ejectedKt === origKt &&
    mainActTxt.includes('setDecorFitsSystemWindows(false)') &&
    mainActTxt.includes('KuawView.LIFE_BACKGROUND') &&
    existsSync(join(andDir, 'app/src/main/jniLibs/arm64-v8a/libkuaw.so')) &&
    existsSync(join(andDir, 'app/src/main/res/mipmap-anydpi-v26/ic_launcher.xml')),
  );

  // 防误覆盖护栏 + --sync 保留手改配置 + --force 重建
  const customMarker = '<!-- CUSTOM_USER_PERMISSION_KEEP_ME -->';
  writeFileSync(infoPlistPath, infoTxt + customMarker + '\n');
  const noForceRun = spawnSync(process.execPath, [cli, 'eject', 'ios', ejApp, '--out', ejOut, '--prebuilt-ios', mockIosLib], {
    cwd: ROOT,
    encoding: 'utf8',
  });
  const syncRun = spawnSync(process.execPath, [cli, 'eject', 'ios', ejApp, '--out', ejOut, '--prebuilt-ios', mockIosLib, '--sync'], {
    cwd: ROOT,
    encoding: 'utf8',
  });
  const keptAfterSync = readFileSync(infoPlistPath, 'utf8').includes(customMarker);
  const forceRun = spawnSync(process.execPath, [cli, 'eject', 'ios', ejApp, '--out', ejOut, '--prebuilt-ios', mockIosLib, '--force'], {
    cwd: ROOT,
    encoding: 'utf8',
  });
  const resetAfterForce = !readFileSync(infoPlistPath, 'utf8').includes(customMarker);
  check(
    'kuaw eject 防误覆盖机制：默认拒绝覆盖已有壳工程，--sync 仅刷新内核并完整保留用户手改 Info.plist，--force 干净重建',
    noForceRun.status !== 0 &&
    `${noForceRun.stdout}${noForceRun.stderr}`.includes('--sync') &&
    syncRun.status === 0 && keptAfterSync &&
    forceRun.status === 0 && resetAfterForce,
    { noForceStatus: noForceRun.status, syncErr: syncRun.stderr, forceErr: forceRun.stderr },
  );

  // ==========================================================================
  // 4. 独立发布态 npm 包（kuaw npm-pack）外部沙箱执行 kuaw eject（无工具链回退路径）
  // ==========================================================================
  const packOut = join(W, 'npm-packs');
  const packs = await npmPack(packOut);
  const standHost = join(W, 'standalone-host');
  const standNm = join(standHost, 'node_modules');
  mkdirSync(join(standNm, '@kuaw'), { recursive: true });
  for (const pkgName of ['runtime', 'vue', 'charts', 'updater', 'cli']) {
    cpSync(join(BUILD_DIR, 'npm', pkgName), join(standNm, '@kuaw', pkgName), { recursive: true });
  }
  const extModules = modulesDir();
  for (const dep of ['esbuild', '@vue', 'vue', 'typescript']) {
    if (existsSync(join(extModules, dep))) {
      symlinkSync(join(extModules, dep), join(standNm, dep));
    }
  }
  const stagedCliBin = join(standNm, '@kuaw/cli/bin/kuaw.mjs');
  const extOut = join(W, 'standalone-eject');
  const standRun = spawnSync(process.execPath, [stagedCliBin, 'eject', 'android', ejApp, '--out', extOut], {
    cwd: standHost,
    env: { ...process.env, ANDROID_NDK_HOME: '', ANDROID_NDK_ROOT: '' },
    encoding: 'utf8',
  });
  note(`独立 @kuaw/cli npm 包（${packs.length} 个包已生成并产出 .d.ts）执行无 NDK 回退 eject：状态码=${standRun.status}`);
  check(
    'kuaw npm-pack 类型声明编译 0 错误，且打包后的独立 @kuaw/cli 在无 NDK 环境下平稳导出含 CMakeLists.txt 的 Android 工程',
    packs.length === 6 &&
    standRun.status === 0 &&
    existsSync(join(extOut, 'android/app/src/main/cpp/CMakeLists.txt')) &&
    existsSync(join(extOut, 'android/app/src/main/cpp/kuaw_bundle.h')),
    { status: standRun.status, out: `${standRun.stdout}${standRun.stderr}`.trim() },
  );
} finally {
  rmSync(W, { recursive: true, force: true });
}

finish();
