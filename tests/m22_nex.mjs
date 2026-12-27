// M23 全链路验收门禁（--ext pty 纯 C11 终端引擎 + kex 多智能体 CLI + examples/nex 原生终端工作台）：
// 1. C11 VT100/xterm + UTF-8/中日韩双宽折行 + 16/256/24-bit 真彩 RLE 快照 + ?1049h/l 主备屏切换 + OSC 0/7/9;4/7501 状态机（ASan+UBSan）；
// 2. 127.0.0.1 Bearer Token 认证控制服务（server.json 0600 权限 + 未授权 401 拒收）与真实 bin/kex (rex) CLI
//    （whoami / ls / run --split / send --submit / wait / capture --trim / agent / close）跨进程联调；
// 3. examples/nex 旗舰工作台端到端实战（会话/分屏、kex 外部动态挂载分屏、命令面板实时主题预览、四合一外部主题无损导入、全文检索）0 拒收 0 泄漏。
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { request as httpRequestNode } from 'node:http';
import { join } from 'node:path';
import { audit, buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp, readApp } from '../packages/cli/src/compiler.ts';
import { BUILD_DIR, check, finish, launch, note, ROOT, TMP } from './lib.mjs';

const W = join(TMP, `m22-nex-${process.pid}`);
rmSync(W, { recursive: true, force: true });
mkdirSync(W, { recursive: true });

const ptyHlAsan = join(BUILD_DIR, 'bin', `m22-pty-hl-asan-${process.pid}`);
await buildNative({
  target: 'macos',
  kind: 'headless',
  sanitize: true,
  exts: ['pty', 'keychain'],
  out: ptyHlAsan,
});

function rawHttpGet(port, path, token) {
  return new Promise((resolve, reject) => {
    const headers = token ? { Authorization: `Bearer ${token}` } : {};
    const req = httpRequestNode({ host: '127.0.0.1', port, path, method: 'GET', headers }, res => {
      let body = '';
      res.on('data', d => (body += d));
      res.on('end', () => resolve({ status: res.statusCode, body }));
    });
    req.on('error', reject);
    req.end();
  });
}

// ============================================================================
// 1. --ext pty VT/OSC 状态机、中日韩双宽、主备屏与环形回滚检索（ASan + UBSan）
// ============================================================================
{
  const nexHome1 = join(W, 'nex-home-1');
  const vtSrc = join(W, 'vt-suite.ts');
  const vtBundle = join(W, 'vt-suite.mjs');
  writeFileSync(
    vtSrc,
    `import { defineComponent, h, onMounted, ref } from 'vue';
import { createApp, pty, RichText, Text, View } from '@kuaw/vue';

const ROOT_CWD = ${JSON.stringify(ROOT)};

const App = defineComponent({
  setup() {
    const status = ref('BOOT');
    const sampleText = ref('');

    onMounted(async () => {
      try {
        const info = pty.info();
        const srv = await pty.ensureServer();
        // 用受控命令启动真实 POSIX PTY，测试真实子进程读写与环境变量注入
        const meta = await pty.spawn({
          cols: 40,
          rows: 6,
          scrollback: 300,
          cwd: ROOT_CWD,
          shell: '/bin/sh',
          cmd: 'echo "ENV:$TERM:$KUAW_NEX_PANE_ID"; cat',
          sessionId: 'vt-test',
        });

        // 等待首行真实子进程输出（40 列宽避免首行因 12 列窄宽折成两行）
        let snap = await pty.snapshot(meta.id);
        for (let i = 0; i < 50 && !snap.lines.some(l => l.text.includes('ENV:xterm-256color:')); i++) {
          await new Promise(r => setTimeout(r, 25));
          snap = await pty.snapshot(meta.id);
        }
        const envOk = snap.lines.some(l => l.text.includes('ENV:xterm-256color:' + meta.id));
        await pty.resize(meta.id, 12, 6);

        // 注入真彩 SGR、中日韩双宽右边界自动折行（12 列宽：11 列 ASCII + 1 个双宽汉字"中"必须折到下一行，绝不残留半格）与 Emoji
        await pty.feedSynthetic(
          meta.id,
          '\\r\\n\\x1b[2J\\x1b[H' +
          '12345678901\\x1b[1;38;2;56;189;248;48;5;236m中文🚀\\x1b[0m',
        );
        const cjkSnap = await pty.snapshot(meta.id);
        const row0 = cjkSnap.lines[0]?.text ?? '';
        const row1 = cjkSnap.lines[1]?.text ?? '';
        const span1 = cjkSnap.lines[1]?.spans?.[0];
        sampleText.value = row1;

        // 测试 ?1049h 进入备用屏（如 vim / htop / claude 全屏 TUI）再 ?1049l 退出恢复主屏
        await pty.feedSynthetic(meta.id, '\\x1b[?1049h\\x1b[HALT_TUI_VIEW');
        const altSnap = await pty.snapshot(meta.id);
        const inAltOk = altSnap.altScreen === true && (altSnap.lines[0]?.text ?? '').startsWith('ALT_TUI_VIEW');
        await pty.feedSynthetic(meta.id, '\\x1b[?1049l');
        const backSnap = await pty.snapshot(meta.id);
        const leaveAltOk = backSnap.altScreen === false && (backSnap.lines[1]?.text ?? '').startsWith('中文🚀');

        // 测试 OSC 0 标题、OSC 7 CWD URL 解码 + Git 分支自动探测、OSC 9;4 进度与 OSC 7501 编程智能体状态流转
        await pty.feedSynthetic(
          meta.id,
          '\\x1b]0;Claude Session\\x07' +
          '\\x1b]7;file://localhost' + ROOT_CWD.replace(/ /g, '%20') + '\\x07' +
          '\\x1b]9;4;1;68\\x07' +
          '\\x1b]7501;state=attention;agent=claude;msg=Approve bash patch\\x07',
        );
        const oscSnap = await pty.snapshot(meta.id);
        const oscOk =
          oscSnap.title === 'Claude Session' &&
          oscSnap.gitBranch.length > 0 &&
          oscSnap.progressState === 1 &&
          oscSnap.progressPct === 68 &&
          oscSnap.agentName === 'claude' &&
          oscSnap.agentState === 'attention' &&
          oscSnap.agentSummary === 'Approve bash patch' &&
          oscSnap.unreadAlerts >= 1;

        await pty.clearAlerts(meta.id);
        const clearedSnap = await pty.snapshot(meta.id);

        // 灌入 60 行输出测试环形 Scrollback 与全文检索定位
        let bulk = '';
        for (let i = 0; i < 60; i++) bulk += '\\r\\nMK_' + i + '_END';
        await pty.feedSynthetic(meta.id, bulk);
        const searchRes = await pty.search(meta.id, 'MK_12_END');
        const capTail = await pty.capture(meta.id, { lines: 3, scrollback: true, trim: true });

        await pty.close(meta.id);

        status.value = [
          info.backend === 'posix-pty' && srv.port > 0 ? 'SRV_OK' : 'SRV_BAD',
          envOk ? 'ENV_OK' : 'ENV_BAD',
          row0.trimEnd() === '12345678901' && row1.startsWith('中文🚀') ? 'CJK_WRAP_OK' : ('CJK_BAD:' + row0 + '/' + row1),
          span1 && span1[2] === '#38bdf8' && (span1[4] & 1) === 1 ? 'TRUECOLOR_RLE_OK' : 'RLE_BAD',
          inAltOk && leaveAltOk ? 'ALT_1049_OK' : 'ALT_BAD',
          oscOk && clearedSnap.unreadAlerts === 0 && clearedSnap.agentState === 'idle' ? 'OSC_7501_OK' : 'OSC_BAD',
          searchRes.count === 1 && (searchRes.matches[0]?.scrollOffset ?? 0) > 0 && capTail.includes('MK_59_END') ? 'SCROLL_SEARCH_OK' : 'SEARCH_BAD',
        ].join('|');
      } catch (e: any) {
        status.value = 'VT_ERR:' + (e?.message ?? String(e));
      }
    });

    return () => h(View, { class: 'col p-8 gap-4' }, [
      h(Text, null, () => status.value),
      h(RichText, { class: 'mono text-13', text: sampleText.value }),
    ]);
  },
});
createApp(App).mount();
`,
  );
  await bundleApp({ dir: ROOT, name: 'vt-suite', entry: vtSrc }, vtBundle);

  const h = launch(ptyHlAsan, [vtBundle], { KUAW_NEX_HOME: nexHome1, KUAW_KEYCHAIN_DIR: join(W, 'kc1') });
  await h.cmd('start');
  let line = '';
  for (let i = 0; i < 60; i++) {
    await h.cmd('wait 60');
    const all = await h.text();
    line = all.find(s => s.startsWith('SRV_') || s.startsWith('VT_ERR:')) ?? '';
    if (line) break;
  }
  const d = await h.cmd('dump');
  await h.quit();

  check('M23 --ext pty 引擎（ASan + UBSan）：真实 PTY 子进程、中日韩双宽折行、24-bit 真彩 RLE、?1049h/l 主备屏、OSC 7/9;4/7501 与历史回滚检索全通过',
    line === 'SRV_OK|ENV_OK|CJK_WRAP_OK|TRUECOLOR_RLE_OK|ALT_1049_OK|OSC_7501_OK|SCROLL_SEARCH_OK' &&
    d.rejects === 0 && h.err === '',
    { line, rejects: d.rejects, err: h.err });
}

// ============================================================================
// 2. examples/nex 旗舰工作台 + bin/kex (rex) 多智能体 CLI 实时分屏联调 + 四合一主题工坊（ASan + UBSan）
// ============================================================================
{
  const nexHome2 = join(W, 'nex-home-2');
  const kcDir2 = join(W, 'kc-nex-2');
  const dataDir2 = join(W, 'data-nex-2');
  const nexApp = readApp(join(ROOT, 'examples/nex'));
  const nexBundle = join(W, 'nex-app.mjs');
  await bundleApp(nexApp, nexBundle);

  const h = launch(ptyHlAsan, ['--size', '1280x820', nexBundle], {
    KUAW_NEX_HOME: nexHome2,
    KUAW_KEYCHAIN_DIR: kcDir2,
    KUAW_DATA_DIR: dataDir2,
  });
  await h.cmd('start');

  // 等待工作台首屏会话与本地回环控制面 server.json 就绪
  const metaPath = join(nexHome2, 'server.json');
  const kexBin = join(nexHome2, 'bin/kex');
  const rexBin = join(nexHome2, 'bin/rex');
  for (let i = 0; i < 60 && !existsSync(metaPath); i++) {
    await h.cmd('wait 60');
  }
  await h.cmd('wait 120');

  const metaExists = existsSync(metaPath) && existsSync(kexBin) && existsSync(rexBin);
  const metaMode = metaExists ? (statSync(metaPath).mode & 0o777) : 0;
  const metaJson = metaExists ? JSON.parse(readFileSync(metaPath, 'utf8')) : { port: 0, token: '' };

  // 校验安全边界：无 Token 与错误 Token 均返回 401 Unauthorized
  const unauth1 = await rawHttpGet(metaJson.port, '/v1/ls', '');
  const unauth2 = await rawHttpGet(metaJson.port, '/v1/ls', '0'.repeat(64));
  check('kex 本地回环控制服务安全边界：server.json 严格 0600 权限，无令牌与伪造令牌请求一律 401 拒收',
    metaExists && metaMode === 0o600 && unauth1.status === 401 && unauth2.status === 401,
    { metaExists, metaMode: metaMode.toString(8), unauth1, unauth2 });

  // 通过真实外部子进程调用 bin/kex 与 bin/rex CLI 操纵正在运行的 examples/nex 工作台！
  const kexEnv = { ...process.env, KUAW_NEX_HOME: nexHome2 };
  const runKex = (binPath, args) =>
    spawnSync(binPath, args, { env: kexEnv, encoding: 'utf8', timeout: 10000 });

  const who = runKex(kexBin, ['whoami']);
  const whoObj = JSON.parse(who.stdout || '{}');

  // 使用 kex run --split right 在当前工作台动态分屏启动一个新终端窗格！
  const spawned = runKex(kexBin, ['run', '--split', 'right', '--title', 'AgentWorker']);
  const newPaneId = Number((spawned.stdout || '').trim());
  await h.cmd('wait 140');

  // 使用 rex (兼容别名) 向新分屏发送命令并回车提交，再用 kex wait 等待输出模式命中，再用 kex capture --trim 抓取输出
  const sent = runKex(rexBin, ['send', '--pane', String(newPaneId), '--submit', 'echo KEX_MULTI_AGENT_READY_42']);
  const waited = runKex(kexBin, ['wait', '--pane', String(newPaneId), '--pattern', 'KEX_MULTI_AGENT_READY_42', '--timeout', '6000']);
  const waitedObj = JSON.parse(waited.stdout || '{}');
  const captured = runKex(kexBin, ['capture', '--pane', String(newPaneId), '--trim', '--scrollback']);

  // 使用 kex agent 上报智能体 attention 状态，检验 examples/nex 界面实时出现未读活动角标与会话提醒！
  const agRes = runKex(kexBin, ['agent', '--pane', String(newPaneId), '--name', 'claude', '--state', 'attention', '--msg', 'Patch ready for review']);
  await h.cmd('wait 140');
  const uiTextsAfterKex = await h.text();

  const lsRes = runKex(kexBin, ['ls']);
  const lsObj = JSON.parse(lsRes.stdout || '{}');

  check('bin/kex 与 bin/rex 多智能体 CLI 全指令联调：whoami / run --split / send --submit / wait / capture --trim / agent / ls 与工作台 UI 实时同步',
    who.status === 0 && whoObj.ok === true &&
    newPaneId > whoObj.id &&
    sent.status === 0 &&
    waitedObj.ok === true && waitedObj.matched === true && waitedObj.reason === 'pattern' &&
    captured.stdout.includes('KEX_MULTI_AGENT_READY_42') &&
    agRes.status === 0 &&
    lsObj.panes?.length === 2 &&
    uiTextsAfterKex.some(s => s.includes('2 窗')) &&
    uiTextsAfterKex.some(s => s.includes('claude · attention')),
    {
      who: who.stdout,
      newPaneId,
      waited: waited.stdout,
      captured: captured.stdout.slice(-300),
      lsCount: lsObj.panes?.length,
      uiSample: uiTextsAfterKex.slice(0, 20),
    });

  // 使用 kex close 关闭外部创建的分屏，验证工作台自动收拢回 1 窗
  const closed = runKex(kexBin, ['close', '--pane', String(newPaneId)]);
  await h.cmd('wait 120');
  const uiAfterClose = await h.text();
  check('kex close 关闭分屏后 examples/nex 分屏树自动剪枝回收回单窗格',
    closed.status === 0 && uiAfterClose.some(s => s.includes('1 窗')),
    { closed: closed.stdout, uiSample: uiAfterClose.slice(0, 16) });

  // 验证工作台 UI 交互：打开命令面板切换主题 + 打开设置导入 Ghostty 外部主题 + Mod+F 查找栏
  await h.cmd('click 命令');
  await h.cmd('wait 60');
  await h.cmd('click Theme: Tokyo Night');
  await h.cmd('wait 60');
  const afterTheme = await h.text();

  // 测试四合一外部主题解析器（Ghostty / iTerm2 .itermcolors / Nex JSON / Windows Terminal JSON）
  const themeModOut = join(W, 'themes-lib.mjs');
  const { aliasPlugin, baseOptions, esbuild } = await import('../packages/cli/src/compiler.ts');
  await (await esbuild()).build({
    ...baseOptions(false),
    outfile: themeModOut,
    absWorkingDir: ROOT,
    entryPoints: [join(ROOT, 'examples/nex/src/themes.ts')],
    plugins: [aliasPlugin()],
  });
  globalThis.kuaw ??= { submit() {}, readFile: () => null, writeFile: () => false, fileExists: () => false, mkdir: () => false, removeFile: () => false, dataDir: () => '' };
  const { parseExternalTheme } = await import(themeModOut);
  const tGhostty = parseExternalTheme('background = #10141c\nforeground = #dce4f2\npalette = 0=#181e29\npalette = 4=#58a6ff\n', 'Ghostty Test');
  const tIterm = parseExternalTheme(
    `<?xml version="1.0" encoding="UTF-8"?><plist version="1.0"><dict>
      <key>Background Color</key><dict><key>Red Component</key><real>0.1</real><key>Green Component</key><real>0.12</real><key>Blue Component</key><real>0.16</real></dict>
      <key>Foreground Color</key><dict><key>Red Component</key><real>0.9</real><key>Green Component</key><real>0.92</real><key>Blue Component</key><real>0.95</real></dict>
      <key>Ansi 1 Color</key><dict><key>Red Component</key><real>1.0</real><key>Green Component</key><real>0.25</real><key>Blue Component</key><real>0.3</real></dict>
    </dict></plist>`,
    'iTerm Imported',
  );
  const tNexJson = parseExternalTheme(JSON.stringify({ name: 'Nex Super', colors: { background: '#0e1117', foreground: '#e6edf3', primary: '#2f81f7' } }));
  const tWtJson = parseExternalTheme(JSON.stringify({ name: 'WT OneHalf', background: '#282c34', foreground: '#dcdfe4', red: '#e06c75', blue: '#61afef' }));

  check('examples/nex 命令面板主题热切与四合一主题导入器（Ghostty / .itermcolors / Nex JSON / Windows Terminal JSON）全部精准解析',
    afterTheme.some(s => s.includes('Tokyo Night')) &&
    tGhostty.background === '#10141c' && tGhostty.ansi[4] === '#58a6ff' &&
    tIterm.dark === true && tIterm.ansi[1] === '#ff404d' &&
    tNexJson.name === 'Nex Super' && tNexJson.accent === '#2f81f7' &&
    tWtJson.ansi[1] === '#e06c75' && tWtJson.ansi[4] === '#61afef',
    { afterTheme: afterTheme.slice(-6), tGhostty, tIterm, tNexJson, tWtJson });

  const dumpFinal = await h.cmd('dump');
  const serverGoneBeforeQuit = existsSync(metaPath);
  await h.quit();
  const serverCleanedAfterQuit = !existsSync(metaPath);

  check('examples/nex 全程运行（ASan + UBSan）：0 帧拒收、0 运行时错误，退出时自动清理 server.json 会话令牌文件',
    dumpFinal.rejects === 0 && h.err === '' && serverGoneBeforeQuit && serverCleanedAfterQuit,
    { rejects: dumpFinal.rejects, err: h.err, serverCleanedAfterQuit });
}

// ============================================================================
// 3. examples/nex 单文件原生二进制审计（macOS Mach-O）
// ============================================================================
{
  const cli = join(ROOT, 'packages/cli/bin/kuaw.mjs');
  const outMac = join(W, 'kuaw-nex-mac');
  const bMac = spawnSync(process.execPath, [cli, 'build', 'examples/nex', '--target', 'macos', '--out', outMac], {
    cwd: ROOT,
    encoding: 'utf8',
  });
  const aMac = existsSync(outMac) ? audit(outMac) : null;
  if (aMac) {
    note(`kuaw-nex 单文件原生二进制（含 --ext pty,keychain + @kuaw/ui）：macOS arm64 ${(aMac.bytes / 1048576).toFixed(2)} MB（${aMac.bytes} B），系统依赖 ${aMac.libs.length} 个`);
  }
  check('kuaw build examples/nex 产出单文件原生可执行程序：< 1.50 MB、0 非系统库依赖、0 本机家目录路径泄漏',
    bMac.status === 0 && !!aMac && aMac.bytes < 1.5 * 1048576 && aMac.bad.length === 0 && !aMac.leak,
    { status: bMac.status, aMac, out: `${bMac.stdout}${bMac.stderr}`.slice(-500) });
}

rmSync(W, { recursive: true, force: true });
rmSync(ptyHlAsan, { force: true });
finish();
