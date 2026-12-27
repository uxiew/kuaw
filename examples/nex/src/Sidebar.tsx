// Nex 左侧会话工作区导航与编程智能体协作侧边栏（<Sidebar>）：
// - 三级架构第一层（Session -> Window -> Block）：汇总每个会话下的窗口标签数、总窗格数、当前 Git 分支与最高智能体优先级；
// - 支持脉冲告警徽章（blocked / attention）、右键快捷新建窗口标签或同目录会话，以及 Claude Code / Codex / Gemini / rex 一键分屏。
import { defineComponent } from 'vue';
import { basename, clipboard, ScrollView, Text, View, type AgentState } from '@kuaw/vue';
import { Badge, Collapsible, ContextMenu, Separator, UiButton, UiIcon, useToast, type UiMenuItem, type UiTone } from '@kuaw/ui';
import { agentPriorityRank, collectSessionPaneIds, type NexSession, type NexStore } from './store.ts';

function sessionUrgency(
  sess: NexSession,
  store: NexStore,
): { state: AgentState; alerts: number; branch: string; cwd: string; panes: number; windows: number } {
  const ids = collectSessionPaneIds(sess);
  let alerts = 0;
  let rank = 0;
  let state: AgentState = 'idle';
  for (const id of ids) {
    const snap = store.state.panes[id];
    if (!snap) continue;
    alerts += snap.unreadAlerts;
    const r = agentPriorityRank(snap.agentState);
    if (r > rank) {
      rank = r;
      state = snap.agentState;
    }
  }
  const activeWin = sess.windows.find(w => w.id === sess.activeWindowId) ?? sess.windows[0];
  const activeSnap = activeWin ? store.state.panes[activeWin.activePaneId] : undefined;
  return {
    state,
    alerts,
    branch: activeSnap?.gitBranch ?? '',
    cwd: activeSnap?.cwd ?? '',
    panes: ids.length,
    windows: sess.windows.length,
  };
}

function toneForState(st: AgentState): UiTone {
  if (st === 'error') return 'danger';
  if (st === 'blocked' || st === 'attention') return 'warning';
  if (st === 'working') return 'accent';
  if (st === 'done') return 'success';
  return 'neutral';
}

export const Sidebar = defineComponent({
  name: 'Sidebar',
  props: {
    store: { type: Object as () => NexStore, required: true },
  },
  setup(p) {
    const toast = useToast();

    const launchAgentPreset = (name: string, cmd: string) => {
      void p.store.splitActivePane('right', { title: name, cmd });
    };

    const copyKexEnv = async () => {
      const binDir = p.store.state.nexHome ? `${p.store.state.nexHome}/bin` : '';
      await clipboard.writeText(`export PATH="${binDir}:$PATH" && rex ls`);
      toast.success('已复制 rex / kex PATH 命令');
    };

    return () => (
      <View class="col justify-between p-8 gap-8 bg-panel border-1 border-line grow">
        <View class="col gap-8 grow">
          {/* 顶部标题与新建独立会话 */}
          <View class="row items-center justify-between px-4">
            <View class="row items-center gap-6">
              <UiIcon name="terminal" size={15} class="text-accent" />
              <Text class="text-13 bold text-text">会话工作区</Text>
              <Badge tone="neutral" mono label={String(p.store.state.sessions.length)} />
            </View>
            <UiButton
              variant="primary"
              size="xs"
              icon="plus"
              label="新建"
              ariaLabel="新建终端会话"
              onClick={() => { void p.store.createSession(); }}
            />
          </View>

          {/* 会话列表 */}
          <ScrollView class="col gap-4 grow">
            {p.store.state.sessions.map((sess, idx) => {
              const isAct = sess.id === p.store.activeSession.value?.id;
              const info = sessionUrgency(sess, p.store);
              const dirShort = basename(info.cwd) || info.cwd || '~';
              const activeWin = sess.windows.find(w => w.id === sess.activeWindowId) ?? sess.windows[0];
              const isUrgent = info.state === 'blocked' || info.state === 'attention';
              const ctxItems: UiMenuItem[] = [
                {
                  id: 'new-win',
                  label: '在此会话新建窗口标签',
                  icon: 'plus',
                  shortcut: 'Mod+T',
                  onSelect: () => { void p.store.createWindow({ sessionId: sess.id }); },
                },
                {
                  id: 'dup',
                  label: '在相同目录新建独立会话',
                  icon: 'folder',
                  shortcut: 'Mod+Shift+N',
                  onSelect: () => { void p.store.createSession({ cwd: info.cwd }); },
                },
                {
                  id: 'split-r',
                  label: '在此会话向右分屏',
                  icon: 'splitHorizontal',
                  onSelect: () => {
                    p.store.focusSession(sess.id);
                    void p.store.splitActivePane('right');
                  },
                },
                {
                  id: 'reveal',
                  label: '在文件管理器中显示目录',
                  icon: 'folderOpen',
                  onSelect: () => { if (activeWin) void p.store.revealPaneCwd(activeWin.activePaneId); },
                },
                { separator: true },
                {
                  id: 'close',
                  label: '关闭会话',
                  icon: 'trash',
                  danger: true,
                  onSelect: () => { void p.store.closeSession(sess.id); },
                },
              ];

              return (
                <ContextMenu key={sess.id} items={ctxItems}>
                  <View
                    role="button"
                    ariaLabel={`切换会话 ${sess.name}`}
                    class={`col gap-4 p-8 rounded-6 border-1 ${isAct ? 'bg-select border-accent' : 'bg-surface border-line'}`}
                    hoverClass={isAct ? undefined : 'bg-control border-accent'}
                    onClick={() => p.store.focusSession(sess.id)}
                  >
                    <View class="row items-center justify-between gap-6">
                      <View class="row items-center gap-6 grow">
                        <Text class="text-11 mono text-muted">{idx + 1}</Text>
                        <Text class={`text-12 ${isAct ? 'bold text-accent' : 'bold text-text'} ellipsis grow`}>
                          {sess.name}
                        </Text>
                      </View>
                      <View class="row items-center gap-4">
                        {info.alerts > 0 ? (
                          <Badge tone="warning" dot pulse={isUrgent} mono label={String(info.alerts)} />
                        ) : info.state !== 'idle' ? (
                          <Badge tone={toneForState(info.state)} dot pulse={isUrgent} label={info.state} />
                        ) : null}
                        {info.windows > 1 ? (
                          <Badge tone="info" mono label={`${info.windows} 页`} />
                        ) : null}
                        <Badge tone="neutral" mono label={`${info.panes} 窗`} />
                      </View>
                    </View>

                    <View class="row items-center justify-between gap-6">
                      <View class="row items-center gap-4 grow">
                        <UiIcon name="folder" size={11} class="text-muted" />
                        <Text class="text-11 mono text-muted ellipsis grow">{dirShort}</Text>
                      </View>
                      {info.branch ? (
                        <View class="row items-center gap-3">
                          <UiIcon name="gitBranch" size={11} class="text-info" />
                          <Text class="text-11 mono text-info ellipsis max-w-88">{info.branch}</Text>
                        </View>
                      ) : null}
                    </View>
                  </View>
                </ContextMenu>
              );
            })}
          </ScrollView>
        </View>

        {/* 底部智能体快速分屏与 rex/kex 控制面状态 */}
        <View class="col gap-8">
          <Separator />
          <Collapsible title="编程智能体协作分屏" defaultOpen>
            <View class="col gap-4 pt-2">
              <View class="row items-center gap-4">
                <UiButton
                  variant="outline"
                  size="xs"
                  icon="bot"
                  label="Claude"
                  block
                  onClick={() => launchAgentPreset('Claude Code', 'command -v claude >/dev/null 2>&1 && claude || (printf "\\033]7501;state=blocked:kind=permission:app=claude:msg=QXBwcm92ZSBiYXNo\\007"; exec "${SHELL:-/bin/sh}" -i)')}
                />
                <UiButton
                  variant="outline"
                  size="xs"
                  icon="spark"
                  label="Codex"
                  block
                  onClick={() => launchAgentPreset('Codex', 'command -v codex >/dev/null 2>&1 && codex || (printf "\\033]7501;state=working:app=codex:progress=45:msg=QWdlbnQgcGFuZSByZWFkeQ==\\007"; exec "${SHELL:-/bin/sh}" -i)')}
                />
              </View>
              <View class="row items-center gap-4">
                <UiButton
                  variant="outline"
                  size="xs"
                  icon="spark"
                  label="Gemini"
                  block
                  onClick={() => launchAgentPreset('Gemini CLI', 'command -v gemini >/dev/null 2>&1 && gemini || (printf "\\033]7501;state=done:app=gemini:msg=R2VtaW5pIHJlYWR5\\007"; exec "${SHELL:-/bin/sh}" -i)')}
                />
                <UiButton
                  variant="outline"
                  size="xs"
                  icon="terminal"
                  label="rex 状态"
                  block
                  onClick={() => launchAgentPreset('rex ls', 'rex whoami && rex ls; exec "${SHELL:-/bin/sh}" -i')}
                />
              </View>
            </View>
          </Collapsible>

          <View class="row items-center justify-between px-6 py-5 rounded-6 bg-surface border-1 border-line">
            <View class="row items-center gap-5">
              <View class={`w-6 h-6 rounded-3 ${p.store.state.serverPort > 0 ? 'bg-success' : 'bg-muted'}`} />
              <Text class="text-11 mono text-muted">
                {p.store.state.serverPort > 0 ? `rex :${p.store.state.serverPort}` : 'rex 离线'}
              </Text>
            </View>
            <View
              role="button"
              ariaLabel="复制 rex CLI 环境变量"
              class="row items-center gap-3 px-5 h-18 rounded-4 bg-control"
              hoverClass="border-1 border-accent"
              onClick={() => { void copyKexEnv(); }}
            >
              <UiIcon name="copy" size={10} class="text-muted" />
              <Text class="text-10 text-muted">复制 CLI</Text>
            </View>
          </View>
        </View>
      </View>
    );
  },
});
