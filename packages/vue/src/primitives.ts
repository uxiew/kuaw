// 零运行时组件包装开销的原生宿主标签原语（View / Text / RichText / Span / Button / Input / ScrollView / Svg / Image）与公共属性类型契约。
import type { FunctionalComponent, VNodeChild, VNodeRef } from '@vue/runtime-core';
import type { Color, NodeRect, SpanRange, StyleProps } from '@kuaw/runtime';
import type { KeyEvent } from './hotkeys.ts';

export type AriaRole = 'none' | 'text' | 'button' | 'input' | 'image' | 'splitter';
export interface PointerModifiers {
  /** 修饰键位掩码（KMOD.CTRL | KMOD.META | KMOD.ALT | KMOD.SHIFT | KMOD.PRIMARY） */
  readonly mods: number;
  readonly ctrlKey: boolean;
  readonly metaKey: boolean;
  readonly altKey: boolean;
  readonly shiftKey: boolean;
  /** 平台主修饰键（macOS 为 Command，Windows/Linux 为 Ctrl） */
  readonly modKey: boolean;
}
export interface ClickEvent extends PointerModifiers { type: 'click'; stopPropagation(): void }
export interface ContextEvent { type: 'contextmenu'; x: number; y: number; stopPropagation(): void }
export interface DragEvent {
  type: 'drag';
  /** 0 = 开始，1 = 移动中，2 = 松开，3 = 取消（按了 Esc，或者鼠标被系统收走）。只有写了 draggable 的才会有 3 */
  phase: 0 | 1 | 2 | 3;
  /** 相对本次按下起点的累计位移（DIP）。写了 draggable 的，拖着时滚了滚轮也算进去 */
  dx: number;
  dy: number;
  /** 当前指针在窗口中的布局坐标（DIP） */
  x: number;
  y: number;
}
export interface FileDropEvent {
  type: 'file-drop' | 'file-drag-over' | 'file-drag-leave';
  /** 拖入的操作系统本地文件/目录路径列表（drag-over / drag-leave 阶段可能为空数组） */
  readonly paths: string[];
  /** 指针在当前窗口中的逻辑坐标（DIP） */
  readonly x: number;
  readonly y: number;
  stopPropagation(): void;
}

export interface NodeHandle {
  readonly id: number;
  /** 查询节点在当前视口中的滚动后实际包围盒（DIP）；隐藏或离树返回 null */
  measure(): Promise<NodeRect | null>;
}

export interface BaseProps {
  key?: string | number | symbol;
  ref?: VNodeRef;
  class?: any;
  style?: StyleProps;
  hoverClass?: string;
  hoverStyle?: StyleProps;
  activeClass?: string;
  activeStyle?: StyleProps;
  /** 允许鼠标拖选静态文字并支持 Mod+C / Mod+A / 双击选词 / 三击全选（容器开启后子树默认继承） */
  selectable?: boolean;
  /** 读屏语义标签（macOS VoiceOver / Windows UIA / iOS VoiceOver / Android TalkBack 通用） */
  ariaLabel?: string;
  'aria-label'?: string;
  /** 是否对读屏隐藏当前节点及其子树 */
  ariaHidden?: boolean;
  'aria-hidden'?: boolean;
  /** 显式覆盖无障碍角色 */
  role?: AriaRole;
  onClick?: (e: ClickEvent) => void;
  onContextmenu?: (e: ContextEvent) => void;
  onContextMenu?: (e: ContextEvent) => void;
  onMouseenter?: () => void;
  onMouseEnter?: () => void;
  onMouseleave?: () => void;
  onMouseLeave?: () => void;
  onKeydown?: (e: KeyEvent) => void;
  onKeyDown?: (e: KeyEvent) => void;
  onDrag?: (e: DragEvent) => void;
  onFileDrop?: (e: FileDropEvent) => void;
  'onFile-drop'?: (e: FileDropEvent) => void;
  onFileDragOver?: (e: FileDropEvent) => void;
  'onFile-drag-over'?: (e: FileDropEvent) => void;
  onFileDragLeave?: (e: FileDropEvent) => void;
  'onFile-drag-leave'?: (e: FileDropEvent) => void;
}

export interface ViewProps extends BaseProps {
  /** 顶层浮动定位层（脱离常规流，按绝对定位锚定父容器左上角，配合 <Teleport> 构建遮罩、下拉与弹层） */
  floating?: boolean;
  /** 配合 @drag：按下先当点击，移过 5 像素才开始拖，这样既能点又能拖。不写就是一按下就拖（滑块、分隔条那种）。只管鼠标 */
  draggable?: boolean;
}
export interface TextProps extends BaseProps {}
export interface RichTextProps extends BaseProps {
  /** 数据驱动富文本：整段原文（也可直接用插槽子内容与嵌套 <Span>） */
  text?: string;
  /** 数据驱动富文本：按 JavaScript string UTF-16 下标给出的区间着色表（配合 highlightMatches / highlightCode） */
  spans?: readonly SpanRange[];
  /** 单节点最大渲染字符数保护上限（默认 MAX_RICH_TEXT_CHARS = 65536；超出时在合法码点边界安全截断并附带提示，传 0 或 Infinity 关闭截断） */
  maxChars?: number;
}
export interface SpanProps {
  key?: string | number | symbol;
  class?: string;
  style?: StyleProps;
  /** 文字前景色简写（#rgb / #rrggbb / #rrggbbaa 或主题 token 名） */
  color?: Color;
  /** 内联高亮底色简写（#rgb / #rrggbb / #rrggbbaa 或主题 token 名） */
  backgroundColor?: Color;
  /** 局部加粗（传 false 可在加粗外层中恢复常规字重） */
  bold?: boolean;
  /** 局部等宽字体（传 false 可在等宽外层中恢复常规字体） */
  mono?: boolean;
}
export interface ButtonProps extends BaseProps {}

export interface ScrollViewProps extends BaseProps {
  /** 编程式跳到指定纵向偏移（DIP） */
  scrollTop?: number;
  /** 用户滚轮、触屏滑动或拖拽滚动条时回调当前偏移 */
  onScroll?: (scrollTop: number) => void;
}

export interface InputHandle extends NodeHandle {
  /** 编程式将系统原生输入框焦点切入当前 <Input> */
  focus(): Promise<boolean>;
  /** 编程式收起当前获焦的系统原生输入框 */
  blur(): Promise<boolean>;
}

export interface InputProps extends Omit<BaseProps, 'onClick'> {
  /** v-model，或 .tsx 里的 modelValue + onUpdate:modelValue */
  modelValue?: string;
  'onUpdate:modelValue'?: (v: string) => void;
  /** 简写：value + onInput，与 modelValue 共用同一套 seq/ack 防吞字逻辑 */
  value?: string;
  onInput?: (v: string) => void;
  /** 单行输入框在非输入法拼音组词态下敲击回车时回调当前文本 */
  onEnter?: (v: string) => void;
  /** 为空时的占位提示语（获焦且未输入时同样保留显示，敲字或拼音预编辑瞬间隐藏） */
  placeholder?: string;
  /** 密码遮罩态（UTF-8 码点圆点显示，系统级阻断明文复制） */
  password?: boolean;
  /** 多行文本域模式（回车换行、自动折行、顶对齐） */
  multiline?: boolean;
  type?: 'text' | 'password';
}

export interface SvgProps extends BaseProps {
  /** W3C SVG Path 路径串（M/L/H/V/C/S/Q/T/A/Z），颜色默认跟随当前 text-*（含主题热切与 hoverClass） */
  d?: string;
  /** 完整 <svg viewBox="...">...</svg> 矢量片段（支持 path / circle / rect / line / polyline / polygon） */
  content?: string;
  /** 视图坐标系尺寸，如 "0 0 24 24" 或 [24, 24]（默认 24×24） */
  viewBox?: string | readonly [number, number];
  /** 描边线宽（默认 1.85） */
  strokeWidth?: number;
  /** 是否填充路径内部 */
  fill?: boolean;
  /** 是否绘制描边（fill=false 时默认开启） */
  stroke?: boolean;
  /** 奇偶填充规则 */
  evenOdd?: boolean;
}

export type ImageFit = 'contain' | 'cover' | 'fill';
export type ImageSource = string | Uint8Array | ArrayBuffer;

export interface ImageProps extends BaseProps {
  /** 图像数据源：本地文件路径（含 file://）、data:image/...;base64,... 内联 URI 或内存二进制字节（Uint8Array / ArrayBuffer） */
  src?: ImageSource;
  /** 缩放裁剪模式：'contain' 等比完整留白（默认）、'cover' 等比铺满裁切、'fill' 拉伸填满 */
  fit?: ImageFit;
  /** 无障碍替代文本（非空时对读屏暴露为 AX_IMAGE；缺省或空串时视为纯装饰图静默跳过） */
  alt?: string;
  /** 未能从文件头嗅探尺寸时的回退固有像素宽度 */
  intrinsicWidth?: number;
  /** 未能从文件头嗅探尺寸时的回退固有像素高度 */
  intrinsicHeight?: number;
}

type Native<P> = FunctionalComponent<P, {}, { default?: () => VNodeChild }>;
export const View = 'view' as unknown as Native<ViewProps>;
export const Text = 'text' as unknown as Native<TextProps>;
export const RichText = 'richtext' as unknown as Native<RichTextProps>;
export const Span = 'span' as unknown as Native<SpanProps>;
export const Button = 'button' as unknown as Native<ButtonProps>;
export const ScrollView = 'scroll' as unknown as Native<ScrollViewProps>;
export const Svg = 'svg' as unknown as FunctionalComponent<SvgProps>;
export const Image = 'image' as unknown as FunctionalComponent<ImageProps>;
export const Input = 'input' as unknown as FunctionalComponent<
  InputProps,
  {
    'update:modelValue': (v: string) => void;
    input: (v: string) => void;
    enter: (v: string) => void;
    keydown: (e: KeyEvent) => void;
    contextmenu: (e: ContextEvent) => void;
    mouseenter: () => void;
    mouseleave: () => void;
    drag: (e: DragEvent) => void;
  }
>;
