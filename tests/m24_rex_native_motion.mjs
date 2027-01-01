// M24 全链路验收门禁（对标 Superlogical Rex 1.0.2 & huacnlee/nex 0.4.0）：
// 1. 桌面系统原生应用与窗口 API（setWindowTitlebar / Fullscreen / startWindowDrag / setAppBadge / requestUserAttention /
//    15 套矢量 PNG 图标生成器 + setAppIcon / 7 种 22.05kHz PCM 耳标音效合成器 + playSoundCue / 原生菜单栏 setAppMenu + onAppMenu）；
// 2. C11 VSync 动效引擎（KANIM_ROTATE + LOOP + PINGPONG + MotionProfile）与 @kuaw/ui 动效及桌面工作台组件（<Spinner> / <Skeleton> /
//    <Badge pulse> / <WindowTitlebar> / <KeySequenceHud>）；
// 3. --ext pty 深度协议对齐（REX_* 环境变量、OSC 7501 rev 0.4 冒号键值 + Base64 + 7501;? 握手应答、OSC 52 安全剪贴板、
//    OSC 133;A 提示符记录与原子括号粘贴 --submit）；
// 4. 三级拓扑（Session -> Window Tab -> Block Pane）、rex CLI 全指令与重启后完整拓扑持久化恢复（ASan + UBSan）。
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp, readApp } from '../packages/cli/src/compiler.ts';
import { BUILD_DIR, check, finish, launch, ROOT, TMP } from './lib.mjs';

const W = join(TMP, `m24-rex-${process.pid}`);
rmSync(W, { recursive: true, force: true });
mkdirSync(W, { recursive: true });

const hlAsan = join(BUILD_DIR, 'bin', `m24-hl-asan-${process.pid}`);
await buildNative({
  target: 'macos',
  kind: 'headless',
  sanitize: true,
  exts: ['pty', 'keychain'],
  out: hlAsan,
});

// ============================================================================
// 1. 原生应用/窗口 API + 15 套程序化图标 + 7 种 PCM 耳标音 + @kuaw/ui 桌面与动效组件（ASan + UBSan）
// ============================================================================
{
  const appSrc = join(W, 'native-motion-suite.ts');
  const appBundle = join(W, 'native-motion-suite.mjs');
  writeFileSync(
    appSrc,
    `import { defineComponent, h, onMounted, ref } from 'vue';
import {
  APP_ICON_VARIANTS, base64ToBytes, createApp, generateAppIconPngUri, getMotionProfile,
  getWindowState, onAppMenu, playSoundCue, requestUserAttention, resolveMotionTiming,
  setAppBadge, setAppIcon, setAppMenu, setMotionProfile, setWindowFullscreen,
  setWindowTitlebar, startWindowDrag, synthesizeCueWavUri, Text, toggleWindowFullscreen, View,
} from '@kuaw/vue';
import {
  Badge, KeySequenceHud, Skeleton, Spinner, Tabs, TabsContent, TabsList, TabsTrigger, WindowTitlebar,
} from '@kuaw/ui';

const App = defineComponent({
  setup() {
    const summary = ref('BOOT');
    const menuHit = ref('NONE');
    const tabVal = ref('a');
    const hudOpen = ref(true);

    onAppMenu(id => {
      menuHit.value = id;
    });

    onMounted(async () => {
      try {
        // 1. 校验 15 套动态图标生成器（标准 PNG 头 89 50 4E 47）与 7 种 22.05kHz PCM WAV 合成器（标准 RIFF/WAVE 头）
        let iconsOk = APP_ICON_VARIANTS.length === 15;
        for (const v of APP_ICON_VARIANTS) {
          const uri = generateAppIconPngUri(v.id, 32);
          const raw = base64ToBytes(uri.slice('data:image/png;base64,'.length));
          if (raw[0] !== 0x89 || raw[1] !== 0x50 || raw[2] !== 0x4e || raw[3] !== 0x47 || raw.length < 64) {
            iconsOk = false;
            break;
          }
        }
        const cues = ['attention', 'warning', 'error', 'success', 'ready', 'loading', 'tap'] as const;
        let wavsOk = true;
        for (const c of cues) {
          const uri = synthesizeCueWavUri(c);
          const raw = base64ToBytes(uri.slice('data:audio/wav;base64,'.length));
          const riff = String.fromCharCode(raw[0]!, raw[1]!, raw[2]!, raw[3]!);
          const wave = String.fromCharCode(raw[8]!, raw[9]!, raw[10]!, raw[11]!);
          if (riff !== 'RIFF' || wave !== 'WAVE' || raw.length < 400) {
            wavsOk = false;
            break;
          }
        }

        // 2. 校验窗口标题栏、全屏切换、原生拖拽与五大应用级指令
        await setWindowTitlebar('hiddenInset');
        await setWindowFullscreen(true);
        const ws1 = await getWindowState();
        const afterToggle = await toggleWindowFullscreen();
        const ws2 = await getWindowState();
        await startWindowDrag();

        await setAppBadge('5');
        await requestUserAttention(true);
        await setAppIcon(generateAppIconPngUri('purple-graphite', 48));
        await playSoundCue('attention', 0.65);
        await setAppMenu([
          {
            title: 'Nex',
            items: [
              { id: 'act.newWin', label: '新建窗口', shortcut: 'Mod+T' },
              { separator: true },
              { role: 'quit', label: '退出' },
            ],
          },
        ]);

        // 3. 校验全局动效档位 snappy / natural / off
        setMotionProfile('natural');
        const natT = resolveMotionTiming(160, 'ease-out');
        setMotionProfile('off');
        const offT = resolveMotionTiming(160, 'spring');
        setMotionProfile('snappy');
        const snapT = resolveMotionTiming(160, 'ease-out');
        const motionOk =
          getMotionProfile() === 'snappy' &&
          natT.duration > 160 &&
          offT.duration === 0 &&
          snapT.duration === 160;

        summary.value = [
          iconsOk ? 'ICONS_15_OK' : 'ICONS_BAD',
          wavsOk ? 'WAVS_7_OK' : 'WAVS_BAD',
          ws1?.titlebar === 'hiddenInset' && ws1?.fullscreen === true && afterToggle === false && ws2?.fullscreen === false
            ? 'WINSTATE_OK'
            : 'WINSTATE_BAD',
          motionOk ? 'MOTION_PROFILE_OK' : 'MOTION_BAD',
        ].join('|');
      } catch (e: any) {
        summary.value = 'ERR:' + (e?.message ?? String(e));
      }
    });

    return () => h(View, { class: 'col grow bg-surface' }, [
      h(WindowTitlebar, { titlebarStyle: 'hiddenInset', fullscreen: false }, {
        left: () => h(Text, { class: 'text-12 bold' }, () => 'M24Bar'),
        right: () => h(Badge, { tone: 'warning', dot: true, pulse: true, label: 'BLOCKED' }),
      }),
      h(View, { class: 'col p-10 gap-8' }, [
        h(Text, null, () => summary.value),
        h(Text, null, () => 'MENU:' + menuHit.value),
        h(View, { class: 'row items-center gap-8' }, [
          h(Spinner, { size: 16 }),
          h(Skeleton, { width: 120, height: 14 }),
        ]),
        h(Tabs, { modelValue: tabVal.value, 'onUpdate:modelValue': (v: string) => { tabVal.value = v; } }, {
          default: () => [
            h(TabsList, null, {
              default: () => [
                h(TabsTrigger, { value: 'a', label: 'TabAlpha' }),
                h(TabsTrigger, { value: 'b', label: 'TabBeta' }),
              ],
            }),
            h(TabsContent, { value: 'a' }, { default: () => h(Text, null, () => 'ContentA') }),
            h(TabsContent, { value: 'b' }, { default: () => h(Text, null, () => 'ContentB') }),
          ],
        }),
      ]),
      h(KeySequenceHud, {
        open: hudOpen.value,
        modeLabel: 'RESIZE',
        chord: 'Ctrl+B R',
        title: '调整比例',
        hints: [{ key: 'H', label: '左移' }, { key: 'L', label: '右移' }],
        onCancel: () => { hudOpen.value = false; },
      }),
    ]);
  },
});
createApp(App).mount();
`,
  );
  await bundleApp({ dir: ROOT, name: 'm24-native', entry: appSrc }, appBundle);

  const h = launch(hlAsan, ['--size', '960x640', appBundle]);
  await h.cmd('start');
  let line = '';
  for (let i = 0; i < 50; i++) {
    await h.cmd('wait 40');
    const all = await h.text();
    line = all.find(s => s.startsWith('ICONS_') || s.startsWith('ERR:')) ?? '';
    if (line) break;
  }

  const winInfo = await h.cmd('wininfo');
  const appInfo = await h.cmd('appinfo');
  const badMenu = await h.cmd('appmenu nonexistent');
  const goodMenu = await h.cmd('appmenu act.newWin');
  await h.cmd('click TabBeta');
  await h.cmd('wait 80');
  const textsAfter = await h.text();
  const dump = await h.cmd('dump');
  await h.quit();

  check('M24 原生应用/窗口能力（ASan + UBSan）：15 套矢量 PNG 图标、7 种 PCM 耳标音效、hiddenInset 标题栏、全屏切换、Dock 角标/关注与原生菜单事件闭环全通过',
    line === 'ICONS_15_OK|WAVS_7_OK|WINSTATE_OK|MOTION_PROFILE_OK' &&
    winInfo.titlebar === 1 && winInfo.drags === 1 &&
    appInfo.badge === '5' && appInfo.attentions === 2 &&
    appInfo.iconBytes > 100 && appInfo.sounds === 1 && appInfo.soundVol === 65 &&
    badMenu.ok === false && goodMenu.ok === true &&
    textsAfter.includes('MENU:act.newWin') &&
    textsAfter.includes('ContentB') &&
    dump.rejects === 0 && h.err === '',
    { line, winInfo, appInfo, badMenu, goodMenu, textsAfter: textsAfter.slice(0, 12), rejects: dump.rejects, err: h.err });
}

// ============================================================================
// 2. --ext pty 深度协议对齐：REX_* 环境变量、7501;? 特性握手应答、OSC 52 与原子括号粘贴 --submit
// ============================================================================
{
  const nexHome = join(W, 'nex-home-proto');
  const protoSrc = join(W, 'pty-proto.ts');
  const protoBundle = join(W, 'pty-proto.mjs');
  writeFileSync(
    protoSrc,
    `import { defineComponent, h, onMounted, ref } from 'vue';
import { createApp, pty, Text, View } from '@kuaw/vue';

const App = defineComponent({
  setup() {
    const res = ref('BOOT');
    const clipSeen = ref('');
    const bellCount = ref(0);

    pty.on('clipboard', ({ text }) => { clipSeen.value = text; });
    pty.on('bell', () => { bellCount.value++; });

    onMounted(async () => {
      try {
        await pty.ensureServer();
        // 子进程打印 REX_* 环境变量并发送 ESC ] 7501 ; ? BEL 查询，宿主回写能力串后由 JS 补一个换行冲刷行缓冲读取
        const script = [
          'printf "REXENV:%s:%s:%s\\\\n" "$REX_BLOCK" "$REX_SERVER" "$OSC7577_TOKEN"',
          'printf "\\\\033]7501;?\\\\007"',
          'IFS= read -r REPLY',
          'CLEAN=$(printf "%s" "$REPLY" | tr "\\\\033\\\\007" "^@")',
          'printf "REPLY:%s\\\\n" "$CLEAN"',
          'exec cat',
        ].join('; ');

        const meta = await pty.spawn({
          cols: 120,
          rows: 14,
          cwd: ${JSON.stringify(ROOT)},
          shell: '/bin/sh',
          cmd: script,
        });

        let snap = await pty.snapshot(meta.id);
        for (let i = 0; i < 40 && !snap.lines.some(l => l.text.includes('REXENV:')); i++) {
          await new Promise(r => setTimeout(r, 20));
          snap = await pty.snapshot(meta.id);
        }
        await new Promise(r => setTimeout(r, 40));
        await pty.write(meta.id, '\\n');
        for (let i = 0; i < 60 && !snap.lines.some(l => l.text.includes('REPLY:')); i++) {
          await new Promise(r => setTimeout(r, 25));
          snap = await pty.snapshot(meta.id);
        }
        const envOk = snap.lines.some(l => l.text.includes('REXENV:' + meta.id + ':') && l.text.includes('127.0.0.1:'));
        const replyOk = snap.lines.some(l =>
          l.text.includes('7501;?:states=idle,working,done,blocked,error:kinds=permission,question,auth@'),
        );

        // 测试 OSC 52 剪贴板事件与 BEL 响铃事件
        await pty.feedSynthetic(meta.id, '\\x07\\x1b]52;c;T1NDNTJfQ0xJUF9PSw==\\x07');
        await new Promise(r => setTimeout(r, 50));

        await pty.close(meta.id);

        res.value = [
          envOk ? 'REX_ENV_OK' : 'REX_ENV_BAD',
          replyOk ? 'OSC7501_QUERY_OK' : 'OSC7501_QUERY_BAD',
          clipSeen.value === 'OSC52_CLIP_OK' ? 'OSC52_OK' : ('OSC52_BAD:' + clipSeen.value),
          bellCount.value >= 1 ? 'BELL_OK' : 'BELL_BAD',
        ].join('|');
      } catch (e: any) {
        res.value = 'ERR:' + (e?.message ?? String(e));
      }
    });

    return () => h(View, { class: 'col p-8' }, [h(Text, null, () => res.value)]);
  },
});
createApp(App).mount();
`,
  );
  await bundleApp({ dir: ROOT, name: 'm24-pty-proto', entry: protoSrc }, protoBundle);

  const h = launch(hlAsan, [protoBundle], { KUAW_NEX_HOME: nexHome });
  await h.cmd('start');
  let line = '';
  for (let i = 0; i < 60; i++) {
    await h.cmd('wait 50');
    const all = await h.text();
    line = all.find(s => s.startsWith('REX_ENV_') || s.startsWith('ERR:')) ?? '';
    if (line) break;
  }
  const dump = await h.cmd('dump');
  await h.quit();

  check('M24 --ext pty 终端协议：REX_BLOCK/REX_SERVER/OSC7577_TOKEN 注入、OSC 7501;? 特性握手回包、OSC 52 安全剪贴板与 BEL 事件全准确',
    line === 'REX_ENV_OK|OSC7501_QUERY_OK|OSC52_OK|BELL_OK' && dump.rejects === 0 && h.err === '',
    { line, rejects: dump.rejects, err: h.err });
}

// ============================================================================
// 2b. 重启后接着跑程序要用到的：查前台程序、等提示符再敲命令、OSC 7577 上报、cd 之后目录跟得上
// ============================================================================
{
  const zd = join(W, 'resume-zd'), bin = join(W, 'resume-bin'), src = join(W, 'pty-resume.ts'), out = join(W, 'pty-resume.mjs');
  mkdirSync(zd, { recursive: true });
  mkdirSync(bin, { recursive: true });
  // 启动脚本先问一句，再定义同名函数和别名：命令敲早了会被这句提问吃掉；不经过 shell 直接起程序，函数和别名就都没了
  writeFileSync(join(zd, '.zshrc'), 'read -k1 "?ASK> "\necho\nprog() { echo "FN[$1][$2]"; command prog "$@"; }\nalias al="command prog ALIAS"\n');
  const sh = (name, text) => writeFileSync(join(bin, name), `#!/bin/sh\n${text}\n`, { mode: 0o755 });
  sh('prog', 'echo "REAL[$1][$2]"; exec sleep 41');
  // 和规范里的 resume-wrap 一样：报告里写的是自己，然后变成目标程序，进程号不变
  sh('wrap', `body="pid=$$:time=$(date +%s):argv=d3JhcA==,YSdiIGM="
mac=$(printf '%s:%s' "$body" "$OSC7577_TOKEN" | { sha256sum 2>/dev/null || shasum -a 256; } | cut -c1-64)
printf '\\033]7577;%s:mac=%s\\033\\\\' "$body" "$mac"; exec sleep 42`);
  writeFileSync(src, `import { defineComponent, h, onMounted, ref } from 'vue';
import { createApp, pty, Text, View, type PtyPaneMeta } from '@kuaw/vue';
const sleep = (n: number) => new Promise(r => setTimeout(r, n));
const get = async (id: number) => (await pty.list()).find(p => p.id === id)!;
const until = async (id: number, ok: (p: PtyPaneMeta, text: string) => boolean) => {
  let p = await get(id), text = '';
  for (let i = 0; i < 150; i++) {
    p = await get(id);
    text = await pty.capture(id);
    if (ok(p, text)) return { p, text };
    await sleep(40);
  }
  throw Error('没等到：' + JSON.stringify(p.foreground) + text);
};
const runs = (cmd: string) => (p: PtyPaneMeta) => p.foreground?.argv.join(' ') === cmd;
const zsh = ${JSON.stringify(existsSync('/bin/zsh') ? '/bin/zsh' : '/usr/bin/zsh')};
createApp(defineComponent({ setup() {
  const res = ref('BOOT');
  onMounted(async () => {
    try {
      const r: Record<string, unknown> = {};
      let metas = 0;
      pty.on('meta', () => { metas++; });
      // 同名函数：先答掉启动脚本的提问，命令才会敲进去，而且走的是函数
      const a = (await pty.spawn({ cwd: '/usr', shell: zsh, typeAtPrompt: "prog x 'y z'" })).id;
      await until(a, (_, t) => t.includes('ASK>'));
      await sleep(400);
      r.waits = !(await pty.capture(a)).includes('prog');
      await pty.write(a, 'n');
      const fn = await until(a, runs('sleep 41'));
      r.fn = fn.text.includes('FN[x][y z]') && fn.text.includes('REAL[x][y z]');
      await sleep(700);
      r.told = metas > 0;
      await pty.write(a, '\\x03');
      await until(a, p => p.foreground?.pid === p.pid); // 程序退出后还在 shell 里
      await pty.write(a, 'cd /usr/lib\\r');
      r.cwd = !!(await until(a, p => p.cwd === '/usr/lib'));
      // 程序自己上报；退出后记录作废
      await pty.write(a, 'wrap\\r');
      const w = (await until(a, runs('sleep 42'))).p.foreground!;
      r.report = JSON.stringify(w.report) === JSON.stringify({ argv: ['wrap', "a'b c"] }) && w.cwd === '/usr/lib' && !w.wrapped;
      await pty.write(a, '\\x03');
      r.gone = (await until(a, p => p.foreground?.pid === p.pid)).p.foreground!.report === null;
      // 中间夹着不是 shell 的程序
      await pty.write(a, ${JSON.stringify(`'${process.execPath}' -e 'require("child_process").spawnSync("/bin/sh",["-i"],{stdio:"inherit"})'\r`)});
      await sleep(900);
      await pty.write(a, 'sleep 43\\r');
      r.wrapped = (await until(a, runs('sleep 43'))).p.foreground!.wrapped;
      await pty.close(a);
      // 别名
      const b = (await pty.spawn({ shell: zsh, typeAtPrompt: 'al q' })).id;
      await pty.write(b, 'n');
      r.alias = (await until(b, runs('sleep 41'))).text.includes('REAL[ALIAS][q]');
      await pty.close(b);
      // macOS 自带的 bash 3.2 不开括号粘贴
      const c = (await pty.spawn({ shell: '/bin/bash', typeAtPrompt: 'prog bash 3' })).id;
      r.bash = (await until(c, runs('sleep 41'))).text.includes('REAL[bash][3]');
      await pty.close(c);
      res.value = 'RES ' + JSON.stringify(r);
    } catch (e: any) { res.value = 'RES ' + (e?.message ?? e); }
  });
  return () => h(View, { class: 'col p-8' }, [h(Text, null, () => res.value)]);
} })).mount();
`);
  await bundleApp({ dir: ROOT, name: 'm24-pty-resume', entry: src }, out);
  const h = launch(hlAsan, [out], { KUAW_NEX_HOME: join(W, 'nex-home-resume'), ZDOTDIR: zd, HOME: zd, HISTFILE: '/dev/null', PATH: `${bin}:${process.env.PATH}` });
  await h.cmd('start');
  let line = '';
  for (let i = 0; i < 800 && !line; i++) {
    await h.cmd('wait 50');
    line = (await h.text()).find(s => s.startsWith('RES ')) ?? '';
  }
  await h.quit();
  const want = { waits: true, fn: true, told: true, cwd: true, report: true, gone: true, wrapped: true, alias: true, bash: true };
  check('M24 重启后接着跑程序：查得到前台程序和它的启动目录，命令等到提示符才敲、经过用户的函数和别名，OSC 7577 上报退出即作废，cd 后目录跟得上',
    line === `RES ${JSON.stringify(want)}` && h.err === '', { line, err: h.err });
}

// ============================================================================
// 3. 自包含三级拓扑（Session -> Window -> Block）+ rex CLI 全指令 + 会话拓扑持久化恢复（ASan + UBSan）
// ============================================================================
{
  const nexHome = join(W, 'nex-home-3tier');
  const dataDir = join(W, 'nex-data-3tier');
  const kcDir = join(W, 'nex-kc-3tier');
  const topoSrc = join(W, 'rex-3tier-fixture.ts');
  const topoBundle = join(W, 'rex-3tier-fixture.mjs');

  writeFileSync(
    topoSrc,
    `import { computed, defineComponent, h, onBeforeUnmount, onMounted, reactive } from 'vue';
import {
  createApp, createStorage, os, playSoundCue, pty, requestUserAttention, setAppBadge, Text, View,
} from '@kuaw/vue';

interface WinSeed { name: string; panes: { cwd: string; title: string }[] }
interface SessSeed { name: string; activeWinIdx: number; windows: WinSeed[] }
interface SavedTopo { activeSessIdx: number; sessions: SessSeed[] }
interface WinModel { id: string; name: string; paneIds: number[]; activePaneId: number; zoomedPaneId: number | null }
interface SessModel { id: string; name: string; windows: WinModel[]; activeWindowId: string }

const App = defineComponent({
  setup() {
    const store = createStorage({ appName: 'm24-3tier', namespace: 'topology' });
    let sSeq = 1;
    let wSeq = 1;
    const state = reactive({
      ready: false,
      sessions: [] as SessModel[],
      activeSessionId: '',
      unread: 0,
      cwds: {} as Record<number, string>,
      titles: {} as Record<number, string>,
    });

    const activeSess = computed(() => state.sessions.find(s => s.id === state.activeSessionId) ?? state.sessions[0]);
    const activeWin = computed(() => {
      const s = activeSess.value;
      return s ? (s.windows.find(w => w.id === s.activeWindowId) ?? s.windows[0]) : undefined;
    });
    const activePaneId = computed(() => activeWin.value?.activePaneId ?? 0);

    function findOwner(pid: number): { s: SessModel; w: WinModel } | undefined {
      for (const s of state.sessions) {
        for (const w of s.windows) {
          if (w.paneIds.includes(pid)) return { s, w };
        }
      }
      return undefined;
    }

    function saveTopo() {
      if (!state.ready) return;
      const payload: SavedTopo = {
        activeSessIdx: Math.max(0, state.sessions.findIndex(s => s.id === state.activeSessionId)),
        sessions: state.sessions.map(s => ({
          name: s.name,
          activeWinIdx: Math.max(0, s.windows.findIndex(w => w.id === s.activeWindowId)),
          windows: s.windows.map(w => ({
            name: w.name,
            panes: w.paneIds.map(pid => ({ cwd: state.cwds[pid] || os.cwd(), title: state.titles[pid] || w.name })),
          })),
        })),
      };
      store.set('tree', payload);
    }

    async function syncPane(pid: number) {
      if (!pid) return;
      const snap = await pty.snapshot(pid, { focused: pid === activePaneId.value });
      state.cwds[pid] = snap.cwd;
      state.titles[pid] = snap.title;
    }

    const stops: (() => void)[] = [];
    onMounted(async () => {
      await pty.ensureServer();
      stops.push(
        pty.on('cli_spawn', ({ paneId, parentPaneId, split, title, focus }) => {
          const shouldFocus = focus !== false;
          if (split === 'session') {
            const sid = 'sess-' + (sSeq++);
            const wid = 'win-' + (wSeq++);
            const win: WinModel = { id: wid, name: title || 'win', paneIds: [paneId], activePaneId: paneId, zoomedPaneId: null };
            const sess: SessModel = { id: sid, name: title || sid, windows: [win], activeWindowId: wid };
            state.sessions.push(sess);
            if (shouldFocus) state.activeSessionId = sid;
            void pty.setMeta(paneId, { sessionId: sid, windowId: wid });
          } else if (split === 'window' || split === 'tab') {
            const targetSess = findOwner(parentPaneId)?.s ?? activeSess.value;
            if (targetSess) {
              const wid = 'win-' + (wSeq++);
              const win: WinModel = { id: wid, name: title || wid, paneIds: [paneId], activePaneId: paneId, zoomedPaneId: null };
              targetSess.windows.push(win);
              if (shouldFocus) {
                state.activeSessionId = targetSess.id;
                targetSess.activeWindowId = wid;
              }
              void pty.setMeta(paneId, { sessionId: targetSess.id, windowId: wid });
            }
          } else {
            const owner = findOwner(parentPaneId);
            const s = owner?.s ?? activeSess.value;
            const w = owner?.w ?? activeWin.value;
            if (s && w) {
              w.paneIds.push(paneId);
              if (shouldFocus) {
                w.zoomedPaneId = null;
                state.activeSessionId = s.id;
                s.activeWindowId = w.id;
                w.activePaneId = paneId;
              }
              void pty.setMeta(paneId, { sessionId: s.id, windowId: w.id });
            }
          }
          void syncPane(paneId).then(saveTopo);
        }),
        pty.on('cli_action', ({ action, paneId, mode }) => {
          if (action === 'zoom') {
            const w = (paneId ? findOwner(paneId)?.w : undefined) ?? activeWin.value;
            const pid = paneId || activePaneId.value;
            if (!w || w.paneIds.length <= 1 || mode === 'off') {
              if (w) w.zoomedPaneId = null;
              return;
            }
            w.zoomedPaneId = mode === 'on' ? pid : (w.zoomedPaneId === pid ? null : pid);
            w.activePaneId = pid;
          }
        }),
        pty.on('alert', ({ paneId }) => {
          void pty.snapshot(paneId, { focused: paneId === activePaneId.value }).then(snap => {
            if (paneId !== activePaneId.value) {
              state.unread++;
              void setAppBadge(String(state.unread));
              void playSoundCue('attention', 0.65);
              if (snap.agentState === 'blocked' || snap.agentState === 'error') {
                void requestUserAttention(true);
              }
            }
          });
        }),
      );

      const saved = store.get<SavedTopo>('tree');
      if (saved && Array.isArray(saved.sessions) && saved.sessions.length > 0) {
        for (const sSeed of saved.sessions) {
          const sid = 'sess-' + (sSeq++);
          const wins: WinModel[] = [];
          for (const wSeed of sSeed.windows) {
            const wid = 'win-' + (wSeq++);
            const pids: number[] = [];
            for (const pSeed of wSeed.panes) {
              const meta = await pty.spawn({ cols: 80, rows: 24, cwd: pSeed.cwd || os.cwd(), sessionId: sid, windowId: wid, title: pSeed.title });
              pids.push(meta.id);
              await syncPane(meta.id);
            }
            if (pids.length > 0) {
              wins.push({ id: wid, name: wSeed.name, paneIds: pids, activePaneId: pids[0]!, zoomedPaneId: null });
            }
          }
          if (wins.length > 0) {
            const wIdx = Math.min(wins.length - 1, Math.max(0, sSeed.activeWinIdx || 0));
            state.sessions.push({ id: sid, name: sSeed.name, windows: wins, activeWindowId: wins[wIdx]!.id });
          }
        }
        if (state.sessions.length > 0) {
          const sIdx = Math.min(state.sessions.length - 1, Math.max(0, saved.activeSessIdx || 0));
          state.activeSessionId = state.sessions[sIdx]!.id;
        }
      }

      if (state.sessions.length === 0) {
        const sid = 'sess-' + (sSeq++);
        const wid = 'win-' + (wSeq++);
        const meta = await pty.spawn({ cols: 80, rows: 24, cwd: os.cwd(), sessionId: sid, windowId: wid, title: 'workspace' });
        await syncPane(meta.id);
        state.sessions.push({
          id: sid,
          name: 'workspace',
          windows: [{ id: wid, name: 'workspace', paneIds: [meta.id], activePaneId: meta.id, zoomedPaneId: null }],
          activeWindowId: wid,
        });
        state.activeSessionId = sid;
      }

      state.ready = true;
      saveTopo();
    });

    onBeforeUnmount(() => {
      saveTopo();
      while (stops.length) stops.pop()!();
    });

    return () => h(View, { class: 'col p-8 gap-4' },
      state.sessions.map(s => {
        const paneTotal = s.windows.reduce((n, w) => n + w.paneIds.length, 0);
        const hasZoom = s.windows.some(w => w.zoomedPaneId !== null);
        return h(Text, { key: s.id }, () =>
          s.name + ' · ' + s.windows.length + ' 页 · ' + paneTotal + ' 窗' + (hasZoom ? ' · ZOOM' : ''),
        );
      }),
    );
  },
});
createApp(App).mount();
`,
  );
  await bundleApp({ dir: ROOT, name: 'rex-3tier-fixture', entry: topoSrc }, topoBundle);

  const env = {
    KUAW_NEX_HOME: nexHome,
    KUAW_DATA_DIR: dataDir,
    KUAW_KEYCHAIN_DIR: kcDir,
  };

  // --- 第一次启动：通过外部 bin/rex CLI 构建多会话 + 多窗口标签 + 分屏 + 阻塞角标联动 ---
  const h1 = launch(hlAsan, ['--size', '1280x820', topoBundle], env);
  await h1.cmd('start');
  const rexBin = join(nexHome, 'bin/rex');
  const metaPath = join(nexHome, 'server.json');
  for (let i = 0; i < 60 && !existsSync(metaPath); i++) {
    await h1.cmd('wait 40');
  }
  let bootUi = await h1.text();
  for (let i = 0; i < 30 && !bootUi.some(s => s.includes('workspace')); i++) {
    await h1.cmd('wait 40');
    bootUi = await h1.text();
  }

  const runRex = args => spawnSync(rexBin, args, { env: { ...process.env, ...env }, encoding: 'utf8', timeout: 10000 });

  const wNew = runRex(['window', 'new', '--name', 'logs']);
  const logsPane1 = Number((wNew.stdout || '').trim());
  await h1.cmd('wait 80');

  const spRight = runRex(['split', 'right', '--pane', String(logsPane1), '--label', 'worker']);
  const logsPane2 = Number((spRight.stdout || '').trim());
  await h1.cmd('wait 80');

  runRex(['zoom', '--on', '--pane', String(logsPane2)]);
  await h1.cmd('wait 60');
  const spBg = runRex(['split', 'below', '--no-focus', '--pane', String(logsPane1), '--label', 'bg-watcher']);
  const logsPane3 = Number((spBg.stdout || '').trim());
  await h1.cmd('wait 80');

  const sNew = runRex(['session', 'new', '--name', 'backend']);
  const backendPane = Number((sNew.stdout || '').trim());
  await h1.cmd('wait 80');

  runRex(['agent', '--pane', String(logsPane2), '--name', 'claude', '--state', 'blocked', '--kind', 'permission', '--msg', 'Approve deploy']);
  let appInfo1 = await h1.cmd('appinfo');
  for (let i = 0; i < 30 && appInfo1.badge !== '1'; i++) {
    await h1.cmd('wait 40');
    appInfo1 = await h1.cmd('appinfo');
  }
  const ui1 = await h1.text();
  const lsQuiet = runRex(['ls', '-q']);
  const paneCount1 = (lsQuiet.stdout || '').trim().split(/\s+/).filter(Boolean).length;
  const dump1 = await h1.cmd('dump');
  await h1.quit();

  check('三级 Session->Window->Block 拓扑与 rex CLI 联调：session new / window new / split --no-focus (保留 ZOOM) / ls -q 及后台 blocked 自动同步 Dock 未读角标与音效',
    logsPane1 > 0 && logsPane2 > logsPane1 && logsPane3 > logsPane2 && backendPane > logsPane3 &&
    paneCount1 === 5 &&
    appInfo1.badge === '1' && appInfo1.attentions >= 1 && appInfo1.sounds >= 1 &&
    ui1.some(s => s.includes('backend · 1 页 · 1 窗')) &&
    ui1.some(s => s.includes('workspace · 2 页 · 4 窗 · ZOOM')) &&
    dump1.rejects === 0 && h1.err === '',
    { logsPane1, logsPane2, logsPane3, backendPane, paneCount1, appInfo1, uiSample: ui1, err: h1.err });

  // --- 第二次启动（相同 KUAW_DATA_DIR）：验证重启后自动恢复全部 2 个会话、窗口标签与 5 个分屏窗格 ---
  const h2 = launch(hlAsan, ['--size', '1280x820', topoBundle], env);
  await h2.cmd('start');
  let ui2 = [];
  for (let i = 0; i < 50; i++) {
    await h2.cmd('wait 50');
    ui2 = await h2.text();
    if (existsSync(metaPath) && ui2.some(s => s.includes('backend · 1 页 · 1 窗')) && ui2.some(s => s.includes('workspace · 2 页 · 4 窗'))) {
      break;
    }
  }

  const lsRestored = runRex(['ls', '-q']);
  const restoredPanes = (lsRestored.stdout || '').trim().split(/\s+/).filter(Boolean).length;
  const dump2 = await h2.cmd('dump');
  await h2.quit();

  check('会话与分屏拓扑持久化恢复：重启后完整还原 workspace (2 页 · 4 窗) 与 backend 会话树（0 帧拒收 0 泄漏）',
    restoredPanes === 5 &&
    ui2.some(s => s.includes('workspace · 2 页 · 4 窗')) &&
    ui2.some(s => s.includes('backend · 1 页 · 1 窗')) &&
    dump2.rejects === 0 && h2.err === '',
    { restoredPanes, uiSample: ui2, rejects: dump2.rejects, err: h2.err });
}

// ============================================================================
// 5. macOS AppKit 实机隐藏窗口原生红绿灯零偏移与垂直居中回归门禁（ASan + UBSan）
// ============================================================================
if (process.platform === 'darwin') {
  const tlSrc = join(W, 'mac-tl-align.ts');
  const tlBundle = join(W, 'mac-tl-align.mjs');
  writeFileSync(
    tlSrc,
    `import { defineComponent, h } from 'vue';
import { createApp, Text, View } from '@kuaw/vue';
import { WindowTitlebar } from '@kuaw/ui';

const App = defineComponent({
  setup() {
    return () => h(View, { class: 'col grow bg-surface' }, [
      h(WindowTitlebar, { titlebarStyle: 'hiddenInset', height: 42, trafficLightX: 14, bordered: false }, {
        left: () => h(View, { class: 'row items-center h-28 px-8 rounded-7 bg-panel' }, [
          h(Text, { class: 'text-12' }, () => 'TLAnchor'),
        ]),
      }),
    ]);
  },
});

createApp(App).mount();
`,
  );
  await bundleApp({ dir: ROOT, name: 'm24-mac-tl', entry: tlSrc }, tlBundle);

  const macAsan = join(BUILD_DIR, 'bin', `m24-mac-asan-${process.pid}`);
  await buildNative({
    target: 'macos',
    kind: 'app',
    test: true,
    sanitize: true,
    bundle: tlBundle,
    out: macAsan,
  });

  const hm = launch(macAsan, ['--size', '880x420'], { ...process.env, KUAW_HIDDEN: '1' });
  await hm.cmd('start');
  await hm.cmd('wait 140');
  const tl = await hm.cmd('tlinfo');
  const ax = await hm.cmd('axtree');
  const anchor = (ax.items ?? []).find(x => x.label === 'TLAnchor' || x.value === 'TLAnchor');
  const anchorCenterY = anchor ? anchor.y + anchor.h * 0.5 : -1;
  const dumpTl = await hm.cmd('dump');
  await hm.quit();
  rmSync(macAsan, { force: true });

  check(
    'macOS AppKit 原生红绿灯零 contentInsets 偏移与 42pt 顶栏像素级水平居中对齐（无假 NSToolbar、centerY=21±0.5pt、顶栏点击透传）',
    Boolean(tl?.ok) &&
      tl.titlebar === 1 &&
      !tl.hasToolbar &&
      tl.insetTop === 0 &&
      tl.clipOriginY === 0 &&
      tl.originX === 0 &&
      tl.originY === 0 &&
      tl.hidden === false &&
      Math.abs(tl.closeX - 14) <= 0.5 &&
      tl.zoomMaxX <= 76 &&
      Math.abs(tl.centerY - 21) <= 0.5 &&
      anchor !== undefined &&
      anchor.x >= 80 &&
      Math.abs(anchorCenterY - tl.centerY) <= 0.5 &&
      tl.hitClose === true &&
      tl.hitPassThrough === true &&
      dumpTl.rejects === 0 &&
      hm.err === '',
    { tl, anchor, anchorCenterY, rejects: dumpTl.rejects, err: hm.err },
  );
}

rmSync(W, { recursive: true, force: true });
rmSync(hlAsan, { force: true });
finish();
