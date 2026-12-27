// @kuaw/ui 虚拟化树形视图组件 <Tree>：
// - 基于层级树到可见扁平列表的投影，行数超过虚拟化阈值时自动切换 <VirtualList> 环形复用；
// - 完整支持展开/折叠、选中态、缩进引导线、图标、徽章、右键菜单与上下左右键盘漫游。
import {
  computed, defineComponent, h, shallowRef,
  type PropType, type SlotsType, type VNodeChild,
} from '@vue/runtime-core';
import type { StyleProps } from '@kuaw/runtime';
import { VirtualList, type ClickEvent, type ContextEvent, type KeyEvent } from '@kuaw/vue';
import { Badge } from './display.ts';
import { UiIcon, type UiIconName } from './icons.ts';

export interface TreeNode {
  readonly key: string;
  readonly label: string;
  readonly icon?: UiIconName;
  readonly badge?: string;
  readonly subtitle?: string;
  readonly disabled?: boolean;
  readonly isLeaf?: boolean;
  readonly children?: readonly TreeNode[];
}

export interface FlatTreeRow {
  readonly node: TreeNode;
  readonly depth: number;
  readonly hasChildren: boolean;
  readonly expanded: boolean;
}

export function flattenTreeNodes(
  nodes: readonly TreeNode[],
  expandedSet: ReadonlySet<string>,
  depth = 0,
  out: FlatTreeRow[] = [],
): FlatTreeRow[] {
  for (let i = 0; i < nodes.length; i++) {
    const node = nodes[i]!;
    const hasChildren = !node.isLeaf && Array.isArray(node.children) && node.children.length > 0;
    const expanded = hasChildren && expandedSet.has(node.key);
    out.push({ node, depth, hasChildren, expanded });
    if (expanded && node.children) {
      flattenTreeNodes(node.children, expandedSet, depth + 1, out);
    }
  }
  return out;
}

export const Tree = /* @__PURE__ */ defineComponent({
  name: 'Tree',
  props: {
    nodes: { type: Array as PropType<readonly TreeNode[]>, required: true },
    modelValue: { type: String, default: '' },
    expandedKeys: { type: Array as PropType<readonly string[]>, default: undefined },
    defaultExpandedKeys: { type: Array as PropType<readonly string[]>, default: () => [] },
    rowHeight: { type: Number, default: 28 },
    indent: { type: Number, default: 14 },
    virtualThreshold: { type: Number, default: 80 },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: ['update:modelValue', 'update:expandedKeys', 'select', 'toggle', 'nodeContextmenu'],
  slots: Object as SlotsType<{
    trailing?: { node: TreeNode; selected: boolean };
  }>,
  setup(p, { emit, slots }) {
    const innerExpanded = shallowRef<string[]>([...p.defaultExpandedKeys]);
    const expSet = computed(() =>
      new Set(p.expandedKeys !== undefined ? p.expandedKeys : innerExpanded.value),
    );
    const flat = computed(() => flattenTreeNodes(p.nodes, expSet.value));

    const setExpanded = (nextSet: Set<string>, toggled?: TreeNode) => {
      const arr = [...nextSet];
      if (p.expandedKeys === undefined) innerExpanded.value = arr;
      emit('update:expandedKeys', arr);
      if (toggled) emit('toggle', toggled, nextSet.has(toggled.key));
    };

    const toggleNode = (node: TreeNode) => {
      const next = new Set(expSet.value);
      if (next.has(node.key)) next.delete(node.key);
      else next.add(node.key);
      setExpanded(next, node);
    };

    const selectNode = (node: TreeNode) => {
      if (node.disabled) return;
      emit('update:modelValue', node.key);
      emit('select', node);
    };

    const onKeyNav = (key: string, row: FlatTreeRow) => {
      const list = flat.value;
      const idx = list.findIndex(r => r.node.key === row.node.key);
      if (idx < 0) return;
      if (key === 'ArrowDown') {
        for (let i = idx + 1; i < list.length; i++) {
          if (!list[i]!.node.disabled) { selectNode(list[i]!.node); break; }
        }
      } else if (key === 'ArrowUp') {
        for (let i = idx - 1; i >= 0; i--) {
          if (!list[i]!.node.disabled) { selectNode(list[i]!.node); break; }
        }
      } else if (key === 'ArrowRight') {
        if (row.hasChildren && !row.expanded) toggleNode(row.node);
        else if (row.expanded && list[idx + 1]) selectNode(list[idx + 1]!.node);
      } else if (key === 'ArrowLeft') {
        if (row.hasChildren && row.expanded) toggleNode(row.node);
      } else if (key === 'Enter') {
        if (row.hasChildren) toggleNode(row.node);
        selectNode(row.node);
      }
    };

    const renderRow = (row: FlatTreeRow): VNodeChild => {
      const { node, depth, hasChildren, expanded } = row;
      const selected = node.key === p.modelValue;
      const defaultIcon: UiIconName = hasChildren ? (expanded ? 'folderOpen' : 'folder') : 'file';
      return h('view', {
        key: node.key,
        role: 'button',
        ariaLabel: node.label,
        class: `row items-center justify-between pr-8 h-${p.rowHeight} rounded-5 grow ${node.disabled ? 'text-muted' : selected ? 'bg-select' : ''}`,
        style: { paddingLeft: 6 + depth * p.indent },
        hoverClass: node.disabled || selected ? undefined : 'bg-control',
        onClick: (e: ClickEvent) => {
          e.stopPropagation();
          if (hasChildren) toggleNode(node);
          selectNode(node);
        },
        onContextmenu: (e: ContextEvent) => {
          e.stopPropagation();
          emit('nodeContextmenu', node, e);
        },
        onKeydown: (e: KeyEvent) => {
          if (['ArrowUp', 'ArrowDown', 'ArrowLeft', 'ArrowRight', 'Enter'].includes(e.key)) {
            e.stopPropagation();
            onKeyNav(e.key, row);
          }
        },
      }, [
        h('view', { class: 'row items-center gap-6 grow' }, [
          hasChildren
            ? h(UiIcon, { name: expanded ? 'chevronDown' : 'chevronRight', size: 12, class: 'text-muted' })
            : h('view', { class: 'w-12 h-12' }),
          h(UiIcon, {
            name: node.icon ?? defaultIcon,
            size: 13,
            class: selected ? 'text-accent' : 'text-muted',
          }),
          h('text', {
            class: `text-12 ${selected ? 'bold text-accent' : node.disabled ? 'text-muted' : 'text-text'} ellipsis grow`,
          }, node.label),
          node.subtitle ? h('text', { class: 'text-11 mono text-muted' }, node.subtitle) : null,
        ]),
        h('view', { class: 'row items-center gap-4' }, [
          node.badge ? h(Badge, { label: node.badge, tone: selected ? 'accent' : 'neutral' }) : null,
          slots.trailing?.({ node, selected }),
        ]),
      ]);
    };

    return () => {
      const rows = flat.value;
      if (rows.length >= p.virtualThreshold) {
        return h('view', { class: `col grow ${p.class ?? ''}`, style: p.style }, [
          h(VirtualList, {
            items: rows,
            rowHeight: p.rowHeight,
          }, {
            default: ({ item }: { item: FlatTreeRow }) => renderRow(item),
          }),
        ]);
      }
      return h('scroll', {
        class: `col gap-1 p-4 ${p.class ?? ''}`,
        style: p.style,
      }, rows.map(renderRow));
    };
  },
});
