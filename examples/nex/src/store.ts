// Nex 工作台核心响应式状态与 PTY / kex CLI 事件协调中心：
// - 管理多会话（Session）、递归分屏树（LayoutNode）、窗格快照（PtySnapshot）、智能体活动流与全文查找；
// - 监听底层 C 引擎 dirty / meta / alert / exit / cli_spawn / cli_close 事件，与终端内的 kex CLI 双向实时联动；
// - 基于 createStorage 原子持久化主题、自定义导入主题、字号、回滚行数与窗口置顶偏好。
import { computed, reactive } from 'vue';
import {
  basename, clipboard, createStorage, notify, os, pty, setWindowAlwaysOnTop, setWindowTitle, shell,
  type AgentState, type PtySearchMatch, type PtyServerInfo, type PtySnapshot,
} from '@kuaw/vue';
import { useToast } from '@kuaw/ui';
import {
  collectPaneIds, findAdjacentPane, hasPaneId, makeLeaf, removeLeaf, splitLeaf, updateSplitRatio,
  type LayoutNode, type NavDirection, type SplitDirection,
} from './layout.ts';
import { applyNexTheme, BUILTIN_THEMES, parseExternalTheme, type NexTheme } from './themes.ts';

export interface NexSession {
  id: string;
  name: string;
  root: LayoutNode;
  activePaneId: number;
  zoomedPaneId: number | null;
  createdAt: number;
}

export interface AgentActivityItem {
  readonly id: number;
  readonly paneId: number;
  readonly sessionId: string;
  readonly sessionName: string;
  readonly agentName: string;
  readonly state: AgentState;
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
};

let sessionSeq = 1;
let activitySeq = 1;

function nowTimeLabel(): string {
  const d = new Date();
  const pad = (n: number) => String(n).padStart(2, '0');
  return `${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`;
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

  const activePaneId = computed<number>(() => activeSession.value?.activePaneId ?? 0);
  const activeSnapshot = computed<PtySnapshot | undefined>(() => state.panes[activePaneId.value]);

  const totalUnreadAlerts = computed<number>(() => {
    let sum = 0;
    for (const snap of Object.values(state.panes)) sum += snap.unreadAlerts;
    return sum;
  });

  function savePrefs(): void {
    storage.set('prefs', { ...state.prefs, customThemes: [...state.prefs.customThemes] });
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

  function sessionOfPane(paneId: number): NexSession | undefined {
    return state.sessions.find(s => hasPaneId(s.root, paneId));
  }

  function focusPane(paneId: number): void {
    const sess = sessionOfPane(paneId);
    if (!sess) return;
    const prevPane = activePaneId.value;
    state.activeSessionId = sess.id;
    sess.activePaneId = paneId;
    if (sess.zoomedPaneId && sess.zoomedPaneId !== paneId) {
      sess.zoomedPaneId = null;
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
  }

  function focusSession(sessionId: string): void {
    const sess = state.sessions.find(s => s.id === sessionId);
    if (!sess) return;
    state.activeSessionId = sess.id;
    focusPane(sess.activePaneId);
  }

  async function createSession(opts?: { name?: string; cwd?: string; cmd?: string }): Promise<NexSession | null> {
    try {
      const sid = `sess-${sessionSeq++}`;
      const defaultCwd = opts?.cwd ?? (activeSnapshot.value?.cwd || os.cwd());
      const meta = await pty.spawn({
        cols: 100,
        rows: 30,
        scrollback: state.prefs.scrollback,
        cwd: defaultCwd,
        shell: state.prefs.defaultShell || undefined,
        cmd: opts?.cmd,
        sessionId: sid,
        title: opts?.name,
      });
      const label = opts?.name || basename(meta.cwd) || `会话 ${state.sessions.length + 1}`;
      const sess: NexSession = {
        id: sid,
        name: label,
        root: makeLeaf(meta.id),
        activePaneId: meta.id,
        zoomedPaneId: null,
        createdAt: Date.now(),
      };
      state.sessions.push(sess);
      state.activeSessionId = sess.id;
      state.scrollOffsets[meta.id] = 0;
      await refreshPaneSnapshot(meta.id);
      return sess;
    } catch (e) {
      toast.error('新建终端会话失败', (e as Error).message);
      return null;
    }
  }

  async function splitActivePane(direction: SplitDirection, opts?: { cmd?: string; title?: string; cwd?: string }): Promise<number> {
    const sess = activeSession.value;
    if (!sess) {
      const created = await createSession({ cmd: opts?.cmd, cwd: opts?.cwd, name: opts?.title });
      return created?.activePaneId ?? 0;
    }
    const baseSnap = state.panes[sess.activePaneId];
    try {
      const meta = await pty.spawn({
        cols: Math.max(24, Math.floor((baseSnap?.cols ?? 100) / (direction === 'horizontal' ? 2 : 1))),
        rows: Math.max(8, Math.floor((baseSnap?.rows ?? 30) / (direction === 'vertical' ? 2 : 1))),
        scrollback: state.prefs.scrollback,
        cwd: opts?.cwd ?? baseSnap?.cwd ?? os.cwd(),
        shell: state.prefs.defaultShell || undefined,
        cmd: opts?.cmd,
        sessionId: sess.id,
        title: opts?.title,
      });
      sess.zoomedPaneId = null;
      sess.root = splitLeaf(sess.root, sess.activePaneId, meta.id, direction);
      const oldActive = sess.activePaneId;
      sess.activePaneId = meta.id;
      state.scrollOffsets[meta.id] = 0;
      await Promise.all([refreshPaneSnapshot(oldActive), refreshPaneSnapshot(meta.id)]);
      return meta.id;
    } catch (e) {
      toast.error('创建分屏失败', (e as Error).message);
      return 0;
    }
  }

  function detachPaneFromTree(paneId: number): void {
    const sess = sessionOfPane(paneId);
    delete state.panes[paneId];
    delete state.scrollOffsets[paneId];
    if (!sess) return;
    const nextRoot = removeLeaf(sess.root, paneId);
    if (!nextRoot) {
      const idx = state.sessions.findIndex(s => s.id === sess.id);
      if (idx >= 0) state.sessions.splice(idx, 1);
      if (state.activeSessionId === sess.id) {
        const fallback = state.sessions[Math.max(0, idx - 1)];
        state.activeSessionId = fallback?.id ?? '';
        if (fallback) focusPane(fallback.activePaneId);
      }
      return;
    }
    sess.root = nextRoot;
    if (sess.zoomedPaneId === paneId) sess.zoomedPaneId = null;
    if (sess.activePaneId === paneId) {
      const remaining = collectPaneIds(nextRoot);
      sess.activePaneId = remaining[0] ?? 0;
      if (sess.activePaneId) void refreshPaneSnapshot(sess.activePaneId);
    }
  }

  async function closePane(paneId: number): Promise<void> {
    if (!paneId) return;
    await pty.close(paneId).catch(() => {});
    detachPaneFromTree(paneId);
    if (state.sessions.length === 0) {
      await createSession();
    }
  }

  async function closeSession(sessionId: string): Promise<void> {
    const sess = state.sessions.find(s => s.id === sessionId);
    if (!sess) return;
    const ids = collectPaneIds(sess.root);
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
  }

  function toggleZoom(paneId?: number): void {
    const sess = activeSession.value;
    if (!sess) return;
    const target = paneId ?? sess.activePaneId;
    if (collectPaneIds(sess.root).length <= 1) {
      sess.zoomedPaneId = null;
      return;
    }
    sess.zoomedPaneId = sess.zoomedPaneId === target ? null : target;
    sess.activePaneId = target;
  }

  function navigateAdjacent(dir: NavDirection): void {
    const sess = activeSession.value;
    if (!sess || sess.zoomedPaneId) return;
    const next = findAdjacentPane(sess.root, sess.activePaneId, dir);
    if (next) focusPane(next);
  }

  function onSplitResize(splitId: string, firstPx: number, totalPx: number): void {
    const sess = activeSession.value;
    if (!sess || totalPx <= 0) return;
    sess.root = updateSplitRatio(sess.root, splitId, firstPx / totalPx);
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
    toast.info('已复制当前窗格屏幕文本');
  }

  async function revealPaneCwd(paneId: number): Promise<void> {
    const cwd = state.panes[paneId]?.cwd;
    if (cwd) await shell.revealItem(cwd);
  }

  // ---------- 挂载底层 PTY / kex CLI 实时事件 ----------
  const stops: (() => void)[] = [];

  async function boot(): Promise<void> {
    applyNexTheme(currentThemeObj.value);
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
            const sess = sessionOfPane(paneId);
            const item: AgentActivityItem = {
              id: activitySeq++,
              paneId,
              sessionId: sess?.id ?? 'main',
              sessionName: sess?.name ?? '会话',
              agentName: snap?.agentName || 'terminal',
              state: snap?.agentState ?? 'attention',
              message: message || snap?.agentSummary || '终端任务需要关注',
              timestamp: nowTimeLabel(),
              read: paneId === activePaneId.value,
            };
            state.activities.unshift(item);
            if (state.activities.length > 40) state.activities.length = 40;
            if (paneId !== activePaneId.value) {
              toast.warning(`${item.sessionName} · ${item.agentName}`, item.message);
              void notify({ title: `kuaw Nex · ${item.agentName}`, body: item.message });
            }
          });
        }),
        pty.on('exit', ({ paneId }) => {
          void refreshPaneSnapshot(paneId);
        }),
        pty.on('cli_spawn', ({ paneId, parentPaneId, split, sessionId }) => {
          state.scrollOffsets[paneId] = 0;
          if (split === 'tab') {
            const sess: NexSession = {
              id: `sess-${sessionSeq++}`,
              name: `kex #${paneId}`,
              root: makeLeaf(paneId),
              activePaneId: paneId,
              zoomedPaneId: null,
              createdAt: Date.now(),
            };
            state.sessions.push(sess);
            state.activeSessionId = sess.id;
          } else {
            const targetSess = sessionOfPane(parentPaneId)
              ?? state.sessions.find(s => s.id === sessionId)
              ?? activeSession.value;
            if (targetSess) {
              const dir: SplitDirection = split === 'down' || split === 'vertical' ? 'vertical' : 'horizontal';
              const anchor = hasPaneId(targetSess.root, parentPaneId) ? parentPaneId : targetSess.activePaneId;
              targetSess.zoomedPaneId = null;
              targetSess.root = splitLeaf(targetSess.root, anchor, paneId, dir);
              targetSess.activePaneId = paneId;
            }
          }
          void refreshPaneSnapshot(paneId);
        }),
        pty.on('cli_close', ({ paneId }) => {
          detachPaneFromTree(paneId);
          if (state.sessions.length === 0) void createSession();
        }),
      );

      await createSession({ name: 'workspace' });
      state.ready = true;
    } catch (e) {
      state.bootError = (e as Error).message;
    }
  }

  function dispose(): void {
    while (stops.length) stops.pop()!();
  }

  return {
    state,
    allThemes,
    currentThemeObj,
    activeSession,
    activePaneId,
    activeSnapshot,
    totalUnreadAlerts,
    boot,
    dispose,
    savePrefs,
    selectTheme,
    restoreCommittedTheme,
    importThemeText,
    updateAnsiColor,
    setFontSize,
    toggleAlwaysOnTop,
    refreshPaneSnapshot,
    focusPane,
    focusSession,
    createSession,
    splitActivePane,
    closePane,
    closeSession,
    toggleZoom,
    navigateAdjacent,
    onSplitResize,
    scrollPaneBy,
    scrollPaneToBottom,
    runFind,
    stepFindMatch,
    copyPaneCapture,
    revealPaneCwd,
  };
}

export type NexStore = ReturnType<typeof createNexStore>;
