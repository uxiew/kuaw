// kuaw init 零样板脚手架端到端门禁：
// 1. 一键在外部空目录生成纯 ESM + Vue 3 SFC + 零 Babel .tsx + VS Code launch.json 项目，并拒绝覆盖非空目录；
// 2. 通过 vue-tsc 严格模板与类型检查（0 错误）；
// 3. 在无 C 编译器沙箱中直接对新建项目执行 macOS / Windows / Linux 三端秒级 kuaw pack（均 < 3 秒且通过二进制审计）；
// 4. 在 kuaw-headless 中冷启动实跑新建项目，验证交互点击、过滤输入与 390×844 窄屏 useViewport() 响应式自适应。
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { audit, buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp, readApp } from '../packages/cli/src/compiler.ts';
import { ensureStub } from '../packages/cli/src/packer.ts';
import { modulesDir } from '../packages/cli/src/workspace.ts';
import { BUILD_DIR, check, finish, launch, note, ROOT, TMP } from './lib.mjs';

const cli = join(ROOT, 'packages/cli/bin/kuaw.mjs');
const appDir = join(TMP, `scaffold-demo-${process.pid}`);
rmSync(appDir, { recursive: true, force: true });

// 1. 生成新项目并校验纯 ESM 与非空目录防覆盖保护
const rInit = spawnSync(process.execPath, [cli, 'init', appDir, '--title', '指标问数工作台'], {
  cwd: ROOT,
  encoding: 'utf8',
});
const pkgFile = join(appDir, 'package.json');
const pkgJson = existsSync(pkgFile) ? JSON.parse(readFileSync(pkgFile, 'utf8')) : null;
check('kuaw init 一键生成纯 ESM 起始项目（含 App.vue、MetricCard.tsx 与 VS Code 9229 断点配置）',
  rInit.status === 0 && !!pkgJson && pkgJson.type === 'module' && pkgJson.kuaw?.title === '指标问数工作台' &&
  existsSync(join(appDir, 'src/App.vue')) && existsSync(join(appDir, 'src/MetricCard.tsx')) &&
  existsSync(join(appDir, '.vscode/launch.json')),
  { status: rInit.status, out: `${rInit.stdout}${rInit.stderr}` });

const rDup = spawnSync(process.execPath, [cli, 'init', appDir], { cwd: ROOT, encoding: 'utf8' });
check('kuaw init 对已有业务文件的非空目录明确拒绝覆盖，防止误毁用户代码',
  rDup.status !== 0 && `${rDup.stdout}${rDup.stderr}`.includes('非空'),
  `${rDup.stdout}${rDup.stderr}`);

// 2. vue-tsc 严格类型检查生成的代码（.vue 模板 + .tsx 组件 + useViewport）
{
  const N = modulesDir();
  const tcDir = join(TMP, `init-tsc-${process.pid}`);
  const base = JSON.parse(readFileSync(join(ROOT, 'tsconfig.json'), 'utf8'));
  mkdirSync(tcDir, { recursive: true });
  const paths = Object.fromEntries(Object.entries(base.compilerOptions.paths).map(([k, v]) => [k, v.map(x => join(ROOT, x))]));
  writeFileSync(
    join(tcDir, 'tsconfig.json'),
    JSON.stringify({
      extends: join(appDir, 'tsconfig.json'),
      compilerOptions: {
        typeRoots: [join(N, '@types')],
        paths: { ...paths, '*': [join(N, '*'), join(N, '@types/*')] },
      },
      include: [join(appDir, 'src'), join(ROOT, 'packages/vue/src/env.d.ts')],
      vueCompilerOptions: { target: 3.5, strictTemplates: true, typesRoot: join(N, '@vue/language-core/types') },
    }),
  );
  const rt = spawnSync(process.execPath, [join(N, 'vue-tsc/bin/vue-tsc.js'), '-p', tcDir, '--noEmit', '--pretty', 'false'], {
    cwd: ROOT,
    encoding: 'utf8',
  });
  rmSync(tcDir, { recursive: true, force: true });
  check('kuaw init 生成的 .vue + .tsx 项目通过 vue-tsc 严格检查（0 错误）',
    rt.status === 0,
    `${rt.stdout}${rt.stderr}`.trim());
}

// 3. 无 C 编译器环境下直接对新建项目执行 macOS / Windows / Linux 秒级单文件封包
const stubMac = await ensureStub('macos', undefined, () => {});
const stubWin = await ensureStub('windows', undefined, () => {});
const stubLin = await ensureStub('linux', undefined, () => {}, 'arm64');
const bareBin = join(TMP, `bare-init-pack-${process.pid}`);
rmSync(bareBin, { recursive: true, force: true });
mkdirSync(bareBin, { recursive: true });
symlinkSync(process.execPath, join(bareBin, 'node'));
const bareEnv = { ...process.env, PATH: bareBin, KUAW_BUILD_DIR: BUILD_DIR };

for (const [target, arch, stub, maxMb] of [
  ['macos', process.arch === 'arm64' ? 'arm64' : 'x64', stubMac, 1.2],
  ['windows', 'x64', stubWin, 1.5],
  ['linux', 'arm64', stubLin, 1.2],
]) {
  const out = join(TMP, `init-packed-${target}-${process.pid}${target === 'windows' ? '.exe' : ''}`);
  const t0 = performance.now();
  const rp = spawnSync(join(bareBin, 'node'), [cli, 'pack', appDir, '--target', target, '--arch', arch, '--stub', stub, '--out', out], {
    env: bareEnv,
    cwd: ROOT,
    encoding: 'utf8',
  });
  const ms = Math.round(performance.now() - t0);
  const a = existsSync(out) ? audit(out) : null;
  note(`新建项目零编译器封包 ${target}-${arch}：${ms} ms，${a ? (a.bytes / 1024 / 1024).toFixed(2) : '?'} MB`);
  check(`新建项目 kuaw pack --target ${target} < 3 秒、< ${maxMb} MB、0 非系统库且 0 路径泄漏`,
    rp.status === 0 && ms < 3000 && !!a && a.bytes < maxMb * 1024 * 1024 && a.bad.length === 0 && !a.leak,
    { ms, a, err: rp.stderr });
  rmSync(out, { force: true });
}
{
  const hostStub = process.platform === 'win32' ? stubWin : process.platform === 'linux' ? stubLin : stubMac;
  const outHost = join(TMP, `init-packed-default-${process.pid}${process.platform === 'win32' ? '.exe' : ''}`);
  const rpDefault = spawnSync(join(bareBin, 'node'), [cli, 'pack', appDir, '--stub', hostStub, '--out', outHost], {
    env: bareEnv,
    cwd: ROOT,
    encoding: 'utf8',
  });
  const aDefault = existsSync(outHost) ? audit(outHost) : null;
  check('kuaw pack 省略 --target 时自动默认当前宿主系统并完成单文件封包',
    rpDefault.status === 0 && !!aDefault && aDefault.bad.length === 0 && !aDefault.leak,
    { status: rpDefault.status, err: rpDefault.stderr, aDefault });
  rmSync(outHost, { force: true });
}
rmSync(bareBin, { recursive: true, force: true });

// 4. 在 kuaw-headless 中实跑新建项目：验证 .vue/.tsx 渲染、Mod+K 快捷键获焦、text-right 对齐、点击新增、输入过滤与 390×844 useViewport 自适应
const appCfg = readApp(appDir);
const bundleOut = join(BUILD_DIR, 'gen', `init-demo-${process.pid}.mjs`);
await bundleApp(appCfg, bundleOut);
const hlBin = join(BUILD_DIR, 'bin', `kuaw-init-hl-${process.pid}`);
await buildNative({ target: 'macos', kind: 'headless', out: hlBin });

{
  const h = launch(hlBin, ['--size', '960x640', '--title', appCfg.title, bundleOut]), c = h.cmd;
  const st = await c('start');
  await c('wait 30');
  const t0 = await h.text();
  const alignHdr = await c('node 耗时');
  const alignNum = await c('node 502');
  await c('click 新增记录');
  const t1 = await h.text();
  await c('key Mod+k');
  await c('wait 30');
  const fSearch = await c('field');
  await c('type 漏斗');
  await c('wait 30');
  await c('key Enter');
  await c('wait 30');
  const fAfterEnter = await c('field');
  const t2 = await h.text();
  await c('size 390 844');
  await c('wait 40');
  const tMobile = await h.text();
  const axMobile = await c('axtree');
  const splitMobile = axMobile.items?.find(x => x.role === 'splitter');
  const d = await c('dump');
  await h.quit();

  check('新建项目在无头宿主中完成首帧渲染、Mod+K/@enter 键盘流、text-right 数值右对齐与 390×844 useViewport() 竖屏自适应',
    st.ok && t0.includes('桌面宽屏 960×640') && t0.includes('4 条') &&
    alignHdr.align === 2 && alignNum.align === 2 &&
    t1.includes('5 条') && fSearch.on > 0 && fSearch.hint === '过滤数据集或接口…' && fAfterEnter.on === 0 &&
    t2.includes('1 条') && t2.includes('异常漏斗') &&
    tMobile.includes('紧凑竖屏 390×844') && !!splitMobile && splitMobile.value === '280' &&
    d.rejects === 0 && h.err === '',
    { t0, alignHdr, alignNum, t1, fSearch, fAfterEnter, t2, tMobile, splitMobile, rejects: d.rejects, err: h.err });
}

rmSync(bundleOut, { force: true });
rmSync(hlBin, { force: true });
rmSync(appDir, { recursive: true, force: true });
finish();
