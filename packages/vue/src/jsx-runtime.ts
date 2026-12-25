// .tsx 的运行时。esbuild 和 TypeScript 自带的 automatic JSX 直接认它，不需要 Babel。
import { createVNode, Fragment, isVNode, type VNode } from '@vue/runtime-core';
import type { BaseProps, ButtonProps, ImageProps, InputProps, RichTextProps, ScrollViewProps, SpanProps, SvgProps, TextProps, ViewProps } from './components.ts';

export { Fragment };
export function jsx(type: any, props: Record<string, any> | null, key?: string | number): VNode {
  const { children, ...rest } = props ?? {};
  if (key !== undefined) rest.key = key;
  if (children === undefined) return createVNode(type, rest);
  const native = typeof type === 'string' || type === Fragment;
  if (native) return createVNode(type, rest, Array.isArray(children) ? children : [children]);
  // 组件的子内容一律当插槽：写 {{ name: () => … }} 是具名插槽，其余都是默认插槽
  const slots = typeof children === 'function' ? { default: children } : children && typeof children === 'object' && !Array.isArray(children) && !isVNode(children) ? children : { default: () => children };
  return createVNode(type, rest, slots);
}
export const jsxs = jsx, jsxDEV = jsx;

type WithChildren<P> = P & { key?: string | number; ref?: any; children?: any };
export namespace JSX {
  export type Element = VNode;
  export interface ElementClass { $props: {} }
  export interface ElementAttributesProperty { $props: {} }
  export interface ElementChildrenAttribute { children: {} }
  /** children 放得宽：可以是文字、节点、数组，也可以是具名插槽对象 */
  export interface IntrinsicAttributes { key?: string | number; ref?: any; class?: any; style?: BaseProps['style']; children?: any }
  export interface IntrinsicElements {
    view: WithChildren<ViewProps>;
    text: WithChildren<TextProps>;
    richtext: WithChildren<RichTextProps>;
    span: WithChildren<SpanProps>;
    button: WithChildren<ButtonProps>;
    input: WithChildren<InputProps>;
    scroll: WithChildren<ScrollViewProps>;
    svg: WithChildren<SvgProps>;
    image: WithChildren<ImageProps>;
  }
}
