<script setup lang="ts">
// tests/m32.mjs 用的业务页面。cef 和 servo 跑的是同一份，只有 backend 不同；真 CEF 也跑它。
// 进度写在界面上，宿主外面的用例靠 dump 读到 STEP:xxx 再去点鼠标、敲键盘、截图。
import { nextTick, onMounted, ref } from 'vue';
import { callExtension, Dialog, fs, ScrollView, Text, View, WebView, webview, type WebViewHandle } from '@kuaw/vue';
declare const kuaw: { getEnv(k: string): string; writeFile(path: string, data: string, ownerOnly: boolean): boolean }; // 宿主注入的全局对象

const base = kuaw.getEnv('KUAW_M32_URL') || 'http://m32.test', list = (kuaw.getEnv('KUAW_M32_BACKENDS') || 'cef,servo').split(','), out = kuaw.getEnv('KUAW_M32_OUT') || '';
const step = ref('BOOT'), kernel = ref(list[0]!), alive = ref(false), extra = ref(0), scroll = ref(0), open = ref(false), html = ref<string | undefined>(undefined);
const wv = ref<WebViewHandle | null>(null);
let msgs: string[] = [], loads: string[] = [], errors: string[] = [], titles: string[] = [];
const report: Record<string, any> = {};

const sleep = (ms: number) => new Promise<void>(r => setTimeout(r, ms));
async function until<T>(what: string, f: () => T | Promise<T>, ms = 8000): Promise<T> {
  const end = Date.now() + ms;
  for (;;) {
    const v = await f();
    if (v) return v;
    if (Date.now() > end) throw Error(`等不到：${what}；load=${loads.join('|')} err=${errors.join('|')} title=${titles.join('|')} msg=${msgs.slice(-5).join('|')}`);
    await sleep(10);
  }
}
/** 让外面的用例动手，做完它建一个 <报告文件>.<步骤名> 的文件。不用按钮：弹窗开着时点别处会把弹窗关掉 */
async function handOver(name: string) {
  step.value = `STEP:${name}`;
  while (out && !fs.exists(`${out}.${name}`)) await sleep(10);
}

// 仿 Monaco：Worker 里做词法分析，结果拼成一行行带颜色的 DOM，视口之外的行不建
const EDITOR = `<!doctype html><html><head><title>编辑器</title></head><body style="background:#00cc44"><div id="editor"></div><script>
var KW=/^(const|let|function|return|if|else|class|import|export)$/;
var src="self.onmessage=function(e){var o=e.data.lines.map(function(l){return l.split(/(\\\\W)/).filter(Boolean)});self.postMessage({id:e.data.id,tokens:o})}";
var worker=new Worker(URL.createObjectURL(new Blob([src],{type:'text/javascript'})));
var model=[];for(var i=0;i<5000;i++)model.push('export const value'+i+' = compute('+i+'); // 中文注释 '+i);
var host=document.getElementById('editor'),shown=0;
worker.onmessage=function(e){e.data.tokens.forEach(function(t){var line=document.createElement('div');line.className='view-line';t.forEach(function(s){var x=document.createElement('span');x.className=KW.test(s)?'mtk6':'mtk1';x.textContent=s;line.appendChild(x)});host.appendChild(line);shown++});
document.title='编辑器 '+shown+' 行';kuaw.postMessage({type:'ready',shown:shown,total:model.length,init:window.__init,ua:navigator.userAgent})};
worker.postMessage({id:1,lines:model.slice(0,40)});
window.edits=0;kuaw.onMessage(function(s){var m=JSON.parse(s);if(m.type==='edit'){model[m.line]=m.text;edits++;kuaw.postMessage({type:'edited',n:edits,text:model[m.line]})}});
window.addEventListener('kuaw-message',function(){window.events=(window.events||0)+1});
<\/script></body></html>`;

async function run(name: string) {
  const r: Record<string, any> = (report[name] = {});
  msgs = []; loads = []; errors = []; titles = [];
  kernel.value = name;
  html.value = EDITOR;
  alive.value = true;
  await nextTick();
  const w = await until('组件挂载', () => wv.value);
  const parse = () => msgs.map(m => { try { return JSON.parse(m); } catch { return m; } });
  r.ready = await until('编辑器就绪', () => parse().find(m => m?.type === 'ready'));
  await until('标题', () => titles.includes('编辑器 40 行') || w.evaluateJavaScript('document.title').then(t => t === '编辑器 40 行'));
  r.inspect0 = await w.inspect();
  r.lines = await w.evaluateJavaScript("document.getElementById('editor').querySelectorAll('.view-line').length");
  r.keywords = await w.evaluateJavaScript("document.getElementById('editor').querySelectorAll('.mtk6').length");
  r.value = await w.evaluateJavaScript('({n:[1,2.5,null],s:"引号\\"换行\\n🚀",u:undefined})');
  r.thrown = await w.evaluateJavaScript('throw new Error("boom-中文")').then(() => '', e => String(e?.message ?? e));
  r.syntax = await w.evaluateJavaScript('this is not js').then(() => '', e => String(e?.message ?? e));

  // 高频双向消息：一条都不能丢，顺序不能乱
  const N = 200, t0 = Date.now();
  for (let i = 0; i < N; i++) void w.postMessage({ type: 'edit', line: i, text: `行 ${i}` });
  await until('200 条回执', () => parse().filter(m => m?.type === 'edited').length === N, 20000);
  const back = parse().filter(m => m?.type === 'edited');
  r.roundTrip = { n: back.length, ordered: back.every((m, i) => m.n === i + 1 && m.text === `行 ${i}`), ms: Date.now() - t0, events: await w.evaluateJavaScript('window.events') };

  await handOver(`${name}-input`); // 外面敲键盘、点鼠标、滚滚轮、看颜色
  r.input = await w.evaluateJavaScript('window.__input||null');

  // 滚动裁剪和弹窗遮挡
  scroll.value = 120;
  await sleep(60);
  await webview.sync();
  r.scrolled = await w.inspect();
  open.value = true;
  await sleep(60);
  await webview.sync();
  r.covered = await w.inspect();
  await handOver(`${name}-dialog`);
  open.value = false;
  await sleep(60);
  scroll.value = 0;
  await sleep(60);
  await webview.sync();
  r.uncovered = await w.inspect();

  // 历史
  loads = [];
  await w.navigate(`${base}/one`);
  await until('打开 one', () => loads.some(u => u.endsWith('/one')));
  await w.navigate(`${base}/two`);
  await until('打开 two', () => loads.some(u => u.endsWith('/two')));
  r.two = await w.inspect();
  loads = [];
  await w.goBack();
  await until('退回 one', () => loads.some(u => u.endsWith('/one')));
  r.back = await w.inspect();
  loads = [];
  await w.goForward();
  await until('前进到 two', () => loads.some(u => u.endsWith('/two')));
  r.forward = await w.inspect();
  loads = [];
  await w.reload();
  await until('刷新', () => loads.some(u => u.endsWith('/two')));
  loads = [];
  await w.evaluateJavaScript(`(location.href=${JSON.stringify(`${base}/one`)},1)`); // 页面自己跳。跳完别接着测后退：没有用户点击的跳转，真 Chromium 后退时会略过它
  await until('页面自己跳到 one', () => loads.some(u => u.endsWith('/one')));
  r.jumped = await w.inspect();
  r.opened = msgs.filter(m => m.includes('opened ')).length;
  loads = [];
  await w.setHtml('<!doctype html><title>带基准</title><p>x</p>', `${base}/docs/`);
  await until('setHtml', () => loads.length);
  r.based = await w.evaluateJavaScript('[document.title,document.baseURI]');
  errors = [];
  await w.navigate(kuaw.getEnv('KUAW_M32_BAD') || `${base}/fail`);
  await until('失败事件', () => errors.length);
  r.error = errors[0];

  // 多实例：边建边拆，还没加载完就销毁
  for (let k = 0; k < 6; k++) { extra.value = 1 + (k % 4); await sleep(k * 7); extra.value = 0; await sleep(3); }
  extra.value = 3;
  await sleep(150);
  r.many = webview.info().instances;
  const pending = w.evaluateJavaScript('1+1').then(v => `ok ${v}`, e => `err ${e?.message ?? e}`); // 销毁时还没回来的调用也要有个结果，不能永远挂着
  alive.value = false;
  extra.value = 0;
  r.pending = await Promise.race([pending, sleep(3000).then(() => 'HANG')]);
  await until('全部销毁', () => webview.info().instances === 0);
}

onMounted(async () => {
  try {
    report.info = webview.info();
    report.forged = {};
    for (const [k, f] of Object.entries({ // 网页代码碰不到的入口，应用 JS 也不能拿它塞指针
      nobody: () => webview.open({ nodeId: 2, backend: 'evil' as any }), register: () => callExtension('webview', 'register', '12345678'), pointer: () => callExtension('webview_cef', 'register', '0x1000'), root: () => webview.open({ nodeId: 1, backend: list[0] as any }),
    })) {
      try { await f(); report.forged[k] = 'ACCEPTED'; } catch (e: any) { report.forged[k] = String(e?.message ?? e); }
    }
    for (const name of list) await run(name);
    for (const n of ['cef', 'servo']) report[`${n}Status`] = await callExtension(`webview_${n}`, 'info').then(x => JSON.parse(x.text), () => null);
    if (kuaw.getEnv('KUAW_M32_LEAVE') === '1') { extra.value = 2; await sleep(120); } // 留两个活的，让退出时去收拾
    step.value = 'DONE';
  } catch (e: any) {
    report.fatal = `${e?.message ?? e}\n${e?.stack ?? ''}`;
    step.value = 'FATAL';
  }
  if (out) kuaw.writeFile(out, JSON.stringify(report), false);
});
</script>

<template>
  <View class="col grow p-12 gap-8">
    <Text>{{ step }}</Text>
    <ScrollView class="h-300" :scroll-top="scroll">
      <WebView
        v-if="alive" ref="wv" class="h-460" :backend="kernel as any" :html="html" user-agent="KuawM32/1.0" init-script="window.__init='预注入'"
        @message="(d: string) => msgs.push(d)" @load="(e: any) => loads.push(e.url)" @error="(e: any) => errors.push(`${e.url} ${e.error}`)" @title-change="(t: string) => titles.push(t)"
      />
      <View class="h-200"><Text>下面还有内容，好让它滚得动</Text></View>
    </ScrollView>
    <View class="row gap-4"><WebView v-for="i in extra" :key="i" class="grow h-60" :backend="kernel as any" :url="`${base}/blue${i}`" /></View>
    <Dialog v-model:open="open" title="盖在网页上面" :width="360" :transition="false"><Text>弹窗内容</Text></Dialog>
  </View>
</template>
