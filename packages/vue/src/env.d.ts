// 给编辑器（Volar）和 vue-tsc 看的类型：模板里不 import 也能直接写的组件、小写原生标签。
import type {
  Button, Dialog, Icon, Image, Input, KuawTransition, Overlay, Popover, RichText, ScrollView, Select, Span, Split, Svg, Text, Tooltip, Transition, View, VirtualList, VirtualTable,
} from './components.ts';
import type { JSX } from './jsx-runtime.ts';
import type { KuawTransitionProps } from './transition.ts';

declare module 'vue' {
  interface GlobalComponents {
    View: typeof View;
    Text: typeof Text;
    RichText: typeof RichText;
    Span: typeof Span;
    Button: typeof Button;
    Input: typeof Input;
    ScrollView: typeof ScrollView;
    Split: typeof Split;
    Svg: typeof Svg;
    Image: typeof Image;
    Icon: typeof Icon;
    Overlay: typeof Overlay;
    Popover: typeof Popover;
    Select: typeof Select;
    Tooltip: typeof Tooltip;
    Dialog: typeof Dialog;
    Transition: typeof Transition;
    KuawTransition: typeof KuawTransition;
    VirtualList: typeof VirtualList;
    VirtualTable: typeof VirtualTable;
  }
  /** 模板里直接写 <Transition> 时，编辑器认的是浏览器版 Vue 的类型（同名的先占住了，上面那行盖不掉它），所以把这里多出来的属性补进去 */
  interface TransitionProps extends Pick<KuawTransitionProps, 'preset' | 'delay' | 'easing' | 'enterFrom' | 'enterTo' | 'leaveFrom' | 'leaveTo'> {}
}
declare global {
  /** 小写标签和大写组件是同一个东西，类型也一样 */
  type KuawIntrinsicElements = JSX.IntrinsicElements;
}
