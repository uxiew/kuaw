// libghostty-vt（终端的转义序列解析和屏幕模型，MIT 许可）的下载与构建。只有带 pty 扩展的桌面应用才会走到这里。
// 用官方专门发布的源码包和依赖包，不用 GitHub 的仓库压缩包：后者有几十 MB，而且 zig 还得自己联网取依赖，会报 400 或哈希不符。
// 升级版本：改 version，再照 https://release.files.ghostty.org/libghostty-vt/版本号/SHA256SUMS 更新两个校验值。
import { createHash } from 'node:crypto';
import { cpSync, existsSync, mkdirSync, readdirSync, readFileSync, renameSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { basename, dirname, join } from 'node:path';

export const GHOSTTY_LOCK = {
  version: '1.1.0',
  sha256: 'e6bc7f1299b57c74c61fbf8d8a05cc102974d0a848731dae568bb7a362eee570',
  depsSha256: 'a4165a3ad16193a0740eb77d1b1379d43cfd90f42d42a89bf74ce21794eb5ac8',
};

/** 编译方法变了（比如下面的 patchLibc）就加一，让旧的缓存作废 */
const RECIPE = 2;

/**
 * 让它老老实实用系统的 C 库。关了 SIMD 它就当没有 C 库，在 Linux 上往静态库里塞一个永远返回空的 calloc 和一个什么都不做的 free。
 * 那两个是弱符号，作者以为真的会盖过它们，可真的在 libc.so 里，链接器偏偏选静态库里的：整个程序的 calloc 全坏，一启动就段错误。
 */
function patchLibc(dir) {
  const f = join(dir, 'src/build/GhosttyZig.zig'), old = '.link_libc = if (cfg.simd) true else null,', s = readFileSync(f, 'utf8');
  if (s.split(old).length !== 2) throw Error(`libghostty-vt 的 ${basename(f)} 变了，patchLibc 要跟着改。跳过它的话，Linux 版会一启动就崩`);
  writeFileSync(f, s.replace(old, '.link_libc = true,'));
}

const alive = pid => { try { process.kill(pid, 0); return true; } catch (e) { return e.code === 'EPERM'; } };
/** 占着锁的进程是不是已经没了。没写上 pid 就被杀的，看锁建了多久 */
function stale(lock) {
  try { return !alive(+readFileSync(join(lock, 'pid'), 'utf8')); } catch {}
  try { return Date.now() - statSync(lock).mtimeMs > 5000; } catch { return false; }
}
/**
 * 生成一个目录：要么完整出现，要么不出现。锁只为省事，几个测试同时要同一份产物时不必各编两分钟；
 * 真撞上了也不会坏，因为每个进程写自己的临时目录，最后一步改名才算数。
 */
async function once(dir, make) {
  const ok = join(dir, '.ok'), lock = `${dir}.lock`, part = `${dir}.${process.pid}`;
  mkdirSync(dirname(dir), { recursive: true });
  while (!existsSync(ok)) {
    try { mkdirSync(lock); } catch (e) {
      if (e.code !== 'EEXIST') throw e;
      if (stale(lock)) rmSync(lock, { recursive: true, force: true });
      else await new Promise(r => setTimeout(r, 300));
      continue;
    }
    try {
      writeFileSync(join(lock, 'pid'), String(process.pid));
      if (existsSync(ok)) return;
      for (const f of readdirSync(dirname(dir))) { // 半路被杀的进程留下的临时目录，一个有几百 MB
        const pid = f.startsWith(`${basename(dir)}.`) ? +f.slice(basename(dir).length + 1) : 0;
        if (pid && !alive(pid)) rmSync(join(dirname(dir), f), { recursive: true, force: true });
      }
      rmSync(part, { recursive: true, force: true });
      mkdirSync(part);
      await make(part);
      writeFileSync(join(part, '.ok'), '');
      try { renameSync(part, dir); } catch (e) { if (!existsSync(ok)) throw e; }
    } finally {
      rmSync(part, { recursive: true, force: true });
      rmSync(lock, { recursive: true, force: true });
    }
  }
}
/** 下载并核对。连接僵死时（20 秒没有新数据）断开重连，从断点接着下，不从头来 */
async function download(url, sha256) {
  let parts = [], got = 0;
  for (let tries = 1; ; tries++) {
    const ac = new AbortController();
    let timer;
    const feed = () => { clearTimeout(timer); timer = setTimeout(() => ac.abort(Error('20 秒没收到数据')), 20_000); };
    try {
      feed();
      const r = await fetch(url, { signal: ac.signal, headers: got ? { range: `bytes=${got}-` } : {} });
      if (!r.ok) throw Error(`HTTP ${r.status}`);
      if (r.status !== 206) { parts = []; got = 0; }
      for await (const c of r.body) { feed(); parts.push(c); got += c.length; }
      const data = Buffer.concat(parts), hash = createHash('sha256').update(data).digest('hex');
      if (hash === sha256) return data;
      parts = []; got = 0;
      throw Error(`SHA-256 不符：期望 ${sha256}，实际 ${hash}`);
    } catch (e) {
      if (tries === 5) throw Error(`下载 ${url} 失败：${e.message}`);
    } finally { clearTimeout(timer); }
  }
}
async function unpack(name, sha256, dir, exec) {
  const tgz = join(dir, name);
  writeFileSync(tgz, await download(`https://release.files.ghostty.org/libghostty-vt/${GHOSTTY_LOCK.version}/${name}`, sha256));
  await exec('tar', ['xzf', name], {}, dir); // 用相对路径，原因见 build-native.mjs 的 fetchSources
  rmSync(tgz);
}

/** 返回 { include, lib }：头文件目录和静态库。结果按平台缓存在 root 下，每个平台只有第一次要编一两分钟 */
export async function ensureGhosttyVt({ target, arch, root, exec, log = () => {} }) {
  const cpu = arch === 'arm64' ? 'aarch64' : 'x86_64';
  const triple = { macos: `${cpu}-macos.13.0`, linux: `${cpu}-linux-gnu.2.28`, windows: `${cpu}-windows-gnu` }[target];
  if (!triple) throw Error(`libghostty-vt 不支持 ${target}`);
  const name = `libghostty-vt-${GHOSTTY_LOCK.version}`, base = join(root, `${name}-r${RECIPE}`), out = join(base, triple);
  await once(out, async part => {
    const src = join(base, 'src');
    await once(src, async p => {
      log(`下载 ${name}（约 10 MB）`);
      await Promise.all([unpack(`${name}.tar.gz`, GHOSTTY_LOCK.sha256, p, exec), unpack(`${name}-deps.tar.gz`, GHOSTTY_LOCK.depsSha256, p, exec)]);
      patchLibc(join(p, name));
    });
    log(`编译 libghostty-vt（${triple}），只有第一次要等`);
    const prefix = join(part, 'prefix'), cache = join(part, 'cache');
    // 缓存必须是空的专用目录：和别的 zig 工程共用时，zig 0.17 见到用不上的依赖包会直接崩溃（reached unreachable code）
    await exec('zig', [
      'build', '--build-file', join(src, name, 'build.zig'), '--system', join(src, `${name}-deps`), '--prefix', prefix, '--cache-dir', cache,
      '-Dsimd=false', '-Doptimize=ReleaseSmall', `-Dtarget=${triple}`,
    ], { ZIG_GLOBAL_CACHE_DIR: cache, ZIG_LOCAL_CACHE_DIR: cache });
    const lib = readdirSync(join(prefix, 'lib')).find(f => f === 'libghostty-vt.a' || f === 'ghostty-vt-static.lib');
    if (!lib) throw Error('libghostty-vt 编完了，但没有静态库');
    const a = join(part, 'libghostty-vt.a');
    cpSync(join(prefix, 'lib', lib), a);
    // 它捆着一份 zig 运行库，里面自带的 memcpy、strlen 会盖掉系统的快版本，全程序跟着变慢。最后链接时编译器本来就会补上需要的，删掉。
    // macOS 上那份不带这些函数，而且苹果的链接器不会替 zig 的运行库补缺，留着
    if (target !== 'macos') {
      const extra = (await exec('zig', ['ar', 't', a])).split('\n').map(x => x.trim().split(/[\\/]/).at(-1)).filter(x => /^(compiler_rt|ubsan_rt)\.o(bj)?$/.test(x));
      if (!extra.some(x => x.startsWith('compiler_rt'))) throw Error('libghostty-vt 的静态库里没找到 compiler_rt，打包方式变了，这里要跟着改');
      await exec('zig', ['ar', 'd', a, ...extra]);
    }
    cpSync(join(prefix, 'include'), join(part, 'include'), { recursive: true });
    cpSync(join(src, name, 'LICENSE'), join(part, 'LICENSE'));
    for (const d of [prefix, cache]) rmSync(d, { recursive: true, force: true });
  });
  return { include: join(out, 'include'), lib: join(out, 'libghostty-vt.a') };
}
