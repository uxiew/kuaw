// 深色 Windows 上看 WebView：左边是内联 HTML，右边是一个会跟随系统变深色的普通网页。结果写到 PROBE_OUT，窗口留着给外面取颜色。
import { defineComponent, h, ref } from 'vue';
import { createApp, fs, os, View, WebView, windowControl, type WebViewHandle } from '@kuaw/vue';

const out = os.env('PROBE_OUT') ?? '', HTML = '<!doctype html><title>内联</title><body style="font:15px sans-serif"><b id=a>中文 emoji 😀</b><input></body>';
const rep: Record<string, unknown> = {};
const save = async () => { await fs.writeText(`${out}.tmp`, JSON.stringify(rep)); await fs.rename(`${out}.tmp`, out); };
const App = defineComponent({
  setup() {
    const l = ref<WebViewHandle | null>(null), r = ref<WebViewHandle | null>(null), html = ref(HTML);
    const look = `JSON.stringify({ dark: matchMedia('(prefers-color-scheme: dark)').matches, text: document.querySelector('#a')?.textContent, size: document.documentElement.outerHTML.length })`;
    const seen = async (who: string, el: WebViewHandle | null, url: string) => {
      rep[who] = { url, ...JSON.parse(await el!.evaluateJavaScript<string>(look)) };
      await save();
      if (who === 'left' && html.value === HTML) setTimeout(() => { html.value = `<!doctype html><b id=a>大网页</b><p>${'x'.repeat(1_500_000)}`; }, 9000); // 留 9 秒给外面取颜色，再换成 1.5 MB 的
    };
    void windowControl.setAlwaysOnTop(true);
    void windowControl.getBounds().then(async was => { const now = await windowControl.setBounds({ x: 60, y: 60 }); rep.size = [was?.width, was?.height, now?.width, now?.height]; }); // 只给位置，大小不能动
    return () => h(View, { class: 'row grow' }, () => [
      h(WebView, { ref: l, class: 'grow', html: html.value, onLoad: (e: { url: string }) => void seen(html.value === HTML ? 'left' : 'big', l.value, e.url), onError: (e: unknown) => { rep.error = e; void save(); } }),
      h(WebView, { ref: r, class: 'grow', url: os.env('PROBE_URL'), onLoad: (e: { url: string }) => void seen('right', r.value, e.url) }),
    ]);
  },
});
createApp(App).mount();
