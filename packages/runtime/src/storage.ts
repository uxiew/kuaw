// 跨平台持久化键值存储（createStorage）：
// 基于应用数据目录与 fs.writeAtomic 原子重命名落盘，杜绝进程断电或异常退出导致 JSON 截断损坏。
import { fs } from './desktop.ts';
import { joinPath } from './os.ts';

export interface StorageOptions {
  /** 存储命名空间（对应 <dataDir>/<namespace>.json，默认 'preferences'） */
  namespace?: string;
  /** 应用数据子目录名（默认 'kuaw'） */
  appName?: string;
  /** 显式指定 JSON 落盘绝对路径（优先级高于 appName + namespace） */
  filePath?: string;
  /** 初始默认值（磁盘尚未存在对应键时生效） */
  defaults?: Readonly<Record<string, unknown>>;
}

export interface KvStorage {
  readonly filePath: string;
  get<T = unknown>(key: string, fallback?: T): T | undefined;
  set<T = unknown>(key: string, value: T): boolean;
  has(key: string): boolean;
  delete(key: string): boolean;
  clear(): boolean;
  keys(): string[];
  all(): Record<string, unknown>;
  reload(): void;
  subscribe(listener: (changedKey: string | null) => void): () => void;
}

function sanitizeNamespace(ns: string): string {
  const clean = ns.trim().replace(/[^a-zA-Z0-9._-]+/g, '-').replace(/^-+|-+$/g, '');
  return clean || 'preferences';
}

export function createStorage(options?: StorageOptions): KvStorage {
  const ns = sanitizeNamespace(options?.namespace ?? 'preferences');
  const filePath = options?.filePath?.trim() || joinPath(fs.dataDir(options?.appName ?? 'kuaw'), `${ns}.json`);
  const defaults = options?.defaults ? { ...options.defaults } : {};
  const listeners = new Set<(changedKey: string | null) => void>();
  let cache: Record<string, unknown> = {};
  let loaded = false;

  const ensureLoaded = () => {
    if (loaded) return;
    loaded = true;
    cache = { ...defaults };
    const raw = fs.readText(filePath);
    if (!raw) return;
    try {
      const parsed = JSON.parse(raw);
      if (parsed && typeof parsed === 'object' && !Array.isArray(parsed)) {
        cache = { ...defaults, ...(parsed as Record<string, unknown>) };
      }
    } catch {
      // 损坏的旧文件保留在内存中回退至 defaults，下次 set 时由 writeAtomic 原子修复
    }
  };

  const persist = (changedKey: string | null): boolean => {
    const ok = fs.writeAtomic(filePath, `${JSON.stringify(cache, null, 2)}\n`, true); // 应用会往里存命令行、令牌之类的，同机的别人不该读得到
    if (ok) {
      for (const fn of [...listeners]) fn(changedKey);
    }
    return ok;
  };

  return {
    filePath,
    get<T = unknown>(key: string, fallback?: T): T | undefined {
      ensureLoaded();
      if (Object.prototype.hasOwnProperty.call(cache, key) && cache[key] !== undefined) {
        return cache[key] as T;
      }
      return fallback;
    },
    set<T = unknown>(key: string, value: T): boolean {
      if (!key) return false;
      ensureLoaded();
      if (value === undefined) {
        delete cache[key];
      } else {
        cache[key] = value;
      }
      return persist(key);
    },
    has(key: string): boolean {
      ensureLoaded();
      return Object.prototype.hasOwnProperty.call(cache, key) && cache[key] !== undefined;
    },
    delete(key: string): boolean {
      ensureLoaded();
      if (!Object.prototype.hasOwnProperty.call(cache, key)) return false;
      delete cache[key];
      if (Object.prototype.hasOwnProperty.call(defaults, key)) {
        cache[key] = defaults[key];
      }
      return persist(key);
    },
    clear(): boolean {
      loaded = true;
      cache = { ...defaults };
      return persist(null);
    },
    keys(): string[] {
      ensureLoaded();
      return Object.keys(cache).filter(k => cache[k] !== undefined);
    },
    all(): Record<string, unknown> {
      ensureLoaded();
      return { ...cache };
    },
    reload(): void {
      loaded = false;
      ensureLoaded();
      for (const fn of [...listeners]) fn(null);
    },
    subscribe(listener: (changedKey: string | null) => void): () => void {
      listeners.add(listener);
      return () => { listeners.delete(listener); };
    },
  };
}
