<script setup lang="ts">
import { ref } from 'vue'
import { setTheme } from '@kuaw/vue'
import StatCard from './StatCard.vue'

const cards = ref(Array.from({ length: 100 }, (_, i) => ({ id: i, name: `指标 ${i}`, value: i * 7 })))
const on = ref(true)
let dark = false
const bump = () => { for (let i = 0; i < 100; i += 10) cards.value[i]!.value++ }
const flip = () => { dark = !dark; setTheme(dark ? 'dark' : 'light') }
</script>
<template>
  <View class="col gap-6 p-8 bg-surface">
    <View class="row gap-6">
      <Button @click="bump">加一</Button>
      <Button @click="on = !on">开关</Button>
      <Button @click="flip">换主题</Button>
    </View>
    <View v-if="on" class="row wrap gap-6">
      <StatCard v-for="c in cards" :key="c.id" :name="c.name" :value="c.value" />
    </View>
  </View>
</template>
