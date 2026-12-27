<script setup lang="ts">
import { computed, ref, shallowRef } from 'vue';
import {
  basename, clipboard, Dialog, fs, hasExtension, Input, keychain, openFileDialog, ScrollView, Text, View,
} from '@kuaw/vue';
import {
  Badge, Combobox, Field, InputGroup, Kbd, NumberInput, Separator, Slider, Switch,
  Tabs, TabsContent, TabsList, TabsTrigger, Textarea, UiButton, useToast,
} from '@kuaw/ui';
import { NEX_SHORTCUTS } from './keymap.ts';
import type { NexStore } from './store.ts';

const props = defineProps<{
  open: boolean;
  store: NexStore;
}>();

const emit = defineEmits<{
  'update:open': [val: boolean];
}>();

const toast = useToast();
const activeTab = shallowRef('appearance');
const importRaw = ref('');
const importName = ref('');
const importErr = shallowRef('');
const selectedSwatch = shallowRef(4);
const swatchHex = ref('');
const tokenAccount = ref('ANTHROPIC_API_KEY');
const tokenValue = ref('');
const tokenSavedStatus = shallowRef('');

const themeOptions = computed(() =>
  props.store.allThemes.value.map(t => ({
    label: t.name,
    value: t.id,
    hint: t.dark ? 'Dark' : 'Light',
  })),
);

const ANSI_NAMES = [
  '0 Black', '1 Red', '2 Green', '3 Yellow', '4 Blue', '5 Magenta', '6 Cyan', '7 White',
  '8 BrBlack', '9 BrRed', '10 BrGreen', '11 BrYellow', '12 BrBlue', '13 BrMagenta', '14 BrCyan', '15 BrWhite',
] as const;

function pickSwatch(idx: number) {
  selectedSwatch.value = idx;
  swatchHex.value = props.store.currentThemeObj.value.ansi[idx] ?? '#38bdf8';
}

function applySwatchEdit() {
  props.store.updateAnsiColor(selectedSwatch.value, swatchHex.value);
}

async function importFromFile() {
  importErr.value = '';
  const file = await openFileDialog({
    title: '导入终端主题 (Ghostty / .itermcolors / JSON)',
    extensions: ['json', 'itermcolors', 'conf', 'txt'],
  });
  if (!file) return;
  const content = fs.readText(file);
  if (!content) {
    importErr.value = '读取主题文件失败';
    return;
  }
  const stem = basename(file).replace(/\.[^.]+$/, '') || 'Imported Theme';
  try {
    props.store.importThemeText(content, stem);
  } catch (e) {
    importErr.value = (e as Error).message;
  }
}

function importFromText() {
  importErr.value = '';
  try {
    props.store.importThemeText(importRaw.value, importName.value.trim() || 'Custom Imported');
    importRaw.value = '';
    importName.value = '';
  } catch (e) {
    importErr.value = (e as Error).message;
  }
}

async function saveKeychainSecret() {
  if (!hasExtension('keychain')) {
    tokenSavedStatus.value = '当前宿主未启用 keychain 扩展';
    return;
  }
  if (!tokenAccount.value.trim() || !tokenValue.value.trim()) return;
  const res = await keychain.set('dev.kuaw.nex', tokenAccount.value.trim(), tokenValue.value.trim());
  tokenValue.value = '';
  tokenSavedStatus.value = `已安全存入 ${res.backend}`;
  toast.success('智能体 API 凭据已加密保存', res.backend);
}

async function checkKeychainSecret() {
  if (!hasExtension('keychain')) return;
  const exists = await keychain.has('dev.kuaw.nex', tokenAccount.value.trim());
  tokenSavedStatus.value = exists ? `${tokenAccount.value}：已存在加密凭据` : `${tokenAccount.value}：未配置`;
}

async function copyCliPath() {
  await clipboard.writeText(props.store.state.cliBin);
  toast.info('已复制 kex 可执行路径');
}
</script>

<template>
  <Dialog
    :open="props.open"
    title="kuaw Nex 偏好设置与主题工坊"
    description="定制终端主题、16 色 ANSI 调色板、编程智能体控制面与全局快捷键"
    :width="640"
    @update:open="v => emit('update:open', v)"
  >
    <Tabs v-model="activeTab">
      <TabsList>
        <TabsTrigger value="appearance" icon="palette" label="外观与主题" />
        <TabsTrigger value="terminal" icon="terminal" label="终端与 kex 智能体" />
        <TabsTrigger value="shortcuts" icon="keyboard" label="快捷键" />
      </TabsList>

      <TabsContent value="appearance">
        <ScrollView class="col gap-12" :style="{ height: 390 }">
          <View class="row items-end justify-between gap-12">
            <Field label="当前工作台与终端主题" class="grow">
              <Combobox
                :model-value="props.store.state.prefs.themeId"
                :options="themeOptions"
                search-placeholder="搜索内置或已导入主题…"
                class="w-260"
                @update:model-value="id => props.store.selectTheme(String(id), true)"
              />
            </Field>
            <Field label="窗口置顶">
              <Switch
                :model-value="props.store.state.prefs.alwaysOnTop"
                label="始终保持在最前"
                @update:model-value="v => props.store.toggleAlwaysOnTop(v)"
              />
            </Field>
          </View>

          <Slider
            :model-value="props.store.state.prefs.fontSize"
            :min="11"
            :max="20"
            :step="1"
            label="终端等宽字号 (DIP)"
            show-value
            @update:model-value="v => props.store.setFontSize(v)"
          />

          <Separator label="16 色 ANSI 调色板实时编辑" />

          <View class="col gap-6">
            <View class="row items-center wrap gap-6">
              <View
                v-for="(hex, idx) in props.store.currentThemeObj.value.ansi"
                :key="idx"
                role="button"
                :aria-label="ANSI_NAMES[idx]"
                :class="`row items-center gap-4 px-6 h-24 rounded-5 border-1 ${selectedSwatch === idx ? 'border-accent bg-select' : 'border-line bg-control'}`"
                @click="pickSwatch(idx)"
              >
                <View class="w-12 h-12 rounded-3 border-1 border-line" :style="{ backgroundColor: hex }" />
                <Text class="text-10 mono text-text">{{ idx }}</Text>
              </View>
            </View>
            <View class="row items-center gap-8">
              <Text class="text-12 mono text-muted">{{ ANSI_NAMES[selectedSwatch] }}：</Text>
              <Input
                v-model="swatchHex"
                placeholder="#38bdf8"
                aria-label="ANSI 十六进制颜色值"
                class="w-120 h-28 px-8 mono text-12"
                @enter="applySwatchEdit"
              />
              <UiButton variant="secondary" size="sm" label="应用色值" @click="applySwatchEdit" />
            </View>
          </View>

          <Separator label="四合一外部主题无损导入 (Ghostty / iTerm2 / Nex JSON / WT)" />

          <View class="col gap-6">
            <View class="row items-center gap-8">
              <InputGroup
                v-model="importName"
                placeholder="自定义主题名称（可选）"
                prefix-icon="palette"
                class="grow"
              />
              <UiButton
                variant="outline"
                size="sm"
                icon="folderOpen"
                label="从文件导入…"
                @click="importFromFile"
              />
            </View>
            <Textarea
              v-model="importRaw"
              :rows="3"
              mono
              placeholder="粘贴 Ghostty 配置 (background = #... / palette = 0=#...)、.itermcolors XML 或 JSON 色表…"
            />
            <View class="row items-center justify-between">
              <Text class="text-11 text-danger">{{ importErr }}</Text>
              <UiButton
                variant="primary"
                size="sm"
                icon="check"
                label="解析并启用主题"
                :disabled="!importRaw.trim()"
                @click="importFromText"
              />
            </View>
          </View>
        </ScrollView>
      </TabsContent>

      <TabsContent value="terminal">
        <ScrollView class="col gap-12" :style="{ height: 390 }">
          <View class="row items-start gap-12">
            <Field label="默认 Shell 路径" description="留空自动使用系统登录 Shell ($SHELL / PowerShell)" class="grow">
              <InputGroup
                :model-value="props.store.state.prefs.defaultShell"
                placeholder="/bin/zsh"
                mono
                clearable
                @update:model-value="v => { props.store.state.prefs.defaultShell = v; props.store.savePrefs(); }"
              />
            </Field>
            <Field label="环形历史回滚上限" description="每个窗格保留行数">
              <NumberInput
                :model-value="props.store.state.prefs.scrollback"
                :min="500"
                :max="20000"
                :step="500"
                @update:model-value="v => { props.store.state.prefs.scrollback = v; props.store.savePrefs(); }"
              />
            </Field>
          </View>

          <Switch
            :model-value="props.store.state.prefs.closeToTray"
            label="关闭主窗口时最小化至系统托盘（保持后台 Claude Code / Codex 会话不断连）"
            @update:model-value="v => { props.store.state.prefs.closeToTray = v; props.store.savePrefs(); }"
          />

          <Separator label="kex / rex 多智能体控制面 (127.0.0.1 Bearer 认证)" />

          <View class="col gap-6 p-10 rounded-7 bg-control border-1 border-line">
            <View class="row items-center justify-between">
              <Text class="text-12 bold text-text">本地控制服务状态</Text>
              <Badge
                :tone="props.store.state.serverPort > 0 ? 'success' : 'danger'"
                dot
                mono
                :label="props.store.state.serverPort > 0 ? `127.0.0.1:${props.store.state.serverPort}` : '未启动'"
              />
            </View>
            <Text selectable class="text-11 mono text-muted">CLI 路径：{{ props.store.state.cliBin || '初始化中…' }}</Text>
            <Text selectable class="text-11 mono text-muted">配置目录：{{ props.store.state.nexHome || '初始化中…' }}</Text>
            <View class="row items-center justify-between pt-2">
              <Text class="text-11 text-muted">所有新终端已自动注入 $KUAW_NEX_PANE_ID 与 PATH</Text>
              <UiButton variant="outline" size="xs" icon="copy" label="复制 kex 路径" @click="copyCliPath" />
            </View>
          </View>

          <Separator label="系统级加密凭据保险库 (--ext keychain)" />

          <View class="col gap-6">
            <View class="row items-center gap-8">
              <InputGroup v-model="tokenAccount" placeholder="凭据键名 (如 ANTHROPIC_API_KEY)" mono class="w-220" />
              <InputGroup v-model="tokenValue" password placeholder="输入密钥加密落盘…" mono class="grow" />
            </View>
            <View class="row items-center justify-between">
              <Text class="text-11 text-muted">{{ tokenSavedStatus }}</Text>
              <View class="row items-center gap-6">
                <UiButton variant="outline" size="xs" label="检查状态" @click="checkKeychainSecret" />
                <UiButton variant="primary" size="xs" icon="lock" label="加密保存" @click="saveKeychainSecret" />
              </View>
            </View>
          </View>
        </ScrollView>
      </TabsContent>

      <TabsContent value="shortcuts">
        <ScrollView class="col gap-4" :style="{ height: 390 }">
          <View
            v-for="sc in NEX_SHORTCUTS"
            :key="sc.id"
            class="row items-center justify-between px-10 h-32 rounded-6 bg-control border-1 border-line"
          >
            <View class="row items-center gap-8">
              <Badge tone="neutral" :label="sc.group" />
              <Text class="text-12 text-text">{{ sc.label }}</Text>
            </View>
            <Kbd :shortcut="sc.chord" />
          </View>
        </ScrollView>
      </TabsContent>
    </Tabs>
  </Dialog>
</template>
