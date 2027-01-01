// QuickJS-NG v0.19+ 默认引擎驱动（实现 KuawJsDriver）：
// 全五端通用超轻量默认驱动（~632 KB），支持 ArrayBuffer 零拷贝移交与原地钉住（ExtPin）。
#include "js_host.h"
#include "quickjs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__) && !defined(__SANITIZE_ADDRESS__)
#if !defined(__has_feature) || !__has_feature(address_sanitizer)
#include <malloc/malloc.h>
#define KUAW_HAS_MALLOC_RELIEF 1
#endif
#endif

static void kuaw_malloc_relief(void) {
#ifdef KUAW_HAS_MALLOC_RELIEF
  malloc_zone_pressure_relief(NULL, 0);
#endif
}

static JSContext *ctx;
static JSRuntime *rt;
static uint64_t g_last_idle_gc_ns;
static uint32_t g_dirty_calls_since_gc;

#ifdef KUAW_WITH_EXT
static int qjs_interrupt_cb(JSContext *c, void *opaque) {
  (void)c;
  (void)opaque;
  return js_host_is_stopping() ? 1 : 0;
}
#endif

static void *qjs_raw_buf_realloc(JSRuntime *r, void *opaque, void *ptr, size_t size) {
  (void)r;
  (void)opaque;
  if (size == 0) {
    free(ptr);
    return NULL;
  }
  return realloc(ptr, size);
}

#define FN(name) static JSValue name(JSContext *c, JSValueConst t, int ac, JSValueConst *av)
FN(f_now) { return JS_NewFloat64(c, (double)kuaw_now()); }
FN(f_cpu) { return JS_NewFloat64(c, (double)kuaw_cpu()); }
FN(f_js_engine) { return JS_NewString(c, "qjs"); }
FN(f_submit) {
  size_t n;
  uint32_t len;
  uint8_t *b = JS_GetArrayBuffer(c, &n, av[0]);
  if (!b || JS_ToUint32(c, &len, av[1]) || len > n) return JS_ThrowRangeError(c, "submit");
  host_submit(b, len);
  return JS_UNDEFINED;
}
// strs = [位置, 字符串, 位置, 字符串…]：编码进 buf 的 off 处，把偏移和长度回填到各自位置，返回总字节数；放不下返回 -1
FN(f_strs) {
  size_t cap;
  uint32_t n, off, o = 0;
  uint8_t *b = JS_GetArrayBuffer(c, &cap, av[1]);
  if (!b || JS_ToUint32(c, &n, av[2]) || JS_ToUint32(c, &off, av[3])) return JS_EXCEPTION;
  for (uint32_t i = 0; i < n; i += 2) {
    uint32_t at;
    size_t l;
    JSValue p = JS_GetPropertyUint32(c, av[0], i), v = JS_GetPropertyUint32(c, av[0], i + 1);
    JS_ToUint32(c, &at, p);
    const char *s = JS_ToCStringLen(c, &l, v);
    JS_FreeValue(c, v);
    if (!s) return JS_EXCEPTION;
    if (off + o + l > cap || (at + 2) * 4ull > off) {
      JS_FreeCString(c, s);
      return JS_NewInt32(c, -1);
    }
    memcpy(b + off + o, s, l);
    ((uint32_t *)b)[at] = o;
    ((uint32_t *)b)[at + 1] = (uint32_t)l;
    o += (uint32_t)l;
    JS_FreeCString(c, s);
  }
  return JS_NewUint32(c, o);
}
FN(f_log) {
  const char *s = JS_ToCString(c, av[0]);
  if (s) fprintf(stderr, "%s\n", s);
  JS_FreeCString(c, s);
  return JS_UNDEFINED;
}
FN(f_mem) {
  JSMemoryUsage u;
  JS_RunGC(rt);
  JS_ComputeMemoryUsage(rt, &u);
  return JS_NewFloat64(c, (double)u.malloc_size);
}
FN(f_read_file) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  size_t n = 0;
  char *b = js_host_slurp(p, &n);
  JS_FreeCString(c, p);
  if (!b) return JS_NULL;
  JSValue v = JS_NewStringLen(c, b, n);
  free(b);
  return v;
}
FN(f_write_file) {
  size_t n = 0;
  const char *p = JS_ToCString(c, av[0]);
  const char *s = p ? JS_ToCStringLen(c, &n, av[1]) : NULL;
  if (!p || !s) {
    JS_FreeCString(c, p);
    return JS_EXCEPTION;
  }
  bool ok = js_host_write_file(p, s, n, ac > 2 && JS_ToBool(c, av[2]) > 0);
  JS_FreeCString(c, s);
  JS_FreeCString(c, p);
  return JS_NewBool(c, ok);
}
FN(f_exists_file) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  bool ok = js_host_exists(p);
  JS_FreeCString(c, p);
  return JS_NewBool(c, ok);
}
FN(f_mkdirp) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  bool ok = js_host_mkdirp(p);
  JS_FreeCString(c, p);
  return JS_NewBool(c, ok);
}
FN(f_remove_file) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  bool ok = js_host_remove(p);
  JS_FreeCString(c, p);
  return JS_NewBool(c, ok);
}
FN(f_data_dir) {
  const char *app = (ac > 0 && !JS_IsUndefined(av[0]) && !JS_IsNull(av[0])) ? JS_ToCString(c, av[0]) : NULL;
  char out[1024];
  js_host_datadir(app ? app : "kuaw", out, sizeof out);
  if (app) JS_FreeCString(c, app);
  return JS_NewString(c, out);
}
FN(f_stat_file) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  char out[128];
  bool ok = js_host_stat(p, out, sizeof out);
  JS_FreeCString(c, p);
  return ok ? JS_NewString(c, out) : JS_NULL;
}
FN(f_list_dir) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  size_t len = 0;
  char *buf = js_host_listdir(p, &len);
  JS_FreeCString(c, p);
  if (!buf) return JS_NULL;
  JSValue v = JS_NewStringLen(c, buf, len);
  free(buf);
  return v;
}
FN(f_rename_file) {
  const char *from = JS_ToCString(c, av[0]);
  const char *to = from ? JS_ToCString(c, av[1]) : NULL;
  if (!from || !to) { JS_FreeCString(c, from); return JS_EXCEPTION; }
  bool ok = js_host_rename(from, to);
  JS_FreeCString(c, to);
  JS_FreeCString(c, from);
  return JS_NewBool(c, ok);
}
FN(f_copy_file) {
  const char *from = JS_ToCString(c, av[0]);
  const char *to = from ? JS_ToCString(c, av[1]) : NULL;
  if (!from || !to) { JS_FreeCString(c, from); return JS_EXCEPTION; }
  bool ok = js_host_copy(from, to);
  JS_FreeCString(c, to);
  JS_FreeCString(c, from);
  return JS_NewBool(c, ok);
}
FN(f_os_info) {
  char out[3072];
  js_host_osinfo(out, sizeof out);
  return JS_NewString(c, out);
}
FN(f_get_env) {
  const char *k = JS_ToCString(c, av[0]);
  if (!k) return JS_EXCEPTION;
  char out[4096];
  bool ok = js_host_getenv(k, out, sizeof out);
  JS_FreeCString(c, k);
  return ok ? JS_NewString(c, out) : JS_NULL;
}
FN(f_platform_info) { return JS_NewString(c, js_host_platform_info()); }
FN(f_exe_path) {
  char out[1024];
  return JS_NewString(c, js_host_self_exe(out, sizeof out) ? out : "");
}
FN(f_read_bytes) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  size_t n = 0;
  char *b = js_host_slurp(p, &n);
  JS_FreeCString(c, p);
  if (!b) return JS_NULL;
  JSValue ab = JS_NewArrayBuffer(c, (uint8_t *)b, n, 0, qjs_raw_buf_realloc, NULL, false);
  if (JS_IsException(ab)) free(b);
  return ab;
}
FN(f_write_bytes) {
  const char *p = JS_ToCString(c, av[0]);
  if (!p) return JS_EXCEPTION;
  size_t cap = 0;
  uint8_t *base = ac > 1 ? JS_GetArrayBuffer(c, &cap, av[1]) : NULL;
  uint32_t off = 0, len = (uint32_t)cap;
  if (!base || (ac > 2 && !JS_IsUndefined(av[2]) && JS_ToUint32(c, &off, av[2])) ||
      (ac > 3 && !JS_IsUndefined(av[3]) && JS_ToUint32(c, &len, av[3])) ||
      (size_t)off > cap || (size_t)len > cap - (size_t)off) {
    JS_FreeCString(c, p);
    return JS_ThrowRangeError(c, "writeBytes slice");
  }
  bool ok = js_host_write_bytes(p, base + off, len, ac > 4 && JS_ToBool(c, av[4]) > 0);
  JS_FreeCString(c, p);
  return JS_NewBool(c, ok);
}
FN(f_replace_exe) {
  const char *staged = ac > 0 ? JS_ToCString(c, av[0]) : NULL;
  if (!staged) return JS_EXCEPTION;
  const char *target = (ac > 1 && !JS_IsUndefined(av[1]) && !JS_IsNull(av[1])) ? JS_ToCString(c, av[1]) : NULL;
  const char *err = js_host_replace_exe(staged, target);
  JS_FreeCString(c, target);
  JS_FreeCString(c, staged);
  return JS_NewString(c, err ? err : "");
}
FN(f_relaunch) {
  const char *target = (ac > 0 && !JS_IsUndefined(av[0]) && !JS_IsNull(av[0])) ? JS_ToCString(c, av[0]) : NULL;
  const char *args = (ac > 1 && !JS_IsUndefined(av[1]) && !JS_IsNull(av[1])) ? JS_ToCString(c, av[1]) : NULL;
  bool ok = js_host_relaunch_exe(target, args);
  JS_FreeCString(c, args);
  JS_FreeCString(c, target);
  return JS_NewBool(c, ok);
}

static void report(const char *what, JSValueConst x) {
#ifdef KUAW_WITH_EXT
  if (js_host_is_stopping()) return;
#endif
  const char *s = JS_ToCString(ctx, x);
  JSValue k = JS_GetPropertyStr(ctx, x, "stack");
  const char *st = JS_IsUndefined(k) ? NULL : JS_ToCString(ctx, k);
  fprintf(stderr, "%s: %s\n%s", what, s ? s : "（无法转成文字）", st ? st : "");
  JS_FreeCString(ctx, s);
  JS_FreeCString(ctx, st);
  JS_FreeValue(ctx, k);
}
static bool failed(JSValue v) {
  bool e = JS_IsException(v);
  if (e) {
    JSValue x = JS_GetException(ctx);
    report("JS 出错", x);
    JS_FreeValue(ctx, x);
  }
  JS_FreeValue(ctx, v);
  return e;
}
static void rejected(JSContext *c, JSValueConst p, JSValueConst why, bool handled, void *o) {
  (void)c;
  (void)p;
  (void)o;
  if (!handled) report("Promise 没人接的错误", why);
}
static void jobs(void) {
  JSContext *c;
  int r;
  while ((r = JS_ExecutePendingJob(rt, &c)))
    if (r < 0) failed(JS_EXCEPTION);
}

#ifdef KUAW_WITH_EXT
typedef struct {
  KuawExtFreeFn free_fn;
  void *opaque;
  size_t len;
} QjsExtBufMeta;

static void *qjs_ext_buf_realloc(JSRuntime *r, void *opaque, void *ptr, size_t size) {
  (void)r;
  QjsExtBufMeta *m = (QjsExtBufMeta *)opaque;
  if (size == 0) {
    if (m) {
      if (m->free_fn && ptr) m->free_fn(ptr, m->len, m->opaque);
      free(m);
    }
    return NULL;
  }
  return NULL;
}

static JSValue wrap_ext_output_buffer(JSContext *c, KuawExtBuffer *ob) {
  if (!ob->present) return JS_NULL;
  uint8_t *ptr = ob->data;
  if (!ptr) {
    ptr = (uint8_t *)malloc(1);
    if (!ptr) return JS_ThrowOutOfMemory(c);
    ptr[0] = 0;
    ob->free_fn = kuaw_ext_std_free;
    ob->opaque = NULL;
  }
  QjsExtBufMeta *m = (QjsExtBufMeta *)malloc(sizeof *m);
  if (!m) return JS_ThrowOutOfMemory(c);
  m->free_fn = ob->free_fn;
  m->opaque = ob->opaque;
  m->len = ob->len;
  JSValue ab = JS_NewArrayBuffer(c, ptr, ob->len, 0, qjs_ext_buf_realloc, m, false);
  if (JS_IsException(ab)) {
    if (m->free_fn) m->free_fn(ptr, m->len, m->opaque);
    free(m);
    ob->present = false;
    ob->data = NULL;
    return ab;
  }
  ob->present = false;
  ob->data = NULL;
  ob->free_fn = NULL;
  return ab;
}

typedef struct ExtPin {
  struct ExtPin *next;
  uint32_t req_id;
  JSValue ab;
  bool transfer;
} ExtPin;
static ExtPin *g_ext_pins;

static bool extract_slice_arg(JSContext *c, JSValueConst ab_val, JSValueConst off_val, JSValueConst len_val,
                              const uint8_t **out_ptr, size_t *out_len) {
  *out_ptr = NULL;
  *out_len = 0;
  if (JS_IsNull(ab_val) || JS_IsUndefined(ab_val)) return true;
  size_t cap = 0;
  uint8_t *base = JS_GetArrayBuffer(c, &cap, ab_val);
  if (!base) return false;
  uint32_t off = 0, sub = (uint32_t)cap;
  if (!JS_IsUndefined(off_val)) JS_ToUint32(c, &off, off_val);
  if (!JS_IsUndefined(len_val)) JS_ToUint32(c, &sub, len_val);
  if ((size_t)off > cap || (size_t)sub > cap - (size_t)off) {
    JS_ThrowRangeError(c, "ext input slice out of bounds");
    return false;
  }
  *out_ptr = base + off;
  *out_len = (size_t)sub;
  return true;
}

FN(f_ext_list) {
  char stack_buf[4096];
  size_t n = kuaw_ext_list_json(stack_buf, sizeof stack_buf);
  if (n < sizeof stack_buf) return JS_NewStringLen(c, stack_buf, n);
  char *heap_buf = (char *)malloc(n + 1);
  if (!heap_buf) return JS_ThrowOutOfMemory(c);
  kuaw_ext_list_json(heap_buf, n + 1);
  JSValue v = JS_NewStringLen(c, heap_buf, n);
  free(heap_buf);
  return v;
}

FN(f_ext_sync) {
  size_t tlen = 0, in_len = 0;
  const char *ext = JS_ToCString(c, av[0]);
  const char *meth = ext ? JS_ToCString(c, av[1]) : NULL;
  const char *txt = (ext && meth) ? JS_ToCStringLen(c, &tlen, av[2]) : NULL;
  const uint8_t *in_ptr = NULL;
  if (!ext || !meth || !txt || (ac > 3 && !extract_slice_arg(c, av[3], ac > 4 ? av[4] : JS_UNDEFINED, ac > 5 ? av[5] : JS_UNDEFINED, &in_ptr, &in_len))) {
    JS_FreeCString(c, txt);
    JS_FreeCString(c, meth);
    JS_FreeCString(c, ext);
    return JS_EXCEPTION;
  }
  KuawExtResult res;
  kuaw_ext_call_sync(ext, meth, txt, tlen, in_ptr, in_len, &res);
  JS_FreeCString(c, txt);
  JS_FreeCString(c, meth);
  JS_FreeCString(c, ext);
  if (ac > 6 && JS_ToBool(c, av[6]) > 0 && ac > 3 && !JS_IsNull(av[3]) && !JS_IsUndefined(av[3])) {
    JS_DetachArrayBuffer(c, av[3]);
  }
  JSValue obj = JS_NewObject(c);
  JS_SetPropertyStr(c, obj, "ok", JS_NewBool(c, res.ok));
  JS_SetPropertyStr(c, obj, "text", JS_NewStringLen(c, res.text ? res.text : "", res.text ? res.text_len : 0));
  if (res.output.present) {
    JSValue ab = wrap_ext_output_buffer(c, &res.output);
    if (JS_IsException(ab)) {
      JS_FreeValue(c, obj);
      kuaw_ext_result_dispose(&res);
      return JS_EXCEPTION;
    }
    JS_SetPropertyStr(c, obj, "buffer", ab);
  }
  kuaw_ext_result_dispose(&res);
  return obj;
}

FN(f_ext_async) {
  uint32_t req_id = 0;
  size_t tlen = 0, in_len = 0;
  if (JS_ToUint32(c, &req_id, av[0]) || !req_id) return JS_ThrowRangeError(c, "extAsync reqId");
  const char *ext = JS_ToCString(c, av[1]);
  const char *meth = ext ? JS_ToCString(c, av[2]) : NULL;
  const char *txt = (ext && meth) ? JS_ToCStringLen(c, &tlen, av[3]) : NULL;
  const uint8_t *in_ptr = NULL;
  if (!ext || !meth || !txt || (ac > 4 && !extract_slice_arg(c, av[4], ac > 5 ? av[5] : JS_UNDEFINED, ac > 6 ? av[6] : JS_UNDEFINED, &in_ptr, &in_len))) {
    JS_FreeCString(c, txt);
    JS_FreeCString(c, meth);
    JS_FreeCString(c, ext);
    return JS_EXCEPTION;
  }
  bool has_ab = ac > 4 && !JS_IsNull(av[4]) && !JS_IsUndefined(av[4]);
  bool transfer = ac > 7 && JS_ToBool(c, av[7]) > 0;
  if (has_ab) {
    ExtPin *pin = (ExtPin *)malloc(sizeof *pin);
    if (pin) {
      pin->req_id = req_id;
      pin->ab = JS_DupValue(c, av[4]);
      pin->transfer = transfer;
      pin->next = g_ext_pins;
      g_ext_pins = pin;
      if (transfer) JS_SetImmutableArrayBuffer(av[4], true);
    }
  }
  bool ok = kuaw_ext_call_async(req_id, ext, meth, txt, tlen, in_ptr, in_len, js_host_on_ext_done, NULL);
  JS_FreeCString(c, txt);
  JS_FreeCString(c, meth);
  JS_FreeCString(c, ext);
  if (!ok && has_ab) {
    ExtPin **pp = &g_ext_pins;
    while (*pp) {
      if ((*pp)->req_id == req_id) {
        ExtPin *rm = *pp;
        *pp = rm->next;
        JS_FreeValue(c, rm->ab);
        free(rm);
        break;
      }
      pp = &(*pp)->next;
    }
  }
  return JS_NewBool(c, ok);
}

static void release_ext_pin(uint32_t req_id) {
  ExtPin **pp = &g_ext_pins;
  while (*pp) {
    if ((*pp)->req_id == req_id) {
      ExtPin *rm = *pp;
      *pp = rm->next;
      if (rm->transfer) {
        JS_SetImmutableArrayBuffer(rm->ab, false);
        JS_DetachArrayBuffer(ctx, rm->ab);
      }
      JS_FreeValue(ctx, rm->ab);
      free(rm);
      return;
    }
    pp = &(*pp)->next;
  }
}
#endif

static double qjs_call_method(const char *name, int n, JSValue *a) {
  double d = -1;
  g_dirty_calls_since_gc++;
  JSValue g = JS_GetGlobalObject(ctx), k = JS_GetPropertyStr(ctx, g, "kuaw"), f = JS_GetPropertyStr(ctx, k, name);
  if (JS_IsFunction(ctx, f)) {
    JSValue r = JS_Call(ctx, f, k, n, a);
    if (JS_IsNumber(r)) JS_ToFloat64(ctx, &d, r);
    failed(r);
    jobs();
  }
  JS_FreeValue(ctx, f);
  JS_FreeValue(ctx, k);
  JS_FreeValue(ctx, g);
  return d;
}

static bool qjs_init(void) {
  static const struct {
    const char *n;
    JSCFunction *f;
    int c;
  } fs[] = {
    {"now", f_now, 0}, {"cpu", f_cpu, 0}, {"jsEngine", f_js_engine, 0}, {"submit", f_submit, 2}, {"strs", f_strs, 4},
    {"log", f_log, 1}, {"mem", f_mem, 0}, {"readFile", f_read_file, 1}, {"writeFile", f_write_file, 3},
    {"existsFile", f_exists_file, 1}, {"mkdirp", f_mkdirp, 1}, {"removeFile", f_remove_file, 1}, {"dataDir", f_data_dir, 1},
    {"platformInfo", f_platform_info, 0}, {"exePath", f_exe_path, 0}, {"readBytes", f_read_bytes, 1},
    {"writeBytes", f_write_bytes, 5}, {"replaceExe", f_replace_exe, 2}, {"relaunch", f_relaunch, 2},
    {"statFile", f_stat_file, 1}, {"listDir", f_list_dir, 1}, {"renameFile", f_rename_file, 2},
    {"copyFile", f_copy_file, 2}, {"osInfo", f_os_info, 0}, {"getEnv", f_get_env, 1}
#ifdef KUAW_WITH_EXT
    , {"extList", f_ext_list, 0}, {"extSync", f_ext_sync, 7}, {"extAsync", f_ext_async, 8}
#endif
  };
  rt = JS_NewRuntime();
  if (!rt) return false;
  JS_SetMaxStackSize(rt, 2 << 20);
  JS_SetGCThreshold(rt, 1536 * 1024);
  JS_SetHostPromiseRejectionTracker(rt, rejected, NULL);
#ifdef KUAW_WITH_EXT
  JS_SetInterruptHandler(rt, qjs_interrupt_cb, NULL);
#endif
  ctx = JS_NewContext(rt);
  if (!ctx) return false;
  JSValue g = JS_GetGlobalObject(ctx), k = JS_NewObject(ctx);
  for (size_t i = 0; i < sizeof fs / sizeof *fs; i++) JS_SetPropertyStr(ctx, k, fs[i].n, JS_NewCFunction(ctx, fs[i].f, fs[i].n, fs[i].c));
  JS_SetPropertyStr(ctx, g, "kuaw", k);
  JS_FreeValue(ctx, g);
  return true;
}

static bool qjs_eval_bundle(const char *src, size_t len, const char *mod_name) {
  JSValue p = JS_Eval(ctx, src, len, mod_name, JS_EVAL_TYPE_MODULE);
  jobs();
  if (!JS_IsException(p) && JS_PromiseState(ctx, p) == JS_PROMISE_REJECTED) {
    JSValue r = JS_PromiseResult(ctx, p);
    JS_FreeValue(ctx, p);
    p = JS_Throw(ctx, r);
  }
  bool ok = !failed(p);
  if (ok && rt) {
    JS_RunGC(rt);
    kuaw_malloc_relief();
    g_last_idle_gc_ns = kuaw_now();
    g_dirty_calls_since_gc = 0;
  }
  return ok;
}

static double qjs_call_ontimer(void) {
  double d = qjs_call_method("ontimer", 0, NULL);
  if (d < 0.0 && g_dirty_calls_since_gc >= 64 && rt) {
    uint64_t now = kuaw_now();
    if (now > g_last_idle_gc_ns && now - g_last_idle_gc_ns >= 15000000000ull) {
      JS_RunGC(rt);
      g_last_idle_gc_ns = now;
      g_dirty_calls_since_gc = 0;
    }
  }
  return d;
}

static void qjs_call_onevent(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  JSValue a[4] = {JS_NewUint32(ctx, kind), JS_NewUint32(ctx, node), JS_NewUint32(ctx, seq), JS_NewStringLen(ctx, s, n)};
  qjs_call_method("onevent", 4, a);
  JS_FreeValue(ctx, a[3]);
}

#ifdef KUAW_WITH_EXT
static void qjs_call_onext(uint32_t req_id, KuawExtResult *res) {
  release_ext_pin(req_id);
  JSValue ab = res->output.present ? wrap_ext_output_buffer(ctx, &res->output) : JS_NULL;
  if (JS_IsException(ab)) {
    failed(ab);
    ab = JS_NULL;
  }
  JSValue ea[4] = {
    JS_NewUint32(ctx, req_id),
    JS_NewUint32(ctx, res->ok ? 1u : 0u),
    JS_NewStringLen(ctx, res->text ? res->text : "", res->text ? res->text_len : 0u),
    ab,
  };
  qjs_call_method("onext", 4, ea);
  JS_FreeValue(ctx, ea[2]);
  JS_FreeValue(ctx, ea[3]);
}

static void qjs_request_interrupt(void) {}
#endif

static void qjs_dispose(void) {
#ifdef KUAW_WITH_EXT
  while (g_ext_pins) {
    ExtPin *rm = g_ext_pins;
    g_ext_pins = rm->next;
    if (rm->transfer) JS_SetImmutableArrayBuffer(rm->ab, false);
    JS_FreeValue(ctx, rm->ab);
    free(rm);
  }
#endif
  if (ctx) { JS_FreeContext(ctx); ctx = NULL; }
  if (rt) { JS_FreeRuntime(rt); rt = NULL; }
}

static const KuawJsDriver g_qjs_driver = {
  .name = "qjs",
  .init = qjs_init,
  .eval_bundle = qjs_eval_bundle,
  .call_ontimer = qjs_call_ontimer,
  .call_onevent = qjs_call_onevent,
#ifdef KUAW_WITH_EXT
  .call_onext = qjs_call_onext,
  .request_interrupt = qjs_request_interrupt,
#endif
  .dispose = qjs_dispose,
};

const KuawJsDriver *kuaw_js_driver_active(void) { return &g_qjs_driver; }
