// kuaw release：把应用打成能直接发给用户的安装包。
//
//   macOS    <标题>.app + .dmg（没有 hdiutil 的机器上改出 .app.tar.gz），可选两种芯片通用、Developer ID 签名、公证
//   Windows  带图标、版本信息、高分屏清单的 .exe + .zip，可选 Authenticode 签名
//   Linux    .deb + 解压即用的 .tar.gz。不做 AppImage：它靠 libfuse2，而 Ubuntu 24.04 起默认不装，用户双击没反应
//   iOS      .xcframework（+ .zip）    Android  .aar
//
// 除了签名、公证和 dmg，全部是纯 Node 生成的，三种系统上都能出三种系统的包。
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { chmodSync, copyFileSync, cpSync, existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, statSync, symlinkSync, writeFileSync } from 'node:fs';
import { basename, dirname, join, relative, resolve } from 'node:path';
import { buildNative } from '../../../native/scripts/build-native.mjs';
import { ar, tgz, zip, type Entry } from './archive.ts';
import { detectAndroidNdkDir } from './android/toolchain.ts';
import { auditElf } from './binary-audit.ts';
import { bundleApp, checkAppId, normalizeJsEngine, readApp, type AppConfig, type JsEngine } from './compiler.ts';
import { icns, icoImages, loadIcon, type IconSet } from './icon.ts';
import { ensureStub, packApp, resolveArch, STANDARD_STUB_EXTS, type TargetArch } from './packer.ts';
import { injectPeResources } from './pe-resource.ts';
import { assembleMacCef, CEF_ENTITLEMENTS, cefEntries, findCef, needCef, signMacCef, type CefRuntime } from './cef.ts';
import { discoverPlugins } from './plugins.ts';
import { BUILD_DIR, DIST, ROOT } from './workspace.ts';

export interface ReleaseOptions {
  dir: string;
  target: string;
  arch?: string;
  out?: string;
  slim?: boolean;
  js?: string;
  exts?: readonly string[];
  plugins?: readonly string[];
  prebuiltIos?: string;
  prebuiltAndroid?: string;
}
export interface ReleaseMeta {
  app: AppConfig; exts: string[]; plugins: string[]; slim: boolean; js: JsEngine;
  /** 文件名、命令名、包名用的：只有小写字母、数字和 . - */
  bin: string;
  /** 给人看的名字，也是 .app 的名字 */
  title: string;
  appId: string; version: string; copyright: string; description: string; maintainer: string; icon: IconSet;
}
type Meta = ReleaseMeta;
type Log = (s: string) => void;
const TARGETS = ['macos', 'windows', 'linux', 'ios', 'android'] as const;
type Target = (typeof TARGETS)[number];

function normalizeExts(raw: readonly string[]): string[] {
  const out: string[] = [];
  const seen = new Set<string>();
  for (const item of raw.flatMap(x => String(x ?? '').split(',')).map(s => s.trim()).filter(Boolean)) {
    const low = item.toLowerCase();
    const norm =
      low === 'ext-sqlite' || low === 'sqlite' ? 'sqlite'
      : low === 'ext-keychain' || low === 'keychain' ? 'keychain'
      : low === 'ext-webview' || low === 'webview' ? 'webview'
      : low === 'ext-wasm' || low === 'wasm' ? 'wasm'
      : low === 'ext-kotlin' || low === 'kotlin' ? 'kotlin'
      : item;
    if (!seen.has(norm)) {
      seen.add(norm);
      out.push(norm);
    }
  }
  return out;
}

export function readMeta(opts: Pick<ReleaseOptions, 'dir' | 'exts' | 'plugins' | 'slim' | 'js'>): Meta {
  const app = readApp(opts.dir), p = JSON.parse(readFileSync(join(app.dir, 'package.json'), 'utf8')), k = p.kuaw ?? {};
  const js = opts.js ? normalizeJsEngine(opts.js) : app.js;
  const bin = app.bin;
  const line = (s: unknown) => String(s).replace(/\s+/g, ' ').trim(); // 这些值要写进按行解析的文件，换行会变成新字段
  const title = line(app.title) || bin, version = String(k.version ?? p.version ?? '0.1.0'), appId = checkAppId(app.appId);
  if (!/^\d+\.\d+\.\d+(-[0-9A-Za-z.-]+)?$/.test(version)) throw Error(`版本号要写成 1.2.3 或 1.2.3-beta.1，现在是 "${version}"`);
  const who = typeof p.author === 'string' ? line(p.author) : p.author?.name ? `${line(p.author.name)} <${line(p.author.email ?? 'noreply@example.invalid')}>` : '';
  return {
    app,
    exts: normalizeExts([...app.extensions, ...(opts.exts ?? [])]),
    plugins: [...app.plugins, ...(opts.plugins ?? [])],
    slim: Boolean(opts.slim),
    js,
    bin, title, appId, version,
    copyright: line(k.copyright ?? `Copyright (c) ${title}`), description: line(p.description ?? title),
    maintainer: /<.+@.+>$/.test(who) ? who : `${who || title} <noreply@example.invalid>`, // deb 规定必须有邮箱
    icon: loadIcon(k.icon ? resolve(app.dir, k.icon) : undefined),
  };
}
const core = (v: string) => v.split('-')[0]!;
const xml = (s: string) => s.replace(/[&<>"]/g, c => `&#${c.charCodeAt(0)};`);
const plist = (body: string) => `<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n<plist version="1.0">\n${body}\n</plist>\n`;
/** 标题里不能出现在文件名里的字符换掉 */
const fileName = (s: string) => s.replace(/[/\\:*?"<>|\u0000-\u001f]/g, '-').replace(/^\.+|[. ]+$/g, '') || 'kuaw app';
function run(cmd: string, args: string[], why: string): string {
  const r = spawnSync(cmd, args, { encoding: 'utf8' });
  if (r.status !== 0) throw Error(`${why}失败（${cmd} ${r.error ? r.error.message : `退出码 ${r.status}`}）\n${r.stdout ?? ''}${r.stderr ?? ''}`.trim());
  return `${r.stdout}${r.stderr}`;
}
const filesIn = (d: string): string[] => readdirSync(d, { withFileTypes: true }).flatMap(e => (e.isDirectory() ? filesIn(join(d, e.name)) : [join(d, e.name)])).sort();
const entriesOf = (d: string): Entry[] => filesIn(d).map(f => ({ name: relative(dirname(d), f).replaceAll('\\', '/'), data: readFileSync(f), mode: statSync(f).mode & 0o111 ? 0o755 : 0o644 }));

/** 出一个单文件程序。标准扩展（sqlite/keychain/webview）与动态插件直接复用预编译标准空壳，零 C 编译器也能打包 */
async function program(m: Meta, target: 'macos' | 'windows' | 'linux', arch: TargetArch, tmp: string, stub?: string, embedPlugins = true): Promise<Buffer> {
  const out = join(tmp, `${m.bin}-${target}-${arch}${target === 'windows' ? '.exe' : ''}`);
  const resolvedStub = stub ?? await shellOf(m, target, arch, tmp);
  await packApp({
    dir: m.app.dir,
    target,
    arch,
    out,
    ...(resolvedStub ? { stub: resolvedStub } : { slim: m.slim }),
    exts: m.exts,
    plugins: m.plugins,
    embedPlugins,
    quiet: true,
  });
  return readFileSync(out);
}
/** 只有超出标准基底的自定义静态 C 扩展（如 pty 或本地 .c 文件）才需要临时编一个空壳；其余直接走预编译基底 */
async function shellOf(m: Meta, target: 'macos' | 'windows' | 'linux', arch: TargetArch, tmp: string): Promise<string | undefined> {
  if (m.js === 'qjs' && m.slim) return undefined;
  if (m.js === 'qjs' && m.exts.every(e => STANDARD_STUB_EXTS.has(e))) return undefined;
  const out = join(tmp, `shell-${target}-${arch}${target === 'windows' ? '.exe' : ''}`);
  await buildNative({ target, arch, kind: 'stub', js: m.js, exts: m.exts, dynamicExt: !m.slim, extBaseDir: m.app.dir, out });
  return out;
}

/** 编进应用的第三方代码的许可证，每种包里都要带一份 */
const notice = () => readFileSync(join(ROOT, 'NOTICE'));
/** CEF 和 Chromium 的许可证要求随二进制一起发。Windows、Linux 的 cef/ 目录里本来就有，macOS 的框架里没有，单独放 */
function putCefLicenses(c: CefRuntime, put: (name: string, data: Buffer) => void) {
  for (const [from, to] of [['LICENSE.txt', 'CEF-LICENSE.txt'], ['CREDITS.html', 'CEF-CREDITS.html']] as const) {
    const at = [join(c.dir, from), join(c.dir, '..', from)].find(f => existsSync(f));
    if (!at) throw Error(`CEF 运行时目录里缺 ${from}：${c.dir}。CEF 的许可证要求随程序一起发，用 fetch-cef 重新取一份`);
    put(to, readFileSync(at));
  }
}

// ---------- macOS ----------
/** 两种芯片的程序拼成一个通用二进制。每一片从 16 KB 边界开始：Apple 芯片的内存页是 16 KB，不对齐系统拒绝启动 */
export function fatMacho(slices: Buffer[]): Buffer {
  const ALIGN = 14, head = Buffer.alloc(8 + slices.length * 20);
  head.writeUInt32BE(0xcafebabe, 0);
  head.writeUInt32BE(slices.length, 4);
  const parts: Buffer[] = [head];
  let at = head.length;
  slices.forEach((s, i) => {
    if (s.readUInt32LE(0) !== 0xfeedfacf) throw Error('只能合并 64 位 Mach-O');
    const pad = -at & ((1 << ALIGN) - 1), e = 8 + i * 20;
    parts.push(Buffer.alloc(pad), s);
    at += pad;
    head.writeUInt32BE(s.readUInt32LE(4), e); // 芯片类型、子类型照抄
    head.writeUInt32BE(s.readUInt32LE(8), e + 4);
    head.writeUInt32BE(at, e + 8);
    head.writeUInt32BE(s.length, e + 12);
    head.writeUInt32BE(ALIGN, e + 16);
    at += s.length;
  });
  return Buffer.concat(parts);
}
async function macos(m: Meta, arch: TargetArch | 'universal', out: string, tmp: string, log: Log): Promise<string[]> {
  const bundlePlugins: { fileName: string; entrySymbol: string; bytes: Buffer }[] = [], cef: CefRuntime[] = [];
  if (arch === 'universal') {
    const x64List = discoverPlugins(m.app.dir, 'macos', 'x64', m.plugins);
    const armList = discoverPlugins(m.app.dir, 'macos', 'arm64', m.plugins);
    if (x64List.length !== armList.length) {
      throw Error('universal 通用包要求每个动态插件同时具备 darwin-x64 与 darwin-arm64 二进制');
    }
    for (let i = 0; i < armList.length; i++) {
      const px = x64List[i]!, pa = armList[i]!;
      bundlePlugins.push({ fileName: pa.fileName, entrySymbol: pa.entrySymbol, bytes: fatMacho([px.bytes, pa.bytes]) });
    }
    const cx = findCef(x64List, 'macos', 'x64'), ca = findCef(armList, 'macos', 'arm64');
    if (cx && ca) cef.push(needCef(cx, 'macos', 'x64'), needCef(ca, 'macos', 'arm64'));
  } else {
    const list = discoverPlugins(m.app.dir, 'macos', arch, m.plugins), c = findCef(list, 'macos', arch);
    for (const p of list) bundlePlugins.push({ fileName: p.fileName, entrySymbol: p.entrySymbol, bytes: p.bytes });
    if (c) cef.push(needCef(c, 'macos', arch));
  }
  const embedInExe = bundlePlugins.length === 0;
  const exe = arch === 'universal'
    ? fatMacho([await program(m, 'macos', 'x64', tmp, undefined, embedInExe), await program(m, 'macos', 'arm64', tmp, undefined, embedInExe)])
    : await program(m, 'macos', arch, tmp, undefined, embedInExe);
  const app = join(out, `${fileName(m.title)}.app`), put = (p: string, data: Buffer | string) => { mkdirSync(dirname(join(app, p)), { recursive: true }); writeFileSync(join(app, p), data); };
  rmSync(app, { recursive: true, force: true });
  const text = { CFBundleIdentifier: m.appId, CFBundleName: m.title, CFBundleDisplayName: m.title, CFBundleExecutable: m.bin, CFBundleIconFile: 'AppIcon', CFBundlePackageType: 'APPL', CFBundleInfoDictionaryVersion: '6.0', CFBundleShortVersionString: core(m.version), CFBundleVersion: core(m.version), LSMinimumSystemVersion: '13.0', NSHumanReadableCopyright: m.copyright, NSPrincipalClass: 'NSApplication' };
  put('Contents/Info.plist', plist(`<dict>\n${Object.entries(text).map(([k, v]) => `  <key>${k}</key><string>${xml(v)}</string>`).join('\n')}
  <key>NSHighResolutionCapable</key><true/>
  <key>CFBundleAllowMixedLocalizations</key><true/>${m.app.protocols.length ? `\n  <key>CFBundleURLTypes</key><array><dict><key>CFBundleURLName</key><string>${xml(m.appId)}</string><key>CFBundleURLSchemes</key><array>${m.app.protocols.map(p => `<string>${p}</string>`).join('')}</array></dict></array>` : ''}
  <key>NSAppTransportSecurity</key><dict><key>NSAllowsArbitraryLoads</key><true/></dict>
</dict>`));
  // CFBundleAllowMixedLocalizations：没有它，打开文件、右键菜单这些系统界面不管系统是什么语言都显示英文。
  // NSAppTransportSecurity：没有它，打成 .app 之后系统会拦下连域名的 ws:// 和 <WebView> 里的 http:// 网页；开发时不拦，所以只有用户那边才坏
  put('Contents/PkgInfo', 'APPL????');
  put(`Contents/MacOS/${m.bin}`, exe);
  chmodSync(join(app, 'Contents/MacOS', m.bin), 0o755);
  if (bundlePlugins.length) {
    for (const bp of bundlePlugins) {
      const rel = `Contents/PlugIns/${bp.fileName}`;
      put(rel, bp.bytes);
      chmodSync(join(app, rel), 0o755);
    }
    put('Contents/Resources/kuaw-plugins.manifest', bundlePlugins.map(bp => `${bp.fileName}\t${bp.entrySymbol}\n`).join(''));
  }
  put('Contents/Resources/AppIcon.icns', icns(m.icon));
  put('Contents/Resources/NOTICE.txt', notice());
  if (cef.length) {
    assembleMacCef({ app, name: fileName(m.title), appId: m.appId, version: core(m.version), slices: cef, fat: fatMacho, plist, xml });
    putCefLicenses(cef[0]!, (name, data) => put(`Contents/Resources/${name}`, data));
  }

  const stem = `${m.bin}-${m.version}-macos-${arch}`, mac = process.platform === 'darwin', id = process.env.KUAW_APPLE_SIGN_IDENTITY?.trim() || '-', real = id !== '-', notary = process.env.KUAW_APPLE_NOTARY_PROFILE?.trim();
  if (!mac && (real || notary)) throw Error('Developer ID 签名和公证只能在 macOS 上做');
  if (notary && !real) throw Error('公证要求先用 Developer ID 签名：设置 KUAW_APPLE_SIGN_IDENTITY');
  if (mac) {
    for (const bp of bundlePlugins) {
      run('codesign', ['--force', '-s', id, ...(real ? ['--timestamp'] : []), join(app, 'Contents/PlugIns', bp.fileName)], `签名插件 ${bp.fileName} `);
    }
    if (cef.length) {
      const ent = join(tmp, 'cef-helper.entitlements');
      writeFileSync(ent, plist(`<dict>\n${CEF_ENTITLEMENTS.map(k => `  <key>${k}</key><true/>`).join('\n')}\n</dict>`));
      signMacCef(app, ent, (path, extra, what) => run('codesign', ['--force', '-s', id, ...(real ? ['--options', 'runtime', '--timestamp'] : []), ...extra, path], what));
    }
    const entArgs: string[] = [];
    if (m.js === 'jsc') {
      const ent = join(tmp, 'jsc-jit.entitlements');
      writeFileSync(ent, plist('<dict>\n  <key>com.apple.security.cs.allow-jit</key><true/>\n</dict>'));
      entArgs.push('--entitlements', ent);
    }
    run('codesign', ['--force', ...(bundlePlugins.length ? [] : ['--deep']), '-s', id, ...(real ? ['--options', 'runtime', '--timestamp'] : []), ...entArgs, app], '签名 .app ');
    run('codesign', ['--verify', '--deep', '--strict', app], '校验 .app 签名');
    if (!real) log('  .app 用的是临时签名：自己机器上能开，发给别人会被 Gatekeeper 拦下。正式发布要设置 KUAW_APPLE_SIGN_IDENTITY');
  }
  const dmg = join(out, `${stem}.dmg`), stage = join(tmp, 'dmg');
  if (mac) {
    mkdirSync(stage);
    cpSync(app, join(stage, basename(app)), { recursive: true, verbatimSymlinks: true });
    symlinkSync('/Applications', join(stage, 'Applications')); // 打开 dmg 直接往旁边一拖就装好
    const r = spawnSync('hdiutil', ['create', '-volname', m.title, '-srcfolder', stage, '-ov', '-format', 'UDZO', dmg], { encoding: 'utf8' });
    if (r.status === 0) {
      if (real) run('codesign', ['--force', '-s', id, '--timestamp', dmg], '签名 .dmg ');
      if (notary) {
        log('  提交公证，通常要几分钟…');
        run('xcrun', ['notarytool', 'submit', dmg, '--keychain-profile', notary, '--wait'], '公证');
        run('xcrun', ['stapler', 'staple', dmg], '把公证结果钉进 .dmg ');
      }
      return [app, dmg];
    }
    const why = (r.stderr ?? r.error?.message ?? '').trim();
    if (notary) throw Error(`做不出 .dmg，没法公证：\n${why}`);
    log(`  hdiutil 用不了，改出 .app.tar.gz：${why.split('\n').at(-1)}`);
  }
  const tar = join(out, `${stem}.app.tar.gz`);
  writeFileSync(tar, tgz(entriesOf(app)));
  return [app, tar];
}

// ---------- Windows ----------
async function windows(m: Meta, out: string, tmp: string, log: Log): Promise<string[]> {
  const [a = 0, b = 0, c = 0] = core(m.version).split('.').map(Number), stem = `${m.bin}-${m.version}-windows-x64`, exe = join(out, `${stem}.exe`);
  const res = { icons: icoImages(m.icon), version: [a, b, c, 0] as [number, number, number, number], strings: { FileDescription: m.title, ProductName: m.title, FileVersion: m.version, ProductVersion: m.version, LegalCopyright: m.copyright, OriginalFilename: `${m.bin}.exe` } };
  const shell = join(tmp, 'shell.exe'); // 先给空壳写资源，再封 JS，顺序不能反（见 pe-resource.ts）
  const baseStub = await shellOf(m, 'windows', 'x64', tmp) ?? await ensureStub('windows', undefined, () => {}, 'x64', m.slim ? 'slim' : 'std');
  writeFileSync(shell, injectPeResources(readFileSync(baseStub), res));
  writeFileSync(exe, await program(m, 'windows', 'x64', tmp, shell));
  const sign = process.env.KUAW_WIN_SIGN_CMD?.trim();
  if (sign) {
    const q = process.platform === 'win32' ? `"${exe}"` : `'${exe.replaceAll("'", "'\\''")}'`, cmd = sign.includes('{file}') ? sign.replaceAll('{file}', () => q) : `${sign} ${q}`;
    const r = spawnSync(cmd, { shell: true, encoding: 'utf8' });
    if (r.status !== 0) throw Error(`Windows 签名失败（KUAW_WIN_SIGN_CMD 退出码 ${r.status}）\n${r.stdout}${r.stderr}`);
  }
  const z = join(out, `${stem}.zip`), cef = findCef(discoverPlugins(m.app.dir, 'windows', 'x64', m.plugins), 'windows', 'x64');
  const beside = cef ? cefEntries(needCef(cef, 'windows', 'x64'), 'windows', 'cef/') : [];
  if (cef) log('  用了 CEF：发给用户的是 .zip，里面程序和 cef/ 目录要放在一起。单独拿走 .exe 会退回系统 WebView');
  writeFileSync(z, zip([{ name: `${m.bin}.exe`, data: readFileSync(exe), mode: 0o755 }, { name: 'NOTICE.txt', data: notice() }, ...beside]));
  return [exe, z];
}

// ---------- Linux ----------
/** libcef.so 直接链接的系统库。带 t64 的是 Ubuntu 24.04、Debian 13 起改的名字 */
const CEF_DEB_DEPENDS = 'libnss3, libnspr4, libdbus-1-3, libexpat1, libgbm1, libx11-6, libxcb1, libxcomposite1, libxdamage1, libxext6, libxfixes3, libxkbcommon0, libxrandr2, libasound2t64 | libasound2, libatk1.0-0t64 | libatk1.0-0, libatk-bridge2.0-0t64 | libatk-bridge2.0-0, libatspi2.0-0t64 | libatspi2.0-0, libcups2t64 | libcups2';
async function linux(m: Meta, arch: TargetArch, out: string, tmp: string): Promise<string[]> {
  const exe = await program(m, 'linux', arch, tmp), png = m.icon.png(256), deb = arch === 'x64' ? 'amd64' : 'arm64';
  // -- %u：点自定义链接时把链接传进来。-- 不能省，见 native/core/launch.c 的 launch_links
  // StartupWMClass：窗口上报的程序名是命令名，和 .desktop 文件名（appId）不同，不写的话程序坞里会多出一个没有图标的条目
  const desktop = Buffer.from(`[Desktop Entry]\nType=Application\nName=${m.title.replaceAll('\\', '\\\\')}\nComment=${m.description.replaceAll('\\', '\\\\')}\nExec=${m.bin}${m.app.protocols.length ? ' -- %u' : ''}\n${m.app.protocols.length ? `MimeType=${m.app.protocols.map(p => `x-scheme-handler/${p};`).join('')}\n` : ''}Icon=${m.bin}\nTerminal=false\nCategories=Utility;\nStartupWMClass=${m.bin}\n`);
  const files: Entry[] = [
    { name: `usr/bin/${m.bin}`, data: exe, mode: 0o755 },
    { name: `usr/share/applications/${m.appId}.desktop`, data: desktop },
    { name: `usr/share/icons/hicolor/256x256/apps/${m.bin}.png`, data: png },
    { name: `usr/share/doc/${m.bin}/NOTICE.txt`, data: notice() },
  ];
  const c = findCef(discoverPlugins(m.app.dir, 'linux', arch, m.plugins), 'linux', arch), cef = c ? cefEntries(needCef(c, 'linux', arch), 'linux', '') : [];
  // chrome-sandbox 要归 root 且带 setuid，普通用户的网页进程才进得了沙盒。Chrome 自己的 .deb 也是这样
  files.push(...cef.map(e => ({ ...e, name: `usr/lib/${m.bin}/cef/${e.name}`, ...(e.name === 'chrome-sandbox' ? { mode: 0o4755 } : {}) })));
  const dirs = [...new Set(files.flatMap(f => f.name.split('/').slice(0, -1).map((_, i, a) => `${a.slice(0, i + 1).join('/')}/`)))].sort(); // 目录要写全：dpkg 不会自己建，最小化安装的系统上没有 hicolor 目录
  const none = Buffer.alloc(0), control = `Package: ${m.bin}
Version: ${m.version.replace('-', '~')}
Section: utils
Priority: optional
Architecture: ${deb}
Installed-Size: ${Math.ceil(files.reduce((s, f) => s + f.data.length, 0) / 1024)}
Depends: libc6 (>= 2.28), libgtk-4-1${c ? `, ${CEF_DEB_DEPENDS}` : ''}
Recommends: libcurl4${m.app.protocols.length ? ', desktop-file-utils' : ''}
Maintainer: ${m.maintainer}
Description: ${m.description}
`; // libcurl：fetch 一个 https 地址时才用到。desktop-file-utils：没有它，装完系统不认识我们的自定义链接。预发布版的 - 换成 ~：dpkg 认为 1.0.0~beta 比 1.0.0 旧，写 - 就反了，正式版装不上去
  const md5 = files.map(f => `${createHash('md5').update(f.data).digest('hex')}  ${f.name}\n`).join('');
  const debFile = join(out, `${m.bin}_${m.version}_${deb}.deb`), stem = `${m.bin}-${m.version}-linux-${arch}`, tar = join(out, `${stem}.tar.gz`);
  writeFileSync(debFile, ar([ // 这三个成员的顺序是格式规定的
    { name: 'debian-binary', data: Buffer.from('2.0\n') },
    { name: 'control.tar.gz', data: tgz([{ name: './', data: none }, { name: './control', data: Buffer.from(control) }, { name: './md5sums', data: Buffer.from(md5) }]) },
    { name: 'data.tar.gz', data: tgz([{ name: './', data: none }, ...dirs.map(name => ({ name: `./${name}`, data: none })), ...files.map(f => ({ ...f, name: `./${f.name}` }))]) },
  ]));
  writeFileSync(tar, tgz([{ name: `${stem}/${m.bin}`, data: exe, mode: 0o755 }, { name: `${stem}/${m.appId}.desktop`, data: desktop }, { name: `${stem}/${m.bin}.png`, data: png }, { name: `${stem}/NOTICE.txt`, data: notice() }, ...cef.map(e => ({ ...e, name: `${stem}/cef/${e.name}` }))]));
  return [debFile, tar];
}

// ---------- iOS / Android ----------
/** 用了 Kotlin 插件就自动带上把它们接到 JS 的那个扩展，不用应用自己再写一遍 */
export const androidExts = (m: Meta): string[] => (m.app.android.plugins.length && !m.exts.includes('kotlin') ? [...m.exts, 'kotlin'] : m.exts);
export class NoToolchain extends Error {}
async function mobileLib(m: Meta, target: 'ios' | 'android', tmp: string, simulator = false): Promise<Buffer> {
  const js = await bundleApp(m.app, join(tmp, `${target}.mjs`)), out = join(tmp, `${target}${simulator ? '-sim' : ''}.lib`);
  const drv = target === 'ios' && m.js === 'jsc' ? 'jsc' : 'qjs';
  await buildNative({ target, arch: 'arm64', kind: 'app', bundle: js.outfile, js: drv, exts: target === 'android' ? androidExts(m) : m.exts, extBaseDir: m.app.dir, simulator, out, window: m.app, ndk: target === 'android' ? detectAndroidNdkDir() : undefined });
  return readFileSync(out);
}
/** 某个平台的 SDK 在不在 */
export const appleSdk = (name: string) => process.platform === 'darwin' && spawnSync('xcrun', ['--sdk', name, '--show-sdk-path'], { encoding: 'utf8' }).status === 0;

export async function writeIosXcframework(m: Meta, dir: string, tmp: string, prebuilt: string | undefined, log: Log): Promise<void> {
  const DEVICE = 'ios-arm64', SIM = 'ios-arm64-simulator', libs = new Map<string, Buffer>();
  if (prebuilt) { // 一个 .a 当真机版；或者一个目录，里面按 ios-arm64/libkuaw.a、ios-arm64-simulator/libkuaw.a 放
    const p = resolve(prebuilt);
    if (!existsSync(p)) throw Error(`--prebuilt-ios 指的 ${p} 不存在`);
    if (statSync(p).isFile()) libs.set(DEVICE, readFileSync(p));
    else for (const id of [DEVICE, SIM]) if (existsSync(join(p, id, 'libkuaw.a'))) libs.set(id, readFileSync(join(p, id, 'libkuaw.a')));
    if (!libs.size) throw Error(`${p} 里没有 ${DEVICE}/libkuaw.a`);
  } else {
    if (!appleSdk('iphoneos')) throw new NoToolchain('iOS 要在装了完整 Xcode 的 macOS 上编，或者用 --prebuilt-ios 给一个编好的 libkuaw.a');
    libs.set(DEVICE, await mobileLib(m, 'ios', tmp));
    if (appleSdk('iphonesimulator')) libs.set(SIM, await mobileLib(m, 'ios', tmp, true));
    else log('  没有模拟器 SDK，.xcframework 只含真机版');
  }
  for (const [id, b] of libs) if (b.toString('latin1', 0, 8) !== '!<arch>\n') throw Error(`${id} 的库不是静态库（.a）`);
  const native = join(ROOT, 'native');
  rmSync(dir, { recursive: true, force: true });
  const headers = [join(native, 'include/kuaw.h'), join(native, 'include/kuaw_ext.h'), join(native, 'platform/ios/ios.h')];
  for (const at of ['Headers', ...[...libs.keys()].map(id => `${id}/Headers`)]) { // Xcode 只认每个架构目录里的那份；最外面一份给手工集成的人
    mkdirSync(join(dir, at), { recursive: true });
    for (const h of headers) copyFileSync(h, join(dir, at, basename(h)));
  }
  for (const [id, b] of libs) writeFileSync(join(dir, id, 'libkuaw.a'), b);
  writeFileSync(join(dir, 'Info.plist'), plist(`<dict>
  <key>AvailableLibraries</key><array>
${[...libs.keys()].map(id => `    <dict>
      <key>BinaryPath</key><string>libkuaw.a</string>
      <key>HeadersPath</key><string>Headers</string>
      <key>LibraryIdentifier</key><string>${id}</string>
      <key>LibraryPath</key><string>libkuaw.a</string>
      <key>SupportedArchitectures</key><array><string>arm64</string></array>
      <key>SupportedPlatform</key><string>ios</string>${id === SIM ? '\n      <key>SupportedPlatformVariant</key><string>simulator</string>' : ''}
    </dict>`).join('\n')}
  </array>
  <key>CFBundlePackageType</key><string>XFWK</string>
  <key>XCFrameworkFormatVersion</key><string>1.0</string>
</dict>`));
}

async function ios(m: Meta, out: string, tmp: string, prebuilt: string | undefined, log: Log): Promise<string[]> {
  const dir = join(out, `${fileName(m.title)}.xcframework`);
  await writeIosXcframework(m, dir, tmp, prebuilt, log);
  const z = join(out, `${m.bin}-${m.version}.xcframework.zip`);
  writeFileSync(z, zip([...entriesOf(dir), { name: 'NOTICE.txt', data: notice() }]));
  return [dir, z];
}

export async function resolveAndroidSo(m: Meta, tmp: string, prebuilt: string | undefined): Promise<Buffer> {
  let so: Buffer;
  if (prebuilt) so = readFileSync(resolve(prebuilt));
  else {
    if (!detectAndroidNdkDir()) throw new NoToolchain('Android 要设置 ANDROID_NDK_HOME，或者用 --prebuilt-android 给一个编好的 arm64 libkuaw.so。没有它，.aar 装上也启动不了');
    so = await mobileLib(m, 'android', tmp);
  }
  const probe = join(tmp, 'libkuaw.so');
  writeFileSync(probe, so);
  const a = auditElf(probe);
  if (!a.arm64) throw Error(`libkuaw.so 要是 arm64 的，现在是 ${a.arch}`);
  if (a.bad.length) throw Error(`libkuaw.so 依赖了安卓系统里没有的库 ${a.bad.join('、')}，装得上但一打开就闪退。C++ 运行时要静态链接（-static-libstdc++）`);
  if ((a.pageAlign ?? 0) < 16384) throw Error(`libkuaw.so 的段对齐是 ${a.pageAlign}，要 16384：Android 15 起有 16 KB 内存页的设备，对齐不够加载不了。链接时加 -Wl,-z,max-page-size=16384`);
  return so;
}

async function android(m: Meta, out: string, tmp: string, prebuilt: string | undefined, log: Log): Promise<string[]> {
  const so = await resolveAndroidSo(m, tmp, prebuilt);
  log('  KuawView.kt、KuawPlugins.kt 以源码形式放在 .aar 里：把它们拷进自己的 App 工程一起编译');
  const file = join(out, `${m.bin}-${m.version}.aar`), pkg = m.appId.replaceAll('-', '_'); // Android 的包名不许有 -
  writeFileSync(file, zip([
    { name: 'AndroidManifest.xml', data: Buffer.from(`<?xml version="1.0" encoding="utf-8"?>\n<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="${pkg}" android:versionName="${m.version}">\n  <uses-sdk android:minSdkVersion="24" />\n  <application>\n    <provider android:name="dev.kuaw.KuawFileProvider" android:authorities="\${applicationId}.kuaw.fileprovider" android:exported="false" android:grantUriPermissions="true" />\n  </application>\n</manifest>\n`) },
    { name: 'classes.jar', data: zip([{ name: 'META-INF/MANIFEST.MF', data: Buffer.from(`Manifest-Version: 1.0\r\nCreated-By: kuaw\r\n\r\n`) }]) },
    { name: 'R.txt', data: Buffer.alloc(0) }, // 没有资源，但文件必须在
    { name: 'NOTICE.txt', data: notice() },
    { name: 'proguard.txt', data: Buffer.from('# JNI 与 WebView @JavascriptInterface 按名字反射回调，混淆改名或剥离注解会导致崩溃或消息桥失效\n-keepattributes JavascriptInterface,*Annotation*\n-keep class dev.kuaw.** { *; }\n-keepclassmembers class dev.kuaw.** { @android.webkit.JavascriptInterface <methods>; }\n') },
    { name: 'KuawView.kt', data: readFileSync(join(ROOT, 'native/platform/android/KuawView.kt')) },
    { name: 'KuawPlugins.kt', data: readFileSync(join(ROOT, 'native/platform/android/KuawPlugins.kt')) },
    { name: 'jni/arm64-v8a/libkuaw.so', data: so, mode: 0o755, store: true, align: 16384 },
  ]));
  return [file];
}

// ---------- 入口 ----------
/** 列出每个产物的摘要。分几次往同一个目录出不同平台的包时，之前那些还在的也保留 */
function sums(out: string, made: string[]): string {
  const file = join(out, 'SHA256SUMS.txt'), name = (f: string) => relative(out, f).replaceAll('\\', '/');
  const before = existsSync(file) ? readFileSync(file, 'utf8').split('\n').map(l => l.slice(66)).filter(n => n && existsSync(join(out, n))) : [];
  const roots = made.map(name), all = new Set([...before.filter(n => !roots.some(r => n.startsWith(`${r}/`))), ...made.flatMap(f => (statSync(f).isDirectory() ? filesIn(f) : [f])).map(name)]);
  writeFileSync(file, [...all].sort().map(n => `${createHash('sha256').update(readFileSync(join(out, n))).digest('hex')}  ${n}\n`).join(''));
  return file;
}
export async function release(opts: ReleaseOptions): Promise<{ out: string; files: string[] }> {
  const { target, arch } = opts, all = target === 'all', log: Log = console.log;
  if (!all && !TARGETS.includes(target as Target)) throw Error(`kuaw release 的 --target 要写 ${TARGETS.join('、')} 或 all`);
  if (arch !== undefined && arch !== 'x64' && arch !== 'arm64' && arch !== 'universal') throw Error('--arch 只能是 x64、arm64 或 universal');
  if (arch === 'universal' && !all && target !== 'macos') throw Error('--arch universal 只有 macOS 有');
  if (target === 'windows' && arch === 'arm64') throw Error('Windows 目前只有 x64');
  if ((target === 'ios' || target === 'android') && arch === 'x64') throw Error('iOS / Android 只出 arm64');
  const m = readMeta(opts), t0 = performance.now(), out = resolve(opts.out ?? join(DIST, 'release', `${m.bin}-${m.version}`));
  const one = (t: 'macos' | 'linux') => resolveArch(t, arch === 'universal' ? undefined : arch);
  mkdirSync(out, { recursive: true });
  mkdirSync(join(BUILD_DIR, 'gen'), { recursive: true });
  const tmp = mkdtempSync(join(BUILD_DIR, 'gen/release-')), made: string[] = [], skipped: string[] = [];
  const jobs: Record<Target, (t: string) => Promise<string[]>> = {
    macos: t => macos(m, arch === 'universal' ? arch : one('macos'), out, t, log), windows: t => windows(m, out, t, log), linux: t => linux(m, one('linux'), out, t),
    ios: t => ios(m, out, t, opts.prebuiltIos, log), android: t => android(m, out, t, opts.prebuiltAndroid, log),
  };
  try {
    for (const t of all ? TARGETS : [target as Target]) {
      const t1 = performance.now(), work = join(tmp, t);
      mkdirSync(work);
      try {
        const files = await jobs[t](work);
        made.push(...files);
        log(`${t}（${Math.round(performance.now() - t1)} ms）\n${files.map(f => `  ${relative(out, f)}${statSync(f).isDirectory() ? '/' : `  ${statSync(f).size} 字节`}`).join('\n')}`);
      } catch (e) {
        if (!all || !(e instanceof NoToolchain)) throw e; // 点名要的平台出不来就是失败；all 才允许跳过
        skipped.push(t);
        log(`${t} 跳过：${e.message}`);
      }
    }
  } finally { rmSync(tmp, { recursive: true, force: true }); }
  if (!made.length) throw Error('一个包都没出来');
  const list = sums(out, made);
  log(`${out}\n摘要在 ${basename(list)}${skipped.length ? `；跳过了 ${skipped.join('、')}` : ''}。共 ${((performance.now() - t0) / 1000).toFixed(1)} 秒`);
  return { out, files: [...made, list] };
}
