<script setup lang="ts">
// 附加样式（阴影、单边边框、四角圆角、z-index、绝对定位、负外边距、宽高比、最大高度）的真窗口回归：m12.mjs 点它、换主题，逐像素比增量重画
import { ref } from 'vue'
import { Button, setTheme, Text, View } from '@kuaw/vue'
const hit = ref('还没点'), dark = ref(false)
</script>
<template>
  <View class="col grow bg-surface p-24 gap-26">
    <View class="row gap-30">
      <View v-for="s in ['shadow-sm', 'shadow', 'shadow-md', 'shadow-lg', 'shadow-xl', 'shadow-2xl']" :key="s" :class="`w-110 h-64 bg-panel rounded-10 p-10 ${s}`"><Text class="text-12">{{ s }}</Text></View>
    </View>
    <View class="row gap-30">
      <View class="w-130 h-60 bg-panel border-b-2 border-accent p-8"><Text class="text-12">border-b-2</Text></View>
      <View class="w-130 h-60 bg-panel border-l-4 border-#f59e0b p-8"><Text class="text-12">border-l-4</Text></View>
      <View class="w-130 h-60 bg-panel border-1 border-l-5 border-accent rounded-10 p-8"><Text class="text-12">不等宽 + 圆角</Text></View>
      <View class="w-130 h-60 bg-accent rounded-t-16 p-8"><Text class="text-12 text-#ffffff">rounded-t-16</Text></View>
      <View class="w-130 h-60 bg-#10b981 rounded-tl-30 rounded-br-30 p-8"><Text class="text-12 text-#ffffff">对角</Text></View>
      <View class="w-60 h-60 bg-panel border-3 border-accent rounded-l-30" />
    </View>
    <View class="row gap-30">
      <View class="w-220 h-130 bg-panel border-1 border-line rounded-8">
        <Button class="absolute left-20 top-20 w-90 h-60 bg-#ef4444 z-2 text-#ffffff" @click="hit = '红 z-2'">红 z-2</Button>
        <Button class="absolute left-60 top-45 w-90 h-60 bg-#3b82f6 text-#ffffff" @click="hit = '蓝'">蓝</Button>
        <Button class="absolute right-10 bottom-10 w-90 h-60 bg-#22c55e z-1 text-#ffffff" @click="hit = '绿 z-1'">绿 z-1</Button>
        <Button class="absolute -top-8 -right-8 w-22 h-22 p-0 bg-#f43f5e rounded-11 z-3 text-11 text-#ffffff" @click="hit = '角标'">9</Button>
      </View>
      <View class="col"><View class="w-160 h-50 bg-#c7d2fe" /><View class="w-120 h-50 bg-#4f46e5 -mt-20 ml-20 shadow-lg rounded-6" /></View>
      <View class="w-150 aspect-16/9 bg-#fde68a p-6"><Text class="text-12">aspect-16/9</Text></View>
      <View class="w-150 max-h-50 bg-#fecaca p-6"><Text class="text-12 wrap">max-h-50：这段很长的字会被压在五十像素高的框里</Text></View>
      <View class="bg-#ffffff80 w-110 h-70 rounded-12 p-8" :style="{ boxShadow: { x: 6, y: 6, blur: 0, color: 'accent' } }"><Text class="text-12">blur 0 主题色</Text></View>
    </View>
    <View class="row gap-14 items-center"><Button class="px-12 h-28 bg-panel shadow rounded-6" @click="dark = !dark; setTheme(dark ? 'dark' : 'light')">切主题</Button><Text>点中：{{ hit }}</Text><View class="w-110 h-40 bg-panel rounded-8 ml-40 items-center justify-center" hover-class="shadow-2xl"><Text class="text-12">悬停出阴影</Text></View></View>
  </View>
</template>
