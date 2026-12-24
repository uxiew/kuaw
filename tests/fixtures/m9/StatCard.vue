<script setup lang="ts">
defineProps<{ name: string; value: number | string }>()
</script>
<template>
  <View class="col gap-4 p-8 w-150 rounded-6 border-1 border-line bg-panel">
    <View class="row items-center justify-between">
      <Text class="text-11 text-muted">{{ name }}</Text>
      <Text class="text-11 text-accent">实时</Text>
    </View>
    <Text class="text-15 bold">{{ value }}</Text>
    <Text class="text-11 text-muted">较昨日 {{ value }} 条</Text>
    <Button class="h-24">详情</Button>
  </View>
</template>
