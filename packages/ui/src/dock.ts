// @kuaw/ui 通用工作台递归分屏与拖拽停靠布局容器（<DockArea> + <DockDropOverlay>）：
// - 支持递归二分分屏（<Split> 120Hz C 主线程分隔条）、多标签面板组（DockTabsNode）与单面板组最大化（Zoom）；
// - 支持按住标签拖拽跨组投递至五向停靠热区（left / right / top / bottom / center），实时显示半透明高亮停靠预览层，
//   松手后自动执行标签合并或创建新水平/垂直分屏并在源组为空时自动坍缩分屏树；
// - 模块顶层零副作用执行，未引用时 100% 树摇剥离。
import {
  computed, defineComponent, h, queuePostFlushCb, ref, shallowRef, watch,
  type PropType, type SlotsType, type VNodeChild,
} from '@vue/runtime-core';
import { resolveMotionTiming, type NodeRect, type StyleProps } from '@kuaw/runtime';
import { Split, useAnimate, type BaseProps, type ClickEvent, type DragEvent, type NodeHandle } from '@kuaw/vue';
import { Badge, Empty } from './display.ts';
import { UiIcon, type UiIconName } from './icons.ts';
import { ensureUiTokens } from './tokens.ts';

export type DockZone = 'left' | 'right' | 'top' | 'bottom' | 'center';

export interface DockZoneFrame {
  readonly left: number;
  readonly top: number;
  readonly width: number;
  readonly height: number;
}

export interface DockPanelItem {
  readonly id: string;
  readonly title: string;
  readonly icon?: UiIconName;
  readonly badge?: string;
  readonly closable?: boolean;
}

export interface DockTabsNode {
  readonly kind: 'tabs';
  readonly id: string;
  readonly panelIds: readonly string[];
  readonly activeId: string;
}

export interface DockSplitNode {
  readonly kind: 'split';
  readonly id: string;
  readonly direction: 'horizontal' | 'vertical';
  readonly ratio: number;
  readonly first: DockNode;
  readonly second: DockNode;
}

export type DockNode = DockTabsNode | DockSplitNode;

export interface DockDropPayload {
  readonly panelId: string;
  readonly targetGroupId: string;
  readonly zone: DockZone;
}

export interface DockAreaProps extends Pick<BaseProps, 'class' | 'style' | 'ariaLabel'> {
  /** 递归停靠布局树（支持 v-model:layout） */
  layout: DockNode;
  /** 面板元信息注册表 */
  panels: readonly DockPanelItem[];
  /** 当前最大化（Zoom）的面板 ID（支持 v-model:zoomedPanelId） */
  zoomedPanelId?: string | null;
  /** 每个分屏窗格的最小逻辑尺寸（DIP，默认 140） */
  minPaneSize?: number;
  /** 默认是否允许关闭面板标签（可被 DockPanelItem.closable 单独覆盖） */
  closable?: boolean;
  /** 是否在面板组右上角显示最大化/还原按钮 */
  zoomable?: boolean;
}

export const DOCK_ZONE_LABELS: Record<DockZone, string> = {
  left: '停靠至左侧分屏',
  right: '停靠至右侧分屏',
  top: '停靠至上方分屏',
  bottom: '停靠至下方分屏',
  center: '合并至当前窗格',
};

const DOCK_ZONE_ICONS: Record<DockZone, UiIconName> = {
  left: 'arrowLeft',
  right: 'arrowRight',
  top: 'arrowUp',
  bottom: 'arrowDown',
  center: 'layers',
};

/** 根据指针在窗口中的坐标 (x, y) 与目标区域包围盒，判定五向停靠热区（外圈 edgeRatio 触发四向分屏，中心区触发合并） */
export function resolveDockDropZone(
  rect: NodeRect,
  x: number,
  y: number,
  edgeRatio = 0.26,
): DockZone | null {
  if (rect.width <= 0 || rect.height <= 0) return null;
  if (x < rect.x || x > rect.x + rect.width || y < rect.y || y > rect.y + rect.height) return null;
  const rx = (x - rect.x) / rect.width;
  const ry = (y - rect.y) / rect.height;
  const dLeft = rx;
  const dRight = 1 - rx;
  const dTop = ry;
  const dBottom = 1 - ry;
  const minEdge = Math.min(dLeft, dRight, dTop, dBottom);
  if (minEdge > edgeRatio) return 'center';
  if (minEdge === dLeft) return 'left';
  if (minEdge === dRight) return 'right';
  if (minEdge === dTop) return 'top';
  return 'bottom';
}

/** 计算五向停靠预览高亮层在目标容器内部的局部绝对定位矩形 */
export function dockZoneOverlayFrame(
  size: { readonly width: number; readonly height: number },
  zone: DockZone,
  pad = 4,
): DockZoneFrame {
  const w = Math.max(32, Math.round(size.width));
  const h = Math.max(32, Math.round(size.height));
  const halfW = Math.round(w * 0.5);
  const halfH = Math.round(h * 0.5);
  switch (zone) {
    case 'left':
      return { left: pad, top: pad, width: Math.max(20, halfW - pad), height: Math.max(20, h - pad * 2) };
    case 'right':
      return { left: halfW, top: pad, width: Math.max(20, w - halfW - pad), height: Math.max(20, h - pad * 2) };
    case 'top':
      return { left: pad, top: pad, width: Math.max(20, w - pad * 2), height: Math.max(20, halfH - pad) };
    case 'bottom':
      return { left: pad, top: halfH, width: Math.max(20, w - pad * 2), height: Math.max(20, h - halfH - pad) };
    default:
      return { left: pad, top: pad, width: Math.max(20, w - pad * 2), height: Math.max(20, h - pad * 2) };
  }
}

/** 收集停靠树中全部面板 ID（按前序遍历去重） */
export function dockCollectPanelIds(root: DockNode): string[] {
  const seen = new Set<string>();
  const walk = (n: DockNode) => {
    if (n.kind === 'tabs') {
      for (const id of n.panelIds) seen.add(id);
    } else {
      walk(n.first);
      walk(n.second);
    }
  };
  walk(root);
  return [...seen];
}

/** 查找指定面板当前所属的标签面板组节点 */
export function dockFindGroupByPanel(root: DockNode, panelId: string): DockTabsNode | null {
  if (root.kind === 'tabs') {
    return root.panelIds.includes(panelId) ? root : null;
  }
  return dockFindGroupByPanel(root.first, panelId) ?? dockFindGroupByPanel(root.second, panelId);
}

/** 激活指定面板组内的某个标签 */
export function dockActivatePanel(root: DockNode, groupId: string, panelId: string): DockNode {
  if (root.kind === 'tabs') {
    if (root.id !== groupId || !root.panelIds.includes(panelId) || root.activeId === panelId) return root;
    return { ...root, activeId: panelId };
  }
  const first = dockActivatePanel(root.first, groupId, panelId);
  const second = dockActivatePanel(root.second, groupId, panelId);
  return first === root.first && second === root.second ? root : { ...root, first, second };
}

/** 更新某个分屏节点的分隔比例 */
export function dockUpdateRatio(root: DockNode, splitId: string, ratio: number): DockNode {
  if (root.kind === 'tabs') return root;
  if (root.id === splitId) {
    const clamped = ratio > 0 && ratio < 1 ? Math.min(0.92, Math.max(0.08, ratio)) : ratio;
    return Math.abs(clamped - root.ratio) < 1e-4 ? root : { ...root, ratio: clamped };
  }
  const first = dockUpdateRatio(root.first, splitId, ratio);
  const second = dockUpdateRatio(root.second, splitId, ratio);
  return first === root.first && second === root.second ? root : { ...root, first, second };
}

/** 从停靠树中关闭并移除一个面板；若某标签组变空则自动向上坍缩分屏节点，全空返回 null */
export function dockClosePanel(root: DockNode, panelId: string): DockNode | null {
  if (root.kind === 'tabs') {
    const idx = root.panelIds.indexOf(panelId);
    if (idx < 0) return root;
    const nextIds = root.panelIds.filter(id => id !== panelId);
    if (nextIds.length === 0) return null;
    const nextActive = root.activeId === panelId
      ? (nextIds[Math.min(idx, nextIds.length - 1)] ?? nextIds[0]!)
      : root.activeId;
    return { ...root, panelIds: nextIds, activeId: nextActive };
  }
  const first = dockClosePanel(root.first, panelId);
  const second = dockClosePanel(root.second, panelId);
  if (!first && !second) return null;
  if (!first) return second;
  if (!second) return first;
  return first === root.first && second === root.second ? root : { ...root, first, second };
}

let dockAutoSeq = 1;
function allocDockId(prefix: string): string {
  return `${prefix}-${dockAutoSeq++}`;
}

function insertPanelAtGroup(
  node: DockNode,
  targetGroupId: string,
  panelId: string,
  zone: DockZone,
  makeId: (prefix: string) => string,
): { node: DockNode; inserted: boolean } {
  if (node.kind === 'tabs') {
    if (node.id !== targetGroupId) return { node, inserted: false };
    if (zone === 'center') {
      const nextIds = node.panelIds.includes(panelId) ? node.panelIds : [...node.panelIds, panelId];
      return { node: { ...node, panelIds: nextIds, activeId: panelId }, inserted: true };
    }
    const freshTabs: DockTabsNode = {
      kind: 'tabs',
      id: makeId('dock-tabs'),
      panelIds: [panelId],
      activeId: panelId,
    };
    const direction: 'horizontal' | 'vertical' = zone === 'left' || zone === 'right' ? 'horizontal' : 'vertical';
    const placeFirst = zone === 'left' || zone === 'top';
    const splitNode: DockSplitNode = {
      kind: 'split',
      id: makeId('dock-split'),
      direction,
      ratio: 0.5,
      first: placeFirst ? freshTabs : node,
      second: placeFirst ? node : freshTabs,
    };
    return { node: splitNode, inserted: true };
  }
  const r1 = insertPanelAtGroup(node.first, targetGroupId, panelId, zone, makeId);
  if (r1.inserted) return { node: { ...node, first: r1.node }, inserted: true };
  const r2 = insertPanelAtGroup(node.second, targetGroupId, panelId, zone, makeId);
  if (r2.inserted) return { node: { ...node, second: r2.node }, inserted: true };
  return { node, inserted: false };
}

/** 将面板移动到目标面板组的五向热区（center 合并标签；left/right/top/bottom 自动拆出新分屏并回收空源组） */
export function dockMovePanel(
  root: DockNode,
  panelId: string,
  targetGroupId: string,
  zone: DockZone,
  makeId: (prefix: string) => string = allocDockId,
): DockNode {
  const srcGroup = dockFindGroupByPanel(root, panelId);
  if (!srcGroup) return root;
  if (srcGroup.id === targetGroupId) {
    if (zone === 'center' || srcGroup.panelIds.length <= 1) {
      return dockActivatePanel(root, srcGroup.id, panelId);
    }
  }
  const stripped = dockClosePanel(root, panelId);
  if (!stripped) return root;
  const res = insertPanelAtGroup(stripped, targetGroupId, panelId, zone, makeId);
  return res.inserted ? res.node : root;
}

/** 五向停靠实时高亮预览浮层（支持跨窗格 / 外边缘目标切换时 115ms 120Hz VSync 几何形变磁吸过渡） */
export const DockDropOverlay = /* @__PURE__ */ defineComponent({
  name: 'DockDropOverlay',
  props: {
    zone: { type: String as PropType<DockZone | null>, default: null },
    width: { type: Number, required: true },
    height: { type: Number, required: true },
    offsetX: { type: Number, default: 0 },
    offsetY: { type: Number, default: 0 },
    pad: { type: Number, default: 5 },
    minimal: { type: Boolean, default: false },
    label: { type: String, default: undefined },
  },
  setup(p) {
    const anim = useAnimate();
    const boxEl = ref<NodeHandle | null>(null);
    let lastBox: DockZoneFrame | null = null;

    const targetBox = computed<DockZoneFrame | null>(() => {
      if (!p.zone || p.width <= 0 || p.height <= 0) return null;
      const f = dockZoneOverlayFrame({ width: p.width, height: p.height }, p.zone, p.pad);
      return {
        left: Math.round(p.offsetX + f.left),
        top: Math.round(p.offsetY + f.top),
        width: f.width,
        height: f.height,
      };
    });

    watch(
      targetBox,
      next => {
        if (!next) {
          lastBox = null;
          return;
        }
        const prev = lastBox;
        lastBox = next;
        queuePostFlushCb(() => {
          if (!boxEl.value) return;
          if (!prev) {
            const { duration } = resolveMotionTiming(95);
            if (duration > 0) {
              void anim(boxEl, {
                from: { opacity: 0, scale: 0.985 },
                to: { opacity: 1, scale: 1 },
                duration,
                easing: 'ease-out',
              });
            }
            return;
          }
          const dx = prev.left - next.left;
          const dy = prev.top - next.top;
          const dw = Math.abs(prev.width - next.width);
          const dh = Math.abs(prev.height - next.height);
          if (Math.abs(dx) < 1 && Math.abs(dy) < 1 && dw < 1 && dh < 1) return;
          const { duration } = resolveMotionTiming(115);
          if (duration <= 0) return;
          void anim(boxEl, {
            from: { x: dx, y: dy, width: prev.width, height: prev.height },
            to: { x: 0, y: 0, width: next.width, height: next.height },
            duration,
            easing: 'ease-out',
            fromCurrent: true,
          });
        });
      },
      { immediate: true },
    );

    return () => {
      const box = targetBox.value;
      if (!p.zone || !box) return null;
      ensureUiTokens();
      const hint = p.label ?? DOCK_ZONE_LABELS[p.zone];
      return h('view', {
        ref: boxEl as any,
        ariaHidden: true,
        class: 'absolute z-20 col items-center justify-center rounded-10 border-1 border-accent bg-#3b82f62b',
        style: {
          left: box.left,
          top: box.top,
          width: box.width,
          height: box.height,
        },
      }, p.minimal ? [  
        h('view', { class: 'w-8 h-8 rounded-4 border-1 border-accent bg-panel shadow-sm' }),
      ] : [
        h('view', {
          class: 'row items-center gap-6 px-10 h-26 rounded-7 bg-panel border-1 border-accent shadow-md',
        }, [
          h(UiIcon, { name: DOCK_ZONE_ICONS[p.zone], size: 13, class: 'text-accent' }),
          h('text', { class: 'text-12 bold text-accent' }, hint),
        ]),
      ]);
    };
  },
});

interface ActiveDockDrag {
  readonly panelId: string;
  readonly sourceGroupId: string;
  readonly sourceCount: number;
  readonly targetGroupId: string | null;
  readonly zone: DockZone | null;
  readonly targetWidth: number;
  readonly targetHeight: number;
}

export const DockArea = /* @__PURE__ */ defineComponent({
  name: 'DockArea',
  props: {
    layout: { type: Object as PropType<DockNode>, required: true },
    panels: { type: Array as PropType<readonly DockPanelItem[]>, required: true },
    zoomedPanelId: { type: String as PropType<string | null>, default: undefined },
    minPaneSize: { type: Number, default: 140 },
    closable: { type: Boolean, default: true },
    zoomable: { type: Boolean, default: true },
    ariaLabel: { type: String, default: '可停靠分屏工作区' },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: {
    'update:layout': (_layout: DockNode) => true,
    'update:zoomedPanelId': (_panelId: string | null) => true,
    'panel-activate': (_panelId: string, _groupId: string) => true,
    'panel-close': (_panelId: string) => true,
    'dock-drop': (_payload: DockDropPayload) => true,
  },
  slots: Object as SlotsType<{
    panel?: { panel: DockPanelItem; groupId: string; active: boolean; zoomed: boolean };
    tabExtra?: { group: DockTabsNode };
  }>,
  setup(p, { emit, slots }) {
    ensureUiTokens();
    const innerZoom = shallowRef<string | null>(null);
    const dragState = shallowRef<ActiveDockDrag | null>(null);
    const groupHandles = new Map<string, NodeHandle>();
    let cachedRects = new Map<string, NodeRect>();
    let dragEpoch = 0;
    let measuring = false;
    let pendingMove: DragEvent | null = null;
    let pendingCommit: boolean | null = null;

    const panelMap = computed(() => {
      const m = new Map<string, DockPanelItem>();
      for (const item of p.panels) m.set(item.id, item);
      return m;
    });

    const curZoom = computed(() => (p.zoomedPanelId !== undefined ? p.zoomedPanelId : innerZoom.value));

    function setZoom(next: string | null) {
      if (p.zoomedPanelId === undefined) innerZoom.value = next;
      emit('update:zoomedPanelId', next);
    }

    function activateTab(group: DockTabsNode, panelId: string) {
      if (group.activeId !== panelId) {
        emit('update:layout', dockActivatePanel(p.layout, group.id, panelId));
      }
      emit('panel-activate', panelId, group.id);
    }

    function closeTab(panelId: string) {
      if (curZoom.value === panelId) setZoom(null);
      const next = dockClosePanel(p.layout, panelId);
      if (next) emit('update:layout', next);
      emit('panel-close', panelId);
    }

    async function beginTabDrag(group: DockTabsNode, panelId: string) {
      const myEpoch = ++dragEpoch;
      measuring = true;
      pendingMove = null;
      pendingCommit = null;
      dragState.value = {
        panelId,
        sourceGroupId: group.id,
        sourceCount: group.panelIds.length,
        targetGroupId: null,
        zone: null,
        targetWidth: 0,
        targetHeight: 0,
      };
      const entries = [...groupHandles.entries()];
      const measured = await Promise.all(entries.map(async ([gid, hdl]) => [gid, await hdl.measure()] as const));
      if (myEpoch !== dragEpoch) return;
      measuring = false;
      const nextMap = new Map<string, NodeRect>();
      for (const [gid, r] of measured) {
        if (r && r.width > 0 && r.height > 0) nextMap.set(gid, r);
      }
      cachedRects = nextMap;
      if (pendingMove) {
        updateTabDrag(pendingMove);
        pendingMove = null;
      }
      if (pendingCommit !== null) {
        const commit = pendingCommit;
        pendingCommit = null;
        finishTabDrag(commit);
      }
    }

    function updateTabDrag(e: DragEvent) {
      const st = dragState.value;
      if (!st) return;
      if (measuring) {
        pendingMove = e;
        return;
      }
      let hitGroup: string | null = null;
      let hitZone: DockZone | null = null;
      let hitW = 0;
      let hitH = 0;
      for (const [gid, rect] of cachedRects) {
        const z = resolveDockDropZone(rect, e.x, e.y);
        if (!z) continue;
        // 单标签组往自身拖放或同组 center 拖放属于无操作，不显示高亮预览
        if (gid === st.sourceGroupId && (z === 'center' || st.sourceCount <= 1)) break;
        hitGroup = gid;
        hitZone = z;
        hitW = rect.width;
        hitH = rect.height;
        break;
      }
      if (st.targetGroupId !== hitGroup || st.zone !== hitZone) {
        dragState.value = {
          ...st,
          targetGroupId: hitGroup,
          zone: hitZone,
          targetWidth: hitW,
          targetHeight: hitH,
        };
      }
    }

    function finishTabDrag(commit: boolean) {
      if (measuring && dragState.value) {
        pendingCommit = commit;
        return;
      }
      dragEpoch++;
      measuring = false;
      pendingMove = null;
      pendingCommit = null;
      const st = dragState.value;
      dragState.value = null;
      cachedRects.clear();
      if (!commit || !st || !st.targetGroupId || !st.zone) return;
      const next = dockMovePanel(p.layout, st.panelId, st.targetGroupId, st.zone);
      if (next !== p.layout) {
        emit('update:layout', next);
        emit('dock-drop', {
          panelId: st.panelId,
          targetGroupId: st.targetGroupId,
          zone: st.zone,
        });
      }
    }

    function onTabDrag(group: DockTabsNode, panelId: string, e: DragEvent) {
      if (e.phase === 0) {
        void beginTabDrag(group, panelId);
        return;
      }
      if (e.phase === 1) {
        updateTabDrag(e);
        return;
      }
      finishTabDrag(e.phase === 2);
    }

    function renderTabsGroup(group: DockTabsNode, zoomed: boolean): VNodeChild {
      const items = group.panelIds
        .map(id => panelMap.value.get(id))
        .filter((x): x is DockPanelItem => Boolean(x));
      const activeItem = items.find(it => it.id === group.activeId) ?? items[0] ?? null;
      const st = dragState.value;
      const showOverlay = !zoomed && st?.targetGroupId === group.id && st.zone !== null;

      return h('view', {
        key: group.id,
        ref: (el: unknown) => {
          if (el && typeof (el as NodeHandle).measure === 'function') groupHandles.set(group.id, el as NodeHandle);
          else groupHandles.delete(group.id);
        },
        class: 'col grow bg-surface border-1 border-line rounded-6',
      }, [
        // 顶部标签栏
        h('view', { class: 'row items-center justify-between px-6 h-30 bg-panel border-b gap-4' }, [
          h('view', { class: 'row items-center gap-4 grow' },
            items.map(it => {
              const isAct = activeItem?.id === it.id;
              const isDragging = st?.panelId === it.id;
              const canClose = it.closable ?? p.closable;
              return h('view', {
                key: it.id,
                role: 'button',
                ariaLabel: it.title,
                draggable: !zoomed,
                hoverClass: isAct ? undefined : 'bg-control text-text',
                activeClass: 'bg-select',
                class: `row items-center gap-5 px-8 h-24 rounded-5 ${
                  isDragging
                    ? 'bg-select border-1 border-accent text-accent'
                    : isAct
                      ? 'bg-surface border-1 border-line bold text-text'
                      : 'text-muted'
                }`,
                onClick: () => activateTab(group, it.id),
                onDrag: zoomed ? undefined : (e: DragEvent) => onTabDrag(group, it.id, e),
              }, [
                it.icon ? h(UiIcon, { name: it.icon, size: 12, class: isAct ? 'text-accent' : 'text-muted' }) : null,
                h('text', { class: `text-12 ${isAct ? 'bold text-text' : 'text-muted'} ellipsis max-w-150` }, it.title),
                it.badge ? h(Badge, { label: it.badge, tone: isAct ? 'accent' : 'neutral' }) : null,
                canClose
                  ? h('view', {
                      role: 'button',
                      ariaLabel: `关闭 ${it.title}`,
                      hoverClass: 'bg-control',
                      activeClass: 'bg-dangerBg',
                      class: 'row items-center justify-center w-15 h-15 rounded-3',
                      onClick: (e: ClickEvent) => {
                        e.stopPropagation();
                        closeTab(it.id);
                      },
                    }, [h(UiIcon, { name: 'close', size: 10, class: 'text-muted' })])
                  : null,
              ]);
            }),
          ),
          h('view', { class: 'row items-center gap-4' }, [
            slots.tabExtra?.({ group }),
            p.zoomable && activeItem
              ? h('view', {
                  role: 'button',
                  ariaLabel: zoomed ? '还原分屏' : '最大化面板',
                  hoverClass: 'bg-control',
                  activeClass: 'bg-select',
                  class: 'row items-center justify-center w-22 h-22 rounded-4',
                  onClick: (e: ClickEvent) => {
                    e.stopPropagation();
                    setZoom(zoomed ? null : activeItem.id);
                  },
                }, [
                  h(UiIcon, {
                    name: zoomed ? 'minimize' : 'maximize',
                    size: 12,
                    class: zoomed ? 'text-accent' : 'text-muted',
                  }),
                ])
              : null,
          ]),
        ]),

        // 内容承载区 + 五向拖拽停靠实时高亮浮层
        h('view', { class: 'col grow' }, [
          activeItem
            ? (slots.panel?.({ panel: activeItem, groupId: group.id, active: true, zoomed }) ??
              h('view', { class: 'col grow items-center justify-center p-16' }, [
                h('text', { class: 'text-12 text-muted' }, activeItem.title),
              ]))
            : h(Empty, { icon: 'layers', title: '空窗格组' }),
          showOverlay
            ? h(DockDropOverlay, {
                zone: st!.zone,
                width: st!.targetWidth,
                height: st!.targetHeight - 30,
              })
            : null,
        ]),
      ]);
    }

    function renderNode(node: DockNode): VNodeChild {
      if (node.kind === 'tabs') return renderTabsGroup(node, false);
      return h(Split, {
        key: node.id,
        direction: node.direction,
        size: node.ratio,
        min: p.minPaneSize,
        minSecond: p.minPaneSize,
        barSize: 4,
        class: 'grow',
        'onUpdate:size': (ratio: number) => {
          emit('update:layout', dockUpdateRatio(p.layout, node.id, ratio));
        },
      }, {
        first: () => renderNode(node.first),
        second: () => renderNode(node.second),
      });
    }

    return () => {
      ensureUiTokens();
      const zId = curZoom.value;
      if (zId) {
        const zGroup = dockFindGroupByPanel(p.layout, zId);
        if (zGroup) {
          return h('view', {
            ariaLabel: p.ariaLabel,
            class: `col grow ${p.class ?? ''}`,
            style: p.style,
          }, [renderTabsGroup({ ...zGroup, activeId: zId }, true)]);
        }
      }
      return h('view', {
        ariaLabel: p.ariaLabel,
        class: `col grow ${p.class ?? ''}`,
        style: p.style,
      }, [renderNode(p.layout)]);
    };
  },
});
