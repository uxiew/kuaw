// kuaw apk：不装 Gradle、不开 Android Studio，直接出一个能装到手机上的签名安装包。
// 步骤：打包 JS → 编 libkuaw.so → 刷新安卓工程 → aapt2 / Kotlin / R8 → 对齐签名 → 只看成品做审计 → 可选安装并启动。
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { homedir } from 'node:os';
import { delimiter, dirname, join, relative, resolve } from 'node:path';
import { unzip, zip } from '../archive.ts';
import { auditElf } from '../binary-audit.ts';
import { eject } from '../eject.ts';
import { androidPackageOf, parseSemverNumbers } from '../eject/sdk.ts';
import { readMeta, type ReleaseMeta } from '../release.ts';
import { BUILD_DIR, DIST } from '../workspace.ts';
import { androidToolchain, fetchLibs, type AndroidLib, type AndroidToolchain } from './toolchain.ts';

export interface ApkOptions {
  dir: string; out?: string; exts?: readonly string[];
  /** 装到手机或模拟器上 */
  install?: boolean;
  /** 装完直接打开 */
  run?: boolean;
  /** adb 设备序列号，接了不止一台时要写 */
  device?: string;
  log?: (s: string) => void;
}
export interface ApkResult { file: string; packageId: string; bytes: number; checks: { name: string; got: string }[] }

function run(what: string, cmd: string, args: string[], env?: NodeJS.ProcessEnv): string {
  const r = spawnSync(cmd, args, { encoding: 'utf8', env: { ...process.env, ...env }, maxBuffer: 64 << 20 });
  if (r.error || r.status !== 0) throw Error(`${what}失败（${r.error?.message ?? `退出码 ${r.status}`}）：\n${r.stdout ?? ''}${r.stderr ?? ''}`.trim());
  return `${r.stdout}${r.stderr}`;
}
const files = (dir: string, ext: RegExp) => readdirSync(dir, { recursive: true, withFileTypes: true }).filter(e => e.isFile() && ext.test(e.name)).map(e => join(e.parentPath, e.name)).sort();

/** 正式密钥走环境变量；没设就用安卓开发通用的调试密钥，和 Android Studio 装的包能互相覆盖。调试密钥签的包上不了商店 */
function signing(t: AndroidToolchain, log: (s: string) => void): string[] {
  const own = process.env.KUAW_ANDROID_KEYSTORE?.trim();
  if (own) {
    if (!existsSync(own)) throw Error(`KUAW_ANDROID_KEYSTORE 指的文件不存在：${own}`);
    if (!process.env.KUAW_ANDROID_KEYSTORE_PASS) throw Error('设了 KUAW_ANDROID_KEYSTORE，还要用 KUAW_ANDROID_KEYSTORE_PASS 给密码');
    const alias = process.env.KUAW_ANDROID_KEY_ALIAS?.trim();
    return ['--ks', own, '--ks-pass', 'env:KUAW_ANDROID_KEYSTORE_PASS', ...(alias ? ['--ks-key-alias', alias] : [])];
  }
  const ks = join(homedir(), '.android/debug.keystore');
  if (!existsSync(ks)) {
    mkdirSync(dirname(ks), { recursive: true });
    run('生成调试密钥', t.keytool, ['-genkeypair', '-keystore', ks, '-storepass', 'android', '-keypass', 'android', '-alias', 'androiddebugkey', '-keyalg', 'RSA', '-keysize', '2048', '-validity', '10950', '-dname', 'CN=Android Debug,O=Android,C=US']);
    log(`已生成安卓调试密钥 ${ks}`);
  }
  return ['--ks', ks, '--ks-pass', 'pass:android'];
}

/** Kotlin 和 R8 占了大半时间，而平时多半只改界面。输入一样就用上次的 DEX，每个应用只留一份 */
function dexFor(m: ReleaseMeta, inputs: readonly (string | Buffer)[], make: (dex: string) => void): string {
  const h = createHash('sha256');
  for (const x of inputs) h.update(`${x.length}\0`).update(x);
  const home = join(BUILD_DIR, 'apk-dex', m.appId), dir = join(home, h.digest('hex').slice(0, 24));
  if (existsSync(join(dir, 'classes.dex'))) return dir;
  const tmp = `${dir}.${process.pid}`;
  mkdirSync(tmp, { recursive: true });
  try { make(tmp); } catch (e) { rmSync(tmp, { recursive: true, force: true }); throw e; }
  for (const old of readdirSync(home)) if (join(home, old) !== tmp && !/\.\d+$/.test(old)) rmSync(join(home, old), { recursive: true, force: true });
  renameSync(tmp, dir);
  return dir;
}

function compile(m: ReleaseMeta, andDir: string, t: AndroidToolchain, libs: AndroidLib[], out: string, work: string, log: (s: string) => void): void {
  const main = join(andDir, 'app/src/main'), pkg = androidPackageOf(m.appId), { minSdk, targetSdk } = m.app.android;
  const dir = (n: string) => { const d = join(work, n); mkdirSync(d, { recursive: true }); return d; };
  const gen = dir('gen'), classes = dir('classes'), merged = join(work, 'AndroidManifest.xml'), resApk = join(work, 'res.apk'), resZip = join(work, 'res.zip');

  // Gradle 会自己补包名和替换 ${applicationId}，这里没有 Gradle，要自己来
  writeFileSync(merged, readFileSync(join(main, 'AndroidManifest.xml'), 'utf8').replace('<manifest ', `<manifest package="${pkg}" `).replaceAll('${applicationId}', pkg));
  run('编译资源', t.aapt2, ['compile', '--dir', join(main, 'res'), '-o', resZip]);
  run('链接资源', t.aapt2, ['link', '-I', t.androidJar, '--manifest', merged, '--java', gen, '--proguard', join(work, 'aapt.pro'), '--min-sdk-version', `${minSdk}`, '--target-sdk-version', `${targetSdk}`,
    '--version-code', `${parseSemverNumbers(m.version).versionCode}`, '--version-name', m.version, ...(existsSync(join(main, 'assets')) ? ['-A', join(main, 'assets')] : []), '-o', resApk, resZip]);

  const kt = files(join(main, 'java'), /\.(kt|java)$/), jars = libs.map(l => l.jar);
  const gens = files(gen, /\.java$/), rules = join(work, 'keep.pro');
  // 不混淆：崩溃日志能直接看懂。没用到的代码照样会删
  writeFileSync(rules, [readFileSync(join(andDir, 'app/proguard-rules.pro'), 'utf8'), readFileSync(join(work, 'aapt.pro'), 'utf8').replace(/^#.*$/gm, ''), ...libs.map(l => l.rules), '-dontobfuscate', '-dontwarn androidx.annotation.**', '-dontwarn org.jetbrains.annotations.**', ''].join('\n'));
  // 编的是拷进工程的副本，报错里要换成应用自己那份的路径，不然会改错文件，下次出包又被盖掉
  const own = m.app.android.overlay, runSrc = (...a: Parameters<typeof run>) => {
    try { run(...a); } catch (e) {
      let s = (e as Error).message;
      for (const f of kt) { const src = join(own, relative(main, f)); if (own && existsSync(src)) s = s.replaceAll(f, src); }
      throw Error(s);
    }
  };
  const dex = dexFor(m, [`${minSdk}`, t.androidJar, t.d8Jar, t.kotlin.home, readFileSync(rules), ...[...kt, ...gens].map(f => readFileSync(f)), ...jars.map(f => readFileSync(f))], dex => {
    log(`编译 ${kt.length} 个 Kotlin / Java 文件`);
    // R.java 里的常量 Kotlin 直接从源码读，不用先过一遍 javac。警告不挡路，只有出错才显示
    runSrc('编译 Kotlin 代码', t.java, ['-Xmx1g', '-cp', t.kotlin.compiler, 'org.jetbrains.kotlin.cli.jvm.K2JVMCompiler', '-kotlin-home', t.kotlin.home,
      '-jvm-target', '17', '-no-jdk', '-no-reflect', '-nowarn', '-cp', [t.androidJar, ...jars].join(delimiter), '-d', classes, ...kt, gen]);
    const java = [...gens, ...kt.filter(f => f.endsWith('.java'))];
    if (java.length) runSrc('编译 Java 代码', join(dirname(t.java), 'javac'), ['--release', '17', '-encoding', 'UTF-8', '-nowarn', '-cp', [t.androidJar, classes, ...jars].join(delimiter), '-d', classes, ...java]);

    run('生成 DEX 文件', t.java, ['-cp', t.d8Jar, 'com.android.tools.r8.R8', '--release', '--min-api', `${minSdk}`, '--lib', t.androidJar, '--pg-conf', rules, '--output', dex, ...files(classes, /\.class$/), ...jars, t.kotlin.stdlib]);
  });

  const aligned = join(work, 'aligned.apk');
  writeFileSync(aligned, zip([
    ...unzip(readFileSync(resApk)).map(e => ({ name: e.name, data: e.data, store: e.method === 0, align: e.method === 0 ? 4 : 0 })),
    ...files(dex, /\.dex$/).map(f => ({ name: f.split(/[/\\]/).at(-1)!, data: readFileSync(f) })),
    // 不压缩且按 16 KB 对齐，系统才能从安装包里直接映射，不用先解压一份到手机上
    ...files(join(main, 'jniLibs/arm64-v8a'), /\.so$/).map(f => ({ name: `lib/arm64-v8a/${f.split(/[/\\]/).at(-1)!}`, data: readFileSync(f), mode: 0o755, store: true, align: 16384 })),
  ]));
  mkdirSync(dirname(out), { recursive: true });
  run('签名', t.java, ['-jar', t.apksignerJar, 'sign', ...signing(t, log), '--min-sdk-version', `${minSdk}`, '--v1-signing-enabled', `${minSdk < 24}`, '--v2-signing-enabled', 'true', '--v3-signing-enabled', 'true', '--v4-signing-enabled', 'false', '--out', out, aligned]);
}

/** 只看成品 APK，不信中间产物。每一条都对应一种“装得上但用不了”的情况 */
function auditApk(file: string, m: ReleaseMeta, t: AndroidToolchain, main: string, work: string): ApkResult['checks'] {
  const bytes = readFileSync(file), entries = unzip(bytes), pkg = androidPackageOf(m.appId), checks: ApkResult['checks'] = [], bad: string[] = [];
  const check = (name: string, ok: boolean, got: string) => { checks.push({ name, got }); if (!ok) bad.push(`${name}：${got}`); };
  const get = (n: string) => entries.find(e => e.name === n) ?? (() => { throw Error(`安装包里没有 ${n}`); })();
  const so = join(work, 'audit.so'), soEntry = get('lib/arm64-v8a/libkuaw.so'), arsc = get('resources.arsc');
  writeFileSync(so, soEntry.data);

  const elf = auditElf(so);
  check('原生库是 arm64', !!elf.arm64, elf.arch ?? '');
  check('原生库段对齐 16384', elf.pageAlign === 16384, `${elf.pageAlign}`);
  check('只依赖安卓自带的库', elf.libs.length > 0 && !elf.bad.length, elf.libs.join(' '));
  // 每个外部符号都要能在最低支持的 Bionic 里找到，否则装得上、一打开就报 cannot locate symbol
  const syms = (f: string, undef: boolean) => run('读符号表', t.readelf, ['--dyn-syms', '--wide', f]).split('\n').map(l => l.trim().split(/\s+/)).filter(c => c.length >= 8 && /^\d+:$/.test(c[0]!) && (c[6] === 'UND') === undef);
  const prebuilt = join(t.ndk, 'toolchains/llvm/prebuilt'), bionic = join(prebuilt, readdirSync(prebuilt).find(d => !d.startsWith('.'))!, 'sysroot/usr/lib/aarch64-linux-android/24');
  const have = new Set(elf.libs.map(l => join(bionic, l)).filter(existsSync).flatMap(f => syms(f, false).map(c => c[7]!.split('@')[0]!)));
  const need = syms(so, true).filter(c => c[4] !== 'WEAK').map(c => c[7]!.split('@')[0]!), lost = need.filter(s => !have.has(s));
  check('外部符号 Android 7 起都有', need.length > 50 && !lost.length, lost.length ? `缺 ${lost.join(' ')}` : `${need.length} 个`);
  // Kotlin 里声明了、库里却没有的 JNI 方法，要等调到那一行才闪退。应用自己的 C 扩展也一起查
  const exported = syms(so, false).map(c => c[7]!), mangle = (x: string) => x.replaceAll('_', '_1').replaceAll('.', '_');
  const jni = files(join(main, 'java'), /\.(kt|java)$/).flatMap(f => {
    const code = readFileSync(f, 'utf8'), where = /^package\s+([\w.]+)/m.exec(code)?.[1] ?? '';
    if (f.endsWith('KuawPlugins.kt') && !m.app.android.plugins.length) return []; // 没用插件就没编那个桥，也不会调到
    return [...code.matchAll(/^[^/\n"]*\b(?:external fun|native [\w.<>\[\]]+) (\w+)\(/gm)].map(x => [`Java_${mangle(where)}_`, `_${mangle(x[1]!)}`] as const);
  });
  const orphan = jni.filter(([a, z]) => !exported.some(n => n.startsWith(a) && n.endsWith(z))).map(([a, z]) => `${a}…${z}`);
  check('JNI 方法两头对得上', jni.length > 10 && !orphan.length, orphan.length ? `库里没有 ${orphan.join(' ')}` : `${jni.length} 个`);

  check('原生库没压缩且按 16 KB 对齐', soEntry.method === 0 && soEntry.dataOffset % 16384 === 0, `偏移 ${soEntry.dataOffset}`);
  check('resources.arsc 没压缩且按 4 字节对齐', arsc.method === 0 && arsc.dataOffset % 4 === 0, `偏移 ${arsc.dataOffset}`);
  const za = spawnSync(t.zipalign, ['-c', '-p', '4', file], { encoding: 'utf8' });
  check('zipalign 官方校验', za.status === 0, za.status === 0 ? '通过' : `${za.stdout}${za.stderr}`.trim());
  // 按 Android 7 校验：按 11 以上校验时它只看 v3，v2 有没有签对不说
  const sig = run('校验签名', t.java, ['-jar', t.apksignerJar, 'verify', '--verbose', '--print-certs', '--min-sdk-version', `${Math.max(24, m.app.android.minSdk > 27 ? 24 : m.app.android.minSdk)}`, file]);
  check('v2 和 v3 签名有效', ['v2', 'v3'].every(v => new RegExp(`Verified using ${v} scheme[^\\n]*: true`).test(sig)), `证书 ${/certificate SHA-256 digest: (\S{16})/.exec(sig)?.[1] ?? '读不到'}`);

  const dex = Buffer.concat(entries.filter(e => /^classes\d*\.dex$/.test(e.name)).map(e => e.data));
  const miss = [`${pkg}.MainActivity`, 'dev.kuaw.KuawView', 'dev.kuaw.KuawFileProvider', ...m.app.android.plugins].filter(c => !dex.includes(`L${c.replaceAll('.', '/')};`));
  check('入口类和插件类都在', !miss.length, miss.length ? `缺 ${miss.join(' ')}` : `DEX ${(dex.length / 1024).toFixed(0)} KB`);
  const badge = run('读包信息', t.aapt2, ['dump', 'badging', file]);
  check('包名与版本', badge.includes(`name='${pkg}'`) && badge.includes(`versionName='${m.version}'`), /package: name='[^']+' versionCode='\d+' versionName='[^']+'/.exec(badge)?.[0].slice(9) ?? '');
  check('没有本机路径', !entries.some(e => e.data.includes(Buffer.from(homedir()))), '查不到主目录');
  if (bad.length) throw Error(`安装包有问题，没有通过审计：\n${bad.map(b => `  ${b}`).join('\n')}`);
  return checks;
}

export async function buildApk(o: ApkOptions): Promise<ApkResult> {
  const log = o.log ?? console.log, m = readMeta({ dir: o.dir, exts: o.exts as string[] | undefined }), t0 = performance.now();
  const t = await androidToolchain(log), libs = await fetchLibs(m.app.android.dependencies);
  // 已经用 kuaw eject 导出过、手改过的工程就接着用它，改动算数；没导出过就在缓存目录里生成，不往项目里塞东西
  const own = existsSync(join(m.app.dir, 'android/app/src/main/AndroidManifest.xml')), root = own ? m.app.dir : join(BUILD_DIR, 'apk', m.appId), andDir = join(root, 'android');
  const before = process.env.ANDROID_NDK_HOME;
  process.env.ANDROID_NDK_HOME = t.ndk;
  try { await eject({ dir: o.dir, target: 'android', out: root, exts: o.exts as string[] | undefined, force: !own, syncOnly: own, quiet: true }); } finally {
    if (before === undefined) delete process.env.ANDROID_NDK_HOME; else process.env.ANDROID_NDK_HOME = before;
  }
  mkdirSync(join(BUILD_DIR, 'gen'), { recursive: true });
  const work = mkdtempSync(join(BUILD_DIR, 'gen/apk-')), pkg = androidPackageOf(m.appId), file = resolve(o.out ?? join(DIST, `${m.bin}-${m.version}-arm64-v8a.apk`));
  try {
    compile(m, andDir, t, libs, file, work, log);
    const checks = auditApk(file, m, t, join(andDir, 'app/src/main'), work), bytes = readFileSync(file).length;
    log(`${checks.map(c => `通过  ${c.name}：${c.got}`).join('\n')}\n${file}\n${bytes} 字节（${(bytes / 1024 / 1024).toFixed(2)} MB），${((performance.now() - t0) / 1000).toFixed(1)} 秒`);
    if (o.install || o.run) installApk(t, file, pkg, o, log);
    return { file, packageId: pkg, bytes, checks };
  } finally { rmSync(work, { recursive: true, force: true }); }
}

function installApk(t: AndroidToolchain, file: string, pkg: string, o: ApkOptions, log: (s: string) => void): void {
  const adb = existsSync(t.adb) ? t.adb : 'adb', rows = run('查询设备', adb, ['devices']).split('\n').slice(1).map(l => l.trim().split(/\s+/)).filter(r => r.length === 2);
  const ready = rows.filter(r => r[1] === 'device').map(r => r[0]!);
  if (!ready.length) throw Error(rows.length ? `手机接上了但用不了（${rows.map(r => `${r[0]} ${r[1]}`).join('，')}）。unauthorized 是要在手机上点“允许 USB 调试”` : '没有接上手机或模拟器。打开手机的“USB 调试”再插线');
  if (!o.device && ready.length > 1) throw Error(`接了 ${ready.length} 台设备，用 --device 指定一台：${ready.join('、')}`);
  const on = ['-s', o.device ?? ready[0]!], user = run('查询当前用户', adb, [...on, 'shell', 'am', 'get-current-user']).trim();
  // 不写 --user 的话，adb 会给手机上每个空间都装一份，工作资料里也会冒出一个
  const r = spawnSync(adb, [...on, 'install', '-r', '--user', user, file], { encoding: 'utf8' }), said = `${r.stdout}${r.stderr}`;
  if (r.status !== 0 || !/^Success/m.test(said)) {
    if (said.includes('UPDATE_INCOMPATIBLE')) throw Error(`手机上已有的 ${pkg} 是用另一把密钥签的，不能覆盖。换回原来的密钥；或者先卸载它，里面的数据会一起删掉`);
    if (said.includes('VERSION_DOWNGRADE')) throw Error(`手机上装的版本更新，不能降级。把 package.json 的 version 改大`);
    throw Error(`安装失败：${said.trim()}`);
  }
  log(`已安装到 ${on[1]}`);
  if (o.run) { run('启动', adb, [...on, 'shell', 'am', 'start', '--user', user, '-n', `${pkg}/.MainActivity`]); log('已启动'); }
}
