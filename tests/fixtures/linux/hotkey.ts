// Linux 全局热键实测的被测应用。要登记哪些键、结果写到哪，由环境变量给；按中第一个键会把第二个换成 Ctrl+Alt+Y。
import { defineComponent, h, ref, watchEffect } from 'vue';
import { createApp, defineTheme, fs, os, registerGlobalHotkey, setTheme, View } from '@kuaw/vue';

defineTheme('probe', { page: '#123456' });
setTheme('probe');

const App = defineComponent({
  setup() {
    const ready = ref<Record<string, boolean>>({}), fired = ref<string[]>([]), out = os.env('PROBE_OUT') ?? '/tmp/hotkey.json';
    const reg = (combo: string) => {
      const hk = registerGlobalHotkey(combo, ev => {
        fired.value = [...fired.value, ev.combo];
        if (ev.combo === combos[0] && hks[1]) { void hks[1].unregister(); hks.length = 1; reg('Ctrl+Alt+Y'); }
      });
      void hk.ready.then(ok => { ready.value = { ...ready.value, [combo]: ok }; });
      return hk;
    };
    const combos = (os.env('PROBE_KEYS') ?? '').split(','), hks = combos.map(reg);
    watchEffect(() => fs.writeText(out, JSON.stringify({ ready: ready.value, fired: fired.value })));
    return () => h(View, { class: 'col grow p-6 bg-page' });
  },
});
createApp(App).mount();
