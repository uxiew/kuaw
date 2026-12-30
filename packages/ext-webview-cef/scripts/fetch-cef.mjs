// 取 CEF 官方预编译包（Minimal Distribution），校验 SHA-256，解压成 cef/<平台>/。
//   node scripts/fetch-cef.mjs [--platform darwin-arm64,win32-x64 | all] [--out 目录] [--archive 已经下载好的包] [--force]
// 不会在 pnpm install 时自动下载（压缩包就有 105～320 MB）；想让它自动下载就设 KUAW_FETCH_CEF=1。
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { createReadStream, cpSync, existsSync, mkdirSync, readFileSync, renameSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

// 换版本：到 https://cef-builds.spotifycdn.com/index.html 挑 stable，把版本号和五个 .sha256 一起换掉，然后跑 KUAW_CEF_DIR=<新目录> node tests/m32.mjs
export const CEF_VERSION = '156.0.35+gee5e2fa+chromium-156.0.8078.149';
export const CEF_SHA256 = {
  'darwin-arm64': ['macosarm64', '0e5581353f2afa0dcc514a11e64a69e3b168da04d5e85d92b8c820b69847d6fd'],
  'darwin-x64': ['macosx64', 'a07feffbbd3ad136cdb3e088868ee222d852898b7d1c6c8165f4bb432fd0cc35'],
  'win32-x64': ['windows64', '4220c0606d745d0b1e2f0e268dedb98843137e22466efde4e190094d9ea89699'],
  'linux-x64': ['linux64', '97cfc0203daef493db706a177155d45ff086f6f34c6cf7dda9869c11f8cae663'],
  'linux-arm64': ['linuxarm64', '0b846011517d8e712add0ecb2b5642c8bc23e10c0885c45eca78819a58e2a575'],
};
const PKG = resolve(dirname(fileURLToPath(import.meta.url)), '..');
/** 装在别人项目里时放进包目录，kuaw 会自动找到；在 kuaw 自己的仓库里跑时放到构建目录，源码树里不留几百 MB 的二进制 */
export const CEF_OUT = /[\\/]node_modules[\\/]/.test(PKG) ? join(PKG, 'cef') : join(resolve(process.env.KUAW_BUILD_DIR || (process.platform === 'win32' ? join(tmpdir(), 'kuaw-build') : '/tmp/kuaw-build')), 'cef');

function run(cmd, args, cwd) {
  const r = spawnSync(cmd, args, { cwd, stdio: ['ignore', 'inherit', 'pipe'], encoding: 'utf8' });
  if (r.status !== 0) throw Error(`${cmd} 失败：${r.error?.message ?? r.stderr}`);
}
const sha256 = file => new Promise((ok, no) => { const h = createHash('sha256'); createReadStream(file).on('data', d => h.update(d)).on('error', no).on('end', () => ok(h.digest('hex'))); });

/** @returns {Promise<string>} 装着 libcef 的目录 */
export async function fetchCef(platform, { out = CEF_OUT, archive, force = false, log = console.log } = {}) {
  const [name, want] = CEF_SHA256[platform] ?? [];
  if (!name) throw Error(`不认识的平台 ${platform}，可选：${Object.keys(CEF_SHA256).join('、')}`);
  const dir = join(out, platform), stamp = join(dir, '.fetched.json');
  if (!force && existsSync(stamp) && JSON.parse(readFileSync(stamp, 'utf8')).sha256 === want) { log(`${platform} 已经是 CEF ${CEF_VERSION}：${dir}`); return dir; }
  const work = join(out, `.${platform}-${process.pid}`), file = archive ? resolve(archive) : join(work, 'cef.tar.xz'), raw = join(work, 'raw');
  rmSync(work, { recursive: true, force: true });
  mkdirSync(raw, { recursive: true });
  try {
    if (!archive) {
      const url = `https://cef-builds.spotifycdn.com/${encodeURIComponent(`cef_binary_${CEF_VERSION}_${name}_minimal.tar.xz`)}`;
      log(`下载 ${url}`);
      for (let left = 8; ; left--) { // 一百多 MB，中途断线很常见。curl 自己的 --retry 不管这种，要接着上次的位置再来
        try { run('curl', ['-fL', '-C', '-', '--retry', '4', '--retry-delay', '2', '--connect-timeout', '20', '-o', file, url]); break; } catch (e) {
          if (!left || !existsSync(file)) throw e;
          log(`连接断了，已经下了 ${(statSync(file).size / 1048576).toFixed(0)} MB，接着下…`);
        }
      }
    }
    const got = await sha256(file);
    if (got !== want) throw Error(`${basename(file)} 的 SHA-256 不对，没有解压。应为 ${want}，实际 ${got}`);
    log(`校验通过（${(statSync(file).size / 1048576).toFixed(0)} MB），解压…`);
    run('tar', ['-xf', file, '-C', raw, '--strip-components', '1']);
    const ready = join(work, 'ready');
    // 官方包把库放在 Release/、资源放在 Resources/。Windows、Linux 上 Chromium 要求它们在同一个目录，否则一启动就因为找不到 icudtl.dat 退出
    renameSync(join(raw, 'Release'), ready);
    if (existsSync(join(raw, 'Resources'))) cpSync(join(raw, 'Resources'), ready, { recursive: true });
    for (const f of ['LICENSE.txt', 'CREDITS.html']) cpSync(join(raw, f), join(ready, f));
    if (platform.startsWith('linux')) strip(join(ready, 'libcef.so'), log);
    writeFileSync(join(ready, '.fetched.json'), `${JSON.stringify({ version: CEF_VERSION, sha256: want })}\n`);
    rmSync(dir, { recursive: true, force: true });
    renameSync(ready, dir);
  } finally { rmSync(work, { recursive: true, force: true }); }
  log(`好了：${dir}${out === CEF_OUT && CEF_OUT.startsWith(PKG) ? '' : `\n用的时候设 KUAW_CEF_DIR=${dir}`}`);
  return dir;
}
/** Linux 官方包的 libcef.so 带着全部符号，有 2.4 GB。去掉之后 280 MB，功能不变 */
function strip(so, log) {
  const before = statSync(so).size;
  for (const [cmd, args] of [['llvm-strip', ['--strip-unneeded', so]], ['aarch64-linux-gnu-strip', ['--strip-unneeded', so]], ...(process.platform === 'linux' ? [['strip', ['--strip-unneeded', so]]] : [])]) {
    if (spawnSync(cmd, args, { stdio: 'ignore' }).status === 0) { log(`libcef.so 去掉符号：${(before / 1048576).toFixed(0)} → ${(statSync(so).size / 1048576).toFixed(0)} MB`); return; }
  }
  if (before > 600 * 1048576) log(`libcef.so 有 ${(before / 1048576).toFixed(0)} MB，多半是没去符号。发布前在 Linux 上跑一次 strip --strip-unneeded`);
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const a = process.argv.slice(2), val = f => (a.includes(f) ? a[a.indexOf(f) + 1] : undefined), here = `${process.platform}-${process.arch}`;
  if (a.includes('--postinstall') && process.env.KUAW_FETCH_CEF !== '1') process.exit(0);
  const want = val('--platform') ?? here, list = want === 'all' ? Object.keys(CEF_SHA256) : want.split(',');
  try {
    for (const p of list) await fetchCef(p, { ...(val('--out') ? { out: resolve(val('--out')) } : {}), archive: val('--archive'), force: a.includes('--force') });
  } catch (e) { console.error(`取 CEF 失败：${e.message}`); process.exit(1); }
}
