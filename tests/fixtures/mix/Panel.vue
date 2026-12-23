<script setup lang="ts">
import { inject, type Ref } from 'vue'
import { useCount } from './store'
import { Leaf } from './Leaf'

defineProps<{ title: string }>()
const emit = defineEmits<{ poke: [from: string] }>()
const s = useCount(), theme = inject<Ref<string>>('theme')
const v = defineModel<string>({ required: true })
</script>
<template>
  <View class="col gap-4 p-4 border-1">
    <Text>{{ title }} 主题 {{ theme }}<template v-if="s.n > 0"> 计数 {{ s.n }}</template></Text>
    <Input v-model="v" class="w-200 h-24" />
    <Leaf from="vue 里的 tsx" @poke="emit('poke', $event)" />
    <slot name="foot" :n="s.n" />
  </View>
</template>
