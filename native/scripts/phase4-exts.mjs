// 阶段 4（v0.9.x）官方通道 B 原生动态插件（@kuaw-ext/*）锁定源码拉取、三端交叉编译与 node_modules 预编译包暂存工具：
// - 全部源码、对象缓存与产出动态库严格置于 BUILD_DIR（/tmp/kuaw-build），仓库内零二进制残留；
// - 支持 macOS（clang）、Windows（zig cc/c++ x86_64-windows-gnu）、Linux（zig cc/c++ x86_64/aarch64-linux-gnu.2.28）及 ASan+UBSan；
// - 编译期为 ThorVG 禁用 OpenMP 与后台线程池，为 Linux sokol_gfx 强制启用 SOKOL_FORCE_EGL（纯 Wayland 无 GLX 依赖）。
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import {
  cpSync,
  existsSync,
  mkdirSync,
  readdirSync,
  readFileSync,
  renameSync,
  rmSync,
  statSync,
  writeFileSync,
} from 'node:fs';
import { availableParallelism } from 'node:os';
import { basename, dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { audit, BUILD_DIR, sanitizerClang, sdkOf } from './build-native.mjs';
import { CLI_VERSION } from '../../packages/cli/src/workspace.ts';
import { pluginPlatformKey, pluginSharedExt } from '../../packages/cli/src/plugins.ts';

const NATIVE = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const SRC = join(BUILD_DIR, 'src');
const GEN = join(BUILD_DIR, 'gen');
const ENV = {
  ...process.env,
  ZIG_GLOBAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache'),
  ZIG_LOCAL_CACHE_DIR: join(BUILD_DIR, 'zig-cache'),
};

export const PHASE4_LOCK = {
  thorvg: { repo: 'thorvg/thorvg', version: '1.1.4', commit: '47658a80842f3b3182aded036190edf459beabe7' },
  md4c: { repo: 'mity/md4c', version: '0.5.3', commit: '472c417005c2c71b8617de4f7b8d6b30411d78f4' },
  litehtml: { repo: 'litehtml/litehtml', version: '0.10.0', commit: '9bc84b8b8d15a4e50f18b327aa30955048b441c2' },
  'tree-sitter': { repo: 'tree-sitter/tree-sitter', version: '0.27.3', commit: 'a1e07467b9bcfffe154936c496450ef0f7c0e80a' },
  'tree-sitter-ts': { repo: 'tree-sitter/tree-sitter-typescript', version: '0.23.2', commit: '75b3874edb2dc714fb1fd77a32013d0f8699989f' },
  sokol: { repo: 'floooh/sokol', version: '0.2026.0', commit: 'd29ee51555b373484b44c16c016dc177bfbc312d' },
  wgpu: { repo: 'gfx-rs/wgpu-native', tag: 'v29.0.1.1', commit: '6aed50955d934ac36049ba8d002034841633ae02' },
};

export const PHASE4_PLUGINS = ['canvas', 'markdown', 'htmlview', 'editor', 'lang_ts', 'gpu', 'webgpu'];

const PKG_NAME_OF = {
  canvas: '@kuaw-ext/canvas',
  markdown: '@kuaw-ext/markdown',
  htmlview: '@kuaw-ext/htmlview',
  editor: '@kuaw-ext/editor',
  lang_ts: '@kuaw-ext/lang-ts',
  gpu: '@kuaw-ext/gpu',
  webgpu: '@kuaw-ext/webgpu',
};

const sha = s => createHash('sha256').update(s).digest('hex').slice(0, 16);
let tmpSeq = 0;

function exec(cmd, args, env = {}, cwd) {
  return new Promise((ok, no) => {
    const p = spawn(cmd, args, { cwd, env: { ...ENV, ...env }, stdio: ['ignore', 'pipe', 'pipe'] });
    let out = '';
    p.stdout.on('data', d => (out += d));
    p.stderr.on('data', d => (out += d));
    p.on('error', e => no(Error(`${cmd}: ${e.message}`)));
    p.on('exit', c => (c === 0 ? ok(out) : no(Error(`${cmd} 退出码 ${c}\n${out}`))));
  });
}

const inflight = new Map();
function shared(key, fn) {
  if (!inflight.has(key)) inflight.set(key, fn().finally(() => inflight.delete(key)));
  return inflight.get(key);
}

async function fetchRepo(key, log = () => {}) {
  const meta = PHASE4_LOCK[key];
  const dir = join(SRC, key);
  const stamp = join(dir, '.commit');
  // 兼容先前手工解压但未写 .commit 的已有源码缓存目录
  const probeMap = {
    thorvg: 'src/bindings/capi/thorvg_capi.h',
    md4c: 'src/md4c.h',
    litehtml: 'include/litehtml.h',
    'tree-sitter': 'lib/include/tree_sitter/api.h',
    'tree-sitter-ts': 'typescript/src/parser.c',
    sokol: 'sokol_gfx.h',
  };
  if (existsSync(stamp) && readFileSync(stamp, 'utf8').trim() === meta.commit) return dir;
  if (!existsSync(stamp) && probeMap[key] && existsSync(join(dir, probeMap[key]))) {
    writeFileSync(stamp, meta.commit);
    return dir;
  }
  return shared(`src:${key}`, async () => {
    if (existsSync(stamp) && readFileSync(stamp, 'utf8').trim() === meta.commit) return dir;
    mkdirSync(SRC, { recursive: true });
    const part = join(SRC, `${key}-${process.pid}`);
    const tgz = `${part}.tar.gz`;
    rmSync(part, { recursive: true, force: true });
    mkdirSync(part, { recursive: true });
    log(`下载 ${meta.repo}@${meta.commit.slice(0, 7)}`);
    for (let i = 1; ; i++) {
      try {
        const r = await fetch(`https://codeload.github.com/${meta.repo}/tar.gz/${meta.commit}`);
        if (!r.ok) throw Error(`HTTP ${r.status}`);
        writeFileSync(tgz, Buffer.from(await r.arrayBuffer()));
        break;
      } catch (e) {
        if (i === 4) throw Error(`下载 ${meta.repo} 失败：${e.message}`);
      }
    }
    await exec('tar', ['xzf', basename(tgz), '-C', basename(part), '--strip-components', '1'], {}, SRC);
    writeFileSync(join(part, '.commit'), meta.commit);
    rmSync(tgz, { force: true });
    rmSync(dir, { recursive: true, force: true });
    renameSync(part, dir);
    return dir;
  });
}

function wgpuAssetName(target, arch) {
  if (target === 'macos') return arch === 'x64' ? 'wgpu-macos-x86_64-release.zip' : 'wgpu-macos-aarch64-release.zip';
  if (target === 'windows') return 'wgpu-windows-x86_64-gnu-release.zip';
  if (target === 'linux') return arch === 'arm64' ? 'wgpu-linux-aarch64-release.zip' : 'wgpu-linux-x86_64-release.zip';
  throw Error(`wgpu-native 暂未配置 ${target}-${arch} 预编译资产`);
}

async function downloadArchive(url, destFile, log = () => {}) {
  // 优先复用系统 curl 断点续传与系统代理，避免大体积 GitHub Releases 资产在单流 fetch 下卡顿
  try {
    await exec('curl', ['-fL', '--retry', '5', '--retry-delay', '2', '--connect-timeout', '15', '--speed-time', '20', '--speed-limit', '8192', '-C', '-', '-o', destFile, url]);
    if (existsSync(destFile) && statSync(destFile).size > 1024) return;
  } catch (e) {
    log(`curl 下载回退至流式 fetch：${e.message.split('\n')[0]}`);
  }
  let parts = [], got = 0;
  for (let tries = 1; ; tries++) {
    const ac = new AbortController();
    let timer;
    const feed = () => {
      clearTimeout(timer);
      timer = setTimeout(() => ac.abort(Error('15 秒无新数据，断点续传')), 15_000);
    };
    try {
      feed();
      const r = await fetch(url, { signal: ac.signal, headers: got ? { range: `bytes=${got}-` } : {} });
      if (!r.ok) throw Error(`HTTP ${r.status}`);
      if (r.status !== 206) { parts = []; got = 0; }
      for await (const c of r.body) { feed(); parts.push(c); got += c.length; }
      writeFileSync(destFile, Buffer.concat(parts));
      return;
    } catch (e) {
      if (tries === 6) throw Error(`下载 ${url} 失败：${e.message}`);
    } finally {
      clearTimeout(timer);
    }
  }
}

export async function fetchWgpuSdk(target = 'macos', arch = process.arch === 'arm64' ? 'arm64' : 'x64', log = () => {}) {
  const tag = PHASE4_LOCK.wgpu.tag;
  const asset = wgpuAssetName(target, arch);
  const dir = join(SRC, `wgpu-${tag}-${target}-${arch}`);
  const hdr = join(dir, 'include/webgpu/webgpu.h');
  if (existsSync(hdr)) return dir;
  return shared(`wgpu:${target}:${arch}`, async () => {
    if (existsSync(hdr)) return dir;
    mkdirSync(SRC, { recursive: true });
    const part = `${dir}.${process.pid}`;
    const zip = join(SRC, `${asset}.part`);
    rmSync(part, { recursive: true, force: true });
    mkdirSync(part, { recursive: true });
    const url = `https://github.com/${PHASE4_LOCK.wgpu.repo}/releases/download/${tag}/${asset}`;
    log(`下载 wgpu-native ${tag} (${asset})`);
    await downloadArchive(url, zip, log);
    if (process.platform === 'win32') {
      await exec('tar', ['-xf', basename(zip), '-C', basename(part)], {}, SRC);
    } else {
      await exec('unzip', ['-oq', basename(zip), '-d', basename(part)], {}, SRC);
    }
    rmSync(zip, { force: true });
    rmSync(dir, { recursive: true, force: true });
    renameSync(part, dir);
    return dir;
  });
}

/** 上游的预编译库里留着它自己构建机的目录（/Users/runner/.cargo/…），会原样进到我们的产物里，在 GitHub 的机器上还会和本机家目录撞名。等长替换掉，偏移都不变 */
function scrubUpstreamPaths(lib) {
  const out = lib.replace(/\.a$/, '.scrubbed.a');
  if (existsSync(out)) return out;
  const b = readFileSync(lib);
  for (const [from, to] of [['/Users/runner/', '/build/runner/'], ['\\Users\\runneradmin\\', '\\build\\runneradmin\\']]) {
    for (let i = b.indexOf(from, 0, 'latin1'); i >= 0; i = b.indexOf(from, i + from.length, 'latin1')) b.write(to, i, 'latin1');
  }
  writeFileSync(`${out}.${process.pid}`, b);
  renameSync(`${out}.${process.pid}`, out);
  return out;
}

function ensureThorvgConfig() {
  mkdirSync(join(GEN, 'thorvg'), { recursive: true });
  const cfg = join(GEN, 'thorvg/config.h');
  const content = [
    '#pragma once',
    '#define THORVG_VERSION_STRING "1.1.4"',
    '#define THORVG_CPU_ENGINE_SUPPORT 1',
    '#define THORVG_PARTIAL_RENDER_SUPPORT 1',
    '#define THORVG_SVG_LOADER_SUPPORT 1',
    '#define THORVG_LOTTIE_LOADER_SUPPORT 1',
    '#define THORVG_PNG_LOADER_SUPPORT 1',
    '#define THORVG_RAW_LOADER_SUPPORT 1',
    '#define THORVG_CAPI_BINDING_SUPPORT 1',
    '#define THORVG_FILE_IO_SUPPORT 1',
    '#ifndef WIN32_LEAN_AND_MEAN',
    '#define WIN32_LEAN_AND_MEAN 1',
    '#endif',
    '// 严禁开启 THORVG_THREAD_SUPPORT 与 THORVG_OPENMP_SUPPORT，消除额外渲染线程池开销',
    '',
  ].join('\n');
  if (!existsSync(cfg) || readFileSync(cfg, 'utf8') !== content) writeFileSync(cfg, content);
  return join(GEN, 'thorvg');
}

/** 从 sokol_gfx.h 提取其自带的 GL 常量与 _SG_GL_FUNCS 函数签名表，生成零外部 Mesa/X11 头依赖的 Linux Wayland EGL+GLES3 动态加载器头 */
function ensureLinuxEglGlHeader(sokolDir) {
  mkdirSync(GEN, { recursive: true });
  const out = join(GEN, 'sokol_linux_egl_gl.h');
  const sg = readFileSync(join(sokolDir, 'sokol_gfx.h'), 'utf8');
  const tStart = sg.indexOf('typedef unsigned int  GLenum;');
  const tEnd = sg.indexOf('#endif', tStart);
  const fStart = sg.indexOf('#define _SG_GL_FUNCS \\');
  const fEnd = sg.indexOf('\n\n', fStart);
  if (tStart < 0 || tEnd < 0 || fStart < 0 || fEnd < 0) {
    throw Error('sokol_gfx.h 内部 GL 定义段变化，无法提取 Linux EGL/GLES3 加载头');
  }
  const typedefsBlock = sg.slice(tStart, tEnd);
  const funcsMacro = sg.slice(fStart, fEnd);
  const code = `// 自动从 sokol_gfx.h 提取的 Linux 纯 Wayland (SOKOL_FORCE_EGL) + GLES3 零头文件依赖动态加载层
#pragma once
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>

#ifndef GL_APIENTRY
#define GL_APIENTRY
#endif

${typedefsBlock}

#ifndef GL_STENCIL_ATTACHMENT
#define GL_STENCIL_ATTACHMENT 0x8D20
#endif

#ifndef SG_GL_FUNCS_EXT
#define SG_GL_FUNCS_EXT \\
  _SG_XMACRO(glReadPixels, void, (GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void *pixels)) \\
  _SG_XMACRO(glFinish, void, (void)) \\
  _SG_XMACRO(glInvalidateFramebuffer, void, (GLenum target, GLsizei numAttachments, const GLenum *attachments))
#endif

${funcsMacro}

#define _SG_XMACRO(name, ret, args) typedef ret (GL_APIENTRY *PFN_##name) args; static PFN_##name _kuaw_pfn_##name = NULL;
_SG_GL_FUNCS
#undef _SG_XMACRO

// 用内联包装替代标识符直接引用函数指针（兼容 sokol_gfx.h 直接调用 glXxx(...)）
${[
  ...funcsMacro.matchAll(/_SG_XMACRO\((\w+)\s*,\s*([^,]+),\s*\(([^)]*)\)\)/g),
  [null, 'glReadPixels'],
  [null, 'glFinish'],
  [null, 'glInvalidateFramebuffer'],
]
  .map(([, name]) => `#define ${name} (*_kuaw_pfn_${name})`)
  .join('\n')}

static inline bool kuaw_linux_egl_load_gles3(void *(*get_proc)(const char *), void *gles2_handle) {
  bool ok = true;
#define _SG_XMACRO(name, ret, args) \\
  _kuaw_pfn_##name = (PFN_##name)(get_proc ? get_proc(#name) : NULL); \\
  if (!_kuaw_pfn_##name && gles2_handle) _kuaw_pfn_##name = (PFN_##name)dlsym(gles2_handle, #name);
  _SG_GL_FUNCS
#undef _SG_XMACRO
  return ok && _kuaw_pfn_glGenFramebuffers != NULL && _kuaw_pfn_glDrawArrays != NULL;
}
`;
  if (!existsSync(out) || readFileSync(out, 'utf8') !== code) writeFileSync(out, code);
  return out;
}

function listDirSources(dir, extRe) {
  return readdirSync(dir)
    .filter(f => extRe.test(f))
    .sort()
    .map(f => join(dir, f));
}

/**
 * 编译阶段 4 指定插件动态库（.dylib / .dll / .so）
 * @param {{ plugin: string, target?: 'macos'|'windows'|'linux', arch?: 'arm64'|'x64', sanitize?: boolean, outDir?: string, log?: (s: string) => void }} o
 */
export async function buildPhase4Plugin(o) {
  const { plugin, target = 'macos', sanitize = false, log = () => {} } = o;
  const win = target === 'windows';
  const linux = target === 'linux';
  const mac = target === 'macos';
  const arch = o.arch ?? (win ? 'x64' : process.arch === 'arm64' ? 'arm64' : 'x64');
  if (!PHASE4_PLUGINS.includes(plugin)) throw Error(`未知的阶段 4 插件 "${plugin}"`);
  if (sanitize && !mac) throw Error('sanitize 仅支持 macOS 目标');

  const zigTriple = win ? 'x86_64-windows-gnu' : `${arch === 'arm64' ? 'aarch64' : 'x86_64'}-linux-gnu.2.28`;
  const cc = (win || linux) ? 'zig' : sanitize ? sanitizerClang() : 'clang';
  const opt = sanitize ? '-O1' : '-Os';

  const base = win
    ? ['-target', zigTriple, opt, '-g0', '-DWIN32', '-DNDEBUG', '-ffunction-sections', '-fdata-sections', '-fno-sanitize=undefined', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables']
    : linux
      ? ['-target', zigTriple, opt, '-g0', '-fPIC', '-fvisibility=hidden', '-DNDEBUG', '-ffunction-sections', '-fdata-sections', '-fno-sanitize=undefined', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables']
      : [...sdkOf(cc), opt, '-fPIC', '-fvisibility=hidden', '-arch', arch === 'x64' ? 'x86_64' : 'arm64', '-mmacosx-version-min=13.0', '-DNDEBUG', '-ffunction-sections', '-fdata-sections', ...(!sanitize ? ['-fno-unwind-tables', '-fno-asynchronous-unwind-tables'] : [])];
  const sanFlags = sanitize ? ['-g', '-fno-omit-frame-pointer', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined'] : [];
  // 同一 C++ 动态库内所有编译单元必须保持一致的 ASan 插桩，否则 libc++ std::vector 容器边界注解不一致会误报 container-overflow
  const thirdPartySanFlags = sanitize ? ['-fno-omit-frame-pointer', '-fsanitize=address'] : [];

  const commonInc = [`-I${join(NATIVE, 'include')}`, `-I${join(NATIVE, 'ext')}`];
  const jobs = [];
  const extraLinkLibs = [];
  const extraLinkFiles = [];
  let needsCxxLink = false;
  let lockStamp = '';

  if (plugin === 'markdown') {
    const mdDir = await fetchRepo('md4c', log);
    lockStamp = PHASE4_LOCK.md4c.commit;
    const inc = [...commonInc, `-I${join(mdDir, 'src')}`];
    jobs.push(['ext_markdown', join(NATIVE, 'ext/markdown/ext_markdown.c'), ['-std=gnu11', '-Wall', '-Wextra', '-Werror', ...inc], true]);
    for (const f of ['md4c.c', 'md4c-html.c', 'entity.c']) {
      jobs.push([`md_${basename(f, '.c')}`, join(mdDir, 'src', f), ['-std=gnu99', '-w', ...inc], false]);
    }
  } else if (plugin === 'htmlview') {
    needsCxxLink = true;
    const lhDir = await fetchRepo('litehtml', log);
    lockStamp = PHASE4_LOCK.litehtml.commit;
    const inc = [
      ...commonInc,
      `-I${join(lhDir, 'include')}`,
      `-I${join(lhDir, 'include/litehtml')}`,
      `-I${join(lhDir, 'src/gumbo/include')}`,
      `-I${join(lhDir, 'src/gumbo/include/gumbo')}`,
    ];
    jobs.push(['ext_htmlview', join(NATIVE, 'ext/htmlview/ext_htmlview.cpp'), ['-std=c++17', '-Wall', '-Wextra', '-Werror', ...inc], true]);
    for (const f of listDirSources(join(lhDir, 'src'), /\.cpp$/)) {
      jobs.push([`lh_${basename(f, '.cpp')}`, f, ['-std=c++17', '-w', ...inc], false]);
    }
    for (const f of listDirSources(join(lhDir, 'src/gumbo'), /\.c$/)) {
      jobs.push([`gb_${basename(f, '.c')}`, f, ['-std=gnu99', '-w', ...inc], false]);
    }
  } else if (plugin === 'canvas') {
    needsCxxLink = true;
    const tvgDir = await fetchRepo('thorvg', log);
    const cfgDir = ensureThorvgConfig();
    lockStamp = PHASE4_LOCK.thorvg.commit + ':cfg1';
    const S = p => join(tvgDir, p);
    const inc = [
      ...commonInc,
      `-I${cfgDir}`,
      `-I${S('inc')}`,
      `-I${S('src/bindings/capi')}`,
      `-I${S('src/common')}`,
      `-I${S('src/renderer')}`,
      `-I${S('src/renderer/cpu_engine')}`,
      `-I${S('src/modules/raw')}`,
      `-I${S('src/modules/png/static')}`,
      `-I${S('src/modules/svg')}`,
      `-I${S('src/modules/lottie')}`,
      `-I${S('src/modules/lottie/rapidjson')}`,
    ];
    const tvgDefs = ['-DTVG_STATIC=1', ...(win ? ['-DNOMINMAX'] : [])];
    jobs.push(['ext_canvas', join(NATIVE, 'ext/canvas/ext_canvas.cpp'), ['-std=c++17', '-fno-exceptions', '-fno-rtti', '-Wall', '-Wextra', '-Werror', ...tvgDefs, ...inc], true]);
    for (const sub of ['src/common', 'src/renderer', 'src/renderer/cpu_engine', 'src/modules/raw', 'src/modules/png/static', 'src/modules/svg', 'src/modules/lottie', 'src/bindings/capi']) {
      for (const f of listDirSources(S(sub), /\.cpp$/)) {
        jobs.push([`tvg_${basename(f, '.cpp')}`, f, ['-std=c++14', '-fno-exceptions', '-fno-rtti', '-w', ...tvgDefs, ...inc], false]);
      }
    }
  } else if (plugin === 'editor') {
    const tsDir = await fetchRepo('tree-sitter', log);
    lockStamp = PHASE4_LOCK['tree-sitter'].commit;
    const inc = [...commonInc, `-I${join(tsDir, 'lib/include')}`, `-I${join(tsDir, 'lib/src')}`];
    jobs.push(['ext_editor', join(NATIVE, 'ext/editor/ext_editor.c'), ['-std=gnu11', '-Wall', '-Wextra', '-Werror', ...inc], true]);
    jobs.push(['ts_lib', join(tsDir, 'lib/src/lib.c'), ['-std=gnu11', '-w', '-D_POSIX_C_SOURCE=200112L', '-D_DEFAULT_SOURCE', ...inc], false]);
  } else if (plugin === 'lang_ts') {
    const tsTsDir = await fetchRepo('tree-sitter-ts', log);
    lockStamp = PHASE4_LOCK['tree-sitter-ts'].commit;
    const inc = [...commonInc, `-I${join(tsTsDir, 'typescript/src')}`];
    jobs.push(['ext_lang_ts', join(NATIVE, 'ext/lang_ts/ext_lang_ts.c'), ['-std=gnu11', '-Wall', '-Wextra', '-Werror', ...inc], true]);
    jobs.push(['tsts_parser', join(tsTsDir, 'typescript/src/parser.c'), ['-std=gnu11', '-fvisibility=default', '-w', ...inc], false]);
    jobs.push(['tsts_scanner', join(tsTsDir, 'typescript/src/scanner.c'), ['-std=gnu11', '-w', ...inc], false]);
  } else if (plugin === 'gpu') {
    const sokolDir = await fetchRepo('sokol', log);
    lockStamp = PHASE4_LOCK.sokol.commit;
    const inc = [...commonInc, `-I${sokolDir}`];
    if (mac) {
      jobs.push(['ext_gpu', join(NATIVE, 'ext/gpu/ext_gpu.c'), ['-x', 'objective-c', '-fobjc-arc', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Werror', '-DSOKOL_METAL', ...inc], true]);
      extraLinkLibs.push('-framework', 'Metal', '-framework', 'Foundation', '-framework', 'QuartzCore');
    } else if (win) {
      jobs.push(['ext_gpu', join(NATIVE, 'ext/gpu/ext_gpu.c'), ['-std=gnu11', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Werror', '-DSOKOL_D3D11', ...inc], true]);
      extraLinkLibs.push('-ld3d11', '-ldxgi', '-ld3dcompiler_47');
    } else {
      const eglHdr = ensureLinuxEglGlHeader(sokolDir);
      jobs.push(['ext_gpu', join(NATIVE, 'ext/gpu/ext_gpu.c'), ['-std=gnu11', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Werror', '-DSOKOL_GLES3', '-DSOKOL_FORCE_EGL', '-DSOKOL_EXTERNAL_GL_LOADER', `-DKUAW_LINUX_EGL_GL_H="${eglHdr.replaceAll('\\', '/')}"`, ...inc], true]);
    }
  } else if (plugin === 'webgpu') {
    needsCxxLink = true;
    const wgpuDir = await fetchWgpuSdk(target, arch, log);
    lockStamp = PHASE4_LOCK.wgpu.commit;
    const inc = [...commonInc, `-I${join(wgpuDir, 'include')}`, `-I${join(wgpuDir, 'include/webgpu')}`];
    jobs.push(['ext_webgpu', join(NATIVE, 'ext/webgpu/ext_webgpu.c'), ['-std=gnu11', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Werror', ...inc], true]);
    const staticA = join(wgpuDir, 'lib/libwgpu_native.a');
    if (!existsSync(staticA)) throw Error(`wgpu-native SDK 缺少静态库 ${staticA}`);
    extraLinkFiles.push(scrubUpstreamPaths(staticA));
    if (mac) {
      extraLinkLibs.push('-framework', 'Metal', '-framework', 'QuartzCore', '-framework', 'Foundation', '-framework', 'CoreGraphics', '-lobjc');
    } else if (win) {
      extraLinkLibs.push('-ld3d12', '-ld3d11', '-ldxgi', '-ld3dcompiler_47', '-lws2_32', '-luserenv', '-lbcrypt', '-lntdll', '-lopengl32', '-lgdi32', '-lole32', '-loleaut32', '-lpropsys');
    }
  }

  const tag = `${target}-${arch}${sanitize ? '-asan' : ''}`;
  const objDir = join(BUILD_DIR, 'obj', `phase4-${tag}`);
  mkdirSync(objDir, { recursive: true });
  const hdrSalt = readFileSync(join(NATIVE, 'include/kuaw_ext.h'), 'utf8') + readFileSync(join(NATIVE, 'ext/ext_num.h'), 'utf8');

  const objs = jobs.map(([n, src, flags, own]) => {
    const args = [...base, ...(own ? sanFlags : thirdPartySanFlags), ...flags];
    const key = sha([cc, ...args, own ? readFileSync(src, 'utf8') + hdrSalt : lockStamp].join('\0'));
    return { n, src, args, obj: join(objDir, `${plugin}_${n}.${key}.o`) };
  });

  const todo = objs.filter(j => !existsSync(j.obj));
  const worker = async () => {
    for (let j; (j = todo.shift()); ) {
      const tmp = `${j.obj}.${process.pid}-${++tmpSeq}.o`;
      const sub = (win || linux) ? [j.src.endsWith('.cpp') ? 'c++' : 'cc'] : [];
      await exec(cc, [...sub, ...j.args, '-c', j.src, '-o', tmp]);
      renameSync(tmp, j.obj);
    }
  };
  await Promise.all(Array.from({ length: Math.max(2, Math.min(8, availableParallelism() - 1)) }, worker));

  const outDir = resolve(o.outDir ?? join(BUILD_DIR, 'phase4', tag));
  mkdirSync(outDir, { recursive: true });
  const ext = pluginSharedExt(target);
  const fileName = win ? `kuaw_ext_${plugin}${ext}` : `libkuaw_ext_${plugin}${ext}`;
  const out = join(outDir, fileName);
  const allInputs = [...objs.map(j => j.obj), ...extraLinkFiles];

  if (win) {
    mkdirSync(GEN, { recursive: true });
    const defFile = join(GEN, `exp-${plugin}.def`);
    const defSyms = plugin === 'lang_ts' ? '  kuaw_ext_entry\n  tree_sitter_typescript\n' : '  kuaw_ext_entry\n';
    writeFileSync(defFile, `LIBRARY ${fileName}\nEXPORTS\n${defSyms}`);
    await exec('zig', [needsCxxLink ? 'c++' : 'cc', '-target', zigTriple, '-shared', opt, '-s', '-Wl,--gc-sections', defFile, ...allInputs, ...extraLinkLibs, '-o', out]);
    const pdb = out.replace(/\.dll$/i, '.pdb');
    if (existsSync(pdb)) rmSync(pdb, { force: true });
  } else if (linux) {
    mkdirSync(GEN, { recursive: true });
    const mapFile = join(GEN, `exp-${plugin}.map`);
    const syms = plugin === 'lang_ts' ? 'kuaw_ext_entry; tree_sitter_typescript;' : 'kuaw_ext_entry;';
    writeFileSync(mapFile, `{ global: ${syms} local: *; };\n`);
    await exec('zig', [needsCxxLink ? 'c++' : 'cc', '-target', zigTriple, '-shared', '-fPIC', opt, '-s', '-Wl,--gc-sections', `-Wl,--version-script=${mapFile}`, ...allInputs, ...extraLinkLibs, '-ldl', '-lpthread', '-lm', '-o', out]);
  } else {
    const linkDriver = needsCxxLink ? (cc.endsWith('clang') ? `${cc}++` : 'clang++') : cc;
    const expFlags = sanitize
      ? []
      : ['-Wl,-exported_symbol,_kuaw_ext_entry', ...(plugin === 'lang_ts' ? ['-Wl,-exported_symbol,_tree_sitter_typescript'] : [])];
    await exec(linkDriver, [
      ...base,
      ...sanFlags.filter(a => a !== '-g'),
      '-dynamiclib',
      '-Wl,-dead_strip',
      '-Wl,-install_name,@rpath/' + fileName,
      ...expFlags,
      ...allInputs,
      ...extraLinkLibs,
      ...(needsCxxLink ? ['-lc++'] : []),
      '-o',
      out,
    ]);
    if (!sanitize) {
      await exec('strip', ['-x', out]);
      await exec('codesign', ['-s', '-', '-f', out]);
    }
  }
  return { plugin, pkgName: PKG_NAME_OF[plugin], target, arch, out, fileName, bytes: statSync(out).size };
}

/**
 * 将已编译的阶段 4 官方动态插件按标准 npm optionalDependencies 结构暂存进指定项目的 node_modules，
 * 供零编译器前端沙箱直接通过 kuaw dev / kuaw pack / kuaw release 自动发现并封包。
 */
export async function stagePhase4Packages(nodeModulesDir, o = {}) {
  const target = o.target ?? 'macos';
  const arch = o.arch ?? (target === 'windows' ? 'x64' : process.arch === 'arm64' ? 'arm64' : 'x64');
  const plugins = o.plugins ?? PHASE4_PLUGINS;
  const platKey = pluginPlatformKey(target, arch);
  const built = await Promise.all(
    plugins.map(plugin => buildPhase4Plugin({ plugin, target, arch, sanitize: Boolean(o.sanitize), log: o.log })),
  );
  const staged = [];
  for (const b of built) {
    const short = b.pkgName.split('/')[1];
    const platPkgName = `@kuaw-ext/${short}-${platKey}`;
    const mainDir = join(nodeModulesDir, '@kuaw-ext', short);
    const platDir = join(nodeModulesDir, '@kuaw-ext', `${short}-${platKey}`);
    mkdirSync(mainDir, { recursive: true });
    mkdirSync(platDir, { recursive: true });
    cpSync(b.out, join(platDir, b.fileName));
    writeFileSync(
      join(platDir, 'package.json'),
      JSON.stringify(
        {
          name: platPkgName,
          version: CLI_VERSION,
          type: 'module',
          main: `./${b.fileName}`,
          os: [target === 'macos' ? 'darwin' : target === 'windows' ? 'win32' : 'linux'],
          cpu: [arch],
        },
        null,
        2,
      ) + '\n',
    );
    const repoPkgDir = join(NATIVE, '..', 'packages', `ext-${short.replace('_', '-')}`);
    const jsEntry = existsSync(join(repoPkgDir, 'src/index.ts')) ? join(repoPkgDir, 'src/index.ts') : null;
    if (jsEntry) {
      cpSync(join(repoPkgDir, 'src'), join(mainDir, 'src'), { recursive: true });
    } else {
      writeFileSync(join(mainDir, 'index.mjs'), 'export {};\n');
    }
    const mainPkgPath = join(mainDir, 'package.json');
    const prevMainPkg = existsSync(mainPkgPath) ? JSON.parse(readFileSync(mainPkgPath, 'utf8')) : {};
    const mergedOptDeps = { ...(prevMainPkg.optionalDependencies ?? {}), [platPkgName]: CLI_VERSION };
    const mergedPlatforms = {
      ...(prevMainPkg.kuawPlugin?.platforms ?? {}),
      [platKey]: platPkgName,
    };
    writeFileSync(
      join(mainDir, 'package.json'),
      JSON.stringify(
        {
          name: b.pkgName,
          version: CLI_VERSION,
          type: 'module',
          sideEffects: false,
          exports: jsEntry ? { '.': './src/index.ts' } : { '.': './index.mjs' },
          optionalDependencies: mergedOptDeps,
          kuawPlugin: {
            name: b.plugin,
            abi: 1,
            entry: 'kuaw_ext_entry',
            platforms: mergedPlatforms,
          },
        },
        null,
        2,
      ) + '\n',
    );
    staged.push({ ...b, platKey, platPkgName });
  }
  return staged;
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const [cmd, ...rest] = process.argv.slice(2);
  const val = f => (rest.includes(f) ? rest[rest.indexOf(f) + 1] : undefined);
  const target = val('--target') ?? 'macos';
  const arch = val('--arch') ?? (target === 'windows' ? 'x64' : process.arch === 'arm64' ? 'arm64' : 'x64');
  const sanitize = rest.includes('--sanitize');
  if (cmd === 'fetch-wgpu') {
    const dir = await fetchWgpuSdk(target, arch, console.log);
    console.log(`wgpu SDK 已就绪：${dir}`);
  } else if (cmd === 'build') {
    const list = val('--plugins')?.split(',').filter(Boolean) ?? PHASE4_PLUGINS;
    for (const plugin of list) {
      const r = await buildPhase4Plugin({ plugin, target, arch, sanitize, log: console.log });
      const a = sanitize ? { bad: [], leak: false } : audit(r.out);
      console.log(`${r.pkgName} (${target}-${arch}${sanitize ? ' ASan' : ''}): ${(r.bytes / 1024).toFixed(1)} KB | bad=${a.bad.length} leak=${a.leak}`);
    }
  } else {
    throw Error('用法：node native/scripts/phase4-exts.mjs fetch-wgpu|build [--target macos|windows|linux] [--arch arm64|x64] [--plugins ...] [--sanitize]');
  }
}
