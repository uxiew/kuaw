<script setup lang="ts">
import { ref, watch } from 'vue'
import { Button, Dialog, Input, Select, Text, useHotkey, View, type SelectOption } from '@kuaw/vue'
import type { ProxyRule, RuleAction } from './types.ts'

const props = defineProps<{
  open: boolean
  nextId: number
}>()

const emit = defineEmits<{
  'update:open': [v: boolean]
  save: [rule: ProxyRule]
}>()

const ACTIONS: SelectOption<RuleAction>[] = [
  { label: '转发代理 (PROXY)', value: 'PROXY' },
  { label: '本地桩响应 (MOCK)', value: 'MOCK' },
  { label: '阻断请求 (BLOCK)', value: 'BLOCK' },
]

const pattern = ref('/api/v2/*')
const action = ref<RuleAction>('PROXY')
const target = ref('upstream-gateway:8080')

watch(() => props.open, now => {
  if (now) {
    pattern.value = '/api/v2/orders'
    action.value = 'PROXY'
    target.value = 'mock-orders-200'
  }
})

function submit() {
  if (!props.open || !pattern.value.trim()) return
  emit('save', {
    id: props.nextId,
    pattern: pattern.value.trim(),
    action: action.value,
    target: target.value.trim(),
  })
  emit('update:open', false)
}

// 位于 <Dialog> 子树内部：模态打开时仅本作用域快捷键生效，不触发背景工作台热键
useHotkey('Mod+S', e => {
  e.stopPropagation()
  submit()
})
</script>

<template>
  <Dialog
    :open="props.open"
    title="新建代理转发规则"
    description="支持通配路径匹配与动作选择（Mod+S 保存）"
    :width="400"
    :transition="false"
    @update:open="emit('update:open', $event)"
  >
    <View class="col gap-8">
      <View class="col gap-4">
        <Text class="text-12 text-muted">匹配路径</Text>
        <Input v-model="pattern" placeholder="/api/*" aria-label="规则路径" class="h-28 rounded-6" />
      </View>
      <View class="row items-center justify-between gap-8">
        <Text class="text-12 text-muted">规则动作</Text>
        <Select
          v-model="action"
          :options="ACTIONS"
          :transition="false"
          aria-label="规则动作选择"
          class="w-180"
        />
      </View>
      <View class="col gap-4">
        <Text class="text-12 text-muted">目标上游 / 桩标识</Text>
        <Input v-model="target" placeholder="upstream-core:9000" aria-label="目标上游" class="h-28 rounded-6" />
      </View>
    </View>
    <template #footer="{ close }">
      <Button class="h-28 rounded-6" @click="close">取消</Button>
      <Button class="h-28 rounded-6" @click="submit">保存规则</Button>
    </template>
  </Dialog>
</template>
