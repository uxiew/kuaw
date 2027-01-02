import { spawnSync } from 'node:child_process';
import { existsSync, readdirSync, statSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { parseArgs } from 'node:util';
import { detectAndroidNdkDir } from './android/toolchain.ts';
import { build } from './build.ts';
import { explain } from './compiler.ts';
import { detectAndroidSdkDir, findAndroidBuildToolsDir } from './eject.ts';
import { stubDir as stubCacheDir, type PackTarget } from './packer.ts';
import { BUILD_DIR, CLI_VERSION, ensureDeps, IN_REPO, ROOT } from './workspace.ts';

const hostTarget = (): PackTarget => (process.platform === 'win32' ? 'windows' : process.platform === 'linux' ? 'linux' : 'macos');

const HELP = `用法：
  kuaw init <应用目录> [--title 标题] [--standalone]                                   一键生成纯 ESM + Vue 3 + .tsx 跨端起始项目（--standalone：脱离本仓库，用 npm 装依赖）
  kuaw plugin-init <插件目录> [--lang rust|go|cpp|zig|c|wasm] [--name 插件名]           生成基于 kuaw_ext_v1 多语言原生动态插件或跨五端 Wasm 算力包脚手架
  kuaw dev <应用目录> [--port 9229] [--ext sqlite,keychain,webview,wasm] [--plugin …]   开窗口、热更新、可断点（自动发现 node_modules 中的 kuawPlugin 动态插件）
  kuaw pack <应用目录> [--target macos|windows|linux] [--arch x64|arm64] [--slim] [--plugin …] [--stub 基底] [--out 文件]
                                                                                      零 C 编译器秒级单文件封包（默认标准基底 < 10 MB 内置常用扩展与动态插件；--slim 切回 < 1.2 MB 极简裸核）
  kuaw build <应用目录> [--target macos|windows|linux|ios|android] [--arch x64|arm64] [--js qjs|jsc|node] [--ext sqlite,keychain,webview,wasm|./plugin.c]
                                                                                      从 C 源码全量编译单文件或原生库（支持切换 JS 引擎与静态编入 C 扩展）
  kuaw release <应用目录> [--target macos|windows|linux|ios|android|all] [--arch x64|arm64|universal] [--slim] [--js …] [--ext …] [--plugin …] [--out <目录>]
                                                                                      出正式安装包：.app/.dmg（动态插件入 Contents/PlugIns/ 并签名）、.exe/.zip、.deb/.tar.gz、.xcframework、.aar
                                                                                      （iOS / Android 没有工具链时用 --prebuilt-ios、--prebuilt-android 给现成的库）
  kuaw eject [ios|android|all] <应用目录> [--target ios|android|all] [--js qjs|jsc] [--ext …] [--out <目录>] [--force] [--sync]
                                                                                      导出可独立上架的 Xcode（ios/）与 Android Studio/Gradle（android/）原生宿主壳工程
  kuaw apk <应用目录> [--install] [--run] [--device 序列号] [--ext …] [--out 文件]       出能直接装到手机上的签名 .apk（不用 Gradle；--run 装好并打开）
  kuaw update-keygen [--out <目录>]                                                    生成 @kuaw/updater 用的 Ed25519 私钥种子与客户端公钥
  kuaw update-sign --update-version <x.y.z> [--key <私钥>] [--base-url <URL>] [--app-id <id>] [--notes <说明>] [--out latest.json] <平台=文件|目录…>
                                                                                      为单文件程序生成带 Ed25519 域隔离签名的 latest.json 自更新清单
  kuaw npm-pack [--exts] [--platforms …] [--plugin …] [--out <目录>]                  把 @kuaw/*、create-kuaw（或 --exts 打 @kuaw-ext/* 及五平台子包）打成 npm 包（只在仓库里用）
  kuaw test [名字…]                                                                    跑全部门禁，或只跑几项（只在仓库里用）
  kuaw doctor                                                                          检查本机编译器、跨编译链与预编译基底缓存
产物和缓存都在 ${BUILD_DIR}（用 KUAW_BUILD_DIR 改）`;

function doctor() {
  const run = (c: string, a: string[]) => { const r = spawnSync(c, a, { encoding: 'utf8' }); return r.status === 0 ? (r.stdout || r.stderr).trim().split('\n')[0]! : null; };
  const rows: [string, boolean, string][] = [['Node ≥ 24', +process.versions.node.split('.')[0]! >= 24, process.version]];
  if (process.platform === 'darwin') {
    const c = run('clang', ['--version']);
    rows.push(['clang（编译 macOS / iOS 原生宿主）', !!c, c ?? '未安装，运行 xcode-select --install']);
  } else if (process.platform === 'linux') {
    const c = run('clang', ['--version']) ?? run('cc', ['--version']);
    rows.push(['clang / cc（编译 Linux 原生宿主）', !!c, c ?? '未安装（若仅用 kuaw pack 秒级封包可无需安装）']);
  }
  const z = run('zig', ['version']);
  rows.push(['zig（交叉编译 Windows / Linux x64 & arm64）', !!z?.startsWith('0.17'), z ?? '未安装，仅影响 kuaw build 跨系统交叉编译']);
  if (process.platform === 'darwin') {
    const iosSdk = run('xcrun', ['--sdk', 'iphoneos', '--show-sdk-path']);
    const simSdk = run('xcrun', ['--sdk', 'iphonesimulator', '--show-sdk-path']);
    rows.push([
      'Xcode iOS SDK（iphoneos / iphonesimulator）',
      !!iosSdk,
      iosSdk ? `${iosSdk}${simSdk ? '（含模拟器 SDK）' : ''}` : '未检测到完整 Xcode.app（kuaw eject ios 仍可导出壳工程）',
    ]);
  }
  const sdk = detectAndroidSdkDir(), ndk = detectAndroidNdkDir(sdk);
  const bt = findAndroidBuildToolsDir(sdk);
  rows.push([
    'Android SDK / build-tools / NDK',
    Boolean(sdk || (ndk && existsSync(ndk))),
    ndk && existsSync(ndk)
      ? `NDK=${ndk}${sdk ? `，SDK=${sdk}` : ''}${bt ? `，build-tools=${bt.split(/[/\\]/).at(-1)}` : ''}`
      : `${sdk ? `SDK=${sdk}${bt ? `（build-tools ${bt.split(/[/\\]/).at(-1)}）` : ''}，` : ''}没有 NDK（kuaw apk 会自动下载要用的部分；kuaw eject android 回退到内置 CMakeLists.txt）`,
  ]);
  const stubDir = stubCacheDir();
  const cachedStubs = existsSync(stubDir) ? readdirSync(stubDir).filter(f => f.startsWith('kuaw-stub-')).sort() : [];
  const mirror = process.env.KUAW_STUB_URL?.trim();
  rows.push([
    '预编译封包基底（标准档 kuaw-stub-std-* + 极简档 kuaw-stub-*）',
    cachedStubs.length > 0 || Boolean(mirror),
    cachedStubs.length > 0
      ? `${stubDir}（已就绪：${cachedStubs.join(', ')}）`
      : mirror
        ? `已配置远程镜像 KUAW_STUB_URL=${mirror}`
        : `尚未生成（首次 kuaw pack 时自动构建或经 KUAW_STUB_URL 拉取至 ${stubDir}）`,
  ]);
  rows.push(['依赖', true, ensureDeps()], ['构建目录', existsSync(BUILD_DIR), BUILD_DIR]);
  for (const [n, ok, d] of rows) console.log(`${ok ? '✓' : '✗'} ${n}：${d}`);
}

export async function main(argv: string[]) {
  const { values: v, positionals: [cmd, ...rest] } = parseArgs({
    args: argv,
    allowPositionals: true,
    options: {
      port: { type: 'string' },
      target: { type: 'string' },
      arch: { type: 'string' },
      out: { type: 'string' },
      stub: { type: 'string' },
      slim: { type: 'boolean' },
      js: { type: 'string' },
      host: { type: 'string' },
      title: { type: 'string' },
      name: { type: 'string' },
      lang: { type: 'string' },
      standalone: { type: 'boolean' },
      force: { type: 'boolean' },
      sync: { type: 'boolean' },
      install: { type: 'boolean' },
      run: { type: 'boolean' },
      device: { type: 'string' },
      'prebuilt-ios': { type: 'string' },
      'prebuilt-android': { type: 'string' },
      'update-version': { type: 'string' },
      'base-url': { type: 'string' },
      'app-id': { type: 'string' },
      notes: { type: 'string' },
      date: { type: 'string' },
      key: { type: 'string' },
      exts: { type: 'boolean' },
      platforms: { type: 'string' },
      ext: { type: 'string', multiple: true },
      plugin: { type: 'string', multiple: true },
      version: { type: 'boolean', short: 'v' },
      help: { type: 'boolean', short: 'h' },
    },
  });
  if (v.version) return console.log(CLI_VERSION);
  if (v.help || !cmd) return console.log(HELP);
  if (cmd === 'doctor') return doctor();
  if (cmd === 'update-keygen') {
    (await import('./update-sign.ts')).runUpdateKeygenCli(v.out ?? rest[0]);
    return;
  }
  if (cmd === 'update-sign') {
    const ver = v['update-version'];
    if (!ver || !rest.length) {
      throw Error('用法：kuaw update-sign --update-version <x.y.z> [--key <私钥文件>] [--base-url <URL>] [--app-id <id>] [--notes <说明>] [--out latest.json] <平台=文件|目录…>');
    }
    const outFile = v.out ?? 'latest.json';
    const res = (await import('./update-sign.ts')).buildSignedUpdateManifest({
      version: ver,
      privateKey: v.key ?? process.env.KUAW_UPDATE_PRIVKEY ?? '',
      inputs: rest,
      baseUrl: v['base-url'],
      appId: v['app-id'],
      notes: v.notes,
      pubDate: v.date,
      outFile,
    });
    console.log(`已签名生成 ${outFile}（版本 ${res.manifest.version}，公钥 ${res.publicKeyHex.slice(0, 16)}…，覆盖平台：${Object.keys(res.manifest.platforms).join(', ')}）`);
    const small = Object.entries(res.manifest.platforms).filter(([, a]) => a.delta).map(([p, a]) => `${p} ${(a.delta!.size / 1024).toFixed(0)} KB（整包 ${(a.size / 1024).toFixed(0)} KB）`);
    if (small.length) console.log(`增量包在 ${dirname(resolve(outFile))}，后缀 .delta，和程序一起传上去。没传也能更新，只是要下整包：${small.join('，')}`);
    return;
  }
  if ((cmd === 'test' || cmd === 'npm-pack') && !IN_REPO) throw Error(`kuaw ${cmd} 只能在 kuaw 仓库里用`);
  if (cmd === 'npm-pack') {
    ensureDeps();
    const t = performance.now();
    const packs = await (await import('./npm-pack.ts')).npmPack(v.out, {
      exts: Boolean(v.exts),
      plugins: v.plugin,
      platforms: v.platforms,
    });
    for (const p of packs) console.log(`${p.file}：${p.bytes} 字节，${p.files} 个文件`);
    return console.log(`打好 ${packs.length} 个 npm 包，${Math.round(performance.now() - t)} ms`);
  }
  if (cmd === 'test') { const r = spawnSync(process.execPath, [join(ROOT, 'tests/run.mjs'), ...rest], { stdio: 'inherit' }); process.exitCode = r.status ?? 1; return; }
  if (cmd === 'init') {
    const targetDir = rest[0];
    if (!targetDir) throw Error(`kuaw init 需要指定要创建的应用目录。\n${HELP}`);
    const standalone = v.standalone || !IN_REPO; // 装成 npm 包用的人没有这个仓库，工作区引用在他那儿装不上
    const res = (await import('./init.ts')).initProject({ dir: targetDir, title: v.title, version: standalone ? CLI_VERSION : undefined });
    console.log(`已初始化 kuaw 项目：${res.dir}（${res.files.length} 个文件）\n${standalone ? `  cd ${targetDir} && npm install\n  开发调试：npm run dev\n  秒级封包：npm run pack` : `  开发调试：kuaw dev ${targetDir}\n  秒级封包：kuaw pack ${targetDir}`}`);
    return;
  }
  if (cmd === 'plugin-init') {
    const targetDir = rest[0];
    if (!targetDir) throw Error(`kuaw plugin-init 需要指定要创建的插件目录。\n${HELP}`);
    const standalone = v.standalone || !IN_REPO;
    const res = (await import('./plugins.ts')).initPluginProject({
      dir: targetDir,
      name: v.name,
      lang: v.lang,
      version: standalone ? CLI_VERSION : undefined,
    });
    console.log(
      res.lang === 'wasm'
        ? `已初始化 kuaw 跨五端 WebAssembly 原生算力包（wasm -> WAMR 2.4.6）：${res.dir}（模块名 "${res.pluginId}"，${res.files.length} 个文件）\n  编译 .wasm 模块：cd ${targetDir} && node scripts/build.mjs`
        : `已初始化 kuaw 原生动态插件（${res.lang} -> kuaw_ext_v1）：${res.dir}（插件名 "${res.pluginId}"，${res.files.length} 个文件）\n  编译本机动态库：cd ${targetDir} && node scripts/build.mjs`,
    );
    return;
  }
  if (cmd === 'eject') {
    const firstIsTarget = (rest[0] === 'ios' || rest[0] === 'android' || rest[0] === 'all') && !existsSync(rest[0]);
    const ejTarget = (v.target ?? (firstIsTarget ? rest[0] : 'all')) as 'ios' | 'android' | 'all';
    const ejDir = firstIsTarget ? (rest[1] ?? '.') : (rest[0] ?? '.');
    if (!ejDir || !existsSync(ejDir) || !statSync(ejDir).isDirectory()) throw Error(`要给一个应用目录。\n${HELP}`);
    ensureDeps();
    try {
      await (await import('./eject.ts')).eject({
        dir: ejDir,
        target: ejTarget,
        out: v.out,
        js: v.js,
        exts: v.ext,
        prebuiltIos: v['prebuilt-ios'],
        prebuiltAndroid: v['prebuilt-android'],
        force: Boolean(v.force),
        syncOnly: Boolean(v.sync),
      });
      return;
    } catch (e) {
      throw Error(explain(e));
    }
  }
  const dir = rest[0];
  if (!dir || !existsSync(dir) || !statSync(dir).isDirectory()) throw Error(`要给一个应用目录。\n${HELP}`);
  ensureDeps();
  if (cmd === 'dev') return (await import('./dev-server.ts')).dev(dir, { port: v.port === undefined ? undefined : +v.port, host: v.host, exts: v.ext, plugins: v.plugin });
  if (cmd === 'apk') {
    try {
      return void await (await import('./android/apk.ts')).buildApk({ dir, out: v.out, exts: v.ext, install: Boolean(v.install), run: Boolean(v.run), device: v.device });
    } catch (e) { throw Error(explain(e)); }
  }
  if (cmd === 'release') {
    try {
      return void await (await import('./release.ts')).release({
        dir,
        target: v.target ?? hostTarget(),
        arch: v.arch,
        out: v.out,
        slim: Boolean(v.slim),
        js: v.js,
        exts: v.ext,
        plugins: v.plugin,
        prebuiltIos: v['prebuilt-ios'],
        prebuiltAndroid: v['prebuilt-android'],
      });
    } catch (e) { throw Error(explain(e)); }
  }
  if (cmd !== 'build' && cmd !== 'pack') throw Error(HELP);
  if (v.arch !== undefined && v.arch !== 'x64' && v.arch !== 'arm64') throw Error('--arch 只能是 x64 或 arm64');
  const target = v.target ?? hostTarget();
  try {
    if (cmd === 'pack') {
      if (target !== 'macos' && target !== 'windows' && target !== 'linux') throw Error('kuaw pack 的 --target 要写 macos、windows 或 linux');
      await (await import('./packer.ts')).packApp({
        dir,
        target,
        arch: v.arch,
        stub: v.stub,
        slim: Boolean(v.slim),
        js: v.js,
        exts: v.ext,
        plugins: v.plugin,
        out: v.out,
      });
    } else {
      if (target !== 'macos' && target !== 'windows' && target !== 'linux' && target !== 'ios' && target !== 'android') {
        throw Error('kuaw build 的 --target 要写 macos、windows、linux、ios 或 android');
      }
      await build(dir, target, v.arch, v.out, v.ext, v.js);
    }
  } catch (e) { throw Error(explain(e)); }
}
