// <VirtualList> 插槽型环形复用虚拟列表组件。
import {
  computed, defineComponent, h, shallowRef,
  type PropType, type SlotsType,
} from '@vue/runtime-core';

export const VirtualList = defineComponent({
  name: 'VirtualList',
  props: {
    items: { type: Array as PropType<readonly any[]>, required: true },
    rowHeight: { type: Number, required: true },
    overscan: { type: Number, default: 8 },
  },
  slots: Object as SlotsType<{ default: { item: any; index: number } }>,
  setup(p, { slots }) {
    const first = shallowRef(0), count = shallowRef(0);
    const n = computed(() => Math.min(count.value + p.overscan * 2, p.items.length));
    const top = computed(() => Math.max(0, Math.min(first.value - p.overscan, p.items.length - n.value)));
    const range = (a: number, c: number) => { first.value = a; count.value = c; };
    return () => {
      const rows = [], m = n.value, t = top.value;
      for (let s = 0; s < m; s++) {
        const index = t + (((s - t) % m) + m) % m;
        rows.push(h('view', { key: s, class: `row items-center h-${p.rowHeight}`, index }, slots.default?.({ item: p.items[index], index })));
      }
      return h('vlist', { class: 'grow', total: p.items.length, row: p.rowHeight, onRange: range }, rows);
    };
  },
});
