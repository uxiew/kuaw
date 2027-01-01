// @kuaw/ui：零默认体积膨胀的跨平台原生桌面与移动 GUI 组件库（对标 fuckmp-ui / Naive UI 工程化品质与可扩展性）。
// 所有导出均标记无模块级副作用（package.json "sideEffects": false + /* @__PURE__ */），
// 支持根入口按需树摇或子路径导入（@kuaw/ui/forms、@kuaw/ui/feedback、@kuaw/ui/data、@kuaw/ui/diff、@kuaw/ui/dock 等）。
export {
  ensureUiTokens, registerUiThemes, SIZE_METRICS, toneDotClass, toneSurfaceClass,
  UI_DARK_TOKENS, UI_LIGHT_TOKENS, UiConfigProvider, useUiConfig,
  type SizeMetric, type UiButtonVariant, type UiConfigContext, type UiSize, type UiThemeOverrides, type UiTone,
} from './tokens.ts';
export {
  getUiIconPath, registerUiIcons, UI_ICONS, UiIcon,
  type BuiltinUiIconName, type CustomUiIcons, type UiIconName, type UiIconProps,
} from './icons.ts';
export {
  Accordion, Alert, Avatar, Badge, Card, CardContent, CardDescription, CardFooter, CardHeader, CardTitle,
  Collapsible, Empty, formatShortcutLabel, Kbd, Progress, Separator, Skeleton, Spinner,
  type AccordionItem, type AlertProps, type AvatarProps, type BadgeProps, type EmptyProps,
  type KbdProps, type ProgressProps, type SeparatorProps, type SkeletonProps,
} from './display.ts';
export {
  Checkbox, Combobox, Field, InputGroup, Label, NumberInput, RadioGroup, Slider, Switch, Textarea, UiButton,
  type ComboboxOption, type ComboboxProps, type FieldProps, type LabelProps,
  type RadioGroupProps, type RadioOption, type UiButtonProps,
} from './forms.ts';
export {
  Breadcrumb, SegmentedControl, Tabs, TabsContent, TabsList, TabsTrigger, Toggle, ToggleGroup,
  type BreadcrumbItem, type BreadcrumbProps, type SegmentedControlProps, type SegmentOption, type ToggleGroupItem,
} from './navigation.ts';
export {
  AlertDialog, CommandPalette, ContextMenu, DropdownMenu, scoreFuzzyMatch, Sheet, ToastHost, useToast,
  type CommandItem, type SheetSide, type ToastEntry, type ToastInput, type UiMenuItem,
} from './overlays.ts';
export {
  DialogHost, LoadingBarHost, NotificationHost, useDialog, useLoadingBar, useMessage, useNotification,
  type DialogConfirmOptions, type DialogPromptOptions, type MessageOptions, type NotificationEntry, type NotificationInput,
} from './feedback.ts';
export {
  ButtonGroup, CodeBlock, DataTable, Descriptions, DescriptionsItem, DynamicTags, Popconfirm, StatCard, Steps, Tag, Timeline, UiSelect,
  type DataTableProps, type DescriptionRecord, type DescriptionsItemProps, type StepItem,
  type TagProps, type TimelineItem, type UiSelectOption, type UiSelectProps,
} from './data.ts';
export { Calendar, DatePicker, type DateLabels } from './date.ts';
export {
  buildSplitDiffRows, DiffView, parseUnifiedDiff, segmentDiffHunkLines, segmentSplitDiffRows,
  type DiffFileCard, type DiffHunk, type DiffLine, type DiffLineClickPayload, type DiffRenderChunk,
  type DiffSplitChunk, type DiffSplitRow, type DiffViewMode, type DiffViewProps, type ParsedDiffDocument,
} from './diff.ts';
export {
  DOCK_ZONE_LABELS, dockActivatePanel, DockArea, dockClosePanel, dockCollectPanelIds, DockDropOverlay,
  dockFindGroupByPanel, dockMovePanel, dockUpdateRatio, dockZoneOverlayFrame, resolveDockDropZone,
  type DockAreaProps, type DockDropPayload, type DockNode, type DockPanelItem, type DockSplitNode,
  type DockTabsNode, type DockZone, type DockZoneFrame,
} from './dock.ts';
export { moveItem, Sortable, type SortableProps, type SortableSlot } from './sortable.ts';
export {
  flattenTreeNodes, Tree,
  type FlatTreeRow, type TreeNode,
} from './tree.ts';
export {
  KeySequenceHud, WindowDragRegion, WindowTitlebar,
  type KeyHintEntry,
} from './window.ts';
