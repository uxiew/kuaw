// 让业务跑在标准 Node 子进程里：fd 0 收事件，fd 3 交帧。加 --inspect 就能用任何 Node 调试器。必须最先执行，所以用 node --import 加载。
import { existsSync, mkdirSync, readFileSync, rmdirSync, statSync, unlinkSync, writeFileSync, writeSync } from 'node:fs';
import { homedir } from 'node:os';
import { join } from 'node:path';
import './protocol.ts';

const write = (b: Uint8Array) => {
  for (let o = 0; o < b.length;) {
    try { o += writeSync(3, b, o); } catch (e) { if ((e as NodeJS.ErrnoException).code !== 'EAGAIN') throw e; }
  }
};
globalThis.kuaw = {
  now: () => Number(process.hrtime.bigint()),
  cpu: () => process.cpuUsage().user * 1e3,
  log: s => console.error(s),
  mem: () => process.memoryUsage().heapUsed,
  readFile(path) {
    try { return readFileSync(path, 'utf8'); } catch { return null; }
  },
  writeFile(path, content) {
    try { writeFileSync(path, content, 'utf8'); return true; } catch { return false; }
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
