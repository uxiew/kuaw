<script setup lang="ts">
// 和 InlineCards.vue 同样的 100 张卡片，多了会变的样式：选中的变底色，状态点变颜色，进度条变长短
import { ref } from 'vue'

const cards = ref(Array.from({ length: 100 }, (_, i) => ({ id: i, name: `指标 ${i}`, value: i * 7 })))
const on = ref(true)
const bump = () => { for (let i = 0; i < 100; i += 10) cards.value[i]!.value++ }
const grown = ref(0), grow = () => { grown.value += 0.013 } // 每点一次，一百条进度条都换成从没用过的宽度。加得小，是为了点满 76 次之前不和别的卡片撞上同一个宽度
</script>
<template>
  <View class="col gap-6 p-8 bg-surface">
    <View class="row gap-6">
      <Button @click="bump">加一</Button>
      <Button @click="on = !on">开关</Button>
      <Button @click="cards.reverse()">倒序</Button>
      <Button @click="grow">变长</Button>
    </View>
    <View v-if="on" class="row wrap gap-6">
      <View v-for="{ id, name, value } in cards" :key="id" class="col gap-4 p-8 w-150 rounded-6 border-1 border-line" :class="id % 10 ? 'bg-panel' : 'bg-select'">
        <View class="row items-center justify-between">
          <Text class="text-11 text-muted">{{ name }}</Text>
          <View class="w-7 h-7 rounded-4" :class="value % 2 ? 'bg-accent' : 'bg-line'" />
          <Text class="text-11" :class="{ 'text-accent': value % 3 === 0, bold: value % 2 }">实时</Text>
        </View>
        <Text class="text-15 bold">{{ value }}</Text>
        <Text class="text-11 text-muted">较昨日 {{ value }} 条</Text>
        <View class="h-4 bg-control"><View class="h-4 bg-accent" :style="{ width: value % 130 + grown }" /></View>
        <Button class="h-24">详情</Button>
      </View>
    </View>
  </View>
</template>
