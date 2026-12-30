// @kuaw-ext/webgpu：基于标准 webgpu.h C ABI（wgpu-native v29.0.1.1）的原生 WebGPU 3D 与通用计算封装。
// - 内置进程级 Dawn/wgpu 实例单例哨兵校验（checkWebGpuSingleton）；
// - Apple Metal 半透明合成默认锁定 Premultiplied Alpha（WGPUCompositeAlphaMode_Premultiplied）；
// - 同时提供紧凑控制器 WebGpuController、<WebGpuSurface> 组件及标准 navigator.gpu 全局注入（installWebGpuGlobals）。
import { defineComponent, h, onBeforeUnmount, onMounted, shallowRef, watch, type PropType } from '@vue/runtime-core';
import { batch, callExtension, callExtensionSync } from '@kuaw/runtime';
import type { BaseProps, InputHandle } from '@kuaw/vue';

export const GPUBufferUsage = {
  MAP_READ: 0x0001,
  MAP_WRITE: 0x0002,
  COPY_SRC: 0x0004,
  COPY_DST: 0x0008,
  INDEX: 0x0010,
  VERTEX: 0x0020,
  UNIFORM: 0x0040,
  STORAGE: 0x0080,
  INDIRECT: 0x0100,
  QUERY_RESOLVE: 0x0200,
} as const;

export const GPUMapMode = {
  READ: 0x0001,
  WRITE: 0x0002,
} as const;

export const GPUTextureUsage = {
  COPY_SRC: 0x01,
  COPY_DST: 0x02,
  TEXTURE_BINDING: 0x04,
  STORAGE_BINDING: 0x08,
  RENDER_ATTACHMENT: 0x10,
} as const;

export const GPUShaderStage = {
  VERTEX: 0x1,
  FRAGMENT: 0x2,
  COMPUTE: 0x4,
} as const;

export interface WebGpuAdapterInfo {
  readonly engine: 'wgpu-native';
  readonly versionRaw: number;
  readonly backend: 'metal' | 'vulkan' | 'd3d12' | 'd3d11' | 'opengl' | 'opengles' | string;
  readonly vendor: string;
  readonly architecture: string;
  readonly device: string;
  readonly preferredFormat: 'bgra8unorm';
  readonly defaultAlphaMode: 'premultiplied';
  readonly singletonGuarded: boolean;
  readonly maxTextureDimension2D: number;
  readonly maxBufferSize: number;
}

export interface WebGpuSingletonStatus {
  readonly singletonActive?: boolean;
  readonly owner?: string;
  readonly blockedDuplicate?: boolean;
  readonly reason?: string;
}

export interface WebGpuContextOptions {
  width?: number;
  height?: number;
  dpr?: number;
  alphaMode?: 'premultiplied' | 'opaque';
  /** 在 Apple Metal 上强制校验 alphaMode 必须为 "premultiplied"，否则抛错 */
  strictPremultiplied?: boolean;
}

export interface WebGpuMeshPayload {
  /** 16 个 float 的列主序 4x4 MVP 矩阵 */
  readonly mvp: Float32Array;
  /** 4 个 float 的平行光方向 [lx, ly, lz, 1] */
  readonly lightDir?: Float32Array;
  /** 交错顶点数组：每顶点 10 个 float [px,py,pz, nx,ny,nz, r,g,b,a] */
  readonly vertices: Float32Array;
  /** 三角形索引数组（Uint16Array） */
  readonly indices: Uint16Array;
}

export interface WebGpuRender3dOptions {
  shaderId?: number;
  rotY?: number;
  rotX?: number;
  clearR?: number;
  clearG?: number;
  clearB?: number;
  clearA?: number;
  mesh?: WebGpuMeshPayload;
}

export interface WebGpuRender3dResult {
  readonly ok: boolean;
  readonly frames: number;
  readonly shadedPixels: number;
  readonly renderMs: number;
  readonly backend: string;
}

export interface WebGpuComputeOptions {
  code: string;
  entryPoint?: string;
  workgroupsX?: number;
  workgroupsY?: number;
  workgroupsZ?: number;
  input?: ArrayBuffer | ArrayBufferView;
  byteLength?: number;
}

export function requestWebGpuAdapterInfo(): WebGpuAdapterInfo {
  const r = callExtensionSync('webgpu', 'requestAdapter');
  return JSON.parse(r.text) as WebGpuAdapterInfo;
}

export function checkWebGpuSingleton(simulateForeignInstance = false): WebGpuSingletonStatus {
  const r = callExtensionSync('webgpu', 'checkSingleton', JSON.stringify({ simulateForeignInstance }));
  return JSON.parse(r.text) as WebGpuSingletonStatus;
}

function packCustomMeshInput(mesh: WebGpuMeshPayload): { bytes: Uint8Array; vertexCount: number; indexCount: number } {
  if (mesh.mvp.length < 16) throw RangeError('mesh.mvp 必须包含 16 个 float');
  if (mesh.vertices.length % 10 !== 0) throw RangeError('mesh.vertices 长度必须为 10（pos3+normal3+color4）的整数倍');
  const vertexCount = mesh.vertices.length / 10;
  const indexCount = mesh.indices.length;
  const vBytes = mesh.vertices.byteLength;
  const iBytesAligned = (mesh.indices.byteLength + 3) & ~3;
  const out = new Uint8Array(80 + vBytes + iBytesAligned);
  const f32Head = new Float32Array(out.buffer, 0, 20);
  f32Head.set(mesh.mvp.subarray(0, 16), 0);
  if (mesh.lightDir && mesh.lightDir.length >= 3) {
    f32Head[16] = mesh.lightDir[0] ?? 0.58;
    f32Head[17] = mesh.lightDir[1] ?? 0.76;
    f32Head[18] = mesh.lightDir[2] ?? 0.64;
    f32Head[19] = mesh.lightDir[3] ?? 1.0;
  } else {
    f32Head[16] = 0.58;
    f32Head[17] = 0.76;
    f32Head[18] = 0.64;
    f32Head[19] = 1.0;
  }
  out.set(new Uint8Array(mesh.vertices.buffer, mesh.vertices.byteOffset, vBytes), 80);
  out.set(new Uint8Array(mesh.indices.buffer, mesh.indices.byteOffset, mesh.indices.byteLength), 80 + vBytes);
  return { bytes: out, vertexCount, indexCount };
}

export class WebGpuController {
  readonly contextId: number;
  readonly format: 'bgra8unorm';
  readonly alphaMode: 'premultiplied' | 'opaque';
  readonly compositeAlphaMode: number;
  readonly width: number;
  readonly height: number;
  readonly dpr: number;
  private _destroyed = false;

  constructor(options?: WebGpuContextOptions) {
    this.width = Math.max(16, Math.round(options?.width ?? 320));
    this.height = Math.max(16, Math.round(options?.height ?? 240));
    this.dpr = Math.max(0.5, options?.dpr ?? 1);
    const r = callExtensionSync(
      'webgpu',
      'createContext',
      JSON.stringify({
        width: this.width,
        height: this.height,
        dpr: this.dpr,
        alphaMode: options?.alphaMode ?? 'premultiplied',
        strictPremultiplied: options?.strictPremultiplied ?? false,
      }),
    );
    const parsed = JSON.parse(r.text) as {
      contextId: number;
      format: 'bgra8unorm';
      alphaMode: 'premultiplied' | 'opaque';
      compositeAlphaMode: number;
    };
    this.contextId = parsed.contextId;
    this.format = parsed.format;
    this.alphaMode = parsed.alphaMode;
    this.compositeAlphaMode = parsed.compositeAlphaMode;
  }

  attach(nodeId: number): void {
    if (this._destroyed || !nodeId) return;
    batch.commit();
    callExtensionSync('webgpu', 'attach', JSON.stringify({ contextId: this.contextId, nodeId }));
  }

  createShader(wgslCode: string): number {
    const r = callExtensionSync('webgpu', 'createShader', JSON.stringify({ code: wgslCode }));
    return (JSON.parse(r.text) as { shaderId: number }).shaderId;
  }

  createBuffer(size: number, usage = GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST, initialData?: ArrayBuffer | ArrayBufferView): { bufferId: number; size: number } {
    const r = callExtensionSync(
      'webgpu',
      'createBuffer',
      JSON.stringify({ size, usage }),
      initialData ? { input: initialData } : undefined,
    );
    return JSON.parse(r.text) as { bufferId: number; size: number };
  }

  writeBuffer(bufferId: number, data: ArrayBuffer | ArrayBufferView, offset = 0): void {
    callExtensionSync('webgpu', 'writeBuffer', JSON.stringify({ bufferId, offset }), { input: data });
  }

  async render3d(options?: WebGpuRender3dOptions): Promise<WebGpuRender3dResult> {
    if (this._destroyed) throw Error('WebGpuController 已销毁');
    let packed: { bytes: Uint8Array; vertexCount: number; indexCount: number } | undefined;
    if (options?.mesh) packed = packCustomMeshInput(options.mesh);
    const r = await callExtension(
      'webgpu',
      'render3d',
      JSON.stringify({
        contextId: this.contextId,
        shaderId: options?.shaderId ?? 0,
        rotY: options?.rotY ?? 0.72,
        rotX: options?.rotX ?? 0.38,
        clearR: options?.clearR ?? 0.05,
        clearG: options?.clearG ?? 0.07,
        clearB: options?.clearB ?? 0.12,
        clearA: options?.clearA ?? 1.0,
        vertexCount: packed?.vertexCount ?? 0,
        indexCount: packed?.indexCount ?? 0,
      }),
      packed ? { input: packed.bytes } : undefined,
    );
    return JSON.parse(r.text) as WebGpuRender3dResult;
  }

  readPixels(): Uint8Array {
    const r = callExtensionSync('webgpu', 'readPixels', JSON.stringify({ contextId: this.contextId }));
    return r.buffer ? new Uint8Array(r.buffer) : new Uint8Array(0);
  }

  destroy(): void {
    if (this._destroyed) return;
    this._destroyed = true;
    try {
      callExtensionSync('webgpu', 'destroyContext', JSON.stringify({ contextId: this.contextId }));
    } catch {}
  }
}

/** 执行 WGSL @compute 计算着色器，零拷贝返回 GPU 计算输出 ArrayBuffer */
export async function runWebGpuCompute(options: WebGpuComputeOptions): Promise<ArrayBuffer> {
  const r = await callExtension(
    'webgpu',
    'compute',
    JSON.stringify({
      code: options.code,
      entryPoint: options.entryPoint ?? 'cs_main',
      workgroupsX: options.workgroupsX ?? 1,
      workgroupsY: options.workgroupsY ?? 1,
      workgroupsZ: options.workgroupsZ ?? 1,
      byteLength: options.byteLength ?? 64,
    }),
    options.input ? { input: options.input } : undefined,
  );
  return r.buffer ?? new ArrayBuffer(0);
}

export interface KuawGPUBuffer {
  readonly bufferId: number;
  readonly size: number;
  readonly usage: number;
  destroy(): void;
}

export interface KuawGPUShaderModule {
  readonly shaderId: number;
  readonly label?: string;
}

export interface KuawGPUDevice {
  readonly limits: {
    readonly maxTextureDimension2D: number;
    readonly maxBufferSize: number;
  };
  readonly queue: {
    writeBuffer(buffer: KuawGPUBuffer, bufferOffset: number, data: ArrayBuffer | ArrayBufferView): void;
  };
  createShaderModule(descriptor: { code: string; label?: string }): KuawGPUShaderModule;
  createBuffer(descriptor: { size: number; usage: number; label?: string }, initialData?: ArrayBuffer | ArrayBufferView): KuawGPUBuffer;
  compute(options: WebGpuComputeOptions): Promise<ArrayBuffer>;
  createSurfaceContext(options?: WebGpuContextOptions): WebGpuController;
}

export interface KuawGPUAdapter {
  readonly info: WebGpuAdapterInfo;
  requestAdapterInfo(): Promise<WebGpuAdapterInfo>;
  requestDevice(): Promise<KuawGPUDevice>;
}

export interface KuawNavigatorGpu {
  getPreferredCanvasFormat(): 'bgra8unorm';
  requestAdapter(options?: { powerPreference?: 'high-performance' | 'low-power' }): Promise<KuawGPUAdapter>;
}

export function createNavigatorGpu(): KuawNavigatorGpu {
  return {
    getPreferredCanvasFormat: () => 'bgra8unorm',
    async requestAdapter() {
      const info = requestWebGpuAdapterInfo();
      const device: KuawGPUDevice = {
        limits: {
          maxTextureDimension2D: info.maxTextureDimension2D,
          maxBufferSize: info.maxBufferSize,
        },
        queue: {
          writeBuffer(buffer, bufferOffset, data) {
            callExtensionSync('webgpu', 'writeBuffer', JSON.stringify({ bufferId: buffer.bufferId, offset: bufferOffset }), { input: data });
          },
        },
        createShaderModule(descriptor) {
          const r = callExtensionSync('webgpu', 'createShader', JSON.stringify({ code: descriptor.code }));
          const parsed = JSON.parse(r.text) as { shaderId: number };
          return { shaderId: parsed.shaderId, label: descriptor.label };
        },
        createBuffer(descriptor, initialData) {
          const r = callExtensionSync(
            'webgpu',
            'createBuffer',
            JSON.stringify({ size: descriptor.size, usage: descriptor.usage }),
            initialData ? { input: initialData } : undefined,
          );
          const parsed = JSON.parse(r.text) as { bufferId: number; size: number };
          return {
            bufferId: parsed.bufferId,
            size: parsed.size,
            usage: descriptor.usage,
            destroy() {},
          };
        },
        compute(opts) {
          return runWebGpuCompute(opts);
        },
        createSurfaceContext(opts) {
          return new WebGpuController(opts);
        },
      };
      return {
        info,
        requestAdapterInfo: async () => info,
        requestDevice: async () => device,
      };
    },
  };
}

/** 在无浏览器原生宿主中向 globalThis.navigator.gpu 与 GPUBufferUsage 等标准常量注入 WebGPU 环境 */
export function installWebGpuGlobals(): { gpu: KuawNavigatorGpu; uninstall: () => void } {
  const g = globalThis as Record<string, unknown>;
  const gpu = createNavigatorGpu();
  const prevBufferUsage = g.GPUBufferUsage;
  const prevMapMode = g.GPUMapMode;
  const prevTextureUsage = g.GPUTextureUsage;
  const prevShaderStage = g.GPUShaderStage;
  g.GPUBufferUsage = GPUBufferUsage;
  g.GPUMapMode = GPUMapMode;
  g.GPUTextureUsage = GPUTextureUsage;
  g.GPUShaderStage = GPUShaderStage;

  let nav = g.navigator as Record<string, unknown> | undefined;
  let createdNav = false;
  const prevGpu = nav?.gpu;
  if (!nav || typeof nav !== 'object') {
    nav = { userAgent: 'kuaw-native', gpu };
    g.navigator = nav;
    createdNav = true;
  } else {
    try {
      nav.gpu = gpu;
    } catch {
      Object.defineProperty(nav, 'gpu', { value: gpu, configurable: true, writable: true });
    }
  }

  return {
    gpu,
    uninstall() {
      if (prevBufferUsage === undefined) delete g.GPUBufferUsage; else g.GPUBufferUsage = prevBufferUsage;
      if (prevMapMode === undefined) delete g.GPUMapMode; else g.GPUMapMode = prevMapMode;
      if (prevTextureUsage === undefined) delete g.GPUTextureUsage; else g.GPUTextureUsage = prevTextureUsage;
      if (prevShaderStage === undefined) delete g.GPUShaderStage; else g.GPUShaderStage = prevShaderStage;
      if (createdNav) delete g.navigator;
      else if (nav) {
        if (prevGpu === undefined) delete nav.gpu;
        else nav.gpu = prevGpu;
      }
    },
  };
}

export interface WebGpuSurfaceProps extends Omit<BaseProps, 'onClick' | 'onDrag'> {
  width?: number;
  height?: number;
  dpr?: number;
  rotY?: number;
  rotX?: number;
  shaderCode?: string;
  mesh?: WebGpuMeshPayload;
  onFrame?: (res: WebGpuRender3dResult) => void;
}

const WebGpuSurfaceImpl = /* @__PURE__ */ defineComponent({
  name: 'WebGpuSurface',
  props: {
    width: { type: Number, default: 320 },
    height: { type: Number, default: 240 },
    dpr: { type: Number, default: 1 },
    rotY: { type: Number, default: 0.72 },
    rotX: { type: Number, default: 0.38 },
    shaderCode: { type: String, default: undefined },
    mesh: { type: Object as PropType<WebGpuMeshPayload>, default: undefined },
    onFrame: { type: Function as PropType<(res: WebGpuRender3dResult) => void>, default: undefined },
  },
  setup(p, { attrs, expose }) {
    const box = shallowRef<(InputHandle & { id: number }) | null>(null);
    const ctrl = new WebGpuController({ width: p.width, height: p.height, dpr: p.dpr });
    const shaderId = p.shaderCode ? ctrl.createShader(p.shaderCode) : 0;
    const draw = async () => {
      const res = await ctrl.render3d({
        shaderId,
        rotY: p.rotY,
        rotX: p.rotX,
        mesh: p.mesh,
      });
      p.onFrame?.(res);
    };
    onMounted(() => {
      if (box.value) ctrl.attach(box.value.id);
      void draw();
    });
    watch(() => [p.rotY, p.rotX, p.mesh], () => { void draw(); });
    onBeforeUnmount(() => ctrl.destroy());
    expose({
      controller: ctrl,
      render3d: (opts?: WebGpuRender3dOptions) => ctrl.render3d(opts),
      readPixels: () => ctrl.readPixels(),
    });
    return () => h('surface', { ...attrs, ref: box });
  },
});

export const WebGpuSurface = WebGpuSurfaceImpl as unknown as new () => { $props: WebGpuSurfaceProps };
