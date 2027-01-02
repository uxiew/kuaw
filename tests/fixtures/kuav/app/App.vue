<script setup lang="ts">
import { computed, ref } from 'vue';
import { setTheme, Text, useHotkey, View } from '@kuaw/vue';
import { kuavWrapper } from './gen/vue.ts';
import * as rt from './gen/runtime.mjs';
import { mountList } from './gen/index.mjs';

interface Row { id: number; name: string; hot: boolean; tags: string[] }
// 同一块界面，左边普通 .vue，右边 kuav，两边必须一模一样
const KuavList = kuavWrapper(rt)<{ rows: readonly Row[]; onPick?: (r: Row) => void }>(mountList, 'List');
const rows = ref<Row[]>([{ id: 1, name: '微信', hot: false, tags: ['主', '工作'] }, { id: 2, name: '一个名字特别特别长、放不下要省略的应用', hot: true, tags: ['主'] }, { id: 3, name: 'LINE', hot: false, tags: [] }]);
const shown = ref(0), log = ref(''), plain = computed(() => rows.value.map(r => ({ ...r })));
const pick = (r: Row) => { log.value = `点了${r.name}，${plain.value.includes(r) ? '是原来那个对象' : '不是原来那个对象'}`; };
let dark = false;
useHotkey('F1', () => { shown.value = (shown.value + 1) % 3; });
useHotkey('F2', () => { dark = !dark; setTheme(dark ? 'dark' : 'light'); });
useHotkey('F3', () => { rows.value = [{ id: 4, name: '新来的', hot: true, tags: ['私密'] }, ...rows.value.slice(1).reverse().map(r => ({ ...r, name: `${r.name}改`, hot: !r.hot }))]; });
</script>
<template>
  <View class="col p-10 gap-8 grow bg-surface">
    <Text>{{ `LOG ${log}` }}</Text>
    <View v-if="shown === 1" class="col">
      <View class="col">
        <View v-for="a in plain" :key="a.id" :class="`row items-center gap-8 py-10 border-b-1 border-line ${a.hot ? 'bg-panel' : ''}`" active-class="bg-control" role="button" :aria-label="`打开${a.name}`" @click="pick(a)">
          <View class="col" aria-hidden="true"><Text class="text-12 text-muted">装饰</Text></View>
          <Text class="text-15 bold text-text grow ellipsis" :style="{ width: 1 }">{{ a.name }}</Text>
          <View v-for="t in a.tags" :key="t" :class="`row items-center px-6 h-20 rounded-10 border-1 ${a.hot ? 'bg-select border-accent' : 'bg-control border-line'}`"><Text class="text-11 bold text-text">{{ t }}</Text></View>
        </View>
        <View class="col py-6" active-class="bg-select" role="button" aria-label="到底了" @click="pick(plain[0]!)"><Text class="text-12 text-muted">共 {{ plain.length }} 行</Text></View>
      </View>
    </View>
    <KuavList v-if="shown === 2" :rows="plain" @pick="pick" />
  </View>
</template>
