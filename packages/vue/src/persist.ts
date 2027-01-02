// 跨平台桌面应用状态与几何布局持久化（fs.dataDir() -> ui-state.json）：
// - 首帧同步读取内存缓存/本地 JSON（0 px 启动闪烁），高频拖拽与缩放按 20 ms 防抖合并落盘；
// - 提供 readPersistedValue / writePersistedValue / flushPersistedState / usePersistedState / useWindowPersist。
import { getCurrentScope, onScopeDispose, ref, watch, type Ref } from '@vue/runtime-core';
import {
  bindLifecycleDispatcher, fs, getWindowBounds, LIFE_STATE, maximizeWindow, onTrayEvent, setWindowBounds,
  type WindowBounds,
} from '@kuaw/runtime';
import { useViewport } from './viewport.ts';

interface AppPersistBucket {
  readonly dir: string;
  readonly file: string;
  data: Record<string, unknown>;
  dirty: boolean;
  timer: ReturnType<typeof setTimeout> | null;
}

const buckets = new Map<string, AppPersistBucket>();
let lifeHooked = false;

function ensureLifecycleFlushHook(): void {
  if (lifeHooked) return;
  lifeHooked = true;
  bindLifecycleDispatcher((seq, raw) => {
    if (seq === LIFE_STATE.INACTIVE || seq === LIFE_STATE.BACKGROUND || raw === 'inactive' || raw === 'background') {
      flushPersistedState();
    }
  });
}

function joinDataFile(dir: string, leaf: string): string {
  const sep = dir.includes('\\') && !dir.includes('/') ? '\\' : '/';
  const clean = dir.replace(/[\\/]+$/, '');
  return clean ? `${clean}${sep}${leaf}` : leaf;
}

function getBucket(appName = 'kuaw'): AppPersistBucket {
  const key = appName || 'kuaw';
  const hit = buckets.get(key);
  if (hit) return hit;
  const dir = fs.dataDir(key);
  const file = joinDataFile(dir, 'ui-state.json');
  let data: Record<string, unknown> = {};
  try {
    const raw = fs.readText(file);
    if (raw) {
      const parsed = JSON.parse(raw);
      if (parsed && typeof parsed === 'object' && !Array.isArray(parsed)) {
        data = parsed as Record<string, unknown>;
      }
    }
  } catch {
    data = {};
  }
  const bucket: AppPersistBucket = { dir, file, data, dirty: false, timer: null };
  buckets.set(key, bucket);
  return bucket;
}

function flushBucket(b: AppPersistBucket): boolean {
  if (b.timer !== null) {
    clearTimeout(b.timer);
    b.timer = null;
  }
  if (!b.dirty) return true;
  const ok = fs.writeAtomic(b.file, `${JSON.stringify(b.data, null, 2)}\n`);
  if (ok) b.dirty = false;
  return ok;
}

/** 立即将未落盘的 UI 状态刷入 fs.dataDir(appName)/ui-state.json（不传 appName 则刷新全部） */
export function flushPersistedState(appName?: string): boolean {
  if (appName !== undefined) {
    const b = buckets.get(appName || 'kuaw');
    return b ? flushBucket(b) : true;
  }
  let allOk = true;
  for (const b of buckets.values()) {
    if (!flushBucket(b)) allOk = false;
  }
  return allOk;
}

/** 同步读取已持久化的键值（首帧渲染前零异步等待） */
export function readPersistedValue<T = unknown>(key: string, appName = 'kuaw'): T | undefined {
  return getBucket(appName).data[key] as T | undefined;
}

/** 写入键值并按 20 ms 防抖合并落盘（避免 120Hz 拖拽分栏或缩放窗口时产生高频磁盘 I/O） */
export function writePersistedValue<T = unknown>(key: string, value: T | undefined, appName = 'kuaw'): void {
  ensureLifecycleFlushHook();
  const b = getBucket(appName);
  if (value === undefined) delete b.data[key];
  else b.data[key] = value;
  b.dirty = true;
  if (b.timer === null) {
    b.timer = setTimeout(() => {
      b.timer = null;
      flushBucket(b);
    }, 20);
  }
}

export interface PersistedStateOptions {
  /** 应用数据目录名（默认 'kuaw'，对应 fs.dataDir(appName)） */
  appName?: string;
}

/** 声明跨重启自动恢复与自动防抖落盘的响应式状态 */
export function usePersistedState<T>(key: string, defaultValue: T, options?: PersistedStateOptions): Ref<T> {
  const appName = options?.appName ?? 'kuaw';
  const saved = readPersistedValue<T>(key, appName);
  const state = ref(saved !== undefined ? saved : defaultValue) as Ref<T>;
  const stop = watch(
    state,
    val => { writePersistedValue(key, val, appName); },
    { deep: true },
  );
  if (getCurrentScope()) {
    onScopeDispose(() => {
      stop();
      flushPersistedState(appName);
    });
  }
  return state;
}

export interface PersistedWindowState {
  readonly x?: number;
  readonly y?: number;
  readonly width: number;
  readonly height: number;
  readonly maximized?: boolean;
}

export interface WindowPersistOptions {
  /** 存储键名（默认 'window:main'） */
  key?: string;
  /** 应用数据目录名（默认 'kuaw'，对应 fs.dataDir(appName)） */
  appName?: string;
  /** 是否同时恢复窗口屏幕坐标 x, y（默认 true；桌面原生层自动执行显示器边界防离屏钳制） */
  restorePosition?: boolean;
}

export interface WindowPersistHandle {
  /** 立即主动快照一次当前窗口坐标与尺寸并落盘 */
  save(): Promise<WindowBounds | null>;
  /** 启动期历史窗口几何恢复完成 Promise（无历史记录时解析为 false） */
  readonly restored: Promise<boolean>;
}

/** 自动持久化并跨进程重启恢复主窗口坐标、内容区逻辑尺寸与最大化状态（移动端安全区视口自动跳过） */
export function useWindowPersist(options?: WindowPersistOptions): WindowPersistHandle {
  const key = options?.key ?? 'window:main';
  const appName = options?.appName ?? 'kuaw';
  const restorePos = options?.restorePosition ?? true;
  const vp = useViewport();

  const saved = readPersistedValue<PersistedWindowState>(key, appName);
  let restoring = false;
  let restored: Promise<boolean> = Promise.resolve(false);

  if (
    saved &&
    typeof saved.width === 'number' && Number.isFinite(saved.width) && saved.width >= 200 &&
    typeof saved.height === 'number' && Number.isFinite(saved.height) && saved.height >= 150
  ) {
    restoring = true;
    restored = (async () => {
      try {
        const b = await setWindowBounds({
          x: restorePos && typeof saved.x === 'number' && Number.isFinite(saved.x) ? saved.x : undefined,
          y: restorePos && typeof saved.y === 'number' && Number.isFinite(saved.y) ? saved.y : undefined,
          width: saved.width,
          height: saved.height,
        });
        if (saved.maximized) await maximizeWindow();
        return Boolean(b);
      } finally {
        restoring = false;
      }
    })();
  }

  const save = async (flush = false): Promise<WindowBounds | null> => {
    if (vp.insets.top > 0 || vp.insets.bottom > 0) return null;
    const b = await getWindowBounds();
    if (!b || b.width < 200 || b.height < 150) return null;
    const snap: PersistedWindowState = {
      x: b.x,
      y: b.y,
      width: b.width,
      height: b.height,
      ...(b.maximized ? { maximized: true } : {}),
    };
    writePersistedValue(key, snap, appName);
    if (flush) flushPersistedState(appName);
    return b;
  };

  const stopWatch = watch(
    () => [vp.width, vp.height] as const,
    () => {
      if (!restoring) void save(false);
    },
  );

  const offTray = onTrayEvent(ev => {
    if (ev.action === 'close-hidden' && !restoring) {
      flushPersistedState(appName);
      void save(true);
    }
  });

  if (getCurrentScope()) {
    onScopeDispose(() => {
      stopWatch();
      offTray();
      flushPersistedState(appName);
    });
  }

  return { save: () => save(true), restored };
}
