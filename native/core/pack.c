// kuaw pack 自解压加载器：O(1) 定位注入在可执行文件内的 JS 业务包、窗口元数据与可选单文件内嵌动态插件（KUAWEXT1）。
// - Windows PE / Linux ELF：位于文件末尾 EOF - 128 字节（PE Overlay）；PE 签过名时证书在最末尾，改从证书前面找；
// - macOS Mach-O 64：位于 __LINKEDIT 段内 LC_CODE_SIGNATURE.dataoff - 128 字节（兼容 Apple Silicon 严格签名）；
//   通用二进制（kuaw release --arch universal）里每个架构各带一份，偏移都从自己那一片的开头算起。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "internal.h"
#ifdef KUAW_WITH_EXT
#include "../ext/sha256.h"
#endif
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

static int g_pack_state;
static PackInfo g_pack_info;

const PackInfo *pack_load(void) {
  if (g_pack_state) return g_pack_state > 0 ? &g_pack_info : NULL;
  g_pack_state = -1;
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
  if (ft.meta_len && ft.meta_len < sizeof g_pack_info.meta && seek_at(f, base + ft.js_off + ft.js_len + 1) && fread(g_pack_info.meta, 1, ft.meta_len, f) != ft.meta_len) g_pack_info.meta[0] = 0;
  fclose(f);
  js[ft.js_len] = 0; // QuickJS 要求源码末尾带 '\0'
  g_pack_info.js = js;
  g_pack_info.js_len = ft.js_len;
  g_pack_info.width = ft.width >= 100 && ft.width <= 16384 ? (int)ft.width : 960;
  g_pack_info.height = ft.height >= 100 && ft.height <= 16384 ? (int)ft.height : 640;
  memcpy(g_pack_info.title, ft.title, sizeof g_pack_info.title);
  g_pack_info.title[sizeof g_pack_info.title - 1] = 0;
  if (!g_pack_info.title[0]) strcpy(g_pack_info.title, "kuaw");
  g_pack_state = 1;
  return &g_pack_info;
}

void pack_drop_js(void) {
  free(g_pack_info.js);
  g_pack_info.js = NULL;
  g_pack_info.js_len = 0;
}

#ifdef KUAW_WITH_EXT
#ifdef _WIN32
#include <process.h>
#else
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static bool locate_footer(FILE *f, uint64_t file_size, uint64_t *out_base, uint64_t *out_footer_off, KuawPackFooter *out_ft) {
#ifdef _WIN32
  uint8_t head[4096];
  file_size = pack_pe_end(head, seek_at(f, 0) ? fread(head, 1, sizeof head, f) : 0, file_size);
#endif
  uint64_t base = macho_slice(f, &file_size), sig_off = macho_sig_offset(f, base, file_size);
  if (sig_off >= 128 && seek_at(f, base + sig_off - 128) && fread(out_ft, 1, 128, f) == 128 && valid_footer(out_ft, sig_off)) {
    *out_base = base;
    *out_footer_off = sig_off - 128;
    return true;
  }
  if (file_size >= 128 && seek_at(f, base + file_size - 128) && fread(out_ft, 1, 128, f) == 128 && valid_footer(out_ft, file_size)) {
    *out_base = base;
    *out_footer_off = file_size - 128;
    return true;
  }
  return false;
}

static bool safe_leaf_name(const char *s, size_t n) {
  if (!s || !n || n > 120 || s[0] == '.') return false;
  for (size_t i = 0; i < n; i++) {
    uint8_t c = (uint8_t)s[i];
    if (c <= 0x1fu || c == 0x7fu || c == '/' || c == '\\' || c == ':') return false;
  }
  return true;
}

static bool safe_c_ident(const char *s, size_t n) {
  if (!s || !n || n > 120) return false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    bool digit = c >= '0' && c <= '9';
    if (i == 0 ? !alpha : !(alpha || digit)) return false;
  }
  return true;
}

static bool pack_mkdirp(const char *p) {
  if (!p || !p[0]) return false;
#ifdef _WIN32
  wchar_t w[1024];
  if (!MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024)) return false;
  size_t n = wcslen(w);
  for (size_t i = 0; i < n; i++) if (w[i] == L'/') w[i] = L'\\';
  while (n > 1 && w[n - 1] == L'\\' && !(n == 3 && w[1] == L':')) w[--n] = 0;
  DWORD a0 = GetFileAttributesW(w);
  if (a0 != INVALID_FILE_ATTRIBUTES) return (a0 & FILE_ATTRIBUTE_DIRECTORY) != 0;
  size_t i = (n >= 2 && w[1] == L':') ? 3 : 1;
  for (; i < n; i++) {
    if (w[i] != L'\\') continue;
    w[i] = 0;
    DWORD a = GetFileAttributesW(w);
    if (a == INVALID_FILE_ATTRIBUTES) {
      if (!CreateDirectoryW(w, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
    } else if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return false;
    w[i] = L'\\';
  }
  return CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
#else
  char tmp[1024];
  size_t n = strlen(p);
  if (n >= sizeof tmp) return false;
  memcpy(tmp, p, n + 1);
  while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
  struct stat st;
  if (stat(tmp, &st) == 0) return S_ISDIR(st.st_mode);
  for (size_t i = 1; i < n; i++) {
    if (tmp[i] != '/') continue;
    tmp[i] = 0;
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
      if (stat(tmp, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    }
    tmp[i] = '/';
  }
  if (mkdir(tmp, 0755) == 0) return true;
  return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static void pack_cache_root(const PackInfo *pk, char *out, size_t cap) {
  char leaf[96] = "kuaw-app";
  if (pk && pk->meta[0]) {
    size_t k = 0;
    for (const char *p = pk->meta; *p && *p != '\n' && k + 1 < sizeof leaf; p++) {
      char c = *p;
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_') leaf[k++] = c;
    }
    if (k) leaf[k] = 0;
  }
#ifdef _WIN32
  wchar_t w[768];
  char base[768] = ".";
  DWORD kd = GetEnvironmentVariableW(L"KUAW_DATA_DIR", w, 768);
  if (kd > 0 && kd < 768) {
    WideCharToMultiByte(CP_UTF8, 0, w, -1, base, (int)sizeof base, NULL, NULL);
    snprintf(out, cap, "%s\\%s\\plugins", base, leaf);
    return;
  }
  DWORD an = GetEnvironmentVariableW(L"LOCALAPPDATA", w, 768);
  if (!an || an >= 768) an = GetEnvironmentVariableW(L"APPDATA", w, 768);
  if (an > 0 && an < 768) WideCharToMultiByte(CP_UTF8, 0, w, -1, base, (int)sizeof base, NULL, NULL);
  snprintf(out, cap, "%s\\%s\\plugins", base, leaf);
#else
  const char *kd = getenv("KUAW_DATA_DIR");
  if (kd && kd[0]) {
    snprintf(out, cap, "%s/%s/plugins", kd, leaf);
    return;
  }
#ifdef __APPLE__
  const char *home = getenv("HOME");
  if (home && home[0]) {
    snprintf(out, cap, "%s/Library/Application Support/%s/plugins", home, leaf);
    return;
  }
#else
  const char *xdg = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
  if (xdg && xdg[0]) {
    snprintf(out, cap, "%s/%s/plugins", xdg, leaf);
    return;
  }
  if (home && home[0]) {
    snprintf(out, cap, "%s/.cache/%s/plugins", home, leaf);
    return;
  }
#endif
  snprintf(out, cap, "/tmp/%s-plugins", leaf);
#endif
}

static bool verify_disk_sha256(const char *path_utf8, uint32_t want_len, const uint8_t want_sha[32]) {
#ifdef _WIN32
  wchar_t w[1024];
  if (!MultiByteToWideChar(CP_UTF8, 0, path_utf8, -1, w, 1024)) return false;
  FILE *rf = _wfopen(w, L"rb");
#else
  FILE *rf = fopen(path_utf8, "rb");
#endif
  if (!rf) return false;
  ExtSha256 h;
  ext_sha256_init(&h);
  uint8_t buf[16384];
  size_t tot = 0, got = 0;
  while ((got = fread(buf, 1, sizeof buf, rf)) > 0) {
    tot += got;
    if (tot > (size_t)want_len) { fclose(rf); return false; }
    ext_sha256_update(&h, buf, got);
  }
  bool err = ferror(rf) != 0;
  fclose(rf);
  if (err || tot != (size_t)want_len) return false;
  uint8_t dig[32];
  ext_sha256_final(&h, dig);
  return memcmp(dig, want_sha, 32) == 0;
}

uint32_t pack_extract_plugins(char specs[][1024], uint32_t max_specs) {
  if (!specs || !max_specs) return 0;
  const PackInfo *pk = pack_load();
  if (!pk) return 0;
  uint64_t file_size = 0, base = 0, footer_off = 0;
  FILE *f = open_self(&file_size);
  if (!f) return 0;
  KuawPackFooter ft;
  if (!locate_footer(f, file_size, &base, &footer_off, &ft)) {
    fclose(f);
    return 0;
  }
  uint64_t after_meta = (uint64_t)ft.js_off + (uint64_t)ft.js_len + 1ull + (uint64_t)ft.meta_len;
  uint64_t ext_pos = (after_meta + 7ull) & ~7ull;
  if (ext_pos + 16ull > footer_off) {
    fclose(f);
    return 0;
  }
  uint8_t hdr[16];
  if (!seek_at(f, base + ext_pos) || fread(hdr, 1, 16, f) != 16) {
    fclose(f);
    return 0;
  }
  volatile uint32_t e0 = 0x57415500u, e1 = 0x31545800u; // 'KUAW' + 'EXT1'
  uint32_t m0 = 0, m1 = 0, count = 0, flags = 0;
  memcpy(&m0, hdr, 4);
  memcpy(&m1, hdr + 4, 4);
  memcpy(&count, hdr + 8, 4);
  memcpy(&flags, hdr + 12, 4);
  if (m0 != (e0 | 0x4Bu) || m1 != (e1 | 0x45u) || !count || count > 32u || (flags & ~1u) != 0) {
    fclose(f);
    return 0;
  }
  bool has_stored = (flags & 1u) != 0;
  uint64_t eh_sz = has_stored ? 44ull : 40ull;
  char root[640];
  pack_cache_root(pk, root, sizeof root);
  uint64_t cur = ext_pos + 16ull;
  uint32_t out_n = 0;
  static const char HEX[] = "0123456789abcdef";
  for (uint32_t i = 0; i < count && out_n < max_specs; i++) {
    if (cur + eh_sz > footer_off) break;
    uint8_t eh[44];
    if (!seek_at(f, base + cur) || fread(eh, 1, (size_t)eh_sz, f) != (size_t)eh_sz) break;
    uint16_t fn_len = 0, sym_len = 0;
    uint32_t bin_len = 0, stored_len = 0;
    memcpy(&fn_len, eh, 2);
    memcpy(&sym_len, eh + 2, 2);
    memcpy(&bin_len, eh + 4, 4);
    if (has_stored) memcpy(&stored_len, eh + 8, 4);
    else stored_len = bin_len;
    const uint8_t *want_sha = eh + (has_stored ? 12 : 8);
    uint64_t data_off = cur + eh_sz + (uint64_t)fn_len + (uint64_t)sym_len;
    if (!fn_len || fn_len > 120u || !sym_len || sym_len > 120u || bin_len < 64u || bin_len > (64u << 20) ||
        !stored_len || stored_len > bin_len || data_off + (uint64_t)stored_len > footer_off) break;
    char fname[128], sym[128];
    if (fread(fname, 1, fn_len, f) != fn_len || fread(sym, 1, sym_len, f) != sym_len) break;
    fname[fn_len] = 0;
    sym[sym_len] = 0;
    if (!safe_leaf_name(fname, fn_len) || !safe_c_ident(sym, sym_len)) break;

    char sha_hex[65];
    for (int k = 0; k < 32; k++) {
      sha_hex[k * 2] = HEX[want_sha[k] >> 4];
      sha_hex[k * 2 + 1] = HEX[want_sha[k] & 15];
    }
    sha_hex[64] = 0;

    char dir_p[768], target_p[896], tmp_p[928];
#ifdef _WIN32
    snprintf(dir_p, sizeof dir_p, "%s\\%s", root, sha_hex);
    snprintf(target_p, sizeof target_p, "%s\\%s", dir_p, fname);
    snprintf(tmp_p, sizeof tmp_p, "%s.tmp.%d", target_p, (int)_getpid());
#else
    snprintf(dir_p, sizeof dir_p, "%s/%s", root, sha_hex);
    snprintf(target_p, sizeof target_p, "%s/%s", dir_p, fname);
    snprintf(tmp_p, sizeof tmp_p, "%s.tmp.%d", target_p, (int)getpid());
#endif
    bool ready = verify_disk_sha256(target_p, bin_len, want_sha);
    if (!ready) {
      if (!pack_mkdirp(dir_p)) break;
#ifdef _WIN32
      wchar_t wtmp[1024], wtgt[1024];
      FILE *wf = MultiByteToWideChar(CP_UTF8, 0, tmp_p, -1, wtmp, 1024) ? _wfopen(wtmp, L"wb") : NULL;
#else
      FILE *wf = fopen(tmp_p, "wb");
#endif
      if (!wf) break;
      ExtSha256 h;
      ext_sha256_init(&h);
      bool write_ok = seek_at(f, base + data_off);
      if (write_ok && stored_len < bin_len) {
        uint8_t *comp = (uint8_t *)malloc(stored_len);
        uint8_t *raw = (uint8_t *)malloc(bin_len);
        if (comp && raw && fread(comp, 1, stored_len, f) == stored_len && kuaw_inflate(comp, stored_len, raw, bin_len)) {
          ext_sha256_update(&h, raw, bin_len);
          write_ok = fwrite(raw, 1, bin_len, wf) == bin_len;
        } else {
          write_ok = false;
        }
        free(comp);
        free(raw);
      } else {
        uint8_t chunk[32768];
        uint32_t rem = bin_len;
        while (write_ok && rem > 0) {
          size_t take = rem < sizeof chunk ? (size_t)rem : sizeof chunk;
          if (fread(chunk, 1, take, f) != take || fwrite(chunk, 1, take, wf) != take) {
            write_ok = false;
            break;
          }
          ext_sha256_update(&h, chunk, take);
          rem -= (uint32_t)take;
        }
      }
      uint8_t got_sha[32];
      ext_sha256_final(&h, got_sha);
      if (memcmp(got_sha, want_sha, 32) != 0) write_ok = false;
#ifndef _WIN32
      if (write_ok) (void)fchmod(fileno(wf), 0755);
#endif
      if (fclose(wf) != 0) write_ok = false;
#ifdef _WIN32
      if (write_ok && MultiByteToWideChar(CP_UTF8, 0, target_p, -1, wtgt, 1024)) {
        if (MoveFileExW(wtmp, wtgt, MOVEFILE_REPLACE_EXISTING)) ready = true;
        else {
          (void)DeleteFileW(wtmp);
          ready = verify_disk_sha256(target_p, bin_len, want_sha);
        }
      } else {
        (void)DeleteFileW(wtmp);
      }
#else
      if (write_ok && rename(tmp_p, target_p) == 0) ready = true;
      else {
        (void)unlink(tmp_p);
        ready = verify_disk_sha256(target_p, bin_len, want_sha);
      }
#endif
    }
    if (!ready) break;
    snprintf(specs[out_n], 1024, "%s:%s", target_p, sym);
    out_n++;
    cur = (data_off + (uint64_t)stored_len + 7ull) & ~7ull;
  }
  fclose(f);
  return out_n;
}
#endif
