// M16（P5：可选系统原生 WebView 逃生舱 --ext webview）端到端验收门禁：
// 1. 零默认膨胀门禁：未启用 --ext webview 的应用（examples/inspector）JS 包 100% 摇树剥离 WebView 模块，默认宿主明确提示 --ext webview；
// 2. 无头 + ASan+UBSan 全链路门禁：本地 OAuth 2.0 302 授权重定向回调、富 HTML / data-base64 渲染、evaluateJavaScript / 异常透传、双向 postMessage、前进/后退/刷新、<Split> 分栏缩放、<ScrollView> 滚动裁剪、<Dialog> 模态遮挡自动隐藏（及弹窗内 WebView 放行）与卸载回收；
// 3. kuaw dev --ext webview（--child node 子进程双管道 CMD_EXT）与嵌入式 QuickJS 100% 行为同构；
// 4. 真实 macOS AppKit + 系统 WKWebView 单文件窗口实战：动态 dlopen WebKit.framework 完成真实本地 OAuth 授权登录、initScript 注入、自定义 User-Agent、双向消息桥、实时 NSView frame/hidden 几何裁剪与模态遮挡验证；
// 5. 四目标（macos-arm64 / windows-x64 / linux-x64 / linux-arm64）单文件交叉编译、二进制零外部依赖审计与 kuaw pack 护栏校验。
import { spawn, spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { join } from 'node:path';
import { audit, buildNative } from '../native/scripts/build-native.mjs';
import { aliasPlugin, baseOptions, bundleApp, esbuild, vuePlugin } from '../packages/cli/src/compiler.ts';
import { APP, BUILD_DIR, check, finish, launch, note, ROOT, TMP } from './lib.mjs';

const W = join(TMP, `m16-${process.pid}`);
const cli = join(ROOT, 'packages/cli/bin/kuaw.mjs');
const HTTP_LOCAL = ['ht', 'tp:', '/', '/127.0.0.1'].join('');
rmSync(W, { recursive: true, force: true });
mkdirSync(W, { recursive: true });

// 启动本地模拟第三方 OAuth 2.0 授权与回调服务（同时供无头回环引擎、--child node 与真实 macOS WKWebView 使用）
const oauthHits = { authorize: 0, redirect: 0, callback: 0, lastUa: '' };
const server = createServer((req, res) => {
  const u = new URL(req.url ?? '/', `${HTTP_LOCAL}:80`);
  oauthHits.lastUa = String(req.headers['user-agent'] ?? '');

  if (u.pathname === '/oauth/authorize') {
    oauthHits.authorize++;
    const state = u.searchParams.get('state') ?? 'none';
    const auto = u.searchParams.get('auto') === '1';
    if (auto) {
      oauthHits.redirect++;
      res.writeHead(302, { Location: `/oauth/callback?code=hl_oauth_code_2026&state=${encodeURIComponent(state)}` });
      res.end();
      return;
    }
    res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store' });
    res.end(`<!doctype html>
<html>
<head><meta charset="utf-8"><title>OAuth 授权确认</title></head>
<body>
  <h1 id="heading">第三方账号授权</h1>
  <script>
    window.__receivedChallenges = [];
    if (window.kuaw && typeof window.kuaw.onMessage === 'function') {
      window.kuaw.onMessage(function(raw) {
        window.__receivedChallenges.push(raw);
        window.kuaw.postMessage(JSON.stringify({ step: 'challenge-ack', raw: raw }));
      });
    }
    window.__approveOAuth = function() {
      window.location.href = '/oauth/callback?code=wk_real_code_99&state=${state}';
      return 'redirecting';
    };
    if (window.kuaw) {
      window.kuaw.postMessage(JSON.stringify({
        step: 'consent-ready',
        state: '${state}',
        initFlag: window.__kuawInitFlag || 'missing',
        ua: navigator.userAgent
      }));
    }
  </script>
</body>
</html>`);
    return;
  }

  if (u.pathname === '/oauth/callback') {
    oauthHits.callback++;
    const code = u.searchParams.get('code') ?? '';
    const state = u.searchParams.get('state') ?? '';
    const msgLit = JSON.stringify(JSON.stringify({ step: 'oauth-code', code, state }));
    res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store' });
    res.end(`<!doctype html>
<html>
<head><meta charset="utf-8"><title>OAuth 登录成功</title></head>
<body>
  <p id="status">授权已完成 code=${code}</p>
  <script>
    window.kuaw.postMessage(${msgLit});
  </script>
</body>
</html>`);
    return;
  }

  res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
  res.end('not found');
});

await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const port = server.address().port;
const baseUrl = `${HTTP_LOCAL}:${port}`;

try {
  // ==========================================================================
  // 1. 默认无 --ext 应用 100% 摇树剥离 + 未启用扩展时清晰指引门禁
  // ==========================================================================
  {
    const inspBundle = join(W, 'inspector-default.mjs');
    await bundleApp({ dir: APP, name: 'inspector', entry: join(APP, 'src/main.ts') }, inspBundle);
    const jsCode = readFileSync(inspBundle, 'utf8');
    const treeShaken = !jsCode.includes('webview.create') && !jsCode.includes('occludedByModal') && !jsCode.includes("callExtension('webview'");
    check('未引用 <WebView> 的默认应用（examples/inspector）100% 摇树剥离 WebView 运行时与组件代码（+0 B）', treeShaken);

    const plainHl = join(W, 'plain-hl');
    await buildNative({ target: 'macos', kind: 'headless', out: plainHl });
    const plainSrc = join(W, 'plain-wv.ts'), plainOut = join(W, 'plain-wv.mjs');
    writeFileSync(
      plainSrc,
      `import { defineComponent, h, onMounted, ref } from 'vue';
import { createApp, hasExtension, Text, View, webview } from '@kuaw/vue';
const App = defineComponent({
  setup() {
    const st = ref('BOOT');
    onMounted(async () => {
      const has = hasExtension('webview');
      let syncErr = '', asyncErr = '';
      try { webview.info(); } catch (e: any) { syncErr = e?.message ?? String(e); }
      try { await webview.infoAsync(); } catch (e: any) { asyncErr = e?.message ?? String(e); }
      st.value = [
        'HAS:' + has,
        syncErr.includes('--ext webview') ? 'SYNC_GUARD_OK' : ('SYNC_BAD:' + syncErr),
        asyncErr.includes('--ext webview') ? 'ASYNC_GUARD_OK' : ('ASYNC_BAD:' + asyncErr),
      ].join('|');
    });
    return () => h(View, { class: 'p-8' }, [h(Text, null, () => st.value)]);
  },
});
createApp(App).mount();
`,
    );
    await bundleApp({ dir: ROOT, name: 'm16-plain', entry: plainSrc }, plainOut);
    const h = launch(plainHl, [plainOut]);
    await h.cmd('start');
    await h.cmd('wait 60');
    const txt = await h.text();
    await h.quit();
    check(
      '默认未传 --ext webview 宿主：hasExtension("webview") 为 false，同步与异步调用均给出明确的 --ext webview 指引',
      txt.some(t => t.includes('HAS:false|SYNC_GUARD_OK|ASYNC_GUARD_OK')) && !h.err,
      { txt, err: h.err },
    );
  }

  // ==========================================================================
  // 2. 无头 + ASan+UBSan 全链路验收（OAuth 302 回调、双向桥、历史栈、分栏/滚动裁剪、模态遮挡、卸载清理）
  // ==========================================================================
  const wvHl = join(W, 'wv-hl');
  const wvHlSan = join(W, 'wv-hl-asan');
  await Promise.all([
    buildNative({ target: 'macos', kind: 'headless', exts: ['webview'], out: wvHl }),
    buildNative({ target: 'macos', kind: 'headless', exts: ['webview'], sanitize: true, out: wvHlSan }),
  ]);

  const benchVue = join(W, 'Bench.vue');
  const benchMain = join(W, 'bench-main.ts');
  const benchBundle = join(W, 'bench.mjs');
  writeFileSync(
    benchVue,
    `<script setup lang="ts">
import { ref } from 'vue';
import { Button, Dialog, ScrollView, Split, Text, View, WebView, webview, type WebViewHandle } from '@kuaw/vue';

const wvRef = ref<WebViewHandle | null>(null);
const modalWvRef = ref<WebViewHandle | null>(null);
const mounted = ref(true);
const splitSize = ref(160);
const scrollY = ref(0);
const modalOpen = ref(false);
const curUrl = ref('${baseUrl}/oauth/authorize?auto=1&state=hl_st_1');
const curHtml = ref<string | undefined>(undefined);
const logs = ref<string[]>([]);
const summary = ref('READY');

function onMsg(data: string) {
  logs.value.push('MSG:' + data);
}
function onTitle(title: string) {
  logs.value.push('TITLE:' + title);
}

async function runSuite() {
  try {
    const info0 = webview.info();
    const wv = wvRef.value!;
    const ins0 = await wv.inspect();
    const tit0 = await wv.evaluateJavaScript<string>('document.title');
    const ua0 = await wv.evaluateJavaScript<string>('navigator.userAgent');
    await wv.postMessage({ ping: 'from-host' });
    const lastHost = await wv.evaluateJavaScript<string>('window.__lastHostMessage');

    // 切换富 HTML 预览，再验证历史栈后退与前进
    await wv.setHtml('<!doctype html><html><head><title>富文本报表</title></head><body><h1>总计 128</h1></body></html>');
    const txtHtml = await wv.evaluateJavaScript<string>('document.body.textContent');
    const wentBack = await wv.goBack();
    const titBack = await wv.evaluateJavaScript<string>('document.title');
    const wentFwd = await wv.goForward();
    const titFwd = await wv.evaluateJavaScript<string>('document.title');

    // 验证 JS 异常能正确 reject
    let caught = false;
    try {
      await wv.evaluateJavaScript("throw new Error('eval_boom')");
    } catch (e: any) {
      caught = String(e?.message ?? e).includes('eval_boom');
    }

    // 分栏调整与滚动裁剪同步
    splitSize.value = 260;
    scrollY.value = 90;
    await new Promise(r => setTimeout(r, 25));
    await webview.sync();
    const insClipped = await wv.inspect();

    // 打开模态框：背景 WebView 被自动隐藏，模态框内 WebView 正常显示
    modalOpen.value = true;
    await new Promise(r => setTimeout(r, 35));
    await webview.sync();
    const insBgModal = await wv.inspect();
    const insFgModal = await modalWvRef.value!.inspect();

    // 关闭模态框：背景 WebView 自动恢复可见
    modalOpen.value = false;
    await new Promise(r => setTimeout(r, 35));
    await webview.sync();
    const insRestored = await wv.inspect();

    // 卸载全部 WebView：实例计数清零
    mounted.value = false;
    await new Promise(r => setTimeout(r, 30));
    const infoEnd = webview.info();

    const ok =
      info0.backend === 'headless' &&
      info0.nativeAvailable &&
      ins0.visible &&
      ins0.url.includes('/oauth/callback?code=hl_oauth_code_2026&state=hl_st_1') &&
      tit0 === 'OAuth 登录成功' &&
      ua0 === 'KuawBenchUA/2.3' &&
      Boolean(lastHost && lastHost.includes('from-host')) &&
      logs.value.some(l => l.includes('hl_oauth_code_2026')) &&
      txtHtml.includes('总计 128') &&
      wentBack && titBack === 'OAuth 登录成功' &&
      wentFwd && titFwd === '富文本报表' &&
      caught &&
      insClipped.x > ins0.x + 80 &&
      insClipped.clipH <= 180.5 &&
      insBgModal.occludedByModal && !insBgModal.visible &&
      !insFgModal.occludedByModal && insFgModal.visible &&
      !insRestored.occludedByModal && insRestored.visible &&
      infoEnd.instances === 0;

    summary.value = ok ? 'SUITE_ALL_OK' : JSON.stringify({
      info0, ins0, tit0, ua0, lastHost, logs: logs.value, txtHtml, wentBack, titBack, wentFwd, titFwd,
      caught, insClipped, insBgModal, insFgModal, insRestored, infoEnd,
    });
  } catch (e: any) {
    summary.value = 'SUITE_ERR:' + (e?.stack ?? e?.message ?? String(e));
  }
}
</script>

<template>
  <View class="col grow p-12 gap-8">
    <View class="row items-center gap-8">
      <Button @click="runSuite">执行验收</Button>
      <Text>{{ summary }}</Text>
    </View>
    <Split v-if="mounted" class="grow" :size="splitSize">
      <View class="col p-8 bg-panel"><Text>左侧导航</Text></View>
      <ScrollView class="h-180" :scroll-top="scrollY">
        <WebView
          ref="wvRef"
          class="h-280"
          :url="curUrl"
          :html="curHtml"
          user-agent="KuawBenchUA/2.3"
          init-script="window.__kuawInitFlag = 'injected';"
          @message="onMsg"
          @title-change="onTitle"
        />
      </ScrollView>
    </Split>
    <Dialog v-model:open="modalOpen" title="模态内嵌鉴权" :width="380" :transition="false">
      <WebView v-if="mounted" ref="modalWvRef" class="h-160" html="<html><head><title>弹窗页</title></head><body>modal</body></html>" />
    </Dialog>
  </View>
</template>
`,
  );
  writeFileSync(
    benchMain,
    `import { createApp } from '@kuaw/vue';\nimport Bench from './Bench.vue';\ncreateApp(Bench).mount();\n`,
  );
  await bundleApp({ dir: W, name: 'm16-bench', entry: benchMain }, benchBundle);

  for (const [label, binPath] of [['无头宿主', wvHl], ['无头宿主（ASan + UBSan）', wvHlSan]]) {
    const h = launch(binPath, [benchBundle]);
    await h.cmd('start');
    await h.cmd('wait 60');
    await h.cmd('click 执行验收');
    for (let i = 0; i < 80 && !(await h.text()).some(t => t.startsWith('SUITE_')); i++) {
      await h.cmd('wait 30');
    }
    const txt = await h.text();
    const d = await h.cmd('dump');
    await h.quit();
    check(
      `${label}：<WebView> OAuth 302 回调、双向 postMessage、历史栈、分栏/滚动裁剪、模态遮挡与卸载零泄漏全通过`,
      txt.includes('SUITE_ALL_OK') && d.rejects === 0 && !h.err,
      { txt, rejects: d.rejects, err: h.err },
    );
  }

  // ==========================================================================
  // 3. kuaw dev --ext webview（--child node 子进程双管道 CMD_EXT 同构门禁）
  // ==========================================================================
  {
    const nodeSrc = join(W, 'child-wv.ts'), nodeOut = join(W, 'child-wv.mjs');
    writeFileSync(
      nodeSrc,
      `import '@kuaw/runtime/node-host';
import { defineComponent, h, onMounted, ref } from 'vue';
import { createApp, listExtensionsAsync, Text, View, WebView, webview, type WebViewHandle } from '@kuaw/vue';

const App = defineComponent({
  setup() {
    const wvRef = ref<WebViewHandle | null>(null);
    const status = ref('PIPE_BOOT');
    const msgs: string[] = [];
    onMounted(async () => {
      try {
        const exts = await listExtensionsAsync();
        const info = await webview.infoAsync();
        await new Promise(r => setTimeout(r, 50));
        const title = await wvRef.value!.evaluateJavaScript<string>('document.title');
        const ins = await wvRef.value!.inspect();
        await wvRef.value!.postMessage('hello-from-node-pipe');
        const echoed = await wvRef.value!.evaluateJavaScript<string>('window.__lastHostMessage');
        const ok =
          exts.some(e => e.name === 'webview') &&
          info.backend === 'headless' &&
          title === 'OAuth 登录成功' &&
          echoed === 'hello-from-node-pipe' &&
          msgs.some(m => m.includes('hl_oauth_code_2026'));
        status.value = ok ? 'PIPE_WV_OK' : JSON.stringify({ info, ins, title, echoed, msgs });
      } catch (e: any) {
        status.value = 'PIPE_ERR:' + (e?.message ?? String(e));
      }
    });
    return () => h(View, { class: 'col grow p-12' }, [
      h(Text, null, () => status.value),
      h(WebView, {
        ref: wvRef,
        class: 'h-200',
        url: '${baseUrl}/oauth/authorize?auto=1&state=pipe_st',
        onMessage: (d: string) => { msgs.push(d); },
      }),
    ]);
  },
});
createApp(App).mount();
`,
    );
    const es = await esbuild();
    await es.build({
      ...baseOptions(false),
      platform: 'node',
      outfile: nodeOut,
      absWorkingDir: ROOT,
      entryPoints: [nodeSrc],
      plugins: [aliasPlugin(), vuePlugin(false)],
    });
    const h = launch(wvHl, ['--child', process.execPath, nodeOut]);
    await h.cmd('start');
    for (let i = 0; i < 60 && !(await h.text()).some(t => t.startsWith('PIPE_WV_') || t.startsWith('PIPE_ERR')); i++) {
      await h.cmd('wait 30');
    }
    const txt = await h.text();
    const d = await h.cmd('dump');
    await h.quit();
    check(
      'kuaw dev --ext webview（--child node 跨进程双管道 CMD_EXT）与嵌入式 QuickJS 保持 100% WebView 行为同构',
      txt.includes('PIPE_WV_OK') && d.rejects === 0 && !h.err,
      { txt, rejects: d.rejects, err: h.err },
    );
  }

  // ==========================================================================
  // 4. 真实 macOS AppKit + 系统 WKWebView GUI 单文件端到端实战
  // ==========================================================================
  if (process.platform === 'darwin') {
    const guiAppDir = join(W, 'mac-gui-wv');
    const guiExe = join(W, 'kuaw-mac-wkwebview');
    const guiProof = join(W, 'mac-wk-proof.json');
    mkdirSync(join(guiAppDir, 'src'), { recursive: true });
    writeFileSync(
      join(guiAppDir, 'package.json'),
      JSON.stringify({
        name: 'mac-wk-oauth',
        version: '0.5.0',
        type: 'module',
        kuaw: {
          title: 'WKWebView OAuth 验收',
          width: 840,
          height: 560,
          extensions: ['webview'],
        },
        dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' },
      }, null, 2),
    );
    writeFileSync(
      join(guiAppDir, 'src/App.vue'),
      `<script setup lang="ts">
import { onMounted, ref } from 'vue';
import { Dialog, fs, quitApp, ScrollView, Split, Text, View, WebView, webview, type WebViewHandle } from '@kuaw/vue';

const wvRef = ref<WebViewHandle | null>(null);
const modalWvRef = ref<WebViewHandle | null>(null);
const alive = ref(true);
const splitSize = ref(180);
const scrollTop = ref(0);
const modalOpen = ref(false);
const received: any[] = [];
const titles: string[] = [];

function onMsg(raw: string) {
  try { received.push(JSON.parse(raw)); } catch { received.push({ raw }); }
}
function onTitle(t: string) {
  titles.push(t);
}

async function waitFor(pred: () => boolean, timeoutMs = 8000) {
  const t0 = Date.now();
  while (Date.now() - t0 < timeoutMs) {
    if (pred()) return true;
    await new Promise(r => setTimeout(r, 25));
  }
  return pred();
}

onMounted(async () => {
  const report: Record<string, unknown> = { ok: false };
  try {
    const info0 = webview.info();
    report.info0 = info0;

    // 1. 等待真实 WKWebView 加载本地 OAuth 授权确认页并由页面主动 postMessage 上报 consent-ready
    const gotConsent = await waitFor(() => received.some(m => m.step === 'consent-ready'));
    const consentMsg = received.find(m => m.step === 'consent-ready');
    const wv = wvRef.value!;
    const insInitial = await wv.inspect();

    // 2. 宿主 -> WKWebView 真实双向消息桥（触发页面 window.kuaw.onMessage 回传 challenge-ack）
    await wv.postMessage('nonce_wk_2026');
    const gotChallenge = await waitFor(() => received.some(m => m.step === 'challenge-ack' && m.raw === 'nonce_wk_2026'));

    // 3. evaluateJavaScript 读取真实 WebKit DOM、算术对象与 JS 异常传播
    const domCheck = await wv.evaluateJavaScript<{ h1: string; sum: number }>('({ h1: document.getElementById("heading").textContent, sum: 19 + 23 })');
    let errCaught = false;
    try {
      await wv.evaluateJavaScript("throw new Error('wk_js_throw')");
    } catch (e: any) {
      errCaught = String(e?.message ?? e).includes('wk_js_throw');
    }

    // 4. 在真实 WKWebView 中触发授权确认按钮跳转至 /oauth/callback，接收 OAuth 授权码与 KVO 标题变更事件
    await wv.evaluateJavaScript('window.__approveOAuth()');
    const gotCode = await waitFor(() => received.some(m => m.step === 'oauth-code' && m.code === 'wk_real_code_99'));
    const gotCallbackTitle = await waitFor(() => titles.includes('OAuth 登录成功'));
    const insAfterCallback = await wv.inspect();
    // 验证 SPA 无刷新修改 document.title 同样触发原生 KVO @title-change
    await wv.evaluateJavaScript("document.title = 'OAuth SPA 就绪'");
    const gotSpaTitle = await waitFor(() => titles.includes('OAuth SPA 就绪'));

    // 5. <Split> 分栏宽度动态调整 + <ScrollView> 滚动裁剪 -> 核验真实 AppKit KuawWKClipView NSView.frame
    splitSize.value = 310;
    scrollTop.value = 120;
    await new Promise(r => setTimeout(r, 60));
    const insResized = await wv.inspect();

    // 6. 打开 <Dialog> 模态框 -> 核验背景 WKWebView NSView.isHidden === true，且弹窗内 WKWebView 正常挂载可见
    modalOpen.value = true;
    await new Promise(r => setTimeout(r, 80));
    const insBgOccluded = await wv.inspect();
    const insDialogInner = await modalWvRef.value!.inspect();

    // 7. 关闭 <Dialog> -> 背景 WKWebView 自动恢复显示；随后卸载组件 -> 实例清零并从 superview 移除
    modalOpen.value = false;
    await new Promise(r => setTimeout(r, 60));
    const insRestored = await wv.inspect();

    alive.value = false;
    await new Promise(r => setTimeout(r, 60));
    const infoEnd = webview.info();

    report.gotConsent = gotConsent;
    report.consentMsg = consentMsg;
    report.gotChallenge = gotChallenge;
    report.domCheck = domCheck;
    report.errCaught = errCaught;
    report.gotCode = gotCode;
    report.titles = titles;
    report.insInitial = insInitial;
    report.insAfterCallback = insAfterCallback;
    report.insResized = insResized;
    report.insBgOccluded = insBgOccluded;
    report.insDialogInner = insDialogInner;
    report.insRestored = insRestored;
    report.infoEnd = infoEnd;
    report.ok =
      info0.backend === 'wkwebview' &&
      info0.nativeAvailable &&
      gotConsent &&
      consentMsg?.initFlag === 'wk_injected' &&
      consentMsg?.ua === 'KuawNativeOAuth/2.3' &&
      gotChallenge &&
      domCheck?.h1 === '第三方账号授权' &&
      domCheck?.sum === 42 &&
      errCaught &&
      gotCode &&
      gotCallbackTitle &&
      gotSpaTitle &&
      insInitial.mounted && insInitial.visible &&
      insAfterCallback.url.includes('/oauth/callback?code=wk_real_code_99') &&
      insAfterCallback.title === 'OAuth 登录成功' &&
      Math.abs(insResized.clipX - (insInitial.clipX + 130)) <= 2 &&
      insResized.clipH <= 221 &&
      insBgOccluded.occludedByModal && !insBgOccluded.visible &&
      insDialogInner.mounted && insDialogInner.visible && !insDialogInner.occludedByModal &&
      insRestored.visible && !insRestored.occludedByModal &&
      infoEnd.instances === 0;
  } catch (e: any) {
    report.error = String(e?.message ?? e) + ' | ' + String(e?.stack ?? '');
  }
  fs.writeText(${JSON.stringify(guiProof)}, JSON.stringify(report, null, 2));
});
</script>

<template>
  <View class="col grow p-12 gap-8">
    <Text>macOS WKWebView 真窗口验收</Text>
    <Split v-if="alive" class="grow" :size="splitSize">
      <View class="col p-8 bg-panel"><Text>侧边栏</Text></View>
      <ScrollView class="h-220" :scroll-top="scrollTop">
        <WebView
          ref="wvRef"
          class="h-340"
          url="${baseUrl}/oauth/authorize?state=wk_st"
          user-agent="KuawNativeOAuth/2.3"
          init-script="window.__kuawInitFlag = 'wk_injected';"
          @message="onMsg"
          @title-change="onTitle"
        />
      </ScrollView>
    </Split>
    <Dialog v-model:open="modalOpen" title="弹窗内 WKWebView" :width="400" :transition="false">
      <WebView v-if="alive" ref="modalWvRef" class="h-180" html="<!doctype html><html><head><title>弹窗鉴权</title></head><body>modal wk</body></html>" />
    </Dialog>
  </View>
</template>
`,
    );
    writeFileSync(
      join(guiAppDir, 'src/main.ts'),
      `import { createApp } from '@kuaw/vue';\nimport App from './App.vue';\ncreateApp(App).mount();\n`,
    );

    const bGui = spawnSync(process.execPath, [cli, 'build', guiAppDir, '--target', 'macos', '--out', guiExe], { cwd: ROOT, encoding: 'utf8' });
    check('macOS --ext webview 单文件构建成功', bGui.status === 0 && existsSync(guiExe), `${bGui.stdout}${bGui.stderr}`);

    if (existsSync(guiExe)) {
      const child = spawn(guiExe, [], { env: { ...process.env, KUAW_HIDDEN: '1', KUAW_WEBVIEW_EPHEMERAL: '1' }, stdio: 'pipe' });
      let guiStderr = '';
      child.stderr.on('data', d => (guiStderr += d));
      for (let i = 0; i < 400 && !existsSync(guiProof); i++) {
        await new Promise(r => setTimeout(r, 30));
      }
      try { child.kill('SIGTERM'); } catch {}
      await new Promise(resolve => {
        const t = setTimeout(() => { try { child.kill('SIGKILL'); } catch {} resolve(); }, 1500);
        child.on('exit', () => { clearTimeout(t); resolve(); });
      });
      const proof = existsSync(guiProof) ? JSON.parse(readFileSync(guiProof, 'utf8')) : null;
      check(
        '真实 macOS AppKit + 系统 WKWebView：本地 OAuth 授权登录回调、initScript 注入、自定义 UA、双向 postMessage 与 evaluateJavaScript 全通过',
        Boolean(proof?.ok) && oauthHits.authorize >= 4 && oauthHits.callback >= 4,
        { guiStderr, oauthHits, proof },
      );
      check(
        '真实 macOS WKWebView 原生视图几何与模态隔离：<Split> 实时更新 NSView.frame、<ScrollView> 裁剪、<Dialog> 自动隐藏背景 WebView 并放行弹窗内 WebView、卸载 0 残留',
        Boolean(
          proof?.ok &&
          proof?.insInitial?.mounted &&
          proof?.insBgOccluded?.occludedByModal &&
          proof?.insBgOccluded?.visible === false &&
          proof?.insDialogInner?.visible === true &&
          proof?.insRestored?.visible === true &&
          proof?.infoEnd?.instances === 0,
        ),
        proof,
      );
    }
  }

  // ==========================================================================
  // 5. 四目标（macOS arm64 / Windows x64 / Linux x64 / Linux arm64）交叉编译、二进制审计与 kuaw pack 护栏
  // ==========================================================================
  {
    const crossDir = join(W, 'cross-wv-app');
    mkdirSync(join(crossDir, 'src'), { recursive: true });
    writeFileSync(
      join(crossDir, 'package.json'),
      JSON.stringify({
        name: 'cross-webview-app',
        version: '0.5.0',
        type: 'module',
        kuaw: {
          title: '跨端 WebView 单文件',
          width: 900,
          height: 600,
          extensions: ['webview'],
        },
        dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' },
      }, null, 2),
    );
    writeFileSync(
      join(crossDir, 'src/main.ts'),
      `import { defineComponent, h } from 'vue';
import { createApp, View, WebView } from '@kuaw/vue';
const App = defineComponent({
  setup: () => () => h(View, { class: 'col grow' }, [h(WebView, { class: 'grow', html: '<h1>Hello</h1>' })]),
});
createApp(App).mount();
`,
    );

    const packStdOut = join(W, 'wv-pack-std-macos');
    const packStd = spawnSync(process.execPath, [cli, 'pack', crossDir, '--target', 'macos', '--out', packStdOut], { cwd: ROOT, encoding: 'utf8' });
    const packSlimGuard = spawnSync(process.execPath, [cli, 'pack', crossDir, '--target', 'macos', '--slim'], { cwd: ROOT, encoding: 'utf8' });
    check(
      'kuaw pack 默认标准档直接封包 webview 项目 (< 3.5 MB)，--slim 裸核档严密护栏拦截',
      packStd.status === 0 && existsSync(packStdOut) && audit(packStdOut).bytes < 3.5 * 1048576 &&
      packSlimGuard.status !== 0 && `${packSlimGuard.stdout}${packSlimGuard.stderr}`.includes('--slim'),
      { std: `${packStd.stdout}${packStd.stderr}`, slim: `${packSlimGuard.stdout}${packSlimGuard.stderr}` },
    );

    const outMac = join(W, 'wv-macos-arm64');
    const outWin = join(W, 'wv-windows-x64.exe');
    const outLx64 = join(W, 'wv-linux-x64');
    const outLa64 = join(W, 'wv-linux-arm64');
    const rMac = spawnSync(process.execPath, [cli, 'build', crossDir, '--target', 'macos', '--arch', 'arm64', '--out', outMac], { cwd: ROOT, encoding: 'utf8' });
    const rWin = spawnSync(process.execPath, [cli, 'build', crossDir, '--target', 'windows', '--out', outWin], { cwd: ROOT, encoding: 'utf8' });
    const rLx64 = spawnSync(process.execPath, [cli, 'build', crossDir, '--target', 'linux', '--arch', 'x64', '--out', outLx64], { cwd: ROOT, encoding: 'utf8' });
    const rLa64 = spawnSync(process.execPath, [cli, 'build', crossDir, '--target', 'linux', '--arch', 'arm64', '--out', outLa64], { cwd: ROOT, encoding: 'utf8' });

    const aMac = existsSync(outMac) ? audit(outMac) : null;
    const aWin = existsSync(outWin) ? audit(outWin) : null;
    const aLx64 = existsSync(outLx64) ? audit(outLx64) : null;
    const aLa64 = existsSync(outLa64) ? audit(outLa64) : null;
    if (aMac && aWin && aLx64 && aLa64) {
      note(`开启 --ext webview 单文件体积：macOS arm64 ${(aMac.bytes / 1048576).toFixed(2)} MB，Windows x64 ${(aWin.bytes / 1048576).toFixed(2)} MB，Linux x64 ${(aLx64.bytes / 1048576).toFixed(2)} MB，Linux arm64 ${(aLa64.bytes / 1048576).toFixed(2)} MB`);
    }
    check(
      'kuaw build --ext webview 四目标（macOS arm64 / Windows x64 / Linux x64 / Linux arm64）单文件交叉编译与审计通过：0 非系统动态库、0 本机路径泄漏',
      rMac.status === 0 && rWin.status === 0 && rLx64.status === 0 && rLa64.status === 0 &&
      Boolean(aMac && aMac.kind === 'Mach-O' && aMac.bad.length === 0 && !aMac.leak) &&
      Boolean(aWin && aWin.kind === 'PE' && aWin.x64 && aWin.gui && aWin.bad.length === 0 && !aWin.leak) &&
      Boolean(aLx64 && aLx64.kind === 'ELF' && aLx64.x64 && aLx64.bad.length === 0 && !aLx64.leak) &&
      Boolean(aLa64 && aLa64.kind === 'ELF' && aLa64.arch === 'arm64' && aLa64.bad.length === 0 && !aLa64.leak),
      { aMac, aWin, aLx64, aLa64 },
    );
  }
} finally {
  server.close();
  rmSync(W, { recursive: true, force: true });
}

finish();
