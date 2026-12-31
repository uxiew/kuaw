// <Transition> / <KuawTransition> 和 useAnimate。建在 Vue 官方的 BaseTransition 上：什么时候进、什么时候退、先后顺序、
// v-if / v-show / KeepAlive 怎么配合都由它管，这里只负责把"从哪到哪"翻译成一条 OP_ANIM，播完再告诉它。
import { BaseTransition, defineComponent, h, type PropType, type SlotsType } from '@vue/runtime-core';
import {
  animateNode, batch, bgOf, cancelAnimation, ease, getMotionProfile, measureNode, onAnimDone, type AnimSpec, type AnimValues, type Easing, type NodeRect,
} from '@kuaw/runtime';
import type { NodeHandle } from './primitives.ts';
import type { HostNode } from './renderer.ts';

export type TransitionPreset =
  | 'fade'
  | 'scale'
  | 'pop'
  | 'slide-up'
  | 'slide-down'
  | 'slide-left'
  | 'slide-right'
  | 'drawer-right'
  | 'drawer-left'
  | 'drawer-bottom'
  | 'collapse';
/** 进场从这里开始，退场到这里结束。slide-* 说的是进场时往哪个方向走，drawer-* 对应边缘侧滑抽屉 */
const PRESETS: Record<TransitionPreset, AnimValues> = {
  fade: { opacity: 0 },
  scale: { opacity: 0, scale: 0.96 },
  pop: { opacity: 0, scale: 0.96, y: -8 },
  'slide-up': { opacity: 0, y: 12 },
  'slide-down': { opacity: 0, y: -12 },
  'slide-left': { opacity: 0, x: 24 },
  'slide-right': { opacity: 0, x: -24 },
  'drawer-right': { opacity: 0, x: 96 },
  'drawer-left': { opacity: 0, x: -96 },
  'drawer-bottom': { opacity: 0, y: 72 },
  collapse: { opacity: 0, height: 0 },
};
const REST = { opacity: 1, x: 0, y: 0, scale: 1, rotate: 0 } as const;
const SIZES = ['width', 'height'] as const;
const NUMERIC = ['opacity', 'x', 'y', 'scale', 'rotate', ...SIZES] as const;

/** JS 这边记的一份账：这个节点正从哪到哪、什么时候开始的 */
export interface Motion { from: AnimValues; to: AnimValues; at: number; ms: number; delay: number; easing: Easing }
/** 估算此刻走到哪了。准确值在 C 端；只有 v-if 重新打开、Vue 换了一个新节点时才用它，差不到一帧 */
function estimate(m: Motion): AnimValues {
  const t = (kuaw.now() - m.at) / 1e6 - m.delay, u = ease(m.easing, m.ms > 0 ? t / m.ms : 1), out: AnimValues = {};
  for (const k of NUMERIC) { const a = m.from[k], b = m.to[k]; if (a !== undefined && b !== undefined) out[k] = a + (b - a) * u; }
  return out;
}

function play(el: HostNode, spec: AnimSpec, done: (finished: boolean) => void) {
  const was = el.motion && estimate(el.motion), from: AnimValues = { ...spec.from };
  for (const k of NUMERIC) if (spec.to?.[k] !== undefined && (from[k] === undefined || spec.fromCurrent)) from[k] = was?.[k] ?? from[k] ?? (k in REST ? REST[k as keyof typeof REST] : el.size?.[k as 'width']);
  const seq = animateNode(el.id, spec);
  const mine: Motion = (el.motion = { from, to: spec.to ?? {}, at: kuaw.now(), ms: spec.duration ?? 160, delay: spec.delay ?? 0, easing: spec.easing ?? 'ease-out' });
  onAnimDone(seq, ok => { if (ok && !spec.hold && el.motion === mine) el.motion = undefined; done(ok); });
  return mine;
}

/** 补全没写的起止值再播。done 的参数：true = 播完了，false = 被打断或者节点没了 */
function run(el: HostNode, spec: AnimSpec, done: (finished: boolean) => void) {
  const from: AnimValues = { ...spec.from }, to: AnimValues = { ...spec.to }, idle = !el.motion;
  for (const k of Object.keys(REST) as (keyof typeof REST)[]) {
    if (from[k] === undefined && to[k] === undefined) continue;
    to[k] ??= REST[k];
    if (idle) from[k] ??= REST[k];
  }
  if (from.backgroundColor !== undefined) to.backgroundColor ??= bgOf(el.sid);
  const grow = SIZES.filter(k => from[k] !== undefined && to[k] === undefined), sized = SIZES.some(k => to[k] !== undefined);
  if (sized && idle && !el.size) { // 顺手记下原来多大，中途反向时要回到这个尺寸
    batch.settle();
    void measureNode(el.id).then(r => { if (r) { el.size ??= r; for (const k of SIZES) if (el.motion && to[k] !== undefined) el.motion.from[k] ??= r[k]; } });
  }
  if (!grow.length) { play(el, { ...spec, from, to }, done); return; }
  // 展开到自然大小：多大只有排过版才知道。同一帧里先量、再按起点定住，量完再从起点放开，中间不会闪出完整的样子
  batch.settle();
  const size: Promise<Pick<NodeRect, 'width' | 'height'> | null> = idle || !el.size ? measureNode(el.id) : Promise.resolve(el.size);
  const hold = idle ? play(el, { from, to: { ...to, ...from }, duration: 0, hold: true }, () => {}) : el.motion;
  void size.then(r => {
    if (el.motion !== hold || !el.id) return; // 等结果的工夫又被别的动画接管，或者节点已经没了
    if (!r) { cancelAnimation(el.id); el.motion = undefined; done(true); return; } // 还没排过版（窗口第一帧），量不出来，直接显示
    el.size = r;
    for (const k of grow) to[k] = r[k];
    play(el, { ...spec, from, to, fromCurrent: true }, done);
  });
}

type Hook = ((el: NodeHandle) => void) | ((el: NodeHandle) => void)[];
const call = (hook: Hook | undefined, el: HostNode) => { if (Array.isArray(hook)) for (const f of hook) f(el); else hook?.(el); };
const hookProp = { type: [Function, Array] as unknown as PropType<Hook>, default: undefined };

export interface KuawTransitionProps {
  /** 默认 'fade' */
  preset?: TransitionPreset;
  /** 毫秒，默认 160；0 = 不要动画。进、退可以分开写 */
  duration?: number | { enter: number; leave: number };
  delay?: number;
  /** 默认 'ease-out' */
  easing?: Easing;
  /** 自己定起止值，写了就不用 preset。没写的属性按原样算；height、width 没写终点就展开到自然大小 */
  enterFrom?: AnimValues;
  enterTo?: AnimValues;
  leaveFrom?: AnimValues;
  /** 默认和 enterFrom 一样，也就是原路退回去 */
  leaveTo?: AnimValues;
  /** 第一次渲染就在的内容也播进场 */
  appear?: boolean;
  mode?: 'in-out' | 'out-in' | 'default';
  /** 编译器给 v-show 用的，不用手写 */
  persisted?: boolean;
  /** 浏览器版 Vue 用它拼 CSS 类名。这里没有 CSS 类，写了不起作用，用 preset */
  name?: string;
  onBeforeEnter?: Hook;
  onAfterEnter?: Hook;
  onEnterCancelled?: Hook;
  onBeforeLeave?: Hook;
  onAfterLeave?: Hook;
  onLeaveCancelled?: Hook;
}

let warned = false;
export const KuawTransition = defineComponent({
  name: 'Transition',
  inheritAttrs: false,
  props: {
    preset: { type: String as PropType<TransitionPreset>, default: 'fade' },
    duration: { type: [Number, Object] as PropType<number | { enter: number; leave: number }>, default: 160 },
    delay: { type: Number, default: 0 },
    easing: { type: String as PropType<Easing>, default: 'ease-out' },
    enterFrom: { type: Object as PropType<AnimValues>, default: undefined },
    enterTo: { type: Object as PropType<AnimValues>, default: undefined },
    leaveFrom: { type: Object as PropType<AnimValues>, default: undefined },
    leaveTo: { type: Object as PropType<AnimValues>, default: undefined },
    appear: { type: Boolean, default: false },
    mode: { type: String as PropType<'in-out' | 'out-in' | 'default'>, default: undefined },
    persisted: { type: Boolean, default: false },
    name: { type: String, default: undefined },
    onBeforeEnter: hookProp, onAfterEnter: hookProp, onEnterCancelled: hookProp,
    onBeforeLeave: hookProp, onAfterLeave: hookProp, onLeaveCancelled: hookProp,
  },
  slots: Object as SlotsType<{ default: Record<string, never> }>,
  setup(p, { slots, attrs }) {
    const odd = [...(p.name ? ['name'] : []), ...Object.keys(attrs)];
    if (odd.length && !warned) { // 从网页搬来的写法类型上查不出错，不说一声的话只会看到动画没反应
      warned = true;
      console.warn(`[kuaw] <Transition> 的 ${odd.join('、')} 在这里不起作用：没有 CSS 类，也不能自己逐帧画。换成 preset="fade" 这样的预设，或者用 enterFrom / leaveTo 写起止值`);
    }
    const away = (): AnimValues => p.enterFrom ?? PRESETS[p.preset] ?? PRESETS.fade;
    const timing = (way: 'enter' | 'leave') => {
      const prof = getMotionProfile();
      const base = typeof p.duration === 'object' ? p.duration[way] : p.duration;
      if (prof === 'off') return { duration: 0, delay: 0, easing: 'linear' as Easing };
      if (prof === 'natural') {
        const useSpring = p.easing === 'ease-out' && (
          p.preset === 'scale' || p.preset === 'pop' ||
          p.preset === 'slide-up' || p.preset === 'slide-down' ||
          p.preset === 'drawer-right' || p.preset === 'drawer-left' || p.preset === 'drawer-bottom'
        );
        return { duration: Math.round(base * 1.45), delay: p.delay, easing: (useSpring ? 'spring' : p.easing) as Easing };
      }
      return { duration: base, delay: p.delay, easing: p.easing };
    };
    // 退到一半又用 v-if 打开：Vue 会把旧节点直接删掉、换一个新的。把旧节点走到哪了递给新的，接着走才不会闪
    let left: AnimValues | null = null, take: AnimValues | null = null;
    const hooks = {
      onBeforeEnter(el: HostNode) { take = left; left = null; call(p.onBeforeEnter, el); },
      onEnter(el: HostNode, done: () => void) {
        const mid = take;
        take = null;
        const t = timing('enter');
        if (!el.id || !(t.duration > 0)) return done();
        const from = { ...away() };
        if (mid && !el.motion) for (const k of NUMERIC) if (mid[k] !== undefined && (from[k] !== undefined || p.enterTo?.[k] !== undefined)) from[k] = mid[k];
        run(el, { ...t, from, to: p.enterTo, fromCurrent: !!el.motion }, ok => { if (ok) done(); });
      },
      onLeave(el: HostNode, done: () => void) {
        const t = timing('leave');
        if (!el.id || !(t.duration > 0)) return done();
        run(el, { ...t, from: p.leaveFrom, to: p.leaveTo ?? away(), fromCurrent: true, hold: true, inert: true }, ok => {
          if (ok) return done();
          left = el.motion ? estimate(el.motion) : null;
          void Promise.resolve().then(() => { left = null; }); // 只留给这一轮更新里紧接着进来的那个
        });
      },
      onAfterEnter: (el: HostNode) => call(p.onAfterEnter, el),
      onEnterCancelled: (el: HostNode) => call(p.onEnterCancelled, el),
      onBeforeLeave: (el: HostNode) => call(p.onBeforeLeave, el),
      onAfterLeave: (el: HostNode) => call(p.onAfterLeave, el),
      onLeaveCancelled: (el: HostNode) => call(p.onLeaveCancelled, el),
    };
    return () => h(BaseTransition as any, { ...hooks, appear: p.appear, mode: p.mode, persisted: p.persisted }, slots);
  },
});
export { KuawTransition as Transition };

export type AnimateTarget = NodeHandle | { readonly value: NodeHandle | null | undefined } | null | undefined;
export interface Animate {
  /** 播一段，等它结束。true = 自然播完；false = 被新的一段换掉、被取消，或者节点没了 */
  (target: AnimateTarget, spec: AnimSpec): Promise<boolean>;
  /** 立刻停掉，回到样式本来的样子 */
  cancel(target: AnimateTarget): void;
}
const hostOf = (t: AnimateTarget): HostNode | null => {
  const v = t && 'value' in t ? t.value : t, el = (v as { $el?: HostNode } | null | undefined)?.$el ?? v;
  return el && (el as HostNode).id ? el as HostNode : null;
};
/** 对任意节点播一次性的动画：提交失败时抖一下、收到新数据时闪一下底色……默认播完回到原样，要停在终点加 hold: true */
export function useAnimate(): Animate {
  const animate = (target: AnimateTarget, spec: AnimSpec) => new Promise<boolean>(resolve => {
    const el = hostOf(target);
    if (el) run(el, spec, resolve); else resolve(false);
  });
  return Object.assign(animate, {
    cancel(target: AnimateTarget) { const el = hostOf(target); if (el) { cancelAnimation(el.id); el.motion = undefined; } },
  });
}
