// 应用依赖了 @kuaw-ext/webview-cef（清单里有 kuawPlugin.cefFramework）时，发布包里还要带上 CEF 运行时和子进程程序 kuaw-cef-helper。
// - macOS：Contents/Frameworks/ 里放框架和 5 个 Helper.app，由内向外逐层签名；
// - Windows、Linux：程序旁边放一个 cef/ 目录（.deb 放 /usr/lib/<命令名>/cef）。300 MB 上下，不进单文件。
// 插件在运行时按同样的位置去找，见 native/ext/webview_cef/ext_webview_cef.c 的 cf_locate，改一边要改另一边。
import { chmodSync, closeSync, copyFileSync, cpSync, existsSync, mkdirSync, openSync, readdirSync, readFileSync, readSync, writeFileSync } from 'node:fs';
import { dirname, isAbsolute, join, relative } from 'node:path';
import type { Entry } from './archive.ts';
import type { PackTarget, TargetArch } from './packer.ts';
import { pluginPlatformKey, validatePluginBinary, type ResolvedPlugin } from './plugins.ts';

export const CEF_FRAMEWORK = 'Chromium Embedded Framework.framework';
const LIB: Record<PackTarget, string> = { macos: `${CEF_FRAMEWORK}/Chromium Embedded Framework`, windows: 'libcef.dll', linux: 'libcef.so' };
export const cefHelperName = (t: PackTarget) => `kuaw-cef-helper${t === 'windows' ? '.exe' : ''}`;

export interface CefRuntime {
  /** 装着 libcef 的目录 */
  dir: string;
  helper: string;
}

function head(file: string): Buffer { // 只看文件头就能认出平台和架构，不用把两百多 MB 读进来
  const fd = openSync(file, 'r'), b = Buffer.alloc(65536);
  try { return b.subarray(0, readSync(fd, b, 0, b.length, 0)); } finally { closeSync(fd); }
}
/** 某个目录里有没有对应平台、架构的 libcef。官方包解压出来的 Release/ 子目录也认 */
function usable(dir: string, target: PackTarget, arch: TargetArch): string | undefined {
  for (const d of [dir, join(dir, 'Release')]) {
    const lib = join(d, LIB[target]);
    if (!existsSync(lib)) continue;
    try { validatePluginBinary(head(lib), lib, target, arch); return d; } catch { /* 是别的平台或架构的 */ }
  }
  return undefined;
}

/** 应用没用 CEF 返回 undefined；用了但机器上没有这个平台的运行时，dir 是空串 */
export function findCef(plugins: readonly ResolvedPlugin[], target: PackTarget, arch: TargetArch): CefRuntime | undefined {
  const p = plugins.find(x => x.cefRoot);
  if (!p) return undefined;
  const helper = join(dirname(p.filePath), cefHelperName(target));
  if (!existsSync(helper)) throw Error(`${p.pkgName ?? p.id} 的插件目录里没有 ${cefHelperName(target)}，平台子包不完整：${dirname(p.filePath)}`);
  const env = process.env.KUAW_CEF_DIR?.trim(), key = pluginPlatformKey(target, arch);
  if (env && !isAbsolute(env)) throw Error(`KUAW_CEF_DIR 要写绝对路径，现在是 ${env}`);
  return { helper, dir: (env && usable(env, target, arch)) || usable(join(p.cefRoot!, key), target, arch) || '' };
}
export function needCef(c: CefRuntime, target: PackTarget, arch: TargetArch): CefRuntime {
  if (c.dir) return c;
  const key = pluginPlatformKey(target, arch);
  throw Error(`应用依赖 @kuaw-ext/webview-cef，但没有 ${key} 的 CEF 运行时。先运行：node node_modules/@kuaw-ext/webview-cef/scripts/fetch-cef.mjs --platform ${key}\n或用 KUAW_CEF_DIR 指向已经解压好的目录`);
}

const walk = (d: string): string[] => readdirSync(d, { withFileTypes: true }).flatMap(e => (e.isDirectory() ? walk(join(d, e.name)) : [join(d, e.name)]));
/** 只有编译才用得到的，不发给用户 */
const DEV_ONLY = /(^|\/)(include|libcef_dll|cmake|bazel)\/|\.(lib|pdb|debug|h)$|(^|\/)(bootstrap\w*\.exe|\.fetched\.json)$/;

/** Windows、Linux：要放进 cef/ 目录的全部文件 */
export function cefEntries(c: CefRuntime, target: PackTarget, prefix: string): Entry[] {
  const files = walk(c.dir).map(f => ({ f, rel: relative(c.dir, f).replaceAll('\\', '/') })).filter(({ rel }) => !DEV_ONLY.test(rel) && rel !== cefHelperName(target));
  if (!files.some(x => x.rel === 'icudtl.dat')) throw Error(`${c.dir} 里缺 icudtl.dat：官方包的 Release/ 和 Resources/ 要合到一个目录，用 fetch-cef 取的已经合好了`);
  return [
    ...files.map(({ f, rel }) => ({ name: `${prefix}${rel}`, data: readFileSync(f), mode: /\.so(\.|$)|chrome-sandbox$/.test(rel) ? 0o755 : 0o644 })),
    { name: `${prefix}${cefHelperName(target)}`, data: readFileSync(c.helper), mode: 0o755 },
  ].sort((a, b) => (a.name < b.name ? -1 : 1));
}

// ---------- macOS ----------
/** Chromium 按进程种类去找不同名字的 Helper，少一个，对应的进程就起不来 */
export const CEF_HELPERS = [['', ''], [' (GPU)', '.gpu'], [' (Renderer)', '.renderer'], [' (Plugin)', '.plugin'], [' (Alerts)', '.alerts']] as const;
const isMachO = (b: Buffer) => b.length > 32 && b.readUInt32LE(0) === 0xfeedfacf;

export interface MacCefOptions {
  /** .app 的路径 */
  app: string;
  /** .app 的名字（不带后缀） */
  name: string;
  appId: string;
  version: string;
  /** 每种架构一份；两份时合成通用二进制 */
  slices: CefRuntime[];
  fat: (slices: Buffer[]) => Buffer;
  plist: (body: string) => string;
  xml: (s: string) => string;
}
/** 把框架和 Helper 摆进 Contents/Frameworks */
export function assembleMacCef(o: MacCefOptions): void {
  const fw = join(o.app, 'Contents/Frameworks'), dst = join(fw, CEF_FRAMEWORK), [first, ...rest] = o.slices;
  mkdirSync(fw, { recursive: true });
  cpSync(join(first!.dir, CEF_FRAMEWORK), dst, { recursive: true, verbatimSymlinks: true });
  for (const s of rest) {
    const src = join(s.dir, CEF_FRAMEWORK);
    for (const f of walk(src)) { // 代码合并；资源文件名里带架构的（V8 快照）两份都要，其余的一样
      const at = join(dst, relative(src, f));
      if (!existsSync(at)) { mkdirSync(dirname(at), { recursive: true }); copyFileSync(f, at); continue; }
      const a = readFileSync(at), b = isMachO(a) ? readFileSync(f) : a;
      if (isMachO(a) && isMachO(b)) writeFileSync(at, o.fat([a, b]));
    }
  }
  const helper = o.slices.length > 1 ? o.fat(o.slices.map(s => readFileSync(s.helper))) : readFileSync(first!.helper);
  for (const [suffix, id] of CEF_HELPERS) {
    const name = `${o.name} Helper${suffix}`, dir = join(fw, `${name}.app/Contents`), exe = join(dir, 'MacOS', name);
    mkdirSync(dirname(exe), { recursive: true });
    writeFileSync(exe, helper);
    chmodSync(exe, 0o755);
    const t: Record<string, string> = {
      CFBundleDevelopmentRegion: 'en', CFBundleDisplayName: name, CFBundleExecutable: name, CFBundleIdentifier: `${o.appId}.helper${id}`, CFBundleInfoDictionaryVersion: '6.0',
      CFBundleName: name, CFBundlePackageType: 'APPL', CFBundleShortVersionString: o.version, CFBundleVersion: o.version, LSMinimumSystemVersion: '13.0',
    };
    writeFileSync(join(dir, 'Info.plist'), o.plist(`<dict>\n${Object.entries(t).map(([k, v]) => `  <key>${k}</key><string>${o.xml(v)}</string>`).join('\n')}
  <key>LSUIElement</key><true/>
  <key>NSSupportsAutomaticGraphicsSwitching</key><true/>
  <key>LSEnvironment</key><dict><key>MallocNanoZone</key><string>0</string></dict>
</dict>`));
  }
}

/** 网页进程要现场生成机器码（V8），又要加载别人签名的框架，所以要这三项。主程序不需要，不给 */
export const CEF_ENTITLEMENTS = ['com.apple.security.cs.allow-jit', 'com.apple.security.cs.allow-unsigned-executable-memory', 'com.apple.security.cs.disable-library-validation'];
/** 由内向外：框架里的动态库 → 框架 → 各个 Helper。外层签名会把内层的摘要记进去，顺序反了校验就过不去 */
export function signMacCef(app: string, entitlements: string, sign: (path: string, extra: string[], what: string) => void): void {
  const fw = join(app, 'Contents/Frameworks'), libs = join(fw, CEF_FRAMEWORK, 'Libraries');
  if (existsSync(libs)) for (const f of readdirSync(libs).filter(f => f.endsWith('.dylib')).sort()) sign(join(libs, f), [], `签名 CEF 的 ${f} `);
  sign(join(fw, CEF_FRAMEWORK), [], '签名 CEF 框架');
  for (const f of readdirSync(fw).filter(f => f.endsWith('.app')).sort()) sign(join(fw, f), ['--entitlements', entitlements], `签名 ${f} `);
}
