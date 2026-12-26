<script setup lang="ts">
import { ref } from 'vue';
import {
  Button, Dialog, Split, Text, View, WebView, webview,
  type WebViewBackendInfo, type WebViewHandle, type WebViewLoadEvent,
} from '@kuaw/vue';
import { PreviewCard } from './PreviewCard.tsx';

const wvRef = ref<WebViewHandle | null>(null);
const targetUrl = ref('about:blank');
const pageTitle = ref('');
const lastMsg = ref('');
const modalOpen = ref(false);
const backendInfo = ref<WebViewBackendInfo | null>(null);

async function probe() {
  backendInfo.value = await webview.infoAsync();
  const res = await wvRef.value?.evaluateJavaScript<{ ok: boolean }>('({ ok: true })');
  if (res?.ok) {
    await wvRef.value?.postMessage({ ack: true });
  }
}

function onLoaded(ev: WebViewLoadEvent) {
  pageTitle.value = ev.title;
}
</script>

<template>
  <View class="col grow p-12 gap-8">
    <View class="row items-center gap-8">
      <Button @click="probe">探测 WebView</Button>
      <Text>{{ pageTitle }} / {{ lastMsg }}</Text>
    </View>
    <Split class="grow" :default-size="260">
      <WebView
        ref="wvRef"
        class="grow"
        :url="targetUrl"
        user-agent="KuawOAuth/2.3"
        init-script="window.__ready = true;"
        @load="onLoaded"
        @message="(d) => (lastMsg = d)"
        @title-change="(t) => (pageTitle = t)"
      />
      <PreviewCard html="<h1>富文本预览</h1>" />
    </Split>
    <Dialog v-model:open="modalOpen" title="弹窗内鉴权" :width="420">
      <WebView class="h-240" html="<p>扫码确认</p>" />
    </Dialog>
  </View>
</template>
