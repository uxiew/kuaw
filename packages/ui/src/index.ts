// @kuaw/ui：零默认体积膨胀的跨平台原生桌面与移动 GUI 基础组件库。
// 所有导出均标记无模块级副作用（package.json "sideEffects": false + /* @__PURE__ */），
// 业务应用仅对实际引用的组件买单，未使用的组件在 kuaw pack / build 阶段被 100% 树摇裁剪。
export {
  ensureUiTokens, registerUiThemes, SIZE_METRICS, toneDotClass, toneSurfaceClass,
  UI_DARK_TOKENS, UI_LIGHT_TOKENS,
  type SizeMetric, type UiButtonVariant, type UiSize, type UiTone,
} from './tokens.ts';
export { UI_ICONS, UiIcon, type UiIconName, type UiIconProps } from './icons.ts';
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
export { Calendar, DatePicker, type DateLabels } from './date.ts';
export { moveItem, Sortable, type SortableProps, type SortableSlot } from './sortable.ts';
export {
  flattenTreeNodes, Tree,
  type FlatTreeRow, type TreeNode,
} from './tree.ts';
export {
  KeySequenceHud, WindowDragRegion, WindowTitlebar,
  type KeyHintEntry,
} from './window.ts';
