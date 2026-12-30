<script setup lang="ts">
// Windows 真机验收用的界面。check.ps1 用环境变量告诉它跑哪一页，结果写成 JSON：
//   probe  最小检查：开一个网页，报告用上了哪个内核
//   desk   工作台：Monaco、Canvas、WebGL、3000 条消息、自动输入、弹窗
//   manual 给人手动试的工作台，点“保存记录”把网页里收到的事件存下来
import { onMounted, ref } from 'vue';
import { Button, callExtension, Dialog, fs, quitApp, Text, View, WebView, webview, type WebViewHandle } from '@kuaw/vue';

declare const kuaw: { getEnv(k: string): string; writeFile(path: string, data: string, ownerOnly: boolean): boolean };
const page = kuaw.getEnv('KUAW_CHECK_PAGE') || 'manual', out = kuaw.getEnv('KUAW_M32_OUT') || '', base = kuaw.getEnv('KUAW_M32_URL') || '';
const want = (kuaw.getEnv('KUAW_M32_WANT') || undefined) as any, hold = Number(kuaw.getEnv('KUAW_CHECK_HOLD') || 0);
const wv = ref<WebViewHandle | null>(null), open = ref(false), extra = ref(false), note = ref(page), r: Record<string, any> = { page };
const loads: string[] = [], errors: string[] = [];
let ready = false, echo = 0, wrong = 0;
const sleep = (ms: number) => new Promise<void>(ok => setTimeout(ok, ms));
const js = <T,>(code: string) => wv.value!.evaluateJavaScript<T>(code);
async function until(what: string, f: () => unknown, ms: number) {
  for (const end = Date.now() + ms; !(await f());) { if (Date.now() > end) throw Error(`等不到：${what}`); await sleep(10); }
}
/** 告诉脚本“到这一步了，轮到你”，脚本做完建一个 <结果文件>.<步骤>.go。脚本没反应也不会一直卡着 */
async function hand(step: string) {
  const at = await wv.value!.measure(), dpr = await js<number>('devicePixelRatio');
  kuaw.writeFile(`${out}.step`, JSON.stringify({ step, at, dpr }), false);
  await until(step, () => fs.exists(`${out}.${step}.go`), 25000).catch(() => { r[`${step}Skipped`] = true; });
}
const status = async () => {
  r.info = webview.info();
  r.cef = await callExtension('webview_cef', 'info').then(x => JSON.parse(x.text), (e: any) => ({ available: false, reason: String(e?.message ?? e) }));
  if (loads.length) r.inspect = await wv.value!.inspect().catch(() => null);
};

async function probe() {
  await until('网页加载', () => loads.length || errors.length, 20000);
  if (loads.length) r.title = await js('document.title');
}
async function desk() {
  const t0 = Date.now();
  await until('Monaco', () => ready || errors.length, 60000);
  if (!ready) throw Error(errors.join('；'));
  r.readyMs = Date.now() - t0;
  r.web = await js('R');
  await js('(scrollTest(),1)');
  await until('滚动', async () => (r.scroll = await js('window.scrolled||null')), 20000);
  await js('(ed1.setScrollTop(0),ed1.setPosition({lineNumber:1,column:1}),1)');
  await hand('focus');
  await until('焦点', () => js('ed1.hasTextFocus()'), 5000).catch(() => {});
  r.focused = await js('ed1.hasTextFocus()');
  await hand('type');
  await sleep(300);
  r.line1 = await js('ed1.getModel().getLineContent(1)');
  const N = 3000, t1 = Date.now();
  for (let i = 0; i < N; i++) void wv.value!.postMessage(`#${i}`);
  await until('3000 条回执', () => echo >= N, 30000).catch(() => {});
  r.flood = { n: echo, wrong, ms: Date.now() - t1, page: await js('[got,bad]') };
  open.value = true;
  await sleep(300);
  await hand('dialog');
  open.value = false;
  r.log = await js('log.slice(-200)');
}
async function save() {
  await status();
  r.manual = await js('({log:log.slice(-600),lines:ed1.getModel().getLinesContent().slice(0,5),input:inp.value,select:sel.value,layout:layoutNow()})').catch((e: any) => String(e?.message ?? e));
  r.errors = errors;
  note.value = kuaw.writeFile(out, JSON.stringify(r), false) ? `已保存 ${new Date().toLocaleTimeString()}` : '保存失败';
}
function onMessage(d: string) {
  if (d === 'monaco-ready') ready = true;
  else if (d[0] === '#') { if (Number(d.slice(1)) !== echo) wrong++; echo++; }
}
onMounted(async () => {
  if (page === 'manual') return;
  try { await (page === 'desk' ? desk() : probe()); } catch (e: any) { r.fatal = String(e?.message ?? e); }
  await status().catch(e => { r.statusError = String(e?.message ?? e); });
  kuaw.writeFile(out, JSON.stringify({ ...r, loads, errors }), false);
  await sleep(hold);
  void quitApp();
});
</script>

<template>
  <View class="col grow p-12 gap-8">
    <View class="row items-center gap-8">
      <Text>{{ note }}</Text>
      <template v-if="page === 'manual'">
        <Button @click="open = true">打开弹窗</Button>
        <Button @click="extra = !extra">再开一个网页</Button>
        <Button @click="wv!.goBack()">后退</Button>
        <Button @click="wv!.navigate(`${base}/app`)">回到工作台</Button>
        <Button @click="save">保存记录</Button>
      </template>
    </View>
    <View class="row grow gap-8">
      <WebView
        ref="wv" class="grow" :backend="want" :url="page === 'probe' ? undefined : `${base}/app`" :html="page === 'probe' ? '<!doctype html><title>探针页</title><body style=background:#0033ff>x' : undefined"
        @message="onMessage" @load="(e: any) => loads.push(e.url)" @error="(e: any) => errors.push(`${e.url} ${e.error}`)"
      />
      <WebView v-if="extra" class="w-260" :backend="want" :url="`${base}/blue1`" />
    </View>
    <Dialog v-model:open="open" title="盖在网页上面" :width="360"><Text>弹窗内容</Text></Dialog>
  </View>
</template>
