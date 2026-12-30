// @kuaw-ext/gpu：基于 sokol_gfx.h（Zlib）的跨平台原生 Metal / D3D11 / Wayland-EGL 硬件着色器画布封装。
import { defineComponent, h, onBeforeUnmount, onMounted, shallowRef, watch, type PropType } from '@vue/runtime-core';
import { batch, callExtension, callExtensionSync, onExtensionEvent } from '@kuaw/runtime';
import type { BaseProps, InputHandle } from '@kuaw/vue';

export interface GpuBackendInfo {
  readonly engine: 'sokol_gfx';
  readonly available: boolean;
  readonly backend: 'metal' | 'd3d11' | 'egl-gles3' | 'none' | string;
  readonly device: string;
  readonly forceEgl: boolean;
}

export interface GpuCreateOptions {
  width?: number;
  height?: number;
  dpr?: number;
}

export interface GpuSceneParams {
  rotY?: number;
  rotX?: number;
  clearR?: number;
  clearG?: number;
  clearB?: number;
  clearA?: number;
}

export interface GpuRenderResult {
  readonly ok: boolean;
  readonly frames: number;
  readonly shadedPixels: number;
  readonly renderMs: number;
}

export interface GpuPointerEvent {
  readonly gpuId: number;
  readonly phase: number;
  readonly button: number;
  readonly x: number;
  readonly y: number;
  readonly mods: number;
}

export function gpuInfo(): GpuBackendInfo {
  const r = callExtensionSync('gpu', 'info');
  return JSON.parse(r.text) as GpuBackendInfo;
}

export class GpuController {
  readonly gpuId: number;
  readonly backend: string;
  readonly width: number;
  readonly height: number;
  readonly dpr: number;
  private _destroyed = false;
  private readonly _offEvent: () => void;
  private readonly _pointerListeners = new Set<(ev: GpuPointerEvent) => void>();

  constructor(options?: GpuCreateOptions) {
    this.width = Math.max(16, Math.round(options?.width ?? 320));
    this.height = Math.max(16, Math.round(options?.height ?? 240));
    this.dpr = Math.max(0.5, options?.dpr ?? 1);
    const r = callExtensionSync(
      'gpu',
      'create',
      JSON.stringify({ width: this.width, height: this.height, dpr: this.dpr }),
    );
    const parsed = JSON.parse(r.text) as { gpuId: number; backend: string };
    this.gpuId = parsed.gpuId;
    this.backend = parsed.backend;
    this._offEvent = onExtensionEvent('gpu', (ev, data) => {
      if (ev !== 'pointer' || !data || typeof data !== 'object') return;
      const p = data as GpuPointerEvent;
      if (p.gpuId !== this.gpuId) return;
      for (const fn of [...this._pointerListeners]) fn(p);
    });
  }

  attach(nodeId: number): void {
    if (this._destroyed || !nodeId) return;
    batch.commit();
    callExtensionSync('gpu', 'attach', JSON.stringify({ gpuId: this.gpuId, nodeId }));
  }

  onPointer(listener: (ev: GpuPointerEvent) => void): () => void {
    this._pointerListeners.add(listener);
    return () => { this._pointerListeners.delete(listener); };
  }

  async renderScene(params?: GpuSceneParams): Promise<GpuRenderResult> {
    if (this._destroyed) throw Error('GpuController 已销毁');
    const r = await callExtension('gpu', 'renderScene', JSON.stringify({ gpuId: this.gpuId, ...params }));
    return JSON.parse(r.text) as GpuRenderResult;
  }

  renderSceneSync(params?: GpuSceneParams): GpuRenderResult {
    if (this._destroyed) throw Error('GpuController 已销毁');
    const r = callExtensionSync('gpu', 'renderSceneSync', JSON.stringify({ gpuId: this.gpuId, ...params }));
    return JSON.parse(r.text) as GpuRenderResult;
  }

  /** 读取当前帧离屏 RGBA 字节数组（每像素 4 字节 [R, G, B, A]） */
  readPixels(): Uint8Array {
    const r = callExtensionSync('gpu', 'readPixels', JSON.stringify({ gpuId: this.gpuId }));
    return r.buffer ? new Uint8Array(r.buffer) : new Uint8Array(0);
  }

  destroy(): void {
    if (this._destroyed) return;
    this._destroyed = true;
    this._offEvent();
    this._pointerListeners.clear();
    try {
      callExtensionSync('gpu', 'destroy', JSON.stringify({ gpuId: this.gpuId }));
    } catch {}
  }
}

export interface GpuSurfaceProps extends Omit<BaseProps, 'onClick' | 'onDrag'> {
  width?: number;
  height?: number;
  dpr?: number;
  rotY?: number;
  rotX?: number;
  onFrame?: (res: GpuRenderResult) => void;
  onPointer?: (ev: GpuPointerEvent) => void;
}

const GpuSurfaceImpl = /* @__PURE__ */ defineComponent({
  name: 'GpuSurface',
  props: {
    width: { type: Number, default: 320 },
    height: { type: Number, default: 240 },
    dpr: { type: Number, default: 1 },
    rotY: { type: Number, default: 0.65 },
    rotX: { type: Number, default: 0.42 },
    onFrame: { type: Function as PropType<(res: GpuRenderResult) => void>, default: undefined },
    onPointer: { type: Function as PropType<(ev: GpuPointerEvent) => void>, default: undefined },
  },
  setup(p, { attrs, expose }) {
    const box = shallowRef<(InputHandle & { id: number }) | null>(null);
    const ctrl = new GpuController({ width: p.width, height: p.height, dpr: p.dpr });
    ctrl.onPointer(ev => p.onPointer?.(ev));
    const draw = async () => {
      const res = await ctrl.renderScene({ rotY: p.rotY, rotX: p.rotX });
      p.onFrame?.(res);
    };
    onMounted(() => {
      if (box.value) ctrl.attach(box.value.id);
      void draw();
    });
    watch(() => [p.rotY, p.rotX], () => { void draw(); });
    onBeforeUnmount(() => ctrl.destroy());
    expose({
      controller: ctrl,
      renderScene: (params?: GpuSceneParams) => ctrl.renderScene(params),
      readPixels: () => ctrl.readPixels(),
    });
    return () => h('surface', { ...attrs, ref: box });
  },
});

export const GpuSurface = GpuSurfaceImpl as unknown as new () => { $props: GpuSurfaceProps };
