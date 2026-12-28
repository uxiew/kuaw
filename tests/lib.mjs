// 测试公用：起宿主、发命令、报结果。宿主是测试版（--test 编的），从标准输入收命令，每条回一行 JSON。
import { spawn } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { createInterface } from 'node:readline';
import { inflateRawSync } from 'node:zlib';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { BUILD_DIR, ensureDeps } from '../packages/cli/src/workspace.ts';
import { buildNative } from '../native/scripts/build-native.mjs';

export { BUILD_DIR };
export const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '..'), APP = join(ROOT, 'examples/inspector'), TMP = join(BUILD_DIR, 'test');
mkdirSync(TMP, { recursive: true });
process.on('exit', () => { for (const d of [TMP, join(BUILD_DIR, 'bin')]) if (existsSync(d)) for (const f of readdirSync(d)) if (new RegExp(`-${process.pid}(\\D|$)`).test(f)) rmSync(join(d, f), { recursive: true, force: true }); }); // 每个测试进程的临时文件名都带进程号，用完即删
ensureDeps();
export const SAN = process.env.KUAW_SAN === '1'; // 用 ASan + UBSan 版宿主跑同一套测试
export const host = async kind => (await buildNative({ kind, test: true, sanitize: SAN, bundle: kind === 'app' ? join(ROOT, 'tests/fixtures/empty.mjs') : undefined, out: join(BUILD_DIR, 'bin', `test-${kind}${SAN ? '-asan' : ''}-${process.pid}`) })).out;

const SYS_XPC_NOISE = /^\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d+ [^\n]*(?:Connection [Ii]nvalid|NSXPCSharedListener|_NSActivityAssertion|com\.apple\.(?:hiservices-xpcservice|view-bridge))\b[^\n]*\n?/gm;
// 宿主卡死时测试会一直等它回话。通过 run.mjs 跑有 3 分钟强杀，单独跑没人管，曾经留下挂了 12 小时的进程。所以测试自己到点就退，走之前把起过的宿主都结束掉
const hosts = new Set();
process.on('exit', () => { for (const p of hosts) p.kill('SIGKILL'); });
let dog;
const LIMIT = process.env.CI ? 590 : 170;
export function drive(p) {
  hosts.add(p);
  dog ??= setTimeout(() => { console.log(`失败 测试超过 ${LIMIT} 秒，多半是宿主卡住了`); process.exit(1); }, LIMIT * 1000).unref(); // 起了宿主才计时：run.mjs 也引用这个文件，它自己要跑 5 分钟
  const wait = [];
  let err = '';
  const cleanErr = () => err.replace(SYS_XPC_NOISE, '');
  const h = {
    p, get err() { return cleanErr(); },
    cmd: s => new Promise(r => { if (h.exited !== undefined) return r({ ok: false, why: `宿主已退出 ${h.exited}\n${cleanErr()}` }); wait.push(r); p.stdin.write(`${s}\n`); }),
    quit: () => new Promise(r => { if (h.exited !== undefined) return r(h.exited); p.on('exit', r); p.stdin.end(); }),
    until: async (re, ms = 20000) => { const end = Date.now() + ms; for (;;) { const m = re.exec(cleanErr()); if (m) return m; if (Date.now() > end || h.exited !== undefined) throw Error(`没等到 ${re}：\n${cleanErr()}`); await new Promise(r => setTimeout(r, 5)); } },
    text: async () => { const d = await h.cmd('dump'); if (!d.ok) throw Error(d.why); return d.text; },
  };
  p.stderr.on('data', d => { err += d; if (process.env.VERBOSE) process.stderr.write(d); });
  createInterface({ input: p.stdout }).on('line', l => { if (l[0] === '{') wait.shift()?.(JSON.parse(l)); });
  p.on('exit', c => { hosts.delete(p); h.exited = c ?? -1; while (wait.length) wait.shift()({ ok: false, why: `宿主退出 ${c}\n${err}` }); });
  return h;
}
let launchSeq = 0;
const ENV = extra => ({
  ...process.env,
  KUAW_REPL: '1',
  KUAW_HIDDEN: '1',
  KUAW_DATA_DIR: join(TMP, `data-${++launchSeq}-${process.pid}`),
  ...extra,
});
export const launch = (bin, args = [], env = {}) => drive(spawn(bin, args, { env: ENV(env), stdio: 'pipe' }));
export const devApp = async (dir, bin, args = [], env = {}) => drive(spawn(process.execPath, [join(ROOT, 'packages/cli/bin/kuaw.mjs'), 'dev', dir, '--host', bin, '--port', '0', ...args], { env: ENV(env), stdio: 'pipe' }));
/** 复制一份应用来改，别动仓库里的 */
export function copyApp(name) {
  const dir = join(TMP, `${name}-${process.pid}`);
  rmSync(dir, { recursive: true, force: true });
  cpSync(APP, dir, { recursive: true });
  return { dir, read: f => readFileSync(join(dir, f), 'utf8'), write: (f, s) => writeFileSync(join(dir, f), s), edit(f, a, b) { const s = this.read(f); if (!s.includes(a)) throw Error(`${f} 里找不到 ${a}`); this.write(f, s.replace(a, b)); } };
}
/** 程序文件里压缩存放的那份应用 JS（packages/cli/src/payload.ts 的格式），没有就是空串 */
export function jsIn(b) {
  for (let i = b.indexOf(1); i >= 0 && i + 6 < b.length; i = b.indexOf(1, i + 1)) {
    const n = b.readUInt32LE(i + 1);
    if (n < 1000 || n > 1 << 26) continue;
    try { const s = inflateRawSync(b.subarray(i + 5), { maxOutputLength: n }); if (s.length === n) return s.toString('utf8'); } catch { /* 碰巧像，不是 */ }
  }
  return '';
}
export const med = a => [...a].sort((x, y) => x - y)[a.length >> 1];
let bad = 0, n = 0;
export function check(name, ok, extra = '') { n++; console.log(`${ok ? '通过' : '失败'} ${name}${ok || extra === '' ? '' : `：${typeof extra === 'string' ? extra : JSON.stringify(extra)}`}`); if (!ok) bad++; return ok; }
export const note = s => console.log(`   ${s}`);
export function finish() { console.log(`合计 ${n} 项，失败 ${bad}`); process.exit(bad ? 1 : 0); }
