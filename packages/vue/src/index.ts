import type { Component } from '@vue/runtime-core';
import {
  Button, Dialog, Icon, ICONS, Image, Input, KuawTransition, Overlay, overlayRoot, Popover, ScrollView, Select, Split, Svg, Text, Tooltip, Transition, useAnimate, View, VirtualList, VirtualTable,
} from './components.ts';
import { useHotkey, type HotkeyOptions, type KeyEvent } from './hotkeys.ts';
import {
  flushPersistedState, readPersistedValue, usePersistedState, useWindowPersist, writePersistedValue,
  type PersistedStateOptions, type PersistedWindowState, type WindowPersistHandle, type WindowPersistOptions,
} from './persist.ts';
import { createAppWith } from './renderer.ts';
import { useGlobalHotkey, useTray, type GlobalHotkeyOptions, type UseTrayConfig } from './tray.ts';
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
      KuawTransition: KuawTransition as unknown as Component,
      VirtualList,
      VirtualTable: VirtualTable as unknown as Component,
    },
    root,
    props,
  );
export {
  Button, Dialog, flushPersistedState, Icon, ICONS, Image, Input, KuawTransition, Overlay, overlayRoot, Popover,
  readPersistedValue, ScrollView, Select, Split, Svg, Text, Tooltip, Transition,
  useAnimate, useGlobalHotkey, useHotkey, usePersistedState, useTray, useViewport, useWindowPersist,
  View, VirtualList, VirtualTable, writePersistedValue,
};
export type {
  Animate, AnimateTarget, AriaRole, BaseProps, ButtonProps, ClickEvent, Column, ColumnPin, ContextEvent, DelimitedExportOptions, DelimitedFormat,
  DialogProps, DragEvent, IconName, IconProps, ImageFit, ImageProps, ImageSource, InputHandle, InputProps, KuawTransitionProps, NodeHandle,
  OverlayProps, PointerModifiers, PopoverPlacement, PopoverProps, ScrollViewProps, SelectOption, SelectProps, SortOrder,
  SortState, SplitProps, SvgProps, TextProps, TooltipPlacement, TooltipProps, TransitionPreset, ViewProps, VirtualTableHandle, VirtualTableProps,
} from './components.ts';
export type {
  GlobalHotkeyOptions, HotkeyOptions, KeyEvent, PersistedStateOptions, PersistedWindowState,
  SafeInsets, UseTrayConfig, ViewportState, WindowPersistHandle, WindowPersistOptions,
};
export {
  base64ToBytes, blurField, bytesToBase64, callExtension, callExtensionSync, clipboard, currentTheme, defineTheme,
  encodeSqlParams, focusNode, fs, getWindowBounds, hasExtension, hideWindow, httpAbort, httpRequest, httpStream,
  keychain, listExtensions, listExtensionsAsync, maximizeWindow, measureNode, minimizeWindow, onExtensionEvent,
  onTrayEvent, openDatabase, openFileDialog, openFilesDialog, parseHotkeyChord, parseNdjson, parseSse, quitApp,
  registerGlobalHotkey, removeTray, restoreWindow, saveFileDialog, setModalRoot, setTheme, setTray, setWindowBounds,
  setWindowBackdrop, setWindowTitle, showMenu, showWindow, SqliteBinaryTable, sqliteVersion, toggleWindow, unregisterAllGlobalHotkeys,
  windowControl,
  type AnimSpec, type AnimValues, type ByteStreamSource, type Color, type Easing, type ExtensionCallOptions, type ExtensionInfo, type ExtensionResult,
  type GlobalHotkeyHandle, type GlobalKeyEvent, type HttpRequestOptions, type HttpResponse, type HttpStreamCallbacks,
  type HttpStreamController, type KeychainBackend, type KeychainBackendInfo, type MenuItem, type NodeRect,
  type OpenFileOptions, type SaveFileOptions, type SqliteBatchResult, type SqliteDatabase, type SqliteOpenOptions,
  type SqliteRunResult, type SqlValue, type SseMessage, type StyleProps, type Theme, type TrayAction,
  type TrayEvent, type TrayOptions, type WindowBackdrop, type WindowBounds, type WindowBoundsPatch,
} from '@kuaw/runtime';
