// Vue 3 响应式自更新组合式函数 useUpdater()（组件作用域卸载时自动中止在途下载并清理临时文件）
import { computed, getCurrentScope, onScopeDispose, ref, shallowRef, type ComputedRef, type Ref, type ShallowRef } from '@vue/runtime-core';
import {
  applyStagedUpdate, checkUpdate, downloadUpdate, UpdaterError,
  type ApplyUpdateOptions, type CheckUpdateOptions, type StagedUpdate, type UpdateCheckResult, type UpdateProgress,
} from './updater.ts';

export type UpdaterStatus =
  | 'idle'
  | 'checking'
  | 'up-to-date'
  | 'available'
  | 'downloading'
  | 'ready'
  | 'installing'
  | 'error';

export interface UseUpdaterOptions extends Omit<CheckUpdateOptions, 'signal'> {
  readonly targetPath?: string;
  readonly restartArgs?: readonly string[];
  readonly beforeRestart?: () => void | Promise<void>;
}

export interface UpdaterState {
  readonly status: Readonly<Ref<UpdaterStatus>>;
  readonly checking: ComputedRef<boolean>;
  readonly downloading: ComputedRef<boolean>;
  readonly readyToRestart: ComputedRef<boolean>;
  readonly progress: Readonly<ShallowRef<UpdateProgress | null>>;
  readonly latest: Readonly<ShallowRef<UpdateCheckResult | null>>;
  readonly staged: Readonly<ShallowRef<StagedUpdate | null>>;
  readonly error: Readonly<ShallowRef<UpdaterError | null>>;
  check(): Promise<UpdateCheckResult | null>;
  download(): Promise<StagedUpdate | null>;
  install(options?: ApplyUpdateOptions): Promise<boolean>;
  updateNow(options?: ApplyUpdateOptions): Promise<boolean>;
  cancel(): void;
}

export function useUpdater(options: UseUpdaterOptions | (() => UseUpdaterOptions)): UpdaterState {
  const resolveOpts = (): UseUpdaterOptions => (typeof options === 'function' ? options() : options);
  const status = ref<UpdaterStatus>('idle');
  const progress = shallowRef<UpdateProgress | null>(null);
  const latest = shallowRef<UpdateCheckResult | null>(null);
  const staged = shallowRef<StagedUpdate | null>(null);
  const error = shallowRef<UpdaterError | null>(null);
  let activeAc: AbortController | null = null;

  const cancel = () => {
    if (activeAc) {
      activeAc.abort();
      activeAc = null;
    }
  };

  if (getCurrentScope()) {
    onScopeDispose(cancel);
  }

  function recordError(e: unknown): null {
    const err = e instanceof UpdaterError ? e : new UpdaterError('DOWNLOAD_FAILED', (e as Error)?.message ?? String(e));
    if (err.code === 'DOWNLOAD_ABORTED') {
      status.value = latest.value?.available ? 'available' : 'idle';
      return null;
    }
    error.value = err;
    status.value = 'error';
    return null;
  }

  async function check(): Promise<UpdateCheckResult | null> {
    cancel();
    error.value = null;
    status.value = 'checking';
    const ac = (activeAc = new AbortController());
    try {
      const opts = resolveOpts();
      const res = await checkUpdate({ ...opts, signal: ac.signal });
      latest.value = res;
      status.value = res.available ? 'available' : 'up-to-date';
      return res;
    } catch (e) {
      return recordError(e);
    } finally {
      if (activeAc === ac) activeAc = null;
    }
  }

  async function download(): Promise<StagedUpdate | null> {
    const info = latest.value ?? (await check());
    if (!info || !info.available) return null;
    cancel();
    error.value = null;
    progress.value = { transferredBytes: 0, totalBytes: info.asset.size, percent: 0 };
    status.value = 'downloading';
    const ac = (activeAc = new AbortController());
    try {
      const opts = resolveOpts();
      const res = await downloadUpdate(info, {
        targetPath: opts.targetPath,
        headers: opts.headers,
        signal: ac.signal,
        onProgress: p => { progress.value = p; },
      });
      staged.value = res;
      status.value = 'ready';
      return res;
    } catch (e) {
      return recordError(e);
    } finally {
      if (activeAc === ac) activeAc = null;
    }
  }

  async function install(applyOpts?: ApplyUpdateOptions): Promise<boolean> {
    const st = staged.value ?? (await download());
    if (!st) return false;
    error.value = null;
    status.value = 'installing';
    try {
      const opts = resolveOpts();
      await applyStagedUpdate(st, {
        restart: applyOpts?.restart ?? true,
        restartArgs: applyOpts?.restartArgs ?? opts.restartArgs,
        beforeRestart: applyOpts?.beforeRestart ?? opts.beforeRestart,
      });
      staged.value = null;
      status.value = 'up-to-date';
      return true;
    } catch (e) {
      recordError(e);
      return false;
    }
  }

  async function updateNow(applyOpts?: ApplyUpdateOptions): Promise<boolean> {
    const info = await check();
    if (!info || !info.available) return false;
    const st = await download();
    if (!st) return false;
    return install(applyOpts);
  }

  return {
    status,
    checking: computed(() => status.value === 'checking'),
    downloading: computed(() => status.value === 'downloading'),
    readyToRestart: computed(() => status.value === 'ready'),
    progress,
    latest,
    staged,
    error,
    check,
    download,
    install,
    updateNow,
    cancel,
  };
}
