<script setup lang="ts">
import { ref } from 'vue'
import {
  Button, clipboard, Dialog, getSelectedText, highlightCode, Input, RichText, Span, Text,
  useFileDrop, View, type FileDropEvent,
} from '@kuaw/vue'

const plainLine = 'trace_id_9001 状态正常 latency=4.2ms'
const codeSample = '{"service":"edge-gw","ok":true,"code":200}'
const codeSpans = highlightCode(codeSample, 'json')
const ellipLine = '超长单行可拖选日志条目_0123456789_ABCDEFGHIJKLMNOPQRSTUVWXYZ_尾部省略验证'

const btnClicks = ref(0)
const queriedSel = ref('')
const clipMirror = ref('')
const inputVal = ref('初始输入')
const zoneLog = ref<string[]>([])
const globalDrops = ref<string[]>([])
const modalOpen = ref(false)

function pushLog(tag: string) {
  zoneLog.value = [...zoneLog.value.slice(-11), tag]
}

async function readSelAndClip() {
  queriedSel.value = await getSelectedText()
  clipMirror.value = await clipboard.readText()
}

function onZoneAOver(e: FileDropEvent) {
  pushLog(`A:over:${Math.round(e.x)},${Math.round(e.y)}`)
}
function onZoneALeave() {
  pushLog('A:leave')
}
function onZoneADrop(e: FileDropEvent) {
  pushLog(`A:drop:${e.paths.length}:${e.paths.map(p => p.split(/[/\\]/).at(-1)).join(',')}`)
}

function onZoneBOver() {
  pushLog('B:over')
}
function onZoneBLeave() {
  pushLog('B:leave')
}
function onZoneBDrop(e: FileDropEvent) {
  e.stopPropagation()
  pushLog(`B:stop:${e.paths.map(p => p.split(/[/\\]/).at(-1)).join(',')}`)
}

const { dragging: winDragging } = useFileDrop(
  files => {
    globalDrops.value = files.map(p => p.split(/[/\\]/).at(-1) ?? p)
  },
  {
    extensions: ['json'],
    enabled: () => !modalOpen.value,
  },
)
</script>

<template>
  <View class="col grow gap-10 p-16 bg-#ffffff" @contextmenu="readSelAndClip">
    <View class="row items-center gap-8">
      <Button class="h-28 px-10 rounded-6 bg-#2563eb text-#ffffff" @click="readSelAndClip">读选区</Button>
      <Button class="h-28 px-10 rounded-6 bg-#0f172a text-#ffffff" @click="modalOpen = true">开模态</Button>
      <Text class="text-12 text-#334155">SEL={{ queriedSel || 'NONE' }}|CLIP={{ clipMirror || 'EMPTY' }}|BTN={{ btnClicks }}|DRAG={{ winDragging ? '1' : '0' }}</Text>
    </View>

    <Text selectable class="text-14 text-#0f172a">{{ plainLine }}</Text>

    <RichText selectable class="text-14 text-#0f172a">前缀 <Span color="#dc2626" background-color="#fef08a" bold>告警峰值</Span> 网关 🚀 正常</RichText>

    <RichText selectable class="text-13 mono text-#0f172a" :text="codeSample" :spans="codeSpans" />

    <Text selectable class="w-180 text-13 text-#0f172a ellipsis">{{ ellipLine }}</Text>

    <View selectable class="row items-center gap-10 p-8 rounded-6 bg-#f8fafc border-1 border-#cbd5e1">
      <View class="col gap-2">
        <Text class="text-13 text-#0f172a">继承容器静态标签 alpha_beta</Text>
      </View>
      <Button class="h-26 px-10 rounded-5 bg-#e2e8f0 text-#0f172a" @click="btnClicks++">容器内按钮</Button>
      <Input v-model="inputVal" class="w-140 h-26 px-6 rounded-5 bg-#ffffff border-1 border-#94a3b8" />
    </View>

    <Text class="text-13 text-#64748b">普通禁选提示行</Text>

    <View class="row gap-12">
      <View
        class="col w-220 h-72 p-8 rounded-6 bg-#eff6ff border-1 border-#93c5fd"
        @file-drag-over="onZoneAOver"
        @file-drag-leave="onZoneALeave"
        @file-drop="onZoneADrop"
      >
        <Text class="text-13 bold text-#1d4ed8">拖放区甲</Text>
      </View>
      <View
        class="col w-220 h-72 p-8 rounded-6 bg-#fef3c7 border-1 border-#fcd34d"
        @file-drag-over="onZoneBOver"
        @file-drag-leave="onZoneBLeave"
        @file-drop="onZoneBDrop"
      >
        <Text class="text-13 bold text-#b45309">拦截拖放区乙</Text>
      </View>
    </View>

    <Text class="text-12 text-#334155">ZONES={{ zoneLog.join(';') || 'IDLE' }}</Text>
    <Text class="text-12 text-#334155">GLOBAL={{ globalDrops.join(',') || 'NONE' }}</Text>

    <Dialog v-model:open="modalOpen" title="模态防穿透" :width="320">
      <Text selectable class="text-13 text-#0f172a">模态内可选文字 modal_token</Text>
      <template #footer="{ close }">
        <Button class="h-28 px-10 rounded-6" @click="close">关闭模态</Button>
      </template>
    </Dialog>
  </View>
</template>
