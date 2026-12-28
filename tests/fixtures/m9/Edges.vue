<script setup lang="ts">
// 静态下沉最容易出错的地方都摆在这一页。同一套操作在下沉开、关两种产物上各跑一遍，每一步整棵树必须一模一样
import { ref, useTemplateRef } from 'vue'
import { setTheme, Split, type NodeHandle } from '@kuaw/vue'
import Button from './OwnButton.vue'
import StatCard from './StatCard.vue'

const hits = ref(0), taps = ref(0), vis = ref(true), alive = ref(true), side = ref(true), rev = ref(false)
const value = ref<string | number>(''), obj = ref({ a: 1 }), wide = ref(false), measured = ref('未量')
const list = ref([1, 2, 3, 4])
const items = ref([{ id: 1, name: '子' }, { id: 2, name: '丑' }, { id: 3, name: '寅' }]), phase = ref(0), scores = ref<Record<string, number>>({ 甲项: 1, 乙项: 2 })
let nextId = 4
const box = useTemplateRef<NodeHandle>('box')
const TITLE = '常量标题'
let dark = false
async function step(k: number) {
  if (k === 1) { value.value = 42; obj.value.a++; measured.value = (await box.value!.measure()) ? '量到了' : '没量到' }
  if (k === 2) vis.value = !vis.value
  if (k === 3) alive.value = !alive.value
  if (k === 4) side.value = !side.value
  if (k === 5) { rev.value = !rev.value; list.value.reverse() }
  if (k === 6) { dark = !dark; setTheme(dark ? 'dark' : 'light') }
  if (k === 7) wide.value = !wide.value
  if (k === 8) { list.value.splice(1, 1); list.value.push(9) }
  if (k === 9) { value.value = ''; obj.value = { a: 0 } }
  if (k === 10) phase.value = (phase.value + 1) % 4
  if (k === 11) { items.value.splice(1, 1); items.value.push({ id: nextId, name: `新 ${nextId++}` }); items.value[0]!.name += '改'; scores.value.甲项!++ }
  if (k === 12) items.value.reverse()
}
</script>
<template>
  <View class="col gap-6 p-8 bg-surface">
    <View class="row gap-4">
      <view v-for="k in 12" :key="k" class="p-4 bg-control" @click="step(k)"><text>步 {{ k }}</text></view>
    </View>
    <Text>命中 {{ hits }} 点 {{ taps }} {{ measured }}</Text>
    <!-- 透传给组件根节点的 class、事件、v-show、aria、悬停 -->
    <StatCard :class="wide ? 'w-300 bg-control' : 'w-200'" hover-class="bg-accent" aria-label="透传" name="透传" :value="value" @click="hits++" />
    <StatCard v-show="vis" name="显隐" :value="value" />
    <KeepAlive><StatCard v-if="alive" name="保活" :value="value" /></KeepAlive>
    <!-- 同一个位置在两份不同的蓝图之间切换 -->
    <template v-if="side"><View class="row gap-4"><Text>左</Text><Text>{{ value }}</Text></View></template>
    <template v-else><View class="col gap-2"><Text class="bold">右</Text><View><Text>{{ obj }}</Text></View></View></template>
    <!-- 循环直接写在根上。label 是解构改名，value 和外面的 ref 同名，插值里要用循环自己的那个 -->
    <View class="row wrap gap-4">
      <View v-for="({ id, name: label }, index) in items" :key="id" class="row gap-2 p-4 bg-panel"><Text>{{ index }}: {{ label }}</Text><Text>外 {{ value }}</Text><button>{{ id }}</button></View>
      <View v-for="(value, key, i) in scores" class="col p-2"><Text>{{ i }} {{ key }}</Text><Text class="bold">{{ value }}</Text></View>
    </View>
    <!-- 三个分支都是蓝图，内容各不相同 -->
    <View v-if="phase === 0" class="row gap-2"><Text>零</Text><Text>{{ value }}</Text></View>
    <!-- 夹在分支中间的注释 -->
    <View v-else-if="phase === 1" class="col gap-2 p-4"><Text>一</Text><View><Text>{{ phase }}</Text><Text>里层</Text></View></View>
    <View v-else class="row"><Text class="bold">其余 {{ phase }}</Text></View>
    <!-- 蓝图和普通节点混着来；首尾两个分支内容完全相同，共用一份蓝图，切换时仍要重建 -->
    <View v-if="phase === 0" class="row gap-2"><Text>同</Text><Text>{{ value }}</Text></View>
    <View v-else-if="phase === 1" :class="wide ? 'row gap-8' : 'row gap-2'"><Text>普通分支</Text><Text>{{ value }}</Text></View>
    <View v-else-if="phase === 2" class="row gap-2"><Text>同</Text><Text>{{ value }}</Text></View>
    <!-- 条件和循环写在同一个元素上 -->
    <View v-if="phase !== 1" v-for="x in phase + 1" :key="x" class="row gap-2"><Text>双 {{ x }}</Text><Text>{{ phase }}</Text></View>
    <!-- 点蓝图里的静态按钮，要冒泡到外层的 @click；中间那层是用户自己的 Button 组件 -->
    <View class="row gap-4 p-4" @click="taps++">
      <View class="row p-4"><Text>静态</Text><button>里层按钮</button></View>
      <Button>遮蔽 {{ hits }}</Button>
    </View>
    <!-- 样式会变的：写死的在前、在后、夹在中间，后写的盖住先写的；对象、数组、字符串三种写法；和会变的文字写在同一个元素上 -->
    <View class="row wrap gap-4 p-4" @click="hits++">
      <View v-for="{ id, name } in items" :key="id" class="row gap-2 p-2" :class="{ 'bg-control': id % 2 }" :style="{ width: wide ? 160 : 120 }">
        <Text class="w-20" :class="wide ? 'w-40 bold' : ''">{{ name }}</Text>
        <Text :class="['text-11', { 'text-accent': wide }, phase ? 'bold' : null]" class="text-14">固定字</Text>
        <View :style="{ width: 10 + phase * 12, height: 8 }" :class="phase % 2 ? 'bg-accent' : 'bg-panel'"><Text :style="{ fontSize: 9 + phase }">{{ phase }}</Text></View>
        <button :class="wide && 'bg-accent'" class="px-4">变色按钮</button>
      </View>
      <StatCard name="样式" :value="value" />
    </View>
    <View v-if="vis" class="col gap-2"><Text :class="undefined">没类名</Text><Text :style="null">没样式</Text><Text :style="[{ width: 50 }, wide && { width: 90 }]">数组样式</Text></View>
    <Text class="wrap w-200">外<View><Text :class="wide ? 'bold' : ''">{{ phase }}</Text><Text>里</Text></View>尾</Text>
    <View ref="box" class="row gap-2"><Text>带 ref</Text><Text>{{ TITLE }}</Text></View>
    <View class="row gap-2">散字 {{ value }}<Text>后面</Text></View>
    <View class="row gap-2"><Text>甲</Text> <Text>乙</Text></View>
    <View class="row gap-2"><Text v-if="vis">条件</Text><Text>常驻</Text></View>
    <View class="row gap-2"><Text aria-hidden>隐</Text><Text>显</Text></View>
    <View class="row gap-2"><Text style="width: 60px">行内</Text><Text></Text></View>
    <Text class="wrap w-200">套进文字<StatCard name="名" :value="value" />尾</Text>
    <View class="row wrap gap-4">
      <StatCard v-for="n in list" :key="n" :name="`项 ${n}`" :value="n" />
    </View>
    <View class="h-80">
      <Split class="grow" direction="horizontal">
        <View class="col p-4 bg-panel"><Text>左栏</Text><Text>{{ value }}</Text></View>
        <View class="col p-4 bg-panel"><Text>右栏</Text><Text>固定</Text></View>
      </Split>
    </View>
  </View>
</template>
