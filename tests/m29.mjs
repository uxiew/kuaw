// M29（新规划阶段 1 + 阶段 2）全链路验收门禁：
// 1. 双档预编译基底（10 MB 甜点标准档 kuaw-stub-std-* ~2.0 MB vs --slim 极简裸核档 kuaw-stub-* ~1.1 MB）：
//    严格校验三端双档空壳体积红线、零非系统库依赖、零路径泄漏及 --slim 防膨胀护栏；
// 2. kuaw plugin-init 五语言脚手架（rust / go / cpp / zig / c）：
//    核验自包含 kuaw_ext.h、kuawPlugin 清单、五端交叉构建脚本及生成 TS 包装层的 vue-tsc 严格零错误检查；
// 3. 多语言真编译与跨平台架构校验：
//    现场用 Zig 0.17 与 Clang/Zig C++20 编译 zig_hash、cpp_cipher 五大桌面平台（darwin-arm64/x64、win32-x64、linux-x64/arm64）动态库，
//    并验证 optionalDependencies 平台子包模式及错配架构（把 PE DLL / Linux ELF 塞入 macOS）严密拦截；
// 4. 零编译器前端应用沙箱（PATH 仅含 node）端到端闭环：
//    - kuaw pack 秒级封包 macOS / Windows / Linux 单文件（内嵌 KUAWEXT1 + SHA-256 多语言动态插件，< 10.0 MB）；
//    - 无参运行 ASan+UBSan 无头单文件与真实 AppKit GUI 单文件：流式 SHA-256 校验解压、64 KB ArrayBuffer 零拷贝往返、
//      host->emit_event 异步事件投递、SQLite FTS5 并发共存、缓存动态库被篡改时的自动自愈重提取、LIFO on_cleanup 先于 dlclose；
//    - kuaw dev 通过 KUAW_EXT_LIBS 零重编译动态挂载 node_modules 插件；
//    - kuaw release 零编译器生成签名 macOS Universal .app（Contents/PlugIns/ + kuaw-plugins.manifest 真机启动验证）、Windows .exe/.zip 与 Linux .deb/.tar.gz。
import { spawn, spawnSync } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import {
  cpSync,
  existsSync,
  mkdirSync,
  readdirSync,
  readFileSync,
  rmSync,
  statSync,
  symlinkSync,
  writeFileSync,
} from 'node:fs';
import { basename, join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { audit, auditPe, buildNative } from '../native/scripts/build-native.mjs';
import { aliasPlugin, baseOptions, esbuild, vuePlugin } from '../packages/cli/src/compiler.ts';
import { ensureStub, packApp, STANDARD_LIMIT_MB } from '../packages/cli/src/packer.ts';
import { discoverPlugins, formatPluginEnvSpecs, validatePluginBinary } from '../packages/cli/src/plugins.ts';
import { modulesDir } from '../packages/cli/src/workspace.ts';
import { BUILD_DIR, check, drive, finish, launch, note, ROOT, TMP } from './lib.mjs';

const W = join(TMP, `m29-${process.pid}`);
const cli = join(ROOT, 'packages/cli/bin/kuaw.mjs');
rmSync(W, { recursive: true, force: true });
mkdirSync(W, { recursive: true });

const zigEnv = {
  ...process.env,
  ZIG_GLOBAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache'),
  ZIG_LOCAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache'),
};

// ============================================================================
// 1. 阶段 1：三平台双档预编译基底（极简裸核档 vs 默认标准档）体积与依赖审计
// ============================================================================
const hlStd = join(BUILD_DIR, 'bin', `m29-hl-std-${process.pid}`);
const hlStdSan = join(BUILD_DIR, 'bin', `m29-hl-std-asan-${process.pid}`);
const [
  slimMacArm,
  slimWinX64,
  slimLinX64,
  stdMacArm,
  stdMacX64,
  stdWinX64,
  stdLinX64,
] = await Promise.all([
  ensureStub('macos', undefined, () => {}, 'arm64', 'slim'),
  ensureStub('windows', undefined, () => {}, 'x64', 'slim'),
  ensureStub('linux', undefined, () => {}, 'x64', 'slim'),
  ensureStub('macos', undefined, () => {}, 'arm64', 'std'),
  ensureStub('macos', undefined, () => {}, 'x64', 'std'),
  ensureStub('windows', undefined, () => {}, 'x64', 'std'),
  ensureStub('linux', undefined, () => {}, 'x64', 'std'),
  buildNative({
    target: 'macos',
    kind: 'headless',
    exts: ['sqlite', 'keychain', 'webview'],
    dynamicExt: true,
    out: hlStd,
  }),
  buildNative({
    target: 'macos',
    kind: 'headless',
    sanitize: true,
    exts: ['sqlite', 'keychain', 'webview'],
    dynamicExt: true,
    out: hlStdSan,
  }),
]);

const aSlimMac = audit(slimMacArm);
const aSlimWin = audit(slimWinX64);
const aSlimLin = audit(slimLinX64);
const aStdMac = audit(stdMacArm);
const aStdMacX64 = audit(stdMacX64);
const aStdWin = audit(stdWinX64);
const aStdLin = audit(stdLinX64);

note(
  `双档预编译基底实测：Slim [mac ${(aSlimMac.bytes / 1048576).toFixed(2)} MB / win ${(aSlimWin.bytes / 1048576).toFixed(2)} MB / linux ${(aSlimLin.bytes / 1048576).toFixed(2)} MB]；` +
  `Standard [mac-arm64 ${(aStdMac.bytes / 1048576).toFixed(2)} MB / mac-x64 ${(aStdMacX64.bytes / 1048576).toFixed(2)} MB / win-x64 ${(aStdWin.bytes / 1048576).toFixed(2)} MB / linux-x64 ${(aStdLin.bytes / 1048576).toFixed(2)} MB]`,
);

check(
  '极简裸核档（kuaw-stub-*）：macOS/Linux < 1.2 MB、Windows < 1.5 MB，0 非系统库依赖、0 路径泄漏',
  aSlimMac.bytes < 1.2 * 1048576 && aSlimMac.bad.length === 0 && !aSlimMac.leak &&
  aSlimWin.bytes < 1.5 * 1048576 && aSlimWin.x64 && aSlimWin.gui && aSlimWin.bad.length === 0 && !aSlimWin.leak &&
  aSlimLin.bytes < 1.2 * 1048576 && aSlimLin.bad.length === 0 && !aSlimLin.leak,
  { aSlimMac, aSlimWin, aSlimLin },
);

check(
  '默认标准档（kuaw-stub-std-*，含 sqlite+keychain+webview+K_SURFACE+动态加载器）：三端均 ~2.0-2.3 MB（远低于 10 MB 甜点上限），0 非系统库依赖、0 路径泄漏',
  [aStdMac, aStdMacX64, aStdWin, aStdLin].every(
    a => a.bytes > 1.5 * 1048576 && a.bytes < 3.2 * 1048576 && a.bytes < STANDARD_LIMIT_MB * 1048576 && a.bad.length === 0 && !a.leak,
  ) && aStdWin.x64 && aStdWin.gui,
  { aStdMac, aStdMacX64, aStdWin, aStdLin },
);

// ============================================================================
// 2. 阶段 2：kuaw plugin-init 五语言脚手架、自包含 ABI 头文件与 TS 严格类型检查
// ============================================================================
const headerRef = readFileSync(join(ROOT, 'native/include/kuaw_ext.h'), 'utf8');
const scafRoot = join(W, 'scaffolds');
mkdirSync(scafRoot, { recursive: true });

const LANG_SPECS = [
  ['rust', 'rust_demo', 'Cargo.toml', 'src/lib.rs'],
  ['go', 'go_demo', 'go.mod', 'plugin.go'],
  ['cpp', 'cpp_cipher', 'scripts/build.mjs', 'native/plugin.cpp'],
  ['zig', 'zig_hash', 'scripts/build.mjs', 'native/plugin.zig'],
  ['c', 'c_probe', 'scripts/build.mjs', 'native/plugin.c'],
];

const scafResults = [];
for (const [lang, id, f1, f2] of LANG_SPECS) {
  const dir = join(scafRoot, id);
  const r = spawnSync(process.execPath, [cli, 'plugin-init', dir, '--lang', lang, '--name', id], {
    cwd: ROOT,
    encoding: 'utf8',
  });
  const pkgFile = join(dir, 'package.json');
  const pkg = existsSync(pkgFile) ? JSON.parse(readFileSync(pkgFile, 'utf8')) : null;
  const sameHeader = existsSync(join(dir, 'include/kuaw_ext.h')) && readFileSync(join(dir, 'include/kuaw_ext.h'), 'utf8') === headerRef;
  scafResults.push({
    lang,
    ok:
      r.status === 0 &&
      sameHeader &&
      existsSync(join(dir, f1)) &&
      existsSync(join(dir, f2)) &&
      existsSync(join(dir, 'src/index.ts')) &&
      existsSync(join(dir, '.github/workflows/publish.yml')) &&
      pkg?.type === 'module' &&
      pkg?.kuawPlugin?.name === id &&
      pkg?.kuawPlugin?.abi === 1 &&
      pkg?.kuawPlugin?.entry === 'kuaw_ext_entry' &&
      Object.keys(pkg?.kuawPlugin?.platforms ?? {}).length === 5,
    out: `${r.stdout}${r.stderr}`.trim(),
  });
}

const badLang = spawnSync(process.execPath, [cli, 'plugin-init', join(scafRoot, 'bad'), '--lang', 'python'], { cwd: ROOT, encoding: 'utf8' });
const nonEmptyGuard = spawnSync(process.execPath, [cli, 'plugin-init', join(scafRoot, 'rust_demo'), '--lang', 'rust'], { cwd: ROOT, encoding: 'utf8' });

check(
  'kuaw plugin-init 覆盖 rust / go / cpp / zig / c 五种语言脚手架：自包含 kuaw_ext.h 一字不差、kuawPlugin 五端映射齐全，非法语言与非空目录严密拦截',
  scafResults.every(x => x.ok) && badLang.status !== 0 && nonEmptyGuard.status !== 0,
  { scafResults, badLang: badLang.stderr, nonEmptyGuard: nonEmptyGuard.stderr },
);

{
  // 对脚手架生成的 src/index.ts 执行真实 vue-tsc 严格检查（0 错误）
  const zigPluginDir = join(scafRoot, 'zig_hash');
  mkdirSync(join(zigPluginDir, 'node_modules/@kuaw'), { recursive: true });
  symlinkSync(join(ROOT, 'packages/vue'), join(zigPluginDir, 'node_modules/@kuaw/vue'));
  symlinkSync(join(ROOT, 'packages/runtime'), join(zigPluginDir, 'node_modules/@kuaw/runtime'));
  symlinkSync(join(modulesDir(), 'vue'), join(zigPluginDir, 'node_modules/vue'));
  if (existsSync(join(modulesDir(), '@types'))) {
    symlinkSync(join(modulesDir(), '@types'), join(zigPluginDir, 'node_modules/@types'));
  }
  const tscBin = join(modulesDir(), 'vue-tsc/bin/vue-tsc.js');
  const tc = spawnSync(process.execPath, [tscBin, '-p', zigPluginDir, '--noEmit', '--pretty', 'false'], {
    cwd: zigPluginDir,
    encoding: 'utf8',
  });
  check(
    'kuaw plugin-init 生成的强类型 ESM 前端包装 src/index.ts 通过 vue-tsc --strict 零错误校验',
    tc.status === 0,
    `${tc.stdout}${tc.stderr}`.trim(),
  );
}

// ============================================================================
// 3. 多语言真交叉编译（Zig 0.17 + C++20 五大平台动态库）与二进制架构纯 JS 校验
// ============================================================================
const zigPluginDir = join(scafRoot, 'zig_hash');
const cppPluginDir = join(scafRoot, 'cpp_cipher');
const cPluginDir = join(scafRoot, 'c_probe');

const [bZig, bCpp, bC] = [zigPluginDir, cppPluginDir, cPluginDir].map(dir =>
  spawnSync(process.execPath, ['scripts/build.mjs', '--all'], {
    cwd: dir,
    env: zigEnv,
    encoding: 'utf8',
  }),
);

const PLAT_MATRIX = [
  ['darwin-arm64', 'macos', 'arm64', 'lib'],
  ['darwin-x64', 'macos', 'x64', 'lib'],
  ['win32-x64', 'windows', 'x64', ''],
  ['linux-x64', 'linux', 'x64', 'lib'],
  ['linux-arm64', 'linux', 'arm64', 'lib'],
];

const matrixErrors = [];
for (const [dir, id] of [[zigPluginDir, 'zig_hash'], [cppPluginDir, 'cpp_cipher'], [cPluginDir, 'c_probe']]) {
  for (const [key, target, arch, prefix] of PLAT_MATRIX) {
    const ext = target === 'macos' ? '.dylib' : target === 'windows' ? '.dll' : '.so';
    const f = join(dir, 'prebuilds', key, `${prefix}${id}${ext}`);
    if (!existsSync(f)) {
      matrixErrors.push(`missing:${id}:${key}`);
      continue;
    }
    try {
      validatePluginBinary(readFileSync(f), `${id}:${key}`, target, arch);
    } catch (e) {
      matrixErrors.push(`${id}:${key}:${e.message}`);
    }
  }
}

let archMismatchCaught = false;
try {
  const winDll = readFileSync(join(zigPluginDir, 'prebuilds/win32-x64/zig_hash.dll'));
  validatePluginBinary(winDll, 'wrong-dll-on-mac', 'macos', 'arm64');
} catch {
  archMismatchCaught = true;
}
let cpuMismatchCaught = false;
try {
  const x64Dylib = readFileSync(join(zigPluginDir, 'prebuilds/darwin-x64/libzig_hash.dylib'));
  validatePluginBinary(x64Dylib, 'wrong-x64-on-arm64', 'macos', 'arm64');
} catch {
  cpuMismatchCaught = true;
}

check(
  'Zig 0.17、C++20 与 C11 插件单机交叉编译五大桌面平台（darwin-arm64/x64、win32-x64、linux-x64/arm64）全部通过 Mach-O/PE64/ELF64 纯 JS 架构校验，跨架构错配精准阻断',
  bZig.status === 0 && bCpp.status === 0 && bC.status === 0 && matrixErrors.length === 0 && archMismatchCaught && cpuMismatchCaught,
  {
    zigOut: `${bZig.stdout}${bZig.stderr}`.slice(-400),
    cppOut: `${bCpp.stdout}${bCpp.stderr}`.slice(-400),
    matrixErrors,
    archMismatchCaught,
    cpuMismatchCaught,
  },
);

// ============================================================================
// 4. 零编译器前端工作台应用（同时安装单包 prebuilds 与 optionalDependencies 平台子包模式）
// ============================================================================
const bareBin = join(W, 'bare-bin');
const signBin = join(W, 'sign-bin');
const stubMirror = join(W, 'stub-mirror');
const stubCache = join(W, 'stub-cache');
for (const d of [bareBin, signBin, stubMirror, stubCache]) mkdirSync(d, { recursive: true });
symlinkSync(process.execPath, join(bareBin, 'node'));
symlinkSync(process.execPath, join(signBin, 'node'));
if (existsSync('/usr/bin/codesign')) symlinkSync('/usr/bin/codesign', join(signBin, 'codesign'));

for (const f of [slimMacArm, slimWinX64, slimLinX64, stdMacArm, stdMacX64, stdWinX64, stdLinX64]) {
  cpSync(f, join(stubMirror, basename(f)));
}

const bareEnv = {
  HOME: process.env.HOME,
  PATH: bareBin,
  KUAW_BUILD_DIR: join(W, 'app-build'),
  KUAW_STUB_DIR: stubCache,
  KUAW_STUB_URL: pathToFileURL(stubMirror).href,
};

for (const tool of ['clang', 'clang++', 'zig', 'cargo', 'go', 'codesign']) {
  const probe = spawnSync(tool, ['--version'], { env: bareEnv });
  check(`零编译器前端沙箱 PATH 已彻底屏蔽 ${tool}`, probe.error?.code === 'ENOENT', probe.error?.code ?? probe.status);
}

const appDir = join(W, 'polyglot-workbench');
const guiProofFile = join(W, 'gui-polyglot-proof.json');
mkdirSync(join(appDir, 'src'), { recursive: true });
writeFileSync(
  join(appDir, 'package.json'),
  JSON.stringify(
    {
      name: 'polyglot-workbench',
      version: '1.0.0',
      type: 'module',
      description: 'Polyglot Plugin Workbench',
      author: 'Kuaw Team <team@example.com>',
      kuaw: {
        title: 'Polyglot Workbench',
        appId: 'dev.kuaw.polyglot',
        width: 720,
        height: 480,
        extensions: ['sqlite', 'keychain', 'webview'],
      },
      dependencies: {
        '@kuaw/vue': 'workspace:*',
        vue: '3.5.48',
        'kuaw-plugin-zig-hash': '0.1.0',
        'kuaw-plugin-cpp-cipher': '0.1.0',
      },
      optionalDependencies: {
        '@demo/c-probe': '0.1.0',
      },
    },
    null,
    2,
  ),
);

// 安装 node_modules：
// 1) @kuaw/vue + @kuaw/runtime + vue
// 2) kuaw-plugin-zig-hash 与 kuaw-plugin-cpp-cipher（单包 prebuilds/<platform>/ 模式）
// 3) @demo/c-probe + @demo/c-probe-<plat>（esbuild 风格 optionalDependencies 平台子包模式）
const nm = join(appDir, 'node_modules');
mkdirSync(join(nm, '@kuaw'), { recursive: true });
symlinkSync(join(ROOT, 'packages/vue'), join(nm, '@kuaw/vue'));
symlinkSync(join(ROOT, 'packages/runtime'), join(nm, '@kuaw/runtime'));
symlinkSync(join(modulesDir(), 'vue'), join(nm, 'vue'));

for (const [srcDir, pkgName] of [
  [zigPluginDir, 'kuaw-plugin-zig-hash'],
  [cppPluginDir, 'kuaw-plugin-cpp-cipher'],
]) {
  const dst = join(nm, pkgName);
  mkdirSync(dst, { recursive: true });
  cpSync(join(srcDir, 'package.json'), join(dst, 'package.json'));
  cpSync(join(srcDir, 'src'), join(dst, 'src'), { recursive: true });
  cpSync(join(srcDir, 'prebuilds'), join(dst, 'prebuilds'), { recursive: true });
}

mkdirSync(join(nm, '@demo/c-probe/src'), { recursive: true });
cpSync(join(cPluginDir, 'src/index.ts'), join(nm, '@demo/c-probe/src/index.ts'));
const subPlatforms = {};
for (const [key, target, , prefix] of PLAT_MATRIX) {
  const ext = target === 'macos' ? '.dylib' : target === 'windows' ? '.dll' : '.so';
  const subName = `@demo/c-probe-${key}`;
  subPlatforms[key] = subName;
  const subDir = join(nm, ...subName.split('/'));
  mkdirSync(subDir, { recursive: true });
  const binName = `${prefix}c_probe${ext}`;
  cpSync(join(cPluginDir, 'prebuilds', key, binName), join(subDir, binName));
  writeFileSync(
    join(subDir, 'package.json'),
    JSON.stringify({ name: subName, version: '0.1.0', main: `./${binName}` }, null, 2),
  );
}
writeFileSync(
  join(nm, '@demo/c-probe/package.json'),
  JSON.stringify(
    {
      name: '@demo/c-probe',
      version: '0.1.0',
      type: 'module',
      exports: { '.': './src/index.ts' },
      kuawPlugin: {
        name: 'c_probe',
        abi: 1,
        entry: 'kuaw_ext_entry',
        platforms: subPlatforms,
      },
      optionalDependencies: Object.fromEntries(Object.values(subPlatforms).map(n => [n, '0.1.0'])),
    },
    null,
    2,
  ),
);

writeFileSync(
  join(appDir, 'src/main.ts'),
  [
    "import { h, onMounted, ref } from 'vue';",
    "import { createApp, fs, hasExtension, listExtensionsAsync, openDatabase, os, sqliteVersion, Text, View, webview } from '@kuaw/vue';",
    "import * as zigHash from 'kuaw-plugin-zig-hash';",
    "import * as cppCipher from 'kuaw-plugin-cpp-cipher';",
    "import * as cProbe from '@demo/c-probe';",
    `const defaultProof = ${JSON.stringify(guiProofFile)};`,
    'const App = {',
    '  setup() {',
    "    const summary = ref('BOOT');",
    '    onMounted(async () => {',
    '      try {',
    '        const events: string[] = [];',
    '        const off1 = zigHash.onTransformed(e => events.push(`zig:${e.bytes}:${e.key}`));',
    '        const off2 = cppCipher.onTransformed(e => events.push(`cpp:${e.bytes}:${e.key}`));',
    '        const p1 = await zigHash.ping("fe");',
    '        const p2 = await cppCipher.ping("native");',
    '        const p3 = await cProbe.ping("subpkg");',
    '        const raw = new Uint8Array(65536);',
    '        for (let i = 0; i < raw.length; i++) raw[i] = (i * 131 + 17) & 0xff;',
    '        const mid = await zigHash.xorTransform(raw, 0x5a);',
    '        const mid2 = await cppCipher.xorTransform(mid, 0xa5);',
    '        const back = await zigHash.xorTransform(mid2, 0xff);',
    '        let match = back.length === raw.length && mid[0] === (raw[0]! ^ 0x5a);',
    '        for (let i = 0; match && i < raw.length; i++) if (back[i] !== raw[i]) match = false;',
    '        const db = await openDatabase(":memory:");',
    '        await db.exec("CREATE VIRTUAL TABLE notes USING fts5(body); INSERT INTO notes VALUES (\'polyglot zig cpp c sqlite\');");',
    '        const rows = await db.query<{ body: string }>("SELECT body FROM notes WHERE notes MATCH \'polyglot\'");',
    '        await db.close();',
    '        const exts = await listExtensionsAsync();',
    '        const dynCount = exts.filter(e => e.dynamic).length;',
    '        const hasKc = hasExtension("keychain") || exts.some(e => e.name === "keychain");',
    '        let sqlVer = exts.find(e => e.name === "sqlite")?.version || "pipe"; try { sqlVer = sqliteVersion() || sqlVer; } catch {}',
    '        await new Promise(r => setTimeout(r, 25));',
    '        off1(); off2();',
    '        let wvBackend = "pipe"; try { wvBackend = webview.info().backend; } catch {}',
    '        const ok = p1 === "pong:zig_hash:fe" && p2 === "pong:cpp_cipher:native" && p3 === "pong:c_probe:subpkg" && match && rows.length === 1 && hasKc && dynCount >= 3 && events.includes("zig:65536:90") && events.includes("cpp:65536:165");',
    '        summary.value = `POLYGLOT_OK:${ok}:dyn=${dynCount}:sql=${sqlVer}:wv=${wvBackend}:ev=${events.length}`;',
    '        const targetFile = os.env("M29_PROOF_FILE") || defaultProof;',
    '        fs.writeText(targetFile, JSON.stringify({ ok, p1, p2, p3, match, dynCount, events, sql: sqlVer }));',
    '      } catch (err) {',
    '        summary.value = `POLYGLOT_ERR:${String(err)}`;',
    '      }',
    '    });',
    "    return () => h(View, { class: 'p-12' }, () => [h(Text, null, () => summary.value)]);",
    '  },',
    '};',
    'createApp(App).mount();',
  ].join('\n'),
);

function runBarePack(args, extraEnv = {}) {
  const t0 = performance.now();
  const r = spawnSync(join(bareBin, 'node'), [cli, 'pack', ...args], {
    cwd: appDir,
    env: { ...bareEnv, ...extraEnv },
    encoding: 'utf8',
  });
  return { ok: r.status === 0, ms: Math.round(performance.now() - t0), out: `${r.stdout}${r.stderr}`.trim() };
}

// 4.1 --slim 严密阻断带扩展/动态插件项目；默认标准档零编译器直封三端单文件
const rSlimBlock = runBarePack(['.', '--slim', '--target', 'macos', '--out', join(W, 'should-not-exist')]);
const outMac = join(W, 'polyglot-macos-arm64');
const outWin = join(W, 'polyglot-windows-x64.exe');
const outLin = join(W, 'polyglot-linux-x64');
const rPackMac1 = runBarePack(['.', '--target', 'macos', '--arch', 'arm64', '--out', outMac]);
const rPackMacWarm = runBarePack(['.', '--target', 'macos', '--arch', 'arm64', '--out', outMac]);
const rPackWin = runBarePack(['.', '--target', 'windows', '--out', outWin]);
const rPackLin = runBarePack(['.', '--target', 'linux', '--arch', 'x64', '--out', outLin]);

const aPackMac = existsSync(outMac) ? audit(outMac) : null;
const aPackWin = existsSync(outWin) ? audit(outWin) : null;
const aPackLin = existsSync(outLin) ? audit(outLin) : null;
const csPackMac = existsSync(outMac) ? spawnSync('/usr/bin/codesign', ['-vvv', '--strict', outMac], { encoding: 'utf8' }) : { status: 1 };

note(
  `零编译器三端多语言插件单文件封包：热封包 ${rPackMacWarm.ms} ms，macOS ${(aPackMac ? aPackMac.bytes / 1048576 : 0).toFixed(2)} MB，` +
  `Windows ${(aPackWin ? aPackWin.bytes / 1048576 : 0).toFixed(2)} MB，Linux ${(aPackLin ? aPackLin.bytes / 1048576 : 0).toFixed(2)} MB`,
);

check(
  '零编译器前端沙箱 kuaw pack：--slim 严密拦截动态插件，默认标准档内嵌 3 个跨语言插件秒级封包三端单文件（均 < 10.0 MB、0 非系统依赖、通过 Apple codesign --strict）',
  !rSlimBlock.ok &&
  rPackMac1.ok && rPackMacWarm.ok && rPackMacWarm.ms < 2000 &&
  rPackWin.ok && rPackLin.ok &&
  csPackMac.status === 0 &&
  [aPackMac, aPackWin, aPackLin].every(a => !!a && a.bytes < STANDARD_LIMIT_MB * 1048576 && a.bytes < 5.0 * 1048576 && a.bad.length === 0 && !a.leak),
  { slimOut: rSlimBlock.out, macOut: rPackMac1.out, winOut: rPackWin.out, linOut: rPackLin.out, cs: `${csPackMac.stdout}${csPackMac.stderr}` },
);

// 4.1b 已内嵌 KUAWEXT1 动态插件的单文件幂等重封包验证（字节数零累积膨胀且重签合法）
{
  const outMacRepack = join(W, 'polyglot-macos-repack');
  const outWinRepack = join(W, 'polyglot-windows-repack.exe');
  const rrMac = runBarePack(['.', '--target', 'macos', '--arch', 'arm64', '--stub', outMac, '--out', outMacRepack]);
  const rrWin = runBarePack(['.', '--target', 'windows', '--stub', outWin, '--out', outWinRepack]);
  const csRepack = existsSync(outMacRepack) ? spawnSync('/usr/bin/codesign', ['-vvv', '--strict', outMacRepack], { encoding: 'utf8' }) : { status: 1 };
  check(
    '对已内嵌 KUAWEXT1 多语言插件的单文件再次执行 kuaw pack --stub 保持严格幂等（字节数零膨胀且 Apple codesign --strict 通过）',
    rrMac.ok && rrWin.ok && csRepack.status === 0 && audit(outMacRepack).bytes === aPackMac.bytes && audit(outWinRepack).bytes === aPackWin.bytes,
    { mac1: aPackMac?.bytes, mac2: existsSync(outMacRepack) && audit(outMacRepack).bytes, win1: aPackWin?.bytes, win2: existsSync(outWinRepack) && audit(outWinRepack).bytes },
  );
}

// 4.2 错配架构插件包在 kuaw pack 期即被纯 JS 拦截
{
  const brokenApp = join(W, 'broken-arch-app');
  mkdirSync(join(brokenApp, 'src'), { recursive: true });
  mkdirSync(join(brokenApp, 'bad-plug'), { recursive: true });
  cpSync(join(zigPluginDir, 'prebuilds/win32-x64/zig_hash.dll'), join(brokenApp, 'bad-plug/libbad.dylib'));
  writeFileSync(
    join(brokenApp, 'bad-plug/package.json'),
    JSON.stringify({
      name: 'kuaw-plugin-bad',
      kuawPlugin: { name: 'bad', platforms: { 'darwin-arm64': './libbad.dylib' } },
    }),
  );
  writeFileSync(join(brokenApp, 'package.json'), JSON.stringify({ name: 'broken', type: 'module', kuaw: { plugins: ['./bad-plug'] } }));
  writeFileSync(join(brokenApp, 'src/main.ts'), 'console.log(1);\n');
  const rBadArch = spawnSync(join(bareBin, 'node'), [cli, 'pack', brokenApp, '--target', 'macos', '--arch', 'arm64', '--out', join(W, 'bad-out')], {
    env: bareEnv,
    encoding: 'utf8',
  });
  check(
    '把 Windows PE DLL 伪装成 darwin-arm64 .dylib 时，kuaw pack 纯 JS 二进制格式校验立即报错阻断',
    rBadArch.status !== 0 && `${rBadArch.stdout}${rBadArch.stderr}`.includes('Mach-O'),
    `${rBadArch.stdout}${rBadArch.stderr}`.trim(),
  );
}

// 4.3 无头单文件审计 + ASan+UBSan 无头单文件运行 + SHA-256 缓存解压 + 缓存动态库被篡改后的自动自愈重提取
const outHl = join(W, 'polyglot-hl');
const outHlSan = join(W, 'polyglot-hl-asan');
const rPackHl = runBarePack(['.', '--target', 'macos', '--arch', 'arm64', '--stub', hlStd, '--out', outHl]);
await packApp({ dir: appDir, target: 'macos', arch: 'arm64', stub: hlStdSan, out: outHlSan, skipAudit: true, quiet: true });
const dataDir = join(W, 'runtime-data');
mkdirSync(dataDir, { recursive: true });

async function runHeadlessPacked(proofPath) {
  const proc = spawn(outHlSan, [], {
    env: { ...process.env, KUAW_REPL: '1', KUAW_DATA_DIR: dataDir, M29_PROOF_FILE: proofPath },
    stdio: ['pipe', 'pipe', 'pipe'],
  });
  const h = drive(proc);
  await h.cmd('start');
  let txt = [];
  for (let i = 0; i < 80; i++) {
    txt = await h.text();
    if (txt.some(t => t.startsWith('POLYGLOT_'))) break;
    await h.cmd('wait 25');
  }
  await h.quit();
  return { txt, err: h.err };
}

const proofHl1 = join(W, 'hl-proof-1.json');
const run1 = rPackHl.ok ? await runHeadlessPacked(proofHl1) : { txt: [], err: rPackHl.out };
const extractedRoot = join(dataDir, 'dev.kuaw.polyglot', 'plugins');
const shaDirs = existsSync(extractedRoot) ? readdirSync(extractedRoot).filter(d => /^[0-9a-f]{64}$/.test(d)) : [];
const extractedDylibs = shaDirs.flatMap(d => readdirSync(join(extractedRoot, d)).map(f => join(extractedRoot, d, f)));

check(
  'ASan+UBSan 单文件无参启动：KUAWEXT1 流式 SHA-256 解压 3 个跨语言动态库、64 KB 零拷贝异或往返、异步事件、SQLite FTS5 全部通过且 LIFO 卸载 0 内存泄漏/越界',
  rPackHl.ok &&
  run1.err === '' &&
  extractedDylibs.length === 3 &&
  run1.txt.some(t => t.startsWith('POLYGLOT_OK:true:dyn=3:')) &&
  existsSync(proofHl1) &&
  JSON.parse(readFileSync(proofHl1, 'utf8')).ok === true,
  { rPackHl, run1, extractedDylibs },
);

// 故意篡改磁盘缓存目录中的第一个 .dylib（保留原文件大小但翻转末尾字节），验证二次启动时流式 SHA-256 检出损坏并原子重提取修复
if (extractedDylibs.length >= 1) {
  const victim = extractedDylibs[0];
  const orig = Buffer.from(readFileSync(victim));
  const corrupted = Buffer.from(orig);
  corrupted[corrupted.length - 1] ^= 0xff;
  writeFileSync(victim, corrupted);

  const proofHl2 = join(W, 'hl-proof-2.json');
  const run2 = await runHeadlessPacked(proofHl2);
  const healed = readFileSync(victim).equals(orig);
  check(
    '磁盘缓存中的动态插件 .dylib 被篡改时，下次启动流式 SHA-256 校验自动检出并原子覆盖重提取自愈',
    healed && run2.err === '' && run2.txt.some(t => t.startsWith('POLYGLOT_OK:true:dyn=3:')),
    { healed, run2 },
  );
}

// 4.4 生产级 AppKit GUI 单文件真机无参启动验证
{
  rmSync(guiProofFile, { force: true });
  const child = spawn(outMac, [], {
    env: { ...process.env, KUAW_HIDDEN: '1', KUAW_DATA_DIR: join(W, 'gui-data') },
    stdio: 'ignore',
  });
  const deadline = Date.now() + 8000;
  while (!existsSync(guiProofFile) && Date.now() < deadline) {
    await new Promise(r => setTimeout(r, 25));
  }
  child.kill('SIGTERM');
  await new Promise(r => (child.exitCode === null && child.signalCode === null ? child.once('exit', r) : r()));
  const guiRes = existsSync(guiProofFile) ? JSON.parse(readFileSync(guiProofFile, 'utf8')) : null;
  check(
    '生产级 AppKit GUI 单文件（kuaw-stub-std-macos-arm64 + KUAWEXT1）真机启动：QuickJS + Vue + Zig/C++/C 三动态插件 + SQLite 联合运行通过',
    guiRes?.ok === true && guiRes?.dynCount === 3,
    guiRes,
  );
}

// 4.5 kuaw dev 开发态（--child Node 跨进程管道 + KUAW_EXT_LIBS 零重编译自动挂载 node_modules 多语言插件）
{
  const devProof = join(W, 'dev-proof.json');
  const devEntry = join(W, 'dev-child-entry.ts');
  const devBundle = join(W, 'dev-child-bundle.mjs');
  writeFileSync(devEntry, `import '@kuaw/runtime/node-host';\nimport ${JSON.stringify(join(appDir, 'src/main.ts'))};\n`);
  const es = await esbuild();
  await es.build({
    ...baseOptions(false),
    platform: 'node',
    outfile: devBundle,
    absWorkingDir: appDir,
    entryPoints: [devEntry],
    plugins: [aliasPlugin(), vuePlugin(false)],
  });
  const discovered = discoverPlugins(appDir, 'macos', 'arm64');
  const h = launch(hlStdSan, ['--child', process.execPath, devBundle], {
    KUAW_EXT_LIBS: formatPluginEnvSpecs(discovered),
    KUAW_DATA_DIR: join(W, 'dev-data'),
    M29_PROOF_FILE: devProof,
  });
  await h.cmd('start');
  let devTxt = [];
  for (let i = 0; i < 80; i++) {
    devTxt = await h.text();
    if (devTxt.some(t => t.startsWith('POLYGLOT_'))) break;
    await h.cmd('wait 25');
  }
  const d = await h.cmd('dump');
  await h.quit();
  check(
    'kuaw dev 开发态（--child Node 管道）通过 KUAW_EXT_LIBS 零重编译自动挂载 node_modules 多语言插件，跨管道调用 64 KB 变换、事件订阅与 dynamic=true 元数据全通',
    discovered.length === 3 && devTxt.some(t => t.startsWith('POLYGLOT_OK:true:dyn=3:')) && d.rejects === 0 && h.err === '',
    { discovered: discovered.map(p => p.id), devTxt, rejects: d.rejects, err: h.err },
  );
}

// 4.6 kuaw release 零编译器三端正式安装包：macOS Universal .app（Contents/PlugIns/ 独立签名 + 真启动）、Windows .exe/.zip、Linux .deb/.tar.gz
{
  const relDir = join(W, 'release-out');
  const relEnv = { ...bareEnv, PATH: signBin }; // 仅开放 node + 系统 codesign，依然彻底无 clang / zig / cargo / go / hdiutil
  const rRelMac = spawnSync(join(signBin, 'node'), [cli, 'release', appDir, '--target', 'macos', '--arch', 'universal', '--out', join(relDir, 'mac')], {
    cwd: appDir,
    env: relEnv,
    encoding: 'utf8',
  });
  const rRelWin = spawnSync(join(bareBin, 'node'), [cli, 'release', appDir, '--target', 'windows', '--out', join(relDir, 'win')], {
    cwd: appDir,
    env: bareEnv,
    encoding: 'utf8',
  });
  const rRelLin = spawnSync(join(bareBin, 'node'), [cli, 'release', appDir, '--target', 'linux', '--arch', 'x64', '--out', join(relDir, 'linux')], {
    cwd: appDir,
    env: bareEnv,
    encoding: 'utf8',
  });

  const appBundle = join(relDir, 'mac', 'Polyglot Workbench.app');
  const plugDir = join(appBundle, 'Contents/PlugIns');
  const manifestPath = join(appBundle, 'Contents/Resources/kuaw-plugins.manifest');
  const manifestLines = existsSync(manifestPath) ? readFileSync(manifestPath, 'utf8').trim().split('\n') : [];
  const plugClean = !existsSync(join(plugDir, 'kuaw-plugins.manifest'));
  const bundleDylibs = existsSync(plugDir) ? readdirSync(plugDir).filter(f => f.endsWith('.dylib')) : [];
  const fatChecks = bundleDylibs.every(f => readFileSync(join(plugDir, f)).readUInt32BE(0) === 0xcafebabe);
  const csBundle = existsSync(appBundle)
    ? spawnSync('/usr/bin/codesign', ['--verify', '--deep', '--strict', appBundle], { encoding: 'utf8' })
    : { status: 1 };

  // 验证 .app 主程序未重复内嵌 KUAWEXT1（由 Contents/PlugIns/ 承载），并实际启动 Contents/MacOS/polyglot-workbench 验证自动加载
  const bundleExe = join(appBundle, 'Contents/MacOS/polyglot-workbench');
  const bundleExeHasExtOverlay = existsSync(bundleExe) && readFileSync(bundleExe).includes(Buffer.from('KUAWEXT1', 'latin1'));
  const bundleProof = join(W, 'bundle-proof.json');
  if (existsSync(bundleExe)) {
    const child = spawn(bundleExe, [], {
      env: { ...process.env, KUAW_HIDDEN: '1', KUAW_DATA_DIR: join(W, 'bundle-data'), M29_PROOF_FILE: bundleProof },
      stdio: 'ignore',
    });
    const deadline = Date.now() + 8000;
    while (!existsSync(bundleProof) && Date.now() < deadline) {
      await new Promise(r => setTimeout(r, 25));
    }
    child.kill('SIGTERM');
    await new Promise(r => (child.exitCode === null && child.signalCode === null ? child.once('exit', r) : r()));
  }
  const bundleRunRes = existsSync(bundleProof) ? JSON.parse(readFileSync(bundleProof, 'utf8')) : null;

  const winExe = join(relDir, 'win', 'polyglot-workbench-1.0.0-windows-x64.exe');
  const linDeb = join(relDir, 'linux', 'polyglot-workbench_1.0.0_amd64.deb');

  check(
    '零编译器 kuaw release：macOS Universal .app 将 3 个动态插件合成为通用二进制放入 Contents/PlugIns/ 并逐个重签（codesign --deep --strict 通过、主程序零重复内嵌且真机启动自动加载），Windows .exe 与 Linux .deb 全部内嵌 KUAWEXT1 产出通过',
    rRelMac.status === 0 &&
    rRelWin.status === 0 &&
    rRelLin.status === 0 &&
    bundleDylibs.length === 3 &&
    manifestLines.length === 3 &&
    plugClean &&
    fatChecks &&
    csBundle.status === 0 &&
    !bundleExeHasExtOverlay &&
    bundleRunRes?.ok === true &&
    bundleRunRes?.dynCount === 3 &&
    existsSync(winExe) &&
    !auditPe(winExe).bad.length &&
    readFileSync(winExe).includes(Buffer.from('KUAWEXT1', 'latin1')) &&
    existsSync(linDeb),
    {
      macOut: `${rRelMac.stdout}${rRelMac.stderr}`.slice(-500),
      winOut: `${rRelWin.stdout}${rRelWin.stderr}`.slice(-400),
      linOut: `${rRelLin.stdout}${rRelLin.stderr}`.slice(-400),
      bundleDylibs,
      manifestLines,
      fatChecks,
      cs: `${csBundle.stdout}${csBundle.stderr}`,
      bundleExeHasExtOverlay,
      bundleRunRes,
    },
  );
}

rmSync(W, { recursive: true, force: true });
rmSync(hlStd, { force: true });
rmSync(hlStdSan, { force: true });
void randomBytes;
void statSync;
void drive;
finish();
