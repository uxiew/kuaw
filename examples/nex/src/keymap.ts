// Nex 快捷键契约表（对标 Ghostty / Nex 桌面终端高频热键，统一使用跨平台 Mod 主修饰键）：
export interface NexShortcutDef {
  readonly id: string;
  readonly label: string;
  readonly group: string;
  readonly chord: string;
}

export const NEX_SHORTCUTS: readonly NexShortcutDef[] = [
  { id: 'session.new', label: '新建终端会话', group: '会话', chord: 'Mod+T' },
  { id: 'session.switcher', label: '快速切换会话', group: '会话', chord: 'Mod+K' },
  { id: 'pane.splitRight', label: '向右垂直分屏', group: '分屏', chord: 'Mod+D' },
  { id: 'pane.splitDown', label: '向下水平分屏', group: '分屏', chord: 'Mod+Shift+D' },
  { id: 'pane.zoom', label: '最大化 / 还原当前分屏', group: '分屏', chord: 'Mod+Shift+Enter' },
  { id: 'pane.close', label: '关闭当前分屏窗格', group: '分屏', chord: 'Mod+W' },
  { id: 'pane.focusLeft', label: '聚焦左侧分屏', group: '导航', chord: 'Mod+Alt+ArrowLeft' },
  { id: 'pane.focusRight', label: '聚焦右侧分屏', group: '导航', chord: 'Mod+Alt+ArrowRight' },
  { id: 'pane.focusUp', label: '聚焦上方分屏', group: '导航', chord: 'Mod+Alt+ArrowUp' },
  { id: 'pane.focusDown', label: '聚焦下方分屏', group: '导航', chord: 'Mod+Alt+ArrowDown' },
  { id: 'view.commandPalette', label: '打开全局命令面板', group: '工作台', chord: 'Mod+Shift+P' },
  { id: 'view.sidebar', label: '显示 / 隐藏左侧会话栏', group: '工作台', chord: 'Mod+B' },
  { id: 'view.find', label: '在终端历史中查找', group: '工作台', chord: 'Mod+F' },
  { id: 'view.settings', label: '打开偏好设置与主题工坊', group: '工作台', chord: 'Mod+,' },
  { id: 'font.zoomIn', label: '放大终端字号', group: '外观', chord: 'Mod+=' },
  { id: 'font.zoomOut', label: '缩小终端字号', group: '外观', chord: 'Mod+-' },
  { id: 'font.zoomReset', label: '重置默认字号', group: '外观', chord: 'Mod+0' },
];
