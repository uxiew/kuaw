<script setup lang="ts">
import { computed, ref, shallowRef } from 'vue';
import {
  APP_ICON_VARIANTS, basename, clipboard, Dialog, fs, hasExtension, Input, keychain,
  openFileDialog, playSoundCue, ScrollView, Text, View,
  type MotionProfile, type SystemSoundCue, type WindowTitlebarStyle,
} from '@kuaw/vue';
import {
  Badge, Combobox, Field, InputGroup, Kbd, NumberInput, SegmentedControl, Separator, Slider, Switch,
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

const motionOptions = [
  { label: 'Snappy 利落', value: 'snappy' },
  { label: 'Natural 自然', value: 'natural' },
  { label: 'Off 关闭', value: 'off' },
];

const titlebarOptions = [
  { label: '沉浸内嵌 (hiddenInset)', value: 'hiddenInset' },
  { label: '无边框 (frameless)', value: 'frameless' },
  { label: '系统默认 (default)', value: 'default' },
];

const SOUND_CUES: readonly { cue: SystemSoundCue; label: string }[] = [
  { cue: 'attention', label: '阻塞关注' },
  { cue: 'warning', label: '警告' },
  { cue: 'error', label: '错误' },
  { cue: 'success', label: '完成' },
  { cue: 'ready', label: '就绪' },
  { cue: 'loading', label: '进行中' },
  { cue: 'tap', label: '轻触响铃' },
];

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

function previewCue(cue: SystemSoundCue) {
  const vol = Math.min(1, Math.max(0.05, props.store.state.prefs.soundVolume / 100));
  void playSoundCue(cue, vol);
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
  toast.info('已复制 kex / rex 可执行路径');
}
</script>

<template>
  <Dialog
    :open="props.open"
    title="kuaw Nex 偏好设置与主题工坊"
    description="定制终端主题、全局动效档位、15 套动态应用图标、7 种合成状态音与 rex 智能体控制面"
    :width="660"
    @update:open="v => emit('update:open', v)"
  >
    <Tabs v-model="activeTab">
      <TabsList>
        <TabsTrigger value="appearance" icon="palette" label="外观与动效" />
        <TabsTrigger value="terminal" icon="terminal" label="音效、恢复与 rex 控制面" />
        <TabsTrigger value="shortcuts" icon="keyboard" label="快捷键" />
      </TabsList>

      <TabsContent value="appearance">
        <ScrollView class="col gap-12" :style="{ height: 410 }">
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

          <View class="row items-start justify-between gap-12 wrap">
            <Field label="全局动效档位 (Animation Style)">
              <SegmentedControl
                :model-value="props.store.state.prefs.motionProfile"
                :options="motionOptions"
                size="xs"
                @update:model-value="v => props.store.setMotion(v as MotionProfile)"
              />
            </Field>
            <Field label="窗口标题栏形态">
              <SegmentedControl
                :model-value="props.store.state.prefs.titlebarStyle"
                :options="titlebarOptions"
                size="xs"
                @update:model-value="v => { void props.store.setTitlebar(v as WindowTitlebarStyle); }"
              />
            </Field>
          </View>

          <Separator label="15 套动态应用图标配色 (5 强调色 × 3 底座，实时热切 Dock / 窗口图标)" />

          <View class="row items-center wrap gap-6">
            <View
              v-for="ic in APP_ICON_VARIANTS"
              :key="ic.id"
              role="button"
              :aria-label="`应用图标 ${ic.label}`"
              :class="`row items-center gap-5 px-7 h-26 rounded-6 border-1 ${props.store.state.prefs.appIconId === ic.id ? 'border-accent bg-select' : 'border-line bg-control'}`"
              hover-class="border-accent"
              @click="() => { void props.store.selectAppIcon(ic.id); }"
            >
              <View
                class="row items-center justify-center w-14 h-14 rounded-4 border-1 border-line"
                :style="{ backgroundColor: ic.base }"
              >
                <View class="w-7 h-7 rounded-2" :style="{ backgroundColor: ic.accent }" />
              </View>
              <Text class="text-10 text-text">{{ ic.label }}</Text>
            </View>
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
        <ScrollView class="col gap-10" :style="{ height: 410 }">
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

          <View class="col gap-6">
            <Switch
              :model-value="props.store.state.prefs.restoreSessions"
              label="重启应用时自动恢复会话、窗口标签、分屏比例与工作目录"
              @update:model-value="v => { props.store.state.prefs.restoreSessions = v; props.store.savePrefs(); props.store.saveTopologyNow(); }"
            />
            <Switch
              :model-value="props.store.state.prefs.osc52Clipboard"
              label="允许当前焦点窗格通过 OSC 52 转义序列写入系统剪贴板"
              @update:model-value="v => { props.store.state.prefs.osc52Clipboard = v; props.store.savePrefs(); }"
            />
            <View class="row items-center gap-16 wrap">
              <Switch
                :model-value="props.store.state.prefs.dockBadgeEnabled"
                label="Dock / 任务栏显示未读角标"
                @update:model-value="v => { props.store.state.prefs.dockBadgeEnabled = v; props.store.savePrefs(); }"
              />
              <Switch
                :model-value="props.store.state.prefs.dockBounceEnabled"
                label="后台智能体阻塞时弹跳提醒"
                @update:model-value="v => { props.store.state.prefs.dockBounceEnabled = v; props.store.savePrefs(); }"
              />
              <Switch
                :model-value="props.store.state.prefs.closeToTray"
                label="关闭窗口最小化至托盘"
                @update:model-value="v => { props.store.state.prefs.closeToTray = v; props.store.savePrefs(); }"
              />
            </View>
          </View>

          <Separator label="7 种程序化 PCM 耳标音效 (OSC 7501 状态流转与终端 BEL 提醒)" />

          <View class="col gap-8 p-10 rounded-7 bg-control border-1 border-line">
            <View class="row items-center justify-between gap-12">
              <Switch
                :model-value="props.store.state.prefs.soundEnabled"
                label="启用智能体状态音效"
                @update:model-value="v => { props.store.state.prefs.soundEnabled = v; props.store.savePrefs(); }"
              />
              <Switch
                :model-value="props.store.state.prefs.bellSound"
                label="终端 BEL 响铃提示音"
                @update:model-value="v => { props.store.state.prefs.bellSound = v; props.store.savePrefs(); }"
              />
            </View>
            <Slider
              :model-value="props.store.state.prefs.soundVolume"
              :min="0"
              :max="100"
              :step="5"
              label="提示音量 (%)"
              show-value
              @update:model-value="v => { props.store.state.prefs.soundVolume = v; props.store.savePrefs(); }"
            />
            <View class="row items-center wrap gap-6">
              <UiButton
                v-for="item in SOUND_CUES"
                :key="item.cue"
                variant="outline"
                size="xs"
                :label="`试听 ${item.label}`"
                @click="() => previewCue(item.cue)"
              />
            </View>
          </View>

          <Separator label="rex / kex 多智能体控制面 (127.0.0.1 Bearer 认证)" />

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
              <Text class="text-11 text-muted">所有新终端已自动注入 $REX_BLOCK / $KUAW_NEX_PANE_ID / $OSC7577_TOKEN</Text>
              <UiButton variant="outline" size="xs" icon="copy" label="复制 CLI 路径" @click="copyCliPath" />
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
        <ScrollView class="col gap-4" :style="{ height: 410 }">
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
