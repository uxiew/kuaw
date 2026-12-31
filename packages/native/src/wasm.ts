// @kuaw/native/wasm：框架无关的内置 WAMR WebAssembly 零拷贝共享线性内存算力客户端。
export {
  openWasm,
  openWasmSync,
  wasmRuntimeInfo,
  type WasmBufferCallOptions,
  type WasmBufferCallResult,
  type WasmExportDesc,
  type WasmModule,
  type WasmOpenOptions,
  type WasmRuntimeInfo,
  type WasmScalar,
  type WasmValKind,
} from '@kuaw/runtime';
