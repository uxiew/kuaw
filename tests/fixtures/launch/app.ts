// 启动相关测试的被测应用：每被打开一次就把收到的东西追加到 PROBE_OUT。参数里带 auto:on / auto:off / auto:get 就去动开机自启；带 hide 就把窗口藏起来，1.5 秒后再记一条它还在不在。
import { defineComponent, h } from 'vue';
import { autoLaunch, createApp, fs, getWindowState, onLaunch, os, Text, windowControl } from '@kuaw/vue';

const out = os.env('PROBE_OUT') ?? (os.platform() === 'windows' ? `${os.env('TEMP')}/kuaw-launch.json` : '/tmp/kuaw-launch.json'), log: unknown[] = JSON.parse(fs.readText(out) || '[]'); // 接着写：重启测试里新旧两个进程用同一个文件，从空的开始会把旧进程那条盖掉
let queue = Promise.resolve();
const save = async () => {
  await fs.writeText(`${out}.tmp`, JSON.stringify(log));
  await fs.rename(`${out}.tmp`, out); // 外面一看到就读，不能让它读到写了一半的
};
const App = defineComponent({
  setup() {
    onLaunch(l => {
      queue = queue.then(async () => {
        const op = l.args.find(a => a.startsWith('auto:'))?.slice(5);
        const auto = op ? await (op === 'get' ? autoLaunch.get() : autoLaunch.set(op === 'on')) : undefined;
        log.push({ ...l, auto, why: autoLaunch.why || undefined });
        await save();
        if (l.args.includes('hide')) {
          await windowControl.hide();
          setTimeout(async () => { log.push({ visible: (await getWindowState())?.visible }); await save(); }, 1500);
        }
        if (l.args.includes('relaunch')) {
          (globalThis as any).kuaw.relaunch('', 'relaunched');
          setTimeout(() => void windowControl.quit(), 120); // 故意晚 120 毫秒再退出，复现旧进程还没退完、新进程已经进 launch_begin 的交叠窗口
        }
      });
    });
    return () => h(Text, null, () => '启动测试');
  },
});
createApp(App).mount();
