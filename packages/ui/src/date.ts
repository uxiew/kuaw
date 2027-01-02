// <Calendar> 和 <DatePicker>。日期一律是 "2026-12-28" 这样的字符串，空串 = 没选：
// Date 对象带着时区，存成 UTC 再读回来可能差一天。字符串没有这个问题，还能直接比大小、直接存。
import { computed, defineComponent, h, shallowRef, watch, type PropType } from '@vue/runtime-core';
import type { StyleProps } from '@kuaw/runtime';
import { Popover, useHotkey, type ClickEvent } from '@kuaw/vue';
import { UiIcon } from './icons.ts';
import { ensureUiTokens } from './tokens.ts';

/** 界面上的字。引擎里没有 Intl，换语言要自己给 */
export interface DateLabels {
  /** 一月到十二月 */
  months: readonly string[];
  /** 从星期日开始的七个 */
  weekdays: readonly string[];
  /** 日历顶上那行，month 是 1～12 */
  title: (year: number, month: number) => string;
  /** 只显示到年 */
  year: (year: number) => string;
  /** 读屏念的完整日期，weekday 是上面 weekdays 里的字 */
  full: (year: number, month: number, day: number, weekday: string) => string;
  today: string;
  clear: string;
  prev: string;
  next: string;
  selected: string;
  placeholder: string;
}
const ZH: DateLabels = {
  months: ['1 月', '2 月', '3 月', '4 月', '5 月', '6 月', '7 月', '8 月', '9 月', '10 月', '11 月', '12 月'],
  weekdays: ['日', '一', '二', '三', '四', '五', '六'],
  title: (y, m) => `${y} 年 ${m} 月`, year: y => `${y} 年`, full: (y, m, d, w) => `${y} 年 ${m} 月 ${d} 日 星期${w}`,
  today: '今天', clear: '清除', prev: '往前', next: '往后', selected: '已选', placeholder: '选择日期',
};

// 内部一律用"从 1970-01-01 数起的第几天"来算，全程 UTC，碰不到夏令时少一小时那种事
const DAY = 864e5;
const toDay = (y: number, m: number, d: number) => Date.UTC(y, m, d) / DAY; // m 从 0 数，超出 0～11 会自己进位
const ymd = (n: number) => { const t = new Date(n * DAY); return { y: t.getUTCFullYear(), m: t.getUTCMonth(), d: t.getUTCDate(), w: t.getUTCDay() }; };
const text = (n: number) => new Date(n * DAY).toISOString().slice(0, 10);
/** 不是真日期（2026-02-30）就返回 null */
const parse = (s: string | undefined) => {
  const m = /^(\d{4})-(\d\d)-(\d\d)$/.exec(s ?? '');
  if (!m) return null;
  const n = toDay(+m[1]!, +m[2]! - 1, +m[3]!);
  return text(n) === s ? n : null;
};
const now = () => { const t = new Date(); return toDay(t.getFullYear(), t.getMonth(), t.getDate()); };
/** 往后几个月，日子尽量不变：1 月 31 日往后一个月是 2 月 28 或 29 日 */
const addMonths = (n: number, by: number) => { const { y, m, d } = ymd(n); return toDay(y, m + by, Math.min(d, ymd(toDay(y, m + by + 1, 0)).d)); };
const LO = toDay(1000, 0, 1), HI = toDay(9999, 11, 31);

const limits = {
  /** 最早、最晚能选哪天，含当天 */
  min: { type: String, default: undefined },
  max: { type: String, default: undefined },
  /** 额外不让选的，比如周末 */
  disabledDate: { type: Function as PropType<(date: string) => boolean>, default: undefined },
  /** 一周从星期几开始：0 = 星期日，1 = 星期一（默认） */
  weekStart: { type: Number, default: 1 },
  labels: { type: Object as PropType<Partial<DateLabels>>, default: undefined },
};

/** 直接铺在页面上的日历 */
export const Calendar = /* @__PURE__ */ defineComponent({
  name: 'Calendar',
  props: {
    modelValue: { type: String, default: '' },
    ...limits,
    /** 接方向键、PageUp / PageDown 翻月、回车选中。整个窗口里的方向键都会归它，所以只在弹层里默认打开 */
    keyboard: { type: Boolean, default: false },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: { 'update:modelValue': (_v: string) => true, change: (_v: string) => true },
  setup(p, { emit }) {
    ensureUiTokens();
    const view = shallowRef<'day' | 'month' | 'year'>('day'), keyed = shallowRef(false); // keyed：用过键盘了，才画出光标在哪
    const lo = computed(() => parse(p.min) ?? LO), hi = computed(() => parse(p.max) ?? HI), words = computed(() => ({ ...ZH, ...p.labels }));
    const clamp = (n: number) => Math.min(hi.value, Math.max(lo.value, n));
    const cur = shallowRef(clamp(parse(p.modelValue) ?? now()));
    watch(() => p.modelValue, v => { const n = parse(v); if (n !== null) cur.value = clamp(n); });
    const off = (n: number) => n < lo.value || n > hi.value || (p.disabledDate?.(text(n)) ?? false);
    const pick = (n: number) => {
      if (off(n)) return;
      cur.value = n;
      emit('update:modelValue', text(n));
      emit('change', text(n));
    };
    /** 按现在看的是日、月还是年，挪 by 格 */
    const step = (by: number) => { cur.value = clamp(view.value === 'day' ? cur.value + by : addMonths(cur.value, view.value === 'month' ? by : by * 12)); };
    const page = (by: number) => { cur.value = clamp(addMonths(cur.value, by * (view.value === 'day' ? 1 : view.value === 'month' ? 12 : 144))); };
    const enter = () => { if (view.value === 'day') pick(cur.value); else view.value = view.value === 'year' ? 'month' : 'day'; };
    const key = (k: string, run: () => void) => useHotkey(k, e => { e.stopPropagation(); keyed.value = true; run(); }, { enabled: () => p.keyboard });
    key('ArrowLeft', () => step(-1)); key('ArrowRight', () => step(1));
    key('ArrowUp', () => step(view.value === 'day' ? -7 : -3)); key('ArrowDown', () => step(view.value === 'day' ? 7 : 3));
    key('PageUp', () => page(-1)); key('PageDown', () => page(1)); key('Enter', enter);

    const cell = (id: string, label: string, name: string, w: number, o: { sel: boolean; at: boolean; dim?: boolean; off: boolean; mark?: boolean }, run: () => void) =>
      h('view', {
        key: id, role: o.off ? 'text' : 'button', ariaLabel: name,
        class: `row items-center justify-center h-30 rounded-5 border-1 ${o.sel ? 'bg-accent' : ''} ${o.at && keyed.value ? 'border-accent' : 'border-transparent'}`,
        style: { width: w }, hoverClass: o.off || o.sel ? undefined : 'bg-control',
        onClick: o.off ? undefined : (e: ClickEvent) => { e.stopPropagation(); keyed.value = false; run(); },
      }, [h('text', { class: `text-12 ${o.sel ? 'text-accentFg' : o.off ? 'text-line' : o.dim ? 'text-muted' : o.mark ? 'bold text-accent' : 'text-text'}` }, label)]);

    const days = () => {
      const { y, m } = ymd(cur.value), first = toDay(y, m, 1), start = first - ((ymd(first).w - p.weekStart + 7) % 7), sel = parse(p.modelValue), today = now(), t = words.value;
      const rows = [h('view', { key: 'week', class: 'row', ariaHidden: true }, Array.from({ length: 7 }, (_, i) => h('view', { key: i, class: 'row items-center justify-center w-32 h-24' }, [h('text', { class: 'text-11 text-muted' }, t.weekdays[(p.weekStart + i) % 7])])))];
      for (let r = 0; r < 6; r++) rows.push(h('view', { key: r, class: 'row' }, Array.from({ length: 7 }, (_, i) => { // 固定六行：翻月时高度不变，按钮不会从鼠标底下跑掉
        const n = start + r * 7 + i, c = ymd(n), name = [t.full(c.y, c.m + 1, c.d, t.weekdays[c.w]!), n === today ? t.today : '', n === sel ? t.selected : ''].filter(Boolean).join('，');
        return cell(String(n), String(c.d), name, 32, { sel: n === sel, at: n === cur.value, dim: c.m !== m, off: off(n), mark: n === today }, () => pick(n));
      })));
      return rows;
    };
    const grid = (cells: ReturnType<typeof cell>[]) => Array.from({ length: 4 }, (_, r) => h('view', { key: r, class: 'row gap-4 py-4' }, cells.slice(r * 3, r * 3 + 3)));
    const months = () => {
      const { y, m } = ymd(cur.value), s = parse(p.modelValue), sel = s === null ? null : ymd(s);
      return grid(words.value.months.map((label, i) => cell(`m${i}`, label, words.value.title(y, i + 1), 72, { sel: sel?.y === y && sel.m === i, at: i === m, off: toDay(y, i + 1, 0) < lo.value || toDay(y, i, 1) > hi.value }, () => { cur.value = clamp(addMonths(cur.value, i - m)); view.value = 'day'; })));
    };
    const yearBase = () => { const { y } = ymd(cur.value); return y - (y % 12); };
    const years = () => {
      const { y } = ymd(cur.value), s = parse(p.modelValue), base = yearBase();
      return grid(Array.from({ length: 12 }, (_, i) => { const v = base + i; return cell(`y${v}`, String(v), words.value.year(v), 72, { sel: s !== null && ymd(s).y === v, at: v === y, off: toDay(v, 11, 31) < lo.value || toDay(v, 0, 1) > hi.value }, () => { cur.value = clamp(addMonths(cur.value, (v - y) * 12)); view.value = 'month'; }); }));
    };
    const arrow = (icon: 'chevronLeft' | 'chevronRight', name: string, by: number) => h('view', { role: 'button', ariaLabel: name, class: 'row items-center justify-center w-28 h-28 rounded-5', hoverClass: 'bg-control', onClick: (e: ClickEvent) => { e.stopPropagation(); page(by); } }, [h(UiIcon, { name: icon, size: 14, class: 'text-muted' })]);

    return () => {
      const { y, m } = ymd(cur.value), t = words.value, v = view.value, title = v === 'day' ? t.title(y, m + 1) : v === 'month' ? t.year(y) : `${yearBase()} – ${yearBase() + 11}`;
      return h('view', { class: ['col', p.class], style: { width: 224, ...p.style } }, [
        h('view', { class: 'row items-center justify-between h-30' }, [
          arrow('chevronLeft', t.prev, -1),
          h('view', { role: v === 'year' ? 'text' : 'button', ariaLabel: title, class: 'row items-center px-8 h-26 rounded-5', hoverClass: v === 'year' ? undefined : 'bg-control', onClick: v === 'year' ? undefined : (e: ClickEvent) => { e.stopPropagation(); view.value = v === 'day' ? 'month' : 'year'; } }, [h('text', { class: 'text-13 bold text-text' }, title)]),
          arrow('chevronRight', t.next, 1),
        ]),
        ...(v === 'day' ? days() : v === 'month' ? months() : years()),
      ]);
    };
  },
});

/** 点开选日期的输入框 */
export const DatePicker = /* @__PURE__ */ defineComponent({
  name: 'DatePicker',
  props: {
    modelValue: { type: String, default: '' },
    ...limits,
    placeholder: { type: String, default: undefined },
    /** 框里显示成什么样，默认就是 2026-12-28 */
    format: { type: Function as PropType<(date: string) => string>, default: undefined },
    /** 能不能清空 */
    clearable: { type: Boolean, default: true },
    disabled: { type: Boolean, default: false },
    ariaLabel: { type: String, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: { 'update:modelValue': (_v: string) => true, change: (_v: string) => true },
  setup(p, { emit }) {
    ensureUiTokens();
    const open = shallowRef(false), t = computed(() => ({ ...ZH, ...p.labels }));
    const set = (v: string) => { open.value = false; if (v === p.modelValue) return; emit('update:modelValue', v); emit('change', v); };
    const link = (label: string, run: (() => void) | undefined) => h('view', { role: run ? 'button' : 'text', ariaLabel: label, class: 'row items-center px-8 h-24 rounded-4', hoverClass: run ? 'bg-control' : undefined, onClick: run && ((e: ClickEvent) => { e.stopPropagation(); run(); }) }, [h('text', { class: `text-12 ${run ? 'text-accent' : 'text-muted'}` }, label)]);
    return () => {
      const valid = parse(p.modelValue) !== null, today = text(now()), shown = valid ? (p.format?.(p.modelValue) ?? p.modelValue) : (p.placeholder ?? t.value.placeholder);
      const todayOk = !((p.min && today < p.min) || (p.max && today > p.max) || p.disabledDate?.(today));
      return h(Popover, { open: open.value, 'onUpdate:open': (v: boolean) => { open.value = v && !p.disabled; }, popupClass: 'col gap-6 p-8 rounded-7 border-1 border-line bg-panel', class: ['row items-start', p.class ?? 'w-150'] }, { // 横排里父框会把它拉高，框本身要保持 30
        trigger: ({ toggle }: { toggle: () => void }) => h('view', {
          role: 'button', ariaLabel: [p.ariaLabel, shown].filter(Boolean).join('，'),
          class: 'row items-center justify-between gap-6 px-10 h-30 rounded-6 bg-control border-1 border-line grow', hoverClass: p.disabled ? undefined : 'bg-panel border-accent',
          onClick: p.disabled ? undefined : toggle,
        }, [h('text', { class: `text-12 ${valid && !p.disabled ? 'text-text' : 'text-muted'} ellipsis grow` }, shown), h(UiIcon, { name: 'calendar', size: 13, class: 'text-muted' })]),
        default: () => [
          h(Calendar, { modelValue: p.modelValue, min: p.min, max: p.max, disabledDate: p.disabledDate, weekStart: p.weekStart, labels: p.labels, keyboard: true, 'onUpdate:modelValue': set }),
          h('view', { class: 'row items-center justify-between' }, [link(t.value.today, todayOk ? () => set(today) : undefined), p.clearable && valid ? link(t.value.clear, () => set('')) : null]),
        ],
      });
    };
  },
});
