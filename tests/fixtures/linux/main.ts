// Linux 桌面实测的被测应用。它把自己看到的一切写进 /tmp/state.json，测试在外面发真的键鼠事件，再来核对。
import { defineComponent, h, onMounted, ref, shallowRef } from 'vue';
import {
  createApp, defineTheme, fs, Input, pty, ScrollView, setTheme, Split, Terminal, Text, useHotkey, useTray, useViewport, View, windowControl,
  type InputHandle, type NodeHandle, type TerminalHandle,
} from '@kuaw/vue';

defineTheme('probe', { page: '#123456', text: '#ffffff', field: '#203040', line: '#405060', accent: '#6080a0', muted: '#8090a0' });
setTheme('probe');

const TERM_THEME = { background: '#101010', foreground: '#ffffff', cursor: '#00ff00' };
const APP_KEYS = ['F9', 'F10'];

const App = defineComponent({
  setup() {
    const vp = useViewport(), typed = ref(''), keys: string[] = [], pane = ref(0);
    const term = shallowRef<TerminalHandle>(), list = shallowRef<NodeHandle>(), input = shallowRef<InputHandle>();
    let scrollTop = 0, last = '';
    const say = (k: string, run?: () => unknown) => useHotkey(k, e => { e.stopPropagation(); keys.push(k); void run?.(); }, { allowInInput: true });
    say('F9', () => windowControl.setBounds({ width: 1100, height: 700 }));
    say('F10', () => windowControl.setBounds({ width: 600, height: 400 }));
    say('Ctrl+Shift+K');
    useTray({ title: 'probe', closeToTray: true }); // 还没有托盘的桌面上，关窗也得真的退出

    const report = async () => {
      const meta = (await pty.list()).find(p => p.id === pane.value);
      const s = JSON.stringify({
        w: vp.width, h: vp.height, json: JSON.parse('[1.5,-0.25e1]'), typed: typed.value, keys, scrollTop,
        term: await term.value?.measure(), list: await list.value?.measure(), input: await input.value?.measure(),
        screen: await pty.capture(pane.value, { trim: true }), back: meta?.scrollOffset, cols: meta?.cols, rows: meta?.rows, cwd: meta?.cwd, fg: meta?.foreground,
      });
      if (s !== last) fs.writeText('/tmp/state.json', last = s);
    };
    const timer = setInterval(() => void report(), 60);
    say('Ctrl+Shift+Q', () => clearInterval(timer)); // 量空闲开销之前先让它自己安静下来

    onMounted(async () => { pane.value = (await pty.spawn({ shell: '/bin/bash', cwd: '/root', typeAtPrompt: 'cd /usr/share' })).id; });
    return () => h(View, { class: 'col grow p-6 gap-6 bg-page' }, () => [
      h(Input, { ref: input, modelValue: typed.value, 'onUpdate:modelValue': (v: string) => { typed.value = v; }, class: 'w-300 h-28 px-8 bg-field' }),
      h(Split, { size: 0.5, min: 50, minSecond: 50, barSize: 2, class: 'grow' }, {
        first: () => (pane.value ? h(Terminal, { ref: term, paneId: pane.value, class: 'grow', autofocus: true, theme: TERM_THEME, appKeys: APP_KEYS }) : null),
        second: () => h(View, { ref: list, class: 'col grow' }, () => [ // 要返回数组：只返回一个节点的话 Vue 当成没有子节点
          h(ScrollView, { class: 'col grow', onScroll: (v: number) => { scrollTop = v; } }, () => Array.from({ length: 100 }, (_, i) => h(Text, { key: i }, () => `第 ${i} 行`))),
        ]),
      }),
    ]);
  },
});
createApp(App).mount();
