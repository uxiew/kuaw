<script setup lang="ts">
import { computed, nextTick, onBeforeUnmount, onMounted, ref, shallowRef, watch } from 'vue';
import {
  APP_ICON_VARIANTS, basename, clipboard, Input, KuawTransition, onAppMenu, os, Popover,
  pty, quitApp, ScrollView, setAppMenu, showWindow, Split, Text, Tooltip,
  useHotkey, useTray, useViewport, useWindowPersist, View,
  type InputHandle, type KeyEvent,
} from '@kuaw/vue';
import {
  Alert, Badge, CommandPalette, Empty, Kbd, KeySequenceHud, SegmentedControl, ToastHost,
  UiButton, UiIcon, WindowTitlebar,
  type CommandItem, type KeyHintEntry, type UiTone,
} from '@kuaw/ui';
import { collectPaneIds } from './layout.ts';
import SettingsDialog from './SettingsDialog.vue';
import { Sidebar } from './Sidebar.tsx';
import { SplitTree } from './SplitTree.tsx';
import { agentPriorityRank, collectSessionPaneIds, createNexStore, type AgentActivityItem } from './store.ts';

const vp = useViewport();
const store = createNexStore();
const findInputRef = ref<InputHandle | null>(null);
const tabDropOver = shallowRef(false);

useWindowPersist({ appName: 'kuaw-nex' });

useTray(() => ({
  title: 'Nex',
  tooltip: 'kuaw Nex 终端与智能体协作工作台',
  closeToTray: store.state.prefs.closeToTray,
  items: [
    { id: 'show', label: '显示 kuaw Nex 主窗口' },
    { id: 'new-win', label: '新建窗口标签' },
    { id: 'new-sess', label: '新建终端会话' },
    { separator: true },
    { id: 'quit', label: '退出 kuaw Nex' },
  ],
  onMenu: id => {
    if (id === 'show') void showWindow();
    else if (id === 'new-win') {
      void showWindow();
      void store.createWindow();
    } else if (id === 'new-sess') {
      void showWindow();
      void store.createSession();
    }
  },
}));

let stopAppMenu: (() => void) | undefined;
let leaderTimer: ReturnType<typeof setTimeout> | undefined;

watch(
  () => store.state.keyMode,
  mode => {
    if (leaderTimer) {
      clearTimeout(leaderTimer);
      leaderTimer = undefined;
    }
    if (mode === 'leader') {
      leaderTimer = setTimeout(() => {
        if (store.state.keyMode === 'leader') store.state.keyMode = '';
      }, 4500);
    }
  },
);

onMounted(() => {
  void store.boot();
  void setAppMenu([
    {
      title: 'Nex',
      items: [
        { id: 'menu.settings', label: '偏好设置与主题工坊…', shortcut: 'Mod+,' },
        { separator: true },
        { role: 'quit', label: '退出 kuaw Nex', shortcut: 'Mod+Q' },
      ],
    },
    {
      title: '会话与窗口',
      items: [
        { id: 'menu.newWindow', label: '新建窗口标签', shortcut: 'Mod+T' },
        { id: 'menu.newSession', label: '新建独立会话', shortcut: 'Mod+Shift+N' },
        { id: 'menu.switcher', label: '快速切换会话与窗口…', shortcut: 'Mod+K' },
        { separator: true },
        { id: 'menu.closePane', label: '关闭当前窗格', shortcut: 'Mod+W' },
      ],
    },
    {
      title: '分屏与导航',
      items: [
        { id: 'menu.splitRight', label: '向右垂直分屏', shortcut: 'Mod+D' },
        { id: 'menu.splitDown', label: '向下水平分屏', shortcut: 'Mod+Shift+D' },
        { id: 'menu.zoomPane', label: '最大化 / 还原当前分屏', shortcut: 'Mod+Shift+Enter' },
        { id: 'menu.resizeMode', label: '进入键盘调整分屏比例模式' },
        { separator: true },
        { id: 'menu.prevPrompt', label: '跳至上一处命令提示符', shortcut: 'Mod+ArrowUp' },
        { id: 'menu.nextPrompt', label: '跳至下一处命令提示符', shortcut: 'Mod+ArrowDown' },
      ],
    },
    {
      title: '编辑',
      items: [
        { id: 'menu.copyScreen', label: '复制当前屏幕文本' },
        { id: 'menu.paste', label: '粘贴到当前终端', shortcut: 'Mod+V' },
        { id: 'menu.find', label: '在终端历史中查找…', shortcut: 'Mod+F' },
      ],
    },
    {
      title: '视图',
      items: [
        { id: 'menu.commandPalette', label: '全局命令面板…', shortcut: 'Mod+Shift+P' },
        { id: 'menu.toggleSidebar', label: '显示 / 隐藏左侧会话栏', shortcut: 'Mod+B' },
        { id: 'menu.toggleFullscreen', label: '切换全屏模式', shortcut: 'Ctrl+Mod+F' },
      ],
    },
  ]);

  stopAppMenu = onAppMenu(id => {
    if (id === 'menu.settings') store.state.settingsOpen = true;
    else if (id === 'menu.quit') quitApp();
    else if (id === 'menu.newWindow') void store.createWindow();
    else if (id === 'menu.newSession') void store.createSession();
    else if (id === 'menu.switcher') store.state.switcherOpen = true;
    else if (id === 'menu.closePane') void store.closePane(store.activePaneId.value);
    else if (id === 'menu.splitRight') void store.splitActivePane('right');
    else if (id === 'menu.splitDown') void store.splitActivePane('below');
    else if (id === 'menu.zoomPane') store.toggleZoom();
    else if (id === 'menu.resizeMode') store.state.keyMode = 'resize';
    else if (id === 'menu.prevPrompt') store.jumpToPrompt(-1);
    else if (id === 'menu.nextPrompt') store.jumpToPrompt(1);
    else if (id === 'menu.copyScreen') void store.copyPaneCapture(store.activePaneId.value);
    else if (id === 'menu.paste') {
      void clipboard.readText().then(txt => {
        if (txt && store.activePaneId.value) void pty.write(store.activePaneId.value, txt, { paste: true });
      });
    } else if (id === 'menu.find') openFindBar();
    else if (id === 'menu.commandPalette') store.state.commandOpen = true;
    else if (id === 'menu.toggleSidebar') {
      store.state.prefs.sidebarOpen = !store.state.prefs.sidebarOpen;
      store.savePrefs();
    } else if (id === 'menu.toggleFullscreen') void store.toggleFullscreen();
  });
});

onBeforeUnmount(() => {
  if (leaderTimer) clearTimeout(leaderTimer);
  stopAppMenu?.();
  store.dispose();
});

function openFindBar() {
  store.state.findOpen = true;
  void nextTick(() => findInputRef.value?.focus());
}

// ---------- Ctrl+B 前缀序列与 Resize 模式按键拦截 ----------
const leaderHints: readonly KeyHintEntry[] = [
  { key: '% / v', label: '向右分屏' },
  { key: '" / s', label: '向下分屏' },
  { key: 'c', label: '新建窗口标签' },
  { key: 'n / p', label: '切换窗口标签' },
  { key: 'z', label: '最大化窗格' },
  { key: 'r', label: '调整尺寸模式' },
  { key: 'x', label: '关闭窗格' },
  { key: 'Esc', label: '取消' },
];

const resizeHints: readonly KeyHintEntry[] = [
  { key: 'H / ←', label: '分隔条左移' },
  { key: 'L / →', label: '分隔条右移' },
  { key: 'K / ↑', label: '分隔条上移' },
  { key: 'J / ↓', label: '分隔条下移' },
  { key: '=', label: '均分全部比例' },
  { key: 'Esc / Enter', label: '完成退出' },
];

function handleRootCaptureKeydown(e: KeyEvent) {
  const mode = store.state.keyMode;
  if (!mode) return;
  e.stopPropagation();
  const k = e.key;
  const low = k.toLowerCase();

  if (mode === 'leader') {
    store.state.keyMode = '';
    if (k === '%' || low === 'v') void store.splitActivePane('right');
    else if (k === '"' || low === 's') void store.splitActivePane('below');
    else if (low === 'c') void store.createWindow();
    else if (low === 'n') store.cycleWindow(1);
    else if (low === 'p') store.cycleWindow(-1);
    else if (low === 'z') store.toggleZoom();
    else if (low === 'x') void store.closePane(store.activePaneId.value);
    else if (low === 'r') store.state.keyMode = 'resize';
    else if (k === 'ArrowLeft' || low === 'h') store.navigateAdjacent('left');
    else if (k === 'ArrowRight' || low === 'l') store.navigateAdjacent('right');
    else if (k === 'ArrowUp' || low === 'k') store.navigateAdjacent('up');
    else if (k === 'ArrowDown' || low === 'j') store.navigateAdjacent('down');
    return;
  }

  if (mode === 'resize') {
    if (k === 'Escape' || k === 'Enter' || low === 'q') {
      store.state.keyMode = '';
      return;
    }
    if (k === 'ArrowLeft' || low === 'h') store.nudgeActiveSplit('left');
    else if (k === 'ArrowRight' || low === 'l') store.nudgeActiveSplit('right');
    else if (k === 'ArrowUp' || low === 'k') store.nudgeActiveSplit('up');
    else if (k === 'ArrowDown' || low === 'j') store.nudgeActiveSplit('down');
    else if (k === '=') store.equalizeActiveSplits();
  }
}

// ---------- 全局工作台热键（均支持在终端输入框获焦时直接响应） ----------
useHotkey('Mod+T', e => { e.stopPropagation(); void store.createWindow(); }, { allowInInput: true });
useHotkey('Mod+Shift+N', e => { e.stopPropagation(); void store.createSession(); }, { allowInInput: true });
useHotkey('Ctrl+B', e => { e.stopPropagation(); store.state.keyMode = 'leader'; }, { allowInInput: true });
useHotkey('Mod+D', e => { e.stopPropagation(); void store.splitActivePane('right'); }, { allowInInput: true });
useHotkey('Mod+Shift+D', e => { e.stopPropagation(); void store.splitActivePane('below'); }, { allowInInput: true });
useHotkey('Mod+Shift+Enter', e => { e.stopPropagation(); store.toggleZoom(); }, { allowInInput: true });
useHotkey('Mod+W', e => { e.stopPropagation(); void store.closePane(store.activePaneId.value); }, { allowInInput: true });
useHotkey('Mod+ArrowUp', e => { e.stopPropagation(); store.jumpToPrompt(-1); }, { allowInInput: true });
useHotkey('Mod+ArrowDown', e => { e.stopPropagation(); store.jumpToPrompt(1); }, { allowInInput: true });
useHotkey('Mod+B', e => {
  e.stopPropagation();
  store.state.prefs.sidebarOpen = !store.state.prefs.sidebarOpen;
  store.savePrefs();
}, { allowInInput: true });
useHotkey('Ctrl+Mod+F', e => { e.stopPropagation(); void store.toggleFullscreen(); }, { allowInInput: true });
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

// ---------- 命令面板与会话/窗口快速切换器条目 ----------
const commandItems = computed<CommandItem[]>(() => {
  const base: CommandItem[] = [
    {
      id: 'cmd.newWindow',
      group: '会话与分屏',
      label: 'New Window Tab: 在当前会话新建窗口标签',
      icon: 'plus',
      shortcut: 'Mod+T',
      keywords: ['new', 'tab', 'window', 'terminal'],
      onSelect: () => { void store.createWindow(); },
    },
    {
      id: 'cmd.newSession',
      group: '会话与分屏',
      label: 'New Session: 新建独立终端会话',
      icon: 'folder',
      shortcut: 'Mod+Shift+N',
      keywords: ['new', 'session', 'workspace'],
      onSelect: () => { void store.createSession(); },
    },
    {
      id: 'cmd.splitRight',
      group: '会话与分屏',
      label: 'Split Pane Right: 向右垂直分屏',
      icon: 'splitHorizontal',
      shortcut: 'Mod+D',
      keywords: ['split', 'right', 'vertical', 'pane'],
      onSelect: () => { void store.splitActivePane('right'); },
    },
    {
      id: 'cmd.splitDown',
      group: '会话与分屏',
      label: 'Split Pane Down: 向下水平分屏',
      icon: 'splitVertical',
      shortcut: 'Mod+Shift+D',
      keywords: ['split', 'down', 'horizontal', 'pane'],
      onSelect: () => { void store.splitActivePane('below'); },
    },
    {
      id: 'cmd.resizeMode',
      group: '会话与分屏',
      label: 'Resize Pane Mode: 键盘连续调整分屏比例',
      icon: 'sliders',
      shortcut: 'Ctrl+B R',
      keywords: ['resize', 'ratio', 'split', 'mode'],
      onSelect: () => { store.state.keyMode = 'resize'; },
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
        void store.splitActivePane('right', {
          title: 'Claude Code',
          cmd: 'command -v claude >/dev/null 2>&1 && claude || (printf "\\033]7501;state=blocked:kind=permission:app=claude:msg=QXBwcm92ZSBiYXNo\\007"; exec "${SHELL:-/bin/sh}" -i)',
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
        void store.splitActivePane('right', {
          title: 'Codex',
          cmd: 'command -v codex >/dev/null 2>&1 && codex || (printf "\\033]7501;state=working:app=codex:progress=45:msg=Q29kZXggcmVhZHk=\\007"; exec "${SHELL:-/bin/sh}" -i)',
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
      id: 'cmd.toggleFullscreen',
      group: '工作台',
      label: 'Toggle Fullscreen: 切换窗口全屏模式',
      icon: 'maximize',
      shortcut: 'Ctrl+Mod+F',
      keywords: ['fullscreen', 'window'],
      onSelect: () => { void store.toggleFullscreen(); },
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
      keywords: ['settings', 'preferences', 'theme', 'import', 'sound', 'icon'],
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

  for (const ic of APP_ICON_VARIANTS) {
    base.push({
      id: `icon:${ic.id}`,
      group: '切换动态应用图标 (15 配色)',
      label: `App Icon: ${ic.label}`,
      icon: 'palette',
      badge: ic.id === store.state.prefs.appIconId ? '当前' : undefined,
      keywords: ['icon', ic.id, ic.label],
      onSelect: () => { void store.selectAppIcon(ic.id); },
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

const switcherItems = computed<CommandItem[]>(() => {
  const out: CommandItem[] = [];
  store.state.sessions.forEach((sess, sIdx) => {
    const sIds = collectSessionPaneIds(sess);
    const activeWin = sess.windows.find(w => w.id === sess.activeWindowId) ?? sess.windows[0];
    const snap = activeWin ? store.state.panes[activeWin.activePaneId] : undefined;
    out.push({
      id: `sess:${sess.id}`,
      group: '活跃终端会话 (Session)',
      label: `${sIdx + 1}. ${sess.name}`,
      subtitle: snap?.cwd ? `${basename(snap.cwd)}${snap.gitBranch ? ` · ${snap.gitBranch}` : ''}` : undefined,
      icon: 'folder',
      badge: `${sess.windows.length} 页 · ${sIds.length} 窗`,
      keywords: [sess.name, snap?.cwd ?? '', snap?.gitBranch ?? '', snap?.agentName ?? ''],
      onSelect: () => store.focusSession(sess.id),
    });
    sess.windows.forEach((win, wIdx) => {
      const wIds = collectPaneIds(win.root);
      const wSnap = store.state.panes[win.activePaneId];
      out.push({
        id: `win:${win.id}`,
        group: `窗口标签 (${sess.name})`,
        label: `${sess.name} / ${wIdx + 1}. ${win.name}`,
        subtitle: wSnap?.cwd ? `${basename(wSnap.cwd)}${wSnap.gitBranch ? ` · ${wSnap.gitBranch}` : ''}` : undefined,
        icon: 'terminal',
        badge: `${wIds.length} 窗`,
        keywords: [sess.name, win.name, wSnap?.cwd ?? '', wSnap?.gitBranch ?? ''],
        onSelect: () => store.focusWindow(win.id, sess.id),
      });
    });
  });
  return out;
});

const activityGroupOptions = [
  { label: '按优先级', value: 'priority' },
  { label: '按会话', value: 'session' },
];

function activityTone(act: AgentActivityItem): UiTone {
  if (act.state === 'error') return 'danger';
  if (act.state === 'blocked' || act.state === 'attention') return 'warning';
  if (act.state === 'done') return 'success';
  return 'accent';
}

const sortedActivities = computed<AgentActivityItem[]>(() => {
  const list = [...store.state.activities];
  if (store.state.prefs.activityGroupBy === 'priority') {
    list.sort((a, b) => {
      if (a.read !== b.read) return a.read ? 1 : -1;
      const diff = agentPriorityRank(b.state) - agentPriorityRank(a.state);
      return diff !== 0 ? diff : b.id - a.id;
    });
  } else {
    list.sort((a, b) => {
      const sc = a.sessionName.localeCompare(b.sessionName);
      return sc !== 0 ? sc : b.id - a.id;
    });
  }
  return list;
});

const totalBadges = computed(() => Math.max(store.totalUnreadAlerts.value, store.unreadActivityCount.value));
const snap = computed(() => store.activeSnapshot.value);
const activeWindows = computed(() => store.activeSession.value?.windows ?? []);
const platformTag = `${os.platform()}-${os.arch()}`;
</script>

<template>
  <View class="col grow bg-surface" @keydown="handleRootCaptureKeydown">
    <!-- 沉浸式跨平台原生标题栏（macOS hiddenInset 红绿灯自动避让 + 拖拽空白移动窗口 + 双击缩放 + 无边框三键） -->
    <WindowTitlebar
      :titlebar-style="store.state.prefs.titlebarStyle"
      :fullscreen="store.state.isFullscreen"
      :height="38"
    >
      <template #left>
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

        <!-- 当前会话下的窗口标签栏（Session -> Window Tabs；支持直接拖入外部目录新建窗口标签） -->
        <View
          :class="`row items-center gap-4 rounded-6 px-2 ${tabDropOver ? 'bg-select border-1 border-accent' : ''}`"
          @file-drag-over="tabDropOver = true"
          @file-drag-leave="tabDropOver = false"
          @file-drop="ev => { tabDropOver = false; void store.dropPathsToWindowBar(ev.paths); }"
        >
          <ScrollView class="row items-center gap-4 max-w-520">
            <View class="row items-center gap-4">
              <View
                v-for="win in activeWindows"
                :key="win.id"
                role="button"
                :aria-label="`标签 ${win.name}`"
                :class="`row items-center gap-6 px-10 h-28 rounded-6 border-1 ${win.id === store.activeWindow.value?.id ? 'bg-surface border-accent' : 'bg-control border-line'}`"
                hover-class="border-accent"
                @click="store.focusWindow(win.id)"
              >
                <UiIcon name="terminal" :size="12" :class="win.id === store.activeWindow.value?.id ? 'text-accent' : 'text-muted'" />
                <Text :class="`text-12 ${win.id === store.activeWindow.value?.id ? 'bold text-text' : 'text-muted'} ellipsis max-w-130`">
                  {{ win.name }}
                </Text>
                <Badge
                  v-if="collectPaneIds(win.root).length > 1"
                  tone="neutral"
                  mono
                  :label="String(collectPaneIds(win.root).length)"
                />
                <View
                  role="button"
                  :aria-label="`关闭标签 ${win.name}`"
                  class="row items-center justify-center w-16 h-16 rounded-3"
                  hover-class="bg-panel"
                  @click="(e) => { e.stopPropagation(); void store.closeWindow(win.id); }"
                >
                  <UiIcon name="close" :size="10" class="text-muted" />
                </View>
              </View>

              <Tooltip content="在此会话新建窗口标签 (Mod+T，支持拖入文件夹)">
                <View
                  role="button"
                  aria-label="新建窗口标签"
                  class="row items-center justify-center w-26 h-26 rounded-6 bg-control border-1 border-line"
                  hover-class="bg-panel border-accent"
                  @click="() => { void store.createWindow(); }"
                >
                  <UiIcon name="plus" :size="13" class="text-text" />
                </View>
              </Tooltip>
            </View>
          </ScrollView>
        </View>
      </template>

      <template #right>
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

        <!-- 智能体实时活动与通知中心（支持按阻塞优先级或按会话分组） -->
        <Popover placement="bottom-end" :width="348" popup-class="col p-10 gap-8 rounded-8 border-1 border-line bg-panel">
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
            <View class="row items-center justify-between gap-6">
              <Text class="text-13 bold text-text">智能体活动流 (OSC 7501)</Text>
              <View class="row items-center gap-6">
                <SegmentedControl
                  :model-value="store.state.prefs.activityGroupBy"
                  :options="activityGroupOptions"
                  size="xs"
                  @update:model-value="v => { store.state.prefs.activityGroupBy = v as 'priority' | 'session'; store.savePrefs(); }"
                />
                <UiButton
                  v-if="store.state.activities.length > 0"
                  variant="ghost"
                  size="xs"
                  label="全读"
                  @click="() => { for (const a of store.state.activities) a.read = true; store.syncDockBadge(); }"
                />
              </View>
            </View>
            <Empty
              v-if="sortedActivities.length === 0"
              icon="bot"
              title="暂无待处理通知"
              description="后台分屏中的 Claude Code / Codex / rex 任务阻塞或完成时将在此汇总"
            />
            <ScrollView v-else class="col gap-6" :style="{ height: Math.min(260, sortedActivities.length * 64) }">
              <View
                v-for="act in sortedActivities"
                :key="act.id"
                role="button"
                :aria-label="act.message"
                :class="`col gap-3 p-8 rounded-6 border-1 ${act.read ? 'bg-surface border-line' : 'bg-select border-accent'}`"
                hover-class="border-accent"
                @click="() => { store.focusPane(act.paneId); close(); }"
              >
                <View class="row items-center justify-between gap-6">
                  <View class="row items-center gap-4">
                    <Badge
                      :tone="activityTone(act)"
                      :pulse="!act.read && (act.state === 'blocked' || act.state === 'attention')"
                      :label="`${act.sessionName} / ${act.windowName} · ${act.agentName}`"
                    />
                    <Badge v-if="act.kind" tone="warning" mono :label="act.kind" />
                  </View>
                  <Text class="text-10 mono text-muted">{{ act.timestamp }}</Text>
                </View>
                <Text class="text-12 text-text wrap">{{ act.message }}</Text>
              </View>
            </ScrollView>
          </template>
        </Popover>

        <Tooltip content="切换全屏 (Ctrl+Mod+F)">
          <View
            role="button"
            aria-label="切换窗口全屏"
            class="row items-center justify-center w-28 h-28 rounded-6 bg-control border-1 border-line"
            hover-class="bg-panel border-accent"
            @click="() => { void store.toggleFullscreen(); }"
          >
            <UiIcon :name="store.state.isFullscreen ? 'minimize' : 'maximize'" :size="13" class="text-muted" />
          </View>
        </Tooltip>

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
      </template>
    </WindowTitlebar>

    <!-- Mod+F 终端全文查找栏 -->
    <KuawTransition preset="collapse">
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
    </KuawTransition>

    <!-- 启动异常横幅 -->
    <View v-if="store.state.bootError" class="p-12">
      <Alert
        tone="danger"
        title="原生 PTY 扩展初始化失败"
        :description="`${store.state.bootError}（请使用 kuaw dev examples/nex 或 kuaw build examples/nex 启动）`"
      />
    </View>

    <!-- 主工作区：可折叠左侧会话栏 + 当前窗口递归分屏树 -->
    <View class="col grow">
      <Split
        v-if="store.state.prefs.sidebarOpen && !vp.compact"
        direction="horizontal"
        :size="240"
        :min="184"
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
        <Text v-if="store.activeSession.value && store.activeWindow.value" class="text-11 mono text-accent">
          {{ store.activeSession.value.name }} / {{ store.activeWindow.value.name }}
        </Text>
        <Text v-if="snap" class="text-11 mono text-muted">
          #{{ snap.id }} · PID {{ snap.pid }} · {{ snap.cols }}×{{ snap.rows }}{{ snap.altScreen ? ' · ALT' : '' }}
        </Text>
        <Text v-if="snap?.cwd" class="text-11 mono text-muted ellipsis max-w-320">{{ snap.cwd }}</Text>
      </View>
      <View class="row items-center gap-10">
        <Text class="text-11 mono text-muted">动效: {{ store.state.prefs.motionProfile }}</Text>
        <Text v-if="store.state.serverPort > 0" class="text-11 mono text-success">
          rex 127.0.0.1:{{ store.state.serverPort }}
        </Text>
        <Text class="text-11 mono text-muted">{{ store.currentThemeObj.value.name }} · {{ store.state.prefs.fontSize }}px</Text>
      </View>
    </View>

    <!-- which-key 前缀序列与 Resize Mode 浮层 HUD -->
    <KeySequenceHud
      :open="store.state.keyMode === 'leader'"
      mode-label="LEADER"
      chord="Ctrl+B"
      title="分屏、窗口与模式引导"
      :hints="leaderHints"
      @cancel="store.state.keyMode = ''"
    />
    <KeySequenceHud
      :open="store.state.keyMode === 'resize'"
      mode-label="RESIZE"
      chord="H / J / K / L"
      title="连续调整分屏比例"
      :hints="resizeHints"
      @cancel="store.state.keyMode = ''"
    />

    <!-- 全局命令面板 (Mod+Shift+P，支持主题实时预览与 15 套图标热切) -->
    <CommandPalette
      v-model:open="store.state.commandOpen"
      :items="commandItems"
      placeholder="输入命令、分屏动作、应用图标或主题名称（支持首字母缩写如 spr / tht）…"
      :on-preview="handleCommandPreview"
    />

    <!-- 快速会话与窗口切换面板 (Mod+K) -->
    <CommandPalette
      v-model:open="store.state.switcherOpen"
      :items="switcherItems"
      placeholder="输入会话名、窗口标签、目录或 Git 分支快速跳转…"
    />

    <!-- 偏好设置与四合一主题工坊 (Mod+,) -->
    <SettingsDialog v-model:open="store.state.settingsOpen" :store="store" />

    <!-- 全局轻提示宿主 -->
    <ToastHost />
  </View>
</template>
