// 组件在哪个窗口里。弹层挂到哪、快捷键归谁、useViewport 给哪个窗口的大小，都看它。
// 单独一个文件：viewport、hotkeys 都要用，而它们又被 renderer 引用，写在 window.ts 里会绕成圈，还会把 <Window> 带进每个应用。
import { getCurrentInstance, inject, type InjectionKey } from '@vue/runtime-core';
import type { HostNode } from './renderer.ts';

/** node 是窗口节点，null = 主窗口。在建窗口节点那一刻就填好，早于子组件渲染 */
export interface WindowScope { node: HostNode | null }
export const MAIN_WINDOW: WindowScope = { node: null };
export const WINDOW_SCOPE: InjectionKey<WindowScope> = Symbol('kuaw-window');
export const useWindowScope = (): WindowScope => (getCurrentInstance() ? inject(WINDOW_SCOPE, MAIN_WINDOW) : MAIN_WINDOW);
