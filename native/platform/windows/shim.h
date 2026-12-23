// 把"node"解析成真实的 node.exe。纯逻辑，不碰系统接口，所以能在 macOS 上做单元测试。
//
// 为什么要这一步：mise、nvm、fnm 放在 PATH 里的往往是 node.cmd。批处理要经过 cmd.exe 转一道手，
// 第 3 号管道的句柄传不过去，Node 一写就报 EBADF，窗口一直空白。看着像框架坏了，其实是启动方式不对。
// 做法：让垫片自己回答——跑一次 `node.cmd -p process.execPath`，它打印的就是真身。
#pragma once
#include <locale.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#define SHIM_MAX 1024
typedef bool (*ShimExists)(const wchar_t *path);
typedef bool (*ShimRun)(const wchar_t *cmdline, wchar_t *out, size_t cap); // 跑一条命令，拿到它的标准输出

static bool shim_ends(const wchar_t *s, const wchar_t *tail) {
  size_t a = wcslen(s), b = wcslen(tail);
  if (a < b) return false;
  for (s += a - b; *s; s++, tail++)
    if ((*s | 32) != (*tail | 32)) return false;
  return true;
}
static bool shim_script(const wchar_t *s) { return shim_ends(s, L".cmd") || shim_ends(s, L".bat"); }
static bool shim_is_node(const wchar_t *path) {
  const wchar_t *b = path;
  for (const wchar_t *p = path; *p; p++)
    if (*p == L'\\' || *p == L'/') b = p + 1;
  return (b[0] | 32) == L'n' && (b[1] | 32) == L'o' && (b[2] | 32) == L'd' && (b[3] | 32) == L'e' && (!b[4] || b[4] == L'.');
}
static bool shim_find(const wchar_t *name, const wchar_t *path, ShimExists exists, wchar_t *out) {
  static const wchar_t *const ext[] = {L"", L".exe", L".cmd", L".bat"};
  bool dot = shim_ends(name, L".exe") || shim_script(name), full = wcspbrk(name, L"\\/:") != NULL;
  while (true) {
    const wchar_t *end = full ? path : wcschr(path, L';');
    size_t n = full ? 0 : end ? (size_t)(end - path) : wcslen(path);
    for (int i = dot ? 0 : 1; i < (dot ? 1 : 4); i++) {
      if (n + wcslen(name) + 6 >= SHIM_MAX) break;
      out[0] = 0;
      if (n) {
        wmemcpy(out, path, n);
        out[n] = 0;
        if (out[n - 1] != L'\\') wcscat(out, L"\\");
      }
      wcscat(out, name);
      wcscat(out, ext[i]);
      if ((n || full) && exists(out)) return true;
    }
    if (full || !end) return false;
    path = end + 1;
  }
}
// 成功时 out 是能直接交给 CreateProcessW 的 .exe 绝对路径
static bool shim_resolve(const wchar_t *name, const wchar_t *path, ShimExists exists, ShimRun run, wchar_t *out) {
  wchar_t found[SHIM_MAX], cmd[SHIM_MAX + 64], said[4096];
  if (!shim_find(name, path, exists, found)) return false;
  bool script = shim_script(found), full = wcspbrk(name, L"\\/:") != NULL;
  if (!script && (full || !shim_is_node(found))) { // 点名要的 .exe，照用
    wcscpy(out, found);
    return true;
  }
  if (!shim_is_node(found)) return false; // 别的 .cmd 问不出真身
  cmd[0] = 0;
  wcscat(cmd, script ? L"cmd.exe /d /s /c \"\"" : L"\"");
  wcscat(cmd, found);
  wcscat(cmd, script ? L"\" -p process.execPath\"" : L"\" -p process.execPath");
  if (run(cmd, said, 4096)) { // 垫片可能先打印别的话，取最后一行真实存在的 .exe
    bool got = false;
    for (wchar_t *l = said; l && *l;) {
      wchar_t *nl = wcspbrk(l, L"\r\n");
      if (nl) *nl = 0;
      if (wcslen(l) < SHIM_MAX && shim_ends(l, L".exe") && exists(l)) {
        wcscpy(out, l);
        got = true;
      }
      l = nl ? nl + 1 : NULL;
    }
    if (got) return true;
  }
  if (script) return false;
  wcscpy(out, found);
  return true;
}
