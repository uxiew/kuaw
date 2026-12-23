// 开发态才有：把新编译的组件换进正在跑的界面，不关窗口、不丢状态。对接 Vue 官方的 __VUE_HMR_RUNTIME__。
import type { Component } from '@vue/runtime-core';
import { banner, clearRoot, mounted, setErrorSink } from './renderer.ts';

declare const __VUE_HMR_RUNTIME__: { rerender(id: string, render?: Function): void; reload(id: string, comp: any): void };
type Module = Record<string, any>;
const live = new Map<string, Map<string, { proxy: any; now: any }>>();
const isFn = (v: unknown, name: string) => typeof v === 'function' && /^[A-Z]/.test(name === 'default' ? (v as Function).name || 'A' : name);
const isComp = (v: any) => !!v && typeof v === 'object' && (typeof v.setup === 'function' || typeof v.render === 'function');

/** 模块第一次执行时登记它导出的组件。函数式组件换成一层壳：壳不变，里面的函数可以换 */
export function track(file: string, m: Module): Module {
  const out: Module = {}, all = new Map<string, { proxy: any; now: any }>();
  live.set(file, all);
  for (const k of Object.keys(m)) {
    const v = m[k], id = `${file}#${k}`;
    if (isFn(v, k)) {
      const e = { now: v, proxy: null as any };
      e.proxy = Object.assign((props: any, ctx: any) => e.now(props, ctx), v, { __hmrId: id, displayName: v.displayName || v.name });
      all.set(k, e);
      out[k] = e.proxy;
    } else {
      if (isComp(v)) { v.__hmrId = id; all.set(k, { proxy: v, now: v }); }
      out[k] = v;
    }
  }
  return out;
}
/** 换上新版本。返回 false 表示光换组件不够（导出了别的东西，或增删了导出），要整个应用重来 */
export function swap(file: string, m: Module, templateOnly: boolean): boolean {
  const all = live.get(file);
  if (!all || Object.keys(m).length !== all.size || Object.keys(m).some(k => !all.has(k))) return false;
  for (const [k, e] of all) if (isFn(m[k], k) !== (typeof e.now === 'function')) return false;
  for (const [k, e] of all) {
    const v = m[k], id = `${file}#${k}`;
    if (typeof v === 'function') { e.now = v; __VUE_HMR_RUNTIME__.rerender(id); } // 重新渲染用到它的地方，父组件状态不动
    else {
      v.__hmrId = id;
      if (templateOnly) __VUE_HMR_RUNTIME__.rerender(id, v.render); // 只改了模板：组件自己的状态也保留
      else __VUE_HMR_RUNTIME__.reload(id, v);
    }
  }
  return true;
}
/** 整个应用卸掉，好重新执行入口 */
export function teardown() {
  for (const a of [...mounted()]) try { a.unmount(); } catch (e) { console.error(e); }
  live.clear();
  clearRoot();
}

const brief = (e: unknown) => (e instanceof Error ? `${e.name}: ${e.message}` : String(e));
export function showError(title: string, detail: string) { banner(`${title}\n${detail.split('\n').slice(0, 6).join('\n')}`); }
export const clearError = () => banner(null);
export function catchErrors() { // 出错不退出：终端打印带源码行号的堆栈，窗口顶部挂一条
  const on = (e: unknown) => { console.error(e); try { showError('运行时出错（详细堆栈在终端）', brief(e)); } catch {} };
  setErrorSink(on);
  process.on('uncaughtException', on);
  process.on('unhandledRejection', on);
  return on;
}
export type { Component };
