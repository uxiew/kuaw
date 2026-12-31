// @kuaw/ui 高阶工作台数据展示、结构化详情、动态标签、代码卡片、步骤与复合交互组件族（对标 fuckmp-ui / Naive UI）：
// Tag / DynamicTags / Descriptions (+DescriptionsItem) / StatCard / CodeBlock / DataTable / Timeline / Steps / ButtonGroup / UiSelect / Popconfirm。
import {
  computed,
  defineComponent,
  h,
  inject,
  nextTick,
  onBeforeUnmount,
  ref,
  shallowRef,
  type FunctionalComponent,
  type PropType,
  type SlotsType,
  type VNode,
  type VNodeChild,
} from '@vue/runtime-core';
import {
  clipboard,
  highlightCode,
  type CodeLanguage,
  type StyleProps,
} from '@kuaw/runtime';
import {
  Input,
  KUAW_MODAL_SCOPE,
  Overlay,
  Popover,
  RichText,
  useHotkey,
  useViewport,
  VirtualTable,
  type BaseProps,
  type ClickEvent,
  type Column,
  type InputHandle,
  type NodeHandle,
  type PopoverPlacement,
  type VirtualTableHandle,
} from '@kuaw/vue';
import { Badge, Empty } from './display.ts';
import { InputGroup, UiButton } from './forms.ts';
import { UiIcon, type UiIconName } from './icons.ts';
import {
  ensureUiTokens,
  SIZE_METRICS,
  toneDotClass,
  toneSurfaceClass,
  useUiConfig,
  type UiSize,
  type UiTone,
} from './tokens.ts';

// ---------- 1. Tag & DynamicTags ----------
export interface TagProps extends BaseProps {
  label?: string;
  tone?: UiTone;
  size?: 'xs' | 'sm' | 'md';
  icon?: UiIconName;
  bordered?: boolean;
  round?: boolean;
  mono?: boolean;
  closable?: boolean;
  checkable?: boolean;
  checked?: boolean;
  disabled?: boolean;
}

export const Tag = /* @__PURE__ */ defineComponent({
  name: 'Tag',
  props: {
    label: { type: String, default: undefined },
    tone: { type: String as PropType<UiTone>, default: 'neutral' },
    size: { type: String as PropType<'xs' | 'sm' | 'md'>, default: 'sm' },
    icon: { type: String as PropType<UiIconName>, default: undefined },
    bordered: { type: Boolean, default: true },
    round: { type: Boolean, default: false },
    mono: { type: Boolean, default: false },
    closable: { type: Boolean, default: false },
    checkable: { type: Boolean, default: false },
    checked: { type: Boolean, default: false },
    disabled: { type: Boolean, default: false },
    ariaLabel: { type: String, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: ['close', 'update:checked', 'click'],
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { emit, slots }) {
    return () => {
      ensureUiTokens();
      const hgt = p.size === 'xs' ? 20 : p.size === 'md' ? 26 : 22;
      const px = p.size === 'xs' ? 6 : p.size === 'md' ? 9 : 7;
      const font = p.size === 'xs' ? 10 : p.size === 'md' ? 12 : 11;
      const rad = p.round ? Math.round(hgt / 2) : 5;
      const effectiveTone: UiTone = p.checkable ? (p.checked ? 'accent' : 'neutral') : p.tone;
      const surface = p.disabled ? 'bg-control border-line text-muted' : toneSurfaceClass(effectiveTone);
      const iconTextCls = surface.split(' ').find(c => c.startsWith('text-')) ?? 'text-text';
      const interactive = p.checkable || Boolean(p.ariaLabel);
      return h('view', {
        role: interactive ? 'button' : undefined,
        ariaLabel: p.ariaLabel ?? p.label,
        class: `row items-center gap-4 px-${px} h-${hgt} rounded-${rad} ${p.bordered ? 'border-1' : 'border-0'} ${surface} ${p.class ?? ''}`,
        style: p.style,
        hoverClass: !p.disabled && p.checkable ? 'border-accent' : undefined,
        onClick: (e: ClickEvent) => {
          if (p.disabled) return;
          if (p.checkable) emit('update:checked', !p.checked);
          emit('click', e);
        },
      }, [
        p.icon ? h(UiIcon, { name: p.icon, size: font, class: iconTextCls }) : null,
        h('text', { class: `text-${font} ${p.mono ? 'mono' : 'bold'}` }, [p.label ?? slots.default?.()]),
        p.closable && !p.disabled
          ? h('view', {
              role: 'button',
              ariaLabel: `移除 ${p.label ?? '标签'}`,
              class: 'row items-center justify-center w-14 h-14 rounded-3',
              hoverClass: 'bg-panel',
              onClick: (e: ClickEvent) => {
                e.stopPropagation();
                emit('close');
              },
            }, [h(UiIcon, { name: 'close', size: 10 })])
          : null,
      ]);
    };
  },
});

export const DynamicTags = /* @__PURE__ */ defineComponent({
  name: 'DynamicTags',
  props: {
    modelValue: { type: Array as PropType<readonly string[]>, default: () => [] },
    max: { type: Number, default: 20 },
    tone: { type: String as PropType<UiTone>, default: 'neutral' },
    addLabel: { type: String, default: '添加' },
    placeholder: { type: String, default: '输入回车…' },
    disabled: { type: Boolean, default: false },
    mono: { type: Boolean, default: false },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['update:modelValue', 'change'],
  setup(p, { emit }) {
    const editing = shallowRef(false);
    const draft = shallowRef('');
    const inputRef = ref<InputHandle | null>(null);

    const commit = () => {
      const val = draft.value.trim();
      editing.value = false;
      draft.value = '';
      if (!val || p.modelValue.includes(val) || p.modelValue.length >= p.max) return;
      const next = [...p.modelValue, val];
      emit('update:modelValue', next);
      emit('change', next);
    };

    const removeAt = (idx: number) => {
      if (p.disabled) return;
      const next = p.modelValue.filter((_, i) => i !== idx);
      emit('update:modelValue', next);
      emit('change', next);
    };

    const startAdd = async () => {
      if (p.disabled || p.modelValue.length >= p.max) return;
      draft.value = '';
      editing.value = true;
      await nextTick();
      void inputRef.value?.focus();
    };

    return () =>
      h('view', { class: `row wrap items-center gap-6 ${p.class ?? ''}` }, [
        ...p.modelValue.map((tag, idx) =>
          h(Tag, {
            key: `${tag}-${idx}`,
            label: tag,
            tone: p.tone,
            mono: p.mono,
            closable: !p.disabled,
            disabled: p.disabled,
            onClose: () => removeAt(idx),
          }),
        ),
        editing.value
          ? h(Input, {
              ref: inputRef as any,
              modelValue: draft.value,
              placeholder: p.placeholder,
              ariaLabel: p.placeholder,
              class: `w-110 h-22 px-6 rounded-5 bg-field border-1 border-accent text-11 ${p.mono ? 'mono' : ''}`,
              'onUpdate:modelValue': (v: string) => { draft.value = v; },
              onEnter: commit,
              onKeydown: e => {
                if (e.key === 'Escape') {
                  e.stopPropagation();
                  editing.value = false;
                  draft.value = '';
                }
              },
            })
          : !p.disabled && p.modelValue.length < p.max
            ? h('view', {
                role: 'button',
                ariaLabel: p.addLabel,
                class: 'row items-center gap-3 px-7 h-22 rounded-5 border-1 border-line bg-control',
                hoverClass: 'bg-panel border-accent',
                onClick: () => { void startAdd(); },
              }, [
                h(UiIcon, { name: 'plus', size: 11, class: 'text-muted' }),
                h('text', { class: 'text-11 text-muted' }, p.addLabel),
              ])
            : null,
      ]);
  },
});

// ---------- 2. Descriptions & DescriptionsItem ----------
export interface DescriptionRecord {
  readonly key?: string;
  readonly label: string;
  readonly value?: string | number;
  readonly mono?: boolean;
  readonly copyable?: boolean;
  readonly span?: number;
}

export interface DescriptionsItemProps extends BaseProps {
  label: string;
  mono?: boolean;
}

export const DescriptionsItem: FunctionalComponent<DescriptionsItemProps> = /* @__PURE__ */ Object.assign(
  ((p: DescriptionsItemProps, { slots }: { slots: { default?: () => VNodeChild } }) =>
    h('view', { class: `row items-center justify-between gap-8 py-5 ${p.class ?? ''}`, style: p.style }, [
      h('text', { class: 'text-12 text-muted' }, p.label),
      h('view', { class: 'row items-center gap-6' }, [
        slots.default ? slots.default() : null,
      ]),
    ])) as FunctionalComponent<DescriptionsItemProps>,
  { props: ['label', 'mono', 'class', 'style'] as any },
);

export const Descriptions = /* @__PURE__ */ defineComponent({
  name: 'Descriptions',
  props: {
    title: { type: String, default: undefined },
    items: { type: Array as PropType<readonly DescriptionRecord[]>, default: undefined },
    columns: { type: Number, default: 2 },
    bordered: { type: Boolean, default: true },
    labelWidth: { type: Number, default: 116 },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  slots: Object as SlotsType<{
    default?: Record<string, never>;
    extra?: Record<string, never>;
  }>,
  setup(p, { slots }) {
    const copiedKey = shallowRef<string | null>(null);
    const copyVal = async (key: string, val: string) => {
      await clipboard.writeText(val);
      copiedKey.value = key;
      setTimeout(() => { if (copiedKey.value === key) copiedKey.value = null; }, 1200);
    };

    return () => {
      ensureUiTokens();
      const cols = Math.max(1, Math.min(4, Math.round(p.columns)));
      const rows: DescriptionRecord[][] = [];
      if (p.items?.length) {
        let cur: DescriptionRecord[] = [];
        let used = 0;
        for (const it of p.items) {
          const sp = Math.max(1, Math.min(cols, it.span ?? 1));
          if (used + sp > cols && cur.length) {
            rows.push(cur);
            cur = [];
            used = 0;
          }
          cur.push(it);
          used += sp;
        }
        if (cur.length) rows.push(cur);
      }

      return h('view', { class: `col gap-8 ${p.class ?? ''}`, style: p.style }, [
        p.title || slots.extra
          ? h('view', { class: 'row items-center justify-between gap-8' }, [
              p.title ? h('text', { class: 'text-13 bold text-text' }, p.title) : h('view'),
              slots.extra?.(),
            ])
          : null,
        rows.length > 0
          ? h('view', {
              class: `col rounded-7 ${p.bordered ? 'border-1 border-line bg-panel' : ''}`,
            }, rows.map((row, rIdx) =>
              h('view', {
                key: `r-${rIdx}`,
                class: `row items-stretch ${rIdx > 0 && p.bordered ? 'border-t border-line' : ''}`,
              }, row.map((cell, cIdx) => {
                const k = cell.key ?? `${rIdx}-${cIdx}-${cell.label}`;
                const valStr = cell.value !== undefined ? String(cell.value) : '—';
                return h('view', {
                  key: k,
                  class: `row items-center grow px-10 py-7 gap-8 ${cIdx > 0 && p.bordered ? 'border-l border-line' : ''}`,
                  style: { flexGrow: Math.max(1, cell.span ?? 1) },
                }, [
                  h('text', {
                    class: 'text-11 text-muted ellipsis',
                    style: { width: p.labelWidth },
                  }, cell.label),
                  h('text', {
                    selectable: true,
                    class: `text-12 text-text grow ellipsis ${cell.mono ? 'mono' : ''}`,
                  }, valStr),
                  cell.copyable && cell.value !== undefined
                    ? h('view', {
                        role: 'button',
                        ariaLabel: `复制 ${cell.label}`,
                        class: 'row items-center justify-center w-20 h-20 rounded-4',
                        hoverClass: 'bg-control',
                        onClick: () => { void copyVal(k, valStr); },
                      }, [
                        h(UiIcon, {
                          name: copiedKey.value === k ? 'check' : 'copy',
                          size: 11,
                          class: copiedKey.value === k ? 'text-success' : 'text-muted',
                        }),
                      ])
                    : null,
                ]);
              })),
            ))
          : h('view', {
              class: `col px-10 py-6 rounded-7 ${p.bordered ? 'border-1 border-line bg-panel' : ''}`,
            }, slots.default?.()),
      ]);
    };
  },
});

// ---------- 3. StatCard ----------
export const StatCard = /* @__PURE__ */ defineComponent({
  name: 'StatCard',
  props: {
    label: { type: String, required: true },
    value: { type: [String, Number], required: true },
    hint: { type: String, default: undefined },
    trend: { type: String, default: undefined },
    tone: { type: String as PropType<UiTone>, default: 'accent' },
    icon: { type: String as PropType<UiIconName>, default: undefined },
    mono: { type: Boolean, default: true },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  slots: Object as SlotsType<{ extra?: Record<string, never> }>,
  setup(p, { slots }) {
    return () => {
      ensureUiTokens();
      const toneText = p.tone === 'success'
        ? 'text-success'
        : p.tone === 'warning'
          ? 'text-warning'
          : p.tone === 'danger'
            ? 'text-danger'
            : p.tone === 'info'
              ? 'text-info'
              : p.tone === 'accent'
                ? 'text-accent'
                : 'text-text';
      return h('view', {
        class: `col justify-between gap-6 p-12 rounded-8 border-1 border-line bg-panel grow ${p.class ?? ''}`,
        style: p.style,
      }, [
        h('view', { class: 'row items-center justify-between gap-8' }, [
          h('text', { class: 'text-11 bold text-muted ellipsis grow' }, p.label),
          p.icon ? h(UiIcon, { name: p.icon, size: 14, class: toneText }) : null,
        ]),
        h('view', { class: 'row items-end justify-between gap-8' }, [
          h('text', { class: `text-18 bold ${p.mono ? 'mono' : ''} text-text` }, String(p.value)),
          p.trend ? h(Badge, { label: p.trend, tone: p.tone, mono: true }) : slots.extra?.(),
        ]),
        p.hint ? h('text', { class: 'text-11 text-muted ellipsis' }, p.hint) : null,
      ]);
    };
  },
});

// ---------- 4. CodeBlock ----------
export const CodeBlock = /* @__PURE__ */ defineComponent({
  name: 'CodeBlock',
  props: {
    code: { type: String, required: true },
    language: { type: String as PropType<CodeLanguage | 'plain'>, default: 'plain' },
    title: { type: String, default: undefined },
    copyable: { type: Boolean, default: true },
    maxHeight: { type: Number, default: 260 },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: ['copy'],
  setup(p, { emit }) {
    const copied = shallowRef(false);
    const spans = computed(() => {
      if (p.language === 'plain') return undefined;
      return highlightCode(p.code, p.language);
    });

    const onCopy = async () => {
      await clipboard.writeText(p.code);
      copied.value = true;
      emit('copy', p.code);
      setTimeout(() => { copied.value = false; }, 1400);
    };

    return () => {
      ensureUiTokens();
      return h('view', {
        class: `col rounded-7 border-1 border-line bg-subtle ${p.class ?? ''}`,
        style: p.style,
      }, [
        p.title || p.copyable
          ? h('view', { class: 'row items-center justify-between px-10 h-28 border-b border-line bg-panel rounded-t-7' }, [
              h('view', { class: 'row items-center gap-6' }, [
                h(UiIcon, { name: 'code', size: 12, class: 'text-muted' }),
                h('text', { class: 'text-11 mono text-muted' }, p.title ?? p.language),
              ]),
              p.copyable
                ? h('view', {
                    role: 'button',
                    ariaLabel: '复制代码',
                    class: 'row items-center gap-4 px-6 h-20 rounded-4 bg-control border-1 border-line',
                    hoverClass: 'bg-panel border-accent',
                    onClick: () => { void onCopy(); },
                  }, [
                    h(UiIcon, { name: copied.value ? 'check' : 'copy', size: 11, class: copied.value ? 'text-success' : 'text-muted' }),
                    h('text', { class: `text-10 ${copied.value ? 'text-success bold' : 'text-muted'}` }, copied.value ? '已复制' : '复制'),
                  ])
                : null,
            ])
          : null,
        h('scroll', {
          selectable: true,
          class: 'col p-10',
          style: p.maxHeight > 0 ? { maxHeight: p.maxHeight } : undefined,
        }, [
          spans.value
            ? h(RichText, { selectable: true, class: 'font-mono text-12 wrap', text: p.code, spans: spans.value })
            : h('text', { selectable: true, class: 'font-mono text-12 text-text wrap' }, p.code),
        ]),
      ]);
    };
  },
});

// ---------- 5. DataTable（基于 VirtualTable 的高阶检索+导出数据表） ----------
export interface DataTableProps<T = Record<string, unknown>> extends BaseProps {
  columns: readonly Column<T>[];
  rows: readonly T[];
  title?: string;
  rowHeight?: number;
  searchable?: boolean;
  searchPlaceholder?: string;
  filterKeys?: readonly (keyof T & string)[];
  exportable?: boolean;
  multiSelect?: boolean;
  selected?: number;
  emptyTitle?: string;
  emptyDescription?: string;
  'onRow-click'?: (index: number, row: T) => void;
}

const DataTableImpl = /* @__PURE__ */ defineComponent({
  name: 'DataTable',
  props: [
    'columns', 'rows', 'title', 'rowHeight', 'searchable', 'searchPlaceholder',
    'filterKeys', 'exportable', 'multiSelect', 'selected', 'emptyTitle', 'emptyDescription',
    'class', 'style', 'onRow-click',
  ] as any,
  slots: Object as SlotsType<{ toolbar?: Record<string, never> }>,
  setup(p: DataTableProps<any>, { slots, expose }) {
    const query = shallowRef('');
    const copied = shallowRef(false);
    const tableRef = ref<VirtualTableHandle<any> | null>(null);

    const filteredRows = computed(() => {
      const q = query.value.trim().toLowerCase();
      if (!q) return p.rows;
      const keys = p.filterKeys?.length
        ? p.filterKeys
        : p.columns.map(c => c.key).filter((k): k is string => Boolean(k));
      return p.rows.filter(row =>
        keys.some(k => String((row as Record<string, unknown>)[k] ?? '').toLowerCase().includes(q)),
      );
    });

    const onExportCsv = async () => {
      const n = await tableRef.value?.copySelection('csv', { includeHeader: true, allRows: true });
      if (n !== undefined) {
        copied.value = true;
        setTimeout(() => { copied.value = false; }, 1200);
      }
    };

    expose({ table: tableRef });

    return () => {
      ensureUiTokens();
      const hasHeader = Boolean(p.title || p.searchable || p.exportable || slots.toolbar);
      return h('view', {
        class: `col rounded-8 border-1 border-line bg-panel grow ${p.class ?? ''}`,
        style: p.style,
      }, [
        hasHeader
          ? h('view', { class: 'row items-center justify-between gap-8 px-10 py-7 border-b border-line' }, [
              h('view', { class: 'row items-center gap-8' }, [
                p.title ? h('text', { class: 'text-13 bold text-text' }, p.title) : null,
                h(Badge, { label: `${filteredRows.value.length} 条`, tone: 'neutral', mono: true }),
              ]),
              h('view', { class: 'row items-center gap-6' }, [
                p.searchable
                  ? h(InputGroup, {
                      modelValue: query.value,
                      prefixIcon: 'search',
                      clearable: true,
                      placeholder: p.searchPlaceholder ?? '检索表格…',
                      class: 'w-180',
                      'onUpdate:modelValue': (v: string) => { query.value = v; },
                    })
                  : null,
                slots.toolbar?.(),
                p.exportable
                  ? h(UiButton, {
                      size: 'xs',
                      variant: 'outline',
                      icon: copied.value ? 'check' : 'copy',
                      label: copied.value ? '已复制 CSV' : '复制 CSV',
                      onClick: () => { void onExportCsv(); },
                    })
                  : null,
              ]),
            ])
          : null,
        filteredRows.value.length === 0
          ? h(Empty, {
              icon: 'list',
              title: p.emptyTitle ?? '暂无匹配数据',
              description: p.emptyDescription,
              class: 'grow border-0',
            })
          : h(VirtualTable, {
              ref: tableRef as any,
              class: 'grow bg-panel',
              columns: p.columns as any,
              rows: filteredRows.value,
              rowHeight: p.rowHeight ?? 28,
              multiSelect: p.multiSelect,
              selected: p.selected,
              selectedClass: 'bg-select',
              onRowClick: (idx: number) => {
                const row = filteredRows.value[idx];
                if (row !== undefined) p['onRow-click']?.(idx, row);
              },
            }),
      ]);
    };
  },
});

export const DataTable = DataTableImpl as unknown as <T = Record<string, unknown>>(
  props: DataTableProps<T> & { ref?: any },
) => VNode & { __ctx?: { props: DataTableProps<T> & { ref?: any } } };

// ---------- 6. Timeline ----------
export interface TimelineItem {
  readonly key: string;
  readonly title: string;
  readonly description?: string;
  readonly time?: string;
  readonly tone?: UiTone;
  readonly icon?: UiIconName;
}

export const Timeline = /* @__PURE__ */ defineComponent({
  name: 'Timeline',
  props: {
    items: { type: Array as PropType<readonly TimelineItem[]>, required: true },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  setup(p) {
    return () => {
      ensureUiTokens();
      return h('view', { class: `col gap-0 ${p.class ?? ''}`, style: p.style },
        p.items.map((it, idx) => {
          const last = idx === p.items.length - 1;
          const tone = it.tone ?? 'accent';
          return h('view', { key: it.key, class: 'row items-stretch gap-10' }, [
            h('view', { class: 'col items-center w-18' }, [
              it.icon
                ? h('view', { class: `row items-center justify-center w-18 h-18 rounded-9 border-1 ${toneSurfaceClass(tone)}` }, [
                    h(UiIcon, { name: it.icon, size: 10 }),
                  ])
                : h('view', { class: `w-10 h-10 rounded-5 mt-3 ${toneDotClass(tone)}` }),
              !last ? h('view', { class: 'w-1 bg-line grow my-2' }) : null,
            ]),
            h('view', { class: `col gap-2 grow ${last ? 'pb-2' : 'pb-12'}` }, [
              h('view', { class: 'row items-center justify-between gap-8' }, [
                h('text', { class: 'text-12 bold text-text grow ellipsis' }, it.title),
                it.time ? h('text', { class: 'text-11 mono text-muted' }, it.time) : null,
              ]),
              it.description ? h('text', { class: 'text-12 text-muted wrap' }, it.description) : null,
            ]),
          ]);
        }),
      );
    };
  },
});

// ---------- 7. Steps ----------
export interface StepItem {
  readonly key?: string;
  readonly title: string;
  readonly description?: string;
  readonly disabled?: boolean;
}

export const Steps = /* @__PURE__ */ defineComponent({
  name: 'Steps',
  props: {
    items: { type: Array as PropType<readonly StepItem[]>, required: true },
    current: { type: Number, default: 0 },
    direction: { type: String as PropType<'row' | 'column'>, default: 'row' },
    status: { type: String as PropType<'process' | 'finish' | 'error'>, default: 'process' },
    clickable: { type: Boolean, default: false },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['update:current', 'change'],
  setup(p, { emit }) {
    const pick = (idx: number, item: StepItem) => {
      if (!p.clickable || item.disabled) return;
      emit('update:current', idx);
      emit('change', idx);
    };

    return () => {
      ensureUiTokens();
      const isRow = p.direction === 'row';
      return h('view', {
        class: `${isRow ? 'row items-center gap-8' : 'col gap-10'} ${p.class ?? ''}`,
      }, p.items.map((it, idx) => {
        const done = idx < p.current || (idx === p.current && p.status === 'finish');
        const active = idx === p.current && p.status !== 'finish';
        const err = idx === p.current && p.status === 'error';
        const circleCls = err
          ? 'bg-dangerBg border-danger text-danger'
          : done
            ? 'bg-successBg border-success text-success'
            : active
              ? 'bg-accent border-accent text-accentFg'
              : 'bg-control border-line text-muted';
        return h('view', {
          key: it.key ?? `${idx}-${it.title}`,
          role: p.clickable && !it.disabled ? 'button' : undefined,
          ariaLabel: it.title,
          class: `row items-center gap-8 ${isRow && idx < p.items.length - 1 ? 'grow' : ''}`,
          onClick: () => pick(idx, it),
        }, [
          h('view', { class: `row items-center justify-center w-22 h-22 rounded-11 border-1 ${circleCls}` }, [
            done
              ? h(UiIcon, { name: 'check', size: 12, class: 'text-success' })
              : err
                ? h(UiIcon, { name: 'close', size: 12, class: 'text-danger' })
                : h('text', { class: `text-11 bold ${active ? 'text-accentFg' : 'text-muted'}` }, String(idx + 1)),
          ]),
          h('view', { class: 'col gap-1' }, [
            h('text', { class: `text-12 ${active || done ? 'bold text-text' : 'text-muted'}` }, it.title),
            it.description ? h('text', { class: 'text-11 text-muted' }, it.description) : null,
          ]),
          isRow && idx < p.items.length - 1
            ? h('view', { class: `h-1 grow mx-4 ${done ? 'bg-success' : 'bg-line'}` })
            : null,
        ]);
      }));
    };
  },
});

// ---------- 8. ButtonGroup ----------
export const ButtonGroup = /* @__PURE__ */ defineComponent({
  name: 'ButtonGroup',
  props: {
    direction: { type: String as PropType<'row' | 'column'>, default: 'row' },
    attached: { type: Boolean, default: true },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { slots }) {
    return () => {
      ensureUiTokens();
      const base = p.direction === 'column' ? 'col' : 'row items-center';
      const frame = p.attached ? 'p-2 gap-2 rounded-7 bg-control border-1 border-line' : 'gap-6';
      return h('view', { class: `${base} ${frame} ${p.class ?? ''}`, style: p.style }, slots.default?.());
    };
  },
});

// ---------- 9. UiSelect（遵循 @kuaw/ui 尺寸令牌体系的轻量选择器） ----------
export interface UiSelectOption<T extends string | number = string> {
  readonly label: string;
  readonly value: T;
  readonly hint?: string;
  readonly icon?: UiIconName;
  readonly disabled?: boolean;
}

export interface UiSelectProps<T extends string | number = string> extends BaseProps {
  modelValue?: T;
  'onUpdate:modelValue'?: (v: T) => void;
  onChange?: (v: T) => void;
  options: readonly UiSelectOption<T>[];
  size?: UiSize;
  placeholder?: string;
  disabled?: boolean;
  dropdownWidth?: number;
}

const UiSelectImpl = /* @__PURE__ */ defineComponent({
  name: 'UiSelect',
  props: ['modelValue', 'options', 'size', 'placeholder', 'disabled', 'dropdownWidth', 'ariaLabel', 'class', 'style', 'onUpdate:modelValue', 'onChange'] as any,
  setup(p: UiSelectProps<any>) {
    const cfg = useUiConfig();
    const vp = useViewport();
    const scopeId = inject(KUAW_MODAL_SCOPE, 0);
    const open = shallowRef(false);
    const cursor = shallowRef(0);
    const posX = shallowRef(0);
    const posY = shallowRef(0);
    const trigW = shallowRef(160);
    const trigRef = ref<NodeHandle | null>(null);
    const stops: (() => void)[] = [];

    const clearKeys = () => { while (stops.length) stops.pop()!(); };
    onBeforeUnmount(clearKeys);

    const current = computed(() => p.options.find(o => o.value === p.modelValue));
    const close = () => { open.value = false; clearKeys(); };

    const pick = (opt: UiSelectOption<any>) => {
      if (opt.disabled) return;
      p['onUpdate:modelValue']?.(opt.value);
      p.onChange?.(opt.value);
      close();
    };

    const step = (dir: 1 | -1) => {
      const len = p.options.length;
      if (!len) return;
      let idx = cursor.value;
      for (let i = 0; i < len; i++) {
        idx = (idx + dir + len) % len;
        if (!p.options[idx]?.disabled) {
          cursor.value = idx;
          return;
        }
      }
    };

    const toggle = async () => {
      if (p.disabled) return;
      if (open.value) { close(); return; }
      const selIdx = p.options.findIndex(o => o.value === p.modelValue);
      cursor.value = selIdx >= 0 ? selIdx : 0;
      const rect = await trigRef.value?.measure();
      if (rect) {
        trigW.value = Math.max(120, Math.round(rect.width));
        const popW = p.dropdownWidth ?? trigW.value;
        posX.value = Math.max(8, Math.min(Math.round(rect.x), vp.width - popW - 8));
        const estH = Math.min(220, p.options.length * 28 + 10);
        const below = Math.round(rect.y + rect.height + 4);
        posY.value = below + estH > vp.height ? Math.max(8, Math.round(rect.y - estH - 4)) : below;
      }
      open.value = true;
      clearKeys();
      stops.push(
        useHotkey('ArrowDown', e => { e.stopPropagation(); step(1); }, { allowInInput: true, scopeId }),
        useHotkey('ArrowUp', e => { e.stopPropagation(); step(-1); }, { allowInInput: true, scopeId }),
        useHotkey('Enter', e => {
          e.stopPropagation();
          const hit = p.options[cursor.value];
          if (hit && !hit.disabled) pick(hit);
        }, { allowInInput: true, scopeId }),
      );
    };

    return () => {
      ensureUiTokens();
      const sz = SIZE_METRICS[p.size ?? cfg.size.value];
      const popW = p.dropdownWidth ?? trigW.value;
      return h('view', {
        ref: trigRef as any,
        role: 'button',
        ariaLabel: p.ariaLabel ?? p.placeholder ?? '下拉选择',
        class: `row items-center justify-between gap-${sz.gap} px-${sz.px} h-${sz.h} rounded-${sz.radius} bg-control border-1 border-line ${p.class ?? 'w-160'}`,
        style: p.style,
        hoverClass: p.disabled ? undefined : 'bg-panel border-accent',
        onClick: () => { void toggle(); },
      }, [
        h('view', { class: 'row items-center gap-6 grow' }, [
          current.value?.icon ? h(UiIcon, { name: current.value.icon, size: sz.icon, class: 'text-muted' }) : null,
          h('text', {
            class: `text-${sz.font} ${current.value ? 'text-text' : 'text-muted'} ellipsis grow`,
          }, current.value?.label ?? p.placeholder ?? '请选择…'),
        ]),
        h(UiIcon, { name: 'chevronDown', size: sz.icon, class: 'text-muted' }),
        h(Overlay, {
          open: open.value,
          x: posX.value,
          y: posY.value,
          backdrop: true,
          transition: true,
          duration: 110,
          'onUpdate:open': (v: boolean) => { if (!v) close(); },
        }, {
          default: () =>
            h('scroll', {
              class: 'col p-4 gap-1 rounded-7 border-1 border-line bg-panel shadow-md',
              style: { width: popW, maxHeight: 220 },
            }, p.options.map((opt, idx) => {
              const sel = opt.value === p.modelValue;
              const active = idx === cursor.value;
              return h('view', {
                key: String(opt.value),
                role: 'button',
                ariaLabel: opt.label,
                class: `row items-center justify-between gap-6 px-8 h-28 rounded-5 ${opt.disabled ? 'text-muted' : active || sel ? 'bg-select' : ''}`,
                hoverClass: opt.disabled ? undefined : 'bg-control',
                onMouseenter: () => { if (!opt.disabled) cursor.value = idx; },
                onClick: (e: ClickEvent) => { e.stopPropagation(); pick(opt); },
              }, [
                h('view', { class: 'row items-center gap-6 grow' }, [
                  opt.icon ? h(UiIcon, { name: opt.icon, size: 13, class: sel ? 'text-accent' : 'text-muted' }) : null,
                  h('text', { class: sel ? 'text-12 bold text-accent ellipsis grow' : 'text-12 text-text ellipsis grow' }, opt.label),
                ]),
                opt.hint ? h('text', { class: 'text-10 mono text-muted' }, opt.hint) : null,
                sel ? h(UiIcon, { name: 'check', size: 12, class: 'text-accent' }) : null,
              ]);
            })),
        }),
      ]);
    };
  },
});

export const UiSelect = UiSelectImpl as unknown as <T extends string | number = string>(
  props: UiSelectProps<T> & { ref?: any },
) => VNode & { __ctx?: { props: UiSelectProps<T> & { ref?: any } } };

// ---------- 10. Popconfirm ----------
export const Popconfirm = /* @__PURE__ */ defineComponent({
  name: 'Popconfirm',
  props: {
    title: { type: String, required: true },
    description: { type: String, default: undefined },
    confirmLabel: { type: String, default: '确认' },
    cancelLabel: { type: String, default: '取消' },
    destructive: { type: Boolean, default: false },
    placement: { type: String as PropType<PopoverPlacement>, default: 'bottom-end' },
    width: { type: Number, default: 248 },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['confirm', 'cancel'],
  slots: Object as SlotsType<{
    trigger: { open: boolean; toggle: () => void; close: () => void };
  }>,
  setup(p, { emit, slots }) {
    const open = shallowRef(false);
    return () =>
      h(Popover, {
        open: open.value,
        placement: p.placement,
        width: p.width,
        class: p.class,
        popupClass: 'col gap-10 p-12 rounded-8 border-1 border-line bg-panel shadow-md',
        'onUpdate:open': (v: boolean) => { open.value = v; },
      }, {
        trigger: (sp: { open: boolean; toggle: () => void; close: () => void }) => slots.trigger?.(sp),
        default: ({ close }: { close: () => void }) => [
          h('view', { class: 'row items-start gap-8' }, [
            h(UiIcon, {
              name: p.destructive ? 'alertTriangle' : 'info',
              size: 15,
              class: p.destructive ? 'text-danger mt-1' : 'text-warning mt-1',
            }),
            h('view', { class: 'col gap-3 grow' }, [
              h('text', { class: 'text-12 bold text-text wrap' }, p.title),
              p.description ? h('text', { class: 'text-11 text-muted wrap' }, p.description) : null,
            ]),
          ]),
          h('view', { class: 'row items-center justify-end gap-6' }, [
            h(UiButton, {
              size: 'xs',
              variant: 'outline',
              label: p.cancelLabel,
              onClick: () => {
                close();
                emit('cancel');
              },
            }),
            h(UiButton, {
              size: 'xs',
              variant: p.destructive ? 'destructive' : 'primary',
              label: p.confirmLabel,
              onClick: () => {
                close();
                emit('confirm');
              },
            }),
          ]),
        ],
      });
  },
});
