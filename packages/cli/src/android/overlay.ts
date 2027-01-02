// 把应用自己的安卓部分（清单片段、Kotlin 代码、资源、依赖、混淆规则）合进导出的工程。
// 首次导出和每次 --sync 都会执行，结果只由 package.json 和 overlay 目录决定，所以重复执行不会越加越多；工程里手改的其他部分保留。
import { existsSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { join, relative } from 'node:path';
import type { ReleaseMeta } from '../release.ts';
import { putFile } from '../eject/sdk.ts';

const RECORD = '.kuaw-overlay.json';
const walk = (d: string): string[] => (existsSync(d) ? readdirSync(d).filter(n => n !== '.DS_Store').sort().flatMap(n => (statSync(join(d, n)).isDirectory() ? walk(join(d, n)) : [join(d, n)])) : []);

function edit(file: string, change: (s: string) => string): void {
  if (!existsSync(file)) return;
  const old = readFileSync(file, 'utf8'), now = change(old);
  if (now !== old) writeFileSync(file, now);
}
/** 两行标记之间的内容归 kuaw 管，每次整段换掉 */
const marks = { xml: ['<!-- kuaw:', ' -->'], code: ['// kuaw:', ''], rules: ['# kuaw:', ''] } as const;
const block = (kind: keyof typeof marks, name: string, body: string) => {
  const [a, z] = marks[kind];
  return `${a}${name} 开始${z}\n${body}\n${a}${name} 结束${z}`;
};
const strip = (s: string) => s.replace(/\n[ \t]*(?:<!-- |\/\/ |# )kuaw:(\S+) 开始(?: -->)?\n[\s\S]*?\n[ \t]*(?:<!-- |\/\/ |# )kuaw:\1 结束(?: -->)?/g, '');

interface Fragment { top: string; inside: string; attrs: [string, string][] }
/** 清单片段是一份普通的 AndroidManifest.xml：<application> 外面的放到外面，里面的并进去，它自己的属性覆盖模板里的 */
export function parseFragment(xml: string): Fragment {
  const open = /<manifest\b[^>]*>/.exec(xml), end = xml.lastIndexOf('</manifest>');
  if (!open || end < 0) throw Error('要有一对完整的 <manifest> 标签');
  const body = xml.slice(open.index + open[0].length, end), app = /<application\b((?:[^>"']|"[^"]*"|'[^']*')*?)(\/?)>/.exec(body);
  if (!app) return { top: body.trim(), inside: '', attrs: [] };
  const from = app.index + app[0].length, close = app[2] ? from : body.indexOf('</application>', from);
  if (close < 0) throw Error('<application> 没有写结尾');
  const after = app[2] ? from : close + '</application>'.length;
  return {
    top: `${body.slice(0, app.index).trim()}\n${body.slice(after).trim()}`.trim(),
    inside: body.slice(from, close).trim(),
    attrs: [...app[1]!.matchAll(/([\w:]+)\s*=\s*("[^"]*"|'[^']*')/g)].map(m => [m[1]!, m[2]!]),
  };
}

/** @return 要告诉用户的事 */
export function applyAndroidConfig(m: ReleaseMeta, andDir: string, versionCode: number): string[] {
  const { overlay, minSdk, targetSdk, plugins, dependencies } = m.app.android, main = join(andDir, 'app/src/main');

  // 上次放进来、这次源头已经没有的文件要删掉，不然删了的类还会继续编进安装包
  const record = join(andDir, RECORD), before: string[] = existsSync(record) ? JSON.parse(readFileSync(record, 'utf8')) : [];
  const now = ['java', 'res', 'assets'].flatMap(d => walk(join(overlay || '/nonexistent', d))).map(f => relative(overlay, f).replaceAll('\\', '/'));
  for (const f of before) if (!now.includes(f)) rmSync(join(main, f), { force: true });
  for (const f of now) putFile(main, f, readFileSync(join(overlay, f)));
  if (now.length) putFile(andDir, RECORD, `${JSON.stringify(now, null, 1)}\n`);
  else rmSync(record, { force: true });

  const fragFile = overlay && join(overlay, 'AndroidManifest.xml');
  let frag: Fragment = { top: '', inside: '', attrs: [] };
  if (fragFile && existsSync(fragFile)) {
    try { frag = parseFragment(readFileSync(fragFile, 'utf8')); } catch (e) { throw Error(`${fragFile}：${(e as Error).message}`); }
  }
  const metas = plugins.map(c => `<meta-data android:name="${c}" android:value="dev.kuaw.plugin" />`);
  const inside = [...metas, frag.inside].filter(Boolean).join('\n    ');
  edit(join(main, 'AndroidManifest.xml'), old => {
    let s = strip(old);
    const at = s.search(/\n[ \t]*<application\b/), end = s.lastIndexOf('</application>');
    if (at < 0 || end < 0) throw Error(`${join(main, 'AndroidManifest.xml')} 里没有 <application>，合不进去`);
    if (inside) s = `${s.slice(0, s.lastIndexOf('\n', end))}\n    ${block('xml', '组件', `    ${inside}`).replaceAll('\n<!--', '\n    <!--')}${s.slice(s.lastIndexOf('\n', end))}`;
    if (frag.top) s = `${s.slice(0, at)}\n  ${block('xml', '声明', `  ${frag.top}`).replaceAll('\n<!-- kuaw', '\n  <!-- kuaw')}${s.slice(at)}`;
    return s.replace(/<application\b(?:[^>"']|"[^"]*"|'[^']*')*>/, tag => frag.attrs.reduce((t, [k, v]) => {
      const re = new RegExp(`(\\s${k}\\s*=\\s*)("[^"]*"|'[^']*')`);
      return re.test(t) ? t.replace(re, (_, a) => `${a}${v}`) : t.replace(/<application\b/, `<application\n    ${k}=${v}`);
    }, tag));
  });

  // Gradle 工程也改成同样的版本和依赖：kuaw apk 和 Android Studio 两条路编出来的东西要一致
  const deps = Object.keys(dependencies).map(c => `  implementation(${JSON.stringify(c)})`).join('\n');
  edit(join(andDir, 'app/build.gradle.kts'), s => {
    const out = strip(s).trimEnd()
      .replace(/minSdk = \d+/, `minSdk = ${minSdk}`).replace(/targetSdk = \d+/, `targetSdk = ${targetSdk}`)
      .replace(/versionCode = \d+/, `versionCode = ${versionCode}`).replace(/versionName = "[^"]*"/, `versionName = ${JSON.stringify(m.version)}`);
    return deps ? `${out}\n${block('code', '依赖', `dependencies {\n${deps}\n}`)}\n` : `${out}\n`;
  });

  const ruleFile = overlay && join(overlay, 'proguard-rules.pro');
  const rules = [...plugins.map(c => `-keep class ${c} { <init>(); }`), ruleFile && existsSync(ruleFile) ? readFileSync(ruleFile, 'utf8').trim() : ''].filter(Boolean).join('\n');
  edit(join(andDir, 'app/proguard-rules.pro'), s => (rules ? `${strip(s).trimEnd()}\n${block('rules', '应用', rules)}\n` : `${strip(s).trimEnd()}\n`));
  // 插件写在哪个包都行，但类名拼错要现在就说，不能等到手机上闪退
  const kt = walk(join(main, 'java')).filter(f => /\.(kt|java)$/.test(f)).map(f => readFileSync(f, 'utf8'));
  for (const c of plugins) {
    const dot = c.lastIndexOf('.'), name = c.slice(dot + 1), where = c.slice(0, dot);
    if (!kt.some(s => new RegExp(`^package\\s+${where.replaceAll('.', '\\.')}\\s*;?\\s*$`, 'm').test(s) && new RegExp(`\\bclass\\s+${name}\\b`).test(s))) {
      throw Error(`kuaw.android.plugins 里的 ${c} 找不到对应的类。代码放在 ${overlay || 'android-overlay'}/java/ 下，开头写 package ${where}`);
    }
  }
  // --sync 不动手改过的 MainActivity，所以旧工程里没有转交结果的那几行
  return plugins.length && !kt.some(s => s.includes('KuawPlugins.onActivityResult(') && !s.includes('object KuawPlugins'))
    ? ['MainActivity 没有把结果转交给 Kotlin 插件，startForResult 和 requestPermissions 会一直等到超时。在 onActivityResult 里调 KuawPlugins.onActivityResult(…)，在 onRequestPermissionsResult 里调 KuawPlugins.onPermissionsResult(…)；没手改过 MainActivity 的话，用 kuaw eject android --force 重新导出最省事。']
    : [];
}
