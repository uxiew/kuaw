// Nex 左侧会话导航与编程智能体工作流侧边栏（<Sidebar>）：
// - 实时汇总每个会话内的分屏窗格数、当前 Git 分支、智能体紧急度（attention / working / done / error）与未读通知角标；
// - 内置 Claude Code / Codex / Gemini CLI 一键分屏协作卡片与 kex CLI 状态面板。
import { defineComponent } from 'vue';
import { basename, clipboard, ScrollView, Text, View, type AgentState } from '@kuaw/vue';
import { Badge, Collapsible, ContextMenu, Separator, UiButton, UiIcon, useToast, type UiMenuItem, type UiTone } from '@kuaw/ui';
import { collectPaneIds } from './layout.ts';
import type { NexSession, NexStore } from './store.ts';

function sessionUrgency(sess: NexSession, store: NexStore): { state: AgentState; alerts: number; branch: string; cwd: string; panes: number } {
  const ids = collectPaneIds(sess.root);
  let alerts = 0;
  let rank = 0;
  let state: AgentState = 'idle';
  const order: Record<AgentState, number> = { idle: 0, done: 1, working: 2, attention: 3, error: 4 };
  for (const id of ids) {
    const snap = store.state.panes[id];
    if (!snap) continue;
    alerts += snap.unreadAlerts;
    const r = order[snap.agentState] ?? 0;
    if (r > rank) {
      rank = r;
      state = snap.agentState;
    }
  }
  const activeSnap = store.state.panes[sess.activePaneId];
  return {
    state,
    alerts,
    branch: activeSnap?.gitBranch ?? '',
    cwd: activeSnap?.cwd ?? '',
    panes: ids.length,
  };
}

function toneForState(st: AgentState): UiTone {
  if (st === 'error') return 'danger';
  if (st === 'attention') return 'warning';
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
      void p.store.splitActivePane('horizontal', { title: name, cmd });
    };

    const copyKexEnv = async () => {
      const binDir = p.store.state.nexHome ? `${p.store.state.nexHome}/bin` : '';
      await clipboard.writeText(`export PATH="${binDir}:$PATH" && kex ls`);
      toast.success('已复制 kex PATH 命令');
    };

    return () => (
      <View class="col justify-between p-8 gap-8 bg-panel border-1 border-line grow">
        <View class="col gap-8 grow">
          {/* 顶部标题与新建会话 */}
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
              const ctxItems: UiMenuItem[] = [
                {
                  id: 'dup',
                  label: '在相同目录新建会话',
                  icon: 'plus',
                  onSelect: () => { void p.store.createSession({ cwd: info.cwd }); },
                },
                {
                  id: 'split-r',
                  label: '在此会话向右分屏',
                  icon: 'splitHorizontal',
                  onSelect: () => {
                    p.store.focusSession(sess.id);
                    void p.store.splitActivePane('horizontal');
                  },
                },
                {
                  id: 'reveal',
                  label: '在文件管理器中显示目录',
                  icon: 'folderOpen',
                  onSelect: () => { void p.store.revealPaneCwd(sess.activePaneId); },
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
                          <Badge tone="warning" dot mono label={String(info.alerts)} />
                        ) : info.state !== 'idle' ? (
                          <Badge tone={toneForState(info.state)} dot label={info.state} />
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

        {/* 底部智能体快速分屏与 kex 控制面状态 */}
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
                  onClick={() => launchAgentPreset('Claude Code', 'command -v claude >/dev/null 2>&1 && claude || (printf "\\033]7501;state=attention;agent=claude;msg=Ready in split\\007"; exec "${SHELL:-/bin/sh}" -i)')}
                />
                <UiButton
                  variant="outline"
                  size="xs"
                  icon="spark"
                  label="Codex"
                  block
                  onClick={() => launchAgentPreset('Codex', 'command -v codex >/dev/null 2>&1 && codex || (printf "\\033]7501;state=working;agent=codex;msg=Agent pane ready\\007"; exec "${SHELL:-/bin/sh}" -i)')}
                />
              </View>
              <View class="row items-center gap-4">
                <UiButton
                  variant="outline"
                  size="xs"
                  icon="spark"
                  label="Gemini"
                  block
                  onClick={() => launchAgentPreset('Gemini CLI', 'command -v gemini >/dev/null 2>&1 && gemini || (printf "\\033]7501;state=done;agent=gemini;msg=Gemini ready\\007"; exec "${SHELL:-/bin/sh}" -i)')}
                />
                <UiButton
                  variant="outline"
                  size="xs"
                  icon="terminal"
                  label="kex 状态"
                  block
                  onClick={() => launchAgentPreset('kex ls', 'kex whoami && kex ls; exec "${SHELL:-/bin/sh}" -i')}
                />
              </View>
            </View>
          </Collapsible>

          <View class="row items-center justify-between px-6 py-5 rounded-6 bg-surface border-1 border-line">
            <View class="row items-center gap-5">
              <View class={`w-6 h-6 rounded-3 ${p.store.state.serverPort > 0 ? 'bg-success' : 'bg-muted'}`} />
              <Text class="text-11 mono text-muted">
                {p.store.state.serverPort > 0 ? `kex :${p.store.state.serverPort}` : 'kex 离线'}
              </Text>
            </View>
            <View
              role="button"
              ariaLabel="复制 kex CLI 环境变量"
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
