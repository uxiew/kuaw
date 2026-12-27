// Nex 工作台核心响应式状态与 PTY / rex / kex CLI 协调中心（对标 Rex 1.0.2 & Nex 0.4.0）：
// - 三级拓扑：Session（会话工作区）-> Window（顶部窗口标签）-> Block/Pane（递归二分分屏树 LayoutNode）；
// - 会话与分屏拓扑持久化恢复：原子落盘并在重启时按开关还原全部会话、窗口标签、分屏比例与工作目录；
// - 系统原生能力联动：沉浸式标题栏（hiddenInset / frameless）、Dock 未读角标、后台阻塞 Dock 弹跳、7 种合成状态耳标音、15 套动态应用图标；
// - 完整响应 dirty / meta / alert / clipboard (OSC 52) / bell / exit / cli_spawn / cli_action / cli_close 事件。
import { computed, reactive, watch } from 'vue';
import {
  APP_ICON_VARIANTS, basename, clipboard, createStorage, dirname, fs, generateAppIconPngUri,
  getWindowState, notify, os, playSoundCue, pty, requestUserAttention, setAppBadge, setAppIcon,
  setMotionProfile, setWindowAlwaysOnTop, setWindowMinSize, setWindowTitle, setWindowTitlebar,
  shell, toggleWindowFullscreen,
  type AgentBlockKind, type AgentState, type AppIconVariantId, type MotionProfile,
  type PtySearchMatch, type PtyServerInfo, type PtySnapshot, type SystemSoundCue, type WindowTitlebarStyle,
} from '@kuaw/vue';
import { useToast } from '@kuaw/ui';
import {
  adjustNearestSplitRatio, collectPaneIds, equalizeSplits, findAdjacentPane, hasPaneId,
  hydrateLayoutBlueprint, makeLeaf, removeLeaf, serializeLayoutBlueprint, splitLeafSide,
  swapLeaves, updateSplitRatio,
  type LayoutBlueprint, type LayoutNode, type NavDirection, type SplitDirection, type SplitSide,
} from './layout.ts';
import { applyNexTheme, BUILTIN_THEMES, parseExternalTheme, type NexTheme } from './themes.ts';

export interface NexWindow {
  id: string;
  name: string;
  root: LayoutNode;
  activePaneId: number;
  zoomedPaneId: number | null;
  createdAt: number;
}

export interface NexSession {
  id: string;
  name: string;
  windows: NexWindow[];
  activeWindowId: string;
  createdAt: number;
}

export interface AgentActivityItem {
  readonly id: number;
  readonly paneId: number;
  readonly sessionId: string;
  readonly sessionName: string;
  readonly windowName: string;
  readonly agentName: string;
  readonly state: AgentState;
  readonly kind: AgentBlockKind;
  readonly message: string;
  readonly timestamp: string;
  read: boolean;
}

export interface NexPersistedPrefs {
  themeId: string;
  customThemes: NexTheme[];
  fontSize: number;
  scrollback: number;
  defaultShell: string;
  sidebarOpen: boolean;
  alwaysOnTop: boolean;
  closeToTray: boolean;
  motionProfile: MotionProfile;
  titlebarStyle: WindowTitlebarStyle;
  appIconId: AppIconVariantId;
  soundEnabled: boolean;
  soundVolume: number;
  bellSound: boolean;
  dockBadgeEnabled: boolean;
  dockBounceEnabled: boolean;
  restoreSessions: boolean;
  osc52Clipboard: boolean;
  activityGroupBy: 'priority' | 'session';
}

interface PersistedWindowSeed {
  name: string;
  tree: LayoutBlueprint;
}

interface PersistedSessionSeed {
  name: string;
  activeWindowIndex: number;
  windows: PersistedWindowSeed[];
}

interface PersistedTopology {
  activeSessionIndex: number;
  sessions: PersistedSessionSeed[];
}

const DEFAULT_PREFS: NexPersistedPrefs = {
  themeId: 'nex-dark',
  customThemes: [],
  fontSize: 13,
  scrollback: 3000,
  defaultShell: '',
  sidebarOpen: true,
  alwaysOnTop: false,
  closeToTray: true,
  motionProfile: 'snappy',
  titlebarStyle: os.platform() === 'macos' ? 'hiddenInset' : 'default',
  appIconId: 'blue-black',
  soundEnabled: true,
  soundVolume: 65,
  bellSound: true,
  dockBadgeEnabled: true,
  dockBounceEnabled: true,
  restoreSessions: true,
  osc52Clipboard: true,
  activityGroupBy: 'priority',
};

let sessionSeq = 1;
let windowSeq = 1;
let activitySeq = 1;

function nowTimeLabel(): string {
  const d = new Date();
  const pad = (n: number) => String(n).padStart(2, '0');
  return `${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`;
}

export function collectSessionPaneIds(sess: NexSession): number[] {
  const out: number[] = [];
  for (const w of sess.windows) collectPaneIds(w.root, out);
  return out;
}

export function shellQuotePath(raw: string): string {
  if (!raw) return "''";
  if (os.platform() === 'windows') {
    return /[\s"&|<>^()]/.test(raw) ? `"${raw.replace(/"/g, '""')}"` : raw;
  }
  return /^[A-Za-z0-9_./:@+-]+$/.test(raw) ? raw : `'${raw.replace(/'/g, "'\\''")}'`;
}

export function agentPriorityRank(st: AgentState): number {
  if (st === 'blocked') return 5;
  if (st === 'attention') return 4;
  if (st === 'error') return 3;
  if (st === 'done') return 2;
  if (st === 'working') return 1;
  return 0;
}

export function createNexStore() {
  const storage = createStorage({ appName: 'kuaw-nex', namespace: 'preferences' });
  const saved = storage.get<Partial<NexPersistedPrefs>>('prefs', {}) ?? {};
  const prefs: NexPersistedPrefs = {
    ...DEFAULT_PREFS,
    ...saved,
    customThemes: Array.isArray(saved.customThemes) ? saved.customThemes : [],
  };
  const toast = useToast();

  const state = reactive({
    ready: false,
    bootError: '',
    serverPort: 0,
    nexHome: '',
    cliBin: '',
    sessions: [] as NexSession[],
    activeSessionId: '',
    panes: {} as Record<number, PtySnapshot>,
    scrollOffsets: {} as Record<number, number>,
    activities: [] as AgentActivityItem[],
    prefs,
    previewThemeId: '' as string,
    isFullscreen: false,
    keyMode: '' as '' | 'leader' | 'resize',
    copyFlashPaneId: 0,
    copyFlashTick: 0,
    // 浮层控制
    commandOpen: false,
    switcherOpen: false,
    settingsOpen: false,
    findOpen: false,
    findQuery: '',
    findCaseSensitive: false,
    findMatches: [] as PtySearchMatch[],
    findIndex: 0,
  });

  const allThemes = computed<readonly NexTheme[]>(() => [
    ...BUILTIN_THEMES,
    ...state.prefs.customThemes,
  ]);

  const currentThemeObj = computed<NexTheme>(() => {
    const targetId = state.previewThemeId || state.prefs.themeId;
    return allThemes.value.find(t => t.id === targetId) ?? BUILTIN_THEMES[0]!;
  });

  const activeSession = computed<NexSession | undefined>(() =>
    state.sessions.find(s => s.id === state.activeSessionId) ?? state.sessions[0],
  );

  const activeWindow = computed<NexWindow | undefined>(() => {
    const sess = activeSession.value;
    if (!sess) return undefined;
    return sess.windows.find(w => w.id === sess.activeWindowId) ?? sess.windows[0];
  });

  const activePaneId = computed<number>(() => activeWindow.value?.activePaneId ?? 0);
  const activeSnapshot = computed<PtySnapshot | undefined>(() => state.panes[activePaneId.value]);

  const totalUnreadAlerts = computed<number>(() => {
    let sum = 0;
    for (const snap of Object.values(state.panes)) sum += snap.unreadAlerts;
    return sum;
  });

  const unreadActivityCount = computed<number>(() =>
    state.activities.reduce((acc, a) => acc + (a.read ? 0 : 1), 0),
  );

  function savePrefs(): void {
    storage.set('prefs', { ...state.prefs, customThemes: [...state.prefs.customThemes] });
  }

  function syncDockBadge(): void {
    const unread = Math.max(totalUnreadAlerts.value, unreadActivityCount.value);
    const label = state.prefs.dockBadgeEnabled && unread > 0 ? String(unread) : '';
    void setAppBadge(label);
  }

  watch([totalUnreadAlerts, unreadActivityCount, () => state.prefs.dockBadgeEnabled], syncDockBadge);

  function triggerCue(cue: SystemSoundCue): void {
    if (!state.prefs.soundEnabled || state.prefs.soundVolume <= 0) return;
    void playSoundCue(cue, Math.min(1, Math.max(0, state.prefs.soundVolume / 100)));
  }

  function triggerCopyFlash(paneId: number): void {
    state.copyFlashPaneId = paneId;
    state.copyFlashTick++;
  }

  function setMotion(profile: MotionProfile): void {
    state.prefs.motionProfile = profile;
    setMotionProfile(profile);
    savePrefs();
  }

  async function setTitlebar(style: WindowTitlebarStyle): Promise<void> {
    state.prefs.titlebarStyle = style;
    savePrefs();
    await setWindowTitlebar(style);
  }

  async function selectAppIcon(variantId: AppIconVariantId, persist = true): Promise<void> {
    const exists = APP_ICON_VARIANTS.some(v => v.id === variantId);
    if (!exists) return;
    state.prefs.appIconId = variantId;
    if (persist) savePrefs();
    const uri = generateAppIconPngUri(variantId);
    await setAppIcon(uri);
  }

  async function toggleFullscreen(): Promise<void> {
    state.isFullscreen = await toggleWindowFullscreen();
  }

  // ---------- 三级会话与分屏拓扑持久化 ----------
  let topoTimer: ReturnType<typeof setTimeout> | undefined;

  function saveTopologyNow(): void {
    if (!state.ready) return;
    if (!state.prefs.restoreSessions) {
      storage.delete('topology');
      return;
    }
    const activeSessIdx = Math.max(0, state.sessions.findIndex(s => s.id === state.activeSessionId));
    const payload: PersistedTopology = {
      activeSessionIndex: activeSessIdx,
      sessions: state.sessions.map(sess => {
        const activeWinIdx = Math.max(0, sess.windows.findIndex(w => w.id === sess.activeWindowId));
        return {
          name: sess.name,
          activeWindowIndex: activeWinIdx,
          windows: sess.windows.map(win => ({
            name: win.name,
            tree: serializeLayoutBlueprint(win.root, pid => ({
              cwd: state.panes[pid]?.cwd || os.cwd(),
              title: state.panes[pid]?.title || win.name,
            })),
          })),
        };
      }),
    };
    storage.set('topology', payload);
  }

  function scheduleSaveTopology(): void {
    if (!state.ready) return;
    if (topoTimer) clearTimeout(topoTimer);
    topoTimer = setTimeout(saveTopologyNow, 120);
  }

  function selectTheme(themeId: string, persist = true): void {
    const hit = allThemes.value.find(t => t.id === themeId);
    if (!hit) return;
    if (persist) {
      state.previewThemeId = '';
      state.prefs.themeId = hit.id;
      savePrefs();
    } else {
      state.previewThemeId = hit.id;
    }
    applyNexTheme(hit);
  }

  function restoreCommittedTheme(): void {
    if (!state.previewThemeId) return;
    state.previewThemeId = '';
    const hit = allThemes.value.find(t => t.id === state.prefs.themeId) ?? BUILTIN_THEMES[0]!;
    applyNexTheme(hit);
  }

  function importThemeText(raw: string, fallbackName?: string): NexTheme {
    const parsed = parseExternalTheme(raw, fallbackName);
    const idx = state.prefs.customThemes.findIndex(t => t.id === parsed.id);
    if (idx >= 0) state.prefs.customThemes.splice(idx, 1, parsed);
    else state.prefs.customThemes.push(parsed);
    selectTheme(parsed.id, true);
    toast.success(`已导入并应用主题「${parsed.name}」`);
    return parsed;
  }

  function updateAnsiColor(index: number, hex: string): void {
    if (index < 0 || index >= 16) return;
    const cleaned = hex.trim();
    if (!/^#[\da-fA-F]{6}$/.test(cleaned)) return;
    const cur = currentThemeObj.value;
    const nextAnsi = cur.ansi.map((c, i) => (i === index ? (cleaned.toLowerCase() as `#${string}`) : c));
    const customId = cur.id.startsWith('custom-') ? cur.id : `custom-${cur.id}`;
    const customized: NexTheme = {
      ...cur,
      id: customId,
      name: cur.name.endsWith(' (Custom)') ? cur.name : `${cur.name} (Custom)`,
      ansi: nextAnsi,
    };
    const idx = state.prefs.customThemes.findIndex(t => t.id === customId);
    if (idx >= 0) state.prefs.customThemes.splice(idx, 1, customized);
    else state.prefs.customThemes.push(customized);
    selectTheme(customId, true);
  }

  function setFontSize(sz: number): void {
    const clamped = Math.min(20, Math.max(11, Math.round(sz)));
    if (clamped === state.prefs.fontSize) return;
    state.prefs.fontSize = clamped;
    savePrefs();
  }

  async function toggleAlwaysOnTop(val?: boolean): Promise<void> {
    const next = val !== undefined ? val : !state.prefs.alwaysOnTop;
    state.prefs.alwaysOnTop = next;
    savePrefs();
    await setWindowAlwaysOnTop(next);
  }

  const pendingRefresh = new Set<number>();
  let refreshInFlight = false;

  async function refreshPaneSnapshot(paneId: number): Promise<void> {
    if (!paneId) return;
    pendingRefresh.add(paneId);
    if (refreshInFlight) return;
    refreshInFlight = true;
    try {
      while (pendingRefresh.size > 0) {
        const ids = [...pendingRefresh];
        pendingRefresh.clear();
        await Promise.all(ids.map(async id => {
          try {
            const off = state.scrollOffsets[id] ?? 0;
            const isFocused = id === activePaneId.value;
            const snap = await pty.snapshot(id, { scrollOffset: off, focused: isFocused });
            state.panes[id] = snap;
            state.scrollOffsets[id] = snap.scrollOffset;
            if (isFocused) {
              const branchSuffix = snap.gitBranch ? ` (${snap.gitBranch})` : '';
              const dirName = basename(snap.cwd) || snap.cwd;
              void setWindowTitle(`${snap.title || dirName}${branchSuffix} — kuaw Nex`);
            }
          } catch {}
        }));
      }
    } finally {
      refreshInFlight = false;
    }
  }

  function findPaneOwner(paneId: number): { sess: NexSession; win: NexWindow } | undefined {
    for (const sess of state.sessions) {
      for (const win of sess.windows) {
        if (hasPaneId(win.root, paneId)) return { sess, win };
      }
    }
    return undefined;
  }

  function sessionOfPane(paneId: number): NexSession | undefined {
    return findPaneOwner(paneId)?.sess;
  }

  function focusPane(paneId: number): void {
    const owner = findPaneOwner(paneId);
    if (!owner) return;
    const { sess, win } = owner;
    const prevPane = activePaneId.value;
    state.activeSessionId = sess.id;
    sess.activeWindowId = win.id;
    win.activePaneId = paneId;
    if (win.zoomedPaneId && win.zoomedPaneId !== paneId) {
      win.zoomedPaneId = null;
    }
    const snap = state.panes[paneId];
    if (snap && snap.unreadAlerts > 0) {
      void pty.clearAlerts(paneId).then(() => refreshPaneSnapshot(paneId));
    }
    for (const act of state.activities) {
      if (act.paneId === paneId) act.read = true;
    }
    if (prevPane && prevPane !== paneId) void refreshPaneSnapshot(prevPane);
    void refreshPaneSnapshot(paneId);
    scheduleSaveTopology();
  }

  function focusWindow(windowId: string, sessionId?: string): void {
    const sess = sessionId
      ? state.sessions.find(s => s.id === sessionId)
      : state.sessions.find(s => s.windows.some(w => w.id === windowId));
    if (!sess) return;
    const win = sess.windows.find(w => w.id === windowId);
    if (!win) return;
    state.activeSessionId = sess.id;
    sess.activeWindowId = win.id;
    focusPane(win.activePaneId);
  }

  function cycleWindow(step: 1 | -1): void {
    const sess = activeSession.value;
    if (!sess || sess.windows.length <= 1) return;
    const curIdx = Math.max(0, sess.windows.findIndex(w => w.id === sess.activeWindowId));
    const nextWin = sess.windows[(curIdx + step + sess.windows.length) % sess.windows.length];
    if (nextWin) focusWindow(nextWin.id, sess.id);
  }

  function focusSession(sessionId: string): void {
    const sess = state.sessions.find(s => s.id === sessionId);
    if (!sess) return;
    state.activeSessionId = sess.id;
    const win = sess.windows.find(w => w.id === sess.activeWindowId) ?? sess.windows[0];
    if (win) focusPane(win.activePaneId);
  }

  function renameSession(sessionId: string, nextName: string): void {
    const cleaned = nextName.trim();
    const sess = state.sessions.find(s => s.id === sessionId);
    if (!sess || !cleaned) return;
    sess.name = cleaned;
    scheduleSaveTopology();
  }

  function renameWindow(windowId: string, nextName: string): void {
    const cleaned = nextName.trim();
    if (!cleaned) return;
    for (const sess of state.sessions) {
      const win = sess.windows.find(w => w.id === windowId);
      if (win) {
        win.name = cleaned;
        scheduleSaveTopology();
        return;
      }
    }
  }

  async function createSession(opts?: { name?: string; cwd?: string; cmd?: string }): Promise<NexSession | null> {
    try {
      const sid = `sess-${sessionSeq++}`;
      const wid = `win-${windowSeq++}`;
      const defaultCwd = opts?.cwd ?? (activeSnapshot.value?.cwd || os.cwd());
      const meta = await pty.spawn({
        cols: 100,
        rows: 30,
        scrollback: state.prefs.scrollback,
        cwd: defaultCwd,
        shell: state.prefs.defaultShell || undefined,
        cmd: opts?.cmd,
        sessionId: sid,
        windowId: wid,
        title: opts?.name,
      });
      const label = opts?.name || basename(meta.cwd) || `会话 ${state.sessions.length + 1}`;
      const win: NexWindow = {
        id: wid,
        name: opts?.name || basename(meta.cwd) || '终端 1',
        root: makeLeaf(meta.id),
        activePaneId: meta.id,
        zoomedPaneId: null,
        createdAt: Date.now(),
      };
      const sess: NexSession = {
        id: sid,
        name: label,
        windows: [win],
        activeWindowId: wid,
        createdAt: Date.now(),
      };
      state.sessions.push(sess);
      state.activeSessionId = sess.id;
      state.scrollOffsets[meta.id] = 0;
      await refreshPaneSnapshot(meta.id);
      saveTopologyNow();
      return sess;
    } catch (e) {
      toast.error('新建终端会话失败', (e as Error).message);
      return null;
    }
  }

  async function createWindow(opts?: { sessionId?: string; name?: string; cwd?: string; cmd?: string; focus?: boolean }): Promise<NexWindow | null> {
    const sess = (opts?.sessionId ? state.sessions.find(s => s.id === opts.sessionId) : undefined) ?? activeSession.value;
    if (!sess) {
      const created = await createSession({ name: opts?.name, cwd: opts?.cwd, cmd: opts?.cmd });
      return created?.windows[0] ?? null;
    }
    try {
      const wid = `win-${windowSeq++}`;
      const defaultCwd = opts?.cwd ?? (activeSnapshot.value?.cwd || os.cwd());
      const meta = await pty.spawn({
        cols: 100,
        rows: 30,
        scrollback: state.prefs.scrollback,
        cwd: defaultCwd,
        shell: state.prefs.defaultShell || undefined,
        cmd: opts?.cmd,
        sessionId: sess.id,
        windowId: wid,
        title: opts?.name,
      });
      const win: NexWindow = {
        id: wid,
        name: opts?.name || basename(meta.cwd) || `窗口 ${sess.windows.length + 1}`,
        root: makeLeaf(meta.id),
        activePaneId: meta.id,
        zoomedPaneId: null,
        createdAt: Date.now(),
      };
      sess.windows.push(win);
      state.scrollOffsets[meta.id] = 0;
      if (opts?.focus !== false) {
        state.activeSessionId = sess.id;
        sess.activeWindowId = wid;
      }
      await refreshPaneSnapshot(meta.id);
      saveTopologyNow();
      return win;
    } catch (e) {
      toast.error('新建窗口标签失败', (e as Error).message);
      return null;
    }
  }

  async function splitActivePane(
    directionOrSide: SplitDirection | SplitSide,
    opts?: { cmd?: string; title?: string; cwd?: string; focus?: boolean },
  ): Promise<number> {
    const sess = activeSession.value;
    const win = activeWindow.value;
    if (!sess || !win) {
      const created = await createSession({ cmd: opts?.cmd, cwd: opts?.cwd, name: opts?.title });
      return created?.windows[0]?.activePaneId ?? 0;
    }
    const side: SplitSide = directionOrSide === 'horizontal'
      ? 'right'
      : directionOrSide === 'vertical'
        ? 'below'
        : directionOrSide;
    const isHoriz = side === 'left' || side === 'right';
    const baseSnap = state.panes[win.activePaneId];
    try {
      const meta = await pty.spawn({
        cols: Math.max(24, Math.floor((baseSnap?.cols ?? 100) / (isHoriz ? 2 : 1))),
        rows: Math.max(8, Math.floor((baseSnap?.rows ?? 30) / (!isHoriz ? 2 : 1))),
        scrollback: state.prefs.scrollback,
        cwd: opts?.cwd ?? baseSnap?.cwd ?? os.cwd(),
        shell: state.prefs.defaultShell || undefined,
        cmd: opts?.cmd,
        sessionId: sess.id,
        windowId: win.id,
        title: opts?.title,
      });
      const shouldFocus = opts?.focus !== false;
      // 对齐 Rex Zoomed Split 规则：focus=true 时自动解除当前分屏缩放并切入新窗格，focus=false 时保持原缩放不打断
      if (shouldFocus) win.zoomedPaneId = null;
      win.root = splitLeafSide(win.root, win.activePaneId, meta.id, side);
      const oldActive = win.activePaneId;
      if (shouldFocus) win.activePaneId = meta.id;
      state.scrollOffsets[meta.id] = 0;
      await Promise.all([refreshPaneSnapshot(oldActive), refreshPaneSnapshot(meta.id)]);
      saveTopologyNow();
      return meta.id;
    } catch (e) {
      toast.error('创建分屏失败', (e as Error).message);
      return 0;
    }
  }

  function detachPaneFromTree(paneId: number): void {
    const owner = findPaneOwner(paneId);
    delete state.panes[paneId];
    delete state.scrollOffsets[paneId];
    if (!owner) return;
    const { sess, win } = owner;
    const nextRoot = removeLeaf(win.root, paneId);
    if (!nextRoot) {
      const wIdx = sess.windows.findIndex(w => w.id === win.id);
      if (wIdx >= 0) sess.windows.splice(wIdx, 1);
      if (sess.windows.length > 0) {
        const fallbackWin = sess.windows[Math.max(0, wIdx - 1)]!;
        if (sess.activeWindowId === win.id) {
          sess.activeWindowId = fallbackWin.id;
          if (state.activeSessionId === sess.id) focusPane(fallbackWin.activePaneId);
        }
        saveTopologyNow();
        return;
      }
      const idx = state.sessions.findIndex(s => s.id === sess.id);
      if (idx >= 0) state.sessions.splice(idx, 1);
      if (state.activeSessionId === sess.id) {
        const fallback = state.sessions[Math.max(0, idx - 1)];
        state.activeSessionId = fallback?.id ?? '';
        const fw = fallback?.windows[0];
        if (fw) focusPane(fw.activePaneId);
      }
      saveTopologyNow();
      return;
    }
    win.root = nextRoot;
    if (win.zoomedPaneId === paneId) win.zoomedPaneId = null;
    if (win.activePaneId === paneId) {
      const remaining = collectPaneIds(nextRoot);
      win.activePaneId = remaining[0] ?? 0;
      if (win.activePaneId) void refreshPaneSnapshot(win.activePaneId);
    }
    saveTopologyNow();
  }

  async function closePane(paneId: number): Promise<void> {
    if (!paneId) return;
    await pty.close(paneId).catch(() => {});
    detachPaneFromTree(paneId);
    if (state.sessions.length === 0) {
      await createSession();
    }
  }

  async function closeWindow(windowId: string): Promise<void> {
    const sess = state.sessions.find(s => s.windows.some(w => w.id === windowId));
    const win = sess?.windows.find(w => w.id === windowId);
    if (!sess || !win) return;
    const ids = collectPaneIds(win.root);
    await Promise.all(ids.map(id => pty.close(id).catch(() => {})));
    for (const id of ids) detachPaneFromTree(id);
    if (state.sessions.length === 0) {
      await createSession();
    }
  }

  async function closeSession(sessionId: string): Promise<void> {
    const sess = state.sessions.find(s => s.id === sessionId);
    if (!sess) return;
    const ids = collectSessionPaneIds(sess);
    await Promise.all(ids.map(id => pty.close(id).catch(() => {})));
    for (const id of ids) {
      delete state.panes[id];
      delete state.scrollOffsets[id];
    }
    const idx = state.sessions.findIndex(s => s.id === sessionId);
    if (idx >= 0) state.sessions.splice(idx, 1);
    if (state.sessions.length === 0) {
      await createSession();
    } else if (state.activeSessionId === sessionId) {
      const next = state.sessions[Math.max(0, idx - 1)]!;
      focusSession(next.id);
    }
    saveTopologyNow();
  }

  function toggleZoom(paneId?: number, mode: 'toggle' | 'on' | 'off' = 'toggle'): void {
    const win = paneId ? findPaneOwner(paneId)?.win : activeWindow.value;
    if (!win) return;
    const target = paneId ?? win.activePaneId;
    if (collectPaneIds(win.root).length <= 1 || mode === 'off') {
      win.zoomedPaneId = null;
      return;
    }
    win.zoomedPaneId = mode === 'on' ? target : (win.zoomedPaneId === target ? null : target);
    win.activePaneId = target;
  }

  function navigateAdjacent(dir: NavDirection): void {
    const win = activeWindow.value;
    if (!win || win.zoomedPaneId) return;
    const next = findAdjacentPane(win.root, win.activePaneId, dir);
    if (next) focusPane(next);
  }

  function nudgeActiveSplit(dir: NavDirection, step = 0.05): void {
    const win = activeWindow.value;
    if (!win) return;
    win.root = adjustNearestSplitRatio(win.root, win.activePaneId, dir, step);
    scheduleSaveTopology();
  }

  function equalizeActiveSplits(): void {
    const win = activeWindow.value;
    if (!win) return;
    win.root = equalizeSplits(win.root);
    scheduleSaveTopology();
  }

  function onSplitResize(splitId: string, firstPx: number, totalPx: number): void {
    const win = activeWindow.value;
    if (!win || totalPx <= 0) return;
    win.root = updateSplitRatio(win.root, splitId, firstPx / totalPx);
    scheduleSaveTopology();
  }

  function scrollPaneBy(paneId: number, deltaLines: number): void {
    const snap = state.panes[paneId];
    if (!snap || snap.altScreen) return;
    const cur = state.scrollOffsets[paneId] ?? 0;
    const next = Math.max(0, Math.min(snap.scrollbackLen, cur + deltaLines));
    if (next !== cur) {
      state.scrollOffsets[paneId] = next;
      void refreshPaneSnapshot(paneId);
    }
  }

  function scrollPaneToBottom(paneId: number): void {
    if ((state.scrollOffsets[paneId] ?? 0) !== 0) {
      state.scrollOffsets[paneId] = 0;
      void refreshPaneSnapshot(paneId);
    }
  }

  // ---------- OSC 133;A 命令提示符跳转 (Mod+ArrowUp / Mod+ArrowDown) ----------
  function jumpToPrompt(dir: -1 | 1): boolean {
    const pid = activePaneId.value;
    const snap = state.panes[pid];
    if (!pid || !snap || snap.altScreen) return false;
    const prompts = snap.promptRows;
    if (!prompts || prompts.length === 0) {
      scrollPaneBy(pid, dir < 0 ? 12 : -12);
      return false;
    }
    const curOff = state.scrollOffsets[pid] ?? 0;
    const curTopVirt = snap.scrollbackLen - curOff;
    let targetVirt: number | undefined;
    if (dir < 0) {
      for (let i = prompts.length - 1; i >= 0; i--) {
        if (prompts[i]! < curTopVirt) {
          targetVirt = prompts[i];
          break;
        }
      }
      if (targetVirt === undefined) targetVirt = prompts[0];
    } else {
      for (let i = 0; i < prompts.length; i++) {
        if (prompts[i]! > curTopVirt) {
          targetVirt = prompts[i];
          break;
        }
      }
      if (targetVirt === undefined) {
        scrollPaneToBottom(pid);
        return true;
      }
    }
    if (targetVirt !== undefined) {
      const nextOff = Math.max(0, Math.min(snap.scrollbackLen, snap.scrollbackLen - targetVirt));
      state.scrollOffsets[pid] = nextOff;
      void refreshPaneSnapshot(pid);
      return true;
    }
    return false;
  }

  // ---------- 外部文件与文件夹拖放 ----------
  async function dropFilesToPane(paneId: number, paths: readonly string[]): Promise<void> {
    if (!paneId || paths.length === 0) return;
    focusPane(paneId);
    scrollPaneToBottom(paneId);
    const quoted = paths.map(shellQuotePath).join(' ');
    await pty.write(paneId, `${quoted} `, { paste: true });
  }

  async function dropPathsToWindowBar(paths: readonly string[]): Promise<void> {
    for (const raw of paths) {
      if (!raw) continue;
      const st = fs.stat(raw);
      const dir = st?.isDirectory ? raw : dirname(raw);
      if (dir) {
        await createWindow({ cwd: dir, name: basename(dir) || '目录' });
      }
    }
  }

  async function runFind(query?: string): Promise<void> {
    if (query !== undefined) state.findQuery = query;
    const q = state.findQuery.trim();
    const pid = activePaneId.value;
    if (!q || !pid) {
      state.findMatches = [];
      state.findIndex = 0;
      return;
    }
    try {
      const res = await pty.search(pid, q, { caseSensitive: state.findCaseSensitive, maxHits: 200 });
      state.findMatches = [...res.matches];
      state.findIndex = 0;
      const first = res.matches[0];
      if (first) {
        state.scrollOffsets[pid] = first.scrollOffset;
        await refreshPaneSnapshot(pid);
      }
    } catch {}
  }

  function stepFindMatch(dir: 1 | -1): void {
    const list = state.findMatches;
    const pid = activePaneId.value;
    if (!list.length || !pid) return;
    state.findIndex = (state.findIndex + dir + list.length) % list.length;
    const hit = list[state.findIndex];
    if (hit) {
      state.scrollOffsets[pid] = hit.scrollOffset;
      void refreshPaneSnapshot(pid);
    }
  }

  async function copyPaneCapture(paneId: number): Promise<void> {
    const txt = await pty.capture(paneId, { scrollback: false, trim: true });
    await clipboard.writeText(txt);
    triggerCopyFlash(paneId);
    toast.info('已复制当前窗格屏幕文本');
  }

  async function revealPaneCwd(paneId: number): Promise<void> {
    const cwd = state.panes[paneId]?.cwd;
    if (cwd) await shell.revealItem(cwd);
  }

  // ---------- Rex 4 级目标解析器 (1.完整 ID -> 2.不区分大小写名称 -> 3.1-based 序号 -> 4.ID 后缀) ----------
  function resolveSessionByTarget(target: string): NexSession | undefined {
    const t = target.trim();
    if (!t) return activeSession.value;
    const low = t.toLowerCase();
    return state.sessions.find(s => s.id === t)
      ?? state.sessions.find(s => s.name.toLowerCase() === low)
      ?? (/^\d+$/.test(t) ? state.sessions[Number(t) - 1] : undefined)
      ?? state.sessions.find(s => s.id.endsWith(t));
  }

  function resolveWindowByTarget(target: string, sess = activeSession.value): NexWindow | undefined {
    if (!sess) return undefined;
    const t = target.trim();
    if (!t) return activeWindow.value;
    const low = t.toLowerCase();
    return sess.windows.find(w => w.id === t)
      ?? sess.windows.find(w => w.name.toLowerCase() === low)
      ?? (/^\d+$/.test(t) ? sess.windows[Number(t) - 1] : undefined)
      ?? sess.windows.find(w => w.id.endsWith(t));
  }

  function resolvePaneByTarget(target: string): number {
    const t = target.trim();
    if (!t) return activePaneId.value;
    if (/^\d+$/.test(t)) {
      const num = Number(t);
      if (findPaneOwner(num)) return num;
      const win = activeWindow.value;
      if (win) {
        const leaves = collectPaneIds(win.root);
        if (num >= 1 && num <= leaves.length) return leaves[num - 1]!;
      }
    }
    const low = t.toLowerCase();
    for (const [idStr, snap] of Object.entries(state.panes)) {
      if (snap.title.toLowerCase() === low || snap.agentName.toLowerCase() === low) return Number(idStr);
    }
    return 0;
  }

  function handleCliAction(ev: {
    action: string;
    paneId: number;
    target: string;
    name?: string;
    mode?: string;
    dir?: string;
    delta?: number;
  }): void {
    const { action, paneId, target, name, mode, dir, delta } = ev;
    if (action === 'focus') {
      if (target === 'left' || target === 'right' || target === 'up' || target === 'down') {
        if (paneId) focusPane(paneId);
        navigateAdjacent(target);
        return;
      }
      const win = (paneId ? findPaneOwner(paneId)?.win : undefined) ?? activeWindow.value;
      if (win && (target === 'next' || target === 'prev')) {
        const ids = collectPaneIds(win.root);
        const cur = Math.max(0, ids.indexOf(win.activePaneId));
        const step = target === 'prev' ? -1 : 1;
        const nextId = ids[(cur + step + ids.length) % ids.length];
        if (nextId) focusPane(nextId);
        return;
      }
      const resolved = resolvePaneByTarget(target);
      if (resolved) focusPane(resolved);
      return;
    }
    if (action === 'focus_session') {
      const s = resolveSessionByTarget(target);
      if (s) focusSession(s.id);
      return;
    }
    if (action === 'focus_window') {
      const w = resolveWindowByTarget(target);
      if (w) focusWindow(w.id);
      return;
    }
    if (action === 'zoom') {
      const zMode = (mode === 'on' || mode === 'off') ? mode : 'toggle';
      toggleZoom(paneId || activePaneId.value, zMode);
      return;
    }
    if (action === 'swap') {
      const src = paneId || activePaneId.value;
      const dst = resolvePaneByTarget(target);
      const owner = findPaneOwner(src);
      if (owner && dst && hasPaneId(owner.win.root, dst)) {
        owner.win.root = swapLeaves(owner.win.root, src, dst);
        scheduleSaveTopology();
      }
      return;
    }
    if (action === 'resize_split') {
      if (dir === 'left' || dir === 'right' || dir === 'up' || dir === 'down') {
        if (paneId) focusPane(paneId);
        nudgeActiveSplit(dir, Math.min(0.25, Math.max(0.02, (delta ?? 5) * 0.01)));
      }
      return;
    }
    if (action === 'rename_session' && name) {
      const s = resolveSessionByTarget(target);
      if (s) renameSession(s.id, name);
      return;
    }
    if (action === 'rename_window' && name) {
      const w = resolveWindowByTarget(target);
      if (w) renameWindow(w.id, name);
      return;
    }
    if (action === 'rename_block') {
      if (paneId) void refreshPaneSnapshot(paneId);
      scheduleSaveTopology();
      return;
    }
    if (action === 'close_session') {
      const s = resolveSessionByTarget(target);
      if (s) void closeSession(s.id);
      return;
    }
    if (action === 'close_window') {
      const w = resolveWindowByTarget(target);
      if (w) void closeWindow(w.id);
      return;
    }
    if (action === 'open' && target) {
      if (shell.isSafeExternalUrl(target)) void shell.openExternal(target);
      else void shell.openPath(target);
    }
  }

  async function restoreSavedTopology(topo: PersistedTopology): Promise<boolean> {
    if (!Array.isArray(topo.sessions) || topo.sessions.length === 0) return false;
    const restoredSessions: NexSession[] = [];
    for (const sSeed of topo.sessions) {
      if (!Array.isArray(sSeed.windows) || sSeed.windows.length === 0) continue;
      const sid = `sess-${sessionSeq++}`;
      const restoredWindows: NexWindow[] = [];
      for (const wSeed of sSeed.windows) {
        if (!wSeed?.tree) continue;
        const wid = `win-${windowSeq++}`;
        let firstPaneId = 0;
        const root = await hydrateLayoutBlueprint(wSeed.tree, async leaf => {
          const validCwd = (leaf.cwd && fs.stat(leaf.cwd)?.isDirectory) ? leaf.cwd : os.cwd();
          const meta = await pty.spawn({
            cols: 100,
            rows: 30,
            scrollback: state.prefs.scrollback,
            cwd: validCwd,
            shell: state.prefs.defaultShell || undefined,
            sessionId: sid,
            windowId: wid,
            title: leaf.title,
          });
          state.scrollOffsets[meta.id] = 0;
          if (!firstPaneId) firstPaneId = meta.id;
          await refreshPaneSnapshot(meta.id);
          return meta.id;
        });
        if (firstPaneId) {
          restoredWindows.push({
            id: wid,
            name: wSeed.name || `窗口 ${restoredWindows.length + 1}`,
            root,
            activePaneId: firstPaneId,
            zoomedPaneId: null,
            createdAt: Date.now(),
          });
        }
      }
      if (restoredWindows.length > 0) {
        const winIdx = Math.min(restoredWindows.length - 1, Math.max(0, sSeed.activeWindowIndex || 0));
        restoredSessions.push({
          id: sid,
          name: sSeed.name || `会话 ${restoredSessions.length + 1}`,
          windows: restoredWindows,
          activeWindowId: restoredWindows[winIdx]!.id,
          createdAt: Date.now(),
        });
      }
    }
    if (restoredSessions.length === 0) return false;
    state.sessions.push(...restoredSessions);
    const sessIdx = Math.min(restoredSessions.length - 1, Math.max(0, topo.activeSessionIndex || 0));
    state.activeSessionId = restoredSessions[sessIdx]!.id;
    return true;
  }

  // ---------- 挂载底层 PTY / rex / kex CLI 实时事件 ----------
  const stops: (() => void)[] = [];

  async function boot(): Promise<void> {
    applyNexTheme(currentThemeObj.value);
    setMotionProfile(state.prefs.motionProfile);
    void setWindowMinSize(760, 480);
    void setWindowTitlebar(state.prefs.titlebarStyle);
    void getWindowState().then(ws => { state.isFullscreen = Boolean(ws?.fullscreen); }).catch(() => {});
    if (state.prefs.appIconId !== 'blue-black') {
      void selectAppIcon(state.prefs.appIconId, false);
    }
    if (state.prefs.alwaysOnTop) {
      void setWindowAlwaysOnTop(true);
    }
    try {
      const srv: PtyServerInfo = await pty.ensureServer();
      state.serverPort = srv.port;
      state.nexHome = srv.nexHome;
      state.cliBin = srv.cliBin;

      stops.push(
        pty.on('dirty', ({ paneId }) => {
          void refreshPaneSnapshot(paneId);
        }),
        pty.on('meta', ({ paneId }) => {
          void refreshPaneSnapshot(paneId);
        }),
        pty.on('alert', ({ paneId, message }) => {
          void refreshPaneSnapshot(paneId).then(() => {
            const snap = state.panes[paneId];
            const owner = findPaneOwner(paneId);
            const agState = snap?.agentState ?? 'attention';
            const item: AgentActivityItem = {
              id: activitySeq++,
              paneId,
              sessionId: owner?.sess.id ?? 'main',
              sessionName: owner?.sess.name ?? '会话',
              windowName: owner?.win.name ?? '窗口',
              agentName: snap?.agentName || 'terminal',
              state: agState,
              kind: snap?.agentKind ?? '',
              message: message || snap?.agentSummary || '终端任务需要关注',
              timestamp: nowTimeLabel(),
              read: paneId === activePaneId.value,
            };
            state.activities.unshift(item);
            if (state.activities.length > 40) state.activities.length = 40;
            syncDockBadge();
            if (agState === 'error') triggerCue('error');
            else if (agState === 'done') triggerCue('success');
            else triggerCue('attention');
            if (paneId !== activePaneId.value) {
              toast.warning(`${item.sessionName} · ${item.agentName}`, item.message);
              void notify({ title: `kuaw Nex · ${item.agentName}`, body: item.message });
              if (state.prefs.dockBounceEnabled) {
                void requestUserAttention(agState === 'blocked' || agState === 'error');
              }
            }
          });
        }),
        pty.on('clipboard', ({ paneId, text }) => {
          // 安全门禁：仅当开启 OSC 52 且来源为当前焦点窗格时允许写入宿主机剪贴板
          if (!state.prefs.osc52Clipboard || paneId !== activePaneId.value || !text) return;
          void clipboard.writeText(text);
          triggerCopyFlash(paneId);
        }),
        pty.on('bell', () => {
          if (state.prefs.bellSound) triggerCue('tap');
        }),
        pty.on('exit', ({ paneId }) => {
          void refreshPaneSnapshot(paneId);
        }),
        pty.on('cli_spawn', ({ paneId, parentPaneId, split, sessionId, title, focus }) => {
          state.scrollOffsets[paneId] = 0;
          const shouldFocus = focus !== false;
          if (split === 'session') {
            const wid = `win-${windowSeq++}`;
            const win: NexWindow = {
              id: wid,
              name: title || '窗口 1',
              root: makeLeaf(paneId),
              activePaneId: paneId,
              zoomedPaneId: null,
              createdAt: Date.now(),
            };
            const sess: NexSession = {
              id: `sess-${sessionSeq++}`,
              name: title || `会话 ${state.sessions.length + 1}`,
              windows: [win],
              activeWindowId: wid,
              createdAt: Date.now(),
            };
            state.sessions.push(sess);
            if (shouldFocus) state.activeSessionId = sess.id;
            void pty.setMeta(paneId, { sessionId: sess.id, windowId: wid });
          } else if (split === 'tab' || split === 'window') {
            const targetSess = sessionOfPane(parentPaneId)
              ?? state.sessions.find(s => s.id === sessionId)
              ?? activeSession.value;
            if (targetSess) {
              const wid = `win-${windowSeq++}`;
              const win: NexWindow = {
                id: wid,
                name: title || `kex #${paneId}`,
                root: makeLeaf(paneId),
                activePaneId: paneId,
                zoomedPaneId: null,
                createdAt: Date.now(),
              };
              targetSess.windows.push(win);
              if (shouldFocus) {
                state.activeSessionId = targetSess.id;
                targetSess.activeWindowId = wid;
              }
              void pty.setMeta(paneId, { sessionId: targetSess.id, windowId: wid });
            }
          } else {
            const owner = findPaneOwner(parentPaneId);
            const targetSess = owner?.sess
              ?? state.sessions.find(s => s.id === sessionId)
              ?? activeSession.value;
            const targetWin = owner?.win
              ?? targetSess?.windows.find(w => w.id === targetSess.activeWindowId)
              ?? targetSess?.windows[0];
            if (targetSess && targetWin) {
              const side: SplitSide = split === 'left'
                ? 'left'
                : (split === 'above' || split === 'up')
                  ? 'above'
                  : (split === 'down' || split === 'below' || split === 'vertical')
                    ? 'below'
                    : 'right';
              const anchor = hasPaneId(targetWin.root, parentPaneId) ? parentPaneId : targetWin.activePaneId;
              if (shouldFocus) targetWin.zoomedPaneId = null;
              targetWin.root = splitLeafSide(targetWin.root, anchor, paneId, side);
              if (shouldFocus) {
                state.activeSessionId = targetSess.id;
                targetSess.activeWindowId = targetWin.id;
                targetWin.activePaneId = paneId;
              }
              void pty.setMeta(paneId, { sessionId: targetSess.id, windowId: targetWin.id });
            }
          }
          void refreshPaneSnapshot(paneId);
          scheduleSaveTopology();
        }),
        pty.on('cli_action', payload => {
          handleCliAction(payload);
        }),
        pty.on('cli_close', ({ paneId }) => {
          detachPaneFromTree(paneId);
          if (state.sessions.length === 0) void createSession();
        }),
      );

      const savedTopo = state.prefs.restoreSessions ? storage.get<PersistedTopology>('topology') : undefined;
      const restored = savedTopo ? await restoreSavedTopology(savedTopo) : false;
      if (!restored) {
        await createSession({ name: 'workspace' });
      }
      state.ready = true;
      saveTopologyNow();
    } catch (e) {
      state.bootError = (e as Error).message;
    }
  }

  function dispose(): void {
    if (topoTimer) {
      clearTimeout(topoTimer);
      saveTopologyNow();
    }
    while (stops.length) stops.pop()!();
  }

  return {
    state,
    allThemes,
    currentThemeObj,
    activeSession,
    activeWindow,
    activePaneId,
    activeSnapshot,
    totalUnreadAlerts,
    unreadActivityCount,
    boot,
    dispose,
    savePrefs,
    saveTopologyNow,
    syncDockBadge,
    triggerCue,
    setMotion,
    setTitlebar,
    selectAppIcon,
    toggleFullscreen,
    selectTheme,
    restoreCommittedTheme,
    importThemeText,
    updateAnsiColor,
    setFontSize,
    toggleAlwaysOnTop,
    refreshPaneSnapshot,
    findPaneOwner,
    focusPane,
    focusWindow,
    cycleWindow,
    focusSession,
    renameSession,
    renameWindow,
    createSession,
    createWindow,
    splitActivePane,
    closePane,
    closeWindow,
    closeSession,
    toggleZoom,
    navigateAdjacent,
    nudgeActiveSplit,
    equalizeActiveSplits,
    onSplitResize,
    scrollPaneBy,
    scrollPaneToBottom,
    jumpToPrompt,
    dropFilesToPane,
    dropPathsToWindowBar,
    runFind,
    stepFindMatch,
    copyPaneCapture,
    revealPaneCwd,
  };
}

export type NexStore = ReturnType<typeof createNexStore>;
