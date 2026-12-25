<script setup lang="ts">
// M12 细粒度脏矩形裁剪（KDamage）与黄金像素对比回归工作台：
// 同一套确定性界面同时用于 4K 无头脏区面积审计、macOS Retina 真窗口增量/全量逐像素零误差比对与黄金基线回归。
import { ref, useTemplateRef } from 'vue'
import {
  Button, Dialog, Image, Input, RichText, ScrollView, Select, setTheme, setWindowBackdrop,
  Span, Split, Svg, Text, Tooltip, useAnimate, View, VirtualTable,
  type Column, type NodeHandle, type SelectOption,
} from '@kuaw/vue'

/** 纯 TS 构造无压缩 zlib 存储块的 16×16 四象限 RGBA PNG（蓝 / 橙 / 绿 / 红），零外部图片文件依赖 */
function makeQuadPng(): Uint8Array {
  const w = 16, h = 16, rowBytes = w * 4 + 1, rawLen = rowBytes * h
  const raw = new Uint8Array(rawLen)
  const quads: readonly [number, number, number][] = [
    [37, 99, 235],
    [245, 158, 11],
    [16, 185, 129],
    [239, 68, 68],
  ]
  for (let y = 0; y < h; y++) {
    const r0 = y * rowBytes
    raw[r0] = 0
    for (let x = 0; x < w; x++) {
      const p = r0 + 1 + x * 4
      const [cr, cg, cb] = quads[(y >= 8 ? 2 : 0) + (x >= 8 ? 1 : 0)]!
      raw[p] = cr
      raw[p + 1] = cg
      raw[p + 2] = cb
      raw[p + 3] = 255
    }
  }
  // zlib header (0x78 0x01) + single stored DEFLATE block + Adler-32
  let s1 = 1, s2 = 0
  for (let i = 0; i < rawLen; i++) {
    s1 = (s1 + raw[i]!) % 65521
    s2 = (s2 + s1) % 65521
  }
  const adler = ((s2 << 16) | s1) >>> 0
  const z = new Uint8Array(2 + 5 + rawLen + 4)
  z[0] = 0x78; z[1] = 0x01
  z[2] = 0x01
  z[3] = rawLen & 0xff; z[4] = (rawLen >>> 8) & 0xff
  const nlen = (~rawLen) & 0xffff
  z[5] = nlen & 0xff; z[6] = (nlen >>> 8) & 0xff
  z.set(raw, 7)
  const ao = 7 + rawLen
  z[ao] = (adler >>> 24) & 0xff; z[ao + 1] = (adler >>> 16) & 0xff; z[ao + 2] = (adler >>> 8) & 0xff; z[ao + 3] = adler & 0xff

  const crc32 = (buf: Uint8Array): number => {
    let c = 0xffffffff
    for (let i = 0; i < buf.length; i++) {
      c ^= buf[i]!
      for (let k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1)
    }
    return (c ^ 0xffffffff) >>> 0
  }
  const u32 = (arr: Uint8Array, off: number, val: number) => {
    arr[off] = (val >>> 24) & 0xff; arr[off + 1] = (val >>> 16) & 0xff
    arr[off + 2] = (val >>> 8) & 0xff; arr[off + 3] = val & 0xff
  }
  const chunk = (tag: string, data: Uint8Array): Uint8Array => {
    const out = new Uint8Array(12 + data.length)
    u32(out, 0, data.length)
    for (let i = 0; i < 4; i++) out[4 + i] = tag.charCodeAt(i)
    out.set(data, 8)
    u32(out, 8 + data.length, crc32(out.subarray(4, 8 + data.length)))
    return out
  }
  const ihdr = new Uint8Array(13)
  u32(ihdr, 0, w); u32(ihdr, 4, h); ihdr[8] = 8; ihdr[9] = 6
  const sig = new Uint8Array([137, 80, 78, 71, 13, 10, 26, 10])
  const c1 = chunk('IHDR', ihdr), c2 = chunk('IDAT', z), c3 = chunk('IEND', new Uint8Array(0))
  const png = new Uint8Array(sig.length + c1.length + c2.length + c3.length)
  png.set(sig, 0); png.set(c1, sig.length); png.set(c2, sig.length + c1.length); png.set(c3, sig.length + c1.length + c2.length)
  return png
}

const QUAD_PNG = makeQuadPng()

interface MetricRow {
  idx: number
  node: string
  cost: string
}

const ROWS: MetricRow[] = Array.from({ length: 400 }, (_, i) => ({
  idx: i,
  node: `edge-gw-${String(i).padStart(3, '0')}.internal`,
  cost: `${(i * 3) % 47 + 2} ms`,
}))

const COLS: Column<MetricRow>[] = [
  { title: '序号', text: r => `#${r.idx}`, width: 56 },
  { title: '服务节点', key: 'node' },
  { title: '耗时', key: 'cost', width: 68, class: 'text-right' },
]

const CHANNELS: SelectOption<string>[] = [
  { label: '通道甲', value: 'alpha' },
  { label: '通道乙', value: 'beta' },
]

const badgeA = ref(10)
const badgeB = ref(20)
const cells = ref([1, 2, 3, 4, 5])
const wrapExpanded = ref(false)
const showMedia = ref(true)
const channel = ref('alpha')
const query = ref('')
const modalText = ref('')
const dlgOpen = ref(false)
const splitSize = ref(430)
const isDark = ref(false)
const glassOn = ref(false)
const glassState = ref('none')
const pulseBox = useTemplateRef<NodeHandle>('pulseBox')
const animate = useAnimate()

function bumpA() {
  badgeA.value++
}
function bumpAB() {
  badgeA.value++
  badgeB.value++
}
function bumpFive() {
  cells.value = cells.value.map(v => v + 1)
}
function toggleTheme() {
  isDark.value = !isDark.value
  setTheme(isDark.value ? 'dark' : 'light')
}
async function toggleGlass() {
  glassOn.value = !glassOn.value
  const mode = glassOn.value ? 'mica' : 'none'
  const ok = await setWindowBackdrop(mode)
  glassState.value = `${mode}:${ok ? 1 : 0}`
}
async function triggerPulse() {
  await animate(pulseBox, {
    from: { backgroundColor: '#fde047', scale: 1.06 },
    duration: 120,
    easing: 'ease-out',
  })
}
</script>

<template>
  <View class="col grow gap-8 p-10 bg-surface">
    <View class="row items-center justify-between gap-6">
      <View class="row items-center gap-6">
        <View class="px-8 py-4 rounded-6 bg-accent">
          <Text class="text-#ffffff font-mono bold">{{ `徽章A:${badgeA}` }}</Text>
        </View>
        <Button @click="bumpA">单改A</Button>
        <Button @click="bumpAB">双角AB</Button>
        <Button @click="bumpFive">五处并改</Button>
        <Button @click="wrapExpanded = !wrapExpanded">文本扩行</Button>
        <Button @click="showMedia = !showMedia">显隐矢量</Button>
        <Button @click="dlgOpen = true">弹窗</Button>
        <Button @click="toggleTheme">切主题</Button>
        <Button @click="toggleGlass">切毛玻璃</Button>
      </View>
      <View class="row items-center gap-6">
        <Select v-model="channel" :options="CHANNELS" aria-label="通道选择" />
        <Tooltip content="黄金像素浮层提示" :delay="0">
          <Button @click="triggerPulse">脉冲高亮</Button>
        </Tooltip>
        <Input v-model="query" placeholder="输入检索…" class="w-110 font-mono" />
      </View>
    </View>

    <View class="row items-center justify-between px-4">
      <View v-for="(v, idx) in cells" :key="idx" class="px-8 py-2 rounded-4 border-1 border-line bg-panel">
        <Text class="font-mono">{{ `格${idx + 1}:${v}` }}</Text>
      </View>
    </View>

    <Split v-model:size="splitSize" :min="260" :min-second="260" class="grow">
      <template #first>
        <View class="col grow gap-8 p-10 rounded-8 border-1 border-line bg-panel">
          <View ref="pulseBox" class="col gap-4 p-8 rounded-6 border-1 border-line bg-surface">
            <Text class="bold">黄金基线卡片</Text>
            <RichText class="text-14">状态 <Span color="#ef4444" bold>告警</Span> · 延迟 <Span background-color="#fde047" color="#0f172a" mono>12.5ms</Span> 🚀</RichText>
          </View>

          <View class="col gap-4 p-8 rounded-6 border-1 border-line bg-surface">
            <Text class="w-260 wrap">{{ wrapExpanded ? '多行扩容文本已展开，自动向下推挤下方跟随兄弟节点并把新旧包围盒全部纳入脏矩形裁剪区域' : '短摘要单行' }}</Text>
            <Text class="text-muted">下方跟随节点</Text>
          </View>

          <View class="row items-center gap-12 p-8 rounded-6 border-1 border-line bg-surface">
            <View v-show="showMedia" class="row items-center gap-10">
              <Svg d="M4 12L10 18L20 6" viewBox="0 0 24 24" :stroke-width="2.5" class="w-28 h-28" :style="{ color: '#059669' }" aria-label="对勾矢量" />
              <Image :src="QUAD_PNG" fit="cover" class="w-48 h-32 rounded-8 border-1 border-line" alt="黄金棋盘图" />
            </View>
            <View class="px-8 py-4 rounded-6 bg-control" hover-class="bg-accent">
              <Text>悬停测试块</Text>
            </View>
            <Text class="font-mono text-muted">{{ glassState }}</Text>
          </View>

          <ScrollView class="h-80 rounded-6 border-1 border-line p-6 bg-surface">
            <View class="col gap-4">
              <Text v-for="i in 10" :key="i">{{ `滚动项 ${i}` }}</Text>
            </View>
          </ScrollView>
        </View>
      </template>

      <template #second>
        <View class="col grow gap-8 p-8 rounded-8 border-1 border-line bg-panel">
          <VirtualTable :columns="COLS" :rows="ROWS" :row-height="26" class="grow" />
          <View class="row items-center justify-between">
            <Text class="text-muted">{{ `当前通道:${channel}` }}</Text>
            <View class="px-8 py-4 rounded-6 bg-accent">
              <Text class="text-#ffffff font-mono bold">{{ `徽章B:${badgeB}` }}</Text>
            </View>
          </View>
        </View>
      </template>
    </Split>

    <Dialog v-model:open="dlgOpen" title="增量重绘模态框" :width="360">
      <View class="col gap-8">
        <Text>验证模态遮罩缩放进出场零像素残影</Text>
        <Input v-model="modalText" placeholder="模态输入…" class="w-280" />
        <View class="row justify-end gap-6">
          <Button @click="dlgOpen = false">关闭弹窗</Button>
        </View>
      </View>
    </Dialog>
  </View>
</template>
