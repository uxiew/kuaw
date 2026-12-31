// 把 pty.spawn() 起的窗格显示出来的 <Terminal> 组件（需 kuaw build --ext pty 或 kuaw dev --ext pty）。
// 画屏幕、收键盘和输入法、选字、滚动都在 C 里完成，不经过 JS：程序刷屏时这边一行代码都不跑。这里只负责把节点和窗格配对，以及复制粘贴、开链接。
// 和 <WebView> 一样是纯组件导出、不进全局注册表：没 import 的应用一个字节都不多。
import { defineComponent, h, onBeforeUnmount, onMounted, shallowRef, watch, type PropType } from '@vue/runtime-core';
import { clipboard, pty, shell, type PtyCursorShape, type PtyTheme } from '@kuaw/runtime';
import type { KeyEvent } from './hotkeys.ts';
import type { BaseProps, InputHandle } from './primitives.ts';

export interface TerminalHandle extends InputHandle {
  /** 把选中的文字复制到剪贴板；没选中返回 false */
  copy(): Promise<boolean>;
  /** 把剪贴板的文字粘贴进去 */
  paste(): Promise<void>;
  /** 按下前缀键（leader）之后键盘归应用，处理完调这个还给终端 */
  resumeKeys(): Promise<void>;
}

export interface TerminalProps extends Omit<BaseProps, 'onClick' | 'onDrag'> {
  /** pty.spawn() 返回的窗格编号 */
  paneId: number;
  /** 自定义等宽字体族（支持逗号分隔回退，如 "JetBrains Mono, Menlo"；留空走系统默认等宽字体） */
  fontFamily?: string;
  fontSize?: number;
  /** 行高倍数，默认 1；调大后画表格线的字符会断开 */
  lineHeight?: number;
  /** 四周留白，默认 8 */
  padding?: number;
  /** 压暗几成，0～1，默认 0。几个终端并排时用来分出哪个有焦点；别在上面叠半透明的框，那样会拦住点击 */
  dim?: number;
  theme?: PtyTheme;
  /** 前缀键，比如 "Ctrl+B"：按下它以后，后面的按键都交给应用（从 onKeydown 冒泡出来），直到调用 resumeKeys() */
  leader?: string;
  /**
   * 归应用的组合键，比如 ['Ctrl+,', 'F11']，终端不会再发给里面的程序，而是从 onKeydown 冒泡出来（useHotkey 也收得到）。
   * 带 ⌘ / Win 的、以及 Windows / Linux 上 Ctrl+Shift 开头的本来就归应用，不用写
   */
  appKeys?: readonly string[];
  /** 光标形态：默认 'auto' 跟随程序 DECSCUSR 请求，也可强制为 block / bar / underline */
  cursorShape?: PtyCursorShape;
  /** 聚焦时是否开启 600ms 光标闪烁（持续打字期间自动常亮，默认 false） */
  cursorBlink?: boolean;
  /** 聚焦窗格光标跨格临界阻尼弹簧滑行响应时长（毫秒，0 表示瞬移，推荐 95ms；默认 0） */
  cursorGlide?: number;
  /** 主屏幕历史回滚是否开启触控板亚行像素级平滑滚动（默认 true） */
  smoothScroll?: boolean;
  /** 挂载后就拿键盘焦点 */
  autofocus?: boolean;
  onFocus?: () => void;
  onBlur?: () => void;
  /** 按住 ⌘（Windows / Linux 是 Ctrl）点了链接或文件:行:列路径。不监听时对 http(s)/mailto 调用系统浏览器 */
  onLink?: (url: string, info: { readonly paneId: number; readonly cwd: string }) => void;
  /** 拦截粘贴（包括纯图像剪贴板 text === '' 的情形）；返回 true 表示已由应用接管处理，不再走默认文本直写 */
  onPaste?: (text: string) => boolean | void | Promise<boolean | void>;
}

const TerminalImpl = /* @__PURE__ */ defineComponent({
  name: 'Terminal',
  props: {
    paneId: { type: Number, required: true },
    fontFamily: { type: String, default: '' },
    fontSize: { type: Number, default: 13 },
    lineHeight: { type: Number, default: 1 },
    padding: { type: Number, default: 8 },
    dim: { type: Number, default: 0 },
    theme: { type: Object as PropType<PtyTheme>, default: undefined },
    leader: { type: String, default: '' },
    appKeys: { type: Array as PropType<readonly string[]>, default: undefined },
    cursorShape: { type: String as PropType<PtyCursorShape>, default: 'auto' },
    cursorBlink: { type: Boolean, default: false },
    cursorGlide: { type: Number, default: 0 },
    smoothScroll: { type: Boolean, default: true },
    autofocus: { type: Boolean, default: false },
    onLink: { type: Function as PropType<(url: string, info: { readonly paneId: number; readonly cwd: string }) => void>, default: undefined },
    onPaste: { type: Function as PropType<(text: string) => boolean | void | Promise<boolean | void>>, default: undefined },
  },
  emits: ['focus', 'blur'],
  setup(p, { attrs, emit, expose }) {
    const box = shallowRef<(InputHandle & { id: number }) | null>(null);
    const attach = () => {
      if (box.value) void pty.attach(p.paneId, box.value.id, {
        fontFamily: p.fontFamily, fontSize: p.fontSize, lineHeight: p.lineHeight, padding: p.padding, dim: p.dim, theme: p.theme, leader: p.leader, appKeys: p.appKeys,
        cursorShape: p.cursorShape, cursorBlink: p.cursorBlink, cursorGlide: p.cursorGlide, smoothScroll: p.smoothScroll,
      }).catch(() => {}); // 窗格可能刚好关了
    };
    const focus = () => box.value?.focus() ?? Promise.resolve(false);
    const copy = async () => {
      const text = await pty.selection(p.paneId).catch(() => '');
      if (text) await clipboard.writeText(text);
      return !!text;
    };
    const paste = async () => {
      const text = await clipboard.readText();
      if (p.onPaste) {
        const handled = await p.onPaste(text);
        if (handled === true) return;
      }
      if (text) await pty.write(p.paneId, text, { paste: true });
    };
    const onKeydown = (e: KeyEvent) => {
      // macOS 用 ⌘C / ⌘V；其他系统 Ctrl+C 是中断程序，所以终端里的惯例是 Ctrl+Shift+C / V
      if (e.modKey && !e.altKey && e.metaKey !== e.shiftKey) {
        const k = e.key.toLowerCase();
        if (k === 'c' || k === 'v') {
          e.stopPropagation();
          void (k === 'c' ? copy() : paste());
          return;
        }
      }
      (attrs.onKeydown as ((e: KeyEvent) => void) | undefined)?.(e);
    };
    const off = pty.on('link', e => {
      if (e.paneId !== p.paneId) return;
      if (p.onLink) p.onLink(e.url, { paneId: e.paneId, cwd: e.cwd ?? '' });
      else if (/^(https?:|mailto:)/i.test(e.url)) void shell.openExternal(e.url);
    });
    onMounted(() => {
      attach();
      if (p.autofocus) void focus();
    });
    onBeforeUnmount(off);
    watch(() => [p.paneId, p.fontFamily, p.fontSize, p.lineHeight, p.padding, p.dim, p.theme, p.leader, p.appKeys?.join(' '), p.cursorShape, p.cursorBlink, p.cursorGlide, p.smoothScroll], attach);
    expose({ focus, copy, paste, resumeKeys: () => pty.holdKeys(p.paneId, false), blur: () => box.value?.blur(), measure: () => box.value?.measure() });
    return () => h('surface', { ...attrs, ref: box, onKeydown, onFocus: () => emit('focus'), onBlur: () => emit('blur') });
  },
});
/** class、ariaLabel、onContextmenu 这些通用属性会原样落到节点上，所以类型按完整的 TerminalProps 给 */
export const Terminal = TerminalImpl as unknown as new () => { $props: TerminalProps };
