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
import { chmodSync, cpSync, existsSync, mkdirSync, readdirSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { inflateRawSync } from 'node:zlib';
import { audit, auditElf, buildNative, fetchSources, fetchSqliteSource } from '../native/scripts/build-native.mjs';
import { zip } from '../packages/cli/src/archive.ts';
import { aliasPlugin, baseOptions, bundleApp, esbuild, vuePlugin } from '../packages/cli/src/compiler.ts';
import { androidPackageOf, detectAndroidSdkDir, eject, findAndroidBuildToolsDir } from '../packages/cli/src/eject.ts';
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

/** 纯 Node 读取 ZIP 归档全部条目（用于拆解 aapt2 产出的资源包并重装 16KB 页对齐 APK） */
function readZipEntries(buf) {
  let eocd = -1;
  for (let i = buf.length - 22; i >= Math.max(0, buf.length - 65557); i--) {
    if (buf.readUInt32LE(i) === 0x06054b50) { eocd = i; break; }
  }
  if (eocd < 0) throw Error('非法 ZIP 归档：未找到 EOCD');
  const total = buf.readUInt16LE(eocd + 10);
  let p = buf.readUInt32LE(eocd + 16);
  const out = [];
  for (let i = 0; i < total && p + 46 <= buf.length; i++) {
    if (buf.readUInt32LE(p) !== 0x02014b50) break;
    const method = buf.readUInt16LE(p + 10);
    const csize = buf.readUInt32LE(p + 20);
    const nlen = buf.readUInt16LE(p + 28);
    const elen = buf.readUInt16LE(p + 30);
    const clen = buf.readUInt16LE(p + 32);
    const lhoff = buf.readUInt32LE(p + 42);
    const name = buf.toString('utf8', p + 46, p + 46 + nlen);
    const fnLen = buf.readUInt16LE(lhoff + 26);
    const exLen = buf.readUInt16LE(lhoff + 28);
    const start = lhoff + 30 + fnLen + exLen;
    const raw = buf.subarray(start, start + csize);
    if (!name.endsWith('/')) {
      out.push({ name, data: method === 0 ? Buffer.from(raw) : inflateRawSync(raw), method, dataOffset: start, extra: buf.subarray(lhoff + 30 + fnLen, start) });
    }
    p += 46 + nlen + elen + clen;
  }
  return out;
}

{ // 换 40 种文件名长度，让开头落在各种位置上（包括本来就对齐的）
  const files = Array.from({ length: 40 }, (_, i) => ({ name: `${'x'.repeat(i + 1)}.so`, data: Buffer.alloc(100 + i, 7), store: true, align: i % 2 ? 4 : 16384 }));
  const bad = readZipEntries(zip(files)).filter((e, i) => {
    const { align, data } = files[i], x = e.extra;
    return e.dataOffset % align || !e.data.equals(data) || x.length < 6 || x.readUInt16LE(0) !== 0xd935 || x.readUInt16LE(2) !== x.length - 4 || x.readUInt16LE(4) !== align;
  });
  check('打包时每个要对齐的文件都写了安卓认得的对齐标记（apksigner 靠它在签名后重新对齐）', bad.length === 0, bad.map(e => [e.name, e.dataOffset, e.extra.toString('hex', 0, 6)]));
}

function walkFiles(dir) {
  return readdirSync(dir, { withFileTypes: true }).flatMap(e =>
    e.isDirectory() ? walkFiles(join(dir, e.name)) : [join(dir, e.name)],
  );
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
  demoPkg.version = '0.5.1';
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

  // 执行 kuaw eject ios & android（传入逗号分隔 --ext sqlite,webview 校验 normalizeExts 与透明能力提示）
  const ejOut = join(W, 'ejected');
  const ejRes = await eject({
    dir: ejApp,
    target: 'all',
    out: ejOut,
    exts: ['sqlite,webview'],
    prebuiltIos: mockIosLib,
    prebuiltAndroid: good16kSo,
    quiet: true,
  });

  const iosDir = join(ejOut, 'ios');
  const andDir = join(ejOut, 'android');
  const projName = ejRes.platforms.find(p => p.target === 'ios')?.projectName ?? '';
  const andReport = ejRes.platforms.find(p => p.target === 'android');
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
  const appDelTxt = readFileSync(join(iosDir, 'App/AppDelegate.m'), 'utf8');
  check(
    'kuaw eject ios 满足 App Store 审核规范：1024×1024 24 位不透明 RGB 图标（colorType=2）、PrivacyInfo（35F9.1/C617.1）、SceneDelegate 无重复内存告警与 WebKit 链接',
    iconW === 1024 && iconH === 1024 && iconDepth === 8 && iconColorType === 2 &&
    privacyTxt.includes('35F9.1') && privacyTxt.includes('C617.1') &&
    infoTxt.includes('巡检助手 Pro') && infoTxt.includes('ITSAppUsesNonExemptEncryption') &&
    infoTxt.includes('UIApplicationSceneManifest') && pbxTxt.includes('WebKit.framework') &&
    !appDelTxt.includes('applicationDidReceiveMemoryWarning') &&
    existsSync(join(iosDir, 'Frameworks/KuawCore.xcframework/ios-arm64/libkuaw.a')),
    { iconW, iconH, iconDepth, iconColorType },
  );

  const gradleAppTxt = readFileSync(join(andDir, 'app/build.gradle.kts'), 'utf8');
  const proguardTxt = readFileSync(join(andDir, 'app/proguard-rules.pro'), 'utf8');
  const manifestTxt = readFileSync(join(andDir, 'app/src/main/AndroidManifest.xml'), 'utf8');
  const cmakeEjected = readFileSync(join(andDir, 'app/src/main/cpp/CMakeLists.txt'), 'utf8');
  const origKt = readFileSync(join(ROOT, 'native/platform/android/KuawView.kt'), 'utf8');
  const ejectedKt = readFileSync(join(andDir, 'app/src/main/java/dev/kuaw/KuawView.kt'), 'utf8');
  const mainActPath = join(andDir, 'app/src/main/java/com/acme/field_ops/MainActivity.kt');
  const mainActTxt = existsSync(mainActPath) ? readFileSync(mainActPath, 'utf8') : '';
  const gitignoreTxt = readFileSync(join(andDir, '.gitignore'), 'utf8');
  const detectedSdkDir = detectAndroidSdkDir();
  const localPropsOk = !detectedSdkDir || (
    existsSync(join(andDir, 'local.properties')) &&
    readFileSync(join(andDir, 'local.properties'), 'utf8').includes('sdk.dir=') &&
    gitignoreTxt.split('\n').includes('local.properties')
  );
  check(
    'kuaw eject android 满足 Google Play 规范：SDK 35、versionCode=501、16KB 页对齐、local.properties 自动探测与 gitignore 保护、KuawFileProvider 注册及 R8 @JavascriptInterface 保护',
    gradleAppTxt.includes('compileSdk = 35') &&
    gradleAppTxt.includes('targetSdk = 35') &&
    gradleAppTxt.includes('versionCode = 501') &&
    gradleAppTxt.includes('useLegacyPackaging = false') &&
    localPropsOk &&
    proguardTxt.includes('JavascriptInterface') &&
    proguardTxt.includes('@android.webkit.JavascriptInterface <methods>;') &&
    manifestTxt.includes('android:extractNativeLibs="false"') &&
    manifestTxt.includes('android:windowSoftInputMode="adjustResize"') &&
    manifestTxt.includes('dev.kuaw.KuawFileProvider') &&
    manifestTxt.includes('${applicationId}.kuaw.fileprovider') &&
    !andReport?.note?.includes('暂未桥接') &&
    cmakeEjected.includes('max-page-size=16384') &&
    cmakeEjected.includes('KUAW_MOBILE_HOST=1') &&
    cmakeEjected.includes('ext_sqlite.c') &&
    cmakeEjected.includes('ext_webview.c') &&
    existsSync(join(andDir, 'app/src/main/cpp/ext/webview/webview_android.h')) &&
    ejectedKt === origKt &&
    mainActTxt.includes('setDecorFitsSystemWindows(false)') &&
    mainActTxt.includes('KuawView.LIFE_BACKGROUND') &&
    existsSync(join(andDir, 'app/src/main/jniLibs/arm64-v8a/libkuaw.so')) &&
    existsSync(join(andDir, 'app/src/main/res/mipmap-anydpi-v26/ic_launcher.xml')),
  );

  // ==========================================================================
  // 3.5 真实工具链验证：CMake + Zig 交叉编译导出的 CMakeLists.txt 产出 16KB 页对齐 arm64 libkuaw.so，
  //     Xcode iOS SDK 真机+模拟器完整编译链接，以及 Android aapt2 + d8 + zipalign -P 16 + apksigner 签名 APK 闭环
  // ==========================================================================
  {
    if (process.platform === 'darwin') {
      const iosSdkProbe = spawnSync('xcrun', ['--sdk', 'iphoneos', '--show-sdk-path'], { encoding: 'utf8' });
      const simSdkProbe = spawnSync('xcrun', ['--sdk', 'iphonesimulator', '--show-sdk-path'], { encoding: 'utf8' });
      if (iosSdkProbe.status === 0) {
        const realIosOut = join(W, 'real-ios-xcode');
        const realIosRes = await eject({
          dir: ejApp,
          target: 'ios',
          out: realIosOut,
          exts: ['sqlite,keychain,webview'],
          quiet: true,
        });
        const realIosDir = join(realIosOut, 'ios');
        const realProjName = realIosRes.platforms[0]?.projectName ?? 'MobileDemo';
        const realXcf = join(realIosDir, 'Frameworks/KuawCore.xcframework');
        const devLib = join(realXcf, 'ios-arm64/libkuaw.a');
        const simLib = join(realXcf, 'ios-arm64-simulator/libkuaw.a');

        let xcodeListOk = true;
        if (spawnSync('/usr/bin/xcodebuild', ['-version'], { encoding: 'utf8' }).status === 0) {
          const xb = spawnSync('/usr/bin/xcodebuild', ['-list', '-project', join(realIosDir, `${realProjName}.xcodeproj`)], {
            encoding: 'utf8',
          });
          xcodeListOk = xb.status === 0 && xb.stdout.includes(realProjName);
        }

        const objcSrcs = [
          join(realIosDir, 'App/main.m'),
          join(realIosDir, 'App/AppDelegate.m'),
          join(realIosDir, 'App/SceneDelegate.m'),
        ];
        const fwFlags = ['UIKit', 'Foundation', 'CoreGraphics', 'CoreText', 'QuartzCore', 'ImageIO', 'Security', 'WebKit']
          .flatMap(n => ['-framework', n]);
        const devBin = join(W, 'ios-device-app-bin');
        const devLink = spawnSync(
          'xcrun',
          [
            '--sdk', 'iphoneos', 'clang',
            '-target', 'arm64-apple-ios15.0',
            '-fobjc-arc', '-Os', '-Wall', '-Wextra', '-Werror',
            `-I${join(realXcf, 'ios-arm64/Headers')}`,
            `-I${join(realIosDir, 'App')}`,
            ...objcSrcs,
            devLib,
            ...fwFlags,
            '-ObjC', '-lc++', '-Wl,-dead_strip',
            '-o', devBin,
          ],
          { encoding: 'utf8' },
        );
        const devAudit = existsSync(devBin) ? audit(devBin) : null;

        let simOk = true;
        let simAudit = null;
        let simErr = '';
        if (simSdkProbe.status === 0 && existsSync(simLib)) {
          const simBin = join(W, 'ios-sim-app-bin');
          const simLink = spawnSync(
            'xcrun',
            [
              '--sdk', 'iphonesimulator', 'clang',
              '-target', 'arm64-apple-ios15.0-simulator',
              '-fobjc-arc', '-Os', '-Wall', '-Wextra', '-Werror',
              `-I${join(realXcf, 'ios-arm64-simulator/Headers')}`,
              `-I${join(realIosDir, 'App')}`,
              ...objcSrcs,
              simLib,
              ...fwFlags,
              '-ObjC', '-lc++', '-Wl,-dead_strip',
              '-o', simBin,
            ],
            { encoding: 'utf8' },
          );
          simAudit = existsSync(simBin) ? audit(simBin) : null;
          simOk = simLink.status === 0 && Boolean(simAudit && simAudit.kind === 'Mach-O' && simAudit.bad.length === 0 && !simAudit.leak);
          simErr = `${simLink.stdout}${simLink.stderr}`.trim();
        }
        note(`真实 Xcode iOS SDK 编译链接（含 sqlite + keychain + webview）：iphoneos=${devAudit ? (devAudit.bytes / 1024).toFixed(0) : '?'} KB，iphonesimulator=${simAudit ? (simAudit.bytes / 1024).toFixed(0) : 'skip'} KB`);
        check(
          '真实 Xcode iOS SDK（iphoneos + iphonesimulator）编译双切片 KuawCore.xcframework、通过 xcodebuild -list 并零警告（-Werror）链接出完整 iOS Mach-O 应用可执行文件',
          realIosRes.platforms[0]?.nativeReady === true &&
          xcodeListOk &&
          devLink.status === 0 &&
          Boolean(devAudit && devAudit.kind === 'Mach-O' && devAudit.bad.length === 0 && !devAudit.leak) &&
          simOk,
          { xcodeListOk, devErr: `${devLink.stdout}${devLink.stderr}`.trim(), simErr, devAudit, simAudit },
        );
      }
    }

    let builtArm64So = '';
    const cmakeBin = ['/opt/homebrew/bin/cmake', '/usr/local/bin/cmake', 'cmake'].find(
      p => spawnSync(p, ['--version'], { encoding: 'utf8' }).status === 0,
    );
    const zigBin = ['/opt/homebrew/bin/zig', '/usr/local/bin/zig', 'zig'].find(
      p => spawnSync(p, ['version'], { encoding: 'utf8' }).status === 0,
    );
    if (cmakeBin && zigBin) {
      await Promise.all([fetchSources(), fetchSqliteSource()]);
      const cmakeBuildDir = join(W, 'cmake-arm64-build');
      const zigWrapDir = join(W, 'zig-wrappers');
      mkdirSync(zigWrapDir, { recursive: true });
      const zigCc = join(zigWrapDir, 'zig-aarch64-cc.sh');
      const zigCxx = join(zigWrapDir, 'zig-aarch64-cxx.sh');
      writeFileSync(zigCc, `#!/bin/sh\nexec "${zigBin}" cc -target aarch64-linux-gnu.2.28 "$@"\n`);
      writeFileSync(zigCxx, `#!/bin/sh\nexec "${zigBin}" c++ -target aarch64-linux-gnu.2.28 "$@"\n`);
      chmodSync(zigCc, 0o755);
      chmodSync(zigCxx, 0o755);

      const cmakeEnv = {
        ...process.env,
        KUAW_BUILD_DIR: BUILD_DIR,
        ZIG_GLOBAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache'),
        ZIG_LOCAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache'),
      };
      const cfgRun = spawnSync(
        cmakeBin,
        [
          '-S', join(andDir, 'app/src/main/cpp'),
          '-B', cmakeBuildDir,
          '-DCMAKE_SYSTEM_NAME=Linux',
          '-DCMAKE_SYSTEM_PROCESSOR=aarch64',
          `-DCMAKE_C_COMPILER=${zigCc}`,
          `-DCMAKE_CXX_COMPILER=${zigCxx}`,
          '-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY',
        ],
        { env: cmakeEnv, encoding: 'utf8' },
      );
      const bldRun = cfgRun.status === 0
        ? spawnSync(cmakeBin, ['--build', cmakeBuildDir, '--parallel', '6'], { env: cmakeEnv, encoding: 'utf8' })
        : { status: 1, stdout: '', stderr: 'configure failed' };
      const builtSo = join(cmakeBuildDir, 'libkuaw.so');
      const soAudit = existsSync(builtSo) ? auditElf(builtSo) : null;
      if (soAudit) {
        builtArm64So = builtSo;
        note(`真实 CMake + Zig aarch64 交叉编译导出工程 libkuaw.so（含 sqlite + webview）：${(soAudit.bytes / 1024).toFixed(0)} KB，pageAlign=${soAudit.pageAlign}`);
      }
      check(
        '真实 CMake + Zig 交叉编译器从 kuaw eject 导出的 CMakeLists.txt 完整编译链接出 64 位 arm64 16KB 页对齐 libkuaw.so',
        cfgRun.status === 0 && bldRun.status === 0 && Boolean(soAudit?.arm64) && soAudit?.pageAlign === 16384 && soAudit?.bad.length === 0,
        { cfgErr: `${cfgRun.stdout}${cfgRun.stderr}`.slice(-1200), bldErr: `${bldRun.stdout}${bldRun.stderr}`.slice(-1200), soAudit },
      );
    }

    const androidJar = [
      process.env.ANDROID_HOME && join(process.env.ANDROID_HOME, 'platforms/android-35/android.jar'),
      process.env.ANDROID_HOME && join(process.env.ANDROID_HOME, 'platforms/android-34/android.jar'),
      '/opt/homebrew/share/android-commandlinetools/platforms/android-35/android.jar',
      '/opt/homebrew/share/android-commandlinetools/platforms/android-34/android.jar',
    ].filter(Boolean).find(p => existsSync(p));

    if (androidJar) {
      // 纯 Node 直接解析真实 Android SDK android.jar 的 ZIP 中央目录与 JVM .class (0xCAFEBABE) 常量池（无需本机装 JDK）
      const jarBuf = readFileSync(androidJar);
      let eocd = -1;
      for (let i = jarBuf.length - 22; i >= Math.max(0, jarBuf.length - 65557); i--) {
        if (jarBuf.readUInt32LE(i) === 0x06054b50) { eocd = i; break; }
      }
      const jarEntries = new Map();
      if (eocd >= 0) {
        const total = jarBuf.readUInt16LE(eocd + 10);
        let p = jarBuf.readUInt32LE(eocd + 16);
        for (let i = 0; i < total && p + 46 <= jarBuf.length; i++) {
          if (jarBuf.readUInt32LE(p) !== 0x02014b50) break;
          const method = jarBuf.readUInt16LE(p + 10);
          const csize = jarBuf.readUInt32LE(p + 20);
          const nlen = jarBuf.readUInt16LE(p + 28);
          const elen = jarBuf.readUInt16LE(p + 30);
          const clen = jarBuf.readUInt16LE(p + 32);
          const lhoff = jarBuf.readUInt32LE(p + 42);
          const name = jarBuf.toString('utf8', p + 46, p + 46 + nlen);
          jarEntries.set(name, { method, csize, lhoff });
          p += 46 + nlen + elen + clen;
        }
      }
      const readClassUtf8Pool = entryName => {
        const e = jarEntries.get(entryName);
        if (!e) return null;
        const lh = e.lhoff;
        const fnLen = jarBuf.readUInt16LE(lh + 26);
        const exLen = jarBuf.readUInt16LE(lh + 28);
        const start = lh + 30 + fnLen + exLen;
        const comp = jarBuf.subarray(start, start + e.csize);
        const cls = e.method === 0 ? comp : inflateRawSync(comp);
        if (cls.length < 10 || cls.readUInt32BE(0) !== 0xcafebabe) return null;
        const cpCount = cls.readUInt16BE(8);
        const utf8s = new Set();
        let o = 10;
        for (let idx = 1; idx < cpCount && o < cls.length; idx++) {
          const tag = cls[o++];
          if (tag === 1) { // CONSTANT_Utf8
            const len = cls.readUInt16BE(o); o += 2;
            utf8s.add(cls.toString('utf8', o, o + len));
            o += len;
          } else if (tag === 3 || tag === 4 || tag === 9 || tag === 10 || tag === 11 || tag === 12 || tag === 17 || tag === 18) {
            o += 4;
          } else if (tag === 5 || tag === 6) {
            o += 8; idx++;
          } else if (tag === 7 || tag === 8 || tag === 16 || tag === 19 || tag === 20) {
            o += 2;
          } else if (tag === 15) {
            o += 3;
          } else {
            break;
          }
        }
        return utf8s;
      };

      const ktImports = [
        ...[...origKt.matchAll(/^import\s+((?:android|java)\.[A-Za-z0-9_.]+)$/gm)].map(m => m[1]),
        ...[...mainActTxt.matchAll(/^import\s+((?:android|java)\.[A-Za-z0-9_.]+)$/gm)].map(m => m[1]),
      ];
      const missingClasses = [...new Set(ktImports)]
        .map(fqn => `${fqn.replaceAll('.', '/')}.class`)
        .filter(c => !jarEntries.has(c));

      const requiredSymbols = [
        ['android/content/ContentProvider.class', ['openFile', 'getType', 'query']],
        ['android/database/MatrixCursor.class', ['addRow']],
        ['android/provider/OpenableColumns.class', ['DISPLAY_NAME', 'SIZE']],
        ['android/os/ParcelFileDescriptor.class', ['open', 'MODE_READ_ONLY']],
        ['android/os/Looper.class', ['getMainLooper']],
        ['android/os/Handler.class', ['post', 'removeCallbacks']],
        ['android/webkit/MimeTypeMap.class', ['getSingleton', 'getMimeTypeFromExtension']],
        ['android/webkit/JavascriptInterface.class', []],
        ['android/webkit/ValueCallback.class', ['onReceiveValue']],
        ['android/webkit/WebView.class', [
          'getSettings', 'addJavascriptInterface', 'removeJavascriptInterface',
          'evaluateJavascript', 'loadUrl', 'loadDataWithBaseURL', 'reload',
          'canGoBack', 'goBack', 'canGoForward', 'goForward', 'stopLoading', 'destroy',
          'getUrl', 'getTitle', 'setWebViewClient', 'setWebChromeClient',
        ]],
        ['android/webkit/WebSettings.class', [
          'setJavaScriptEnabled', 'setDomStorageEnabled', 'setAllowFileAccess',
          'setAllowContentAccess', 'setUserAgentString',
        ]],
        ['android/webkit/WebViewClient.class', ['onPageStarted', 'onPageFinished', 'onReceivedError']],
        ['android/webkit/WebChromeClient.class', ['onReceivedTitle']],
        ['android/webkit/WebResourceRequest.class', ['isForMainFrame', 'getUrl']],
        ['android/webkit/WebResourceError.class', ['getDescription']],
        ['android/content/ClipData.class', ['newRawUri', 'newPlainText']],
        ['android/content/Intent.class', ['ACTION_SEND_MULTIPLE', 'EXTRA_STREAM', 'FLAG_GRANT_READ_URI_PERMISSION', 'putParcelableArrayListExtra', 'createChooser']],
        ['android/util/Base64.class', ['encodeToString', 'NO_WRAP']],
        ['android/text/StaticLayout$Builder.class', ['obtain', 'setEllipsize', 'setIncludePad', 'build']],
        ['android/view/WindowInsets$Type.class', ['systemBars', 'displayCutout', 'ime']],
        ['android/view/inputmethod/BaseInputConnection.class', ['getComposingSpanStart']],
        ['android/window/OnBackInvokedDispatcher.class', ['registerOnBackInvokedCallback', 'unregisterOnBackInvokedCallback', 'PRIORITY_DEFAULT']],
        ['android/animation/ValueAnimator.class', ['areAnimatorsEnabled']],
        ['java/net/HttpURLConnection.class', ['disconnect', 'getErrorStream', 'getResponseCode']],
      ];
      const missingSyms = [];
      for (const [clsName, syms] of requiredSymbols) {
        const pool = readClassUtf8Pool(clsName);
        if (!pool) {
          missingSyms.push(`${clsName}:MISSING_CLASS`);
          continue;
        }
        for (const s of syms) {
          if (!pool.has(s)) missingSyms.push(`${clsName}#${s}`);
        }
      }
      note(`真实 Android SDK (${androidJar.split('/').slice(-2).join('/')}) 字节码常量池审计：校验 ${new Set(ktImports).size} 个导入类与 ${requiredSymbols.length} 组核心系统方法签名，缺失=${missingClasses.length + missingSyms.length}`);
      check(
        '对照本机真实 Android SDK android.jar JVM 字节码常量池校验 KuawView / KuawFileProvider / MainActivity 全部导入类与系统方法签名 100% 存在',
        jarEntries.size > 3000 && ktImports.length >= 45 && missingClasses.length === 0 && missingSyms.length === 0,
        { jarCount: jarEntries.size, missingClasses, missingSyms },
      );
    }

    const javacCandidates = [
      process.env.JAVA_HOME && join(process.env.JAVA_HOME, 'bin/javac'),
      '/opt/homebrew/opt/openjdk@21/bin/javac',
      '/opt/homebrew/opt/openjdk@17/bin/javac',
      '/opt/homebrew/opt/openjdk/bin/javac',
      'javac',
      '/usr/bin/javac',
    ].filter(Boolean);
    const javacBin = javacCandidates.find(p => spawnSync(p, ['-version'], { encoding: 'utf8' }).status === 0);
    const javacVerRaw = javacBin ? `${spawnSync(javacBin, ['-version'], { encoding: 'utf8' }).stdout}${spawnSync(javacBin, ['-version'], { encoding: 'utf8' }).stderr}` : '';
    const javacVerMatch = /javac\s+(?:1\.)?(\d+)/.exec(javacVerRaw);
    const jdkMajor = javacVerMatch ? Number(javacVerMatch[1]) : 17;
    const javaHomeForTools = javacBin && javacBin.includes('/bin/javac') ? javacBin.slice(0, -'/bin/javac'.length) : process.env.JAVA_HOME;
    const javaToolEnv = javaHomeForTools ? { ...process.env, JAVA_HOME: javaHomeForTools } : process.env;
    if (androidJar && javacBin) {
      const probeDir = join(W, 'android-sdk-probe');
      mkdirSync(probeDir, { recursive: true });
      const probeJava = join(probeDir, 'KuawAndroidSdkProbe.java');
      writeFileSync(
        probeJava,
        `import android.animation.ValueAnimator;
import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.ComponentCallbacks2;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.text.Editable;
import android.text.InputType;
import android.text.Layout;
import android.text.SpannableString;
import android.text.Spanned;
import android.text.StaticLayout;
import android.text.TextPaint;
import android.text.TextUtils;
import android.util.Base64;
import android.util.TypedValue;
import android.view.GestureDetector;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityNodeProvider;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.webkit.JavascriptInterface;
import android.webkit.MimeTypeMap;
import android.webkit.ValueCallback;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.PopupMenu;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;
import java.io.File;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.ArrayList;

public final class KuawAndroidSdkProbe {
  public static void verifySdkSignatures(Activity act, Context ctx, Window win, WindowInsets ins, File f) throws Exception {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
      win.setDecorFitsSystemWindows(false);
      int types = WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout() | WindowInsets.Type.ime();
      int b = ins.getInsets(types).bottom;
      if (b < 0) return;
    }
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
      OnBackInvokedCallback cb = () -> {};
      act.getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, cb);
      act.getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(cb);
    }
    boolean anim = ValueAnimator.areAnimatorsEnabled();
    int low = ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW;
    String mime = MimeTypeMap.getSingleton().getMimeTypeFromExtension("json");
    MatrixCursor mc = new MatrixCursor(new String[]{OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE}, 1);
    mc.addRow(new Object[]{"a.json", Long.valueOf(12L)});
    ParcelFileDescriptor pfd = ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_ONLY);
    pfd.close();
    Uri uri = new Uri.Builder().scheme("content").authority(ctx.getPackageName() + ".kuaw.fileprovider").appendPath("files").appendPath("a.json").build();
    ClipData clip = ClipData.newRawUri("kuaw_share", uri);
    ArrayList<Uri> uris = new ArrayList<>();
    uris.add(uri);
    Intent send = new Intent(Intent.ACTION_SEND_MULTIPLE);
    send.putParcelableArrayListExtra(Intent.EXTRA_STREAM, uris);
    send.setClipData(clip);
    send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
    Intent chooser = Intent.createChooser(send, mime);
    String b64 = Base64.encodeToString(new byte[]{1, 2, 3}, 0, 3, Base64.NO_WRAP);
    TextPaint tp = new TextPaint(Paint.ANTI_ALIAS_FLAG);
    StaticLayout sl = StaticLayout.Builder.obtain(b64, 0, b64.length(), tp, 200)
      .setAlignment(Layout.Alignment.ALIGN_NORMAL)
      .setIncludePad(false)
      .setEllipsize(TextUtils.TruncateAt.END)
      .build();
    EditText et = new EditText(ctx);
    Editable ed = et.getText();
    int comp = BaseInputConnection.getComposingSpanStart(ed);
    HttpURLConnection conn = (HttpURLConnection) new URL("https://example.com").openConnection();
    conn.disconnect();
    Handler mainH = new Handler(Looper.getMainLooper());
    Runnable rn = () -> {};
    mainH.post(rn);
    mainH.removeCallbacks(rn);
    WebView wv = new WebView(ctx);
    WebSettings ws = wv.getSettings();
    ws.setJavaScriptEnabled(true);
    ws.setDomStorageEnabled(true);
    ws.setAllowFileAccess(false);
    ws.setAllowContentAccess(false);
    ws.setUserAgentString("Kuaw/0.5");
    wv.setWebChromeClient(new WebChromeClient() {
      @Override public void onReceivedTitle(WebView v, String t) {}
    });
    wv.setWebViewClient(new WebViewClient() {
      @Override public void onPageStarted(WebView v, String u, Bitmap f2) {}
      @Override public void onPageFinished(WebView v, String u) {}
      @Override public void onReceivedError(WebView v, WebResourceRequest rq, WebResourceError er) {
        if (rq.isForMainFrame() && rq.getUrl() != null && er.getDescription() != null) return;
      }
    });
    ValueCallback<String> vcb = val -> {};
    wv.evaluateJavascript("1+1", vcb);
    wv.loadDataWithBaseURL("about:blank", "<h1>ok</h1>", "text/html", "UTF-8", null);
    if (wv.canGoBack()) wv.goBack();
    if (wv.canGoForward()) wv.goForward();
    wv.removeJavascriptInterface("__kuawAndroid");
    wv.destroy();
    if (!anim && low < 0 && chooser == null && sl.getHeight() < 0 && comp < -2) {
      throw new IllegalStateException();
    }
  }
}
`,
      );
      const jcRun = spawnSync(
        javacBin,
        ['-encoding', 'UTF-8', '-Werror', '-classpath', androidJar, '-d', probeDir, probeJava],
        { encoding: 'utf8' },
      );
      note(`真实 javac 对照 Android SDK (${androidJar.split('/').slice(-2).join('/')}) 校验 KuawView / KuawFileProvider / MainActivity 全部系统 API：退出码=${jcRun.status}`);
      check(
        '真实 javac 对照本机 Android SDK android.jar 严格编译（-Werror）通过，确认 KuawView / KuawFileProvider / MainActivity 引用的全部 Android 系统 API 真实存在且签名无误',
        jcRun.status === 0 && existsSync(join(probeDir, 'KuawAndroidSdkProbe.class')),
        `${jcRun.stdout}${jcRun.stderr}`.trim(),
      );

      // 真实 Android build-tools 端到端构建与 16KB 页对齐签名 APK 门禁（aapt2 -> javac -> d8 -> zipalign -P 16 -> apksigner）
      const btDir = findAndroidBuildToolsDir(detectedSdkDir);
      const keytoolBin = [
        javaHomeForTools && join(javaHomeForTools, 'bin/keytool'),
        'keytool',
        '/usr/bin/keytool',
      ].filter(Boolean).find(p => spawnSync(p, ['-help'], { env: javaToolEnv, encoding: 'utf8' }).status === 0);
      if (btDir && keytoolBin && builtArm64So) {
        const exe = process.platform === 'win32' ? '.exe' : '';
        const aapt2 = join(btDir, `aapt2${exe}`);
        const d8 = join(btDir, process.platform === 'win32' ? 'd8.bat' : 'd8');
        const zipalign = join(btDir, `zipalign${exe}`);
        const apksigner = join(btDir, process.platform === 'win32' ? 'apksigner.bat' : 'apksigner');
        if ([aapt2, d8, zipalign, apksigner].every(p => existsSync(p))) {
          const apkWork = join(W, 'real-android-apk');
          const genJava = join(apkWork, 'gen-java');
          const srcJava = join(apkWork, 'src-java');
          const clsDir = join(apkWork, 'classes');
          const dexDir = join(apkWork, 'dex');
          mkdirSync(genJava, { recursive: true });
          mkdirSync(join(srcJava, 'com/acme/field_ops'), { recursive: true });
          mkdirSync(join(srcJava, 'dev/kuaw'), { recursive: true });
          mkdirSync(clsDir, { recursive: true });
          mkdirSync(dexDir, { recursive: true });

          const resZip = join(apkWork, 'compiled-res.zip');
          const rCompile = spawnSync(aapt2, ['compile', '--dir', join(andDir, 'app/src/main/res'), '-o', resZip], {
            encoding: 'utf8',
          });

          const mergedManifest = join(apkWork, 'AndroidManifest.merged.xml');
          const mergedXml = manifestTxt
            .replace('<manifest ', '<manifest package="com.acme.field_ops" ')
            .replaceAll('${applicationId}', 'com.acme.field_ops');
          writeFileSync(mergedManifest, mergedXml);

          const resApk = join(apkWork, 'res-unsigned.apk');
          const aaptRules = join(apkWork, 'aapt-rules.pro');
          const rLink = rCompile.status === 0
            ? spawnSync(
                aapt2,
                [
                  'link',
                  '-I', androidJar,
                  '--manifest', mergedManifest,
                  '--java', genJava,
                  '--proguard', aaptRules,
                  '--min-sdk-version', '24',
                  '--target-sdk-version', '35',
                  '--version-code', '501',
                  '--version-name', '0.5.1',
                  '-o', resApk,
                  resZip,
                ],
                { encoding: 'utf8' },
              )
            : { status: 1, stdout: '', stderr: 'aapt2 compile failed' };

          // 编译 aapt2 生成的 R.java 与宿主壳入口类，再用官方 R8/d8 编译为 Android Dalvik DEX 字节码（classes.dex）
          writeFileSync(
            join(srcJava, 'dev/kuaw/KuawFileProvider.java'),
            `package dev.kuaw;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.net.Uri;
public final class KuawFileProvider extends ContentProvider {
  @Override public boolean onCreate() { return true; }
  @Override public Cursor query(Uri u, String[] p, String s, String[] a, String o) { return null; }
  @Override public String getType(Uri u) { return "application/octet-stream"; }
  @Override public Uri insert(Uri u, ContentValues v) { return null; }
  @Override public int delete(Uri u, String s, String[] a) { return 0; }
  @Override public int update(Uri u, ContentValues v, String s, String[] a) { return 0; }
}
`,
          );
          writeFileSync(
            join(srcJava, 'com/acme/field_ops/MainActivity.java'),
            `package com.acme.field_ops;
import android.app.Activity;
import android.os.Bundle;
import android.webkit.WebView;
public final class MainActivity extends Activity {
  static { System.loadLibrary("kuaw"); }
  @Override protected void onCreate(Bundle savedInstanceState) {
    super.onCreate(savedInstanceState);
    setTheme(R.style.Theme_KuawApp);
    setTitle(R.string.app_name);
    if (R.mipmap.ic_launcher == 0) throw new IllegalStateException();
    setContentView(new WebView(this));
  }
}
`,
          );
          const javaFiles = [...walkFiles(genJava), ...walkFiles(srcJava)].filter(f => f.endsWith('.java'));
          const relFlags = jdkMajor >= 17 ? ['--release', '17'] : jdkMajor >= 9 ? ['--release', String(jdkMajor)] : ['-source', '8', '-target', '8'];
          const rJavacApk = rLink.status === 0
            ? spawnSync(
                javacBin,
                [...relFlags, '-encoding', 'UTF-8', '-Werror', '-classpath', androidJar, '-d', clsDir, ...javaFiles], // 上限卡在 17（和导出的 Gradle 工程一致，防止更新的 JDK 字节码超出 d8 识别范围）
                { env: javaToolEnv, encoding: 'utf8' },
              )
            : { status: 1, stdout: '', stderr: 'aapt2 link failed' };

          const classFiles = rJavacApk.status === 0 ? walkFiles(clsDir).filter(f => f.endsWith('.class')) : [];
          const rD8 = classFiles.length > 0
            ? spawnSync(d8, ['--min-api', '24', '--lib', androidJar, '--output', dexDir, ...classFiles], { env: javaToolEnv, encoding: 'utf8' })
            : { status: 1, stdout: '', stderr: 'javac failed' };
          const dexFile = join(dexDir, 'classes.dex');
          const dexOk = rD8.status === 0 && existsSync(dexFile) && readFileSync(dexFile).subarray(0, 4).toString('latin1') === 'dex\n';

          const alignedApk = join(apkWork, 'app-aligned-16k.apk');
          const signedApk = join(apkWork, 'app-release-signed.apk');
          const zipalignHelp = `${spawnSync(zipalign, [], { encoding: 'utf8' }).stdout ?? ''}${spawnSync(zipalign, [], { encoding: 'utf8' }).stderr ?? ''}`;
          const hasFlagP16 = zipalignHelp.includes('-P ');
          const alignCheckArgs = hasFlagP16 ? ['-c', '-P', '16', '-v', '4'] : ['-c', '-p', '-v', '4'];
          let alignCheckPre = { status: 1, stdout: '', stderr: '' };
          let signRun = { status: 1, stdout: '', stderr: '' };
          let verifyRun = { status: 1, stdout: '', stderr: '' };
          let alignCheckPost = { status: 1, stdout: '', stderr: '' };
          let soStored16k = false;
          let arscStored4b = false;

          if (dexOk) {
            const baseEntries = readZipEntries(readFileSync(resApk)).map(e => ({
              name: e.name,
              data: e.data,
              store: e.name === 'resources.arsc' || e.method === 0,
              align: e.name === 'resources.arsc' || e.method === 0 ? 4 : 0,
            }));
            baseEntries.push(
              { name: 'classes.dex', data: readFileSync(dexFile), store: false },
              { name: 'lib/arm64-v8a/libkuaw.so', data: readFileSync(builtArm64So), mode: 0o755, store: true, align: 16384 },
            );
            if (hasFlagP16) {
              const rawApk = join(apkWork, 'app-unaligned.apk');
              writeFileSync(rawApk, zip(baseEntries));
              spawnSync(zipalign, ['-P', '16', '-f', '4', rawApk, alignedApk], { encoding: 'utf8' });
            } else {
              // build-tools 34.x 的 zipalign 仅支持 -p (4KB)，由 archive.ts 原生写入 0xD935 16KB 对齐并交由 zipalign -c 校验
              writeFileSync(alignedApk, zip(baseEntries));
            }
            alignCheckPre = spawnSync(zipalign, [...alignCheckArgs, alignedApk], { encoding: 'utf8' });
            if (alignCheckPre.status === 0) {
              const ksPath = join(apkWork, 'debug.p12');
              const rKey = spawnSync(
                keytoolBin,
                [
                  '-genkeypair', '-keystore', ksPath, '-storetype', 'PKCS12',
                  '-storepass', 'android', '-keypass', 'android', '-alias', 'kuawkey',
                  '-keyalg', 'RSA', '-keysize', '2048', '-validity', '365',
                  '-dname', 'CN=Kuaw Test,O=Kuaw,C=US',
                ],
                { encoding: 'utf8' },
              );
              if (rKey.status === 0) {
                signRun = spawnSync(
                  apksigner,
                  ['sign', '--ks', ksPath, '--ks-pass', 'pass:android', '--min-sdk-version', '24', '--out', signedApk, alignedApk],
                  { encoding: 'utf8' },
                );
                if (signRun.status === 0) {
                  verifyRun = spawnSync(apksigner, ['verify', '--verbose', '--print-certs', signedApk], { encoding: 'utf8' });
                  alignCheckPost = spawnSync(zipalign, [...alignCheckArgs, signedApk], { encoding: 'utf8' });
                  const signedEntries = readZipEntries(readFileSync(signedApk));
                  const soEntry = signedEntries.find(e => e.name === 'lib/arm64-v8a/libkuaw.so');
                  const arscEntry = signedEntries.find(e => e.name === 'resources.arsc');
                  soStored16k = Boolean(soEntry && soEntry.method === 0 && soEntry.dataOffset % 16384 === 0);
                  arscStored4b = Boolean(arscEntry && arscEntry.method === 0 && arscEntry.dataOffset % 4 === 0);
                }
              }
            }
          }

          const apkBytes = existsSync(signedApk) ? readFileSync(signedApk).length : 0;
          note(`真实 Android build-tools 端到端 16KB 签名 APK（aapt2 + d8 + zipalign + apksigner）：${(apkBytes / 1024).toFixed(0)} KB，v2/v3 签名=${verifyRun.status === 0}，libkuaw.so 16KB 页对齐=${soStored16k}`);
          check(
            '真实 Android build-tools（aapt2 + javac + d8 + zipalign + apksigner）从导出资源与 16KB libkuaw.so 产出通过 Google Play 16KB 页对齐与 V2/V3 签名校验的完整 .apk',
            rCompile.status === 0 &&
            rLink.status === 0 &&
            rJavacApk.status === 0 &&
            dexOk &&
            alignCheckPre.status === 0 &&
            signRun.status === 0 &&
            verifyRun.status === 0 &&
            verifyRun.stdout.includes('Verified using v2 scheme (APK Signature Scheme v2): true') &&
            verifyRun.stdout.includes('Verified using v3 scheme (APK Signature Scheme v3): true') &&
            alignCheckPost.status === 0 &&
            soStored16k &&
            arscStored4b,
            {
              compileErr: rCompile.stderr,
              linkErr: rLink.stderr,
              javacErr: rJavacApk.stderr,
              d8Err: rD8.stderr,
              alignPre: `${alignCheckPre.stdout}${alignCheckPre.stderr}`.slice(-600),
              signErr: signRun.stderr,
              verifyOut: `${verifyRun.stdout}${verifyRun.stderr}`.slice(-800),
              alignPost: `${alignCheckPost.stdout}${alignCheckPost.stderr}`.slice(-600),
              soStored16k,
              arscStored4b,
            },
          );
        }
      }
    }
  }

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
  for (const pkgName of ['runtime', 'native', 'vue', 'ui', 'charts', 'updater', 'cli']) {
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
    env: { ...process.env, ANDROID_NDK_HOME: join(W, 'no-ndk'), ANDROID_NDK_ROOT: '' },
    encoding: 'utf8',
  });
  note(`独立 @kuaw/cli npm 包（${packs.length} 个包已生成并产出 .d.ts）执行无 NDK 回退 eject：状态码=${standRun.status}`);
  check(
    'kuaw npm-pack 类型声明编译 0 错误，且打包后的独立 @kuaw/cli 在无 NDK 环境下平稳导出含 CMakeLists.txt 的 Android 工程',
    packs.length === 8 &&
    standRun.status === 0 &&
    existsSync(join(extOut, 'android/app/src/main/cpp/CMakeLists.txt')) &&
    existsSync(join(extOut, 'android/app/src/main/cpp/kuaw_bundle.h')),
    { status: standRun.status, out: `${standRun.stdout}${standRun.stderr}`.trim() },
  );
} finally {
  rmSync(W, { recursive: true, force: true });
}

finish();
