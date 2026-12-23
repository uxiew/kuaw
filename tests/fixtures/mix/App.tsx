// .tsx 做外壳，里面放 .vue，.vue 里再放 .tsx：共享 provide/inject、Pinia、v-model
import { defineComponent, KeepAlive, provide, ref, shallowRef } from 'vue';
import { Button, defineTheme, Input, setTheme, Text, View, VirtualList, VirtualTable, type VirtualTableHandle } from '@kuaw/vue';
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
  provide('theme', theme);
  testHooks[1] = v => { n.value = v; };
  testHooks[2] = v => { on.value = !!v; };
  testHooks[3] = (_, s) => { list.value = s ? s.split(',') : []; };
  testHooks[4] = (_, s) => { page.value = s; };
  testHooks[5] = v => { theme.value = v ? '深' : '浅'; setTheme(v ? 'dark' : 'light'); };
  testHooks[7] = v => { hue.value = v; };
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
  const grid = () => <VirtualTable key="t" ref={table} columns={[{ key: 'name', width: 200 }, { text: (r: Row) => `值 ${r.n}`, cellClass: (r: Row) => (r.n < 0 ? 'text-bad' : undefined) }]} rowHeight={20} selected={2} onRowClick={(i: number, r: Row) => { said.value = `${i}:${r.name}`; }} />;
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
    // 1000 个内容不同的样式，一半的颜色跟主题走
    styles: () => <View class="bg-surface">{Array.from({ length: 1000 }, (_, i) => <Text key={i} class={i % 2 ? 'text-muted' : undefined} style={{ width: 200 + i, height: 16, ...(i % 2 ? {} : { color: '#336699' as const }) }}>第 {i} 个</Text>)}</View>,
    // 每帧一个新样式，模拟拖动：编号必须能回收
    drag: () => <View><Text class="h-16" style={{ width: 100 + hue.value }}>拖 {hue.value}</Text><Text>编号 {styleStats().total}</Text></View>,
    show: () => <Show />,
  };
  return () => <View class="col grow p-8 gap-6 bg-surface">{pages[page.value]?.()}</View>;
});
