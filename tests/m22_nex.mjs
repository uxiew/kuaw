// M23 全链路验收门禁（--ext pty 纯 C11 终端引擎 + kex/rex 多智能体 CLI + 轻量示例 examples/pty-mini & examples/hello）：
// 1. C11 VT100/xterm + UTF-8/中日韩双宽折行 + 16/256/24-bit 真彩 RLE 快照 + ?1049h/l 主备屏切换 + OSC 0/7/9;4/7501 状态机（ASan+UBSan）；
// 2. 127.0.0.1 Bearer Token 认证控制服务（server.json 0600 权限 + 未授权 401 拒收）与真实 bin/kex (rex) CLI
//    （whoami / ls / run --split / send --submit / wait / capture --trim / agent / close）驱动 examples/pty-mini 跨进程联调；
// 3. examples/hello 轻量入门示例交互回归，以及 examples/pty-mini (< 2.20 MB，其中终端引擎 libghostty-vt 约 0.8 MB) 与 examples/hello (< 1.20 MB) 单文件原生二进制审计。
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { request as httpRequestNode } from 'node:http';
import { join } from 'node:path';
import { audit, buildNative } from '../native/scripts/build-native.mjs';
import { bundleApp, readApp } from '../packages/cli/src/compiler.ts';
import { BUILD_DIR, check, finish, launch, note, ROOT, TMP } from './lib.mjs';

const W = join(TMP, `m22-pty-${process.pid}`);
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
import { clipboard, createApp, pty, RichText, Text, View } from '@kuaw/vue';

const ROOT_CWD = ${JSON.stringify(ROOT)};

const App = defineComponent({
  setup() {
    const status = ref('BOOT');
    const sampleText = ref('');

    onMounted(async () => {
      try {
        const info = pty.info();
        const srv = await pty.ensureServer();
        const meta = await pty.spawn({
          cols: 40,
          rows: 6,
          scrollback: 300,
          cwd: ROOT_CWD,
          shell: '/bin/sh',
          cmd: 'echo "ENV:$TERM:$KUAW_NEX_PANE_ID"; cat',
          sessionId: 'vt-test',
        });

        let snap = await pty.snapshot(meta.id);
        for (let i = 0; i < 50 && !snap.lines.some(l => l.text.includes('ENV:xterm-256color:')); i++) {
          await new Promise(r => setTimeout(r, 25));
          snap = await pty.snapshot(meta.id);
        }
        const envOk = snap.lines.some(l => l.text.includes('ENV:xterm-256color:' + meta.id));
        await pty.resize(meta.id, 12, 6);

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

        await pty.feedSynthetic(meta.id, '\\x1b[?1049h\\x1b[HALT_TUI_VIEW');
        const altSnap = await pty.snapshot(meta.id);
        const inAltOk = altSnap.altScreen === true && (altSnap.lines[0]?.text ?? '').startsWith('ALT_TUI_VIEW');
        await pty.feedSynthetic(meta.id, '\\x1b[?1049l');
        const backSnap = await pty.snapshot(meta.id);
        const leaveAltOk = backSnap.altScreen === false && (backSnap.lines[1]?.text ?? '').startsWith('中文🚀');

        await pty.feedSynthetic(
          meta.id,
          '\\x1b]0;Claude Session\\x07' +
          '\\x1b]7;file://localhost' + ROOT_CWD.replace(/ /g, '%20') + '\\x07' +
          '\\x1b]9;4;1;68\\x07' +
          '\\x1b]7501;state=blocked:kind=permission:app=claude:msg=QXBwcm92ZSBiYXNoIHBhdGNo\\x07',
        );
        const oscSnap = await pty.snapshot(meta.id);
        const oscOk =
          oscSnap.title === 'Claude Session' &&
          oscSnap.gitBranch.length > 0 &&
          oscSnap.progressState === 1 &&
          oscSnap.progressPct === 68 &&
          oscSnap.agentName === 'claude' &&
          oscSnap.agentState === 'blocked' && oscSnap.agentKind === 'permission' &&
          oscSnap.agentSummary === 'Approve bash patch' &&
          oscSnap.unreadAlerts >= 1;

        await pty.clearAlerts(meta.id);
        const clearedSnap = await pty.snapshot(meta.id);

        let bulk = '';
        for (let i = 0; i < 60; i++) bulk += '\\r\\nMK_' + i + '_END';
        await pty.feedSynthetic(meta.id, bulk);
        const searchRes = await pty.search(meta.id, 'MK_12_END');
        const capTail = await pty.capture(meta.id, { lines: 3, scrollback: true, trim: true });

        // 无损全屏检索 + 粘贴安全审计 + PNG 剪贴板图像零拷贝读写回环
        const find1 = await pty.find(meta.id, 'MK_1', 0);
        const find2 = await pty.find(meta.id, 'MK_1', 1);
        await pty.find(meta.id, '', 0);
        const safeOk = (await pty.isPasteSafe('npm run test')) === true &&
          (await pty.isPasteSafe('rm -rf /\\n')) === false &&
          (await pty.isPasteSafe('evil\\x1b[201~inject')) === false;
        const samplePng = new Uint8Array([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 1, 2, 3, 4]);
        const wrotePng = await pty.writeClipboardImage(samplePng);
        const readPng = await pty.readClipboardImage();
        await clipboard.writeText('plain-after-png');
        const clearedPng = await pty.readClipboardImage();
        const extraOk = find1.count >= 11 && find1.index === 1 && find2.index === 2 &&
          safeOk && wrotePng && !!readPng && readPng.byteLength === samplePng.byteLength &&
          readPng[0] === 0x89 && readPng[11] === 4 && clearedPng === null;

        // huacnlee/nex 反向赋能：Bidi/零宽伪造清洗 + OSC 133 命令执行耗时 + 子进程树监听端口实时发现
        let cmdDoneMs = -1;
        const offCmdDone = pty.on('command_done', ev => {
          if (ev.paneId === meta.id) cmdDoneMs = ev.durationMs;
        });
        await pty.feedSynthetic(
          meta.id,
          '\\x1b]0;Safe\\u202eEvil\\u200bTitle\\u2066!\\x07' +
          '\\x1b]9;Alert\\u202dBody\\ufeff\\x07' +
          '\\x1b]133;C\\x07',
        );
        await new Promise(r => setTimeout(r, 35));
        await pty.feedSynthetic(meta.id, '\\x1b]133;D;0\\x07');
        await new Promise(r => setTimeout(r, 20));
        offCmdDone();
        const nexSnap = await pty.snapshot(meta.id);
        const bidiOk = nexSnap.title === 'SafeEvilTitle!' && nexSnap.lastAlert === 'AlertBody';
        const timingOk = nexSnap.lastCommandMs >= 20 && cmdDoneMs >= 20;

        const portPane = await pty.spawn({
          cols: 40,
          rows: 6,
          cwd: ROOT_CWD,
          shell: '/bin/sh',
          cmd: ${JSON.stringify(`${process.execPath} --input-type=module -e "import net from 'node:net';const s=net.createServer();s.listen(0,'127.0.0.1',()=>{const a=s.address();console.log('LISTEN_OK:'+a.port);setInterval(()=>{},900000);});"`)},
          sessionId: 'port-test',
        });
        let boundPort = 0;
        for (let i = 0; i < 60 && !boundPort; i++) {
          await new Promise(r => setTimeout(r, 30));
          const cap = await pty.capture(portPane.id);
          const m = /LISTEN_OK:(\\d+)/.exec(cap);
          if (m) boundPort = Number(m[1]);
        }
        const detectedPorts = boundPort > 0 ? await pty.ports(portPane.id) : [];
        const portSnap = await pty.snapshot(portPane.id);
        const portsOk = boundPort > 0 && detectedPorts.includes(boundPort) && portSnap.ports.includes(boundPort);
        await pty.close(portPane.id);

        await pty.close(meta.id);

        status.value = [
          info.backend === 'posix-pty' && srv.port > 0 ? 'SRV_OK' : 'SRV_BAD',
          envOk ? 'ENV_OK' : 'ENV_BAD',
          row0.trimEnd() === '12345678901' && row1.startsWith('中文🚀') ? 'CJK_WRAP_OK' : ('CJK_BAD:' + row0 + '/' + row1),
          span1 && span1[2] === '#38bdf8' && (span1[4] & 1) === 1 ? 'TRUECOLOR_RLE_OK' : 'RLE_BAD',
          inAltOk && leaveAltOk ? 'ALT_1049_OK' : 'ALT_BAD',
          oscOk && clearedSnap.unreadAlerts === 0 && clearedSnap.agentState === 'idle' ? 'OSC_7501_OK' : 'OSC_BAD',
          searchRes.count === 1 && (searchRes.matches[0]?.scrollOffset ?? 0) > 0 && capTail.includes('MK_59_END') ? 'SCROLL_SEARCH_OK' : 'SEARCH_BAD',
          extraOk ? 'EXT_UPGRADES_OK' : 'EXT_UPGRADES_BAD',
          bidiOk && timingOk && portsOk ? 'NEX_PARITY_OK' : ('NEX_BAD:' + bidiOk + '/' + timingOk + '/' + portsOk + '/' + nexSnap.title + '/' + nexSnap.lastCommandMs + '/' + boundPort),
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
  for (let i = 0; i < 80; i++) {
    await h.cmd('wait 60');
    const all = await h.text();
    line = all.find(s => s.startsWith('SRV_') || s.startsWith('VT_ERR:')) ?? '';
    if (line) break;
  }
  const d = await h.cmd('dump');
  await h.quit();

  check('M23 --ext pty 引擎（ASan + UBSan）：真实 PTY 子进程、中日韩双宽折行、24-bit 真彩 RLE、?1049h/l 主备屏、OSC 7/9;4/133/7501、Bidi 清洗、监听端口发现与历史回滚检索全通过',
    line === 'SRV_OK|ENV_OK|CJK_WRAP_OK|TRUECOLOR_RLE_OK|ALT_1049_OK|OSC_7501_OK|SCROLL_SEARCH_OK|EXT_UPGRADES_OK|NEX_PARITY_OK' &&
    d.rejects === 0 && h.err === '',
    { line, rejects: d.rejects, err: h.err });
}

// ============================================================================
// 1.5 <Terminal>：真宿主里直接画。按键送到程序、回显画出来；局部重画的结果和整窗重画逐像素一致；显示着的窗格不再惊动 JS
// ============================================================================
{
  const src = join(W, 'term.ts'), js = join(W, 'term.mjs'), bin = join(W, 'term-host');
  writeFileSync(src, `
import { createApp, pty, Terminal, Text, View } from '@kuaw/vue';
import { defineComponent, h, onMounted, shallowRef } from 'vue';
const term = shallowRef();
// 挂载后占住 JS 60 毫秒再聚焦（聚焦会顺带提交，所以不能用 autofocus）：绑定请求走另一个线程，节点要等 JS 空下来才提交。绑定不等节点的话必然扑空，整个终端一片空白。
// Busy 要写在 Terminal 前面：Vue 往已有列表里加节点是从后往前挂载的，写在后面就先跑完了，什么也测不到
const Busy = defineComponent({ setup() { onMounted(() => { const t = Date.now(); while (Date.now() - t < 60); void term.value.focus(); }); return () => null; } });
createApp(defineComponent({ setup() {
  const id = shallowRef(0), out = shallowRef('等待');
  let dirty = 0;
  pty.on('dirty', () => dirty++);
  onMounted(async () => {
    const m = await pty.spawn({ shell: '/bin/sh', cmd: "stty raw -echo; printf '\\\\033[32m中文 ready\\\\033[0m\\\\r\\\\n'; exec cat -v" });
    await new Promise(r => setTimeout(r, 400)); // 刚启动时主线程自己在忙，绑定排不到前面去
    id.value = m.id;
    for (let i = 0; i < 200; i++) {
      await new Promise(r => setTimeout(r, 25));
      const s = await pty.capture(m.id), g = (await pty.list())[0];
      out.value = ['屏幕', s.replaceAll('\\n', '⏎'), g.cols + 'x' + g.rows, 'dirty=' + (g.cols === 80 ? -1 : dirty)].join('|');
    }
  });
  return () => h(View, { class: 'col grow' }, () => [h(Text, null, () => out.value), id.value ? h(Busy) : null, id.value ? h(Terminal, { ref: term, paneId: id.value, fontFamily: 'Menlo, Monaco', padding: 4, class: 'grow' }) : null]);
} })).mount();
`);
  await bundleApp({ dir: ROOT, name: 'term', entry: src }, js);
  await buildNative({ target: 'macos', kind: 'app', test: true, bundle: js, exts: ['pty'], out: bin, window: { title: 'term', width: 900, height: 500 } });
  const h = launch(bin, [], { KUAW_NEX_HOME: join(W, 'nex-home-term') });
  await h.cmd('start');
  const until = async want => {
    let s = '';
    for (let i = 0; i < 60; i++) {
      s = (await h.text()).find(x => x.startsWith('屏幕|')) ?? '';
      if (want.test(s)) return s;
      await new Promise(r => setTimeout(r, 50));
    }
    return s;
  };
  const ready = await until(/ready.*\|\d{3}x\d+/);
  await h.cmd('pixdiff on');
  for (const k of ['ArrowUp', 'Ctrl+c', 'Enter']) await h.cmd(`key ${k}`);
  await h.cmd('mark ni'); // 正在组的词只画在光标处，不能发给程序
  const mark = await h.cmd('pixdiff');
  await h.cmd('type hi');
  const typed = await until(/\^Mhi/);
  const px = await h.cmd('pixdiff');
  await h.quit();
  check('<Terminal> 真宿主：行列数按节点大小定、按键和输入法直达程序、局部重画与整窗重画逐像素一致、刷屏不惊动 JS',
    /中文 ready⏎\^\[\[A\^C\^Mhi\|/.test(typed) && mark.diffOver1 === 0 && /\|1\d\dx2\d\|dirty=[012]$/.test(typed) && px.diffOver1 === 0 && px.canvasOver1 === 0 && h.err === '',
    { ready, typed, mark, px, err: h.err });
}

// ============================================================================
// 2. examples/pty-mini 轻量终端示例 + bin/kex (rex) 多智能体 CLI 跨进程联调（ASan + UBSan）
// ============================================================================
{
  const nexHome2 = join(W, 'nex-home-2');
  const dataDir2 = join(W, 'data-pty-2');
  const ptyApp = readApp(join(ROOT, 'examples/pty-mini'));
  const ptyBundle = join(W, 'pty-mini.mjs');
  await bundleApp(ptyApp, ptyBundle);

  const h = launch(ptyHlAsan, ['--size', '860x540', ptyBundle], {
    KUAW_NEX_HOME: nexHome2,
    KUAW_DATA_DIR: dataDir2,
  });
  await h.cmd('start');

  const metaPath = join(nexHome2, 'server.json');
  const kexBin = join(nexHome2, 'bin/kex');
  const rexBin = join(nexHome2, 'bin/rex');
  for (let i = 0; i < 60 && !existsSync(metaPath); i++) {
    await h.cmd('wait 40');
  }
  let bootTexts = await h.text();
  for (let i = 0; i < 30 && !bootTexts.includes('1 窗'); i++) {
    await h.cmd('wait 40');
    bootTexts = await h.text();
  }

  const metaExists = existsSync(metaPath) && existsSync(kexBin) && existsSync(rexBin);
  const metaMode = metaExists ? (statSync(metaPath).mode & 0o777) : 0;
  const metaJson = metaExists ? JSON.parse(readFileSync(metaPath, 'utf8')) : { port: 0, token: '' };

  const unauth1 = await rawHttpGet(metaJson.port, '/v1/ls', '');
  const unauth2 = await rawHttpGet(metaJson.port, '/v1/ls', '0'.repeat(64));
  check('kex 本地回环控制服务安全边界：server.json 严格 0600 权限，无令牌与伪造令牌请求一律 401 拒收',
    metaExists && metaMode === 0o600 && unauth1.status === 401 && unauth2.status === 401,
    { metaExists, metaMode: metaMode.toString(8), unauth1, unauth2 });

  const kexEnv = { ...process.env, KUAW_NEX_HOME: nexHome2 };
  const runKex = (binPath, args) =>
    spawnSync(binPath, args, { env: kexEnv, encoding: 'utf8', timeout: 10000 });

  const who = runKex(kexBin, ['whoami']);
  const whoObj = JSON.parse(who.stdout || '{}');

  const spawned = runKex(kexBin, ['run', '--split', 'right', '--title', 'AgentWorker']);
  const newPaneId = Number((spawned.stdout || '').trim());

  const sent = runKex(rexBin, ['send', '--pane', String(newPaneId), '--submit', 'echo KEX_MULTI_AGENT_READY_42']);
  const waited = runKex(kexBin, ['wait', '--pane', String(newPaneId), '--pattern', 'KEX_MULTI_AGENT_READY_42', '--timeout', '6000']);
  const waitedObj = JSON.parse(waited.stdout || '{}');
  // 说明里写的是 --timeout-ms、--idle-ms；曾经只认 --timeout，剩下的全当成要等的文字，白等到超时
  const asDoc = runKex(kexBin, ['wait', '--pane', String(newPaneId), '--pattern', 'KEX_MULTI_AGENT_READY_42', '--idle-ms', '50', '--timeout-ms', '3000']), typo = runKex(kexBin, ['wait', '--pane', String(newPaneId), '--patern', 'x']);
  check('kex wait：说明里写的参数都认；写错的当场报错', JSON.parse(asDoc.stdout || '{}').matched === true && typo.status === 2 && typo.stderr.includes('--patern'), [asDoc.stdout, asDoc.stderr, typo.status, typo.stderr]);
  const captured = runKex(kexBin, ['capture', '--pane', String(newPaneId), '--trim', '--scrollback']);

  const agRes = runKex(kexBin, ['agent', '--pane', String(newPaneId), '--name', 'claude', '--state', 'attention', '--msg', 'Patch ready for review']);
  let uiTextsAfterKex = await h.text();
  for (let i = 0; i < 30 && !uiTextsAfterKex.some(s => s.includes('claude · attention')); i++) {
    await h.cmd('wait 40');
    uiTextsAfterKex = await h.text();
  }

  const lsRes = runKex(kexBin, ['ls']);
  const lsObj = JSON.parse(lsRes.stdout || '{}');
  const portsRes = runKex(kexBin, ['ports', '--pane', String(newPaneId)]);
  const portsObj = JSON.parse(portsRes.stdout || '{}');
  const skillRes = runKex(kexBin, ['skill']);

  check('bin/kex 与 bin/rex 多智能体 CLI 全指令联调：whoami / run --split / send --submit / wait / capture --trim / agent / ports / ls 与 examples/pty-mini 实时同步',
    who.status === 0 && whoObj.ok === true &&
    newPaneId > whoObj.id &&
    sent.status === 0 &&
    waitedObj.ok === true && waitedObj.matched === true && waitedObj.reason === 'pattern' &&
    captured.stdout.includes('KEX_MULTI_AGENT_READY_42') &&
    agRes.status === 0 &&
    lsObj.panes?.length === 2 &&
    portsRes.status === 0 && portsObj.ok === true && Array.isArray(portsObj.ports) &&
    skillRes.status === 0 && skillRes.stdout.includes('name: kex-terminal-orchestration') && skillRes.stdout.includes('kex ports') &&
    uiTextsAfterKex.includes('2 窗') &&
    uiTextsAfterKex.some(s => s.includes('claude · attention')),
    {
      who: who.stdout,
      newPaneId,
      waited: waited.stdout,
      captured: captured.stdout.slice(-300),
      lsCount: lsObj.panes?.length,
      uiSample: uiTextsAfterKex.slice(0, 16),
    });

  const closed = runKex(kexBin, ['close', '--pane', String(newPaneId)]);
  let uiAfterClose = await h.text();
  for (let i = 0; i < 30 && !uiAfterClose.includes('1 窗'); i++) {
    await h.cmd('wait 40');
    uiAfterClose = await h.text();
  }
  check('kex close 关闭协作窗格后 examples/pty-mini 自动回收回单窗格',
    closed.status === 0 && uiAfterClose.includes('1 窗'),
    { closed: closed.stdout, uiSample: uiAfterClose.slice(0, 12) });

  const dumpFinal = await h.cmd('dump');
  const serverGoneBeforeQuit = existsSync(metaPath);

  // 更新后重启：新进程先起来，旧进程后退出。旧的不能把新的 server.json 删掉，不然新进程的 kex 命令全断
  const token = () => { try { return JSON.parse(readFileSync(metaPath, 'utf8')).token; } catch { return ''; } }, oldToken = token();
  const next = launch(ptyHlAsan, ['--size', '860x540', ptyBundle], { KUAW_NEX_HOME: nexHome2, KUAW_DATA_DIR: dataDir2 });
  await next.cmd('start');
  for (let i = 0; i < 100 && token() === oldToken; i++) await next.cmd('wait 40');
  const newToken = token();
  await h.quit();
  const lsNext = runKex(kexBin, ['ls']);
  check('新旧两个进程交接：旧的退出后，kex 命令连的是新的那个', newToken.length === 64 && newToken !== oldToken && token() === newToken && lsNext.status === 0, [newToken === oldToken, token() === newToken, lsNext.stderr]);
  await next.quit();
  const serverCleanedAfterQuit = !existsSync(metaPath);

  check('examples/pty-mini 全程运行（ASan + UBSan）：0 帧拒收、0 运行时错误，退出时自动清理 server.json 会话令牌文件',
    dumpFinal.rejects === 0 && h.err === '' && serverGoneBeforeQuit && serverCleanedAfterQuit,
    { rejects: dumpFinal.rejects, err: h.err, serverCleanedAfterQuit });
}

// ============================================================================
// 3. examples/hello 轻量入门示例交互回归（ASan + UBSan）与双轻量示例单文件审计
// ============================================================================
{
  const helloApp = readApp(join(ROOT, 'examples/hello'));
  const helloBundle = join(W, 'hello.mjs');
  await bundleApp(helloApp, helloBundle);

  const h = launch(ptyHlAsan, ['--size', '520x360', helloBundle]);
  await h.cmd('start');
  await h.cmd('click 加一');
  await h.cmd('click 加一');
  await h.cmd('click 启用深色主题');
  await h.cmd('click 系统通知');
  let texts = await h.text();
  for (let i = 0; i < 20 && !texts.includes('状态已同步'); i++) {
    await h.cmd('wait 30');
    texts = await h.text();
  }
  const dump = await h.cmd('dump');
  await h.quit();

  check('examples/hello 轻量入门示例（ASan + UBSan）：响应式计数、主题热切与系统通知 Toast 交互 0 拒收 0 报错',
    texts.includes('Hello kuaw') &&
    texts.includes('2') &&
    texts.includes('状态已同步') &&
    dump.rejects === 0 && h.err === '',
    { texts, rejects: dump.rejects, err: h.err });

  const cli = join(ROOT, 'packages/cli/bin/kuaw.mjs');
  const outPty = join(W, 'kuaw-pty-mini-mac');
  const outHello = join(W, 'kuaw-hello-mac');
  const bPty = spawnSync(process.execPath, [cli, 'build', 'examples/pty-mini', '--target', 'macos', '--out', outPty], {
    cwd: ROOT,
    encoding: 'utf8',
  });
  const bHello = spawnSync(process.execPath, [cli, 'pack', 'examples/hello', '--slim', '--target', 'macos', '--out', outHello], {
    cwd: ROOT,
    encoding: 'utf8',
  });
  const aPty = existsSync(outPty) ? audit(outPty) : null;
  const aHello = existsSync(outHello) ? audit(outHello) : null;
  if (aPty && aHello) {
    note(`轻量示例单文件审计：examples/hello ${(aHello.bytes / 1048576).toFixed(2)} MB（${aHello.bytes} B），examples/pty-mini ${(aPty.bytes / 1048576).toFixed(2)} MB（${aPty.bytes} B）`);
  }
  check('examples/hello (< 1.20 MB) 与 examples/pty-mini (< 2.20 MB) 单文件原生可执行程序：0 非系统库依赖、0 本机家目录路径泄漏',
    bPty.status === 0 && bHello.status === 0 &&
    !!aPty && aPty.bytes < 2.20 * 1048576 && aPty.bad.length === 0 && !aPty.leak &&
    !!aHello && aHello.bytes < 1.20 * 1048576 && aHello.bad.length === 0 && !aHello.leak,
    { ptyStatus: bPty.status, helloStatus: bHello.status, aPty, aHello });
}

rmSync(W, { recursive: true, force: true });
rmSync(ptyHlAsan, { force: true });
finish();
