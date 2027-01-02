<script setup lang="ts">
defineOptions({ name: 'KList' })
interface Row { id: number; title: string; sub: string; tag: string; on: boolean; letter: string }
const props = withDefaults(defineProps<{ rows?: Row[] }>(), { rows: () => [] })
</script>
<template>
  <View class="k-list">
  <View v-for="it in props.rows" :key="it.id" class="k-row">
    <View class="k-icon"><Text class="k-letter">{{ it.letter }}</Text></View>
    <View class="k-main"><Text class="k-title">{{ it.title }}</Text><Text class="k-sub">{{ it.sub }}</Text></View>
    <View class="k-tag" :class="{ 'k-tag--on': it.on }"><Text class="k-tag-text">{{ it.tag }}</Text></View>
  </View>
  </View>
</template>
<style scoped>
.k-list { display: flex; flex-direction: column; }
.k-row { display: flex; flex-direction: row; align-items: center; gap: 12px; height: 64px; padding: 0 12px; }
.k-icon { display: flex; flex-direction: row; align-items: center; justify-content: center; width: 42px; height: 42px; border-radius: 11px; background-color: #2f7d5b; }
.k-letter { font-size: 18px; font-weight: 700; color: #ffffff; }
.k-main { display: flex; flex-direction: column; gap: 3px; flex-grow: 1; }
.k-title { font-size: 15px; font-weight: 700; color: #0f172a; }
.k-sub { font-size: 12px; color: #64748b; }
.k-tag { display: flex; flex-direction: row; align-items: center; padding: 0 8px; height: 20px; border-radius: 10px; border: 1px solid #d8dfe8; background-color: #f1f5f9; }
.k-tag--on { background-color: #dbeafe; border-color: #2563eb; }
.k-tag-text { font-size: 11px; font-weight: 700; color: #0f172a; }
</style>
