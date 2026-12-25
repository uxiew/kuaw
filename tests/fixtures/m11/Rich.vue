<script setup lang="ts">
// M11 的富文本场景都在这一页。量像素的几块放在最上面，保证真窗口截图里看得全
import { computed, ref, useTemplateRef } from 'vue'
import { highlightCode, highlightMatches, setTheme, useAnimate, type NodeHandle, type SpanRange } from '@kuaw/vue'

const many = ref(false), on = ref(true), extra = ref(0), crowd = ref(0), q = ref('')
const wrapped = useTemplateRef<NodeHandle>('wrapped'), animate = useAnimate()
const MIX = '数据 🚀 状态 OK：延迟 12ms 🎉'
const at = (s: string): [number, number] => [MIX.indexOf(s), MIX.indexOf(s) + s.length]
const range = (s: string, o: Partial<SpanRange>): SpanRange => ({ start: at(s)[0], end: at(s)[1], ...o })
// 起点落在 🎉 中间：不能把一个 Emoji 劈成两半
const mixed: SpanRange[] = [range('🚀', { bold: true }), range('状态', { color: '#ef4444' }), range('12ms', { mono: true, backgroundColor: '#fde047' }), { start: MIX.length - 1, end: MIX.length, color: '#00ff00' }]
const LOG = '2026-12-25 ERROR 网关超时 🚨 error=502\n2026-12-25 WARN 重试 retry=3 İstanbul Error 节点'
const hits = computed(() => highlightMatches(LOG, q.value.split(' ')))
const JSON_ = '{"ok":true,"延迟":12.5,"msg":"a\\"b","x":null}'
const HTTP = 'POST /v1/items HTTP/1.1\nContent-Type: application/json\n\n{"id":7}'
const lang = ref<'json' | 'http' | 'log'>('json')
const code = computed(() => ({ json: JSON_, http: HTTP, log: LOG })[lang.value])
const four = '甲乙丙丁'
</script>
<template>
  <View class="col gap-4 p-8 items-start bg-surface">
    <RichText class="text-20">红字 <Span color="#ef4444">████</Span></RichText>
    <RichText ref="wrapped" class="w-100 wrap text-16"><Span background-color="#fde047">延迟偏高请检查上游网关</Span></RichText>
    <RichText class="w-100 truncate text-16">截断<Span background-color="#fde047">延迟偏高请检查上游网关</Span></RichText>
    <View class="row gap-8">
      <Text class="font-mono">iiiiiiii</Text><Text class="font-mono">mmmmmmmm</Text><Text>iiiiiiiI</Text><Text>mmmmmmmM</Text>
    </View>
    <Input v-model="q" placeholder="搜索日志" class="font-mono w-200 h-26 px-4" />

    <View class="row wrap gap-4">
      <Button @click="many = !many">二十段</Button>
      <Button @click="on = !on">分段开关</Button>
      <Button @click="extra = (extra + 1) % 7">增删</Button>
      <Button @click="setTheme('dark')">深色</Button>
      <Button @click="setTheme('light')">浅色</Button>
      <Button @click="crowd = crowd ? 0 : 1200">挤满样式</Button>
      <Button @click="animate(wrapped, { to: { opacity: 0.5 }, duration: 20, hold: true })">半透明</Button>
      <Button @click="lang = 'json'">看 JSON</Button>
      <Button @click="lang = 'http'">看 HTTP</Button>
      <Button @click="lang = 'log'">看日志</Button>
    </View>
    <RichText v-if="many">段<Span v-for="i in 10" :key="i" :bold="i % 2 === 0">外{{ i }}<Span color="accent" mono>内{{ i }}</Span></Span></RichText>

    <RichText>🚀 <Span bold>状态 <Span color="#ef4444">OK</Span></Span>：延迟 <Span mono background-color="#fde047">12ms</Span> 🎉</RichText>
    <RichText :text="MIX" :spans="mixed" />
    <RichText class="w-300 wrap" :text="LOG" :spans="hits" />
    <RichText class="w-300 wrap font-mono" :text="code" :spans="highlightCode(code, lang)" />

    <RichText class="bold">主题 <Span class="text-accent bg-control">跟随</Span><Span :bold="false">常规</Span></RichText>
    <RichText>压力<Span v-if="on" :color="extra % 2 ? '#ef4444' : 'accent'" :bold="extra > 3">开{{ extra }}</Span><Span v-for="i in extra" :key="i" class="bg-control">{{ i }}</Span></RichText>
    <Button>按钮<Span bold color="#ef4444">加粗</Span></Button>
    <View v-if="crowd" class="col">
      <Text v-for="i in crowd" :key="i" :style="{ color: `#${(i + 4096).toString(16).padStart(6, '0')}`, fontSize: 1 }">.</Text>
      <RichText :text="four" :spans="[0, 1, 2, 3].map(i => ({ start: i, end: i + 1, color: `#a0b0c${i}` }))" />
    </View>
  </View>
</template>
