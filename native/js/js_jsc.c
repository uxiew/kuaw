// Apple JavaScriptCore 系统引擎驱动（--js jsc，实现 KuawJsDriver）：
// - 复用 macOS / iOS 系统自带 JavaScriptCore.framework 纯 C 接口（二进制体积 +0 KB，比内嵌 QuickJS 反而缩减 ~500 KB）；
// - macOS 端自动启用四层 FTL/DFG JIT（重计算吞吐较解释器提速 20x~60x），iOS 端由系统框架自动运行合规无 JIT 解释模式；
// - 支持 JSObjectMakeArrayBufferWithBytesNoCopy 零拷贝二进制收发及 UTF-16 <-> UTF-8 含内嵌 NUL 字节无损编解码。
#ifdef __APPLE__
#include "js_host.h"
#include <JavaScriptCore/JavaScript.h>
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static JSGlobalContextRef ctx;

static JSStringRef jsc_str_from_utf8(const char *s, size_t len) {
  if (!s || !len) return JSStringCreateWithUTF8CString("");
  if (!memchr(s, 0, len)) {
    char stack_buf[512];
    char *tmp = len < sizeof stack_buf ? stack_buf : (char *)malloc(len + 1);
    if (!tmp) return JSStringCreateWithUTF8CString("");
    memcpy(tmp, s, len);
    tmp[len] = 0;
    JSStringRef r = JSStringCreateWithUTF8CString(tmp);
    if (tmp != stack_buf) free(tmp);
    return r;
  }
  // 含内嵌 '\0' 字节（如自定义二进制协议分隔串）时走 UTF-8 -> UTF-16 精确路径，避免 C 字符串截断
  JSChar *u16 = (JSChar *)malloc((len + 1) * sizeof(JSChar));
  if (!u16) return JSStringCreateWithUTF8CString("");
  size_t o = 0;
  for (size_t i = 0; i < len;) {
    uint8_t b0 = (uint8_t)s[i++];
    if (b0 < 0x80) {
      u16[o++] = (JSChar)b0;
    } else if ((b0 & 0xe0) == 0xc0 && i < len && ((uint8_t)s[i] & 0xc0) == 0x80) {
      u16[o++] = (JSChar)(((b0 & 0x1fu) << 6) | ((uint8_t)s[i++] & 0x3fu));
    } else if ((b0 & 0xf0) == 0xe0 && i + 1 < len && ((uint8_t)s[i] & 0xc0) == 0x80 && ((uint8_t)s[i + 1] & 0xc0) == 0x80) {
      uint32_t cp = ((b0 & 0x0fu) << 12) | (((uint8_t)s[i] & 0x3fu) << 6) | ((uint8_t)s[i + 1] & 0x3fu);
      i += 2;
      u16[o++] = (JSChar)cp;
    } else if ((b0 & 0xf8) == 0xf0 && i + 2 < len && ((uint8_t)s[i] & 0xc0) == 0x80 &&
               ((uint8_t)s[i + 1] & 0xc0) == 0x80 && ((uint8_t)s[i + 2] & 0xc0) == 0x80) {
      uint32_t cp = (((b0 & 0x07u) << 18) | (((uint8_t)s[i] & 0x3fu) << 12) |
                     (((uint8_t)s[i + 1] & 0x3fu) << 6) | ((uint8_t)s[i + 2] & 0x3fu)) - 0x10000u;
      i += 3;
      u16[o++] = (JSChar)(0xd800u + (cp >> 10));
      u16[o++] = (JSChar)(0xdc00u + (cp & 0x3ffu));
    } else {
      u16[o++] = 0xfffdu;
    }
  }
  JSStringRef r = JSStringCreateWithCharacters(u16, o);
  free(u16);
  return r;
}

static JSValueRef jsc_val_str_len(JSContextRef c, const char *s, size_t len) {
  JSStringRef js = jsc_str_from_utf8(s, len);
  JSValueRef v = JSValueMakeString(c, js);
  JSStringRelease(js);
  return v;
}

static JSValueRef jsc_val_cstr(JSContextRef c, const char *s) {
  return jsc_val_str_len(c, s ? s : "", s ? strlen(s) : 0);
}

static char *jsc_to_utf8_len(JSContextRef c, JSValueRef v, size_t *out_len, JSValueRef *ex) {
  if (out_len) *out_len = 0;
  JSStringRef s = JSValueToStringCopy(c, v, ex);
  if (!s) return NULL;
  size_t len16 = JSStringGetLength(s);
  const JSChar *u16 = JSStringGetCharactersPtr(s);
  if (!u16) {
    size_t cap = JSStringGetMaximumUTF8CStringSize(s);
    char *buf = (char *)malloc(cap ? cap : 1);
    if (!buf) { JSStringRelease(s); return NULL; }
    size_t w = JSStringGetUTF8CString(s, buf, cap);
    JSStringRelease(s);
    if (out_len) *out_len = w > 0 ? w - 1 : 0;
    return buf;
  }
  char *out = (char *)malloc(len16 * 3 + 1);
  if (!out) { JSStringRelease(s); return NULL; }
  size_t o = 0;
  for (size_t i = 0; i < len16; i++) {
    uint32_t cp = u16[i];
    if (cp >= 0xd800u && cp <= 0xdbffu && i + 1 < len16) {
      uint32_t lo = u16[i + 1];
      if (lo >= 0xdc00u && lo <= 0xdfffu) {
        cp = 0x10000u + ((cp - 0xd800u) << 10) + (lo - 0xdc00u);
        i++;
      }
    }
    if (cp < 0x80u) {
      out[o++] = (char)cp;
    } else if (cp < 0x800u) {
      out[o++] = (char)(0xc0u | (cp >> 6));
      out[o++] = (char)(0x80u | (cp & 0x3fu));
    } else if (cp < 0x10000u) {
      out[o++] = (char)(0xe0u | (cp >> 12));
      out[o++] = (char)(0x80u | ((cp >> 6) & 0x3fu));
      out[o++] = (char)(0x80u | (cp & 0x3fu));
    } else {
      out[o++] = (char)(0xf0u | (cp >> 18));
      out[o++] = (char)(0x80u | ((cp >> 12) & 0x3fu));
      out[o++] = (char)(0x80u | ((cp >> 6) & 0x3fu));
      out[o++] = (char)(0x80u | (cp & 0x3fu));
    }
  }
  out[o] = 0;
  JSStringRelease(s);
  if (out_len) *out_len = o;
  return out;
}

static void jsc_throw(JSContextRef c, const char *msg, JSValueRef *ex) {
  if (!ex) return;
  JSValueRef a[1] = { jsc_val_cstr(c, msg) };
  *ex = JSObjectMakeError(c, 1, a, NULL);
}

static void jsc_report(const char *what, JSValueRef x) {
#ifdef KUAW_WITH_EXT
  if (js_host_is_stopping()) return;
#endif
  if (!ctx || !x) return;
  char *s = jsc_to_utf8_len(ctx, x, NULL, NULL);
  char *st = NULL;
  if (JSValueIsObject(ctx, x)) {
    JSStringRef sk = JSStringCreateWithUTF8CString("stack");
    JSValueRef sv = JSObjectGetProperty(ctx, (JSObjectRef)x, sk, NULL);
    JSStringRelease(sk);
    if (sv && !JSValueIsUndefined(ctx, sv) && !JSValueIsNull(ctx, sv)) {
      st = jsc_to_utf8_len(ctx, sv, NULL, NULL);
    }
  }
  fprintf(stderr, "%s: %s\n%s%s", what, s ? s : "（无法转成文字）", st ? st : "", (st && st[0]) ? "\n" : "");
  free(s);
  free(st);
}

static uint8_t *jsc_get_ab(JSContextRef c, JSValueRef v, size_t *out_len, JSValueRef *ex) {
  *out_len = 0;
  if (!v || !JSValueIsObject(c, v)) {
    jsc_throw(c, "expected ArrayBuffer", ex);
    return NULL;
  }
  JSValueRef local_ex = NULL;
  JSTypedArrayType ty = JSValueGetTypedArrayType(c, v, &local_ex);
  if (local_ex || ty != kJSTypedArrayTypeArrayBuffer) {
    if (local_ex && ex) *ex = local_ex;
    else jsc_throw(c, "expected ArrayBuffer", ex);
    return NULL;
  }
  size_t n = JSObjectGetArrayBufferByteLength(c, (JSObjectRef)v, &local_ex);
  if (local_ex) {
    if (ex) *ex = local_ex;
    return NULL;
  }
  void *p = JSObjectGetArrayBufferBytesPtr(c, (JSObjectRef)v, &local_ex);
  if (local_ex) {
    if (ex) *ex = local_ex;
    return NULL;
  }
  *out_len = n;
  return p ? (uint8_t *)p : (uint8_t *)"";
}

static bool jsc_to_u32(JSContextRef c, JSValueRef v, uint32_t *out, JSValueRef *ex) {
  JSValueRef local_ex = NULL;
  double d = JSValueToNumber(c, v, &local_ex);
  if (local_ex || !(d >= 0.0 && d <= 4294967295.0)) {
    if (local_ex && ex) *ex = local_ex;
    else jsc_throw(c, "invalid uint32", ex);
    return false;
  }
  *out = (uint32_t)d;
  return true;
}

static void jsc_free_malloc_bytes(void *bytes, void *ctx_ptr) {
  (void)ctx_ptr;
  free(bytes);
}

static void jsc_detach_ab(JSContextRef c, JSValueRef v) {
  if (!v || !JSValueIsObject(c, v)) return;
  JSStringRef k = JSStringCreateWithUTF8CString("transfer");
  JSValueRef fn = JSObjectGetProperty(c, (JSObjectRef)v, k, NULL);
  JSStringRelease(k);
  if (fn && JSValueIsObject(c, fn) && JSObjectIsFunction(c, (JSObjectRef)fn)) {
    JSValueRef zero = JSValueMakeNumber(c, 0);
    (void)JSObjectCallAsFunction(c, (JSObjectRef)fn, (JSObjectRef)v, 1, &zero, NULL);
  }
}

#define JFN(name) static JSValueRef name(JSContextRef c, JSObjectRef fn, JSObjectRef thiz, size_t ac, const JSValueRef av[], JSValueRef *ex)
JFN(f_now) { (void)fn; (void)thiz; (void)ac; (void)av; (void)ex; return JSValueMakeNumber(c, (double)kuaw_now()); }
JFN(f_cpu) { (void)fn; (void)thiz; (void)ac; (void)av; (void)ex; return JSValueMakeNumber(c, (double)kuaw_cpu()); }
JFN(f_js_engine) { (void)fn; (void)thiz; (void)ac; (void)av; (void)ex; return jsc_val_cstr(c, "jsc"); }
JFN(f_submit) {
  (void)fn; (void)thiz;
  if (ac < 2) { jsc_throw(c, "submit args", ex); return JSValueMakeUndefined(c); }
  size_t n = 0;
  uint32_t len = 0;
  uint8_t *b = jsc_get_ab(c, av[0], &n, ex);
  if (!b || !jsc_to_u32(c, av[1], &len, ex) || len > n) {
    if (ex && !*ex) jsc_throw(c, "submit range", ex);
    return JSValueMakeUndefined(c);
  }
  host_submit(b, len);
  return JSValueMakeUndefined(c);
}
JFN(f_strs) {
  (void)fn; (void)thiz;
  if (ac < 4 || !JSValueIsObject(c, av[0])) { jsc_throw(c, "strs args", ex); return JSValueMakeUndefined(c); }
  size_t cap = 0;
  uint32_t n = 0, off = 0, o = 0;
  uint8_t *b = jsc_get_ab(c, av[1], &cap, ex);
  if (!b || !jsc_to_u32(c, av[2], &n, ex) || !jsc_to_u32(c, av[3], &off, ex)) return JSValueMakeUndefined(c);
  JSObjectRef arr = (JSObjectRef)av[0];
  for (uint32_t i = 0; i < n; i += 2) {
    JSValueRef local_ex = NULL;
    JSValueRef pv = JSObjectGetPropertyAtIndex(c, arr, i, &local_ex);
    if (local_ex) { if (ex) *ex = local_ex; return JSValueMakeUndefined(c); }
    JSValueRef sv = JSObjectGetPropertyAtIndex(c, arr, i + 1, &local_ex);
    if (local_ex) { if (ex) *ex = local_ex; return JSValueMakeUndefined(c); }
    uint32_t at = 0;
    if (!jsc_to_u32(c, pv, &at, ex)) return JSValueMakeUndefined(c);
    size_t l = 0;
    char *s = jsc_to_utf8_len(c, sv, &l, ex);
    if (!s) return JSValueMakeUndefined(c);
    if (off + o + l > cap || (at + 2) * 4ull > off) {
      free(s);
      return JSValueMakeNumber(c, -1);
    }
    if (l) memcpy(b + off + o, s, l);
    ((uint32_t *)b)[at] = o;
    ((uint32_t *)b)[at + 1] = (uint32_t)l;
    o += (uint32_t)l;
    free(s);
  }
  return JSValueMakeNumber(c, (double)o);
}
JFN(f_log) {
  (void)fn; (void)thiz;
  if (ac > 0) {
    char *s = jsc_to_utf8_len(c, av[0], NULL, ex);
    if (s) {
      fprintf(stderr, "%s\n", s);
      free(s);
    }
  }
  return JSValueMakeUndefined(c);
}
JFN(f_mem) {
  (void)fn; (void)thiz; (void)ac; (void)av; (void)ex;
  JSGarbageCollect(c);
  mach_task_basic_info_data_t info;
  mach_msg_type_number_t cnt = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &cnt) == KERN_SUCCESS) {
    return JSValueMakeNumber(c, (double)info.resident_size);
  }
  return JSValueMakeNumber(c, 0);
}
JFN(f_read_file) {
  (void)fn; (void)thiz;
  if (ac < 1) { jsc_throw(c, "readFile path", ex); return JSValueMakeUndefined(c); }
  char *p = jsc_to_utf8_len(c, av[0], NULL, ex);
  if (!p) return JSValueMakeUndefined(c);
  size_t n = 0;
  char *b = js_host_slurp(p, &n);
  free(p);
  if (!b) return JSValueMakeNull(c);
  JSValueRef v = jsc_val_str_len(c, b, n);
  free(b);
  return v;
}
JFN(f_write_file) {
  (void)fn; (void)thiz;
  if (ac < 2) { jsc_throw(c, "writeFile args", ex); return JSValueMakeUndefined(c); }
  size_t n = 0;
  char *p = jsc_to_utf8_len(c, av[0], NULL, ex);
  char *s = p ? jsc_to_utf8_len(c, av[1], &n, ex) : NULL;
  if (!p || !s) { free(p); free(s); return JSValueMakeUndefined(c); }
  bool ok = js_host_write_file(p, s, n, ac > 2 && JSValueToBoolean(c, av[2]));
  free(s);
  free(p);
  return JSValueMakeBoolean(c, ok);
}
JFN(f_exists_file) {
  (void)fn; (void)thiz;
  char *p = ac > 0 ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  if (!p) return JSValueMakeUndefined(c);
  bool ok = js_host_exists(p);
  free(p);
  return JSValueMakeBoolean(c, ok);
}
JFN(f_mkdirp) {
  (void)fn; (void)thiz;
  char *p = ac > 0 ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  if (!p) return JSValueMakeUndefined(c);
  bool ok = js_host_mkdirp(p);
  free(p);
  return JSValueMakeBoolean(c, ok);
}
JFN(f_remove_file) {
  (void)fn; (void)thiz;
  char *p = ac > 0 ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  if (!p) return JSValueMakeUndefined(c);
  bool ok = js_host_remove(p);
  free(p);
  return JSValueMakeBoolean(c, ok);
}
JFN(f_data_dir) {
  (void)fn; (void)thiz;
  char *app = (ac > 0 && !JSValueIsUndefined(c, av[0]) && !JSValueIsNull(c, av[0])) ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  char out[1024];
  js_host_datadir(app ? app : "kuaw", out, sizeof out);
  free(app);
  return jsc_val_cstr(c, out);
}
JFN(f_stat_file) {
  (void)fn; (void)thiz;
  char *p = ac > 0 ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  if (!p) return JSValueMakeUndefined(c);
  char out[128];
  bool ok = js_host_stat(p, out, sizeof out);
  free(p);
  return ok ? jsc_val_cstr(c, out) : JSValueMakeNull(c);
}
JFN(f_list_dir) {
  (void)fn; (void)thiz;
  char *p = ac > 0 ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  if (!p) return JSValueMakeUndefined(c);
  size_t len = 0;
  char *buf = js_host_listdir(p, &len);
  free(p);
  if (!buf) return JSValueMakeNull(c);
  JSValueRef v = jsc_val_str_len(c, buf, len);
  free(buf);
  return v;
}
JFN(f_rename_file) {
  (void)fn; (void)thiz;
  char *from = ac > 0 ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  char *to = (from && ac > 1) ? jsc_to_utf8_len(c, av[1], NULL, ex) : NULL;
  if (!from || !to) { free(from); free(to); return JSValueMakeUndefined(c); }
  bool ok = js_host_rename(from, to);
  free(to);
  free(from);
  return JSValueMakeBoolean(c, ok);
}
JFN(f_copy_file) {
  (void)fn; (void)thiz;
  char *from = ac > 0 ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  char *to = (from && ac > 1) ? jsc_to_utf8_len(c, av[1], NULL, ex) : NULL;
  if (!from || !to) { free(from); free(to); return JSValueMakeUndefined(c); }
  bool ok = js_host_copy(from, to);
  free(to);
  free(from);
  return JSValueMakeBoolean(c, ok);
}
JFN(f_os_info) {
  (void)fn; (void)thiz; (void)ac; (void)av; (void)ex;
  char out[3072];
  js_host_osinfo(out, sizeof out);
  return jsc_val_cstr(c, out);
}
JFN(f_get_env) {
  (void)fn; (void)thiz;
  char *k = ac > 0 ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  if (!k) return JSValueMakeUndefined(c);
  char out[4096];
  bool ok = js_host_getenv(k, out, sizeof out);
  free(k);
  return ok ? jsc_val_cstr(c, out) : JSValueMakeNull(c);
}
JFN(f_platform_info) { (void)fn; (void)thiz; (void)ac; (void)av; (void)ex; return jsc_val_cstr(c, js_host_platform_info()); }
JFN(f_exe_path) {
  (void)fn; (void)thiz; (void)ac; (void)av; (void)ex;
  char out[1024];
  return jsc_val_cstr(c, js_host_self_exe(out, sizeof out) ? out : "");
}
JFN(f_read_bytes) {
  (void)fn; (void)thiz;
  char *p = ac > 0 ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  if (!p) return JSValueMakeUndefined(c);
  size_t n = 0;
  char *b = js_host_slurp(p, &n);
  free(p);
  if (!b) return JSValueMakeNull(c);
  JSValueRef local_ex = NULL;
  JSObjectRef ab = JSObjectMakeArrayBufferWithBytesNoCopy(c, b, n, jsc_free_malloc_bytes, NULL, &local_ex);
  if (local_ex || !ab) {
    free(b);
    if (local_ex && ex) *ex = local_ex;
    return JSValueMakeUndefined(c);
  }
  return ab;
}
JFN(f_write_bytes) {
  (void)fn; (void)thiz;
  char *p = ac > 0 ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  if (!p) return JSValueMakeUndefined(c);
  size_t cap = 0;
  uint8_t *base = ac > 1 ? jsc_get_ab(c, av[1], &cap, ex) : NULL;
  uint32_t off = 0, len = (uint32_t)cap;
  if (!base ||
      (ac > 2 && !JSValueIsUndefined(c, av[2]) && !jsc_to_u32(c, av[2], &off, ex)) ||
      (ac > 3 && !JSValueIsUndefined(c, av[3]) && !jsc_to_u32(c, av[3], &len, ex)) ||
      (size_t)off > cap || (size_t)len > cap - (size_t)off) {
    free(p);
    if (ex && !*ex) jsc_throw(c, "writeBytes slice", ex);
    return JSValueMakeUndefined(c);
  }
  bool ok = js_host_write_bytes(p, base + off, len, ac > 4 && JSValueToBoolean(c, av[4]));
  free(p);
  return JSValueMakeBoolean(c, ok);
}
JFN(f_replace_exe) {
  (void)fn; (void)thiz;
  char *staged = ac > 0 ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  if (!staged) return JSValueMakeUndefined(c);
  char *target = (ac > 1 && !JSValueIsUndefined(c, av[1]) && !JSValueIsNull(c, av[1])) ? jsc_to_utf8_len(c, av[1], NULL, ex) : NULL;
  const char *err = js_host_replace_exe(staged, target);
  free(target);
  free(staged);
  return jsc_val_cstr(c, err ? err : "");
}
JFN(f_relaunch) {
  (void)fn; (void)thiz;
  char *target = (ac > 0 && !JSValueIsUndefined(c, av[0]) && !JSValueIsNull(c, av[0])) ? jsc_to_utf8_len(c, av[0], NULL, ex) : NULL;
  char *args = (ac > 1 && !JSValueIsUndefined(c, av[1]) && !JSValueIsNull(c, av[1])) ? jsc_to_utf8_len(c, av[1], NULL, ex) : NULL;
  bool ok = js_host_relaunch_exe(target, args);
  free(args);
  free(target);
  return JSValueMakeBoolean(c, ok);
}

#ifdef KUAW_WITH_EXT
typedef struct {
  KuawExtFreeFn free_fn;
  void *opaque;
  size_t len;
} JscExtBufMeta;

static void jsc_ext_buf_dealloc(void *bytes, void *dealloc_ctx) {
  JscExtBufMeta *m = (JscExtBufMeta *)dealloc_ctx;
  if (m) {
    if (m->free_fn && bytes) m->free_fn(bytes, m->len, m->opaque);
    free(m);
  }
}

static JSValueRef jsc_wrap_ext_output(JSContextRef c, KuawExtBuffer *ob, JSValueRef *ex) {
  if (!ob->present) return JSValueMakeNull(c);
  uint8_t *ptr = ob->data;
  if (!ptr) {
    ptr = (uint8_t *)malloc(1);
    if (!ptr) { jsc_throw(c, "oom", ex); return JSValueMakeNull(c); }
    ptr[0] = 0;
    ob->free_fn = kuaw_ext_std_free;
    ob->opaque = NULL;
  }
  JscExtBufMeta *m = (JscExtBufMeta *)malloc(sizeof *m);
  if (!m) { jsc_throw(c, "oom", ex); return JSValueMakeNull(c); }
  m->free_fn = ob->free_fn;
  m->opaque = ob->opaque;
  m->len = ob->len;
  JSValueRef local_ex = NULL;
  JSObjectRef ab = JSObjectMakeArrayBufferWithBytesNoCopy(c, ptr, ob->len, jsc_ext_buf_dealloc, m, &local_ex);
  if (local_ex || !ab) {
    if (m->free_fn) m->free_fn(ptr, m->len, m->opaque);
    free(m);
    ob->present = false;
    ob->data = NULL;
    if (local_ex && ex) *ex = local_ex;
    return JSValueMakeNull(c);
  }
  ob->present = false;
  ob->data = NULL;
  ob->free_fn = NULL;
  return ab;
}

typedef struct JscExtPin {
  struct JscExtPin *next;
  uint32_t req_id;
  JSValueRef ab;
  bool transfer;
} JscExtPin;
static JscExtPin *g_jsc_pins;

static bool jsc_extract_slice(JSContextRef c, JSValueRef ab_val, JSValueRef off_val, JSValueRef len_val,
                              const uint8_t **out_ptr, size_t *out_len, JSValueRef *ex) {
  *out_ptr = NULL;
  *out_len = 0;
  if (!ab_val || JSValueIsNull(c, ab_val) || JSValueIsUndefined(c, ab_val)) return true;
  size_t cap = 0;
  uint8_t *base = jsc_get_ab(c, ab_val, &cap, ex);
  if (!base) return false;
  uint32_t off = 0, sub = (uint32_t)cap;
  if (off_val && !JSValueIsUndefined(c, off_val) && !jsc_to_u32(c, off_val, &off, ex)) return false;
  if (len_val && !JSValueIsUndefined(c, len_val) && !jsc_to_u32(c, len_val, &sub, ex)) return false;
  if ((size_t)off > cap || (size_t)sub > cap - (size_t)off) {
    jsc_throw(c, "ext input slice out of bounds", ex);
    return false;
  }
  *out_ptr = base + off;
  *out_len = (size_t)sub;
  return true;
}

JFN(f_ext_list) {
  (void)fn; (void)thiz; (void)ac; (void)av;
  char stack_buf[4096];
  size_t n = kuaw_ext_list_json(stack_buf, sizeof stack_buf);
  if (n < sizeof stack_buf) return jsc_val_str_len(c, stack_buf, n);
  char *heap_buf = (char *)malloc(n + 1);
  if (!heap_buf) { jsc_throw(c, "oom", ex); return JSValueMakeUndefined(c); }
  kuaw_ext_list_json(heap_buf, n + 1);
  JSValueRef v = jsc_val_str_len(c, heap_buf, n);
  free(heap_buf);
  return v;
}

JFN(f_ext_sync) {
  (void)fn; (void)thiz;
  if (ac < 3) { jsc_throw(c, "extSync args", ex); return JSValueMakeUndefined(c); }
  size_t tlen = 0, in_len = 0;
  char *ext = jsc_to_utf8_len(c, av[0], NULL, ex);
  char *meth = ext ? jsc_to_utf8_len(c, av[1], NULL, ex) : NULL;
  char *txt = (ext && meth) ? jsc_to_utf8_len(c, av[2], &tlen, ex) : NULL;
  const uint8_t *in_ptr = NULL;
  if (!ext || !meth || !txt ||
      (ac > 3 && !jsc_extract_slice(c, av[3], ac > 4 ? av[4] : NULL, ac > 5 ? av[5] : NULL, &in_ptr, &in_len, ex))) {
    free(txt); free(meth); free(ext);
    return JSValueMakeUndefined(c);
  }
  KuawExtResult res;
  kuaw_ext_call_sync(ext, meth, txt, tlen, in_ptr, in_len, &res);
  free(txt); free(meth); free(ext);
  if (ac > 6 && JSValueToBoolean(c, av[6]) && ac > 3 && !JSValueIsNull(c, av[3]) && !JSValueIsUndefined(c, av[3])) {
    jsc_detach_ab(c, av[3]);
  }
  JSObjectRef obj = JSObjectMake(c, NULL, NULL);
  JSStringRef k_ok = JSStringCreateWithUTF8CString("ok");
  JSStringRef k_tx = JSStringCreateWithUTF8CString("text");
  JSObjectSetProperty(c, obj, k_ok, JSValueMakeBoolean(c, res.ok), kJSPropertyAttributeNone, NULL);
  JSObjectSetProperty(c, obj, k_tx, jsc_val_str_len(c, res.text ? res.text : "", res.text ? res.text_len : 0), kJSPropertyAttributeNone, NULL);
  JSStringRelease(k_ok);
  JSStringRelease(k_tx);
  if (res.output.present) {
    JSValueRef local_ex = NULL;
    JSValueRef ab = jsc_wrap_ext_output(c, &res.output, &local_ex);
    if (local_ex) {
      kuaw_ext_result_dispose(&res);
      if (ex) *ex = local_ex;
      return JSValueMakeUndefined(c);
    }
    JSStringRef k_buf = JSStringCreateWithUTF8CString("buffer");
    JSObjectSetProperty(c, obj, k_buf, ab, kJSPropertyAttributeNone, NULL);
    JSStringRelease(k_buf);
  }
  kuaw_ext_result_dispose(&res);
  return obj;
}

JFN(f_ext_async) {
  (void)fn; (void)thiz;
  uint32_t req_id = 0;
  size_t tlen = 0, in_len = 0;
  if (ac < 4 || !jsc_to_u32(c, av[0], &req_id, ex) || !req_id) {
    if (ex && !*ex) jsc_throw(c, "extAsync reqId", ex);
    return JSValueMakeUndefined(c);
  }
  char *ext = jsc_to_utf8_len(c, av[1], NULL, ex);
  char *meth = ext ? jsc_to_utf8_len(c, av[2], NULL, ex) : NULL;
  char *txt = (ext && meth) ? jsc_to_utf8_len(c, av[3], &tlen, ex) : NULL;
  const uint8_t *in_ptr = NULL;
  if (!ext || !meth || !txt ||
      (ac > 4 && !jsc_extract_slice(c, av[4], ac > 5 ? av[5] : NULL, ac > 6 ? av[6] : NULL, &in_ptr, &in_len, ex))) {
    free(txt); free(meth); free(ext);
    return JSValueMakeUndefined(c);
  }
  bool has_ab = ac > 4 && !JSValueIsNull(c, av[4]) && !JSValueIsUndefined(c, av[4]);
  bool transfer = ac > 7 && JSValueToBoolean(c, av[7]);
  if (has_ab) {
    JscExtPin *pin = (JscExtPin *)malloc(sizeof *pin);
    if (pin) {
      JSValueProtect(c, av[4]);
      pin->req_id = req_id;
      pin->ab = av[4];
      pin->transfer = transfer;
      pin->next = g_jsc_pins;
      g_jsc_pins = pin;
    }
  }
  bool ok = kuaw_ext_call_async(req_id, ext, meth, txt, tlen, in_ptr, in_len, js_host_on_ext_done, NULL);
  free(txt); free(meth); free(ext);
  if (!ok && has_ab) {
    JscExtPin **pp = &g_jsc_pins;
    while (*pp) {
      if ((*pp)->req_id == req_id) {
        JscExtPin *rm = *pp;
        *pp = rm->next;
        JSValueUnprotect(c, rm->ab);
        free(rm);
        break;
      }
      pp = &(*pp)->next;
    }
  }
  return JSValueMakeBoolean(c, ok);
}

static void jsc_release_pin(uint32_t req_id) {
  JscExtPin **pp = &g_jsc_pins;
  while (*pp) {
    if ((*pp)->req_id == req_id) {
      JscExtPin *rm = *pp;
      *pp = rm->next;
      if (rm->transfer) jsc_detach_ab(ctx, rm->ab);
      JSValueUnprotect(ctx, rm->ab);
      free(rm);
      return;
    }
    pp = &(*pp)->next;
  }
}
#endif

static double jsc_call_method(const char *name, size_t argc, const JSValueRef argv[]) {
  double d = -1;
  JSObjectRef g = JSContextGetGlobalObject(ctx);
  JSStringRef sk = JSStringCreateWithUTF8CString("kuaw");
  JSValueRef kv = JSObjectGetProperty(ctx, g, sk, NULL);
  JSStringRelease(sk);
  if (kv && JSValueIsObject(ctx, kv)) {
    JSStringRef sn = JSStringCreateWithUTF8CString(name);
    JSValueRef fv = JSObjectGetProperty(ctx, (JSObjectRef)kv, sn, NULL);
    JSStringRelease(sn);
    if (fv && JSValueIsObject(ctx, fv) && JSObjectIsFunction(ctx, (JSObjectRef)fv)) {
      JSValueRef ex = NULL;
      JSValueRef rv = JSObjectCallAsFunction(ctx, (JSObjectRef)fv, (JSObjectRef)kv, argc, argv, &ex);
      if (ex) jsc_report("JS 出错", ex);
      else if (rv && JSValueIsNumber(ctx, rv)) d = JSValueToNumber(ctx, rv, NULL);
    }
  }
  return d;
}

static bool jsc_init(void) {
  static const struct {
    const char *n;
    JSObjectCallAsFunctionCallback f;
  } fs[] = {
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
  ctx = JSGlobalContextCreate(NULL);
  if (!ctx) return false;
  JSObjectRef g = JSContextGetGlobalObject(ctx);
  // 清空 JSC 裸上下文默认静默吞日志的内置 console，交由 qjs-prelude.ts 统一桥接到 kuaw.log (stderr)
  JSStringRef s_con = JSStringCreateWithUTF8CString("console");
  JSObjectSetProperty(ctx, g, s_con, JSValueMakeUndefined(ctx), kJSPropertyAttributeNone, NULL);
  JSStringRelease(s_con);

  JSObjectRef k = JSObjectMake(ctx, NULL, NULL);
  for (size_t i = 0; i < sizeof fs / sizeof *fs; i++) {
    JSStringRef sn = JSStringCreateWithUTF8CString(fs[i].n);
    JSObjectRef fn = JSObjectMakeFunctionWithCallback(ctx, sn, fs[i].f);
    JSObjectSetProperty(ctx, k, sn, fn, kJSPropertyAttributeNone, NULL);
    JSStringRelease(sn);
  }
  JSStringRef sk = JSStringCreateWithUTF8CString("kuaw");
  JSObjectSetProperty(ctx, g, sk, k, kJSPropertyAttributeNone, NULL);
  JSStringRelease(sk);
  return true;
}

static bool jsc_eval_bundle(const char *src, size_t len, const char *mod_name) {
  size_t clean_len = js_host_strip_esm_tail(src, len);
  static const char prefix[] = "\"use strict\";";
  size_t plen = sizeof prefix - 1;
  char *wrapped = (char *)malloc(plen + clean_len + 1);
  if (!wrapped) return false;
  memcpy(wrapped, prefix, plen);
  if (clean_len) memcpy(wrapped + plen, src, clean_len);
  wrapped[plen + clean_len] = 0;

  JSStringRef script = jsc_str_from_utf8(wrapped, plen + clean_len);
  free(wrapped);
  JSStringRef url = JSStringCreateWithUTF8CString(mod_name ? mod_name : "app.mjs");
  JSValueRef ex = NULL;
  (void)JSEvaluateScript(ctx, script, NULL, url, 1, &ex);
  JSStringRelease(url);
  JSStringRelease(script);
  if (ex) {
    jsc_report("JS 出错", ex);
    return false;
  }
  return true;
}

static double jsc_call_ontimer(void) { return jsc_call_method("ontimer", 0, NULL); }

static void jsc_call_onevent(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  JSValueRef a[4] = {
    JSValueMakeNumber(ctx, (double)kind),
    JSValueMakeNumber(ctx, (double)node),
    JSValueMakeNumber(ctx, (double)seq),
    jsc_val_str_len(ctx, s, n),
  };
  jsc_call_method("onevent", 4, a);
}

#ifdef KUAW_WITH_EXT
static void jsc_call_onext(uint32_t req_id, KuawExtResult *res) {
  jsc_release_pin(req_id);
  JSValueRef local_ex = NULL;
  JSValueRef ab = res->output.present ? jsc_wrap_ext_output(ctx, &res->output, &local_ex) : JSValueMakeNull(ctx);
  if (local_ex) {
    jsc_report("JS 出错", local_ex);
    ab = JSValueMakeNull(ctx);
  }
  JSValueRef ea[4] = {
    JSValueMakeNumber(ctx, (double)req_id),
    JSValueMakeNumber(ctx, res->ok ? 1.0 : 0.0),
    jsc_val_str_len(ctx, res->text ? res->text : "", res->text ? res->text_len : 0u),
    ab,
  };
  jsc_call_method("onext", 4, ea);
}

static void jsc_request_interrupt(void) {}
#endif

static void jsc_dispose(void) {
#ifdef KUAW_WITH_EXT
  while (g_jsc_pins) {
    JscExtPin *rm = g_jsc_pins;
    g_jsc_pins = rm->next;
    if (ctx) JSValueUnprotect(ctx, rm->ab);
    free(rm);
  }
#endif
  if (ctx) {
    JSGlobalContextRelease(ctx);
    ctx = NULL;
  }
}

static const KuawJsDriver g_jsc_driver = {
  .name = "jsc",
  .init = jsc_init,
  .eval_bundle = jsc_eval_bundle,
  .call_ontimer = jsc_call_ontimer,
  .call_onevent = jsc_call_onevent,
#ifdef KUAW_WITH_EXT
  .call_onext = jsc_call_onext,
  .request_interrupt = jsc_request_interrupt,
#endif
  .dispose = jsc_dispose,
};

const KuawJsDriver *kuaw_js_driver_active(void) { return &g_jsc_driver; }
#endif
