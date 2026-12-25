<script setup lang="ts">
import { computed, onBeforeUnmount, provide, ref, watch } from 'vue'
import {
  Button, clipboard, defineTheme, Dialog, flushPersistedState, fs, Icon, Image, Input, openFilesDialog,
  quitApp, saveFileDialog, Select, setTheme, setWindowTitle, showMenu, showWindow, Split, Text, toggleWindow, Tooltip,
  useFileDrop, useGlobalHotkey, useHotkey, useTray, useViewport, useWindowPersist, View, VirtualTable,
  type Column, type InputHandle, type PointerModifiers, type SelectOption, type VirtualTableHandle,
} from '@kuaw/vue'
import { append, clear, formatCurl, formatPayload, packets, parseCaptureJson, replacePackets, type Packet } from './packets'
import { pausedKey } from './keys'
import { PacketDetail } from './PacketDetail'
import { SummaryBar } from './SummaryBar'

defineTheme('light', { ok: '#15803d', bad: '#dc2626', warn: '#d97706', select: '#dbeafe' })
defineTheme('dark', { ok: '#4ade80', bad: '#f87171', warn: '#fbbf24', select: '#1e3a5f' })

// 75B 4×2 RGBA 主题蓝徽标位图（零第三方解码库，直接走 OS 原生 ImageIO / WIC / GdkPixbuf / BitmapFactory 并由 Yoga 按 2:1 固有纵横比自动推导高度）
const PROBE_BADGE_PNG = 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAQAAAACCAYAAAB/qH1jAAAAEklEQVR42mNQTX79HxkzoAsAAEBpE5FA8lD+AAAAAElFTkSuQmCC'

type MethodFilter = 'ALL' | Packet['method']
const METHOD_OPTIONS: readonly SelectOption<MethodFilter>[] = [
  { label: '全部方法', value: 'ALL' },
  { label: 'GET', value: 'GET' },
  { label: 'POST', value: 'POST' },
  { label: 'PUT', value: 'PUT' },
  { label: 'DELETE', value: 'DELETE' },
]
const DRAFT_METHODS: readonly SelectOption<Packet['method']>[] = [
  { label: 'GET', value: 'GET' },
  { label: 'POST', value: 'POST' },
  { label: 'PUT', value: 'PUT' },
  { label: 'DELETE', value: 'DELETE' },
]

const vp = useViewport()
const searchInput = ref<InputHandle | null>(null)
const tableRef = ref<VirtualTableHandle<Packet> | null>(null)
const keyword = ref(''), methodFilter = ref<MethodFilter>('ALL'), paused = ref(false), dark = ref(false), picked = ref(-1)
const selectedRows = ref<number[]>([])
const splitWidth = ref(600), splitHeight = ref(340), ctxNote = ref(''), onlyErr = ref(false), live = ref(false), sortRev = ref(0)
const composeOpen = ref(false), draftMethod = ref<Packet['method']>('POST'), draftUrl = ref(''), draftStatus = ref('200')
const splitSize = computed({
  get: () => (vp.compact ? splitHeight.value : splitWidth.value),
  set: v => {
    if (vp.compact) splitHeight.value = v
    else splitWidth.value = v
  },
})
provide(pausedKey, paused)

let streamTimer: ReturnType<typeof setInterval> | null = null
function stopStream() {
  if (streamTimer !== null) {
    clearInterval(streamTimer)
    streamTimer = null
  }
  live.value = false
}
function toggleLive() {
  if (live.value) return stopStream()
  live.value = true
  // 50 条/秒实时抓包流（每 100 ms 批量灌入 5 条），暂停抓包时自动挂起
  streamTimer = setInterval(() => {
    if (!paused.value) append(5)
  }, 100)
}
onBeforeUnmount(stopStream)

const shown = computed(() => {
  const k = keyword.value.trim()
  let list = packets.value
  if (methodFilter.value !== 'ALL') list = list.filter(p => p.method === methodFilter.value)
  if (onlyErr.value) list = list.filter(p => p.status >= 400)
  if (k) list = list.filter(p => p.url.includes(k))
  return list
})
const errors = computed(() => shown.value.filter(p => p.status >= 400).length)
const latencyTrend = computed(() => shown.value.slice(0, 96).map(p => p.ms))
const currentPacket = computed(() => {
  void sortRev.value
  if (picked.value < 0) return undefined
  return tableRef.value?.rowAt(picked.value) ?? shown.value[picked.value]
})

watch([() => shown.value.length, () => packets.value.length, paused, live], ([m, tot, isPaused, isLive]) => {
  const tag = isPaused ? ' · 已暂停' : isLive ? ' · 实时流' : ''
  void setWindowTitle(`报文工作台 · ${m}/${tot} 条${tag}`)
})

const columns: Column<Packet>[] = [
  { title: '方法', key: 'method', pinned: 'left', width: 56, minWidth: 44, maxWidth: 140, resizable: true, sortable: true, class: 'text-accent bold' },
  { title: '请求地址', key: 'url', sortable: true },
  { title: '状态', text: p => String(p.status), width: 52, minWidth: 44, maxWidth: 120, resizable: true, sortable: (a, b) => a.status - b.status, class: 'text-ok text-right', cellClass: p => (p.status >= 400 ? 'text-bad bold' : undefined) },
  { title: '耗时', text: p => `${p.ms} ms`, width: 76, minWidth: 56, maxWidth: 180, resizable: true, sortable: (a, b) => a.ms - b.ms, class: 'text-muted text-right' },
]

function toggle() {
  const before = paused.value
  paused.value = !before
}
function flip() {
  dark.value = !dark.value
  setTheme(dark.value ? 'dark' : 'light')
}
function clearAll() {
  picked.value = -1
  selectedRows.value = []
  clear()
}
function openCompose() {
  draftMethod.value = 'POST'
  draftUrl.value = ''
  draftStatus.value = '200'
  composeOpen.value = true
}
function submitDraft() {
  const rawPath = draftUrl.value.trim() || '/v1/probe/health'
  const normUrl = rawPath.startsWith('/') ? `${['probe', 'internal'].join('.')}${rawPath}` : rawPath
  const code = Math.min(599, Math.max(100, Number.parseInt(draftStatus.value.trim(), 10) || 200))
  const nextId = packets.value.reduce((mx, p) => (p.id > mx ? p.id : mx), 0) + 1
  const created: Packet = { id: nextId, method: draftMethod.value, url: normUrl, status: code, ms: 12 }
  replacePackets([created, ...packets.value])
  composeOpen.value = false
  picked.value = 0
  tableRef.value?.setSelection([0])
  tableRef.value?.scrollTo(0)
  sortRev.value++
  ctxNote.value = `已新建探测报文 #${nextId} ${created.method} ${created.url}`
}
async function copyCurl(row: Packet) {
  await clipboard.writeText(formatCurl(row))
  ctxNote.value = `已复制 #${row.id} cURL 到剪贴板`
}
async function copyTableSelection(format: 'tsv' | 'csv') {
  const n = (await tableRef.value?.copySelection(format)) ?? 0
  if (n > 0) ctxNote.value = `已复制 ${n} 条记录 (${format.toUpperCase()}) 到剪贴板`
}
async function exportCapture(rows: readonly Packet[], defaultName: string) {
  const target = await saveFileDialog({ title: '导出抓包记录', defaultName, extensions: ['json'] })
  if (!target) return
  const ok = fs.writeText(target, JSON.stringify(rows, null, 2))
  ctxNote.value = ok ? `已导出 ${rows.length} 条至 ${target.split(/[/\\]/).at(-1)}` : '导出文件失败'
}
function importCaptureFiles(files: readonly string[]) {
  const jsonFiles = files.filter(f => f.toLowerCase().endsWith('.json'))
  if (!jsonFiles.length) {
    ctxNote.value = '导入失败：仅支持 .json 抓包文件'
    return
  }
  const merged: Packet[] = []
  for (const src of jsonFiles) {
    const raw = fs.readText(src)
    const parsed = raw ? parseCaptureJson(raw) : null
    if (!parsed) {
      ctxNote.value = '导入失败：文件不是合法的抓包 JSON'
      return
    }
    merged.push(...parsed)
  }
  picked.value = -1
  selectedRows.value = []
  replacePackets(merged)
  ctxNote.value = `已导入 ${merged.length} 条抓包记录${jsonFiles.length > 1 ? `（${jsonFiles.length} 个文件）` : ''}`
}
async function importCapture() {
  const files = await openFilesDialog({ title: '导入抓包记录', extensions: ['json'] })
  if (!files.length) return
  importCaptureFiles(files)
}
const { dragging: fileDragging } = useFileDrop(files => importCaptureFiles(files), {
  enabled: () => !composeOpen.value,
})
function onRowPicked(index: number, _row: Packet, mods: PointerModifiers) {
  if (mods.modKey && !mods.shiftKey && !selectedRows.value.includes(index)) {
    picked.value = selectedRows.value.at(-1) ?? -1
  } else {
    picked.value = index
  }
  sortRev.value++
}
async function onRowCtx(index: number, row: Packet, pos: { x: number; y: number }) {
  picked.value = index
  sortRev.value++
  const selCount = Math.max(1, selectedRows.value.length)
  ctxNote.value = `右键菜单 #${index} ${row.method} (${Math.round(pos.x)},${Math.round(pos.y)})`
  const act = await showMenu([
    { id: 'copy-curl', label: '复制 cURL 命令', shortcut: '⌘C' },
    { id: 'copy-url', label: '复制请求 URL' },
    { id: 'copy-json', label: '复制响应载荷 JSON' },
    { id: 'copy-tsv', label: selCount > 1 ? `复制已选 ${selCount} 行为 TSV` : '复制当前行为 TSV' },
    { id: 'copy-csv', label: selCount > 1 ? `复制已选 ${selCount} 行为 CSV` : '复制当前行为 CSV' },
    { separator: true },
    { id: 'toggle-errors', label: '仅看 4xx/5xx 异常请求', checked: onlyErr.value },
    { id: 'export-one', label: '导出当前报文 (.json)…' },
    { id: 'export-all', label: `导出当前匹配列表 (${shown.value.length} 条)…`, disabled: shown.value.length === 0 },
  ], pos)
  if (act === 'copy-curl') await copyCurl(row)
  else if (act === 'copy-url') { await clipboard.writeText(row.url); ctxNote.value = `已复制 URL ${row.url}` }
  else if (act === 'copy-json') { await clipboard.writeText(formatPayload(row)); ctxNote.value = `已复制 #${row.id} JSON` }
  else if (act === 'copy-tsv') await copyTableSelection('tsv')
  else if (act === 'copy-csv') await copyTableSelection('csv')
  else if (act === 'toggle-errors') onlyErr.value = !onlyErr.value
  else if (act === 'export-one') await exportCapture([row], `packet-${row.id}.json`)
  else if (act === 'export-all') await exportCapture(shown.value, 'capture-export.json')
}

function selectRow(next: number) {
  const len = shown.value.length
  if (!len) { picked.value = -1; tableRef.value?.clearSelection(); return }
  const idx = Math.max(0, Math.min(len - 1, next))
  picked.value = idx
  tableRef.value?.setSelection([idx])
  sortRev.value++
  tableRef.value?.scrollTo(Math.max(0, idx - 3))
}
function onFilterEnter() {
  if (shown.value.length > 0 && (picked.value < 0 || picked.value >= shown.value.length)) {
    selectRow(0)
  }
  void searchInput.value?.blur()
}

// 工作台键盘快捷键与 2 万行大表全键盘游标导航（⌘K/Ctrl+K 或 / 聚焦搜索，⌘N 新建探测报文，↑/↓/PgUp/PgDn/Home/End 翻阅，⌘A 全选，⌘C 复制 cURL 或多选 TSV，Esc 清除）
useHotkey(['Mod+K', '/'], () => { void searchInput.value?.focus() }, { enabled: () => !composeOpen.value })
useHotkey('Mod+N', () => { openCompose() }, { enabled: () => !composeOpen.value })
useHotkey('ArrowDown', () => selectRow(picked.value < 0 ? 0 : picked.value + 1), { enabled: () => !composeOpen.value })
useHotkey('ArrowUp', () => selectRow(picked.value <= 0 ? 0 : picked.value - 1), { enabled: () => !composeOpen.value })
useHotkey('PageDown', () => selectRow(picked.value < 0 ? 10 : picked.value + 12), { enabled: () => !composeOpen.value })
useHotkey('PageUp', () => selectRow(picked.value < 0 ? 0 : picked.value - 12), { enabled: () => !composeOpen.value })
useHotkey('Home', () => selectRow(0), { enabled: () => !composeOpen.value })
useHotkey('End', () => selectRow(shown.value.length - 1), { enabled: () => !composeOpen.value })
useHotkey('Mod+A', () => {
  if (!shown.value.length) return
  tableRef.value?.selectAll()
  if (picked.value < 0) picked.value = 0
  ctxNote.value = `已全选 ${shown.value.length} 条记录`
}, { enabled: () => !composeOpen.value })
useHotkey('Mod+C', () => {
  if (selectedRows.value.length > 1) {
    void copyTableSelection('tsv')
    return
  }
  const row = currentPacket.value
  if (row) void copyCurl(row)
}, { enabled: () => !composeOpen.value })
useHotkey('Escape', () => {
  if (ctxNote.value) ctxNote.value = ''
  else if (selectedRows.value.length > 1) tableRef.value?.clearSelection()
  else if (picked.value >= 0) { picked.value = -1; tableRef.value?.clearSelection() }
}, { allowInInput: true })

// 系统状态栏托盘常驻、关闭隐藏拦截、系统级全局热键唤醒（Mod+Shift+K）与跨重启窗口几何持久化
useWindowPersist({ appName: 'kuaw-inspector' })
useGlobalHotkey('Mod+Shift+K', () => { void toggleWindow() }, { enabled: true })
useTray(() => ({
  title: 'kuaw',
  tooltip: paused.value ? '报文工作台（已暂停抓包）' : live.value ? '报文工作台（实时流运行中）' : '报文工作台（后台常驻）',
  closeToTray: true,
  items: [
    { id: 'show', label: '显示主工作台', shortcut: 'Mod+Shift+K' },
    { id: 'compose', label: '新建探测报文…', shortcut: 'Mod+N' },
    { separator: true },
    { id: 'toggle-pause', label: paused.value ? '继续抓包' : '暂停抓包', checked: paused.value },
    { id: 'toggle-errors', label: '仅看 4xx/5xx 异常', checked: onlyErr.value },
    { id: 'toggle-theme', label: '深色主题', checked: dark.value },
    { separator: true },
    { id: 'quit', label: '退出报文工作台' },
  ],
  onActivate: () => { void showWindow() },
  onCloseToTray: () => { ctxNote.value = '窗口已最小化至系统托盘（Mod+Shift+K 一键唤醒）' },
  onMenu: id => {
    if (id === 'show') void showWindow()
    else if (id === 'compose') { void showWindow(); openCompose() }
    else if (id === 'toggle-pause') toggle()
    else if (id === 'toggle-errors') onlyErr.value = !onlyErr.value
    else if (id === 'toggle-theme') flip()
    else if (id === 'quit') { flushPersistedState('kuaw-inspector'); void quitApp() }
  },
}))
</script>

<template>
  <View :class="vp.compact ? 'col grow gap-6 p-8 bg-surface' : 'col grow gap-8 p-12 bg-surface'">
    <View v-if="fileDragging" class="row items-center gap-6 px-10 py-6 rounded-6 bg-select border-1 border-accent">
      <Icon name="upload" :size="14" class="text-accent" />
      <Text class="text-12 text-accent bold">松开鼠标即可导入抓包 JSON 快照</Text>
    </View>
    <View class="col gap-6 px-10 py-8 rounded-6 border-1 border-line bg-panel">
      <View :class="vp.compact ? 'col gap-6' : 'row items-center justify-between gap-8'">
        <View :class="vp.compact ? 'row wrap items-center gap-6' : 'row items-center gap-6'">
          <Icon name="search" :size="15" class="text-muted" aria-label="搜索图标" />
          <Select v-model="methodFilter" :options="METHOD_OPTIONS" aria-label="请求方法筛选" class="w-88" />
          <Input
            ref="searchInput"
            v-model="keyword"
            placeholder="过滤请求 URL…"
            aria-label="过滤请求 URL"
            :class="vp.compact ? 'w-160 grow h-28 rounded-6 bg-field border-line' : 'w-164 h-28 rounded-6 bg-field border-line'"
            @enter="onFilterEnter"
          />
          <Button class="w-64 h-28 rounded-6" hover-class="bg-panel border-accent" @click="toggle">{{ paused ? '继续' : '暂停' }}</Button>
          <Button class="h-28 rounded-6" hover-class="bg-panel border-accent" @click="append(100)">再来 100 条</Button>
          <Button class="w-64 h-28 rounded-6" hover-class="bg-panel border-accent" @click="clearAll">清空</Button>
          <Button class="h-28 rounded-6" hover-class="bg-panel border-accent" @click="flip">{{ dark ? '浅色' : '深色' }}主题</Button>
        </View>
        <View :class="vp.compact ? 'row wrap items-center gap-6' : 'row items-center gap-6'">
          <View
            :class="live ? 'row items-center gap-4 px-8 h-26 rounded-6 bg-select border-1 border-accent' : 'row items-center gap-4 px-8 h-26 rounded-6 bg-control border-1 border-line'"
            hover-class="border-accent"
            @click="toggleLive"
          >
            <Icon name="activity" :size="13" :class="live ? 'text-accent' : 'text-muted'" />
            <Text :class="live ? 'text-12 text-accent bold' : 'text-12'">{{ live ? '实时流 50/s' : '开启实时流' }}</Text>
          </View>
          <View
            :class="onlyErr ? 'row items-center gap-4 px-8 h-26 rounded-6 bg-select border-1 border-accent' : 'row items-center gap-4 px-8 h-26 rounded-6 bg-control border-1 border-line'"
            hover-class="border-accent"
            @click="onlyErr = !onlyErr"
          >
            <Icon name="filter" :size="13" :class="onlyErr ? 'text-bad' : 'text-muted'" />
            <Text :class="onlyErr ? 'text-12 text-bad bold' : 'text-12'">仅异常</Text>
          </View>
          <Tooltip content="新建探测报文 (Mod+N)" placement="bottom">
            <View class="row items-center gap-4 px-8 h-26 rounded-6 bg-control border-1 border-line" hover-class="bg-surface border-accent" @click="openCompose">
              <Icon name="plus" :size="13" class="text-accent" />
              <Text class="text-12">新建</Text>
            </View>
          </Tooltip>
          <Tooltip content="导入 JSON 抓包文件" placement="bottom">
            <View class="row items-center gap-4 px-8 h-26 rounded-6 bg-control border-1 border-line" hover-class="bg-surface border-accent" @click="importCapture">
              <Icon name="upload" :size="13" class="text-accent" />
              <Text class="text-12">导入</Text>
            </View>
          </Tooltip>
          <Tooltip content="导出当前匹配记录" placement="bottom-end">
            <View class="row items-center gap-4 px-8 h-26 rounded-6 bg-control border-1 border-line" hover-class="bg-surface border-accent" @click="exportCapture(shown, 'capture.json')">
              <Icon name="download" :size="13" class="text-accent" />
              <Text class="text-12">导出</Text>
            </View>
          </Tooltip>
        </View>
      </View>
      <SummaryBar :matched="shown.length" :total="packets.length" :errors="errors" :latencies="latencyTrend" />
    </View>
    <Split
      v-model:size="splitSize"
      persist-key="inspector-main"
      persist-app="kuaw-inspector"
      :direction="vp.compact ? 'vertical' : 'horizontal'"
      :min="vp.compact ? 180 : 320"
      :min-second="vp.compact ? 150 : 240"
      aria-label="抓包列表与报文详情分栏"
      class="grow gap-6"
    >
      <View class="col grow rounded-6 border-1 border-line bg-panel">
        <VirtualTable
          ref="tableRef"
          class="grow bg-panel"
          multi-select
          v-model:selected-rows="selectedRows"
          :columns="columns" :rows="shown" :row-height="26"
          :selected="picked" selected-class="bg-select"
          @row-click="onRowPicked"
          @row-context="onRowCtx"
          @sort-change="sortRev++"
        />
      </View>
      <PacketDetail
        :packet="currentPacket"
        :index="picked"
        :note="ctxNote"
        @dismiss="ctxNote = ''"
        @copy-curl="copyCurl"
        @export-one="p => exportCapture([p], `packet-${p.id}.json`)"
      />
    </Split>

    <Dialog
      v-model:open="composeOpen"
      title="新建探测报文"
      description="构造一条自定义探测记录并插入列表首行，Tab 键焦点严格锁定在对话框内。"
      :width="420"
      :return-focus="searchInput"
    >
      <View class="col gap-10">
        <View class="row items-center gap-8 px-10 py-6 rounded-6 bg-surface border-1 border-line">
          <Image :src="PROBE_BADGE_PNG" fit="contain" alt="探测徽标" class="w-32 rounded-3" />
          <Text class="text-12 text-muted grow">OS 原生位图徽标（2:1 固有纵横比自动排版）</Text>
        </View>
        <View class="row items-center gap-8">
          <Select v-model="draftMethod" :options="DRAFT_METHODS" aria-label="新建请求方法" class="w-96" />
          <Input
            v-model="draftUrl"
            placeholder="探测路径，如 /v1/probe/health"
            aria-label="探测请求路径"
            class="grow h-28 rounded-6 bg-field border-line"
          />
        </View>
        <View class="row items-center justify-between gap-8">
          <Text class="text-12 text-muted">预期 HTTP 响应状态码</Text>
          <Input
            v-model="draftStatus"
            placeholder="状态码"
            aria-label="探测响应状态码"
            class="w-96 h-28 rounded-6 bg-field border-line"
            @enter="submitDraft"
          />
        </View>
      </View>
      <template #footer="{ close }">
        <Button class="w-72 h-28 rounded-6" hover-class="bg-surface border-accent" @click="close">取消</Button>
        <Button class="w-88 h-28 rounded-6 bg-select border-accent" hover-class="border-accent" @click="submitDraft">确认插入</Button>
      </template>
    </Dialog>
  </View>
</template>
