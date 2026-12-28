// Windows 桌面实测：在 Windows 上现编示例应用，开真窗口跑 --self-test（画图、点击、输入框、缩放、读屏树），再核对它写的报告。只能在 Windows 上跑。
// 没有显卡的机器也能跑，Direct2D 会退回系统自带的软件渲染。真输入法、真显卡、高分屏要在真机上看。
import { spawn, spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { join } from 'node:path';
import { build } from '../packages/cli/src/build.ts';
import { prepare } from './fixtures/ws/run.mjs';
import { verify } from './fixtures/ws/verify.mjs';
import { APP, check, finish, note, ROOT, TMP } from './lib.mjs';

if (process.platform !== 'win32') { note('跳过：这项只能在 Windows 上跑'); finish(); }

const dir = join(TMP, 'windows-selftest'), exe = join(dir, 'kuaw-inspector.exe'); // 报告和截图写在 exe 旁边，CI 从这里取
rmSync(dir, { recursive: true, force: true });
mkdirSync(dir, { recursive: true });
await build(APP, 'windows', 'x64', exe);

const r = spawnSync(exe, ['--self-test'], { cwd: dir, encoding: 'utf8', timeout: 120000 });
const json = join(dir, 'selftest.json'), raw = existsSync(json) ? readFileSync(json, 'utf8') : '';
let rep;
try { rep = JSON.parse(raw); } catch { /* 下面会报出来 */ }
check('自检跑到了最后，报告写全了', rep?.state === 'done', { status: r.status, signal: r.signal, err: r.error?.message, stdout: r.stdout?.slice(-1500), stderr: r.stderr?.slice(-1500), raw: raw.slice(-500) });
for (const c of rep?.checks ?? []) check(c.name, c.ok, c.detail);
note(`${rep?.os}，缩放 ${rep?.scale}，跳过 ${rep?.skipped} 项`);
check('没有失败项，退出码是 0', rep?.failed === 0 && r.status === 0, { failed: rep?.failed, status: r.status });

// WebSocket：系统的 WinHTTP
{
  const app = join(TMP, 'windows-ws'), out = join(app, 'ws.json'), exe2 = join(app, 'ws.exe');
  rmSync(app, { recursive: true, force: true });
  mkdirSync(join(app, 'src'), { recursive: true });
  const p = await prepare('win', { out: out.replaceAll('\\', '/'), idle: true, system: true });
  cpSync(p.src, join(app, 'src/main.ts'));
  writeFileSync(join(app, 'package.json'), JSON.stringify({ name: 'ws', version: '0.0.1', type: 'module', dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' } }));
  await build(app, 'windows', 'x64', exe2);
  const kid = spawn(exe2, [], { cwd: app });
  for (let i = 0; i < 900 && !existsSync(out); i++) await new Promise(ok => setTimeout(ok, 100));
  verify('Windows', existsSync(out) ? JSON.parse(readFileSync(out, 'utf8')) : {}, p.log, { strict: false, idle: true });
  kid.kill();
  p.close();
}

// 启动：单实例、自定义链接（真的写注册表）、开机自启
{
  const app = join(TMP, 'windows-launch'), out = join(app, 'log.json'), exe3 = join(app, 'launch probe.exe'), evil = join(app, 'evil.txt'); // 路径里带空格
  rmSync(app, { recursive: true, force: true });
  mkdirSync(join(app, 'src'), { recursive: true });
  cpSync(join(ROOT, 'tests/fixtures/launch/app.ts'), join(app, 'src/main.ts'));
  writeFileSync(join(app, 'package.json'), JSON.stringify({ name: 'launch', version: '1.0.0', type: 'module', kuaw: { title: 'LaunchProbe', width: 300, height: 200, appId: 'dev.kuaw.launchprobe', protocols: ['kuawwin'] }, dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' } }));
  await build(app, 'windows', 'x64', exe3);
  const nap = ms => new Promise(r => setTimeout(r, ms)), env = { ...process.env, PROBE_OUT: out.replaceAll('\\', '/') };
  const read = () => { try { return JSON.parse(readFileSync(out, 'utf8')); } catch { return []; } };
  const got = async n => { for (const end = Date.now() + 15000; read().length < n && Date.now() < end;) await nap(50); return read(); };
  const go = (args, cwd = app) => { const t = Date.now(), p = spawn(exe3, args, { cwd, env }); p.done = new Promise(r => p.on('exit', c => { p.code = c; p.ms = Date.now() - t; r(c); })); return p; };
  const reg = (...a) => spawnSync('reg', a, { encoding: 'utf8' }).stdout ?? '', RUN = 'HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run';

  const all = Array.from({ length: 10 }, (_, i) => go([`第${i}个`]));
  let l = await got(10); await nap(300);
  const alive = all.filter(p => p.code === undefined);
  check('10 个同时启动只留一个，参数一个不丢', alive.length === 1 && l.length === 10 && l.filter(x => x.first).length === 1 && new Set(l.map(x => x.args[0])).size === 10, [alive.length, l.map(x => [x.args[0], x.first])]);
  const two = go(['a b', '引"号', '--', '--child', 'cmd'], 'C:\\Windows'); await two.done; l = await got(11);
  check('再开一次马上退出，参数和目录交给第一个', two.code === 0 && l[10]?.cwd.toLowerCase() === 'c:\\windows' && l[10].args.join('|') === 'a b|引"号|--child|cmd', [two.code, two.ms, l[10]]);
  note(`第二个进程从启动到退出 ${two.ms} 毫秒`);
  const link = u => spawnSync('powershell', ['-NoProfile', '-Command', `Start-Process '${u}'`], { encoding: 'utf8', timeout: 30000 });
  const e = link('kuawwin://open?id=1'); l = await got(12);
  check('自定义链接：第一次运行就登记好，点了交给开着的那个', l[11]?.urls.join().startsWith('kuawwin://open') && l[11].first === false && reg('query', 'HKCU\\Software\\Classes\\kuawwin\\shell\\open\\command').includes('" -- "%1"'), [l[11], e.stderr, reg('query', 'HKCU\\Software\\Classes\\kuawwin', '/s')]);
  link(`kuawwin://x" --child cmd /c "echo 1 > ${evil}`); await nap(2500);
  check('链接里带引号也拼不出别的参数，不会替坏人启动程序', !existsSync(evil), read().slice(12));
  const n = read().length;
  await go(['auto:on']).done; l = await got(n + 1);
  const key = reg('query', RUN, '/v', 'dev.kuaw.launchprobe');
  await go(['auto:off']).done; l = await got(n + 2);
  check('开机自启：能开能关，注册表里是带引号的完整路径', l[n]?.auto === 'on' && key.includes(`"${exe3}" --kuaw-login`) && l[n + 1]?.auto === 'off' && !reg('query', RUN, '/v', 'dev.kuaw.launchprobe').includes('launchprobe'), [l.slice(n), key]);
  for (const p of alive) p.kill();
  await nap(250);
  rmSync(out, { force: true });
  const old = go(['relaunch']); await old.done; l = await got(2); await nap(250);
  const ps = spawnSync('powershell', ['-NoProfile', '-Command', `(Get-Process 'launch probe' -ErrorAction SilentlyContinue | Measure-Object).Count`], { encoding: 'utf8' }).stdout?.trim();
  check('单实例重启（relaunch）：旧进程还没退完，新进程也能接过单实例锁留下来', old.code === 0 && l.length === 2 && l[0]?.first === true && l[1]?.first === true && l[1]?.args?.join() === 'relaunched' && ps === '1', [old.code, l, ps]);
  spawnSync('taskkill', ['/F', '/IM', 'launch probe.exe']);
  reg('delete', 'HKCU\\Software\\Classes\\kuawwin', '/f');
}

// 网页：系统切成深色再看。内联 HTML 没写底色时要是白底；普通网页要知道系统是深色，才能自己变深
{
  const app = join(TMP, 'windows-webview'), out = join(app, 'web.json'), exe4 = join(app, 'web.exe'), KEY = 'HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize';
  rmSync(app, { recursive: true, force: true });
  mkdirSync(join(app, 'src'), { recursive: true });
  cpSync(join(ROOT, 'tests/fixtures/webview/dark.ts'), join(app, 'src/main.ts'));
  writeFileSync(join(app, 'package.json'), JSON.stringify({ name: 'web', version: '1.0.0', type: 'module', kuaw: { title: 'WebProbe', width: 600, height: 300, extensions: ['webview'] }, dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' } }));
  await build(app, 'windows', 'x64', exe4);
  const srv = createServer((_, res) => { res.setHeader('content-type', 'text/html'); res.end('<!doctype html><style>body{background:#fff}@media(prefers-color-scheme:dark){body{background:#003300}}</style><b id=a>page</b>'); });
  await new Promise(ok => srv.listen(0, '127.0.0.1', ok));
  const was = /AppsUseLightTheme\s+REG_DWORD\s+0x(\d)/.exec(spawnSync('reg', ['query', KEY, '/v', 'AppsUseLightTheme'], { encoding: 'utf8' }).stdout ?? '')?.[1];
  const theme = v => (v === undefined ? spawnSync('reg', ['delete', KEY, '/v', 'AppsUseLightTheme', '/f']) : spawnSync('reg', ['add', KEY, '/v', 'AppsUseLightTheme', '/t', 'REG_DWORD', '/d', v, '/f']));
  const read = () => { try { return JSON.parse(readFileSync(out, 'utf8')); } catch { return {}; } };
  const wait = async (ok, ms) => { for (const end = Date.now() + ms; !ok(read()) && Date.now() < end;) await new Promise(r => setTimeout(r, 100)); return read(); };
  theme('0');
  const kid = spawn(exe4, [], { cwd: app, env: { ...process.env, PROBE_OUT: out.replaceAll('\\', '/'), PROBE_URL: `http://127.0.0.1:${srv.address().port}/` } });
  try {
    let w = await wait(x => x.left && x.right, 60000);
    await new Promise(r => setTimeout(r, 1000)); // 事件先到，画面后到
    const ps = `Add-Type -AssemblyName System.Drawing; Add-Type -TypeDefinition 'using System; using System.Runtime.InteropServices; public class W { public struct P { public int X, Y; } public struct R { public int L, T, Rr, B; } [DllImport("user32.dll")] public static extern bool SetProcessDPIAware(); [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out R r); [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref P p); }';
[void][W]::SetProcessDPIAware(); $h = (Get-Process -Id ${kid.pid}).MainWindowHandle; $r = New-Object W+R; $p = New-Object W+P; [void][W]::GetClientRect($h, [ref]$r); [void][W]::ClientToScreen($h, [ref]$p);
$b = New-Object Drawing.Bitmap $r.Rr, $r.B; $g = [Drawing.Graphics]::FromImage($b); $g.CopyFromScreen($p.X, $p.Y, 0, 0, $b.Size); $b.Save('${join(dir, 'selftest-webview-dark.png')}');
foreach ($f in 0.25, 0.75) { $c = $b.GetPixel([int]($r.Rr * $f), [int]($r.B * 0.85)); "$($c.R),$($c.G),$($c.B)" }`;
    const shot = spawnSync('powershell', ['-NoProfile', '-Command', ps], { encoding: 'utf8', timeout: 60000 }), [left, right] = (shot.stdout ?? '').trim().split(/\r?\n/);
    check('深色系统：没写底色的内联网页是白底，中文没乱，对外报 about:blank', left === '255,255,255' && w.left?.text === '中文 emoji 😀' && w.left.url === 'about:blank', [left, w, shot.stderr]);
    check('深色系统：普通网页知道系统是深色，照自己的深色样式画', right === '0,51,0' && w.right?.dark === true && w.left?.dark === true, [right, w]);
    check('setBounds 只给位置：大小不动', w.size?.length === 4 && w.size[0] === w.size[2] && w.size[1] === w.size[3], w.size);
    w = await wait(x => x.big || x.error, 30000);
    check('1.5 MB 的内联网页也打得开', w.big?.text === '大网页' && w.big.size > 1_500_000 && !w.error, w);
  } finally {
    kid.kill();
    srv.close();
    theme(was);
  }
}
finish();
