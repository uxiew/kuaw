import type { Component } from '@vue/runtime-core';
import { Button, Icon, ICONS, Input, ScrollView, Split, Svg, Text, View, VirtualList, VirtualTable } from './components.ts';
import { createAppWith } from './renderer.ts';
import { useViewport, type SafeInsets, type ViewportState } from './viewport.ts';

/** createApp(App).mount()：根节点就是窗口，不用传挂载点 */
export const createApp = (root: Component, props?: Record<string, unknown> | null) =>
  createAppWith({ Icon: Icon as unknown as Component, Split: Split as unknown as Component, VirtualList, VirtualTable: VirtualTable as unknown as Component }, root, props);
export { Button, Icon, ICONS, Input, ScrollView, Split, Svg, Text, useViewport, View, VirtualList, VirtualTable };
export type {
  AriaRole, BaseProps, ButtonProps, ClickEvent, Column, ContextEvent, IconName, IconProps, InputProps,
  ScrollViewProps, SplitProps, SvgProps, TextProps, ViewProps, VirtualTableHandle, VirtualTableProps,
} from './components.ts';
export type { SafeInsets, ViewportState };
export {
  clipboard, currentTheme, defineTheme, fs, httpRequest, openFileDialog, openFilesDialog, saveFileDialog, setTheme, showMenu,
  type Color, type HttpRequestOptions, type HttpResponse, type MenuItem, type OpenFileOptions, type SaveFileOptions, type StyleProps, type Theme,
} from '@kuaw/runtime';
