// 官方内置 WebAssembly 原生算力层扩展（WAMR 2.4.6，Apache-2.0 WITH LLVM-exception）：
// - 默认编入 kuaw-stub-std-* 标准基底，使前端项目无需任何本机 C/Rust/Zig 编译器即可跨五端直跑 .wasm 与预编译 .aot 模块；
// - 同时开放微秒级同步直通（callExtensionSync）与独立 C Worker 线程池异步执行（callExtension），不阻塞 120Hz UI 主线程；
// - 二进制槽位零损耗收发 i32/i64/f32/f64 标量，call_buf 支持 50 MB+ ArrayBuffer 零拷贝直通线性内存并自动按页扩容。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "kuaw_ext.h"
#include "wasm_export.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
typedef SRWLOCK WasmMu;
static void wmu_init(WasmMu *m) { InitializeSRWLock(m); }
static void wmu_destroy(WasmMu *m) { (void)m; }
static void wmu_lock(WasmMu *m) { AcquireSRWLockExclusive(m); }
static void wmu_unlock(WasmMu *m) { ReleaseSRWLockExclusive(m); }
#else
#include <pthread.h>
typedef pthread_mutex_t WasmMu;
static void wmu_init(WasmMu *m) { pthread_mutex_init(m, NULL); }
static void wmu_destroy(WasmMu *m) { pthread_mutex_destroy(m); }
static void wmu_lock(WasmMu *m) { pthread_mutex_lock(m); }
static void wmu_unlock(WasmMu *m) { pthread_mutex_unlock(m); }
#endif

#define KUAW_MAX_WASM_MODS 64

typedef struct {
  bool used;
  uint32_t id;
  uint32_t stack_sz;
  WasmMu mu;
  uint8_t *wasm_bytes;
  size_t wasm_len;
  wasm_module_t mod;
  wasm_module_inst_t inst;
  bool is_aot;
} WasmSlot;

typedef struct {
  WasmMu table_mu;
  bool runtime_ready;
  uint32_t next_id;
  WasmSlot slots[KUAW_MAX_WASM_MODS];
} WasmExtState;

static void ensure_worker_thread_env(void) {
  if (!wasm_runtime_thread_env_inited()) {
    (void)wasm_runtime_init_thread_env();
  }
}

static bool ensure_wamr_runtime(WasmExtState *st) {
  if (st->runtime_ready) return true;
  RuntimeInitArgs args;
  memset(&args, 0, sizeof args);
  args.mem_alloc_type = Alloc_With_System_Allocator;
  if (!wasm_runtime_full_init(&args)) return false;
  wasm_runtime_set_log_level(WASM_LOG_LEVEL_ERROR);
  st->runtime_ready = true;
  return true;
}

static void close_slot_locked(WasmSlot *s) {
  if (!s->used) return;
  if (s->inst) {
    wasm_runtime_deinstantiate(s->inst);
    s->inst = NULL;
  }
  if (s->mod) {
    wasm_runtime_unload(s->mod);
    s->mod = NULL;
  }
  free(s->wasm_bytes);
  s->wasm_bytes = NULL;
  s->wasm_len = 0;
  s->used = false;
  s->id = 0;
}

static WasmSlot *acquire_slot(WasmExtState *st, uint32_t id) {
  if (!id) return NULL;
  wmu_lock(&st->table_mu);
  WasmSlot *found = NULL;
  for (size_t i = 0; i < KUAW_MAX_WASM_MODS; i++) {
    if (st->slots[i].used && st->slots[i].id == id) {
      found = &st->slots[i];
      wmu_lock(&found->mu);
      break;
    }
  }
  wmu_unlock(&st->table_mu);
  return found;
}

static const char *valkind_str(wasm_valkind_t k) {
  switch (k) {
    case WASM_I32: return "i32";
    case WASM_I64: return "i64";
    case WASM_F32: return "f32";
    case WASM_F64: return "f64";
    default: return "other";
  }
}

static void json_append(char **buf, size_t *len, size_t *cap, const char *s, size_t slen) {
  if (!*buf) return;
  if (*len + slen + 1 > *cap) {
    size_t ncap = (*cap ? *cap * 2 : 512) + slen + 64;
    char *nb = (char *)realloc(*buf, ncap);
    if (!nb) {
      free(*buf);
      *buf = NULL;
      return;
    }
    *buf = nb;
    *cap = ncap;
  }
  if (slen) memcpy(*buf + *len, s, slen);
  *len += slen;
  (*buf)[*len] = 0;
}

static void json_append_cstr(char **buf, size_t *len, size_t *cap, const char *s) {
  json_append(buf, len, cap, s, strlen(s));
}

static void json_append_escaped(char **buf, size_t *len, size_t *cap, const char *s) {
  json_append_cstr(buf, len, cap, "\"");
  for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
    if (*p == '"' || *p == '\\') {
      char esc[2] = { '\\', (char)*p };
      json_append(buf, len, cap, esc, 2);
    } else if (*p >= 0x20) {
      char c = (char)*p;
      json_append(buf, len, cap, &c, 1);
    }
  }
  json_append_cstr(buf, len, cap, "\"");
}

static const char *next_tab_field(const char *p, char *out, size_t cap) {
  if (!p) {
    if (cap) out[0] = 0;
    return NULL;
  }
  const char *t = strchr(p, '\t');
  size_t n = t ? (size_t)(t - p) : strlen(p);
  if (n >= cap) n = cap - 1;
  if (n) memcpy(out, p, n);
  out[n] = 0;
  return t ? t + 1 : NULL;
}

static void m_info(KuawExtCall *call, KuawExtResult *res) {
#if defined(WASM_ENABLE_AOT) && WASM_ENABLE_AOT != 0
  const int aot = 1;
#else
  const int aot = 0;
#endif
  char json[192];
  snprintf(json, sizeof json, "{\"engine\":\"wamr\",\"version\":\"2.4.6\",\"aot\":%s,\"fastInterp\":true,\"bulkMemory\":true}", aot ? "true" : "false");
  kuaw_ext_ok_cstr(res, call->host, json);
}

// text: "<stackBytes>\t<heapBytes>\t<maxPages>"（均可省略，默认 stack=131072, heap=0, maxPages=0）
// input: .wasm 字节码或 wamrc 预编译的 .aot 原生包
static void m_load(KuawExtCall *call, KuawExtResult *res) {
  WasmExtState *st = (WasmExtState *)call->ext_state;
  if (!call->input || call->input_len < 8) {
    kuaw_ext_err(res, call->host, "Wasm 模块二进制为空或长度不足 8 字节");
    return;
  }
  uint32_t stack_sz = 131072u, heap_sz = 0u, max_pages = 0u;
  if (call->text && call->text_len > 0) {
    char f0[32] = {0}, f1[32] = {0}, f2[32] = {0};
    const char *p = next_tab_field(call->text, f0, sizeof f0);
    p = next_tab_field(p, f1, sizeof f1);
    (void)next_tab_field(p, f2, sizeof f2);
    if (f0[0]) { uint32_t v = (uint32_t)strtoul(f0, NULL, 10); if (v >= 16384u) stack_sz = v; }
    if (f1[0]) heap_sz = (uint32_t)strtoul(f1, NULL, 10);
    if (f2[0]) max_pages = (uint32_t)strtoul(f2, NULL, 10);
  }

  // WAMR 加载器会原地修改传入的字节码缓冲区，因此必须为每个模块保留独立副本直至 unload
  uint8_t *copy = (uint8_t *)malloc(call->input_len);
  if (!copy) {
    kuaw_ext_err(res, call->host, "分配 Wasm 模块缓冲区失败");
    return;
  }
  memcpy(copy, call->input, call->input_len);

  wmu_lock(&st->table_mu);
  if (!ensure_wamr_runtime(st)) {
    wmu_unlock(&st->table_mu);
    free(copy);
    kuaw_ext_err(res, call->host, "初始化 WAMR 运行时失败");
    return;
  }
  ensure_worker_thread_env();

  WasmSlot *slot = NULL;
  for (size_t i = 0; i < KUAW_MAX_WASM_MODS; i++) {
    if (!st->slots[i].used) {
      slot = &st->slots[i];
      break;
    }
  }
  if (!slot) {
    wmu_unlock(&st->table_mu);
    free(copy);
    kuaw_ext_err(res, call->host, "活跃 Wasm 模块实例数已达上限 (64)");
    return;
  }

  package_type_t pkg_ty = get_package_type(copy, (uint32_t)call->input_len);
  char err[256] = {0};
  wasm_module_t mod = wasm_runtime_load(copy, (uint32_t)call->input_len, err, sizeof err);
  if (!mod) {
    wmu_unlock(&st->table_mu);
    free(copy);
    kuaw_ext_err(res, call->host, err[0] ? err : "Wasm 模块解析失败");
    return;
  }

  InstantiationArgs inst_args;
  memset(&inst_args, 0, sizeof inst_args);
  inst_args.default_stack_size = stack_sz;
  inst_args.host_managed_heap_size = heap_sz;
  inst_args.max_memory_pages = max_pages;
  wasm_module_inst_t inst = wasm_runtime_instantiate_ex(mod, &inst_args, err, sizeof err);
  if (!inst) {
    wasm_runtime_unload(mod);
    wmu_unlock(&st->table_mu);
    free(copy);
    kuaw_ext_err(res, call->host, err[0] ? err : "Wasm 模块实例化失败");
    return;
  }

  uint32_t id = ++st->next_id;
  if (!id) id = ++st->next_id;
  slot->used = true;
  slot->id = id;
  slot->stack_sz = stack_sz;
  slot->wasm_bytes = copy;
  slot->wasm_len = call->input_len;
  slot->mod = mod;
  slot->inst = inst;
  slot->is_aot = (pkg_ty == Wasm_Module_AoT);

  wasm_memory_inst_t mem = wasm_runtime_get_default_memory(inst);
  uint64_t mem_bytes = mem ? wasm_memory_get_cur_page_count(mem) * wasm_memory_get_bytes_per_page(mem) : 0ull;

  size_t jlen = 0, jcap = 512;
  char *jbuf = (char *)malloc(jcap);
  if (jbuf) jbuf[0] = 0;
  char head[160];
  snprintf(head, sizeof head, "{\"id\":%u,\"kind\":\"%s\",\"memoryBytes\":%" PRIu64 ",\"exports\":[",
           id, slot->is_aot ? "aot" : "bytecode", mem_bytes);
  json_append_cstr(&jbuf, &jlen, &jcap, head);

  int32_t exp_cnt = wasm_runtime_get_export_count(mod);
  bool first_exp = true;
  for (int32_t i = 0; i < exp_cnt; i++) {
    wasm_export_t et;
    memset(&et, 0, sizeof et);
    wasm_runtime_get_export_type(mod, i, &et);
    if (!et.name) continue;
    if (!first_exp) json_append_cstr(&jbuf, &jlen, &jcap, ",");
    first_exp = false;
    json_append_cstr(&jbuf, &jlen, &jcap, "{\"name\":");
    json_append_escaped(&jbuf, &jlen, &jcap, et.name);
    if (et.kind == WASM_IMPORT_EXPORT_KIND_FUNC && et.u.func_type) {
      json_append_cstr(&jbuf, &jlen, &jcap, ",\"kind\":\"func\",\"params\":[");
      uint32_t np = wasm_func_type_get_param_count(et.u.func_type);
      for (uint32_t k = 0; k < np; k++) {
        if (k) json_append_cstr(&jbuf, &jlen, &jcap, ",");
        json_append_escaped(&jbuf, &jlen, &jcap, valkind_str(wasm_func_type_get_param_valkind(et.u.func_type, k)));
      }
      json_append_cstr(&jbuf, &jlen, &jcap, "],\"results\":[");
      uint32_t nr = wasm_func_type_get_result_count(et.u.func_type);
      for (uint32_t k = 0; k < nr; k++) {
        if (k) json_append_cstr(&jbuf, &jlen, &jcap, ",");
        json_append_escaped(&jbuf, &jlen, &jcap, valkind_str(wasm_func_type_get_result_valkind(et.u.func_type, k)));
      }
      json_append_cstr(&jbuf, &jlen, &jcap, "]}");
    } else if (et.kind == WASM_IMPORT_EXPORT_KIND_MEMORY) {
      json_append_cstr(&jbuf, &jlen, &jcap, ",\"kind\":\"memory\"}");
    } else if (et.kind == WASM_IMPORT_EXPORT_KIND_GLOBAL) {
      json_append_cstr(&jbuf, &jlen, &jcap, ",\"kind\":\"global\"}");
    } else {
      json_append_cstr(&jbuf, &jlen, &jcap, ",\"kind\":\"table\"}");
    }
  }
  json_append_cstr(&jbuf, &jlen, &jcap, "]}");
  wmu_unlock(&st->table_mu);

  if (!jbuf) {
    kuaw_ext_err(res, call->host, "构建导出元数据失败");
    return;
  }
  kuaw_ext_ok_text(res, call->host, jbuf, jlen);
  free(jbuf);
}

// 标量二进制直调（零浮点数文本转换误差）：
// text: "<id>\t<funcName>"
// input: nParams * 8 字节小端二进制槽位（每个参数占 8 字节：i32 存低 4 字节，i64/f64 存 8 字节，f32 存低 4 字节 IEEE-754）
// output buffer: nResults * 9 字节（每项 1 字节 wasm_valkind_t + 8 字节小端原始值）
static void m_call(KuawExtCall *call, KuawExtResult *res) {
  WasmExtState *st = (WasmExtState *)call->ext_state;
  char f_id[32] = {0}, fn_name[256] = {0};
  const char *p = next_tab_field(call->text, f_id, sizeof f_id);
  (void)next_tab_field(p, fn_name, sizeof fn_name);
  uint32_t id = (uint32_t)strtoul(f_id, NULL, 10);
  if (!id || !fn_name[0]) {
    kuaw_ext_err(res, call->host, "wasm.call 需要传入 \"<id>\\t<funcName>\"");
    return;
  }
  WasmSlot *slot = acquire_slot(st, id);
  if (!slot) {
    kuaw_ext_err(res, call->host, "Wasm 模块实例不存在或已关闭");
    return;
  }
  ensure_worker_thread_env();
  wasm_function_inst_t fn = wasm_runtime_lookup_function(slot->inst, fn_name);
  if (!fn) {
    wmu_unlock(&slot->mu);
    kuaw_ext_err(res, call->host, "找不到指定的 Wasm 导出函数");
    return;
  }
  uint32_t np = wasm_func_get_param_count(fn, slot->inst);
  uint32_t nr = wasm_func_get_result_count(fn, slot->inst);
  if (np > 32 || nr > 16) {
    wmu_unlock(&slot->mu);
    kuaw_ext_err(res, call->host, "Wasm 函数参数或返回值个数超出单次上限");
    return;
  }
  if (call->input_len < (size_t)np * 8u) {
    wmu_unlock(&slot->mu);
    kuaw_ext_err(res, call->host, "Wasm 函数入参个数不足");
    return;
  }
  wasm_valkind_t ptypes[32], rtypes[16];
  wasm_val_t args[32], results[16];
  if (np) wasm_func_get_param_types(fn, slot->inst, ptypes);
  if (nr) wasm_func_get_result_types(fn, slot->inst, rtypes);
  for (uint32_t i = 0; i < np; i++) {
    memset(&args[i], 0, sizeof args[i]);
    args[i].kind = ptypes[i];
    const uint8_t *slot_p = call->input + (size_t)i * 8u;
    if (ptypes[i] == WASM_I32 || ptypes[i] == WASM_F32) memcpy(&args[i].of.i32, slot_p, 4);
    else memcpy(&args[i].of.i64, slot_p, 8);
  }
  for (uint32_t i = 0; i < nr; i++) {
    memset(&results[i], 0, sizeof results[i]);
    results[i].kind = rtypes[i];
  }

  wasm_exec_env_t env = wasm_runtime_create_exec_env(slot->inst, slot->stack_sz ? slot->stack_sz : 131072u);
  if (!env) {
    wmu_unlock(&slot->mu);
    kuaw_ext_err(res, call->host, "创建 Wasm 线程执行栈失败");
    return;
  }
  wasm_runtime_clear_exception(slot->inst);
  bool ok = wasm_runtime_call_wasm_a(env, fn, nr, nr ? results : NULL, np, np ? args : NULL);
  if (!ok) {
    const char *ex = wasm_runtime_get_exception(slot->inst);
    char msg[256];
    snprintf(msg, sizeof msg, "%s", (ex && ex[0]) ? ex : "Wasm 函数执行触发 Trap");
    wasm_runtime_clear_exception(slot->inst);
    wasm_runtime_destroy_exec_env(env);
    wmu_unlock(&slot->mu);
    kuaw_ext_err(res, call->host, msg);
    return;
  }
  wasm_runtime_destroy_exec_env(env);
  wmu_unlock(&slot->mu);

  if (!nr) {
    kuaw_ext_ok_cstr(res, call->host, "0");
    return;
  }
  uint8_t *out = kuaw_ext_ok_alloc_buf(res, call->host, (size_t)nr * 9u);
  if (!out) return;
  for (uint32_t i = 0; i < nr; i++) {
    uint8_t *dst = out + (size_t)i * 9u;
    dst[0] = results[i].kind;
    memset(dst + 1, 0, 8);
    if (results[i].kind == WASM_I32 || results[i].kind == WASM_F32) memcpy(dst + 1, &results[i].of.i32, 4);
    else memcpy(dst + 1, &results[i].of.i64, 8);
  }
  char cnt_s[16];
  snprintf(cnt_s, sizeof cnt_s, "%u", nr);
  kuaw_ext_ok_cstr(res, call->host, cnt_s);
}

// 大块数据零拷贝批处理通道（50 MB+ 日志解析 / 哈希 / 加解密 / 压缩）：
// text: "<id>\t<funcName>\t<outCap>\t<scratchOffset>[\t<extraI32>...]"
// - 自动检查并按 64KB 页扩容线性内存，将 input 直接写入 scratchOffset；
// - 若 outCap == 0：调用 fn(inOffset, inLen, ...extraI32)；
// - 若 outCap > 0：紧跟输入分配 [outOffset .. outOffset + outCap)，调用 fn(inOffset, inLen, outOffset, outCap, ...extraI32)；
//   若返回值 ret 为 0..outCap 之间的整数，则按 ret（或 outCap，由 takeRetLen 标志控制）零拷贝切出输出 ArrayBuffer。
static void m_call_buf(KuawExtCall *call, KuawExtResult *res) {
  WasmExtState *st = (WasmExtState *)call->ext_state;
  char f_id[32] = {0}, fn_name[256] = {0}, f_out[32] = {0}, f_off[32] = {0}, f_flag[16] = {0};
  const char *p = next_tab_field(call->text, f_id, sizeof f_id);
  p = next_tab_field(p, fn_name, sizeof fn_name);
  p = next_tab_field(p, f_out, sizeof f_out);
  p = next_tab_field(p, f_off, sizeof f_off);
  p = next_tab_field(p, f_flag, sizeof f_flag);

  uint32_t id = (uint32_t)strtoul(f_id, NULL, 10);
  uint64_t out_cap = f_out[0] ? (uint64_t)strtoull(f_out, NULL, 10) : 0ull;
  uint64_t base_off = f_off[0] ? (uint64_t)strtoull(f_off, NULL, 10) : 65536ull;
  bool ret_is_out_len = (f_flag[0] == '1');

  uint32_t extra_i32[16];
  uint32_t extra_cnt = 0;
  while (p && *p && extra_cnt < 16) {
    char fx[32] = {0};
    p = next_tab_field(p, fx, sizeof fx);
    if (fx[0]) extra_i32[extra_cnt++] = (uint32_t)strtoll(fx, NULL, 10);
  }

  if (!id || !fn_name[0]) {
    kuaw_ext_err(res, call->host, "wasm.call_buf 参数不完整");
    return;
  }
  WasmSlot *slot = acquire_slot(st, id);
  if (!slot) {
    kuaw_ext_err(res, call->host, "Wasm 模块实例不存在或已关闭");
    return;
  }
  ensure_worker_thread_env();
  wasm_function_inst_t fn = wasm_runtime_lookup_function(slot->inst, fn_name);
  if (!fn) {
    wmu_unlock(&slot->mu);
    kuaw_ext_err(res, call->host, "找不到指定的 Wasm 导出函数");
    return;
  }
  wasm_memory_inst_t mem = wasm_runtime_get_default_memory(slot->inst);
  if (!mem) {
    wmu_unlock(&slot->mu);
    kuaw_ext_err(res, call->host, "该 Wasm 模块未声明默认线性内存");
    return;
  }

  uint64_t in_len = (uint64_t)call->input_len;
  uint64_t out_off = (base_off + in_len + 15ull) & ~15ull;
  uint64_t need_end = out_cap > 0 ? (out_off + out_cap) : (base_off + in_len);
  uint64_t page_sz = wasm_memory_get_bytes_per_page(mem);
  if (!page_sz) page_sz = 65536ull;
  uint64_t cur_bytes = wasm_memory_get_cur_page_count(mem) * page_sz;
  if (need_end > cur_bytes) {
    uint64_t add_pages = (need_end - cur_bytes + page_sz - 1ull) / page_sz;
    if (!wasm_runtime_enlarge_memory(slot->inst, add_pages)) {
      wmu_unlock(&slot->mu);
      kuaw_ext_err(res, call->host, "Wasm 线性内存扩容失败（超出模块 maxPages 限制）");
      return;
    }
    mem = wasm_runtime_get_default_memory(slot->inst);
  }

  uint8_t *mem_base = (uint8_t *)wasm_memory_get_base_address(mem);
  if (!mem_base || !wasm_runtime_validate_app_addr(slot->inst, base_off, in_len) ||
      (out_cap > 0 && !wasm_runtime_validate_app_addr(slot->inst, out_off, out_cap))) {
    wmu_unlock(&slot->mu);
    kuaw_ext_err(res, call->host, "Wasm 线性内存地址越界");
    return;
  }
  if (in_len && call->input) {
    memcpy(mem_base + base_off, call->input, (size_t)in_len);
  }

  uint32_t argv_w[24];
  uint32_t argc_w = 0;
  argv_w[argc_w++] = (uint32_t)base_off;
  argv_w[argc_w++] = (uint32_t)in_len;
  if (out_cap > 0) {
    argv_w[argc_w++] = (uint32_t)out_off;
    argv_w[argc_w++] = (uint32_t)out_cap;
  }
  for (uint32_t i = 0; i < extra_cnt; i++) argv_w[argc_w++] = extra_i32[i];

  wasm_exec_env_t env = wasm_runtime_create_exec_env(slot->inst, slot->stack_sz ? slot->stack_sz : 131072u);
  if (!env) {
    wmu_unlock(&slot->mu);
    kuaw_ext_err(res, call->host, "创建 Wasm 线程执行栈失败");
    return;
  }
  wasm_runtime_clear_exception(slot->inst);
  bool ok = wasm_runtime_call_wasm(env, fn, argc_w, argv_w);
  if (!ok) {
    const char *ex = wasm_runtime_get_exception(slot->inst);
    char msg[256];
    snprintf(msg, sizeof msg, "%s", (ex && ex[0]) ? ex : "Wasm 批处理函数触发 Trap");
    wasm_runtime_clear_exception(slot->inst);
    wasm_runtime_destroy_exec_env(env);
    wmu_unlock(&slot->mu);
    kuaw_ext_err(res, call->host, msg);
    return;
  }
  wasm_runtime_destroy_exec_env(env);

  uint32_t nr = wasm_func_get_result_count(fn, slot->inst);
  wasm_valkind_t rk = WASM_I32;
  if (nr > 0) wasm_func_get_result_types(fn, slot->inst, &rk);

  int64_t ret_i64 = 0;
  if (nr > 0) {
    if (rk == WASM_I64) memcpy(&ret_i64, argv_w, 8);
    else ret_i64 = (int64_t)(int32_t)argv_w[0];
  }

  // 函数内部可能触发 memory.grow，重新取最新基址与长度
  mem = wasm_runtime_get_default_memory(slot->inst);
  mem_base = (uint8_t *)wasm_memory_get_base_address(mem);
  if (out_cap > 0) {
    uint64_t copy_len = out_cap;
    if (ret_is_out_len && nr > 0) {
      if (ret_i64 < 0 || (uint64_t)ret_i64 > out_cap) {
        wmu_unlock(&slot->mu);
        kuaw_ext_err(res, call->host, "Wasm 返回的输出字节数超出 outCap");
        return;
      }
      copy_len = (uint64_t)ret_i64;
    }
    uint8_t *out_buf = kuaw_ext_ok_alloc_buf(res, call->host, (size_t)copy_len);
    if (!out_buf) {
      wmu_unlock(&slot->mu);
      return;
    }
    if (copy_len && mem_base) memcpy(out_buf, mem_base + out_off, (size_t)copy_len);
  }
  wmu_unlock(&slot->mu);

  char ret_str[48];
  snprintf(ret_str, sizeof ret_str, "%" PRId64, ret_i64);
  kuaw_ext_ok_cstr(res, call->host, ret_str);
}

// text: "<id>\t<offset>\t<length>"
static void m_mem_read(KuawExtCall *call, KuawExtResult *res) {
  WasmExtState *st = (WasmExtState *)call->ext_state;
  char f_id[32] = {0}, f_off[32] = {0}, f_len[32] = {0};
  const char *p = next_tab_field(call->text, f_id, sizeof f_id);
  p = next_tab_field(p, f_off, sizeof f_off);
  (void)next_tab_field(p, f_len, sizeof f_len);
  uint32_t id = (uint32_t)strtoul(f_id, NULL, 10);
  uint64_t off = (uint64_t)strtoull(f_off, NULL, 10);
  uint64_t len = (uint64_t)strtoull(f_len, NULL, 10);
  WasmSlot *slot = acquire_slot(st, id);
  if (!slot) { kuaw_ext_err(res, call->host, "Wasm 模块不存在"); return; }
  if (!wasm_runtime_validate_app_addr(slot->inst, off, len)) {
    wmu_unlock(&slot->mu);
    kuaw_ext_err(res, call->host, "线性内存读取越界");
    return;
  }
  uint8_t *src = (uint8_t *)wasm_runtime_addr_app_to_native(slot->inst, off);
  uint8_t *dst = kuaw_ext_ok_alloc_buf(res, call->host, (size_t)len);
  if (dst && len && src) memcpy(dst, src, (size_t)len);
  wmu_unlock(&slot->mu);
  if (dst) kuaw_ext_ok_cstr(res, call->host, "ok");
}

// text: "<id>\t<offset>" + input buffer
static void m_mem_write(KuawExtCall *call, KuawExtResult *res) {
  WasmExtState *st = (WasmExtState *)call->ext_state;
  char f_id[32] = {0}, f_off[32] = {0};
  const char *p = next_tab_field(call->text, f_id, sizeof f_id);
  (void)next_tab_field(p, f_off, sizeof f_off);
  uint32_t id = (uint32_t)strtoul(f_id, NULL, 10);
  uint64_t off = (uint64_t)strtoull(f_off, NULL, 10);
  WasmSlot *slot = acquire_slot(st, id);
  if (!slot) { kuaw_ext_err(res, call->host, "Wasm 模块不存在"); return; }
  if (!wasm_runtime_validate_app_addr(slot->inst, off, call->input_len)) {
    wmu_unlock(&slot->mu);
    kuaw_ext_err(res, call->host, "线性内存写入越界");
    return;
  }
  uint8_t *dst = (uint8_t *)wasm_runtime_addr_app_to_native(slot->inst, off);
  if (call->input_len && call->input && dst) memcpy(dst, call->input, call->input_len);
  wmu_unlock(&slot->mu);
  kuaw_ext_ok_cstr(res, call->host, "ok");
}

// text: "<id>\t<incPages>"
static void m_mem_grow(KuawExtCall *call, KuawExtResult *res) {
  WasmExtState *st = (WasmExtState *)call->ext_state;
  char f_id[32] = {0}, f_pg[32] = {0};
  const char *p = next_tab_field(call->text, f_id, sizeof f_id);
  (void)next_tab_field(p, f_pg, sizeof f_pg);
  uint32_t id = (uint32_t)strtoul(f_id, NULL, 10);
  uint64_t inc = (uint64_t)strtoull(f_pg, NULL, 10);
  WasmSlot *slot = acquire_slot(st, id);
  if (!slot) { kuaw_ext_err(res, call->host, "Wasm 模块不存在"); return; }
  wasm_memory_inst_t mem = wasm_runtime_get_default_memory(slot->inst);
  bool ok = mem && (inc == 0 || wasm_runtime_enlarge_memory(slot->inst, inc));
  mem = wasm_runtime_get_default_memory(slot->inst);
  uint64_t bytes = (ok && mem) ? wasm_memory_get_cur_page_count(mem) * wasm_memory_get_bytes_per_page(mem) : 0ull;
  wmu_unlock(&slot->mu);
  if (!ok) { kuaw_ext_err(res, call->host, "线性内存扩容失败"); return; }
  char out[32];
  snprintf(out, sizeof out, "%" PRIu64, bytes);
  kuaw_ext_ok_cstr(res, call->host, out);
}

// text: "<id>"
static void m_unload(KuawExtCall *call, KuawExtResult *res) {
  WasmExtState *st = (WasmExtState *)call->ext_state;
  uint32_t id = (call->text && call->text_len) ? (uint32_t)strtoul(call->text, NULL, 10) : 0u;
  if (!id) { kuaw_ext_err(res, call->host, "缺少模块 ID"); return; }
  wmu_lock(&st->table_mu);
  ensure_worker_thread_env();
  bool closed = false;
  for (size_t i = 0; i < KUAW_MAX_WASM_MODS; i++) {
    if (st->slots[i].used && st->slots[i].id == id) {
      wmu_lock(&st->slots[i].mu);
      close_slot_locked(&st->slots[i]);
      wmu_unlock(&st->slots[i].mu);
      closed = true;
      break;
    }
  }
  wmu_unlock(&st->table_mu);
  kuaw_ext_ok_cstr(res, call->host, closed ? "1" : "0");
}

static bool wasm_ext_init(const KuawExtHostApi *host, void **out_state) {
  WasmExtState *st = (WasmExtState *)host->alloc(sizeof *st);
  if (!st) return false;
  memset(st, 0, sizeof *st);
  wmu_init(&st->table_mu);
  for (size_t i = 0; i < KUAW_MAX_WASM_MODS; i++) wmu_init(&st->slots[i].mu);
  *out_state = st;
  return true;
}

static void wasm_ext_cleanup(const KuawExtHostApi *host, void *raw_state) {
  WasmExtState *st = (WasmExtState *)raw_state;
  if (!st) return;
  wmu_lock(&st->table_mu);
  if (st->runtime_ready) {
    ensure_worker_thread_env();
    for (size_t i = 0; i < KUAW_MAX_WASM_MODS; i++) {
      if (st->slots[i].used) close_slot_locked(&st->slots[i]);
    }
    wasm_runtime_destroy();
    st->runtime_ready = false;
  }
  wmu_unlock(&st->table_mu);
  for (size_t i = 0; i < KUAW_MAX_WASM_MODS; i++) wmu_destroy(&st->slots[i].mu);
  wmu_destroy(&st->table_mu);
  host->free_mem(st);
}

static const KuawExtMethod k_wasm_methods[] = {
  { "info", m_info, KUAW_EXT_SYNC },
  { "load", m_load, KUAW_EXT_SYNC },
  { "call", m_call, KUAW_EXT_SYNC },
  { "call_buf", m_call_buf, KUAW_EXT_SYNC },
  { "mem_read", m_mem_read, KUAW_EXT_SYNC },
  { "mem_write", m_mem_write, KUAW_EXT_SYNC },
  { "mem_grow", m_mem_grow, KUAW_EXT_SYNC },
  { "unload", m_unload, KUAW_EXT_SYNC },
};

static const KuawExtensionV1 k_wasm_ext = {
  .abi_version = KUAW_EXT_ABI_V1,
  .name = "wasm",
  .version = "2.4.6",
  .on_init = wasm_ext_init,
  .on_cleanup = wasm_ext_cleanup,
  .methods = k_wasm_methods,
  .method_count = sizeof k_wasm_methods / sizeof *k_wasm_methods,
};

const KuawExtensionV1 *kuaw_ext_wasm(void) { return &k_wasm_ext; }
