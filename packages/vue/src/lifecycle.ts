// Vue 3 应用前后台生命周期与系统低内存告警组合式函数（零顶层副作用，未引用时 100% 摇树剥离）。
import { getCurrentInstance, onBeforeUnmount, reactive, readonly } from '@vue/runtime-core';
import { getAppLifecycleState, onAppLifecycle, type AppLifecycleEvent, type AppLifecycleState } from '@kuaw/runtime';

export interface UseAppLifecycleState {
  /** 当前稳态前后台阶段（'active' | 'inactive' | 'background'） */
  readonly state: Exclude<AppLifecycleState, 'memory-warning'>;
  /** 是否已退入后台（state === 'background'） */
  readonly isBackground: boolean;
  /** 累计进入后台次数 */
  readonly backgroundCount: number;
  /** 累计收到系统低内存告警（memory-warning）次数 */
  readonly memoryWarnings: number;
}

interface MutableLifecycleStore {
  state: Exclude<AppLifecycleState, 'memory-warning'>;
  isBackground: boolean;
  backgroundCount: number;
  memoryWarnings: number;
}

let store: MutableLifecycleStore | null = null;
let readonlyStore: UseAppLifecycleState | null = null;

function ensureStore(): UseAppLifecycleState {
  if (readonlyStore) return readonlyStore;
  const init = getAppLifecycleState();
  store = reactive<MutableLifecycleStore>({
    state: init,
    isBackground: init === 'background',
    backgroundCount: 0,
    memoryWarnings: 0,
  });
  onAppLifecycle(ev => {
    if (!store) return;
    if (ev.isMemoryWarning) {
      store.memoryWarnings++;
      return;
    }
    store.state = ev.state as Exclude<AppLifecycleState, 'memory-warning'>;
    store.isBackground = ev.state === 'background';
    if (ev.state === 'background' && ev.previous !== 'background') {
      store.backgroundCount++;
    }
  });
  readonlyStore = readonly(store) as UseAppLifecycleState;
  return readonlyStore;
}

/**
 * 响应式读取并监听移动端/宿主前后台切换与系统内存告警；
 * 在组件 setup 中传入回调时，组件卸载会自动解绑监听。
 */
export function useAppLifecycle(onChange?: (event: AppLifecycleEvent) => void): UseAppLifecycleState {
  const view = ensureStore();
  if (onChange) {
    const off = onAppLifecycle(onChange);
    if (getCurrentInstance()) {
      onBeforeUnmount(off);
    }
  }
  return view;
}
