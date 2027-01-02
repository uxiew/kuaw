// kuaw build：从 C 源码全量编译，JS 包直接编进程序里。要静态编入 C 扩展时只能走这条路，其余情况用 kuaw pack 更快。
import { mkdirSync, readFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { buildNative, resolveExtensions } from '../../../native/scripts/build-native.mjs';
import { detectAndroidNdkDir } from './android/toolchain.ts';
import { audit } from './binary-audit.ts';
import { bundleApp, loweredNote, normalizeJsEngine, readApp } from './compiler.ts';
import type { PackTarget, TargetArch } from './packer.ts';
import { BUILD_DIR, DIST } from './workspace.ts';

export type BuildTarget = PackTarget | 'ios' | 'android';
const LIMIT: Record<BuildTarget, number> = { macos: 1.2, windows: 1.5, linux: 1.2, ios: 4.0, android: 1.5 }; // 默认无扩展微内核体积红线（MB）

export function extBudgetMb(resolved: { id: string }[], target: BuildTarget): number {
  // 终端扩展的大头是 libghostty-vt：macOS 上约 0.8 MB；Linux / Windows 约 1.45 MB，因为 x64 代码更大，还要自带一份系统库以外的运行时
  const pty = target === 'macos' ? 1 : target === 'linux' || target === 'windows' ? 1.65 : 0.15;
  return resolved.reduce((mb, e) => mb + (e.id === 'sqlite' ? 0.95 : e.id === 'wasm' ? 0.32 : e.id === 'pty' ? pty : 0.15), 0);
}

/** 从 C 源码编出单文件或原生库，返回产物路径 */
export async function build(
  dir: string,
  target: BuildTarget,
  archOpt?: TargetArch,
  out?: string,
  cliExts: readonly string[] = [],
  jsOpt?: string,
): Promise<string> {
  const app = readApp(dir), t = performance.now();
  const jsEngine = jsOpt ? normalizeJsEngine(jsOpt) : app.js;
  const mergedExts = [...app.extensions, ...cliExts, ...(target === 'android' && app.android.plugins.length ? ['kotlin'] : [])];
  const resolvedExts = resolveExtensions(mergedExts, app.dir);
  const arch: TargetArch = target === 'windows' ? 'x64' : (archOpt ?? ((target === 'ios' || target === 'android') ? 'arm64' : process.arch === 'arm64' ? 'arm64' : 'x64'));
  mkdirSync(DIST, { recursive: true });
  const ext = target === 'windows' ? '.exe' : target === 'ios' ? '.a' : target === 'android' ? '.so' : '';
  const tag = target === 'windows' ? 'win' : target;
  out = resolve(out ?? join(DIST, `${target === 'android' ? 'libkuaw-' : 'kuaw-'}${app.name}-${tag}-${arch}${ext}`));
  const js = await bundleApp(app, join(BUILD_DIR, 'gen', `${app.name}-${process.pid}-${target}-${arch}.mjs`)), t1 = performance.now();
  console.log(`JS 包 ${js.bytes} 字节（${Object.entries(js.by).map(([k, v]) => `${k} ${v}`).join('，')}）${loweredNote(js.lowered)}，${Math.round(t1 - t)} ms`);
  if (jsEngine !== 'qjs') console.log(`JS 引擎驱动：${jsEngine === 'jsc' ? 'JavaScriptCore（系统零体积 + macOS FTL JIT）' : 'Node-API（外部 libnode Sidecar）'}`);
  if (resolvedExts.length) console.log(`静态编入原生 C 扩展（${resolvedExts.length} 个）：${resolvedExts.map(e => e.id).join(', ')}`);
  const r = await buildNative({ target, arch, kind: 'app', bundle: js.outfile, js: jsEngine, exts: mergedExts, extBaseDir: app.dir, out, window: app, ndk: target === 'android' ? detectAndroidNdkDir() : undefined, log: console.log });
  console.log(`原生部分编译 ${r.compiled} 个文件（复用 ${r.reused}）${r.compileMs} ms，链接 ${r.linkMs} ms，中间文件 ${r.objBytes} 字节`);
  if (target === 'ios') {
    console.log(`${out}\n${r.bytes} 字节（iOS 静态库），总共 ${((performance.now() - t) / 1000).toFixed(1)} 秒`);
    return out;
  }
  const limitMb = +(LIMIT[target] + extBudgetMb(resolvedExts, target)).toFixed(2);
  const a = audit(out, readFileSync(js.outfile)), max = limitMb * 1024 * 1024;
  const bad = [
    a.bad.length && `依赖了非系统库 ${a.bad.join('、')}`,
    a.leak && '混进了本机家目录路径',
    a.bytes >= max && `体积超过 ${limitMb} MB`,
    target === 'android' && (a.pageAlign ?? 0) < 16384 && `ELF PT_LOAD 页对齐 ${a.pageAlign} < 16384（不满足 Android 15+ 16KB 页要求）`,
  ].filter(Boolean);
  console.log(`依赖 ${a.libs.length} 个${bad.length ? '' : '，全部系统自带'}：${a.libs.map(l => l.split('/').at(-1)).join(' ')}`);
  console.log(`${out}\n${a.bytes} 字节（${(a.bytes / 1024 / 1024).toFixed(2)} MB，上限 ${limitMb} MB），总共 ${((performance.now() - t) / 1000).toFixed(1)} 秒`);
  if (bad.length) throw Error(bad.join('；'));
  return out;
}
