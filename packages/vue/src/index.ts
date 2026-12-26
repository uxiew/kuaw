import type { Component } from '@vue/runtime-core';
import {
  Button, Dialog, Icon, ICONS, Image, Input, KuawTransition, Overlay, overlayRoot, Popover, RichText, ScrollView, Select, Span, Split, Svg, Text, Tooltip, Transition, useAnimate, View, VirtualList, VirtualTable,
} from './components.ts';
import { useFileDrop, type FileDropState, type UseFileDropOptions } from './drop.ts';
import { useHotkey, type HotkeyOptions, type KeyEvent } from './hotkeys.ts';
import { useAppLifecycle, type UseAppLifecycleState } from './lifecycle.ts';
import {
  flushPersistedState, readPersistedValue, usePersistedState, useWindowPersist, writePersistedValue,
  type PersistedStateOptions, type PersistedWindowState, type WindowPersistHandle, type WindowPersistOptions,
} from './persist.ts';
import { createAppWith } from './renderer.ts';
import { useGlobalHotkey, useTray, type GlobalHotkeyOptions, type UseTrayConfig } from './tray.ts';
import { useViewport, type SafeInsets, type ViewportState } from './viewport.ts';
import { WebView, type WebViewHandle, type WebViewProps } from './webview.ts';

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
  readPersistedValue, RichText, ScrollView, Select, Span, Split, Svg, Text, Tooltip, Transition,
  useAnimate, useAppLifecycle, useFileDrop, useGlobalHotkey, useHotkey, usePersistedState, useTray, useViewport, useWindowPersist,
  View, VirtualList, VirtualTable, WebView, writePersistedValue,
};
export type {
  Animate, AnimateTarget, AriaRole, BaseProps, ButtonProps, ClickEvent, Column, ColumnPin, ContextEvent, DelimitedExportOptions, DelimitedFormat,
  DialogProps, DragEvent, FileDropEvent, IconName, IconProps, ImageFit, ImageProps, ImageSource, InputHandle, InputProps, KuawTransitionProps, NodeHandle,
  OverlayProps, PointerModifiers, PopoverPlacement, PopoverProps, RichTextProps, ScrollViewProps, SelectOption, SelectProps, SortOrder,
  SortState, SpanProps, SplitProps, SvgProps, TextProps, TooltipPlacement, TooltipProps, TransitionPreset, ViewProps, VirtualTableHandle, VirtualTableProps,
} from './components.ts';
export type {
  FileDropState, GlobalHotkeyOptions, HotkeyOptions, KeyEvent, PersistedStateOptions, PersistedWindowState,
  SafeInsets, UseAppLifecycleState, UseFileDropOptions, UseTrayConfig, ViewportState, WebViewHandle, WebViewProps, WindowPersistHandle, WindowPersistOptions,
};
export {
  base64ToBytes, blurField, bytesToBase64, callExtension, callExtensionSync, clipboard, currentTheme, defineTheme,
  encodeRichSpans, encodeSqlParams, focusNode, fs, getAppLifecycleState, getExecutablePath, getPlatformTarget, getSelectedText, getWindowBounds, hasExtension, hideWindow, highlightCode, highlightMatches,
  httpAbort, httpRequest, httpStream,
  keychain, listExtensions, listExtensionsAsync, MAX_RICH_SPANS, MAX_RICH_TEXT_CHARS, maximizeWindow, measureNode, minimizeWindow, onAppLifecycle, onExtensionEvent,
  onTrayEvent, openDatabase, openFileDialog, openFilesDialog, parseHotkeyChord, parseNdjson, parseSse, quitApp,
  registerGlobalHotkey, removeTray, restoreWindow, saveFileDialog, setModalRoot, setTheme, setTray, setWindowBounds,
  setWindowBackdrop, setWindowTitle, share, showMenu, showWindow, SqliteBinaryTable, sqliteVersion, toggleWindow, truncateRichText, unregisterAllGlobalHotkeys,
  webview, windowControl,
  type AnimSpec, type AnimValues, type AppLifecycleEvent, type AppLifecycleState, type ByteStreamSource, type CodeLanguage, type CodePalette, type Color, type Easing, type EncodedSpans,
  type ExtensionCallOptions, type ExtensionInfo, type ExtensionResult,
  type GlobalHotkeyHandle, type GlobalKeyEvent, type HighlightCodeOptions, type HighlightMatchOptions, type HttpRequestOptions, type HttpResponse, type HttpStreamCallbacks,
  type HttpStreamController, type KeychainBackend, type KeychainBackendInfo, type MenuItem, type NodeRect,
  type OpenFileOptions, type RichTextTruncateResult, type SaveFileOptions, type ShareOptions, type ShareResult, type SpanRange, type SpanStyle, type SqliteBatchResult, type SqliteDatabase, type SqliteOpenOptions,
  type SqliteRunResult, type SqlValue, type SseMessage, type StyleProps, type Theme, type TrayAction,
  type TrayEvent, type TrayOptions, type WebViewBackend, type WebViewBackendInfo, type WebViewCreateOptions, type WebViewErrorEvent,
  type WebViewEventMap, type WebViewInspectInfo, type WebViewLoadEvent, type WebViewMessageEvent, type WebViewPlatform, type WebViewTitleEvent,
  type WindowBackdrop, type WindowBounds, type WindowBoundsPatch,
} from '@kuaw/runtime';
