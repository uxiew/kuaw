import type { Component } from '@vue/runtime-core';
import { Button, Input, Text, View, VirtualList, VirtualTable } from './components.ts';
import { createAppWith } from './renderer.ts';

/** createApp(App).mount()：根节点就是窗口，不用传挂载点 */
export const createApp = (root: Component, props?: Record<string, unknown> | null) => createAppWith({ VirtualList, VirtualTable: VirtualTable as unknown as Component }, root, props);
export { Button, Input, Text, View, VirtualList, VirtualTable };
export type { BaseProps, ButtonProps, ClickEvent, Column, InputProps, TextProps, ViewProps, VirtualTableHandle, VirtualTableProps } from './components.ts';
export { currentTheme, defineTheme, setTheme, type Color, type StyleProps, type Theme } from '@kuaw/runtime';
