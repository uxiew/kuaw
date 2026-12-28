// Linux 托盘实测的被测应用：把收到的托盘事件写进 /tmp/tray.json，测试在外面用真的面板去点它。
import { defineComponent, h, ref, watchEffect } from 'vue';
import { createApp, defineTheme, fs, onTrayEvent, removeTray, setTheme, setTray, useHotkey, View, windowControl } from '@kuaw/vue';

defineTheme('probe', { page: '#123456' });
setTheme('probe');

const App = defineComponent({
  setup() {
    const log = ref<string[]>([]), ok = ref<boolean[]>([]), on = ref(false);
    const put = async () => {
      ok.value = [...ok.value, await setTray({
        title: on.value ? '改名 kuaw' : 'kuaw 测试', tooltip: "带 'quote' 和 \\ 的提示", closeToTray: true, // 单引号和反斜杠：传给桌面的内容是拼出来的，转义漏了整个托盘就没了
        items: [
          { id: 'show', label: '显示 my_file' },
          { id: 'mute', label: '静音', checked: on.value },
          { id: '', label: '', separator: true },
          { id: 'off', label: '不能点', disabled: true },
        ],
      })];
    };
    onTrayEvent(ev => {
      log.value = [...log.value, ev.action === 'menu' ? `menu:${ev.itemId}` : ev.action];
      if (ev.action === 'activate') void windowControl.show();
      if (ev.itemId === 'mute') { on.value = !on.value; void put(); }
    });
    useHotkey('F8', () => { void setTray({ title: 'x' }).then(() => put()); }); // 连着改两次
    useHotkey('F9', () => { void removeTray(); });
    void put();
    watchEffect(() => fs.writeText('/tmp/tray.json', JSON.stringify({ log: log.value, ok: ok.value, on: on.value })));
    return () => h(View, { class: 'col grow p-6 bg-page' });
  },
});
createApp(App).mount();
