<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref, shallowRef } from 'vue';
import {
  basename, Input, os, pty, ScrollView, setTheme, setWindowTitlebar, Text, View,
  type KeyEvent, type PtySnapshot,
} from '@kuaw/vue';
import { Badge, registerUiThemes, UiButton, WindowTitlebar } from '@kuaw/ui';

registerUiThemes();
setTheme('dark');

const panes = ref<number[]>([]);
const activeId = shallowRef(0);
const snap = shallowRef<PtySnapshot | null>(null);
const cmdText = ref('');
const stops: (() => void)[] = [];

const paneCountLabel = computed(() => `${panes.value.length} 窗`);
const agentLabel = computed(() => {
  const s = snap.value;
  if (!s || !s.agentState || s.agentState === 'idle') return 'idle';
  return `${s.agentName || 'agent'} · ${s.agentState}`;
});

async function refresh(id = activeId.value) {
  if (!id) return;
  try {
    const next = await pty.snapshot(id, { focused: id === activeId.value });
    if (id === activeId.value) snap.value = next;
  } catch {}
}

async function spawnShell() {
  const meta = await pty.spawn({ cols: 100, rows: 24, cwd: os.cwd() });
  if (!panes.value.includes(meta.id)) panes.value = [...panes.value, meta.id];
  activeId.value = meta.id;
  await refresh(meta.id);
}

async function sendLine() {
  if (!activeId.value || !cmdText.value) return;
  const line = cmdText.value;
  cmdText.value = '';
  await pty.write(activeId.value, `${line}\r`);
}

function onTerminalKey(e: KeyEvent) {
  if (!activeId.value) return;
  if (e.ctrlKey && e.key.toLowerCase() === 'c') {
    e.stopPropagation();
    void pty.sendKey(activeId.value, 'Ctrl+C');
  }
}

onMounted(async () => {
  if (os.platform() === 'macos') void setWindowTitlebar('hiddenInset');
  await pty.ensureServer();
  stops.push(
    pty.on('dirty', ({ paneId }) => { if (paneId === activeId.value) void refresh(paneId); }),
    pty.on('meta', ({ paneId }) => { if (paneId === activeId.value) void refresh(paneId); }),
    pty.on('alert', ({ paneId }) => { void refresh(paneId); }),
    pty.on('cli_spawn', ({ paneId, focus }) => {
      if (!panes.value.includes(paneId)) panes.value = [...panes.value, paneId];
      if (focus !== false) activeId.value = paneId;
      void refresh(activeId.value);
    }),
    pty.on('cli_close', ({ paneId }) => {
      panes.value = panes.value.filter(x => x !== paneId);
      if (activeId.value === paneId) activeId.value = panes.value[0] ?? 0;
      void refresh(activeId.value);
    }),
  );
  await spawnShell();
});

onBeforeUnmount(() => {
  while (stops.length) stops.pop()!();
  for (const id of panes.value) void pty.close(id);
});
</script>

<template>
  <View class="col grow bg-surface" @keydown="onTerminalKey">
    <WindowTitlebar :height="36">
      <template #left>
        <Text class="text-12 bold text-text">PTY Mini</Text>
        <Badge tone="neutral" mono :label="paneCountLabel" />
        <Badge
          :tone="snap?.agentState === 'blocked' || snap?.agentState === 'attention' ? 'warning' : 'accent'"
          :pulse="snap?.agentState === 'blocked' || snap?.agentState === 'attention'"
          mono
          :label="agentLabel"
        />
      </template>
      <template #right>
        <View class="row items-center gap-4">
          <UiButton
            v-for="pid in panes"
            :key="pid"
            :variant="pid === activeId ? 'primary' : 'outline'"
            size="xs"
            :label="`#${pid}`"
            @click="() => { activeId = pid; void refresh(pid); }"
          />
          <UiButton variant="secondary" size="xs" icon="plus" label="新建" @click="spawnShell" />
        </View>
      </template>
    </WindowTitlebar>

    <ScrollView selectable class="col grow p-10 bg-#0d1117">
      <Text
        v-for="(line, idx) in snap?.lines ?? []"
        :key="idx"
        class="text-12 mono text-#e6edf3"
      >{{ line.text || ' ' }}</Text>
    </ScrollView>

    <View class="row items-center gap-8 px-10 h-34 bg-panel border-1 border-line">
      <Text class="text-11 mono text-muted">{{ snap?.cwd ? basename(snap.cwd) : '~' }} $</Text>
      <Input
        v-model="cmdText"
        placeholder="输入 Shell 命令回车执行（或在终端内运行 kex / rex）…"
        aria-label="终端命令输入"
        class="grow h-26 px-8 text-12 mono"
        @enter="sendLine"
      />
      <UiButton variant="primary" size="xs" label="发送" @click="sendLine" />
    </View>
  </View>
</template>
