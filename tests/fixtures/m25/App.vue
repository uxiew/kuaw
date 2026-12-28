<script setup lang="ts">
// 多窗口：主窗口开关一个日志窗口，把同一块面板在两个窗口之间搬来搬去。m25.mjs 点它
import { computed, ref } from 'vue'
import { Button, Input, setTheme, Text, View, Window } from '@kuaw/vue'
import Pane from './Pane.vue'
import Tools from './Tools.vue'
const open = ref(false), guard = ref(false), asked = ref(0), title = ref('日志'), count = ref(0), word = ref(''), focus = ref('主'), dark = ref(false), log = ref('')
const away = ref(false), spot = ref<any>(null), home = ref<any>(null)
const where = computed(() => (away.value ? spot.value : home.value))
const say = (s: string) => { log.value = s }
</script>
<template>
  <View class="col grow bg-surface p-16 gap-10">
    <View class="row gap-8">
      <Button @click="open = !open">开关窗口</Button>
      <Button @click="title = '日志 ' + ++count">改标题</Button>
      <Button @click="away = !away">搬面板</Button>
      <Button @click="dark = !dark; setTheme(dark ? 'dark' : 'light')">切主题</Button>
      <Button @click="guard = !guard">拦住关闭</Button>
    </View>
    <Text>主窗口 次数 {{ count }} 键盘在{{ focus }} 问过 {{ asked }} 记录 {{ log }}</Text>
    <Input v-model="word" class="h-30" placeholder="主窗口输入框" />
    <Tools where="主" @hit="say" />
    <View :ref="(el: any) => (home = el)" class="col h-160 bg-panel border-1 border-line" />
    <Window v-if="open" :open="guard ? true : undefined" :title="title" :width="420" :height="320" :min-width="200" class="col bg-panel p-12 gap-8"
      @close="guard ? asked++ : (open = false, away = false)" @focus="focus = '副'" @blur="focus = '主'">
      <Text>副窗口 次数 {{ count }}</Text>
      <Button @click="count++">副窗口加一</Button>
      <Input v-model="word" class="h-30" placeholder="副窗口输入框" />
      <Tools where="副" @hit="say" />
      <View :ref="(el: any) => (spot = el)" class="col grow" />
    </Window>
    <Teleport v-if="where" :to="where"><Pane /></Teleport>
  </View>
</template>
