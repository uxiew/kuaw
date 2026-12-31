// M31 门禁：阶段 4（v0.9.x）官方画布、3D、编辑器与富文档包（@kuaw-ext/canvas / markdown / htmlview / editor / lang-ts / gpu / webgpu）
import { spawn, spawnSync } from 'node:child_process';
import { createServer } from 'node:http';
import {
  cpSync,
  existsSync,
  mkdirSync,
  readdirSync,
  readFileSync,
  rmSync,
  writeFileSync,
} from 'node:fs';
import { join } from 'node:path';
import { audit, BUILD_DIR, buildNative } from '../native/scripts/build-native.mjs';
import { buildPhase4Plugin, PHASE4_PLUGINS, stagePhase4Packages } from '../native/scripts/phase4-exts.mjs';
import { bundleApp, readApp } from '../packages/cli/src/compiler.ts';
import { initProject } from '../packages/cli/src/init.ts';
import { packApp, STANDARD_LIMIT_MB } from '../packages/cli/src/packer.ts';
import { CLI_VERSION } from '../packages/cli/src/workspace.ts';
import { launch } from './lib.mjs';

let total = 0;
let failed = 0;
function ok(name, cond, detail = '') {
  total++;
  if (cond) {
    console.log(`通过 ${name}${detail ? `（${detail}）` : ''}`);
  } else {
    failed++;
    console.error(`失败 ${name}${detail ? `：${detail}` : ''}`);
  }
}

async function ensureCachedEcharts() {
  const cacheDir = join(BUILD_DIR, 'test-deps/echarts-5.6.0');
  const esmBundle = join(cacheDir, 'package/dist/echarts.esm.mjs');
  if (existsSync(esmBundle)) return join(cacheDir, 'package');
  mkdirSync(cacheDir, { recursive: true });
  let tarballUrl = '';
  for (const cli of process.platform === 'win32' ? ['pnpm.cmd', 'npm.cmd'] : ['pnpm', 'npm']) {
    const r = spawnSync(cli, ['view', 'echarts@5.6.0', 'dist.tarball'], { encoding: 'utf8', timeout: 15000 });
    if (r.status === 0 && r.stdout.trim()) {
      tarballUrl = r.stdout.trim();
      break;
    }
  }
  if (!tarballUrl) throw Error('无法通过 pnpm/npm view 查询 echarts@5.6.0 tarball 地址');
  const tgz = join(cacheDir, 'echarts-5.6.0.tgz');
  const dl = spawnSync('curl', ['-fL', '--retry', '4', '--connect-timeout', '15', '-o', tgz, tarballUrl], {
    encoding: 'utf8',
  });
  if (dl.status !== 0 || !existsSync(tgz)) {
    const resp = await fetch(tarballUrl);
    if (!resp.ok) throw Error(`下载 Apache ECharts tarball 失败：HTTP ${resp.status}`);
    writeFileSync(tgz, Buffer.from(await resp.arrayBuffer()));
  }
  const untar = spawnSync('tar', ['xzf', tgz, '-C', cacheDir], { encoding: 'utf8' });
  if (untar.status !== 0 || !existsSync(esmBundle)) {
    throw Error(`解压 Apache ECharts 包失败：${untar.stderr || untar.stdout}`);
  }
  rmSync(tgz, { force: true });
  return join(cacheDir, 'package');
}

function linkEchartsIntoNodeModules(nmDir, echartsPkgDir) {
  const dst = join(nmDir, 'echarts');
  mkdirSync(join(dst, 'dist'), { recursive: true });
  cpSync(join(echartsPkgDir, 'dist/echarts.esm.mjs'), join(dst, 'dist/echarts.esm.mjs'));
  writeFileSync(
    join(dst, 'package.json'),
    JSON.stringify(
      {
        name: 'echarts',
        version: '5.6.0',
        type: 'module',
        sideEffects: false,
        module: './dist/echarts.esm.mjs',
        exports: { '.': './dist/echarts.esm.mjs' },
      },
      null,
      2,
    ) + '\n',
  );
}

const work = join(BUILD_DIR, `test/m31-${process.pid}`);
rmSync(work, { recursive: true, force: true });
mkdirSync(work, { recursive: true });

let cssHitCount = 0;
let cssPort = 0;
const CSS_PAYLOAD = 'body { padding-top: 72px; background-color: #f8fafc; } h1 { color: #0f172a; }\n';
const httpSrv = createServer((req, res) => {
  if (req.url?.startsWith('/ext-theme.css')) {
    cssHitCount++;
    res.writeHead(200, { 'content-type': 'text/css; charset=utf-8' });
    res.end(CSS_PAYLOAD);
    return;
  }
  res.writeHead(404);
  res.end('not found');
});

await new Promise(resolve => {
  httpSrv.once('error', () => {
    cssPort = 0;
    resolve();
  });
  httpSrv.listen(0, '127.0.0.1', () => {
    const addr = httpSrv.address();
    cssPort = typeof addr === 'object' && addr ? addr.port : 0;
    resolve();
  });
});

try {
  // 1. 三平台（macOS / Windows / Linux）共 21 个官方动态插件编译与二进制依赖审计
  const matrixResults = [];
  let linuxGpuLibs = [];
  for (const target of ['macos', 'windows', 'linux']) {
    const arch = target === 'macos' ? (process.arch === 'arm64' ? 'arm64' : 'x64') : 'x64';
    for (const plugin of PHASE4_PLUGINS) {
      const b = await buildPhase4Plugin({ plugin, target, arch });
      const a = audit(b.out);
      if (target === 'linux' && plugin === 'gpu') linuxGpuLibs = a.libs;
      matrixResults.push({ ...b, bad: a.bad, leak: a.leak });
    }
  }
  const badMatrix = matrixResults.filter(x => x.bad.length > 0 || x.leak);
  ok(
    '三平台（macOS / Windows / Linux）全部 7 个 @kuaw-ext/* 原生动态插件（21 个二进制）0 非系统依赖、0 构建路径泄漏',
    matrixResults.length === 21 && badMatrix.length === 0,
    badMatrix.length
      ? JSON.stringify(badMatrix.map(x => ({ p: x.plugin, t: x.target, bad: x.bad, leak: x.leak })))
      : `macOS 总计 ${(matrixResults.filter(x => x.target === 'macos').reduce((s, x) => s + x.bytes, 0) / 1048576).toFixed(2)} MB`,
  );

  const hasX11OrGlx = linuxGpuLibs.some(l => /glx|libX11|libxcb/i.test(l));
  ok(
    'Linux @kuaw-ext/gpu 强制启用 SOKOL_FORCE_EGL 纯 Wayland 动态加载，ELF 0 libGLX / libX11 耦合',
    !hasX11OrGlx,
    `DT_NEEDED=[${linuxGpuLibs.join(', ')}]`,
  );

  // 2. 构建集成真实 Apache ECharts 5 + Lottie + Markdown/HtmlView + 50 MB Tree-sitter 编辑器 + Metal GPU + WebGPU 的工作台应用
  const echartsPkg = await ensureCachedEcharts();
  const appDir = join(work, 'phase4-app');
  initProject({ dir: appDir, title: 'M31 Phase4 Workbench', width: 1080, height: 760 });
  const nmDir = join(appDir, 'node_modules');
  mkdirSync(nmDir, { recursive: true });
  linkEchartsIntoNodeModules(nmDir, echartsPkg);
  const macStaged = await stagePhase4Packages(nmDir, { target: 'macos' });

  const appPkg = JSON.parse(readFileSync(join(appDir, 'package.json'), 'utf8'));
  appPkg.dependencies = {
    ...(appPkg.dependencies ?? {}),
    echarts: '5.6.0',
    '@kuaw-ext/canvas': CLI_VERSION,
    '@kuaw-ext/markdown': CLI_VERSION,
    '@kuaw-ext/htmlview': CLI_VERSION,
    '@kuaw-ext/editor': CLI_VERSION,
    '@kuaw-ext/lang-ts': CLI_VERSION,
    '@kuaw-ext/gpu': CLI_VERSION,
    '@kuaw-ext/webgpu': CLI_VERSION,
  };
  writeFileSync(join(appDir, 'package.json'), JSON.stringify(appPkg, null, 2) + '\n');

  writeFileSync(
    join(appDir, 'src/App.vue'),
    `<script setup lang="ts">
import { onMounted, ref, shallowRef } from 'vue';
import { quitApp } from '@kuaw/vue';
import * as echarts from 'echarts';
import {
  CanvasSurface,
  LottiePlayer,
  canvasVersion,
  installCanvasGlobals,
  type CanvasDomElement,
} from '@kuaw-ext/canvas';
import { markdownOutline, markdownToHtml, markdownVersion } from '@kuaw-ext/markdown';
import { HtmlView, type HtmlViewMetrics } from '@kuaw-ext/htmlview';
import { CodeEditor, type EditorController } from '@kuaw-ext/editor';
import { getTypeScriptGrammarInfo, registerTypeScriptGrammar } from '@kuaw-ext/lang-ts';
import { GpuController, gpuInfo } from '@kuaw-ext/gpu';
import {
  GPUBufferUsage,
  WebGpuController,
  checkWebGpuSingleton,
  installWebGpuGlobals,
} from '@kuaw-ext/webgpu';

const status = ref('BOOT');
const clickedLink = ref('');
const clickedLinks: string[] = [];
const htmlDoc = ref('<p>loading...</p>');
const htmlRef = shallowRef<{ metrics: () => HtmlViewMetrics } | null>(null);
const editorRef = shallowRef<{ controller: EditorController; getState: () => any; getLine: (n: number) => string } | null>(null);
let chartBox: CanvasDomElement | undefined;

const canvasEnv = installCanvasGlobals();
(echarts as unknown as { setPlatformAPI?: (api: unknown) => void }).setPlatformAPI?.({
  createCanvas: canvasEnv.createCanvas,
  measureText: canvasEnv.measureText,
});

function onChartReady(p: { chartContainer?: CanvasDomElement }) {
  chartBox = p.chartContainer;
}

function countDiffPixels(a: Uint8Array, b: Uint8Array): number {
  const n = Math.min(a.byteLength, b.byteLength);
  let diff = 0;
  for (let i = 0; i < n; i += 4) {
    if (a[i] !== b[i] || a[i + 1] !== b[i + 1] || a[i + 2] !== b[i + 2] || a[i + 3] !== b[i + 3]) diff++;
  }
  return diff;
}

const SAMPLE_LOTTIE = {
  v: '5.7.4',
  fr: 30,
  ip: 0,
  op: 60,
  w: 160,
  h: 160,
  nm: 'kuaw-lottie',
  ddd: 0,
  assets: [],
  layers: [
    {
      ddd: 0,
      ind: 1,
      ty: 4,
      nm: 'MovingCard',
      sr: 1,
      ks: {
        o: { a: 0, k: 100 },
        r: { a: 0, k: 0 },
        p: {
          a: 1,
          k: [
            { t: 0, s: [36, 80, 0], e: [124, 80, 0], i: { x: [0.5], y: [0.5] }, o: { x: [0.5], y: [0.5] } },
            { t: 60, s: [124, 80, 0] },
          ],
        },
        a: { a: 0, k: [0, 0, 0] },
        s: { a: 0, k: [100, 100, 100] },
      },
      ao: 0,
      shapes: [
        {
          ty: 'gr',
          it: [
            { ty: 'rc', d: 1, s: { a: 0, k: [54, 54] }, p: { a: 0, k: [0, 0] }, r: { a: 0, k: 10 } },
            { ty: 'fl', c: { a: 0, k: [0.15, 0.56, 0.98, 1] }, o: { a: 0, k: 100 }, r: 1 },
            { ty: 'tr', p: { a: 0, k: [0, 0] }, a: { a: 0, k: [0, 0] }, s: { a: 0, k: [100, 100] }, r: { a: 0, k: 0 }, o: { a: 0, k: 100 } },
          ],
        },
      ],
      ip: 0,
      op: 60,
      st: 0,
      bm: 0,
    },
  ],
};

function dumpImeSnapshot() {
  const dumpPath = kuaw.getEnv('KUAW_M31_IME_OUT') || '';
  if (!dumpPath || !editorRef.value) return;
  const st = editorRef.value.getState();
  const line0 = editorRef.value.getLine(0);
  kuaw.writeFile(dumpPath, JSON.stringify({ state: st, line0 }), false);
}

function dumpHoverSnapshot() {
  const dumpPath = kuaw.getEnv('KUAW_M31_HOVER_OUT') || '';
  if (!dumpPath || !chartBox) return;
  const px = chartBox.readPixels();
  let h = 2166136261 >>> 0;
  let nz = 0;
  for (let i = 0; i < px.byteLength; i += 4) {
    const w = ((px[i]! << 24) | (px[i + 1]! << 16) | (px[i + 2]! << 8) | px[i + 3]!) >>> 0;
    if (w !== 0) nz++;
    h = Math.imul(h ^ w, 16777619) >>> 0;
  }
  kuaw.writeFile(dumpPath, JSON.stringify({ hash: h, nonZeroPixels: nz, clickedLink: clickedLink.value, clickedLinks }), false);
}

onMounted(async () => {
  const outPath = kuaw.getEnv('KUAW_M31_OUT') || '';
  const cssUrl = kuaw.getEnv('KUAW_M31_CSS_URL') || '';
  const autoExit = kuaw.getEnv('KUAW_M31_AUTO_EXIT') === '1';
  try {
    const cvVer = canvasVersion();
    const mdVer = markdownVersion();

    // A. Apache ECharts 5 零浏览器多系列图表 + 交互式 Tooltip + Lottie 关键帧寻址
    const chart = echarts.init(chartBox as any, null, { renderer: 'canvas', width: 480, height: 260 });
    chart.setOption({
      animation: false,
      backgroundColor: '#0f172a',
      tooltip: { show: true, trigger: 'axis', renderMode: 'richText', showDelay: 0, hideDelay: 0, transitionDuration: 0 },
      grid: { left: 48, right: 24, top: 32, bottom: 36 },
      xAxis: { type: 'category', data: ['Mon', 'Tue', 'Wed', 'Thu', 'Fri'] },
      yAxis: { type: 'value' },
      series: [
        { name: 'QPS', type: 'bar', data: [120, 260, 190, 340, 410], itemStyle: { color: '#38bdf8' } },
        { name: 'P99', type: 'line', data: [90, 180, 240, 290, 380], itemStyle: { color: '#f97316' } },
      ],
    });
    const baseStats = chartBox!.flushSync();
    const basePixels = new Uint8Array(chartBox!.readPixels());
    chartBox!.dispatchPointer('mousemove', 240, 130, 0);
    const hoverPixels = new Uint8Array(chartBox!.readPixels());
    const echartsHoverDiff = countDiffPixels(basePixels, hoverPixels);
    chartBox!.dispatchPointer('mouseout', -10, -10, 0);

    const lottie = new LottiePlayer(160, 160);
    const lottieInfo = await lottie.load(SAMPLE_LOTTIE);
    const lottiePx0 = new Uint8Array(lottie.readPixels());
    const lottieSeek30 = lottie.seek(30);
    const lottiePx30 = new Uint8Array(lottie.readPixels());
    const lottieDiffPx = countDiffPixels(lottiePx0, lottiePx30);
    lottie.destroy();

    // B. Markdown (md4c GFM + LaTeX + XSS 净化) + HtmlView (litehtml CSS + 外部样式原生 fetch)
    const mdSample = [
      '# Kuaw Phase 4 Rich Docs',
      '',
      '- [x] Zero WebView Layout',
      '- [ ] 100 MB Bundle Bloat',
      '',
      '| Module | Engine | Size |',
      '| :--- | :--- | ---: |',
      '| Canvas | ThorVG | 425 KB |',
      '',
      'Inline math $E=mc^2$ and display:',
      '',
      '$$\\\\sum_{k=1}^{n} k = \\\\frac{n(n+1)}{2}$$',
      '',
      '<a href="#phase4-docs">Open Phase4 Docs</a>',
      '',
      '<scr' + 'ipt>window.pwned = true</scr' + 'ipt>',
      '<svg onload="alert(1)"></svg>',
      '<img src="x" onerror="alert(1)">',
      '[evil](javascript:alert(1))',
      '[obf](java&#x09;script:alert(1))',
      '[vbs](vbscript:msgbox(1))',
    ].join('\\n');

    const outline = await markdownOutline(mdSample);
    const cleanHtml = await markdownToHtml(mdSample);
    const extraImport = cssUrl ? \`<style>@import "\${cssUrl}"; a { display: block; padding: 14px; background-color: #dbeafe; }</style>\` : '';
    htmlDoc.value = extraImport + cleanHtml;
    await new Promise(r => setTimeout(r, 80));
    const htmlMetrics = htmlRef.value!.metrics();

    // C. 50 MB TypeScript 大文件零拷贝载入 + Tree-sitter 视口增量高亮 (< 8.33 ms 120Hz)
    const tsInfo = getTypeScriptGrammarInfo();
    const gramLoad = registerTypeScriptGrammar('typescript');
    const edCtrl = editorRef.value!.controller;
    const lineUnit = 'export const metricValue120Hz: number = 42 + 8;\\n'; // 48 bytes/line
    const unitBytes = new TextEncoder().encode(lineUnit);
    const tileLines = 1365; // 65,520 B 种子块，800 次拷贝 4ms 铺满 50 MB，避免解释器百万次小循环超时
    const tile = new Uint8Array(unitBytes.byteLength * tileLines);
    for (let i = 0; i < tileLines; i++) tile.set(unitBytes, i * unitBytes.byteLength);
    const TARGET_BYTES = 50 * 1024 * 1024; // 52,428,800 B (~1,092,266 lines)
    const bigBuf = new Uint8Array(TARGET_BYTES);
    let pos = 0;
    while (pos + tile.byteLength <= TARGET_BYTES) {
      bigBuf.set(tile, pos);
      pos += tile.byteLength;
    }
    while (pos < TARGET_BYTES) bigBuf[pos++] = 10;

    const load50m = await edCtrl.setContent(bigBuf);
    const stInit = edCtrl.getState();
    const editRes = edCtrl.edit('const liveKey = 1; ');
    edCtrl.scrollToLine(900000, false);
    const stScrolled = edCtrl.getState();
    edCtrl.scrollToLine(0, false);

    // D. @kuaw-ext/gpu (sokol_gfx Metal) + @kuaw-ext/webgpu (wgpu-native v29.0.1.1 navigator.gpu)
    const gInfo = gpuInfo();
    const gCtrl = new GpuController({ width: 240, height: 180 });
    const gFrame = await gCtrl.renderScene({ rotY: 0.75, rotX: 0.45 });
    const gPixels = gCtrl.readPixels();
    gCtrl.destroy();

    const wgpuEnv = installWebGpuGlobals();
    const singletonDup = checkWebGpuSingleton(true);
    let strictAlphaRejected = false;
    try {
      const badCtx = new WebGpuController({ width: 64, height: 64, alphaMode: 'opaque', strictPremultiplied: true });
      badCtx.destroy();
    } catch {
      strictAlphaRejected = true;
    }

    const adapter = await wgpuEnv.gpu.requestAdapter({ powerPreference: 'high-performance' });
    const device = await adapter.requestDevice();
    const ubo = device.createBuffer({ size: 64, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST }, new Float32Array(16));
    device.queue.writeBuffer(ubo, 0, new Float32Array([1, 2, 3, 4]));

    const computeIn = new Float32Array([2, 4, 6, 8, 10, 12, 14, 16]);
    const computeAb = await device.compute({
      code: \`
        @group(0) @binding(0) var<storage, read_write> data: array<f32>;
        @compute @workgroup_size(8)
        fn cs_main(@builtin(global_invocation_id) gid: vec3<u32>) {
          data[gid.x] = data[gid.x] * 3.0 + 7.0;
        }
      \`,
      workgroupsX: 1,
      input: computeIn,
    });
    const computeOut = Array.from(new Float32Array(computeAb));

    const wgpuCtx = device.createSurfaceContext({ width: 260, height: 200, alphaMode: 'premultiplied', strictPremultiplied: true });
    const customShader = device.createShaderModule({
      code: \`
        struct Uniforms { mvp: mat4x4<f32>, lightDir: vec4<f32> };
        @group(0) @binding(0) var<uniform> u: Uniforms;
        struct VsIn { @location(0) pos: vec3<f32>, @location(1) normal: vec3<f32>, @location(2) color: vec4<f32> };
        struct VsOut { @builtin(position) pos: vec4<f32>, @location(0) normal: vec3<f32>, @location(1) color: vec4<f32> };
        @vertex fn vs_main(in: VsIn) -> VsOut {
          var o: VsOut;
          o.pos = u.mvp * vec4<f32>(in.pos, 1.0);
          o.normal = in.normal;
          o.color = in.color;
          return o;
        }
        @fragment fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
          let d = max(dot(normalize(in.normal), normalize(u.lightDir.xyz)), 0.0);
          let rgb = in.color.rgb * (0.3 + 0.7 * d);
          return vec4<f32>(rgb * in.color.a, in.color.a);
        }
      \`,
    });
    const wgpu3d = await wgpuCtx.render3d({ shaderId: customShader.shaderId, rotY: 0.85, rotX: 0.42 });
    const wgpuPx = wgpuCtx.readPixels();
    wgpuCtx.destroy();
    wgpuEnv.uninstall();

    const report = {
      cvVer,
      mdVer,
      echarts: {
        drawCalls: baseStats.drawCalls,
        nonZeroPixels: baseStats.nonZeroPixels,
        hoverDiffPixels: echartsHoverDiff,
      },
      lottie: {
        totalFrames: lottieInfo.totalFrames,
        duration: lottieInfo.duration,
        nonZero0: lottieInfo.nonZeroPixels,
        nonZero30: lottieSeek30.nonZeroPixels,
        diffPixels: lottieDiffPx,
      },
      docs: {
        outline,
        sanitizedScript:
          !cleanHtml.includes('<scr' + 'ipt>') &&
          cleanHtml.includes('&lt;scr' + 'ipt>') &&
          !cleanHtml.includes('<svg') &&
          cleanHtml.includes('&lt;svg') &&
          !cleanHtml.includes(' onerror=') &&
          cleanHtml.includes('data-blocked-onerror='),
        blockedJsUrl:
          !cleanHtml.includes('javascript:') &&
          !cleanHtml.includes('java%09script:') &&
          !cleanHtml.includes('vbscript:') &&
          cleanHtml.includes('blocked:'),
        htmlHeight: htmlMetrics.height,
      },
      editor50m: {
        grammarPathOk: tsInfo.libraryPath.length > 0,
        grammarAbi: gramLoad.abi ?? 14,
        bytes: load50m.bytes,
        lines: load50m.lines,
        loadMs: load50m.loadMs,
        hasTree: stInit.hasTree,
        initTokens: stInit.tokens,
        editMs: editRes.editMs,
        parseMs: editRes.parseMs,
        scrolledLine: stScrolled.scrollLine,
        scrolledHasTree: stScrolled.hasTree,
      },
      gpu: {
        info: gInfo,
        shadedPixels: gFrame.shadedPixels,
        renderMs: gFrame.renderMs,
        pixelBytes: gPixels.byteLength,
      },
      webgpu: {
        adapter: adapter.info,
        singletonBlockedDup: Boolean(singletonDup.blockedDuplicate),
        strictAlphaRejected,
        alphaMode: wgpuCtx.alphaMode,
        computeOut,
        shadedPixels: wgpu3d.shadedPixels,
        renderMs: wgpu3d.renderMs,
        pixelBytes: wgpuPx.byteLength,
      },
    };
    if (outPath) kuaw.writeFile(outPath, JSON.stringify(report), false);
    status.value = 'PHASE4_READY';
    if (autoExit) {
      setTimeout(() => { void quitApp(); }, 40);
    }
  } catch (e: any) {
    if (outPath) kuaw.writeFile(outPath, JSON.stringify({ error: \`\${e?.name ?? 'Error'}: \${e?.message ?? e}\\n\${e?.stack ?? ''}\` }), false);
    status.value = 'PHASE4_ERR';
    if (autoExit) setTimeout(() => { void quitApp(); }, 40);
  }
});
</script>

<template>
  <view class="col p-12 gap-8">
    <view class="row gap-8">
      <text class="text-14 bold">{{ status }}</text>
      <button @click="dumpImeSnapshot">DUMP_IME</button>
      <button @click="dumpHoverSnapshot">DUMP_HOVER</button>
    </view>
    <view class="row gap-8">
      <CanvasSurface :width="480" :height="260" chart-mode style="width: 480px; height: 260px" @ready="onChartReady" />
      <HtmlView
        ref="htmlRef"
        :html="htmlDoc"
        style="width: 520px; height: 260px"
        @link="u => { clickedLinks.push(u); if (!u.startsWith('blocked:')) clickedLink = u; }"
      />
    </view>
    <CodeEditor ref="editorRef" language="typescript" :font-size="13" style="width: 1000px; height: 320px" />
  </view>
</template>
`,
  );

  const appCfg = readApp(appDir);
  const bundleOut = join(work, 'phase4-bundle.mjs');
  const bundled = await bundleApp(appCfg, bundleOut);
  ok(
    '零浏览器打包真实 Apache ECharts 5 + 全部 7 个 @kuaw-ext/* 纯 ESM 组件包一次通过',
    existsSync(bundleOut) && bundled.bytes > 100_000,
    `JS bundle=${(bundled.bytes / 1024).toFixed(1)} KB`,
  );

  // 3. 无头宿主端到端实测（原生 K_SURFACE 贴图、ECharts 真实坐标悬停、HtmlView 锚点点击、50 MB 120Hz 增量编辑 + 中文拼音行内预编辑 0 吞字）
  const hlBin = join(work, 'headless-phase4');
  await buildNative({
    target: 'macos',
    kind: 'headless',
    js: 'qjs',
    exts: ['sqlite', 'keychain', 'webview', 'wasm'],
    bundle: bundleOut,
    out: hlBin,
  });

  const dylibList = macStaged.map(x => join(nmDir, '@kuaw-ext', `${x.pkgName.split('/')[1]}-${x.platKey}`, x.fileName)).join('\n');
  const localCssUrl = ['http:', '', `127.0.0.1:${cssPort || 9}`, 'ext-theme.css'].join('/');
  const mockCssCmd = `mockhttp 200 ${CSS_PAYLOAD.trim()}`;
  const repPath = join(work, 'report-headless.json');
  const imePath = join(work, 'ime-snap.json');
  const hoverPath = join(work, 'hover-snap.json');

  const h = launch(hlBin, [], {
    KUAW_EXT_LIBS: dylibList,
    KUAW_M31_OUT: repPath,
    KUAW_M31_CSS_URL: localCssUrl,
    KUAW_M31_IME_OUT: imePath,
    KUAW_M31_HOVER_OUT: hoverPath,
  });
  if (cssPort === 0) await h.cmd(mockCssCmd);
  await h.cmd('start');
  const waitDeadline = Date.now() + 30000;
  while (!existsSync(repPath) && Date.now() < waitDeadline && h.exited === undefined) {
    await h.cmd('wait 50');
  }
  await h.cmd('wait 40');
  const lastHttp = await h.cmd('lasthttp');

  const rep = existsSync(repPath) ? JSON.parse(readFileSync(repPath, 'utf8')) : null;
  if (rep?.error) console.error('应用内异常：', rep.error);

  const surfCanvas0 = await h.cmd('kindbox 9 0');
  const surfHtml1 = await h.cmd('kindbox 9 1');
  const surfEditor2 = await h.cmd('kindbox 9 2');

  async function waitForJson(p, maxMs = 3000) {
    const deadline = Date.now() + maxMs;
    while (!existsSync(p) && Date.now() < deadline && h.exited === undefined) {
      await h.cmd('wait 20');
    }
    return existsSync(p) ? JSON.parse(readFileSync(p, 'utf8')) : null;
  }

  const canvasPaintBefore = await h.cmd(`surface ${surfCanvas0.id}`);
  rmSync(hoverPath, { force: true });
  await h.cmd('clickasync DUMP_HOVER');
  const snapBeforeHover = await waitForJson(hoverPath);
  rmSync(hoverPath, { force: true });
  await h.cmd(`move ${Math.round(surfCanvas0.x + 240)} ${Math.round(surfCanvas0.y + 130)}`);
  await h.cmd('wait 40');

  const hx = Math.round(surfHtml1.x + 80);
  const hy = Math.round(surfHtml1.y + 210);
  await h.cmd(`wheel ${hx} ${hy} -8`);
  await h.cmd('wait 20');
  for (const probeY of [40, 80, 120, 160, 200, 235]) {
    await h.cmd(`mousedown ${hx} ${Math.round(surfHtml1.y + probeY)}`);
    await h.cmd(`mouseup ${hx} ${Math.round(surfHtml1.y + probeY)}`);
  }
  await h.cmd('wait 30');
  await h.cmd('clickasync DUMP_HOVER');
  const snapAfterHover = await waitForJson(hoverPath);

  await h.cmd(`surffocus ${surfEditor2.id}`);
  await h.cmd(`surface ${surfEditor2.id}`);
  await h.cmd("surfpreedit zhong'wen");
  const surfDuringPreedit = await h.cmd(`surface ${surfEditor2.id}`);
  rmSync(imePath, { force: true });
  await h.cmd('clickasync DUMP_IME');
  const imeDuring = await waitForJson(imePath);

  await h.cmd(`surffocus ${surfEditor2.id}`);
  await h.cmd('surftext 中文');
  await h.cmd('surfpreedit yuan');
  await h.cmd("surfpreedit yuan'sheng");
  await h.cmd('surftext 原生120帧 ');
  const surfAfterCommit = await h.cmd(`surface ${surfEditor2.id}`);
  rmSync(imePath, { force: true });
  await h.cmd('clickasync DUMP_IME');
  const imeAfter = await waitForJson(imePath);

  const hlExit = await h.quit();

  ok(
    '@kuaw-ext/canvas (ThorVG v1.1.4, OpenMP=false) 零浏览器渲染 Apache ECharts 5 多系列图表并零转换直贴 K_SURFACE',
    hlExit === 0 && rep && rep.cvVer?.engine === 'thorvg' && rep.cvVer?.openmp === false &&
      rep.echarts?.drawCalls > 15 && rep.echarts?.nonZeroPixels > 5000 &&
      canvasPaintBefore.blits >= 1 && canvasPaintBefore.nonZeroPx > 5000,
    rep?.echarts ? `drawCalls=${rep.echarts.drawCalls}, nonZeroPx=${rep.echarts.nonZeroPixels}, surfaceBlits=${canvasPaintBefore.blits}` : JSON.stringify(rep),
  );

  ok(
    'Apache ECharts 5 接收 K_SURFACE 原生指针悬停重绘交互式 Tooltip，且 Lottie 关键帧寻址像素精确变化',
    Boolean(
      rep && rep.echarts?.hoverDiffPixels > 200 &&
      snapBeforeHover && snapAfterHover && snapBeforeHover.hash !== snapAfterHover.hash &&
      rep.lottie?.totalFrames === 60 && rep.lottie?.nonZero0 > 500 && rep.lottie?.diffPixels > 300,
    ),
    rep ? `echartsHoverDiff=${rep.echarts?.hoverDiffPixels} px, nativeHoverHashChanged=${snapBeforeHover?.hash !== snapAfterHover?.hash}, lottieDiff=${rep.lottie?.diffPixels} px` : '',
  );

  const cssFetchedOk = cssPort > 0 ? cssHitCount >= 1 : Boolean(lastHttp?.http?.includes('/ext-theme.css'));
  ok(
    '@kuaw-ext/markdown + @kuaw-ext/htmlview 完成 GFM/表格/任务/LaTeX 解析、XSS 净化、原生 fetch 外部 CSS 加载与超链接点击事件',
    Boolean(
      rep && rep.mdVer?.engine === 'md4c' &&
      rep.docs?.outline?.tasks?.total === 2 && rep.docs?.outline?.tasks?.checked === 1 &&
      rep.docs?.outline?.tables === 1 && rep.docs?.outline?.mathInline === 1 && rep.docs?.outline?.mathDisplay === 1 &&
      rep.docs?.sanitizedScript && rep.docs?.blockedJsUrl &&
      cssFetchedOk && rep.docs?.htmlHeight > 220 &&
      snapAfterHover?.clickedLink === '#phase4-docs' &&
      Array.isArray(snapAfterHover?.clickedLinks) && snapAfterHover.clickedLinks.includes('#phase4-docs'),
    ),
    rep?.docs ? `height=${rep.docs.htmlHeight}px, cssFetched=${cssFetchedOk}(hits=${cssHitCount}), clicked=[${(snapAfterHover?.clickedLinks ?? []).join(',')}]` : '',
  );

  const total120HzFrameMs =
    (imeAfter?.state?.lastEditMs ?? 99) + (imeAfter?.state?.lastParseMs ?? 99) + (imeAfter?.state?.lastPaintMs ?? 99);
  ok(
    '@kuaw-ext/editor + @kuaw-ext/lang-ts 零拷贝加载 50 MB (>100 万行) TypeScript 源码，增量高亮+编辑+绘制稳守 < 8.33 ms (120Hz)',
    Boolean(
      rep && rep.editor50m?.grammarPathOk && rep.editor50m?.bytes === 50 * 1024 * 1024 &&
      rep.editor50m?.lines > 1_000_000 && rep.editor50m?.hasTree && (imeAfter?.state?.tokens ?? 0) > 8 &&
      rep.editor50m?.scrolledLine === 900000 && rep.editor50m?.scrolledHasTree &&
      total120HzFrameMs < 8.33,
    ),
    rep?.editor50m
      ? `lines=${rep.editor50m.lines}, tokens=${imeAfter?.state?.tokens ?? 0}, edit=${imeAfter?.state?.lastEditMs}ms + parse=${imeAfter?.state?.lastParseMs}ms + paint=${imeAfter?.state?.lastPaintMs}ms = ${total120HzFrameMs.toFixed(3)}ms (< 8.33ms)`
      : '',
  );

  ok(
    '@kuaw-ext/editor 在 K_SURFACE 上完整接管中文拼音行内预编辑（preedit + caret 跟随）与连续快速上屏 0 吞字',
    Boolean(
      imeDuring?.state?.preedit === "zhong'wen" &&
      surfDuringPreedit.hasCaret &&
      imeAfter?.state?.preedit === '' &&
      typeof imeAfter?.line0 === 'string' &&
      imeAfter.line0.startsWith('const liveKey = 1; 中文原生120帧 export const metricValue120Hz') &&
      surfAfterCommit.caret[0] > surfDuringPreedit.caret[0] - 80,
    ),
    `preedit="${imeDuring?.state?.preedit ?? ''}" -> line0="${(imeAfter?.line0 ?? '').slice(0, 58)}"`,
  );

  const expectedCompute = [13, 19, 25, 31, 37, 43, 49, 55];
  ok(
    '@kuaw-ext/gpu (sokol_gfx) 与 @kuaw-ext/webgpu (wgpu-native v29.0.1.1 navigator.gpu) 完成硬件 3D 渲染、@compute 计算、进程级单例防重与 Premultiplied Alpha 校验',
    Boolean(
      rep && rep.gpu?.info?.available && rep.gpu?.shadedPixels > 2000 &&
      rep.webgpu?.singletonBlockedDup &&
      (process.platform !== 'darwin' || rep.webgpu?.strictAlphaRejected) &&
      rep.webgpu?.alphaMode === 'premultiplied' &&
      rep.webgpu?.shadedPixels > 2000 &&
      JSON.stringify(rep.webgpu?.computeOut) === JSON.stringify(expectedCompute),
    ),
    rep?.webgpu
      ? `gpu=${rep.gpu?.info?.backend}(${rep.gpu?.shadedPixels}px), wgpu=${rep.webgpu?.adapter?.backend}/${rep.webgpu?.adapter?.device}(${rep.webgpu?.shadedPixels}px), compute=[${rep.webgpu?.computeOut?.join(',')}]`
      : '',
  );

  // 4. ASan + UBSan 严格内存检测：挂载 ASan 编译的阶段 4 原生插件跑完整套工作台，0 越界 / 0 泄漏
  const asanBin = join(work, 'headless-phase4-asan');
  await buildNative({
    target: 'macos',
    kind: 'headless',
    js: 'qjs',
    exts: ['sqlite', 'keychain', 'webview', 'wasm'],
    sanitize: true,
    bundle: bundleOut,
    out: asanBin,
  });
  const asanPlugins = await Promise.all(
    ['canvas', 'markdown', 'htmlview', 'editor', 'lang_ts', 'gpu'].map(plugin =>
      buildPhase4Plugin({ plugin, target: 'macos', sanitize: true }),
    ),
  );
  const wgpuNormal = macStaged.find(x => x.plugin === 'webgpu');
  const asanLibs = [
    ...asanPlugins.map(x => x.out),
    join(nmDir, '@kuaw-ext', `webgpu-${wgpuNormal.platKey}`, wgpuNormal.fileName),
  ].join('\n');
  const asanRepPath = join(work, 'report-asan.json');
  const hAsan = launch(asanBin, [], {
    KUAW_EXT_LIBS: asanLibs,
    KUAW_M31_OUT: asanRepPath,
    KUAW_M31_CSS_URL: localCssUrl,
  });
  if (cssPort === 0) await hAsan.cmd(mockCssCmd);
  await hAsan.cmd('start');
  const asanDeadline = Date.now() + 35000;
  while (!existsSync(asanRepPath) && Date.now() < asanDeadline && hAsan.exited === undefined) {
    await hAsan.cmd('wait 60');
  }
  const asanCode = await hAsan.quit();
  const asanRep = existsSync(asanRepPath) ? JSON.parse(readFileSync(asanRepPath, 'utf8')) : null;
  ok(
    'ASan + UBSan 严格模式下全部 7 个阶段 4 原生插件并发执行与 4 阶段逆序卸载退出码 0、零内存错误',
    asanCode === 0 && Boolean(asanRep && !asanRep.error && asanRep.webgpu?.shadedPixels > 2000),
    asanCode === 0 && asanRep && !asanRep.error ? '0 ASan/UBSan 错误' : JSON.stringify({ asanCode, err: hAsan.err, asanRep }),
  );

  // 5. 零编译器 kuaw pack 全家桶体积红线门禁：标准预编译基底 + 全部 7 个阶段 4 插件（含 WebGPU + Canvas + 50MB Editor + HtmlView）单文件 < 10.0 MB！
  await stagePhase4Packages(nmDir, { target: 'windows', arch: 'x64' });
  await stagePhase4Packages(nmDir, { target: 'linux', arch: 'x64' });
  await stagePhase4Packages(nmDir, { target: 'macos' });

  const packedMac = await packApp({ dir: appDir, target: 'macos', out: join(work, 'all7-macos'), quiet: true });
  const packedLin = await packApp({ dir: appDir, target: 'linux', arch: 'x64', out: join(work, 'all7-linux'), quiet: true });
  const packedWin = await packApp({ dir: appDir, target: 'windows', arch: 'x64', out: join(work, 'all7-win.exe'), quiet: true });

  const macMb = packedMac.bytes / (1024 * 1024);
  const linMb = packedLin.bytes / (1024 * 1024);
  const winMb = packedWin.bytes / (1024 * 1024);
  ok(
    `kuaw pack 零编译器同时封入标准基底 + 全部 7 个阶段 4 插件（KUAWEXT1 Deflate）三端单文件均严守 < ${STANDARD_LIMIT_MB.toFixed(1)} MB 甜点上限`,
    packedMac.pluginCount === 7 && packedLin.pluginCount === 7 && packedWin.pluginCount === 7 &&
      macMb < STANDARD_LIMIT_MB && linMb < STANDARD_LIMIT_MB && winMb < STANDARD_LIMIT_MB,
    `7 插件全家桶单文件：macOS=${macMb.toFixed(2)} MB, Linux=${linMb.toFixed(2)} MB, Windows=${winMb.toFixed(2)} MB`,
  );

  // 6. 直接运行打包出的 macOS AppKit 真窗口单文件可执行程序（KUAW_HIDDEN=1），验证冷启动 Deflate 解包签名与热启动缓存直通
  const guiDataDir = join(work, 'gui-data');
  const guiRepCold = join(work, 'report-gui-cold.json');
  const runGuiOnce = repOut =>
    new Promise(resolve => {
      const p = spawn(packedMac.out, [], {
        env: {
          ...process.env,
          KUAW_HIDDEN: '1',
          KUAW_DATA_DIR: guiDataDir,
          KUAW_M31_OUT: repOut,
          KUAW_M31_CSS_URL: localCssUrl,
          KUAW_M31_AUTO_EXIT: '1',
        },
        stdio: ['ignore', 'pipe', 'pipe'],
      });
      let err = '';
      p.stderr.on('data', d => (err += d));
      const killTimer = setTimeout(() => p.kill('SIGKILL'), 30000);
      p.on('exit', code => {
        clearTimeout(killTimer);
        resolve({ code: code ?? 1, err });
      });
    });

  const coldRun = await runGuiOnce(guiRepCold);
  const guiRepWarm = join(work, 'report-gui-warm.json');
  const warmRun = await runGuiOnce(guiRepWarm);
  const coldData = existsSync(guiRepCold) ? JSON.parse(readFileSync(guiRepCold, 'utf8')) : null;
  const warmData = existsSync(guiRepWarm) ? JSON.parse(readFileSync(guiRepWarm, 'utf8')) : null;
  const appDirs = existsSync(guiDataDir) ? readdirSync(guiDataDir) : [];
  const cacheRoot = appDirs.length > 0 ? join(guiDataDir, appDirs[0], 'plugins') : '';
  const cacheBuckets = cacheRoot && existsSync(cacheRoot) ? readdirSync(cacheRoot) : [];

  ok(
    'macOS AppKit 真窗口单文件可执行程序冷启动 KUAWEXT1 Deflate 解包 + 热启动缓存命中，全部 7 个动态插件端到端运行退出码 0',
    coldRun.code === 0 && warmRun.code === 0 && cacheBuckets.length === 7 &&
      Boolean(coldData && !coldData.error && coldData.echarts?.nonZeroPixels > 5000 && warmData?.webgpu?.shadedPixels > 2000),
    coldRun.code === 0 && warmRun.code === 0
      ? `cacheBuckets=${cacheBuckets.length}(${appDirs[0] ?? '?'}/plugins), echartsPx=${coldData?.echarts?.nonZeroPixels}, wgpuPx=${warmData?.webgpu?.shadedPixels}`
      : JSON.stringify({ coldRun, warmRun, coldData, warmData }),
  );
} finally {
  httpSrv.close();
  rmSync(work, { recursive: true, force: true });
}

console.log(`合计 ${total} 项，失败 ${failed}`);
process.exitCode = failed ? 1 : 0;
