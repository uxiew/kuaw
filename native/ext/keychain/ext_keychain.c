// 官方可选系统级凭据加密存储桥接插件 ext-keychain（kuaw_ext_v1）：
// - macOS / iOS：运行时 dlopen 系统 Security.framework + CoreFoundation（SecItemAdd / SecItemCopyMatching / SecItemUpdate / SecItemDelete，0 新增 LC_LOAD_DYLIB）；
// - Windows：运行时 LoadLibraryW("crypt32.dll") 调用系统会话级 DPAPI（CryptProtectData / CryptUnprotectData，0 新增非白名单 PE 导入 DLL）；
// - Linux：运行时 dlopen("libsecret-1.so.0") 对接 D-Bus Secret Service（GNOME Keyring / KDE KWallet，0 非 glibc ELF 依赖）；
// - 隔离/无桌面模式（设置 KUAW_KEYCHAIN_DIR 或无图形会话回退）：采用 OS CSPRNG 256-bit 主密钥 + 随机 128-bit Nonce + SHA-256 流密码 + HMAC-SHA256 认证加密落盘，篡改单比特立即拒收。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "kuaw_ext.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

// ---------- 标准 FIPS 180-4 SHA-256 与 RFC 2104 HMAC-SHA256（零外部加密库膨胀） ----------
typedef struct {
  uint32_t h[8];
  uint64_t bits;
  uint8_t buf[64];
  size_t len;
} KcSha256;

static inline uint32_t kc_ror32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void kc_sha256_block(KcSha256 *s, const uint8_t blk[64]) {
  static const uint32_t K[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90beffafu,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
  };
  uint32_t w[64];
  for (int i = 0; i < 16; i++) {
    w[i] = ((uint32_t)blk[i * 4] << 24) | ((uint32_t)blk[i * 4 + 1] << 16) |
           ((uint32_t)blk[i * 4 + 2] << 8) | (uint32_t)blk[i * 4 + 3];
  }
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = kc_ror32(w[i - 15], 7) ^ kc_ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = kc_ror32(w[i - 2], 17) ^ kc_ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
  uint32_t e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
  for (int i = 0; i < 64; i++) {
    uint32_t S1 = kc_ror32(e, 6) ^ kc_ror32(e, 11) ^ kc_ror32(e, 25);
    uint32_t ch = (e & f) ^ ((~e) & g);
    uint32_t t1 = h + S1 + ch + K[i] + w[i];
    uint32_t S0 = kc_ror32(a, 2) ^ kc_ror32(a, 13) ^ kc_ror32(a, 22);
    uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    uint32_t t2 = S0 + maj;
    h = g; g = f; f = e; e = d + t1;
    d = c; c = b; b = a; a = t1 + t2;
  }
  s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
  s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void kc_sha256_init(KcSha256 *s) {
  s->h[0] = 0x6a09e667u; s->h[1] = 0xbb67ae85u; s->h[2] = 0x3c6ef372u; s->h[3] = 0xa54ff53au;
  s->h[4] = 0x510e527fu; s->h[5] = 0x9b05688cu; s->h[6] = 0x1f83d9abu; s->h[7] = 0x5be0cd19u;
  s->bits = 0;
  s->len = 0;
}

static void kc_sha256_update(KcSha256 *s, const void *data, size_t len) {
  const uint8_t *p = (const uint8_t *)data;
  s->bits += (uint64_t)len * 8u;
  while (len > 0) {
    size_t take = 64u - s->len;
    if (take > len) take = len;
    memcpy(s->buf + s->len, p, take);
    s->len += take;
    p += take;
    len -= take;
    if (s->len == 64u) {
      kc_sha256_block(s, s->buf);
      s->len = 0;
    }
  }
}

static void kc_sha256_final(KcSha256 *s, uint8_t out[32]) {
  s->buf[s->len++] = 0x80u;
  if (s->len > 56u) {
    memset(s->buf + s->len, 0, 64u - s->len);
    kc_sha256_block(s, s->buf);
    s->len = 0;
  }
  memset(s->buf + s->len, 0, 56u - s->len);
  for (int i = 0; i < 8; i++) s->buf[56 + i] = (uint8_t)(s->bits >> (56 - i * 8));
  kc_sha256_block(s, s->buf);
  for (int i = 0; i < 8; i++) {
    out[i * 4] = (uint8_t)(s->h[i] >> 24);
    out[i * 4 + 1] = (uint8_t)(s->h[i] >> 16);
    out[i * 4 + 2] = (uint8_t)(s->h[i] >> 8);
    out[i * 4 + 3] = (uint8_t)s->h[i];
  }
}

static void kc_hmac_sha256(const uint8_t key[32], const void *d1, size_t l1, const void *d2, size_t l2, uint8_t out[32]) {
  uint8_t ipad[64], opad[64], inner[32];
  for (int i = 0; i < 32; i++) {
    ipad[i] = key[i] ^ 0x36u;
    opad[i] = key[i] ^ 0x5cu;
  }
  memset(ipad + 32, 0x36, 32);
  memset(opad + 32, 0x5c, 32);
  KcSha256 s;
  kc_sha256_init(&s);
  kc_sha256_update(&s, ipad, 64);
  if (l1 && d1) kc_sha256_update(&s, d1, l1);
  if (l2 && d2) kc_sha256_update(&s, d2, l2);
  kc_sha256_final(&s, inner);
  kc_sha256_init(&s);
  kc_sha256_update(&s, opad, 64);
  kc_sha256_update(&s, inner, 32);
  kc_sha256_final(&s, out);
}

static bool kc_csprng(uint8_t *buf, size_t len) {
#ifdef __APPLE__
  arc4random_buf(buf, len);
  return true;
#elif defined(_WIN32)
  typedef BOOLEAN(WINAPI * RtlGenRandomFn)(PVOID, ULONG);
  static RtlGenRandomFn fn_rng = NULL;
  if (!fn_rng) {
    HMODULE adv = LoadLibraryW(L"advapi32.dll");
    if (adv) fn_rng = (RtlGenRandomFn)(void *)GetProcAddress(adv, "SystemFunction036");
  }
  return fn_rng && fn_rng(buf, (ULONG)len);
#else
  int fd = open("/dev/urandom", O_RDONLY);
  if (fd < 0) return false;
  size_t off = 0;
  while (off < len) {
    ssize_t r = read(fd, buf + off, len - off);
    if (r <= 0) { close(fd); return false; }
    off += (size_t)r;
  }
  close(fd);
  return true;
#endif
}

// ---------- 跨平台 UTF-8 文件读写辅助 ----------
#ifdef _WIN32
static FILE *kc_fopen(const char *p, const char *mode) {
  wchar_t w[1024], m[16];
  if (!MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024) || !MultiByteToWideChar(CP_UTF8, 0, mode, -1, m, 16)) return NULL;
  return _wfopen(w, m);
}
static bool kc_mkdirp(const char *p) {
  wchar_t w[1024];
  if (!p || !p[0] || !MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024)) return false;
  size_t n = wcslen(w);
  for (size_t i = 0; i < n; i++) if (w[i] == L'/') w[i] = L'\\';
  while (n > 1 && w[n - 1] == L'\\' && !(n == 3 && w[1] == L':')) w[--n] = 0;
  DWORD a0 = GetFileAttributesW(w);
  if (a0 != INVALID_FILE_ATTRIBUTES) return (a0 & FILE_ATTRIBUTE_DIRECTORY) != 0;
  size_t i = (n >= 2 && w[1] == L':') ? 3 : 1;
  for (; i < n; i++) {
    if (w[i] != L'\\') continue;
    w[i] = 0;
    CreateDirectoryW(w, NULL);
    w[i] = L'\\';
  }
  return CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}
static bool kc_unlink(const char *p) {
  wchar_t w[1024];
  return p && MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024) && DeleteFileW(w) != 0;
}
static bool kc_exists(const char *p) {
  wchar_t w[1024];
  return p && MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024) && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
}
static bool kc_getenv_dir(char *out, size_t cap) {
  wchar_t w[768];
  DWORD n = GetEnvironmentVariableW(L"KUAW_KEYCHAIN_DIR", w, 768);
  if (n > 0 && n < 768) {
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    return out[0] != 0;
  }
  return false;
}
#else
static FILE *kc_fopen(const char *p, const char *mode) { return fopen(p, mode); }
static bool kc_mkdirp(const char *p) {
  if (!p || !p[0]) return false;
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
    mkdir(tmp, 0700);
    tmp[i] = '/';
  }
  if (mkdir(tmp, 0700) == 0) return true;
  return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
}
static bool kc_unlink(const char *p) { return p && unlink(p) == 0; }
static bool kc_exists(const char *p) {
  struct stat st;
  return p && stat(p, &st) == 0;
}
static bool kc_getenv_dir(char *out, size_t cap) {
  const char *e = getenv("KUAW_KEYCHAIN_DIR");
  if (e && e[0]) {
    snprintf(out, cap, "%s", e);
    return true;
  }
  return false;
}
#endif

static uint8_t *kc_read_all(const char *path, size_t *out_len) {
  FILE *f = kc_fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  if (sz < 0) { fclose(f); return NULL; }
  uint8_t *b = (uint8_t *)malloc((size_t)sz + 1u);
  if (!b) { fclose(f); return NULL; }
  size_t rd = sz > 0 ? fread(b, 1, (size_t)sz, f) : 0u;
  fclose(f);
  if (rd != (size_t)sz) { free(b); return NULL; }
  b[rd] = 0;
  *out_len = rd;
  return b;
}

static bool kc_write_all(const char *path, const uint8_t *data, size_t len) {
  FILE *f = kc_fopen(path, "wb");
  if (!f) return false;
  bool ok = (!len || fwrite(data, 1, len, f) == len) && fclose(f) == 0;
  if (!ok && f) fclose(f);
  return ok;
}

static void kc_item_filename(const char *dir, const char *service, const char *account, const char *ext, char *out, size_t cap) {
  static const char hex[] = "0123456789abcdef";
  KcSha256 s;
  uint8_t dig[32];
  kc_sha256_init(&s);
  kc_sha256_update(&s, service, strlen(service));
  kc_sha256_update(&s, "\0", 1);
  kc_sha256_update(&s, account, strlen(account));
  kc_sha256_final(&s, dig);
  char hstr[65];
  for (int i = 0; i < 32; i++) {
    hstr[i * 2] = hex[dig[i] >> 4];
    hstr[i * 2 + 1] = hex[dig[i] & 15];
  }
  hstr[64] = 0;
#ifdef _WIN32
  snprintf(out, cap, "%s\\%s.%s", dir, hstr, ext);
#else
  snprintf(out, cap, "%s/%s.%s", dir, hstr, ext);
#endif
}

// ---------- 认证加密本地保险库（KVLT1 + 256-bit CSPRNG 主密钥 + 128-bit Nonce + HMAC-SHA256） ----------
static bool vault_load_or_create_key(const char *dir, uint8_t key[32]) {
  if (!kc_mkdirp(dir)) return false;
  char kpath[1024];
#ifdef _WIN32
  snprintf(kpath, sizeof kpath, "%s\\.vault.key", dir);
#else
  snprintf(kpath, sizeof kpath, "%s/.vault.key", dir);
#endif
  size_t klen = 0;
  uint8_t *existing = kc_read_all(kpath, &klen);
  if (existing && klen == 32u) {
    memcpy(key, existing, 32);
    memset(existing, 0, 32);
    free(existing);
    return true;
  }
  free(existing);
  if (!kc_csprng(key, 32)) return false;
  return kc_write_all(kpath, key, 32);
}

static void vault_xor_stream(const uint8_t enc_key[32], const uint8_t nonce[16], uint8_t *buf, size_t len) {
  uint8_t blk[32];
  for (size_t off = 0, ctr = 0; off < len; off += 32u, ctr++) {
    uint8_t seed[24];
    memcpy(seed, nonce, 16);
    uint64_t c64 = (uint64_t)ctr;
    memcpy(seed + 16, &c64, 8);
    kc_hmac_sha256(enc_key, "kuaw-stream-v1", 14, seed, sizeof seed, blk);
    size_t take = (len - off) < 32u ? (len - off) : 32u;
    for (size_t i = 0; i < take; i++) buf[off + i] ^= blk[i];
  }
  memset(blk, 0, sizeof blk);
}

static bool vault_set(const char *dir, const char *service, const char *account, const uint8_t *secret, size_t slen) {
  uint8_t master[32], enc_key[32], mac_key[32], nonce[16];
  if (!vault_load_or_create_key(dir, master) || !kc_csprng(nonce, 16)) return false;
  char aad[512];
  int aad_len = snprintf(aad, sizeof aad, "%s\n%s", service, account);
  if (aad_len < 0) aad_len = 0;
  kc_hmac_sha256(master, "enc", 3, aad, (size_t)aad_len, enc_key);
  kc_hmac_sha256(master, "mac", 3, aad, (size_t)aad_len, mac_key);
  memset(master, 0, 32);

  // [magic "KVLT"(4)][ver=1(4)][nonce(16)][ciphertext(slen)][hmac(32)]
  size_t total = 24u + slen + 32u;
  uint8_t *pkt = (uint8_t *)malloc(total);
  if (!pkt) return false;
  memcpy(pkt, "KVLT", 4);
  uint32_t ver = 1u;
  memcpy(pkt + 4, &ver, 4);
  memcpy(pkt + 8, nonce, 16);
  if (slen && secret) memcpy(pkt + 24, secret, slen);
  vault_xor_stream(enc_key, nonce, pkt + 24, slen);
  kc_hmac_sha256(mac_key, pkt, 24u + slen, aad, (size_t)aad_len, pkt + 24u + slen);
  memset(enc_key, 0, 32);
  memset(mac_key, 0, 32);

  char fpath[1024];
  kc_item_filename(dir, service, account, "kvlt", fpath, sizeof fpath);
  bool ok = kc_write_all(fpath, pkt, total);
  free(pkt);
  return ok;
}

// 返回: 1 = 成功读取, 0 = 未找到, -1 = 密文损坏或被篡改
static int vault_get(const char *dir, const char *service, const char *account, const KuawExtHostApi *host, uint8_t **out_buf, size_t *out_len) {
  char fpath[1024];
  kc_item_filename(dir, service, account, "kvlt", fpath, sizeof fpath);
  if (!kc_exists(fpath)) return 0;
  size_t plen = 0;
  uint8_t *pkt = kc_read_all(fpath, &plen);
  if (!pkt || plen < 56u || memcmp(pkt, "KVLT", 4) != 0) {
    free(pkt);
    return -1;
  }
  uint32_t ver = 0;
  memcpy(&ver, pkt + 4, 4);
  if (ver != 1u) { free(pkt); return -1; }

  uint8_t master[32], enc_key[32], mac_key[32], expect_mac[32];
  if (!vault_load_or_create_key(dir, master)) { free(pkt); return -1; }
  char aad[512];
  int aad_len = snprintf(aad, sizeof aad, "%s\n%s", service, account);
  if (aad_len < 0) aad_len = 0;
  kc_hmac_sha256(master, "enc", 3, aad, (size_t)aad_len, enc_key);
  kc_hmac_sha256(master, "mac", 3, aad, (size_t)aad_len, mac_key);
  memset(master, 0, 32);

  size_t slen = plen - 56u;
  kc_hmac_sha256(mac_key, pkt, 24u + slen, aad, (size_t)aad_len, expect_mac);
  memset(mac_key, 0, 32);
  uint8_t diff = 0;
  for (int i = 0; i < 32; i++) diff |= expect_mac[i] ^ pkt[24u + slen + i];
  if (diff != 0) {
    memset(enc_key, 0, 32);
    free(pkt);
    return -1;
  }

  uint8_t *plain = (uint8_t *)(host && host->alloc ? host->alloc(slen + 1u) : malloc(slen + 1u));
  if (!plain) {
    memset(enc_key, 0, 32);
    free(pkt);
    return -1;
  }
  if (slen) memcpy(plain, pkt + 24, slen);
  vault_xor_stream(enc_key, pkt + 8, plain, slen);
  plain[slen] = 0;
  memset(enc_key, 0, 32);
  free(pkt);
  *out_buf = plain;
  *out_len = slen;
  return 1;
}

static bool vault_del(const char *dir, const char *service, const char *account) {
  char fpath[1024];
  kc_item_filename(dir, service, account, "kvlt", fpath, sizeof fpath);
  return kc_unlink(fpath);
}

// ---------- 各平台系统级凭据后端（dlopen / LoadLibraryW 零外部依赖） ----------
#ifdef __APPLE__
typedef const void *KcCFTypeRef;
typedef int32_t KcOSStatus;
typedef long KcCFIndex;
typedef struct {
  bool tried, ok;
  KcCFTypeRef (*str_create)(KcCFTypeRef, const uint8_t *, KcCFIndex, uint32_t, unsigned char);
  KcCFTypeRef (*data_create)(KcCFTypeRef, const uint8_t *, KcCFIndex);
  const uint8_t *(*data_ptr)(KcCFTypeRef);
  KcCFIndex (*data_len)(KcCFTypeRef);
  void *(*dict_create)(KcCFTypeRef, KcCFIndex, const void *, const void *);
  void (*dict_set)(void *, const void *, const void *);
  void (*cf_release)(KcCFTypeRef);
  KcOSStatus (*sec_add)(KcCFTypeRef, KcCFTypeRef *);
  KcOSStatus (*sec_copy)(KcCFTypeRef, KcCFTypeRef *);
  KcOSStatus (*sec_update)(KcCFTypeRef, KcCFTypeRef);
  KcOSStatus (*sec_delete)(KcCFTypeRef);
  const void *key_cbs, *val_cbs;
  KcCFTypeRef k_true, k_class, k_genp, k_svc, k_acct, k_vdata, k_rdata, k_mlim, k_mlim1;
} AppleSecApi;
static AppleSecApi g_sec;

static KcCFTypeRef load_cf_const(void *lib, const char *sym) {
  const KcCFTypeRef *p = (const KcCFTypeRef *)dlsym(lib, sym);
  return p ? *p : NULL;
}

static bool ensure_apple_sec(void) {
  if (g_sec.tried) return g_sec.ok;
  g_sec.tried = true;
  void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_LAZY | RTLD_LOCAL);
  void *sec = dlopen("/System/Library/Frameworks/Security.framework/Security", RTLD_LAZY | RTLD_LOCAL);
  if (!cf || !sec) return false;
  g_sec.str_create = (__typeof__(g_sec.str_create))dlsym(cf, "CFStringCreateWithBytes");
  g_sec.data_create = (__typeof__(g_sec.data_create))dlsym(cf, "CFDataCreate");
  g_sec.data_ptr = (__typeof__(g_sec.data_ptr))dlsym(cf, "CFDataGetBytePtr");
  g_sec.data_len = (__typeof__(g_sec.data_len))dlsym(cf, "CFDataGetLength");
  g_sec.dict_create = (__typeof__(g_sec.dict_create))dlsym(cf, "CFDictionaryCreateMutable");
  g_sec.dict_set = (__typeof__(g_sec.dict_set))dlsym(cf, "CFDictionarySetValue");
  g_sec.cf_release = (__typeof__(g_sec.cf_release))dlsym(cf, "CFRelease");
  g_sec.key_cbs = dlsym(cf, "kCFTypeDictionaryKeyCallBacks");
  g_sec.val_cbs = dlsym(cf, "kCFTypeDictionaryValueCallBacks");
  g_sec.k_true = load_cf_const(cf, "kCFBooleanTrue");

  g_sec.sec_add = (__typeof__(g_sec.sec_add))dlsym(sec, "SecItemAdd");
  g_sec.sec_copy = (__typeof__(g_sec.sec_copy))dlsym(sec, "SecItemCopyMatching");
  g_sec.sec_update = (__typeof__(g_sec.sec_update))dlsym(sec, "SecItemUpdate");
  g_sec.sec_delete = (__typeof__(g_sec.sec_delete))dlsym(sec, "SecItemDelete");
  g_sec.k_class = load_cf_const(sec, "kSecClass");
  g_sec.k_genp = load_cf_const(sec, "kSecClassGenericPassword");
  g_sec.k_svc = load_cf_const(sec, "kSecAttrService");
  g_sec.k_acct = load_cf_const(sec, "kSecAttrAccount");
  g_sec.k_vdata = load_cf_const(sec, "kSecValueData");
  g_sec.k_rdata = load_cf_const(sec, "kSecReturnData");
  g_sec.k_mlim = load_cf_const(sec, "kSecMatchLimit");
  g_sec.k_mlim1 = load_cf_const(sec, "kSecMatchLimitOne");

  g_sec.ok = g_sec.str_create && g_sec.data_create && g_sec.data_ptr && g_sec.data_len &&
             g_sec.dict_create && g_sec.dict_set && g_sec.cf_release &&
             g_sec.sec_add && g_sec.sec_copy && g_sec.sec_update && g_sec.sec_delete &&
             g_sec.k_class && g_sec.k_genp && g_sec.k_svc && g_sec.k_acct &&
             g_sec.k_vdata && g_sec.k_rdata && g_sec.k_mlim && g_sec.k_mlim1 && g_sec.k_true;
  return g_sec.ok;
}

static void *apple_base_query(const char *service, const char *account, KcCFTypeRef *s_out, KcCFTypeRef *a_out) {
  KcCFTypeRef cs = g_sec.str_create(NULL, (const uint8_t *)service, (KcCFIndex)strlen(service), 0x08000100u, 0);
  KcCFTypeRef ca = g_sec.str_create(NULL, (const uint8_t *)account, (KcCFIndex)strlen(account), 0x08000100u, 0);
  void *q = g_sec.dict_create(NULL, 0, g_sec.key_cbs, g_sec.val_cbs);
  g_sec.dict_set(q, g_sec.k_class, g_sec.k_genp);
  if (cs) g_sec.dict_set(q, g_sec.k_svc, cs);
  if (ca) g_sec.dict_set(q, g_sec.k_acct, ca);
  *s_out = cs;
  *a_out = ca;
  return q;
}
#endif

#ifdef _WIN32
typedef struct {
  DWORD cbData;
  BYTE *pbData;
} KcDataBlob;
typedef BOOL(WINAPI * KcCryptProtectFn)(KcDataBlob *, LPCWSTR, KcDataBlob *, PVOID, PVOID, DWORD, KcDataBlob *);
typedef BOOL(WINAPI * KcCryptUnprotectFn)(KcDataBlob *, LPWSTR *, KcDataBlob *, PVOID, PVOID, DWORD, KcDataBlob *);
static bool g_dpapi_tried, g_dpapi_ok;
static KcCryptProtectFn fn_dpapi_enc;
static KcCryptUnprotectFn fn_dpapi_dec;

static bool ensure_win_dpapi(void) {
  if (g_dpapi_tried) return g_dpapi_ok;
  g_dpapi_tried = true;
  HMODULE cr = LoadLibraryW(L"crypt32.dll");
  if (!cr) return false;
  fn_dpapi_enc = (KcCryptProtectFn)(void *)GetProcAddress(cr, "CryptProtectData");
  fn_dpapi_dec = (KcCryptUnprotectFn)(void *)GetProcAddress(cr, "CryptUnprotectData");
  g_dpapi_ok = fn_dpapi_enc != NULL && fn_dpapi_dec != NULL;
  return g_dpapi_ok;
}

static bool win_dpapi_set(const char *dir, const char *service, const char *account, const uint8_t *secret, size_t slen) {
  if (!ensure_win_dpapi() || !kc_mkdirp(dir)) return false;
  char aad[512];
  int alen = snprintf(aad, sizeof aad, "%s\n%s", service, account);
  KcDataBlob in_b = {(DWORD)slen, slen ? (BYTE *)secret : (BYTE *)""};
  KcDataBlob ent_b = {(DWORD)(alen > 0 ? alen : 0), (BYTE *)aad};
  KcDataBlob out_b = {0, NULL};
  if (!fn_dpapi_enc(&in_b, L"kuaw-keychain", &ent_b, NULL, NULL, 0x1u /* CRYPTPROTECT_UI_FORBIDDEN */, &out_b)) return false;
  char fpath[1024];
  kc_item_filename(dir, service, account, "dpapi", fpath, sizeof fpath);
  bool ok = kc_write_all(fpath, out_b.pbData, out_b.cbData);
  if (out_b.pbData) LocalFree(out_b.pbData);
  return ok;
}

static int win_dpapi_get(const char *dir, const char *service, const char *account, const KuawExtHostApi *host, uint8_t **out_buf, size_t *out_len) {
  if (!ensure_win_dpapi()) return -1;
  char fpath[1024];
  kc_item_filename(dir, service, account, "dpapi", fpath, sizeof fpath);
  if (!kc_exists(fpath)) return 0;
  size_t clen = 0;
  uint8_t *cipher = kc_read_all(fpath, &clen);
  if (!cipher) return -1;
  char aad[512];
  int alen = snprintf(aad, sizeof aad, "%s\n%s", service, account);
  KcDataBlob in_b = {(DWORD)clen, cipher};
  KcDataBlob ent_b = {(DWORD)(alen > 0 ? alen : 0), (BYTE *)aad};
  KcDataBlob out_b = {0, NULL};
  BOOL ok = fn_dpapi_dec(&in_b, NULL, &ent_b, NULL, NULL, 0x1u, &out_b);
  free(cipher);
  if (!ok) return -1;
  size_t plen = out_b.cbData;
  uint8_t *plain = (uint8_t *)(host && host->alloc ? host->alloc(plen + 1u) : malloc(plen + 1u));
  if (plain && plen && out_b.pbData) memcpy(plain, out_b.pbData, plen);
  if (plain) plain[plen] = 0;
  if (out_b.pbData) LocalFree(out_b.pbData);
  if (!plain) return -1;
  *out_buf = plain;
  *out_len = plen;
  return 1;
}

static bool win_dpapi_del(const char *dir, const char *service, const char *account) {
  char fpath[1024];
  kc_item_filename(dir, service, account, "dpapi", fpath, sizeof fpath);
  return kc_unlink(fpath);
}
#endif

#if defined(__linux__) && !defined(__ANDROID__)
typedef struct {
  const char *name;
  int type;
} KcSecretAttr;
typedef struct {
  const char *name;
  int flags;
  KcSecretAttr attributes[32];
  int reserved;
  void *reserved1, *reserved2, *reserved3, *reserved4, *reserved5, *reserved6, *reserved7;
} KcSecretSchema;
typedef struct {
  uint32_t domain;
  int code;
  char *message;
} KcGError;

static const KcSecretSchema KUAW_LIBSECRET_SCHEMA = {
  "org.kuaw.Keychain",
  0,
  {{"service", 0}, {"account", 0}, {NULL, 0}},
  0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

static struct {
  bool tried, ok;
  int (*store_sync)(const KcSecretSchema *, const char *, const char *, const char *, void *, KcGError **, ...);
  char *(*lookup_sync)(const KcSecretSchema *, void *, KcGError **, ...);
  int (*clear_sync)(const KcSecretSchema *, void *, KcGError **, ...);
  void (*pw_free)(char *);
  void (*err_free)(KcGError *);
} g_lsec;

static bool ensure_linux_libsecret(void) {
  if (g_lsec.tried) return g_lsec.ok;
  g_lsec.tried = true;
  const char *dbus = getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!dbus || !dbus[0]) return false;
  void *lib = dlopen("libsecret-1.so.0", RTLD_LAZY | RTLD_LOCAL);
  void *glib = dlopen("libglib-2.0.so.0", RTLD_LAZY | RTLD_LOCAL);
  if (!lib) return false;
  g_lsec.store_sync = (__typeof__(g_lsec.store_sync))dlsym(lib, "secret_password_store_sync");
  g_lsec.lookup_sync = (__typeof__(g_lsec.lookup_sync))dlsym(lib, "secret_password_lookup_sync");
  g_lsec.clear_sync = (__typeof__(g_lsec.clear_sync))dlsym(lib, "secret_password_clear_sync");
  g_lsec.pw_free = (__typeof__(g_lsec.pw_free))dlsym(lib, "secret_password_free");
  g_lsec.err_free = glib ? (__typeof__(g_lsec.err_free))dlsym(glib, "g_error_free") : NULL;
  g_lsec.ok = g_lsec.store_sync && g_lsec.lookup_sync && g_lsec.clear_sync && g_lsec.pw_free;
  return g_lsec.ok;
}
#endif

static bool parse_svc_acct(const KuawExtCall *call, char svc[192], char acct[192], const uint8_t **out_val, size_t *out_vlen, KuawExtResult *res) {
  const char *tx = call->text ? call->text : "";
  const char *nl = strchr(tx, '\n');
  const char *hdr_end = nl ? nl : (tx + strlen(tx));
  const char *tab = (const char *)memchr(tx, '\t', (size_t)(hdr_end - tx));
  if (!tab) {
    kuaw_ext_err(res, call->host, "Keychain 参数缺少 service\\taccount");
    return false;
  }
  size_t sl = (size_t)(tab - tx);
  size_t al = (size_t)(hdr_end - (tab + 1));
  if (!sl || sl >= 192 || !al || al >= 192) {
    kuaw_ext_err(res, call->host, "Keychain service 或 account 长度不合法");
    return false;
  }
  memcpy(svc, tx, sl);
  svc[sl] = 0;
  memcpy(acct, tab + 1, al);
  acct[al] = 0;
  if (out_val && out_vlen) {
    if (call->input != NULL) {
      *out_val = call->input;
      *out_vlen = call->input_len;
    } else if (nl) {
      *out_val = (const uint8_t *)(nl + 1);
      *out_vlen = call->text_len - (size_t)((nl + 1) - tx);
    } else {
      *out_val = (const uint8_t *)"";
      *out_vlen = 0;
    }
  }
  return true;
}

static const char *resolve_backend_info(const KuawExtHostApi *host, char vault_dir[1024], bool *out_native, bool *out_isolated) {
  bool has_custom = kc_getenv_dir(vault_dir, 1024);
  if (!has_custom) host->data_dir("kuaw-keychain", vault_dir, 1024);
  *out_isolated = has_custom;
#ifdef _WIN32
  bool ok = ensure_win_dpapi();
  *out_native = ok;
  return ok ? "windows-dpapi" : "encrypted-vault";
#elif defined(__APPLE__)
  bool ok = ensure_apple_sec();
  *out_native = ok;
  return has_custom ? "encrypted-vault" : (ok ? "macos-keychain" : "encrypted-vault");
#elif defined(__linux__) && !defined(__ANDROID__)
  bool ok = ensure_linux_libsecret();
  *out_native = ok;
  return has_custom ? "encrypted-vault" : (ok ? "linux-libsecret" : "encrypted-vault");
#else
  *out_native = false;
  return "encrypted-vault";
#endif
}

static void kc_info(KuawExtCall *call, KuawExtResult *res) {
  char vdir[1024];
  bool nat = false, iso = false;
  const char *be = resolve_backend_info(call->host, vdir, &nat, &iso);
  char out[256];
  int n = snprintf(out, sizeof out, "{\"backend\":\"%s\",\"nativeAvailable\":%s,\"isolated\":%s}",
                   be, nat ? "true" : "false", iso ? "true" : "false");
  kuaw_ext_ok_text(res, call->host, out, n > 0 ? (size_t)n : 0u);
}

static void kc_set(KuawExtCall *call, KuawExtResult *res) {
  char svc[192], acct[192], vdir[1024];
  const uint8_t *secret = NULL;
  size_t slen = 0;
  if (!parse_svc_acct(call, svc, acct, &secret, &slen, res)) return;
  bool nat = false, iso = false;
  const char *be = resolve_backend_info(call->host, vdir, &nat, &iso);

#ifdef _WIN32
  if (nat) {
    if (!win_dpapi_set(vdir, svc, acct, secret, slen)) {
      kuaw_ext_err(res, call->host, "Windows DPAPI 加密写入凭据失败");
      return;
    }
    kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true,\"backend\":\"windows-dpapi\"}");
    return;
  }
#elif defined(__APPLE__)
  if (!iso && nat) {
    KcCFTypeRef cs = NULL, ca = NULL;
    void *q = apple_base_query(svc, acct, &cs, &ca);
    KcCFTypeRef cdata = g_sec.data_create(NULL, secret ? secret : (const uint8_t *)"", (KcCFIndex)slen);
    void *upd = g_sec.dict_create(NULL, 0, g_sec.key_cbs, g_sec.val_cbs);
    g_sec.dict_set(upd, g_sec.k_vdata, cdata);
    KcOSStatus st = g_sec.sec_update(q, upd);
    if (st == -25300 /* errSecItemNotFound */) {
      g_sec.dict_set(q, g_sec.k_vdata, cdata);
      st = g_sec.sec_add(q, NULL);
    }
    g_sec.cf_release(upd);
    if (cdata) g_sec.cf_release(cdata);
    g_sec.cf_release(q);
    if (cs) g_sec.cf_release(cs);
    if (ca) g_sec.cf_release(ca);
    if (st == 0) {
      kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true,\"backend\":\"macos-keychain\"}");
      return;
    }
    if (st != -25308 /* errSecInteractionNotAllowed 无头锁屏回退 */) {
      char msg[128];
      snprintf(msg, sizeof msg, "macOS Keychain 写入失败 (OSStatus %d)", (int)st);
      kuaw_ext_err(res, call->host, msg);
      return;
    }
    be = "encrypted-vault";
  }
#elif defined(__linux__) && !defined(__ANDROID__)
  if (!iso && nat && !memchr(secret, 0, slen)) {
    char *zsec = (char *)malloc(slen + 1u);
    if (zsec) {
      if (slen) memcpy(zsec, secret, slen);
      zsec[slen] = 0;
      KcGError *err = NULL;
      int ok = g_lsec.store_sync(&KUAW_LIBSECRET_SCHEMA, NULL, "kuaw credential", zsec, NULL, &err,
                                 "service", svc, "account", acct, NULL);
      memset(zsec, 0, slen);
      free(zsec);
      if (ok && !err) {
        kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true,\"backend\":\"linux-libsecret\"}");
        return;
      }
      if (err && g_lsec.err_free) g_lsec.err_free(err);
    }
    be = "encrypted-vault";
  }
#endif

  if (!vault_set(vdir, svc, acct, secret, slen)) {
    kuaw_ext_err(res, call->host, "加密凭据保险库写入失败");
    return;
  }
  char out[128];
  int n = snprintf(out, sizeof out, "{\"ok\":true,\"backend\":\"%s\"}", be);
  kuaw_ext_ok_text(res, call->host, out, n > 0 ? (size_t)n : 0u);
}

static int kc_fetch_raw(KuawExtCall *call, const char *svc, const char *acct, uint8_t **out_buf, size_t *out_len) {
  char vdir[1024];
  bool nat = false, iso = false;
  resolve_backend_info(call->host, vdir, &nat, &iso);

#ifdef _WIN32
  if (nat) return win_dpapi_get(vdir, svc, acct, call->host, out_buf, out_len);
#elif defined(__APPLE__)
  if (!iso && nat) {
    KcCFTypeRef cs = NULL, ca = NULL, out_cf = NULL;
    void *q = apple_base_query(svc, acct, &cs, &ca);
    g_sec.dict_set(q, g_sec.k_rdata, g_sec.k_true);
    g_sec.dict_set(q, g_sec.k_mlim, g_sec.k_mlim1);
    KcOSStatus st = g_sec.sec_copy(q, &out_cf);
    g_sec.cf_release(q);
    if (cs) g_sec.cf_release(cs);
    if (ca) g_sec.cf_release(ca);
    if (st == 0 && out_cf) {
      size_t dl = (size_t)g_sec.data_len(out_cf);
      const uint8_t *dp = g_sec.data_ptr(out_cf);
      uint8_t *cp = (uint8_t *)call->host->alloc(dl + 1u);
      if (cp && dl && dp) memcpy(cp, dp, dl);
      if (cp) cp[dl] = 0;
      g_sec.cf_release(out_cf);
      if (!cp) return -1;
      *out_buf = cp;
      *out_len = dl;
      return 1;
    }
    if (st == -25300) return 0;
    if (st != -25308) return -1;
  }
#elif defined(__linux__) && !defined(__ANDROID__)
  if (!iso && nat) {
    KcGError *err = NULL;
    char *pw = g_lsec.lookup_sync(&KUAW_LIBSECRET_SCHEMA, NULL, &err, "service", svc, "account", acct, NULL);
    if (err) {
      if (g_lsec.err_free) g_lsec.err_free(err);
    } else if (pw) {
      size_t dl = strlen(pw);
      uint8_t *cp = (uint8_t *)call->host->alloc(dl + 1u);
      if (cp) { memcpy(cp, pw, dl); cp[dl] = 0; }
      g_lsec.pw_free(pw);
      if (!cp) return -1;
      *out_buf = cp;
      *out_len = dl;
      return 1;
    } else {
      return 0;
    }
  }
#endif
  return vault_get(vdir, svc, acct, call->host, out_buf, out_len);
}

static void kc_get_bytes(KuawExtCall *call, KuawExtResult *res) {
  char svc[192], acct[192];
  if (!parse_svc_acct(call, svc, acct, NULL, NULL, res)) return;
  uint8_t *buf = NULL;
  size_t len = 0;
  int rc = kc_fetch_raw(call, svc, acct, &buf, &len);
  if (rc < 0) {
    kuaw_ext_err(res, call->host, "凭据解密或完整性认证校验失败（密文可能被篡改）");
    return;
  }
  if (rc == 0) {
    kuaw_ext_ok_cstr(res, call->host, "0");
    return;
  }
  kuaw_ext_ok_cstr(res, call->host, "1");
  kuaw_ext_ok_buffer(res, buf, len, kuaw_ext_std_free, (void *)call->host);
}

static void kc_get_text(KuawExtCall *call, KuawExtResult *res) {
  char svc[192], acct[192];
  if (!parse_svc_acct(call, svc, acct, NULL, NULL, res)) return;
  uint8_t *buf = NULL;
  size_t len = 0;
  int rc = kc_fetch_raw(call, svc, acct, &buf, &len);
  if (rc < 0) {
    kuaw_ext_err(res, call->host, "凭据解密或完整性认证校验失败（密文可能被篡改）");
    return;
  }
  if (rc == 0) {
    kuaw_ext_ok_cstr(res, call->host, "0");
    return;
  }
  size_t total = 2u + len;
  char *out = (char *)call->host->alloc(total + 1u);
  if (!out) {
    call->host->free_mem(buf);
    kuaw_ext_err(res, call->host, "内存不足");
    return;
  }
  out[0] = '1';
  out[1] = '\n';
  if (len) memcpy(out + 2, buf, len);
  out[total] = 0;
  memset(buf, 0, len);
  call->host->free_mem(buf);
  res->ok = true;
  res->text = out;
  res->text_len = total;
  res->text_free = kuaw_ext_std_free;
  res->text_opaque = (void *)call->host;
}

static void kc_has(KuawExtCall *call, KuawExtResult *res) {
  char svc[192], acct[192];
  if (!parse_svc_acct(call, svc, acct, NULL, NULL, res)) return;
  uint8_t *buf = NULL;
  size_t len = 0;
  int rc = kc_fetch_raw(call, svc, acct, &buf, &len);
  if (buf) {
    memset(buf, 0, len);
    call->host->free_mem(buf);
  }
  if (rc < 0) {
    kuaw_ext_err(res, call->host, "凭据校验失败");
    return;
  }
  kuaw_ext_ok_cstr(res, call->host, rc > 0 ? "1" : "0");
}

static void kc_delete(KuawExtCall *call, KuawExtResult *res) {
  char svc[192], acct[192], vdir[1024];
  if (!parse_svc_acct(call, svc, acct, NULL, NULL, res)) return;
  bool nat = false, iso = false;
  resolve_backend_info(call->host, vdir, &nat, &iso);

#ifdef _WIN32
  if (nat) {
    kuaw_ext_ok_cstr(res, call->host, win_dpapi_del(vdir, svc, acct) ? "1" : "0");
    return;
  }
#elif defined(__APPLE__)
  if (!iso && nat) {
    KcCFTypeRef cs = NULL, ca = NULL;
    void *q = apple_base_query(svc, acct, &cs, &ca);
    KcOSStatus st = g_sec.sec_delete(q);
    g_sec.cf_release(q);
    if (cs) g_sec.cf_release(cs);
    if (ca) g_sec.cf_release(ca);
    if (st == 0 || st == -25300) {
      kuaw_ext_ok_cstr(res, call->host, st == 0 ? "1" : "0");
      return;
    }
  }
#elif defined(__linux__) && !defined(__ANDROID__)
  if (!iso && nat) {
    KcGError *err = NULL;
    int ok = g_lsec.clear_sync(&KUAW_LIBSECRET_SCHEMA, NULL, &err, "service", svc, "account", acct, NULL);
    if (!err) {
      kuaw_ext_ok_cstr(res, call->host, ok ? "1" : "0");
      return;
    }
    if (g_lsec.err_free) g_lsec.err_free(err);
  }
#endif

  kuaw_ext_ok_cstr(res, call->host, vault_del(vdir, svc, acct) ? "1" : "0");
}

static const KuawExtMethod KEYCHAIN_METHODS[] = {
  {"info", kc_info, KUAW_EXT_SYNC},
  {"set", kc_set, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"get", kc_get_text, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"getBytes", kc_get_bytes, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"has", kc_has, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"delete", kc_delete, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
};

static const KuawExtensionV1 KEYCHAIN_EXT = {
  KUAW_EXT_ABI_V1,
  "keychain",
  "1.0.0",
  NULL,
  NULL,
  KEYCHAIN_METHODS,
  sizeof KEYCHAIN_METHODS / sizeof *KEYCHAIN_METHODS,
};

const KuawExtensionV1 *kuaw_ext_keychain(void) { return &KEYCHAIN_EXT; }
