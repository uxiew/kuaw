// Nex 快捷键契约表（对标 Rex 1.0.2 / Nex 0.4.0 桌面终端高频热键与 Ctrl+B 前缀序列）：
export interface NexShortcutDef {
  readonly id: string;
  readonly label: string;
  readonly group: string;
  readonly chord: string;
}

export const NEX_SHORTCUTS: readonly NexShortcutDef[] = [
  { id: 'window.new', label: '在当前会话新建窗口标签 (Window)', group: '会话与窗口', chord: 'Mod+T' },
  { id: 'session.new', label: '新建独立终端会话 (Session)', group: '会话与窗口', chord: 'Mod+Shift+N' },
  { id: 'session.switcher', label: '快速切换会话与窗口', group: '会话与窗口', chord: 'Mod+K' },
  { id: 'pane.splitRight', label: '向右垂直分屏', group: '分屏', chord: 'Mod+D' },
  { id: 'pane.splitDown', label: '向下水平分屏', group: '分屏', chord: 'Mod+Shift+D' },
  { id: 'pane.zoom', label: '最大化 / 还原当前分屏', group: '分屏', chord: 'Mod+Shift+Enter' },
  { id: 'pane.close', label: '关闭当前分屏窗格', group: '分屏', chord: 'Mod+W' },
  { id: 'pane.leader', label: '前缀序列 (分屏 / 调整尺寸模式 / 标签)', group: '分屏', chord: 'Ctrl+B' },
  { id: 'pane.prevPrompt', label: '跳至上一处命令提示符 (OSC 133)', group: '导航', chord: 'Mod+ArrowUp' },
  { id: 'pane.nextPrompt', label: '跳至下一处命令提示符 (OSC 133)', group: '导航', chord: 'Mod+ArrowDown' },
  { id: 'pane.focusLeft', label: '聚焦左侧分屏', group: '导航', chord: 'Mod+Alt+ArrowLeft' },
  { id: 'pane.focusRight', label: '聚焦右侧分屏', group: '导航', chord: 'Mod+Alt+ArrowRight' },
  { id: 'pane.focusUp', label: '聚焦上方分屏', group: '导航', chord: 'Mod+Alt+ArrowUp' },
  { id: 'pane.focusDown', label: '聚焦下方分屏', group: '导航', chord: 'Mod+Alt+ArrowDown' },
  { id: 'view.commandPalette', label: '打开全局命令面板', group: '工作台', chord: 'Mod+Shift+P' },
  { id: 'view.sidebar', label: '显示 / 隐藏左侧会话栏', group: '工作台', chord: 'Mod+B' },
  { id: 'view.fullscreen', label: '切换窗口全屏模式', group: '工作台', chord: 'Ctrl+Mod+F' },
  { id: 'view.find', label: '在终端历史中查找', group: '工作台', chord: 'Mod+F' },
  { id: 'view.settings', label: '打开偏好设置与主题工坊', group: '工作台', chord: 'Mod+,' },
  { id: 'font.zoomIn', label: '放大终端字号', group: '外观', chord: 'Mod+=' },
  { id: 'font.zoomOut', label: '缩小终端字号', group: '外观', chord: 'Mod+-' },
  { id: 'font.zoomReset', label: '重置默认字号', group: '外观', chord: 'Mod+0' },
];
