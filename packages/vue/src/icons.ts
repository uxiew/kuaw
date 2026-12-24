// 内置跨端桌面与移动工作台 24×24 硬件矢量图标库（零外部图标包体积膨胀）。
import { h, type FunctionalComponent } from '@vue/runtime-core';
import type { StyleProps } from '@kuaw/runtime';
import type { AriaRole, BaseProps } from './primitives.ts';

export const ICONS = {
  search: 'M11 19a8 8 0 1 0 0-16 8 8 0 0 0 0 16zM21 21l-4.35-4.35',
  play: 'M6 4l14 8-14 8V4z',
  pause: 'M7 4h3v16H7zM14 4h3v16h-3z',
  plus: 'M12 5v14M5 12h14',
  trash: 'M3 6h18M8 6V4h8v2M6 6l1 14h10l1-14M10 11v6M14 11v6',
  sun: 'M12 16a4 4 0 1 0 0-8 4 4 0 0 0 0 8zM12 2v2M12 20v2M4.93 4.93l1.41 1.41M17.66 17.66l1.41 1.41M2 12h2M20 12h2M4.93 19.07l1.41-1.41M17.66 6.34l1.41-1.41',
  moon: 'M21 12.79A9 9 0 1 1 11.21 3 7 7 0 0 0 21 12.79z',
  upload: 'M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4M17 8l-5-5-5 5M12 3v12',
  download: 'M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4M7 10l5 5 5-5M12 15V3',
  copy: 'M9 9h10a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H9a2 2 0 0 1-2-2V11a2 2 0 0 1 2-2zM5 15H4a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2h9a2 2 0 0 1 2 2v1',
  filter: 'M22 3H2l8 9.46V19l4 2v-8.54L22 3z',
  activity: 'M22 12h-4l-3 9L9 3l-3 9H2',
  check: 'M20 6L9 17l-5-5',
  code: 'M16 18l6-6-6-6M8 6l-6 6 6 6',
  file: 'M14 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8zM14 2v6h6',
  refresh: 'M23 4v6h-6M1 20v-6h6M3.51 9a9 9 0 0 1 14.85-3.36L23 10M1 14l4.64 4.36A9 9 0 0 0 20.49 15',
  chevronDown: 'M6 9l6 6 6-6',
  chevronUp: 'M18 15l-6-6-6 6',
  sliders: 'M4 21v-7M4 10V3M12 21v-9M12 8V3M20 21v-5M20 12V3M1 14h6M9 8h6M17 16h6',
  close: 'M18 6L6 18M6 6l12 12',
} as const;

export type IconName = keyof typeof ICONS;

export interface IconProps extends BaseProps {
  /** 内置图标名（强类型校验，拼错编译期即报错） */
  name?: IconName;
  /** 自定义 24×24 SVG path d 字符串 */
  path?: string;
  /** 图标边长（DIP，默认 14） */
  size?: number;
  strokeWidth?: number;
  fill?: boolean;
}

export const Icon: FunctionalComponent<IconProps> = (p, { attrs }) => {
  const sz = p.size ?? 14;
  return h('svg', {
    ...attrs,
    class: `w-${sz} h-${sz} ${(p.class as string) ?? (attrs.class as string) ?? ''}`,
    style: p.style ?? (attrs.style as StyleProps | undefined),
    hoverClass: p.hoverClass,
    hoverStyle: p.hoverStyle,
    ariaLabel: p.ariaLabel ?? (attrs['aria-label'] as string | undefined),
    ariaHidden: p.ariaHidden ?? (attrs['aria-hidden'] as boolean | undefined),
    role: p.role ?? (attrs.role as AriaRole | undefined),
    onClick: p.onClick,
    onContextmenu: p.onContextmenu,
    onDrag: p.onDrag,
    d: p.path ?? (p.name ? ICONS[p.name] : ''),
    viewBox: [24, 24],
    strokeWidth: p.strokeWidth ?? 1.9,
    fill: p.fill,
  });
};
Icon.props = ['name', 'path', 'size', 'strokeWidth', 'fill', 'class', 'style', 'hoverClass', 'hoverStyle', 'ariaLabel', 'ariaHidden', 'role', 'onClick', 'onContextmenu', 'onDrag'] as any;
