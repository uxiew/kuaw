<script setup lang="ts">
defineOptions({ name: 'Rows' })
const props = withDefaults(defineProps<{ rows?: { id: number; title: string; on: boolean }[] }>(), { rows: () => [] })
</script>
<template>
  <View class="box"><View v-for="it in props.rows" :key="it.id" class="row"><Text>{{ it.title }}</Text><Text v-if="it.on">开{{ it.title }}</Text></View></View>
</template>
<style scoped>.box { display: flex; } .row { display: flex; }</style>
