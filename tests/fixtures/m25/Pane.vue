<script setup lang="ts">
// 会被搬来搬去的面板。born 只在建出来时加一：搬家不能重建
import { ref } from 'vue'
import { Input, ScrollView, Text, View } from '@kuaw/vue'
const g = globalThis as any
const born = (g.__born = (g.__born ?? 0) + 1), text = ref('')
</script>
<template>
  <View class="col h-140 bg-surface p-6 gap-4">
    <Text>面板 第 {{ born }} 次建 写了 {{ text }}</Text>
    <Input v-model="text" class="h-28" placeholder="面板输入框" />
    <ScrollView class="h-60"><View v-for="i in 20" :key="i" class="h-20"><Text>行 {{ i }}</Text></View></ScrollView>
  </View>
</template>
