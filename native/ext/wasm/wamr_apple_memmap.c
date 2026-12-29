// Apple (macOS + iOS) WAMR 内存映射适配层：
// 1. macOS 端仅在真正映射可执行代码段（MMAP_PROT_EXEC，即加载 .aot 原生模块）时附加 MAP_JIT，
//    普通 Wasm 线性内存只走常规 RW 匿名映射，确保公证开启 Hardened Runtime（无 JIT 特权）时 .wasm 仍 100% 正常运行；
// 2. iOS 端（TARGET_OS_IPHONE）彻底剔除 MAP_JIT、PROT_EXEC 与 sys_icache_invalidate，保证二进制 0 动态代码生成符号（符合 App Store 2.5.2）。
#if defined(__APPLE__)
#include "platform_api_vmcore.h"
#include <TargetConditionals.h>
#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>
#if !TARGET_OS_IPHONE
#include <libkern/OSCacheControl.h>
#endif

void *os_mmap(void *hint, size_t size, int prot, int flags, os_file_handle file) {
  if (!size) return NULL;
  size_t page = (size_t)getpagesize();
  size_t req = (size + page - 1) & ~(page - 1);
  if (req < size) return NULL;

  int map_prot = PROT_NONE;
  if (prot & MMAP_PROT_READ) map_prot |= PROT_READ;
  if (prot & MMAP_PROT_WRITE) map_prot |= PROT_WRITE;

  int map_flags = MAP_ANONYMOUS | MAP_PRIVATE;
  if (flags & MMAP_MAP_FIXED) map_flags |= MAP_FIXED;

#if TARGET_OS_IPHONE
  if (prot & MMAP_PROT_EXEC) return NULL;
#else
  if (prot & MMAP_PROT_EXEC) {
    map_prot |= PROT_EXEC;
#if defined(__arm64__) || defined(__aarch64__)
    map_flags |= MAP_JIT;
#endif
  }
#endif

  void *addr = MAP_FAILED;
  for (int i = 0; i < 5; i++) {
    addr = mmap(hint, req, map_prot, map_flags, file, 0);
    if (addr != MAP_FAILED) break;
    if (errno != EINTR && errno != EAGAIN && errno != ENOMEM) break;
  }
  return addr == MAP_FAILED ? NULL : addr;
}

void os_munmap(void *addr, size_t size) {
  if (!addr || !size) return;
  size_t page = (size_t)getpagesize();
  size_t req = (size + page - 1) & ~(page - 1);
  (void)munmap(addr, req);
}

int os_mprotect(void *addr, size_t size, int prot) {
  if (!addr || !size) return 0;
  size_t page = (size_t)getpagesize();
  size_t req = (size + page - 1) & ~(page - 1);
  int map_prot = PROT_NONE;
  if (prot & MMAP_PROT_READ) map_prot |= PROT_READ;
  if (prot & MMAP_PROT_WRITE) map_prot |= PROT_WRITE;
#if TARGET_OS_IPHONE
  if (prot & MMAP_PROT_EXEC) return -1;
#else
  if (prot & MMAP_PROT_EXEC) map_prot |= PROT_EXEC;
#endif
  return mprotect(addr, req, map_prot);
}

void os_dcache_flush(void) {}

void os_icache_flush(void *start, size_t len) {
#if !TARGET_OS_IPHONE
  if (start && len) sys_icache_invalidate(start, len);
#else
  (void)start;
  (void)len;
#endif
}
#endif
