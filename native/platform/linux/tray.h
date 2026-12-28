// Linux 托盘：StatusNotifierItem（图标）+ com.canonical.dbusmenu（菜单），KDE、Xfce、Cinnamon 和装了 AppIndicator 扩展的 GNOME 都认。
// D-Bus 走 GTK 已经带进来的 GIO，不加依赖。只被 linux.c 包含。
// 单开一条连接，不用 GTK 那条：规范里没有“移除图标”，桌面只在连接断开时才把它收走。
#pragma once
#include <stdarg.h>
#define SNI "org.kde.StatusNotifierItem"
#define SNI_HOST "org.kde.StatusNotifierWatcher"
#define DBUSMENU "com.canonical.dbusmenu"

typedef struct {
  char *b;
  size_t n, cap;
} Txt; // GVariant 的文字写法，拼好了交给 g_variant_parse
static void txt_add(Txt *t, const char *s, size_t n) {
  if (t->n + n + 1 > t->cap) t->b = realloc(t->b, t->cap = (t->n + n + 1) * 2);
  memcpy(t->b + t->n, s, n);
  t->b[t->n += n] = 0;
}
__attribute__((format(printf, 2, 3))) static void txt_f(Txt *t, const char *f, ...) {
  char b[256];
  va_list a;
  va_start(a, f);
  int n = vsnprintf(b, sizeof b, f, a);
  va_end(a);
  txt_add(t, b, n < (int)sizeof b ? (size_t)n : sizeof b - 1);
}
static void txt_str(Txt *t, const char *s, size_t n) { // 带引号的字符串
  txt_add(t, "'", 1);
  for (size_t i = 0; i < n; i++) {
    if ((uint8_t)s[i] < 32) txt_add(t, " ", 1);
    else {
      if (s[i] == '\'' || s[i] == '\\') txt_add(t, "\\", 1);
      txt_add(t, s + i, 1);
    }
  }
  txt_add(t, "'", 1);
}
static void *txt_done(Txt *t) { // 用完要 g_variant_unref
  void *e = NULL, *v = t->b ? G.g_variant_parse(NULL, t->b, NULL, NULL, &e) : NULL;
  if (e) {
    fprintf(stderr, "托盘内容拼错了: %.200s\n", t->b);
    G.g_error_free(e);
  }
  free(t->b);
  *t = (Txt){0};
  return v;
}

static struct {
  void *conn;
  uint32_t flags, req, rev; // req：等着回话的那次调用；rev：菜单改过几次
  bool up;                  // 桌面收下了图标
  char *spec, *icon;        // spec：标题\t提示，之后每行一个菜单项；icon：画好的图标（GVariant 文字），只画一次
  unsigned watch;
} tray;

static void tray_answer(bool ok) {
  if (tray.req) host_emit(EV_REPLY, tray.req, ok, "", 0);
  tray.req = 0;
}
static const char *tray_line(int k, size_t *n) { // 第 k 行，0 是标题那行
  const char *p = tray.spec ? tray.spec : "";
  for (; k > 0; k--) {
    p = strchr(p, '\n');
    if (!p) return NULL;
    p++;
  }
  *n = strcspn(p, "\n");
  return *n || p == tray.spec ? p : NULL;
}
static const char *tab_field(const char *l, size_t n, int k, size_t *fn) { // 一行里用制表符分开的第 k 段
  const char *end = l + n;
  for (; k > 0; k--) {
    const char *t = memchr(l, '\t', (size_t)(end - l));
    if (!t) {
      *fn = 0;
      return "";
    }
    l = t + 1;
  }
  const char *t = memchr(l, '\t', (size_t)(end - l));
  *fn = (size_t)((t ? t : end) - l);
  return l;
}
static void menu_props(Txt *t, int k) { // 第 k 个菜单项的属性表。0 是根
  if (!k) {
    txt_f(t, "{'children-display': <'submenu'>}");
    return;
  }
  size_t n = 0, fn = 0;
  const char *l = tray_line(k, &n);
  int fl = l ? atoi(tab_field(l, n, 1, &fn)) : 0;
  if (fl & MENU_SEP) {
    txt_f(t, "{'type': <'separator'>}");
    return;
  }
  const char *lb = l ? tab_field(l, n, 2, &fn) : "";
  Txt u = {0};
  for (size_t i = 0; l && i < fn; i++) txt_add(&u, lb[i] == '_' ? "__" : lb + i, lb[i] == '_' ? 2 : 1); // 单个下划线会被当成快捷键标记吃掉
  txt_f(t, "{'label': <");
  txt_str(t, u.b ? u.b : "", u.n);
  free(u.b);
  txt_f(t, ">, 'enabled': <%s>", fl & MENU_DISABLED ? "false" : "true");
  if (fl & MENU_CHECKED) txt_f(t, ", 'toggle-type': <'checkmark'>, 'toggle-state': <1>");
  txt_f(t, "}");
}
static int menu_count(void) {
  size_t n;
  int k = 1;
  while (tray_line(k, &n)) k++;
  return k - 1;
}
static void menu_node(Txt *t, int id, bool deep) {
  txt_f(t, "(%d, ", id);
  menu_props(t, id);
  txt_f(t, ", ");
  int n = deep && !id ? menu_count() : 0;
  if (!n) txt_f(t, "@av []");
  else txt_f(t, "[");
  for (int k = 1; k <= n; k++) {
    txt_f(t, k > 1 ? ", <" : "<");
    menu_node(t, k, false);
    txt_f(t, ">");
  }
  txt_f(t, n ? "])" : ")");
}

// ---------- 图标 ----------
static const char *app_name(void) { // 程序文件名。kuaw release 装的图标就叫这个
  static char b[256];
  if (!b[0]) {
    char p[1024];
    ssize_t n = readlink("/proc/self/exe", p, sizeof p - 1);
    p[n > 0 ? n : 0] = 0;
    const char *s = strrchr(p, '/');
    snprintf(b, sizeof b, "%s", s ? s + 1 : "kuaw");
  }
  return b;
}
static bool icon_installed(void) {
  const char *home = getenv("HOME");
  const char *const roots[] = {"/usr/share", "/usr/local/share", home};
  for (int i = 0; i < 3; i++) {
    char p[1024];
    snprintf(p, sizeof p, "%s%s/icons/hicolor/256x256/apps/%s.png", roots[i] ? roots[i] : "", i == 2 ? "/.local/share" : "", app_name());
    if (roots[i] && !access(p, R_OK)) return true;
  }
  return false;
}
static const char *drawn_icon(void) { // 没装图标的单文件程序：画一个圆角方块加标题的第一个字。留空的话有的桌面什么都不显示，用户以为没有托盘
  enum { S = 48 };
  if (tray.icon) return tray.icon;
  Txt t = {0};
  txt_f(&t, "[(%d, %d, [", S, S);
  void *sf = G.cairo_image_surface_create(CAIRO_FORMAT_ARGB32_K, S, S), *cr = G.cairo_create(sf);
  fill_box(cr, 0, 0, S, S, 11, 0x2563ebffu, 0, 0);
  size_t n = 0, one = 1;
  const char *l = tray_line(0, &n);
  l = l ? tab_field(l, n, 0, &n) : "";
  while (one < n && ((uint8_t)l[one] & 0xC0) == 0x80) one++;
  if (n) {
    int w = 0, h = 0;
    void *lay = build_pango(cr, l, (uint32_t)one, 30, true, false, 0, false, false, KTA_LEFT);
    G.pango_layout_get_pixel_size(lay, &w, &h);
    G.cairo_set_source_rgba(cr, 1, 1, 1, 1);
    G.cairo_move_to(cr, (S - w) / 2.0, (S - h) / 2.0);
    G.pango_cairo_show_layout(cr, lay);
    G.g_object_unref(lay);
  }
  G.cairo_surface_flush(sf);
  const uint8_t *px = G.cairo_image_surface_get_data(sf);
  int stride = G.cairo_image_surface_get_stride(sf);
  for (int y = 0; y < S; y++)
    for (int x = 0; x < S; x++) { // 规范要的是大端 ARGB、不预乘；cairo 给的是本机字节序、预乘过的
      uint32_t v;
      memcpy(&v, px + y * stride + x * 4, 4);
      uint32_t a = v >> 24, c[3] = {v >> 16 & 255, v >> 8 & 255, v & 255};
      for (int i = 0; i < 3; i++) c[i] = a ? (c[i] * 255 + a / 2) / a : 0;
      txt_f(&t, x || y ? ", %u, %u, %u, %u" : "byte %u, %u, %u, %u", a, c[0], c[1], c[2]);
    }
  txt_f(&t, "])]");
  G.cairo_destroy(cr);
  G.cairo_surface_destroy(sf);
  return tray.icon = t.b;
}

// ---------- 桌面来问 ----------
static const char TRAY_XML[] =
  "<node><interface name='" SNI "'>"
  "<property name='Category' type='s' access='read'/><property name='Id' type='s' access='read'/><property name='Title' type='s' access='read'/>"
  "<property name='Status' type='s' access='read'/><property name='WindowId' type='i' access='read'/><property name='IconName' type='s' access='read'/>"
  "<property name='IconPixmap' type='a(iiay)' access='read'/><property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
  "<property name='ItemIsMenu' type='b' access='read'/><property name='Menu' type='o' access='read'/>"
  "<method name='Activate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
  "<method name='SecondaryActivate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
  "<method name='ContextMenu'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
  "<method name='Scroll'><arg type='i' direction='in'/><arg type='s' direction='in'/></method>"
  "<signal name='NewTitle'/><signal name='NewIcon'/><signal name='NewToolTip'/></interface>"
  "<interface name='" DBUSMENU "'>"
  "<property name='Version' type='u' access='read'/><property name='Status' type='s' access='read'/><property name='TextDirection' type='s' access='read'/><property name='IconThemePath' type='as' access='read'/>"
  "<method name='GetLayout'><arg type='i' direction='in'/><arg type='i' direction='in'/><arg type='as' direction='in'/><arg type='u' direction='out'/><arg type='(ia{sv}av)' direction='out'/></method>"
  "<method name='GetGroupProperties'><arg type='ai' direction='in'/><arg type='as' direction='in'/><arg type='a(ia{sv})' direction='out'/></method>"
  "<method name='GetProperty'><arg type='i' direction='in'/><arg type='s' direction='in'/><arg type='v' direction='out'/></method>"
  "<method name='Event'><arg type='i' direction='in'/><arg type='s' direction='in'/><arg type='v' direction='in'/><arg type='u' direction='in'/></method>"
  "<method name='EventGroup'><arg type='a(isvu)' direction='in'/><arg type='ai' direction='out'/></method>"
  "<method name='AboutToShow'><arg type='i' direction='in'/><arg type='b' direction='out'/></method>"
  "<method name='AboutToShowGroup'><arg type='ai' direction='in'/><arg type='ai' direction='out'/><arg type='ai' direction='out'/></method>"
  "<signal name='LayoutUpdated'><arg type='u'/><arg type='i'/></signal></interface></node>";

static void *tray_prop(void *conn, const char *who, const char *path, const char *iface, const char *name, void **err, void *ud) {
  Txt t = {0};
  size_t n = 0, a = 0, b = 0;
  const char *l = tray_line(0, &n), *title = l ? tab_field(l, n, 0, &a) : "", *tip = l ? tab_field(l, n, 1, &b) : "";
  bool named = icon_installed();
#define IS(s) !strcmp(name, s)
  if (!strcmp(iface, DBUSMENU)) txt_f(&t, "%s", IS("Version") ? "uint32 3" : IS("Status") ? "'normal'" : IS("TextDirection") ? "'ltr'" : "@as []");
  else if (IS("Category")) txt_f(&t, "'ApplicationStatus'");
  else if (IS("Id")) txt_str(&t, app_name(), strlen(app_name()));
  else if (IS("Title")) txt_str(&t, title, a);
  else if (IS("Status")) txt_f(&t, "'Active'");
  else if (IS("WindowId")) txt_f(&t, "0");
  else if (IS("IconName")) txt_str(&t, app_name(), named ? strlen(app_name()) : 0);
  else if (IS("IconPixmap")) {
    const char *p = named ? "@a(iiay) []" : drawn_icon();
    txt_add(&t, p, strlen(p));
  } else if (IS("ToolTip")) {
    txt_f(&t, "('', @a(iiay) [], ");
    txt_str(&t, b ? tip : title, b ? b : a);
    txt_f(&t, ", '')");
  } else if (IS("ItemIsMenu")) txt_f(&t, "false");
  else txt_f(&t, "objectpath '/MenuBar'");
#undef IS
  return txt_done(&t);
}
static void menu_event(void *args) { // (isvu)
  void *id = G.g_variant_get_child_value(args, 0), *what = G.g_variant_get_child_value(args, 1);
  size_t n = 0, fn = 0;
  const char *l = strcmp(G.g_variant_get_string(what, NULL), "clicked") ? NULL : tray_line(G.g_variant_get_int32(id), &n);
  if (l && G.g_variant_get_int32(id) > 0) {
    const char *key = tab_field(l, n, 0, &fn);
    if (!(atoi(tab_field(l, n, 1, &n)) & (MENU_SEP | MENU_DISABLED))) host_emit(EV_TRAY, 0, TRAY_EV_MENU, key, (uint32_t)fn);
  }
  G.g_variant_unref(id);
  G.g_variant_unref(what);
}
static void tray_call(void *conn, const char *who, const char *path, const char *iface, const char *name, void *args, void *inv, void *ud) {
  Txt t = {0};
#define IS(s) !strcmp(name, s)
  if (!strcmp(iface, SNI)) {
    if (IS("Activate")) host_emit(EV_TRAY, 0, TRAY_EV_ACTIVATE, "", 0);
  } else if (IS("GetLayout")) {
    void *id = G.g_variant_get_child_value(args, 0);
    int k = G.g_variant_get_int32(id);
    G.g_variant_unref(id);
    txt_f(&t, "(uint32 %u, ", tray.rev);
    menu_node(&t, k < 0 || k > menu_count() ? 0 : k, true);
    txt_f(&t, ")");
  } else if (IS("GetGroupProperties")) {
    void *ids = G.g_variant_get_child_value(args, 0);
    size_t n = G.g_variant_n_children(ids);
    int all = menu_count(), m = 0;
    txt_f(&t, "(@a(ia{sv}) [");
    for (size_t i = 0; i < (n ? n : (size_t)all + 1); i++) { // 不给编号就是全都要
      int k = (int)i;
      if (n) {
        void *v = G.g_variant_get_child_value(ids, i);
        k = G.g_variant_get_int32(v);
        G.g_variant_unref(v);
      }
      if (k < 0 || k > all) continue;
      txt_f(&t, m++ ? ", (%d, " : "(%d, ", k);
      menu_props(&t, k);
      txt_f(&t, ")");
    }
    txt_f(&t, "],)");
    G.g_variant_unref(ids);
  } else if (IS("GetProperty")) txt_f(&t, "(<''>,)"); // 桌面都用上面那个成批的
  else if (IS("Event")) menu_event(args);
  else if (IS("EventGroup")) {
    void *l = G.g_variant_get_child_value(args, 0);
    for (size_t i = 0; i < G.g_variant_n_children(l); i++) {
      void *e = G.g_variant_get_child_value(l, i);
      menu_event(e);
      G.g_variant_unref(e);
    }
    G.g_variant_unref(l);
    txt_f(&t, "(@ai [],)");
  } else if (IS("AboutToShow")) txt_f(&t, "(false,)");
  else if (IS("AboutToShowGroup")) txt_f(&t, "(@ai [], @ai [])");
#undef IS
  void *r = t.b ? txt_done(&t) : NULL;
  G.g_dbus_method_invocation_return_value(inv, r);
  if (r) G.g_variant_unref(r);
}

// ---------- 找桌面 ----------
static void tray_registered(void *conn, void *res, void *ud) {
  void *e = NULL, *r = G.g_dbus_connection_call_finish(conn, res, &e);
  if (r) G.g_variant_unref(r);
  if (e) G.g_error_free(e);
  if (conn != tray.conn) return; // 等回话的时候托盘又关了
  tray.up = r != NULL;
  tray_answer(tray.up);
}
static void host_appeared(void *conn, const char *name, const char *owner, void *ud) { // 一开始就有，或者面板重启后又回来了
  if (conn != tray.conn) return;
  Txt t = {0};
  const char *me = G.g_dbus_connection_get_unique_name(conn);
  txt_f(&t, "(");
  txt_str(&t, me, strlen(me));
  txt_f(&t, ",)");
  void *a = txt_done(&t);
  // 不能用同步的调用：桌面收到登记后会马上回头来问标题和图标，我们在这儿干等的话谁也回不了谁
  G.g_dbus_connection_call(conn, SNI_HOST, "/StatusNotifierWatcher", SNI_HOST, "RegisterStatusNotifierItem", a, NULL, 0, 3000, NULL, tray_registered, NULL);
  G.g_variant_unref(a);
}
static void host_vanished(void *conn, const char *name, void *ud) { // 没有托盘，或者面板崩了
  if (conn != tray.conn) return;
  tray.up = false;
  tray_answer(false);
  if (g_main_lw.win && !g_main_lw.visible) { // 窗口正藏在托盘里：图标没了，再不放出来用户就找不回它了
    g_main_lw.visible = true;
    G.gtk_widget_set_visible(g_main_lw.win, 1);
  }
}
static void tray_off(void) {
  void *c = tray.conn;
  tray.conn = NULL;
  tray.up = false;
  tray.flags = 0;
  tray_answer(false);
  if (tray.watch) G.g_bus_unwatch_name(tray.watch);
  tray.watch = 0;
  if (c) {
    G.g_dbus_connection_close_sync(c, NULL, NULL);
    G.g_object_unref(c);
  }
  free(tray.spec);
  free(tray.icon);
  tray.spec = tray.icon = NULL;
}
static bool tray_connect(void) {
  static const struct {
    void *call, *get, *set, *pad[8];
  } vt = {(void *)tray_call, (void *)tray_prop, NULL, {0}}; // GDBusInterfaceVTable
  if (!G.g_dbus_address_get_for_bus_sync || !G.g_dbus_connection_new_for_address_sync || !G.g_dbus_connection_close_sync || !G.g_dbus_node_info_new_for_xml || !G.g_dbus_node_info_lookup_interface ||
      !G.g_dbus_connection_register_object || !G.g_dbus_connection_call || !G.g_dbus_connection_call_finish || !G.g_dbus_connection_emit_signal || !G.g_dbus_connection_get_unique_name ||
      !G.g_dbus_method_invocation_return_value || !G.g_bus_watch_name_on_connection || !G.g_bus_unwatch_name || !G.g_variant_parse || !G.g_variant_unref || !G.g_variant_get_child_value ||
      !G.g_variant_n_children || !G.g_variant_get_int32 || !G.g_variant_get_string || !G.g_error_free || !G.cairo_image_surface_get_data || !G.cairo_image_surface_get_stride || !G.cairo_surface_flush)
    return false;
  char *addr = G.g_dbus_address_get_for_bus_sync(2 /* 会话总线 */, NULL, NULL);
  if (!addr) return false;
  tray.conn = G.g_dbus_connection_new_for_address_sync(addr, 1 | 8 /* 客户端认证、连的是总线 */, NULL, NULL, NULL);
  G.g_free(addr);
  if (!tray.conn) return false;
  static void *info; // 一直留着，登记过的对象还指着它
  if (!info) info = G.g_dbus_node_info_new_for_xml(TRAY_XML, NULL);
  bool ok = info && G.g_dbus_connection_register_object(tray.conn, "/StatusNotifierItem", G.g_dbus_node_info_lookup_interface(info, SNI), &vt, NULL, NULL, NULL) &&
            G.g_dbus_connection_register_object(tray.conn, "/MenuBar", G.g_dbus_node_info_lookup_interface(info, DBUSMENU), &vt, NULL, NULL, NULL);
  if (ok) tray.watch = G.g_bus_watch_name_on_connection(tray.conn, SNI_HOST, 0, (void *)host_appeared, (void *)host_vanished, NULL, NULL);
  return ok;
}
static void tray_set(uint32_t req, uint32_t flags, const char *s, uint32_t n) { // 执行 CMD_TRAY
  if (!(flags & TRAY_ENABLE)) {
    tray_off();
    host_emit(EV_REPLY, req, 1, "", 0);
    return;
  }
  bool fresh = !tray.conn;
  tray_answer(false); // 上一次还没等到结果就又改了
  char *old = tray.spec;
  tray.spec = strndup(s, n);
  bool same_title = old && strcspn(old, "\t\n") == strcspn(tray.spec, "\t\n") && !strncmp(old, tray.spec, strcspn(old, "\t\n"));
  free(old);
  if (!same_title) {
    free(tray.icon);
    tray.icon = NULL;
  }
  tray.flags = flags;
  tray.rev++;
  tray.req = req;
  if (fresh) {
    if (!tray_connect()) tray_off();
    return; // 有没有桌面收，等 host_appeared / host_vanished 说
  }
  static const char *const sig[] = {"NewTitle", "NewToolTip", "NewIcon"};
  for (int i = 0; i < (same_title ? 2 : 3); i++) G.g_dbus_connection_emit_signal(tray.conn, NULL, "/StatusNotifierItem", SNI, sig[i], NULL, NULL);
  Txt t = {0};
  txt_f(&t, "(uint32 %u, 0)", tray.rev);
  void *a = txt_done(&t);
  G.g_dbus_connection_emit_signal(tray.conn, NULL, "/MenuBar", DBUSMENU, "LayoutUpdated", a, NULL);
  G.g_variant_unref(a);
  tray_answer(tray.up);
}
