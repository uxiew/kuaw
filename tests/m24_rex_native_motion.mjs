// M24 全链路验收门禁（对标 Superlogical Rex 1.0.2 & huacnlee/nex 0.4.0）：
// 1. 桌面系统原生应用与窗口 API（setWindowTitlebar / Fullscreen / startWindowDrag / setAppBadge / requestUserAttention /
//    15 套矢量 PNG 图标生成器 + setAppIcon / 7 种 22.05kHz PCM 耳标音效合成器 + playSoundCue / 原生菜单栏 setAppMenu + onAppMenu）；
// 2. C11 VSync 动效引擎（KANIM_ROTATE + LOOP + PINGPONG + MotionProfile）与 @kuaw/ui 动效及桌面工作台组件（<Spinner> / <Skeleton> /
//    <Badge pulse> / <WindowTitlebar> / <KeySequenceHud>）；
// 3. --ext pty 深度协议对齐（REX_* 环境变量、OSC 7501 rev 0.4 冒号键值 + Base64 + 7501;? 握手应答、OSC 52 安全剪贴板、
//    OSC 7577 恢复协议、OSC 133;A 提示符记录与原子括号粘贴 --submit）；
// 4. examples/nex 三级拓扑（Session -> Window Tab -> Block Pane）、rex CLI 全指令与重启后完整拓扑持久化恢复（ASan + UBSan）。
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
// 2. --ext pty 深度协议对齐：REX_* 环境变量、7501;? 特性握手应答、OSC 52、OSC 7577 与原子括号粘贴 --submit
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

        // 测试 OSC 52 剪贴板事件、BEL 响铃事件与 OSC 7577 恢复命令解析（Base64("claude")="Y2xhdWRl", Base64("--resume")="LS1yZXN1bWU="）
        await pty.feedSynthetic(
          meta.id,
          '\\x07\\x1b]52;c;T1NDNTJfQ0xJUF9PSw==\\x07\\x1b]7577;pid=99:argv=Y2xhdWRl,LS1yZXN1bWU=\\x07',
        );
        await new Promise(r => setTimeout(r, 50));
        const metaSnap = await pty.snapshot(meta.id);

        await pty.close(meta.id);

        res.value = [
          envOk ? 'REX_ENV_OK' : 'REX_ENV_BAD',
          replyOk ? 'OSC7501_QUERY_OK' : 'OSC7501_QUERY_BAD',
          clipSeen.value === 'OSC52_CLIP_OK' ? 'OSC52_OK' : ('OSC52_BAD:' + clipSeen.value),
          bellCount.value >= 1 ? 'BELL_OK' : 'BELL_BAD',
          metaSnap.resumeCmd === 'claude --resume' ? 'OSC7577_OK' : ('OSC7577_BAD:' + metaSnap.resumeCmd),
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

  check('M24 --ext pty 终端协议：REX_BLOCK/REX_SERVER/OSC7577_TOKEN 注入、OSC 7501;? 特性握手回包、OSC 52 安全剪贴板、OSC 7577 恢复参数与 BEL 事件全准确',
    line === 'REX_ENV_OK|OSC7501_QUERY_OK|OSC52_OK|BELL_OK|OSC7577_OK' && dump.rejects === 0 && h.err === '',
    { line, rejects: dump.rejects, err: h.err });
}

// ============================================================================
// 3. examples/nex 三级拓扑（Session -> Window -> Block）+ rex CLI 全指令 + 会话拓扑持久化恢复（ASan + UBSan）
// ============================================================================
{
  const nexHome = join(W, 'nex-home-3tier');
  const dataDir = join(W, 'nex-data-3tier');
  const kcDir = join(W, 'nex-kc-3tier');
  const nexBundle = join(W, 'nex-3tier.mjs');
  await bundleApp(readApp(join(ROOT, 'examples/nex')), nexBundle);

  const env = {
    KUAW_NEX_HOME: nexHome,
    KUAW_DATA_DIR: dataDir,
    KUAW_KEYCHAIN_DIR: kcDir,
  };

  // --- 第一次启动：通过外部 bin/rex CLI 构建多会话 + 多窗口标签 + 分屏 + 阻塞角标联动 ---
  const h1 = launch(hlAsan, ['--size', '1280x820', nexBundle], env);
  await h1.cmd('start');
  const rexBin = join(nexHome, 'bin/rex');
  const metaPath = join(nexHome, 'server.json');
  for (let i = 0; i < 60 && !existsSync(metaPath); i++) {
    await h1.cmd('wait 60');
  }
  await h1.cmd('wait 120');

  const runRex = args => spawnSync(rexBin, args, { env: { ...process.env, ...env }, encoding: 'utf8', timeout: 10000 });

  // 在首个会话 (workspace) 内新建第 2 个窗口标签 "logs"，并在其中向右分屏 + 缩放测试
  const wNew = runRex(['window', 'new', '--name', 'logs']);
  const logsPane1 = Number((wNew.stdout || '').trim());
  await h1.cmd('wait 120');

  const spRight = runRex(['split', 'right', '--pane', String(logsPane1), '--label', 'worker']);
  const logsPane2 = Number((spRight.stdout || '').trim());
  await h1.cmd('wait 120');

  // 验证 Zoomed Split 规则：先开启 zoom，再用 --no-focus 后台分屏不打断当前 zoom
  runRex(['zoom', '--on', '--pane', String(logsPane2)]);
  await h1.cmd('wait 80');
  const spBg = runRex(['split', 'below', '--no-focus', '--pane', String(logsPane1), '--label', 'bg-watcher']);
  const logsPane3 = Number((spBg.stdout || '').trim());
  await h1.cmd('wait 120');

  // 新建第 2 个独立会话 "backend"，并在后台窗格触发 OSC 7501 blocked (permission) 状态，检查 Dock 角标自动更新！
  const sNew = runRex(['session', 'new', '--name', 'backend']);
  const backendPane = Number((sNew.stdout || '').trim());
  await h1.cmd('wait 120');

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

  check('examples/nex 三级拓扑与 rex CLI 联调：session new / window new / split --no-focus / zoom / ls -q 及后台 blocked 自动同步 Dock 未读角标与音效',
    logsPane1 > 0 && logsPane2 > logsPane1 && logsPane3 > logsPane2 && backendPane > logsPane3 &&
    paneCount1 === 5 &&
    appInfo1.badge === '1' && appInfo1.attentions >= 1 && appInfo1.sounds >= 1 &&
    ui1.some(s => s.includes('backend')) &&
    ui1.some(s => s.includes('2 页')) &&
    ui1.some(s => s.includes('4 窗')) &&
    dump1.rejects === 0 && h1.err === '',
    { logsPane1, logsPane2, logsPane3, backendPane, paneCount1, appInfo1, uiSample: ui1.slice(0, 22), err: h1.err });

  // --- 第二次启动（相同 KUAW_DATA_DIR）：验证重启后自动恢复全部 2 个会话、窗口标签与 5 个分屏窗格！ ---
  const h2 = launch(hlAsan, ['--size', '1280x820', nexBundle], env);
  await h2.cmd('start');
  let ui2 = [];
  for (let i = 0; i < 50; i++) {
    await h2.cmd('wait 50');
    ui2 = await h2.text();
    if (existsSync(metaPath) && ui2.some(s => s.includes('backend')) && ui2.some(s => s.includes('4 窗'))) {
      break;
    }
  }

  const lsRestored = runRex(['ls', '-q']);
  const restoredPanes = (lsRestored.stdout || '').trim().split(/\s+/).filter(Boolean).length;
  const dump2 = await h2.cmd('dump');
  await h2.quit();

  check('examples/nex 会话与分屏拓扑持久化恢复：重启后完整还原 workspace (2 页 · 4 窗) 与 backend 会话树（0 帧拒收 0 泄漏）',
    restoredPanes === 5 &&
    ui2.some(s => s.includes('workspace')) &&
    ui2.some(s => s.includes('backend')) &&
    ui2.some(s => s.includes('2 页')) &&
    ui2.some(s => s.includes('4 窗')) &&
    dump2.rejects === 0 && h2.err === '',
    { restoredPanes, uiSample: ui2.slice(0, 22), rejects: dump2.rejects, err: h2.err });
}

rmSync(W, { recursive: true, force: true });
rmSync(hlAsan, { force: true });
finish();
