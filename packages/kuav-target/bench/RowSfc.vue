<script setup lang="ts">
import { Text, View } from '@kuaw/vue';
defineProps<{ title: string; sub: string; tag: string; on: boolean; letter: string }>();
</script>
<template>
  <View class="row items-center gap-12 h-64 px-12">
    <View class="row items-center justify-center w-42 h-42 rounded-11 bg-#2f7d5b"><Text class="text-18 bold text-#ffffff">{{ letter }}</Text></View>
    <View class="col gap-3 grow"><Text class="text-15 bold text-#0f172a">{{ title }}</Text><Text class="text-12 text-#64748b">{{ sub }}</Text></View>
    <View :class="on ? 'row items-center px-8 h-20 rounded-10 border-1 bg-#dbeafe border-#2563eb' : 'row items-center px-8 h-20 rounded-10 border-1 bg-#f1f5f9 border-#d8dfe8'"><Text class="text-11 bold text-#0f172a">{{ tag }}</Text></View>
  </View>
</template>
