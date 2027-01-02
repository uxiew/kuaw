// 把 kuav 编出来的挂载函数包成 Vue 组件，这样普通的 .vue 页面里能直接用。sync.mjs 会把它拷进产物目录，要改到 kuaw 仓库里改。
// 每包一个要多一个 Vue 实例和一层节点，所以包整块（一个列表、一张表），别在 Vue 的 v-for 里逐行包：那样比直接写 .vue 还慢。
// kuav 组件里面再用 kuav 组件不走这里，没有这份开销。
import { defineComponent, h, onBeforeUnmount, onMounted, ref, type DefineComponent } from 'vue';
import { alloc, allocBlueprintId, batch, onThemeChange, release, themeColor } from '@kuaw/runtime';

type Props = Record<string, unknown>;
interface Cell { value: unknown }
/** sync.mjs 产物里的 runtime.mjs */
export interface KuavRuntime {
  shallowRef(v: unknown): Cell;
  connectKuawRuntimeBridge(b: unknown): void;
  retheme(): void;
}
export type KuavMount = (props: Props, parent: number, anchor: number, slots: object) => { dispose(): void };

const camel = (k: string) => (k.startsWith('onUpdate:') ? k : k.replace(/-([a-z])/g, (_, c: string) => c.toUpperCase()));

const connected = new WeakSet<KuavRuntime>();
/** 接到 @kuaw/runtime 上，只会接一次，挂第一个组件时自动做；要在那之前换颜色才需要自己调。
 *  样式里的 var(--ui-line) 就是 kuaw 主题里的 line，深浅色跟着一起换 */
export function connectKuav(rt: KuavRuntime): void {
  if (connected.has(rt)) return;
  connected.add(rt);
  rt.connectKuawRuntimeBridge({ batch, alloc, release, allocBlueprintId, color: (v: string) => (v.startsWith('--ui-') ? themeColor(v.slice(5)) : undefined) });
  onThemeChange(() => rt.retheme());
}

export const kuavWrapper = (rt: KuavRuntime) => <P extends object>(mount: KuavMount, name: string): DefineComponent<P> => defineComponent({
  name,
  inheritAttrs: false,
  setup(_, { attrs }) {
    const host = ref<{ id?: number } | null>(null), cells = new Map<string, Cell>();
    let block: { dispose(): void } | null = null;
    const cell = (k: string) => cells.get(k) ?? cells.set(k, rt.shallowRef(undefined)).get(k)!;
    const sync = () => {
      const seen = new Set<string>();
      for (const raw of Object.keys(attrs)) {
        if (raw === 'class' || raw === 'style') continue;
        const k = camel(raw), c = cell(k);
        seen.add(k);
        if (!Object.is(c.value, attrs[raw])) c.value = attrs[raw];
      }
      for (const [k, c] of cells) if (!seen.has(k) && c.value !== undefined) c.value = undefined; // 父组件不再传了，回到默认值
    };
    const props = new Proxy({} as Props, { get: (_t, k) => (typeof k === 'string' ? cell(k).value : undefined) });
    onMounted(() => {
      connectKuav(rt);
      block = mount(props, host.value?.id || 1, 0, {});
    });
    onBeforeUnmount(() => { block?.dispose(); block = null; });
    return () => { sync(); return h('view', { ref: host, class: attrs.class ?? 'col', style: attrs.style }); };
  },
}) as unknown as DefineComponent<P>;
