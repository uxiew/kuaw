<script setup lang="ts">
import Tag from './Tag.vue'
defineOptions({ name: 'List' })
interface Row { id: number; name: string; hot: boolean; tags: string[] }
const props = withDefaults(defineProps<{ rows?: Row[] }>(), { rows: () => [] })
const emit = defineEmits<{ pick: [row: Row] }>()
</script>
<template>
  <View class="list">
    <View v-for="a in props.rows" :key="a.id" class="row" :class="{ 'row--hot': a.hot }" role="button" :aria-label="`打开${a.name}`" @press="emit('pick', a)">
      <View class="dot" aria-hidden="true"><Text class="sub">装饰</Text></View>
      <Text class="name">{{ a.name }}</Text>
      <Tag v-for="t in a.tags" :key="t" :label="t" :hot="a.hot" />
    </View>
    <View class="foot" role="button" aria-label="到底了" @press="emit('pick', props.rows[0]!)"><Text class="sub">共 {{ props.rows.length }} 行</Text></View>
  </View>
</template>
<style scoped>
.list { display: flex; flex-direction: column; }
.row { display: flex; flex-direction: row; align-items: center; gap: 8px; padding: 10px 0; border-bottom: 1px solid var(--ui-line, #e2e8f0); }
.row--hot { background-color: var(--ui-panel, #ffffff); }
.row:active { background-color: var(--ui-control, #f1f5f9); }
.dot { display: flex; }
.name { font-size: 15px; font-weight: 700; color: var(--ui-text, #0f172a); flex-grow: 1; width: 1px; text-overflow: ellipsis; overflow: hidden; white-space: nowrap; }
.sub { font-size: 12px; color: var(--ui-muted, #64748b); }
.foot { display: flex; flex-direction: column; padding: 6px 0; }
.foot:active { background-color: var(--ui-select, #dbeafe); }
</style>
