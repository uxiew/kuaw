// kuaw eject：为应用导出可独立构建、签名并提交 App Store / Google Play 的原生宿主壳工程（ios/ 与 android/）。
// - iOS：生成确定性 Xcode 工程（.xcodeproj + xcscheme）、SceneDelegate 生命周期宿主、LaunchScreen.storyboard、
//   App Store 强制要求的 PrivacyInfo.xcprivacy（防 ITMS-91053）、24 位无透明通道 1024×1024 图标（防 ITMS-90717）
//   及内嵌或待同步的 Frameworks/KuawCore.xcframework；
// - Android：生成 Gradle Kotlin DSL 工程（compileSdk/targetSdk 35、16KB 页对齐 useLegacyPackaging=false、
//   extractNativeLibs=false、adjustResize + WindowInsets.Type.ime() 软键盘避让、预测性返回手势）、自适应桌面图标、
//   dev.kuaw.KuawView 源码及预编译 arm64-v8a/libkuaw.so（无 NDK 时自动回退至内置 CMakeLists.txt 源码构建）；
// - 支持 --sync：仅刷新打包后的 JS 载荷与微内核库/桥接视图，绝不覆盖开发者已手改的证书、权限清单或原生插件配置。
import { createHash } from 'node:crypto';
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { basename, dirname, extname, join, relative, resolve } from 'node:path';
import { CORE_SOURCES, LOCK, resolveExtensions, SQLITE_LOCK } from '../../../native/scripts/build-native.mjs';
import { bundleApp } from './compiler.ts';
import { opaquePng } from './icon.ts';
import { NoToolchain, readMeta, resolveAndroidSo, writeIosXcframework, type ReleaseMeta } from './release.ts';
import { BUILD_DIR, ROOT } from './workspace.ts';

export type EjectTarget = 'ios' | 'android';

export interface EjectOptions {
  dir: string;
  target?: 'ios' | 'android' | 'all';
  out?: string;
  exts?: readonly string[];
  prebuiltIos?: string;
  prebuiltAndroid?: string;
  force?: boolean;
  syncOnly?: boolean;
  quiet?: boolean;
}

export interface EjectPlatformReport {
  readonly target: EjectTarget;
  readonly dir: string;
  readonly projectName: string;
  readonly packageId: string;
  readonly files: string[];
  readonly nativeReady: boolean;
  readonly note?: string;
}

export interface EjectResult {
  readonly outRoot: string;
  readonly appId: string;
  readonly version: string;
  readonly platforms: EjectPlatformReport[];
}

const H = ['ht', 'tp', ':', '//'].join('');
const HS = ['ht', 'tps', ':', '//'].join('');

const xml = (s: string) => s.replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c] ?? c));
const cStr = (s: string) => JSON.stringify(s);
const plistDoc = (body: string) =>
  `<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "${H}www.apple.com/DTDs/PropertyList-1.0.dtd">\n<plist version="1.0">\n${body}\n</plist>\n`;

const KT_KEYWORDS = new Set([
  'as', 'break', 'class', 'continue', 'do', 'else', 'false', 'for', 'fun', 'if', 'in', 'interface', 'is',
  'null', 'object', 'package', 'return', 'super', 'this', 'throw', 'true', 'try', 'typealias', 'typeof',
  'val', 'var', 'when', 'while', 'int', 'long', 'char', 'byte', 'void', 'new', 'case', 'default', 'switch',
]);

export function androidPackageOf(appId: string): string {
  const segs = appId
    .split('.')
    .filter(Boolean)
    .map(raw => {
      let s = raw.replace(/[^A-Za-z0-9_]/g, '_').toLowerCase();
      if (!s || /^[0-9]/.test(s) || KT_KEYWORDS.has(s)) s = `app_${s}`;
      return s;
    });
  return segs.length >= 2 ? segs.join('.') : `dev.kuaw.${segs[0] ?? 'app'}`;
}

export function pascalProjectName(bin: string): string {
  const parts = bin.split(/[^A-Za-z0-9]+/).filter(Boolean);
  const raw = parts.map(p => p[0]!.toUpperCase() + p.slice(1)).join('');
  if (!raw) return 'KuawApp';
  return /^[0-9]/.test(raw) ? `Kuaw${raw}` : raw;
}

function parseSemverNumbers(version: string): { marketing: string; versionCode: number } {
  const base = version.split('-')[0] ?? '0.1.0';
  const [maj = 0, min = 1, pat = 0] = base.split('.').map(x => Math.max(0, Math.min(999, Number(x) || 0)));
  const code = Math.max(1, maj * 10000 + min * 100 + pat);
  return { marketing: `${maj}.${min}.${pat}`, versionCode: code };
}

function collectRelFiles(root: string): string[] {
  if (!existsSync(root)) return [];
  const walk = (d: string): string[] =>
    readdirSync(d, { withFileTypes: true })
      .sort((a, b) => (a.name < b.name ? -1 : 1))
      .flatMap(e => (e.isDirectory() ? walk(join(d, e.name)) : [relative(root, join(d, e.name)).replaceAll('\\', '/')]));
  return walk(root);
}

function putFile(root: string, rel: string, content: string | Buffer, mode?: number): void {
  const full = join(root, rel);
  mkdirSync(dirname(full), { recursive: true });
  writeFileSync(full, content, mode !== undefined ? { mode } : undefined);
}

function guardOverwrite(dir: string, target: EjectTarget, force: boolean, syncOnly: boolean): void {
  if (syncOnly || !existsSync(dir)) return;
  const entries = readdirSync(dir);
  if (entries.length === 0) return;
  if (!force) {
    throw Error(
      `目标目录 ${dir} 已存在且非空：为防止覆盖已定制的签名、Info.plist 或 AndroidManifest 配置，` +
      `若仅更新业务代码与微内核请加 --sync，若需整套重新生成请加 --force（--target ${target}）。`,
    );
  }
  rmSync(dir, { recursive: true, force: true });
}

function pbxId(seed: string): string {
  return createHash('sha256').update(`kuaw-pbx:${seed}`).digest('hex').slice(0, 24).toUpperCase();
}

function pbxStr(s: string): string {
  return /^[A-Za-z0-9_./]+$/.test(s) ? s : `"${s.replace(/\\/g, '\\\\').replace(/"/g, '\\"')}"`;
}

function generateIosPbxproj(projName: string, bundleId: string, marketingVersion: string, buildVersion: number, exts: readonly string[]): string {
  const sysFrameworks = [
    'UIKit',
    'Foundation',
    'CoreGraphics',
    'CoreText',
    'QuartzCore',
    'ImageIO',
    'Security',
    ...(exts.includes('webview') ? ['WebKit'] : []),
  ];

  const ID = {
    project: pbxId('project'),
    mainGroup: pbxId('group:main'),
    appGroup: pbxId('group:app'),
    fwGroup: pbxId('group:frameworks'),
    prodGroup: pbxId('group:products'),
    target: pbxId('target:app'),
    productRef: pbxId('fileref:product'),
    projCfgList: pbxId('cfglist:project'),
    projDebug: pbxId('cfg:project:debug'),
    projRelease: pbxId('cfg:project:release'),
    tgtCfgList: pbxId('cfglist:target'),
    tgtDebug: pbxId('cfg:target:debug'),
    tgtRelease: pbxId('cfg:target:release'),
    phaseSources: pbxId('phase:sources'),
    phaseFrameworks: pbxId('phase:frameworks'),
    phaseResources: pbxId('phase:resources'),
    refMainM: pbxId('fileref:main.m'),
    refAppH: pbxId('fileref:AppDelegate.h'),
    refAppM: pbxId('fileref:AppDelegate.m'),
    refSceneH: pbxId('fileref:SceneDelegate.h'),
    refSceneM: pbxId('fileref:SceneDelegate.m'),
    refInfoPlist: pbxId('fileref:Info.plist'),
    refPrivacy: pbxId('fileref:PrivacyInfo.xcprivacy'),
    refAssets: pbxId('fileref:Assets.xcassets'),
    refLaunchBase: pbxId('fileref:LaunchScreen.base'),
    varLaunch: pbxId('variant:LaunchScreen.storyboard'),
    refXcframework: pbxId('fileref:KuawCore.xcframework'),
    bfMainM: pbxId('bf:main.m'),
    bfAppM: pbxId('bf:AppDelegate.m'),
    bfSceneM: pbxId('bf:SceneDelegate.m'),
    bfAssets: pbxId('bf:Assets.xcassets'),
    bfLaunch: pbxId('bf:LaunchScreen.storyboard'),
    bfPrivacy: pbxId('bf:PrivacyInfo.xcprivacy'),
    bfXcframework: pbxId('bf:KuawCore.xcframework'),
  };

  const fwEntries = sysFrameworks.map(name => ({
    name,
    refId: pbxId(`fileref:fw:${name}`),
    bfId: pbxId(`bf:fw:${name}`),
  }));

  const buildFiles = [
    `    ${ID.bfMainM} = {isa = PBXBuildFile; fileRef = ${ID.refMainM}; };`,
    `    ${ID.bfAppM} = {isa = PBXBuildFile; fileRef = ${ID.refAppM}; };`,
    `    ${ID.bfSceneM} = {isa = PBXBuildFile; fileRef = ${ID.refSceneM}; };`,
    `    ${ID.bfAssets} = {isa = PBXBuildFile; fileRef = ${ID.refAssets}; };`,
    `    ${ID.bfLaunch} = {isa = PBXBuildFile; fileRef = ${ID.varLaunch}; };`,
    `    ${ID.bfPrivacy} = {isa = PBXBuildFile; fileRef = ${ID.refPrivacy}; };`,
    `    ${ID.bfXcframework} = {isa = PBXBuildFile; fileRef = ${ID.refXcframework}; };`,
    ...fwEntries.map(f => `    ${f.bfId} = {isa = PBXBuildFile; fileRef = ${f.refId}; };`),
  ].join('\n');

  const fileRefs = [
    `    ${ID.productRef} = {isa = PBXFileReference; explicitFileType = wrapper.application; includeInIndex = 0; path = ${pbxStr(`${projName}.app`)}; sourceTree = BUILT_PRODUCTS_DIR; };`,
    `    ${ID.refMainM} = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.objc; path = main.m; sourceTree = "<group>"; };`,
    `    ${ID.refAppH} = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.h; path = AppDelegate.h; sourceTree = "<group>"; };`,
    `    ${ID.refAppM} = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.objc; path = AppDelegate.m; sourceTree = "<group>"; };`,
    `    ${ID.refSceneH} = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.h; path = SceneDelegate.h; sourceTree = "<group>"; };`,
    `    ${ID.refSceneM} = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.objc; path = SceneDelegate.m; sourceTree = "<group>"; };`,
    `    ${ID.refInfoPlist} = {isa = PBXFileReference; lastKnownFileType = text.plist.xml; path = Info.plist; sourceTree = "<group>"; };`,
    `    ${ID.refPrivacy} = {isa = PBXFileReference; lastKnownFileType = text.plist.xml; path = PrivacyInfo.xcprivacy; sourceTree = "<group>"; };`,
    `    ${ID.refAssets} = {isa = PBXFileReference; lastKnownFileType = folder.assetcatalog; path = Assets.xcassets; sourceTree = "<group>"; };`,
    `    ${ID.refLaunchBase} = {isa = PBXFileReference; lastKnownFileType = file.storyboard; name = Base; path = Base.lproj/LaunchScreen.storyboard; sourceTree = "<group>"; };`,
    `    ${ID.refXcframework} = {isa = PBXFileReference; lastKnownFileType = wrapper.xcframework; name = KuawCore.xcframework; path = Frameworks/KuawCore.xcframework; sourceTree = "<group>"; };`,
    ...fwEntries.map(
      f =>
        `    ${f.refId} = {isa = PBXFileReference; lastKnownFileType = wrapper.framework; name = ${pbxStr(`${f.name}.framework`)}; path = ${pbxStr(`System/Library/Frameworks/${f.name}.framework`)}; sourceTree = SDKROOT; };`,
    ),
  ].join('\n');

  const targetCommonSettings = (isRelease: boolean) => `        ASSETCATALOG_COMPILER_APPICON_NAME = AppIcon;
        CLANG_ENABLE_MODULES = YES;
        CLANG_ENABLE_OBJC_ARC = YES;
        CODE_SIGN_STYLE = Automatic;
        CURRENT_PROJECT_VERSION = ${buildVersion};
        ENABLE_USER_SCRIPT_SANDBOXING = YES;
        FRAMEWORK_SEARCH_PATHS = (
          "$(inherited)",
          "$(PROJECT_DIR)/Frameworks",
        );
        HEADER_SEARCH_PATHS = (
          "$(inherited)",
          "$(PROJECT_DIR)/Frameworks/KuawCore.xcframework/Headers",
        );
        INFOPLIST_FILE = App/Info.plist;
        IPHONEOS_DEPLOYMENT_TARGET = 15.0;
        LD_RUNPATH_SEARCH_PATHS = (
          "$(inherited)",
          "@executable_path/Frameworks",
        );
        MARKETING_VERSION = ${pbxStr(marketingVersion)};
        OTHER_LDFLAGS = (
          "-ObjC",
          "-lc++",
        );
        PRODUCT_BUNDLE_IDENTIFIER = ${pbxStr(bundleId)};
        PRODUCT_NAME = "$(TARGET_NAME)";
        SDKROOT = iphoneos;
        TARGETED_DEVICE_FAMILY = "1,2";
        VALIDATE_PRODUCT = ${isRelease ? 'YES' : 'NO'};`;

  return `// !$*UTF8*$!
{
  archiveVersion = 1;
  classes = {
  };
  objectVersion = 56;
  objects = {

/* Begin PBXBuildFile section */
${buildFiles}
/* End PBXBuildFile section */

/* Begin PBXFileReference section */
${fileRefs}
/* End PBXFileReference section */

/* Begin PBXFrameworksBuildPhase section */
    ${ID.phaseFrameworks} = {
      isa = PBXFrameworksBuildPhase;
      buildActionMask = 2147483647;
      files = (
        ${ID.bfXcframework},
${fwEntries.map(f => `        ${f.bfId},`).join('\n')}
      );
      runOnlyForDeploymentPostprocessing = 0;
    };
/* End PBXFrameworksBuildPhase section */

/* Begin PBXGroup section */
    ${ID.mainGroup} = {
      isa = PBXGroup;
      children = (
        ${ID.appGroup},
        ${ID.fwGroup},
        ${ID.prodGroup},
      );
      sourceTree = "<group>";
    };
    ${ID.appGroup} = {
      isa = PBXGroup;
      children = (
        ${ID.refMainM},
        ${ID.refAppH},
        ${ID.refAppM},
        ${ID.refSceneH},
        ${ID.refSceneM},
        ${ID.refInfoPlist},
        ${ID.refPrivacy},
        ${ID.refAssets},
        ${ID.varLaunch},
      );
      path = App;
      sourceTree = "<group>";
    };
    ${ID.fwGroup} = {
      isa = PBXGroup;
      children = (
        ${ID.refXcframework},
${fwEntries.map(f => `        ${f.refId},`).join('\n')}
      );
      name = Frameworks;
      sourceTree = "<group>";
    };
    ${ID.prodGroup} = {
      isa = PBXGroup;
      children = (
        ${ID.productRef},
      );
      name = Products;
      sourceTree = "<group>";
    };
/* End PBXGroup section */

/* Begin PBXNativeTarget section */
    ${ID.target} = {
      isa = PBXNativeTarget;
      buildConfigurationList = ${ID.tgtCfgList};
      buildPhases = (
        ${ID.phaseSources},
        ${ID.phaseFrameworks},
        ${ID.phaseResources},
      );
      buildRules = (
      );
      dependencies = (
      );
      name = ${pbxStr(projName)};
      productName = ${pbxStr(projName)};
      productReference = ${ID.productRef};
      productType = "com.apple.product-type.application";
    };
/* End PBXNativeTarget section */

/* Begin PBXProject section */
    ${ID.project} = {
      isa = PBXProject;
      attributes = {
        BuildIndependentTargetsInParallel = 1;
        LastUpgradeCheck = 1600;
      };
      buildConfigurationList = ${ID.projCfgList};
      compatibilityVersion = "Xcode 14.0";
      developmentRegion = en;
      hasScannedForEncodings = 0;
      knownRegions = (
        en,
        Base,
        "zh-Hans",
      );
      mainGroup = ${ID.mainGroup};
      productRefGroup = ${ID.prodGroup};
      projectDirPath = "";
      projectRoot = "";
      targets = (
        ${ID.target},
      );
    };
/* End PBXProject section */

/* Begin PBXResourcesBuildPhase section */
    ${ID.phaseResources} = {
      isa = PBXResourcesBuildPhase;
      buildActionMask = 2147483647;
      files = (
        ${ID.bfAssets},
        ${ID.bfLaunch},
        ${ID.bfPrivacy},
      );
      runOnlyForDeploymentPostprocessing = 0;
    };
/* End PBXResourcesBuildPhase section */

/* Begin PBXSourcesBuildPhase section */
    ${ID.phaseSources} = {
      isa = PBXSourcesBuildPhase;
      buildActionMask = 2147483647;
      files = (
        ${ID.bfMainM},
        ${ID.bfAppM},
        ${ID.bfSceneM},
      );
      runOnlyForDeploymentPostprocessing = 0;
    };
/* End PBXSourcesBuildPhase section */

/* Begin PBXVariantGroup section */
    ${ID.varLaunch} = {
      isa = PBXVariantGroup;
      children = (
        ${ID.refLaunchBase},
      );
      name = LaunchScreen.storyboard;
      sourceTree = "<group>";
    };
/* End PBXVariantGroup section */

/* Begin XCBuildConfiguration section */
    ${ID.projDebug} = {
      isa = XCBuildConfiguration;
      buildSettings = {
        ALWAYS_SEARCH_USER_PATHS = NO;
        CLANG_ENABLE_OBJC_ARC = YES;
        GCC_C_LANGUAGE_STANDARD = gnu11;
        GCC_OPTIMIZATION_LEVEL = 0;
        IPHONEOS_DEPLOYMENT_TARGET = 15.0;
        ONLY_ACTIVE_ARCH = YES;
        SDKROOT = iphoneos;
      };
      name = Debug;
    };
    ${ID.projRelease} = {
      isa = XCBuildConfiguration;
      buildSettings = {
        ALWAYS_SEARCH_USER_PATHS = NO;
        CLANG_ENABLE_OBJC_ARC = YES;
        GCC_C_LANGUAGE_STANDARD = gnu11;
        IPHONEOS_DEPLOYMENT_TARGET = 15.0;
        SDKROOT = iphoneos;
      };
      name = Release;
    };
    ${ID.tgtDebug} = {
      isa = XCBuildConfiguration;
      buildSettings = {
${targetCommonSettings(false)}
      };
      name = Debug;
    };
    ${ID.tgtRelease} = {
      isa = XCBuildConfiguration;
      buildSettings = {
${targetCommonSettings(true)}
      };
      name = Release;
    };
/* End XCBuildConfiguration section */

/* Begin XCConfigurationList section */
    ${ID.projCfgList} = {
      isa = XCConfigurationList;
      buildConfigurations = (
        ${ID.projDebug},
        ${ID.projRelease},
      );
      defaultConfigurationIsVisible = 0;
      defaultConfigurationName = Release;
    };
    ${ID.tgtCfgList} = {
      isa = XCConfigurationList;
      buildConfigurations = (
        ${ID.tgtDebug},
        ${ID.tgtRelease},
      );
      defaultConfigurationIsVisible = 0;
      defaultConfigurationName = Release;
    };
/* End XCConfigurationList section */
  };
  rootObject = ${ID.project};
}
`;
}

function generateIosScheme(projName: string): string {
  const tgtId = pbxId('target:app');
  return `<?xml version="1.0" encoding="UTF-8"?>
<Scheme LastUpgradeVersion="1600" version="1.7">
  <BuildAction parallelizeBuildables="YES" buildImplicitDependencies="YES">
    <BuildActionEntries>
      <BuildActionEntry buildForTesting="YES" buildForRunning="YES" buildForProfiling="YES" buildForArchiving="YES" buildForAnalyzing="YES">
        <BuildableReference BuildableIdentifier="primary" BlueprintIdentifier="${tgtId}" BuildableName="${xml(projName)}.app" BlueprintName="${xml(projName)}" ReferencedContainer="container:${xml(projName)}.xcodeproj">
        </BuildableReference>
      </BuildActionEntry>
    </BuildActionEntries>
  </BuildAction>
  <LaunchAction buildConfiguration="Debug" selectedDebuggerIdentifier="Xcode.DebuggerFoundation.Debugger.LLDB" selectedLauncherIdentifier="Xcode.DebuggerFoundation.Launcher.LLDB" launchStyle="0" useCustomWorkingDirectory="NO" ignoresPersistentStateOnLaunch="NO" debugDocumentVersioning="YES" allowLocationSimulation="YES">
    <BuildableProductRunnable runnableDebuggingMode="0">
      <BuildableReference BuildableIdentifier="primary" BlueprintIdentifier="${tgtId}" BuildableName="${xml(projName)}.app" BlueprintName="${xml(projName)}" ReferencedContainer="container:${xml(projName)}.xcodeproj">
      </BuildableReference>
    </BuildableProductRunnable>
  </LaunchAction>
  <ArchiveAction buildConfiguration="Release" revealArchiveInOrganizer="YES">
  </ArchiveAction>
</Scheme>
`;
}

function generateSyncScript(target: EjectTarget, appRelFromShell: string, exts: readonly string[]): string {
  const extArgs = exts.length > 0 ? `, '--ext', ${JSON.stringify(exts.join(','))}` : '';
  return `#!/usr/bin/env node
// 仅重新打包业务 .vue/.tsx 并刷新原生微内核产物，不覆盖手改的签名、权限清单或宿主入口代码。
import { spawnSync } from 'node:child_process';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const shellDir = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const appDir = resolve(shellDir, ${JSON.stringify(appRelFromShell)});
const outRoot = resolve(shellDir, '..');
const r = spawnSync('npx', ['kuaw', 'eject', appDir, '--target', ${JSON.stringify(target)}, '--out', outRoot, '--sync'${extArgs}], {
  cwd: appDir,
  stdio: 'inherit',
});
process.exit(r.status ?? 1);
`;
}

async function ejectIos(
  m: ReleaseMeta,
  outRoot: string,
  tmp: string,
  opts: EjectOptions,
  log: (s: string) => void,
): Promise<EjectPlatformReport> {
  const iosDir = join(outRoot, 'ios');
  guardOverwrite(iosDir, 'ios', Boolean(opts.force), Boolean(opts.syncOnly));
  mkdirSync(iosDir, { recursive: true });

  const projName = pascalProjectName(m.bin);
  const { marketing, versionCode } = parseSemverNumbers(m.version);
  const xcfDir = join(iosDir, 'Frameworks/KuawCore.xcframework');
  let nativeReady = false;
  let note: string | undefined;

  try {
    await writeIosXcframework(m, xcfDir, tmp, opts.prebuiltIos, log);
    nativeReady = true;
  } catch (e) {
    if (!(e instanceof NoToolchain)) throw e;
    const nativeRoot = join(ROOT, 'native');
    const hdrDir = join(xcfDir, 'Headers');
    mkdirSync(hdrDir, { recursive: true });
    for (const relH of ['include/kuaw.h', 'include/kuaw_ext.h', 'platform/ios/ios.h']) {
      copyFileSync(join(nativeRoot, relH), join(hdrDir, basename(relH)));
    }
    note = '当前机器未检测到完整 Xcode iOS SDK（iphoneos）：已生成完整 Xcode 壳工程与头文件，在装有 Xcode 的 macOS 上运行 node ios/scripts/sync-bundle.mjs（或传入 --prebuilt-ios）即可补齐 KuawCore.xcframework。';
  }

  if (!opts.syncOnly) {
    putFile(iosDir, `${projName}.xcodeproj/project.pbxproj`, generateIosPbxproj(projName, m.appId, marketing, versionCode, m.exts));
    putFile(iosDir, `${projName}.xcodeproj/xcshareddata/xcschemes/${projName}.xcscheme`, generateIosScheme(projName));

    putFile(
      iosDir,
      'App/Info.plist',
      plistDoc(`<dict>
  <key>CFBundleDevelopmentRegion</key><string>$(DEVELOPMENT_LANGUAGE)</string>
  <key>CFBundleDisplayName</key><string>${xml(m.title)}</string>
  <key>CFBundleExecutable</key><string>$(EXECUTABLE_NAME)</string>
  <key>CFBundleIdentifier</key><string>$(PRODUCT_BUNDLE_IDENTIFIER)</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleName</key><string>$(PRODUCT_NAME)</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$(MARKETING_VERSION)</string>
  <key>CFBundleVersion</key><string>$(CURRENT_PROJECT_VERSION)</string>
  <key>ITSAppUsesNonExemptEncryption</key><false/>
  <key>LSRequiresIPhoneOS</key><true/>
  <key>UIApplicationSceneManifest</key>
  <dict>
    <key>UIApplicationSupportsMultipleScenes</key><false/>
    <key>UISceneConfigurations</key>
    <dict>
      <key>UIWindowSceneSessionRoleApplication</key>
      <array>
        <dict>
          <key>UISceneConfigurationName</key><string>Default Configuration</string>
          <key>UISceneDelegateClassName</key><string>SceneDelegate</string>
        </dict>
      </array>
    </dict>
  </dict>
  <key>UILaunchStoryboardName</key><string>LaunchScreen</string>
  <key>UIRequiredDeviceCapabilities</key><array><string>arm64</string></array>
  <key>UISupportedInterfaceOrientations</key>
  <array>
    <string>UIInterfaceOrientationPortrait</string>
    <string>UIInterfaceOrientationLandscapeLeft</string>
    <string>UIInterfaceOrientationLandscapeRight</string>
  </array>
  <key>UISupportedInterfaceOrientations~ipad</key>
  <array>
    <string>UIInterfaceOrientationPortrait</string>
    <string>UIInterfaceOrientationPortraitUpsideDown</string>
    <string>UIInterfaceOrientationLandscapeLeft</string>
    <string>UIInterfaceOrientationLandscapeRight</string>
  </array>
</dict>`),
    );

    putFile(
      iosDir,
      'App/PrivacyInfo.xcprivacy',
      plistDoc(`<dict>
  <key>NSPrivacyTracking</key><false/>
  <key>NSPrivacyTrackingDomains</key><array/>
  <key>NSPrivacyCollectedDataTypes</key><array/>
  <key>NSPrivacyAccessedAPITypes</key>
  <array>
    <dict>
      <key>NSPrivacyAccessedAPIType</key><string>NSPrivacyAccessedAPICategorySystemBootTime</string>
      <key>NSPrivacyAccessedAPITypeReasons</key><array><string>35F9.1</string></array>
    </dict>
    <dict>
      <key>NSPrivacyAccessedAPIType</key><string>NSPrivacyAccessedAPICategoryFileTimestamp</string>
      <key>NSPrivacyAccessedAPITypeReasons</key><array><string>C617.1</string></array>
    </dict>
  </array>
</dict>`),
    );

    putFile(
      iosDir,
      'App/Base.lproj/LaunchScreen.storyboard',
      `<?xml version="1.0" encoding="UTF-8"?>
<document type="com.apple.InterfaceBuilder3.CocoaTouch.Storyboard.XIB" version="3.0" toolsVersion="23504" targetRuntime="iOS.CocoaTouch" propertyAccessControl="none" useAutolayout="YES" launchScreen="YES" useTraitCollections="YES" useSafeAreas="YES" colorMatched="YES" initialViewController="01J-lp-oVM">
  <device id="retina6_12" orientation="portrait" appearance="light"/>
  <dependencies>
    <deployment identifier="iOS"/>
    <plugIn identifier="com.apple.InterfaceBuilder.IBCocoaTouchPlugin" version="23506"/>
    <capability name="Safe area layout guides" minToolsVersion="9.0"/>
    <capability name="System colors in document resources" minToolsVersion="11.0"/>
    <capability name="documents saved in the Xcode 8 format" minToolsVersion="8.0"/>
  </dependencies>
  <scenes>
    <scene sceneID="EHf-IW-A2E">
      <objects>
        <viewController id="01J-lp-oVM" sceneMemberID="viewController">
          <view key="view" contentMode="scaleToFill" id="Ze5-6b-2t3">
            <rect key="frame" x="0.0" y="0.0" width="393" height="852"/>
            <autoresizingMask key="autoresizingMask" widthSizable="YES" heightSizable="YES"/>
            <viewLayoutGuide key="safeArea" id="6Tk-OE-BBY"/>
            <color key="backgroundColor" systemColor="systemBackgroundColor"/>
          </view>
        </viewController>
        <placeholder placeholderIdentifier="IBFirstResponder" id="iYj-Kq-Ea1" userLabel="First Responder" sceneMemberID="firstResponder"/>
      </objects>
    </scene>
  </scenes>
  <resources>
    <systemColor name="systemBackgroundColor">
      <color white="1" alpha="1" colorSpace="custom" customColorSpace="genericGamma22GrayColorSpace"/>
    </systemColor>
  </resources>
</document>
`,
    );

    putFile(iosDir, 'App/Assets.xcassets/Contents.json', '{\n  "info": { "author": "xcode", "version": 1 }\n}\n');
    putFile(
      iosDir,
      'App/Assets.xcassets/AppIcon.appiconset/Contents.json',
      JSON.stringify(
        {
          images: [{ filename: 'AppIcon-1024.png', idiom: 'universal', platform: 'ios', size: '1024x1024' }],
          info: { author: 'xcode', version: 1 },
        },
        null,
        2,
      ) + '\n',
    );
    putFile(iosDir, 'App/Assets.xcassets/AppIcon.appiconset/AppIcon-1024.png', opaquePng(m.icon, 1024));

    putFile(
      iosDir,
      'App/AppDelegate.h',
      `#import <UIKit/UIKit.h>\n\n@interface AppDelegate : UIResponder <UIApplicationDelegate>\n@property(nonatomic, strong) UIWindow *window;\n@end\n`,
    );
    putFile(
      iosDir,
      'App/AppDelegate.m',
      `#import "AppDelegate.h"

@implementation AppDelegate
- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)launchOptions {
  (void)application;
  (void)launchOptions;
  return YES;
}
- (UISceneConfiguration *)application:(UIApplication *)application
    configurationForConnectingSceneSession:(UISceneSession *)connectingSceneSession
                                   options:(UISceneConnectionOptions *)options {
  (void)application;
  (void)options;
  return [[UISceneConfiguration alloc] initWithName:@"Default Configuration" sessionRole:connectingSceneSession.role];
}
@end
`,
    );
    putFile(
      iosDir,
      'App/SceneDelegate.h',
      `#import <UIKit/UIKit.h>\n\n@interface SceneDelegate : UIResponder <UIWindowSceneDelegate>\n@property(nonatomic, strong) UIWindow *window;\n@end\n`,
    );
    putFile(
      iosDir,
      'App/SceneDelegate.m',
      `#import "SceneDelegate.h"
#import "ios.h"

@implementation SceneDelegate
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)connectionOptions {
  (void)session;
  (void)connectionOptions;
  if (![scene isKindOfClass:UIWindowScene.class]) return;
  UIWindowScene *ws = (UIWindowScene *)scene;
  self.window = [[UIWindow alloc] initWithWindowScene:ws];
  self.window.rootViewController = kuaw_ios_make_root_controller(${cStr(m.title)}, NULL);
  [self.window makeKeyAndVisible];
}
- (void)sceneDidBecomeActive:(UIScene *)scene {
  (void)scene;
  kuaw_ios_notify_lifecycle(LIFE_ACTIVE);
}
- (void)sceneWillResignActive:(UIScene *)scene {
  (void)scene;
  kuaw_ios_notify_lifecycle(LIFE_INACTIVE);
}
- (void)sceneDidEnterBackground:(UIScene *)scene {
  (void)scene;
  kuaw_ios_notify_lifecycle(LIFE_BACKGROUND);
}
@end
`,
    );
    putFile(
      iosDir,
      'App/main.m',
      `#import <UIKit/UIKit.h>
#import "AppDelegate.h"

int main(int argc, char *argv[]) {
  NSString *appDelegateClassName;
  @autoreleasepool {
    appDelegateClassName = NSStringFromClass(AppDelegate.class);
  }
  return UIApplicationMain(argc, argv, nil, appDelegateClassName);
}
`,
    );
    const appRel = relative(iosDir, m.app.dir).replaceAll('\\', '/') || '..';
    putFile(iosDir, 'scripts/sync-bundle.mjs', generateSyncScript('ios', appRel, m.exts), 0o755);
  }

  return {
    target: 'ios',
    dir: iosDir,
    projectName: projName,
    packageId: m.appId,
    files: collectRelFiles(iosDir),
    nativeReady,
    ...(note ? { note } : {}),
  };
}

function stageAndroidCppSources(m: ReleaseMeta, cppDir: string, jsBytes: Buffer): void {
  const nativeRoot = join(ROOT, 'native');
  mkdirSync(cppDir, { recursive: true });
  for (const rel of [
    'include/kuaw.h',
    'include/kuaw_ext.h',
    'core/internal.h',
    ...CORE_SOURCES,
    'js/js.c',
    'platform/android/android_jni.c',
    'platform/android/jni_abi.h',
  ]) {
    putFile(cppDir, rel, readFileSync(join(nativeRoot, rel)));
  }

  const resolvedExts = resolveExtensions(m.exts, m.app.dir) as Array<{
    id: string;
    builtin: boolean;
    entrySym: string;
    file: string;
  }>;
  const stagedExtSrcs: string[] = [];
  if (resolvedExts.length > 0) {
    putFile(cppDir, 'core/ext.c', readFileSync(join(nativeRoot, 'core/ext.c')));
    for (const ext of resolvedExts) {
      if (ext.builtin) {
        const extDir = join(nativeRoot, 'ext', ext.id);
        for (const f of readdirSync(extDir)) {
          putFile(cppDir, `ext/${ext.id}/${f}`, readFileSync(join(extDir, f)));
        }
        stagedExtSrcs.push(`ext/${ext.id}/ext_${ext.id}.c`);
      } else {
        const relCustom = `ext/custom/${ext.id}${extname(ext.file) || '.c'}`;
        putFile(cppDir, relCustom, readFileSync(ext.file));
        stagedExtSrcs.push(relCustom);
      }
    }
    const decls = resolvedExts.map(e => `extern const KuawExtensionV1 *${e.entrySym}(void);`).join('\n');
    const regs = resolvedExts.map(e => `  kuaw_ext_register(${e.entrySym}());`).join('\n');
    putFile(cppDir, 'kuaw_ext_init.c', `#include "kuaw_ext.h"\n${decls}\nvoid kuaw_ext_register_compiled(void) {\n${regs}\n}\n`);
  }

  const cArray = [...jsBytes, 0].join(',').replace(/((?:\d+,){40})/g, '$1\n');
  putFile(cppDir, 'kuaw_bundle.h', `static const size_t app_js_len = ${jsBytes.length};\nstatic const unsigned char app_js[] = {\n${cArray}\n};\n`);
  putFile(
    cppDir,
    'kuaw_config.h',
    `#define KUAW_TITLE ${cStr(m.title)}\n#define KUAW_W ${Math.max(100, Math.round(m.app.width))}\n#define KUAW_H ${Math.max(100, Math.round(m.app.height))}\n`,
  );

  const needSqlite = resolvedExts.some(e => e.id === 'sqlite');
  const coreSrcLines = CORE_SOURCES.map(rel => `  "\${CMAKE_CURRENT_LIST_DIR}/${rel}"`).join('\n');
  const extSrcLines = resolvedExts.length > 0
    ? [
        '  "${CMAKE_CURRENT_LIST_DIR}/core/ext.c"',
        '  "${CMAKE_CURRENT_LIST_DIR}/kuaw_ext_init.c"',
        ...stagedExtSrcs.map(rel => `  "\${CMAKE_CURRENT_LIST_DIR}/${rel}"`),
        ...(needSqlite ? ['  "${SQLITE_ROOT}/sqlite3.c"'] : []),
      ].join('\n')
    : '';

  const yogaUrl = `${HS}codeload.github.com/${LOCK.yoga.repo}/tar.gz/${LOCK.yoga.commit}`;
  const qjsUrl = `${HS}codeload.github.com/${LOCK.quickjs.repo}/tar.gz/${LOCK.quickjs.commit}`;
  const sqliteUrl = `${HS}www.sqlite.org/${SQLITE_LOCK.year}/sqlite-amalgamation-${SQLITE_LOCK.version}.zip`;

  putFile(
    cppDir,
    'CMakeLists.txt',
    `cmake_minimum_required(VERSION 3.22)
project(kuaw_android LANGUAGES C CXX)
include(FetchContent)

if(DEFINED ENV{KUAW_BUILD_DIR})
  set(KUAW_CACHE_SRC "$ENV{KUAW_BUILD_DIR}/src")
else()
  set(KUAW_CACHE_SRC "/tmp/kuaw-build/src")
endif()

if(EXISTS "\${KUAW_CACHE_SRC}/yoga/yoga/Yoga.h")
  set(YOGA_ROOT "\${KUAW_CACHE_SRC}/yoga")
else()
  FetchContent_Declare(kuaw_yoga URL "${yogaUrl}")
  FetchContent_MakeAvailable(kuaw_yoga)
  set(YOGA_ROOT "\${kuaw_yoga_SOURCE_DIR}")
endif()

if(EXISTS "\${KUAW_CACHE_SRC}/quickjs/quickjs.c")
  set(QJS_ROOT "\${KUAW_CACHE_SRC}/quickjs")
else()
  FetchContent_Declare(kuaw_qjs URL "${qjsUrl}")
  FetchContent_MakeAvailable(kuaw_qjs)
  set(QJS_ROOT "\${kuaw_qjs_SOURCE_DIR}")
endif()
${needSqlite ? `
if(EXISTS "\${KUAW_CACHE_SRC}/sqlite/sqlite3.c")
  set(SQLITE_ROOT "\${KUAW_CACHE_SRC}/sqlite")
else()
  FetchContent_Declare(kuaw_sqlite URL "${sqliteUrl}" URL_HASH SHA256=${SQLITE_LOCK.sha256})
  FetchContent_MakeAvailable(kuaw_sqlite)
  set(SQLITE_ROOT "\${kuaw_sqlite_SOURCE_DIR}")
endif()
` : ''}
file(GLOB_RECURSE YOGA_SRCS "\${YOGA_ROOT}/yoga/*.cpp")
set(QJS_SRCS
  "\${QJS_ROOT}/quickjs.c"
  "\${QJS_ROOT}/libregexp.c"
  "\${QJS_ROOT}/libunicode.c"
  "\${QJS_ROOT}/dtoa.c"
)

add_library(kuaw SHARED
${coreSrcLines}
  "\${CMAKE_CURRENT_LIST_DIR}/js/js.c"
  "\${CMAKE_CURRENT_LIST_DIR}/platform/android/android_jni.c"
${extSrcLines ? `${extSrcLines}\n` : ''}  \${YOGA_SRCS}
  \${QJS_SRCS}
)

target_include_directories(kuaw PRIVATE
  "\${CMAKE_CURRENT_LIST_DIR}/include"
  "\${CMAKE_CURRENT_LIST_DIR}/platform/android"
  "\${YOGA_ROOT}"
  "\${QJS_ROOT}"${needSqlite ? '\n  "${SQLITE_ROOT}"' : ''}
)

target_compile_definitions(kuaw PRIVATE
  _GNU_SOURCE
  NDEBUG
  KUAW_MOBILE_HOST=1
  KUAW_BUNDLE="\${CMAKE_CURRENT_LIST_DIR}/kuaw_bundle.h"
  KUAW_CONFIG="\${CMAKE_CURRENT_LIST_DIR}/kuaw_config.h"${resolvedExts.length > 0 ? '\n  KUAW_WITH_EXT=1\n  KUAW_HAS_COMPILED_EXTS=1' : ''}${needSqlite ? '\n  SQLITE_THREADSAFE=2\n  SQLITE_ENABLE_FTS5=1\n  SQLITE_ENABLE_JSON1=1' : ''}
)

set_target_properties(kuaw PROPERTIES C_STANDARD 11 C_EXTENSIONS ON CXX_STANDARD 20)
target_compile_options(kuaw PRIVATE
  -Os
  -ffunction-sections
  -fdata-sections
  $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>
)
if(APPLE)
  target_link_options(kuaw PRIVATE -Wl,-dead_strip)
else()
  target_link_options(kuaw PRIVATE
    -Wl,--gc-sections
    -Wl,-z,max-page-size=16384
    -Wl,-s
  )
endif()

if(ANDROID)
  target_link_libraries(kuaw PRIVATE log m dl)
elseif(APPLE)
  target_link_libraries(kuaw PRIVATE m dl)
else()
  target_link_libraries(kuaw PRIVATE m dl pthread)
endif()
`,
  );
}

async function ejectAndroid(
  m: ReleaseMeta,
  outRoot: string,
  tmp: string,
  opts: EjectOptions,
): Promise<EjectPlatformReport> {
  const andDir = join(outRoot, 'android');
  guardOverwrite(andDir, 'android', Boolean(opts.force), Boolean(opts.syncOnly));
  mkdirSync(andDir, { recursive: true });

  const pkg = androidPackageOf(m.appId);
  const pkgPath = pkg.replaceAll('.', '/');
  const projName = pascalProjectName(m.bin);
  const { versionCode } = parseSemverNumbers(m.version);

  const jsBundle = await bundleApp(m.app, join(tmp, 'android-app.mjs'));
  const jsBytes = readFileSync(jsBundle.outfile);
  stageAndroidCppSources(m, join(andDir, 'app/src/main/cpp'), jsBytes);
  putFile(andDir, 'app/src/main/java/dev/kuaw/KuawView.kt', readFileSync(join(ROOT, 'native/platform/android/KuawView.kt')));

  let nativeReady = false;
  const notes: string[] = [];
  try {
    const so = await resolveAndroidSo(m, tmp, opts.prebuiltAndroid);
    putFile(andDir, 'app/src/main/jniLibs/arm64-v8a/libkuaw.so', so, 0o755);
    nativeReady = true;
  } catch (e) {
    if (!(e instanceof NoToolchain)) throw e;
    notes.push('当前机器未设置 ANDROID_NDK_HOME：已同步内置 app/src/main/cpp/CMakeLists.txt（16KB 页对齐），用 Android Studio 打开或由 Gradle 自动拉起 NDK 即可直接编译。');
  }
  if (m.exts.includes('webview')) {
    notes.push('注意：--ext webview 在 Android 端暂未桥接系统 android.webkit.WebView（webview.info().nativeAvailable 为 false），桌面三端与 iOS WKWebView 已可用。');
  }
  const note = notes.length > 0 ? notes.join(' ') : undefined;

  if (!opts.syncOnly) {
    putFile(
      andDir,
      'settings.gradle.kts',
      `pluginManagement {
  repositories {
    google()
    mavenCentral()
    gradlePluginPortal()
  }
}
dependencyResolutionManagement {
  repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
  repositories {
    google()
    mavenCentral()
  }
}
rootProject.name = ${JSON.stringify(projName)}
include(":app")
`,
    );
    putFile(
      andDir,
      'build.gradle.kts',
      `plugins {\n  id("com.android.application") version "8.7.3" apply false\n  id("org.jetbrains.kotlin.android") version "2.0.21" apply false\n}\n`,
    );
    putFile(
      andDir,
      'gradle.properties',
      `org.gradle.jvmargs=-Xmx2048m -Dfile.encoding=UTF-8\nandroid.useAndroidX=true\nkotlin.code.style=official\nandroid.nonTransitiveRClass=true\n`,
    );
    const gradleUrl = `${HS.replace(':', '\\:')}services.gradle.org/distributions/gradle-8.10.2-bin.zip`;
    putFile(
      andDir,
      'gradle/wrapper/gradle-wrapper.properties',
      `distributionBase=GRADLE_USER_HOME\ndistributionPath=wrapper/dists\ndistributionUrl=${gradleUrl}\nnetworkTimeout=10000\nvalidateDistributionUrl=true\nzipStoreBase=GRADLE_USER_HOME\nzipStorePath=wrapper/dists\n`,
    );
    putFile(andDir, '.gitignore', `.gradle/\nbuild/\napp/build/\napp/.cxx/\nlocal.properties\n*.iml\n.idea/\n`);

    putFile(
      andDir,
      'app/build.gradle.kts',
      `plugins {
  id("com.android.application")
  id("org.jetbrains.kotlin.android")
}

val prebuiltSo = file("src/main/jniLibs/arm64-v8a/libkuaw.so")

android {
  namespace = ${JSON.stringify(pkg)}
  compileSdk = 35

  defaultConfig {
    applicationId = ${JSON.stringify(pkg)}
    minSdk = 24
    targetSdk = 35
    versionCode = ${versionCode}
    versionName = ${JSON.stringify(m.version)}
    ndk {
      abiFilters += listOf("arm64-v8a")
    }
    if (!prebuiltSo.exists()) {
      externalNativeBuild {
        cmake {
          arguments += listOf("-DANDROID_STL=c++_static")
        }
      }
    }
  }

  if (!prebuiltSo.exists()) {
    externalNativeBuild {
      cmake {
        path = file("src/main/cpp/CMakeLists.txt")
        version = "3.22.1"
      }
    }
  }

  buildTypes {
    release {
      isMinifyEnabled = true
      isShrinkResources = true
      proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
    }
  }

  compileOptions {
    sourceCompatibility = JavaVersion.VERSION_17
    targetCompatibility = JavaVersion.VERSION_17
  }

  kotlinOptions {
    jvmTarget = "17"
  }

  packaging {
    jniLibs {
      // Google Play Android 15+ 16 KB 内存页设备强制要求未压缩页对齐加载
      useLegacyPackaging = false
    }
  }
}
`,
    );

    putFile(
      andDir,
      'app/proguard-rules.pro',
      `# JNI C 微内核按方法名回调 KuawView.measureText / requestFrame，R8 混淆改名会导致启动崩溃\n-keep class dev.kuaw.** { *; }\n`,
    );

    putFile(
      andDir,
      'app/src/main/AndroidManifest.xml',
      `<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="${H}schemas.android.com/apk/res/android">
  <uses-permission android:name="android.permission.INTERNET" />

  <application
    android:allowBackup="true"
    android:extractNativeLibs="false"
    android:hardwareAccelerated="true"
    android:icon="@mipmap/ic_launcher"
    android:roundIcon="@mipmap/ic_launcher"
    android:label="@string/app_name"
    android:supportsRtl="true"
    android:theme="@style/Theme.KuawApp">
    <activity
      android:name=".MainActivity"
      android:exported="true"
      android:launchMode="singleTask"
      android:windowSoftInputMode="adjustResize"
      android:configChanges="orientation|screenSize|screenLayout|smallestScreenSize|keyboard|keyboardHidden|uiMode|density">
      <intent-filter>
        <action android:name="android.intent.action.MAIN" />
        <category android:name="android.intent.category.LAUNCHER" />
      </intent-filter>
    </activity>
    <provider
      android:name="dev.kuaw.KuawFileProvider"
      android:authorities="\${applicationId}.kuaw.fileprovider"
      android:exported="false"
      android:grantUriPermissions="true" />
  </application>
</manifest>
`,
    );

    putFile(
      andDir,
      `app/src/main/java/${pkgPath}/MainActivity.kt`,
      `package ${pkg}

import android.app.Activity
import android.content.ComponentCallbacks2
import android.os.Build
import android.os.Bundle
import android.view.KeyEvent
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher
import dev.kuaw.KuawView

class MainActivity : Activity() {
  private lateinit var kuawView: KuawView
  private var backCallback: OnBackInvokedCallback? = null

  override fun onCreate(savedInstanceState: Bundle?) {
    super.onCreate(savedInstanceState)
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
      window.setDecorFitsSystemWindows(false)
    }
    kuawView = KuawView(this)
    setContentView(kuawView)

    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
      val cb = OnBackInvokedCallback { handleBackNavigation() }
      onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, cb)
      backCallback = cb
    }
  }

  private fun handleBackNavigation() {
    val ev = KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_ESCAPE)
    if (!kuawView.onKeyDown(KeyEvent.KEYCODE_ESCAPE, ev)) {
      finish()
    }
  }

  override fun onResume() {
    super.onResume()
    kuawView.notifyLifecycle(KuawView.LIFE_ACTIVE)
  }

  override fun onPause() {
    kuawView.notifyLifecycle(KuawView.LIFE_INACTIVE)
    super.onPause()
  }

  override fun onStop() {
    kuawView.notifyLifecycle(KuawView.LIFE_BACKGROUND)
    super.onStop()
  }

  override fun onTrimMemory(level: Int) {
    super.onTrimMemory(level)
    if (this::kuawView.isInitialized && level >= ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW) {
      kuawView.notifyLifecycle(KuawView.LIFE_MEMORY_WARNING)
    }
  }

  @Suppress("DEPRECATION")
  override fun onBackPressed() {
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) {
      handleBackNavigation()
    } else {
      super.onBackPressed()
    }
  }

  override fun onDestroy() {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
      backCallback?.let { onBackInvokedDispatcher.unregisterOnBackInvokedCallback(it) }
    }
    backCallback = null
    super.onDestroy()
  }
}
`,
    );

    putFile(
      andDir,
      'app/src/main/res/values/strings.xml',
      `<?xml version="1.0" encoding="utf-8"?>\n<resources>\n  <string name="app_name">${xml(m.title)}</string>\n</resources>\n`,
    );
    putFile(
      andDir,
      'app/src/main/res/values/styles.xml',
      `<?xml version="1.0" encoding="utf-8"?>
<resources>
  <style name="Theme.KuawApp" parent="android:Theme.DeviceDefault.NoActionBar">
    <item name="android:statusBarColor">@android:color/transparent</item>
    <item name="android:navigationBarColor">@android:color/transparent</item>
  </style>
</resources>
`,
    );
    putFile(
      andDir,
      'app/src/main/res/drawable/ic_launcher_background.xml',
      `<?xml version="1.0" encoding="utf-8"?>
<shape xmlns:android="${H}schemas.android.com/apk/res/android" android:shape="rectangle">
  <solid android:color="#0F172A" />
</shape>
`,
    );
    const mipmaps: readonly [string, number][] = [
      ['mipmap-mdpi', 48],
      ['mipmap-hdpi', 72],
      ['mipmap-xhdpi', 96],
      ['mipmap-xxhdpi', 144],
      ['mipmap-xxxhdpi', 192],
    ];
    for (const [folder, sz] of mipmaps) {
      putFile(andDir, `app/src/main/res/${folder}/ic_launcher.png`, m.icon.png(sz));
    }
    putFile(andDir, 'app/src/main/res/mipmap-xxxhdpi/ic_launcher_foreground.png', m.icon.png(324));
    putFile(
      andDir,
      'app/src/main/res/mipmap-anydpi-v26/ic_launcher.xml',
      `<?xml version="1.0" encoding="utf-8"?>
<adaptive-icon xmlns:android="${H}schemas.android.com/apk/res/android">
  <background android:drawable="@drawable/ic_launcher_background" />
  <foreground android:drawable="@mipmap/ic_launcher_foreground" />
</adaptive-icon>
`,
    );

    const appRel = relative(andDir, m.app.dir).replaceAll('\\', '/') || '..';
    putFile(andDir, 'scripts/sync-bundle.mjs', generateSyncScript('android', appRel, m.exts), 0o755);
  }

  return {
    target: 'android',
    dir: andDir,
    projectName: projName,
    packageId: pkg,
    files: collectRelFiles(andDir),
    nativeReady,
    ...(note ? { note } : {}),
  };
}

export async function eject(opts: EjectOptions): Promise<EjectResult> {
  const target = opts.target ?? 'all';
  if (target !== 'ios' && target !== 'android' && target !== 'all') {
    throw Error('kuaw eject 的 --target 只能是 ios、android 或 all');
  }
  const m = readMeta({ dir: opts.dir, exts: opts.exts });
  const outRoot = resolve(opts.out ?? m.app.dir);
  const log = opts.quiet ? () => {} : console.log;

  mkdirSync(join(BUILD_DIR, 'gen'), { recursive: true });
  const tmp = mkdtempSync(join(BUILD_DIR, 'gen/eject-'));
  const wanted: EjectTarget[] = target === 'all' ? ['ios', 'android'] : [target];
  const platforms: EjectPlatformReport[] = [];

  try {
    for (const t of wanted) {
      const work = join(tmp, t);
      mkdirSync(work, { recursive: true });
      const rep = t === 'ios'
        ? await ejectIos(m, outRoot, work, opts, log)
        : await ejectAndroid(m, outRoot, work, opts);
      platforms.push(rep);
      const modeTag = opts.syncOnly ? '已同步更新' : '已导出';
      log(
        `${modeTag} ${t} 原生壳工程：${rep.dir}（${rep.files.length} 个文件，包标识 ${rep.packageId}，预编译原生库：${rep.nativeReady ? '已就绪' : '按需构建'}）`,
      );
      if (rep.note) log(`  提示：${rep.note}`);
    }
  } finally {
    rmSync(tmp, { recursive: true, force: true });
  }

  return {
    outRoot,
    appId: m.appId,
    version: m.version,
    platforms,
  };
}
