// 热更新：真的跑 kuaw dev，改一份应用副本，量"存盘 → 窗口画完"，看状态留不留、写错了会怎样。
import { once } from 'node:events';
import { createServer } from 'node:net';
import { check, copyApp, devApp, finish, host, med, note } from './lib.mjs';
const bin = await host('host'), a = copyApp('hmr'), h = await devApp(a.dir, bin), c = h.cmd, has = async s => (await h.text()).includes(s);
const ready = await h.until(/界面就绪 .*/); await c('wait 200'); note(ready[0]);
const edit = async (f, x, y) => { await c('wait 60'); const t = performance.now(); a.edit(f, x, y); const r = await c('frame 5'); return r.ok ? performance.now() - t : NaN; };
await c('type 图片'); await c('wait 60'); await c('click 暂停'); await c('scroll 260 10'); const at = (await c('scroll 0 1')).first;
const kept = async () => { const d = await h.text(), s = await c('scroll 0 1'); return d.includes('⌨图片') && d.includes('继续') && s.first === at; };
let ms = await edit('src/App.vue', '再来 100 条', '再加 100 条'); check(`改 .vue 模板 ${ms.toFixed(0)} ms：界面变了，输入框、按钮、滚动位置都没动`, await has('再加 100 条') && await kept(), await h.text());
ms = await edit('src/SummaryBar.tsx', '已匹配 {', '匹配到 {'); check(`改 .tsx ${ms.toFixed(0)} ms：界面变了，状态都没动`, await has('匹配到 6666 / 共 20000 条') && await kept(), await h.text());
const errs = async () => { const d = await h.text(); return c(`node ${d[d.indexOf('出错') + 1]}`); };
ms = await edit('src/StatusBadge.tsx', "bad: 'text-bad'", "bad: 'text-#ff00ff'"); check(`改 .tsx 孙组件的样式 ${ms.toFixed(0)} ms`, (await errs()).fg === 'ff00ffff', await errs());
const vue = [], tsx = []; for (let i = 0; i < 12; i++) { vue.push(await edit('src/App.vue', i % 2 ? '乙 100 条' : i ? '甲 100 条' : '再加 100 条', i % 2 ? '甲 100 条' : '乙 100 条')); tsx.push(await edit('src/SummaryBar.tsx', i % 2 ? '乙 {' : i ? '甲 {' : '匹配到 {', i % 2 ? '甲 {' : '乙 {')); }
const line = (n, x) => note(`${n} 连改 12 次：中位 ${med(x).toFixed(0)} ms，最慢 ${Math.max(...x).toFixed(0)} ms`); line('.vue 模板', vue); line('.tsx', tsx);
check('中位数和最大值都 < 100 ms', Math.max(...vue, ...tsx) < 100, [vue, tsx].map(x => x.map(v => +v.toFixed(0)))); check('改了 27 次，状态一直都在', await kept(), await h.text());
a.edit('src/App.vue', '</template>', '</View></template>'); await h.until(/编译失败[\s\S]*App\.vue:\d+:\d+/); await c('wait 100'); let d = await h.text(); check('写错模板：终端报文件和行号，窗口顶部挂提示条，下面界面原样', d[0].includes('编译失败') && d.includes('继续'), [d.slice(0, 4), h.err.slice(-400)]);
a.edit('src/App.vue', '</View></template>', '</template>'); await h.until(/重新加载整个应用/); await c('wait 300'); d = await h.text(); check('改好存盘：提示条消失，自动恢复', !d[0].includes('编译失败') && d.includes('暂停'), d.slice(0, 6));
await c('type 接口'); await c('wait 60'); await c('click 暂停'); await c('wait 60'); ms = await edit('src/App.vue', 'picked = ref(-1)', 'picked = ref(1)'); await c('wait 60'); d = await h.text(); check(`改 <script> ${ms.toFixed(0)} ms：这个组件重新开始（Vue 官方行为）`, d.includes('暂停') && d.some(x => x.startsWith('选中 ')), d.slice(0, 6));
a.edit('src/SummaryBar.tsx', 'const paused = inject(pausedKey);', "const paused = inject(pausedKey); if (props.total === 0) throw new Error('故意的');"); await c('wait 200'); await c('click 清空'); await c('wait 200'); d = await h.text(); check('运行时出错：不退出，提示条说明，终端堆栈指到 .tsx 源文件行', d[0].includes('故意的') && /SummaryBar\.tsx:7:\d+/.test(h.err), [d.slice(0, 2), h.err.slice(-600)]);
a.edit('src/SummaryBar.tsx', " if (props.total === 0) throw new Error('故意的');", ''); await c('wait 300'); d = await h.text(); check('改好存盘：恢复', !d[0].includes('故意的') && d.some(x => x.includes('/ 共 ')), d.slice(0, 6));
a.edit('src/packets.ts', 'length: 20000', 'length: 300'); await h.until(/packets\.ts 变了/); await c('wait 300'); d = await h.text(); check('改普通 .ts：整个应用重新加载，旧界面清干净，窗口不关', d.filter(x => x.includes('/ 共 300 条')).length === 1 && d.filter(x => x === '清空').length === 1 && !d[0].includes('出错'), d.slice(0, 12)); check('全程拒收 0 帧', (await c('dump')).rejects === 0);
await h.quit();
{ // 一启动代码就是坏的、调试端口还被占着：窗口照样开、说清楚，改好就能用
  const b = copyApp('bad'), srv = createServer().listen(0, '127.0.0.1'); await once(srv, 'listening'); b.edit('src/App.vue', '</template>', '</View></template>');
  const k = await devApp(b.dir, bin, ['--port', String(srv.address().port)]); await k.until(/编译失败/); await k.cmd('wait 200'); let t = await k.text(); check('启动时代码就是坏的：窗口开着，提示条说明', t[0]?.includes('编译失败'), [t, k.err]); check('调试端口被占用：自动换一个', /被占用，改用随机端口/.test(k.err) && /调试地址 ws:/.test(k.err));
  b.edit('src/App.vue', '</View></template>', '</template>'); await k.until(/界面就绪/); await k.cmd('wait 200'); t = await k.text(); check('改好存盘：界面出来', t.includes('暂停'), t.slice(0, 5)); await k.quit(); srv.close();
}
finish();
