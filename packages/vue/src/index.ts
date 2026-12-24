import type { Component } from '@vue/runtime-core';
import {
  Button, Dialog, Icon, ICONS, Image, Input, Overlay, overlayRoot, Popover, ScrollView, Select, Split, Svg, Text, Tooltip, View, VirtualList, VirtualTable,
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
      Tooltip: Tooltip as unknown as Component,
      Dialog: Dialog as unknown as Component,
      VirtualList,
      VirtualTable: VirtualTable as unknown as Component,
    },
    root,
    props,
  );
export {
  Button, Dialog, Icon, ICONS, Image, Input, Overlay, overlayRoot, Popover, ScrollView, Select, Split, Svg, Text, Tooltip,
  useHotkey, useViewport, View, VirtualList, VirtualTable,
};
export type {
  AriaRole, BaseProps, ButtonProps, ClickEvent, Column, ColumnPin, ContextEvent, DelimitedExportOptions, DelimitedFormat,
  DialogProps, DragEvent, IconName, IconProps, ImageFit, ImageProps, ImageSource, InputHandle, InputProps, NodeHandle,
  OverlayProps, PointerModifiers, PopoverPlacement, PopoverProps, ScrollViewProps, SelectOption, SelectProps, SortOrder,
  SortState, SplitProps, SvgProps, TextProps, TooltipPlacement, TooltipProps, ViewProps, VirtualTableHandle, VirtualTableProps,
} from './components.ts';
export type { HotkeyOptions, KeyEvent, SafeInsets, ViewportState };
export {
  base64ToBytes, blurField, bytesToBase64, clipboard, currentTheme, defineTheme, focusNode, fs, httpAbort, httpRequest,
  httpStream, measureNode, openFileDialog, openFilesDialog, parseNdjson, parseSse, saveFileDialog, setModalRoot, setTheme,
  setWindowTitle, showMenu,
  type ByteStreamSource, type Color, type HttpRequestOptions, type HttpResponse, type HttpStreamCallbacks,
  type HttpStreamController, type MenuItem, type NodeRect, type OpenFileOptions, type SaveFileOptions,
  type SseMessage, type StyleProps, type Theme,
} from '@kuaw/runtime';
