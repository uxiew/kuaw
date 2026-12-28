// Windows 桌面实测：在 Windows 上现编示例应用，开真窗口跑 --self-test（画图、点击、输入框、缩放、读屏树），再核对它写的报告。只能在 Windows 上跑。
// 没有显卡的机器也能跑，Direct2D 会退回系统自带的软件渲染。真输入法、真显卡、高分屏要在真机上看。
import { spawn, spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { build } from '../packages/cli/src/build.ts';
import { prepare } from './fixtures/ws/run.mjs';
import { verify } from './fixtures/ws/verify.mjs';
import { APP, check, finish, note, TMP } from './lib.mjs';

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
finish();
