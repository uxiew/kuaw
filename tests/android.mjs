// kuaw apk 与应用自己的安卓部分（kuaw.android、overlay、Kotlin 插件）。
// 前两段不需要安卓工具，哪都能跑；第三段要 Android SDK 和 Kotlin 编译器，没有就跳过并说明。真机自检见 tests/fixtures/android/src/main.ts。
import { spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { buildApk } from '../packages/cli/src/android/apk.ts';
import { parseFragment } from '../packages/cli/src/android/overlay.ts';
import { ANDROID_CACHE, detectAndroidNdkDir, fetchLibs, findJdk, findKotlin } from '../packages/cli/src/android/toolchain.ts';
import { unzip, zip } from '../packages/cli/src/archive.ts';
import { readApp } from '../packages/cli/src/compiler.ts';
import { applyAndroidConfig } from '../packages/cli/src/android/overlay.ts';
import { detectAndroidSdkDir, findAndroidBuildToolsDir } from '../packages/cli/src/eject/sdk.ts';
import { eject } from '../packages/cli/src/eject.ts';
import { readMeta } from '../packages/cli/src/release.ts';
import { BUILD_DIR, check, finish, note, ROOT, TMP } from './lib.mjs';

const app = join(TMP, `android-app-${process.pid}`), out = join(TMP, `android-out-${process.pid}`), dir = join(out, 'android'), main = join(dir, 'app/src/main');
cpSync(join(ROOT, 'tests/fixtures/android'), app, { recursive: true });
const pkg = JSON.parse(readFileSync(join(app, 'package.json'), 'utf8')), save = change => { const p = structuredClone(pkg); change(p.kuaw.android); writeFileSync(join(app, 'package.json'), JSON.stringify(p)); };
const read = f => readFileSync(join(dir, f), 'utf8'), fails = async fn => { try { await fn(); return ''; } catch (e) { return e.message; } };

// ---------- 1. 合并应用自己的安卓部分 ----------
await eject({ dir: app, target: 'android', out, quiet: true });
const files = ['app/src/main/AndroidManifest.xml', 'app/build.gradle.kts', 'app/proguard-rules.pro'], first = files.map(read), [mf, gradle, rules] = first;
check('清单片段：权限放到 <application> 外面，组件放进里面，属性覆盖模板里的',
  mf.indexOf('android.permission.VIBRATE') > 0 && mf.indexOf('android.permission.VIBRATE') < mf.indexOf('<application') && mf.indexOf('dev.kuaw.probe.note') > mf.indexOf('<application') &&
  /<application[^>]*android:allowBackup="false"/.test(mf) && (mf.match(/allowBackup/g) ?? []).length === 1, mf);
check('插件登记进清单，混淆时保留，minSdk 和版本号写进 Gradle',
  mf.includes('<meta-data android:name="dev.kuaw.probe.ProbePlugin" android:value="dev.kuaw.plugin" />') && rules.includes('-keep class dev.kuaw.probe.ProbePlugin') && gradle.includes('minSdk = 26') && gradle.includes('versionName = "1.2.3"'), { gradle, rules });
check('用了插件就自动编进 Kotlin 桥', existsSync(join(main, 'cpp/ext/kotlin/ext_kotlin.c')) && read('app/src/main/cpp/CMakeLists.txt').includes('ext_kotlin.c'));
const meta = () => readMeta({ dir: app }), again = () => applyAndroidConfig(meta(), dir, 10203);
again(); again();
check('重复执行结果不变', files.every((f, i) => read(f) === first[i]), files.filter((f, i) => read(f) !== first[i]));
writeFileSync(join(main, 'AndroidManifest.xml'), mf.replace('<application', '<!-- 我手写的 -->\n  <application'));
rmSync(join(app, 'android-overlay/res'), { recursive: true }); rmSync(join(app, 'android-overlay/AndroidManifest.xml'));
save(a => { a.dependencies = { 'com.example:lib:1.0.0': 'ab' }; });
again();
const after = read(files[0]);
check('源头删掉的文件和声明会跟着消失，手写的部分还在', !existsSync(join(main, 'res/values/probe.xml')) && !after.includes('VIBRATE') && after.includes('我手写的') && read(files[1]).includes('implementation("com.example:lib:1.0.0")'), after);
save(() => {});
again();
check('去掉依赖后 Gradle 文件恢复原样', read(files[1]) === gradle);
const act = join(main, 'java/dev/kuaw/probe/MainActivity.kt');
check('旧的 MainActivity 不会转交结果时有提醒', again().length === 0 && (writeFileSync(act, readFileSync(act, 'utf8').replace(/KuawPlugins\.onActivityResult\(/, 'noop(')), again().some(s => s.includes('onActivityResult'))));
check('清单片段：自闭合的 <application/>、引号里有 > 都认得，缺结尾要报错',
  parseFragment('<manifest><application android:label="a > b"/><queries/></manifest>').attrs[0][1] === '"a > b"' && parseFragment('<manifest><application/><queries/></manifest>').top === '<queries/>' &&
  (await fails(() => parseFragment('<manifest><application></manifest>'))).includes('结尾'));
const wrong = [];
for (const [change, want] of [
  [a => { a.plugins = ['dev.kuaw.probe.Missing']; }, '找不到对应的类'], [a => { a.plugins = ['Probe']; }, '类的全名'], [a => { a.minSdk = 19; }, '24 以上'],
  [a => { a.overlay = 'nowhere'; }, '目录不存在'], [a => { a.dependencies = { 'com.example:lib': '' }; }, 'Maven 坐标'],
]) { save(change); const got = await fails(again); if (!got.includes(want)) wrong.push({ want, got }); }
save(() => {});
check('类名、坐标、版本、目录写错时当场说清楚', !wrong.length, wrong);
check('没写 kuaw.android 的应用不受影响', (a => a.minSdk === 24 && a.targetSdk === 35 && !a.overlay && !a.plugins.length)(readApp(join(ROOT, 'examples/hello')).android));

// 依赖的校验值：内容不对要删掉重来，不能留着下次误用。坐标是编的，文件先放好，所以不会联网
const coord = `dev.kuaw.test:lib${process.pid}:1.0.0`, cache = join(ANDROID_CACHE, 'libs', coord.replaceAll(':', '/')), jar = join(cache, `lib${process.pid}.jar`);
const plant = () => { mkdirSync(cache, { recursive: true }); writeFileSync(jar, 'not really a jar'); };
plant();
const noHash = await fails(() => fetchLibs({ [coord]: '' })), goneA = !existsSync(jar), sha = /写成：(\w{64})/.exec(noHash)?.[1];
plant();
const bad = await fails(() => fetchLibs({ [coord]: '0'.repeat(64) })), goneB = !existsSync(jar);
plant();
const good = await fetchLibs({ [coord]: sha });
check('依赖没写校验值时给出算好的值，写错时删掉文件，写对才用', goneA && goneB && !!sha && bad.includes('校验不符') && good[0].jar === jar, { noHash, bad });
rmSync(join(ANDROID_CACHE, 'libs/dev.kuaw.test'), { recursive: true, force: true });
check('unzip 读回 zip 写的内容和对齐', (b => b[0].data.toString() === 'aaaa' && b[1].data.equals(Buffer.alloc(9000, 7)) && b[1].method === 0 && b[1].dataOffset % 16384 === 0)(unzip(zip([{ name: 'a', data: Buffer.from('aaaa') }, { name: 'b.so', data: Buffer.alloc(9000, 7), store: true, align: 16384 }]))));

// ---------- 2. JS 这头 ----------
const { defineKotlinPlugin } = await import('../packages/native/src/kotlin.ts');
const calls = [];
const off = defineKotlinPlugin('probe', { mock: { add: ({ a, b }) => a + b } });
check('不在安卓上走 mock，没写的方法报 UNSUPPORTED', off.native === false && await off.call('add', { a: 1, b: 2 }) === 3 && await off.call('nope').catch(e => e.code) === 'UNSUPPORTED');
globalThis.kuaw = {
  extList: () => JSON.stringify([{ name: 'kotlin', version: '1.0.0', methods: ['call', 'callSerial'] }]),
  extAsync: (id, ext, how, text) => { calls.push([ext, how, text]); queueMicrotask(() => (text.includes('\nbad\n') ? kuaw.onext(id, false, 'TOO_LOUD\n第一行\n第二行', null) : kuaw.onext(id, true, text.slice(text.indexOf('\n', text.indexOf('\n') + 1) + 1) || 'null', null))); return true; },
};
const on = defineKotlinPlugin('probe', { serial: ['write'] }), tricky = { s: '换行\n制表\t引号"😀' };
const back = await on.call('echo', tricky), nil = await on.call('write'), err = await on.call('bad').catch(e => e);
check('在安卓上按「插件、方法、JSON」发给原生，排队的方法走串行通道，错误拆出 code',
  back.s === tricky.s && nil === null && on.native && calls[0].join('|') === `kotlin|call|probe\necho\n${JSON.stringify(tricky)}` && calls[1][1] === 'callSerial' && err.code === 'TOO_LOUD' && err.message === '第一行\n第二行', { calls, err });
delete globalThis.kuaw;

// ---------- 3. 真的出包 ----------
const sdk = detectAndroidSdkDir(), need = [[!sdk || !findAndroidBuildToolsDir(sdk), 'Android SDK'], [!detectAndroidNdkDir(sdk), 'NDK'], [await fails(findKotlin), 'Kotlin 编译器'], [await fails(findJdk), 'Java']].filter(([no]) => no).map(([, n]) => n);
if (need.length) note(`这台机器没有 ${need.join('、')}，跳过真实出包`);
else {
  rmSync(app, { recursive: true }); cpSync(join(ROOT, 'tests/fixtures/android'), app, { recursive: true });
  const id = `dev.kuaw.t${process.pid}`, p = structuredClone(pkg); p.kuaw.appId = id; writeFileSync(join(app, 'package.json'), JSON.stringify(p));
  const kt = join(app, 'android-overlay/java/dev/kuaw/probe/ProbePlugin.kt'), code = readFileSync(kt, 'utf8').replace('import dev.kuaw.KuawPlugin\n', `import dev.kuaw.KuawPlugin\nimport ${id}.R\n`); // 资源类 R 在 appId 那个包里
  writeFileSync(kt, code);
  const file = join(out, 'a.apk'), build = async () => { const lines = [], t = performance.now(), r = await buildApk({ dir: app, out: file, log: s => lines.push(s) }); return { r, ms: performance.now() - t, kotlin: lines.some(l => l.startsWith('编译 ')) }; };
  const one = await build(), names = unzip(readFileSync(file)).map(e => e.name);
  note(`第一次 ${(one.ms / 1000).toFixed(1)} 秒，${(one.r.bytes / 1024 / 1024).toFixed(2)} MB`);
  check('真 NDK、真 Kotlin 编译器出的签名安装包通过全部成品审计', one.r.checks.length >= 12 && one.kotlin && names.includes('classes.dex') && names.includes('lib/arm64-v8a/libkuaw.so'), one.r.checks);
  const dump = spawnSync(join(findAndroidBuildToolsDir(sdk), 'dexdump'), ['-d', file], { encoding: 'utf8', maxBuffer: 256 << 20 }).stdout, from = dump.indexOf("'Ldev/kuaw/probe/ProbePlugin;'"), to = dump.indexOf('Class descriptor', from + 40);
  const crash = code.split('\n').findIndex(l => l.includes('没接住的异常')) + 1;
  check('崩溃日志里的行号就是源码的行号', from > 0 && dump.slice(from, to > 0 ? to : undefined).includes(`line=${crash}\n`), { crash });
  writeFileSync(join(app, 'src/main.ts'), readFileSync(join(app, 'src/main.ts'), 'utf8').replace('自检中…', '只改了界面'));
  const two = await build();
  note(`只改界面再出一次 ${(two.ms / 1000).toFixed(1)} 秒`);
  check('只改界面时不重编 Kotlin', !two.kotlin);
  writeFileSync(kt, `${code}\nval broken: Int = "不是数字"\n`);
  const said = await fails(build);
  check('Kotlin 写错时指到应用自己的源文件和行号，不是拷出去的副本', said.includes(`${kt}:${code.split('\n').length + 1}`), said.slice(0, 600));
  for (const d of ['apk', 'apk-dex']) rmSync(join(BUILD_DIR, d, id), { recursive: true, force: true });
}
for (const d of [app, out]) rmSync(d, { recursive: true, force: true });
finish();
