// 手机上自检：界面上列出每一项，同时写进 logcat（adb logcat -s KuawProbe）。电脑上跑的是 mock。
import { h, ref } from 'vue';
import { Button, createApp, defineKotlinPlugin, KotlinPluginError, setTheme, Text, View } from '@kuaw/vue';
import { registerUiThemes } from '@kuaw/ui';

interface Big { text: string; n: number; list: number[] }
interface Probe {
  methods: {
    echo(r: Big): Big; note(): string; onMain(): boolean; nothing(): null; refuse(): never; crash(): never;
    tick(r: { n: number }): null; exclusive(): number; report(r: object): unknown;
  };
  events: { tick: { n: number; face: string } };
}
const probe = defineKotlinPlugin<Probe>('probe', {
  serial: ['exclusive'],
  mock: {
    echo: r => r,
    note: () => '来自 overlay 的资源',
    onMain: () => false,
    nothing: () => null,
    refuse: () => { throw new KotlinPluginError('TOO_LOUD', '音量太大 🔊'); },
    crash: () => { throw new KotlinPluginError('FAILED', '没接住的异常'); },
    tick: ({ n }) => { probe.emitMock('tick', { n, face: '😀' }); return null; },
    exclusive: () => 1,
    report: () => null,
  },
});

registerUiThemes();
const dark = ref(false);
function flip() { dark.value = !dark.value; setTheme(dark.value ? 'dark' : 'light'); } // 状态栏图标要跟着换深浅，只能用眼睛看
const rows = ref<{ name: string; ok: boolean }[]>([]), done = ref(false);
const check = (name: string, ok: boolean) => { rows.value = [...rows.value, { name, ok }]; };
const codeOf = (p: Promise<unknown>) => p.then(() => '没有报错', e => (e instanceof KotlinPluginError ? `${e.code}|${e.message}` : String(e)));

async function run() {
  const big: Big = { text: `引号" 反斜杠\\ 换行\n表情😀${'汉'.repeat(50_000)}`, n: 1.5, list: [1, 2, 3] };
  const back = await probe.call('echo', big);
  check('十五万字节的文字原样来回', back.text === big.text && back.n === 1.5 && back.list.length === 3);
  check('读到 overlay 里的资源', await probe.call('note') === '来自 overlay 的资源');
  check('不在主线程上执行', await probe.call('onMain') === false);
  check('没有返回值时是 null', await probe.call('nothing') === null);
  check('业务错误带着 code', await codeOf(probe.call('refuse')) === 'TOO_LOUD|音量太大 🔊');
  check('没接住的异常不闪退', await codeOf(probe.call('crash')) === 'FAILED|没接住的异常');
  const ticks: number[] = [], off = probe.on('tick', t => { if (t.face === '😀') ticks.push(t.n); });
  for (let n = 1; n <= 3; n++) await probe.call('tick', { n });
  await new Promise(r => setTimeout(r, 200));
  off();
  check('插件发的事件按顺序到', ticks.join() === '1,2,3');
  check('排队的方法不会同时跑', (await Promise.all(Array.from({ length: 6 }, () => probe.call('exclusive')))).every(x => x === 1));
  let n = 0;
  for (let i = 0; i < 1500; i++) n += (await probe.call('echo', { text: '', n: 1, list: [] })).n; // 局部引用没释放的话，512 次就溢出
  check('连着调 1500 次不溢出', n === 1500);
  done.value = true;
  await probe.call('report', { native: probe.native, passed: rows.value.filter(r => r.ok).length, failed: rows.value.filter(r => !r.ok).map(r => r.name) });
}

createApp({
  render: () => h(View, { class: 'col grow p-16 gap-8 bg-surface' }, () => [
    h(Button, { class: 'p-12 rounded-6 bg-control', onClick: flip }, () => '换深浅，看状态栏图标'),
    h(Text, { class: 'text-20 bold' }, () => (done.value ? `自检完成：${rows.value.filter(r => r.ok).length}/${rows.value.length}` : '自检中…')),
    ...rows.value.map(r => h(Text, { key: r.name, class: 'text-14' }, () => `${r.ok ? '通过' : '失败'} ${r.name}`)),
  ]),
}).mount();
void run().catch(e => check(`中断：${String(e)}`, false));
