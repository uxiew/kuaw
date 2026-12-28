// 打包时把 'vue' 指到这里：官方 runtime-core 原样导出，只补浏览器版才有的几个名字。
// 所以 Pinia、VueUse 这类只用到核心接口的库不用改就能跑。
import type { FunctionalComponent } from '@vue/runtime-core';
export * from '@vue/runtime-core';
export { createApp } from './index.ts';
export { render, vModelText, vShow } from './renderer.ts';
// 这三个只给编译产物用，见 packages/cli/src/blueprint.ts
export { blueprintClass, blueprintStyle } from './renderer.ts';
export { defineStaticBlueprint } from '@kuaw/runtime';
type Fn = (...a: any[]) => any;
/** 只有 .stop 有意义，其余修饰符是浏览器概念 */
export const withModifiers = (fn: Fn, mods: string[]): Fn => (mods.includes('stop') ? (e: any, ...a: any[]) => { e?.stopPropagation?.(); return fn(e, ...a); } : fn);
export const withKeys = (fn: Fn): Fn => fn;
export { Transition } from './transition.ts';
/** 列表的进出场和换位没有做，只保证内容能显示 */
export const TransitionGroup: FunctionalComponent = (_, { slots }) => slots.default?.();
