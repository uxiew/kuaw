<script setup lang="ts">
defineOptions({ name: 'Roots' })
const props = withDefaults(defineProps<{ rows?: { id: number; title: string; on: boolean }[] }>(), { rows: () => [] })
</script>
<template>
  <View class="box"><Text>头</Text><template v-for="(it, i) in props.rows" :key="it.id"><Text v-if="it.on">开{{ it.title }}</Text><Text>{{ i }}号{{ it.title }}</Text></template><Text>尾</Text></View>
</template>
<style scoped>.box { display: flex; }</style>
