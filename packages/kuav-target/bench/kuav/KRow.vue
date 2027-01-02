<script setup lang="ts">
defineOptions({ name: 'KRow' })
const props = withDefaults(defineProps<{ title?: string; sub?: string; tag?: string; on?: boolean; letter?: string }>(), { title: '', sub: '', tag: '', on: false, letter: '' })
</script>
<template>
  <View class="k-row">
    <View class="k-icon"><Text class="k-letter">{{ props.letter }}</Text></View>
    <View class="k-main"><Text class="k-title">{{ props.title }}</Text><Text class="k-sub">{{ props.sub }}</Text></View>
    <View class="k-tag" :class="{ 'k-tag--on': props.on }"><Text class="k-tag-text">{{ props.tag }}</Text></View>
  </View>
</template>
<style scoped>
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
