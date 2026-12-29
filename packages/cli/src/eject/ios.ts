// iOS 原生宿主壳工程导出策略：生成确定性 Xcode 工程（.xcodeproj + xcscheme）、SceneDelegate、
// App Store 隐私清单 PrivacyInfo.xcprivacy、无透明通道 1024×1024 图标及 KuawCore.xcframework。
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { copyFileSync, existsSync, mkdirSync, readdirSync } from 'node:fs';
import { basename, extname, join, relative } from 'node:path';
import { opaquePng } from '../icon.ts';
import { NoToolchain, writeIosXcframework, type ReleaseMeta } from '../release.ts';
import { ROOT } from '../workspace.ts';
import {
  collectRelFiles, cStr, generateSyncScript, guardOverwrite, parseSemverNumbers, pascalProjectName, plistDoc, putFile, xml,
  type EjectOptions, type EjectPlatformReport, type MobileEjectStrategy,
} from './sdk.ts';

function pbxId(seed: string): string {
  return createHash('sha256').update(`kuaw-pbx:${seed}`).digest('hex').slice(0, 24).toUpperCase();
}

function pbxStr(s: string): string {
  return /^[A-Za-z0-9_./]+$/.test(s) ? s : `"${s.replace(/\\/g, '\\\\').replace(/"/g, '\\"')}"`;
}

function generateIosPbxproj(
  projName: string,
  bundleId: string,
  marketingVersion: string,
  buildVersion: number,
  exts: readonly string[],
  jsEngine = 'qjs',
): string {
  const sysFrameworks = [
    'UIKit',
    'Foundation',
    'CoreGraphics',
    'CoreText',
    'QuartzCore',
    'ImageIO',
    'Security',
    ...(exts.includes('webview') ? ['WebKit'] : []),
    ...(jsEngine === 'jsc' ? ['JavaScriptCore'] : []),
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

export async function ejectIos(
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
    putFile(iosDir, `${projName}.xcodeproj/project.pbxproj`, generateIosPbxproj(projName, m.appId, marketing, versionCode, m.exts, m.js));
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
    putFile(iosDir, 'scripts/sync-bundle.mjs', generateSyncScript('ios', appRel, m.exts, m.js), 0o755);
    if (m.exts.includes('wasm')) {
      putFile(
        iosDir,
        'scripts/compile-wasm-aot.mjs',
        `#!/usr/bin/env node
// iOS App Store 合规静态 AOT 编译辅助脚本（零 MAP_JIT / 零动态代码生成）：
// 若本机安装了 Bytecode Alliance wamrc，可将 .wasm 预编译为 arm64 原生目标文件（.o），直接静态链入 Xcode App Target；
// 未安装 wamrc 时，KuawCore.xcframework 内置的 WAMR 2.4.6 Fast Interpreter 亦可零 JIT 直接执行 .wasm 字节码。
import { spawnSync } from 'node:child_process';
import { mkdirSync } from 'node:fs';
import { basename, dirname, extname, resolve } from 'node:path';

const [input, output] = process.argv.slice(2);
if (!input) {
  console.error('用法: node scripts/compile-wasm-aot.mjs <module.wasm> [out.o]');
  process.exit(1);
}
const src = resolve(input);
const stem = basename(src, extname(src));
const dst = resolve(output ?? \`WasmAot/\${stem}.o\`);
mkdirSync(dirname(dst), { recursive: true });
const wamrc = process.env.KUAW_WAMRC || 'wamrc';
const r = spawnSync(wamrc, ['--target=aarch64', '--format=object', '-o', dst, src], { stdio: 'inherit' });
if (r.error && r.error.code === 'ENOENT') {
  console.error('未检测到 wamrc：iOS 端将自动回退至 KuawCore 内置零 JIT WAMR Fast Interpreter 执行 .wasm。');
  process.exit(2);
}
process.exit(r.status ?? 1);
`,
        0o755,
      );
    }
  }

  if (m.exts.includes('wasm')) {
    const wamrc = process.env.KUAW_WAMRC || 'wamrc';
    const hasWamrc = spawnSync(wamrc, ['--version'], { encoding: 'utf8' }).status === 0;
    const skipDirs = new Set(['node_modules', '.git', 'ios', 'android', 'dist']);
    const findWasm = (d: string): string[] => {
      if (!existsSync(d)) return [];
      return readdirSync(d, { withFileTypes: true }).flatMap(e => {
        if (e.isDirectory()) return skipDirs.has(e.name) ? [] : findWasm(join(d, e.name));
        return e.isFile() && e.name.endsWith('.wasm') ? [join(d, e.name)] : [];
      });
    };
    const wasmFiles = findWasm(m.app.dir);
    if (hasWamrc && wasmFiles.length > 0) {
      const aotDir = join(iosDir, 'WasmAot');
      mkdirSync(aotDir, { recursive: true });
      for (const wf of wasmFiles) {
        const outObj = join(aotDir, `${basename(wf, extname(wf))}.o`);
        spawnSync(wamrc, ['--target=aarch64', '--format=object', '-o', outObj, wf], { stdio: 'ignore' });
      }
    }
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

export const iosEjectStrategy: MobileEjectStrategy = {
  target: 'ios',
  run: ejectIos,
};
