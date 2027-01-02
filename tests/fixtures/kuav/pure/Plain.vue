<script setup lang="ts">
defineOptions({ name: 'Plain' })
const props = withDefaults(defineProps<{ rows?: { id: number; title: string; on: boolean }[]; names?: string[]; n?: number }>(), { rows: () => [], names: () => [], n: 0 })
</script>
<template>
  <View class="box"><Text v-for="{ id, title } in props.rows" :key="id">{{ title }}</Text><Text v-for="(a, p) in props.names" :key="a">{{ a }}</Text><Text v-if="props.n > 0">有{{ props.n }}</Text><Text v-else>没有</Text></View>
</template>
<style scoped>.box { display: flex; }</style>
