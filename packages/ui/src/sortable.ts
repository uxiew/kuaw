// <Sortable>：拖着换顺序的一排或一列。网页上现成的拖拽库都靠 DOM，这里用不了。
// 拖的时候只动画面：每一项都还在原来的位置上，只是挪开了画，松手才把新顺序交给业务。所以中途取消不用还原数据。
import {
  defineComponent, h, onBeforeUnmount, queuePostFlushCb, shallowRef, watch, type PropType, type VNode, type VNodeChild,
} from '@vue/runtime-core';
import { ease, resolveMotionTiming, type Easing, type NodeRect, type StyleProps } from '@kuaw/runtime';
import { useAnimate, type BaseProps, type DragEvent, type NodeHandle } from '@kuaw/vue';

export interface SortableProps<T = any> extends Pick<BaseProps, 'class' | 'style'> {
  items: readonly T[];
  /** 每一项的唯一标识，不能用下标：换了顺序下标就变了 */
  itemKey: (item: T) => string | number;
  /** row 横着排（标签页），col 竖着排（列表，默认） */
  direction?: 'row' | 'col';
  disabled?: boolean;
  /** 包着每一项的那层盒子的样式 */
  itemClass?: string;
  /** 松手后顺序变了才触发：把第 from 项挪到第 to 位，用 moveItem 就行。不改 items，它就回到原位 */
  onMove?: (from: number, to: number) => void;
  /** 拖拽移动或取消时的实时指针通知（可用于把标签拖出栏外投递至分屏停靠热区） */
  onItemDrag?: (item: T, event: DragEvent) => void;
  /** 松手时若外部停靠区消费了本次投放，返回 true 将跳过列表内部换序并平滑复位其余项 */
  onExternalDrop?: (item: T, event: DragEvent) => boolean;
}
export interface SortableSlot<T = any> { item: T; index: number; /** 正拖着这一项 */ dragging: boolean }

/** 把第 from 项挪到第 to 位，返回新数组 */
export function moveItem<T>(list: readonly T[], from: number, to: number): T[] {
  const out = [...list], [it] = out.splice(from, 1);
  if (from < list.length && from >= 0) out.splice(to, 0, it as T);
  return out;
}

type Key = string | number;
interface Shift { a: number; b: number; at: number; ms: number; easing: Easing }

const SortableImpl = /* @__PURE__ */ defineComponent({
  name: 'Sortable',
  props: {
    items: { type: Array as PropType<readonly any[]>, required: true },
    itemKey: { type: Function as PropType<(item: any) => Key>, required: true },
    direction: { type: String as PropType<'row' | 'col'>, default: 'col' },
    disabled: { type: Boolean, default: false },
    itemClass: { type: String, default: '' },
    onItemDrag: { type: Function as PropType<(item: any, event: DragEvent) => void>, default: undefined },
    onExternalDrop: { type: Function as PropType<(item: any, event: DragEvent) => boolean>, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: { move: (_from: number, _to: number) => true },
  setup(p, { attrs, emit, slots }) {
    const animate = useAnimate(), els = new Map<Key, NodeHandle>();
    const held = shallowRef<Key | null>(null), top = shallowRef<Key | null>(null); // top：画在最上面的那一项，落位动画播完才放下
    let turn = 0, from = -1, to = -1, d = 0, last: DragEvent | null = null;
    let nodes: NodeHandle[] = [], rects: NodeRect[] = [], shifts: Shift[] = [];

    const notifyDrag = (item: any, ev: DragEvent) => {
      const fn = p.onItemDrag ?? (attrs['on-item-drag'] as ((it: any, e: DragEvent) => void) | undefined);
      fn?.(item, ev);
    };
    const notifyExternalDrop = (item: any, ev: DragEvent): boolean => {
      const fn = p.onExternalDrop ?? (attrs['on-external-drop'] as ((it: any, e: DragEvent) => boolean) | undefined);
      return fn ? Boolean(fn(item, ev)) : false;
    };

    const head = (i: number) => { const r = rects[i]!; return p.direction === 'row' ? r.x : r.y; };
    const size = (i: number) => { const r = rects[i]!; return p.direction === 'row' ? r.width : r.height; };
    const tail = (i: number) => head(i) + size(i);
    const off = (v: number) => (p.direction === 'row' ? { x: v } : { y: v });
    const now = (s: Shift) => s.a + (s.b - s.a) * (s.ms > 0 ? ease(s.easing, (kuaw.now() - s.at) / 1e6 / s.ms) : 1);
    /** 第 i 项要让开多少 */
    const room = (i: number) => (i > from && i <= to ? head(from) - head(from + 1) : i < from && i >= to ? tail(from) - tail(from - 1) : 0);

    function place(e: DragEvent) {
      const n = rects.length - 1;
      d = Math.min(tail(n) - tail(from), Math.max(head(0) - head(from), p.direction === 'row' ? e.dx : e.dy));
      void animate(nodes[from], { from: off(d), to: off(d), duration: 0, hold: true, force: true });
      const curItem = p.items[from];
      if (curItem !== undefined) notifyDrag(curItem, e);
      let next = from; // 压过别人的一半就换位
      for (let i = 0; i < from; i++) if (head(from) + d < head(i) + size(i) / 2) { next = i; break; }
      for (let i = n; i > from; i--) if (tail(from) + d > head(i) + size(i) / 2) { next = i; break; }
      if (next === to) return;
      to = next;
      const { duration, easing } = resolveMotionTiming(140);
      for (let i = 0; i <= n; i++) {
        const b = room(i), s = shifts[i]!;
        if (i === from || s.b === b) continue;
        shifts[i] = { a: now(s), b, at: kuaw.now(), ms: duration, easing };
        void animate(nodes[i], { to: off(b), fromCurrent: true, duration, easing, hold: true });
      }
    }
    function reset() { turn++; held.value = null; last = null; from = to = -1; }
    /** 松手或取消。moved：交给业务的新顺序，它可能不收 */
    function settle(moved: boolean) {
      const curItem = from >= 0 ? p.items[from] : undefined;
      let externalConsumed = false;
      if (moved && last && curItem !== undefined) {
        externalConsumed = notifyExternalDrop(curItem, last);
      } else if (!moved && last && curItem !== undefined) {
        notifyDrag(curItem, last);
      }
      const effectiveMoved = moved && !externalConsumed;
      const me = turn + 1, key = held.value, was = nodes, a = from, b = effectiveMoved ? to : from;
      const goal = b > a ? tail(b) - tail(a) : b < a ? head(b) - head(a) : 0, at = shifts.map((s, i) => (i === a ? d : now(s))), rooms = shifts.map((_, i) => room(i));
      reset();
      if (b !== a) emit('move', a, b);
      // 等业务改完 items、节点换好位置再复位，和换位置在同一帧里。早一步或晚一步，画面都会闪回去一下
      queuePostFlushCb(() => {
        if (turn !== me) return;
        const took = b !== a && p.items.findIndex(it => p.itemKey(it) === key) === b, { duration, easing } = resolveMotionTiming(140);
        was.forEach((el, i) => {
          const rest = at[i]! - (took ? (i === a ? goal : rooms[i]!) : 0);
          if (Math.abs(rest) < 0.5) animate.cancel(el);
          else void animate(el, { from: off(rest), to: off(0), duration, easing }).then(() => { if (i === a && turn === me) top.value = null; });
          if (i === a && Math.abs(rest) < 0.5) top.value = null;
        });
      });
    }
    async function start(key: Key) {
      reset();
      const me = turn, i = p.items.findIndex(it => p.itemKey(it) === key), list = p.items.map(it => els.get(p.itemKey(it)));
      if (i < 0 || p.disabled || list.length < 2 || list.some(x => !x)) return;
      held.value = top.value = key;
      const got = await Promise.all((list as NodeHandle[]).map(x => x.measure()));
      if (turn !== me) return;
      if (got.some(r => !r)) { reset(); return; }
      nodes = list as NodeHandle[]; rects = got as NodeRect[]; from = to = i; d = 0;
      shifts = rects.map(() => ({ a: 0, b: 0, at: 0, ms: 0, easing: 'linear' as Easing }));
      const e = last as DragEvent | null; // 量尺寸的工夫鼠标可能又走了一段，甚至已经松手了
      if (e) onDrag(key, e);
    }
    function onDrag(key: Key, e: DragEvent) {
      if (e.phase === 0) {
        const idx = p.items.findIndex(it => p.itemKey(it) === key);
        if (idx >= 0 && p.items[idx] !== undefined) notifyDrag(p.items[idx], e);
        void start(key);
        return;
      }
      if (held.value !== key) return;
      last = e;
      if (from < 0) return;
      if (e.phase !== 3) place(e);
      if (e.phase !== 1) settle(e.phase === 2);
    }
    // 拖到一半，别处加了一项或关了一项：位置全变了，这次不算
    watch(() => p.items.map(it => p.itemKey(it)), (a, b) => {
      if (held.value === null || (a.length === b.length && a.every((k, i) => k === b[i]))) return;
      for (const el of nodes) animate.cancel(el);
      top.value = null;
      reset();
    });
    onBeforeUnmount(reset);

    return () => h('view', { class: [p.direction, p.class], style: p.style }, p.items.map((item, index) => {
      const key = p.itemKey(item);
      return h('view', {
        key, class: p.itemClass, style: top.value === key ? { zIndex: 1 } : undefined, draggable: !p.disabled,
        ref: (el: unknown) => { if (el) els.set(key, el as NodeHandle); else els.delete(key); },
        onDrag: p.disabled ? undefined : (e: DragEvent) => onDrag(key, e),
      }, slots.default?.({ item, index, dragging: held.value === key }));
    }));
  },
});

/** 拖着换顺序。按住移过 5 像素才算拖，里面的点击、右键、关闭按钮都照常用；按 Esc 取消 */
export const Sortable = SortableImpl as unknown as <T>(
  props: SortableProps<T> & { ref?: any },
) => VNode & { __ctx?: { props: SortableProps<T> & { ref?: any }; slots: { default?: (s: SortableSlot<T>) => VNodeChild } } };
