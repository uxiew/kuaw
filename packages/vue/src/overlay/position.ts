// 视口碰撞翻转与安全区坐标钳制纯函数引擎（零 Vue 运行时耦合，独立可测）。
import type { NodeRect } from '@kuaw/runtime';

export type PopoverPlacement = 'bottom-start' | 'bottom-end' | 'top-start' | 'top-end';
export type TooltipPlacement = 'top' | 'bottom' | PopoverPlacement;

export interface ViewportGeometry {
  readonly width: number;
  readonly height: number;
  readonly insets: {
    readonly top: number;
    readonly right: number;
    readonly bottom: number;
    readonly left: number;
  };
}

export function clampPopoverPosition(
  anchor: NodeRect,
  popW: number,
  popH: number,
  placement: TooltipPlacement,
  gap: number,
  vp: ViewportGeometry,
): { x: number; y: number } {
  const minX = vp.insets.left + 6;
  const maxX = Math.max(minX, vp.width - vp.insets.right - popW - 6);
  const minY = vp.insets.top + 6;
  const maxY = Math.max(minY, vp.height - vp.insets.bottom - popH - 6);

  const rawX = placement.endsWith('-end')
    ? anchor.x + anchor.width - popW
    : placement.endsWith('-start')
      ? anchor.x
      : anchor.x + (anchor.width - popW) * 0.5;
  const belowY = anchor.y + anchor.height + gap;
  const aboveY = anchor.y - popH - gap;
  const wantTop = placement.startsWith('top');
  let rawY = wantTop ? aboveY : belowY;
  if (!wantTop && belowY + popH > vp.height - vp.insets.bottom - 6 && aboveY >= minY) {
    rawY = aboveY;
  } else if (wantTop && aboveY < minY && belowY + popH <= vp.height - vp.insets.bottom - 6) {
    rawY = belowY;
  }
  return {
    x: Math.round(Math.min(maxX, Math.max(minX, rawX))),
    y: Math.round(Math.min(maxY, Math.max(minY, rawY))),
  };
}
