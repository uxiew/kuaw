import type { Component } from '@vue/runtime-core';
import {
  Button, Dialog, Icon, ICONS, Image, Input, KuawTransition, Overlay, overlayRoot, Popover, RichText, ScrollView, Select, Span, Split, Svg, Text, Tooltip, Transition, useAnimate, View, VirtualList, VirtualTable,
} from './components.ts';
import { useFileDrop, type FileDropState, type UseFileDropOptions } from './drop.ts';
import { KUAW_MODAL_SCOPE, useHotkey, type HotkeyOptions, type KeyEvent } from './hotkeys.ts';
import { useAppLifecycle, type UseAppLifecycleState } from './lifecycle.ts';
import {
  flushPersistedState, readPersistedValue, usePersistedState, useWindowPersist, writePersistedValue,
  type PersistedStateOptions, type PersistedWindowState, type WindowPersistHandle, type WindowPersistOptions,
} from './persist.ts';
import { createAppWith, vShow } from './renderer.ts';
import { Terminal, type TerminalHandle, type TerminalProps } from './terminal.ts';
import { useGlobalHotkey, useTray, type GlobalHotkeyOptions, type UseTrayConfig } from './tray.ts';
import { useViewport, type SafeInsets, type ViewportState } from './viewport.ts';
import { WebView, type WebViewHandle, type WebViewProps } from './webview.ts';
import { useWindow, Window, type WindowProps } from './window.ts';

/** createApp(App).mount()：根节点就是窗口，不用传挂载点 */
export const createApp = (root: Component, props?: Record<string, unknown> | null) =>
  createAppWith(
    {
      Icon: Icon as unknown as Component,
      Split: Split as unknown as Component,
      Overlay: Overlay as unknown as Component,
      Popover: Popover as unknown as Component,
      Select: Select as unknown as Component,
      Tooltip: Tooltip as unknown as Component,
      Dialog: Dialog as unknown as Component,
      KuawTransition: KuawTransition as unknown as Component,
      VirtualList,
      VirtualTable: VirtualTable as unknown as Component,
    },
    root,
    props,
  );
export {
  Button, Dialog, flushPersistedState, Icon, ICONS, Image, Input, KUAW_MODAL_SCOPE, KuawTransition, Overlay, overlayRoot, Popover,
  readPersistedValue, RichText, ScrollView, Select, Span, Split, Svg, Terminal, Text, Tooltip, Transition,
  useAnimate, useAppLifecycle, useFileDrop, useGlobalHotkey, useHotkey, usePersistedState, useTray, useViewport, useWindowPersist,
  useWindow, View, VirtualList, VirtualTable, vShow, WebView, Window, writePersistedValue,
};
export type {
  Animate, AnimateTarget, AriaRole, BaseProps, ButtonProps, ClickEvent, Column, ColumnPin, ContextEvent, DelimitedExportOptions, DelimitedFormat,
  DialogProps, DragEvent, FileDropEvent, IconName, IconProps, ImageFit, ImageProps, ImageSource, InputHandle, InputProps, KuawTransitionProps, NodeHandle,
  OverlayProps, PointerModifiers, PopoverPlacement, PopoverProps, RichTextProps, ScrollViewProps, SelectOption, SelectProps, SortOrder,
  SortState, SpanProps, SplitProps, SvgProps, TextProps, TooltipPlacement, TooltipProps, TransitionPreset, ViewProps, VirtualTableHandle, VirtualTableProps,
} from './components.ts';
export type {
  FileDropState, GlobalHotkeyOptions, HotkeyOptions, KeyEvent, PersistedStateOptions, PersistedWindowState,
  SafeInsets, TerminalHandle, TerminalProps, UseAppLifecycleState, UseFileDropOptions, UseTrayConfig, ViewportState, WebViewHandle, WebViewProps, WindowPersistHandle, WindowPersistOptions, WindowProps,
};
// 向后兼容重导出：所有框架无关的系统/原生能力已正式解耦至 @kuaw/native（纯业务逻辑与第三方扩展推荐直接从 @kuaw/native 导入）
export * from '@kuaw/native';
