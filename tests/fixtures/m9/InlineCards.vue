<script setup lang="ts">
// 和 Dashboard.vue 同样的 100 张卡片，但直接写在 v-for 里，没有拆成组件
import { ref } from 'vue'

const cards = ref(Array.from({ length: 100 }, (_, i) => ({ id: i, name: `指标 ${i}`, value: i * 7 })))
const on = ref(true)
const bump = () => { for (let i = 0; i < 100; i += 10) cards.value[i]!.value++ }
</script>
<template>
  <View class="col gap-6 p-8 bg-surface">
    <View class="row gap-6">
      <Button @click="bump">加一</Button>
      <Button @click="on = !on">开关</Button>
      <Button @click="cards.reverse()">倒序</Button>
    </View>
    <View v-if="on" class="row wrap gap-6">
      <View v-for="{ id, name, value } in cards" :key="id" class="col gap-4 p-8 w-150 rounded-6 border-1 border-line bg-panel">
        <View class="row items-center justify-between">
          <Text class="text-11 text-muted">{{ name }}</Text>
          <Text class="text-11 text-accent">实时</Text>
        </View>
        <Text class="text-15 bold">{{ value }}</Text>
        <Text class="text-11 text-muted">较昨日 {{ value }} 条</Text>
        <Button class="h-24">详情</Button>
      </View>
    </View>
  </View>
</template>
