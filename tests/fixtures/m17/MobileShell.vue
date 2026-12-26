<script setup lang="ts">
import { ref } from 'vue';
import { Button, Input, ScrollView, Text, useAppLifecycle, useViewport, View, type InputHandle } from '@kuaw/vue';
import { ShareSheetBar } from './ShareSheetBar.tsx';

const vp = useViewport();
const events = ref<string[]>([]);
const life = useAppLifecycle(ev => {
  events.value = [...events.value.slice(-5), `${ev.previous}->${ev.state}`];
});

const topField = ref('ops@example.com');
const bottomNote = ref('默认巡检备注');
const scrollOffset = ref(0);
const pressCount = ref(0);
const topInputRef = ref<InputHandle | null>(null);
const bottomInputRef = ref<InputHandle | null>(null);

function focusTop() {
  void topInputRef.value?.focus();
}

function focusBottom() {
  void bottomInputRef.value?.focus();
}
</script>

<template>
  <View class="col grow bg-#ffffff">
    <ShareSheetBar
      report-title="移动端巡检摘要"
      :report-body="`第一行：状态=${life.state}\n第二行：备注=${bottomNote}`"
      :attachments="['/tmp/inspect-a.json', '/tmp/inspect-b.csv']"
    />
    <View class="row items-center gap-8 px-12 py-6 bg-#f1f5f9">
      <Text class="text-12 text-#0f172a">
        {{ `VP:${Math.round(vp.width)}x${Math.round(vp.height)}|KB_OPEN:${vp.keyboardOpen}|KB_H:${Math.round(vp.keyboardHeight)}|SC:${Math.round(scrollOffset)}|PRESS:${pressCount}` }}
      </Text>
      <Button class="px-8 py-4 rounded-4 bg-#e2e8f0 text-12 text-#0f172a" @click="focusTop">聚焦顶部</Button>
      <Button class="px-8 py-4 rounded-4 bg-#e2e8f0 text-12 text-#0f172a" @click="focusBottom">聚焦底部</Button>
      <Button class="px-8 py-4 rounded-4 bg-#dbeafe text-12 text-#1d4ed8" @click="pressCount++">长按测试按钮</Button>
    </View>
    <Text class="px-12 py-4 text-11 text-#475569">{{ `TRAIL:${events.join(',') || 'init'}` }}</Text>
    <ScrollView class="col grow px-12 py-8 gap-12" @scroll="v => (scrollOffset = v)">
      <Input ref="topInputRef" v-model="topField" class="h-42 px-10 py-8 border-1 border-#94a3b8 rounded-6" placeholder="顶部联系人邮箱" />
      <View class="h-460 rounded-8 bg-#f8fafc p-12 border-1 border-#e2e8f0">
        <Text class="text-13 text-#334155">短表单中部卡片（内容高度小于视口，软键盘弹出时仍须自动上滚避让）</Text>
      </View>
      <Input ref="bottomInputRef" v-model="bottomNote" class="h-44 px-10 py-8 border-1 border-#2563eb rounded-6" placeholder="底部巡检备注输入框" />
    </ScrollView>
  </View>
</template>
