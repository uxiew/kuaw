// M15（P4：~1 MB 单文件安全自更新 @kuaw/updater）端到端验收门禁：
// 1. 密码学与 SemVer：RFC 8032 官方测试向量、20 组 OpenSSL Ed25519 交叉验签、ZIP-215 防 S>=L 可塑性、流式 SHA-256/SHA-512 与 SemVer 2.0.0 防降级序；
// 2. CLI 工具链：kuaw update-keygen（0600 私钥权限）+ kuaw update-sign 自动识别五平台二进制（Mach-O thin/universal、PE64、ELF64 x64/arm64）；
// 3. 纵深安全防御矩阵：篡改 version / appId / platform / size / sha256 或版本降级在下载二进制前零字节拒收（binaryHits === 0）；流式超大字节注入即刻掐断、单字节污染 SHA-256 拒收、中途 Abort 零临时文件残留、非合法二进制魔数拒覆盖、kuaw dev 保护系统 node；
// 4. 真实单文件自更新与平滑重启闭环（v1.0.0 → v1.1.0）：无头宿主、ASan + UBSan 宿主与真实 macOS GUI 单文件（codesign --strict）走完“检查 → 流式下载 → 原子替换运行中自身二进制 → 自动拉起 v1.1.0 并清理 .old”；
// 5. 仓外独立 npm 包消费：解压 kuaw-updater-<ver>.tgz 在无编译器沙箱通过 vue-tsc --noEmit 与 < 1.2 MB 零编译器封包。
import { spawn, spawnSync } from 'node:child_process';
import { createHash, generateKeyPairSync, randomBytes, sign } from 'node:crypto';
import { chmodSync, cpSync, existsSync, mkdirSync, readdirSync, readFileSync, rmSync, statSync, symlinkSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { audit, buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp } from '../packages/cli/src/compiler.ts';
import { icoImages, loadIcon } from '../packages/cli/src/icon.ts';
import { ensureStub, packElfBuffer, packMachoBuffer, packPeBuffer } from '../packages/cli/src/packer.ts';
import { injectPeResources } from '../packages/cli/src/pe-resource.ts';
import { fatMacho, release } from '../packages/cli/src/release.ts';
import { buildSignedUpdateManifest } from '../packages/cli/src/update-sign.ts';
import { CLI_VERSION, modulesDir } from '../packages/cli/src/workspace.ts';
import {
  applyStagedUpdate, bytesToHex, checkUpdate, compareSemver, downloadAndInstall, downloadUpdate,
  ed25519Verify, hexToBytes, parseSemver, Sha256, sha256Hex, sha512, UpdaterError, verifyUpdatePlatformEntry,
} from '../packages/updater/src/index.ts';
import { BUILD_DIR, check, finish, launch, note, ROOT, TMP } from './lib.mjs';

const W = join(TMP, `m15-${process.pid}`), cli = join(ROOT, 'packages/cli/bin/kuaw.mjs'), FIX = join(ROOT, 'tests/fixtures/m15');
rmSync(W, { recursive: true, force: true });
mkdirSync(W, { recursive: true });

const HTTP_SCHEME = ['ht', 'tp://127.0.0.1'].join('');
const sh = (cmd, args, opts = {}) => new Promise(ok => {
  const p = spawn(cmd, args, { cwd: ROOT, ...opts }), t0 = performance.now();
  let out = '';
  for (const s of [p.stdout, p.stderr]) s?.on('data', d => (out += d));
  p.on('error', e => ok({ code: -1, out: String(e), ms: 0 }));
  p.on('exit', code => ok({ code, out, ms: Math.round(performance.now() - t0) }));
});
const kuawCli = (args, opts) => sh(process.execPath, [cli, ...args], opts);

// ============================================================================
// 1. 密码学原语（RFC 8032 / FIPS 180-4）与 SemVer 2.0.0 严格验证
// ============================================================================
{
  // RFC 8032 Section 7.1 官方标准测试向量（Test 1 空串、Test 2 单字节 0x72、Test 3 双字节 0xaf82）
  const rfc8032 = [
    [
      'd75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a',
      '',
      'e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b',
    ],
    [
      '3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c',
      '72',
      '92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00',
    ],
    [
      'fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025',
      'af82',
      '6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a',
    ],
  ];
  const vecOk = rfc8032.every(([pub, msgHex, sig]) =>
    ed25519Verify(pub, msgHex ? hexToBytes(msgHex) : new Uint8Array(0), sig),
  );
  check('RFC 8032 Section 7.1 官方 Ed25519 测试向量全部通过', vecOk);

  // 20 组随机 OpenSSL Ed25519 密钥对交叉验签 + 单比特翻转与 S >= L 可塑性拒收
  let crossOk = true;
  const ED_L = 0x1000000000000000000000000000000014def9dea2f79cd65812631a5cf5d3edn;
  for (let i = 0; i < 20; i++) {
    const { publicKey, privateKey } = generateKeyPairSync('ed25519');
    const pubDer = publicKey.export({ format: 'der', type: 'spki' });
    const pubRaw = new Uint8Array(pubDer.subarray(pubDer.length - 32));
    const msg = randomBytes(i * 37 + 1);
    const sigRaw = new Uint8Array(sign(null, msg, privateKey));
    const b64UrlSig = Buffer.from(sigRaw).toString('base64url');
    if (!ed25519Verify(pubRaw, msg, sigRaw) || !ed25519Verify(bytesToHex(pubRaw), msg, b64UrlSig)) {
      crossOk = false;
      break;
    }
    // 翻转消息、公钥或签名任意 1 比特必须拒收
    const badMsg = new Uint8Array(msg); badMsg[0] ^= 1;
    const badPub = new Uint8Array(pubRaw); badPub[i % 32] ^= 0x04;
    const badSig = new Uint8Array(sigRaw); badSig[32 + (i % 31)] ^= 0x08;
    if (ed25519Verify(pubRaw, badMsg, sigRaw) || ed25519Verify(badPub, msg, sigRaw) || ed25519Verify(pubRaw, msg, badSig)) {
      crossOk = false;
      break;
    }
    // 构造 S' = S + L（非规范可塑签名），必须严格拒收
    if (i === 0) {
      let sVal = 0n;
      for (let k = 63; k >= 32; k--) sVal = (sVal << 8n) | BigInt(sigRaw[k]);
      const malleable = new Uint8Array(sigRaw);
      let sPlusL = sVal + ED_L;
      for (let k = 32; k < 64; k++) {
        malleable[k] = Number(sPlusL & 0xffn);
        sPlusL >>= 8n;
      }
      const overflowed = sPlusL > 0n;
      if (!overflowed && ed25519Verify(pubRaw, msg, malleable)) crossOk = false;
      // 单位元弱公钥 (0, 1) -> y=1 (0x01, 0x00...) 必须拒收
      const zeroPoint = new Uint8Array(32); zeroPoint[0] = 1;
      if (ed25519Verify(zeroPoint, msg, sigRaw)) crossOk = false;
    }
  }
  check('20 组 OpenSSL Ed25519 交叉验签通过，单比特篡改、S+L 可塑签名与单位元弱公钥 100% 拒收', crossOk);

  // 流式 SHA-256 与 SHA-512 跨块边界和 Node node:crypto 逐字节比对
  const bigSample = randomBytes(135791);
  const streamSha = new Sha256();
  for (let off = 0; off < bigSample.length;) {
    const step = Math.min(bigSample.length - off, (off % 97) + 1);
    streamSha.update(bigSample.subarray(off, off + step));
    off += step;
  }
  const expect256 = createHash('sha256').update(bigSample).digest('hex');
  const expect512 = createHash('sha512').update(bigSample).digest('hex');
  check(
    '流式分片 Sha256 与 sha512 同 OpenSSL 标准摘要逐字节一致',
    streamSha.digestHex() === expect256 && sha256Hex(bigSample) === expect256 && bytesToHex(sha512(bigSample)) === expect512,
  );

  // SemVer 2.0.0 严格偏序与非法版本号拦截
  const ordered = ['0.9.9', '1.0.0-alpha.1', '1.0.0-alpha.2', '1.0.0-alpha.10', '1.0.0-beta.1', '1.0.0-rc.1', '1.0.0', '1.0.1', '2.1.0', '2.1.1'];
  let semOk = true;
  for (let i = 0; i < ordered.length - 1; i++) {
    if (compareSemver(ordered[i], ordered[i + 1]) !== -1 || compareSemver(ordered[i + 1], ordered[i]) !== 1) semOk = false;
  }
  semOk = semOk && compareSemver('1.2.3+20261226', 'v1.2.3+other') === 0 && !parseSemver('1.2') && !parseSemver('1.2.3-01');
  check('SemVer 2.0.0 预发布与正式版偏序、+build 忽略及非法格式拦截正确', semOk);
}

// ============================================================================
// 2. CLI 密钥生成（update-keygen）与五平台自动识别签名（update-sign）
// ============================================================================
const [macStub, winStub, linX64Stub, linArmStub] = await Promise.all([
  ensureStub('macos', undefined, () => {}, 'arm64'),
  ensureStub('windows', undefined, () => {}),
  ensureStub('linux', undefined, () => {}, 'x64'),
  ensureStub('linux', undefined, () => {}, 'arm64'),
]);
const hlBin = join(BUILD_DIR, 'bin', `m15-hl-${process.pid}`);
const hlSan = join(BUILD_DIR, 'bin', `m15-hl-asan-${process.pid}`);
await Promise.all([
  buildNative({ kind: 'headless', out: hlBin }),
  buildNative({ kind: 'headless', sanitize: true, out: hlSan }),
]);

const keyDir = join(W, 'keys');
const kg = await kuawCli(['update-keygen', '--out', keyDir]);
const privKeyPath = join(keyDir, 'kuaw-update.key');
const pubKeyPath = join(keyDir, 'kuaw-update.pub');
const pubKeyHex = existsSync(pubKeyPath) ? readFileSync(pubKeyPath, 'utf8').trim() : '';
const privMode = existsSync(privKeyPath) ? statSync(privKeyPath).mode & 0o777 : 0;
check(
  'kuaw update-keygen 生成 32 字节 Ed25519 密钥对且私钥文件强制 0600 权限',
  kg.code === 0 && /^[0-9a-f]{64}$/.test(pubKeyHex) && privMode === 0o600,
  [kg.out, privMode.toString(8)],
);

{
  // 构造包含通用 Mach-O（x64 + arm64）、Windows PE64、Linux ELF64（x64 + arm64）的目录，检验自动识别签名
  const multiDir = join(W, 'multi-bins');
  mkdirSync(multiDir, { recursive: true });
  const dummyJs = Buffer.from('export {};\n');
  const winMeta = { title: 'UpdaterProbe', width: 800, height: 500 };
  const macArmBin = packMachoBuffer(readFileSync(macStub), dummyJs, winMeta);
  // 构造一片 x86_64 Mach-O 头用于测试 fatMacho 双架构识别
  const fakeX64 = Buffer.from(macArmBin);
  fakeX64.writeUInt32LE(0x01000007, 4); // CPU_TYPE_X86_64
  fakeX64.writeUInt32LE(3, 8);          // CPU_SUBTYPE_X86_64_ALL
  writeFileSync(join(multiDir, 'probe-macos-universal'), fatMacho([fakeX64, macArmBin]));
  writeFileSync(join(multiDir, 'probe-windows-x64.exe'), packPeBuffer(readFileSync(winStub), dummyJs, winMeta));
  writeFileSync(join(multiDir, 'probe-linux-x64'), packElfBuffer(readFileSync(linX64Stub), dummyJs, winMeta));
  writeFileSync(join(multiDir, 'probe-linux-arm64'), packElfBuffer(readFileSync(linArmStub), dummyJs, winMeta));
  const multiManifestPath = join(W, 'multi-latest.json');
  const sr = await kuawCli([
    'update-sign',
    '--update-version', '2.2.0',
    '--key', privKeyPath,
    '--app-id', 'dev.kuaw.selfupdate',
    '--notes', '多端安全热更新发布',
    '--date', '2026-12-26',
    '--out', multiManifestPath,
    multiDir,
  ]);
  const mf = existsSync(multiManifestPath) ? JSON.parse(readFileSync(multiManifestPath, 'utf8')) : { platforms: {} };
  const expectedPlats = ['linux-arm64', 'linux-x64', 'macos-arm64', 'macos-x64', 'windows-x64'];
  const allVerified = expectedPlats.every(p => {
    const a = mf.platforms[p];
    return a && verifyUpdatePlatformEntry(pubKeyHex, { appId: 'dev.kuaw.selfupdate', version: '2.2.0', platform: p, size: a.size, sha256: a.sha256 }, a.signature);
  });
  check(
    'kuaw update-sign 自动识别目录内五平台单文件（含通用 Mach-O 双架构映射）并通过客户端验签器交叉复核',
    sr.code === 0 && mf.schema === 1 && mf.pubDate === '2026-12-26' && expectedPlats.every(p => Boolean(mf.platforms[p])) && allVerified,
    [sr.out, Object.keys(mf.platforms)],
  );

  // 默认打出来的 macOS 程序只含一种芯片。曾经认不出来：给目录时悄悄跳过，清单里就没有 macOS，用户永远收不到更新
  const thinDir = join(W, 'thin-bins'), thinOut = join(W, 'thin-latest.json');
  mkdirSync(thinDir, { recursive: true });
  writeFileSync(join(thinDir, 'probe-arm'), macArmBin);
  writeFileSync(join(thinDir, 'probe-intel'), fakeX64);
  const tr = await kuawCli(['update-sign', '--update-version', '2.2.0', '--key', privKeyPath, '--out', thinOut, thinDir]), tp = existsSync(thinOut) ? JSON.parse(readFileSync(thinOut, 'utf8')).platforms : {};
  check('kuaw update-sign 认得出只含一种芯片的 macOS 程序', tr.code === 0 && Object.keys(tp).sort().join() === 'macos-arm64,macos-x64' && tp['macos-x64'].url === 'probe-intel' && existsSync(join(W, 'probe-intel')), [tr.out, tp]); // 要上传的都放到清单旁边
}

// ============================================================================
// 3. 纵深安全防御矩阵（零字节前置拒收、流式超限掐断、SHA-256 完整性与防覆盖 node）
// ============================================================================
let serverState = {
  manifestJson: '{}',
  binaryBuf: Buffer.alloc(0),
  mode: 'normal', // 'normal' | 'oversize' | 'corrupt' | 'slow'
  manifestHits: 0,
  binaryHits: 0,
  delta: null, // 增量包的内容；null = 404
  deltaMode: 'normal', // 'normal' | 'corrupt' | 'oversize' | 'slow'
  deltaHits: 0,
};

const httpSrv = createServer((req, res) => {
  const u = req.url ?? '/';
  if (u.startsWith('/latest.json')) {
    serverState.manifestHits++;
    res.writeHead(200, { 'Content-Type': 'application/json; charset=utf-8' });
    res.end(serverState.manifestJson);
    return;
  }
  if (u.endsWith('.delta')) {
    serverState.deltaHits++;
    const d = serverState.delta, mode = serverState.deltaMode;
    if (!d) { res.writeHead(404); res.end('没有'); return; }
    res.writeHead(200, { 'Content-Type': 'application/octet-stream' });
    if (mode === 'slow') { res.write(d.subarray(0, d.length >> 1)); const t = setTimeout(() => { if (!res.destroyed) res.end(d.subarray(d.length >> 1)); }, 1500); req.on('close', () => clearTimeout(t)); return; }
    const b = Buffer.from(d);
    if (mode === 'corrupt') b[b.length >> 1] ^= 1;
    for (let i = 0; i < b.length; i += 7001) res.write(b.subarray(i, i + 7001)); // 切得零碎，本机那一段会插在某一块的中间
    res.end(mode === 'oversize' ? Buffer.alloc(5000) : undefined);
    return;
  }
  serverState.binaryHits++;
  const src = serverState.binaryBuf;
  if (serverState.mode === 'oversize') {
    res.writeHead(200, { 'Content-Type': 'application/octet-stream' });
    res.write(src);
    res.end(Buffer.alloc(4096, 0xaa));
    return;
  }
  if (serverState.mode === 'corrupt') {
    const bad = Buffer.from(src);
    bad[Math.floor(bad.length / 2)] ^= 0xff;
    res.writeHead(200, { 'Content-Type': 'application/octet-stream', 'Content-Length': String(bad.length) });
    res.end(bad);
    return;
  }
  if (serverState.mode === 'slow') {
    res.writeHead(200, { 'Content-Type': 'application/octet-stream' });
    const half = Math.floor(src.length / 3);
    res.write(src.subarray(0, half));
    const timer = setTimeout(() => {
      if (!res.destroyed) res.end(src.subarray(half));
    }, 1500);
    req.on('close', () => clearTimeout(timer));
    return;
  }
  // 分 4 块流式发送，模拟真实网络分片以检验增量 Sha256 与 onProgress
  res.writeHead(200, { 'Content-Type': 'application/octet-stream', 'Content-Length': String(src.length) });
  const step = Math.max(1, Math.ceil(src.length / 4));
  let idx = 0;
  const pump = () => {
    if (res.destroyed) return;
    if (idx >= src.length) { res.end(); return; }
    const next = Math.min(src.length, idx + step);
    res.write(src.subarray(idx, next));
    idx = next;
    setTimeout(pump, 4);
  };
  pump();
});
await new Promise(ok => httpSrv.listen(0, '127.0.0.1', ok));
const srvPort = httpSrv.address().port;
const baseUrl = `${HTTP_SCHEME}:${srvPort}`;
const manifestUrl = `${baseUrl}/latest.json`;

// 构建真实可执行的 v1.0.0 与 v1.1.0 应用 JS 包
async function buildVersionedBinary({ version, stubPath, outPath, proofPath, autoUpdate = false }) {
  const jsOut = join(W, `bundle-${version}-${Math.random().toString(36).slice(2, 8)}.mjs`);
  const baseBundle = await bundleApp(
    { dir: FIX, name: 'selfupdate', entry: join(FIX, 'src/main.ts'), title: `自更新 ${version}`, width: 640, height: 420, extensions: [] },
    jsOut,
  );
  const globals = [
    `globalThis.__APP_VERSION__ = ${JSON.stringify(version)};`,
    `globalThis.__UPDATE_URL__ = ${JSON.stringify(manifestUrl)};`,
    `globalThis.__UPDATE_PUBKEY__ = ${JSON.stringify(pubKeyHex)};`,
    `globalThis.__APP_ID__ = "dev.kuaw.selfupdate";`,
    `globalThis.__PROOF_FILE__ = ${JSON.stringify(proofPath)};`,
    `globalThis.__AUTO_UPDATE__ = ${JSON.stringify(autoUpdate)};`,
  ].join('\n');
  const fullJs = Buffer.concat([Buffer.from(`${globals}\n`, 'utf8'), readFileSync(baseBundle.outfile)]);
  const packed = packMachoBuffer(readFileSync(stubPath), fullJs, { title: `自更新 ${version}`, width: 640, height: 420 }, 'kuaw.selfupdate');
  writeFileSync(outPath, packed, { mode: 0o755 });
  chmodSync(outPath, 0o755);
  return packed;
}

{
  // 安装 Node 测试环境下的最小 kuaw 宿主桥（验证纯 TS 状态机与 node-host 防护）
  await import('../packages/runtime/src/node-host.ts');
  const hostPlat = kuaw.platformInfo();
  const sampleV110 = join(W, 'sample-v110');
  const sampleBuf = await buildVersionedBinary({ version: '1.1.0', stubPath: macStub, outPath: sampleV110, proofPath: '' });
  const signed110 = buildSignedUpdateManifest({
    version: '1.1.0',
    privateKey: privKeyPath,
    inputs: [`${hostPlat}=${sampleV110}`],
    baseUrl,
    appId: 'dev.kuaw.selfupdate',
    notes: '修复代理规则热重载',
    pubDate: '2026-12-26',
  }).manifest;
  const signed100 = buildSignedUpdateManifest({
    version: '1.0.0',
    privateKey: privKeyPath,
    inputs: [`${hostPlat}=${sampleV110}`],
    baseUrl,
    appId: 'dev.kuaw.selfupdate',
    pubDate: '2026-12-26',
  }).manifest;

  const expectCode = async (fn, code) => {
    try { await fn(); return false; }
    catch (e) { return e instanceof UpdaterError && e.code === code; }
  };

  serverState.binaryBuf = sampleBuf;
  serverState.binaryHits = 0;

  // 3.1 篡改 version → SIGNATURE_INVALID，0 次二进制下载
  serverState.manifestJson = JSON.stringify({ ...signed110, version: '1.1.1' });
  const rTamperVer = await expectCode(
    () => downloadAndInstall({ manifestUrl, currentVersion: '1.0.0', publicKey: pubKeyHex, appId: 'dev.kuaw.selfupdate' }),
    'SIGNATURE_INVALID',
  );

  // 3.2 篡改或伪造 appId → APP_ID_MISMATCH，0 次二进制下载
  serverState.manifestJson = JSON.stringify(signed110);
  const rBadApp = await expectCode(
    () => downloadAndInstall({ manifestUrl, currentVersion: '1.0.0', publicKey: pubKeyHex, appId: 'dev.kuaw.other' }),
    'APP_ID_MISMATCH',
  );

  // 3.3 跨平台替换攻击（把 macos-arm64 签名挂到 linux-x64 名下） → SIGNATURE_INVALID，0 次二进制下载
  serverState.manifestJson = JSON.stringify({
    ...signed110,
    platforms: { 'linux-x64': signed110.platforms[hostPlat] },
  });
  const rSwapPlat = await expectCode(
    () => downloadAndInstall({ manifestUrl, currentVersion: '1.0.0', publicKey: pubKeyHex, appId: 'dev.kuaw.selfupdate', platform: 'linux-x64' }),
    'SIGNATURE_INVALID',
  );

  // 3.4 合法签名的旧版本降级重放攻击（当前 1.1.0 收到合法签名的 1.0.0） → DOWNGRADE_REJECTED，0 次二进制下载
  serverState.manifestJson = JSON.stringify(signed100);
  const rDowngrade = await expectCode(
    () => downloadAndInstall({ manifestUrl, currentVersion: '1.1.0', publicKey: pubKeyHex, appId: 'dev.kuaw.selfupdate' }),
    'DOWNGRADE_REJECTED',
  );

  // 3.5 错误公钥 → SIGNATURE_INVALID，0 次二进制下载
  const otherPair = generateKeyPairSync('ed25519').publicKey.export({ format: 'der', type: 'spki' });
  const wrongPub = otherPair.subarray(otherPair.length - 32).toString('hex');
  serverState.manifestJson = JSON.stringify(signed110);
  const rWrongKey = await expectCode(
    () => downloadAndInstall({ manifestUrl, currentVersion: '1.0.0', publicKey: wrongPub, appId: 'dev.kuaw.selfupdate' }),
    'SIGNATURE_INVALID',
  );

  check(
    '篡改版本号、跨应用重放、串平台替换、合法旧包降级与错误公钥全部在拉取二进制前拦截（二进制请求数 = 0）',
    rTamperVer && rBadApp && rSwapPlat && rDowngrade && rWrongKey && serverState.binaryHits === 0,
    { rTamperVer, rBadApp, rSwapPlat, rDowngrade, rWrongKey, binaryHits: serverState.binaryHits },
  );

  // 3.6 kuaw dev 安全防护：未设置 KUAW_UPDATER_EXE 且不传 targetPath 时拒绝覆盖系统 node
  const rProtectNode = await expectCode(
    () => downloadAndInstall({ manifestUrl, currentVersion: '1.0.0', publicKey: pubKeyHex, appId: 'dev.kuaw.selfupdate' }),
    'NO_TARGET_EXECUTABLE',
  );
  check('开发态默认拒绝将系统 node 当作更新目标覆盖（NO_TARGET_EXECUTABLE）', rProtectNode && serverState.binaryHits === 0);

  // 3.7 流式字节超限注入、单字节篡改与中途取消：全部拒收且目标目录 0 临时文件残留
  const sandDir = join(W, 'stream-guard');
  mkdirSync(sandDir, { recursive: true });
  const targetExe = join(sandDir, 'guard-target');
  cpSync(sampleV110, targetExe);
  const origSha = createHash('sha256').update(readFileSync(targetExe)).digest('hex');

  serverState.mode = 'oversize';
  const rOversize = await expectCode(
    () => downloadAndInstall({ manifestUrl, currentVersion: '1.0.0', publicKey: pubKeyHex, appId: 'dev.kuaw.selfupdate', targetPath: targetExe }),
    'SIZE_MISMATCH',
  );

  serverState.mode = 'corrupt';
  const rCorrupt = await expectCode(
    () => downloadAndInstall({ manifestUrl, currentVersion: '1.0.0', publicKey: pubKeyHex, appId: 'dev.kuaw.selfupdate', targetPath: targetExe }),
    'SHA256_MISMATCH',
  );

  serverState.mode = 'slow';
  const ac = new AbortController();
  setTimeout(() => ac.abort(), 35);
  const rAbort = await expectCode(
    () => downloadAndInstall({ manifestUrl, currentVersion: '1.0.0', publicKey: pubKeyHex, appId: 'dev.kuaw.selfupdate', targetPath: targetExe, signal: ac.signal }),
    'DOWNLOAD_ABORTED',
  );
  serverState.mode = 'normal';

  const leftFiles = readdirSync(sandDir);
  const afterSha = createHash('sha256').update(readFileSync(targetExe)).digest('hex');
  check(
    '超大字节流 DoS、传输单字节损坏与 AbortSignal 中途取消均立即拒收，原可执行文件零受损且零 .kuaw-new 残留',
    rOversize && rCorrupt && rAbort && leftFiles.length === 1 && leftFiles[0] === 'guard-target' && afterSha === origSha,
    { rOversize, rCorrupt, rAbort, leftFiles },
  );

  // 3.8 非合法可执行文件头（如把 HTML 错误页签进了清单）在原子替换前被宿主拦截（ERR_BAD_BINARY）
  const htmlFile = join(W, 'fake-404.bin');
  writeFileSync(htmlFile, Buffer.alloc(256, 0x3c)); // '<<<<...' 非 Mach-O / PE / ELF
  const badBinManifest = buildSignedUpdateManifest({
    version: '1.1.0',
    privateKey: privKeyPath,
    inputs: [`${hostPlat}=${htmlFile}`],
    baseUrl,
    appId: 'dev.kuaw.selfupdate',
    pubDate: '2026-12-26',
  }).manifest;
  serverState.manifestJson = JSON.stringify(badBinManifest);
  serverState.binaryBuf = readFileSync(htmlFile);
  const rBadMagic = await expectCode(
    () => downloadAndInstall({ manifestUrl, currentVersion: '1.0.0', publicKey: pubKeyHex, appId: 'dev.kuaw.selfupdate', targetPath: targetExe }),
    'REPLACE_FAILED',
  );
  check(
    '即使签名通过但载荷不是当前操作系统合法可执行格式（Mach-O/PE/ELF），replaceExe 依然拦截且原程序完好',
    rBadMagic && createHash('sha256').update(readFileSync(targetExe)).digest('hex') === origSha && readdirSync(sandDir).length === 1,
  );
}

// ============================================================================
// 3b. 增量更新：原生部分用本机的，只下剩下的。拼出来必须和发布的文件一个字节都不差
// ============================================================================
{
  const dir = join(W, 'delta'), pub = join(dir, 'pub'), here = join(dir, 'here'); mkdirSync(pub, { recursive: true }); mkdirSync(here);
  const js = v => Buffer.concat([Buffer.from(`globalThis.v=${JSON.stringify(v)};\n`), readFileSync(join(ROOT, 'packages/vue/src/renderer.ts')), randomBytes(v === '1.1.0' ? 40000 : 31000)]); // 长短也不一样
  const win = { title: '增量', width: 640, height: 420 }, mac = v => packMachoBuffer(readFileSync(macStub), js(v), win), icon = loadIcon();
  const peMeta = (v, i) => ({ icons: icoImages(i), version: [...v.split('.').map(Number), 0], strings: { FileDescription: '增量', ProductName: '增量', FileVersion: v, ProductVersion: v, LegalCopyright: '', OriginalFilename: 'a.exe' } }); // 资源段里有版本号，每版都不一样
  const signed = v => { const f = join(dir, `signed-${v}`); writeFileSync(f, mac(v), { mode: 0o755 }); if (process.platform === 'darwin') spawnSync('codesign', ['-f', '-s', '-', '--options', 'runtime', f]); return readFileSync(f); }; // 换成 codesign 自己签的，正式证书也是这个形状
  const make = {
    'macos-arm64': mac, 'macos-x64': v => fatMacho([mac(v), mac(v)]), 'macos-signed': signed,
    'windows-x64': v => packPeBuffer(injectPeResources(readFileSync(winStub), peMeta(v, icon)), js(v), win), 'linux-x64': v => packElfBuffer(readFileSync(linX64Stub), js(v), win), 'linux-arm64': v => packElfBuffer(readFileSync(linArmStub), js(v), win),
  };
  const got = {};
  const update = async (plat, old, opts = {}) => {
    const c = await checkUpdate({ manifestUrl, currentVersion: '1.0.0', publicKey: pubKeyHex, platform: plat });
    serverState.binaryHits = serverState.deltaHits = 0;
    return downloadUpdate(c, { targetPath: old, ...opts });
  };
  for (const [plat, fn] of Object.entries(make)) {
    const next = fn('1.1.0'), old = join(here, plat), file = join(pub, plat);
    writeFileSync(old, fn('1.0.0')); writeFileSync(file, next);
    const m = buildSignedUpdateManifest({ version: '1.1.0', privateKey: privKeyPath, inputs: [`${plat}=${file}`], baseUrl, pubDate: '2026-12-26', outFile: join(pub, 'latest.json') }).manifest;
    serverState.manifestJson = JSON.stringify(m); serverState.binaryBuf = next; serverState.delta = existsSync(`${file}.delta`) ? readFileSync(`${file}.delta`) : null;
    const seen = [], st = await update(plat, old, { onProgress: p => seen.push(p) }), same = readFileSync(st.stagedPath).equals(next);
    got[plat] = { same, kb: Math.round(st.downloaded / 1024), of: Math.round(next.length / 1024), hits: [serverState.deltaHits, serverState.binaryHits], bar: seen.at(-1)?.percent === 100 && seen.at(-1).totalBytes === st.downloaded, ok: plat !== 'macos-signed' || process.platform !== 'darwin' || spawnSync('codesign', ['--verify', '--strict', st.stagedPath]).status === 0 };
    rmSync(st.stagedPath);
  }
  note(`增量下载：${Object.entries(got).map(([k, g]) => `${k} ${g.kb} KB（整包 ${g.of} KB）`).join('，')}`);
  check('六种产物的增量更新：只请求增量包，拼出来和发布的文件逐字节相同，签名照样有效，进度走到 100%', Object.entries(got).every(([k, g]) => g.same && g.ok && g.bar && g.hits.join() === '1,0' && g.kb < g.of * (k === 'macos-x64' ? 0.65 : 0.25)), got);

  // 坏情况。留着最后一种（linux-arm64）的清单，每次换一个毛病
  const plat = 'linux-arm64', next = serverState.binaryBuf, good = serverState.delta, m = JSON.parse(serverState.manifestJson), old = join(here, plat), clean = () => readdirSync(here).length === Object.keys(make).length;
  const fall = async () => { const st = await update(plat, old), r = readFileSync(st.stagedPath).equals(next) && st.downloaded === next.length && serverState.binaryHits === 1; rmSync(st.stagedPath); return r; };
  const quiet = console.warn, said = []; console.warn = x => said.push(x);
  const bad = {};
  serverState.delta = null; bad['增量包没传上去'] = await fall();
  serverState.delta = good; serverState.deltaMode = 'corrupt'; bad['增量包坏了一个字节'] = await fall();
  serverState.deltaMode = 'oversize'; bad['增量包比说好的长'] = await fall();
  serverState.deltaMode = 'normal';
  const orig = readFileSync(old), other = Buffer.from(orig); other[200000] ^= 1; writeFileSync(old, other); bad['本机的原生部分不一样（换了 kuaw 版本）'] = await fall();
  writeFileSync(old, orig.subarray(0, 100000)); bad['本机的程序比要取的那段还短'] = await fall() && serverState.deltaHits === 0;
  writeFileSync(old, orig);
  const d0 = m.platforms[plat].delta;
  for (const [i, d] of [{ ...d0, keep: [0, 1e15] }, { ...d0, keep: [-5, d0.keep[1]] }, { ...d0, keep: ['0', d0.keep[1]] }, { ...d0, keep: [500, 400] }, { ...d0, size: d0.size + 1 }, { ...d0, url: '' }, { ...d0, keep: null }, 'x', 7].entries()) {
    serverState.manifestJson = JSON.stringify({ ...m, platforms: { [plat]: { ...m.platforms[plat], delta: d } } });
    if (!(await fall()) || serverState.deltaHits) bad[`清单里的增量信息写坏了 ${i}`] = false;
  }
  // 清单被人改了：指去拼一个别的文件。签名管着最终的摘要，拼出来对不上，照样退回整包
  serverState.manifestJson = JSON.stringify({ ...m, platforms: { [plat]: { ...m.platforms[plat], delta: { ...d0, keep: [16, d0.keep[1] + 16] } } } }); bad['增量信息被人篡改'] = await fall();
  serverState.manifestJson = JSON.stringify(m);
  console.warn = quiet;
  check('增量走不通就自动改下整包，结果一样对：没上传、损坏、超长、本机原生部分不同、清单写坏、被篡改', Object.values(bad).every(Boolean) && clean() && said.length >= 5, { bad, 残留: readdirSync(here), said: said.length });

  serverState.deltaMode = 'corrupt'; serverState.mode = 'corrupt'; console.warn = () => {};
  const code = async fn => { try { await fn(); return '没报错'; } catch (e) { return e.code; } };
  const both = await code(() => update(plat, old)); serverState.mode = 'normal'; console.warn = quiet;
  serverState.deltaMode = 'slow'; const ac = new AbortController(); setTimeout(() => ac.abort(), 60);
  const stop = await code(() => update(plat, old, { signal: ac.signal })), after = [serverState.deltaHits, serverState.binaryHits]; serverState.deltaMode = 'normal';
  check('增量和整包都坏了就拒收；增量下到一半取消，不会偷偷改下整包；都不留临时文件，原程序没动', both === 'SHA256_MISMATCH' && stop === 'DOWNLOAD_ABORTED' && after.join() === '1,0' && clean() && readFileSync(old).equals(orig), { both, stop, after, 残留: readdirSync(here) });
  serverState.delta = null;
}

// ============================================================================
// 4. 真实封包单文件自更新与自动重启闭环（无头 + ASan+UBSan + 真 macOS GUI 单文件）
// ============================================================================
for (const [label, stub] of [['无头单文件', hlBin], ['无头单文件（ASan + UBSan）', hlSan]]) {
  const dir = join(W, stub === hlSan ? 'hl-asan-run' : 'hl-run');
  mkdirSync(dir, { recursive: true });
  const liveExe = join(dir, 'app-self'), nextExe = join(dir, 'app-v110'), proof = join(dir, 'proof.json');
  await buildVersionedBinary({ version: '1.0.0', stubPath: stub, outPath: liveExe, proofPath: proof });
  const nextBuf = await buildVersionedBinary({ version: '1.1.0', stubPath: stub, outPath: nextExe, proofPath: proof });
  // 预留一个陈旧 .old 文件，验证启动时自动静默清理
  writeFileSync(`${liveExe}.old`, 'stale-old-binary');

  const mf = buildSignedUpdateManifest({
    version: '1.1.0',
    privateKey: privKeyPath,
    inputs: [`macos-${process.arch}=${nextExe}`],
    baseUrl,
    appId: 'dev.kuaw.selfupdate',
    notes: '零停机平滑热更新',
    pubDate: '2026-12-26',
    outFile: join(dir, 'pub', 'latest.json'),
  }).manifest;
  serverState.manifestJson = JSON.stringify(mf);
  serverState.binaryBuf = nextBuf;
  serverState.mode = 'normal';
  const byDelta = stub === hlBin; // 两条路都在真程序里走一遍：普通版走增量，ASan 版下整包
  serverState.delta = byDelta ? readFileSync(join(dir, 'pub', 'app-v110.delta')) : null;
  serverState.binaryHits = serverState.deltaHits = 0;

  const h = launch(liveExe);
  await h.cmd('start');
  await h.cmd('wait 40');
  const p0 = existsSync(proof) ? JSON.parse(readFileSync(proof, 'utf8')) : {};
  check(`${label} v1.0.0 启动时自动清理遗留 .old 文件并定位自身路径`, p0.version === '1.0.0' && p0.oldLeft === false && !existsSync(`${liveExe}.old`), p0);

  await h.cmd('click 检查更新');
  for (let i = 0; i < 800 && !(await h.text()).some(t => t.includes('发现新版本 1.1.0')); i++) await h.cmd('wait 25');
  const afterCheck = await h.text();
  check(`${label} useUpdater.check() 验签通过并渲染新版本号与发行说明`, afterCheck.some(t => t.includes('发现新版本 1.1.0') && t.includes('零停机平滑热更新')), afterCheck);

  await h.cmd('click 下载并暂存');
  for (let i = 0; i < 2000 && !(await h.text()).some(t => t.includes('已就绪 1.1.0')); i++) await h.cmd('wait 30');
  const afterDl = await h.text();
  check(`${label} 流式分块下载、进度回调 100% 与 SHA-256 校验落盘完成`, afterDl.some(t => t.includes('进度 100%')) && afterDl.some(t => t.includes('已就绪 1.1.0')), afterDl);

  const hits = [serverState.deltaHits, serverState.binaryHits]; // 普通版只下了增量包；ASan 版先试增量，404 之后下整包
  // 无头宿主由 stdin REPL 驱动：先原子替换运行中的自身二进制，退出后再直接启动同一路径验证已升级为 v1.1.0（GUI 自动重启在 4.2 实测）
  rmSync(proof, { force: true });
  await h.cmd('click 替换不重启');
  for (let i = 0; i < 800 && !(await h.text()).some(t => t.includes('已替换落盘')); i++) await h.cmd('wait 25');
  await h.quit();

  const h2 = launch(liveExe);
  await h2.cmd('start');
  await h2.cmd('wait 40');
  const upgradedTexts = await h2.text();
  await h2.quit();

  const p1 = existsSync(proof) ? JSON.parse(readFileSync(proof, 'utf8')) : {};
  const diskSha = createHash('sha256').update(readFileSync(liveExe)).digest('hex');
  const expectNextSha = createHash('sha256').update(nextBuf).digest('hex');
  check(
    `${label} 原子替换运行中自身可执行文件后重启同一路径即升级为 v1.1.0（磁盘哈希一致、无报错）`,
    p1.version === '1.1.0' && upgradedTexts.some(t => t.includes('应用版本 1.1.0')) && diskSha === expectNextSha && !h2.err &&
      (byDelta ? !h.err && hits.join() === '1,0' : /^\[kuaw\] 增量更新没成，改下整包：[^\n]*404[^\n]*\n$/.test(h.err) && hits.join() === '1,1'),
    { p1, upgradedTexts, diskSha, expectNextSha, hits, err: [h.err, h2.err] },
  );
}

if (process.platform === 'darwin') {
  // 4.2 真实 macOS AppKit GUI 单文件可执行程序（~1.14 MB）在线热替换自身并自动重启至 v1.1.0
  const guiDir = join(W, 'gui-run');
  mkdirSync(guiDir, { recursive: true });
  const guiExe = join(guiDir, 'kuaw-gui-self'), guiNext = join(guiDir, 'kuaw-gui-v110'), guiProof = join(guiDir, 'gui-proof.json');
  await buildVersionedBinary({ version: '1.0.0', stubPath: macStub, outPath: guiExe, proofPath: guiProof, autoUpdate: true });
  const guiNextBuf = await buildVersionedBinary({ version: '1.1.0', stubPath: macStub, outPath: guiNext, proofPath: guiProof, autoUpdate: false });
  const mf = buildSignedUpdateManifest({
    version: '1.1.0',
    privateKey: privKeyPath,
    inputs: [`macos-${process.arch}=${guiNext}`],
    baseUrl,
    appId: 'dev.kuaw.selfupdate',
    notes: 'macOS 真 GUI 自更新',
    pubDate: '2026-12-26',
    outFile: join(guiDir, 'pub', 'latest.json'),
  }).manifest;
  serverState.manifestJson = JSON.stringify(mf);
  serverState.binaryBuf = guiNextBuf;
  serverState.delta = readFileSync(join(guiDir, 'pub', 'kuaw-gui-v110.delta'));
  serverState.binaryHits = serverState.deltaHits = 0;
  serverState.mode = 'normal';

  const child = spawn(guiExe, [], { env: { ...process.env, KUAW_HIDDEN: '1' }, stdio: 'ignore' });
  let upgraded = null;
  for (let i = 0; i < 1000; i++) {
    await new Promise(r => setTimeout(r, 30));
    if (existsSync(guiProof)) {
      try {
        const j = JSON.parse(readFileSync(guiProof, 'utf8'));
        if (j.version === '1.1.0') { upgraded = j; break; }
      } catch {}
    }
  }
  try { child.kill(); } catch {}
  // 清理自动拉起的 v1.1.0 隐藏窗口进程
  spawnSync('pkill', ['-f', guiExe]);
  const cs = spawnSync('/usr/bin/codesign', ['--verify', '--strict', guiExe]);
  const a = audit(guiExe);
  note(`真实 macOS GUI 单文件热升级完成：${(a.bytes / 1048576).toFixed(2)} MB，codesign 退出码 ${cs.status}`);
  check(
    '真实 macOS AppKit 单文件只下增量包、运行中自我替换并平滑重启至 v1.1.0，替换后通过 /usr/bin/codesign --strict 与 < 1.2 MB 审计',
    upgraded?.version === '1.1.0' && [serverState.deltaHits, serverState.binaryHits].join() === '1,0' && cs.status === 0 && a.bytes < 1.2 * 1048576 && !a.bad.length && !existsSync(`${guiExe}.old`),
    { upgraded, codesign: cs.status, bytes: a.bytes },
  );
}

// ============================================================================
// 5. 仓外独立 npm 包（@kuaw/updater tgz）零编译器封包与严格 vue-tsc 验收
// ============================================================================
{
  const npmOut = join(W, 'npm'), unpacked = join(W, 'unpacked'), alone = join(W, 'alone-app'), bare = join(W, 'bare'), mirror = join(W, 'mirror');
  for (const d of [npmOut, unpacked, alone, bare, mirror]) mkdirSync(d, { recursive: true });
  const pr = await kuawCli(['npm-pack', '--out', npmOut]);
  const pkgs = ['kuaw-runtime', 'kuaw-vue', 'kuaw-charts', 'kuaw-updater', 'kuaw-cli'];
  for (const n of pkgs) {
    const d = join(unpacked, n);
    mkdirSync(d, { recursive: true });
    spawnSync('tar', ['xzf', join(npmOut, `${n}-${CLI_VERSION}.tgz`), '-C', d]);
  }
  symlinkSync(process.execPath, join(bare, 'node'));
  cpSync(macStub, join(mirror, `kuaw-stub-macos-${process.arch}`));
  const nm = join(alone, 'node_modules'), from = modulesDir(), seen = new Set();
  const copyDep = n => {
    if (seen.has(n) || n.startsWith('@kuaw/')) return;
    const src = join(from, n);
    if (!existsSync(src)) return;
    seen.add(n);
    cpSync(src, join(nm, n), { recursive: true, mode: 2 });
    const p = JSON.parse(readFileSync(join(src, 'package.json'), 'utf8'));
    for (const d of Object.keys({ ...p.dependencies, ...p.optionalDependencies })) copyDep(d);
  };
  for (const n of pkgs) {
    const src = join(unpacked, n, 'package');
    const p = JSON.parse(readFileSync(join(src, 'package.json'), 'utf8'));
    cpSync(src, join(nm, p.name), { recursive: true });
    Object.keys(p.dependencies ?? {}).forEach(copyDep);
  }
  copyDep('vue');
  mkdirSync(join(alone, 'src'), { recursive: true });
  writeFileSync(join(alone, 'package.json'), JSON.stringify({
    name: 'alone-updater-app',
    version: '1.0.0',
    type: 'module',
    kuaw: { title: '独立自更新客户端', width: 720, height: 480 },
    dependencies: { '@kuaw/vue': `^${CLI_VERSION}`, '@kuaw/updater': `^${CLI_VERSION}`, vue: '^3.5.48' },
  }, null, 2));
  writeFileSync(join(alone, 'tsconfig.json'), JSON.stringify({
    compilerOptions: {
      target: 'ES2023', module: 'ESNext', moduleResolution: 'bundler', strict: true, noEmit: true, skipLibCheck: true,
      jsx: 'react-jsx', jsxImportSource: '@kuaw/vue',
    },
    include: ['src'],
  }, null, 2));
  cpSync(join(FIX, 'src/App.vue'), join(alone, 'src/App.vue'));
  cpSync(join(FIX, 'src/main.ts'), join(alone, 'src/main.ts'));
  writeFileSync(join(alone, 'src/env.d.ts'), "import '@kuaw/vue';\n");

  const tsc = join(from, 'vue-tsc/bin/vue-tsc.js');
  const tc = await sh(process.execPath, [tsc, '-p', alone, '--noEmit', '--pretty', 'false']);
  const packedOut = join(W, 'alone-packed');
  const env = { HOME: process.env.HOME, PATH: bare, KUAW_BUILD_DIR: join(W, 'alone-build'), KUAW_STUB_URL: pathToFileURL(mirror).href };
  const pk = await sh(join(bare, 'node'), [join(nm, '@kuaw/cli/bin/kuaw.mjs'), 'pack', '.', '--slim', '--target', 'macos', '--out', packedOut], { cwd: alone, env });
  const pa = existsSync(packedOut) ? audit(packedOut) : null;
  check(
    '仓外独立项目安装 @kuaw/updater npm 包：vue-tsc 严格检查 0 错误，无编译器封包 < 1.20 MB 且 0 外部依赖',
    pr.code === 0 && tc.code === 0 && pk.code === 0 && Boolean(pa) && pa.bytes < 1.2 * 1048576 && !pa.bad.length && !pa.leak,
    [tc.out.slice(0, 800), pk.out.slice(0, 800), pa],
  );
}

// ============================================================================
// 6. 装成 .app 的应用：程序的签名认着 Info.plist，只换程序的话签名失效、版本号也停在旧的
// ============================================================================
{
  const box = join(W, 'bundle'), site = join(box, 'site'), hits = [], appId = 'dev.kuaw.m15bundle';
  const make = async v => {
    const d = join(box, v, 'm15app');
    mkdirSync(join(d, 'src'), { recursive: true });
    writeFileSync(join(d, 'src/main.ts'), `import { createApp, Text } from '@kuaw/vue';\nimport { h } from 'vue';\ncreateApp({ render: () => h(Text, null, () => '版本 ${v}') }).mount();\n`);
    writeFileSync(join(d, 'package.json'), JSON.stringify({ name: 'm15app', version: v, type: 'module', kuaw: { title: 'M15App', appId }, dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' } }));
    await release({ dir: d, target: 'macos', out: join(box, `rel-${v}`) });
    return join(box, `rel-${v}`, 'M15App.app');
  };
  const [old, next] = await Promise.all([make('1.0.0'), make('1.1.0')]), exe = join(old, 'Contents/MacOS/m15app');
  const srv = createServer((q, r) => { const f = join(site, decodeURIComponent(q.url)); hits.push(q.url.slice(1)); if (existsSync(f)) r.end(readFileSync(f)); else { r.statusCode = 404; r.end(); } });
  await new Promise(ok => srv.listen(0, '127.0.0.1', ok));
  const at = `${HTTP_SCHEME}:${srv.address().port}`;
  buildSignedUpdateManifest({ version: '1.1.0', privateKey: privKeyPath, inputs: [next], baseUrl: at, appId, outFile: join(site, 'latest.json') });
  const found = await checkUpdate({ manifestUrl: `${at}/latest.json`, currentVersion: '1.0.0', publicKey: pubKeyHex, appId });
  const swapped = structuredClone(found), plist = swapped.asset.bundle.find(f => f.path === 'Contents/Info.plist');
  plist.sha256 = '0'.repeat(64);
  const refused = await downloadUpdate(swapped, { targetPath: exe }).catch(e => e.code), clean = !readdirSync(join(old, 'Contents/MacOS')).some(f => f.includes('kuaw-new'));
  hits.length = 0;
  const staged = await downloadUpdate(found, { targetPath: exe });
  await applyStagedUpdate(staged);
  srv.close();
  const verify = spawnSync('codesign', ['--verify', '--strict', old], { encoding: 'utf8' }), text = readFileSync(join(old, 'Contents/Info.plist'), 'utf8');
  check('.app 里的应用更新后：签名仍然有效，版本号是新的，没变的图标不重下', verify.status === 0 && text.includes('1.1.0') && !text.includes('1.0.0') && hits.length === 2 && hits.some(x => x.endsWith('.delta')) && hits.some(x => x.endsWith('Info.plist')), [verify.stderr, hits, staged.bundle.map(f => f.path)]);
  check('.app 里的其他文件也要验签：改过一个字就不装，不留临时文件', refused === 'SIGNATURE_INVALID' && clean, [refused, clean]);
}

await new Promise(ok => httpSrv.close(ok));
finish();
