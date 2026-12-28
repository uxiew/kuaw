// Windows 系统原生 Edge WebView2 后端：
// 纯运行时 LoadLibraryW 动态绑定 WebView2Loader.dll 或系统内置 Evergreen EBWebView 运行时 COM 虚表（0 非系统 PE 导入）；
// 以独立 DPI 缩放子窗口承载控制器，配合 SetWindowRgn 实现滚动视口局部裁剪与模态自动显隐。
#pragma once
#include "webview_internal.h"

#if defined(_WIN32)
typedef struct { __int64 value; } Wv2Token;
typedef HRESULT (STDAPICALLTYPE *FnCreateWv2Loader)(PCWSTR browserDir, PCWSTR dataDir, void *opts, void *handler);
typedef HRESULT (STDAPICALLTYPE *FnCreateWv2Internal)(int checkRunning, int runtimeType, PCWSTR dataDir, void *opts, void *handler);

typedef struct {
  bool tried, ok;
  HMODULE u32, gdi, adv, ole, wv2_mod;
  FnCreateWv2Loader create_loader;
  FnCreateWv2Internal create_internal;
  ATOM host_atom;
  HWND (WINAPI *CreateWindowExW_fn)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
  BOOL (WINAPI *DestroyWindow_fn)(HWND);
  BOOL (WINAPI *SetWindowPos_fn)(HWND, HWND, int, int, int, int, UINT);
  BOOL (WINAPI *ShowWindow_fn)(HWND, int);
  BOOL (WINAPI *IsWindowVisible_fn)(HWND);
  HWND (WINAPI *GetParent_fn)(HWND);
  HWND (WINAPI *SetParent_fn)(HWND, HWND);
  BOOL (WINAPI *GetClientRect_fn)(HWND, LPRECT);
  int (WINAPI *SetWindowRgn_fn)(HWND, HRGN, BOOL);
  ATOM (WINAPI *RegisterClassExW_fn)(const WNDCLASSEXW *);
  LRESULT (WINAPI *DefWindowProcW_fn)(HWND, UINT, WPARAM, LPARAM);
  HRGN (WINAPI *CreateRectRgn_fn)(int, int, int, int);
  void (WINAPI *CoTaskMemFree_fn)(LPVOID);
  LSTATUS (WINAPI *RegOpenKeyExW_fn)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
  LSTATUS (WINAPI *RegQueryValueExW_fn)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
  LSTATUS (WINAPI *RegCloseKey_fn)(HKEY);
} WinWv2Api;

static WinWv2Api g_w2;

static wchar_t *w2_wide(const char *u8) {
  const char *s = u8 ? u8 : "";
  int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
  if (n <= 0) n = 1;
  wchar_t *w = (wchar_t *)calloc((size_t)n, sizeof(wchar_t));
  if (w && n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
  return w;
}

static char *w2_utf8(const wchar_t *ws) {
  if (!ws) return wv_dup("");
  int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, NULL, 0, NULL, NULL);
  if (n <= 0) return wv_dup("");
  char *s = (char *)calloc((size_t)n, 1);
  if (s) WideCharToMultiByte(CP_UTF8, 0, ws, -1, s, n, NULL, NULL);
  return s;
}

static LRESULT CALLBACK w2_host_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  return g_w2.DefWindowProcW_fn ? g_w2.DefWindowProcW_fn(h, m, w, l) : 0;
}

static bool w2_try_load_ebwebview_from_reg(HKEY root, const wchar_t *subkey) {
  if (!g_w2.RegOpenKeyExW_fn || !g_w2.RegQueryValueExW_fn || !g_w2.RegCloseKey_fn) return false;
  HKEY hk = NULL;
  if (g_w2.RegOpenKeyExW_fn(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS || !hk) return false;
  wchar_t loc[MAX_PATH] = {0}, pv[128] = {0};
  DWORD loc_sz = sizeof loc, pv_sz = sizeof pv, t1 = 0, t2 = 0;
  bool ok = g_w2.RegQueryValueExW_fn(hk, L"location", NULL, &t1, (LPBYTE)loc, &loc_sz) == ERROR_SUCCESS &&
            g_w2.RegQueryValueExW_fn(hk, L"pv", NULL, &t2, (LPBYTE)pv, &pv_sz) == ERROR_SUCCESS &&
            loc[0] && pv[0] && wcscmp(pv, L"0.0.0.0") != 0;
  g_w2.RegCloseKey_fn(hk);
  if (!ok) return false;
  wchar_t dll[MAX_PATH * 2];
  _snwprintf(dll, MAX_PATH * 2 - 1, L"%ls\\%ls\\EBWebView\\x64\\EmbeddedBrowserWebView.dll", loc, pv);
  dll[MAX_PATH * 2 - 1] = 0;
  HMODULE m = LoadLibraryExW(dll, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!m) return false;
  FnCreateWv2Internal fn = (FnCreateWv2Internal)(void *)GetProcAddress(m, "CreateWebViewEnvironmentWithOptionsInternal");
  if (!fn) {
    FreeLibrary(m);
    return false;
  }
  g_w2.wv2_mod = m;
  g_w2.create_internal = fn;
  return true;
}

static bool w2_try_scan_program_files(void) {
  wchar_t base[MAX_PATH] = {0};
  DWORD n = GetEnvironmentVariableW(L"ProgramFiles(x86)", base, MAX_PATH);
  if (!n || n >= MAX_PATH) n = GetEnvironmentVariableW(L"ProgramFiles", base, MAX_PATH);
  if (!n || n >= MAX_PATH) return false;
  const wchar_t *dirs[2] = {L"Microsoft\\EdgeWebView\\Application", L"Microsoft\\EdgeCore"};
  for (int d = 0; d < 2; d++) {
    wchar_t pat[MAX_PATH * 2];
    _snwprintf(pat, MAX_PATH * 2 - 1, L"%ls\\%ls\\*", base, dirs[d]);
    pat[MAX_PATH * 2 - 1] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pat, &fd);
    if (hf == INVALID_HANDLE_VALUE) continue;
    wchar_t best_ver[128] = {0};
    do {
      if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && iswdigit(fd.cFileName[0])) {
        if (wcscmp(fd.cFileName, best_ver) > 0) {
          wcsncpy(best_ver, fd.cFileName, 127);
          best_ver[127] = 0;
        }
      }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
    if (best_ver[0]) {
      wchar_t dll[MAX_PATH * 2];
      _snwprintf(dll, MAX_PATH * 2 - 1, L"%ls\\%ls\\%ls\\EBWebView\\x64\\EmbeddedBrowserWebView.dll", base, dirs[d], best_ver);
      dll[MAX_PATH * 2 - 1] = 0;
      HMODULE m = LoadLibraryExW(dll, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
      if (m) {
        FnCreateWv2Internal fn = (FnCreateWv2Internal)(void *)GetProcAddress(m, "CreateWebViewEnvironmentWithOptionsInternal");
        if (fn) {
          g_w2.wv2_mod = m;
          g_w2.create_internal = fn;
          return true;
        }
        FreeLibrary(m);
      }
    }
  }
  return false;
}

static bool win_wv2_load(uint32_t platform) {
  (void)platform;
  wv_ensure_lock();
  wv_mu_lock(&g_wv_load_mu);
  if (g_w2.tried) {
    bool ok = g_w2.ok;
    wv_mu_unlock(&g_wv_load_mu);
    return ok;
  }
  g_w2.tried = true;
  g_w2.u32 = LoadLibraryW(L"user32.dll");
  g_w2.gdi = LoadLibraryW(L"gdi32.dll");
  g_w2.adv = LoadLibraryW(L"advapi32.dll");
  g_w2.ole = LoadLibraryW(L"ole32.dll");
  if (!g_w2.u32 || !g_w2.gdi || !g_w2.ole) {
    wv_mu_unlock(&g_wv_load_mu);
    return false;
  }

  g_w2.CreateWindowExW_fn = (HWND (WINAPI *)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID))(void *)GetProcAddress(g_w2.u32, "CreateWindowExW");
  g_w2.DestroyWindow_fn = (BOOL (WINAPI *)(HWND))(void *)GetProcAddress(g_w2.u32, "DestroyWindow");
  g_w2.SetWindowPos_fn = (BOOL (WINAPI *)(HWND, HWND, int, int, int, int, UINT))(void *)GetProcAddress(g_w2.u32, "SetWindowPos");
  g_w2.ShowWindow_fn = (BOOL (WINAPI *)(HWND, int))(void *)GetProcAddress(g_w2.u32, "ShowWindow");
  g_w2.IsWindowVisible_fn = (BOOL (WINAPI *)(HWND))(void *)GetProcAddress(g_w2.u32, "IsWindowVisible");
  g_w2.GetParent_fn = (HWND (WINAPI *)(HWND))(void *)GetProcAddress(g_w2.u32, "GetParent");
  g_w2.SetParent_fn = (HWND (WINAPI *)(HWND, HWND))(void *)GetProcAddress(g_w2.u32, "SetParent");
  g_w2.GetClientRect_fn = (BOOL (WINAPI *)(HWND, LPRECT))(void *)GetProcAddress(g_w2.u32, "GetClientRect");
  g_w2.SetWindowRgn_fn = (int (WINAPI *)(HWND, HRGN, BOOL))(void *)GetProcAddress(g_w2.u32, "SetWindowRgn");
  g_w2.RegisterClassExW_fn = (ATOM (WINAPI *)(const WNDCLASSEXW *))(void *)GetProcAddress(g_w2.u32, "RegisterClassExW");
  g_w2.DefWindowProcW_fn = (LRESULT (WINAPI *)(HWND, UINT, WPARAM, LPARAM))(void *)GetProcAddress(g_w2.u32, "DefWindowProcW");
  g_w2.CreateRectRgn_fn = (HRGN (WINAPI *)(int, int, int, int))(void *)GetProcAddress(g_w2.gdi, "CreateRectRgn");
  g_w2.CoTaskMemFree_fn = (void (WINAPI *)(LPVOID))(void *)GetProcAddress(g_w2.ole, "CoTaskMemFree");
  if (g_w2.adv) {
    g_w2.RegOpenKeyExW_fn = (LSTATUS (WINAPI *)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY))(void *)GetProcAddress(g_w2.adv, "RegOpenKeyExW");
    g_w2.RegQueryValueExW_fn = (LSTATUS (WINAPI *)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD))(void *)GetProcAddress(g_w2.adv, "RegQueryValueExW");
    g_w2.RegCloseKey_fn = (LSTATUS (WINAPI *)(HKEY))(void *)GetProcAddress(g_w2.adv, "RegCloseKey");
  }
  if (!g_w2.CreateWindowExW_fn || !g_w2.DestroyWindow_fn || !g_w2.SetWindowPos_fn || !g_w2.ShowWindow_fn ||
      !g_w2.GetClientRect_fn || !g_w2.SetWindowRgn_fn || !g_w2.RegisterClassExW_fn || !g_w2.DefWindowProcW_fn ||
      !g_w2.CreateRectRgn_fn || !g_w2.CoTaskMemFree_fn) {
    wv_mu_unlock(&g_wv_load_mu);
    return false;
  }

  HMODULE loader = LoadLibraryW(L"WebView2Loader.dll");
  if (loader) {
    g_w2.create_loader = (FnCreateWv2Loader)(void *)GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions");
    if (g_w2.create_loader) g_w2.wv2_mod = loader;
    else FreeLibrary(loader);
  }
  if (!g_w2.wv2_mod) {
    const wchar_t *k1 = L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
    const wchar_t *k2 = L"Software\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
    if (!w2_try_load_ebwebview_from_reg(HKEY_LOCAL_MACHINE, k1) &&
        !w2_try_load_ebwebview_from_reg(HKEY_CURRENT_USER, k2) &&
        !w2_try_load_ebwebview_from_reg(HKEY_LOCAL_MACHINE, k2)) {
      (void)w2_try_scan_program_files();
    }
  }
  g_w2.ok = (g_w2.create_loader != NULL || g_w2.create_internal != NULL);
  wv_mu_unlock(&g_wv_load_mu);
  return g_w2.ok;
}

typedef struct W2ComCb {
  void **vtbl;
  LONG refs;
  uint32_t wv_id;
  WvWaitTask *wait_task;
} W2ComCb;

static HRESULT STDMETHODCALLTYPE w2_cb_qi(void *self, REFIID riid, void **ppv) {
  (void)riid;
  if (!ppv) return E_POINTER;
  *ppv = self;
  InterlockedIncrement(&((W2ComCb *)self)->refs);
  return S_OK;
}
static ULONG STDMETHODCALLTYPE w2_cb_addref(void *self) {
  return (ULONG)InterlockedIncrement(&((W2ComCb *)self)->refs);
}
static ULONG STDMETHODCALLTYPE w2_cb_release(void *self) {
  W2ComCb *c = (W2ComCb *)self;
  LONG r = InterlockedDecrement(&c->refs);
  if (r <= 0) free(c);
  return (ULONG)(r < 0 ? 0 : r);
}

typedef struct {
  void *ctrl;
  void *ctrl3; // 同一个控制器，能管缩放和底色的那套接口。NULL = 运行时太老
  void *wv2;
  float scale; // 网页现在按多大的缩放画
} WinWv2State;

#define W2_CALL0(obj, idx) (((HRESULT (STDMETHODCALLTYPE *)(void *))((*(void ***)(obj))[idx]))(obj))
#define W2_CALL1(obj, idx, t1, a1) (((HRESULT (STDMETHODCALLTYPE *)(void *, t1))((*(void ***)(obj))[idx]))((obj), (a1)))
#define W2_CALL2(obj, idx, t1, a1, t2, a2) (((HRESULT (STDMETHODCALLTYPE *)(void *, t1, t2))((*(void ***)(obj))[idx]))((obj), (a1), (a2)))

static void w2_deliver_queued_on_main(uint32_t wv_id, void *wv2);
static void w2_sync_slot_on_main(uint32_t wv_id);

static HRESULT STDMETHODCALLTYPE w2_noop_doc_script_done(void *self, HRESULT hr, LPCWSTR id) {
  (void)self; (void)hr; (void)id;
  return S_OK;
}
static void *W2_VT_DOC_SCRIPT[4] = {(void *)w2_cb_qi, (void *)w2_cb_addref, (void *)w2_cb_release, (void *)w2_noop_doc_script_done};

static HRESULT STDMETHODCALLTYPE w2_noop_exec_done(void *self, HRESULT hr, LPCWSTR json_res) {
  (void)self; (void)hr; (void)json_res;
  return S_OK;
}
static void *W2_VT_NOOP_EXEC[4] = {(void *)w2_cb_qi, (void *)w2_cb_addref, (void *)w2_cb_release, (void *)w2_noop_exec_done};

static HRESULT STDMETHODCALLTYPE w2_eval_done(void *self, HRESULT hr, LPCWSTR json_res) {
  W2ComCb *cb = (W2ComCb *)self;
  WvWaitTask *t = cb->wait_task;
  cb->wait_task = NULL;
  if (!t) return S_OK;
  if (FAILED(hr)) {
    wv_wait_complete(t, false, "WebView2 ExecuteScript 失败");
    return S_OK;
  }
  char *raw = w2_utf8(json_res);
  char *unwrapped = wv_unwrap_json_str(raw);
  free(raw);
  if (!strncmp(unwrapped, KUAW_WV_ERR_PREFIX, KUAW_WV_ERR_PREFIX_LEN)) {
    wv_wait_complete(t, false, unwrapped + KUAW_WV_ERR_PREFIX_LEN);
  } else {
    wv_wait_complete(t, true, unwrapped[0] ? unwrapped : "null");
  }
  free(unwrapped);
  return S_OK;
}
static void *W2_VT_EVAL[4] = {(void *)w2_cb_qi, (void *)w2_cb_addref, (void *)w2_cb_release, (void *)w2_eval_done};

static HRESULT STDMETHODCALLTYPE w2_on_msg_recv(void *self, void *sender, void *args) {
  (void)sender;
  W2ComCb *cb = (W2ComCb *)self;
  if (!args) return S_OK;
  LPWSTR ws = NULL;
  HRESULT hr = W2_CALL1(args, 5, LPWSTR *, &ws);
  if (FAILED(hr) || !ws) hr = W2_CALL1(args, 4, LPWSTR *, &ws);
  if (SUCCEEDED(hr) && ws) {
    char *u = w2_utf8(ws);
    g_w2.CoTaskMemFree_fn(ws);
    uint32_t node_id = 0;
    wv_mu_lock(&g_wv_mu);
    WvSlot *s = wv_find_locked(cb->wv_id);
    if (s) node_id = s->node_id;
    wv_mu_unlock(&g_wv_mu);
    if (node_id) wv_emit_message(cb->wv_id, node_id, u);
    free(u);
  }
  return S_OK;
}
static void *W2_VT_MSG[4] = {(void *)w2_cb_qi, (void *)w2_cb_addref, (void *)w2_cb_release, (void *)w2_on_msg_recv};

// 内联 HTML 换成 data: 网址再打开。用 NavigateToString 的话网页算在 about:blank 名下，深色系统上 Chromium 会把
// about:blank 的底色染成 #121212，字还是黑的，看不清。对外仍报 about:blank，和 macOS、Linux 一样。
#define W2_HTML_URL "data:text/html;charset=utf-8;by=kuaw;base64,"
static void w2_load_html(void *wv2, const char *html) {
  const char *h = html ? html : "";
  size_t n = strlen(h), head = sizeof W2_HTML_URL - 1, cap = head + (n + 2) / 3 * 4 + 1;
  char *u = cap < 2u * 1024 * 1024 ? (char *)malloc(cap) : NULL; // 网址最长 2 MB，超过的（约 1.5 MB 以上的 HTML）只能走老办法
  if (u) {
    memcpy(u, W2_HTML_URL, head);
    kuaw_base64_encode((const uint8_t *)h, n, u + head);
  }
  wchar_t *w = w2_wide(u ? u : h);
  if (w) W2_CALL1(wv2, u ? 5 : 6, LPCWSTR, w);
  free(w);
  free(u);
}
static char *w2_page_url(const wchar_t *ws) {
  char *u = w2_utf8(ws);
  if (u && u[0] && strncmp(u, W2_HTML_URL, sizeof W2_HTML_URL - 1)) return u;
  free(u);
  return wv_dup("about:blank"); // WebView2 对 data: 网址报的是空串
}

static HRESULT STDMETHODCALLTYPE w2_on_title_changed(void *self, void *sender, void *args) {
  (void)args;
  W2ComCb *cb = (W2ComCb *)self;
  if (!sender) return S_OK;
  LPWSTR wt = NULL, wu = NULL;
  W2_CALL1(sender, 48, LPWSTR *, &wt);
  W2_CALL1(sender, 4, LPWSTR *, &wu);
  char *t = w2_utf8(wt), *u = w2_page_url(wu);
  if (wt) g_w2.CoTaskMemFree_fn(wt);
  if (wu) g_w2.CoTaskMemFree_fn(wu);
  uint32_t node_id = 0;
  bool changed = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(cb->wv_id);
  if (s) {
    node_id = s->node_id;
    changed = (t && t[0]) && (!s->title || strcmp(s->title, t) != 0);
    wv_replace_str(&s->title, t);
  }
  wv_mu_unlock(&g_wv_mu);
  if (node_id && changed) wv_emit_title(cb->wv_id, node_id, t, u);
  free(t);
  free(u);
  return S_OK;
}
static void *W2_VT_TITLE[4] = {(void *)w2_cb_qi, (void *)w2_cb_addref, (void *)w2_cb_release, (void *)w2_on_title_changed};

static HRESULT STDMETHODCALLTYPE w2_on_nav_done(void *self, void *sender, void *args) {
  W2ComCb *cb = (W2ComCb *)self;
  if (!sender) return S_OK;
  BOOL ok = TRUE, back = FALSE, fwd = FALSE;
  int err_code = 0;
  if (args) {
    W2_CALL1(args, 3, BOOL *, &ok);
    W2_CALL1(args, 4, int *, &err_code);
  }
  LPWSTR wu = NULL, wt = NULL;
  W2_CALL1(sender, 4, LPWSTR *, &wu);
  W2_CALL1(sender, 48, LPWSTR *, &wt);
  W2_CALL1(sender, 38, BOOL *, &back);
  W2_CALL1(sender, 39, BOOL *, &fwd);
  char *u = w2_page_url(wu), *t = w2_utf8(wt);
  if (wu) g_w2.CoTaskMemFree_fn(wu);
  if (wt) g_w2.CoTaskMemFree_fn(wt);

  uint32_t node_id = 0;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(cb->wv_id);
  if (s) {
    node_id = s->node_id;
    if (u[0]) wv_replace_str(&s->url, u);
    if (t[0]) wv_replace_str(&s->title, t);
    s->can_back = back != FALSE;
    s->can_fwd = fwd != FALSE;
    s->loaded = ok != FALSE;
    if (ok) s->load_count++;
  }
  wv_mu_unlock(&g_wv_mu);

  if (ok) {
    w2_deliver_queued_on_main(cb->wv_id, sender);
    if (node_id) wv_emit_load(cb->wv_id, node_id, u, t, back != FALSE, fwd != FALSE);
  } else if (err_code != 14 && node_id) {
    char em[96];
    snprintf(em, sizeof em, "WebView2 导航失败 (status=%d)", err_code);
    wv_emit_error(cb->wv_id, node_id, u, em);
  }
  free(u);
  free(t);
  return S_OK;
}
static void *W2_VT_NAV[4] = {(void *)w2_cb_qi, (void *)w2_cb_addref, (void *)w2_cb_release, (void *)w2_on_nav_done};

static W2ComCb *w2_make_cb(void **vtbl, uint32_t wv_id, WvWaitTask *task) {
  W2ComCb *c = (W2ComCb *)calloc(1, sizeof(W2ComCb));
  if (!c) return NULL;
  c->vtbl = vtbl;
  c->refs = 1;
  c->wv_id = wv_id;
  c->wait_task = task;
  return c;
}

static void w2_exec_no_wait_on_main(void *wv2, const char *js) {
  if (!wv2 || !js) return;
  wchar_t *wjs = w2_wide(js);
  W2ComCb *cb = w2_make_cb(W2_VT_NOOP_EXEC, 0, NULL);
  if (wjs && cb) W2_CALL2(wv2, 29, LPCWSTR, wjs, void *, cb);
  if (cb) w2_cb_release(cb);
  free(wjs);
}

static void w2_deliver_queued_on_main(uint32_t wv_id, void *wv2) {
  char *items[KUAW_WV_MSGQ_MAX];
  uint32_t cnt = 0;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s && s->loaded && s->msg_q_count > 0) {
    cnt = s->msg_q_count;
    for (uint32_t i = 0; i < cnt; i++) {
      items[i] = s->msg_q[i];
      s->msg_q[i] = NULL;
    }
    s->msg_q_count = 0;
  }
  wv_mu_unlock(&g_wv_mu);
  for (uint32_t i = 0; i < cnt; i++) {
    char *js = wv_wrap_deliver_js(items[i]);
    if (js) {
      w2_exec_no_wait_on_main(wv2, js);
      free(js);
    }
    free(items[i]);
  }
}

static HRESULT STDMETHODCALLTYPE w2_on_ctrl_created(void *self, HRESULT hr, void *ctrl) {
  W2ComCb *cb = (W2ComCb *)self;
  if (FAILED(hr) || !ctrl) return S_OK;
  static const GUID CTRL3 = {0xf9614724, 0x5d2b, 0x41dc, {0xae, 0xf7, 0x73, 0xd6, 0x2b, 0x51, 0x54, 0x3b}}; // ICoreWebView2Controller3，包含 Controller2 的方法。很老的运行时没有，就维持系统默认
  void *c3 = NULL, *wv2 = NULL;
  if (SUCCEEDED(W2_CALL2(ctrl, 0, const GUID *, &CTRL3, void **, &c3)) && c3) {
    W2_CALL1(c3, 27, UINT32, 0xffffffffu); // 网页没写底色时用白的，和浏览器、macOS 一样。别改成固定浅色配色（put_PreferredColorScheme）：会让所有网站的深色模式失效
    W2_CALL1(c3, 31, BOOL, FALSE);         // 别自己跟着显示器变缩放，由 w2_sync_slot_here 按窗口的来，两边才不会对不上
  }
  if (FAILED(W2_CALL1(ctrl, 25, void **, &wv2)) || !wv2) {
    if (c3) W2_CALL0(c3, 2);
    return S_OK;
  }
  W2_CALL0(ctrl, 1);

  wchar_t *wb = w2_wide(KUAW_BRIDGE_JS_WV2);
  W2ComCb *scb = w2_make_cb(W2_VT_DOC_SCRIPT, cb->wv_id, NULL);
  if (wb && scb) W2_CALL2(wv2, 27, LPCWSTR, wb, void *, scb);
  if (scb) w2_cb_release(scb);
  free(wb);

  Wv2Token tok = {0};
  W2ComCb *mcb = w2_make_cb(W2_VT_MSG, cb->wv_id, NULL);
  W2ComCb *ncb = w2_make_cb(W2_VT_NAV, cb->wv_id, NULL);
  W2ComCb *tcb = w2_make_cb(W2_VT_TITLE, cb->wv_id, NULL);
  if (mcb) { W2_CALL2(wv2, 34, void *, mcb, Wv2Token *, &tok); w2_cb_release(mcb); }
  if (ncb) { W2_CALL2(wv2, 15, void *, ncb, Wv2Token *, &tok); w2_cb_release(ncb); }
  if (tcb) { W2_CALL2(wv2, 46, void *, tcb, Wv2Token *, &tok); w2_cb_release(tcb); }

  char *init_js = NULL, *url = NULL, *html = NULL;
  bool alive = false, do_nav = false, is_html = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(cb->wv_id);
  if (s && s->native_clip) {
    alive = true;
    WinWv2State *st = (WinWv2State *)calloc(1, sizeof(WinWv2State));
    if (st) {
      st->ctrl = ctrl;
      st->ctrl3 = c3;
      st->wv2 = wv2;
    }
    s->native_wv = wv2;
    s->native_aux = st;
    s->realized = true;
    init_js = wv_dup(s->init_script);
    if (s->pending_nav) {
      do_nav = true;
      is_html = s->pending_is_html;
      url = wv_dup(s->url);
      html = wv_dup(s->html);
      s->pending_nav = false;
    }
  }
  wv_mu_unlock(&g_wv_mu);

  if (!alive) {
    if (c3) W2_CALL0(c3, 2);
    W2_CALL0(ctrl, 24);
    W2_CALL0(wv2, 2);
    W2_CALL0(ctrl, 2);
    free(init_js);
    free(url);
    free(html);
    return S_OK;
  }

  if (init_js && init_js[0]) {
    wchar_t *wi = w2_wide(init_js);
    W2ComCb *icb = w2_make_cb(W2_VT_DOC_SCRIPT, cb->wv_id, NULL);
    if (wi && icb) W2_CALL2(wv2, 27, LPCWSTR, wi, void *, icb);
    if (icb) w2_cb_release(icb);
    free(wi);
  }
  w2_sync_slot_on_main(cb->wv_id);
  if (do_nav) {
    if (is_html) {
      w2_load_html(wv2, html);
    } else if (url && url[0]) {
      wchar_t *wu = w2_wide(url);
      if (wu) { W2_CALL1(wv2, 5, LPCWSTR, wu); free(wu); }
    }
  }
  free(init_js);
  free(url);
  free(html);
  return S_OK;
}
static void *W2_VT_CTRL[4] = {(void *)w2_cb_qi, (void *)w2_cb_addref, (void *)w2_cb_release, (void *)w2_on_ctrl_created};

static HRESULT STDMETHODCALLTYPE w2_on_env_created(void *self, HRESULT hr, void *env) {
  W2ComCb *cb = (W2ComCb *)self;
  if (FAILED(hr) || !env) return S_OK;
  HWND host_hwnd = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(cb->wv_id);
  if (s) host_hwnd = (HWND)s->native_clip;
  wv_mu_unlock(&g_wv_mu);
  if (!host_hwnd) return S_OK;
  W2ComCb *ccb = w2_make_cb(W2_VT_CTRL, cb->wv_id, NULL);
  if (ccb) {
    W2_CALL2(env, 3, HWND, host_hwnd, void *, ccb);
    w2_cb_release(ccb);
  }
  return S_OK;
}
static void *W2_VT_ENV[4] = {(void *)w2_cb_qi, (void *)w2_cb_addref, (void *)w2_cb_release, (void *)w2_on_env_created};

static void w2_sync_slot_here(uint32_t wv_id) {
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  if (!ui || !ui->get_root_view || !win_wv2_load(KUAW_EXT_UI_WINDOWS)) return;
  HWND parent = (HWND)ui->get_root_view();
  if (!parent) return;

  uint32_t node_id = 0;
  HWND host_hwnd = NULL;
  WinWv2State *st = NULL;
  bool do_nav = false, is_html = false;
  char *url = NULL, *html = NULL;

  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    node_id = s->node_id;
    host_hwnd = (HWND)s->native_clip;
    st = (WinWv2State *)s->native_aux;
    if (s->realized && s->pending_nav) {
      do_nav = true;
      is_html = s->pending_is_html;
      url = wv_dup(s->url);
      html = wv_dup(s->html);
      s->pending_nav = false;
      s->loaded = false;
    }
  }
  wv_mu_unlock(&g_wv_mu);
  if (!node_id) {
    free(url);
    free(html);
    return;
  }

  if (!host_hwnd) {
    if (!g_w2.host_atom) {
      WNDCLASSEXW wc;
      memset(&wc, 0, sizeof wc);
      wc.cbSize = sizeof wc;
      wc.lpfnWndProc = w2_host_proc;
      wc.hInstance = GetModuleHandleW(NULL);
      wc.lpszClassName = L"KuawWv2Host";
      g_w2.host_atom = g_w2.RegisterClassExW_fn(&wc);
    }
    host_hwnd = g_w2.CreateWindowExW_fn(0, L"KuawWv2Host", L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                        0, 0, 10, 10, parent, NULL, GetModuleHandleW(NULL), NULL);
    if (host_hwnd) {
      wv_mu_lock(&g_wv_mu);
      s = wv_find_locked(wv_id);
      if (s) s->native_clip = host_hwnd;
      wv_mu_unlock(&g_wv_mu);

      char dd_buf[1024] = {0};
      size_t dd_len = (g_wv_host && g_wv_host->data_dir) ? g_wv_host->data_dir("kuaw", dd_buf, sizeof dd_buf) : 0u;
      WvStr dir_s = {0};
      if (dd_len > 0 && dd_buf[0]) {
        wvs_add(&dir_s, dd_buf);
        wvs_add(&dir_s, "\\webview2");
      }
      wchar_t *wdd = dir_s.b ? w2_wide(dir_s.b) : NULL;
      wvs_free(&dir_s);
      W2ComCb *ecb = w2_make_cb(W2_VT_ENV, wv_id, NULL);
      if (ecb) {
        if (g_w2.create_loader) g_w2.create_loader(NULL, wdd, NULL, ecb);
        else if (g_w2.create_internal) g_w2.create_internal(1, 0, wdd, NULL, ecb);
        w2_cb_release(ecb);
      }
      free(wdd);
    }
  }

  WvGeom geom = wv_calc_geom_main(node_id);
  float sc = ui->get_scale ? ui->get_scale() : 1.f;
  float pscroll = ui->get_page_scroll ? ui->get_page_scroll() : 0.f;
  RECT cr = {0, 0, 0, 0};
  g_w2.GetClientRect_fn(parent, &cr);

  RECT b = {
    (LONG)lroundf(geom.box[0] * sc),
    (LONG)lroundf((geom.box[1] - pscroll) * sc),
    (LONG)lroundf((geom.box[0] + geom.box[2]) * sc),
    (LONG)lroundf((geom.box[1] + geom.box[3] - pscroll) * sc),
  };
  RECT c = {
    (LONG)lroundf(fmaxf(0.f, geom.clip[0]) * sc),
    (LONG)lroundf(fmaxf(0.f, geom.clip[1] - pscroll) * sc),
    (LONG)fminf((float)cr.right, lroundf((geom.clip[0] + geom.clip[2]) * sc)),
    (LONG)fminf((float)cr.bottom, lroundf((geom.clip[1] + geom.clip[3] - pscroll) * sc)),
  };
  RECT vis_r = {0, 0, 0, 0};
  bool show = geom.visible && b.right > b.left && b.bottom > b.top &&
              c.right > c.left && c.bottom > c.top &&
              (vis_r.left = b.left > c.left ? b.left : c.left) < (vis_r.right = b.right < c.right ? b.right : c.right) &&
              (vis_r.top = b.top > c.top ? b.top : c.top) < (vis_r.bottom = b.bottom < c.bottom ? b.bottom : c.bottom);

  if (host_hwnd && g_w2.GetParent_fn && g_w2.SetParent_fn && g_w2.GetParent_fn(host_hwnd) != parent) g_w2.SetParent_fn(host_hwnd, parent); // 面板搬到别的窗口了：网页原样挪过去，不重新加载
  if (host_hwnd) {
    if (!show) {
      g_w2.ShowWindow_fn(host_hwnd, SW_HIDE);
      if (st && st->ctrl) W2_CALL1(st->ctrl, 4, BOOL, FALSE);
    } else {
      g_w2.SetWindowPos_fn(host_hwnd, NULL, b.left, b.top, b.right - b.left, b.bottom - b.top, SWP_NOZORDER | SWP_NOACTIVATE);
      bool part = (vis_r.left != b.left || vis_r.top != b.top || vis_r.right != b.right || vis_r.bottom != b.bottom);
      HRGN rgn = part ? g_w2.CreateRectRgn_fn(vis_r.left - b.left, vis_r.top - b.top, vis_r.right - b.left, vis_r.bottom - b.top) : NULL;
      g_w2.SetWindowRgn_fn(host_hwnd, rgn, TRUE);
      if (!g_w2.IsWindowVisible_fn || !g_w2.IsWindowVisible_fn(host_hwnd)) g_w2.ShowWindow_fn(host_hwnd, SW_SHOWNA);
      if (st && st->ctrl) {
        RECT local = {0, 0, b.right - b.left, b.bottom - b.top};
        if (st->ctrl3 && st->scale != sc && SUCCEEDED(W2_CALL1(st->ctrl3, 29, double, (double)sc))) st->scale = sc; // 搬到缩放不同的窗口，或者窗口拖到另一块屏幕
        W2_CALL1(st->ctrl, 6, RECT, local);
        W2_CALL1(st->ctrl, 4, BOOL, TRUE);
      }
    }
  }

  wv_mu_lock(&g_wv_mu);
  s = wv_find_locked(wv_id);
  if (s) {
    memcpy(s->box, geom.box, sizeof geom.box);
    memcpy(s->clip, geom.inter, sizeof geom.inter);
    s->visible = show;
    s->occluded = geom.occluded;
  }
  wv_mu_unlock(&g_wv_mu);

  if (do_nav && st && st->wv2) {
    if (is_html) {
      w2_load_html(st->wv2, html);
    } else if (url && url[0]) {
      wchar_t *wu = w2_wide(url);
      if (wu) { W2_CALL1(st->wv2, 5, LPCWSTR, wu); free(wu); }
    }
  }
  free(url);
  free(html);
}
static void w2_sync_slot_on_main(uint32_t wv_id) {
  KWin *was = wv_goto(wv_id);
  w2_sync_slot_here(wv_id);
  g_kw = was;
}

typedef struct {
  HWND hwnd;
  WinWv2State *st;
} WinDestroyPack;

static void w2_destroy_on_main(void *ud) {
  WinDestroyPack *p = (WinDestroyPack *)ud;
  if (!p) return;
  if (p->st) {
    if (p->st->ctrl) W2_CALL0(p->st->ctrl, 24);
    if (p->st->wv2) W2_CALL0(p->st->wv2, 2);
    if (p->st->ctrl) W2_CALL0(p->st->ctrl, 2);
    if (p->st->ctrl3) W2_CALL0(p->st->ctrl3, 2);
    free(p->st);
  }
  if (p->hwnd && g_w2.DestroyWindow_fn) g_w2.DestroyWindow_fn(p->hwnd);
  free(p);
}

static void w2_destroy_handles(const KuawExtUiBridge *ui, void *native_clip, void *native_wv, void *native_aux) {
  (void)native_wv;
  if (!native_clip && !native_aux) return;
  WinDestroyPack *p = (WinDestroyPack *)malloc(sizeof(WinDestroyPack));
  if (!p) return;
  p->hwnd = (HWND)native_clip;
  p->st = (WinWv2State *)native_aux;
  if (ui && ui->run_on_main) ui->run_on_main(w2_destroy_on_main, p);
  else free(p);
}

static void w2_eval_on_main(void *ud) {
  WvWaitTask *t = (WvWaitTask *)ud;
  if (!t) return;
  w2_sync_slot_on_main(t->wv_id);
  void *wv2 = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(t->wv_id);
  if (s) wv2 = s->native_wv;
  wv_mu_unlock(&g_wv_mu);
  if (!wv2) {
    wv_wait_complete(t, false, "WebView2 尚未就绪");
    return;
  }
  wchar_t *wjs = w2_wide(t->in_text);
  W2ComCb *cb = w2_make_cb(W2_VT_EVAL, t->wv_id, t);
  if (!wjs || !cb || FAILED(W2_CALL2(wv2, 29, LPCWSTR, wjs, void *, cb))) {
    if (cb) { cb->wait_task = NULL; w2_cb_release(cb); }
    free(wjs);
    wv_wait_complete(t, false, "WebView2 ExecuteScript 调用失败");
    return;
  }
  w2_cb_release(cb);
  free(wjs);
}

typedef struct {
  uint32_t wv_id;
  int op;
} WinSimpleCmd;

static void w2_simple_on_main(void *ud) {
  WinSimpleCmd *c = (WinSimpleCmd *)ud;
  if (!c) return;
  w2_sync_slot_on_main(c->wv_id);
  void *wv2 = NULL;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(c->wv_id);
  if (s) wv2 = s->native_wv;
  wv_mu_unlock(&g_wv_mu);
  if (wv2) {
    if (c->op == WV_CMD_RELOAD) W2_CALL0(wv2, 31);
    else if (c->op == WV_CMD_BACK) W2_CALL0(wv2, 40);
    else if (c->op == WV_CMD_FORWARD) W2_CALL0(wv2, 41);
    else if (c->op == WV_CMD_DELIVER_QUEUE) w2_deliver_queued_on_main(c->wv_id, wv2);
  }
  free(c);
}

static void w2_schedule_cmd(const KuawExtUiBridge *ui, uint32_t wv_id, int op) {
  if (!ui || !ui->run_on_main) return;
  WinSimpleCmd *c = (WinSimpleCmd *)malloc(sizeof(WinSimpleCmd));
  if (!c) return;
  c->wv_id = wv_id;
  c->op = op;
  ui->run_on_main(w2_simple_on_main, c);
}

static void w2_sync_all(const KuawExtUiBridge *ui, const uint32_t *ids, const uint32_t *nodes, uint32_t count) {
  (void)nodes;
  if (ui && ui->is_main_thread && ui->is_main_thread()) {
    for (uint32_t i = 0; i < count; i++) w2_sync_slot_on_main(ids[i]);
  } else {
    for (uint32_t i = 0; i < count; i++) w2_schedule_cmd(ui, ids[i], WV_CMD_SYNC_OR_NAV);
  }
}

static const WvBackendOps WV_WIN32_OPS = {
  "webview2",
  win_wv2_load,
  w2_schedule_cmd,
  w2_sync_all,
  w2_destroy_handles,
  w2_eval_on_main,
  NULL,
};
#endif // _WIN32
