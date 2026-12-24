// 官方可选系统级凭据加密存储 SDK（对接 ext-keychain，需 kuaw build --ext keychain 或 kuaw dev --ext keychain）：
// - macOS / iOS 对接系统 Security.framework Keychain，Windows 对接系统会话级 DPAPI，Linux 对接 libsecret Secret Service；
// - 无桌面会话或指定 KUAW_KEYCHAIN_DIR 时自动启用 256-bit CSPRNG + HMAC-SHA256 认证加密本地保险库。
import { callExtension, callExtensionSync } from './ext.ts';

export type KeychainBackend = 'macos-keychain' | 'windows-dpapi' | 'linux-libsecret' | 'encrypted-vault';

export interface KeychainBackendInfo {
  readonly backend: KeychainBackend;
  readonly nativeAvailable: boolean;
  readonly isolated: boolean;
}

function cleanIdent(name: string, label: string): string {
  const s = String(name ?? '').replace(/[\r\n\t]/g, '').trim();
  if (!s) throw TypeError(`keychain: ${label} 不能为空`);
  return s;
}

export const keychain = {
  /** 查询当前平台生效的凭据加密后端信息（同步调用仅支持嵌入式 QuickJS 模式） */
  info(): KeychainBackendInfo {
    const r = callExtensionSync('keychain', 'info');
    return JSON.parse(r.text) as KeychainBackendInfo;
  },

  /** 加密保存 UTF-8 文本或任意二进制密钥（如 API Token、私钥或会话票据） */
  async set(
    service: string,
    account: string,
    secret: string | Uint8Array | ArrayBuffer,
  ): Promise<{ ok: boolean; backend: KeychainBackend }> {
    const svc = cleanIdent(service, 'service');
    const acct = cleanIdent(account, 'account');
    if (typeof secret === 'string') {
      const r = await callExtension('keychain', 'set', `${svc}\t${acct}\n${secret}`);
      return JSON.parse(r.text) as { ok: boolean; backend: KeychainBackend };
    }
    const r = await callExtension('keychain', 'set', `${svc}\t${acct}`, { input: secret });
    return JSON.parse(r.text) as { ok: boolean; backend: KeychainBackend };
  },

  /** 读取并解密 UTF-8 文本凭据；不存在时返回 null，密文被篡改时抛出异常 */
  async get(service: string, account: string): Promise<string | null> {
    const svc = cleanIdent(service, 'service');
    const acct = cleanIdent(account, 'account');
    const r = await callExtension('keychain', 'get', `${svc}\t${acct}`);
    if (!r.text.startsWith('1\n')) return null;
    return r.text.slice(2);
  },

  /** 零拷贝读取并解密原始二进制凭据（返回底层 C 缓冲区的 Uint8Array 视图）；不存在时返回 null */
  async getBytes(service: string, account: string): Promise<Uint8Array | null> {
    const svc = cleanIdent(service, 'service');
    const acct = cleanIdent(account, 'account');
    const r = await callExtension('keychain', 'getBytes', `${svc}\t${acct}`);
    if (r.text !== '1' || !r.buffer) return null;
    return new Uint8Array(r.buffer);
  },

  /** 判断指定 (service, account) 凭据是否存在 */
  async has(service: string, account: string): Promise<boolean> {
    const svc = cleanIdent(service, 'service');
    const acct = cleanIdent(account, 'account');
    const r = await callExtension('keychain', 'has', `${svc}\t${acct}`);
    return r.text === '1';
  },

  /** 删除指定凭据，成功删除返回 true，原本不存在返回 false */
  async delete(service: string, account: string): Promise<boolean> {
    const svc = cleanIdent(service, 'service');
    const acct = cleanIdent(account, 'account');
    const r = await callExtension('keychain', 'delete', `${svc}\t${acct}`);
    return r.text === '1';
  },
} as const;
