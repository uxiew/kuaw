// 给编辑器（Volar）和 vue-tsc 看的类型：模板里不 import 也能直接写的组件、小写原生标签。
import type {
  Button, Dialog, Icon, Image, Input, Overlay, Popover, ScrollView, Select, Split, Svg, Text, Tooltip, View, VirtualList, VirtualTable,
} from './components.ts';
import type { JSX } from './jsx-runtime.ts';

declare module 'vue' {
  interface GlobalComponents {
    View: typeof View;
    Text: typeof Text;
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
    VirtualList: typeof VirtualList;
    VirtualTable: typeof VirtualTable;
  }
}
declare global {
  /** 小写标签和大写组件是同一个东西，类型也一样 */
  type KuawIntrinsicElements = JSX.IntrinsicElements;
}
