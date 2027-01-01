// @kuaw/ui 浮层、菜单、命令面板、侧滑抽屉与全局轻提示组件族：
// DropdownMenu / ContextMenu / CommandPalette (含模糊缩写打分与实时预览) / Sheet / AlertDialog / ToastHost + useToast。
import {
  computed, defineComponent, h, inject, nextTick, onBeforeUnmount, reactive, ref, shallowRef, watch,
  type PropType, type SlotsType, type VNodeChild,
} from '@vue/runtime-core';
import { showMenu, type MenuItem, type StyleProps } from '@kuaw/runtime';
import {
  Dialog, Input, KUAW_MODAL_SCOPE, KuawTransition, Overlay, Popover, useHotkey, useViewport,
  type ClickEvent, type ContextEvent, type InputHandle, type PopoverPlacement,
} from '@kuaw/vue';
import { Badge, Kbd, Separator } from './display.ts';
import { UiButton } from './forms.ts';
import { UiIcon, type UiIconName } from './icons.ts';
import { ensureUiTokens, toneSurfaceClass, type UiTone } from './tokens.ts';

export interface UiMenuItem {
  readonly id?: string;
  readonly label?: string;
  readonly icon?: UiIconName;
  readonly shortcut?: string;
  readonly separator?: boolean;
  readonly checked?: boolean;
  readonly disabled?: boolean;
  readonly danger?: boolean;
  readonly onSelect?: () => void;
}

function renderMenuRows(
  items: readonly UiMenuItem[],
  cursor: number,
  setCursor: (idx: number) => void,
  pick: (item: UiMenuItem) => void,
): VNodeChild[] {
  ensureUiTokens();
  return items.map((it, idx) => {
    if (it.separator) {
      return h(Separator, { key: `sep-${idx}`, class: 'my-3' });
    }
    const active = idx === cursor && !it.disabled;
    const textCls = it.disabled
      ? 'text-12 text-muted grow ellipsis'
      : it.danger
        ? 'text-12 text-danger grow ellipsis'
        : 'text-12 text-text grow ellipsis';
    return h('view', {
      key: it.id ?? `${idx}-${it.label ?? ''}`,
      role: 'button',
      ariaLabel: it.label,
      class: `row items-center justify-between gap-10 px-8 h-28 rounded-5 ${active ? (it.danger ? 'bg-dangerBg' : 'bg-select') : ''}`,
      hoverClass: it.disabled ? undefined : (it.danger ? 'bg-dangerBg' : 'bg-control'),
      onMouseenter: () => { if (!it.disabled) setCursor(idx); },
      onClick: (e: ClickEvent) => {
        e.stopPropagation();
        if (!it.disabled) pick(it);
      },
    }, [
      h('view', { class: 'row items-center gap-7 grow' }, [
        it.checked !== undefined
          ? h('view', { class: 'w-14 row items-center justify-center' }, [
              it.checked ? h(UiIcon, { name: 'check', size: 12, class: 'text-accent' }) : null,
            ])
          : null,
        it.icon
          ? h(UiIcon, {
              name: it.icon,
              size: 13,
              class: it.disabled ? 'text-muted' : it.danger ? 'text-danger' : 'text-muted',
            })
          : null,
        h('text', { class: textCls }, it.label ?? ''),
      ]),
      it.shortcut ? h(Kbd, { shortcut: it.shortcut }) : null,
    ]);
  });
}

export const DropdownMenu = /* @__PURE__ */ defineComponent({
  name: 'DropdownMenu',
  props: {
    items: { type: Array as PropType<readonly UiMenuItem[]>, required: true },
    placement: { type: String as PropType<PopoverPlacement>, default: 'bottom-start' },
    width: { type: Number, default: 208 },
    open: { type: Boolean, default: undefined },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['update:open', 'select'],
  slots: Object as SlotsType<{
    trigger: { open: boolean; toggle: () => void; close: () => void };
  }>,
  setup(p, { emit, slots }) {
    const scopeId = inject(KUAW_MODAL_SCOPE, 0);
    const innerOpen = shallowRef(false);
    const cursor = shallowRef(0);
    const stops: (() => void)[] = [];
    const isOpen = computed(() => (p.open !== undefined ? p.open : innerOpen.value));

    const clearKeys = () => { while (stops.length) stops.pop()!(); };
    onBeforeUnmount(clearKeys);

    const setOpen = (v: boolean) => {
      if (p.open === undefined) innerOpen.value = v;
      emit('update:open', v);
      clearKeys();
      if (v) {
        const first = p.items.findIndex(x => !x.separator && !x.disabled);
        cursor.value = first >= 0 ? first : 0;
        const step = (dir: 1 | -1) => {
          const len = p.items.length;
          if (!len) return;
          let cur = cursor.value;
          for (let i = 0; i < len; i++) {
            cur = (cur + dir + len) % len;
            const it = p.items[cur];
            if (it && !it.separator && !it.disabled) {
              cursor.value = cur;
              return;
            }
          }
        };
        stops.push(
          useHotkey('ArrowDown', e => { e.stopPropagation(); step(1); }, { allowInInput: true, scopeId }),
          useHotkey('ArrowUp', e => { e.stopPropagation(); step(-1); }, { allowInInput: true, scopeId }),
          useHotkey('Enter', e => {
            e.stopPropagation();
            const it = p.items[cursor.value];
            if (it && !it.separator && !it.disabled) {
              setOpen(false);
              it.onSelect?.();
              if (it.id) emit('select', it.id);
            }
          }, { allowInInput: true, scopeId }),
        );
      }
    };

    return () =>
      h(Popover, {
        open: isOpen.value,
        placement: p.placement,
        width: p.width,
        class: p.class,
        popupClass: 'col p-5 gap-1 rounded-7 border-1 border-line bg-panel',
        'onUpdate:open': setOpen,
      }, {
        trigger: (slotProps: { open: boolean; toggle: () => void; close: () => void }) => slots.trigger?.(slotProps),
        default: ({ close }: { close: () => void }) =>
          renderMenuRows(
            p.items,
            cursor.value,
            idx => { cursor.value = idx; },
            it => {
              close();
              it.onSelect?.();
              if (it.id) emit('select', it.id);
            },
          ),
      });
  },
});

export const ContextMenu = /* @__PURE__ */ defineComponent({
  name: 'ContextMenu',
  props: {
    items: { type: Array as PropType<readonly UiMenuItem[]>, required: true },
    width: { type: Number, default: 204 },
    /** 设为 true 时调用操作系统原生弹出菜单（NSMenu / TrackPopupMenu / GtkPopoverMenu） */
    native: { type: Boolean, default: false },
    disabled: { type: Boolean, default: false },
    class: { type: null as unknown as PropType<any>, default: undefined },
    style: { type: Object as PropType<StyleProps>, default: undefined },
  },
  emits: ['select'],
  slots: Object as SlotsType<{ default?: Record<string, never> }>,
  setup(p, { emit, slots }) {
    const vp = useViewport();
    const open = shallowRef(false);
    const posX = shallowRef(0);
    const posY = shallowRef(0);
    const cursor = shallowRef(0);

    const onCtx = async (e: ContextEvent) => {
      if (p.disabled || !p.items.length) return;
      e.stopPropagation();
      if (p.native) {
        const nativeItems: MenuItem[] = p.items.map((it, idx) =>
          it.separator
            ? { separator: true }
            : {
                id: it.id ?? String(idx),
                label: it.label ?? '',
                checked: it.checked,
                disabled: it.disabled,
              },
        );
        const picked = await showMenu(nativeItems, { x: e.x, y: e.y });
        if (picked) {
          const hit = p.items.find((it, idx) => (it.id ?? String(idx)) === picked);
          hit?.onSelect?.();
          emit('select', picked);
        }
        return;
      }
      const estH = p.items.length * 28 + 12;
      posX.value = Math.max(8, Math.min(Math.round(e.x), vp.width - p.width - 8));
      posY.value = Math.max(8, Math.min(Math.round(e.y), vp.height - estH - 8));
      const first = p.items.findIndex(x => !x.separator && !x.disabled);
      cursor.value = first >= 0 ? first : 0;
      open.value = true;
    };

    return () =>
      h('view', {
        class: p.class ?? 'col',
        style: p.style,
        onContextmenu: (e: ContextEvent) => { void onCtx(e); },
      }, [
        slots.default?.(),
        h(Overlay, {
          open: open.value,
          x: posX.value,
          y: posY.value,
          backdrop: true,
          transition: true,
          duration: 110,
          'onUpdate:open': (v: boolean) => { open.value = v; },
        }, {
          default: ({ close }: { close: () => void }) =>
            h('view', {
              class: 'col p-5 gap-1 rounded-7 border-1 border-line bg-panel',
              style: { width: p.width },
            }, renderMenuRows(
              p.items,
              cursor.value,
              idx => { cursor.value = idx; },
              it => {
                close();
                it.onSelect?.();
                if (it.id) emit('select', it.id);
              },
            )),
        }),
      ]);
  },
});

export interface CommandItem {
  readonly id: string;
  readonly label: string;
  readonly group?: string;
  readonly subtitle?: string;
  readonly shortcut?: string;
  readonly icon?: UiIconName;
  readonly badge?: string;
  readonly keywords?: readonly string[];
  readonly disabled?: boolean;
  readonly onSelect?: () => void;
}

/**
 * 连续前缀与词首缩写模糊打分算法（对标 VS Code / Nex CommandPalette）：
 * - 完整精确前缀或子串得分最高；
 * - 支持多词首字母缩写（例如 "spv" 命中 "Split Pane Vertically"，"ths" 命中 "Theme: Solarized"）；
 * - 不匹配返回 0。
 */
export function scoreFuzzyMatch(query: string, candidate: string, extra?: readonly string[]): number {
  const q = query.trim().toLowerCase();
  if (!q) return 1;
  const hay = [candidate, ...(extra ?? [])].join(' ').toLowerCase();
  const lowCand = candidate.toLowerCase();
  if (lowCand === q) return 1000;
  if (lowCand.startsWith(q)) return 850 - Math.min(100, lowCand.length - q.length);
  const subIdx = lowCand.indexOf(q);
  if (subIdx >= 0) return 700 - Math.min(120, subIdx * 3);
  const hayIdx = hay.indexOf(q);
  if (hayIdx >= 0) return 520 - Math.min(120, hayIdx);

  // 首字母与驼峰/分隔符边界缩写打分
  let qi = 0;
  let score = 100;
  let consecutive = 0;
  for (let i = 0; i < hay.length && qi < q.length; i++) {
    if (hay[i] === q[qi]) {
      const atBoundary = i === 0 || /[\s:/._-]/.test(hay[i - 1]!);
      score += atBoundary ? 32 : consecutive > 0 ? 22 : 6;
      consecutive++;
      qi++;
    } else {
      consecutive = 0;
    }
  }
  return qi === q.length ? score : 0;
}

export const CommandPalette = /* @__PURE__ */ defineComponent({
  name: 'CommandPalette',
  props: {
    open: { type: Boolean, default: false },
    items: { type: Array as PropType<readonly CommandItem[]>, required: true },
    placeholder: { type: String, default: '输入命令或搜索关键字…' },
    emptyText: { type: String, default: '未找到匹配的命令' },
    width: { type: Number, default: 540 },
    /** 自定义遮罩样式（传空串 '' 可去除全屏暗色黑幕，保持清爽点击外部收起） */
    backdropClass: { type: String, default: undefined },
    /** 锚点浮层 X 坐标（传入 anchorX / anchorY 时切换为对标 Rex 的顶栏锚点下拉菜单形态，带 pop 微弹进出场） */
    anchorX: { type: Number, default: undefined },
    /** 锚点浮层 Y 坐标 */
    anchorY: { type: Number, default: undefined },
    /** 是否展示底部快捷键操作栏 */
    showFooter: { type: Boolean, default: false },
    /** 上下键游走高亮项时触发实时预览（如主题实时预览），关闭未确认时回调 null */
    onPreview: { type: Function as PropType<(item: CommandItem | null) => void>, default: undefined },
  },
  emits: ['update:open', 'select', 'close'],
  setup(p, { emit }) {
    const vp = useViewport();
    const query = shallowRef('');
    const cursor = shallowRef(0);
    const inputRef = ref<InputHandle | null>(null);
    let committed = false;

    const ranked = computed(() => {
      const q = query.value.trim();
      if (!q) return p.items.filter(x => !x.disabled || true);
      return p.items
        .map(item => ({
          item,
          score: scoreFuzzyMatch(q, item.label, [
            ...(item.group ? [item.group] : []),
            ...(item.subtitle ? [item.subtitle] : []),
            ...(item.keywords ?? []),
          ]),
        }))
        .filter(x => x.score > 0)
        .sort((a, b) => b.score - a.score)
        .map(x => x.item);
    });

    const close = () => {
      if (!committed) p.onPreview?.(null);
      emit('update:open', false);
      emit('close');
    };

    const pick = (it: CommandItem) => {
      if (it.disabled) return;
      committed = true;
      emit('select', it);
      it.onSelect?.();
      emit('update:open', false);
      emit('close');
    };

    const step = (dir: 1 | -1) => {
      const list = ranked.value;
      if (!list.length) return;
      let idx = cursor.value;
      for (let i = 0; i < list.length; i++) {
        idx = (idx + dir + list.length) % list.length;
        if (!list[idx]?.disabled) {
          cursor.value = idx;
          p.onPreview?.(list[idx] ?? null);
          return;
        }
      }
    };

    watch(
      () => p.open,
      async now => {
        if (now) {
          committed = false;
          query.value = '';
          cursor.value = 0;
          await nextTick();
          void inputRef.value?.focus();
          if (ranked.value[0]) p.onPreview?.(ranked.value[0]);
        }
      },
    );

    return () => {
      const list = ranked.value;
      const rows: VNodeChild[] = [];
      let lastGroup = '';
      list.forEach((it, idx) => {
        if (it.group && it.group !== lastGroup && !query.value.trim()) {
          lastGroup = it.group;
          rows.push(
            h('view', { key: `grp-${it.group}`, class: 'px-8 pt-6 pb-2' }, [
              h('text', { class: 'text-11 bold text-muted' }, it.group),
            ]),
          );
        }
        const active = idx === cursor.value;
        rows.push(
          h('view', {
            key: it.id,
            role: 'button',
            ariaLabel: it.label,
            class: `row items-center justify-between gap-8 px-10 h-32 rounded-6 ${it.disabled ? 'text-muted' : active ? 'bg-select' : ''}`,
            hoverClass: it.disabled ? undefined : 'bg-control',
            onMouseenter: () => {
              if (!it.disabled) {
                cursor.value = idx;
                p.onPreview?.(it);
              }
            },
            onClick: (e: ClickEvent) => { e.stopPropagation(); pick(it); },
          }, [
            h('view', { class: 'row items-center gap-8 grow' }, [
              it.icon
                ? h(UiIcon, { name: it.icon, size: 14, class: active ? 'text-accent' : 'text-muted' })
                : null,
              h('view', { class: 'row items-center gap-6 grow' }, [
                h('text', { class: `text-13 ${active ? 'bold text-accent' : it.disabled ? 'text-muted' : 'text-text'} ellipsis` }, it.label),
                it.subtitle ? h('text', { class: 'text-11 text-muted ellipsis' }, it.subtitle) : null,
              ]),
            ]),
            h('view', { class: 'row items-center gap-6' }, [
              it.badge ? h(Badge, { label: it.badge, tone: active ? 'accent' : 'neutral' }) : null,
              it.shortcut ? h(Kbd, { shortcut: it.shortcut }) : null,
            ]),
          ]),
        );
      });

      const panelContent = (): VNodeChild[] => [
        h('view', { class: 'row items-center gap-8 px-12 h-40' }, [
          h(UiIcon, { name: 'search', size: 15, class: 'text-muted' }),
          h(Input, {
            ref: inputRef as any,
            modelValue: query.value,
            placeholder: p.placeholder,
            ariaLabel: p.placeholder,
            class: 'grow h-34 bg-transparent border-0 text-13',
            'onUpdate:modelValue': (v: string) => {
              query.value = v;
              cursor.value = 0;
              const first = ranked.value[0];
              if (first) p.onPreview?.(first);
            },
            onEnter: () => {
              const cur = list[cursor.value];
              if (cur && !cur.disabled) pick(cur);
            },
            onKeydown: e => {
              if (e.key === 'ArrowDown') { e.stopPropagation(); step(1); }
              else if (e.key === 'ArrowUp') { e.stopPropagation(); step(-1); }
            },
          }),
          h(Kbd, { shortcut: 'Esc' }),
        ]),
        h('view', { class: 'h-1 bg-line' }),
        list.length === 0
          ? h('view', { class: 'row items-center justify-center py-24' }, [
              h('text', { class: 'text-12 text-muted' }, p.emptyText),
            ])
          : h('scroll', { class: 'col p-6 gap-2', style: { height: Math.min(336, rows.length * 33 + 12) } }, rows),
        ...(p.showFooter
          ? [
              h('view', { class: 'h-1 bg-line' }),
              h('view', { class: 'row items-center justify-end gap-12 px-12 h-30 bg-surface' }, [
                h('view', { class: 'row items-center gap-4' }, [
                  h('text', { class: 'text-11 text-muted' }, '选择'),
                  h(Kbd, { shortcut: '↑↓' }),
                ]),
                h('view', { class: 'row items-center gap-4' }, [
                  h('text', { class: 'text-11 text-muted' }, '执行'),
                  h(Kbd, { shortcut: '↵' }),
                ]),
              ]),
            ]
          : []),
      ];

      if (p.anchorX !== undefined && p.anchorY !== undefined) {
        const cardW = Math.min(p.width, Math.max(240, (vp.width || 960) - 20));
        const clampedX = Math.max(10, Math.min(p.anchorX, Math.max(10, (vp.width || 960) - cardW - 10)));
        return h(Overlay, {
          open: p.open,
          x: clampedX,
          y: Math.max(8, p.anchorY),
          backdrop: true,
          backdropClass: p.backdropClass ?? '',
          transition: 'pop',
          duration: { enter: 135, leave: 95 },
          easing: 'ease-out',
          'onUpdate:open': (v: boolean) => { if (!v) close(); },
        }, {
          default: () => h('view', {
            class: 'col gap-0 p-0 rounded-12 border-1 border-line bg-panel shadow-lg',
            style: { width: cardW },
          }, panelContent()),
        });
      }

      return h(Dialog, {
        open: p.open,
        width: p.width,
        showClose: false,
        autoFocus: false,
        ...(p.backdropClass !== undefined ? { backdropClass: p.backdropClass } : {}),
        transition: 'scale',
        duration: { enter: 145, leave: 105 },
        easing: 'ease-out',
        class: 'col gap-0 p-0 rounded-12 border-1 border-line bg-panel shadow-lg',
        'onUpdate:open': (v: boolean) => { if (!v) close(); },
      }, {
        default: panelContent,
      });
    };
  },
});

export type SheetSide = 'left' | 'right' | 'bottom';

export const Sheet = /* @__PURE__ */ defineComponent({
  name: 'Sheet',
  props: {
    open: { type: Boolean, default: false },
    side: { type: String as PropType<SheetSide>, default: 'right' },
    title: { type: String, default: undefined },
    description: { type: String, default: undefined },
    size: { type: Number, default: 340 },
    closeOnBackdrop: { type: Boolean, default: true },
    closeOnEscape: { type: Boolean, default: true },
    class: { type: null as unknown as PropType<any>, default: undefined },
  },
  emits: ['update:open', 'close'],
  slots: Object as SlotsType<{
    default?: { close: () => void };
    footer?: { close: () => void };
  }>,
  setup(p, { emit, slots }) {
    const vp = useViewport();
    const close = () => {
      emit('update:open', false);
      emit('close');
    };
    return () => {
      const isBottom = p.side === 'bottom';
      const w = isBottom ? vp.width : Math.min(p.size, Math.max(220, vp.width - 32));
      const hgt = isBottom ? Math.min(p.size, Math.max(180, vp.height - 48)) : vp.height;
      const x = p.side === 'right' ? Math.max(0, vp.width - w) : 0;
      const y = isBottom ? Math.max(0, vp.height - hgt) : 0;
      const preset = isBottom ? 'drawer-bottom' : p.side === 'left' ? 'drawer-left' : 'drawer-right';
      return h(Overlay, {
        open: p.open,
        x,
        y,
        backdrop: true,
        backdropClass: 'bg-#0f172a66',
        closeOnBackdrop: p.closeOnBackdrop,
        closeOnEscape: p.closeOnEscape,
        transition: preset,
        duration: { enter: 185, leave: 130 },
        easing: 'ease-out',
        'onUpdate:open': (v: boolean) => { if (!v) close(); },
      }, {
        default: () =>
          h('view', {
            class: `col justify-between p-16 gap-12 border-1 border-line bg-panel ${p.class ?? ''}`,
            style: { width: w, height: hgt },
          }, [
            h('view', { class: 'col gap-10 grow' }, [
              h('view', { class: 'row items-start justify-between gap-8' }, [
                h('view', { class: 'col gap-3 grow' }, [
                  p.title ? h('text', { class: 'text-14 bold text-text' }, p.title) : null,
                  p.description ? h('text', { class: 'text-12 text-muted wrap' }, p.description) : null,
                ]),
                h('view', {
                  role: 'button',
                  ariaLabel: '关闭抽屉',
                  class: 'row items-center justify-center w-24 h-24 rounded-5 bg-control border-1 border-line',
                  hoverClass: 'bg-panel border-accent',
                  onClick: () => close(),
                }, [h(UiIcon, { name: 'close', size: 12, class: 'text-muted' })]),
              ]),
              h('view', { class: 'h-1 bg-line' }),
              h('scroll', { class: 'col gap-10 grow' }, slots.default?.({ close })),
            ]),
            slots.footer
              ? h('view', { class: 'row items-center justify-end gap-8 pt-8' }, slots.footer({ close }))
              : null,
          ]),
      });
    };
  },
});

export const AlertDialog = /* @__PURE__ */ defineComponent({
  name: 'AlertDialog',
  props: {
    open: { type: Boolean, default: false },
    title: { type: String, required: true },
    description: { type: String, default: undefined },
    confirmLabel: { type: String, default: '确认' },
    cancelLabel: { type: String, default: '取消' },
    destructive: { type: Boolean, default: false },
    width: { type: Number, default: 400 },
  },
  emits: ['update:open', 'confirm', 'cancel'],
  setup(p, { emit }) {
    const cancel = () => {
      emit('update:open', false);
      emit('cancel');
    };
    const confirm = () => {
      emit('confirm');
      emit('update:open', false);
    };
    return () =>
      h(Dialog, {
        open: p.open,
        title: p.title,
        description: p.description,
        width: p.width,
        showClose: false,
        closeOnBackdrop: false,
        'onUpdate:open': (v: boolean) => { if (!v) cancel(); },
      }, {
        footer: () => [
          h(UiButton, { variant: 'outline', size: 'sm', label: p.cancelLabel, onClick: cancel }),
          h(UiButton, {
            variant: p.destructive ? 'destructive' : 'primary',
            size: 'sm',
            label: p.confirmLabel,
            onClick: confirm,
          }),
        ],
      });
  },
});

export interface ToastEntry {
  readonly id: number;
  readonly title: string;
  readonly description?: string;
  readonly tone: UiTone;
  readonly durationMs: number;
}

export interface ToastInput {
  readonly title: string;
  readonly description?: string;
  readonly tone?: UiTone;
  readonly durationMs?: number;
}

const toastQueue = reactive<{ items: ToastEntry[] }>({ items: [] });
const toastTimers = new Map<number, ReturnType<typeof setTimeout>>();
let nextToastId = 1;

function dismissToast(id: number): void {
  const timer = toastTimers.get(id);
  if (timer) {
    clearTimeout(timer);
    toastTimers.delete(id);
  }
  const idx = toastQueue.items.findIndex(x => x.id === id);
  if (idx >= 0) toastQueue.items.splice(idx, 1);
}

function pushToast(input: ToastInput): number {
  const id = nextToastId++;
  const entry: ToastEntry = {
    id,
    title: input.title,
    description: input.description,
    tone: input.tone ?? 'info',
    durationMs: input.durationMs ?? 3200,
  };
  toastQueue.items.push(entry);
  if (toastQueue.items.length > 5) {
    const oldest = toastQueue.items[0];
    if (oldest) dismissToast(oldest.id);
  }
  if (entry.durationMs > 0) {
    const t = setTimeout(() => dismissToast(id), entry.durationMs);
    toastTimers.set(id, t);
  }
  return id;
}

export function useToast() {
  return {
    items: toastQueue.items,
    show: (input: ToastInput) => pushToast(input),
    info: (title: string, description?: string) => pushToast({ title, description, tone: 'info' }),
    success: (title: string, description?: string) => pushToast({ title, description, tone: 'success' }),
    warning: (title: string, description?: string) => pushToast({ title, description, tone: 'warning' }),
    error: (title: string, description?: string) => pushToast({ title, description, tone: 'danger', durationMs: 4800 }),
    dismiss: dismissToast,
    clear: () => {
      for (const t of toastTimers.values()) clearTimeout(t);
      toastTimers.clear();
      toastQueue.items.splice(0, toastQueue.items.length);
    },
  };
}

export const ToastHost = /* @__PURE__ */ defineComponent({
  name: 'ToastHost',
  props: {
    width: { type: Number, default: 300 },
  },
  setup(p) {
    const vp = useViewport();
    return () => {
      if (!toastQueue.items.length) return null;
      const w = Math.min(p.width, Math.max(200, vp.width - 24));
      const estH = toastQueue.items.length * 56;
      const x = Math.max(12, vp.width - w - 16);
      const y = Math.max(12, vp.height - estH - 18);
      return h(Overlay, {
        open: true,
        x,
        y,
        backdrop: false,
        closeOnEscape: false,
      }, {
        default: () =>
          h('view', { class: 'col gap-8', style: { width: w } },
            toastQueue.items.map(t => {
              const cls = toneSurfaceClass(t.tone);
              return h(KuawTransition, {
                key: t.id,
                preset: 'slide-up',
                easing: 'ease-out',
                duration: 165,
                appear: true,
              }, {
                default: () =>
                  h('view', {
                    class: `row items-start justify-between gap-8 p-10 rounded-7 border-1 ${cls}`,
                  }, [
                    h('view', { class: 'col gap-2 grow' }, [
                      h('text', { class: 'text-12 bold' }, t.title),
                      t.description ? h('text', { class: 'text-11 text-text wrap' }, t.description) : null,
                    ]),
                    h('view', {
                      role: 'button',
                      ariaLabel: '关闭通知',
                      class: 'row items-center justify-center w-18 h-18 rounded-4',
                      hoverClass: 'bg-control',
                      onClick: () => dismissToast(t.id),
                    }, [h(UiIcon, { name: 'close', size: 11 })]),
                  ]),
              });
            }),
          ),
      });
    };
  },
});
