<script setup lang="ts">
import { computed, nextTick, onBeforeUnmount, onMounted, ref } from 'vue';
import {
  basename, Input, os, Popover, ScrollView, setWindowMinSize, showWindow, Split, Text, Tooltip,
  useHotkey, useTray, useViewport, useWindowPersist, View, type InputHandle,
} from '@kuaw/vue';
import {
  Alert, Badge, CommandPalette, Empty, Kbd, ToastHost, UiButton, UiIcon,
  type CommandItem,
} from '@kuaw/ui';
import { collectPaneIds } from './layout.ts';
import SettingsDialog from './SettingsDialog.vue';
import { Sidebar } from './Sidebar.tsx';
import { SplitTree } from './SplitTree.tsx';
import { createNexStore } from './store.ts';

const vp = useViewport();
const store = createNexStore();
const findInputRef = ref<InputHandle | null>(null);

useWindowPersist({ appName: 'kuaw-nex' });

useTray(() => ({
  title: 'Nex',
  tooltip: 'kuaw Nex 终端与智能体协作工作台',
  closeToTray: store.state.prefs.closeToTray,
  items: [
    { id: 'show', label: '显示 kuaw Nex 主窗口' },
    { id: 'new-sess', label: '新建终端会话' },
    { separator: true },
    { id: 'quit', label: '退出 kuaw Nex' },
  ],
  onMenu: id => {
    if (id === 'show') void showWindow();
    else if (id === 'new-sess') {
      void showWindow();
      void store.createSession();
    }
  },
}));

onMounted(() => {
  void setWindowMinSize(760, 480);
  void store.boot();
});

onBeforeUnmount(() => {
  store.dispose();
});

function openFindBar() {
  store.state.findOpen = true;
  void nextTick(() => findInputRef.value?.focus());
}

// ---------- 全局工作台热键（均支持在终端输入框获焦时直接响应 Mod 组合键） ----------
useHotkey('Mod+T', e => { e.stopPropagation(); void store.createSession(); }, { allowInInput: true });
useHotkey('Mod+D', e => { e.stopPropagation(); void store.splitActivePane('horizontal'); }, { allowInInput: true });
useHotkey('Mod+Shift+D', e => { e.stopPropagation(); void store.splitActivePane('vertical'); }, { allowInInput: true });
useHotkey('Mod+Shift+Enter', e => { e.stopPropagation(); store.toggleZoom(); }, { allowInInput: true });
useHotkey('Mod+W', e => { e.stopPropagation(); void store.closePane(store.activePaneId.value); }, { allowInInput: true });
useHotkey('Mod+B', e => {
  e.stopPropagation();
  store.state.prefs.sidebarOpen = !store.state.prefs.sidebarOpen;
  store.savePrefs();
}, { allowInInput: true });
useHotkey('Mod+K', e => { e.stopPropagation(); store.state.switcherOpen = true; }, { allowInInput: true });
useHotkey('Mod+Shift+P', e => { e.stopPropagation(); store.state.commandOpen = true; }, { allowInInput: true });
useHotkey('Mod+F', e => { e.stopPropagation(); openFindBar(); }, { allowInInput: true });
useHotkey('Mod+,', e => { e.stopPropagation(); store.state.settingsOpen = true; }, { allowInInput: true });
useHotkey('Mod+=', e => { e.stopPropagation(); store.setFontSize(store.state.prefs.fontSize + 1); }, { allowInInput: true });
useHotkey('Mod+-', e => { e.stopPropagation(); store.setFontSize(store.state.prefs.fontSize - 1); }, { allowInInput: true });
useHotkey('Mod+0', e => { e.stopPropagation(); store.setFontSize(13); }, { allowInInput: true });
useHotkey('Mod+Alt+ArrowLeft', e => { e.stopPropagation(); store.navigateAdjacent('left'); }, { allowInInput: true });
useHotkey('Mod+Alt+ArrowRight', e => { e.stopPropagation(); store.navigateAdjacent('right'); }, { allowInInput: true });
useHotkey('Mod+Alt+ArrowUp', e => { e.stopPropagation(); store.navigateAdjacent('up'); }, { allowInInput: true });
useHotkey('Mod+Alt+ArrowDown', e => { e.stopPropagation(); store.navigateAdjacent('down'); }, { allowInInput: true });

// ---------- 命令面板与会话快速切换器条目 ----------
const commandItems = computed<CommandItem[]>(() => {
  const base: CommandItem[] = [
    {
      id: 'cmd.newSession',
      group: '会话与分屏',
      label: 'New Session: 新建终端会话',
      icon: 'plus',
      shortcut: 'Mod+T',
      keywords: ['new', 'tab', 'session', 'terminal'],
      onSelect: () => { void store.createSession(); },
    },
    {
      id: 'cmd.splitRight',
      group: '会话与分屏',
      label: 'Split Pane Right: 向右垂直分屏',
      icon: 'splitHorizontal',
      shortcut: 'Mod+D',
      keywords: ['split', 'right', 'vertical', 'pane'],
      onSelect: () => { void store.splitActivePane('horizontal'); },
    },
    {
      id: 'cmd.splitDown',
      group: '会话与分屏',
      label: 'Split Pane Down: 向下水平分屏',
      icon: 'splitVertical',
      shortcut: 'Mod+Shift+D',
      keywords: ['split', 'down', 'horizontal', 'pane'],
      onSelect: () => { void store.splitActivePane('vertical'); },
    },
    {
      id: 'cmd.zoomPane',
      group: '会话与分屏',
      label: 'Toggle Pane Zoom: 最大化 / 还原当前分屏',
      icon: 'maximize',
      shortcut: 'Mod+Shift+Enter',
      keywords: ['zoom', 'maximize', 'fullscreen'],
      onSelect: () => store.toggleZoom(),
    },
    {
      id: 'cmd.closePane',
      group: '会话与分屏',
      label: 'Close Active Pane: 关闭当前分屏窗格',
      icon: 'trash',
      shortcut: 'Mod+W',
      keywords: ['close', 'kill', 'pane'],
      onSelect: () => { void store.closePane(store.activePaneId.value); },
    },
    {
      id: 'cmd.agentClaude',
      group: '编程智能体',
      label: 'Launch Claude Code in Split: 右侧启动 Claude 协作分屏',
      icon: 'bot',
      keywords: ['claude', 'agent', 'ai', 'split'],
      onSelect: () => {
        void store.splitActivePane('horizontal', {
          title: 'Claude Code',
          cmd: 'command -v claude >/dev/null 2>&1 && claude || (printf "\\033]7501;state=attention;agent=claude;msg=Ready in split\\007"; exec "${SHELL:-/bin/sh}" -i)',
        });
      },
    },
    {
      id: 'cmd.agentCodex',
      group: '编程智能体',
      label: 'Launch Codex in Split: 右侧启动 Codex 协作分屏',
      icon: 'spark',
      keywords: ['codex', 'agent', 'ai', 'split'],
      onSelect: () => {
        void store.splitActivePane('horizontal', {
          title: 'Codex',
          cmd: 'command -v codex >/dev/null 2>&1 && codex || (printf "\\033]7501;state=working;agent=codex;msg=Codex ready\\007"; exec "${SHELL:-/bin/sh}" -i)',
        });
      },
    },
    {
      id: 'cmd.find',
      group: '工作台',
      label: 'Find in Terminal: 搜索终端历史回滚',
      icon: 'search',
      shortcut: 'Mod+F',
      keywords: ['find', 'search', 'scrollback'],
      onSelect: openFindBar,
    },
    {
      id: 'cmd.toggleSidebar',
      group: '工作台',
      label: 'Toggle Sidebar: 切换左侧会话栏',
      icon: 'panelLeft',
      shortcut: 'Mod+B',
      keywords: ['sidebar', 'panel'],
      onSelect: () => {
        store.state.prefs.sidebarOpen = !store.state.prefs.sidebarOpen;
        store.savePrefs();
      },
    },
    {
      id: 'cmd.copyScreen',
      group: '工作台',
      label: 'Copy Pane Output: 复制当前终端屏幕文本',
      icon: 'copy',
      keywords: ['copy', 'capture'],
      onSelect: () => { void store.copyPaneCapture(store.activePaneId.value); },
    },
    {
      id: 'cmd.revealCwd',
      group: '工作台',
      label: 'Reveal Working Directory: 在文件管理器打开当前目录',
      icon: 'folderOpen',
      keywords: ['finder', 'explorer', 'folder', 'cwd'],
      onSelect: () => { void store.revealPaneCwd(store.activePaneId.value); },
    },
    {
      id: 'cmd.settings',
      group: '工作台',
      label: 'Preferences & Theme Studio: 打开偏好设置与主题工坊',
      icon: 'settings',
      shortcut: 'Mod+,',
      keywords: ['settings', 'preferences', 'theme', 'import'],
      onSelect: () => { store.state.settingsOpen = true; },
    },
  ];

  for (const th of store.allThemes.value) {
    base.push({
      id: `theme:${th.id}`,
      group: '切换主题（上下键实时预览）',
      label: `Theme: ${th.name}`,
      subtitle: th.dark ? 'Dark' : 'Light',
      icon: th.dark ? 'moon' : 'sun',
      badge: th.id === store.state.prefs.themeId ? '当前' : undefined,
      keywords: ['theme', th.name, th.id],
      onSelect: () => store.selectTheme(th.id, true),
    });
  }
  return base;
});

function handleCommandPreview(item: CommandItem | null) {
  if (!item) {
    store.restoreCommittedTheme();
    return;
  }
  if (item.id.startsWith('theme:')) {
    store.selectTheme(item.id.slice(6), false);
  } else {
    store.restoreCommittedTheme();
  }
}

const switcherItems = computed<CommandItem[]>(() =>
  store.state.sessions.map((sess, idx) => {
    const ids = collectPaneIds(sess.root);
    const snap = store.state.panes[sess.activePaneId];
    return {
      id: sess.id,
      group: '活跃终端会话',
      label: `${idx + 1}. ${sess.name}`,
      subtitle: snap?.cwd ? `${basename(snap.cwd)}${snap.gitBranch ? ` · ${snap.gitBranch}` : ''}` : undefined,
      icon: 'terminal',
      badge: `${ids.length} 窗`,
      keywords: [sess.name, snap?.cwd ?? '', snap?.gitBranch ?? '', snap?.agentName ?? ''],
      onSelect: () => store.focusSession(sess.id),
    };
  }),
);

const unreadActivities = computed(() => store.state.activities.filter(a => !a.read).length);
const totalBadges = computed(() => store.totalUnreadAlerts.value + unreadActivities.value);
const snap = computed(() => store.activeSnapshot.value);
const platformTag = `${os.platform()}-${os.arch()}`;
</script>

<template>
  <View class="col grow bg-surface">
    <!-- 顶部全局工作台栏：侧边栏开关 + 会话标签栏 + 智能体通知中心 + 命令面板 + 设置 -->
    <View class="row items-center justify-between gap-8 px-10 h-38 bg-panel border-1 border-line">
      <View class="row items-center gap-6 grow">
        <Tooltip content="切换会话侧边栏 (Mod+B)">
          <View
            role="button"
            aria-label="切换左侧会话栏"
            :class="`row items-center justify-center w-28 h-28 rounded-6 border-1 ${store.state.prefs.sidebarOpen ? 'bg-select border-accent' : 'bg-control border-line'}`"
            hover-class="border-accent"
            @click="() => { store.state.prefs.sidebarOpen = !store.state.prefs.sidebarOpen; store.savePrefs(); }"
          >
            <UiIcon name="panelLeft" :size="14" :class="store.state.prefs.sidebarOpen ? 'text-accent' : 'text-muted'" />
          </View>
        </Tooltip>

        <Text class="text-13 bold text-text px-2">kuaw Nex</Text>

        <!-- 顶部水平会话标签栏 -->
        <ScrollView class="row items-center gap-4 grow">
          <View class="row items-center gap-4">
            <View
              v-for="sess in store.state.sessions"
              :key="sess.id"
              role="button"
              :aria-label="`标签 ${sess.name}`"
              :class="`row items-center gap-6 px-10 h-28 rounded-6 border-1 ${sess.id === store.activeSession.value?.id ? 'bg-surface border-accent' : 'bg-control border-line'}`"
              hover-class="border-accent"
              @click="store.focusSession(sess.id)"
            >
              <UiIcon name="terminal" :size="12" :class="sess.id === store.activeSession.value?.id ? 'text-accent' : 'text-muted'" />
              <Text :class="`text-12 ${sess.id === store.activeSession.value?.id ? 'bold text-text' : 'text-muted'} ellipsis max-w-140`">
                {{ sess.name }}
              </Text>
              <View
                role="button"
                :aria-label="`关闭标签 ${sess.name}`"
                class="row items-center justify-center w-16 h-16 rounded-3"
                hover-class="bg-panel"
                @click="(e) => { e.stopPropagation(); void store.closeSession(sess.id); }"
              >
                <UiIcon name="close" :size="10" class="text-muted" />
              </View>
            </View>

            <Tooltip content="新建会话标签 (Mod+T)">
              <View
                role="button"
                aria-label="新建会话标签"
                class="row items-center justify-center w-26 h-26 rounded-6 bg-control border-1 border-line"
                hover-class="bg-panel border-accent"
                @click="() => { void store.createSession(); }"
              >
                <UiIcon name="plus" :size="13" class="text-text" />
              </View>
            </Tooltip>
          </View>
        </ScrollView>
      </View>

      <!-- 右侧工具区 -->
      <View class="row items-center gap-6">
        <View
          role="button"
          aria-label="打开命令面板"
          class="row items-center gap-6 px-8 h-28 rounded-6 bg-control border-1 border-line"
          hover-class="bg-panel border-accent"
          @click="store.state.commandOpen = true"
        >
          <UiIcon name="command" :size="12" class="text-muted" />
          <Text class="text-12 text-muted">命令</Text>
          <Kbd shortcut="Mod+Shift+P" />
        </View>

        <Tooltip content="终端历史查找 (Mod+F)">
          <View
            role="button"
            aria-label="打开终端查找栏"
            :class="`row items-center justify-center w-28 h-28 rounded-6 border-1 ${store.state.findOpen ? 'bg-select border-accent' : 'bg-control border-line'}`"
            hover-class="border-accent"
            @click="() => { if (store.state.findOpen) store.state.findOpen = false; else openFindBar(); }"
          >
            <UiIcon name="search" :size="13" :class="store.state.findOpen ? 'text-accent' : 'text-muted'" />
          </View>
        </Tooltip>

        <!-- 智能体实时活动与通知中心 ActivityPopover -->
        <Popover placement="bottom-end" :width="320" popup-class="col p-10 gap-8 rounded-8 border-1 border-line bg-panel">
          <template #trigger="{ toggle }">
            <View
              role="button"
              aria-label="智能体活动通知中心"
              :class="`row items-center gap-4 px-8 h-28 rounded-6 border-1 ${totalBadges > 0 ? 'bg-warningBg border-warningLine' : 'bg-control border-line'}`"
              hover-class="border-accent"
              @click="toggle"
            >
              <UiIcon name="bell" :size="13" :class="totalBadges > 0 ? 'text-warning' : 'text-muted'" />
              <Text v-if="totalBadges > 0" class="text-11 mono bold text-warning">{{ totalBadges }}</Text>
            </View>
          </template>
          <template #default="{ close }">
            <View class="row items-center justify-between">
              <Text class="text-13 bold text-text">编程智能体活动流 (OSC 7501 / 9)</Text>
              <UiButton
                v-if="store.state.activities.length > 0"
                variant="ghost"
                size="xs"
                label="全部已读"
                @click="() => { for (const a of store.state.activities) a.read = true; }"
              />
            </View>
            <Empty
              v-if="store.state.activities.length === 0"
              icon="bot"
              title="暂无待处理通知"
              description="后台分屏中的 Claude Code / Codex / kex 任务完成或等待审批时将在此汇总"
            />
            <ScrollView v-else class="col gap-6" :style="{ height: Math.min(240, store.state.activities.length * 60) }">
              <View
                v-for="act in store.state.activities"
                :key="act.id"
                role="button"
                :aria-label="act.message"
                :class="`col gap-3 p-8 rounded-6 border-1 ${act.read ? 'bg-surface border-line' : 'bg-select border-accent'}`"
                hover-class="border-accent"
                @click="() => { store.focusPane(act.paneId); close(); }"
              >
                <View class="row items-center justify-between">
                  <Badge tone="accent" :label="`${act.sessionName} · ${act.agentName}`" />
                  <Text class="text-10 mono text-muted">{{ act.timestamp }}</Text>
                </View>
                <Text class="text-12 text-text wrap">{{ act.message }}</Text>
              </View>
            </ScrollView>
          </template>
        </Popover>

        <Tooltip content="偏好设置与主题工坊 (Mod+,)">
          <View
            role="button"
            aria-label="打开偏好设置"
            class="row items-center justify-center w-28 h-28 rounded-6 bg-control border-1 border-line"
            hover-class="bg-panel border-accent"
            @click="store.state.settingsOpen = true"
          >
            <UiIcon name="settings" :size="14" class="text-muted" />
          </View>
        </Tooltip>
      </View>
    </View>

    <!-- Mod+F 终端全文查找栏 -->
    <View
      v-if="store.state.findOpen"
      class="row items-center justify-between gap-8 px-12 h-34 bg-panel border-1 border-line"
    >
      <View class="row items-center gap-6 grow">
        <UiIcon name="search" :size="13" class="text-accent" />
        <Input
          ref="findInputRef"
          :model-value="store.state.findQuery"
          placeholder="搜索当前终端全部回滚历史与可见屏幕…"
          aria-label="终端全文查找输入"
          class="w-280 h-26 px-8 text-12 mono"
          @update:model-value="v => { void store.runFind(v); }"
          @enter="() => store.stepFindMatch(1)"
        />
        <Badge
          :tone="store.state.findMatches.length > 0 ? 'accent' : 'neutral'"
          mono
          :label="store.state.findQuery.trim() ? `${store.state.findMatches.length ? store.state.findIndex + 1 : 0} / ${store.state.findMatches.length}` : '0 命中'"
        />
        <UiButton variant="outline" size="xs" icon="chevronUp" label="上一处" @click="() => store.stepFindMatch(-1)" />
        <UiButton variant="outline" size="xs" icon="chevronDown" label="下一处" @click="() => store.stepFindMatch(1)" />
      </View>
      <UiButton
        variant="ghost"
        size="xs"
        icon="close"
        aria-label="关闭查找栏"
        @click="store.state.findOpen = false"
      />
    </View>

    <!-- 启动异常横幅 -->
    <View v-if="store.state.bootError" class="p-12">
      <Alert
        tone="danger"
        title="原生 PTY 扩展初始化失败"
        :description="`${store.state.bootError}（请使用 kuaw dev examples/nex 或 kuaw build examples/nex 启动）`"
      />
    </View>

    <!-- 主工作区：可折叠左侧边栏 + 递归二分分屏树 -->
    <View class="col grow">
      <Split
        v-if="store.state.prefs.sidebarOpen && !vp.compact"
        direction="horizontal"
        :size="236"
        :min="180"
        :min-second="360"
        persist-key="nex-sidebar-width"
        class="grow"
      >
        <template #first>
          <Sidebar :store="store" />
        </template>
        <template #second>
          <SplitTree :store="store" />
        </template>
      </Split>
      <SplitTree v-else :store="store" />
    </View>

    <!-- 底部工程遥测状态栏 -->
    <View class="row items-center justify-between px-10 h-24 bg-panel border-1 border-line">
      <View class="row items-center gap-10">
        <Text class="text-11 mono text-muted">{{ platformTag }}</Text>
        <Text v-if="snap" class="text-11 mono text-muted">
          #{{ snap.id }} · PID {{ snap.pid }} · {{ snap.cols }}×{{ snap.rows }}{{ snap.altScreen ? ' · ALT' : '' }}
        </Text>
        <Text v-if="snap?.cwd" class="text-11 mono text-muted ellipsis max-w-340">{{ snap.cwd }}</Text>
      </View>
      <View class="row items-center gap-10">
        <Text v-if="store.state.serverPort > 0" class="text-11 mono text-success">
          kex 127.0.0.1:{{ store.state.serverPort }}
        </Text>
        <Text class="text-11 mono text-muted">{{ store.currentThemeObj.value.name }} · {{ store.state.prefs.fontSize }}px</Text>
      </View>
    </View>

    <!-- 全局命令面板 (Mod+Shift+P，支持主题实时预览) -->
    <CommandPalette
      v-model:open="store.state.commandOpen"
      :items="commandItems"
      placeholder="输入命令、分屏动作或主题名称（支持首字母缩写如 spr / tht）…"
      :on-preview="handleCommandPreview"
    />

    <!-- 快速会话切换面板 (Mod+K) -->
    <CommandPalette
      v-model:open="store.state.switcherOpen"
      :items="switcherItems"
      placeholder="输入会话名称、目录或 Git 分支快速跳转…"
    />

    <!-- 偏好设置与四合一主题工坊 (Mod+,) -->
    <SettingsDialog v-model:open="store.state.settingsOpen" :store="store" />

    <!-- 全局轻提示宿主 -->
    <ToastHost />
  </View>
</template>
