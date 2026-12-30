// @kuaw-ext/lang-ts：按需拆分的独立 Tree-sitter TypeScript 语法包（MIT）。
// - 严禁将百门语言状态表静态塞入主编辑器（100+ 语言约 137 MB）；本包仅含 TypeScript 语法表；
// - 同时导出标准 C 符号 tree_sitter_typescript() 与 kuaw_ext_entry()，在 kuaw dev / kuaw pack 单文件 / kuaw release .app 三态下均能通过 dladdr / GetModuleFileNameW 自定位供 @kuaw-ext/editor 按需挂载。
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../ext_num.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

typedef struct TSLanguage TSLanguage;
extern KUAW_EXT_EXPORT const TSLanguage *tree_sitter_typescript(void);

static bool resolve_self_library_path(char *out, size_t cap) {
  if (!out || !cap) return false;
  out[0] = 0;
#ifdef _WIN32
  HMODULE hmod = NULL;
  if (!GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCWSTR)(uintptr_t)&tree_sitter_typescript,
        &hmod) || !hmod) {
    return false;
  }
  wchar_t wbuf[2048];
  DWORD wlen = GetModuleFileNameW(hmod, wbuf, (DWORD)(sizeof(wbuf) / sizeof(wbuf[0])));
  if (!wlen || wlen >= (DWORD)(sizeof(wbuf) / sizeof(wbuf[0]))) return false;
  int n = WideCharToMultiByte(CP_UTF8, 0, wbuf, (int)wlen, out, (int)cap - 1, NULL, NULL);
  if (n <= 0) return false;
  out[n] = 0;
  return true;
#else
  Dl_info info;
  memset(&info, 0, sizeof info);
  if (dladdr((const void *)(uintptr_t)&tree_sitter_typescript, &info) == 0 || !info.dli_fname) {
    return false;
  }
  size_t n = strlen(info.dli_fname);
  if (!n || n + 1 > cap) return false;
  memcpy(out, info.dli_fname, n + 1);
  return true;
#endif
}

static void lang_ts_info(KuawExtCall *call, KuawExtResult *res) {
  const TSLanguage *lang = tree_sitter_typescript();
  if (!lang) {
    kuaw_ext_err(res, call->host, "tree_sitter_typescript 符号不可用");
    return;
  }
  char path[2048];
  resolve_self_library_path(path, sizeof path);
  ExtStr out = {0};
  ext_str_add(&out, "{\"language\":\"typescript\",\"symbol\":\"tree_sitter_typescript\",\"libraryPath\":");
  ext_str_add_json_str(&out, path);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b ? out.b : "{}", out.len);
  ext_str_free(&out);
}

static const KuawExtMethod LANG_TS_METHODS[] = {
  {"info", lang_ts_info, KUAW_EXT_SYNC},
};

static const KuawExtensionV1 LANG_TS_EXT = {
  KUAW_EXT_ABI_V1,
  "lang_ts",
  "0.23.2",
  NULL,
  NULL,
  LANG_TS_METHODS,
  sizeof(LANG_TS_METHODS) / sizeof(LANG_TS_METHODS[0]),
};

KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_entry(void) {
  return &LANG_TS_EXT;
}
