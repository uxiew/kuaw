// Android 原生宿主壳工程导出策略：生成 Gradle Kotlin DSL 工程（targetSdk 35、16KB 页对齐 useLegacyPackaging=false）、
// R8 混淆规则、自适应图标、dev.kuaw.KuawView 桥接视图及预编译 libkuaw.so / CMake 源码回退构建。
import { existsSync, mkdirSync, readdirSync, readFileSync } from 'node:fs';
import { extname, join, relative } from 'node:path';
import { CORE_SOURCES, LOCK, resolveExtensions, SQLITE_LOCK, WAMR_LOCK } from '../../../../native/scripts/build-native.mjs';
import { bundleApp } from '../compiler.ts';
import { packJs } from '../payload.ts';
import { androidExts, NoToolchain, resolveAndroidSo, type ReleaseMeta } from '../release.ts';
import { ROOT } from '../workspace.ts';
import { applyAndroidConfig } from '../android/overlay.ts';
import {
  androidPackageOf, collectRelFiles, cStr, detectAndroidSdkDir, escapeJavaPropertiesPath, generateSyncScript,
  guardOverwrite, H, HS, parseSemverNumbers, pascalProjectName, putFile, xml,
  type EjectOptions, type EjectPlatformReport, type MobileEjectStrategy,
} from './sdk.ts';

export function stageAndroidCppSources(m: ReleaseMeta, cppDir: string, jsBytes: Buffer): void {
  const nativeRoot = join(ROOT, 'native');
  mkdirSync(cppDir, { recursive: true });
  for (const rel of [
    'include/kuaw.h',
    'include/kuaw_ext.h',
    'core/internal.h',
    'core/net.h',
    ...CORE_SOURCES,
    'js/js_host.h',
    'js/js_host.c',
    'js/js_qjs.c',
    'platform/android/android_jni.c',
    'platform/android/jni_abi.h',
  ]) {
    putFile(cppDir, rel, readFileSync(join(nativeRoot, rel)));
  }

  const resolvedExts = resolveExtensions(androidExts(m), m.app.dir) as Array<{
    id: string;
    builtin: boolean;
    entrySym: string;
    file: string;
  }>;
  const stagedExtSrcs: string[] = [];
  if (resolvedExts.length > 0) {
    putFile(cppDir, 'core/ext.c', readFileSync(join(nativeRoot, 'core/ext.c')));
    putFile(cppDir, 'include/kuaw_webview_sidecar.h', readFileSync(join(nativeRoot, 'include/kuaw_webview_sidecar.h')));
    putFile(cppDir, 'ext/sha256.h', readFileSync(join(nativeRoot, 'ext/sha256.h')));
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

  const packed = packJs(jsBytes), cArray = [...packed, 0].join(',').replace(/((?:\d+,){40})/g, '$1\n');
  putFile(cppDir, 'kuaw_bundle.h', `static const size_t app_js_len = ${packed.length};\nstatic const unsigned char app_js[] = {\n${cArray}\n};\n`);
  putFile(
    cppDir,
    'kuaw_config.h',
    `#define KUAW_TITLE ${cStr(m.title)}\n#define KUAW_W ${Math.max(100, Math.round(m.app.width))}\n#define KUAW_H ${Math.max(100, Math.round(m.app.height))}\n`,
  );

  const needSqlite = resolvedExts.some(e => e.id === 'sqlite');
  const needWamr = resolvedExts.some(e => e.id === 'wasm');
  const coreSrcLines = CORE_SOURCES.map(rel => `  "\${CMAKE_CURRENT_LIST_DIR}/${rel}"`).join('\n');
  const extSrcLines = resolvedExts.length > 0
    ? [
        '  "${CMAKE_CURRENT_LIST_DIR}/core/ext.c"',
        '  "${CMAKE_CURRENT_LIST_DIR}/kuaw_ext_init.c"',
        ...stagedExtSrcs.map(rel => `  "\${CMAKE_CURRENT_LIST_DIR}/${rel}"`),
        ...(needSqlite ? ['  "${SQLITE_ROOT}/sqlite3.c"'] : []),
        ...(needWamr ? ['  ${WAMR_SRCS}'] : []),
      ].join('\n')
    : '';

  const yogaUrl = `${HS}codeload.github.com/${LOCK.yoga.repo}/tar.gz/${LOCK.yoga.commit}`;
  const qjsUrl = `${HS}codeload.github.com/${LOCK.quickjs.repo}/tar.gz/${LOCK.quickjs.commit}`;
  const sqliteUrl = `${HS}www.sqlite.org/${SQLITE_LOCK.year}/sqlite-amalgamation-${SQLITE_LOCK.version}.zip`;
  const wamrUrl = `${HS}codeload.github.com/${WAMR_LOCK.repo}/tar.gz/${WAMR_LOCK.commit}`;

  putFile(
    cppDir,
    'CMakeLists.txt',
    `cmake_minimum_required(VERSION 3.22)
project(kuaw_android LANGUAGES C CXX ASM)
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
${needWamr ? `
if(EXISTS "\${KUAW_CACHE_SRC}/wamr/core/iwasm/include/wasm_export.h")
  set(WAMR_ROOT "\${KUAW_CACHE_SRC}/wamr")
else()
  FetchContent_Declare(kuaw_wamr URL "${wamrUrl}")
  FetchContent_MakeAvailable(kuaw_wamr)
  set(WAMR_ROOT "\${kuaw_wamr_SOURCE_DIR}")
endif()
file(GLOB WAMR_EMS_SRCS "\${WAMR_ROOT}/core/shared/mem-alloc/ems/*.c")
file(GLOB WAMR_UTIL_SRCS "\${WAMR_ROOT}/core/shared/utils/*.c")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
  set(WAMR_ARCH_SRCS
    "\${WAMR_ROOT}/core/iwasm/aot/arch/aot_reloc_aarch64.c"
    "\${WAMR_ROOT}/core/iwasm/common/arch/invokeNative_aarch64.s"
  )
  set(WAMR_ARCH_DEFS BUILD_TARGET_AARCH64=1 BUILD_TARGET="AARCH64")
else()
  set(WAMR_ARCH_SRCS
    "\${WAMR_ROOT}/core/iwasm/aot/arch/aot_reloc_x86_64.c"
    "\${WAMR_ROOT}/core/iwasm/common/arch/invokeNative_em64.s"
  )
  set(WAMR_ARCH_DEFS BUILD_TARGET_X86_64=1 BUILD_TARGET="X86_64" WASM_DISABLE_WRITE_GS_BASE=1)
endif()
if(APPLE)
  set(WAMR_PLAT_DIR "darwin")
  set(WAMR_PLAT_DEFS BH_PLATFORM_DARWIN=1 WASM_HAVE_MREMAP=0)
  set(WAMR_PLAT_SRCS
    "\${WAMR_ROOT}/core/shared/platform/darwin/platform_init.c"
    "\${WAMR_ROOT}/core/shared/platform/common/memory/mremap.c"
    "\${CMAKE_CURRENT_LIST_DIR}/ext/wasm/wamr_apple_memmap.c"
  )
elseif(ANDROID)
  set(WAMR_PLAT_DIR "android")
  set(WAMR_PLAT_DEFS BH_PLATFORM_ANDROID=1 WASM_HAVE_MREMAP=1)
  set(WAMR_PLAT_SRCS
    "\${WAMR_ROOT}/core/shared/platform/android/platform_init.c"
    "\${WAMR_ROOT}/core/shared/platform/common/posix/posix_memmap.c"
  )
else()
  set(WAMR_PLAT_DIR "linux")
  set(WAMR_PLAT_DEFS BH_PLATFORM_LINUX=1 WASM_HAVE_MREMAP=1)
  set(WAMR_PLAT_SRCS
    "\${WAMR_ROOT}/core/shared/platform/linux/platform_init.c"
    "\${WAMR_ROOT}/core/shared/platform/common/posix/posix_memmap.c"
  )
endif()
set(WAMR_SRCS
  "\${WAMR_ROOT}/core/shared/mem-alloc/mem_alloc.c"
  \${WAMR_EMS_SRCS}
  \${WAMR_UTIL_SRCS}
  "\${WAMR_ROOT}/core/iwasm/libraries/libc-builtin/libc_builtin_wrapper.c"
  "\${WAMR_ROOT}/core/iwasm/common/wasm_blocking_op.c"
  "\${WAMR_ROOT}/core/iwasm/common/wasm_c_api.c"
  "\${WAMR_ROOT}/core/iwasm/common/wasm_exec_env.c"
  "\${WAMR_ROOT}/core/iwasm/common/wasm_loader_common.c"
  "\${WAMR_ROOT}/core/iwasm/common/wasm_memory.c"
  "\${WAMR_ROOT}/core/iwasm/common/wasm_native.c"
  "\${WAMR_ROOT}/core/iwasm/common/wasm_runtime_common.c"
  "\${WAMR_ROOT}/core/iwasm/common/wasm_shared_memory.c"
  "\${WAMR_ROOT}/core/iwasm/interpreter/wasm_loader.c"
  "\${WAMR_ROOT}/core/iwasm/interpreter/wasm_runtime.c"
  "\${WAMR_ROOT}/core/iwasm/interpreter/wasm_interp_fast.c"
  "\${WAMR_ROOT}/core/iwasm/aot/aot_intrinsic.c"
  "\${WAMR_ROOT}/core/iwasm/aot/aot_loader.c"
  "\${WAMR_ROOT}/core/iwasm/aot/aot_runtime.c"
  "\${WAMR_ROOT}/core/shared/platform/common/posix/posix_blocking_op.c"
  "\${WAMR_ROOT}/core/shared/platform/common/posix/posix_malloc.c"
  "\${WAMR_ROOT}/core/shared/platform/common/posix/posix_sleep.c"
  "\${WAMR_ROOT}/core/shared/platform/common/posix/posix_thread.c"
  "\${WAMR_ROOT}/core/shared/platform/common/posix/posix_time.c"
  \${WAMR_PLAT_SRCS}
  \${WAMR_ARCH_SRCS}
)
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
  "\${CMAKE_CURRENT_LIST_DIR}/js/js_host.c"
  "\${CMAKE_CURRENT_LIST_DIR}/js/js_qjs.c"
  "\${CMAKE_CURRENT_LIST_DIR}/platform/android/android_jni.c"
${extSrcLines ? `${extSrcLines}\n` : ''}  \${YOGA_SRCS}
  \${QJS_SRCS}
)

target_include_directories(kuaw PRIVATE
  "\${CMAKE_CURRENT_LIST_DIR}/include"
  "\${CMAKE_CURRENT_LIST_DIR}/js"
  "\${CMAKE_CURRENT_LIST_DIR}/platform/android"
  "\${YOGA_ROOT}"
  "\${QJS_ROOT}"${needSqlite ? '\n  "${SQLITE_ROOT}"' : ''}${needWamr ? '\n  "${WAMR_ROOT}/core"\n  "${WAMR_ROOT}/core/iwasm/include"\n  "${WAMR_ROOT}/core/iwasm/common"\n  "${WAMR_ROOT}/core/iwasm/interpreter"\n  "${WAMR_ROOT}/core/iwasm/aot"\n  "${WAMR_ROOT}/core/iwasm/libraries/libc-builtin"\n  "${WAMR_ROOT}/core/shared/include"\n  "${WAMR_ROOT}/core/shared/platform/include"\n  "${WAMR_ROOT}/core/shared/mem-alloc"\n  "${WAMR_ROOT}/core/shared/utils"\n  "${WAMR_ROOT}/core/shared/platform/${WAMR_PLAT_DIR}"' : ''}
)

target_compile_definitions(kuaw PRIVATE
  _GNU_SOURCE
  NDEBUG
  KUAW_MOBILE_HOST=1
  KUAW_BUNDLE="\${CMAKE_CURRENT_LIST_DIR}/kuaw_bundle.h"
  KUAW_CONFIG="\${CMAKE_CURRENT_LIST_DIR}/kuaw_config.h"${resolvedExts.length > 0 ? '\n  KUAW_WITH_EXT=1\n  KUAW_HAS_COMPILED_EXTS=1' : ''}${needSqlite ? '\n  SQLITE_THREADSAFE=2\n  SQLITE_ENABLE_FTS5=1\n  SQLITE_ENABLE_JSON1=1' : ''}${needWamr ? '\n  BH_MALLOC=wasm_runtime_malloc\n  BH_FREE=wasm_runtime_free\n  WASM_ENABLE_INTERP=1\n  WASM_ENABLE_FAST_INTERP=1\n  WASM_ENABLE_AOT=1\n  WASM_ENABLE_QUICK_AOT_ENTRY=1\n  WASM_ENABLE_AOT_INTRINSICS=1\n  WASM_ENABLE_BULK_MEMORY=1\n  WASM_ENABLE_REF_TYPES=1\n  WASM_ENABLE_LIBC_BUILTIN=1\n  WASM_DISABLE_HW_BOUND_CHECK=1\n  WASM_DISABLE_STACK_HW_BOUND_CHECK=1\n  WASM_ENABLE_MULTI_MODULE=1\n  WASM_ENABLE_SHARED_MEMORY=0\n  WASM_ENABLE_SHRUNK_MEMORY=0\n  ${WAMR_PLAT_DEFS}\n  ${WAMR_ARCH_DEFS}' : ''}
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

export async function ejectAndroid(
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
  for (const f of ['KuawView.kt', 'KuawPlugins.kt']) putFile(andDir, `app/src/main/java/dev/kuaw/${f}`, readFileSync(join(ROOT, 'native/platform/android', f)));

  let nativeReady = false;
  const notes: string[] = [];
  try {
    const so = await resolveAndroidSo(m, tmp, opts.prebuiltAndroid);
    putFile(andDir, 'app/src/main/jniLibs/arm64-v8a/libkuaw.so', so, 0o755);
    nativeReady = true;
  } catch (e) {
    if (!(e instanceof NoToolchain)) throw e;
    notes.push('这台机器上没找到 Android NDK：已同步内置 app/src/main/cpp/CMakeLists.txt（16KB 页对齐），用 Android Studio 打开或由 Gradle 自动拉起 NDK 即可直接编译。');
  }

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
    const detectedSdk = detectAndroidSdkDir();
    if (detectedSdk && !existsSync(join(andDir, 'local.properties'))) {
      putFile(
        andDir,
        'local.properties',
        `# 由 kuaw eject 自动探测本机 Android SDK 生成（已在 .gitignore 忽略，切勿提交版本库）\nsdk.dir=${escapeJavaPropertiesPath(detectedSdk)}\n`,
      );
    }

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
      `# JNI C 微内核与 WebView @JavascriptInterface 桥按方法名反射回调，R8 混淆改名或剥离注解会导致崩溃或消息桥断路\n-keepattributes JavascriptInterface,*Annotation*\n-keep class dev.kuaw.** { *; }\n-keepclassmembers class dev.kuaw.** {\n  @android.webkit.JavascriptInterface <methods>;\n}\n`,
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
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.view.KeyEvent
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher
import dev.kuaw.KuawPlugins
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

  // 结果先给 Kotlin 插件认领，它们没要的再往下传
  @Suppress("OVERRIDE_DEPRECATION", "DEPRECATION")
  override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
    if (!KuawPlugins.onActivityResult(requestCode, resultCode, data)) super.onActivityResult(requestCode, resultCode, data)
  }

  override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
    if (!KuawPlugins.onPermissionsResult(requestCode)) super.onRequestPermissionsResult(requestCode, permissions, grantResults)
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

  notes.push(...applyAndroidConfig(m, andDir, versionCode));
  const note = notes.length > 0 ? notes.join(' ') : undefined;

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

export const androidEjectStrategy: MobileEjectStrategy = {
  target: 'android',
  run: (m, outRoot, workDir, opts) => ejectAndroid(m, outRoot, workDir, opts),
};
