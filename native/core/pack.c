// kuaw pack 自解压加载器：O(1) 定位注入在可执行文件内的 JS 业务包与窗口元数据。
// - Windows PE / Linux ELF：位于文件末尾 EOF - 128 字节（PE Overlay）；
// - macOS Mach-O 64：位于 __LINKEDIT 段内 LC_CODE_SIGNATURE.dataoff - 128 字节（兼容 Apple Silicon 严格签名）。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "kuaw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
static FILE *open_self(uint64_t *file_size) {
  wchar_t w[2048];
  DWORD n = GetModuleFileNameW(NULL, w, 2048);
  if (!n || n >= 2048) return NULL;
  FILE *f = _wfopen(w, L"rb");
  if (!f) return NULL;
  _fseeki64(f, 0, SEEK_END);
  int64_t sz = _ftelli64(f);
  if (sz < 128) {
    fclose(f);
    return NULL;
  }
  *file_size = (uint64_t)sz;
  return f;
}
static bool seek_at(FILE *f, uint64_t off) { return _fseeki64(f, (int64_t)off, SEEK_SET) == 0; }
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
static FILE *open_self(uint64_t *file_size) {
  char p[4096];
  uint32_t sz = sizeof p;
  if (_NSGetExecutablePath(p, &sz) != 0) return NULL;
  FILE *f = fopen(p, "rb");
  if (!f) return NULL;
  fseeko(f, 0, SEEK_END);
  off_t len = ftello(f);
  if (len < 128) {
    fclose(f);
    return NULL;
  }
  *file_size = (uint64_t)len;
  return f;
}
static bool seek_at(FILE *f, uint64_t off) { return fseeko(f, (off_t)off, SEEK_SET) == 0; }
#else
#include <unistd.h>
static FILE *open_self(uint64_t *file_size) {
  FILE *f = fopen("/proc/self/exe", "rb");
  if (!f) return NULL;
  fseeko(f, 0, SEEK_END);
  off_t len = ftello(f);
  if (len < 128) {
    fclose(f);
    return NULL;
  }
  *file_size = (uint64_t)len;
  return f;
}
static bool seek_at(FILE *f, uint64_t off) { return fseeko(f, (off_t)off, SEEK_SET) == 0; }
#endif

// 拆开计算魔数，保证当前函数编译进 .rodata 时不会在二进制里留下连续的 8 字节特征串
static bool valid_footer(const KuawPackFooter *ft, uint64_t limit) {
  volatile uint32_t m0 = 0x57415500u, m1 = 0x4B434100u;
  if (ft->magic0 != (m0 | 0x4Bu) || ft->magic1 != (m1 | 0x50u)) return false;
  if (!ft->js_len || ft->js_len > (64u << 20)) return false;
  if ((uint64_t)ft->js_off + (uint64_t)ft->js_len + 128ull > limit) return false;
  return true;
}

static uint64_t macho_sig_offset(FILE *f, uint64_t file_size) {
  uint8_t hdr[8192];
  size_t want = file_size < sizeof hdr ? (size_t)file_size : sizeof hdr;
  if (!seek_at(f, 0) || fread(hdr, 1, want, f) != want || want < 32) return 0;
  uint32_t magic = 0, ncmds = 0, sizeofcmds = 0;
  memcpy(&magic, hdr, 4);
  memcpy(&ncmds, hdr + 16, 4);
  memcpy(&sizeofcmds, hdr + 20, 4);
  if (magic != 0xfeedfacfu || 32ull + sizeofcmds > want) return 0;
  size_t o = 32;
  for (uint32_t i = 0; i < ncmds && o + 8 <= 32 + sizeofcmds; i++) {
    uint32_t cmd = 0, cmdsz = 0;
    memcpy(&cmd, hdr + o, 4);
    memcpy(&cmdsz, hdr + o + 4, 4);
    if (cmdsz < 8 || o + cmdsz > 32 + sizeofcmds) break;
    if (cmd == 0x1du && cmdsz >= 16) { // LC_CODE_SIGNATURE
      uint32_t dataoff = 0;
      memcpy(&dataoff, hdr + o + 8, 4);
      return dataoff <= file_size ? dataoff : 0;
    }
    o += cmdsz;
  }
  return 0;
}

const PackInfo *pack_load(void) {
  static int state;
  static PackInfo info;
  if (state) return state > 0 ? &info : NULL;
  state = -1;
  uint64_t file_size = 0;
  FILE *f = open_self(&file_size);
  if (!f) return NULL;
  KuawPackFooter ft;
  bool found = false;
  uint64_t sig_off = macho_sig_offset(f, file_size);
  if (sig_off >= 128 && seek_at(f, sig_off - 128) && fread(&ft, 1, 128, f) == 128 && valid_footer(&ft, sig_off)) {
    found = true;
  } else if (file_size >= 128 && seek_at(f, file_size - 128) && fread(&ft, 1, 128, f) == 128 && valid_footer(&ft, file_size)) {
    found = true;
  }
  if (!found) {
    fclose(f);
    return NULL;
  }
  char *js = malloc((size_t)ft.js_len + 1);
  if (!js || !seek_at(f, ft.js_off) || fread(js, 1, ft.js_len, f) != ft.js_len) {
    free(js);
    fclose(f);
    return NULL;
  }
  fclose(f);
  js[ft.js_len] = 0; // QuickJS 要求源码末尾带 '\0'
  info.js = js;
  info.js_len = ft.js_len;
  info.width = ft.width >= 100 && ft.width <= 16384 ? (int)ft.width : 960;
  info.height = ft.height >= 100 && ft.height <= 16384 ? (int)ft.height : 640;
  memcpy(info.title, ft.title, sizeof info.title);
  info.title[sizeof info.title - 1] = 0;
  if (!info.title[0]) strcpy(info.title, "kuaw");
  state = 1;
  return &info;
}
