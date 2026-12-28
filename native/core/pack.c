// kuaw pack 自解压加载器：O(1) 定位注入在可执行文件内的 JS 业务包与窗口元数据。
// - Windows PE / Linux ELF：位于文件末尾 EOF - 128 字节（PE Overlay）；PE 签过名时证书在最末尾，改从证书前面找；
// - macOS Mach-O 64：位于 __LINKEDIT 段内 LC_CODE_SIGNATURE.dataoff - 128 字节（兼容 Apple Silicon 严格签名）；
//   通用二进制（kuaw release --arch universal）里每个架构各带一份，偏移都从自己那一片的开头算起。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "internal.h"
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

// signtool 把 Authenticode 证书追加在文件最末尾，并把位置写进数据目录第 4 项。载荷在证书前面，照旧从文件末尾找就找不到，签完名的程序打开是空白的。
// 返回证书的起点；没签名、不是 PE64 或目录项越界就返回 size。只看文件头，不碰文件，所以三个平台都能测
uint64_t pack_pe_end(const uint8_t *h, size_t n, uint64_t size) {
  uint32_t pe = 0, off = 0, len = 0;
  uint16_t magic = 0;
  if (n < 64 || h[0] != 'M' || h[1] != 'Z') return size;
  memcpy(&pe, h + 60, 4);
  size_t dir = (size_t)pe + 24 + 112 + 4 * 8;
  if (pe > n || dir + 8 > n) return size;
  memcpy(&magic, h + pe + 24, 2);
  memcpy(&off, h + dir, 4);
  memcpy(&len, h + dir + 4, 4);
  return magic == 0x20b && off >= 128 && len && (uint64_t)off + len <= size ? off : size;
}

// 通用二进制：返回当前架构那一片在文件里的起点，大小写回 *size。普通 Mach-O 返回 0。不这么找的话读不到 JS，窗口打开是空白的
static uint64_t macho_slice(FILE *f, uint64_t *size) {
#if defined(__APPLE__)
#if defined(__aarch64__)
  const uint32_t me = 0x0100000Cu;
#else
  const uint32_t me = 0x01000007u;
#endif
  uint8_t h[8 + 8 * 20];
  size_t got = seek_at(f, 0) ? fread(h, 1, sizeof h, f) : 0;
#define BE32(o) ((uint32_t)h[o] << 24 | (uint32_t)h[(o) + 1] << 16 | (uint32_t)h[(o) + 2] << 8 | h[(o) + 3])
  if (got < 8 || BE32(0) != 0xcafebabeu) return 0;
  for (uint32_t i = 0, n = BE32(4); i < n && 8 + (i + 1) * 20 <= got; i++) {
    uint32_t e = 8 + i * 20, off = BE32(e + 8), len = BE32(e + 12);
    if (BE32(e) != me || (uint64_t)off + len > *size) continue;
    *size = len;
    return off;
  }
#undef BE32
#else
  (void)f, (void)size;
#endif
  return 0;
}

static uint64_t macho_sig_offset(FILE *f, uint64_t base, uint64_t file_size) {
  uint8_t hdr[8192];
  size_t want = file_size < sizeof hdr ? (size_t)file_size : sizeof hdr;
  if (!seek_at(f, base) || fread(hdr, 1, want, f) != want || want < 32) return 0;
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
#ifdef _WIN32
  uint8_t head[4096];
  file_size = pack_pe_end(head, seek_at(f, 0) ? fread(head, 1, sizeof head, f) : 0, file_size);
#endif
  uint64_t base = macho_slice(f, &file_size), sig_off = macho_sig_offset(f, base, file_size);
  if (sig_off >= 128 && seek_at(f, base + sig_off - 128) && fread(&ft, 1, 128, f) == 128 && valid_footer(&ft, sig_off)) {
    found = true;
  } else if (file_size >= 128 && seek_at(f, base + file_size - 128) && fread(&ft, 1, 128, f) == 128 && valid_footer(&ft, file_size)) {
    found = true;
  }
  if (!found) {
    fclose(f);
    return NULL;
  }
  char *js = malloc((size_t)ft.js_len + 1);
  if (!js || !seek_at(f, base + ft.js_off) || fread(js, 1, ft.js_len, f) != ft.js_len) {
    free(js);
    fclose(f);
    return NULL;
  }
  if (ft.meta_len && ft.meta_len < sizeof info.meta && seek_at(f, base + ft.js_off + ft.js_len + 1) && fread(info.meta, 1, ft.meta_len, f) != ft.meta_len) info.meta[0] = 0;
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
