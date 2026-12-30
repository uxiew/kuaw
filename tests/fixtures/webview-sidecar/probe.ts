// tests/m32.mjs 用的最小应用：开一个 <WebView>，把“用上了哪个内核、出了什么错”写进文件。用来查内核缺失、版本不对、打成安装包之后这些情况。
import { defineComponent, h, onMounted, ref } from 'vue';
import { callExtension, createApp, quitApp, View, WebView, webview, type WebViewHandle } from '@kuaw/vue';

declare const kuaw: { getEnv(k: string): string; writeFile(path: string, data: string, ownerOnly: boolean): boolean };
const want = kuaw.getEnv('KUAW_M32_WANT') || undefined, out = kuaw.getEnv('KUAW_M32_OUT');
createApp(defineComponent({
  setup() {
    const wv = ref<WebViewHandle | null>(null), loads: string[] = [], errors: string[] = [];
    onMounted(async () => {
      const r: Record<string, unknown> = { info: webview.info() };
      for (let i = 0; i < 500 && !loads.length && !errors.length; i++) await new Promise(k => setTimeout(k, 10));
      if (loads.length) {
        r.eval = await wv.value!.evaluateJavaScript('document.title').then(v => v, (e: Error) => `错误：${e.message}`);
        r.backend = (await wv.value!.inspect()).backend;
      }
      for (const n of ['cef', 'servo']) r[n] = await callExtension(`webview_${n}`, 'info').then(x => JSON.parse(x.text), () => null);
      kuaw.writeFile(out, JSON.stringify({ ...r, loads, errors }), false);
      if (kuaw.getEnv('KUAW_M32_EXIT') === '1') setTimeout(() => quitApp(), 20);
    });
    return () => h(View, { class: 'col grow p-12' }, () => [h(WebView, {
      ref: wv, class: 'grow', backend: want as any, html: '<!doctype html><title>探针页</title><body style="background:#0033ff">x',
      onLoad: (e: any) => loads.push(e.url), onError: (e: any) => errors.push(e.error),
    })]);
  },
})).mount();
