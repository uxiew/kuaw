// 顶层浮动平面组件族聚合出口（<Overlay> / <Popover> / <Select> / <Tooltip> / <Dialog>）。
export { Dialog, type DialogProps } from './overlay/Dialog.ts';
export { Overlay, overlayRoot, type OverlayProps } from './overlay/Overlay.ts';
export { Popover, type PopoverProps } from './overlay/Popover.ts';
export { clampPopoverPosition, type PopoverPlacement, type TooltipPlacement, type ViewportGeometry } from './overlay/position.ts';
export { Select, type SelectOption, type SelectProps } from './overlay/Select.ts';
export { Tooltip, type TooltipProps } from './overlay/Tooltip.ts';
