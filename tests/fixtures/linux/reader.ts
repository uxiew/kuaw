// Linux 读屏实测的被测应用：几种控件各一个，点按钮会加一。测试在外面用真的无障碍总线来读、来按。
import { defineComponent, h, ref, watchEffect } from 'vue';
import { Button, createApp, defineTheme, fs, Input, setTheme, Text, useHotkey, View, Window } from '@kuaw/vue';

defineTheme('probe', { page: '#123456', text: '#ffffff', field: '#203040', line: '#405060', accent: '#6080a0', muted: '#8090a0' });
setTheme('probe');

const App = defineComponent({
  setup() {
    const n = ref(0), name = ref(''), secret = ref('ab'), two = ref(false), extra = ref(false);
    useHotkey('F8', () => { two.value = !two.value; }, { allowInInput: true });
    useHotkey('F9', () => { extra.value = !extra.value; }, { allowInInput: true });
    watchEffect(() => fs.writeText('/tmp/reader.json', JSON.stringify({ n: n.value, name: name.value, two: two.value })));
    return () => h(View, { class: 'col grow p-20 gap-10 bg-page' }, () => [
      h(Text, null, () => `点了 ${n.value} 次，it's \\ 好`),
      h(Button, { onClick: () => { n.value++; } }, () => '加一'),
      h(Input, { modelValue: name.value, 'onUpdate:modelValue': (v: string) => { name.value = v; }, ariaLabel: '姓名', class: 'w-200 h-28 bg-field' }),
      h(Input, { modelValue: secret.value, 'onUpdate:modelValue': (v: string) => { secret.value = v; }, type: 'password', placeholder: '密码', class: 'w-200 h-28 bg-field' }),
      extra.value ? h(Text, { key: 'x' }, () => '后来才有的一行') : null,
      two.value ? h(Window, { title: '第二个', width: 300, height: 200, onClose: () => { two.value = false; } }, () => h(Text, null, () => '第二个窗口里的字')) : null,
    ]);
  },
});
createApp(App).mount();
