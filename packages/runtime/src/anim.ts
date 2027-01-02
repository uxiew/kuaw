// 动画：业务只在开始时发一条 OP_ANIM，之后每一帧都由宿主主线程自己算，播完回一条 EV.ANIM_DONE。
// 业务线程卡住、停在断点上，动画照样播完。
import { APP_OP, batch, CMD, f, INTERACT, KANIM, KEASE, OP } from './protocol.ts';
import { colorOf, type Color } from './style.ts';

export type Easing = 'linear' | 'ease-out' | 'ease-in' | 'ease-in-out' | 'spring';
export type MotionProfile = 'snappy' | 'natural' | 'off';
export interface InteractionFeedbackOptions {
  /** 拖拽胶囊悬停张开手（grab）与按下/拖动小抓手（grabbing）等增强语义指针（默认 true） */
  cursor?: boolean;
  /** 按钮与可点击控件的默认暗浅自适应悬停/按压视觉反馈（默认 true） */
  hover?: boolean;
}

let currentMotionProfile: MotionProfile = 'snappy';
let currentInteractMask: number = INTERACT.ALL;

/** 设定 kuaw 默认交互反馈体验（默认开启，用户可按需一键关闭） */
export function setInteractionFeedback(enabled: boolean | InteractionFeedbackOptions): void {
  const mask = typeof enabled === 'boolean'
    ? (enabled ? INTERACT.ALL : 0)
    : ((enabled.cursor !== false ? INTERACT.CURSOR : 0) | (enabled.hover !== false ? INTERACT.HOVER : 0));
  currentInteractMask = mask;
  batch.words(OP.CMD, [0xffffffff, CMD.APP, APP_OP.INTERACT, mask, '']);
}
export function getInteractionFeedback(): { enabled: boolean; cursor: boolean; hover: boolean; mask: number } {
  return {
    enabled: currentInteractMask !== 0,
    cursor: (currentInteractMask & INTERACT.CURSOR) !== 0,
    hover: (currentInteractMask & INTERACT.HOVER) !== 0,
    mask: currentInteractMask,
  };
}

/** 设定全局动效风格档位（对标 Rex / Nex AnimationStyle：'snappy' = 1.0x 干脆 | 'natural' = 1.45x 弹性 | 'off' = 0ms 零延迟） */
export function setMotionProfile(profile: MotionProfile): void {
  if (profile === 'snappy' || profile === 'natural' || profile === 'off') {
    currentMotionProfile = profile;
    const transMs = profile === 'off' ? 0 : profile === 'natural' ? 175 : 120;
    batch.words(OP.CMD, [0xffffffff, CMD.APP, APP_OP.MOTION, transMs, '']);
  }
}
export function getMotionProfile(): MotionProfile {
  return currentMotionProfile;
}
export function resolveMotionTiming(baseDuration = 160, preferSpring = false): { duration: number; easing: Easing } {
  if (currentMotionProfile === 'off') return { duration: 0, easing: 'linear' };
  if (currentMotionProfile === 'natural') {
    return { duration: Math.round(baseDuration * 1.45), easing: preferSpring ? 'spring' : 'ease-in-out' };
  }
  return { duration: baseDuration, easing: preferSpring ? 'spring' : 'ease-out' };
}

/** 能动的几样。x、y 是相对原位的位移，不影响别的内容；width、height 会真的改尺寸，旁边的内容跟着让位 */
export interface AnimValues {
  opacity?: number;
  x?: number;
  y?: number;
  /** 以节点中心为准等比缩放，1 是原大 */
  scale?: number;
  /** 也可以直接给 0xRRGGBBAA */
  backgroundColor?: Color | number;
  width?: number;
  height?: number;
  /** 以节点中心为准顺时针旋转角度（度），纯 C11 合成零重排 */
  rotate?: number;
}
export interface AnimSpec {
  /** 没写的从此刻的值开始。width、height、backgroundColor 只要有一样没写起点，这三样就都从此刻开始 */
  from?: AnimValues;
  /** 没写的回到原样：不透明、不位移、原大。width、height、backgroundColor 没有默认值，必须写 */
  to?: AnimValues;
  /** 毫秒，默认 160，最长 60000 */
  duration?: number;
  delay?: number;
  easing?: Easing;
  /** 全部从此刻的值开始，中途反向时用。此刻没在动的那几样还是用 from */
  fromCurrent?: boolean;
  /** 播完停在终点。不写就回到样式本来的样子 */
  hold?: boolean;
  /** 从现在起就当它已经不在了：点击穿过去，读屏和 Tab 都跳过。退场动画用 */
  inert?: boolean;
  /** 系统开了"减弱动态效果"也照播 */
  force?: boolean;
  /** 在 C11 VSync 主线程无限循环播放（零 JS 线程唤醒，例如 <Spinner> 旋转与 <Skeleton> 呼吸） */
  loop?: boolean;
  /** 循环播放时奇偶周期首尾往返（ping-pong），开启时自动激活 loop */
  alternate?: boolean;
}

const EASE: Record<Easing, number> = { linear: KEASE.LINEAR, 'ease-out': KEASE.EASE_OUT, 'ease-in': KEASE.EASE_IN, 'ease-in-out': KEASE.EASE_IN_OUT, spring: KEASE.SPRING };
/** 通道，顺序就是协议里从低位到高位的顺序。rest：不动时的值 */
const CHANNELS: readonly { key: keyof AnimValues; bit: number; rest?: number; lo?: number; hi?: number }[] = [
  { key: 'opacity', bit: KANIM.OPACITY, rest: 1, lo: 0, hi: 1 },
  { key: 'x', bit: KANIM.TX, rest: 0, lo: -1e5, hi: 1e5 },
  { key: 'y', bit: KANIM.TY, rest: 0, lo: -1e5, hi: 1e5 },
  { key: 'scale', bit: KANIM.SCALE, rest: 1, lo: 0, hi: 100 },
  { key: 'backgroundColor', bit: KANIM.BG },
  { key: 'width', bit: KANIM.W, lo: 0, hi: 1e6 },
  { key: 'height', bit: KANIM.H, lo: 0, hi: 1e6 },
  { key: 'rotate', bit: KANIM.ROTATE, rest: 0, lo: -36000, hi: 36000 },
];

/** 缓动曲线，和 native/core/anim.c 的 core_ease 一样，要一起改。只在换了节点、没法从 C 端接着走时用来估算走到哪了 */
export function ease(kind: Easing, u: number): number {
  if (!(u > 0)) return 0;
  if (u >= 1) return 1;
  switch (kind) {
    case 'ease-out': return 1 - (1 - u) ** 3;
    case 'ease-in': return u ** 3;
    case 'ease-in-out': return u < 0.5 ? 4 * u ** 3 : 1 - 4 * (1 - u) ** 3;
    case 'spring': { const zw = 0.82 * 7.93, wd = 7.93 * 0.57236; return 1 - Math.exp(-zw * u) * (Math.cos(wd * u) + zw / wd * Math.sin(wd * u)); }
    default: return u;
  }
}

let nextSeq = 1;
const running = new Map<number, number>(); // 节点编号 → 正在播的那一段的序号
const waiting = new Map<number, (finished: boolean) => void>();
function settle(id: number, finished: boolean) {
  const seq = running.get(id);
  if (seq === undefined) return;
  running.delete(id);
  const cb = waiting.get(seq);
  waiting.delete(seq);
  cb?.(finished);
}
const ms = (v: number | undefined, dflt: number) => Math.min(60000, Math.max(0, Math.round(v ?? dflt) || 0));

/** 让一个原生节点动起来，返回这一段的序号，配合 onAnimDone 用。同一节点上一段还没播完就被这一段换掉 */
export function animateNode(id: number, spec: AnimSpec): number {
  settle(id, false);
  const from = spec.from ?? {}, to = spec.to ?? {}, vals: number[] = [];
  let mask = 0, current = !!spec.fromCurrent;
  for (const c of CHANNELS) {
    const a = from[c.key], b = to[c.key];
    if (a === undefined && b === undefined) continue;
    if (b === undefined && c.rest === undefined) throw Error(`[kuaw] 动画的 ${c.key} 没有写终点`);
    if (a === undefined) current = true;
    if (c.key === 'backgroundColor') vals.push(a === undefined ? 0 : colorOf(a), colorOf(b!));
    else for (const v of [a, b]) {
      const n = Number(v ?? c.rest ?? 0);
      vals.push(f(Number.isFinite(n) ? Math.min(c.hi!, Math.max(c.lo!, n)) : c.rest ?? 0)); // 越界的数 C 端会拒收整帧，在这里夹住
    }
    mask |= c.bit;
  }
  const seq = nextSeq++, flags = (spec.hold ? KANIM.HOLD_END : 0) + (current ? KANIM.FROM_CUR : 0) + (spec.force ? KANIM.FORCE : 0) + (spec.inert ? KANIM.INERT : 0);
  const isLoop = !!(spec.loop || spec.alternate);
  const durVal = ms(spec.duration, 160);
  const loopBits = isLoop && durVal > 0 ? (KANIM.DLY_LOOP + (spec.alternate ? KANIM.DLY_PINGPONG : 0)) : 0;
  const dlyWord = (ms(spec.delay, 0) + loopBits) >>> 0;
  running.set(id, seq);
  batch.words(OP.ANIM, [id, seq, (durVal | EASE[spec.easing ?? 'ease-out'] << 16 | mask << 20) + flags, dlyWord, ...vals]);
  return seq;
}
/** 立刻停掉，回到样式本来的样子 */
export function cancelAnimation(id: number) {
  settle(id, false);
  batch.words(OP.ANIM, [id, 0, 0, 0]);
}
/** 这一段有了结果时回调一次：true = 自然播完；false = 被新的一段换掉、被取消，或者节点被删了 */
export function onAnimDone(seq: number, cb: (finished: boolean) => void) { waiting.set(seq, cb); }
/** 宿主发来 EV.ANIM_DONE */
export function dispatchAnimDone(id: number, seq: number) { if (running.get(id) === seq) settle(id, true); }
/** 节点删掉了，C 端不会再有通知。编号马上会被别的节点用，挂着的回调要在这里了结 */
export function dropAnimation(id: number) { if (running.size) settle(id, false); }
