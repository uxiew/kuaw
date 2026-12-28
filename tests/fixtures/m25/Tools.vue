<script setup lang="ts">
// 主、副窗口里各放一份：下拉、对话框、快捷键、视口都该只管自己的窗口
import { ref } from 'vue'
import { Button, Dialog, Select, Text, useHotkey, useViewport, useWindow, View } from '@kuaw/vue'
const p = defineProps<{ where: string }>(), emit = defineEmits<{ hit: [string] }>()
const dlg = ref(false), pick = ref('a'), vp = useViewport(), win = useWindow(), size = ref('')
useHotkey('F5', () => emit('hit', p.where + '刷新'))
useHotkey('F6', () => emit('hit', p.where + '全局'), { global: true })
</script>
<template>
  <View class="row gap-8 items-center">
    <Button @click="dlg = true">{{ where }}弹窗</Button>
    <Select v-model="pick" :options="[{ label: where + '甲', value: 'a' }, { label: where + '乙', value: 'b' }]" class="w-90" />
    <Button @click="win.setBounds({ width: 500, height: 360 }).then(b => (size = b ? `${b.width}×${b.height}` : '失败'))">{{ where }}改大小</Button>
    <Button @click="win.setBounds({ x: 120, y: 90 }).then(b => (size = b ? `挪后 ${b.width}×${b.height}` : '失败'))">{{ where }}挪位置</Button>
    <Text>{{ where }}视口 {{ vp.width }}×{{ vp.height }} {{ size }}</Text>
    <Dialog v-model:open="dlg" :title="where + '对话框'" :width="200" :transition="false"><Text>{{ where }}对话框内容</Text><Button @click="dlg = false">{{ where }}知道了</Button></Dialog>
  </View>
</template>
