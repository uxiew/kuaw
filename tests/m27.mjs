// M27 启动：单实例、参数转交、自定义链接、开机自启。这里测 macOS，Linux 和 Windows 的在 linux-desktop、windows-desktop 里，被测应用是同一个。
import { spawn, spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readFileSync, realpathSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { build } from '../packages/cli/src/build.ts';
import { readApp } from '../packages/cli/src/compiler.ts';
import { packApp } from '../packages/cli/src/packer.ts';
import { release } from '../packages/cli/src/release.ts';
import { check, finish, note, ROOT, TMP } from './lib.mjs';

const dir = join(TMP, `m27-${process.pid}`), sleep = ms => new Promise(r => setTimeout(r, ms));
const until = async (ok, ms = 8000) => { for (const end = Date.now() + ms; ;) { const v = ok(); if (v || Date.now() > end) return v; await sleep(25); } };
function project(name, kuaw) {
  const d = join(dir, name);
  mkdirSync(join(d, 'src'), { recursive: true });
  cpSync(join(ROOT, 'tests/fixtures/launch/app.ts'), join(d, 'src/main.ts'));
  writeFileSync(join(d, 'package.json'), JSON.stringify({ name, version: '1.0.0', type: 'module', kuaw: { title: name, width: 300, height: 200, ...kuaw }, dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' } }));
  return d;
}
process.on('exit', () => rmSync(dir, { recursive: true, force: true }));

// ---------- 配置写错要当场说清楚 ----------
{
  const bad = kuaw => { try { return readApp(project('bad', kuaw)).meta; } catch (e) { return String(e.message); } };
  const got = [bad({ protocols: ['kex://'] }), bad({ protocols: ['https'] }), bad({ appId: 'nodots', singleInstance: true }), bad({}), bad({ protocols: ['Kex'] }), bad({ protocols: ['kex'], singleInstance: false })];
  check('配置：协议名、应用编号写错当场报错；有自定义链接就默认单实例，也能关掉', got[0].includes('kex://') && got[1].includes('https') && got[2].includes('nodots') && got[3] === '' && got[4] === 'dev.kuaw.bad\n1\nkex' && got[5] === 'dev.kuaw.bad\n0\nkex', got);
}

const run = (bin, args, { out, cwd = dir } = {}) => {
  const t = Date.now(), p = spawn(bin, args, { cwd, env: { ...process.env, KUAW_HIDDEN: '1', PROBE_OUT: out }, stdio: ['ignore', 'pipe', 'pipe'] });
  p.text = ''; p.stderr.on('data', d => (p.text += d)); p.stdout.on('data', d => (p.text += d));
  p.done = new Promise(r => p.on('exit', code => { p.code = code; p.ms = Date.now() - t; r(code); }));
  return p;
};
const read = out => { try { return JSON.parse(readFileSync(out, 'utf8')); } catch { return []; } };

async function suite(tag, bin) {
  const out = join(dir, `${tag}.json`), here = realpathSync(dir), evil = join(dir, `${tag}-evil`);
  const one = run(bin, ['a b', `引'号"和\n换行`, '--title', '标题', '--', '--child', '/usr/bin/touch', evil], { out });
  await until(() => read(out).length === 1);
  const a = read(out)[0];
  check(`${tag}：第一次启动拿得到参数和目录，-- 后面的不会被当成我们自己的参数去执行`, a?.first === true && a.cwd === here && JSON.stringify(a.args) === JSON.stringify(['a b', `引'号"和\n换行`, '--child', '/usr/bin/touch', evil]) && !existsSync(evil), [read(out), one.text]);
  const two = run(bin, ['--', 'kuawtest://open?id=1&名=二', 'C:\\x'], { out, cwd: '/' });
  await two.done; await until(() => read(out).length === 2);
  const b = read(out)[1];
  check(`${tag}：再开一次马上退出，参数和目录交给第一个`, two.code === 0 && two.ms < 3000 && one.code === undefined && b?.first === false && b.cwd === '/' && b.urls.join() === 'kuawtest://open?id=1&名=二' && b.args.length === 2, [two.code, two.ms, b, two.text]);
  note(`${tag}：第二个进程从启动到退出 ${two.ms} 毫秒`);

  one.kill('SIGKILL'); await one.done; rmSync(out);
  const all = Array.from({ length: 10 }, (_, i) => run(bin, [`第${i}个`], { out }));
  await until(() => read(out).length === 10, 15000); await sleep(200);
  const log = read(out), alive = all.filter(p => p.code === undefined);
  check(`${tag}：崩溃后能重新开；10 个同时启动，只留一个，另外 9 个的参数一个不丢`, alive.length === 1 && all.filter(p => p.code === 0).length === 9 && log.length === 10 && log.filter(l => l.first).length === 1 && log[0].first && new Set(log.map(l => l.args[0])).size === 10, [alive.length, log.map(l => [l.args[0], l.first])]);
  const q = run(bin, ['auto:get'], { out });
  await q.done; await until(() => read(out).length === 11);
  check(`${tag}：没打成 .app 时，开机自启说得清为什么不行`, read(out)[10]?.auto === 'unsupported' && read(out)[10].why.includes('.app'), read(out)[10]);
  for (const p of alive) p.kill('SIGKILL');
  await Promise.all(alive.map(p => p.done));
  rmSync(out);
  const old = run(bin, ['relaunch'], { out });
  await old.done;
  await until(() => read(out).length === 2);
  await sleep(180); // 等超过旧进程退出延迟，确认重启出的新进程没被旧进程当成第二实例吸走自退
  const rl = read(out), realBin = realpathSync(bin);
  const kept = spawnSync('pgrep', ['-f', `${realBin} relaunched`]);
  check(`${tag}：开了单实例的应用调 relaunch 自更新重启，旧进程还没退完新进程也能当主实例留下来`, old.code === 0 && rl.length === 2 && rl[0]?.first === true && rl[1]?.first === true && rl[1]?.args?.join() === 'relaunched' && kept.status === 0, [old.code, rl, kept.stdout?.toString()]);
  spawnSync('pkill', ['-9', '-f', `${realBin} relaunched`]);
}
const built = project('launch-built', { protocols: ['kuawtest'], appId: 'dev.kuaw.m27built' }), packed = project('launch-packed', { singleInstance: true, appId: 'dev.kuaw.m27packed' }), many = project('launch-many', {}), rel = project('launch-app', { protocols: ['kuawm27'], appId: 'dev.kuaw.m27app' });
const bins = { built: join(dir, 'built'), packed: join(dir, 'packed'), many: join(dir, 'many') };
const [, , , made] = await Promise.all([
  build(built, 'macos', undefined, bins.built), packApp({ dir: packed, target: 'macos', out: bins.packed, quiet: true }), build(many, 'macos', undefined, bins.many),
  release({ dir: rel, target: 'macos', out: join(dir, 'rel') }),
]);
await Promise.all([suite('现编', bins.built), suite('封包', bins.packed)]);

{ // 没开单实例的应用照旧
  const o = [1, 2].map(i => join(dir, `many${i}.json`)), ps = o.map(out => run(bins.many, ['x'], { out }));
  await until(() => o.every(f => read(f).length));
  check('没开单实例：开几个就是几个，各自都是第一次启动', ps.every(p => p.code === undefined) && o.every(f => read(f)[0].first), o.map(read));
  for (const p of ps) p.kill('SIGKILL');
}
{ // .app：让系统把链接送过来
  const app = join(dir, 'rel/launch-app.app'), out = join(dir, 'app.json'), lsreg = '/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister';
  const open = (...a) => spawnSync('open', ['-g', '--env', 'KUAW_HIDDEN=1', '--env', `PROBE_OUT=${out}`, '-a', app, ...a], { encoding: 'utf8' });
  const plist = JSON.parse(spawnSync('plutil', ['-convert', 'json', '-o', '-', join(app, 'Contents/Info.plist')], { encoding: 'utf8' }).stdout || '{}');
  const r = open('kuawm27://cold?x=1');
  await until(() => read(out).length === 1);
  open('kuawm27://warm'); await until(() => read(out).length === 2);
  open(join(dir, 'app.json')); await until(() => read(out).length === 3);
  const log = read(out);
  check('.app：点自定义链接能打开应用；已经开着就交给它；用它打开文件也收得到', plist.CFBundleURLTypes?.[0]?.CFBundleURLSchemes?.join() === 'kuawm27' && log.length === 3 && log[0].first && log[0].urls.join() === 'kuawm27://cold?x=1' && !log[1].first && log[1].urls.join() === 'kuawm27://warm' && realpathSync(log[2].args[0]) === realpathSync(out), [r.stderr, log, plist.CFBundleURLTypes]);
  const exe = join(app, 'Contents/MacOS/launch-app'), ask = async (a, n) => { await run(exe, [a], { out }).done; await until(() => read(out).length === n); return read(out)[n - 1]; };
  const st = await ask('auto:get', 4);
  check('.app：开机自启查得到状态，默认没开', st?.auto === 'off', st);
  await run(exe, ['hide'], { out }).done; await sleep(600);
  open(); await until(() => read(out).length === 6);
  check('.app：窗口藏起来之后，再点一次图标就回来', read(out)[5]?.visible === true, read(out).slice(4));
  if (process.env.CI) { // 会真的改系统的登录项，只在 CI 的一次性机器上做
    const on = await ask('auto:on', 7), off = await ask('auto:off', 8);
    note(`开机自启：打开后 ${on?.auto}${on?.why ? `（${on.why}）` : ''}，关掉后 ${off?.auto}`);
    check('.app：开机自启能开能关', ['on', 'blocked'].includes(on?.auto) && off?.auto === 'off', [on, off]);
  }
  spawnSync('pkill', ['-9', '-f', exe]);
  spawnSync(lsreg, ['-u', app]); // 系统会记住这个应用能开什么链接，测完抹掉
}
finish();
