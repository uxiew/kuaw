// 递归二分分屏树渲染器（<SplitTree>）：支持任意深度水平/垂直分屏嵌套、分隔条实时拖拽与单窗格最大化（Zoom）。
import { defineComponent, ref, type VNodeChild } from 'vue';
import { Split, View, type NodeHandle } from '@kuaw/vue';
import type { LayoutNode } from './layout.ts';
import type { NexStore } from './store.ts';
import { TerminalPane } from './TerminalPane.tsx';

const SplitBranch = defineComponent({
  name: 'SplitBranch',
  props: {
    node: { type: Object as () => LayoutNode, required: true },
    store: { type: Object as () => NexStore, required: true },
  },
  setup(p) {
    const boxRef = ref<NodeHandle | null>(null);

    return (): VNodeChild => {
      const n = p.node;
      if (n.kind === 'leaf') {
        return <TerminalPane key={`pane-${n.paneId}`} paneId={n.paneId} store={p.store} />;
      }
      const defaultPx = n.direction === 'horizontal'
        ? Math.round(480 * n.ratio * 2)
        : Math.round(320 * n.ratio * 2);
      return (
        <View ref={boxRef as any} key={n.id} class="col grow">
          <Split
            direction={n.direction}
            size={Math.max(160, defaultPx)}
            min={140}
            minSecond={140}
            class="grow"
            onUpdate:size={async (px: number) => {
              const rect = await boxRef.value?.measure();
              const total = rect ? (n.direction === 'horizontal' ? rect.width : rect.height) : defaultPx * 2;
              p.store.onSplitResize(n.id, px, total);
            }}
          >
            {{
              first: () => <SplitBranch node={n.first} store={p.store} />,
              second: () => <SplitBranch node={n.second} store={p.store} />,
            }}
          </Split>
        </View>
      );
    };
  },
});

export const SplitTree = defineComponent({
  name: 'SplitTree',
  props: {
    store: { type: Object as () => NexStore, required: true },
  },
  setup(p) {
    return () => {
      const sess = p.store.activeSession.value;
      if (!sess) return <View class="col grow bg-surface" />;
      if (sess.zoomedPaneId) {
        return (
          <View class="col grow p-6 bg-surface">
            <TerminalPane
              key={`zoom-${sess.zoomedPaneId}`}
              paneId={sess.zoomedPaneId}
              store={p.store}
              zoomed
            />
          </View>
        );
      }
      return (
        <View class="col grow p-6 bg-surface">
          <SplitBranch node={sess.root} store={p.store} />
        </View>
      );
    };
  },
});
