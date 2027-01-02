<script setup lang="ts">
import KRow from './KRow.vue'
defineOptions({ name: 'KNested' })
interface Row { id: number; title: string; sub: string; tag: string; on: boolean; letter: string }
const props = withDefaults(defineProps<{ rows?: Row[] }>(), { rows: () => [] })
</script>
<template>
  <View class="k-list"><KRow v-for="it in props.rows" :key="it.id" :title="it.title" :sub="it.sub" :tag="it.tag" :on="it.on" :letter="it.letter" /></View>
</template>
<style scoped>
.k-list { display: flex; flex-direction: column; }
</style>
