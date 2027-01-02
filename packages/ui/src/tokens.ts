// @kuaw/ui 语义设计令牌（Design Tokens）、尺寸体系与作用域配置提供者（UiConfigProvider）：
// - 模块顶层零副作用执行，保证 esbuild 按需 Tree-Shaking 完全裁掉未引用组件；
// - 组件首次挂载/渲染时按需调用 ensureUiTokens() 注入 light/dark 语义色，天然享受 setTheme() 零重建热切。
import {
  computed,
  defineComponent,
  inject,
  provide,
  watchEffect,
  type ComputedRef,
  type InjectionKey,
  type PropType,
  type SlotsType,
} from '@vue/runtime-core';
import { defineTheme, type Theme } from '@kuaw/runtime';

export type UiSize = 'xs' | 'sm' | 'md' | 'lg';
export type UiTone = 'neutral' | 'accent' | 'success' | 'warning' | 'danger' | 'info';
export type UiButtonVariant = 'primary' | 'secondary' | 'outline' | 'ghost' | 'destructive';

export const UI_LIGHT_TOKENS: Theme = {
  accentFg: '#ffffff',
  subtle: '#f1f5f9',
  danger: '#dc2626',
  dangerFg: '#ffffff',
  dangerBg: '#fef2f2',
  dangerLine: '#fecaca',
  success: '#16a34a',
  successBg: '#f0fdf4',
  successLine: '#bbf7d0',
  warning: '#d97706',
  warningBg: '#fffbeb',
  warningLine: '#fde68a',
  info: '#0284c7',
  infoBg: '#f0f9ff',
  infoLine: '#bae6fd',
};

export const UI_DARK_TOKENS: Theme = {
  accentFg: '#081120',
  subtle: '#172033',
  danger: '#f87171',
  dangerFg: '#1f0707',
  dangerBg: '#2b1216',
  dangerLine: '#7f1d1d',
  success: '#4ade80',
  successBg: '#0f291e',
  successLine: '#14532d',
  warning: '#fbbf24',
  warningBg: '#2c200d',
  warningLine: '#78350f',
  info: '#38bdf8',
  infoBg: '#0d2538',
  infoLine: '#0c4a6e',
};

let tokensReady = false;

/** 幂等注册 @kuaw/ui 语义令牌到 light 与 dark 主题（支持自定义扩展主题附加注入） */
export function ensureUiTokens(): void {
  if (tokensReady) return;
  tokensReady = true;
  defineTheme('light', UI_LIGHT_TOKENS);
  defineTheme('dark', UI_DARK_TOKENS);
}

/** 显式将 @kuaw/ui 语义令牌注入内置主题或自定义主题 */
export function registerUiThemes(extra?: Record<string, { dark?: boolean; tokens?: Theme }>): void {
  tokensReady = true;
  defineTheme('light', UI_LIGHT_TOKENS);
  defineTheme('dark', UI_DARK_TOKENS);
  if (extra) {
    for (const [name, cfg] of Object.entries(extra)) {
      defineTheme(name, { ...(cfg.dark ? UI_DARK_TOKENS : UI_LIGHT_TOKENS), ...cfg.tokens });
    }
  }
}

/** 一排里按比例分宽度，n 是千分之几。内核的 grow 只有“长不长”，不认倍数：写 flexGrow: 800 和 1 一样，进度条会永远停在一半。
 *  所以给一个远超实际的宽度，让几块按宽度的比例一起缩 */
export const shareOf = (n: number): { flexGrow: number; width: number } => ({ flexGrow: 1, width: n * 10 });

export interface SizeMetric {
  readonly h: number;
  readonly px: number;
  readonly font: number;
  readonly icon: number;
  readonly gap: number;
  readonly radius: number;
}

export const SIZE_METRICS: Record<UiSize, SizeMetric> = {
  xs: { h: 22, px: 6, font: 11, icon: 12, gap: 4, radius: 4 },
  sm: { h: 26, px: 8, font: 12, icon: 13, gap: 5, radius: 5 },
  md: { h: 30, px: 10, font: 13, icon: 14, gap: 6, radius: 6 },
  lg: { h: 36, px: 14, font: 14, icon: 16, gap: 8, radius: 7 },
};

export interface UiThemeOverrides {
  readonly light?: Theme;
  readonly dark?: Theme;
}

export interface UiConfigContext {
  readonly size: ComputedRef<UiSize>;
  readonly compact: ComputedRef<boolean>;
}

const UI_CONFIG_KEY: InjectionKey<UiConfigContext> = /* @__PURE__ */ Symbol('kuaw-ui-config');

const DEFAULT_UI_CONFIG: UiConfigContext = {
  size: /* @__PURE__ */ computed(() => 'md'),
  compact: /* @__PURE__ */ computed(() => false),
};

/** 读取上层 <UiConfigProvider> 注入的默认尺寸与紧凑度配置 */
export function useUiConfig(): UiConfigContext {
  return inject(UI_CONFIG_KEY, DEFAULT_UI_CONFIG);
}

/** 作用域级 UI 配置提供者（对标 Naive UI NConfigProvider / fuckmp-ui ConfigProvider） */
export const UiConfigProvider = /* @__PURE__ */ defineComponent({
  name: 'UiConfigProvider',
  props: {
    size: { type: String as PropType<UiSize>, default: 'md' },
    compact: { type: Boolean, default: false },
    themeOverrides: { type: Object as PropType<UiThemeOverrides>, default: undefined },
  },
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { slots }) {
    ensureUiTokens();
    watchEffect(() => {
      if (p.themeOverrides?.light) defineTheme('light', { ...UI_LIGHT_TOKENS, ...p.themeOverrides.light });
      if (p.themeOverrides?.dark) defineTheme('dark', { ...UI_DARK_TOKENS, ...p.themeOverrides.dark });
    });
    provide(UI_CONFIG_KEY, {
      size: computed(() => p.size),
      compact: computed(() => p.compact),
    });
    return () => slots.default?.() ?? null;
  },
});

export function toneSurfaceClass(tone: UiTone): string {
  ensureUiTokens();
  switch (tone) {
    case 'accent':
      return 'bg-select border-accent text-accent';
    case 'success':
      return 'bg-successBg border-successLine text-success';
    case 'warning':
      return 'bg-warningBg border-warningLine text-warning';
    case 'danger':
      return 'bg-dangerBg border-dangerLine text-danger';
    case 'info':
      return 'bg-infoBg border-infoLine text-info';
    default:
      return 'bg-control border-line text-text';
  }
}

export function toneDotClass(tone: UiTone): string {
  ensureUiTokens();
  switch (tone) {
    case 'accent':
      return 'bg-accent';
    case 'success':
      return 'bg-success';
    case 'warning':
      return 'bg-warning';
    case 'danger':
      return 'bg-danger';
    case 'info':
      return 'bg-info';
    default:
      return 'bg-muted';
  }
}
