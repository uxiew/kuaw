<script setup lang="ts">
import { ref } from 'vue';
import { notify, os, setTheme, Text, View } from '@kuaw/vue';
import {
  Badge, Card, CardContent, CardDescription, CardFooter, CardHeader, CardTitle,
  registerUiThemes, Switch, ToastHost, UiButton, useToast,
} from '@kuaw/ui';

registerUiThemes();
const toast = useToast();
const count = ref(0);
const dark = ref(false);
const target = `${os.platform()}-${os.arch()}`;

function toggleDark(v: boolean) {
  dark.value = v;
  setTheme(v ? 'dark' : 'light');
}

async function pingSystem() {
  toast.success('状态已同步', `当前计数 ${count.value}`);
  await notify({ title: 'Hello kuaw', body: `来自 ${target} 原生窗口的通知（计数 ${count.value}）` });
}
</script>

<template>
  <View class="col grow items-center justify-center p-16 bg-surface">
    <Card class="w-440">
      <CardHeader>
        <View class="row items-center justify-between">
          <CardTitle>Hello kuaw</CardTitle>
          <Badge tone="accent" dot :label="target" />
        </View>
        <CardDescription>约 50 行代码构建 ~1.15 MB 零外部依赖原生桌面与移动应用</CardDescription>
      </CardHeader>
      <CardContent>
        <View class="row items-center justify-between p-12 rounded-6 bg-control border-1 border-line">
          <Text class="text-13 text-muted">响应式计数器</Text>
          <Text class="text-20 bold mono text-accent">{{ count }}</Text>
        </View>
        <Switch :model-value="dark" label="启用深色主题" @update:model-value="toggleDark" />
      </CardContent>
      <CardFooter>
        <UiButton variant="outline" size="sm" label="重置" @click="count = 0" />
        <UiButton variant="secondary" size="sm" icon="bell" label="系统通知" @click="pingSystem" />
        <UiButton variant="primary" size="sm" icon="plus" label="加一" @click="count++" />
      </CardFooter>
    </Card>
    <ToastHost />
  </View>
</template>
