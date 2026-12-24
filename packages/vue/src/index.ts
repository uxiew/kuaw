import type { Component } from '@vue/runtime-core';
import {
  Button, Icon, ICONS, Input, Overlay, overlayRoot, Popover, ScrollView, Select, Split, Svg, Text, View, VirtualList, VirtualTable,
} from './components.ts';
import { useHotkey, type HotkeyOptions, type KeyEvent } from './hotkeys.ts';
import { createAppWith } from './renderer.ts';
import { useViewport, type SafeInsets, type ViewportState } from './viewport.ts';

/** createApp(App).mount()：根节点就是窗口，不用传挂载点 */
export const createApp = (root: Component, props?: Record<string, unknown> | null) =>
  createAppWith(
    {
      Icon: Icon as unknown as Component,
      Split: Split as unknown as Component,
      Overlay: Overlay as unknown as Component,
      Popover: Popover as unknown as Component,
      Select: Select as unknown as Component,
      VirtualList,
      VirtualTable: VirtualTable as unknown as Component,
    },
    root,
    props,
  );
export {
  Button, Icon, ICONS, Input, Overlay, overlayRoot, Popover, ScrollView, Select, Split, Svg, Text,
  useHotkey, useViewport, View, VirtualList, VirtualTable,
};
export type {
  AriaRole, BaseProps, ButtonProps, ClickEvent, Column, ContextEvent, DragEvent, IconName, IconProps, InputHandle, InputProps,
  NodeHandle, OverlayProps, PopoverPlacement, PopoverProps, ScrollViewProps, SelectOption, SelectProps, SortOrder, SortState,
  SplitProps, SvgProps, TextProps, ViewProps, VirtualTableHandle, VirtualTableProps,
} from './components.ts';
export type { HotkeyOptions, KeyEvent, SafeInsets, ViewportState };
export {
  blurField, clipboard, currentTheme, defineTheme, focusNode, fs, httpRequest, measureNode, openFileDialog, openFilesDialog, saveFileDialog, setTheme, setWindowTitle, showMenu,
  type Color, type HttpRequestOptions, type HttpResponse, type MenuItem, type NodeRect, type OpenFileOptions, type SaveFileOptions, type StyleProps, type Theme,
} from '@kuaw/runtime';
