// ~1 MB 单文件安全自更新核心状态机（macOS Mach-O / Windows PE64 / Linux ELF64）：
// 1. 拉取静态 latest.json → 先验 Ed25519 域隔离签名与 SemVer 防降级（篡改即在下载二进制前零字节拒收）；
// 2. 流式 fetch 分块写入目标二进制同目录临时文件 .kuaw-new.<nonce>，边下边算 FIPS 180-4 SHA-256 并强校验字节上限 size；
// 3. 摘要与尺寸 100% 吻合后调用宿主原子替换（POSIX 同卷 rename 新 inode；Windows MoveFileExW 改名 .old + 失败自动回滚），支持平滑重启。
import { fs, getExecutablePath, getPlatformTarget, quitApp } from '@kuaw/runtime';
import { constantTimeEqualHex, Sha256, verifyUpdatePlatformEntry } from './crypto.ts';
import { compareSemver } from './semver.ts';

export type UpdaterErrorCode =
  | 'INVALID_CONFIG'
  | 'MANIFEST_FETCH_FAILED'
  | 'MANIFEST_INVALID'
  | 'APP_ID_MISMATCH'
  | 'PLATFORM_NOT_FOUND'
  | 'SIGNATURE_INVALID'
  | 'DOWNGRADE_REJECTED'
  | 'NO_TARGET_EXECUTABLE'
  | 'STAGE_WRITE_FAILED'
  | 'DOWNLOAD_FAILED'
  | 'DOWNLOAD_ABORTED'
  | 'SIZE_MISMATCH'
  | 'SHA256_MISMATCH'
  | 'REPLACE_FAILED'
  | 'RELAUNCH_FAILED';

export class UpdaterError extends Error {
  readonly code: UpdaterErrorCode;
  constructor(code: UpdaterErrorCode, message: string) {
    super(message);
    this.name = 'UpdaterError';
    this.code = code;
  }
}

export interface UpdatePlatformAsset {
  /** 单文件二进制下载地址（可写相对 latest.json 的文件名或完整 http/https URL） */
  readonly url: string;
  /** 二进制文件完整字节数（下载流一旦超出立即掐断套接字并删临时文件） */
  readonly size: number;
  /** 64 位小写十六进制 SHA-256 摘要 */
  readonly sha256: string;
  /** 对 kuaw-update-v1 规范化记录的 64 字节 Ed25519 签名（Hex 或 Base64） */
  readonly signature: string;
}

export interface UpdateManifest {
  readonly schema?: 1;
  readonly appId?: string;
  readonly version: string;
  readonly pubDate?: string;
  readonly notes?: string;
  readonly platforms: Readonly<Record<string, UpdatePlatformAsset>>;
}

export interface CheckUpdateOptions {
  /** 远端静态 latest.json 地址 */
  readonly manifestUrl: string;
  /** 当前运行的应用版本号（如 '2.1.0'） */
  readonly currentVersion: string;
  /** 内置的 32 字节 Ed25519 公钥（64 位 Hex、Base64 或 Uint8Array） */
  readonly publicKey: Uint8Array | string;
  /** 期望的应用标识（提供时强制要求 manifest.appId 完全一致，防止跨应用签名混用） */
  readonly appId?: string;
  /** 显式覆盖目标平台标识（缺省自动取宿主 getPlatformTarget()，如 'macos-arm64' / 'windows-x64' / 'linux-x64'） */
  readonly platform?: string;
  /** 是否允许安装同版本或旧版本（默认 false，严禁降级攻击） */
  readonly allowDowngrade?: boolean;
  /** 自定义请求头（如灰度渠道标识或内网鉴权） */
  readonly headers?: Record<string, string>;
  readonly signal?: AbortSignal;
}

export interface UpdateCheckResult {
  readonly available: boolean;
  readonly currentVersion: string;
  readonly latestVersion: string;
  readonly platform: string;
  readonly appId: string;
  readonly notes: string;
  readonly pubDate: string;
  readonly manifestUrl: string;
  readonly downloadUrl: string;
  readonly asset: UpdatePlatformAsset;
  readonly manifest: UpdateManifest;
  /** 透传已校验的公钥供 downloadUpdate 二次复核，防止手工构造未验签对象绕过校验 */
  readonly publicKey: Uint8Array | string;
}

export interface UpdateProgress {
  readonly transferredBytes: number;
  readonly totalBytes: number;
  readonly percent: number;
}

export interface DownloadUpdateOptions {
  /** 显式指定要被替换的目标可执行文件路径（缺省取宿主当前单文件 getExecutablePath()） */
  readonly targetPath?: string;
  readonly headers?: Record<string, string>;
  readonly signal?: AbortSignal;
  readonly onProgress?: (progress: UpdateProgress) => void;
}

export interface StagedUpdate {
  readonly version: string;
  readonly platform: string;
  readonly stagedPath: string;
  readonly targetPath: string;
  readonly size: number;
  readonly sha256: string;
}

export interface ApplyUpdateOptions {
  /** 替换成功后是否立即拉起新版本进程并退出当前进程（默认 false，便于业务先保存状态或由用户点“立即重启”） */
  readonly restart?: boolean;
  /** 传给重启后新进程的可选命令行参数 */
  readonly restartArgs?: readonly string[];
  /** 重启退出前的同步或异步收尾钩子（如 flushPersistedState / 关闭本地数据库） */
  readonly beforeRestart?: () => void | Promise<void>;
}

export interface DownloadAndInstallOptions extends CheckUpdateOptions, DownloadUpdateOptions, ApplyUpdateOptions {}

let stageSeq = 0;

function resolveAssetUrl(manifestUrl: string, rawAssetUrl: string): string {
  const u = String(rawAssetUrl ?? '').trim();
  if (!u) throw new UpdaterError('MANIFEST_INVALID', '更新清单中的平台下载 url 不能为空');
  try {
    return new URL(u, manifestUrl).href;
  } catch {
    throw new UpdaterError('MANIFEST_INVALID', `无法解析更新包下载地址: "${u}"`);
  }
}

function validateAssetShape(raw: unknown, platform: string): UpdatePlatformAsset {
  if (!raw || typeof raw !== 'object') {
    throw new UpdaterError('MANIFEST_INVALID', `更新清单平台项 "${platform}" 格式无效`);
  }
  const r = raw as Record<string, unknown>;
  const url = typeof r.url === 'string' ? r.url.trim() : '';
  const size = typeof r.size === 'number' ? Math.trunc(r.size) : Number.NaN;
  const sha256 = typeof r.sha256 === 'string' ? r.sha256.trim().toLowerCase() : '';
  const signature = typeof r.signature === 'string' ? r.signature.trim() : '';
  if (!url || !Number.isSafeInteger(size) || size < 64 || !/^[0-9a-f]{64}$/.test(sha256) || !signature) {
    throw new UpdaterError('MANIFEST_INVALID', `更新清单平台项 "${platform}" 缺少合法的 url / size(>=64) / sha256 / signature`);
  }
  return { url, size, sha256, signature };
}

/** 检查远端 latest.json 是否有经过 Ed25519 合法签名的新版本（在下载二进制前即完成验签与防降级校验） */
export async function checkUpdate(options: CheckUpdateOptions): Promise<UpdateCheckResult> {
  const manifestUrl = String(options.manifestUrl ?? '').trim();
  const currentVersion = String(options.currentVersion ?? '').trim();
  const platform = (options.platform?.trim() || getPlatformTarget()).trim();
  if (!manifestUrl || !currentVersion || !options.publicKey) {
    throw new UpdaterError('INVALID_CONFIG', 'checkUpdate 需要提供 manifestUrl、currentVersion 与 publicKey');
  }
  if (!platform) {
    throw new UpdaterError('INVALID_CONFIG', '无法识别当前宿主平台架构，请显式传入 options.platform');
  }
  // 先校验本地版本号是否满足 SemVer
  compareSemver(currentVersion, currentVersion);

  let resp: Response;
  try {
    resp = await fetch(manifestUrl, {
      method: 'GET',
      headers: { Accept: 'application/json', ...options.headers },
      signal: options.signal,
    });
  } catch (e) {
    if ((e as { name?: string })?.name === 'AbortError') {
      throw new UpdaterError('DOWNLOAD_ABORTED', '检查更新已取消');
    }
    throw new UpdaterError('MANIFEST_FETCH_FAILED', `拉取更新清单失败: ${(e as Error)?.message ?? String(e)}`);
  }
  if (!resp.ok) {
    throw new UpdaterError('MANIFEST_FETCH_FAILED', `拉取更新清单失败（HTTP ${resp.status}）`);
  }

  let parsed: unknown;
  try {
    parsed = JSON.parse(await resp.text());
  } catch {
    throw new UpdaterError('MANIFEST_INVALID', '更新清单不是合法的 JSON');
  }
  if (!parsed || typeof parsed !== 'object') {
    throw new UpdaterError('MANIFEST_INVALID', '更新清单顶层必须是 JSON 对象');
  }
  const m = parsed as Record<string, unknown>;
  if (m.schema !== undefined && m.schema !== 1) {
    throw new UpdaterError('MANIFEST_INVALID', `不支持的更新清单 schema 版本: ${String(m.schema)}`);
  }
  const latestVersion = typeof m.version === 'string' ? m.version.trim() : '';
  if (!latestVersion) {
    throw new UpdaterError('MANIFEST_INVALID', '更新清单缺少 version 字段');
  }
  const manifestAppId = typeof m.appId === 'string' ? m.appId.trim() : '';
  const expectedAppId = (options.appId ?? '').trim();
  if (expectedAppId && manifestAppId !== expectedAppId) {
    throw new UpdaterError('APP_ID_MISMATCH', `更新清单 appId 不匹配：期望 "${expectedAppId}"，实际 "${manifestAppId}"`);
  }
  const platformsObj = m.platforms;
  if (!platformsObj || typeof platformsObj !== 'object') {
    throw new UpdaterError('MANIFEST_INVALID', '更新清单缺少 platforms 映射表');
  }
  const rawEntry = (platformsObj as Record<string, unknown>)[platform];
  if (!rawEntry) {
    throw new UpdaterError('PLATFORM_NOT_FOUND', `更新清单未包含当前平台 "${platform}" 的构建产物`);
  }
  const asset = validateAssetShape(rawEntry, platform);

  // 先验 Ed25519 域隔离签名：任何字段（appId / version / platform / size / sha256）被篡改 1 比特立即拒收，绝不发起二进制下载
  const sigOk = verifyUpdatePlatformEntry(
    options.publicKey,
    { appId: manifestAppId, version: latestVersion, platform, size: asset.size, sha256: asset.sha256 },
    asset.signature,
  );
  if (!sigOk) {
    throw new UpdaterError('SIGNATURE_INVALID', `更新清单 Ed25519 签名校验失败（${platform} @ ${latestVersion}）`);
  }

  let cmp: -1 | 0 | 1;
  try {
    cmp = compareSemver(latestVersion, currentVersion);
  } catch (e) {
    throw new UpdaterError('MANIFEST_INVALID', (e as Error).message);
  }
  if (cmp < 0 && !options.allowDowngrade) {
    throw new UpdaterError('DOWNGRADE_REJECTED', `拒绝版本降级：远端 ${latestVersion} 旧于当前 ${currentVersion}`);
  }

  const downloadUrl = resolveAssetUrl(manifestUrl, asset.url);
  const manifest: UpdateManifest = {
    schema: 1,
    ...(manifestAppId ? { appId: manifestAppId } : {}),
    version: latestVersion,
    ...(typeof m.pubDate === 'string' ? { pubDate: m.pubDate } : {}),
    ...(typeof m.notes === 'string' ? { notes: m.notes } : {}),
    platforms: Object.fromEntries(
      Object.entries(platformsObj as Record<string, unknown>)
        .filter(([, v]) => v && typeof v === 'object')
        .map(([k, v]) => [k, validateAssetShape(v, k)]),
    ),
  };

  return {
    available: options.allowDowngrade ? cmp !== 0 : cmp > 0,
    currentVersion,
    latestVersion,
    platform,
    appId: manifestAppId,
    notes: typeof m.notes === 'string' ? m.notes : '',
    pubDate: typeof m.pubDate === 'string' ? m.pubDate : '',
    manifestUrl,
    downloadUrl,
    asset,
    manifest,
    publicKey: options.publicKey,
  };
}

/** 流式拉取更新包至目标可执行文件同目录临时文件，并完成字节上限与 FIPS 180-4 SHA-256 严格校验 */
export async function downloadUpdate(
  checked: UpdateCheckResult,
  options: DownloadUpdateOptions = {},
): Promise<StagedUpdate> {
  // 二次防御验签：即使调用方未走 checkUpdate，也必须通过 Ed25519 校验才允许落盘
  const sigOk = verifyUpdatePlatformEntry(
    checked.publicKey,
    {
      appId: checked.appId,
      version: checked.latestVersion,
      platform: checked.platform,
      size: checked.asset.size,
      sha256: checked.asset.sha256,
    },
    checked.asset.signature,
  );
  if (!sigOk) {
    throw new UpdaterError('SIGNATURE_INVALID', '下载前二次复核 Ed25519 签名失败');
  }

  const targetPath = (options.targetPath?.trim() || getExecutablePath()).trim();
  if (!targetPath) {
    throw new UpdaterError(
      'NO_TARGET_EXECUTABLE',
      '当前运行在开发态（kuaw dev）或移动端宿主，未定位到可替换的单文件可执行程序（测试可显式传 targetPath 或设置 KUAW_UPDATER_EXE）',
    );
  }

  const nonce = `${Math.floor(performance.now() * 1000)}-${++stageSeq}`;
  const stagedPath = `${targetPath}.kuaw-new.${nonce}`;
  if (!fs.writeBytes(stagedPath, new Uint8Array(0), { append: false })) {
    throw new UpdaterError('STAGE_WRITE_FAILED', `无法在目标程序所在目录创建更新临时文件（目录可能只读或权限不足）: ${stagedPath}`);
  }

  const ac = new AbortController();
  const extSignal = options.signal;
  const onExtAbort = () => ac.abort(extSignal?.reason);
  if (extSignal) {
    if (extSignal.aborted) {
      fs.remove(stagedPath);
      throw new UpdaterError('DOWNLOAD_ABORTED', '更新包下载已取消');
    }
    extSignal.addEventListener('abort', onExtAbort, { once: true });
  }

  const hasher = new Sha256();
  let transferredBytes = 0;
  const totalBytes = checked.asset.size;

  try {
    let resp: Response;
    try {
      resp = await fetch(checked.downloadUrl, {
        method: 'GET',
        headers: options.headers,
        signal: ac.signal,
      });
    } catch (e) {
      if (ac.signal.aborted || (e as { name?: string })?.name === 'AbortError') {
        throw new UpdaterError('DOWNLOAD_ABORTED', '更新包下载已取消');
      }
      throw new UpdaterError('DOWNLOAD_FAILED', `下载更新包失败: ${(e as Error)?.message ?? String(e)}`);
    }
    if (!resp.ok) {
      throw new UpdaterError('DOWNLOAD_FAILED', `下载更新包失败（HTTP ${resp.status}）`);
    }

    const pushChunk = (chunk: Uint8Array) => {
      if (!chunk.byteLength) return;
      transferredBytes += chunk.byteLength;
      if (transferredBytes > totalBytes) {
        ac.abort();
        throw new UpdaterError('SIZE_MISMATCH', `更新包实际字节流超出签名声明上限（>${totalBytes} 字节），已立即掐断`);
      }
      hasher.update(chunk);
      if (!fs.writeBytes(stagedPath, chunk, { append: true })) {
        ac.abort();
        throw new UpdaterError('STAGE_WRITE_FAILED', '写入更新临时文件失败（磁盘空间不足或写入中断）');
      }
      options.onProgress?.({
        transferredBytes,
        totalBytes,
        percent: Math.min(100, Math.round((transferredBytes / totalBytes) * 1000) / 10),
      });
    };

    if (resp.body) {
      const reader = resp.body.getReader();
      try {
        for (;;) {
          const { done, value } = await reader.read();
          if (done) break;
          if (value) pushChunk(value);
        }
      } finally {
        try { reader.releaseLock(); } catch {}
      }
    } else {
      pushChunk(new Uint8Array(await resp.arrayBuffer()));
    }

    if (ac.signal.aborted) {
      throw new UpdaterError('DOWNLOAD_ABORTED', '更新包下载已取消');
    }
    if (transferredBytes !== totalBytes) {
      throw new UpdaterError('SIZE_MISMATCH', `更新包字节数不完整：期望 ${totalBytes} 字节，实际接收 ${transferredBytes} 字节`);
    }
    const gotSha = hasher.digestHex();
    if (!constantTimeEqualHex(gotSha, checked.asset.sha256)) {
      throw new UpdaterError('SHA256_MISMATCH', `更新包 SHA-256 摘要校验失败：期望 ${checked.asset.sha256}，实际 ${gotSha}`);
    }

    return {
      version: checked.latestVersion,
      platform: checked.platform,
      stagedPath,
      targetPath,
      size: totalBytes,
      sha256: gotSha,
    };
  } catch (e) {
    fs.remove(stagedPath);
    if (e instanceof UpdaterError) throw e;
    if (ac.signal.aborted || (e as { name?: string })?.name === 'AbortError') {
      throw new UpdaterError('DOWNLOAD_ABORTED', '更新包下载已取消');
    }
    throw new UpdaterError('DOWNLOAD_FAILED', (e as Error)?.message ?? String(e));
  } finally {
    extSignal?.removeEventListener('abort', onExtAbort);
  }
}

/** 将已通过 Ed25519 + SHA-256 双重校验的更新包原子替换到目标可执行文件，并按需平滑重启 */
export async function applyStagedUpdate(
  staged: StagedUpdate,
  options: ApplyUpdateOptions = {},
): Promise<{ replaced: true; restarted: boolean; targetPath: string; version: string }> {
  if (typeof kuaw === 'undefined' || typeof kuaw.replaceExe !== 'function') {
    fs.remove(staged.stagedPath);
    throw new UpdaterError('REPLACE_FAILED', '当前运行环境未连接原生 kuaw 宿主，无法执行二进制替换');
  }
  const errCode = kuaw.replaceExe(staged.stagedPath, staged.targetPath);
  if (errCode) {
    fs.remove(staged.stagedPath);
    throw new UpdaterError('REPLACE_FAILED', `原子替换可执行文件失败（${errCode}）: ${staged.targetPath}`);
  }
  if (!options.restart) {
    return { replaced: true, restarted: false, targetPath: staged.targetPath, version: staged.version };
  }
  if (options.beforeRestart) {
    await options.beforeRestart();
  }
  const argText = options.restartArgs?.length ? options.restartArgs.map(a => String(a).replace(/[\r\n]/g, ' ')).join('\n') : '';
  const launched = kuaw.relaunch(staged.targetPath, argText);
  if (!launched) {
    throw new UpdaterError('RELAUNCH_FAILED', `新版本已替换落盘，但自动拉起新进程失败: ${staged.targetPath}`);
  }
  void quitApp();
  return { replaced: true, restarted: true, targetPath: staged.targetPath, version: staged.version };
}

/** 一站式检查、验签、流式下载并原子安装更新（若无新版本则直接返回 { updated: false }） */
export async function downloadAndInstall(
  options: DownloadAndInstallOptions,
): Promise<{ updated: boolean; restarted: boolean; check: UpdateCheckResult; staged?: StagedUpdate }> {
  const check = await checkUpdate(options);
  if (!check.available) {
    return { updated: false, restarted: false, check };
  }
  const staged = await downloadUpdate(check, options);
  const applied = await applyStagedUpdate(staged, options);
  return { updated: true, restarted: applied.restarted, check, staged };
}
