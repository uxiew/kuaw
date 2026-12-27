// 功能回归：示例应用全流程、.vue 与 .tsx 混写、文字拼接、受控输入防吞字、样式与主题、2 万行滚动。
// 用法：node tests/func.mjs [inspector|mix|input|table|leaks]…；KUAW_SAN=1 时用 ASan + UBSan 版宿主
import { execFileSync } from 'node:child_process';
import { existsSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { bundleApp, readApp } from '../packages/cli/src/compiler.ts';
import { APP, check, finish, host, launch, note, ROOT, SAN, TMP } from './lib.mjs';
const bin = await host('app'), only = process.argv.slice(2), want = n => !only.length || only.includes(n), slow = SAN ? 6 : 1;
const js = async (name, app) => (await bundleApp(app, join(TMP, `${name}-${process.pid}.mjs`))).outfile;
const mix = await js('mix', { dir: join(ROOT, 'tests/fixtures/mix'), name: 'mix', entry: join(ROOT, 'tests/fixtures/mix/main.ts') }), insp = await js('insp', readApp(APP));
const clean = async (h, name) => { const d = await h.cmd('dump'); check(`${name}：拒收 0 帧，没有报错和警告`, d.rejects === 0 && !h.err.trim(), [d.rejects, h.err]); await h.quit(); };
const open = async (file, env) => { const h = launch(bin, [file], env), s = await h.cmd('start'); if (!s.ok) throw Error(h.err); h.first = s; h.firstText = await h.text(); await h.cmd(`wait ${100 * slow}`); return h; };

if (want('inspector')) {
  const h = await open(insp), c = h.cmd, has = async s => (await h.text()).includes(s);
  const waitHas = async (s, ms = 2500 * slow) => { for (let t = 0; t < ms; t += 40) { if (await has(s)) return true; await c('wait 40'); } return has(s); };
  let d = h.firstText; note(`进程创建到第一帧画完 ${h.first.ms.toFixed(0)} ms，${h.first.live} 个节点`);
  check('第一帧就是完整界面：.vue 外壳 + .tsx 统计条 + 表格', d.includes('暂停') && d.includes('已匹配 20000 / 共 20000 条') && d.includes('接口.example.com/v1/items/0'), d.slice(0, 14));
  const inBox = await c('kindbox 3 0'); check('搜索框携带占位提示语 placeholder', inBox.hint === '过滤请求 URL…', inBox);
  const sp0 = await c('kindbox 6 0'); await c(`drag ${sp0.x + sp0.split + 2} ${sp0.y + 80} ${sp0.x + sp0.split - 80} ${sp0.y + 80} 6`); await c('wait 50'); const sp1 = await c('kindbox 6 0');
  check('拖动示例应用 Split 分隔条：主栏实时缩窄 80 px', Math.abs(sp1.split - (sp0.split - 80)) < 3, [sp0.split, sp1.split]);
  let f = await c('click 暂停'); d = await h.text(); check('点按钮：按钮文字变，.tsx 通过 inject 看到暂停状态', d.includes('继续') && d.includes('已暂停抓包'), d.slice(0, 14));
  note(`点一次按钮：${f.ops} 条指令 ${f.bytes} 字节，业务 ${f.js.toFixed(2)} ms，解码 ${f.decode.toFixed(3)} 布局 ${f.layout.toFixed(3)} 绘制 ${f.draw.toFixed(2)} ms`);
  void c('type 图片'); f = await c('frame 3'); note(`过滤 2 万行：一帧 ${f.bytes} 字节，业务 ${f.js.toFixed(1)} 解码 ${f.decode.toFixed(2)} 布局 ${f.layout.toFixed(2)} 绘制 ${f.draw.toFixed(1)} ms`); check('搜索：中文过滤 2 万行', await waitHas('已匹配 6666 / 共 20000 条'), await h.text());
  await c('mark jie kou'); await c('wait 100'); let v = await c('field'); check('拼音没选字：业务收不到，拼音不断', v.marked && await has('已匹配 6666 / 共 20000 条'), v);
  await c('clear'); await waitHas('已匹配 20000 / 共 20000 条'); await c('mark jie kou'); await c('type 接口'); check('选字上屏：业务收到最终文字', await waitHas('已匹配 6667 / 共 20000 条'), (await h.text()).slice(0, 8));
  await c('clear'); await waitHas('已匹配 20000 / 共 20000 条');
  await c('click 再来 100 条'); check('追加 100 条', await waitHas('已匹配 20100 / 共 20100 条'), (await h.text()).slice(0, 10));
  await c('click 接口.example.com/v1/items/3'); await c('wait 50'); check('点表格行 → 选中，v-show 的提示出现', await has('选中 接口.example.com/v1/items/3'), (await h.text()).slice(-3));
  const before = await c('node 已匹配 20100 / 共 20100 条'), row = await c('node 接口.example.com/v1/items/3');
  f = await c('click 深色主题'); const after = await c('node 已匹配 20100 / 共 20100 条'); check('换主题：编号不变，颜色变了，选中状态还在', before.sid === after.sid && before.fg !== after.fg && await has('选中 接口.example.com/v1/items/3'), [before, after]);
  note(`换主题：${f.ops} 条指令，业务 ${f.js.toFixed(2)} ms，解码 ${f.decode.toFixed(3)} 绘制 ${f.draw.toFixed(2)} ms`); check('表格里的行也跟着换色', (await c('node 接口.example.com/v1/items/3')).fg !== row.fg);
  const ic0 = await c('svginfo 0'); check('顶栏 SVG 搜索图标编译为硬件贝塞尔指令并按 15×15 渲染', ic0.ok && ic0.w === 15 && ic0.h === 15 && ic0.cmds >= 5, ic0);
  await c('rclick /v1/items/5'); await c('wait 60'); const lm = await c('lastmenu');
  check('右键表格行触发 @row-context、构建原生上下文菜单并在详情栏展示坐标', (await h.text()).some(x => x.includes('右键菜单 #5')) && await has('概览 #5') && lm.menu.includes('copy-curl') && lm.menu.includes('export-one'), [lm, (await h.text()).slice(-6)]);
  await c('rclick 请求与响应头'); await c('wait 50'); check('右键右侧 ScrollView 详情面板触发 @contextmenu 并清除提示条', !(await h.text()).some(x => x.includes('右键菜单 #5')) && await has('概览 #5'), (await h.text()).slice(-6));
  await c('mockmenu copy-curl'); await c('rclick /v1/items/5'); await c('wait 80'); const cp = await c('clip');
  check('原生右键菜单点选「复制 cURL 命令」：真实写入剪贴板并回显提示', cp.text.includes('curl -X ') && cp.text.includes('/v1/items/5') && (await h.text()).some(x => x.includes('已复制 #5 cURL')), cp);
  const expFile = join(TMP, `cap-out-${process.pid}.json`), impFile = join(TMP, `cap-in-${process.pid}.json`);
  await c(`mockdialog ${expFile}`); await c('click 导出此条'); await c('wait 80');
  const expJson = existsSync(expFile) ? JSON.parse(readFileSync(expFile, 'utf8')) : null;
  check('通过原生保存对话框导出当前报文 JSON 到磁盘', Array.isArray(expJson) && expJson.length === 1 && expJson[0].id === 5, expJson);
  const ax = await c('ax'); check('读屏能看到全部可点胶囊/按钮、输入框、语义图标、分栏器与文字', ax.button >= 8 && ax.input === 1 && ax.image >= 1 && ax.splitter === 1 && ax.text > 35, ax); check('读屏按下按钮有反应', (await c('axpress 清空')).ok && await has('已匹配 0 / 共 0 条'), (await h.text()).slice(0, 12));
  writeFileSync(impFile, JSON.stringify([{ id: 10, method: 'GET', url: 'gw.internal/v1/health', status: 200, ms: 4 }, { id: 11, method: 'POST', url: 'gw.internal/v1/query', status: 502, ms: 91 }]));
  await c(`mockdialog ${impFile}`); await c('click 导入'); await c('wait 100');
  check('通过原生打开对话框导入外部抓包 JSON 并支持一键筛选 4xx/5xx 异常', await has('已匹配 2 / 共 2 条') && (await h.text()).some(x => x.includes('已导入 2 条')), (await h.text()).slice(0, 10));
  await c('axpress 仅异常'); await c('wait 50'); check('读屏按下 <View @click>「仅异常」筛选芯片：立即过滤出 502 错误请求', await has('已匹配 1 / 共 2 条'), (await h.text()).slice(0, 10));
  rmSync(expFile, { force: true }); rmSync(impFile, { force: true });
  if (process.env.SHOT) await c(`shot ${process.env.SHOT}`);
  await clean(h, '示例应用');
}
if (want('mix')) {
  const h = await open(mix), c = h.cmd, hook = (n, v = 0, s = '') => c(`ask 93 ${n} ${v} ${s}`), page = async s => { await hook(4, 0, s); await c('wait 30'); }, has = async s => (await h.text()).includes(s), sub = async s => (await h.text()).some(x => x.includes(s));
  await page('text'); let d = await c('dump'); const live = d.live;
  check('多段插值拼成一整段', d.text.join('|') === '共 0 条|前后|[]|暂停 (0)', d.text); check('只有 4 个文字、按钮节点，片段没有变成原生子节点', live === 1 + 1 + 1 + 4, live);
  let f = await hook(1, 5); d = await c('dump'); check('改一个数：文字对，只发 2 条文字指令 + 1 条计时', d.text.join('|') === '共 5 条|前后|[]|暂停 (5)' && f.ops === 3, [d.text, f.ops]);
  await hook(2, 1); check('条件片段出现', await has('前中5后')); await hook(2, 0); check('条件片段消失', await has('前后'));
  await hook(3, 0, 'a,b,c'); check('列表片段', await has('[a;b;c;]')); await hook(3, 0, 'c,a'); check('列表片段重排、删除', await has('[c;a;]')); d = await c('dump'); check('折腾完节点数没变', d.live === live && d.rejects === 0, d);
  await page('mix'); check('.tsx 里的 .vue 里的 .tsx：inject、Pinia、插槽都通', (await h.text()).join('|') === 'tsx 里的 vue 主题 浅|⌨|vue 里的 tsx (0) 浅|插槽 0 说  值 ', await h.text());
  await c('click vue 里的 tsx (0) 浅'); await c('wait 30'); check('点最里层按钮：emit 传到最外层，Pinia 三处同步', (await h.text()).join('|') === 'tsx 里的 vue 主题 浅 计数 1|⌨|vue 里的 tsx (1) 浅|插槽 1 说 vue 里的 tsx 值 ', await h.text());
  await c('type 你好'); await c('wait 50'); check('defineModel + .vue v-model → .tsx 状态', await has('插槽 1 说 vue 里的 tsx 值 你好'), await h.text());
  await hook(5, 1); check('换主题 + 改 provide 的值', await has('tsx 里的 vue 主题 深 计数 1')); await hook(5, 0);
  await page('model'); await c('type 你'); await c('type 好'); await c('wait 50'); check('.tsx 里 modelValue + onUpdate:modelValue', await has('收到 你好'), await h.text());
  await page('show'); check('点中盖子', (await c('hit 盖子')).self); await c('click 盖子'); await c('wait 20'); check('@click.stop 拦住冒泡', await has('点了 上层'), await h.text());
  await c('click 开关'); await c('wait 20'); await c('click 开关'); await c('wait 20'); const at = await c('node 盖子'); await c('click 开关'); await c('wait 20');
  check('v-show 隐藏后点不到', !(await c('click 盖子')).ok && at.ok); await page('text');
  await page('styles'); d = await c('dump'); const a = await c('node 第 999 个'), b = await c('node 第 998 个'); check('JS 侧注册 1000 个不同样式，宽度都对', d.styles > 1000 && a.w === 1199 && b.w === 1198, [d.styles, a.w, b.w]);
  f = await hook(5, 1); const a2 = await c('node 第 999 个'), b2 = await c('node 第 998 个'); check('换主题：跟主题的变色，写死颜色的不变，编号都不变', a2.fg !== a.fg && b2.fg === b.fg && a2.sid === a.sid && a2.w === 1199, [a, a2, b, b2]); note(`500 多个主题样式热切：${f.ops} 条指令 ${f.bytes} 字节，业务 ${f.js.toFixed(1)} 解码 ${f.decode.toFixed(2)} 布局 ${f.layout.toFixed(2)} 绘制 ${f.draw.toFixed(1)} ms`); await hook(5, 0);
  await page('drag'); const s0 = (await c('dump')).styles; for (let i = 1; i <= 1500; i++) c(`post 93 7 ${i}`);
  for (let t = 0; t < 5000 * slow; t += 100) { await c('wait 100'); d = await c('dump'); if (d.text.includes('拖 1500')) break; }
  check('逐帧换 1500 个新样式：编号回收，不会用光', d.text.includes('拖 1500') && d.styles - s0 < 1100 && (await c('node 拖 1500')).w === 1600, [d.text, d.styles, s0]);
  await page('vlist'); d = await c('dump'); const few = d.live; check('VirtualList：5000 项只建看得见的那些', d.text.includes('第 0 项') && !d.text.includes('第 100 项') && few < 400, few);
  let s = await c('scroll 24 60'); check(`VirtualList 慢滚不露白，插槽内容跟得上（第 ${s.first} 项起）`, s.worstBlank === 0 && await has(`第 ${s.first} 项`), s); await c(`click 第 ${s.first + 2} 项`); await c('wait 30'); check('VirtualList 里的按钮点得中、行号对', await has(`共 5000 说 点 ${s.first + 2}`), (await h.text())[0]);
  await hook(6, 10, 'cut'); await c('wait 60'); d = await c('dump'); check('VirtualList 缩到 10 项：多余的槽位收走', d.text.includes('第 9 项') && d.text.filter(x => x.startsWith('第 ')).length === 10, d.text.length);
  await page('vtable'); await hook(6, 1000, 'append'); await c('wait 60'); check('VirtualTable.appendRows 1000 行', await has('行 0') && await has('值 3')); const sel = await c('node 行 2'), plain = await c('node 行 1'); check('选中行的底色和别的行不同', sel.parentBg === '5b9bff40' && plain.parentBg === '00000000', [sel, plain]);
  await c('click 行 3'); await c('wait 30'); check('VirtualTable 点行拿到序号和数据', await has('说 3:行 3'), (await h.text())[0]);
  await c('rclick 行 4'); await c('wait 30'); check('VirtualTable 右键点行拿到序号和数据', await has('说 右键4:行 4'), (await h.text())[0]);
  await hook(6, 1, 'update'); check('VirtualTable.updateRows 改一行：文字和单元格颜色都变', await has('改过 1') && (await c('node 值 -1')).fg === 'cc0000ff', await c('node 值 -1'));
  await hook(6, 900, 'scroll'); await c('wait 30'); check('VirtualTable.scrollTo(900)', await has('行 900'), (await h.text()).slice(0, 5)); await hook(6, 5000, 'append'); await hook(6, 5999, 'scroll'); await c('wait 30'); check('再追加 5000 行滚到底', await has('行 5999'), (await h.text()).slice(-4));
  await hook(6, 40, 'set'); await c('wait 60'); check('VirtualTable.setRows 换成 40 行：内容全换、滚动位置收回', await has('行 78') && !(await has('行 5999')), (await h.text()).slice(-4));
  await hook(6, 0, 'alive'); check('表格被 KeepAlive 收起', await has('收起来了') && !(await has('行 78'))); await hook(6, 1, 'alive'); await c('wait 60'); check('再放回来：数据还在', await has('行 78'), (await h.text()).slice(-4));

  // M2 全套桌面交互原语 E2E 回归
  await page('m2'); await c('wait 60'); d = await c('dump');
  check('密码框在 dump 与失焦态下严格脱敏为圆点，不明文泄露', d.text.includes('⌨•••') && !d.text.includes('⌨秘a1'), d.text.slice(0, 8));
  await c('focus 1'); let fi = await c('field');
  check('获焦密码框激活安全控件，业务值与占位语完整', fi.pass && !fi.multi && fi.value === '秘a1' && fi.hint === '密码占位语', fi);
  await hook(9, 1); await c('wait 40'); fi = await c('field'); d = await c('dump');
  check('获焦态热切换 password=false：无缝切到明文框且文字零丢失', !fi.pass && fi.value === '秘a1' && d.text.includes('⌨秘a1'), [fi, d.text.slice(0, 6)]);
  await hook(9, 0); await c('wait 40');
  await c('focus 2'); fi = await c('field');
  check('获焦多行输入框激活多行编辑器，保留既有换行', fi.multi && !fi.pass && fi.value === '首行\n次行' && fi.hint === '多行占位语', fi);
  await c('newline'); await c('type 末行'); await c('wait 60');
  check('多行输入框回车换行并输入第三行：响应式行数变为 3', await sub('行数 3'), (await h.text()).slice(0, 8));
  await c('blur');
  let sp = await c('kindbox 6 0'); const gx = sp.x + sp.split + 2, gy = sp.y + 60;
  check('鼠标移到 Split 分隔条显示左右缩放指针', (await c(`move ${gx} ${gy}`)).cursor === 2);
  await c(`drag ${gx} ${gy} ${gx + 70} ${gy} 5`); await c('wait 60');
  check('拖动 Split 分隔条同步更新 Vue v-model:size', await sub('分栏 310'), (await h.text())[0]);
  await hook(8, 200); await c('wait 40'); sp = await c('kindbox 6 0');
  check('Vue 编程式修改 :size="200" 同步驱动原生分栏宽度', Math.abs(sp.split - 200) < 2, sp);
  let sv = await c('kindbox 5 0');
  check('ScrollView 内容溢出并生成右侧可拖拽滚动条', sv.bar && sv.contentH > sv.h, sv);
  await c(`wheel ${sv.x + 40} ${sv.y + 40} 110`); await c('wait 50');
  check('ScrollView 滚轮滚动同步触发 @scroll', await sub('滚 110'), (await h.text())[0]);
  await c(`drag ${sv.x + sv.w - 4} ${sv.ty + 10} ${sv.x + sv.w - 4} ${sv.y + sv.h - 10} 6`); await c('wait 50');
  const svEnd = await c('kindbox 5 0');
  check('按住 ScrollView 滚动条滑块拖到底部', svEnd.scroll > sv.contentH - sv.h - 30, svEnd);
  const cardBefore = await c('node 悬停卡片标题');
  await c('hover 悬停卡片标题'); await c('wait 40'); const cardHotLight = await c('node 悬停卡片标题');
  await c('hover 悬停卡片副文'); await c('wait 40');
  check('悬停进卡片：主线程立即切换 hoverClass 底色，移入兄弟子文字不重复触发进出事件', cardHotLight.parentBg !== cardBefore.parentBg && await sub('进 1 出 0'), [cardBefore.parentBg, cardHotLight.parentBg, (await h.text())[0]]);
  await hook(5, 1); await c('wait 40'); const cardHotDark = await c('node 悬停卡片标题');
  check('悬停状态下热切深色主题：hoverClass 里的 accent 颜色实时跟着变', cardHotDark.parentBg !== cardHotLight.parentBg, [cardHotLight.parentBg, cardHotDark.parentBg]);
  await hook(5, 0); await c('leave'); await c('wait 40');
  check('鼠标移出后恢复常态样式并触发 1 次 mouseleave', (await c('node 悬停卡片标题')).parentBg === cardBefore.parentBg && await sub('进 1 出 1'), (await h.text())[0]);
  await c('rclick 悬停卡片副文'); await c('wait 40');
  check('右键点击卡片内部：触发 @contextmenu 并被 stopPropagation 拦住不冒泡到外层', await sub('右 内层(') && !(await sub('右 外层')), (await h.text())[0]);

  await page('text'); const base = (await c('dump')).live; for (let i = 0; i < 12; i++) { await page('vtable'); await hook(6, 300, 'append'); await page('m2'); await page('text'); } d = await c('dump'); check('表格与 M2 页面反复建、拆 12 次：节点数回到原样，编号不冲突', d.live === base && d.rejects === 0, [base, d.live, d.rejects]);
  await clean(h, '混写应用');
}
if (want('input')) {
  async function typing(env) {
    const h = await open(mix, env), c = h.cmd; await c('post 93 4 0 upper'); await c('wait 60'); await c('type a'); await c('wait 60');
    for (const k of 'bcdefgh') { await c('post 91 0 75'); await c(`type ${k}`); await c('wait 4'); } // 业务每处理一个键前都卡 75 ms，用户 4 ms 打一个键：业务手里的永远是旧值
    await c('mark ni hao'); await c(`wait ${850 * slow}`); const pre = await c('field'); await c('type 你好'); await c(`wait ${120 * slow}`); return { h, pre, end: await c('field') };
  }
  const [on, off] = await Promise.all([typing({}), typing({ KUAW_NOACK: '1' })]);
  note(`带版本号：预编辑中 "${on.pre.value}"，上屏后 "${on.end.value}"；关掉检查：预编辑中 "${off.pre.value}"，上屏后 "${off.end.value}"`);
  check('.tsx 里 value + onInput 改写成大写：一个键都不丢，拼音不断', on.pre.marked && on.pre.value.toLowerCase() === 'abcdefghni hao' && on.end.value === 'ABCDEFGH你好', [on.pre, on.end]);
  check('对照组：关掉版本号检查，确实会被打断或吞字', !off.pre.marked || off.end.value.toUpperCase() !== 'ABCDEFGH你好', off.end); await off.h.quit(); await clean(on.h, '受控输入');
}
if (want('table')) {
  const h = await open(insp), c = h.cmd, show = (n, s) => note(`${n}：每步 平均 ${s.avg.toFixed(2)} 最长 ${s.max.toFixed(2)} ms；最多白 ${s.worstBlank} 行`);
  await c('wait 500'); const u0 = await c('use');
  let s = await c('scroll 260 120'); show('快甩（每步 10 行）', s); check('2 万行快甩：白屏 0 行', s.worstBlank === 0 && s.total === 20000, s); const u1 = await c('use');
  await c('post 91 0 1500'); s = await c('scroll 260 100'); show('业务卡死 1.5 秒时快甩', s); check('业务卡死时快甩：白屏 0 行', s.worstBlank === 0, s);
  const ids = (await h.text()).filter(x => x.includes('/items/')).map(x => +x.split('/').at(-1)); check(`停下来显示的确实是第 ${s.first} 行起`, Array.from({ length: s.count }, (_, i) => s.first + i).every(x => ids.includes(x)), ids);
  await c('click 开启实时流');
  for (let k = 0; k < 4; k++) { await c('post 91 0 25'); await c('wait 120'); }
  const sLive = await c('scroll 260 60');
  await c('click 实时流 50/s');
  show('50 条/秒实时灌流 + 负载下快甩', sLive);
  check('M3 实时流（50 条/秒）突破 2 万行并叠加负载快甩：0 白屏行', sLive.worstBlank === 0 && sLive.total >= 20020, sLive);
  // 停手后系统要过 1～2 秒才回收多出来的两张离屏画布（各 9.7 MB）。只等 1 秒量到的是 80 MB，2 秒后是 54 MB，后者才是稳态
  let u2; for (let k = 0; k < 5; k++) { await c('wait 1000'); u2 = await c('use'); if (u2.foot < 65) break; }
  note(`内存（活动监视器显示的那个数）：刚打开 ${u0.foot.toFixed(1)}，刚滚完 ${u1.foot.toFixed(1)}，实时流停下后 ${u2.foot.toFixed(1)}，全程最高 ${u2.peak.toFixed(1)} MB；RSS ${u2.rss.toFixed(1)} MB，其中约 77 MB 是系统共享库`);
  if (!SAN) { check('2 万+ 行实时流稳态内存 < 65 MB', u0.foot < 65 && u2.foot < 65, [u0, u2]); check('极限滚动与实时流内存峰值 < 90 MB', u2.peak < 90, u2); }
  await clean(h, '大表');
}
if (want('leaks') && !SAN) { // 单独起一个：记录调用栈本身要多占几十 MB，会把上面的内存数字弄脏
  const h = await open(insp, { MallocStackLogging: 'lite' }), c = h.cmd;
  for (const x of ['click 暂停', 'type 图片', 'wait 100', 'clear', 'wait 100', 'click 深色主题', 'click 再来 100 条', 'wait 100', 'scroll 260 40', 'click 清空', 'wait 100']) await c(x);
  // 系统的 AppIntents 连后台服务时自己会漏一点，空窗口也有，按调用栈排除；其余一个都不许有
  const out = (() => { try { return execFileSync('leaks', ['--exclude', '-[LNProcessInstanceRegistryClient makeXPCConnection]', String(h.p.pid)], { encoding: 'utf8' }); } catch (e) { return e.stdout ?? String(e); } })(), all = +/(\d+) leaks? for/.exec(out)?.[1], sys = +(/(\d+) leaks? excluded/.exec(out)?.[1] ?? 0);
  check(`leaks 检查整个应用：我们的 0 处（系统 AppIntents 自己有 ${sys} 处）`, all - sys === 0, out.split('\n').filter(x => /leaks for|excluded|ROOT/.test(x)).slice(0, 6).join(' '));
  await clean(h, '泄漏检查');
}
finish();
