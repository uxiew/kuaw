// 让业务跑在标准 Node 子进程里：fd 0 收事件，fd 3 交帧。加 --inspect 就能用任何 Node 调试器。必须最先执行，所以用 node --import 加载。
import { spawn } from 'node:child_process';
import { appendFileSync, chmodSync, copyFileSync, existsSync, mkdirSync, readdirSync, readFileSync, renameSync, rmdirSync, statSync, unlinkSync, writeFileSync, writeSync } from 'node:fs';
import { homedir, hostname, tmpdir } from 'node:os';
import { join } from 'node:path';
import './protocol.ts';

const rmFile = (p: string) => {
  try { if (p && existsSync(p)) unlinkSync(p); } catch {}
};
const write = (b: Uint8Array) => {
  for (let o = 0; o < b.length;) {
    try { o += writeSync(3, b, o); } catch (e) { if ((e as NodeJS.ErrnoException).code !== 'EAGAIN') throw e; }
  }
};
// 二进制消息默认给 ArrayBuffer，和发布后一样：那边的引擎没有 Blob。不改的话，开发时拿到的是 Blob，打包后又变了
const NodeWebSocket = globalThis.WebSocket;
if (NodeWebSocket) globalThis.WebSocket = class WebSocket extends NodeWebSocket {
  constructor(url: string | URL, arg?: ConstructorParameters<typeof NodeWebSocket>[1]) { super(url, arg); this.binaryType = 'arraybuffer'; }
} as typeof NodeWebSocket;
globalThis.kuaw = {
  now: () => Number(process.hrtime.bigint()),
  cpu: () => process.cpuUsage().user * 1e3,
  jsEngine: () => 'node-dev',
  log: s => console.error(s),
  mem: () => process.memoryUsage().heapUsed,
  readFile(path) {
    try { return readFileSync(path, 'utf8'); } catch { return null; }
  },
  writeFile(path, content, ownerOnly) {
    try { writeFileSync(path, content, { encoding: 'utf8', mode: ownerOnly ? 0o600 : 0o666 }); return true; } catch { return false; }
  },
  existsFile(path) {
    try { return Boolean(path) && existsSync(path); } catch { return false; }
  },
  mkdirp(path) {
    try {
      if (!path) return false;
      mkdirSync(path, { recursive: true });
      return statSync(path).isDirectory();
    } catch {
      return false;
    }
  },
  removeFile(path) {
    try {
      if (!path || !existsSync(path)) return false;
      const st = statSync(path);
      if (st.isDirectory()) rmdirSync(path);
      else unlinkSync(path);
      return true;
    } catch {
      return false;
    }
  },
  dataDir(appName) {
    const app = appName ?? 'kuaw';
    const override = process.env.KUAW_DATA_DIR;
    if (override) return app ? join(override, app) : override;
    if (process.platform === 'darwin') {
      const base = join(process.env.HOME || homedir(), 'Library', 'Application Support');
      return app ? join(base, app) : base;
    }
    if (process.platform === 'win32') {
      const base = process.env.APPDATA || join(process.env.USERPROFILE || homedir(), 'AppData', 'Roaming');
      return app ? join(base, app) : base;
    }
    const base = process.env.XDG_CONFIG_HOME || join(process.env.HOME || homedir(), '.config');
    return app ? join(base, app) : base;
  },
  statFile(path) {
    try {
      if (!path) return null;
      const st = statSync(path);
      return `${st.isDirectory() ? 'd' : 'f'}\t${Math.max(0, Math.trunc(st.size))}\t${Math.max(0, Math.trunc(st.mtimeMs))}`;
    } catch {
      return null;
    }
  },
  listDir(path) {
    try {
      if (!path) return null;
      const names = readdirSync(path);
      let out = '';
      for (const rawName of names) {
        if (rawName === '.' || rawName === '..') continue;
        const clean = rawName.replace(/[\t\r\n]/g, ' ');
        let kind = 'f', sz = 0, mt = 0;
        try {
          const st = statSync(join(path, rawName));
          kind = st.isDirectory() ? 'd' : 'f';
          sz = Math.max(0, Math.trunc(st.size));
          mt = Math.max(0, Math.trunc(st.mtimeMs));
        } catch {}
        out += `${clean}\t${kind}\t${sz}\t${mt}\n`;
      }
      return out;
    } catch {
      return null;
    }
  },
  renameFile(from, to) {
    try {
      if (!from || !to) return false;
      try {
        renameSync(from, to);
      } catch (e) {
        if ((e as NodeJS.ErrnoException).code !== 'EXDEV') throw e;
        copyFileSync(from, to);
        unlinkSync(from);
      }
      return true;
    } catch {
      return false;
    }
  },
  copyFile(from, to) {
    try {
      if (!from || !to || statSync(from).isDirectory()) return false;
      copyFileSync(from, to);
      return true;
    } catch {
      return false;
    }
  },
  osInfo() {
    const home = process.env.HOME || process.env.USERPROFILE || homedir() || '.';
    const tmp = process.env.TMPDIR || tmpdir() || '/tmp';
    let cwd = '.';
    try { cwd = process.cwd(); } catch {}
    const loc = process.env.LC_ALL || process.env.LANG || Intl.DateTimeFormat().resolvedOptions().locale || 'en-US';
    let host = 'localhost';
    try { host = hostname() || 'localhost'; } catch {}
    return `${home}\n${tmp}\n${cwd}\n${loc}\n${host}\n${process.pid}`;
  },
  getEnv(key) {
    if (!key) return null;
    const v = process.env[key];
    return v === undefined ? null : v;
  },
  platformInfo() {
    const os = process.platform === 'win32' ? 'windows' : process.platform === 'darwin' ? 'macos' : 'linux';
    const arch = process.arch === 'arm64' ? 'arm64' : 'x64';
    return `${os}-${arch}`;
  },
  exePath() {
    // 开发态子进程的 process.execPath 是系统的 node，严禁当成业务单文件覆盖；仅在显式设置 KUAW_UPDATER_EXE 时开放测试替换
    return process.env.KUAW_UPDATER_EXE?.trim() ?? '';
  },
  readBytes(path) {
    try {
      const b = readFileSync(path);
      return b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength);
    } catch {
      return null;
    }
  },
  writeBytes(path, ab, byteOffset = 0, byteLength = ab.byteLength - byteOffset, append = false) {
    try {
      const view = new Uint8Array(ab, byteOffset, byteLength);
      if (append) appendFileSync(path, view);
      else writeFileSync(path, view);
      return true;
    } catch {
      return false;
    }
  },
  replaceExe(stagedPath, targetPath) {
    const target = (targetPath?.trim() || process.env.KUAW_UPDATER_EXE?.trim()) ?? '';
    if (!target) return 'ERR_NO_TARGET';
    if (!stagedPath || !existsSync(stagedPath)) return 'ERR_NO_STAGED';
    try {
      const h = readFileSync(stagedPath);
      const okMagic = process.platform === 'win32'
        ? h.length >= 64 && h[0] === 0x4d && h[1] === 0x5a
        : process.platform === 'darwin'
          ? h.length >= 32 && ((h.readUInt32LE(0) === 0xfeedfacf) || (h.readUInt32BE(0) === 0xcafebabe && h[7]! >= 1 && h[7]! <= 8))
          : h.length >= 64 && h.readUInt32BE(0) === 0x7f454c46 && h[4] === 2;
      if (!okMagic) return 'ERR_BAD_BINARY';
      if (process.platform === 'win32') {
        const oldP = `${target}.old`, swapP = `${target}.kuaw-swap`;
        copyFileSync(stagedPath, swapP);
        rmFile(stagedPath);
        rmFile(oldP);
        const had = existsSync(target);
        if (had) renameSync(target, oldP);
        try { renameSync(swapP, target); } catch (e) { if (had) renameSync(oldP, target); throw e; }
        rmFile(oldP);
        return '';
      }
      chmodSync(stagedPath, 0o755);
      try {
        renameSync(stagedPath, target);
      } catch (e) {
        const code = (e as NodeJS.ErrnoException).code;
        if (code === 'EACCES' || code === 'EPERM' || code === 'EROFS') return 'ERR_PERMISSION_DENIED';
        if (code !== 'EXDEV') return 'ERR_RENAME_FAILED';
        const swapP = `${target}.kuaw-swap.${process.pid}`;
        copyFileSync(stagedPath, swapP);
        chmodSync(swapP, 0o755);
        renameSync(swapP, target);
        rmFile(stagedPath);
      }
      return '';
    } catch (e) {
      const code = (e as NodeJS.ErrnoException).code;
      return code === 'EACCES' || code === 'EPERM' || code === 'EROFS' ? 'ERR_PERMISSION_DENIED' : 'ERR_RENAME_FAILED';
    }
  },
  relaunch(targetPath, argsNewline) {
    const target = (targetPath?.trim() || process.env.KUAW_UPDATER_EXE?.trim()) ?? '';
    if (!target || !existsSync(target)) return false;
    try {
      const args = argsNewline ? argsNewline.split('\n').filter(Boolean) : [];
      const child = spawn(target, args, { detached: true, stdio: 'ignore' });
      child.unref();
      return true;
    } catch {
      return false;
    }
  },
  strs(list, ab, n, off) {
    const b = Buffer.from(ab), u = new Uint32Array(ab);
    let o = 0;
    for (let i = 0; i < n; i += 2) {
      const s = list[i + 1] as string, at = list[i] as number, l = Buffer.byteLength(s);
      if (off + o + l > b.length) return -1;
      b.write(s, off + o);
      u[at] = o;
      u[at + 1] = l;
      o += l;
    }
    return o;
  },
  submit(ab, n) {
    const h = Buffer.alloc(4 + n);
    h.writeUInt32LE(n, 0);
    h.set(new Uint8Array(ab, 0, n), 4);
    write(h);
  },
};
let q: Buffer = Buffer.alloc(0);
process.stdin.on('data', (d: Buffer) => {
  q = q.length ? Buffer.concat([q, d]) : d;
  let p = 0;
  while (q.length - p >= 16) {
    const n = q.readUInt32LE(p + 12);
    if (q.length - p < 16 + n) break;
    const at = p;
    p += 16 + n;
    try { kuaw.onevent?.(q.readUInt32LE(at), q.readUInt32LE(at + 4), q.readUInt32LE(at + 8), q.toString('utf8', at + 16, p)); }
    catch (e) { if (!process.emit('uncaughtException', e as Error)) console.error(e); } // 一个事件处理出错，不能让后面的事件丢掉
  }
  q = q.subarray(p);
}).on('end', () => process.exit(0)); // 界面进程没了就跟着退，不留孤儿
