<script setup lang="ts">
// M10 的动画场景都在这一页。每个按钮对应一种用法，测试按按钮、推进虚拟时钟，再看每个节点走到哪了
import { ref, useTemplateRef } from 'vue'
import { Dialog, KuawTransition, Overlay, Popover, Select, setWindowBackdrop, Tooltip, useAnimate, type InputHandle, type NodeHandle } from '@kuaw/vue'
import Leaf from './Leaf.vue'

const vif = ref(false), slow = ref(true), vshow = ref(true), panel = ref(false), swap = ref(true), parent = ref(true), child = ref(true), off = ref(false)
const dlg = ref(false), pop = ref(false), raw = ref(false), pick = ref('甲'), text = ref(''), q = ref('')
const log = ref<string[]>([])
const say = (s: string) => { log.value.push(s) }
const search = useTemplateRef<InputHandle>('search'), box = useTemplateRef<NodeHandle>('box'), row = useTemplateRef<NodeHandle>('row')
const animate = useAnimate()
const glass = ref('')
async function backdrops() {
  const out: boolean[] = []
  for (const k of ['mica', 'acrylic', 'tabbed', 'none'] as const) out.push(await setWindowBackdrop(k))
  glass.value = out.map(Number).join('')
}
async function shake() {
  say(`抖 ${await animate(box, { from: { x: -8 }, duration: 80, easing: 'spring' })}`)
}
async function flash() { say(`闪 ${await animate(row, { from: { backgroundColor: '#ffff00' }, duration: 100, easing: 'linear' })}`) }
async function grow() {
  say(`停 ${await animate(box, { to: { scale: 1.5, opacity: 0.5 }, duration: 100, hold: true })}`)
  say(`回 ${await animate(box, { duration: 100, to: { scale: 1, opacity: 1 } })}`)
}
async function chop() {
  const a = animate(box, { to: { x: 100 }, duration: 100 }), b = animate(box, { to: { x: 50 }, duration: 100 })
  say(`断 ${await a} ${await b}`)
}
</script>
<template>
  <View class="col gap-4 p-8 bg-surface">
    <View class="row wrap gap-4">
      <Button @click="vif = !vif">开关</Button>
      <Button @click="slow = !slow">慢开关</Button>
      <Button @click="vshow = !vshow">显隐</Button>
      <Button @click="panel = !panel">折叠</Button>
      <Button @click="swap = !swap">互换</Button>
      <Button @click="child = false">子退场</Button>
      <Button @click="parent = !parent">父开关</Button>
      <Button @click="off = !off">不要动画</Button>
      <Button @click="dlg = true">弹窗</Button>
      <Button @click="raw = !raw">裸浮层</Button>
      <Button @click="shake">抖动</Button>
      <Button @click="flash">高亮</Button>
      <Button @click="grow">放大</Button>
      <Button @click="chop">打断</Button>
      <Button @click="animate.cancel(box)">取消</Button>
      <Button @click="backdrops">毛玻璃</Button>
      <Button @click="log = []">清空</Button>
    </View>
    <Input ref="search" v-model="q" placeholder="搜索" class="w-200" />
    <Text>日志 {{ log.join('，') }}</Text>
    <Text>材质 {{ glass }}</Text>
    <View ref="box" class="w-100 h-20 bg-control"><Text>方块</Text></View>
    <View ref="row" class="w-200 h-20 bg-#336699"><Text>一行</Text></View>

    <Transition preset="slide-left" :duration="100" easing="linear" @before-enter="say('要进')" @after-enter="say('进了')" @enter-cancelled="say('进到一半')" @before-leave="say('要退')" @after-leave="say('退了')">
      <View v-if="vif" class="row gap-2 w-200"><Text>条件内容</Text><Text>第二段</Text></View>
    </Transition>
    <Transition preset="slide-left" :duration="1000" easing="linear"><View v-if="slow" class="w-200"><Text>慢慢来</Text></View></Transition>
    <Transition :enter-from="{ opacity: 0, y: 40 }" :duration="100" easing="linear" @leave-cancelled="say('退到一半')">
      <View v-show="vshow" class="w-200"><Text>显隐内容</Text></View>
    </Transition>
    <KuawTransition preset="collapse" :duration="100" easing="linear">
      <View v-if="panel" class="col gap-4 p-10 w-200 bg-panel"><Text>面板一</Text><Text class="wrap">{{ '这是一段会折行的长文字，用来确认量自然高度的时候文字已经在了' }}</Text></View>
    </KuawTransition>
    <Text>面板下面</Text>
    <Transition mode="out-in" :duration="{ enter: 100, leave: 60 }" easing="linear">
      <View v-if="swap" key="a" class="w-200"><Text>甲面</Text></View>
      <View v-else key="b" class="w-200"><Text>乙面</Text></View>
    </Transition>
    <View v-if="parent" class="w-200"><Transition :duration="100"><Leaf v-if="child" /></Transition></View>
    <Transition appear :duration="off ? 0 : 100"><View v-if="!off" class="w-200"><Text>一开始就在</Text></View></Transition>

    <Dialog v-model:open="dlg" title="对话框" :return-focus="search"><Input v-model="text" placeholder="框内输入" /><Button @click="dlg = false">确定</Button></Dialog>
    <View class="row gap-4">
      <Popover v-model:open="pop"><template #trigger="{ toggle }"><Button @click="toggle">弹层</Button></template><Text>弹层内容</Text></Popover>
      <Select v-model="pick" :options="[{ label: '甲', value: '甲' }, { label: '乙项', value: '乙' }]" aria-label="选择" />
      <Tooltip content="提示文字" :delay="0"><Text>悬停这里</Text></Tooltip>
    </View>
    <Overlay v-model:open="raw" :x="20" :y="30"><Text>裸浮层内容</Text></Overlay>
  </View>
</template>
