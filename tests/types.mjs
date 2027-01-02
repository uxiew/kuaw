// 类型检查：packages/* 和 examples/*，含 .vue 模板；再故意写错几处，确认真的查得出来。
import { spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { modulesDir, pkgDir } from '../packages/cli/src/workspace.ts';
import { check, finish, note, ROOT, TMP } from './lib.mjs';
const N = modulesDir();
// typesRoot 要写明：解析不到模板辅助类型时 vue-tsc 不报错，只是把整个模板当 any 放过。下面"故意写错"那组就是防这个的
/** 依赖可能装在仓库外面，所以另写一份 tsconfig 指过去；检查的选项全部继承仓库里那份 */
function run(name, include, from = ROOT) {
  const dir = join(TMP, `types-${name}-${process.pid}`), base = JSON.parse(readFileSync(join(ROOT, 'tsconfig.json'), 'utf8')); mkdirSync(dir, { recursive: true });
  const paths = Object.fromEntries(Object.entries(base.compilerOptions.paths).map(([k, v]) => [k, v.map(x => join(from, x))]));
  writeFileSync(join(dir, 'tsconfig.json'), JSON.stringify({ extends: join(ROOT, 'tsconfig.json'), compilerOptions: { typeRoots: [join(N, '@types')], paths: { ...paths, '*': [join(N, '*'), join(N, '@types/*')] } }, include, vueCompilerOptions: { ...base.vueCompilerOptions, typesRoot: join(N, '@vue/language-core/types') } }));
  const r = spawnSync(process.execPath, [join(N, 'vue-tsc/bin/vue-tsc.js'), '-p', dir, '--noEmit', '--pretty', 'false'], { encoding: 'utf8', cwd: ROOT }); rmSync(dir, { recursive: true, force: true });
  return { ok: r.status === 0, out: `${r.stdout}${r.stderr}`.trim(), errors: `${r.stdout}`.split('\n').filter(l => /error TS\d+/.test(l)) };
}
// 文档里能直接抄走的完整示例，每次都真的检查一遍：写错一个组件名，读者抄过去就跑不起来
const samples = join(TMP, `types-docs-${process.pid}`); mkdirSync(samples, { recursive: true });
const blocks = ['README.md', 'docs/guide.md'].flatMap(f => [...readFileSync(join(ROOT, f), 'utf8').matchAll(/^```vue\n([\s\S]*?)^```/gm)].map(m => m[1])).filter(b => b.includes('<script setup'));
blocks.forEach((b, i) => writeFileSync(join(samples, `Sample${i}.vue`), b));
{
  const g = readFileSync(join(ROOT, 'docs/guide.md'), 'utf8'), sec = g.slice(g.indexOf('### 3.6 '), g.indexOf('\n## ', g.indexOf('### 3.6 '))), has = readFileSync(join(pkgDir('ui'), 'src/index.ts'), 'utf8');
  const named = [...sec.split('\n').filter(l => l.startsWith('| **')).join('\n').matchAll(/`<(\w+)|`(\w+)\(\)`/g)].map(m => m[1] ?? m[2]), lost = named.filter(n => !new RegExp(`\\b${n}\\b`).test(has));
  check(`docs/guide.md 组件表里的 ${named.length} 个名字都真的有`, named.length > 30 && !lost.length, lost);
}
const good = run('all', [
  samples,
  `${ROOT}/packages/*/src`,
  `${pkgDir('ui')}/src`,
  `${ROOT}/examples/*/src`,
  `${ROOT}/tests/fixtures/m10`,
  `${ROOT}/tests/fixtures/m11`,
  `${ROOT}/tests/fixtures/m12`,
  `${ROOT}/tests/fixtures/m13`,
  `${ROOT}/tests/fixtures/m14`,
  `${ROOT}/tests/fixtures/m15`,
  `${ROOT}/tests/fixtures/m16`,
  `${ROOT}/tests/fixtures/m17`,
  `${ROOT}/tests/fixtures/m25`,
]);
good.ok ||= good.errors.length > 0 && good.errors.every(l => l.includes('types-docs-')); // 文档的错单独报，别连累下面每一条
const errsIn = tag => good.errors.filter(l => l.includes(tag));
const docErrs = errsIn('types-docs-'), coreErrs = good.errors.filter(l => !l.includes('tests/fixtures/') && !l.includes('types-docs-'));
rmSync(samples, { recursive: true, force: true });
check(`README.md 与 docs/guide.md 里 ${blocks.length} 段完整的 .vue 示例：0 错误`, blocks.length >= 3 && docErrs.length === 0, docErrs.map(l => l.slice(l.indexOf('Sample'))));
check('vue-tsc 严格检查 packages/*、kuaw-ui 和 examples/*：0 错误', good.ok && coreErrs.length === 0, `${coreErrs.length} 个错误\n${good.out.slice(0, 6000)}`);
for (const [tag, title] of [
  ['fixtures/m10/', '<Transition> / <KuawTransition>、useAnimate、setWindowBackdrop 的正常写法：0 错误'],
  ['fixtures/m11/', '<RichText> / <Span>、highlightMatches、highlightCode 的正常写法：0 错误'],
  ['fixtures/m12/', 'M12 黄金像素工作台 Golden.vue 严格模板类型检查：0 错误'],
  ['fixtures/m13/', 'M13 桌面主力生产力交互三件套 Workbench.vue 严格模板类型检查：0 错误'],
  ['fixtures/m14/', 'M14 代理抓包与规则实战工作台（.vue + .tsx + SQLite）严格模板类型检查：0 错误'],
  ['fixtures/m15/', 'M15 单文件安全自更新工作台（@kuaw/updater useUpdater）严格模板类型检查：0 错误'],
  ['fixtures/m16/', 'M16 系统 WebView 逃生舱（<WebView> .vue + .tsx + WebViewHandle）严格模板类型检查：0 错误'],
  ['fixtures/m17/', 'M17 移动端软键盘避让、前后台生命周期与系统分享（.vue + .tsx）严格模板类型检查：0 错误'],
  ['fixtures/m25/', 'M25 多窗口（<Window> / useWindow）严格模板类型检查：0 错误'],
]) {
  const sub = errsIn(tag);
  check(title, good.ok && sub.length === 0, sub.join('\n') || good.out.slice(0, 3000));
}
if (good.ok) { // 每处错误单独一份副本，看是不是恰好报在那一行
  const cases = [
    ['.vue 模板里属性类型写错', 'App.vue', ':matched="shown.length"', ':matched="keyword"'],
    ['.vue 模板里用了不存在的变量', 'App.vue', '@click="flip"', '@click="flop"'],
    ['.vue 里给内置组件传了不存在的属性', 'App.vue', '<View class="col grow rounded-6 border-1 border-line bg-panel">', '<View class="col grow rounded-6 border-1 border-line bg-panel" :colour="1">'],
    ['.tsx 里泛型推断出的参数类型用错', 'SummaryBar.tsx', "tone={v => (v === 0 ? 'idle' : 'ok')}", "tone={v => (v.length ? 'idle' : 'ok')}"],
    ['.tsx 里漏传必填属性', 'SummaryBar.tsx', ' value={percent}', ''],
    ['样式对象写了不存在的值', 'StatusBadge.tsx', '<View class="row', "<View style={{ flexDirection: 'diagonal' }} class=\"row"],
    ['表格列的字段名写错', 'App.vue', "{ title: '请求地址', key: 'url', sortable: true }", "{ title: '请求地址', key: 'uri', sortable: true }"],
    ['Split 方向枚举值写错', 'App.vue', ":direction=\"vp.compact ? 'vertical' : 'horizontal'\"", 'direction="diagonal"'],
    ['ScrollView 的 scrollTop 类型写错', 'PacketDetail.tsx', '<ScrollView', '<ScrollView scrollTop={"bad" as never ? 0 : ("bad" as any as string)}'.replace(' as any as string', '')],
    ['Input 的 multiline 布尔类型写错', 'App.vue', 'placeholder="过滤请求 URL…"', 'placeholder="过滤请求 URL…" :multiline="123"'],
    ['Icon 的内置图标名拼错', 'App.vue', 'name="search"', 'name="nonexistent-icon"'],
    ['文件选择框 extensions 元素类型写错', 'App.vue', "extensions: ['json']", 'extensions: [123]'],
    ['openFilesDialog 禁止混传目录模式 directory 属性', 'App.vue', "openFilesDialog({ title: '导入抓包记录', extensions: ['json'] })", "openFilesDialog({ title: '导入抓包记录', directory: true })"],
    ['无障碍 role 角色枚举值写错', 'App.vue', 'aria-label="搜索图标"', 'aria-label="搜索图标" role="invalid-role"'],
    ['useViewport 只读视口字段禁止直接篡改', 'App.vue', 'const vp = useViewport()', 'const vp = useViewport(); vp.width = 500'],
    ['useHotkey 的 allowInInput 选项类型写错', 'App.vue', '{ allowInInput: true }', "{ allowInInput: 'yes' }"],
    ['useHotkey 的 global 模态穿透布尔选项类型写错', 'App.vue', '{ allowInInput: true }', "{ allowInInput: true, global: 'yes' }"],
    ['样式对象 textAlign 枚举值写错', 'StatusBadge.tsx', '<View class="row', "<View style={{ textAlign: 'justify' }} class=\"row"],
    ['Select 泛型选项与 v-model 类型不匹配', 'App.vue', 'v-model="methodFilter" :options="METHOD_OPTIONS"', 'v-model="picked" :options="METHOD_OPTIONS"'],
    ['Sparkline 的 data 数值数组类型写错', 'SummaryBar.tsx', 'data={props.latencies}', 'data={["bad"]}'],
    ['View 的 floating 布尔属性类型写错', 'App.vue', '<View class="col grow rounded-6 border-1 border-line bg-panel">', '<View :floating="123" class="col grow rounded-6 border-1 border-line bg-panel">'],
    ['VirtualTable 列的 pinned 冻结方向枚举值写错', 'App.vue', "pinned: 'left'", "pinned: 'middle'"],
    ['VirtualTable 的 multiSelect 布尔属性类型写错', 'App.vue', 'multi-select', ':multi-select="123"'],
    ['VirtualTable 的 columnOffset 数值属性类型写错', 'App.vue', ':row-height="26"', ':row-height="26" :column-offset="\'bad\'"'],
    ['Image 的 fit 缩放裁剪枚举值写错', 'App.vue', 'fit="contain"', 'fit="stretch"'],
    ['Tooltip 的 placement 方位枚举值写错', 'App.vue', 'placement="bottom-end"', 'placement="left-center"'],
    ['Dialog 的 width 数值属性类型写错', 'App.vue', ':width="420"', ':width="\'wide\'"'],
    ['useWindowPersist 的 restorePosition 布尔选项类型写错', 'App.vue', "useWindowPersist({ appName: 'kuaw-inspector' })", "useWindowPersist({ appName: 'kuaw-inspector', restorePosition: 'yes' })"],
    ['useTray 的 closeToTray 布尔选项类型写错', 'App.vue', 'closeToTray: true', "closeToTray: 'always'"],
    ['useGlobalHotkey 的 enabled 选项类型写错', 'App.vue', "useGlobalHotkey('Mod+Shift+K', () => { void toggleWindow() }, { enabled: true })", "useGlobalHotkey('Mod+Shift+K', () => { void toggleWindow() }, { enabled: 123 })"],
    ['Split 的 persistKey 字符串属性类型写错', 'App.vue', 'persist-key="inspector-main"', ':persist-key="123"'],
    ['openDatabase 的 readOnly 布尔选项类型写错', 'App.vue', "} from '@kuaw/vue'", "openDatabase } from '@kuaw/vue'; void openDatabase(':memory:', { readOnly: 'yes' })"],
    ['keychain.set 的 secret 参数类型写错', 'App.vue', "} from '@kuaw/vue'", "keychain } from '@kuaw/vue'; void keychain.set('svc', 'acct', 12345)"],
    ['Transition 的 preset 预设名写错', 'App.vue', '<View class="col grow rounded-6 border-1 border-line bg-panel">', '<Transition preset="zoom"><View /></Transition><View class="col grow rounded-6 border-1 border-line bg-panel">'],
    ['KuawTransition 的 enterFrom 写了不能动的属性', 'App.vue', '<View class="col grow rounded-6 border-1 border-line bg-panel">', '<KuawTransition :enter-from="{ skewX: 90 }"><View /></KuawTransition><View class="col grow rounded-6 border-1 border-line bg-panel">'],
    ['Transition 的 mode 枚举值写错', 'App.vue', '<View class="col grow rounded-6 border-1 border-line bg-panel">', '<Transition mode="out"><View /></Transition><View class="col grow rounded-6 border-1 border-line bg-panel">'],
    ['Dialog 的 transition 预设名写错', 'App.vue', ':width="420"', ':width="420" transition="bounce"'],
    ['useAnimate 的 easing 缓动名写错', 'App.vue', "} from '@kuaw/vue'", "useAnimate } from '@kuaw/vue'; void useAnimate()(null, { to: { x: 1 }, easing: 'bouncy' })"],
    ['setWindowBackdrop 的材质名写错', 'App.vue', "} from '@kuaw/vue'", "setWindowBackdrop } from '@kuaw/vue'; void setWindowBackdrop('glass')"],
    ['callExtension 的 transfer 布尔选项类型写错', 'App.vue', "} from '@kuaw/vue'", "callExtension } from '@kuaw/vue'; void callExtension('sqlite', 'version', '', { transfer: 'yes' })"],
    ['highlightCode 的语法语言名写错', 'App.vue', "} from '@kuaw/vue'", "highlightCode } from '@kuaw/vue'; void highlightCode('{}', 'python')"],
    ['highlightCode 的 maxSpans 分段上限类型写错', 'App.vue', "} from '@kuaw/vue'", "highlightCode } from '@kuaw/vue'; void highlightCode('{}', 'json', undefined, { maxSpans: 'many' })"],
    ['RichText 的 spans 属性类型写错', 'App.vue', '<View class="col grow rounded-6 border-1 border-line bg-panel">', '<RichText :spans="123" /><View class="col grow rounded-6 border-1 border-line bg-panel">'],
    ['RichText 的 maxChars 截断上限数值类型写错', 'App.vue', '<View class="col grow rounded-6 border-1 border-line bg-panel">', '<RichText :max-chars="\'bad\'" /><View class="col grow rounded-6 border-1 border-line bg-panel">'],
    ['Span 的 bold 布尔属性类型写错', 'App.vue', '<View class="col grow rounded-6 border-1 border-line bg-panel">', '<RichText><Span :bold="123">hi</Span></RichText><View class="col grow rounded-6 border-1 border-line bg-panel">'],
    ['样式对象 fontFamily 枚举值写错', 'StatusBadge.tsx', '<View class="row', "<View style={{ fontFamily: 'cursive' }} class=\"row"],
    ['ScrollView 的 selectable 布尔属性类型写错', 'PacketDetail.tsx', 'selectable', 'selectable={123}'],
    ['View 的 @file-drop 事件参数类型推导防篡改', 'App.vue', '<View class="col grow rounded-6 border-1 border-line bg-panel">', '<View class="col grow rounded-6 border-1 border-line bg-panel" @file-drop="e => e.paths.toFixed()">'],
    ['useFileDrop 的 extensions 字符串数组类型写错', 'App.vue', 'enabled: () => !composeOpen.value,', 'enabled: () => !composeOpen.value, extensions: [123],'],
    ['checkUpdate 的 allowDowngrade 布尔选项类型写错', 'App.vue', "} from '@kuaw/vue'", "} from '@kuaw/vue'; import { checkUpdate } from '@kuaw/updater'; void checkUpdate({ manifestUrl: 'u', currentVersion: '1.0.0', publicKey: 'k', allowDowngrade: 'yes' })"],
    ['useUpdater 的只读 status 状态枚举防非法比较', 'App.vue', "} from '@kuaw/vue'", "} from '@kuaw/vue'; import { useUpdater } from '@kuaw/updater'; const _u = useUpdater({ manifestUrl: 'u', currentVersion: '1.0.0', publicKey: 'k' }); const _bad: boolean = _u.status.value === 'unknown-state'"],
    ['WebView 的 url 字符串属性类型写错', 'App.vue', "} from '@kuaw/vue'", "WebView } from '@kuaw/vue'"],
    ['webview.create 的 nodeId 数值参数类型写错', 'App.vue', "} from '@kuaw/vue'", "webview } from '@kuaw/vue'; void webview.create({ nodeId: 'bad-id' })"],
    ['useViewport 的只读 keyboardHeight 字段禁止篡改', 'App.vue', 'const vp = useViewport()', 'const vp = useViewport(); vp.keyboardHeight = 300'],
    ['share 的 files 附件路径元素类型写错', 'App.vue', "} from '@kuaw/vue'", "share } from '@kuaw/vue'; void share({ title: 'x', files: [123] })"],
    ['useAppLifecycle 的只读 state 字段禁止篡改', 'App.vue', "} from '@kuaw/vue'", "useAppLifecycle } from '@kuaw/vue'; const _l = useAppLifecycle(); _l.state = 'background'"],
    ['shell.openExternal 的 URL 参数类型写错', 'App.vue', "} from '@kuaw/vue'", "shell } from '@kuaw/vue'; void shell.openExternal(12345)"],
    ['alertDialog 的 level 级别枚举值写错', 'App.vue', "} from '@kuaw/vue'", "alertDialog } from '@kuaw/vue'; void alertDialog('hi', { level: 'fatal' })"],
    ['@kuaw/ui Badge 的 tone 语义枚举值写错', 'App.vue', "} from '@kuaw/vue'", "} from '@kuaw/vue'; import { Badge } from '@kuaw/ui'"],
    ['@kuaw/ui UiButton 的 variant 枚举值写错', 'App.vue', "} from '@kuaw/vue'", "} from '@kuaw/vue'; import { UiButton } from '@kuaw/ui'"],
    ['@kuaw/ui Sortable 插槽里 item 的字段名写错', 'App.vue', "} from '@kuaw/vue'", "} from '@kuaw/vue'; import { Sortable } from '@kuaw/ui'"],
    ['pty.spawn 的 cols 列数数值类型写错', 'App.vue', "} from '@kuaw/vue'", "pty } from '@kuaw/vue'; void pty.spawn({ cols: '80' })"],
    ['setWindowTitlebar 的标题栏样式枚举值写错', 'App.vue', "} from '@kuaw/vue'", "setWindowTitlebar } from '@kuaw/vue'; void setWindowTitlebar('acrylic')"],
    ['setMotionProfile 的全局动效档位枚举值写错', 'App.vue', "} from '@kuaw/vue'", "setMotionProfile } from '@kuaw/vue'; setMotionProfile('turbo')"],
    ['playSoundCue 的系统音效名枚举值写错', 'App.vue', "} from '@kuaw/vue'", "playSoundCue } from '@kuaw/vue'; void playSoundCue('explosion')"],
    ['View 的 activeClass 字符串属性类型写错', 'App.vue', '<View class="col grow rounded-6 border-1 border-line bg-panel">', '<View :active-class="123" class="col grow rounded-6 border-1 border-line bg-panel">'],
    ['@kuaw/ui DiffView 的 mode 枚举值写错', 'App.vue', "} from '@kuaw/vue'", "} from '@kuaw/vue'; import { DiffView } from '@kuaw/ui'"],
    ['@kuaw/ui DockArea 的 minPaneSize 数值属性类型写错', 'App.vue', "} from '@kuaw/vue'", "} from '@kuaw/vue'; import { DockArea } from '@kuaw/ui'"],
  ];
  const base = join(TMP, `types-src-${process.pid}`); rmSync(base, { recursive: true, force: true });
  cases.forEach(([n, f, a, b], i) => {
    const d = join(base, String(i));
    cpSync(join(ROOT, 'examples/inspector/src'), d, { recursive: true });
    let s = readFileSync(join(d, f), 'utf8').replace(a, b);
    if (n === 'WebView 的 url 字符串属性类型写错') {
      s = s.replace('<View class="col grow rounded-6 border-1 border-line bg-panel">', '<WebView :url="123" /><View class="col grow rounded-6 border-1 border-line bg-panel">');
    } else if (n === '@kuaw/ui Badge 的 tone 语义枚举值写错') {
      s = s.replace('<View class="col grow rounded-6 border-1 border-line bg-panel">', '<Badge tone="purple" label="x" /><View class="col grow rounded-6 border-1 border-line bg-panel">');
    } else if (n === '@kuaw/ui Sortable 插槽里 item 的字段名写错') {
      s = s.replace('<View class="col grow rounded-6 border-1 border-line bg-panel">', '<Sortable :items="[{ id: 1 }]" :item-key="t => t.id"><template #default="{ item }"><Text>{{ item.idd }}</Text></template></Sortable><View class="col grow rounded-6 border-1 border-line bg-panel">');
    } else if (n === '@kuaw/ui UiButton 的 variant 枚举值写错') {
      s = s.replace('<View class="col grow rounded-6 border-1 border-line bg-panel">', '<UiButton variant="neon" label="x" /><View class="col grow rounded-6 border-1 border-line bg-panel">');
    } else if (n === '@kuaw/ui DiffView 的 mode 枚举值写错') {
      s = s.replace('<View class="col grow rounded-6 border-1 border-line bg-panel">', '<DiffView mode="sideways" /><View class="col grow rounded-6 border-1 border-line bg-panel">');
    } else if (n === '@kuaw/ui DockArea 的 minPaneSize 数值属性类型写错') {
      s = s.replace('<View class="col grow rounded-6 border-1 border-line bg-panel">', '<DockArea :layout="{ kind: \'tabs\', id: \'g1\', panelIds: [], activeId: \'\' }" :panels="[]" :min-pane-size="\'bad\'" /><View class="col grow rounded-6 border-1 border-line bg-panel">');
    }
    writeFileSync(join(d, f), s);
  });
  const r = run('bad', [base, `${ROOT}/packages/vue/src/env.d.ts`]); cases.forEach(([n, f], i) => { const e = r.errors.filter(l => l.includes(`/${i}/`)); check(`故意写错 → 查得出来：${n}`, e.length > 0 && e.every(l => l.includes(`/${i}/${f}`)), e.length ? e : r.out.slice(0, 500)); }); rmSync(base, { recursive: true, force: true });
}
if (!existsSync(join(ROOT, 'node_modules'))) note('仓库里没有 node_modules，编辑器里要有类型提示得先在根目录 pnpm install（约 60 MB）');
finish();
