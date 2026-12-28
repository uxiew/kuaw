// kuaw update-keygen & kuaw update-sign：
// 为 @kuaw/updater 生成 RFC 8032 Ed25519 密钥对，并对各平台单文件二进制产出带域隔离签名的 latest.json 清单。
// 全程仅用 Node.js 内置 node:crypto（OpenSSL Ed25519 + SHA-256），零外部包耦合，克隆即用。
import { createHash, createPrivateKey, createPublicKey, generateKeyPairSync, sign, verify, type KeyObject } from 'node:crypto';
import { existsSync, mkdirSync, readdirSync, readFileSync, statSync, writeFileSync } from 'node:fs';
import { basename, dirname, join, resolve } from 'node:path';
import { audit } from './binary-audit.ts';
import { nativeSpan } from './packer.ts';

// RFC 8410 Ed25519 PKCS#8 DER 固定前缀（16 字节，后接 32 字节原始私钥种子）
const ED25519_PKCS8_PREFIX = Buffer.from('302e020100300506032b657004220420', 'hex');
const UPDATE_DOMAIN = 'kuaw-update-v1';
const SEMVER_RE = /^v?(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)(?:-([0-9A-Za-z.-]+))?(?:\+([0-9A-Za-z.-]+))?$/;

/** keep：新文件里 [from, to) 这一段用户手上已经有了，别的字节都在 url 那个小文件里 */
export interface UpdateDelta { readonly url: string; readonly size: number; readonly keep: readonly [from: number, to: number] }
export interface SignedPlatformAsset {
  readonly url: string;
  readonly size: number;
  readonly sha256: string;
  readonly signature: string;
  /** 见 @kuaw/updater 的 UpdateDelta */
  readonly delta?: UpdateDelta;
  /** 见 @kuaw/updater 的 UpdateBundleFile */
  readonly bundle?: readonly { readonly path: string; readonly url: string; readonly size: number; readonly sha256: string; readonly signature: string }[];
}

export interface SignedUpdateManifest {
  readonly schema: 1;
  readonly appId?: string;
  readonly version: string;
  readonly pubDate?: string;
  readonly notes?: string;
  readonly platforms: Readonly<Record<string, SignedPlatformAsset>>;
}

export interface UpdateKeyPair {
  /** 32 字节原始私钥种子（64 位小写 Hex，严禁提交到公开仓库） */
  readonly privateKeyHex: string;
  /** 32 字节原始公钥（64 位小写 Hex，直接内嵌到客户端 checkUpdate/useUpdater 的 publicKey） */
  readonly publicKeyHex: string;
  readonly publicKeyBase64: string;
}

function decodeSeed32(raw: string): Buffer | null {
  const s = raw.trim();
  if (!s) return null;
  if (/^[0-9a-fA-F]{64}$/.test(s)) return Buffer.from(s, 'hex');
  const b64 = s.replace(/-/g, '+').replace(/_/g, '/');
  const padded = b64 + '='.repeat((4 - (b64.length % 4)) % 4);
  if (!/^[A-Za-z0-9+/]+=*$/.test(padded)) return null;
  const b = Buffer.from(padded, 'base64');
  return b.length === 32 ? b : null;
}

function formatSigningRecord(appId: string, version: string, platform: string, size: number, sha256: string): string {
  if (/[\r\n]/.test(appId) || /[\r\n]/.test(version) || /[\r\n]/.test(platform)) {
    throw Error('更新签名记录字段不得包含换行符');
  }
  return `${UPDATE_DOMAIN}\n${appId}\n${version}\n${platform}\n${size}\n${sha256.toLowerCase()}`;
}

export function generateUpdateKeyPair(): UpdateKeyPair {
  const { publicKey, privateKey } = generateKeyPairSync('ed25519');
  const privDer = privateKey.export({ format: 'der', type: 'pkcs8' });
  const pubDer = publicKey.export({ format: 'der', type: 'spki' });
  const seed = privDer.subarray(privDer.length - 32);
  const pub = pubDer.subarray(pubDer.length - 32);
  const probe = Buffer.from('kuaw-ed25519-selfcheck', 'utf8');
  const sig = sign(null, probe, privateKey);
  if (!verify(null, probe, publicKey, sig)) {
    throw Error('Ed25519 密钥对自检失败');
  }
  return {
    privateKeyHex: seed.toString('hex'),
    publicKeyHex: pub.toString('hex'),
    publicKeyBase64: pub.toString('base64'),
  };
}

export function loadEd25519PrivateKey(rawOrFile: string): { privateKey: KeyObject; publicKey: KeyObject; publicKeyHex: string } {
  const trimmed = String(rawOrFile ?? '').trim();
  if (!trimmed) {
    throw Error('未提供 Ed25519 更新私钥：请传 --key <私钥文件或 64 位 Hex 种子>，或设置环境变量 KUAW_UPDATE_PRIVKEY');
  }
  const content = existsSync(trimmed) && statSync(trimmed).isFile() ? readFileSync(trimmed, 'utf8').trim() : trimmed;
  let privateKey: KeyObject;
  if (content.includes('BEGIN PRIVATE KEY')) {
    privateKey = createPrivateKey({ key: content, format: 'pem', type: 'pkcs8' });
  } else {
    const firstLine = content.split(/\r?\n/).map(l => l.trim()).find(l => l && !l.startsWith('#')) ?? '';
    const seed = decodeSeed32(firstLine);
    if (!seed) {
      throw Error('Ed25519 私钥格式不合法（需为 64 位十六进制种子、44 字符 Base64 种子或 PKCS#8 PEM 文件）');
    }
    privateKey = createPrivateKey({
      key: Buffer.concat([ED25519_PKCS8_PREFIX, seed]),
      format: 'der',
      type: 'pkcs8',
    });
  }
  const publicKey = createPublicKey(privateKey);
  const pubDer = publicKey.export({ format: 'der', type: 'spki' });
  const publicKeyHex = pubDer.subarray(pubDer.length - 32).toString('hex');
  return { privateKey, publicKey, publicKeyHex };
}

/** 自动识别单文件二进制所属的平台键（通用 Mach-O 同时覆盖 macos-arm64 与 macos-x64） */
export function detectBinaryPlatforms(filePath: string): string[] {
  const b = readFileSync(filePath);
  if (b.length >= 32 && b.readUInt32BE(0) === 0xcafebabe) {
    const n = b.readUInt32BE(4);
    const out: string[] = [];
    for (let i = 0; i < n && 8 + (i + 1) * 20 <= b.length; i++) {
      const cpu = b.readUInt32BE(8 + i * 20);
      if (cpu === 0x0100000c && !out.includes('macos-arm64')) out.push('macos-arm64');
      else if (cpu === 0x01000007 && !out.includes('macos-x64')) out.push('macos-x64');
    }
    if (out.length) return out;
  }
  try {
    const a = audit(filePath);
    if (a.kind === 'Mach-O' && (a.arch === 'arm64' || a.arch === 'x64')) return [`macos-${a.arch}`];
    if (a.kind === 'PE' && (a.arch === 'x64' || a.x64)) return ['windows-x64'];
    if (a.kind === 'ELF' && (a.arch === 'arm64' || a.arch === 'x64')) return [`linux-${a.arch}`];
  } catch {}
  return [];
}

export interface SignUpdateOptions {
  readonly version: string;
  readonly privateKey: string;
  /** 明确指定的 <platform>=<file> 或待自动扫描的单文件/目录列表 */
  readonly inputs: readonly string[];
  readonly baseUrl?: string;
  readonly appId?: string;
  readonly notes?: string;
  readonly pubDate?: string;
  readonly outFile?: string;
}

export function buildSignedUpdateManifest(opts: SignUpdateOptions): {
  manifest: SignedUpdateManifest;
  publicKeyHex: string;
  filesByPlatform: Record<string, string>;
} {
  const version = String(opts.version ?? '').trim();
  if (!SEMVER_RE.test(version)) {
    throw Error(`--update-version 必须是合法的 SemVer 2.0.0 版本号（如 2.1.2），当前为 "${version}"`);
  }
  const { privateKey, publicKey, publicKeyHex } = loadEd25519PrivateKey(opts.privateKey);
  const appId = (opts.appId ?? '').trim();
  const baseUrl = (opts.baseUrl ?? '').trim().replace(/\/+$/, '');
  const pubDate = (opts.pubDate ?? new Date().toISOString().slice(0, 10)).trim();
  if (pubDate && !/^\d{4}-\d{2}-\d{2}$/.test(pubDate)) {
    throw Error(`--date 必须是纯日期 YYYY-MM-DD（不带时区或时间），当前为 "${pubDate}"`);
  }

  const filesByPlatform: Record<string, string> = {}, apps: Record<string, string> = {}; // 从 .app 里取的程序 → 那个 .app
  /** 给的是 .app 就取里面的程序 */
  const exeIn = (p: string): string => {
    if (!p.endsWith('.app') || !statSync(p).isDirectory()) return p;
    const bin = /<key>CFBundleExecutable<\/key>\s*<string>([^<]+)</.exec(readFileSync(join(p, 'Contents/Info.plist'), 'utf8'))?.[1];
    if (!bin) throw Error(`${p} 的 Info.plist 里没有写程序名`);
    const exe = join(p, 'Contents/MacOS', bin);
    apps[exe] = p;
    return exe;
  };
  for (const raw of opts.inputs) {
    const eq = raw.indexOf('=');
    if (eq > 0 && /^[a-z0-9]+-[a-z0-9]+$/i.test(raw.slice(0, eq))) {
      const plat = raw.slice(0, eq).trim().toLowerCase();
      const given = resolve(raw.slice(eq + 1).trim()), fp = existsSync(given) ? exeIn(given) : given;
      if (!existsSync(fp) || !statSync(fp).isFile()) throw Error(`找不到 ${plat} 对应的二进制文件：${fp}`);
      filesByPlatform[plat] = fp;
      continue;
    }
    const p = resolve(raw);
    if (!existsSync(p)) throw Error(`找不到输入路径：${p}`);
    const one = exeIn(p), candidates = one !== p ? [one] : statSync(p).isDirectory()
      ? readdirSync(p).map(n => exeIn(join(p, n))).filter(f => statSync(f).isFile() && !/\.(json|txt|dmg|zip|gz|deb|aar|delta)$/i.test(f)).sort()
      : [p];
    for (const f of candidates) {
      const plats = detectBinaryPlatforms(f);
      if (!plats.length && candidates.length === 1 && (one !== p || !statSync(p).isDirectory())) {
        throw Error(`无法自动识别文件所属平台，请改用 <平台>=<文件路径> 语法（如 macos-arm64=${raw}）`);
      }
      for (const plat of plats) if (apps[f] || !apps[filesByPlatform[plat] ?? '']) filesByPlatform[plat] = f; // .app 优先：上次签清单时拷出来的程序可能还在同一个目录里
    }
  }

  const platKeys = Object.keys(filesByPlatform).sort();
  if (!platKeys.length) {
    throw Error('未找到任何可签名的桌面单文件可执行程序');
  }

  const platforms: Record<string, SignedPlatformAsset> = {}, siteDir = opts.outFile ? dirname(resolve(opts.outFile)) : '';
  /** 增量包：去掉原生那一段之后剩下的字节。不用签名：客户端拼完要和上面签过名的整包摘要对上，对不上就改下整包 */
  const delta = (fileName: string, bytes: Buffer): { delta?: UpdateDelta } => {
    const keep = siteDir ? nativeSpan(bytes) : null;
    if (!keep || keep[1] - keep[0] < bytes.length * 0.3) return {};
    const rest = Buffer.concat([bytes.subarray(0, keep[0]), bytes.subarray(keep[1])]);
    return { delta: { url: place(`${fileName}.delta`, rest), size: rest.length, keep } };
  };
  const signed = (platform: string, bytes: Buffer) => {
    const sha256 = createHash('sha256').update(bytes).digest('hex'), record = Buffer.from(formatSigningRecord(appId, version, platform, bytes.length, sha256), 'utf8'), s = sign(null, record, privateKey);
    if (!verify(null, record, publicKey, s)) throw Error(`Ed25519 签名自检未通过：${platform}`);
    return { size: bytes.length, sha256, signature: s.toString('base64') };
  };
  const urlOf = (name: string) => (baseUrl ? `${baseUrl}/${encodeURIComponent(name)}` : name);
  /** 要上传的文件都放到清单旁边，返回下载地址 */
  const place = (name: string, bytes: Buffer): string => { mkdirSync(siteDir, { recursive: true }); writeFileSync(join(siteDir, name), bytes); return urlOf(name); };
  /** .app 里除了程序的每个文件。客户端只下和手上不一样的，平时就是 Info.plist 一个 */
  const bundleOf = (app: string, exe: string, platform: string, tag: string) => (readdirSync(app, { recursive: true }) as string[])
    .map(f => f.replaceAll('\\', '/')).filter(f => f.startsWith('Contents/') && join(app, f) !== exe && statSync(join(app, f)).isFile()).sort()
    .map(path => { const bytes = readFileSync(join(app, path)); return { path, url: place(`${tag}-${version}-${path.replaceAll('/', '-')}`, bytes), ...signed(`${platform}:${path}`, bytes) }; });
  for (const platform of platKeys) {
    const file = filesByPlatform[platform]!, app = siteDir ? apps[file] : undefined;
    const bytes = readFileSync(file);
    if (bytes.length < 64) throw Error(`二进制文件过小（< 64 字节）：${file}`);
    const tag = platKeys.filter(k => filesByPlatform[k] === file).length > 1 ? 'macos' : platform; // 通用二进制两种芯片共用一份，别传两遍
    const name = app ? `${basename(file)}-${tag}` : basename(file); // .app 里的程序单独拷一份出来，好上传
    const here = !siteDir || (!app && dirname(file) === siteDir); // 已经在清单旁边的不用再拷
    platforms[platform] = { url: here ? urlOf(name) : place(name, bytes), ...signed(platform, bytes), ...delta(name, bytes), ...(app ? { bundle: bundleOf(app, file, platform, tag) } : {}) };
  }

  const manifest: SignedUpdateManifest = {
    schema: 1,
    ...(appId ? { appId } : {}),
    version,
    ...(pubDate ? { pubDate } : {}),
    ...(opts.notes?.trim() ? { notes: opts.notes.trim() } : {}),
    platforms,
  };

  if (opts.outFile) {
    const outAbs = resolve(opts.outFile);
    mkdirSync(dirname(outAbs), { recursive: true });
    writeFileSync(outAbs, `${JSON.stringify(manifest, null, 2)}\n`, 'utf8');
  }
  return { manifest, publicKeyHex, filesByPlatform };
}

export function runUpdateKeygenCli(outDir?: string): UpdateKeyPair {
  const pair = generateUpdateKeyPair();
  if (outDir) {
    const dir = resolve(outDir);
    mkdirSync(dir, { recursive: true });
    const keyFile = join(dir, 'kuaw-update.key');
    const pubFile = join(dir, 'kuaw-update.pub');
    writeFileSync(keyFile, `${pair.privateKeyHex}\n`, { encoding: 'utf8', mode: 0o600 });
    writeFileSync(pubFile, `${pair.publicKeyHex}\n`, { encoding: 'utf8', mode: 0o644 });
    console.log(`已生成 Ed25519 更新签名密钥对：\n  私钥种子（0600，切勿提交入库）：${keyFile}\n  客户端公钥（内嵌至业务代码）：${pubFile}\n  PUBLIC_KEY=${pair.publicKeyHex}`);
  } else {
    console.log(`PUBLIC_KEY=${pair.publicKeyHex}\nKUAW_UPDATE_PRIVKEY=${pair.privateKeyHex}`);
  }
  return pair;
}
