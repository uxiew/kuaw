// 打 Windows 真 CEF 验收包。在 macOS 或 Linux 上跑：
//   node packages/ext-webview-cef/scripts/fetch-cef.mjs --platform win32-x64
//   KUAW_CEF_DIR=<它打印的目录> node tests/windows-cef/build.mjs
// 还要用到 Monaco，由 tests/verify-real-cef.mjs 下载（跑过一次就有）。产物在 BUILD_DIR/dist/cef-win-check/，整个文件夹拷到 Windows 上。
import { createHash } from 'node:crypto';
import { copyFileSync, cpSync, existsSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join, relative } from 'node:path';
import { fileURLToPath } from 'node:url';
import { audit, BUILD_DIR } from '../../native/scripts/build-native.mjs';
import { compileC, stagePhase5Packages } from '../../native/scripts/phase5-exts.mjs';
import { initProject } from '../../packages/cli/src/init.ts';
import { release } from '../../packages/cli/src/release.ts';

const HERE = fileURLToPath(new URL('.', import.meta.url)), OUT = join(BUILD_DIR, 'dist/cef-win-check'), W = join(BUILD_DIR, `test/cef-win-${process.pid}`), app = join(W, 'cef-check');
const deps = join(BUILD_DIR, 'test-deps'), monaco = existsSync(deps) ? readdirSync(deps).filter(d => d.startsWith('monaco-') && existsSync(join(deps, d, 'package/min/vs/loader.js'))).map(d => join(deps, d, 'package'))[0] : undefined;
if (!monaco) throw Error('没有 Monaco：先在 macOS 上跑一次 tests/verify-real-cef.mjs，它会下载');
if (!process.env.KUAW_CEF_DIR) throw Error('用 KUAW_CEF_DIR 指向 Windows 版的 CEF');
for (const d of [OUT, W]) rmSync(d, { recursive: true, force: true });
mkdirSync(OUT, { recursive: true });
process.on('exit', () => rmSync(W, { recursive: true, force: true }));

initProject({ dir: app, title: 'CEF 验收', width: 1100, height: 720 });
writeFileSync(join(app, 'package.json'), JSON.stringify({ name: 'cef-check', version: '1.0.0', type: 'module', kuaw: { title: 'CEF 验收', appId: 'com.example.cefcheck', width: 1100, height: 720, extensions: ['webview'] }, dependencies: { '@kuaw/vue': '*', '@kuaw-ext/webview-cef': '*' } }));
rmSync(join(app, 'src'), { recursive: true });
mkdirSync(join(app, 'src'));
writeFileSync(join(app, 'src/main.ts'), `import ${JSON.stringify(join(HERE, 'main.ts'))};\n`);
await Promise.all([
  stagePhase5Packages(join(app, 'node_modules'), { target: 'windows', arch: 'x64', plugins: ['webview_cef'] }),
  compileC({ srcs: [join(HERE, 'serve.c')], out: join(OUT, 'serve.exe'), kind: 'exe', target: 'windows', libs: ['-lws2_32'] }),
]);
const { files } = await release({ dir: app, target: 'windows', arch: 'x64', out: join(W, 'rel') }); // 走真的发布流程，验的就是用户会拿到的那个 .zip
const zip = files.find(f => f.endsWith('.zip')), exe = files.find(f => f.endsWith('.exe'));
for (const f of [exe, join(OUT, 'serve.exe')]) { const a = audit(f); if (a.bad.length || a.leak) throw Error(`${f} 审计不过：${JSON.stringify(a)}`); }
copyFileSync(zip, join(OUT, 'cef-check-1.0.0-windows-x64.zip'));
cpSync(join(HERE, 'web'), join(OUT, 'web'), { recursive: true });
cpSync(join(monaco, 'min/vs'), join(OUT, 'web/monaco/vs'), { recursive: true });
copyFileSync(join(monaco, 'LICENSE'), join(OUT, 'web/monaco/LICENSE'));
writeFileSync(join(OUT, 'check.ps1'), `\ufeff${readFileSync(join(HERE, 'check.ps1'), 'utf8').replace(/\r?\n/g, '\r\n')}`); // PowerShell 5.1 没有 BOM 就按系统编码读，中文全乱
copyFileSync(join(HERE, 'STEPS.md'), join(OUT, '验收步骤.md'));
const walk = d => readdirSync(d, { withFileTypes: true }).flatMap(e => (e.isDirectory() ? walk(join(d, e.name)) : [join(d, e.name)]));
const list = walk(OUT).map(f => `${createHash('sha256').update(readFileSync(f)).digest('hex')}  ${relative(OUT, f).replaceAll('\\', '/')}`).filter(l => !l.endsWith('.md')).sort((a, b) => (a.slice(66) < b.slice(66) ? -1 : 1));
writeFileSync(join(OUT, 'SHA256SUMS.txt'), `${list.join('\n')}\n`);
console.log(`${OUT}\n${list.length + 2} 个文件，${(walk(OUT).reduce((n, f) => n + readFileSync(f).length, 0) / 1048576).toFixed(0)} MB`);
