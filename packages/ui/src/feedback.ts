// @kuaw/ui 编程式全局反馈组合式 API 与承载宿主（对标 Naive UI / fuckmp-ui 静态反馈五件套）：
// - useMessage()       : 轻量消息提示（复用 ToastHost，兼容 fuckmp-ui / Naive UI 调用习惯）
// - useDialog()        : Promise 化模态确认与单行输入对话框（配 <DialogHost />）
// - useNotification()  : 右上角堆叠富通知卡片，支持标题、正文、时间戳与动作按钮（配 <NotificationHost />）
// - useLoadingBar()    : 窗口顶边极细异步加载进度条（配 <LoadingBarHost />）
import {
  defineComponent,
  h,
  nextTick,
  reactive,
  ref,
  shallowRef,
} from '@vue/runtime-core';
import {
  Dialog,
  Input,
  KuawTransition,
  Overlay,
  useViewport,
  type ClickEvent,
  type InputHandle,
} from '@kuaw/vue';
import { UiButton } from './forms.ts';
import { UiIcon, type UiIconName } from './icons.ts';
import { useToast } from './overlays.ts';
import { ensureUiTokens, toneDotClass, toneSurfaceClass, type UiTone } from './tokens.ts';

// ---------- 1. useMessage（对标 fuckmp-ui / Naive UI useMessage） ----------
export interface MessageOptions {
  readonly description?: string;
  readonly durationMs?: number;
}

export function useMessage() {
  const toast = useToast();
  return {
    info: (title: string, opts?: MessageOptions) =>
      toast.show({ title, description: opts?.description, tone: 'info', durationMs: opts?.durationMs }),
    success: (title: string, opts?: MessageOptions) =>
      toast.show({ title, description: opts?.description, tone: 'success', durationMs: opts?.durationMs }),
    warning: (title: string, opts?: MessageOptions) =>
      toast.show({ title, description: opts?.description, tone: 'warning', durationMs: opts?.durationMs }),
    error: (title: string, opts?: MessageOptions) =>
      toast.show({ title, description: opts?.description, tone: 'danger', durationMs: opts?.durationMs ?? 4800 }),
    loading: (title: string, opts?: MessageOptions) =>
      toast.show({ title, description: opts?.description, tone: 'accent', durationMs: opts?.durationMs ?? 0 }),
    destroy: toast.dismiss,
    destroyAll: toast.clear,
  };
}

// ---------- 2. useDialog + <DialogHost /> ----------
export interface DialogConfirmOptions {
  readonly title: string;
  readonly content?: string;
  readonly positiveText?: string;
  readonly negativeText?: string;
  readonly tone?: UiTone;
  readonly destructive?: boolean;
  readonly width?: number;
}

export interface DialogPromptOptions extends DialogConfirmOptions {
  readonly defaultValue?: string;
  readonly placeholder?: string;
}

interface ActiveDialogTask {
  readonly id: number;
  readonly kind: 'confirm' | 'prompt';
  readonly title: string;
  readonly content?: string;
  readonly positiveText: string;
  readonly negativeText?: string;
  readonly tone: UiTone;
  readonly destructive: boolean;
  readonly width: number;
  readonly placeholder?: string;
  readonly defaultValue: string;
  readonly resolve: (value: any) => void;
}

const dialogQueue = reactive<{ tasks: ActiveDialogTask[] }>({ tasks: [] });
let nextDialogId = 1;

function enqueueDialog<T>(task: Omit<ActiveDialogTask, 'id' | 'resolve'>): Promise<T> {
  return new Promise<T>(resolve => {
    dialogQueue.tasks.push({ ...task, id: nextDialogId++, resolve });
  });
}

export function useDialog() {
  return {
    confirm: (opts: DialogConfirmOptions) =>
      enqueueDialog<boolean>({
        kind: 'confirm',
        title: opts.title,
        content: opts.content,
        positiveText: opts.positiveText ?? '确认',
        negativeText: opts.negativeText ?? '取消',
        tone: opts.tone ?? 'accent',
        destructive: opts.destructive ?? opts.tone === 'danger',
        width: opts.width ?? 400,
        defaultValue: '',
      }),
    warning: (opts: DialogConfirmOptions) =>
      enqueueDialog<boolean>({
        kind: 'confirm',
        title: opts.title,
        content: opts.content,
        positiveText: opts.positiveText ?? '继续',
        negativeText: opts.negativeText ?? '取消',
        tone: 'warning',
        destructive: opts.destructive ?? false,
        width: opts.width ?? 400,
        defaultValue: '',
      }),
    error: (opts: DialogConfirmOptions) =>
      enqueueDialog<boolean>({
        kind: 'confirm',
        title: opts.title,
        content: opts.content,
        positiveText: opts.positiveText ?? '知道了',
        negativeText: opts.negativeText,
        tone: 'danger',
        destructive: opts.destructive ?? true,
        width: opts.width ?? 400,
        defaultValue: '',
      }),
    info: (opts: DialogConfirmOptions) =>
      enqueueDialog<boolean>({
        kind: 'confirm',
        title: opts.title,
        content: opts.content,
        positiveText: opts.positiveText ?? '确定',
        negativeText: opts.negativeText,
        tone: 'info',
        destructive: false,
        width: opts.width ?? 400,
        defaultValue: '',
      }),
    prompt: (opts: DialogPromptOptions) =>
      enqueueDialog<string | null>({
        kind: 'prompt',
        title: opts.title,
        content: opts.content,
        positiveText: opts.positiveText ?? '确定',
        negativeText: opts.negativeText ?? '取消',
        tone: opts.tone ?? 'accent',
        destructive: false,
        width: opts.width ?? 420,
        placeholder: opts.placeholder,
        defaultValue: opts.defaultValue ?? '',
      }),
    destroyAll: () => {
      while (dialogQueue.tasks.length) {
        const cur = dialogQueue.tasks.shift()!;
        cur.resolve(cur.kind === 'prompt' ? null : false);
      }
    },
  };
}

const DIALOG_TONE_ICON: Record<UiTone, UiIconName> = {
  neutral: 'info',
  accent: 'spark',
  info: 'info',
  success: 'checkCircle',
  warning: 'alertTriangle',
  danger: 'alertCircle',
};

export const DialogHost = /* @__PURE__ */ defineComponent({
  name: 'DialogHost',
  setup() {
    const draft = shallowRef('');
    const activeId = shallowRef(0);
    const inputRef = ref<InputHandle | null>(null);

    const finish = (ok: boolean) => {
      const cur = dialogQueue.tasks.shift();
      if (!cur) return;
      if (cur.kind === 'prompt') cur.resolve(ok ? draft.value : null);
      else cur.resolve(ok);
    };

    return () => {
      const cur = dialogQueue.tasks[0];
      if (!cur) return null;
      ensureUiTokens();
      if (activeId.value !== cur.id) {
        activeId.value = cur.id;
        draft.value = cur.defaultValue;
        if (cur.kind === 'prompt') {
          void nextTick(() => { void inputRef.value?.focus(); });
        }
      }
      return h(Dialog, {
        key: cur.id,
        open: true,
        width: cur.width,
        showClose: false,
        closeOnBackdrop: false,
        'onUpdate:open': (v: boolean) => { if (!v) finish(false); },
      }, {
        header: () =>
          h('view', { class: 'row items-center gap-8' }, [
            h(UiIcon, {
              name: DIALOG_TONE_ICON[cur.tone],
              size: 16,
              class: cur.tone === 'danger' ? 'text-danger' : cur.tone === 'warning' ? 'text-warning' : 'text-accent',
            }),
            h('text', { class: 'text-14 bold text-text grow ellipsis' }, cur.title),
          ]),
        default: () =>
          h('view', { class: 'col gap-10' }, [
            cur.content ? h('text', { class: 'text-12 text-muted wrap' }, cur.content) : null,
            cur.kind === 'prompt'
              ? h(Input, {
                  ref: inputRef as any,
                  modelValue: draft.value,
                  placeholder: cur.placeholder,
                  ariaLabel: cur.title,
                  class: 'h-30 px-8 rounded-6 bg-field border-1 border-line text-13',
                  'onUpdate:modelValue': (v: string) => { draft.value = v; },
                  onEnter: () => finish(true),
                })
              : null,
          ]),
        footer: () => [
          cur.negativeText
            ? h(UiButton, { variant: 'outline', size: 'sm', label: cur.negativeText, onClick: () => finish(false) })
            : null,
          h(UiButton, {
            variant: cur.destructive ? 'destructive' : 'primary',
            size: 'sm',
            label: cur.positiveText,
            onClick: () => finish(true),
          }),
        ],
      });
    };
  },
});

// ---------- 3. useNotification + <NotificationHost /> ----------
export interface NotificationInput {
  readonly title: string;
  readonly content?: string;
  readonly meta?: string;
  readonly tone?: UiTone;
  readonly icon?: UiIconName;
  readonly durationMs?: number;
  readonly actionLabel?: string;
  readonly onAction?: () => void;
}

export interface NotificationEntry extends NotificationInput {
  readonly id: number;
  readonly tone: UiTone;
  readonly durationMs: number;
}

const notifyState = reactive<{ items: NotificationEntry[] }>({ items: [] });
const notifyTimers = new Map<number, ReturnType<typeof setTimeout>>();
let nextNotifyId = 1;

function dismissNotification(id: number): void {
  const timer = notifyTimers.get(id);
  if (timer) {
    clearTimeout(timer);
    notifyTimers.delete(id);
  }
  const idx = notifyState.items.findIndex(x => x.id === id);
  if (idx >= 0) notifyState.items.splice(idx, 1);
}

function createNotification(input: NotificationInput): number {
  const id = nextNotifyId++;
  const entry: NotificationEntry = {
    ...input,
    id,
    tone: input.tone ?? 'info',
    durationMs: input.durationMs ?? 4500,
  };
  notifyState.items.unshift(entry);
  if (notifyState.items.length > 5) {
    const tail = notifyState.items.at(-1);
    if (tail) dismissNotification(tail.id);
  }
  if (entry.durationMs > 0) {
    notifyTimers.set(id, setTimeout(() => dismissNotification(id), entry.durationMs));
  }
  return id;
}

export function useNotification() {
  return {
    items: notifyState.items,
    create: createNotification,
    info: (input: Omit<NotificationInput, 'tone'> | string) =>
      createNotification(typeof input === 'string' ? { title: input, tone: 'info' } : { ...input, tone: 'info' }),
    success: (input: Omit<NotificationInput, 'tone'> | string) =>
      createNotification(typeof input === 'string' ? { title: input, tone: 'success' } : { ...input, tone: 'success' }),
    warning: (input: Omit<NotificationInput, 'tone'> | string) =>
      createNotification(typeof input === 'string' ? { title: input, tone: 'warning' } : { ...input, tone: 'warning' }),
    error: (input: Omit<NotificationInput, 'tone'> | string) =>
      createNotification(typeof input === 'string' ? { title: input, tone: 'danger', durationMs: 6000 } : { ...input, tone: 'danger', durationMs: input.durationMs ?? 6000 }),
    destroy: dismissNotification,
    destroyAll: () => {
      for (const t of notifyTimers.values()) clearTimeout(t);
      notifyTimers.clear();
      notifyState.items.splice(0, notifyState.items.length);
    },
  };
}

export const NotificationHost = /* @__PURE__ */ defineComponent({
  name: 'NotificationHost',
  props: {
    width: { type: Number, default: 336 },
    topOffset: { type: Number, default: 44 },
  },
  setup(p) {
    const vp = useViewport();
    return () => {
      if (!notifyState.items.length) return null;
      ensureUiTokens();
      const w = Math.min(p.width, Math.max(220, vp.width - 24));
      const x = Math.max(12, vp.width - w - 16);
      const y = Math.max(12, p.topOffset);
      return h(Overlay, {
        open: true,
        x,
        y,
        backdrop: false,
        closeOnEscape: false,
      }, {
        default: () =>
          h('view', { class: 'col gap-8', style: { width: w } },
            notifyState.items.map(item =>
              h(KuawTransition, {
                key: item.id,
                preset: 'slide-left',
                easing: 'spring',
                duration: 180,
                appear: true,
              }, {
                default: () =>
                  h('view', {
                    class: 'col gap-6 p-12 rounded-8 border-1 border-line bg-panel shadow-md',
                  }, [
                    h('view', { class: 'row items-start justify-between gap-8' }, [
                      h('view', { class: 'row items-center gap-7 grow' }, [
                        h(UiIcon, {
                          name: item.icon ?? DIALOG_TONE_ICON[item.tone],
                          size: 15,
                          class: toneSurfaceClass(item.tone).split(' ').find(c => c.startsWith('text-')) ?? 'text-accent',
                        }),
                        h('text', { class: 'text-13 bold text-text grow ellipsis' }, item.title),
                      ]),
                      h('view', {
                        role: 'button',
                        ariaLabel: '关闭通知卡片',
                        class: 'row items-center justify-center w-18 h-18 rounded-4',
                        hoverClass: 'bg-control',
                        onClick: () => dismissNotification(item.id),
                      }, [h(UiIcon, { name: 'close', size: 11, class: 'text-muted' })]),
                    ]),
                    item.content ? h('text', { class: 'text-12 text-muted wrap' }, item.content) : null,
                    item.meta || item.actionLabel
                      ? h('view', { class: 'row items-center justify-between pt-2' }, [
                          item.meta ? h('text', { class: 'text-10 mono text-muted' }, item.meta) : h('view'),
                          item.actionLabel
                            ? h('view', {
                                role: 'button',
                                ariaLabel: item.actionLabel,
                                class: 'px-8 h-22 row items-center rounded-4 bg-select border-1 border-accent',
                                hoverClass: 'bg-control',
                                onClick: (e: ClickEvent) => {
                                  e.stopPropagation();
                                  item.onAction?.();
                                  dismissNotification(item.id);
                                },
                              }, [h('text', { class: 'text-11 bold text-accent' }, item.actionLabel)])
                            : null,
                        ])
                      : null,
                  ]),
              }),
            ),
          ),
      });
    };
  },
});

// ---------- 4. useLoadingBar + <LoadingBarHost /> ----------
const loadingBarState = reactive({
  visible: false,
  percent: 0,
  tone: 'accent' as 'accent' | 'danger',
});
let loadingTickTimer: ReturnType<typeof setInterval> | null = null;
let loadingHideTimer: ReturnType<typeof setTimeout> | null = null;

function clearLoadingTimers(): void {
  if (loadingTickTimer) { clearInterval(loadingTickTimer); loadingTickTimer = null; }
  if (loadingHideTimer) { clearTimeout(loadingHideTimer); loadingHideTimer = null; }
}

export function useLoadingBar() {
  return {
    start: () => {
      clearLoadingTimers();
      loadingBarState.tone = 'accent';
      loadingBarState.percent = 18;
      loadingBarState.visible = true;
      loadingTickTimer = setInterval(() => {
        if (loadingBarState.percent < 88) {
          loadingBarState.percent = Math.min(88, loadingBarState.percent + Math.max(2, Math.round((90 - loadingBarState.percent) * 0.14)));
        }
      }, 180);
    },
    set: (percent: number) => {
      loadingBarState.visible = true;
      loadingBarState.percent = Math.max(0, Math.min(100, Math.round(percent)));
    },
    finish: () => {
      clearLoadingTimers();
      loadingBarState.tone = 'accent';
      loadingBarState.percent = 100;
      loadingBarState.visible = true;
      loadingHideTimer = setTimeout(() => {
        loadingBarState.visible = false;
        loadingBarState.percent = 0;
      }, 220);
    },
    error: () => {
      clearLoadingTimers();
      loadingBarState.tone = 'danger';
      loadingBarState.percent = 100;
      loadingBarState.visible = true;
      loadingHideTimer = setTimeout(() => {
        loadingBarState.visible = false;
        loadingBarState.percent = 0;
      }, 420);
    },
  };
}

export const LoadingBarHost = /* @__PURE__ */ defineComponent({
  name: 'LoadingBarHost',
  props: {
    height: { type: Number, default: 2 },
  },
  setup(p) {
    const vp = useViewport();
    return () => {
      if (!loadingBarState.visible) return null;
      ensureUiTokens();
      const barW = Math.max(8, Math.round((vp.width * loadingBarState.percent) / 100));
      return h(Overlay, {
        open: true,
        x: 0,
        y: 0,
        backdrop: false,
        closeOnEscape: false,
      }, {
        default: () =>
          h('view', {
            ariaHidden: true,
            class: toneDotClass(loadingBarState.tone),
            style: { width: barW, height: Math.max(2, p.height) },
          }),
      });
    };
  },
});
