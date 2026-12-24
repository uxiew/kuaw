// kuaw init 和 npm create kuaw 共用的项目模板：纯 ESM + Vue 3 SFC + 零 Babel .tsx + useViewport 自适应多端项目。
// create-kuaw 发包时会把这个文件整个打进去，所以这里只能用 node: 内置模块。
import { existsSync, mkdirSync, readdirSync, statSync, writeFileSync } from 'node:fs';
import { basename, join, resolve } from 'node:path';

export interface InitOptions {
  dir: string;
  title?: string;
  /** 独立项目：写上要依赖的 @kuaw/* 版本，npm install 就能用。不给就是放在 kuaw 仓库里跑的项目，依赖指向工作区 */
  version?: string;
}

const ALLOWED_EXISTING = new Set(['.git', '.gitignore', '.DS_Store']);

function sanitizePkgName(raw: string): string {
  const clean = raw
    .trim()
    .toLowerCase()
    .replace(/[^a-z0-9._-]+/g, '-')
    .replace(/^-+|-+$/g, '');
  return clean || 'kuaw-app';
}

export function initProject(opts: InitOptions): { dir: string; files: string[] } {
  const targetDir = resolve(opts.dir);
  if (existsSync(targetDir)) {
    if (!statSync(targetDir).isDirectory()) throw Error(`目标路径 ${targetDir} 已存在且不是目录`);
    const blocking = readdirSync(targetDir).filter(f => !ALLOWED_EXISTING.has(f));
    if (blocking.length > 0) {
      throw Error(`目标目录 ${targetDir} 非空（含 ${blocking.slice(0, 3).join('、')}），请指定空目录或新目录`);
    }
  } else {
    mkdirSync(targetDir, { recursive: true });
  }

  const folderName = basename(targetDir);
  const pkgName = sanitizePkgName(folderName);
  const title = (opts.title?.trim() || folderName || 'kuaw App').slice(0, 80);

  const files: Record<string, string> = {
    'package.json': `${JSON.stringify(
      {
        name: pkgName,
        version: '0.1.0',
        private: true,
        type: 'module',
        ...(opts.version && { scripts: { dev: 'kuaw dev .', pack: 'kuaw pack .', build: 'kuaw build .', release: 'kuaw release .' } }),
        kuaw: { title, width: 960, height: 640 },
        dependencies: opts.version
          ? { '@kuaw/cli': `^${opts.version}`, '@kuaw/vue': `^${opts.version}`, vue: '^3.5.48' }
          : { '@kuaw/vue': `workspace:${'*'}`, vue: '3.5.48' }, // 拆开写：发布出去的包里不许出现完整的工作区引用，门禁按字面查
      },
      null,
      2,
    )}\n`,

    'tsconfig.json': `${JSON.stringify(
      {
        compilerOptions: {
          target: 'ES2023',
          lib: ['ES2023'],
          module: 'ESNext',
          moduleResolution: 'bundler',
          strict: true,
          noUncheckedIndexedAccess: true,
          verbatimModuleSyntax: true,
          allowImportingTsExtensions: true,
          noEmit: true,
          skipLibCheck: true,
          jsx: 'react-jsx',
          jsxImportSource: '@kuaw/vue',
        },
        include: ['src'],
        vueCompilerOptions: {
          target: 3.5,
          strictTemplates: true,
        },
      },
      null,
      2,
    )}\n`,

    '.gitignore': `node_modules/\ndist/\n.DS_Store\n`,

    '.vscode/launch.json': `${JSON.stringify(
      {
        version: '0.2.0',
        configurations: [
          {
            name: '附加到 kuaw (9229)',
            type: 'node',
            request: 'attach',
            address: '127.0.0.1',
            port: 9229,
            restart: true,
            sourceMaps: true,
            outFiles: ['/tmp/kuaw-build/dev/**/*.mjs', '${env:TEMP}/kuaw-build/dev/**/*.mjs'],
            resolveSourceMapLocations: ['/tmp/kuaw-build/dev/**', '${env:TEMP}/kuaw-build/dev/**', '${workspaceFolder}/**'],
            skipFiles: ['<node_internals>/**', '/tmp/kuaw-build/dev/*/lib/**', '${env:TEMP}/kuaw-build/dev/*/lib/**'],
          },
        ],
      },
      null,
      2,
    )}\n`,

    'src/main.ts': `import { createApp } from '@kuaw/vue';
import App from './App.vue';

createApp(App).mount();
`,

    'src/MetricCard.tsx': `import { Icon, Text, View, type IconName } from '@kuaw/vue';

export interface MetricCardProps {
  label: string;
  value: string;
  icon: IconName;
  tone?: 'accent' | 'ok' | 'bad';
}

export function MetricCard(p: MetricCardProps) {
  const toneCls = p.tone === 'bad' ? 'text-bad' : p.tone === 'ok' ? 'text-ok' : 'text-accent';
  return (
    <View class="row items-center justify-between grow px-10 py-8 rounded-6 border-1 border-line bg-panel">
      <View class="col gap-2">
        <Text class="text-11 text-muted">{p.label}</Text>
        <Text class={\`text-15 bold \${toneCls}\`}>{p.value}</Text>
      </View>
      <Icon name={p.icon} size={16} class={toneCls} aria-hidden />
    </View>
  );
}
`,

    'src/App.vue': `<script setup lang="ts">
import { computed, ref } from 'vue'
import {
  Button, defineTheme, Icon, Input, ScrollView, setTheme,
  Split, Text, useHotkey, useViewport, View, VirtualTable,
  type Column, type InputHandle,
} from '@kuaw/vue'
import { MetricCard } from './MetricCard.tsx'

defineTheme('light', { ok: '#15803d', bad: '#dc2626', select: '#dbeafe' })
defineTheme('dark', { ok: '#4ade80', bad: '#f87171', select: '#1e3a5f' })

interface QueryRow {
  id: number
  dataset: string
  endpoint: string
  status: number
  ms: number
}

const SEED: QueryRow[] = [
  { id: 1, dataset: '订单主表', endpoint: '/v1/metrics/orders', status: 200, ms: 12 },
  { id: 2, dataset: '实时留存', endpoint: '/v1/metrics/retention', status: 200, ms: 19 },
  { id: 3, dataset: '异常漏斗', endpoint: '/v1/metrics/funnel', status: 502, ms: 148 },
  { id: 4, dataset: '渠道归因', endpoint: '/v1/metrics/channel', status: 200, ms: 9 },
]

const vp = useViewport()
const searchInput = ref<InputHandle | null>(null)
const rows = ref<QueryRow[]>([...SEED])
const keyword = ref('')
const dark = ref(false)
const picked = ref(0)
const splitWidth = ref(560)
const splitHeight = ref(280)

const splitSize = computed({
  get: () => (vp.compact ? splitHeight.value : splitWidth.value),
  set: v => {
    if (vp.compact) splitHeight.value = v
    else splitWidth.value = v
  },
})

const filtered = computed(() => {
  const k = keyword.value.trim()
  return k ? rows.value.filter(r => r.dataset.includes(k) || r.endpoint.includes(k)) : rows.value
})

const errorCount = computed(() => filtered.value.filter(r => r.status >= 400).length)
const current = computed(() => (picked.value >= 0 ? filtered.value[picked.value] : undefined))

const columns: Column<QueryRow>[] = [
  { key: 'dataset', width: 92, class: 'bold' },
  { key: 'endpoint' },
  { text: r => String(r.status), width: 48, class: 'text-ok text-right', cellClass: r => (r.status >= 400 ? 'text-bad bold' : undefined) },
  { text: r => \`\${r.ms} ms\`, width: 68, class: 'text-muted text-right' },
]

function addSample() {
  const id = rows.value.length + 1
  rows.value = [
    ...rows.value,
    { id, dataset: \`指标集 #\${id}\`, endpoint: \`/v1/metrics/custom-\${id}\`, status: id % 4 === 0 ? 500 : 200, ms: 8 + (id * 7) % 60 },
  ]
}

function toggleTheme() {
  dark.value = !dark.value
  setTheme(dark.value ? 'dark' : 'light')
}

function onSearchEnter() {
  if (filtered.value.length > 0) picked.value = 0
  void searchInput.value?.blur()
}

useHotkey(['Mod+K', '/'], () => { void searchInput.value?.focus() })
useHotkey('ArrowDown', () => {
  if (filtered.value.length > 0) picked.value = Math.min(filtered.value.length - 1, picked.value + 1)
})
useHotkey('ArrowUp', () => {
  if (filtered.value.length > 0) picked.value = Math.max(0, picked.value - 1)
})
</script>

<template>
  <View :class="vp.compact ? 'col grow gap-6 p-8 bg-surface' : 'col grow gap-8 p-12 bg-surface'">
    <View class="col gap-6 px-10 py-8 rounded-6 border-1 border-line bg-panel">
      <View :class="vp.compact ? 'row wrap items-center gap-6' : 'row items-center justify-between gap-8'">
        <View :class="vp.compact ? 'row wrap items-center gap-6 grow' : 'row items-center gap-8'">
          <Icon name="search" :size="15" class="text-muted" aria-label="搜索图标" />
          <Input
            ref="searchInput"
            v-model="keyword"
            placeholder="过滤数据集或接口…"
            aria-label="过滤数据集或接口"
            :class="vp.compact ? 'w-160 grow h-28 rounded-6' : 'w-240 h-28 rounded-6'"
            @enter="onSearchEnter"
          />
          <Button class="h-28 rounded-6" hover-class="bg-panel border-accent" @click="addSample">新增记录</Button>
          <Button class="h-28 rounded-6" hover-class="bg-panel border-accent" @click="toggleTheme">{{ dark ? '浅色' : '深色' }}主题</Button>
        </View>
        <Text class="text-12 text-muted">{{ vp.compact ? '紧凑竖屏' : '桌面宽屏' }} {{ Math.round(vp.width) }}×{{ Math.round(vp.height) }}</Text>
      </View>
      <View :class="vp.compact ? 'row wrap gap-6' : 'row gap-8'">
        <MetricCard label="当前匹配" :value="\`\${filtered.length} 条\`" icon="activity" tone="accent" />
        <MetricCard label="异常请求" :value="\`\${errorCount} 条\`" icon="filter" :tone="errorCount > 0 ? 'bad' : 'ok'" />
      </View>
    </View>

    <Split
      v-model:size="splitSize"
      :direction="vp.compact ? 'vertical' : 'horizontal'"
      :min="vp.compact ? 150 : 280"
      :min-second="vp.compact ? 120 : 220"
      aria-label="指标列表与详情分栏"
      class="grow gap-6"
    >
      <View class="col grow rounded-6 border-1 border-line bg-panel">
        <View class="row items-center h-28 px-8 gap-8 bg-control">
          <Text class="w-92 text-12 text-muted bold">数据集</Text>
          <Text class="grow text-12 text-muted bold">接口路径</Text>
          <Text class="w-48 text-12 text-muted bold text-right">状态</Text>
          <Text class="w-68 text-12 text-muted bold text-right">耗时</Text>
        </View>
        <VirtualTable
          class="grow bg-panel"
          :columns="columns"
          :rows="filtered"
          :row-height="28"
          :selected="picked"
          selected-class="bg-select"
          @row-click="picked = $event"
        />
      </View>
      <ScrollView class="col grow gap-6 p-10 rounded-6 border-1 border-line bg-panel">
        <Text class="text-13 bold">{{ current ? \`#\${current.id} \${current.dataset}\` : '未选中记录' }}</Text>
        <Text class="text-12 text-muted">{{ current ? \`路径：\${current.endpoint}\` : '点击左侧或上方表格查看指标详情' }}</Text>
        <Text v-if="current" :class="current.status >= 400 ? 'text-12 text-bad bold' : 'text-12 text-ok'">
          状态码 {{ current.status }} · 响应耗时 {{ current.ms }} ms
        </Text>
      </ScrollView>
    </Split>
  </View>
</template>
`,
  };

  const written: string[] = [];
  for (const [relPath, content] of Object.entries(files)) {
    const abs = join(targetDir, relPath);
    mkdirSync(resolve(abs, '..'), { recursive: true });
    writeFileSync(abs, content, 'utf8');
    written.push(relPath);
  }
  return { dir: targetDir, files: written };
}
