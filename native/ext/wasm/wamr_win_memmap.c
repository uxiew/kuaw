// Windows WAMR 内存映射与无 Winsock 桩适配层：
// 1. 修复上游 win_memmap.c 向 VirtualProtect 第四参数传 NULL 导致 Win32 返回 ERROR_INVALID_PARAMETER 的问题；
// 2. 在未启用 WASI Socket 时提供零开销 init_winsock / deinit_winsock 空桩，避免 PE 可执行文件额外引入 ws2_32.dll。
#ifdef _WIN32
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-pragmas"
#endif
#include "platform_api_vmcore.h"
#ifdef __clang__
#pragma clang diagnostic pop
#endif

int init_winsock(void) { return 0; }
void deinit_winsock(void) {}

static DWORD win_prot_flags(int prot) {
  if (prot & MMAP_PROT_EXEC) {
    return (prot & MMAP_PROT_WRITE) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
  }
  if (prot & MMAP_PROT_WRITE) return PAGE_READWRITE;
  if (prot & MMAP_PROT_READ) return PAGE_READONLY;
  return PAGE_NOACCESS;
}

void *os_mmap(void *hint, size_t size, int prot, int flags, os_file_handle file) {
  (void)flags;
  (void)file;
  if (!size) return NULL;
  size_t page = os_getpagesize();
  size_t req = (size + page - 1) & ~(page - 1);
  if (req < size) return NULL;
  DWORD protect = win_prot_flags(prot);
  DWORD alloc_type = MEM_RESERVE | (protect != PAGE_NOACCESS ? MEM_COMMIT : 0);
  return VirtualAlloc((LPVOID)hint, req, alloc_type, protect);
}

void os_munmap(void *addr, size_t size) {
  (void)size;
  if (!addr) return;
  (void)VirtualFree(addr, 0, MEM_RELEASE);
}

void *os_mem_commit(void *addr, size_t size, int flags) {
  if (!addr || !size) return NULL;
  size_t page = os_getpagesize();
  size_t req = (size + page - 1) & ~(page - 1);
  return VirtualAlloc((LPVOID)addr, req, MEM_COMMIT, win_prot_flags(flags));
}

void os_mem_decommit(void *addr, size_t size) {
  if (!addr || !size) return;
  size_t page = os_getpagesize();
  size_t req = (size + page - 1) & ~(page - 1);
  (void)VirtualFree((LPVOID)addr, req, MEM_DECOMMIT);
}

int os_mprotect(void *addr, size_t size, int prot) {
  if (!addr || !size) return 0;
  size_t page = os_getpagesize();
  size_t req = (size + page - 1) & ~(page - 1);
  DWORD old_prot = 0;
  return VirtualProtect((LPVOID)addr, req, win_prot_flags(prot), &old_prot) ? 0 : -1;
}
#endif
