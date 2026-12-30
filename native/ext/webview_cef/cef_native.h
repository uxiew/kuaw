// 平台相关的零碎：macOS 的 NSApplication 协议补丁、可选的原生子视图模式（KUAW_CEF_WINDOWED=1）、独占的资料目录。
#pragma once
#include "cef_common.h"
#include "../webview_sidecar/sidecar_kit.h"
#include "../webview_sidecar/sidecar_timer.h"

#if defined(__APPLE__)
#include <objc/message.h>
#include <objc/runtime.h>
typedef struct { double x, y, w, h; } NatRect; // 和 CGRect 布局一致
#define OBJ(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)
static id nat_cls(const char *n) { return (id)objc_getClass(n); }

// Chromium 每转一圈消息循环都会问 [NSApp isHandlingSendEvent]。NSApp 没有这个方法就直接抛异常退出，
// 而我们不能要求宿主换掉 NSApplication 的类，所以在运行时补上
static BOOL nat_no(id self, SEL cmd) { (void)self; (void)cmd; return NO; }
static void nat_set(id self, SEL cmd, BOOL v) { (void)self; (void)cmd; (void)v; }
static void nat_prepare_app(void) {
  id app = OBJ(id)(nat_cls("NSApplication"), sel_registerName("sharedApplication"));
  Class c = app ? object_getClass(app) : NULL;
  if (!c) return;
  class_addMethod(c, sel_registerName("isHandlingSendEvent"), (IMP)(void *)nat_no, "c@:");
  class_addMethod(c, sel_registerName("setHandlingSendEvent:"), (IMP)(void *)nat_set, "v@:c");
  static const char *const P[] = {"CrAppProtocol", "CrAppControlProtocol", "CefAppProtocol"};
  for (int i = 0; i < 3; i++) {
    Protocol *p = objc_getProtocol(P[i]);
    if (p) class_addProtocol(c, p);
  }
}

static bool nat_windowed_ok(void) { return true; }
static BOOL nat_yes(id self, SEL cmd) { (void)self; (void)cmd; return YES; }
static void *nat_parent_new(void *root, float w, float h) {
  Class c = objc_getClass("KuawCefClipView");
  if (!c) {
    c = objc_allocateClassPair(objc_getClass("NSView"), "KuawCefClipView", 0);
    if (!c) return NULL;
    class_addMethod(c, sel_registerName("isFlipped"), (IMP)(void *)nat_yes, "c@:"); // 和宿主画布一样，原点在左上角
    objc_registerClassPair(c);
  }
  id v = OBJ(id, NatRect)(OBJ(id)((id)c, sel_registerName("alloc")), sel_registerName("initWithFrame:"), (NatRect){0, 0, w, h});
  OBJ(void, BOOL)(v, sel_registerName("setWantsLayer:"), YES);
  id layer = OBJ(id)(v, sel_registerName("layer"));
  OBJ(void, BOOL)(layer, sel_registerName("setMasksToBounds:"), YES);
  OBJ(void, BOOL)(v, sel_registerName("setHidden:"), YES);
  OBJ(void, id)((id)root, sel_registerName("addSubview:"), v);
  return (void *)v;
}
static void nat_place(void *root, void *parent, void *child, const KuawWvGeom *g, float scale) {
  (void)scale;
  if (OBJ(id)((id)parent, sel_registerName("superview")) != (id)root) OBJ(void, id)((id)root, sel_registerName("addSubview:"), (id)parent); // 面板搬到别的窗口了
  OBJ(void, BOOL)((id)parent, sel_registerName("setHidden:"), !g->visible);
  if (!g->visible) return;
  OBJ(void, NatRect)((id)parent, sel_registerName("setFrame:"), (NatRect){g->inter[0], g->inter[1], g->inter[2], g->inter[3]});
  if (child) OBJ(void, NatRect)((id)child, sel_registerName("setFrame:"), (NatRect){g->box[0] - g->inter[0], g->box[1] - g->inter[1], g->box[2], g->box[3]});
}
static void nat_child_drop(void *child) {
  if (child) OBJ(void)((id)child, sel_registerName("removeFromSuperview"));
}
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);
// 应用退出阶段没有事件循环替我们清 autorelease 池。拆视图和转消息循环都要自己包一层，否则视图永远不析构，网页永远关不完
static void *nat_pool(void) { return objc_autoreleasePoolPush(); }
static void nat_unpool(void *p) { objc_autoreleasePoolPop(p); }
// cef_shutdown 会等它的子进程退干净。刚启动完就退出时子进程还没起来完，要等上几秒，期间窗口会僵在屏幕上，所以先藏起来
static void nat_hide_windows(void) {
  id app = OBJ(id)(nat_cls("NSApplication"), sel_registerName("sharedApplication")), all = OBJ(id)(app, sel_registerName("windows"));
  for (unsigned long i = 0, n = OBJ(unsigned long)(all, sel_registerName("count")); i < n; i++) {
    id w = OBJ(id, unsigned long)(all, sel_registerName("objectAtIndex:"), i);
    OBJ(void, id)(w, sel_registerName("orderOut:"), nil);
  }
}
static void nat_parent_free(void *parent) {
  if (!parent) return;
  OBJ(void)((id)parent, sel_registerName("removeFromSuperview"));
  OBJ(void)((id)parent, sel_registerName("release"));
}
#elif defined(_WIN32)
static void nat_prepare_app(void) {}
static void nat_hide_windows(void) {} // 走到收尾时窗口已经关了
static bool nat_windowed_ok(void) { return true; }
static void *nat_parent_new(void *root, float w, float h) {
  static ATOM atom;
  HINSTANCE self = NULL;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void *)&atom, &self);
  if (!atom) {
    WNDCLASSEXW wc = {.cbSize = sizeof wc, .lpfnWndProc = DefWindowProcW, .hInstance = self, .lpszClassName = L"KuawCefClip"};
    atom = RegisterClassExW(&wc);
  }
  return CreateWindowExW(0, L"KuawCefClip", L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, (int)w, (int)h, (HWND)root, NULL, self, NULL);
}
static void nat_place(void *root, void *parent, void *child, const KuawWvGeom *g, float s) {
  HWND p = (HWND)parent;
  if (GetParent(p) != (HWND)root) SetParent(p, (HWND)root);
  if (!g->visible) {
    ShowWindow(p, SW_HIDE);
    return;
  }
#define PX(v) ((int)floorf((v) * s + .5f))
  SetWindowPos(p, HWND_TOP, PX(g->inter[0]), PX(g->inter[1]), PX(g->inter[2]), PX(g->inter[3]), SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (child) SetWindowPos((HWND)child, NULL, PX(g->box[0] - g->inter[0]), PX(g->box[1] - g->inter[1]), PX(g->box[2]), PX(g->box[3]), SWP_NOACTIVATE | SWP_NOZORDER);
#undef PX
}
static void nat_child_drop(void *child) { (void)child; } // 父窗口一销毁，子窗口跟着没
static void *nat_pool(void) { return NULL; }
static void nat_unpool(void *p) { (void)p; }
static void nat_parent_free(void *parent) {
  if (parent) DestroyWindow((HWND)parent);
}
#else
// GTK4 没有“嵌一个外来窗口”的办法，Wayland 协议本身也不允许。Linux 上只有离屏模式
static void nat_prepare_app(void) {}
static void nat_hide_windows(void) {}
static bool nat_windowed_ok(void) { return false; }
static void *nat_parent_new(void *root, float w, float h) { (void)root; (void)w; (void)h; return NULL; }
static void nat_place(void *root, void *parent, void *child, const KuawWvGeom *g, float scale) { (void)root; (void)parent; (void)child; (void)g; (void)scale; }
static void nat_child_drop(void *child) { (void)child; }
static void *nat_pool(void) { return NULL; }
static void nat_unpool(void *p) { (void)p; }
static void nat_parent_free(void *parent) { (void)parent; }
#endif

static void nat_work(void) {
  void *pool = nat_pool();
  C.do_message_loop_work();
  nat_unpool(pool);
}
// ---------- 资料目录 ----------
// Chromium 不允许两个进程共用一个资料目录：第二个会初始化失败。所以先抢锁，抢不到（应用开了第二份）或者要求不留痕时用一次性的临时目录
static struct {
  char root[900];
  bool temp;
#ifdef _WIN32
  HANDLE lock;
#else
  int lock;
#endif
} g_prof;

#ifdef _WIN32
static void prof_mkdirs(const char *path) {
  wchar_t w[1024];
  if (!kcef_wide(path, w, 1024)) return;
  for (wchar_t *p = w + 3; *p; p++)
    if (*p == L'/' || *p == L'\\') {
      *p = 0;
      CreateDirectoryW(w, NULL);
      *p = L'\\';
    }
  CreateDirectoryW(w, NULL);
}
static void prof_rm(const wchar_t *dir) {
  wchar_t p[1200];
  if (_snwprintf(p, 1200, L"%ls\\*", dir) < 0) return;
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW(p, &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
      if (_snwprintf(p, 1200, L"%ls\\%ls", dir, fd.cFileName) < 0) continue;
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue; // 不跟着链接走出去
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) prof_rm(p);
      else DeleteFileW(p);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  RemoveDirectoryW(dir);
}
static bool prof_try_lock(const char *file) {
  wchar_t w[1024];
  g_prof.lock = kcef_wide(file, w, 1024) ? CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL) : INVALID_HANDLE_VALUE;
  return g_prof.lock != INVALID_HANDLE_VALUE;
}
static bool prof_temp(void) {
  wchar_t t[600];
  char u[800];
  DWORD n = GetTempPathW(600, t);
  if (!n || n >= 600 || !WideCharToMultiByte(CP_UTF8, 0, t, -1, u, sizeof u, NULL, NULL)) return false;
  snprintf(g_prof.root, sizeof g_prof.root, "%skuaw-cef-%lu-%llu", u, (unsigned long)GetCurrentProcessId(), (unsigned long long)g_host->now_ns());
  wchar_t w[1024];
  return kcef_wide(g_prof.root, w, 1024) && CreateDirectoryW(w, NULL); // 已经存在就算失败，不用别人的目录
}
static void prof_close(void) {
  if (g_prof.temp) {
    wchar_t w[1024];
    if (kcef_wide(g_prof.root, w, 1024)) prof_rm(w);
  } else if (g_prof.root[0]) CloseHandle(g_prof.lock);
  memset(&g_prof, 0, sizeof g_prof);
}
#else
#include <fcntl.h>
#include <ftw.h>
#include <sys/file.h>
static void prof_mkdirs(const char *path) {
  char p[1024];
  snprintf(p, sizeof p, "%s", path);
  for (char *q = p + 1; *q; q++)
    if (*q == '/') {
      *q = 0;
      mkdir(p, 0700);
      *q = '/';
    }
  mkdir(p, 0700);
}
static int prof_rm1(const char *p, const struct stat *st, int kind, struct FTW *f) {
  (void)st; (void)kind; (void)f;
  remove(p); // 删不掉的跳过，系统会定期清临时目录
  return 0;
}
static bool prof_try_lock(const char *file) {
  g_prof.lock = open(file, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  if (g_prof.lock >= 0 && flock(g_prof.lock, LOCK_EX | LOCK_NB) == 0) return true;
  if (g_prof.lock >= 0) close(g_prof.lock);
  return false;
}
static bool prof_temp(void) {
  const char *t = getenv("TMPDIR");
  snprintf(g_prof.root, sizeof g_prof.root, "%s/kuaw-cef-XXXXXX", t && t[0] == '/' ? t : "/tmp");
  return mkdtemp(g_prof.root) != NULL;
}
static void prof_close(void) {
  if (g_prof.temp) nftw(g_prof.root, prof_rm1, 16, FTW_DEPTH | FTW_PHYS); // 只删自己用 mkdtemp 建的；FTW_PHYS：不跟着链接走出去
  else if (g_prof.root[0]) close(g_prof.lock);
  memset(&g_prof, 0, sizeof g_prof);
}
#endif
static bool prof_real(void) { // Chromium 按解析过符号链接的路径比较，macOS 的 /tmp 是链接，不解析的话它认为 cache_path 不在 root 里，退回内存
#ifndef _WIN32
  char real[PATH_MAX];
  if (realpath(g_prof.root, real) && strlen(real) < sizeof g_prof.root) snprintf(g_prof.root, sizeof g_prof.root, "%s", real);
#endif
  return true;
}
static bool prof_open(const char *app) {
  const char *ep = getenv("KUAW_WEBVIEW_EPHEMERAL");
  if (!(ep && ep[0] == '1')) {
    char base[700], file[940];
    if (g_host->data_dir(app, base, sizeof base) > 0 && kcef_abs(base)) {
      snprintf(g_prof.root, sizeof g_prof.root, "%s/cef", base);
      prof_mkdirs(g_prof.root);
      snprintf(file, sizeof file, "%s/kuaw.lock", g_prof.root);
      if (prof_try_lock(file)) return prof_real();
    }
  }
  g_prof.temp = true;
  if (prof_temp()) return prof_real();
  memset(&g_prof, 0, sizeof g_prof);
  return false;
}
