// Linux 桌面实测：在容器里起真的 GTK4 桌面（X11 和 Wayland 各一遍），发真的键鼠事件，拿截图和应用自己报的状态核对。
// m5 用的是假 GTK，参数传错也是绿的：滚轮没反应、窗口缩不小、终端一启动就崩，都曾经在它全绿的时候存在。
// 第一次要先准备环境（联网下载，约 1.5 GB 磁盘）：node tests/linux-desktop.mjs --setup。没准备或者没装 Docker 就跳过，不算通过也不算失败。
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { cpSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { build } from '../packages/cli/src/build.ts';
import { release } from '../packages/cli/src/release.ts';
import { buildNative } from '../native/scripts/build-native.mjs';
import { makeCert, prepare } from './fixtures/ws/run.mjs';
import { verify } from './fixtures/ws/verify.mjs';
import { check, finish, launch, note, ROOT, TMP } from './lib.mjs';

const HERE = join(ROOT, 'tests/linux-desktop'), NAME = `kuaw-linux-desktop-${process.pid}`;
const IMAGE = `kuaw-linux-desktop:${createHash('sha256').update(readFileSync(join(HERE, 'Dockerfile'))).digest('hex').slice(0, 12)}`;
const docker = (args, opts = {}) => spawnSync('docker', args, { encoding: 'utf8', timeout: 30000, maxBuffer: 1 << 26, ...opts });
const sleep = ms => new Promise(r => setTimeout(r, ms));

if (process.argv.includes('--setup')) process.exit(docker(['build', '-t', IMAGE, HERE], { stdio: 'inherit', timeout: 900000 }).status ?? 1);
const arch = docker(['version', '--format', '{{.Server.Arch}}'], { timeout: 8000 }).stdout?.trim();
const skip = why => { if (process.env.CI) check(`CI 上不许跳过：${why}`, false); else note(`跳过：${why}`); finish(); };
if (!arch) skip('没有能用的 Docker');
if (docker(['image', 'inspect', IMAGE, '--format', 'ok']).status) skip('还没准备环境，先跑一次 node tests/linux-desktop.mjs --setup');

// ---------- 编被测应用、起容器 ----------
const dir = join(TMP, `linux-app-${process.pid}`), bin = join(dir, 'app');
mkdirSync(join(dir, 'src'), { recursive: true });
writeFileSync(join(dir, 'package.json'), JSON.stringify({
  name: 'linux-probe', version: '0.0.1', type: 'module',
  kuaw: { title: 'Probe', width: 900, height: 600, extensions: ['pty'] },
  dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' },
}));
cpSync(join(ROOT, 'tests/fixtures/linux/main.ts'), join(dir, 'src/main.ts'));
/** 小的被测应用：一个文件一个功能 */
const probe = async (name, title) => {
  const d = join(dir, name);
  mkdirSync(join(d, 'src'), { recursive: true });
  writeFileSync(join(d, 'package.json'), JSON.stringify({ name: `${name}-probe`, version: '0.0.1', type: 'module', kuaw: { title, width: 400, height: 300 }, dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' } }));
  cpSync(join(ROOT, `tests/fixtures/linux/${name}.ts`), join(d, 'src/main.ts'));
  await build(d, 'linux', arch === 'amd64' ? 'x64' : 'arm64', join(d, 'app'));
};
const PROBES = { tray: 'TrayProbe', hotkey: 'HotkeyProbe', reader: 'ReaderProbe' };
const launchApp = join(dir, 'launch'); // 这个走完整的发布：装真的 .deb，让系统来打开它
mkdirSync(join(launchApp, 'src'), { recursive: true });
writeFileSync(join(launchApp, 'package.json'), JSON.stringify({ name: 'launch-probe', version: '1.0.0', type: 'module', kuaw: { title: 'LaunchProbe', width: 300, height: 200, appId: 'dev.kuaw.launchprobe', protocols: ['kuawlinux'] }, dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' } }));
cpSync(join(ROOT, 'tests/fixtures/launch/app.ts'), join(launchApp, 'src/main.ts'));
await Promise.all([release({ dir: launchApp, target: 'linux', arch: arch === 'amd64' ? 'x64' : 'arm64', out: join(dir, 'rel') }), build(dir, 'linux', arch === 'amd64' ? 'x64' : 'arm64', bin), ...Object.entries(PROBES).map(p => probe(...p))]);
// --init 收尸；sleep 700：测试进程就算被强杀，容器也会自己退出
const up = docker(['run', '-d', '--rm', '--init', '--network=none', '--name', NAME, IMAGE, 'sleep', '700']);
if (up.status) { check('起测试容器', false, up.stderr); finish(); }
process.on('exit', () => { docker(['rm', '-f', NAME]); rmSync(dir, { recursive: true, force: true }); });
docker(['cp', bin, `${NAME}:/root/app`]);
for (const name of Object.keys(PROBES)) docker(['cp', join(dir, name, 'app'), `${NAME}:/root/${name}-app`]);

const ENV = {
  DISPLAY: ':9', LANG: 'C.UTF-8', HOME: '/root', SHELL: '/bin/bash', GSK_RENDERER: 'cairo', GDK_BACKEND: 'x11', GTK_A11Y: 'none', XDG_RUNTIME_DIR: '/tmp/xdg',
  DBUS_SESSION_BUS_ADDRESS: 'unix:path=/tmp/bus', XMODIFIERS: '@im=fcitx', KUAW_DATA_DIR: '/tmp/data', KUAW_NEX_HOME: '/tmp/nex',
};
const envArgs = extra => Object.entries({ ...ENV, ...extra }).flatMap(([k, v]) => ['-e', `${k}=${v}`]);
const sh = (cmd, input) => docker(['exec', ...(input ? ['-i'] : []), ...envArgs(), NAME, 'bash', '-c', cmd], { input }).stdout ?? '';
const daemon = (cmd, extra) => docker(['exec', '-d', ...envArgs(extra), NAME, 'bash', '-c', `exec ${cmd}`]);

// ---------- 手和眼睛 ----------
const W = 1400, H = 900;
const shot = () => docker(['exec', ...envArgs(), NAME, 'import', '-window', 'root', '-depth', '8', 'rgb:-'], { encoding: 'buffer' }).stdout;
/** 区域里符合条件的像素的外框 */
const bbox = (px, ok, [x0, y0, x1, y1] = [0, 0, W, H]) => {
  let l = W, t = H, r = -1, b = -1;
  for (let y = y0; y < y1; y++) for (let x = x0, i = (y * W + x0) * 3; x < x1; x++, i += 3) if (ok(px[i], px[i + 1], px[i + 2])) { if (x < l) l = x; if (x > r) r = x; if (y < t) t = y; b = y; }
  return r < 0 ? null : { x: l, y: t, w: r - l + 1, h: b - t + 1 };
};
const isPage = (r, g, b) => r === 0x12 && g === 0x34 && b === 0x56; // 应用最外圈留了 6 像素的底色，它的外框就是内容区
let at = { x: 0, y: 0 }, now = {};
const look = async () => { const px = shot(), box = bbox(px, isPage); if (box) at = box; return { px, box }; };
/** 应用最近一次报的状态；start() 会清空，免得把上一轮的当成这一轮的 */
const state = () => { try { return (now = JSON.parse(sh('cat /tmp/state.json'))); } catch { return now; } };
const until = async (ok, ms = 4000) => { for (const end = Date.now() + ms; ;) { if (ok(state())) return true; if (Date.now() > end) return false; await sleep(40); } };
const mid = r => `${Math.round(at.x + r.x + r.width / 2)} ${Math.round(at.y + r.y + r.height / 2)}`;
const click = r => sh(`xdotool mousemove ${mid(r)} click 1`);
const wheel = (r, btn, n) => sh(`xdotool mousemove ${mid(r)}; for i in $(seq ${n}); do xdotool click ${btn}; sleep .02; done`);
const key = (...k) => sh(`xdotool key --delay 30 ${k.join(' ')}`);
const type = s => sh(`xdotool type --delay 12 --file -`, s);
const enter = async s => { type(s); await sleep(60); key('Return'); };
const lines = () => (now.screen ?? '').split('\n');
const start = async (extra, bin = '/root/app') => { now = {}; sh('rm -rf /tmp/state.json /tmp/data /tmp/nex'); daemon(`${bin} >/tmp/app.log 2>&1`, extra); return until(s => s.term?.width > 0 && s.screen?.includes('$'), 10000); };
const log = () => sh('cat /tmp/app.log; pgrep -x app >/dev/null || echo 进程已经不在了').slice(-600);

// ---------- 1. 手抄的 GTK 函数表，拿真头文件核对 ----------
{
  const abi = readFileSync(join(ROOT, 'native/platform/linux/gtk4_abi.h'), 'utf8').replace(/\/\/.*$/gm, '');
  const consts = [.../^\s*(\w+)_K\s*=\s*([^,\n]+?),?\s*$/gm[Symbol.matchAll](/enum \{([\s\S]*?)\};/.exec(abi)[1])].map(m => [m[1], m[2]]);
  const HDR = '#define GDK_DISABLE_DEPRECATION_WARNINGS\n#include <gtk/gtk.h>\n#include <glib-unix.h>\n#include <gtk/a11y/gtkatspi.h>\n#include <pango/pangocairo.h>\n#include <stdio.h>\n';
  sh('cat > /tmp/c.c', `${HDR}int main(void){${consts.map(([n, v]) => `if((long)(${n})!=(long)(${v}))printf("${n} 表里是 %ld，真的是 %ld；",(long)(${v}),(long)(${n}));`).join('\n')}printf("完");}`);
  const wrong = sh('gcc -w /tmp/c.c -o /tmp/c $(pkg-config --cflags gtk4) 2>&1 && /tmp/c');
  check(`gtk4_abi.h 的 ${consts.length} 个常量和真 GTK4 头文件一致`, consts.length > 30 && wrong === '完', wrong);

  sh('cat > /tmp/a.c', HDR);
  const real = sh('cd /tmp && gcc -w -fsyntax-only -aux-info /tmp/aux.txt /tmp/a.c $(pkg-config --cflags gtk4) && grep -hoE "extern .*\\);" /tmp/aux.txt');
  const split = a => { const out = ['']; let d = 0; for (const c of a) { if (c === '(') d++; if (c === ')') d--; if (c === ',' && !d) out.push(''); else out[out.length - 1] += c; } return out.map(s => s.trim()).filter(s => s && s !== 'void'); };
  const CALLBACK = /^(GCallback|GAsyncReadyCallback|GtkTickCallback|GtkDrawingAreaDrawFunc|GSourceFunc|GDestroyNotify|GClosureNotify|GBusName(Appeared|Vanished)Callback|GDBusSignalCallback|GUnixFDSourceFunc|GClassInitFunc|GInstanceInitFunc|g(const)?pointer)$/;
  /** 只比会影响传参的部分：指针、浮点、64 位、其余（枚举、int、bool） */
  const kind = raw => {
    let s = raw.replace(/\b(const|struct|enum|volatile)\b/g, '').trim();
    if (/[*(\]]/.test(s)) return '指针';
    const w = s.split(/\s+/);
    if (w.length > 1 && !/^(int|long|char|short|unsigned)$/.test(w.at(-1))) s = w.slice(0, -1).join(' '); // 去掉参数名
    if (CALLBACK.test(s)) return '指针';
    if (/^(g?double|g?float|void)$/.test(s)) return s.replace(/^g/, '');
    return /^(g?size_t|gs?size|gssize|ptrdiff_t|GType|g?u?long|unsigned long|long( unsigned)?( int)?|g?u?int64(_t)?)$/.test(s) ? '64 位' : '32 位';
  };
  const table = src => [.../^\s*(.+?)\(\*(\w+)\)\((.*)\);/gm[Symbol.matchAll](src)];
  const differ = (fns, real) => fns.flatMap(([, ret, name, args]) => {
    const m = new RegExp(`^extern (.+?)\\b${name} \\((.*)\\);`, 'm').exec(real);
    if (!m) return [`${name} 头文件里没有`];
    const mine = [ret, ...split(args)].map(kind).join(), true_ = [m[1], ...split(m[2])].map(kind).join();
    return mine === true_ ? [] : [`${name} 表里 ${mine}，真的 ${true_}`];
  });
  const fns = table(/typedef struct Gtk4Api \{([\s\S]*?)\} Gtk4Api;/.exec(abi)[1]), off = differ(fns, real);
  check(`gtk4_abi.h 的 ${fns.length} 个函数签名和真 GTK4 头文件一致`, fns.length > 100 && !off.length, off.join('；'));
  sh('cat > /tmp/x.c', '#include <xcb/xcb.h>\n#include <stddef.h>\nint printf(const char *, ...);int main(void){printf("%d %d %d %d %d %d",(int)offsetof(xcb_setup_t,min_keycode),(int)offsetof(xcb_key_press_event_t,time),(int)offsetof(xcb_key_press_event_t,state),(int)sizeof(xcb_get_keyboard_mapping_reply_t),(int)offsetof(xcb_mapping_notify_event_t,request),(int)sizeof(xcb_screen_iterator_t));}');
  const xfns = table(/typedef struct XcbApi \{([\s\S]*?)\} XcbApi;/.exec(readFileSync(join(ROOT, 'native/platform/linux/hotkey.h'), 'utf8'))[1]);
  const xoff = differ(xfns, sh('cd /tmp && gcc -w -fsyntax-only -aux-info /tmp/aux2.txt /tmp/x.c && grep -hoE "extern .*\\);" /tmp/aux2.txt')), sizes = sh('gcc -w /tmp/x.c -o /tmp/x && /tmp/x');
  check(`hotkey.h 的 ${xfns.length} 个 xcb 函数和结构和真头文件一致`, xfns.length > 10 && !xoff.length && sizes === '34 4 28 32 4 16', [xoff, sizes]);
}

// ---------- 2. X11 ----------
sh('mkdir -p /tmp/xdg && chmod 700 /tmp/xdg && dbus-daemon --session --address=unix:path=/tmp/bus --fork');
daemon(`Xvfb :9 -screen 0 ${W}x${H}x24 >/dev/null 2>&1`);
sh('for i in $(seq 50); do xdpyinfo >/dev/null 2>&1 && break; sleep .1; done');
daemon('openbox >/dev/null 2>&1'); daemon('fcitx5 >/tmp/fcitx.log 2>&1');
// 等窗口管理器就绪：它启动的那一瞬间会丢掉别人的显示请求，最普通的 GTK 程序也一样会没窗口
sh('for i in $(seq 50); do xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q window && break; sleep .1; done; for i in $(seq 50); do fcitx5-remote >/dev/null 2>&1 && break; sleep .1; done');
const ran = await start({ GTK_IM_MODULE: 'fcitx' });
check('带终端的应用能启动，终端里出现提示符', ran, log());
if (!ran) finish();
let { box } = await look();
check('窗口报的程序名就是命令名，和 .desktop 里的 StartupWMClass 对得上，程序坞才有图标', sh('xprop -id $(xdotool search --name "^Probe$" | tail -1) WM_CLASS').includes('"app", "app"'));
check('窗口内容区正好是要求的 900×600', box?.w === 900 && box.h === 600 && await until(s => s.w === 900 && s.h === 600), { box, w: now.w, h: now.h });

wheel(now.list, 5, 5);
const down = await until(s => s.scrollTop > 100);
wheel(now.list, 4, 8);
check('滚轮：列表能往下滚，也能滚回顶', down && await until(s => s.scrollTop === 0), now.scrollTop);

click(now.term);
await enter('seq 1 200');
await until(s => /(^|\n)200\n/.test(s.screen));
wheel(now.term, 4, 5);
check('滚轮：终端能翻看历史', await until(s => s.back > 0), now.back);
await enter('clear');

await enter('sleep 100');
await sleep(150); key('ctrl+c'); await sleep(100);
await enter('cat -v');
check('查得到前台程序和启动它的目录；开窗格时替用户敲的 cd 生效，窗格的目录跟着变', await until(s => s.cwd === '/usr/share' && s.fg?.argv.join(' ') === 'cat -v' && s.fg.cwd === '/usr/share' && !s.fg.wrapped), { cwd: now.cwd, fg: now.fg });
type('Ab,'); key('Up', 'F1', 'Delete', 'alt+x', 'ctrl+Right', 'shift+Tab');
check('终端按键：普通字、方向键、功能键、组合键都编对，Ctrl+C 能中断', await until(s => s.screen.includes('Ab,^[[A^[OP^[[3~^[x^[[1;5C^[[Z')), lines().slice(-3));
key('ctrl+shift+k', 'F8');
check('按键归属：Ctrl+Shift 开头的给应用，其余给终端里的程序', await until(s => s.keys.includes('Ctrl+Shift+K') && s.screen.includes('^[[19~')), { keys: now.keys, screen: lines().slice(-2) });
key('ctrl+c');

// 白底红格先量出一格多大，再看同一行里 H 和“中”的墨迹是不是一样高
// “中”用字节写：xdotool 打键盘上没有的字要临时改键位表，机器一忙就会打错
await enter(`clear; printf '\\e[48;2;255;0;0m \\e[0mH\\344\\270\\255\\n'`);
const printed = await until(s => s.screen.includes('H中\n'));
await sleep(150);
{
  const { px } = await look(), cell = bbox(px, (r, g, b) => r === 255 && !g && !b), ink = r => r > 0x60;
  const centre = (from, cols) => { const b = cell && bbox(px, ink, [cell.x + cell.w * from, cell.y - 2, cell.x + cell.w * (from + cols), cell.y + cell.h + 4]); return b ? b.y + b.h / 2 : NaN; };
  const latin = centre(1, 1), han = centre(2, 2);
  check('终端里中文和英文在同一条基线上', printed && Math.abs(latin - han) <= 1.5, { printed, cell, latin, han });
}

// ---------- 3. 拼音输入法 ----------
const remote = () => sh('fcitx5-remote').trim();
await enter('clear');
type('echo '); key('ctrl+space'); await sleep(250);
const switched = remote() === '2';
type('nihao'); await sleep(350);
const leaked = /ni|hao/.test(lines().at(-1) + (state().screen ?? ''));
key('space');
const committed = await until(s => s.screen.includes('echo 你好'));
key('Shift_L'); await sleep(250);
check('终端里用拼音：Ctrl+空格切中文，组词时不泄漏给程序，选词上屏，单按 Shift 切回英文', switched && !leaked && committed && remote() === '1', { switched, leaked, committed, remote: remote(), screen: lines().slice(-2) });
key('ctrl+c');

click(now.input); await sleep(250);
type('a'); key('ctrl+space'); await sleep(250);
type('zhongwen'); await sleep(350);
const quiet = state().typed;
key('space');
check('输入框里用拼音：组词时应用看不到半截拼音，选词后上屏', quiet === 'a' && await until(s => s.typed === 'a中文'), { quiet, typed: now.typed });
{
  await sleep(150);
  const { px } = await look(), r = now.input, lit = bbox(px, (r, g, b) => r > 200 && g > 200 && b > 200, [at.x + r.x + 4, at.y + r.y + 3, at.x + r.x + r.width - 4, at.y + r.y + r.height - 3]);
  check('正在编辑的字用应用自己的颜色和字号，不是系统主题的黑字', lit?.w > 25 && lit.w < 45 && lit.h < 20, lit); // a + 两个 13 像素的汉字
}
key('ctrl+space');

// ---------- 4. 第二个窗口 ----------
const isPage2 = (r, g, b) => r === 0x56 && g === 0x34 && b === 0x12, isTerm = (r, g, b) => r === 0x10 && g === 0x10 && b === 0x10;
let at2 = { x: 0, y: 0 };
const look2 = async () => { const px = shot(), b = bbox(px, isPage2); if (b) at2 = b; return { px, box: b }; };
const click2 = r => sh(`xdotool mousemove ${Math.round(at2.x + r.x + r.width / 2)} ${Math.round(at2.y + r.y + r.height / 2)} click 1`);
const win = sh('xdotool search --name "^Probe$" | tail -1').trim();
sh(`xdotool windowmove ${win} 0 0`); await sleep(200); await look();
{
  key('ctrl+shift+n');
  const opened = await until(s => s.two && s.w2 === 400 && s.h2 === 300 && s.input2);
  const win2 = sh('for i in $(seq 40); do W=$(xdotool search --name "^Probe2$" | tail -1); [ -n "$W" ] && break; sleep .05; done; echo $W').trim();
  sh(`xdotool windowmove ${win2} 940 60`); await sleep(300);
  const { box: b2 } = await look2();
  check('开第二个窗口：内容区正好 400×300，主窗口大小不变，视口各报各的', opened && b2?.w === 400 && b2.h === 300 && now.w === 900 && now.h === 600, { opened, b2, now: [now.w, now.h, now.w2, now.h2], log: log() });

  const before = now.typed;
  click2(now.input2); await sleep(150); type('bee');
  const two = await until(s => s.typed2 === 'bee');
  click(now.input); await sleep(150); key('End'); type('zz');
  check('两个窗口的输入框各打各的字；键盘换窗口时 @focus、@blur 都来', two && await until(s => s.typed === `${before}zz` && s.typed2 === 'bee' && s.log2.includes('focus') && s.log2.at(-1) === 'blur'), { typed: now.typed, typed2: now.typed2, log2: now.log2 });

  click(now.term); await enter('clear; echo KEEP-$((30+3)); T=77');
  await until(s => s.screen.includes('KEEP-33'));
  key('ctrl+shift+m');
  await until(s => s.term?.width > 380 && s.term.width < 395); await sleep(200);
  const { px } = await look2(), inTwo = bbox(px, isTerm, [at2.x, at2.y, at2.x + 400, at2.y + 300]), inOne = bbox(px, isTerm, [at.x, at.y, at.x + 440, at.y + 600]);
  click2(now.term); await enter('echo moved-$T');
  check('终端整个搬到第二个窗口：画面跟过去，原来的内容和 shell 里的变量都在，接着能打字', inTwo?.w > 380 && !inOne && await until(s => s.screen.includes('KEEP-33') && s.screen.includes('\nmoved-77')), { inTwo, inOne, term: now.term, screen: lines().slice(-4), log: log() });

  type('echo '); key('ctrl+space'); await sleep(250); type('nihao'); await sleep(350); key('space');
  const pinyin = await until(s => s.screen.includes('echo 你好'));
  key('ctrl+space'); key('ctrl+c');
  check('搬到第二个窗口的终端照样能用拼音', pinyin, lines().slice(-3));

  sh(`xdotool windowsize ${win2} 440 360`);
  const sized = await until(s => s.w2 === 440 && s.h2 === 360 && s.w === 900 && s.h === 600);
  sh(`xdotool windowsize ${win2} 50 50`);
  check('拖第二个窗口：只有它自己重新排版，缩到它自己的最小尺寸为止', sized && await until(s => s.w2 === 200 && s.h2 === 160 && s.w === 900), [now.w, now.h, now.w2, now.h2]);

  key('alt+F4'); // 键盘在第二个窗口上，要真按键，窗口管理器才接得到
  const shut = await until(s => !s.two && s.log2.at(-1) === 'close' && s.term?.width > 400);
  await sleep(200); await look(); click(now.term); await enter('echo back-$T');
  check('点第二个窗口的关闭：只关它，终端收回主窗口继续用', shut && !sh('xdotool search --name "^Probe2$"').trim() && await until(s => s.screen.includes('\nback-77')), { two: now.two, log2: now.log2, screen: lines().slice(-3), log: log() });
}

// ---------- 5. 改窗口大小 ----------
const half = () => Math.abs(now.term.width - now.list.width) <= 2;
const fits = async (w, h) => { const ok = await until(s => s.w === w && s.h === h && Math.abs(s.term?.width + s.list?.width + 2 - (w - 12)) <= 1); await sleep(150); const { box: b } = await look(); return { ok: ok && b?.w === w && b.h === h && half(), want: [w, h], got: [now.w, now.h], box: b, term: now.term?.width, list: now.list?.width }; };
click(now.term); await sleep(100); key('F9');
const big = await fits(1100, 700);
key('F10');
const small = await fits(600, 400);
check('程序改窗口大小：放大不留白边、能缩回去，对半的分栏始终对半', big.ok && small.ok && now.keys.includes('F9'), { big, small, keys: now.keys });
sh(`xdotool windowsize ${win} 760 500`);
const byHand = await fits(760, 500);
sh(`xdotool windowsize ${win} 100 100`);
check('用户拖窗口：内容跟着变，缩到 320×200 为止', byHand.ok && await until(s => s.w === 320 && s.h === 200), { byHand, got: [now.w, now.h] });

// ---------- 6. 空闲开销 ----------
{
  key('ctrl+shift+q'); await sleep(1000);
  const [cpu, wakes] = sh(`P=$(pgrep -nx app); c() { awk '{print $14+$15}' /proc/$P/stat; }; w() { awk '/^Pid/{p=$2} /^voluntary/{print p, $2}' /proc/$P/task/*/status | sort; }; a=$(c); w >/tmp/w1; sleep 4; w >/tmp/w2; echo $(( ($(c)-a)*10 )) $(join /tmp/w1 /tmp/w2 | awk '{s+=$3-$2} END{print s}')`).split(' ').map(Number);
  note(`放着不动 4 秒：CPU ${cpu} 毫秒，所有线程一共醒 ${wakes} 次`);
  check('放着不动时几乎不醒', cpu <= 20 && wakes <= 20, { cpu, wakes });
}
const x11Log = log();
check('X11 下没崩，也没有 GTK 报错', !/CRITICAL|WARNING|不在了/.test(x11Log), x11Log);
sh('pkill -x app');

const german = await start({ LANG: 'de_DE.UTF-8' });
await sleep(300);
({ box } = await look());
check('德语系统（小数点是逗号）：量出来的坐标照样对，JSON.parse 不会把 1.5 读成 1', german && String(now.json) === '1.5,-2.5' && now.h === 600 && now.term.width === 443 && now.term.height === 554 && now.input.width === 300, now);
key('alt+F4'); // 要真按键，窗口管理器才接得到
sh('for i in $(seq 40); do pgrep -x app >/dev/null || break; sleep .05; done');
check('应用要求“关窗时缩到托盘”，但系统没有托盘：点关闭就正常退出，不会藏起来找不回', !sh('pgrep -x app').trim(), log());
sh('pkill -x app');

// ---------- 7. 托盘：用真的 Xfce 面板去点 ----------
{
  const panelXml = '/root/.config/xfce4/xfconf/xfce-perchannel-xml';
  sh(`mkdir -p ${panelXml}`); docker(['cp', join(HERE, 'xfce4-panel.xml'), `${NAME}:${panelXml}/xfce4-panel.xml`]);

  const got = () => { try { return JSON.parse(sh('cat /tmp/tray.json')); } catch { return { log: [], ok: [] }; } };
  const wait = async (ok, ms = 8000) => { for (const end = Date.now() + ms; ;) { const v = await ok(); if (v || Date.now() > end) return v; await sleep(80); } };
  const icon = () => bbox(shot(), (r, g, b) => r === 0x25 && g === 0x63 && b === 0xeb, [0, 860, W, H]); // 我们自己画的蓝底图标。面板上还有输入法的，靠颜色认
  const press = async btn => { const i = await wait(icon); if (i) sh(`xdotool mousemove ${i.x + (i.w >> 1)} ${i.y + (i.h >> 1)} click ${btn}`); await sleep(btn === 3 ? 700 : 100); };
  const shown = () => sh('xdotool search --onlyvisible --name "^TrayProbe$"').trim();
  const shut = async () => { sh('xdotool windowfocus $(xdotool search --onlyvisible --name "^TrayProbe$" | tail -1); sleep .2; xdotool key alt+F4'); return wait(() => !shown(), 3000); };
  const panel = () => daemon('xfce4-panel --disable-wm-check >/tmp/panel.log 2>&1');
  const ask = (path, iface, call) => sh(`gdbus call --session -d $(gdbus call --session -d org.kde.StatusNotifierWatcher -o /StatusNotifierWatcher -m org.freedesktop.DBus.Properties.Get org.kde.StatusNotifierWatcher RegisteredStatusNotifierItems | grep -o "[^']*/StatusNotifierItem" | while read i; do n=\${i%%/*}; gdbus call --session -d $n -o /StatusNotifierItem -m org.freedesktop.DBus.Properties.Get org.kde.StatusNotifierItem Id | grep -q tray-app && echo $n; done | head -1) -o ${path} -m ${iface}.${call}`);

  daemon('/root/tray-app >/tmp/app.log 2>&1');
  check('托盘：桌面还没有托盘时如实回答没有', await wait(() => got().ok.length === 1) && got().ok[0] === false, got());
  panel();
  check('托盘：面板比应用晚起来，图标照样出现', !!await wait(icon, 15000), sh('tail -5 /tmp/panel.log /tmp/app.log'));

  await press(1);
  const left = await wait(() => got().log.join() === 'activate');
  await press(3); key('Down', 'Down', 'Return');
  check('托盘：左键点图标、右键菜单里选一项，应用都收得到', left && await wait(() => got().log.join() === 'activate,menu:mute' && got().ok.join() === 'false,true'), got());
  const layout = ask('/MenuBar', 'com.canonical.dbusmenu', 'GetLayout 0 -- -1 "[]"'), tip = ask('/StatusNotifierItem', 'org.freedesktop.DBus.Properties', 'Get org.kde.StatusNotifierItem ToolTip');
  check('托盘：菜单更新成勾上的；下划线、引号、反斜杠原样显示；灰掉的和分隔线都在', /'label': <'静音'>[^}]*'toggle-state': <1>/.test(layout) && layout.includes('显示 my__file') && layout.includes("<'separator'>") && /'label': <'不能点'>, 'enabled': <false>|'enabled': <false>, 'label': <'不能点'>/.test(layout) && tip.includes(`带 'quote' 和 \\\\ 的提示`), { layout, tip });
  for (const id of [4, 3, 0, 9, -1]) ask('/MenuBar', 'com.canonical.dbusmenu', `Event -- ${id} clicked "<0>" 0`); // 面板自己不会让人点灰的，直接发。编号依次是灰的、分隔线、根、没有的
  await sleep(200);
  check('托盘：灰掉的、分隔线和不存在的菜单项发来点击，应用收不到', got().log.join() === 'activate,menu:mute' && ask('/MenuBar', 'com.canonical.dbusmenu', 'AboutToShow 0').includes('false'), got());

  const hid = await shut(), alive = !!sh('pgrep -x tray-app').trim();
  await press(1);
  check('托盘：关窗只是藏起来，点图标又回来', hid && alive && got().log.includes('close-hidden') && !!await wait(shown), { hid, alive, got: got() });
  await shut();
  sh('pkill -x xfce4-panel; pkill -f panel/wrapper');
  check('托盘：窗口藏着的时候面板崩了，窗口自己出来，不会再也找不回', !!await wait(shown), got());
  panel();
  check('托盘：面板重启后图标自己回来', !!await wait(icon, 15000), sh('tail -5 /tmp/panel.log /tmp/app.log'));

  sh('xdotool windowfocus $(xdotool search --onlyvisible --name "^TrayProbe$" | tail -1)'); await sleep(200);
  key('F8');
  const twice = await wait(() => got().ok.length === 3 && got().ok[2]);
  key('F9');
  const gone = await wait(() => !icon());
  await shut();
  check('托盘：连着改两次不乱；移除后图标消失，这时关窗就真的退出', twice && gone && await wait(() => !sh('pgrep -x tray-app').trim(), 3000), { twice, gone, got: got() });
  const trayLog = sh('cat /tmp/app.log');
  check('托盘：全程没有 GTK 报错', !/CRITICAL|WARNING|拼错/.test(trayLog), trayLog);
  sh('pkill -x tray-app; pkill -x xfce4-panel; pkill -f panel/wrapper');
}

// ---------- 8. 全局热键：X11 上真按键 ----------
const hotState = out => { try { return JSON.parse(sh(`cat ${out}`)); } catch { return { ready: {}, fired: [] }; } };
/** 起一个，等它把每个键的登记结果都报上来 */
const hotStart = async (out, keys, extra) => {
  daemon('/root/hotkey-app >/tmp/hot.log 2>&1', { ...extra, PROBE_KEYS: keys.join(), PROBE_OUT: out });
  for (const end = Date.now() + 8000; Date.now() < end && Object.keys(hotState(out).ready).length < keys.length;) await sleep(60);
  return hotState(out).ready;
};
const hotUntil = async (out, want) => { for (const end = Date.now() + 3000; ;) { const f = hotState(out).fired.join(); if (f === want || Date.now() > end) return f; await sleep(60); } };
{
  const r = await hotStart('/tmp/h1.json', ['Mod+Shift+K', 'Ctrl+Alt+J', 'F8', 'Super+Space', 'Ctrl+Shift+K', 'Alt+/']);
  const two = await hotStart('/tmp/h2.json', ['F8', 'F7']);
  check('全局热键：能登记；重复的和别的程序占着的如实返回失败', Object.values(r).join() === 'true,true,true,true,false,true' && two.F8 === false && two.F7 === true, { r, two });
  key('F8', 'super+space', 'alt+slash', 'shift+F8', 'F7');
  let want = 'F8,Super+Space,Alt+/';
  const plain = await hotUntil('/tmp/h1.json', want), other = await hotUntil('/tmp/h2.json', 'F7');
  check('全局热键：窗口没有焦点也收得到，多按了 Shift 不算，两个程序互不串', plain === want && other === 'F7', { plain, other });
  key('Num_Lock', 'F8', 'Caps_Lock', 'F8', 'Num_Lock', 'F8', 'Caps_Lock');
  sh('xdotool keydown F8; sleep 1.2; xdotool keyup F8');
  want += ',F8,F8,F8,F8';
  const locks = await hotUntil('/tmp/h1.json', want);
  check('全局热键：数字锁、大写锁开着照样响；按住不放只响一次', locks === want, locks);
  key('ctrl+shift+k'); // 按中第一个，应用把 Ctrl+Alt+J 换成 Ctrl+Alt+Y
  await sleep(300);
  key('ctrl+alt+j', 'ctrl+alt+y'); sh('setxkbmap de; sleep .3; xdotool key ctrl+alt+y; sleep .2; setxkbmap us,ru; sleep .3; xdotool key ctrl+alt+y; sleep .2; setxkbmap us'); // 德语键盘的 Y 和 Z 是反的
  want += ',Mod+Shift+K,Ctrl+Alt+Y,Ctrl+Alt+Y,Ctrl+Alt+Y';
  const swapped = await hotUntil('/tmp/h1.json', want);
  check('全局热键：注销的不再响，新加的马上能用；换了键盘布局跟着换位置', swapped === want, swapped);
  sh('pkill -x hotkey-app');
}

// ---------- 9. 读屏：真的无障碍总线，真的 Orca ----------
const READ = { GTK_A11Y: 'atspi' }, reader = '/root/reader-app >/tmp/reader.log 2>&1';
const read = press => { try { return JSON.parse(sh(`timeout 15 python3 /root/reader.py reader-app ${press ?? ''}`)); } catch { return { before: [], after: [] }; } };
const nodeOf = (list, name) => list.find(n => n.name === name), boxOf = (list, i) => list[i]?.box?.join();
/** 我们那棵树的根，要和接它的那个 GTK 控件一样大、在同一个地方，不然鼠标朗读会指错 */
const aligned = list => { const i = list.findIndex(n => n.ours && n.role === 'panel'); return i > 0 && boxOf(list, i) === boxOf(list, i - 1); };
docker(['cp', join(HERE, 'reader.py'), `${NAME}:/root/reader.py`]);
{
  daemon(reader, READ);
  sh('for i in $(seq 60); do [ -s /tmp/reader.json ] && break; sleep .05; done; sleep .5');
  const r = read('加一'), label = nodeOf(r.before, "点了 0 次，it's \\ 好"), btn = nodeOf(r.before, '加一');
  check('读屏：自己画的文字、按钮、输入框都在，接在 GTK 的窗口下面，算同一个应用', label?.role === 'label' && btn?.role.endsWith('button') && nodeOf(r.before, '姓名')?.role === 'entry' && nodeOf(r.before, 'ReaderProbe')?.role === 'frame' && r.app === 'reader-app', r);
  check('读屏：位置对得上，指着按钮的坐标问到的就是按钮', aligned(r.before) && btn?.box.join() === '20,50,360,32' && r.hit === '加一', { btn, hit: r.hit });
  check('读屏：密码只给圆点', nodeOf(r.before, '密码')?.text === '••' && !JSON.stringify(r).includes('"ab"'), nodeOf(r.before, '密码'));
  check('读屏：替用户按下按钮，变了的字马上是新的', r.did === true && !!nodeOf(r.after, "点了 1 次，it's \\ 好") && JSON.parse(sh('cat /tmp/reader.json')).n === 1, r.after?.filter(n => n.ours));

  daemon('orca --replace --debug-file=/tmp/orca.out >/tmp/orca.log 2>&1', READ);
  const said = () => [...sh('grep -a "SPEECH OUTPUT" /tmp/orca.out').matchAll(/SPEECH OUTPUT: '(.*?)' \{/g)].map(m => m[1]);
  const hears = async (what, ms = 4000) => { for (const end = Date.now() + ms; ;) { const s = said(); if (s.some(l => l.includes(what))) return true; if (Date.now() > end) return false; await sleep(150); } };
  const at = sh('xdotool search --name "^ReaderProbe$" | tail -1').trim(), tap = (x, y) => sh(`xdotool mousemove --window ${at} ${x} ${y} click 1`);
  const on = await hears('ReaderProbe', 15000);
  tap(100, 105);
  const name = await hears('姓名');
  type('hi'); await until(() => JSON.parse(sh('cat /tmp/reader.json')).name === 'hi'); await sleep(300);
  const editing = read().before;
  tap(100, 143);
  const secret = await hears('密码');
  await sleep(300);
  check('Orca：念得出窗口名；点进输入框念它的名字，密码框念圆点，不念内容', on && name && secret && said().some(l => l === '●●' || l === '••') && !said().some(l => /\bab\b/.test(l)), { said: said(), log: sh('tail -3 /tmp/orca.log') });
  check('读屏：正在编辑的输入框由 GTK 的控件报，只有一份，名字和内容都对', editing.filter(n => n.name === '姓名').length === 1 && !nodeOf(editing, '姓名').ours && nodeOf(editing, '姓名').text === 'hi' && nodeOf(editing, '姓名').focused, editing.filter(n => n.name === '姓名'));
  key('F9', 'F8'); await sleep(500);
  const more = read().before;
  key('alt+F4'); await sleep(400); // 新开的窗口在前面，关的是它
  const less = read().before;
  check('读屏：后来才有的内容、第二个窗口都看得到；窗口关了就没了', !!nodeOf(more, '后来才有的一行') && nodeOf(more, '第二个')?.role === 'frame' && !!nodeOf(more, '第二个窗口里的字') && less.length > 5 && !nodeOf(less, '第二个窗口里的字'), { more: more.map(n => n.name), less: less.map(n => n.name) });
  const readerLog = sh('cat /tmp/reader.log');
  check('读屏：全程没有 GTK 报错', !/CRITICAL|WARNING|拼错/.test(readerLog), readerLog);
  sh('pkill -x reader-app; pkill -f bin/orca; pkill -x orca');
}

// ---------- 10. 启动：单实例、自定义链接、开机自启 ----------
{
  const EXE = '/usr/bin/launch', AUTO = '/root/.config/autostart/dev.kuaw.launchprobe.desktop', OUT = '/tmp/kuaw-launch.json';
  const log = () => { try { return JSON.parse(sh(`cat ${OUT}`)); } catch { return []; } };
  const got = async n => { for (const end = Date.now() + 8000; ;) { const l = log(); if (l.length >= n || Date.now() > end) return l; await sleep(60); } };
  const shown = () => sh('xdotool search --onlyvisible --name "^LaunchProbe$"').trim();
  const kill = () => sh(`pkill -9 -x launch; sleep .2; mv ${OUT} ${OUT}.old`);
  docker(['cp', join(dir, 'rel'), `${NAME}:/root/rel`]);
  const inst = sh('dpkg -i --force-depends /root/rel/*.deb 2>&1; update-desktop-database 2>&1; desktop-file-validate /usr/share/applications/dev.kuaw.launchprobe.desktop 2>&1 | grep -i error');
  sh('gio open "kuawlinux://cold?a=1&b=二" >/tmp/gio.log 2>&1 &');
  let l = await got(1);
  check('装上 .deb 之后，点自定义链接能把应用打开，拿到完整的链接', l[0]?.first === true && l[0].urls.join() === 'kuawlinux://cold?a=1&b=二' && l[0].args.length === 1, { l, inst, gio: sh('cat /tmp/gio.log; cat /usr/share/applications/dev.kuaw.launchprobe.desktop') });
  sh('gio open kuawlinux://warm'); l = await got(2);
  const code = sh(`cd /usr && ${EXE} 'a b' -- --child touch; echo 退出$?`).trim(); l = await got(3);
  check('已经开着就交给它：链接、参数、目录都到，第二个进程直接退出', l[1]?.first === false && l[1].urls.join() === 'kuawlinux://warm' && l[2]?.cwd === '/usr' && l[2].args.join('|') === 'a b|--child|touch' && code === '退出0' && sh('pgrep -cx launch').trim() === '1', { l, code });
  sh(`${EXE} hide`); await sleep(500);
  const gone = !shown();
  sh(EXE); await sleep(400);
  check('窗口藏起来之后再打开一次，窗口就回来', gone && !!shown(), { gone, shown: shown() });

  kill();
  sh(`for i in $(seq 10); do ${EXE} 第$i个 >/dev/null 2>&1 & done; sleep 2.5`); l = await got(10);
  check('崩溃后能重新开；10 个同时启动只留一个，参数一个不丢', l.length === 10 && l.filter(x => x.first).length === 1 && new Set(l.map(x => x.args[0])).size === 10 && sh('pgrep -cx launch').trim() === '1', l.map(x => [x.args[0], x.first]));

  sh(`${EXE} auto:on`); l = await got(11);
  const file = sh(`cat ${AUTO}; desktop-file-validate ${AUTO}`);
  kill();
  sh(`gio launch ${AUTO} >/dev/null 2>&1 &`);
  const boot = await got(1);
  check('开机自启：登记文件合规范，照它启动能认出是开机带起来的', l[10]?.auto === 'on' && file.includes('Exec="/usr/bin/launch" --kuaw-login') && !/error/i.test(file) && boot[0]?.atLogin === true && boot[0].first && boot[0].args.length === 0, { auto: l[10], file, boot });
  sh(`printf 'Hidden=true\\n' >> ${AUTO}; ${EXE} auto:get`); l = await got(2);
  sh(`${EXE} auto:off`); l = await got(3);
  check('开机自启：用户在系统里关掉的看得出来，也能取消登记', l[1]?.auto === 'blocked' && l[2]?.auto === 'off' && !sh(`ls ${AUTO}`).trim(), l);
  kill();
  daemon(`${EXE} relaunch >/tmp/relaunch.log 2>&1`); l = await got(2); await sleep(250);
  check('单实例重启（relaunch）：旧进程还没退完，新进程也能接过单实例锁留下来', l.length === 2 && l[0]?.first === true && l[1]?.first === true && l[1]?.args?.join() === 'relaunched' && sh('pgrep -cx launch').trim() === '1', [l, sh('pgrep -af launch; cat /tmp/relaunch.log')]);
  sh('pkill -9 -x launch');
}

// ---------- 11. Wayland：标题栏由 GTK 自己画，算在窗口高度里 ----------
daemon('weston --backend=x11 --width=1300 --height=820 --socket=wl-k --idle-time=0 >/tmp/weston.log 2>&1');
sh('for i in $(seq 60); do [ -S /tmp/xdg/wl-k ] && break; sleep .1; done; sleep .5');
const way = await start({ GDK_BACKEND: 'wayland', WAYLAND_DISPLAY: 'wl-k' });
await sleep(400);
({ box } = await look());
check('Wayland：能启动，自绘标题栏不占内容高度，内容区还是 900×600', way && box?.w === 900 && box.h === 600 && now.h === 600, { way, box, got: [now.w, now.h], log: log() });
if (way && box) {
  click(now.term); await sleep(150);
  await enter('echo way-$((40+2))');
  const typedOk = await until(s => s.screen.includes('\nway-42'));
  wheel(now.list, 5, 5);
  check('Wayland：打字和滚轮正常', typedOk && await until(s => s.scrollTop > 100), { screen: lines().slice(-3), top: now.scrollTop });
  key('ctrl+shift+n');
  const opened = await until(s => s.w2 === 400 && s.h2 === 300 && s.input2); await sleep(300);
  const { box: b2 } = await look2();
  if (b2) { click2(now.input2); await sleep(150); type('sea'); }
  check('Wayland：第二个窗口内容区正好 400×300，能打字', opened && b2?.w === 400 && b2.h === 300 && await until(s => s.typed2 === 'sea'), { opened, b2, got: [now.w2, now.h2, now.typed2], log: log() });
}

sh('pkill -x app');
{
  daemon(reader, { ...READ, GDK_BACKEND: 'wayland', WAYLAND_DISPLAY: 'wl-k' }); await sleep(1500);
  const { before } = read(), btn = nodeOf(before, '加一');
  check('Wayland 读屏：标题栏是 GTK 自己画的，位置也算进去了', aligned(before) && btn?.box[1] > 80 && btn.box[3] === 32, before);
  sh('pkill -x reader-app');
}
{ // 全局热键在 Wayland 上要请桌面代劳。门户的前端是真的，格式不对、一个会话登记两次都会被它拒绝
  const way = { GDK_BACKEND: 'wayland', WAYLAND_DISPLAY: 'wl-k', XDG_CURRENT_DESKTOP: 'probe' }, keys = ['Mod+Shift+K', 'Ctrl+Alt+J', 'F8', 'Super+Space', 'Alt+/'];
  const press = names => sh(`echo ${names} > /tmp/portal.press; sleep .3`), heard = () => sh('cat /tmp/portal.log').trim().split('\n');
  docker(['cp', join(HERE, 'portal-backend.py'), `${NAME}:/root/portal-backend.py`]);
  const none = await hotStart('/tmp/h3.json', ['F8'], { ...way, DBUS_SESSION_BUS_ADDRESS: 'unix:path=/tmp/no-bus' });
  sh('pkill -x hotkey-app');
  check('Wayland 全局热键：桌面不支持时如实返回失败', none.F8 === false, { none, log: sh('cat /tmp/hot.log') });
  const backend = deny => { daemon('python3 /root/portal-backend.py >/tmp/backend.log 2>&1', { DENY: deny }); return sleep(800); };
  await backend('');
  daemon('/usr/libexec/xdg-desktop-portal >/tmp/portal-front.log 2>&1', way); await sleep(800);
  const r = await hotStart('/tmp/h4.json', keys, way), first = heard();
  check('Wayland 全局热键：一个会话里一次报齐，桌面的弹窗里看得到应用名', Object.values(r).join() === 'true,true,true,true,true' && first.length === 2 && first[1] === 'bind kuaw_hotkey_app CTRL+SHIFT+k=CTRL+SHIFT+k CTRL+ALT+j=CTRL+ALT+j F8=F8 LOGO+space=LOGO+space ALT+slash=ALT+slash | HotkeyProbe', { r, first, log: sh('cat /tmp/hot.log /tmp/backend.log /tmp/portal-front.log') });
  press('F8 LOGO+space'); press('CTRL+SHIFT+k'); await sleep(800); press('CTRL+ALT+y CTRL+ALT+j');
  const want = 'F8,Super+Space,Mod+Shift+K,Ctrl+Alt+Y', fired = await hotUntil('/tmp/h4.json', want), rest = heard().slice(2);
  check('Wayland 全局热键：按了收得到；换键时先关旧会话再建新的，会话名不变（KDE 拿它记住用户改过的键）', fired === want && rest.length === 3 && rest[0] === 'close kuaw_hotkey_app' && rest[1] === 'create kuaw_hotkey_app' && rest[2].includes('CTRL+ALT+y') && !rest[2].includes('CTRL+ALT+j'), { fired, rest });
  sh('pkill -x hotkey-app; sleep .4; pkill -f portal-backend.py'); await sleep(300);
  await backend('F8');
  const some = await hotStart('/tmp/h5.json', ['F8', 'Ctrl+Alt+J'], way);
  check('Wayland 全局热键：用户在弹窗里去掉的那个返回失败，其余照常', some.F8 === false && some['Ctrl+Alt+J'] === true, some);
  sh('pkill -x hotkey-app; pkill -f portal-backend.py; pkill -f xdg-desktop-portal');
}

// ---------- 12. WebSocket：真 Linux、真 libcurl ----------
{ // 服务端在外面的 Node 里，所以单开一个能联网的容器
  const host = 'host.docker.internal', cert = makeCert([`DNS:${host}`]), hl = join(dir, 'hl'), p = await prepare('linux', { out: '/tmp/ws.json', pem: cert.pem, host, bind: '0.0.0.0' });
  await buildNative({ target: 'linux', arch: arch === 'amd64' ? 'x64' : 'arm64', kind: 'headless', out: hl });
  const args = env => ['run', '-i', '--rm', '--init', `--add-host=${host}:host-gateway`, '-v', `${dir}:/w:ro`, '-v', `${p.js}:/app.mjs:ro`, '-v', `${cert.crt}:/ca.crt:ro`, ...env, IMAGE, '/w/hl', '/app.mjs'];
  const h = launch('docker', args(['-e', 'KUAW_TEST_CA=/ca.crt', '--name', `${NAME}-ws`]), { PATH: process.env.PATH, HOME: process.env.HOME });
  await h.cmd('start');
  let got = '';
  for (let i = 0; i < 1500 && !got; i++) { await h.cmd('wait 15'); if (i % 10 === 9) got = docker(['exec', `${NAME}-ws`, 'cat', '/tmp/ws.json']).stdout ?? ''; }
  verify('Linux', got ? JSON.parse(got) : {}, p.log, { tls: true });
  await h.quit();
  p.close();
}
finish();
