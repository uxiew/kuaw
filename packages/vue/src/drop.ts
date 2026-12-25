// 操作系统外部文件拖放（EV.DROP）：支持组件级 <View @file-drop @file-drag-over @file-drag-leave> 冒泡分发
// 以及窗口级 useFileDrop() 组合式 API（自动追踪悬停态与扩展名过滤）。
import { getCurrentScope, onScopeDispose, ref, type Ref } from '@vue/runtime-core';
import { DROP_PHASE } from '@kuaw/runtime';
import type { FileDropEvent } from './primitives.ts';
import type { HostNode } from './renderer.ts';

export interface UseFileDropOptions {
  /** 仅接收匹配指定扩展名的文件（不区分大小写，可带或不带点，如 ['json', 'har']） */
  extensions?: readonly string[];
  /** 动态启停开关（例如模态框打开时暂停主界面拖放） */
  enabled?: boolean | (() => boolean);
  onDragOver?: (e: FileDropEvent) => void;
  onDragLeave?: (e: FileDropEvent) => void;
}

export interface FileDropState {
  /** 当前是否有外部文件正悬停在窗口上方 */
  readonly dragging: Ref<boolean>;
  /** 手动解绑监听（组件卸载时自动清理） */
  stop(): void;
}

interface DropListenerEntry {
  readonly dragging: Ref<boolean>;
  readonly isEnabled: () => boolean;
  readonly matchFiles: (paths: readonly string[]) => string[];
  readonly onDrop: (files: string[], ev: FileDropEvent) => void;
  readonly onDragOver?: (e: FileDropEvent) => void;
  readonly onDragLeave?: (e: FileDropEvent) => void;
}

const listeners = new Set<DropListenerEntry>();
let activeChain: HostNode[] = [];

function callHandler(h: unknown, ev: FileDropEvent): void {
  if (Array.isArray(h)) {
    for (const fn of h) if (typeof fn === 'function') fn(ev);
  } else if (typeof h === 'function') {
    h(ev);
  }
}

function hasDropHandlers(n: HostNode): boolean {
  const o = n.on;
  return !!(
    o?.onFileDrop ||
    o?.['onFile-drop'] ||
    o?.onFileDragOver ||
    o?.['onFile-drag-over'] ||
    o?.onFileDragLeave ||
    o?.['onFile-drag-leave']
  );
}

function fireLeaveOnNode(n: HostNode, x: number, y: number): void {
  let stop = false;
  const ev: FileDropEvent = {
    type: 'file-drag-leave',
    paths: [],
    x,
    y,
    stopPropagation() { stop = true; },
  };
  if (n.on?.onFileDragLeave) callHandler(n.on.onFileDragLeave, ev);
  if (!stop && n.on?.['onFile-drag-leave']) callHandler(n.on['onFile-drag-leave'], ev);
}

export function resetFileDropState(): void {
  activeChain = [];
  for (const l of listeners) l.dragging.value = false;
}

export function dispatchFileDropFromNative(hit: HostNode | undefined, phase: number, rawText: string): void {
  const nl = rawText.indexOf('\n');
  const xyPart = nl >= 0 ? rawText.slice(0, nl) : rawText;
  const [xa, ya] = xyPart.split(',');
  const x = +(xa ?? 0) || 0;
  const y = +(ya ?? 0) || 0;
  const paths = nl >= 0 ? rawText.slice(nl + 1).split('\n').filter(Boolean) : [];

  if (phase === DROP_PHASE.OVER) {
    const nextChain: HostNode[] = [];
    for (let t = hit; t; t = t.parent ?? undefined) {
      if (hasDropHandlers(t)) nextChain.push(t);
    }
    for (const prev of activeChain) {
      if (!nextChain.includes(prev)) fireLeaveOnNode(prev, x, y);
    }
    activeChain = nextChain;
    let stop = false;
    const ev: FileDropEvent = {
      type: 'file-drag-over',
      paths,
      x,
      y,
      stopPropagation() { stop = true; },
    };
    for (let t = hit; t && !stop; t = t.parent ?? undefined) {
      if (t.on?.onFileDragOver) callHandler(t.on.onFileDragOver, ev);
      if (!stop && t.on?.['onFile-drag-over']) callHandler(t.on['onFile-drag-over'], ev);
    }
    for (const l of [...listeners]) {
      if (!l.isEnabled()) {
        l.dragging.value = false;
        continue;
      }
      l.dragging.value = true;
      if (!stop) l.onDragOver?.(ev);
    }
    return;
  }

  if (phase === DROP_PHASE.LEAVE) {
    const prevChain = activeChain;
    activeChain = [];
    for (const prev of prevChain) fireLeaveOnNode(prev, x, y);
    for (const l of [...listeners]) {
      l.dragging.value = false;
      if (l.isEnabled()) {
        l.onDragLeave?.({
          type: 'file-drag-leave',
          paths: [],
          x,
          y,
          stopPropagation() {},
        });
      }
    }
    return;
  }

  if (phase === DROP_PHASE.DROP) {
    activeChain = [];
    for (const l of listeners) l.dragging.value = false;
    let stop = false;
    const ev: FileDropEvent = {
      type: 'file-drop',
      paths,
      x,
      y,
      stopPropagation() { stop = true; },
    };
    for (let t = hit; t && !stop; t = t.parent ?? undefined) {
      if (t.on?.onFileDrop) callHandler(t.on.onFileDrop, ev);
      if (!stop && t.on?.['onFile-drop']) callHandler(t.on['onFile-drop'], ev);
    }
    if (!stop && paths.length > 0) {
      for (const l of [...listeners]) {
        if (!l.isEnabled()) continue;
        const matched = l.matchFiles(paths);
        if (matched.length > 0) l.onDrop(matched, ev);
      }
    }
  }
}

/** 订阅窗口级外部文件拖入事件，返回响应式悬停状态 dragging 与解绑句柄 */
export function useFileDrop(
  onDrop: (files: string[], event: FileDropEvent) => void,
  options?: UseFileDropOptions,
): FileDropState {
  const dragging = ref(false);
  const normExts = options?.extensions
    ?.map(e => e.trim().replace(/^\./, '').toLowerCase())
    .filter(Boolean);
  const entry: DropListenerEntry = {
    dragging,
    isEnabled: () => {
      const en = options?.enabled;
      return en === undefined ? true : typeof en === 'function' ? !!en() : !!en;
    },
    matchFiles: paths => {
      if (!normExts || normExts.length === 0) return [...paths];
      return paths.filter(p => {
        const low = p.toLowerCase();
        return normExts.some(ext => low.endsWith(`.${ext}`));
      });
    },
    onDrop,
    onDragOver: options?.onDragOver,
    onDragLeave: options?.onDragLeave,
  };
  listeners.add(entry);
  const stop = () => {
    dragging.value = false;
    listeners.delete(entry);
  };
  if (getCurrentScope()) onScopeDispose(stop);
  return { dragging, stop };
}
