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
import { createAppWith } from './renderer.ts';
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
  useWindow, View, VirtualList, VirtualTable, WebView, Window, writePersistedValue,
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
export {
  alertDialog, APP_ICON_VARIANTS, autoLaunch, base64ToBytes, basename, blurField, bytesToBase64, callExtension, callExtensionSync, centerWindow, clipboard, confirmDialog, createStorage, currentTheme, defineTheme, dirname,
  encodeRichSpans, encodeSqlParams, extname, focusNode, fs, getAppLifecycleState, getExecutablePath, getPlatformTarget, getSelectedText, getWindowBounds, hasExtension, hideWindow, highlightCode, highlightMatches,
  generateAppIconPngUri, getMotionProfile, getWindowState,
  httpAbort, httpRequest, httpStream, isSafeExternalUrl, joinPath,
  jsEngineName, keychain, listExtensions, listExtensionsAsync, MAX_RICH_SPANS, MAX_RICH_TEXT_CHARS, maximizeWindow, measureNode, minimizeWindow, normalizePath, notify, onAppLifecycle, onExtensionEvent,
  onAppMenu, onLaunch, onTrayEvent, openDatabase, openFileDialog, openFilesDialog, openWasm, openWasmSync, os, parseHotkeyChord, parseNdjson, parseSse, playSound, playSoundCue, pty, quitApp,
  registerGlobalHotkey, removeTray, requestUserAttention, resolveMotionTiming, restoreWindow, saveFileDialog, setAppBadge, setAppIcon, setAppMenu, setModalRoot, setMotionProfile, setTheme, setTray, setWindowAlwaysOnTop, setWindowBounds,
  setWindowBackdrop, setWindowFullscreen, setWindowMinSize, setWindowTitle, setWindowTitlebar, share, shell, showMenu, showWindow, SqliteBinaryTable, sqliteVersion, startWindowDrag, synthesizeCueWavUri, toggleWindow, toggleWindowFullscreen, truncateRichText, unregisterAllGlobalHotkeys,
  wasmRuntimeInfo, webview, windowControl,
  type AgentBlockKind, type AgentState, type AlertDialogOptions, type AlertLevel, type AnimSpec, type AnimValues, type AppIconAccent, type AppIconBase, type AppIconVariantId, type AppLifecycleEvent, type AppLifecycleState, type AppMenuEntry, type AppMenuRole, type AppMenuSection, type ByteStreamSource, type CodeLanguage, type CodePalette, type Color, type ConfirmDialogOptions, type DirEntry, type Easing, type EncodedSpans,
  type ExtensionCallOptions, type ExtensionInfo, type ExtensionResult, type FileStat, type Launch, type AutoLaunchState,
  type GlobalHotkeyHandle, type GlobalKeyEvent, type HighlightCodeOptions, type HighlightMatchOptions, type HttpRequestOptions, type HttpResponse, type HttpStreamCallbacks, type JsEngineId, type MotionProfile,
  type HttpStreamController, type KeychainBackend, type KeychainBackendInfo, type KvStorage, type MenuItem, type NodeRect, type NotifyOptions,
  type OpenFileOptions, type OsArch, type OsPlatform, type OsRuntimeInfo, type PtyAttachOptions, type PtyBackend, type PtyEventMap, type PtyForeground, type PtyPaneMeta, type PtyRuntimeInfo, type PtyTheme, type PtySearchMatch, type PtySearchResult, type PtyServerInfo, type PtySnapshot, type PtySnapshotLine, type PtySpanTuple, type PtySpawnOptions, type RichTextTruncateResult, type SaveFileOptions, type ShareOptions, type ShareResult, type SpanRange, type SpanStyle, type SqliteBatchResult, type SqliteDatabase, type SqliteOpenOptions,
  type SqliteRunResult, type SqlValue, type SseMessage, type StorageOptions, type StyleProps, type SystemSoundCue, type Theme, type TrayAction,
  type TrayEvent, type TrayOptions, type WasmBufferCallOptions, type WasmBufferCallResult, type WasmExportDesc, type WasmModule, type WasmOpenOptions, type WasmRuntimeInfo, type WasmScalar, type WasmValKind, type WebViewBackend, type WebViewBackendInfo, type WebViewCreateOptions, type WebViewErrorEvent,
  type WebViewEventMap, type WebViewInspectInfo, type WebViewLoadEvent, type WebViewMessageEvent, type WebViewPlatform, type WebViewTitleEvent,
  type WindowBackdrop, type WindowBounds, type WindowBoundsPatch, type WindowExtendedBounds, type WindowTitlebarStyle,
} from '@kuaw/runtime';
