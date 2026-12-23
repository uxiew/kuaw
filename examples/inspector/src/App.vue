<script setup lang="ts">
import { computed, provide, ref } from 'vue'
import { Button, defineTheme, Input, setTheme, Text, View, VirtualTable, type Column } from '@kuaw/vue'
import { append, clear, packets, type Packet } from './packets'
import { pausedKey } from './keys'
import { SummaryBar } from './SummaryBar'

defineTheme('light', { ok: '#2e7d32', bad: '#c62828', warn: '#b45309', select: '#d6e8ff' })
defineTheme('dark', { ok: '#7bd88f', bad: '#ff8a80', warn: '#ffb74d', select: '#24405f' })

const keyword = ref(''), paused = ref(false), dark = ref(false), picked = ref(-1)
provide(pausedKey, paused)

const shown = computed(() => {
  const k = keyword.value.trim()
  return k ? packets.value.filter(p => p.url.includes(k)) : packets.value
})
const errors = computed(() => shown.value.filter(p => p.status >= 400).length)

const columns: Column<Packet>[] = [
  { key: 'method', width: 56, class: 'text-accent' },
  { key: 'url' },
  { text: p => String(p.status), width: 48, class: 'text-ok', cellClass: p => (p.status >= 400 ? 'text-bad bold' : undefined) },
  { text: p => `${p.ms} ms`, width: 72, class: 'text-muted' },
]

function toggle() {
  const before = paused.value
  paused.value = !before
}
function flip() {
  dark.value = !dark.value
  setTheme(dark.value ? 'dark' : 'light')
}
</script>

<template>
  <View class="col grow gap-8 p-12 bg-surface">
    <View class="row items-center gap-8">
      <Input v-model="keyword" class="w-300 h-28" />
      <Button class="w-72 h-28" @click="toggle">{{ paused ? '继续' : '暂停' }}</Button>
      <Button class="h-28" @click="append(100)">再来 100 条</Button>
      <Button class="w-72 h-28" @click="clear">清空</Button>
      <Button class="h-28" @click="flip">{{ dark ? '浅色' : '深色' }}主题</Button>
    </View>
    <SummaryBar :matched="shown.length" :total="packets.length" :errors="errors" />
    <VirtualTable
      class="grow border-1 border-line rounded-4 bg-panel"
      :columns="columns" :rows="shown" :row-height="26"
      :selected="picked" selected-class="bg-select"
      @row-click="picked = $event"
    />
    <Text v-show="picked >= 0" class="text-12 text-muted ellipsis">选中 {{ shown[picked]?.url }}</Text>
  </View>
</template>
