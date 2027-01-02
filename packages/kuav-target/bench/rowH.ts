// @kuaw/ui 里组件现在的写法：手写渲染函数，类名运行时拼
import { defineComponent, h } from 'vue';
export const RowH = defineComponent({
  name: 'RowH',
  props: { title: { type: String, required: true }, sub: { type: String, required: true }, tag: { type: String, required: true }, on: { type: Boolean, default: false }, letter: { type: String, required: true }, class: { type: null as any, default: undefined } },
  setup(p) {
    return () => h('view', { class: `row items-center gap-12 h-64 px-12 ${p.class ?? ''}` }, [
      h('view', { class: 'row items-center justify-center w-42 h-42 rounded-11 bg-#2f7d5b' }, [h('text', { class: 'text-18 bold text-#ffffff' }, p.letter)]),
      h('view', { class: 'col gap-3 grow' }, [h('text', { class: 'text-15 bold text-#0f172a' }, p.title), h('text', { class: 'text-12 text-#64748b' }, p.sub)]),
      h('view', { class: `row items-center px-8 h-20 rounded-10 border-1 ${p.on ? 'bg-#dbeafe border-#2563eb' : 'bg-#f1f5f9 border-#d8dfe8'}` }, [h('text', { class: 'text-11 bold text-#0f172a' }, p.tag)]),
    ]);
  },
});
