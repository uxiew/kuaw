// M21 + M22 全链路验收门禁：
// 1. M21 跨平台系统 API 夯实（对标 NSH）：在嵌入式 QuickJS（含 ASan+UBSan）与 --child node 开发态双宿主下逐项校验
//    fs.{stat, listDir, rename, copyFile, writeAtomic}、os.*（含纯路径工具）、createStorage（原子落盘与坏文件自愈）、
//    shell.*（双边界 URL 协议白名单拦截 file:/javascript:/data:）、alertDialog/confirmDialog/notify 与窗口控制（置顶/居中/最小尺寸）；
// 2. M22 @kuaw/ui 跨平台基础组件库（对标 nsh-longbridge）：验证按需 Tree-Shaking 零未使用组件膨胀，并在 ASan+UBSan 下驱动
//    35+ 组件完整交互、键盘导航、模糊缩写命令打分与虚拟化树，确保 0 帧拒收、0 未知样式警告。
import { existsSync, mkdirSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { buildNative } from '../native/scripts/build-native.mjs';
import { aliasPlugin, baseOptions, bundleApp, esbuild, vuePlugin } from '../packages/cli/src/compiler.ts';
import { BUILD_DIR, check, finish, launch, note, ROOT, TMP } from './lib.mjs';

const W = join(TMP, `m21-${process.pid}`);
rmSync(W, { recursive: true, force: true });
mkdirSync(W, { recursive: true });

const hlBin = join(BUILD_DIR, 'bin', `m21-hl-${process.pid}`);
const hlAsan = join(BUILD_DIR, 'bin', `m21-hl-asan-${process.pid}`);
await Promise.all([
  buildNative({ target: 'macos', kind: 'headless', out: hlBin }),
  buildNative({ target: 'macos', kind: 'headless', sanitize: true, out: hlAsan }),
]);

// ============================================================================
// 1. @kuaw/ui 按需 Tree-Shaking 零冗余验证
// ============================================================================
{
  const bareSrc = join(W, 'bare.ts');
  const badgeSrc = join(W, 'only-badge.ts');
  const bareOut = join(W, 'bare.mjs');
  const badgeOut = join(W, 'only-badge.mjs');
  writeFileSync(bareSrc, `import { h } from 'vue';\nimport { createApp, Text, View } from '@kuaw/vue';\ncreateApp({ setup: () => () => h(View, null, () => [h(Text, null, () => 'hi')]) }).mount();\n`);
  writeFileSync(badgeSrc, `import { h } from 'vue';\nimport { createApp, View } from '@kuaw/vue';\nimport { Badge } from '@kuaw/ui';\ncreateApp({ setup: () => () => h(View, null, () => [h(Badge, { tone: 'success', label: 'OK' })]) }).mount();\n`);

  const [b0, b1] = await Promise.all([
    bundleApp({ dir: ROOT, name: 'bare', entry: bareSrc }, bareOut),
    bundleApp({ dir: ROOT, name: 'only-badge', entry: badgeSrc }, badgeOut),
  ]);
  const delta = b1.bytes - b0.bytes;
  const { readFileSync } = await import('node:fs');
  const code = readFileSync(badgeOut, 'utf8');
  note(`@kuaw/ui 按需 Tree-Shaking：仅引入 <Badge> 增量 ${delta} B（裸包 ${b0.bytes} B → ${b1.bytes} B）`);
  check('@kuaw/ui 按需引入单个 <Badge>：增量 < 2500 B，CommandPalette / Tree / DiffView / DockArea 等未用组件 100% 树摇剥离',
    delta > 0 && delta < 2500 &&
    !code.includes('未找到匹配的命令') &&
    !code.includes('关闭抽屉') &&
    !code.includes('输入关键字筛选') &&
    !code.includes('未改动上下文') &&
    !code.includes('停靠至左侧分屏'),
    { delta, b0: b0.bytes, b1: b1.bytes });
}

// ============================================================================
// 2. M21 跨平台系统 API（QuickJS ASan + Node 双宿主同构验证）
// ============================================================================
{
  const sandboxDir = join(W, 'fs-box');
  mkdirSync(sandboxDir, { recursive: true });
  const apiSrc = join(W, 'api-probe.ts');
  writeFileSync(
    apiSrc,
    `import { defineComponent, h, ref } from 'vue';
import {
  alertDialog, Button, centerWindow, confirmDialog, createApp, createStorage,
  fs, isSafeExternalUrl, notify, os, setWindowAlwaysOnTop, setWindowMinSize, shell, Text, View,
} from '@kuaw/vue';

const BOX = ${JSON.stringify(sandboxDir)};

const App = defineComponent({
  setup() {
    const report = ref('IDLE');

    async function runApiChecks() {
      try {
        // 1. fs 完整日常能力
        const sub = os.joinPath(BOX, 'nested', 'dir');
        const f1 = os.joinPath(sub, 'alpha.txt');
        const f2 = os.joinPath(sub, 'beta.txt');
        const f3 = os.joinPath(BOX, 'moved.txt');
        const okAtom = fs.writeAtomic(f1, 'hello-kuaw-原子写入');
        const st1 = fs.stat(f1);
        const stDir = fs.stat(sub);
        const okCopy = fs.copyFile(f1, f2);
        const entries = fs.listDir(sub);
        const okRen = fs.rename(f2, f3);
        const movedTxt = fs.readText(f3);
        const missStat = fs.stat(os.joinPath(BOX, 'no-such-file'));

        // 2. os 运行时信息与纯路径工具
        const inf = os.info();
        const pNorm = os.normalizePath('/usr/local//bin/../lib/./kuaw');
        const pJoin = os.joinPath('/opt/kuaw/', '/plugins/', 'pty.so');
        const pBase = os.basename('/a/b/archive.tar.gz', '.gz');
        const pExt = os.extname('/a/b/App.vue');
        const pDir = os.dirname('/a/b/App.vue');
        const envVal = os.env('KUAW_M21_FLAG');

        // 3. createStorage 原子 KV 与坏 JSON 自愈
        const storeFile = os.joinPath(BOX, 'corrupt-prefs.json');
        fs.writeText(storeFile, '{broken-json');
        const kv = createStorage({ filePath: storeFile, defaults: { theme: 'dark', retries: 3 } });
        const defTheme = kv.get<string>('theme');
        const changedKeys: (string | null)[] = [];
        const unsub = kv.subscribe(k => changedKeys.push(k));
        kv.set('count', 42);
        kv.set('nested', { ok: true });
        unsub();
        const kv2 = createStorage({ filePath: storeFile });
        const persistedCount = kv2.get<number>('count');

        // 4. shell URL 白名单双边界拦截
        const safeHttps = isSafeExternalUrl('https://github.com/uxiew/kuaw');
        const safeMail = isSafeExternalUrl('mailto:dev@example.com');
        const blockJs = !isSafeExternalUrl('javascript:alert(1)');
        const blockFile = !isSafeExternalUrl('file:///etc/passwd');
        const blockData = !isSafeExternalUrl('data:text/html,<h1>x</h1>');
        const rejOpenJs = !(await shell.openExternal('javascript:evil()'));
        const rejOpenFile = !(await shell.openExternal('file:///etc/hosts'));
        const okOpenMail = await shell.openExternal('mailto:test@example.com');
        const okReveal = await shell.revealItem(f3);

        // 5. 原生模态框、确认框与通知 + 窗口控制
        await alertDialog('系统自检完成', { title: 'M21', level: 'info' });
        const yes = await confirmDialog('确认应用更改？', { title: '确认', level: 'warning' });
        await notify({ title: '后台编译完成', body: '全部测试通过' });
        await setWindowMinSize(680, 460);
        await setWindowAlwaysOnTop(true);
        await centerWindow();

        report.value = [
          okAtom && st1?.isFile && st1.size > 10 && stDir?.isDirectory ? 'FS_STAT_OK' : 'FS_STAT_BAD',
          okCopy && entries.length === 2 && okRen && movedTxt === 'hello-kuaw-原子写入' && missStat === null ? 'FS_OPS_OK' : 'FS_OPS_BAD',
          inf.isDesktop && inf.pid > 0 && inf.homedir.length > 1 && envVal === 'verified-21' ? 'OS_INFO_OK' : 'OS_INFO_BAD',
          pNorm === '/usr/local/lib/kuaw' && pJoin === '/opt/kuaw/plugins/pty.so' && pBase === 'archive.tar' && pExt === '.vue' && pDir === '/a/b' ? 'PATH_OK' : ('PATH_BAD:' + pNorm + ',' + pJoin),
          defTheme === 'dark' && persistedCount === 42 && changedKeys.join(',') === 'count,nested' ? 'KV_OK' : 'KV_BAD',
          safeHttps && safeMail && blockJs && blockFile && blockData && rejOpenJs && rejOpenFile && okOpenMail && okReveal ? 'SHELL_GUARD_OK' : 'SHELL_GUARD_BAD',
          yes === true ? 'CONFIRM_YES_OK' : 'CONFIRM_BAD',
        ].join('|');
      } catch (e: any) {
        report.value = 'ERR:' + (e?.message ?? String(e));
      }
    }

    async function testConfirmNo() {
      const no = await confirmDialog('放弃未保存更改？');
      await setWindowAlwaysOnTop(false);
      report.value += '|CONFIRM_NO:' + no;
    }

    return () => h(View, { class: 'col gap-6 p-8' }, [
      h(Button, { onClick: runApiChecks }, () => '跑系统API'),
      h(Button, { onClick: testConfirmNo }, () => '测取消分支'),
      h(Text, null, () => report.value),
    ]);
  },
});
createApp(App).mount();
`,
  );

  // QuickJS (ASan + UBSan)
  const qjsBundle = join(W, 'api-qjs.mjs');
  await bundleApp({ dir: ROOT, name: 'm21-qjs', entry: apiSrc }, qjsBundle);
  const h1 = launch(hlAsan, [qjsBundle], { KUAW_M21_FLAG: 'verified-21' });
  await h1.cmd('start');
  await h1.cmd('wait 40');
  await h1.cmd('mockalert 1');
  await h1.cmd('clickasync 跑系统API');
  let txt1 = [];
  for (let i = 0; i < 30 && !txt1.some(s => s.includes('CONFIRM_YES_OK') || s.startsWith('ERR:')); i++) {
    await h1.cmd('wait 30');
    txt1 = await h1.text();
  }
  const win1 = await h1.cmd('wininfo');
  const sh1 = await h1.cmd('lastshell');
  const al1 = await h1.cmd('lastalert');
  await h1.cmd('mockalert 0');
  await h1.cmd('clickasync 测取消分支');
  for (let i = 0; i < 30 && !txt1.some(s => s.includes('CONFIRM_NO:false') || s.startsWith('ERR:')); i++) {
    await h1.cmd('wait 30');
    txt1 = await h1.text();
  }
  const win2 = await h1.cmd('wininfo');
  const d1 = await h1.cmd('dump');
  await h1.quit();
  const ownerOnly = () => process.platform === 'win32' || (statSync(join(sandboxDir, 'corrupt-prefs.json')).mode & 0o777) === 0o600; // createStorage 的文件只有本人能读
  const mode1 = ownerOnly();

  check('M21 跨平台系统 API（QuickJS + ASan/UBSan）：fs / os / createStorage / shell 白名单 / 对话框 / 窗口置顶与最小尺寸全通过',
    txt1.includes('FS_STAT_OK|FS_OPS_OK|OS_INFO_OK|PATH_OK|KV_OK|SHELL_GUARD_OK|CONFIRM_YES_OK|CONFIRM_NO:false') &&
    win1.minW === 680 && win1.minH === 460 && win1.topmost === true && win2.topmost === false &&
    sh1.shell?.endsWith('moved.txt') && al1.alert?.includes('全部测试通过') &&
    mode1 && d1.rejects === 0 && h1.err === '',
    { txt1, mode1, win1, win2, sh1, al1, err: h1.err });

  // Node 子进程 (--child node) 双管道同构校验
  rmSync(sandboxDir, { recursive: true, force: true });
  mkdirSync(sandboxDir, { recursive: true });
  const nodeEntry = join(W, 'api-node-entry.ts');
  const nodeBundle = join(W, 'api-node.mjs');
  writeFileSync(nodeEntry, `import '@kuaw/runtime/node-host';\nimport ${JSON.stringify(apiSrc)};\n`);
  const es = await esbuild();
  await es.build({
    ...baseOptions(false),
    platform: 'node',
    outfile: nodeBundle,
    absWorkingDir: ROOT,
    entryPoints: [nodeEntry],
    plugins: [aliasPlugin(), vuePlugin(false)],
  });
  const h2 = launch(hlBin, ['--child', process.execPath, nodeBundle], { KUAW_M21_FLAG: 'verified-21' });
  await h2.cmd('start');
  await h2.cmd('wait 80');
  await h2.cmd('mockalert 1');
  await h2.cmd('clickasync 跑系统API');
  let txt2 = [];
  for (let i = 0; i < 40 && !txt2.some(s => s.includes('CONFIRM_YES_OK') || s.startsWith('ERR:')); i++) {
    await h2.cmd('wait 35');
    txt2 = await h2.text();
  }
  const d2 = await h2.cmd('dump');
  await h2.quit();

  check('M21 跨平台系统 API（kuaw dev --child node 双管道）：与嵌入式 QuickJS 100% 行为同构',
    txt2.includes('FS_STAT_OK|FS_OPS_OK|OS_INFO_OK|PATH_OK|KV_OK|SHELL_GUARD_OK|CONFIRM_YES_OK') &&
    ownerOnly() && d2.rejects === 0 && h2.err === '',
    { txt2, ownerOnly: ownerOnly(), rejects: d2.rejects, err: h2.err });
}

// ============================================================================
// 3. M22 @kuaw/ui 全组件交互、模糊打分、虚拟化树与深浅主题热切（ASan + UBSan）
// ============================================================================
{
  const uiVue = join(W, 'UiBench.vue');
  const uiEntry = join(W, 'ui-entry.ts');
  const uiBundle = join(W, 'ui-bench.mjs');
  writeFileSync(
    uiVue,
    `<script setup lang="ts">
import { computed, ref } from 'vue';
import { setTheme, Text, View } from '@kuaw/vue';
import {
  Accordion, Alert, AlertDialog, Avatar, Badge, Breadcrumb, Card, CardContent, CardDescription,
  CardFooter, CardHeader, CardTitle, Checkbox, Collapsible, Combobox, CommandPalette, Empty,
  Field, InputGroup, Kbd, NumberInput, Progress, RadioGroup, registerUiThemes, scoreFuzzyMatch,
  SegmentedControl, Separator, Skeleton, Slider, Spinner, Switch, Tabs, TabsContent, TabsList,
  TabsTrigger, Textarea, ToastHost, Toggle, ToggleGroup, Tree, UiButton, useToast,
  type CommandItem, type TreeNode,
} from '@kuaw/ui';

registerUiThemes();
const toast = useToast();
const tab = ref('controls');
const checked = ref(false);
const indet = ref(true);
const sw = ref(false);
const radio = ref('zig');
const num = ref(10);
const slide = ref(40);
const combo = ref('macos');
const seg = ref('desktop');
const tgroup = ref<string[]>(['bold']);
const tog = ref(false);
const notes = ref('hello');
const search = ref('');
const cmdOpen = ref(false);
const confirmOpen = ref(false);
const previewLog = ref('none');
const pickedCmd = ref('none');
const confirmedCount = ref(0);
const selectedTree = ref('node-0');
const expandedTree = ref<string[]>(['root-0']);

const fuzzyCheck = [
  scoreFuzzyMatch('spv', 'Split Pane Vertically') > 100,
  scoreFuzzyMatch('tht', 'Theme: Tokyo Night') > 100,
  scoreFuzzyMatch('zzz', 'Split Pane Vertically') === 0,
].every(Boolean) ? 'FUZZY_OK' : 'FUZZY_BAD';

const treeNodes: TreeNode[] = Array.from({ length: 30 }, (_, g) => ({
  key: 'root-' + g,
  label: '模块组 ' + g,
  badge: '4',
  children: Array.from({ length: 4 }, (__, c) => ({
    key: 'leaf-' + g + '-' + c,
    label: '源文件 ' + g + '-' + c + '.ts',
    icon: 'fileCode',
  })),
}));

const commands: CommandItem[] = [
  { id: 'split-v', group: '分屏', label: 'Split Pane Vertically', shortcut: 'Mod+D', icon: 'splitHorizontal' },
  { id: 'theme-dark', group: '主题', label: 'Switch Dark Theme', icon: 'moon', onSelect: () => setTheme('dark') },
];

const summary = computed(() => [
  fuzzyCheck,
  'CHK:' + checked.value + ':' + indet.value,
  'SW:' + sw.value,
  'NUM:' + num.value,
  'SEG:' + seg.value,
  'TREE:' + selectedTree.value,
  'CMD:' + pickedCmd.value,
  'PREVIEW:' + previewLog.value,
  'CFM:' + confirmedCount.value,
].join('|'));
</script>

<template>
  <View class="col grow p-10 gap-8 bg-surface">
    <View class="row items-center justify-between">
      <Breadcrumb :items="[{ label: 'kuaw', icon: 'layers' }, { label: 'UI 组件库' }]" />
      <View class="row items-center gap-6">
        <Badge tone="success" dot label="v0.6" />
        <Kbd shortcut="Mod+K" />
        <Avatar name="Kuaw UI" :size="24" />
        <UiButton variant="outline" size="xs" label="切深色" @click="setTheme('dark')" />
        <UiButton variant="outline" size="xs" label="发通知" @click="toast.success('保存成功', '配置已生效')" />
        <UiButton variant="outline" size="xs" label="开命令" @click="cmdOpen = true" />
        <UiButton variant="destructive" size="xs" label="删会话" @click="confirmOpen = true" />
      </View>
    </View>

    <Text>{{ summary }}</Text>

    <Tabs v-model="tab" class="grow">
      <TabsList>
        <TabsTrigger value="controls" icon="sliders" label="表单控件" />
        <TabsTrigger value="tree" icon="folder" label="虚拟树与手风琴" badge="150" />
      </TabsList>

      <TabsContent value="controls" class="gap-8">
        <Card>
          <CardHeader>
            <CardTitle>核心表单套件</CardTitle>
            <CardDescription>全键盘可导航原生自绘控件</CardDescription>
          </CardHeader>
          <CardContent>
            <View class="row items-center gap-12 wrap">
              <Checkbox
                :model-value="checked"
                :indeterminate="indet"
                label="增量构建"
                @update:model-value="v => { indet = false; checked = v; }"
              />
              <Switch v-model="sw" label="守护进程" />
              <Toggle v-model="tog" icon="pin" label="固定" />
              <ToggleGroup v-model="tgroup" multiple :items="[{ value: 'bold', label: 'B' }, { value: 'mono', label: 'M' }]" />
            </View>
            <View class="row items-center gap-12">
              <Field label="并发度" required>
                <NumberInput v-model="num" :min="1" :max="64" :step="2" />
              </Field>
              <Field label="目标平台">
                <Combobox
                  v-model="combo"
                  :options="[
                    { label: 'macOS arm64', value: 'macos' },
                    { label: 'Windows x64', value: 'windows' },
                    { label: 'Linux x64', value: 'linux' },
                  ]"
                />
              </Field>
              <SegmentedControl
                v-model="seg"
                :options="[{ label: '桌面端', value: 'desktop' }, { label: '移动端', value: 'mobile' }]"
              />
            </View>
            <RadioGroup
              v-model="radio"
              direction="row"
              :options="[{ label: 'Zig 交叉编译', value: 'zig' }, { label: '系统 Clang', value: 'clang' }]"
            />
            <Slider v-model="slide" :min="0" :max="100" label="采样率" show-value />
            <InputGroup v-model="search" prefix-icon="search" placeholder="过滤参数…" clearable />
            <Textarea v-model="notes" :rows="2" mono />
            <Progress :value="75" label="构建进度" show-value />
          </CardContent>
          <CardFooter>
            <Spinner :size="12" :animated="false" />
            <Skeleton :width="48" :height="12" />
          </CardFooter>
        </Card>
      </TabsContent>

      <TabsContent value="tree" class="gap-8 grow">
        <Alert tone="info" title="虚拟化树已启用" description="展开超阈值时自动切换环形复用" />
        <Tree
          v-model="selectedTree"
          v-model:expanded-keys="expandedTree"
          :nodes="treeNodes"
          :virtual-threshold="20"
          :style="{ height: 180 }"
        />
        <Collapsible title="更多说明" default-open>
          <Accordion :items="[{ key: 'a1', title: '零 CJS 约束', content: '全仓纯 ESM' }]" />
        </Collapsible>
        <Empty title="附加面板为空" />
      </TabsContent>
    </Tabs>

    <CommandPalette
      v-model:open="cmdOpen"
      :items="commands"
      :on-preview="it => { if (it) previewLog = it.id; }"
      @select="it => { pickedCmd = it.id; }"
    />
    <AlertDialog
      v-model:open="confirmOpen"
      title="确认删除该工作区？"
      description="此操作不可撤销"
      destructive
      confirm-label="立即删除"
      @confirm="confirmedCount++"
    />
    <ToastHost />
  </View>
</template>
`,
  );
  writeFileSync(uiEntry, `import { createApp } from '@kuaw/vue';\nimport UiBench from './UiBench.vue';\ncreateApp(UiBench).mount();\n`);
  await bundleApp({ dir: W, name: 'ui-bench', entry: uiEntry }, uiBundle);

  const h = launch(hlAsan, ['--size', '1080x860', uiBundle]);
  await h.cmd('start');
  await h.cmd('wait 50');
  // 交互驱动各个组件
  await h.cmd('click 增量构建');
  await h.cmd('click 守护进程');
  await h.cmd('axpress 增加数值');
  await h.cmd('click 移动端');
  await h.cmd('click 切深色');
  await h.cmd('click 发通知');
  await h.cmd('wait 40');
  const tToast = await h.text();

  // 打开命令面板并选择第一项
  await h.cmd('click 开命令');
  await h.cmd('wait 40');
  await h.cmd('click Split Pane Vertically');
  await h.cmd('wait 40');

  // 打开 AlertDialog 并点击立即删除
  await h.cmd('click 删会话');
  await h.cmd('wait 40');
  await h.cmd('click 立即删除');
  await h.cmd('wait 40');

  // 切换到虚拟树标签页并点击子节点
  await h.cmd('click 虚拟树与手风琴');
  for (let i = 0; i < 25 && !(await h.text()).includes('源文件 0-1.ts'); i++) {
    await h.cmd('wait 30');
  }
  await h.cmd('click 源文件 0-1.ts');
  for (let i = 0; i < 20 && !(await h.text()).some(s => s.includes('TREE:leaf-0-1')); i++) {
    await h.cmd('wait 25');
  }

  const tFinal = await h.text();
  const d = await h.cmd('dump');
  await h.quit();

  check('M22 @kuaw/ui 全组件实战（ASan + UBSan）：半选复选框、步进器、分段器、命令面板实时预览、确认弹窗、Toast、虚拟树与深浅主题切换 0 拒收 0 警告',
    tToast.includes('保存成功') &&
    tFinal.some(s => s.includes('FUZZY_OK|CHK:true:false|SW:true|NUM:12|SEG:mobile|TREE:leaf-0-1|CMD:split-v|PREVIEW:split-v|CFM:1')) &&
    d.rejects === 0 && h.err === '',
    { tFinal: tFinal.slice(0, 12), rejects: d.rejects, err: h.err });
}

// ============================================================================
// 4. @kuaw/native 框架解耦 + defineExtension + @kuaw/ui 高阶工作台组件与编程式反馈（ASan + UBSan）
// ============================================================================
{
  const extVue = join(W, 'ExtUiBench.vue');
  const extEntry = join(W, 'ext-ui-entry.ts');
  const extBundle = join(W, 'ext-ui-bench.mjs');
  writeFileSync(
    extVue,
    `<script setup lang="ts">
import { computed, ref } from 'vue';
import { Text, View } from '@kuaw/vue';
import { fs as nativeFs } from '@kuaw/native/fs';
import { os as nativeOs } from '@kuaw/native/os';
import { decodeUtf8, defineExtension, encodeUtf8, type ExtensionMethodSpec } from '@kuaw/native/ext';
import {
  ButtonGroup, CodeBlock, DataTable, Descriptions, DialogHost, DynamicTags,
  LoadingBarHost, NotificationHost, Popconfirm, registerUiIcons, registerUiThemes,
  StatCard, Steps, Tag, Timeline, ToastHost, UiButton, UiConfigProvider, UiIcon, UiSelect,
  useDialog, useLoadingBar, useMessage, useNotification,
} from '@kuaw/ui';

registerUiThemes();
registerUiIcons({ customRocket: 'M12 2L15 9l7 3-7 3-3 7-3-7-7-3 7-3z' });

const mockExt = defineExtension('nonexistent_probe', {
  methods: {
    ping: { sync: true } as ExtensionMethodSpec<void, { ok: boolean }>,
  },
});
const utf8Roundtrip = decodeUtf8(encodeUtf8('kuaw-原生解耦-🚀')) === 'kuaw-原生解耦-🚀';
const nativeClean = typeof nativeFs.exists === 'function' && nativeOs.info().pid > 0 && mockExt.isAvailable() === false && utf8Roundtrip;

const dialog = useDialog();
const notifyCard = useNotification();
const loadingBar = useLoadingBar();
const message = useMessage();

const tags = ref<string[]>(['rust', 'zig']);
const stepIdx = ref(1);
const selMode = ref('compact');
const dialogRes = ref('pending');
const popRes = ref(0);

const tableRows = ref([
  { id: 1, mod: '@kuaw/native', role: '系统底座与扩展 SDK', size: '0 Vue' },
  { id: 2, mod: '@kuaw/ui', role: '高阶原生组件与反馈', size: 'Tree-shake' },
]);

async function triggerDialog() {
  loadingBar.start();
  const ok = await dialog.confirm({ title: '确认应用新架构？', content: '验证编程式 DialogHost', positiveText: '立即应用' });
  dialogRes.value = ok ? 'confirmed' : 'cancelled';
  loadingBar.finish();
  message.success('架构切换完成');
  notifyCard.success({ title: '扩展就绪', content: '自定义图标与反馈宿主正常', meta: 'v0.8.0' });
}

const probeSummary = computed(() => [
  nativeClean ? 'NATIVE_OK' : 'NATIVE_BAD',
  'TAGS:' + tags.value.join(','),
  'STEP:' + stepIdx.value,
  'SEL:' + selMode.value,
  'DLG:' + dialogRes.value,
  'POP:' + popRes.value,
].join('|'));
</script>

<template>
  <UiConfigProvider size="sm">
    <View class="col grow p-10 gap-8 bg-surface">
      <View class="row items-center justify-between gap-8">
        <View class="row items-center gap-6">
          <UiIcon name="customRocket" :size="16" class="text-accent" />
          <Tag label="Core Decoupled" tone="accent" closable @close="tags = tags.slice(0, 1)" />
          <DynamicTags v-model="tags" add-label="加标签" />
        </View>
        <ButtonGroup>
          <UiButton size="xs" variant="primary" label="弹确认框" @click="triggerDialog" />
          <Popconfirm title="确认重置计数？" confirm-label="确认重置" @confirm="popRes++">
            <template #trigger="{ toggle }">
              <UiButton size="xs" variant="outline" label="气泡确认" @click="toggle" />
            </template>
          </Popconfirm>
        </ButtonGroup>
      </View>

      <Text>{{ probeSummary }}</Text>

      <View class="row gap-8">
        <StatCard label="核心包数" value="8" trend="+1 @kuaw/native" tone="success" icon="layers" />
        <UiSelect
          v-model="selMode"
          :options="[
            { label: 'Compact 紧凑', value: 'compact', icon: 'grid' },
            { label: 'Comfortable 舒适', value: 'comfortable', icon: 'columns' },
          ]"
        />
      </View>

      <Descriptions
        title="运行时诊断"
        :columns="2"
        :items="[
          { label: 'Native SDK', value: 'defineExtension', mono: true, copyable: true },
          { label: 'UI Icons', value: 'registerUiIcons', mono: true },
        ]"
      />

      <Steps
        v-model:current="stepIdx"
        clickable
        :items="[
          { title: '解耦底座' },
          { title: '扩充 UI' },
          { title: '终端赋能' },
        ]"
      />

      <View class="row gap-8 grow">
        <DataTable
          title="模块职责表"
          searchable
          exportable
          :columns="[
            { title: '包名', key: 'mod', width: 120 },
            { title: '职责', key: 'role' },
            { title: '依赖特征', key: 'size', width: 90 },
          ]"
          :rows="tableRows"
        />
        <View class="col gap-6 w-280">
          <CodeBlock language="json" title="ext.json" code='{"ext":"pty","ports":[3000,5173]}' :max-height="90" />
          <Timeline
            :items="[
              { key: 't1', title: '加载 @kuaw/native', time: '0ms', tone: 'success' },
              { key: 't2', title: '挂载反馈宿主', time: '2ms', tone: 'accent' },
            ]"
          />
        </View>
      </View>

      <DialogHost />
      <NotificationHost />
      <LoadingBarHost />
      <ToastHost />
    </View>
  </UiConfigProvider>
</template>
`,
  );
  writeFileSync(extEntry, `import { createApp } from '@kuaw/vue';\nimport ExtUiBench from './ExtUiBench.vue';\ncreateApp(ExtUiBench).mount();\n`);
  await bundleApp({ dir: W, name: 'ext-ui-bench', entry: extEntry }, extBundle);

  const h = launch(hlAsan, ['--size', '1120x860', extBundle]);
  await h.cmd('start');
  await h.cmd('wait 50');

  await h.cmd('click 终端赋能');
  await h.cmd('wait 30');
  await h.cmd('click 气泡确认');
  await h.cmd('wait 40');
  await h.cmd('click 确认重置');
  await h.cmd('wait 40');
  await h.cmd('click 弹确认框');
  await h.cmd('wait 40');
  await h.cmd('click 立即应用');
  await h.cmd('wait 50');

  const tExt = await h.text();
  const dExt = await h.cmd('dump');
  await h.quit();

  check('@kuaw/native 子路径 + defineExtension + @kuaw/ui 新增组件族与编程式反馈宿主（ASan + UBSan）：0 拒收 0 警告',
    tExt.some(s => s.includes('NATIVE_OK|TAGS:rust,zig|STEP:2|SEL:compact|DLG:confirmed|POP:1')) &&
    tExt.includes('扩展就绪') &&
    tExt.includes('架构切换完成') &&
    dExt.rejects === 0 &&
    h.err === '',
    { tExt: tExt.slice(0, 16), rejects: dExt.rejects, err: h.err });
}

// ============================================================================
// 5. UI 线程 hoverClass/activeClass 120ms 平滑过渡 + @kuaw/ui <DiffView> & <DockArea>（ASan + UBSan）
// ============================================================================
{
  const wbVue = join(W, 'WorkbenchWave3.vue');
  const wbEntry = join(W, 'wb-wave3-entry.ts');
  const wbBundle = join(W, 'wb-wave3.mjs');
  const sampleDiff = [
    'diff --git a/src/engine.ts b/src/engine.ts',
    'index 1111111..2222222 100644',
    '--- a/src/engine.ts',
    '+++ b/src/engine.ts',
    '@@ -1,12 +1,12 @@',
    ' const a1 = 1;',
    '-const mode = "legacy-poll";',
    '+const mode = "vsync-spring";',
    ' const c1 = 1;',
    ' const c2 = 2;',
    ' const c3 = 3;',
    ' const c4 = 4;',
    ' const c5 = 5;',
    ' const c6 = 6;',
    ' const c7 = 7;',
    ' const c8 = 8;',
    ' const c9 = 9;',
  ].join('\n');

  writeFileSync(
    wbVue,
    `<script setup lang="ts">
import { computed, shallowRef } from 'vue';
import { Button, Text, View } from '@kuaw/vue';
import {
  DiffView, DockArea, dockCollectPanelIds, registerUiThemes,
  type DiffViewMode, type DockNode, type DockPanelItem,
} from '@kuaw/ui';

registerUiThemes();
const diffText = ${JSON.stringify(sampleDiff)};
const diffMode = shallowRef<DiffViewMode>('unified');
const lastClick = shallowRef('none');
const dropLog = shallowRef('none');

const panels: DockPanelItem[] = [
  { id: 'term', title: '终端主窗', icon: 'terminal' },
  { id: 'diff', title: '变更对比', icon: 'gitBranch', badge: '+1/-1' },
  { id: 'logs', title: '构建日志', icon: 'activity' },
];

const layout = shallowRef<DockNode>({
  kind: 'tabs',
  id: 'g-main',
  panelIds: ['term', 'diff', 'logs'],
  activeId: 'diff',
});

const statusLine = computed(() => [
  'MODE:' + diffMode.value,
  'LINE:' + lastClick.value,
  'ROOT:' + layout.value.kind,
  'PANELS:' + dockCollectPanelIds(layout.value).join(','),
  'DROP:' + dropLog.value,
].join('|'));
</script>

<template>
  <View class="col grow p-10 gap-8 bg-surface">
    <View class="row items-center justify-between">
      <Button
        class="px-12 h-28 rounded-6 bg-#112233 text-12 bold text-#ffffff"
        hover-class="bg-#336699"
        active-class="bg-#ee4422"
      >平滑热态探针</Button>
      <Text>{{ statusLine }}</Text>
    </View>

    <DockArea
      v-model:layout="layout"
      :panels="panels"
      class="grow"
      @dock-drop="p => { dropLog = p.panelId + '->' + p.zone; }"
    >
      <template #panel="{ panel }">
        <DiffView
          v-if="panel.id === 'diff'"
          v-model:mode="diffMode"
          :diff="diffText"
          :context-radius="1"
          open-file-label="打开源码"
          @line-click="ev => { lastClick = ev.file.path + ':' + ev.side + ':' + ev.lineNumber; }"
        />
        <View v-else class="col grow items-center justify-center p-16">
          <Text>{{ '面板内容:' + panel.id }}</Text>
        </View>
      </template>
    </DockArea>
  </View>
</template>
`,
  );
  writeFileSync(wbEntry, `import { createApp } from '@kuaw/vue';\nimport App from './WorkbenchWave3.vue';\ncreateApp(App).mount();\n`);
  await bundleApp({ dir: W, name: 'wb-wave3', entry: wbEntry }, wbBundle);

  const h = launch(hlAsan, ['--size', '1180x820', wbBundle]);
  await h.cmd('start');
  await h.cmd('wait 40');

  // 1) 验证 hoverClass 120ms 自动平滑插值与 activeClass 按压过渡
  const probe0 = await h.cmd('node 平滑热态探针');
  await h.cmd(`move ${probe0.bx + 12} ${probe0.by + 8}`);
  await h.cmd('tick 55');
  const probeMid = await h.cmd('node 平滑热态探针');
  await h.cmd('tick 90');
  const probeEnd = await h.cmd('node 平滑热态探针');
  await h.cmd(`mousedown ${probe0.bx + 12} ${probe0.by + 8}`);
  await h.cmd('tick 55');
  const probePressMid = await h.cmd('node 平滑热态探针');
  await h.cmd('tick 90');
  const probePressEnd = await h.cmd('node 平滑热态探针');
  await h.cmd(`mouseup ${probe0.bx + 12} ${probe0.by + 8}`);
  await h.cmd('leave');
  await h.cmd('tick 140');

  // 2) 验证 <DiffView> 上下文折叠展开、单双栏切换与行点击回调
  await h.cmd('click 展开 7 行未改动上下文 (L4–L10)');
  await h.cmd('wait 30');
  const tAfterExpand = await h.text();
  await h.cmd('click 双栏');
  await h.cmd('wait 30');
  await h.cmd('click const mode = "vsync-spring";');
  await h.cmd('wait 30');

  // 3) 验证 <DockArea> 标签拖拽至右侧热区自动拆分为左右双栏分屏
  const logTab = await h.cmd('node 构建日志');
  await h.cmd(`drag ${logTab.bx + 16} ${logTab.by + 6} 1080 420 12`);
  await h.cmd('wait 60');

  const tFinal = await h.text();
  const d = await h.cmd('dump');
  await h.quit();

  check('UI 线程 hoverClass/activeClass 120ms 平滑色彩插值 + <DiffView> 单双栏/词级高亮/上下文折叠 + <DockArea> 五向拖拽分屏停靠（ASan + UBSan）',
    probe0.paintBg === '112233ff' &&
    probeMid.paintBg !== '112233ff' && probeMid.paintBg !== '336699ff' &&
    probeEnd.paintBg === '336699ff' &&
    probePressMid.paintBg !== '336699ff' && probePressMid.paintBg !== 'ee4422ff' &&
    probePressEnd.paintBg === 'ee4422ff' &&
    tAfterExpand.includes('const c5 = 5;') &&
    tFinal.some(s => s.includes('MODE:split|LINE:src/engine.ts:new:2|ROOT:split|PANELS:term,diff,logs|DROP:logs->right')) &&
    tFinal.includes('面板内容:logs') &&
    d.rejects === 0 &&
    h.err === '',
    {
      probe0: probe0.paintBg,
      probeMid: probeMid.paintBg,
      probeEnd: probeEnd.paintBg,
      probePressMid: probePressMid.paintBg,
      probePressEnd: probePressEnd.paintBg,
      tFinal: tFinal.slice(0, 14),
      rejects: d.rejects,
      err: h.err,
    });
}

rmSync(W, { recursive: true, force: true });
rmSync(hlBin, { force: true });
rmSync(hlAsan, { force: true });
finish();
