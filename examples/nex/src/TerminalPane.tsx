// Nex 原生高性能终端窗格组件（<TerminalPane>）：
// - 顶部状态栏集成活动焦点指示、工作目录（点击直达系统文件管理器）、Git 分支徽章、编程智能体实时状态/进度与一键分屏；
// - 基于容器 measure() 自动推算等宽字符行列数并同步 TIOCSWINSZ / ConPTY 尺寸；
// - 逐行 <RichText selectable class="mono"> 渲染 C 引擎预合并的 RLE 16/256/24-bit 着色区间，叠加 Mod+F 实时关键字高亮；
// - 底部直通式 IME 友好输入栏，完整支持中日韩拼音组词、命令历史上下键、Tab 补全、Ctrl+C/D/L 与括号粘贴（?2004h）。
import { defineComponent, nextTick, onBeforeUnmount, onMounted, ref, shallowRef, watch } from 'vue';
import {
  basename, clipboard, highlightMatches, Input, pty, RichText, Text, Tooltip, useViewport, View,
  type InputHandle, type KeyEvent, type NodeHandle, type PtySnapshotLine, type SpanRange,
} from '@kuaw/vue';
import { Badge, ContextMenu, Progress, Spinner, UiIcon, type UiMenuItem, type UiTone } from '@kuaw/ui';
import type { NexStore } from './store.ts';
import { resolvePtyColorTag } from './themes.ts';

function agentTone(st: string): UiTone {
  if (st === 'attention') return 'warning';
  if (st === 'working') return 'accent';
  if (st === 'done') return 'success';
  if (st === 'error') return 'danger';
  return 'neutral';
}

function buildLineSpans(line: PtySnapshotLine, searchQuery: string, searchCs: boolean): SpanRange[] {
  const out: SpanRange[] = [];
  for (const tup of line.spans) {
    const [start, end, fgTag, bgTag, bits] = tup;
    if (end <= start) continue;
    const fg = resolvePtyColorTag(fgTag);
    const bg = resolvePtyColorTag(bgTag);
    const bold = (bits & 1) !== 0;
    if (fg || bg || bold) {
      out.push({
        start,
        end,
        ...(fg ? { color: fg } : {}),
        ...(bg ? { backgroundColor: bg } : {}),
        ...(bold ? { bold: true } : {}),
      });
    }
  }
  if (searchQuery) {
    const hits = highlightMatches(
      line.text,
      searchQuery,
      { color: '#0f172a', backgroundColor: '#facc15', bold: true },
      { caseSensitive: searchCs, maxMatches: 64 },
    );
    for (const h of hits) out.push(h);
  }
  return out;
}

export const TerminalPane = defineComponent({
  name: 'TerminalPane',
  props: {
    paneId: { type: Number, required: true },
    store: { type: Object as () => NexStore, required: true },
    zoomed: { type: Boolean, default: false },
  },
  setup(p) {
    const vp = useViewport();
    const bodyRef = ref<NodeHandle | null>(null);
    const cmdInputRef = ref<InputHandle | null>(null);
    const cmdBuffer = shallowRef('');
    let resizeTimer: ReturnType<typeof setTimeout> | undefined;
    let lastCols = 0;
    let lastRows = 0;

    const syncGridSize = async () => {
      const rect = await bodyRef.value?.measure();
      if (!rect || rect.width < 60 || rect.height < 40) return;
      const font = p.store.state.prefs.fontSize;
      const cellW = Math.max(6, font * 0.615);
      const cellH = Math.max(14, Math.round(font * 1.38));
      const cols = Math.max(20, Math.min(320, Math.floor((rect.width - 18) / cellW)));
      const rows = Math.max(5, Math.min(160, Math.floor((rect.height - 10) / cellH)));
      if (cols !== lastCols || rows !== lastRows) {
        lastCols = cols;
        lastRows = rows;
        await pty.resize(p.paneId, cols, rows).catch(() => {});
        await p.store.refreshPaneSnapshot(p.paneId);
      }
    };

    const scheduleResize = () => {
      if (resizeTimer) clearTimeout(resizeTimer);
      resizeTimer = setTimeout(() => { void syncGridSize(); }, 45);
    };

    onMounted(() => {
      void nextTick(() => {
        void syncGridSize();
        if (p.store.activePaneId.value === p.paneId) {
          void cmdInputRef.value?.focus();
        }
      });
    });

    onBeforeUnmount(() => {
      if (resizeTimer) clearTimeout(resizeTimer);
    });

    watch(
      () => [vp.width, vp.height, p.store.state.prefs.fontSize, p.store.state.prefs.sidebarOpen, p.zoomed] as const,
      scheduleResize,
    );

    watch(
      () => p.store.activePaneId.value,
      nowId => {
        if (nowId === p.paneId) {
          void nextTick(() => cmdInputRef.value?.focus());
        }
      },
    );

    const activateAndFocus = () => {
      p.store.focusPane(p.paneId);
      void cmdInputRef.value?.focus();
    };

    const submitCommand = async (raw: string) => {
      p.store.scrollPaneToBottom(p.paneId);
      const payload = `${raw}\r`;
      cmdBuffer.value = '';
      await pty.write(p.paneId, payload);
    };

    const handleInputKey = (e: KeyEvent) => {
      // 放行带 Mod 修饰键的工作台全局热键（如 Mod+D 分屏、Mod+K 切换会话），仅处理 Mod+V 终端粘贴
      if (e.modKey) {
        if (e.key.toLowerCase() === 'v' && !e.shiftKey && !e.altKey) {
          e.stopPropagation();
          void clipboard.readText().then(txt => {
            if (txt) {
              p.store.scrollPaneToBottom(p.paneId);
              void pty.write(p.paneId, txt, { paste: true });
            }
          });
        }
        return;
      }

      // Ctrl + 字母控制信号（在 macOS 上 Ctrl != Mod；在 Windows/Linux 上 Ctrl+C 无选区时发送 SIGINT）
      if (e.ctrlKey && !e.altKey && e.key.length === 1) {
        const low = e.key.toLowerCase();
        if (low === 'c' || low === 'd' || low === 'z' || low === 'l' || low === 'u' || low === 'w' || low === 'a' || low === 'e' || low === 'r') {
          e.stopPropagation();
          cmdBuffer.value = '';
          p.store.scrollPaneToBottom(p.paneId);
          void pty.sendKey(p.paneId, `Ctrl+${low}`);
          return;
        }
      }

      if (cmdBuffer.value.length === 0) {
        const passKeys: Record<string, string> = {
          ArrowUp: 'ArrowUp',
          ArrowDown: 'ArrowDown',
          ArrowLeft: 'ArrowLeft',
          ArrowRight: 'ArrowRight',
          Tab: e.shiftKey ? 'Shift+Tab' : 'Tab',
          Escape: 'Escape',
          Backspace: 'Backspace',
          Delete: 'Delete',
          Home: 'Home',
          End: 'End',
          PageUp: 'PageUp',
          PageDown: 'PageDown',
        };
        if (e.key === 'PageUp' && e.shiftKey) {
          e.stopPropagation();
          p.store.scrollPaneBy(p.paneId, 12);
          return;
        }
        if (e.key === 'PageDown' && e.shiftKey) {
          e.stopPropagation();
          p.store.scrollPaneBy(p.paneId, -12);
          return;
        }
        const mapped = passKeys[e.key];
        if (mapped) {
          e.stopPropagation();
          void pty.sendKey(p.paneId, mapped);
        }
      }
    };

    const pasteClipboard = async () => {
      const txt = await clipboard.readText();
      if (txt) {
        p.store.scrollPaneToBottom(p.paneId);
        await pty.write(p.paneId, txt, { paste: true });
      }
    };

    return () => {
      const snap = p.store.state.panes[p.paneId];
      const isFocused = p.store.activePaneId.value === p.paneId;
      const font = p.store.state.prefs.fontSize;
      const lineH = Math.max(15, Math.round(font * 1.38));
      const searchQ = p.store.state.findOpen && isFocused ? p.store.state.findQuery.trim() : '';
      const searchCs = p.store.state.findCaseSensitive;
      const dirLabel = snap ? (basename(snap.cwd) || snap.cwd) : '…';

      const menuItems: UiMenuItem[] = [
        {
          id: 'copy',
          label: '复制当前屏幕输出',
          icon: 'copy',
          onSelect: () => { void p.store.copyPaneCapture(p.paneId); },
        },
        {
          id: 'paste',
          label: '粘贴剪贴板到终端',
          icon: 'terminal',
          shortcut: 'Mod+V',
          onSelect: () => { void pasteClipboard(); },
        },
        { separator: true },
        {
          id: 'split-right',
          label: '向右垂直分屏',
          icon: 'splitHorizontal',
          shortcut: 'Mod+D',
          onSelect: () => {
            p.store.focusPane(p.paneId);
            void p.store.splitActivePane('horizontal');
          },
        },
        {
          id: 'split-down',
          label: '向下水平分屏',
          icon: 'splitVertical',
          shortcut: 'Mod+Shift+D',
          onSelect: () => {
            p.store.focusPane(p.paneId);
            void p.store.splitActivePane('vertical');
          },
        },
        {
          id: 'zoom',
          label: p.zoomed ? '还原分屏布局' : '最大化当前分屏',
          icon: p.zoomed ? 'minimize' : 'maximize',
          shortcut: 'Mod+Shift+Enter',
          onSelect: () => p.store.toggleZoom(p.paneId),
        },
        {
          id: 'reveal',
          label: '在文件管理器中显示工作目录',
          icon: 'folderOpen',
          onSelect: () => { void p.store.revealPaneCwd(p.paneId); },
        },
        { separator: true },
        {
          id: 'ctrl-c',
          label: '发送中断信号 (Ctrl+C)',
          icon: 'stop',
          onSelect: () => { void pty.sendKey(p.paneId, 'Ctrl+C'); },
        },
        {
          id: 'close',
          label: '关闭此终端窗格',
          icon: 'trash',
          shortcut: 'Mod+W',
          danger: true,
          onSelect: () => { void p.store.closePane(p.paneId); },
        },
      ];

      return (
        <ContextMenu items={menuItems} class="col grow">
          <View
            class={`col grow rounded-7 border-1 ${isFocused ? 'border-accent' : 'border-line'} bg-termBg`}
            onClick={activateAndFocus}
          >
            {/* 窗格顶栏 */}
            <View class="row items-center justify-between gap-6 px-10 h-30 bg-panel border-1 border-line rounded-6">
              <View class="row items-center gap-6 grow">
                <View class={`w-7 h-7 rounded-4 ${!snap?.alive ? 'bg-danger' : isFocused ? 'bg-accent' : 'bg-muted'}`} />
                <Text class={`text-12 ${isFocused ? 'bold text-text' : 'text-muted'} ellipsis`}>
                  {snap?.title || `pane-${p.paneId}`}
                </Text>
                <View
                  role="button"
                  ariaLabel="在系统文件管理器中打开目录"
                  class="row items-center gap-3 px-5 h-20 rounded-4 bg-control"
                  hoverClass="border-1 border-accent"
                  onClick={e => {
                    e.stopPropagation();
                    void p.store.revealPaneCwd(p.paneId);
                  }}
                >
                  <UiIcon name="folder" size={11} class="text-muted" />
                  <Text class="text-11 mono text-muted ellipsis max-w-160">{dirLabel}</Text>
                </View>
                {snap?.gitBranch ? (
                  <Badge tone="info" mono label={snap.gitBranch} />
                ) : null}
                {snap && (snap.agentName || snap.agentState !== 'idle') ? (
                  <Badge
                    tone={agentTone(snap.agentState)}
                    dot
                    label={`${snap.agentName || 'agent'} · ${snap.agentState}${snap.agentSummary ? `: ${snap.agentSummary}` : ''}`}
                  />
                ) : null}
                {snap && snap.scrollOffset > 0 ? (
                  <Badge
                    tone="warning"
                    mono
                    label={`回滚 -${snap.scrollOffset} 行`}
                    onClick={e => {
                      e.stopPropagation();
                      p.store.scrollPaneToBottom(p.paneId);
                    }}
                  />
                ) : null}
                {snap && !snap.alive ? (
                  <Badge tone="danger" mono label={`已退出 (${snap.exitCode})`} />
                ) : null}
              </View>

              <View class="row items-center gap-3">
                {snap?.agentState === 'working' ? <Spinner size={12} /> : null}
                <Tooltip content="向上翻阅历史 (+10 行)">
                  <View
                    role="button"
                    ariaLabel="向上滚动终端历史"
                    class="row items-center justify-center w-22 h-22 rounded-4"
                    hoverClass="bg-control"
                    onClick={e => { e.stopPropagation(); p.store.scrollPaneBy(p.paneId, 10); }}
                  >
                    <UiIcon name="chevronUp" size={12} class="text-muted" />
                  </View>
                </Tooltip>
                <Tooltip content="向右分屏 (Mod+D)">
                  <View
                    role="button"
                    ariaLabel="向右分屏"
                    class="row items-center justify-center w-22 h-22 rounded-4"
                    hoverClass="bg-control"
                    onClick={e => {
                      e.stopPropagation();
                      p.store.focusPane(p.paneId);
                      void p.store.splitActivePane('horizontal');
                    }}
                  >
                    <UiIcon name="splitHorizontal" size={12} class="text-muted" />
                  </View>
                </Tooltip>
                <Tooltip content="向下分屏 (Mod+Shift+D)">
                  <View
                    role="button"
                    ariaLabel="向下分屏"
                    class="row items-center justify-center w-22 h-22 rounded-4"
                    hoverClass="bg-control"
                    onClick={e => {
                      e.stopPropagation();
                      p.store.focusPane(p.paneId);
                      void p.store.splitActivePane('vertical');
                    }}
                  >
                    <UiIcon name="splitVertical" size={12} class="text-muted" />
                  </View>
                </Tooltip>
                <Tooltip content={p.zoomed ? '还原分屏' : '最大化窗格'}>
                  <View
                    role="button"
                    ariaLabel={p.zoomed ? '还原分屏' : '最大化窗格'}
                    class="row items-center justify-center w-22 h-22 rounded-4"
                    hoverClass="bg-control"
                    onClick={e => { e.stopPropagation(); p.store.toggleZoom(p.paneId); }}
                  >
                    <UiIcon name={p.zoomed ? 'minimize' : 'maximize'} size={12} class="text-muted" />
                  </View>
                </Tooltip>
                <Tooltip content="关闭窗格 (Mod+W)">
                  <View
                    role="button"
                    ariaLabel="关闭终端窗格"
                    class="row items-center justify-center w-22 h-22 rounded-4"
                    hoverClass="bg-dangerBg"
                    onClick={e => { e.stopPropagation(); void p.store.closePane(p.paneId); }}
                  >
                    <UiIcon name="close" size={12} class="text-muted" />
                  </View>
                </Tooltip>
              </View>
            </View>

            {/* OSC 9;4 终端任务进度条 */}
            {snap && snap.progressState > 0 ? (
              <Progress
                value={snap.progressState === 3 ? 65 : snap.progressPct}
                height={4}
                tone={snap.progressState === 2 ? 'danger' : snap.progressState === 4 ? 'warning' : 'accent'}
                class="px-2"
              />
            ) : null}

            {/* 终端屏幕网格画布（逐行 RichText + RLE 区间 + 原生跨行拖选复制） */}
            <View
              ref={bodyRef as any}
              selectable
              class="col grow px-8 py-5 bg-termBg"
            >
              {(snap?.lines ?? []).map((ln, rIdx) => (
                <View key={rIdx} class="row items-center" style={{ height: lineH }}>
                  <RichText
                    class={`mono text-${font} text-termFg grow`}
                    text={ln.text || ' '}
                    spans={buildLineSpans(ln, searchQ, searchCs)}
                  />
                </View>
              ))}
            </View>

            {/* 底部 IME 友好直通命令/按键输入栏 */}
            <View class="row items-center gap-6 px-8 h-28 bg-panel border-1 border-line rounded-5">
              <Text class={`text-12 mono bold ${isFocused ? 'text-accent' : 'text-muted'}`}>❯</Text>
              <Input
                ref={cmdInputRef as any}
                modelValue={cmdBuffer.value}
                placeholder={snap?.alive === false ? '进程已退出（可复制输出或按 Mod+W 关闭）' : '输入命令回车执行；空输入时方向键/Tab/Ctrl+C 直通终端…'}
                ariaLabel={`终端窗格 ${p.paneId} 命令输入`}
                class={`grow h-24 bg-transparent border-0 mono text-${Math.max(12, font - 1)}`}
                onUpdate:modelValue={v => {
                  p.store.focusPane(p.paneId);
                  cmdBuffer.value = v;
                }}
                onEnter={v => { void submitCommand(v); }}
                onKeydown={handleInputKey}
              />
              <View
                role="button"
                ariaLabel="发送 Ctrl+C"
                class="row items-center px-5 h-20 rounded-4 bg-control"
                hoverClass="border-1 border-accent"
                onClick={e => {
                  e.stopPropagation();
                  cmdBuffer.value = '';
                  void pty.sendKey(p.paneId, 'Ctrl+C');
                }}
              >
                <Text class="text-10 mono text-muted">^C</Text>
              </View>
              {snap && snap.scrollOffset > 0 ? (
                <View
                  role="button"
                  ariaLabel="回到底部最新输出"
                  class="row items-center px-6 h-20 rounded-4 bg-select border-1 border-accent"
                  onClick={e => { e.stopPropagation(); p.store.scrollPaneToBottom(p.paneId); }}
                >
                  <Text class="text-10 bold text-accent">回到底部</Text>
                </View>
              ) : null}
            </View>
          </View>
        </ContextMenu>
      );
    };
  },
});
