// tray.h、hotkey.h、atspi.h 共用：连会话总线、拼要发出去的内容。走 GTK 已经带进来的 GIO，不加依赖。
#pragma once
#include <stdarg.h>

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
    if (s[i] == '\n') txt_add(t, "\\n", 2);
    else if ((uint8_t)s[i] < 32) txt_add(t, " ", 1);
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
    fprintf(stderr, "D-Bus 内容拼错了: %.200s\n", t->b);
    G.g_error_free(e);
  }
  free(t->b);
  *t = (Txt){0};
  return v;
}

/** 自己开一条连接，用完要 close + unref。缺函数或者没有总线都返回 NULL。不用 GTK 那条：我们要能单独断开它 */
static void *bus_open(void) {
  if (!G.g_dbus_address_get_for_bus_sync || !G.g_dbus_connection_new_for_address_sync || !G.g_dbus_connection_close_sync || !G.g_dbus_connection_call || !G.g_dbus_connection_call_finish ||
      !G.g_dbus_connection_get_unique_name || !G.g_variant_parse || !G.g_variant_unref || !G.g_variant_get_child_value || !G.g_variant_n_children || !G.g_variant_get_string || !G.g_error_free)
    return NULL;
  char *addr = G.g_dbus_address_get_for_bus_sync(2 /* 会话总线 */, NULL, NULL);
  void *c = addr ? G.g_dbus_connection_new_for_address_sync(addr, 1 | 8 /* 客户端认证、连的是总线 */, NULL, NULL, NULL) : NULL;
  G.g_free(addr);
  return c;
}
