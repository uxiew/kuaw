<script setup lang="ts">
defineOptions({ name: 'Tag' })
const props = withDefaults(defineProps<{ label?: string; hot?: boolean }>(), { label: '', hot: false })
</script>
<template><View class="tag" :class="{ 'tag--hot': props.hot }"><Text class="tag-text">{{ props.label }}</Text></View></template>
<style scoped>
.tag { display: flex; flex-direction: row; align-items: center; padding: 0 6px; height: 20px; border-radius: 10px; border: 1px solid var(--ui-line, #e2e8f0); background-color: var(--ui-control, #f1f5f9); }
.tag--hot { background-color: var(--ui-select, #dbeafe); border-color: var(--ui-accent, #2563eb); }
.tag-text { font-size: 11px; font-weight: 700; color: var(--ui-text, #0f172a); }
</style>
