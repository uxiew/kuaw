// 零 C 内核体积膨胀的跨平台硬件矢量微图表包（@kuaw/charts）：
// 直接将时序序列经 LTTB（Largest-Triangle-Three-Buckets）保峰降采样后编译为 <Svg>（K_SVG）三次贝塞尔与几何指令流，
// 由 CoreGraphics / Direct2D / Cairo / Skia 原生矢量管线光栅化，天然继承 text-* 主题色零延迟热切。
import { h, type FunctionalComponent } from '@vue/runtime-core';
import type { StyleProps } from '@kuaw/runtime';
import { Svg } from '@kuaw/vue';

/**
 * LTTB（Largest-Triangle-Three-Buckets）时序保峰降采样：
 * 在将万级采样点压缩至数十个绘制控制点的同时，精准保留极值尖峰与阶跃拐点。
 */
export function lttbDownsample(data: readonly number[], threshold: number): number[] {
  const clean: number[] = [];
  for (let i = 0; i < data.length; i++) {
    const v = data[i]!;
    if (Number.isFinite(v)) clean.push(v);
  }
  const n = clean.length;
  const target = Math.floor(threshold);
  if (target < 3 || n <= target) return clean;

  const out: number[] = [clean[0]!];
  const every = (n - 2) / (target - 2);
  let a = 0;

  for (let i = 0; i < target - 2; i++) {
    const avgStart = Math.floor((i + 1) * every) + 1;
    const avgEnd = Math.min(Math.floor((i + 2) * every) + 1, n);
    let avgX = 0, avgY = 0;
    const avgLen = Math.max(1, avgEnd - avgStart);
    for (let j = avgStart; j < avgEnd; j++) {
      avgX += j;
      avgY += clean[j]!;
    }
    avgX /= avgLen;
    avgY /= avgLen;

    const rangeStart = Math.floor(i * every) + 1;
    const rangeEnd = Math.min(avgStart, n - 1);
    const ax = a, ay = clean[a]!;
    let maxArea = -1, bestIdx = rangeStart;
    for (let j = rangeStart; j < rangeEnd; j++) {
      const area = Math.abs((ax - avgX) * (clean[j]! - ay) - (ax - j) * (avgY - ay));
      if (area > maxArea) {
        maxArea = area;
        bestIdx = j;
      }
    }
    out.push(clean[bestIdx]!);
    a = bestIdx;
  }
  out.push(clean[n - 1]!);
  return out;
}

const fmt = (v: number): string => {
  const r = Math.round(v * 100) / 100;
  return Number.isInteger(r) ? String(r) : r.toFixed(2).replace(/0+$/, '').replace(/\.$/, '');
};

function resolveRange(pts: readonly number[], minProp?: number, maxProp?: number): [number, number] {
  let lo = minProp !== undefined && Number.isFinite(minProp) ? minProp : Infinity;
  let hi = maxProp !== undefined && Number.isFinite(maxProp) ? maxProp : -Infinity;
  if (lo === Infinity || hi === -Infinity) {
    for (let i = 0; i < pts.length; i++) {
      const v = pts[i]!;
      if (minProp === undefined && v < lo) lo = v;
      if (maxProp === undefined && v > hi) hi = v;
    }
  }
  if (!Number.isFinite(lo)) lo = 0;
  if (!Number.isFinite(hi)) hi = 1;
  if (hi <= lo) hi = lo + 1;
  return [lo, hi];
}

/** 生成单调三次贝塞尔或折线 SVG Path（严格夹紧在 [pad, h - pad] 内，绝不发生过冲削顶） */
export function buildSparklinePath(
  pts: readonly number[],
  width: number,
  height: number,
  opts?: { smooth?: boolean; area?: boolean; pad?: number; min?: number; max?: number },
): string {
  if (!pts.length || width <= 0 || height <= 0) return '';
  const pad = opts?.pad ?? 2;
  const innerW = Math.max(1, width - pad * 2);
  const innerH = Math.max(1, height - pad * 2);
  if (pts.length === 1) {
    const midY = fmt(height * 0.5);
    return opts?.area
      ? `M${fmt(pad)} ${midY}L${fmt(width - pad)} ${midY}L${fmt(width - pad)} ${fmt(height - pad)}L${fmt(pad)} ${fmt(height - pad)}Z`
      : `M${fmt(pad)} ${midY}L${fmt(width - pad)} ${midY}`;
  }

  const [lo, hi] = resolveRange(pts, opts?.min, opts?.max);
  const span = hi - lo;
  const xs = new Array<number>(pts.length);
  const ys = new Array<number>(pts.length);
  for (let i = 0; i < pts.length; i++) {
    const norm = Math.min(1, Math.max(0, (pts[i]! - lo) / span));
    xs[i] = pad + (i / (pts.length - 1)) * innerW;
    ys[i] = pad + (1 - norm) * innerH;
  }

  let d = `M${fmt(xs[0]!)} ${fmt(ys[0]!)}`;
  if (opts?.smooth !== false && pts.length >= 3) {
    for (let i = 0; i < pts.length - 1; i++) {
      const x0 = xs[Math.max(0, i - 1)]!, y0 = ys[Math.max(0, i - 1)]!;
      const x1 = xs[i]!, y1 = ys[i]!;
      const x2 = xs[i + 1]!, y2 = ys[i + 1]!;
      const x3 = xs[Math.min(pts.length - 1, i + 2)]!, y3 = ys[Math.min(pts.length - 1, i + 2)]!;
      const c1x = x1 + (x2 - x0) / 6;
      const c1y = Math.min(height - pad, Math.max(pad, y1 + (y2 - y0) / 6));
      const c2x = x2 - (x3 - x1) / 6;
      const c2y = Math.min(height - pad, Math.max(pad, y2 - (y3 - y1) / 6));
      d += `C${fmt(c1x)} ${fmt(c1y)} ${fmt(c2x)} ${fmt(c2y)} ${fmt(x2)} ${fmt(y2)}`;
    }
  } else {
    for (let i = 1; i < pts.length; i++) d += `L${fmt(xs[i]!)} ${fmt(ys[i]!)}`;
  }

  if (opts?.area) {
    const base = fmt(height - pad);
    d += `L${fmt(xs[pts.length - 1]!)} ${base}L${fmt(xs[0]!)} ${base}Z`;
  }
  return d;
}

export interface SparklineProps {
  /** 时序数值序列（支持万级原始点输入，内置 LTTB 自动保峰降采样） */
  data: readonly number[];
  /** 图表宽度（DIP，默认 108） */
  width?: number;
  /** 图表高度（DIP，默认 20） */
  height?: number;
  /** 线条粗细（DIP，默认 1.6） */
  strokeWidth?: number;
  /** 是否使用单调平滑三次贝塞尔曲线（默认 true） */
  smooth?: boolean;
  /** 是否渲染为闭合面积填充图（默认 false） */
  area?: boolean;
  /** 最大保留采样点数（默认 48，超出自动触发 LTTB 保峰降采样） */
  maxPoints?: number;
  min?: number;
  max?: number;
  class?: any;
  style?: StyleProps;
  ariaLabel?: string;
}

export const Sparkline: FunctionalComponent<SparklineProps> = (p, { attrs }) => {
  const w = Math.max(8, Math.round(p.width ?? 108));
  const hgt = Math.max(8, Math.round(p.height ?? 20));
  const area = p.area ?? false;
  const pts = lttbDownsample(p.data, Math.max(3, p.maxPoints ?? 48));
  const d = buildSparklinePath(pts, w, hgt, {
    smooth: p.smooth ?? true,
    area,
    min: p.min,
    max: p.max,
  });
  const ariaLabel = p.ariaLabel ?? (attrs['aria-label'] as string | undefined);
  return h(Svg, {
    ...attrs,
    class: `w-${w} h-${hgt} ${(p.class as string) ?? (attrs.class as string) ?? 'text-accent'}`,
    style: p.style ?? (attrs.style as StyleProps | undefined),
    viewBox: [w, hgt],
    d,
    strokeWidth: p.strokeWidth ?? 1.6,
    fill: area,
    stroke: !area,
    ariaLabel,
    ariaHidden: !ariaLabel,
  });
};
Sparkline.props = ['data', 'width', 'height', 'strokeWidth', 'smooth', 'area', 'maxPoints', 'min', 'max', 'class', 'style', 'ariaLabel'] as any;

export interface BarChartProps {
  /** 柱状分布序列 */
  data: readonly number[];
  /** 图表宽度（DIP，默认 108） */
  width?: number;
  /** 图表高度（DIP，默认 24） */
  height?: number;
  /** 柱间距（DIP，默认 2） */
  gap?: number;
  /** 最大柱数（默认 40，超出自动经 LTTB 降采样） */
  maxBars?: number;
  min?: number;
  max?: number;
  class?: any;
  style?: StyleProps;
  ariaLabel?: string;
}

export const BarChart: FunctionalComponent<BarChartProps> = (p, { attrs }) => {
  const w = Math.max(8, Math.round(p.width ?? 108));
  const hgt = Math.max(8, Math.round(p.height ?? 24));
  const gap = p.gap ?? 2;
  const pts = lttbDownsample(p.data, Math.max(3, p.maxBars ?? 40));
  let d = '';
  if (pts.length > 0) {
    const [lo, hi] = resolveRange(pts, p.min ?? 0, p.max);
    const span = hi - lo;
    const g = Math.max(0, Math.min(gap, (w / pts.length) * 0.6));
    const barW = Math.max(1, (w - g * (pts.length - 1)) / pts.length);
    const base = hgt - 1;
    const availH = Math.max(2, hgt - 2);
    for (let i = 0; i < pts.length; i++) {
      const norm = Math.min(1, Math.max(0, (pts[i]! - lo) / span));
      const bh = Math.max(1.5, norm * availH);
      const x0 = fmt(i * (barW + g));
      const x1 = fmt(i * (barW + g) + barW);
      const y0 = fmt(base - bh);
      const yb = fmt(base);
      d += `M${x0} ${y0}L${x1} ${y0}L${x1} ${yb}L${x0} ${yb}Z`;
    }
  }
  const ariaLabel = p.ariaLabel ?? (attrs['aria-label'] as string | undefined);
  return h(Svg, {
    ...attrs,
    class: `w-${w} h-${hgt} ${(p.class as string) ?? (attrs.class as string) ?? 'text-accent'}`,
    style: p.style ?? (attrs.style as StyleProps | undefined),
    viewBox: [w, hgt],
    d,
    strokeWidth: 0,
    fill: true,
    stroke: false,
    ariaLabel,
    ariaHidden: !ariaLabel,
  });
};
BarChart.props = ['data', 'width', 'height', 'gap', 'maxBars', 'min', 'max', 'class', 'style', 'ariaLabel'] as any;
