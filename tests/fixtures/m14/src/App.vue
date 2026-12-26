<script setup lang="ts">
import { computed, onMounted, ref } from 'vue'
import { Sparkline } from '@kuaw/charts'
import {
  Button, clipboard, defineTheme, fs, getSelectedText, hasExtension, Icon, Input,
  openDatabase, parseNdjson, Select, setTheme, Split, Text, useFileDrop, useGlobalHotkey,
  useHotkey, usePersistedState, useTray, useViewport, View, VirtualTable,
  type Column, type InputHandle, type SelectOption, type VirtualTableHandle,
} from '@kuaw/vue'
import { HarView } from './HarView.tsx'
import RuleModal from './RuleModal.vue'
import type { ProxyRule, TrafficEntry } from './types.ts'

defineTheme('light', { ok: '#15803d', bad: '#dc2626', select: '#dbeafe' })
defineTheme('dark', { ok: '#4ade80', bad: '#f87171', select: '#1e3a5f' })

const APP_ID = 'kuaw-m14-proxy-desk'
const METHOD_OPTS: SelectOption<string>[] = [
  { label: '全部方法', value: 'ALL' },
  { label: '仅看 GET', value: 'GET' },
  { label: '仅看 POST', value: 'POST' },
  { label: '仅看 DELETE', value: 'DELETE' },
]

const SEED: TrafficEntry[] = [
  {
    id: 1,
    method: 'GET',
    host: 'api.edge.internal',
    path: '/v1/session/profile',
    status: 200,
    ms: 11,
    reqHeaders: 'Authorization: Bearer tok_live_998877\nAccept: application/json',
    resBody: '{"uid":"u_1001","plan":"pro","ok":true}',
  },
  {
    id: 2,
    method: 'POST',
    host: 'api.edge.internal',
    path: '/v1/checkout/submit',
    status: 502,
    ms: 164,
    reqHeaders: 'X-Request-Id: req_bad_502\nContent-Type: application/json',
    resBody: '{"error":"upstream_timeout","retryable":true,"code":502}',
  },
  {
    id: 3,
    method: 'DELETE',
    host: 'cache.edge.internal',
    path: '/v1/cache/purges',
    status: 204,
    ms: 6,
    reqHeaders: 'X-Admin-Key: adm_key_42',
    resBody: '{"purged":12,"ok":true}',
  },
]

const vp = useViewport()
const searchRef = ref<InputHandle | null>(null)
const tableRef = ref<VirtualTableHandle<TrafficEntry> | null>(null)

const entries = ref<TrafficEntry[]>([...SEED])
const rules = ref<ProxyRule[]>([
  { id: 1, pattern: '/v1/session/*', action: 'PROXY', target: 'upstream-session:7001' },
])
const keyword = ref('')
const methodFilter = usePersistedState<string>('filter:method', 'ALL', { appName: APP_ID })
const fontSize = usePersistedState<number>('detail:fontSize', 12, { appName: APP_ID })
const dark = ref(false)
const picked = ref(0)
const ruleModalOpen = ref(false)
const statusBanner = ref('就绪')
const bgHotkeyHits = ref(0)
const sqliteSavedCount = ref(0)

function matchRuleFor(path: string): string | undefined {
  for (const r of rules.value) {
    const prefix = r.pattern.replace(/\*.*$/, '')
    if (path.startsWith(prefix)) return `${r.action} ${r.pattern} -> ${r.target}`
  }
  return undefined
}

const filtered = computed(() => {
  const k = keyword.value.trim().toLowerCase()
  const m = methodFilter.value
  return entries.value.filter(e => {
    if (m !== 'ALL' && e.method !== m) return false
    if (!k) return true
    return e.host.toLowerCase().includes(k) || e.path.toLowerCase().includes(k) || String(e.status).includes(k)
  })
})

const current = computed(() => {
  const list = filtered.value
  if (!list.length) return undefined
  const idx = Math.max(0, Math.min(list.length - 1, picked.value))
  const item = list[idx]
  return item ? { ...item, matchedRule: item.matchedRule ?? matchRuleFor(item.path) } : undefined
})

const latencies = computed(() => filtered.value.slice(-24).map(e => e.ms))

const columns: Column<TrafficEntry>[] = [
  { title: '#', key: 'id', width: 48, pinned: 'left', sortable: true, class: 'text-muted text-right font-mono' },
  { title: '方法', key: 'method', width: 64, pinned: 'left', class: 'bold font-mono' },
  { title: '域名', key: 'host', width: 132, resizable: true },
  { title: '路径', key: 'path', sortable: true },
  {
    title: '状态',
    text: r => String(r.status),
    width: 54,
    pinned: 'right',
    sortable: true,
    class: 'text-ok text-right font-mono',
    cellClass: r => (r.status >= 400 ? 'text-bad bold' : undefined),
  },
  { title: '耗时', text: r => `${r.ms}ms`, width: 64, pinned: 'right', sortable: true, class: 'text-muted text-right font-mono' },
]

function parseHarContent(raw: string): TrafficEntry[] {
  const doc = JSON.parse(raw)
  const list = Array.isArray(doc?.log?.entries) ? doc.log.entries : (Array.isArray(doc) ? doc : [])
  let nextId = entries.value.reduce((mx, x) => Math.max(mx, x.id), 0) + 1
  const out: TrafficEntry[] = []
  for (const it of list) {
    if (it?.request?.url) {
      const u = new URL(it.request.url)
      const hdrs = Array.isArray(it.request.headers)
        ? it.request.headers.map((h: any) => `${h.name}: ${h.value}`).join('\n')
        : ''
      out.push({
        id: nextId++,
        method: String(it.request.method ?? 'GET').toUpperCase(),
        host: u.host,
        path: `${u.pathname}${u.search}`,
        status: Number(it.response?.status ?? 200),
        ms: Math.max(1, Math.round(Number(it.time ?? 5))),
        reqHeaders: hdrs || 'Accept: */*',
        resBody: String(it.response?.content?.text ?? '{}'),
      })
    } else if (it?.path) {
      out.push({
        id: Number(it.id ?? nextId++),
        method: String(it.method ?? 'GET').toUpperCase(),
        host: String(it.host ?? 'edge.internal'),
        path: String(it.path),
        status: Number(it.status ?? 200),
        ms: Number(it.ms ?? 4),
        reqHeaders: String(it.reqHeaders ?? 'Accept: */*'),
        resBody: String(it.resBody ?? '{}'),
      })
    }
  }
  return out
}

function parseRulesText(raw: string): ProxyRule[] {
  let nextId = rules.value.reduce((mx, x) => Math.max(mx, x.id), 0) + 1
  const out: ProxyRule[] = []
  for (const line of raw.split(/\r?\n/)) {
    const clean = line.trim()
    if (!clean || clean.startsWith('#')) continue
    const [pattern, actionRaw, target] = clean.split(/\s+/)
    if (!pattern || !actionRaw) continue
    const act = actionRaw.toUpperCase()
    const action = act === 'BLOCK' ? 'BLOCK' : act === 'MOCK' ? 'MOCK' : 'PROXY'
    out.push({ id: nextId++, pattern, action, target: target ?? 'direct' })
  }
  return out
}

const { dragging: isDropOver } = useFileDrop(
  files => {
    let addedEntries = 0, addedRules = 0
    for (const file of files) {
      const raw = fs.readText(file)
      if (!raw) continue
      if (file.endsWith('.rules')) {
        const rs = parseRulesText(raw)
        rules.value = [...rules.value, ...rs]
        addedRules += rs.length
      } else {
        try {
          const es = parseHarContent(raw)
          entries.value = [...entries.value, ...es]
          addedEntries += es.length
        } catch {
          statusBanner.value = '导入文件解析失败'
        }
      }
    }
    if (addedEntries > 0 || addedRules > 0) {
      picked.value = Math.max(0, filtered.value.length - 1)
      statusBanner.value = `已导入报文 ${addedEntries} 条、规则 ${addedRules} 条`
    }
  },
  { extensions: ['har', 'json', 'rules'], enabled: () => !ruleModalOpen.value },
)

async function pullNdjsonStream(endpoint: string) {
  try {
    const res = await fetch(endpoint)
    if (!res.ok || !res.body) {
      statusBanner.value = `流失败 ${res.status}`
      return
    }
    let count = 0
    let nextId = entries.value.reduce((mx, x) => Math.max(mx, x.id), 0) + 1
    const incoming: TrafficEntry[] = []
    for await (const item of parseNdjson<any>(res.body)) {
      incoming.push({
        id: Number(item.id ?? nextId++),
        method: String(item.method ?? 'GET'),
        host: String(item.host ?? 'stream.internal'),
        path: String(item.path ?? '/stream'),
        status: Number(item.status ?? 200),
        ms: Number(item.ms ?? 3),
        reqHeaders: String(item.reqHeaders ?? 'X-Stream: ndjson'),
        resBody: String(item.resBody ?? '{"stream":true}'),
      })
      count++
    }
    if (incoming.length) {
      entries.value = [...entries.value, ...incoming]
      statusBanner.value = `实时流已拉取 ${count} 条`
    }
  } catch (err) {
    statusBanner.value = `流异常 ${(err as Error).message}`
  }
}

async function saveSqliteSnapshot() {
  if (!hasExtension('sqlite')) {
    statusBanner.value = '未启用 sqlite 扩展'
    return
  }
  const dbFile = `${fs.dataDir(APP_ID)}/sessions.db`
  fs.mkdir(fs.dataDir(APP_ID))
  const db = await openDatabase(dbFile)
  try {
    await db.exec(`
      CREATE TABLE IF NOT EXISTS traffic (
        id INTEGER PRIMARY KEY,
        method TEXT NOT NULL,
        host TEXT NOT NULL,
        path TEXT NOT NULL,
        status INTEGER NOT NULL,
        ms INTEGER NOT NULL,
        req_headers TEXT NOT NULL,
        res_body TEXT NOT NULL
      );
      CREATE TABLE IF NOT EXISTS proxy_rules (
        id INTEGER PRIMARY KEY,
        pattern TEXT NOT NULL,
        action TEXT NOT NULL,
        target TEXT NOT NULL
      );
      DELETE FROM traffic;
      DELETE FROM proxy_rules;
    `)
    await db.batch(
      'INSERT INTO traffic (id, method, host, path, status, ms, req_headers, res_body) VALUES (?, ?, ?, ?, ?, ?, ?, ?)',
      entries.value.map(e => [e.id, e.method, e.host, e.path, e.status, e.ms, e.reqHeaders, e.resBody]),
    )
    await db.batch(
      'INSERT INTO proxy_rules (id, pattern, action, target) VALUES (?, ?, ?, ?)',
      rules.value.map(r => [r.id, r.pattern, r.action, r.target]),
    )
    const countRows = await db.query<{ total: number }>('SELECT COUNT(*) AS total FROM traffic')
    const total = countRows[0]?.total ?? 0
    sqliteSavedCount.value = total
    statusBanner.value = `SQLite 已落盘 ${total} 条报文与 ${rules.value.length} 条规则`
  } finally {
    await db.close()
  }
}

async function restoreSqliteSnapshot() {
  if (!hasExtension('sqlite')) return
  const dbFile = `${fs.dataDir(APP_ID)}/sessions.db`
  if (!fs.exists(dbFile)) return
  const db = await openDatabase(dbFile)
  try {
    const tRows = await db.query<{
      id: number; method: string; host: string; path: string; status: number; ms: number; req_headers: string; res_body: string
    }>('SELECT id, method, host, path, status, ms, req_headers, res_body FROM traffic ORDER BY id ASC')
    const rRows = await db.query<ProxyRule>('SELECT id, pattern, action, target FROM proxy_rules ORDER BY id ASC')
    if (tRows.length) {
      entries.value = tRows.map(r => ({
        id: r.id, method: r.method, host: r.host, path: r.path, status: r.status, ms: r.ms,
        reqHeaders: r.req_headers, resBody: r.res_body,
      }))
      sqliteSavedCount.value = tRows.length
    }
    if (rRows.length) rules.value = rRows
    if (tRows.length || rRows.length) {
      statusBanner.value = `已从 SQLite 恢复 ${tRows.length} 条报文与 ${rRows.length} 条规则`
    }
  } catch {
    // 首次启动尚无表结构时忽略
  } finally {
    await db.close()
  }
}

function onAddRule(rule: ProxyRule) {
  rules.value = [...rules.value, rule]
  statusBanner.value = `已保存规则 ${rule.action} ${rule.pattern}`
}

function deleteSelected() {
  const cur = current.value
  if (!cur) return
  entries.value = entries.value.filter(e => e.id !== cur.id)
  picked.value = Math.max(0, Math.min(picked.value, filtered.value.length - 1))
  bgHotkeyHits.value++
  statusBanner.value = `已删除 #${cur.id}`
}

async function copySmart() {
  const sel = await getSelectedText()
  if (sel) {
    await clipboard.writeText(sel)
    statusBanner.value = `已复制选区 (${sel.length})`
    return
  }
  const cur = current.value
  if (cur) {
    await clipboard.writeText(`curl -X ${cur.method} ${cur.host}${cur.path}`)
    statusBanner.value = `已复制 cURL #${cur.id}`
  }
}

function toggleDark() {
  dark.value = !dark.value
  setTheme(dark.value ? 'dark' : 'light')
}

useTray(() => ({
  title: 'ProxyDesk',
  tooltip: `代理工作台 · ${entries.value.length} 条记录`,
  closeToTray: true,
  items: [
    { id: 'new-rule', label: '新建规则…' },
    { separator: true },
    { id: 'dark', label: '深色外观', checked: dark.value },
  ],
  onMenu(id) {
    if (id === 'new-rule') ruleModalOpen.value = true
    else if (id === 'dark') toggleDark()
  },
}))

useGlobalHotkey('Mod+Shift+P', () => {
  statusBanner.value = '全局唤醒触发'
})

// 背景工作台快捷键：当 <Dialog> 模态框打开时必须被自动隔离，绝不篡改底层选中行或误删记录
useHotkey(['Mod+K', '/'], () => {
  bgHotkeyHits.value++
  void searchRef.value?.focus()
})
useHotkey('ArrowDown', () => {
  bgHotkeyHits.value++
  if (filtered.value.length > 0) picked.value = Math.min(filtered.value.length - 1, picked.value + 1)
})
useHotkey('ArrowUp', () => {
  bgHotkeyHits.value++
  if (filtered.value.length > 0) picked.value = Math.max(0, picked.value - 1)
})
useHotkey(['Delete', 'Backspace'], () => {
  deleteSelected()
})
useHotkey('Mod+N', () => {
  ruleModalOpen.value = true
})
useHotkey('Mod++', () => {
  fontSize.value = Math.min(20, fontSize.value + 1)
  statusBanner.value = `字号放大至 ${fontSize.value}px`
})
useHotkey('Mod+-', () => {
  fontSize.value = Math.max(10, fontSize.value - 1)
  statusBanner.value = `字号缩小至 ${fontSize.value}px`
})

onMounted(async () => {
  await restoreSqliteSnapshot()
  const streamEndpoint = (globalThis as any).__M14_STREAM_ENDPOINT__ as string | undefined
  if (streamEndpoint) await pullNdjsonStream(streamEndpoint)
})
</script>

<template>
  <View :class="vp.compact ? 'col grow gap-6 p-8 bg-surface' : 'col grow gap-8 p-10 bg-surface'">
    <View v-if="isDropOver" class="row items-center px-10 py-6 rounded-6 border-1 border-accent bg-select">
      <Text class="text-12 text-accent bold">松手即可导入 .har 抓包归档或 .rules 代理规则文件</Text>
    </View>

    <View class="row wrap items-center justify-between gap-8 px-10 py-8 rounded-6 border-1 border-line bg-panel">
      <View class="row wrap items-center gap-6">
        <Icon name="search" :size="14" class="text-muted" aria-hidden />
        <Input
          ref="searchRef"
          v-model="keyword"
          placeholder="搜索域名 / 路径 / 状态码…"
          aria-label="搜索抓包记录"
          class="w-180 h-28 rounded-6"
        />
        <Button class="h-28 rounded-6" @click="ruleModalOpen = true">新建规则</Button>
        <Button class="h-28 rounded-6" @click="saveSqliteSnapshot">保存快照</Button>
        <Button class="h-28 rounded-6" @click="copySmart">智能复制</Button>
        <Button class="h-28 rounded-6" @click="toggleDark">{{ dark ? '浅色' : '深色' }}</Button>
      </View>

      <View class="row items-center gap-8">
        <Sparkline :data="latencies" :width="88" :height="22" class="text-accent" />
        <Text class="text-11 text-muted font-mono">
          {{ `条目=${filtered.length}/${entries.length} 规则=${rules.length} BGKEY=${bgHotkeyHits} DB=${sqliteSavedCount}` }}
        </Text>
        <Select
          v-model="methodFilter"
          :options="METHOD_OPTS"
          :dropdown-width="132"
          :transition="false"
          aria-label="方法筛选"
          class="w-104"
        />
      </View>
    </View>

    <Split
      persist-key="m14-proxy-split"
      :default-size="vp.compact ? 220 : 520"
      :direction="vp.compact ? 'vertical' : 'horizontal'"
      :min="vp.compact ? 140 : 260"
      :min-second="vp.compact ? 140 : 240"
      aria-label="流量瀑布与报文详情分栏"
      class="grow gap-6"
    >
      <View class="col grow rounded-6 border-1 border-line bg-panel">
        <VirtualTable
          ref="tableRef"
          class="grow bg-panel"
          :columns="columns"
          :rows="filtered"
          :row-height="26"
          :selected="picked"
          multi-select
          selected-class="bg-select"
          @row-click="picked = $event"
        />
      </View>

      <HarView :entry="current" :keyword="keyword" :font-size="fontSize" />
    </Split>

    <View class="row items-center justify-between px-10 py-4 rounded-5 border-1 border-line bg-panel">
      <Text class="text-11 text-muted">{{ `状态：${statusBanner}` }}</Text>
      <Text class="text-11 text-muted font-mono">{{ `视口 ${Math.round(vp.width)}x${Math.round(vp.height)} @${vp.scale}x` }}</Text>
    </View>

    <RuleModal
      v-model:open="ruleModalOpen"
      :next-id="rules.length + 1"
      @save="onAddRule"
    />
  </View>
</template>
