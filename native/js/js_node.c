// 桌面完整 Node.js / V8 N-API Sidecar 驱动（--js node，实现 KuawJsDriver）：
// 基于跨 Node 18~24+ 二进制永久冻结的纯 C Node-API（napi_*）在运行时按需动态加载外部 libnode 动态库
//（KUAW_LIBNODE_PATH 或同级 @kuaw-ext/js-node 提供的 libnode.dylib / libnode.dll / libnode.so），
// 主仓库编译期零 V8 / GN / Node 源码头文件依赖，且自身不捆绑 40+ MB 动态库。
#include "js_host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
typedef HMODULE NodeLibHandle;
static void *node_sym(NodeLibHandle h, const char *name) { return (void *)(uintptr_t)GetProcAddress(h, name); }
static void node_dlclose(NodeLibHandle h) { if (h) FreeLibrary(h); }
#else
#include <dlfcn.h>
typedef void *NodeLibHandle;
static void *node_sym(NodeLibHandle h, const char *name) { return dlsym(h, name); }
static void node_dlclose(NodeLibHandle h) { if (h) dlclose(h); }
#endif

// ---------- Node-API (N-API v8) 稳定纯 C ABI 子集声明 ----------
typedef struct napi_env__ *napi_env;
typedef struct napi_value__ *napi_value;
typedef struct napi_ref__ *napi_ref;
typedef struct napi_handle_scope__ *napi_handle_scope;
typedef struct napi_callback_info__ *napi_callback_info;
typedef enum { napi_ok = 0 } napi_status;
typedef enum { napi_undefined = 0, napi_null = 1, napi_boolean = 2, napi_number = 3, napi_string = 4, napi_object = 6, napi_function = 7 } napi_valuetype;
typedef napi_value (*napi_callback)(napi_env env, napi_callback_info info);
typedef void (*napi_finalize)(napi_env env, void *finalize_data, void *finalize_hint);

typedef struct {
  NodeLibHandle lib;
  napi_env (*create_env)(void);
  void (*destroy_env)(napi_env);
  void (*drain_microtasks)(napi_env);
  napi_status (*open_scope)(napi_env, napi_handle_scope *);
  napi_status (*close_scope)(napi_env, napi_handle_scope);
  napi_status (*get_global)(napi_env, napi_value *);
  napi_status (*get_undefined)(napi_env, napi_value *);
  napi_status (*get_null)(napi_env, napi_value *);
  napi_status (*get_boolean)(napi_env, bool, napi_value *);
  napi_status (*create_object)(napi_env, napi_value *);
  napi_status (*create_double)(napi_env, double, napi_value *);
  napi_status (*create_int32)(napi_env, int32_t, napi_value *);
  napi_status (*create_uint32)(napi_env, uint32_t, napi_value *);
  napi_status (*create_string_utf8)(napi_env, const char *, size_t, napi_value *);
  napi_status (*create_function)(napi_env, const char *, size_t, napi_callback, void *, napi_value *);
  napi_status (*set_named_property)(napi_env, napi_value, const char *, napi_value);
  napi_status (*get_named_property)(napi_env, napi_value, const char *, napi_value *);
  napi_status (*get_element)(napi_env, napi_value, uint32_t, napi_value *);
  napi_status (*typeof_val)(napi_env, napi_value, napi_valuetype *);
  napi_status (*get_cb_info)(napi_env, napi_callback_info, size_t *, napi_value *, napi_value *, void **);
  napi_status (*get_value_double)(napi_env, napi_value, double *);
  napi_status (*get_value_uint32)(napi_env, napi_value, uint32_t *);
  napi_status (*get_value_bool)(napi_env, napi_value, bool *);
  napi_status (*get_value_string_utf8)(napi_env, napi_value, char *, size_t, size_t *);
  napi_status (*is_arraybuffer)(napi_env, napi_value, bool *);
  napi_status (*get_arraybuffer_info)(napi_env, napi_value, void **, size_t *);
  napi_status (*create_external_arraybuffer)(napi_env, void *, size_t, napi_finalize, void *, napi_value *);
  napi_status (*create_arraybuffer)(napi_env, size_t, void **, napi_value *);
  napi_status (*detach_arraybuffer)(napi_env, napi_value);
  napi_status (*create_reference)(napi_env, napi_value, uint32_t, napi_ref *);
  napi_status (*delete_reference)(napi_env, napi_ref);
  napi_status (*get_reference_value)(napi_env, napi_ref, napi_value *);
  napi_status (*call_function)(napi_env, napi_value, napi_value, size_t, const napi_value *, napi_value *);
  napi_status (*run_script)(napi_env, napi_value, napi_value *);
  napi_status (*throw_error)(napi_env, const char *, const char *);
  napi_status (*is_exception_pending)(napi_env, bool *);
  napi_status (*get_and_clear_last_exception)(napi_env, napi_value *);
} NodeNapiTable;

static NodeNapiTable N;
static napi_env g_env;

static NodeLibHandle open_libnode_candidate(const char *path_utf8) {
  if (!path_utf8 || !path_utf8[0]) return NULL;
#ifdef _WIN32
  wchar_t w[1024];
  if (!MultiByteToWideChar(CP_UTF8, 0, path_utf8, -1, w, 1024)) return NULL;
  for (wchar_t *p = w; *p; p++) if (*p == L'/') *p = L'\\';
  return LoadLibraryExW(w, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
#else
  return dlopen(path_utf8, RTLD_NOW | RTLD_LOCAL);
#endif
}

static NodeLibHandle locate_and_open_libnode(void) {
  char env_path[2048];
  if (js_host_getenv("KUAW_LIBNODE_PATH", env_path, sizeof env_path) && env_path[0]) {
    return open_libnode_candidate(env_path);
  }
  char exe[1024];
  if (js_host_self_exe(exe, sizeof exe)) {
    char *slash = strrchr(exe, '/');
#ifdef _WIN32
    char *bslash = strrchr(exe, '\\');
    if (!slash || (bslash && bslash > slash)) slash = bslash;
#endif
    if (slash) {
      *slash = 0;
      char cand[1280];
#if defined(_WIN32)
      snprintf(cand, sizeof cand, "%s\\libnode.dll", exe);
      NodeLibHandle h = open_libnode_candidate(cand);
      if (h) return h;
#elif defined(__APPLE__)
      snprintf(cand, sizeof cand, "%s/libnode.dylib", exe);
      NodeLibHandle h = open_libnode_candidate(cand);
      if (h) return h;
      snprintf(cand, sizeof cand, "%s/../PlugIns/libnode.dylib", exe);
      h = open_libnode_candidate(cand);
      if (h) return h;
#else
      snprintf(cand, sizeof cand, "%s/libnode.so", exe);
      NodeLibHandle h = open_libnode_candidate(cand);
      if (h) return h;
#endif
    }
  }
#if defined(_WIN32)
  return open_libnode_candidate("libnode.dll");
#elif defined(__APPLE__)
  return open_libnode_candidate("libnode.dylib");
#else
  return open_libnode_candidate("libnode.so");
#endif
}

static napi_value n_undef(napi_env e) { napi_value v = NULL; N.get_undefined(e, &v); return v; }
static napi_value n_null(napi_env e) { napi_value v = NULL; N.get_null(e, &v); return v; }
static napi_value n_bool(napi_env e, bool b) { napi_value v = NULL; N.get_boolean(e, b, &v); return v; }
static napi_value n_num(napi_env e, double d) { napi_value v = NULL; N.create_double(e, d, &v); return v; }
static napi_value n_str(napi_env e, const char *s, size_t len) { napi_value v = NULL; N.create_string_utf8(e, s ? s : "", len, &v); return v; }
static napi_value n_cstr(napi_env e, const char *s) { return n_str(e, s ? s : "", s ? strlen(s) : 0); }

static char *n_to_utf8(napi_env e, napi_value v, size_t *out_len) {
  if (out_len) *out_len = 0;
  size_t len = 0;
  if (N.get_value_string_utf8(e, v, NULL, 0, &len) != napi_ok) return NULL;
  char *buf = (char *)malloc(len + 1);
  if (!buf) return NULL;
  N.get_value_string_utf8(e, v, buf, len + 1, &len);
  buf[len] = 0;
  if (out_len) *out_len = len;
  return buf;
}

static void n_check_exc(const char *what) {
#ifdef KUAW_WITH_EXT
  if (js_host_is_stopping()) return;
#endif
  bool pend = false;
  if (!g_env || N.is_exception_pending(g_env, &pend) != napi_ok || !pend) return;
  napi_value ex = NULL;
  N.get_and_clear_last_exception(g_env, &ex);
  if (!ex) return;
  napi_value msg_v = NULL;
  char *s = NULL;
  if (N.get_named_property(g_env, ex, "stack", &msg_v) == napi_ok && msg_v) s = n_to_utf8(g_env, msg_v, NULL);
  if (!s && N.get_named_property(g_env, ex, "message", &msg_v) == napi_ok && msg_v) s = n_to_utf8(g_env, msg_v, NULL);
  if (!s) s = n_to_utf8(g_env, ex, NULL);
  fprintf(stderr, "%s: %s\n", what, s ? s : "（N-API 异常）");
  free(s);
}

static void n_free_malloc_cb(napi_env e, void *data, void *hint) {
  (void)e;
  (void)hint;
  free(data);
}

#define NFN(name) static napi_value name(napi_env e, napi_callback_info info)
NFN(f_now) { (void)info; return n_num(e, (double)kuaw_now()); }
NFN(f_cpu) { (void)info; return n_num(e, (double)kuaw_cpu()); }
NFN(f_js_engine) { (void)info; return n_cstr(e, "node"); }
NFN(f_submit) {
  size_t ac = 2; napi_value av[2]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  void *b = NULL; size_t n = 0; uint32_t len = 0;
  if (ac < 2 || N.get_arraybuffer_info(e, av[0], &b, &n) != napi_ok || N.get_value_uint32(e, av[1], &len) != napi_ok || len > n) {
    N.throw_error(e, NULL, "submit");
    return n_undef(e);
  }
  host_submit(b, len);
  return n_undef(e);
}
NFN(f_strs) {
  size_t ac = 4; napi_value av[4]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  void *raw = NULL; size_t cap = 0; uint32_t n = 0, off = 0, o = 0;
  if (ac < 4 || N.get_arraybuffer_info(e, av[1], &raw, &cap) != napi_ok ||
      N.get_value_uint32(e, av[2], &n) != napi_ok || N.get_value_uint32(e, av[3], &off) != napi_ok) {
    N.throw_error(e, NULL, "strs");
    return n_undef(e);
  }
  uint8_t *b = (uint8_t *)raw;
  for (uint32_t i = 0; i < n; i += 2) {
    napi_value pv = NULL, sv = NULL; uint32_t at = 0; size_t l = 0;
    N.get_element(e, av[0], i, &pv);
    N.get_element(e, av[0], i + 1, &sv);
    N.get_value_uint32(e, pv, &at);
    char *s = n_to_utf8(e, sv, &l);
    if (!s) return n_undef(e);
    if (off + o + l > cap || (at + 2) * 4ull > off) {
      free(s);
      napi_value neg = NULL; N.create_int32(e, -1, &neg); return neg;
    }
    if (l) memcpy(b + off + o, s, l);
    ((uint32_t *)b)[at] = o;
    ((uint32_t *)b)[at + 1] = (uint32_t)l;
    o += (uint32_t)l;
    free(s);
  }
  napi_value rv = NULL; N.create_uint32(e, o, &rv); return rv;
}
NFN(f_log) {
  size_t ac = 1; napi_value av[1]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  if (ac > 0) { char *s = n_to_utf8(e, av[0], NULL); if (s) { fprintf(stderr, "%s\n", s); free(s); } }
  return n_undef(e);
}
NFN(f_mem) { (void)info; return n_num(e, 0); }
NFN(f_read_file) {
  size_t ac = 1; napi_value av[1]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *p = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL;
  if (!p) return n_null(e);
  size_t n = 0; char *b = js_host_slurp(p, &n); free(p);
  if (!b) return n_null(e);
  napi_value v = n_str(e, b, n); free(b); return v;
}
NFN(f_write_file) {
  size_t ac = 3; napi_value av[3]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  size_t n = 0;
  char *p = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL;
  char *s = (p && ac > 1) ? n_to_utf8(e, av[1], &n) : NULL;
  if (!p || !s) { free(p); free(s); return n_bool(e, false); }
  bool own = false; if (ac > 2) N.get_value_bool(e, av[2], &own);
  bool ok = js_host_write_file(p, s, n, own);
  free(s); free(p);
  return n_bool(e, ok);
}
NFN(f_exists_file) {
  size_t ac = 1; napi_value av[1]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *p = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL;
  bool ok = p && js_host_exists(p); free(p); return n_bool(e, ok);
}
NFN(f_mkdirp) {
  size_t ac = 1; napi_value av[1]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *p = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL;
  bool ok = p && js_host_mkdirp(p); free(p); return n_bool(e, ok);
}
NFN(f_remove_file) {
  size_t ac = 1; napi_value av[1]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *p = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL;
  bool ok = p && js_host_remove(p); free(p); return n_bool(e, ok);
}
NFN(f_data_dir) {
  size_t ac = 1; napi_value av[1]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *app = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL;
  char out[1024]; js_host_datadir(app ? app : "kuaw", out, sizeof out); free(app);
  return n_cstr(e, out);
}
NFN(f_stat_file) {
  size_t ac = 1; napi_value av[1]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *p = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL;
  char out[128]; bool ok = p && js_host_stat(p, out, sizeof out); free(p);
  return ok ? n_cstr(e, out) : n_null(e);
}
NFN(f_list_dir) {
  size_t ac = 1; napi_value av[1]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *p = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL;
  size_t len = 0; char *buf = p ? js_host_listdir(p, &len) : NULL; free(p);
  if (!buf) return n_null(e);
  napi_value v = n_str(e, buf, len); free(buf); return v;
}
NFN(f_rename_file) {
  size_t ac = 2; napi_value av[2]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *f = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL, *t = ac > 1 ? n_to_utf8(e, av[1], NULL) : NULL;
  bool ok = f && t && js_host_rename(f, t); free(t); free(f); return n_bool(e, ok);
}
NFN(f_copy_file) {
  size_t ac = 2; napi_value av[2]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *f = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL, *t = ac > 1 ? n_to_utf8(e, av[1], NULL) : NULL;
  bool ok = f && t && js_host_copy(f, t); free(t); free(f); return n_bool(e, ok);
}
NFN(f_os_info) { (void)info; char out[3072]; js_host_osinfo(out, sizeof out); return n_cstr(e, out); }
NFN(f_get_env) {
  size_t ac = 1; napi_value av[1]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *k = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL;
  char out[4096]; bool ok = k && js_host_getenv(k, out, sizeof out); free(k);
  return ok ? n_cstr(e, out) : n_null(e);
}
NFN(f_platform_info) { (void)info; return n_cstr(e, js_host_platform_info()); }
NFN(f_exe_path) { (void)info; char out[1024]; return n_cstr(e, js_host_self_exe(out, sizeof out) ? out : ""); }
NFN(f_read_bytes) {
  size_t ac = 1; napi_value av[1]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *p = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL;
  size_t n = 0; char *b = p ? js_host_slurp(p, &n) : NULL; free(p);
  if (!b) return n_null(e);
  napi_value ab = NULL;
  if (N.create_external_arraybuffer && N.create_external_arraybuffer(e, b, n, n_free_malloc_cb, NULL, &ab) == napi_ok && ab) return ab;
  void *dst = NULL;
  if (N.create_arraybuffer(e, n, &dst, &ab) == napi_ok && dst && n) memcpy(dst, b, n);
  free(b);
  return ab ? ab : n_null(e);
}
NFN(f_write_bytes) {
  size_t ac = 5; napi_value av[5]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *p = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL;
  void *base = NULL; size_t cap = 0;
  if (!p || ac < 2 || N.get_arraybuffer_info(e, av[1], &base, &cap) != napi_ok) { free(p); return n_bool(e, false); }
  uint32_t off = 0, len = (uint32_t)cap; bool append = false;
  if (ac > 2) N.get_value_uint32(e, av[2], &off);
  if (ac > 3) N.get_value_uint32(e, av[3], &len);
  if (ac > 4) N.get_value_bool(e, av[4], &append);
  if ((size_t)off > cap || (size_t)len > cap - (size_t)off) { free(p); N.throw_error(e, NULL, "writeBytes slice"); return n_undef(e); }
  bool ok = js_host_write_bytes(p, (const uint8_t *)base + off, len, append);
  free(p);
  return n_bool(e, ok);
}
NFN(f_replace_exe) {
  size_t ac = 2; napi_value av[2]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *s = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL, *t = ac > 1 ? n_to_utf8(e, av[1], NULL) : NULL;
  const char *err = js_host_replace_exe(s ? s : "", t); free(t); free(s);
  return n_cstr(e, err ? err : "");
}
NFN(f_relaunch) {
  size_t ac = 2; napi_value av[2]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  char *t = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL, *a = ac > 1 ? n_to_utf8(e, av[1], NULL) : NULL;
  bool ok = js_host_relaunch_exe(t, a); free(a); free(t);
  return n_bool(e, ok);
}

#ifdef KUAW_WITH_EXT
typedef struct {
  KuawExtFreeFn free_fn;
  void *opaque;
  size_t len;
} NodeExtBufMeta;

typedef struct NodeExtPin {
  struct NodeExtPin *next;
  uint32_t req_id;
  napi_ref ref;
  bool transfer;
} NodeExtPin;
static NodeExtPin *g_node_pins;

static void node_release_pin(uint32_t req_id) {
  NodeExtPin **pp = &g_node_pins;
  while (*pp) {
    if ((*pp)->req_id == req_id) {
      NodeExtPin *rm = *pp;
      *pp = rm->next;
      if (g_env && rm->ref) {
        if (rm->transfer && N.detach_arraybuffer && N.get_reference_value) {
          napi_value ab = NULL;
          if (N.get_reference_value(g_env, rm->ref, &ab) == napi_ok && ab) N.detach_arraybuffer(g_env, ab);
        }
        if (N.delete_reference) N.delete_reference(g_env, rm->ref);
      }
      free(rm);
      return;
    }
    pp = &(*pp)->next;
  }
}

static void n_ext_buf_fin(napi_env e, void *data, void *hint) {
  (void)e;
  NodeExtBufMeta *m = (NodeExtBufMeta *)hint;
  if (m) {
    if (m->free_fn && data) m->free_fn(data, m->len, m->opaque);
    free(m);
  }
}

static napi_value n_wrap_ext_out(napi_env e, KuawExtBuffer *ob) {
  if (!ob->present) return n_null(e);
  if (N.create_external_arraybuffer) {
    NodeExtBufMeta *m = (NodeExtBufMeta *)malloc(sizeof *m);
    if (m) {
      m->free_fn = ob->free_fn; m->opaque = ob->opaque; m->len = ob->len;
      napi_value ab = NULL;
      if (N.create_external_arraybuffer(e, ob->data, ob->len, n_ext_buf_fin, m, &ab) == napi_ok && ab) {
        ob->present = false; ob->data = NULL; ob->free_fn = NULL;
        return ab;
      }
      free(m);
    }
  }
  napi_value ab = NULL; void *dst = NULL;
  if (N.create_arraybuffer(e, ob->len, &dst, &ab) == napi_ok && dst && ob->len && ob->data) memcpy(dst, ob->data, ob->len);
  return ab ? ab : n_null(e);
}

NFN(f_ext_list) {
  (void)info;
  char buf[4096];
  size_t n = kuaw_ext_list_json(buf, sizeof buf);
  return n_str(e, buf, n < sizeof buf ? n : sizeof buf - 1);
}
NFN(f_ext_sync) {
  size_t ac = 7; napi_value av[7]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  size_t tlen = 0, in_len = 0;
  char *ext = ac > 0 ? n_to_utf8(e, av[0], NULL) : NULL;
  char *meth = ac > 1 ? n_to_utf8(e, av[1], NULL) : NULL;
  char *txt = ac > 2 ? n_to_utf8(e, av[2], &tlen) : NULL;
  const uint8_t *in_ptr = NULL;
  if (ac > 3) {
    bool is_ab = false; N.is_arraybuffer(e, av[3], &is_ab);
    if (is_ab) {
      void *base = NULL; size_t cap = 0; uint32_t off = 0, sub = 0;
      N.get_arraybuffer_info(e, av[3], &base, &cap);
      sub = (uint32_t)cap;
      if (ac > 4) N.get_value_uint32(e, av[4], &off);
      if (ac > 5) N.get_value_uint32(e, av[5], &sub);
      if ((size_t)off <= cap && (size_t)sub <= cap - (size_t)off) { in_ptr = (const uint8_t *)base + off; in_len = sub; }
    }
  }
  KuawExtResult res;
  kuaw_ext_call_sync(ext ? ext : "", meth ? meth : "", txt ? txt : "", tlen, in_ptr, in_len, &res);
  free(txt); free(meth); free(ext);
  bool tr = false; if (ac > 6) N.get_value_bool(e, av[6], &tr);
  if (tr && ac > 3 && N.detach_arraybuffer) N.detach_arraybuffer(e, av[3]);
  napi_value obj = NULL; N.create_object(e, &obj);
  N.set_named_property(e, obj, "ok", n_bool(e, res.ok));
  N.set_named_property(e, obj, "text", n_str(e, res.text ? res.text : "", res.text ? res.text_len : 0));
  if (res.output.present) N.set_named_property(e, obj, "buffer", n_wrap_ext_out(e, &res.output));
  kuaw_ext_result_dispose(&res);
  return obj;
}
NFN(f_ext_async) {
  size_t ac = 8; napi_value av[8]; N.get_cb_info(e, info, &ac, av, NULL, NULL);
  uint32_t req_id = 0; size_t tlen = 0, in_len = 0;
  if (ac < 4 || N.get_value_uint32(e, av[0], &req_id) != napi_ok || !req_id) return n_bool(e, false);
  char *ext = n_to_utf8(e, av[1], NULL), *meth = n_to_utf8(e, av[2], NULL), *txt = n_to_utf8(e, av[3], &tlen);
  const uint8_t *in_ptr = NULL;
  bool has_ab = false;
  bool transfer = false;
  if (ac > 7) N.get_value_bool(e, av[7], &transfer);
  if (ac > 4) {
    bool is_ab = false; N.is_arraybuffer(e, av[4], &is_ab);
    if (is_ab) {
      has_ab = true;
      void *base = NULL; size_t cap = 0; uint32_t off = 0, sub = 0;
      N.get_arraybuffer_info(e, av[4], &base, &cap);
      sub = (uint32_t)cap;
      if (ac > 5) N.get_value_uint32(e, av[5], &off);
      if (ac > 6) N.get_value_uint32(e, av[6], &sub);
      if ((size_t)off <= cap && (size_t)sub <= cap - (size_t)off) { in_ptr = (const uint8_t *)base + off; in_len = sub; }
    }
  }
  if (has_ab && N.create_reference) {
    NodeExtPin *pin = (NodeExtPin *)malloc(sizeof *pin);
    if (pin) {
      pin->req_id = req_id;
      pin->ref = NULL;
      pin->transfer = transfer;
      N.create_reference(e, av[4], 1, &pin->ref);
      pin->next = g_node_pins;
      g_node_pins = pin;
    }
  }
  bool ok = kuaw_ext_call_async(req_id, ext ? ext : "", meth ? meth : "", txt ? txt : "", tlen, in_ptr, in_len, js_host_on_ext_done, NULL);
  free(txt); free(meth); free(ext);
  if (!ok && has_ab) node_release_pin(req_id);
  return n_bool(e, ok);
}
#endif

#define LOAD_SYM(field, sym_name) \
  do { \
    *(void **)(&N.field) = node_sym(N.lib, sym_name); \
    if (!N.field) { fprintf(stderr, "libnode 缺少 N-API 符号: %s\n", sym_name); return false; } \
  } while (0)

static bool node_drv_init(void) {
  N.lib = locate_and_open_libnode();
  if (!N.lib) {
    fprintf(stderr, "未找到外部 libnode 动态库：请安装 @kuaw-ext/js-node 或通过环境变量 KUAW_LIBNODE_PATH 指定 libnode.dylib / libnode.dll / libnode.so\n");
    return false;
  }
  *(void **)(&N.create_env) = node_sym(N.lib, "kuaw_libnode_create_env");
  *(void **)(&N.destroy_env) = node_sym(N.lib, "kuaw_libnode_destroy_env");
  *(void **)(&N.drain_microtasks) = node_sym(N.lib, "kuaw_libnode_drain_microtasks");
  if (!N.create_env) {
    fprintf(stderr, "已加载 libnode，但缺少嵌入引导入口 kuaw_libnode_create_env（请使用 @kuaw-ext/js-node 预编译 Sidecar 动态库）\n");
    return false;
  }
  LOAD_SYM(open_scope, "napi_open_handle_scope");
  LOAD_SYM(close_scope, "napi_close_handle_scope");
  LOAD_SYM(get_global, "napi_get_global");
  LOAD_SYM(get_undefined, "napi_get_undefined");
  LOAD_SYM(get_null, "napi_get_null");
  LOAD_SYM(get_boolean, "napi_get_boolean");
  LOAD_SYM(create_object, "napi_create_object");
  LOAD_SYM(create_double, "napi_create_double");
  LOAD_SYM(create_int32, "napi_create_int32");
  LOAD_SYM(create_uint32, "napi_create_uint32");
  LOAD_SYM(create_string_utf8, "napi_create_string_utf8");
  LOAD_SYM(create_function, "napi_create_function");
  LOAD_SYM(set_named_property, "napi_set_named_property");
  LOAD_SYM(get_named_property, "napi_get_named_property");
  LOAD_SYM(get_element, "napi_get_element");
  LOAD_SYM(typeof_val, "napi_typeof");
  LOAD_SYM(get_cb_info, "napi_get_cb_info");
  LOAD_SYM(get_value_double, "napi_get_value_double");
  LOAD_SYM(get_value_uint32, "napi_get_value_uint32");
  LOAD_SYM(get_value_bool, "napi_get_value_bool");
  LOAD_SYM(get_value_string_utf8, "napi_get_value_string_utf8");
  LOAD_SYM(is_arraybuffer, "napi_is_arraybuffer");
  LOAD_SYM(get_arraybuffer_info, "napi_get_arraybuffer_info");
  LOAD_SYM(create_arraybuffer, "napi_create_arraybuffer");
  *(void **)(&N.create_external_arraybuffer) = node_sym(N.lib, "napi_create_external_arraybuffer");
  *(void **)(&N.detach_arraybuffer) = node_sym(N.lib, "napi_detach_arraybuffer");
  *(void **)(&N.create_reference) = node_sym(N.lib, "napi_create_reference");
  *(void **)(&N.delete_reference) = node_sym(N.lib, "napi_delete_reference");
  *(void **)(&N.get_reference_value) = node_sym(N.lib, "napi_get_reference_value");
  LOAD_SYM(call_function, "napi_call_function");
  LOAD_SYM(run_script, "napi_run_script");
  LOAD_SYM(throw_error, "napi_throw_error");
  LOAD_SYM(is_exception_pending, "napi_is_exception_pending");
  LOAD_SYM(get_and_clear_last_exception, "napi_get_and_clear_last_exception");

  g_env = N.create_env();
  if (!g_env) return false;

  static const struct { const char *n; napi_callback f; } fs[] = {
    {"now", f_now}, {"cpu", f_cpu}, {"jsEngine", f_js_engine}, {"submit", f_submit}, {"strs", f_strs},
    {"log", f_log}, {"mem", f_mem}, {"readFile", f_read_file}, {"writeFile", f_write_file},
    {"existsFile", f_exists_file}, {"mkdirp", f_mkdirp}, {"removeFile", f_remove_file}, {"dataDir", f_data_dir},
    {"platformInfo", f_platform_info}, {"exePath", f_exe_path}, {"readBytes", f_read_bytes},
    {"writeBytes", f_write_bytes}, {"replaceExe", f_replace_exe}, {"relaunch", f_relaunch},
    {"statFile", f_stat_file}, {"listDir", f_list_dir}, {"renameFile", f_rename_file},
    {"copyFile", f_copy_file}, {"osInfo", f_os_info}, {"getEnv", f_get_env}
#ifdef KUAW_WITH_EXT
    , {"extList", f_ext_list}, {"extSync", f_ext_sync}, {"extAsync", f_ext_async}
#endif
  };
  napi_handle_scope sc = NULL;
  N.open_scope(g_env, &sc);
  napi_value g = NULL, k = NULL;
  N.get_global(g_env, &g);
  N.create_object(g_env, &k);
  for (size_t i = 0; i < sizeof fs / sizeof *fs; i++) {
    napi_value fn = NULL;
    N.create_function(g_env, fs[i].n, strlen(fs[i].n), fs[i].f, NULL, &fn);
    N.set_named_property(g_env, k, fs[i].n, fn);
  }
  N.set_named_property(g_env, g, "kuaw", k);
  N.close_scope(g_env, sc);
  return true;
}

static bool node_drv_eval_bundle(const char *src, size_t len, const char *mod_name) {
  (void)mod_name;
  size_t clean_len = js_host_strip_esm_tail(src, len);
  napi_handle_scope sc = NULL;
  N.open_scope(g_env, &sc);
  napi_value code = n_str(g_env, src, clean_len), res = NULL;
  napi_status st = N.run_script(g_env, code, &res);
  if (N.drain_microtasks) N.drain_microtasks(g_env);
  n_check_exc("JS 出错");
  N.close_scope(g_env, sc);
  return st == napi_ok;
}

static double node_call_method(const char *name, size_t argc, const napi_value *argv) {
  double d = -1;
  napi_value g = NULL, k = NULL, f = NULL;
  if (N.get_global(g_env, &g) == napi_ok && N.get_named_property(g_env, g, "kuaw", &k) == napi_ok &&
      N.get_named_property(g_env, k, name, &f) == napi_ok && f) {
    napi_valuetype ty = napi_undefined;
    N.typeof_val(g_env, f, &ty);
    if (ty == napi_function) {
      napi_value rv = NULL;
      N.call_function(g_env, k, f, argc, argv, &rv);
      if (N.drain_microtasks) N.drain_microtasks(g_env);
      n_check_exc("JS 出错");
      if (rv) N.get_value_double(g_env, rv, &d);
    }
  }
  return d;
}

static double node_drv_ontimer(void) {
  napi_handle_scope sc = NULL;
  N.open_scope(g_env, &sc);
  double d = node_call_method("ontimer", 0, NULL);
  N.close_scope(g_env, sc);
  return d;
}

static void node_drv_onevent(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  napi_handle_scope sc = NULL;
  N.open_scope(g_env, &sc);
  napi_value a[4] = { n_num(g_env, kind), n_num(g_env, node), n_num(g_env, seq), n_str(g_env, s, n) };
  node_call_method("onevent", 4, a);
  N.close_scope(g_env, sc);
}

#ifdef KUAW_WITH_EXT
static void node_drv_onext(uint32_t req_id, KuawExtResult *res) {
  napi_handle_scope sc = NULL;
  N.open_scope(g_env, &sc);
  node_release_pin(req_id);
  napi_value ea[4] = {
    n_num(g_env, req_id),
    n_num(g_env, res->ok ? 1 : 0),
    n_str(g_env, res->text ? res->text : "", res->text ? res->text_len : 0),
    res->output.present ? n_wrap_ext_out(g_env, &res->output) : n_null(g_env),
  };
  node_call_method("onext", 4, ea);
  N.close_scope(g_env, sc);
}
static void node_drv_interrupt(void) {}
#endif

static void node_drv_dispose(void) {
#ifdef KUAW_WITH_EXT
  while (g_node_pins) {
    NodeExtPin *rm = g_node_pins;
    g_node_pins = rm->next;
    if (g_env && rm->ref && N.delete_reference) N.delete_reference(g_env, rm->ref);
    free(rm);
  }
#endif
  if (g_env && N.destroy_env) { N.destroy_env(g_env); g_env = NULL; }
  if (N.lib) { node_dlclose(N.lib); memset(&N, 0, sizeof N); }
}

static const KuawJsDriver g_node_driver = {
  .name = "node",
  .init = node_drv_init,
  .eval_bundle = node_drv_eval_bundle,
  .call_ontimer = node_drv_ontimer,
  .call_onevent = node_drv_onevent,
#ifdef KUAW_WITH_EXT
  .call_onext = node_drv_onext,
  .request_interrupt = node_drv_interrupt,
#endif
  .dispose = node_drv_dispose,
};

const KuawJsDriver *kuaw_js_driver_active(void) { return &g_node_driver; }
