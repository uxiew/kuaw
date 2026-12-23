<script setup lang="ts">
import { ref } from 'vue'
const on = ref(true), said = ref('没点')
</script>
<template>
  <View class="p-8 gap-6">
    <View class="h-40" @click="said = '下层'">
      <Button v-show="on" class="w-200 h-40" @click.stop="said = '上层'">盖子</Button>
    </View>
    <Button @click="on = !on">开关</Button>
    <Text>点了 {{ said }}</Text>
  </View>
</template>
