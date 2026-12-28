// Linux 读屏（Orca 等）：把我们自己画的内容报给无障碍总线（AT-SPI 2）。只被 linux.c 包含。
//
// 窗口、右键菜单、正在编辑的输入框是真的 GTK 控件，GTK 自己会报，光标移动、逐字朗读都由它管，所以不能关掉它那套另起炉灶。
// 我们只报自己画的节点：在 GTK 的树里放一个 GtkAtSpiSocket（GTK 4.14 起有，意思是“这底下接一棵别人的树”，WebKitGTK 也这么用），指到这里登记的对象。
// 更老的 GTK 上没有它，读屏只看得到窗口标题和正在编辑的输入框。
//
// 角色和状态的编号对照、要回答哪些方法、事件的写法，改写自 Raven 的 src/platform/atspi.c
// （https://github.com/oscar-soirey/Raven，Copyright 2026 Oscar Soirey，Apache License 2.0，全文见根目录 NOTICE）。
// 2026-12-28 改动：libdbus 换成 GIO，换成我们自己的节点，不再自己登记成一个应用，而是接到 GTK 的树下。
#pragma once
#include "dbus.h"
#define AX_BASE "/org/a11y/atspi/accessible"
#define AX_I "org.a11y.atspi."

static struct {
  void *conn, *info; // conn：我们自己在无障碍总线上的连接
  bool seen;     // 有人来问过。没开读屏的机器上一直是 false，不算也不发任何通知
  unsigned tick; // 攒着的那次通知
} ax;

static const char AX_XML[] =
  "<node><interface name='" AX_I "Accessible'>"
  "<property name='Name' type='s' access='read'/><property name='Description' type='s' access='read'/><property name='HelpText' type='s' access='read'/><property name='Locale' type='s' access='read'/>"
  "<property name='AccessibleId' type='s' access='read'/><property name='Parent' type='(so)' access='read'/><property name='ChildCount' type='i' access='read'/>"
  "<method name='GetChildAtIndex'><arg type='i' direction='in'/><arg type='(so)' direction='out'/></method>"
  "<method name='GetChildren'><arg type='a(so)' direction='out'/></method><method name='GetIndexInParent'><arg type='i' direction='out'/></method>"
  "<method name='GetRelationSet'><arg type='a(ua(so))' direction='out'/></method><method name='GetRole'><arg type='u' direction='out'/></method>"
  "<method name='GetRoleName'><arg type='s' direction='out'/></method><method name='GetLocalizedRoleName'><arg type='s' direction='out'/></method>"
  "<method name='GetState'><arg type='au' direction='out'/></method><method name='GetAttributes'><arg type='a{ss}' direction='out'/></method>"
  "<method name='GetApplication'><arg type='(so)' direction='out'/></method><method name='GetInterfaces'><arg type='as' direction='out'/></method></interface>"
  "<interface name='" AX_I "Component'>"
  "<method name='Contains'><arg type='i' direction='in'/><arg type='i' direction='in'/><arg type='u' direction='in'/><arg type='b' direction='out'/></method>"
  "<method name='GetAccessibleAtPoint'><arg type='i' direction='in'/><arg type='i' direction='in'/><arg type='u' direction='in'/><arg type='(so)' direction='out'/></method>"
  "<method name='GetExtents'><arg type='u' direction='in'/><arg type='(iiii)' direction='out'/></method><method name='GetPosition'><arg type='u' direction='in'/><arg type='i' direction='out'/><arg type='i' direction='out'/></method>"
  "<method name='GetSize'><arg type='i' direction='out'/><arg type='i' direction='out'/></method><method name='GetLayer'><arg type='u' direction='out'/></method><method name='GetMDIZOrder'><arg type='n' direction='out'/></method>"
  "<method name='GrabFocus'><arg type='b' direction='out'/></method><method name='GetAlpha'><arg type='d' direction='out'/></method>"
  "<method name='ScrollTo'><arg type='u' direction='in'/><arg type='b' direction='out'/></method></interface>"
  "<interface name='" AX_I "Action'><property name='NActions' type='i' access='read'/>"
  "<method name='GetDescription'><arg type='i' direction='in'/><arg type='s' direction='out'/></method><method name='GetName'><arg type='i' direction='in'/><arg type='s' direction='out'/></method>"
  "<method name='GetLocalizedName'><arg type='i' direction='in'/><arg type='s' direction='out'/></method><method name='GetKeyBinding'><arg type='i' direction='in'/><arg type='s' direction='out'/></method>"
  "<method name='GetActions'><arg type='a(sss)' direction='out'/></method><method name='DoAction'><arg type='i' direction='in'/><arg type='b' direction='out'/></method></interface>"
  "<interface name='" AX_I "Text'><property name='CharacterCount' type='i' access='read'/><property name='CaretOffset' type='i' access='read'/>"
  "<method name='GetText'><arg type='i' direction='in'/><arg type='i' direction='in'/><arg type='s' direction='out'/></method>"
  "<method name='GetStringAtOffset'><arg type='i' direction='in'/><arg type='u' direction='in'/><arg type='s' direction='out'/><arg type='i' direction='out'/><arg type='i' direction='out'/></method>"
  "<method name='GetTextAtOffset'><arg type='i' direction='in'/><arg type='u' direction='in'/><arg type='s' direction='out'/><arg type='i' direction='out'/><arg type='i' direction='out'/></method>"
  "<method name='GetCharacterAtOffset'><arg type='i' direction='in'/><arg type='i' direction='out'/></method><method name='GetNSelections'><arg type='i' direction='out'/></method>"
  "<method name='GetAttributeRun'><arg type='i' direction='in'/><arg type='b' direction='in'/><arg type='a{ss}' direction='out'/><arg type='i' direction='out'/><arg type='i' direction='out'/></method>"
  "<method name='GetDefaultAttributes'><arg type='a{ss}' direction='out'/></method>"
  "<method name='GetCharacterExtents'><arg type='i' direction='in'/><arg type='u' direction='in'/><arg type='i' direction='out'/><arg type='i' direction='out'/><arg type='i' direction='out'/><arg type='i' direction='out'/></method>"
  "<method name='GetRangeExtents'><arg type='i' direction='in'/><arg type='i' direction='in'/><arg type='u' direction='in'/><arg type='i' direction='out'/><arg type='i' direction='out'/><arg type='i' direction='out'/><arg type='i' direction='out'/></method></interface>"
  "<interface name='" AX_I "Socket'><method name='Embedded'><arg type='s' direction='in'/></method></interface>"
  "<interface name='" AX_I "Cache'><method name='GetItems'><arg type='a((so)(so)(so)iiassusau)' direction='out'/></method></interface></node>";

// ---------- 哪个对象是哪个节点 ----------
// w0、w1…是每个窗口的根，n12 是 12 号节点。节点编号全应用唯一，所以路径里不带窗口：面板搬到别的窗口，对象不变
static void ax_refresh(void) { // 当前窗口的节点清单，画面变过才重新收集
  LxWin *m = lw();
  if (!m->ax_stale) return;
  m->ax_stale = false;
  core_ax_free(m->ax, m->ax_n);
  m->ax_n = core_ax_collect(&m->ax);
  for (uint32_t i = 0; i < m->ax_n; i++)
    if (g_field && m->ax[i].id == g_field) { // 正在编辑的这个由 GTK 的输入框控件去报，不然会念两遍
      free(m->ax[i].label), free(m->ax[i].value), free(m->ax[i].hint);
      memmove(&m->ax[i], &m->ax[i + 1], (--m->ax_n - i) * sizeof *m->ax);
      break;
    }
}
/** 切到对象所在的窗口。true = 有这个对象；*it 是它的节点，窗口的根没有节点，给 NULL */
static bool ax_go(const char *node, AxItem **it) {
  *it = NULL;
  if (!node || (node[0] != 'w' && node[0] != 'n')) return false;
  uint32_t id = (uint32_t)strtoul(node + 1, NULL, 10);
  if (node[0] == 'w') {
    if (!core_win_use(id) || !g_area) return false;
    ax_refresh();
    return true;
  }
  for (uint32_t w = 0; w < KWIN_MAX; w++) {
    if (!core_win_use(w) || !g_area) continue;
    ax_refresh();
    for (uint32_t i = 0; i < lw()->ax_n; i++)
      if (lw()->ax[i].id == id) {
        *it = &lw()->ax[i];
        return true;
      }
  }
  return false;
}
static void ax_ref(Txt *t, const AxItem *it) { // 当前窗口里的一个对象；NULL = 窗口的根
  txt_f(t, "('%s', objectpath '" AX_BASE "/%c%u')", G.g_dbus_connection_get_unique_name(ax.conn), it ? 'n' : 'w', it ? it->id : core_win());
}
static void ax_box(const AxItem *it, uint32_t type, int b[4]) { // type：0 屏幕，1 窗口，2 父对象。Wayland 上程序不知道自己在屏幕哪里，GTK 也一律按窗口给
  double dx = 0, dy = 0;
  if (type != 2 && G.gtk_widget_translate_coordinates) G.gtk_widget_translate_coordinates(g_sizer, g_win, 0, 0, &dx, &dy); // 自绘标题栏的高度
  b[0] = (int)lround(dx + (it ? it->x : 0)), b[1] = (int)lround(dy + (it ? it->y : 0));
  b[2] = it ? (int)ceilf(it->w) : (int)g_win_w, b[3] = it ? (int)ceilf(it->h) : (int)g_win_h;
}
static uint32_t ax_role(const AxItem *it, const char **name) {
  static const struct { uint32_t n; const char *name; } R[] = {{39, "panel"}, {29, "label"}, {43, "push button"}, {79, "entry"}, {27, "image"}, {50, "separator"}, {40, "password text"}, {61, "text"}, {60, "terminal"}};
  int k = !it ? 0 : it->role == AX_TEXT ? 1 : it->role == AX_BUTTON ? 2 : it->role == AX_IMAGE ? 4 : it->role == AX_SPLITTER ? 5 : it->pass ? 6 : g_nodes[it->id].kind == K_SURFACE ? 8 : it->multi ? 7 : 3;
  *name = R[k].name;
  return R[k].n;
}
static bool ax_acts(const AxItem *it) { return it && (it->role == AX_BUTTON || it->role == AX_INPUT); }

// ---------- 文字：位置都按字数算，不是字节 ----------
static int u8_count(const char *s) {
  int n = 0;
  for (; *s; s++) n += ((uint8_t)*s & 0xC0) != 0x80;
  return n;
}
static const char *u8_at(const char *s, int i) {
  for (; *s && i > 0; i--)
    do s++;
    while (((uint8_t)*s & 0xC0) == 0x80);
  return s;
}
static void ax_piece(Txt *t, const char *s, int at, uint32_t unit) { // 第 at 个字所在的那一段。unit：0 字，1 词，其余按行
  int all = u8_count(s), a = at < 0 ? 0 : at > all ? all : at, b = a;
  if (unit == 0) b += b < all;
  else {
    const char *stop = unit == 1 ? " \t\n" : "\n";
    while (a > 0 && !strchr(stop, *u8_at(s, a - 1))) a--;
    while (b < all && !strchr(stop, *u8_at(s, b))) b++;
    b += b < all; // 连分隔的那个字符一起，读屏靠它知道这一行到头了
  }
  const char *p = u8_at(s, a);
  txt_str(t, p, (size_t)(u8_at(s, b) - p));
  txt_f(t, ", %d, %d", a, b);
}

// ---------- 读屏来问 ----------
static void *ax_prop(void *conn, const char *who, const char *path, const char *iface, const char *name, void **err, void *ud) {
  IN_WIN(core_win());
  AxItem *it;
  Txt t = {0};
  if (!ax_go(strrchr(path, '/') + 1, &it)) return NULL;
#define IS(s) !strcmp(name, s)
  if (IS("Name")) txt_str(&t, it ? it->label : "", it ? strlen(it->label) : 0);
  else if (IS("Description") || IS("HelpText")) txt_str(&t, it && strcmp(it->hint, it->label) ? it->hint : "", it && strcmp(it->hint, it->label) ? strlen(it->hint) : 0); // 没写标签的输入框拿提示语当名字，不再念第二遍
  else if (IS("AccessibleId")) txt_f(&t, "'%s'", strrchr(path, '/') + 1);
  else if (IS("ChildCount")) txt_f(&t, "%u", it ? 0 : lw()->ax_n);
  else if (IS("Parent")) {
    const char *up = lw()->ax_up ? lw()->ax_up : "('', objectpath '/org/a11y/atspi/null')";
    if (it) ax_ref(&t, NULL);
    else txt_add(&t, up, strlen(up));
  } else if (IS("NActions")) txt_f(&t, "%d", ax_acts(it));
  else if (IS("CharacterCount") || IS("CaretOffset")) txt_f(&t, "%d", it ? u8_count(it->value) : 0);
  else txt_f(&t, "''");
#undef IS
  return txt_done(&t);
}
static int32_t ax_arg(void *args, size_t i, bool uns) {
  void *v = G.g_variant_get_child_value(args, i);
  int32_t n = uns ? (int32_t)G.g_variant_get_uint32(v) : G.g_variant_get_int32(v);
  G.g_variant_unref(v);
  return n;
}
static void ax_call(void *conn, const char *who, const char *path, const char *iface, const char *name, void *args, void *inv, void *ud) {
  IN_WIN(core_win());
  AxItem *it;
  Txt t = {0};
  bool press = false;
  int b[4];
  const char *rn, *end = ",)"; // 只有一个返回值时要多写个逗号，不然不算元组
  if (!strcmp(name, "GetItems")) { // 一次取走全部对象的捷径。给空的，让它一个个来问；整个不做的话，每个读屏软件都会打一行警告
    txt_f(&t, "(@a((so)(so)(so)iiassusau) [],)");
    void *r = txt_done(&t);
    G.g_dbus_method_invocation_return_value(inv, r);
    G.g_variant_unref(r);
    return;
  }
  if (!ax_go(strrchr(path, '/') + 1, &it)) {
    G.g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownObject", "这个节点已经没了");
    return;
  }
#define IS(s) !strcmp(name, s)
  if (IS("Embedded")) { // GTK 告诉我们接在它的哪个对象下面
    void *p = G.g_variant_get_child_value(args, 0);
    Txt up = {0};
    txt_f(&up, "('%s', objectpath '%s')", who, G.g_variant_get_string(p, NULL));
    G.g_variant_unref(p);
    free(lw()->ax_up);
    lw()->ax_up = up.b;
    G.g_dbus_method_invocation_return_value(inv, NULL);
    return;
  }
  ax.seen = true;
  txt_f(&t, "(");
  if (IS("GetChildren")) {
    txt_f(&t, "@a(so) [");
    for (uint32_t i = 0; !it && i < lw()->ax_n; i++) {
      if (i) txt_f(&t, ", ");
      ax_ref(&t, &lw()->ax[i]);
    }
    txt_f(&t, "]");
  } else if (IS("GetChildAtIndex")) {
    int k = ax_arg(args, 0, false);
    if (!it && k >= 0 && (uint32_t)k < lw()->ax_n) ax_ref(&t, &lw()->ax[k]);
    else txt_f(&t, "('', objectpath '/org/a11y/atspi/null')");
  } else if (IS("GetIndexInParent")) txt_f(&t, "%d", it ? (int)(it - lw()->ax) : 0);
  else if (IS("GetRelationSet")) txt_f(&t, "@a(ua(so)) []");
  else if (IS("GetRole")) txt_f(&t, "uint32 %u", ax_role(it, &rn));
  else if (IS("GetRoleName") || IS("GetLocalizedRoleName")) ax_role(it, &rn), txt_f(&t, "'%s'", rn);
  else if (IS("GetState")) {
    uint32_t s = 1u << 8 | 1u << 24 | 1u << 25 | 1u << 30; // 可用、能响应、露出来了、可见
    if (it && it->role == AX_INPUT) s |= 1u << 7 | 1u << 11 | (it->focused ? 1u << 12 : 0) | (it->multi ? 1u << 17 : 1u << 26); // 能改、能得到焦点、有焦点、多行 / 单行
    txt_f(&t, "[uint32 %u, 0]", s);
  } else if (IS("GetAttributes") || IS("GetDefaultAttributes")) txt_f(&t, "%s", !strcmp(iface, AX_I "Accessible") ? "{'toolkit': 'kuaw'}" : "@a{ss} {}");
  else if (IS("GetApplication")) { // 我们算在 GTK 登记的那个应用里
    const char *up = lw()->ax_up;
    txt_f(&t, "(%.*s, objectpath '" AX_BASE "/root')", up ? (int)strcspn(up + 1, ",") : 2, up ? up + 1 : "''");
  } else if (IS("GetInterfaces")) txt_f(&t, "['" AX_I "Accessible', '" AX_I "Component'%s%s]", ax_acts(it) ? ", '" AX_I "Action'" : "", it && it->role == AX_INPUT ? ", '" AX_I "Text'" : "");
  else if (IS("GetExtents")) ax_box(it, (uint32_t)ax_arg(args, 0, true), b), txt_f(&t, "(%d, %d, %d, %d)", b[0], b[1], b[2], b[3]);
  else if (IS("GetPosition")) end = ")", ax_box(it, (uint32_t)ax_arg(args, 0, true), b), txt_f(&t, "%d, %d", b[0], b[1]);
  else if (IS("GetSize")) end = ")", ax_box(it, 1, b), txt_f(&t, "%d, %d", b[2], b[3]);
  else if (IS("GetCharacterExtents")) end = ")", ax_box(it, (uint32_t)ax_arg(args, 1, true), b), txt_f(&t, "%d, %d, %d, %d", b[0], b[1], b[2], b[3]);
  else if (IS("GetRangeExtents")) end = ")", ax_box(it, (uint32_t)ax_arg(args, 2, true), b), txt_f(&t, "%d, %d, %d, %d", b[0], b[1], b[2], b[3]);
  else if (IS("Contains") || IS("GetAccessibleAtPoint")) {
    int x = ax_arg(args, 0, false), y = ax_arg(args, 1, false);
    uint32_t type = (uint32_t)ax_arg(args, 2, true);
    const AxItem *hit = NULL;
    for (uint32_t i = 0; i < lw()->ax_n; i++) { // 后面的画在上面
      ax_box(&lw()->ax[i], type, b);
      if (x >= b[0] && y >= b[1] && x < b[0] + b[2] && y < b[1] + b[3] && (!it || it == &lw()->ax[i])) hit = &lw()->ax[i];
    }
    if (IS("Contains")) txt_f(&t, "%s", hit || !it ? "true" : "false");
    else ax_ref(&t, hit);
  } else if (IS("GetLayer")) txt_f(&t, "uint32 3");
  else if (IS("GetMDIZOrder")) txt_f(&t, "int16 0");
  else if (IS("GetAlpha")) txt_f(&t, "1.0");
  else if (IS("ScrollTo")) txt_f(&t, "false");
  else if (IS("GrabFocus")) press = it && it->role == AX_INPUT, txt_f(&t, "%s", press ? "true" : "false");
  else if (IS("DoAction")) press = ax_acts(it) && ax_arg(args, 0, false) == 0, txt_f(&t, "%s", press ? "true" : "false");
  else if (IS("GetName") || IS("GetLocalizedName")) txt_f(&t, "'%s'", it && it->role == AX_INPUT ? "activate" : "click");
  else if (IS("GetActions")) txt_f(&t, ax_acts(it) ? "[('%s', '', '')]" : "@a(sss) []", it && it->role == AX_INPUT ? "activate" : "click");
  else if (IS("GetText")) {
    const char *s = it ? it->value : "";
    int from = ax_arg(args, 0, false), to = ax_arg(args, 1, false);
    const char *p = u8_at(s, from), *q = to < 0 ? s + strlen(s) : u8_at(s, to);
    txt_str(&t, p, q > p ? (size_t)(q - p) : 0);
  } else if (IS("GetStringAtOffset") || IS("GetTextAtOffset")) {
    uint32_t unit = (uint32_t)ax_arg(args, 1, true);
    end = ")";
    ax_piece(&t, it ? it->value : "", ax_arg(args, 0, false), IS("GetTextAtOffset") && unit == 2 ? 1 : unit); // 两个方法的编号只差在“词”有两种
  } else if (IS("GetCharacterAtOffset")) {
    const uint8_t *p = (const uint8_t *)u8_at(it ? it->value : "", ax_arg(args, 0, false));
    uint32_t c = p[0] < 0x80 ? p[0] : p[0] < 0xE0 ? p[0] & 31u : p[0] < 0xF0 ? p[0] & 15u : p[0] & 7u;
    for (int i = 1; p[0] >= 0xC0 && (p[i] & 0xC0) == 0x80; i++) c = c << 6 | (p[i] & 63u);
    txt_f(&t, "%u", c);
  } else if (IS("GetNSelections")) txt_f(&t, "0");
  else if (IS("GetAttributeRun")) end = ")", txt_f(&t, "@a{ss} {}, 0, %d", it ? u8_count(it->value) : 0);
  else txt_f(&t, "''"); // GetDescription、GetKeyBinding
  txt_f(&t, "%s", end);
#undef IS
  uint32_t id = it ? it->id : 0; // 按下去之后清单会重建，it 就不能用了
  void *r = txt_done(&t);
  G.g_dbus_method_invocation_return_value(inv, r);
  if (r) G.g_variant_unref(r);
  if (press && core_ax_press(id)) lx_relayout();
}
static const struct {
  void *call, *get, *set, *pad[8];
} AX_VT = {(void *)ax_call, (void *)ax_prop, NULL, {0}}; // GDBusInterfaceVTable
static char **ax_enumerate(void *conn, const char *who, const char *path, void *ud) { return NULL; } // 清单随时在变，不列；直接问哪个就答哪个
static void **ax_introspect(void *conn, const char *who, const char *path, const char *node, void *ud) {
  static const char *const names[] = {AX_I "Accessible", AX_I "Component", AX_I "Action", AX_I "Text", AX_I "Socket"};
  IN_WIN(core_win());
  AxItem *it;
  if (!ax_go(node, &it)) return NULL;
  void **out = G.g_malloc0(6 * sizeof *out);
  int n = 0;
  for (int i = 0; i < 5; i++)
    if (i < 2 || (i == 2 && ax_acts(it)) || (i == 3 && it && it->role == AX_INPUT) || (i == 4 && !it)) out[n++] = G.g_dbus_interface_info_ref(G.g_dbus_node_info_lookup_interface(ax.info, names[i]));
  return out;
}
static const void *ax_dispatch(void *conn, const char *who, const char *path, const char *iface, const char *node, void **out, void *ud) {
  IN_WIN(core_win());
  AxItem *it;
  return ax_go(node, &it) ? &AX_VT : NULL;
}

// ---------- 变了要通知：读屏软件会把问过的东西记下来，不通知它就一直念旧的 ----------
static void ax_event(const AxItem *it, uint32_t id, const char *member, const char *what, int a, int b, Txt *any) { // it 为 NULL 且 id 为 0：窗口的根
  char path[64];
  Txt t = {0};
  if (it || id) snprintf(path, sizeof path, AX_BASE "/n%u", it ? it->id : id);
  else snprintf(path, sizeof path, AX_BASE "/w%u", core_win());
  txt_f(&t, "('%s', %d, %d, <", what, a, b);
  if (any) txt_add(&t, any->b, any->n), free(any->b);
  else txt_f(&t, "0");
  txt_f(&t, ">, @a{sv} {})");
  void *v = txt_done(&t);
  G.g_dbus_connection_emit_signal(ax.conn, NULL, path, AX_I "Event.Object", member, v, NULL);
  G.g_variant_unref(v);
}
static uint32_t ax_hash(const char *s) {
  uint32_t h = 2166136261u;
  for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
  return h;
}
static int ax_notify(void *ud) { // 和上次说过的比一比，只说变了的
  ax.tick = 0;
  IN_WIN(core_win());
  EACH_WIN(i) {
    if (!g_area) continue;
    ax_refresh();
    LxWin *m = lw();
    AxSaid *now = calloc(m->ax_n + 1, sizeof *now);
    for (uint32_t k = 0; k < m->ax_n; k++) now[k] = (AxSaid){.id = m->ax[k].id, .label = ax_hash(m->ax[k].label), .value = ax_hash(m->ax[k].value), .focused = m->ax[k].focused};
    for (uint32_t k = 0; k < m->ax_said_n; k++) { // 没了的
      uint32_t j = 0;
      while (j < m->ax_n && now[j].id != m->ax_said[k].id) j++;
      if (j < m->ax_n) continue;
      Txt who = {0};
      txt_f(&who, "('%s', objectpath '" AX_BASE "/n%u')", G.g_dbus_connection_get_unique_name(ax.conn), m->ax_said[k].id);
      ax_event(NULL, 0, "ChildrenChanged", "remove", (int)k, 0, &who);
    }
    for (uint32_t k = 0; k < m->ax_n; k++) {
      uint32_t j = 0;
      while (j < m->ax_said_n && m->ax_said[j].id != now[k].id) j++;
      const AxSaid *old = j < m->ax_said_n ? &m->ax_said[j] : NULL;
      Txt any = {0};
      if (!old) ax_ref(&any, &m->ax[k]), ax_event(NULL, 0, "ChildrenChanged", "add", (int)k, 0, &any);
      else if (old->label != now[k].label) txt_str(&any, m->ax[k].label, strlen(m->ax[k].label)), ax_event(&m->ax[k], 0, "PropertyChange", "accessible-name", 0, 0, &any);
      if (old && old->value != now[k].value) any = (Txt){0}, txt_str(&any, m->ax[k].value, strlen(m->ax[k].value)), ax_event(&m->ax[k], 0, "TextChanged", "insert", 0, u8_count(m->ax[k].value), &any);
      if (now[k].focused != (old && old->focused)) ax_event(&m->ax[k], 0, "StateChanged", "focused", now[k].focused, 0, NULL);
    }
    free(m->ax_said);
    m->ax_said = now;
    m->ax_said_n = m->ax_n;
  }
  return 0;
}
static void ax_changed(void) { // 排版或重画之后调。连着变也最多 100 毫秒说一次
  if (!ax.conn) return;
  IN_WIN(core_win());
  EACH_WIN(i) lw()->ax_stale = true;
  if (ax.seen && !ax.tick) ax.tick = G.g_timeout_add(100, ax_notify, NULL);
}

// ---------- 接到 GTK 的树上 ----------
static void *ax_first_child(void *self) { // GtkAccessibleInterface.get_first_accessible_child：画布底下就是我们那棵树
  IN_WIN(core_win());
  EACH_WIN(i)
    if (g_sizer == self) return lw()->ax_socket ? G.g_object_ref(lw()->ax_socket) : NULL;
  return NULL;
}
static void ax_iface_init(void *iface, void *ud) { ((void **)iface)[2 + 3] = (void *)ax_first_child; } // 前两格是 GTypeInterface，第 4 个方法
/** 和 gtk_drawing_area_new 一样，只是能在底下接一棵读屏的树 */
static void *ax_area_new(void) {
  static size_t type;
  if (!type && G.gtk_at_spi_socket_new && G.gtk_accessible_get_type && G.gtk_accessible_set_accessible_parent && G.gtk_drawing_area_get_type && G.g_type_query && G.g_type_register_static_simple && G.g_type_add_interface_static && G.g_object_new) {
    struct { size_t type; const char *name; unsigned cls, inst; } q = {0}; // GTypeQuery
    size_t up = G.gtk_drawing_area_get_type();
    G.g_type_query(up, &q);
    type = G.g_type_register_static_simple(up, "KuawArea", q.cls, NULL, q.inst, NULL, 0);
    static const struct { void *init, *fini, *data; } info = {(void *)ax_iface_init, NULL, NULL}; // GInterfaceInfo
    if (type) G.g_type_add_interface_static(type, G.gtk_accessible_get_type(), &info);
  }
  return type ? G.g_object_new(type, NULL) : G.gtk_drawing_area_new();
}
static void *ax_text_new(void) { // 和 gtk_text_new 一样，只是读屏看得到。GTK 默认把它藏起来，以为外面总有个 GtkEntry 包着替它报
  return G.gtk_text_get_type && G.g_object_new ? G.g_object_new(G.gtk_text_get_type(), "accessible-role", GTK_ACCESSIBLE_ROLE_TEXT_BOX_K, NULL) : G.gtk_text_new();
}
static void ax_attach(void) { // 当前窗口
  if (!ax.conn || !g_sizer || lw()->ax_socket) return;
  char path[64];
  void *e = NULL;
  lw()->ax_stale = true;
  snprintf(path, sizeof path, AX_BASE "/w%u", core_win());
  lw()->ax_socket = G.gtk_at_spi_socket_new(G.g_dbus_connection_get_unique_name(ax.conn), path, &e);
  if (e) G.g_error_free(e); // GTK 自己的读屏没开（GTK_A11Y=none，或者没有无障碍总线）
  if (lw()->ax_socket) G.gtk_accessible_set_accessible_parent(lw()->ax_socket, g_sizer, NULL);
}
static void ax_detach(LxWin *m) { // 窗口要关了
  if (m->ax_socket) G.g_object_unref(m->ax_socket);
  core_ax_free(m->ax, m->ax_n);
  free(m->ax_up);
  free(m->ax_said);
}
static void ax_connected(void *src, void *res, void *ud) {
  static const struct {
    void *call, *get, *set, *pad[8];
  } cache = {(void *)ax_call, NULL, NULL, {0}};
  static const struct {
    void *enumerate, *introspect, *dispatch, *pad[8];
  } vt = {(void *)ax_enumerate, (void *)ax_introspect, (void *)ax_dispatch, {0}}; // GDBusSubtreeVTable
  void *e = NULL, *c = G.g_dbus_connection_new_for_address_finish(res, &e);
  if (e) G.g_error_free(e);
  if (!c) return;
  ax.info = G.g_dbus_node_info_new_for_xml(AX_XML, NULL);
  if (!ax.info || !G.g_dbus_connection_register_subtree(c, AX_BASE, &vt, 1 /* 没列出来的也来问我们 */, NULL, NULL, NULL)) return;
  G.g_dbus_connection_register_object(c, "/org/a11y/atspi/cache", G.g_dbus_node_info_lookup_interface(ax.info, AX_I "Cache"), &cache, NULL, NULL, NULL);
  ax.conn = c;
  IN_WIN(core_win());
  EACH_WIN(i) ax_attach();
}
static void ax_connect(const char *addr) { G.g_dbus_connection_new_for_address(addr, 1 | 8, NULL, NULL, ax_connected, NULL); }
static void ax_addr(void *conn, void *res, void *ud) {
  void *e = NULL, *r = G.g_dbus_connection_call_finish(conn, res, &e);
  if (e) G.g_error_free(e); // 没装 at-spi2-core
  if (!r) return;
  void *s = G.g_variant_get_child_value(r, 0);
  ax_connect(G.g_variant_get_string(s, NULL));
  G.g_variant_unref(s);
  G.g_variant_unref(r);
}
static void ax_session(void *src, void *res, void *ud) {
  void *e = NULL, *c = G.g_bus_get_finish(res, &e);
  if (e) G.g_error_free(e);
  if (c) G.g_dbus_connection_call(c, "org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus", "GetAddress", NULL, NULL, 0, 5000, NULL, ax_addr, NULL);
}
static void ax_start(void) { // 主窗口建好之后调。全程不等，慢的总线不会拖慢启动
  const char *off = getenv("GTK_A11Y"), *addr = getenv("AT_SPI_BUS_ADDRESS");
  if ((off && !strcmp(off, "none")) || !G.gtk_at_spi_socket_new || !G.g_dbus_connection_new_for_address || !G.g_dbus_connection_new_for_address_finish || !G.g_dbus_connection_register_subtree || !G.g_dbus_connection_register_object || !G.g_dbus_connection_emit_signal ||
      !G.g_bus_get || !G.g_bus_get_finish || !G.g_malloc0 || !G.g_dbus_interface_info_ref || !G.g_dbus_node_info_new_for_xml || !G.g_dbus_node_info_lookup_interface || !G.g_dbus_method_invocation_return_value ||
      !G.g_dbus_method_invocation_return_dbus_error || !G.g_variant_parse || !G.g_variant_get_uint32 || !G.g_variant_get_int32 || !G.g_timeout_add || !G.g_object_ref)
    return;
  if (addr && *addr) ax_connect(addr);
  else G.g_bus_get(2, NULL, ax_session, NULL);
}
