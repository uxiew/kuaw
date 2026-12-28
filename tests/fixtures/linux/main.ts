// Linux 桌面实测的被测应用。它把自己看到的一切写进 /tmp/state.json，测试在外面发真的键鼠事件，再来核对。
import { defineComponent, h, onMounted, ref, shallowRef, Teleport } from 'vue';
import {
  createApp, defineTheme, fs, Input, pty, ScrollView, setTheme, Split, Terminal, Text, useHotkey, useTray, useViewport, View, Window, windowControl,
  type InputHandle, type NodeHandle, type TerminalHandle,
} from '@kuaw/vue';

defineTheme('probe', { page: '#123456', page2: '#563412', text: '#ffffff', field: '#203040', line: '#405060', accent: '#6080a0', muted: '#8090a0' });
setTheme('probe');

const TERM_THEME = { background: '#101010', foreground: '#ffffff', cursor: '#00ff00' };
const APP_KEYS = ['F9', 'F10'];

const side = { w: 0, h: 0, typed: '', log: [] as string[], input: shallowRef<InputHandle>() };
/** 第二个窗口里的东西：自己的视口、输入框，和一块给终端落脚的地方 */
const Side = defineComponent({
  props: { spot: { type: Function, required: true } },
  setup(p) {
    const vp = useViewport(), typed = ref('');
    return () => {
      side.w = vp.width; side.h = vp.height;
      return h(View, { class: 'col grow p-6 gap-6 bg-page2' }, () => [
        h(Input, { ref: side.input, modelValue: typed.value, 'onUpdate:modelValue': (v: string) => { side.typed = typed.value = v; }, class: 'w-200 h-28 px-8 bg-field' }),
        h(View, { ref: p.spot as never, class: 'col grow' }),
      ]);
    };
  },
});

const App = defineComponent({
  setup() {
    const two = ref(false), away = ref(false), spot = shallowRef<NodeHandle>();
    const vp = useViewport(), typed = ref(''), keys: string[] = [], pane = ref(0);
    const term = shallowRef<TerminalHandle>(), list = shallowRef<NodeHandle>(), input = shallowRef<InputHandle>();
    let scrollTop = 0, last = '';
    const say = (k: string, run?: () => unknown) => useHotkey(k, e => { e.stopPropagation(); keys.push(k); void run?.(); }, { allowInInput: true });
    say('F9', () => windowControl.setBounds({ width: 1100, height: 700 }));
    say('F10', () => windowControl.setBounds({ width: 600, height: 400 }));
    say('Ctrl+Shift+K');
    useHotkey('Ctrl+Shift+N', () => { two.value = !two.value; }, { allowInInput: true, global: true });
    useHotkey('Ctrl+Shift+M', () => { away.value = !away.value; }, { allowInInput: true, global: true });
    useTray({ title: 'probe', closeToTray: true }); // 还没有托盘的桌面上，关窗也得真的退出

    const report = async () => {
      const meta = (await pty.list()).find(p => p.id === pane.value);
      const s = JSON.stringify({
        w: vp.width, h: vp.height, json: JSON.parse('[1.5,-0.25e1]'), typed: typed.value, keys, scrollTop,
        term: await term.value?.measure(), list: await list.value?.measure(), input: await input.value?.measure(),
        screen: await pty.capture(pane.value, { trim: true }), back: meta?.scrollOffset, cols: meta?.cols, rows: meta?.rows, cwd: meta?.cwd, fg: meta?.foreground,
        two: two.value, w2: side.w, h2: side.h, typed2: side.typed, log2: side.log, input2: two.value ? await side.input.value?.measure() : null,
      });
      if (s !== last) fs.writeText('/tmp/state.json', last = s);
    };
    const timer = setInterval(() => void report(), 60);
    say('Ctrl+Shift+Q', () => clearInterval(timer)); // 量空闲开销之前先让它自己安静下来

    onMounted(async () => { pane.value = (await pty.spawn({ shell: '/bin/bash', cwd: '/root', typeAtPrompt: 'cd /usr/share' })).id; });
    return () => h(View, { class: 'col grow p-6 gap-6 bg-page' }, () => [
      h(Input, { ref: input, modelValue: typed.value, 'onUpdate:modelValue': (v: string) => { typed.value = v; }, class: 'w-300 h-28 px-8 bg-field' }),
      h(Split, { size: 0.5, min: 50, minSecond: 50, barSize: 2, class: 'grow' }, {
        first: () => h(View, { class: 'col grow' }, () => [ // 终端平时待在这里，按 Ctrl+Shift+M 整个搬到第二个窗口
          h(Teleport as never, { to: spot.value, disabled: !(away.value && spot.value) }, [
            pane.value ? h(Terminal, { ref: term, paneId: pane.value, class: 'grow', autofocus: true, theme: TERM_THEME, appKeys: APP_KEYS }) : null,
          ]),
        ]),
        second: () => h(View, { ref: list, class: 'col grow' }, () => [ // 要返回数组：只返回一个节点的话 Vue 当成没有子节点
          h(ScrollView, { class: 'col grow', onScroll: (v: number) => { scrollTop = v; } }, () => Array.from({ length: 100 }, (_, i) => h(Text, { key: i }, () => `第 ${i} 行`))),
        ]),
      }),
      two.value ? h(Window, {
        title: 'Probe2', width: 400, height: 300, minWidth: 200, minHeight: 160, class: 'col',
        onClose: () => { side.log.push('close'); two.value = away.value = false; }, onFocus: () => side.log.push('focus'), onBlur: () => side.log.push('blur'),
      }, () => h(Side, { spot: (el: NodeHandle | null) => { spot.value = el ?? undefined; } })) : null,
    ]);
  },
});
createApp(App).mount();
