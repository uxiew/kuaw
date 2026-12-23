// .tsx 做外壳，里面放 .vue，.vue 里再放 .tsx：共享 provide/inject、Pinia、v-model，以及 M2 全套桌面交互原语
import { defineComponent, KeepAlive, provide, ref, shallowRef } from 'vue';
import { Button, defineTheme, Input, ScrollView, setTheme, Split, Text, View, VirtualList, VirtualTable, type VirtualTableHandle } from '@kuaw/vue';
import { testHooks } from '../../../packages/vue/src/renderer.ts';
import { styleStats } from '../../../packages/runtime/src/index.ts';
import Panel from './Panel.vue';
import Show from './Show.vue';

let once = false;
const setThemeOnce = () => { if (!once) { once = true; defineTheme('light', { bad: '#cc0000' }); } };
export default defineComponent(() => {
  setThemeOnce();
  const n = ref(0), on = ref(false), list = ref<string[]>([]), page = ref(''), said = ref(''), theme = ref('浅');
  const a = ref(''), b = ref(''), upper = ref(''), hue = ref(0);
  const splitW = ref(240), scrollPos = ref(0), hovers = ref(0), leaves = ref(0), ctxLog = ref('');
  const pwd = ref('秘a1'), memo = ref('首行\n次行'), showPwd = ref(false);
  provide('theme', theme);
  testHooks[1] = v => { n.value = v; };
  testHooks[2] = v => { on.value = !!v; };
  testHooks[3] = (_, s) => { list.value = s ? s.split(',') : []; };
  testHooks[4] = (_, s) => { page.value = s; };
  testHooks[5] = v => { theme.value = v ? '深' : '浅'; setTheme(v ? 'dark' : 'light'); };
  testHooks[7] = v => { hue.value = v; };
  testHooks[8] = v => { splitW.value = v; };
  testHooks[9] = v => { showPwd.value = !!v; };
  type Row = { name: string; n: number };
  const items = shallowRef(Array.from({ length: 5000 }, (_, i) => i)), table = ref<VirtualTableHandle<Row>>(), alive = ref(true), row = (i: number): Row => ({ name: `行 ${i}`, n: i });
  testHooks[6] = (v, s) => {
    const t = table.value!;
    if (s === 'append') t.appendRows(Array.from({ length: v }, (_, i) => row(t.length + i)));
    else if (s === 'update') t.updateRows(v, [{ name: `改过 ${v}`, n: -1 }]);
    else if (s === 'scroll') t.scrollTo(v);
    else if (s === 'set') t.setRows(Array.from({ length: v }, (_, i) => row(i * 2)));
    else if (s === 'alive') alive.value = !!v;
    else items.value = items.value.slice(0, v);
  };
  const grid = () => (
    <VirtualTable
      key="t" ref={table}
      columns={[{ key: 'name', width: 200 }, { text: (r: Row) => `值 ${r.n}`, cellClass: (r: Row) => (r.n < 0 ? 'text-bad' : undefined) }]}
      rowHeight={20} selected={2}
      onRowClick={(i: number, r: Row) => { said.value = `${i}:${r.name}`; }}
      onRowContext={(i: number, r: Row) => { said.value = `右键${i}:${r.name}`; }}
    />
  );
  const pages: Record<string, () => any> = {
    vlist: () => <View class="grow"><Text>共 {items.value.length} 说 {said.value}</Text><VirtualList items={items.value} rowHeight={24}>{{ default: ({ item, index }: { item: number; index: number }) => <Button onClick={() => { said.value = `点 ${index}`; }}>第 {item} 项</Button> }}</VirtualList></View>,
    vtable: () => <View class="grow"><Text>说 {said.value}</Text><KeepAlive>{alive.value ? grid() : <Text key="x">收起来了</Text>}</KeepAlive></View>,
    text: () => (
      <View>
        <Text>共 {n.value} 条</Text>
        <Text>前{on.value && <>中{n.value}</>}后</Text>
        <Text>[{list.value.map(x => <>{x};</>)}]</Text>
        <Button>暂停 ({n.value})</Button>
      </View>
    ),
    mix: () => (
      <Panel title="tsx 里的 vue" modelValue={a.value} onUpdate:modelValue={(v: string) => { a.value = v; }} onPoke={(s: string) => { said.value = s; }}>
        {{ foot: ({ n: k }: { n: number }) => <Text>插槽 {k} 说 {said.value} 值 {a.value}</Text> }}
      </Panel>
    ),
    model: () => <View><Input class="w-200" modelValue={b.value} onUpdate:modelValue={v => { b.value = v; }} /><Text>收到 {b.value}</Text></View>,
    upper: () => <View><Input class="w-200" value={upper.value} onInput={v => { upper.value = v.toUpperCase(); }} /><Text>值 {upper.value}</Text></View>,
    styles: () => <View class="bg-surface">{Array.from({ length: 1000 }, (_, i) => <Text key={i} class={i % 2 ? 'text-muted' : undefined} style={{ width: 200 + i, height: 16, ...(i % 2 ? {} : { color: '#336699' as const }) }}>第 {i} 个</Text>)}</View>,
    drag: () => <View><Text class="h-16" style={{ width: 100 + hue.value }}>拖 {hue.value}</Text><Text>编号 {styleStats().total}</Text></View>,
    show: () => <Show />,
    m2: () => (
      <View class="col grow gap-6">
        <Text>分栏 {Math.round(splitW.value)} 滚 {Math.round(scrollPos.value)} 进 {hovers.value} 出 {leaves.value} 右 {ctxLog.value}</Text>
        <Split size={splitW.value} onUpdate:size={v => { splitW.value = v; }} min={150} minSecond={180} class="grow">
          <View
            class="col gap-6 p-8 bg-panel"
            onContextmenu={() => { ctxLog.value = '外层'; }}
          >
            <Input placeholder="空白占位语" value={b.value} onInput={v => { b.value = v; }} class="h-28" />
            <Input password={!showPwd.value} placeholder="密码占位语" value={pwd.value} onInput={v => { pwd.value = v; }} class="h-28" />
            <Input multiline placeholder="多行占位语" value={memo.value} onInput={v => { memo.value = v; }} class="h-72" />
            <Text>密值 {pwd.value} 行数 {memo.value.split('\n').length}</Text>
            <View
              class="col p-8 rounded-4 bg-surface border-1 border-line"
              hoverClass="bg-accent text-#ffffff"
              onMouseenter={() => { hovers.value++; }}
              onMouseleave={() => { leaves.value++; }}
              onContextmenu={e => { e.stopPropagation(); ctxLog.value = `内层(${Math.round(e.x)},${Math.round(e.y)})`; }}
            >
              <Text>悬停卡片标题</Text>
              <Text>悬停卡片副文</Text>
            </View>
          </View>
          <ScrollView class="col grow p-8 gap-6 border-1 border-line bg-panel" onScroll={y => { scrollPos.value = y; }}>
            {Array.from({ length: 30 }, (_, i) => (
              <View key={i} class="row items-center h-28 px-8 rounded-4 bg-surface" hoverClass="bg-control">
                <Text>滚动段落 {i}</Text>
              </View>
            ))}
          </ScrollView>
        </Split>
      </View>
    ),
  };
  return () => <View class="col grow p-8 gap-6 bg-surface">{pages[page.value]?.()}</View>;
});
