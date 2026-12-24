<script setup lang="ts">
import { nextTick, onMounted, ref } from 'vue'
const a = ref(1), b = ref(''), l = ref<number[]>([])
onMounted(async () => { a.value = 2; b.value = '尾'; l.value = [7, 8]; await nextTick(); l.value = [8, 9, 7]; b.value = ''; await nextTick(); b.value = '巴' })
</script>
<template>
  <View>
    <Text>前缀 {{ a }}<template v-if="b">{{ b }}</template><template v-for="x in l" :key="x">,{{ x }}</template></Text>
    <Button>暂停 ({{ a }})<!-- 注释不该显示 --></Button>
    <Text>{{ b === '巴' ? 'OK' : 'NO' }}</Text>
  </View>
</template>
