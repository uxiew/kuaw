<script setup lang="ts">
// 网页跟着面板搬窗口：页面里的随机数是建页面时生成的，重新加载就会变
import { ref } from 'vue'
import { Button, Text, View, WebView, Window } from '@kuaw/vue'
const open = ref(true), away = ref(false), home = ref<any>(null), spot = ref<any>(null), wv = ref<any>(null), first = ref(''), now = ref(''), times = ref(0)
// 每读一次 times 加一：结果没变也会出新帧，测试的 click 要等到新帧才返回。页面还没载入时读到 null，不能当成第一次的结果
const read = async () => {
  const v = await wv.value.evaluateJavaScript('window.born').catch(() => null)
  now.value = v == null ? '' : String(v)
  first.value ||= now.value
  times.value++
}
</script>
<template>
  <View class="col grow bg-surface p-16 gap-10">
    <View class="row gap-8"><Button @click="away = !away">搬网页</Button><Button @click="read">读页面</Button></View>
    <Text>页面 {{ now === '' ? '还没好' : now === first ? '还是那一个' : '换了' }} 读过 {{ times }}</Text>
    <View :ref="(el: any) => (home = el)" class="col h-160 bg-panel" />
    <Window v-if="open" title="网页" :width="420" :height="320" class="col bg-panel p-12" @close="open = false; away = false"><Text>网页窗口</Text><View :ref="(el: any) => (spot = el)" class="col grow" /></Window>
    <Teleport v-if="away ? spot : home" :to="away ? spot : home">
      <WebView ref="wv" class="h-120" html="<!doctype html><title>t</title><body>页面<script>window.born = Math.random()</script></body>" />
    </Teleport>
  </View>
</template>
