// Linux 全局热键，只被 linux.c 包含。两条路：
// - X11：直接向 X 服务器登记。用 libxcb 单开一条连接，不用 Xlib：Xlib 报错走全局的处理函数，GTK 自己也装了一个，会互相盖掉。
// - Wayland：程序不许自己抓键盘，要请桌面代劳（xdg-desktop-portal 的 GlobalShortcuts）。KDE 和 GNOME 48 起有，桌面可能弹窗让用户确认、改键。
#pragma once
#include "dbus.h"

typedef struct { unsigned seq; } XcbCookie;
typedef struct { uint32_t *data; int rem, index; } XcbScreens; // data 指的结构第一个字段就是根窗口
typedef struct { uint8_t type, detail; uint16_t seq; uint32_t time, root, event, child; int16_t rx, ry, ex, ey; uint16_t state; } XcbKeyEvent;
typedef struct { uint8_t type, per_code; uint16_t seq; uint32_t len; uint8_t pad[24]; } XcbKeymap;
typedef struct XcbApi {
  void *(*xcb_connect)(const char *display, int *screen);
  int (*xcb_connection_has_error)(void *c);
  void (*xcb_disconnect)(void *c);
  int (*xcb_get_file_descriptor)(void *c);
  int (*xcb_flush)(void *c);
  const uint8_t *(*xcb_get_setup)(void *c);
  XcbScreens (*xcb_setup_roots_iterator)(const void *setup);
  XcbCookie (*xcb_grab_key_checked)(void *c, uint8_t owner_events, uint32_t win, uint16_t mods, uint8_t code, uint8_t pointer_mode, uint8_t keyboard_mode);
  XcbCookie (*xcb_ungrab_key)(void *c, uint8_t code, uint32_t win, uint16_t mods);
  void *(*xcb_request_check)(void *c, XcbCookie k);
  void *(*xcb_poll_for_event)(void *c);
  XcbCookie (*xcb_get_keyboard_mapping)(void *c, uint8_t first, uint8_t n);
  XcbKeymap *(*xcb_get_keyboard_mapping_reply)(void *c, XcbCookie k, void **err);
} XcbApi;
static XcbApi X;

typedef struct {
  bool on, asked, bound; // asked：报给桌面了，等它回话；bound：系统收下了
  uint32_t mods, req;
  uint8_t code; // X11 的键码
  char key[16];
} HotKey;
static HotKey hk[GKEY_MAX_SLOTS + 1];

static const struct { const char *name, *xkb; uint32_t sym; } HK_KEYS[] = { // 我们的键名、xkb 的键名、X 的编号
  {"Escape", "Escape", 0xff1b}, {"Enter", "Return", 0xff0d}, {"Tab", "Tab", 0xff09}, {"Space", "space", 0x20}, {"Backspace", "BackSpace", 0xff08}, {"Delete", "Delete", 0xffff},
  {"ArrowUp", "Up", 0xff52}, {"ArrowDown", "Down", 0xff54}, {"ArrowLeft", "Left", 0xff51}, {"ArrowRight", "Right", 0xff53}, {"PageUp", "Page_Up", 0xff55}, {"PageDown", "Page_Down", 0xff56},
  {"Home", "Home", 0xff50}, {"End", "End", 0xff57}, {"/", "slash", '/'}, {".", "period", '.'}, {",", "comma", ','}, {"-", "minus", '-'}, {"=", "equal", '='},
};
/** 键名换成 X 的编号，不认识返回 0。xkb 不为 NULL 时顺便给出 xkb 的键名 */
static uint32_t hk_sym(const char *k, char xkb[16]) {
  char tmp[16];
  if (!xkb) xkb = tmp;
  snprintf(xkb, 16, "%s", k);
  for (size_t i = 0; i < sizeof HK_KEYS / sizeof *HK_KEYS; i++)
    if (!strcmp(k, HK_KEYS[i].name)) {
      snprintf(xkb, 16, "%s", HK_KEYS[i].xkb);
      return HK_KEYS[i].sym;
    }
  if (k[0] == 'F' && atoi(k + 1) > 0 && atoi(k + 1) <= 12) return 0xffbe + (uint32_t)atoi(k + 1) - 1;
  return k[0] && !k[1] && ((k[0] >= 'a' && k[0] <= 'z') || (k[0] >= '0' && k[0] <= '9')) ? (uint32_t)k[0] : 0;
}
static uint32_t hk_norm(uint32_t mods) { return mods & KMOD_PRIMARY ? (mods & ~(uint32_t)KMOD_PRIMARY) | KMOD_CTRL : mods; } // Mod 在 Linux 上就是 Ctrl
static void hk_answer(HotKey *k, bool ok) {
  uint32_t req = k->req;
  k->req = 0;
  k->asked = false;
  if (!ok) k->on = k->bound = false;
  if (req) host_emit(EV_REPLY, req, ok, "", 0);
}
static void hk_fire(int i) { host_emit(EV_GLOBAL_KEY, (uint32_t)i, hk[i].mods, hk[i].key, (uint32_t)strlen(hk[i].key)); }

// ---------- X11 ----------
static struct {
  void *c;
  uint32_t root, up_time; // up_time / up_code：最近一次松开
  uint8_t up_code;
} xk;
static const uint16_t X_LOCKS[] = {0, 2, 16, 18}; // 大写锁、数字锁开着时 X 当成另一个组合，四种都要登记，不然开着数字锁热键就失灵

static uint16_t x_mods(uint32_t m) { return (uint16_t)((m & KMOD_SHIFT ? 1 : 0) | (m & (KMOD_CTRL | KMOD_PRIMARY) ? 4 : 0) | (m & KMOD_ALT ? 8 : 0) | (m & KMOD_META ? 64 : 0)); }
static uint8_t x_code(uint32_t sym) { // 这个键现在在键盘的哪个位置
  const uint8_t *st = X.xcb_get_setup(xk.c);
  uint8_t lo = st[34], hi = st[35], got = 0;
  XcbKeymap *m = X.xcb_get_keyboard_mapping_reply(xk.c, X.xcb_get_keyboard_mapping(xk.c, lo, (uint8_t)(hi - lo + 1)), NULL);
  if (!m) return 0;
  const uint32_t *s = (const uint32_t *)(m + 1);
  for (int col = 0; col < m->per_code && !got; col++) // 先看不按 Shift 的那一层；俄语这类键盘上，英文字母在后面的层里
    for (int k = 0; k <= hi - lo && !got; k++)
      if (s[k * m->per_code + col] == sym) got = (uint8_t)(lo + k);
  free(m);
  return got;
}
static void x_ungrab(HotKey *k) {
  for (int i = 0; k->code && i < 4; i++) X.xcb_ungrab_key(xk.c, k->code, xk.root, x_mods(k->mods) | X_LOCKS[i]);
  k->code = 0;
  k->bound = false;
}
static bool x_grab(HotKey *k) {
  uint8_t code = x_code(hk_sym(k->key, NULL));
  bool ok = code != 0;
  XcbCookie ck[4];
  for (int i = 0; code && i < 4; i++) ck[i] = X.xcb_grab_key_checked(xk.c, 1, xk.root, x_mods(k->mods) | X_LOCKS[i], code, 1, 1);
  for (int i = 0; code && i < 4; i++) {
    void *e = X.xcb_request_check(xk.c, ck[i]); // 别的程序占着就会报错
    if (e) ok = false;
    free(e);
  }
  k->code = code;
  if (!ok) x_ungrab(k);
  return k->bound = ok;
}
static void x_drain(void) {
  bool remap = false;
  for (uint8_t *e; (e = X.xcb_poll_for_event(xk.c)); free(e)) {
    const XcbKeyEvent *k = (const XcbKeyEvent *)e;
    int type = e[0] & 0x7f;
    if (type == 3) xk.up_time = k->time, xk.up_code = k->detail;
    else if (type == 34) remap = remap || e[4] == 1; // 换了键盘布局
    else if (type == 2 && !(k->detail == xk.up_code && k->time == xk.up_time)) // 按住不放会不停地发“松开 + 按下”，两个时间一样，只认第一下
      for (int i = 1; i <= GKEY_MAX_SLOTS; i++)
        if (hk[i].bound && hk[i].code == k->detail && x_mods(hk[i].mods) == (k->state & (1 | 4 | 8 | 64))) hk_fire(i);
  }
  if (remap) {
    for (int i = 1; i <= GKEY_MAX_SLOTS; i++)
      if (hk[i].on) x_ungrab(&hk[i]);
    for (int i = 1; i <= GKEY_MAX_SLOTS; i++)
      if (hk[i].on) x_grab(&hk[i]);
  }
  X.xcb_flush(xk.c);
}
static int x_ready(int fd, int cond, void *ud) {
  if (!X.xcb_connection_has_error(xk.c)) x_drain();
  return !X.xcb_connection_has_error(xk.c);
}
static bool x_open(void) {
  if (xk.c) return !X.xcb_connection_has_error(xk.c);
  void *so = dlopen("libxcb.so.1", RTLD_LAZY | RTLD_LOCAL);
  if (!so || !G.g_unix_fd_add) return false;
  void **f = (void **)&X;
  static const char *const names[] = {"xcb_connect", "xcb_connection_has_error", "xcb_disconnect", "xcb_get_file_descriptor", "xcb_flush", "xcb_get_setup", "xcb_setup_roots_iterator", "xcb_grab_key_checked",
                                      "xcb_ungrab_key", "xcb_request_check", "xcb_poll_for_event", "xcb_get_keyboard_mapping", "xcb_get_keyboard_mapping_reply"}; // 顺序和 XcbApi 一致
  _Static_assert(sizeof names / sizeof *names == sizeof(XcbApi) / sizeof(void *), "XcbApi 和名字表对不上");
  for (size_t i = 0; i < sizeof names / sizeof *names; i++)
    if (!(f[i] = dlsym(so, names[i]))) return false;
  xk.c = X.xcb_connect(NULL, NULL);
  if (X.xcb_connection_has_error(xk.c)) return false;
  xk.root = *X.xcb_setup_roots_iterator(X.xcb_get_setup(xk.c)).data;
  G.g_unix_fd_add(X.xcb_get_file_descriptor(xk.c), 1 | 8 | 16, x_ready, NULL);
  return true;
}

// ---------- Wayland：请桌面代劳 ----------
#define PORTAL "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
static struct {
  void *conn;
  char *session, *bound; // bound：最近一次报上去的那一组
  unsigned timer, n;     // n：第几次请求，用来认回话
  bool busy, again;      // 一次只走一趟（关旧会话 → 建新会话 → 登记）。中途又改了就记下，走完再来一趟
} pt;
static int pt_sync(void *ud);

static void hk_id(const HotKey *k, char out[48]) { // 桌面用它记住用户改过的键，所以拿组合本身当名字，每次启动都一样
  char xkb[16];
  hk_sym(k->key, xkb);
  snprintf(out, 48, "%s%s%s%s%s", k->mods & (KMOD_CTRL | KMOD_PRIMARY) ? "CTRL+" : "", k->mods & KMOD_ALT ? "ALT+" : "", k->mods & KMOD_SHIFT ? "SHIFT+" : "", k->mods & KMOD_META ? "LOGO+" : "", xkb);
}
static void pt_call(const char *path, const char *iface, const char *method, Txt *args, void *done) {
  void *a = args ? txt_done(args) : NULL;
  G.g_dbus_connection_call(pt.conn, PORTAL, path, iface, method, a, NULL, 0, -1, NULL, done, NULL);
  if (a) G.g_variant_unref(a);
}
static void pt_end(void) {
  pt.busy = false;
  if (pt.again) pt_sync(NULL);
}
static void pt_fail(const char *why) {
  fprintf(stderr, "[kuaw] 全局热键没登记上：%s\n", why);
  for (int i = 1; i <= GKEY_MAX_SLOTS; i++)
    if (hk[i].asked) hk_answer(&hk[i], false);
  free(pt.bound);
  pt.bound = NULL;
  pt_end();
}
static void pt_called(void *conn, void *res, void *ud) { // 门户收没收下这次请求。真正的结果在后面的 Response 信号里
  void *e = NULL, *r = G.g_dbus_connection_call_finish(conn, res, &e);
  if (r) G.g_variant_unref(r);
  if (!e) return;
  pt_fail(((struct { uint32_t domain; int code; const char *msg; } *)e)->msg); // 没装门户，或者这个桌面没做这项（GNOME 48 以前）
  G.g_error_free(e);
}
static void pt_create(void) {
  char name[64];
  snprintf(name, sizeof name, "%s", app_name());
  for (char *p = name; *p; p++)
    if (!(*p >= 'a' && *p <= 'z') && !(*p >= 'A' && *p <= 'Z') && !(*p >= '0' && *p <= '9')) *p = '_';
  for (int i = 1; i <= GKEY_MAX_SLOTS; i++) hk[i].asked = hk[i].on;
  Txt t = {0}; // 会话名每次都要一样：KDE 拿它记住用户给这个应用改过的键
  txt_f(&t, "({'handle_token': <'kuaw_c%u'>, 'session_handle_token': <'kuaw_%s'>},)", ++pt.n, name);
  pt_call(PORTAL_PATH, "org.freedesktop.portal.GlobalShortcuts", "CreateSession", &t, pt_called);
}
static void pt_closed(void *conn, void *res, void *ud) { // 旧会话关干净了。没等它就建同名的会被拒绝
  void *e = NULL, *r = G.g_dbus_connection_call_finish(conn, res, &e);
  if (r) G.g_variant_unref(r);
  if (e) G.g_error_free(e);
  for (int i = 1; i <= GKEY_MAX_SLOTS; i++)
    if (hk[i].on) {
      pt_create();
      return;
    }
  pt_end();
}
static char *pt_list(void) { // 现在要的这一组
  Txt t = {0};
  txt_f(&t, "%s", "");
  for (int i = 1; i <= GKEY_MAX_SLOTS; i++) {
    char id[48];
    hk_id(&hk[i], id);
    if (hk[i].on) txt_f(&t, "%d=%s ", i, id);
  }
  return t.b;
}
static void pt_bind(void) {
  Txt t = {0};
  txt_f(&t, "(objectpath ");
  txt_str(&t, pt.session, strlen(pt.session));
  txt_f(&t, ", @a(sa{sv}) [");
  bool first = true;
  for (int i = 1; i <= GKEY_MAX_SLOTS; i++) {
    hk[i].bound = false;
    if (!(hk[i].asked = hk[i].on)) continue;
    char id[48];
    hk_id(&hk[i], id);
    txt_f(&t, "%s('%s', {'description': <", first ? "" : ", ", id);
    txt_str(&t, g_app_title, strlen(g_app_title));
    txt_f(&t, ">, 'preferred_trigger': <'%s'>})", id);
    first = false;
  }
  txt_f(&t, "], '', {'handle_token': <'kuaw_b%u'>})", ++pt.n);
  free(pt.bound);
  pt.bound = pt_list();
  pt_call(PORTAL_PATH, "org.freedesktop.portal.GlobalShortcuts", "BindShortcuts", &t, pt_called);
}
static void pt_response(void *conn, const char *who, const char *path, const char *iface, const char *sig, void *args, void *ud) { // (u, a{sv})
  char c[24], b[24];
  snprintf(c, sizeof c, "/kuaw_c%u", pt.n);
  snprintf(b, sizeof b, "/kuaw_b%u", pt.n);
  const char *tok = strrchr(path, '/');
  bool made = !strcmp(tok, c);
  if (!made && strcmp(tok, b)) return;
  void *code = G.g_variant_get_child_value(args, 0), *dict = G.g_variant_get_child_value(args, 1), *v = G.g_variant_lookup_value(dict, made ? "session_handle" : "shortcuts", NULL);
  bool ok = v && G.g_variant_get_uint32(code) == 0;
  if (made && ok) {
    free(pt.session);
    pt.session = strdup(G.g_variant_get_string(v, NULL));
    pt_bind();
  } else if (made) pt_fail("桌面不让建会话");
  else {
    for (size_t k = 0; ok && k < G.g_variant_n_children(v); k++) {
      void *one = G.g_variant_get_child_value(v, k), *id = G.g_variant_get_child_value(one, 0);
      for (int i = 1; i <= GKEY_MAX_SLOTS; i++) {
        char mine[48];
        hk_id(&hk[i], mine);
        if (hk[i].asked && !strcmp(mine, G.g_variant_get_string(id, NULL))) hk[i].bound = true;
      }
      G.g_variant_unref(id);
      G.g_variant_unref(one);
    }
    for (int i = 1; i <= GKEY_MAX_SLOTS; i++)
      if (hk[i].asked) hk_answer(&hk[i], hk[i].bound); // 用户在弹窗里点了取消，或者只留了几个
    pt_end();
  }
  if (v) G.g_variant_unref(v);
  G.g_variant_unref(code);
  G.g_variant_unref(dict);
}
static void pt_activated(void *conn, const char *who, const char *path, const char *iface, const char *sig, void *args, void *ud) { // (o, s, t, a{sv})
  void *s = G.g_variant_get_child_value(args, 0), *id = G.g_variant_get_child_value(args, 1);
  for (int i = 1; pt.session && !strcmp(G.g_variant_get_string(s, NULL), pt.session) && i <= GKEY_MAX_SLOTS; i++) {
    char mine[48];
    hk_id(&hk[i], mine);
    if (hk[i].on && hk[i].bound && !strcmp(mine, G.g_variant_get_string(id, NULL))) hk_fire(i);
  }
  G.g_variant_unref(s);
  G.g_variant_unref(id);
}
static int pt_sync(void *ud) { // 把现在要的这一组整个重新登记一遍：规定一个会话只能登记一次，不能一个个加
  if (ud) pt.timer = 0;
  pt.again = pt.busy;
  if (pt.busy) return 0;
  char *want = pt_list();
  bool same = pt.bound && !strcmp(pt.bound, want); // 关了又开，和已经登记好的一样
  bool none = !pt.session && !want[0]; // 刚登记又马上注销
  free(want);
  if (none) return 0;
  if (same) {
    for (int i = 1; i <= GKEY_MAX_SLOTS; i++)
      if (hk[i].on) hk[i].bound = true, hk_answer(&hk[i], true);
    return 0;
  }
  pt.busy = true;
  if (pt.session) {
    pt_call(pt.session, "org.freedesktop.portal.Session", "Close", NULL, pt_closed);
    free(pt.session);
    pt.session = NULL;
    free(pt.bound);
    pt.bound = NULL;
  } else pt_create();
  return 0;
}
static bool pt_open(void) {
  if (pt.conn) return true;
  if (!G.g_dbus_connection_signal_subscribe || !G.g_variant_lookup_value || !G.g_variant_get_uint32 || !G.g_timeout_add || !(pt.conn = bus_open())) return false;
  G.g_dbus_connection_signal_subscribe(pt.conn, PORTAL, "org.freedesktop.portal.Request", "Response", NULL, NULL, 0, (void *)pt_response, NULL, NULL);
  G.g_dbus_connection_signal_subscribe(pt.conn, PORTAL, "org.freedesktop.portal.GlobalShortcuts", "Activated", PORTAL_PATH, NULL, 0, (void *)pt_activated, NULL, NULL);
  return true;
}

static void hotkey_cmd(uint32_t req, uint32_t slot, uint32_t b, const char *key, uint32_t n) { // 执行 CMD_GLOBAL_KEY
  const char *w = getenv("WAYLAND_DISPLAY"), *type = getenv("XDG_SESSION_TYPE");
  bool way = (w && *w) || (type && !strcmp(type, "wayland")); // 不能看窗口走的是不是 X11：Wayland 桌面上的 X11 兼容层也收登记，却只在 X11 窗口有焦点时才管用
  bool reg = slot && (b & GKEY_REG_BIT) && n;
  if (slot > GKEY_MAX_SLOTS) {
    host_emit(EV_REPLY, req, 0, "", 0);
    return;
  }
  for (uint32_t i = slot ? slot : 1; i <= (slot ? slot : GKEY_MAX_SLOTS); i++) {
    if (xk.c) x_ungrab(&hk[i]);
    hk_answer(&hk[i], false);
  }
  if (reg) {
    HotKey *k = &hk[slot];
    k->bound = false;
    k->mods = b & ~(uint32_t)GKEY_REG_BIT;
    snprintf(k->key, sizeof k->key, "%.*s", (int)n, key);
    bool ok = hk_sym(k->key, NULL) != 0;
    for (int i = 1; i <= GKEY_MAX_SLOTS; i++)
      if (hk[i].on && !strcmp(hk[i].key, k->key) && hk_norm(hk[i].mods) == hk_norm(k->mods)) ok = false; // 同一个组合不能登记两次，和 Windows 一样
    k->on = ok && (way ? pt_open() : x_open());
    if (k->on && way) k->req = req; // 等桌面（可能还有用户）点头再回
    else {
      if (k->on) k->on = x_grab(k);
      host_emit(EV_REPLY, req, k->on, "", 0);
    }
  } else host_emit(EV_REPLY, req, 1, "", 0);
  if (way && pt.conn && !pt.timer) pt.timer = G.g_timeout_add(50, pt_sync, &pt); // 攒一会儿一起报，不然每加一个就弹一次窗
  if (xk.c) x_drain();
}
