#include "internal.h"
#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
#endif

// 每个窗口有自己的一套系统输入框，下面这几个和 g_field 一样都是当前窗口的
#define dressed (g_kw->dressed)
#define dressed_mode (g_kw->dressed_mode)
#define dress (g_kw->dress)
static bool muted; // 程序在改控件，不算用户输入

static void keep(Node *n, const char *s, uint32_t len) {
  char *t = malloc(len + 1);
  if (len) memcpy(t, s, len);
  t[len] = 0;
  free(n->text);
  n->text = t;
  n->len = len;
}
static void set_control(const char *s, uint32_t n) {
  muted = true;
  plat_edit_set(s, n);
  muted = false;
}
void field_changed(void) {
  if (!g_field || muted || plat_edit_composing()) return; // 半截拼音不外传
  uint32_t n;
  char *s = plat_edit_get(&n);
  Node *f = &g_nodes[g_field];
  if (f->len != n || memcmp(f->text ? f->text : "", s, n)) {
    keep(f, s, n);
    host_emit(EV_INPUT, g_field, ++f->seq, s, n);
    if (g_field_veiled) core_notify_damage(g_field); // 遮着的时候文字是自己画的
  }
  free(s);
}
void field_text(uint32_t id, const char *s, uint32_t n, uint32_t ack) {
  static int off = -1;
  if (off < 0) off = getenv("KUAW_NOACK") != NULL; // 对照组：关掉检查，看会不会吞字
  Node *k = &g_nodes[id];
  bool mine = id == g_field;
  // 正在拼音就不动；没在拼音，也要看对方写这个值时有没有见过最新一次编辑，没见过就是旧值，丢掉
  if (!off && ack != ACK_FORCE && ((mine && plat_edit_composing()) || ack != k->seq)) return;
  if (!k->text || k->len != n || memcmp(k->text, s, n)) keep(k, s, n);
  if (mine) {
    uint32_t m;
    char *now = plat_edit_get(&m);
    bool half = plat_edit_composing();
    if (half) {
      muted = true;
      plat_edit_end_composition(false);
      muted = false;
    }
    if (half || m != n || memcmp(now, s, n)) set_control(k->text, n);
    free(now);
  }
  core_notify_damage(id);
}
void field_hint(uint32_t id) {
  if (id != g_field) return;
  memset(&dress, 0xff, sizeof dress);
  field_sync();
}
void field_leave(bool commit) {
  if (!g_field) return;
  if (plat_edit_composing()) {
    muted = !commit;
    plat_edit_end_composition(commit);
    muted = false;
  }
  if (commit) field_changed();
  uint32_t id = g_field;
  g_field = 0;
  g_field_veiled = false;
  plat_edit_hide();
  if (commit) core_notify_damage(id);
}
void field_sync(void) {
#ifdef KUAW_WITH_EXT
  kuaw_ext_ui_sync();
#endif
  core_surface_sync();
  if (!g_field) return;
  float box[4], clip[4], alpha, scale;
  if (!core_box(g_field, box, clip)) {
    field_leave(true);
    return;
  }
  bool moving = core_node_visual_state(g_field, &alpha, NULL, NULL, &scale), veil = moving && (alpha < .99f || scale != 1.f);
  Node *n = &g_nodes[g_field];
  const KStyle *s = style_of(n);
  uint16_t sid = active_sid(n);
  uint8_t mode = n->flags & (NF_PASS | NF_MULTI);
  bool mode_swapped = mode != dressed_mode;
  bool re = mode_swapped || dressed != sid || memcmp(&dress, s, sizeof dress);
  dressed = sid;
  dressed_mode = mode;
  dress = *s;
  if (veil && g_field_veiled && !re) return;
  if (veil) core_rest_box(g_field, box, clip); // 先按落定后的位置选好控件、穿好样式、拿到焦点，再遮住：动画途中敲的字才不会丢
  muted = true; // 换字体、换颜色有的控件也会报"内容变了"
  bool seen = plat_edit_show(g_field, box, clip, re);
  if (!seen && moving && !veil) { // 抽屉还在窗口外面往里滑：不是真的看不见，不能当成失焦
    veil = true;
    if (g_field_veiled && !re) seen = true;
    else if (core_rest_box(g_field, box, clip)) seen = plat_edit_show(g_field, box, clip, re);
  }
  muted = false;
  if (!seen) {
    field_leave(true);
    return;
  }
  if (mode_swapped) set_control(n->text ? n->text : "", n->len);
  if (veil) plat_edit_hide();
  if (veil != g_field_veiled) {
    g_field_veiled = veil;
    core_notify_damage(g_field);
  }
}
static void enter(uint32_t id) {
  if (g_field == id) return;
  core_clear_selection();
  field_leave(true);
  if (g_nodes[id].kind != K_INPUT) return;
  core_surface_focus(0);
  g_field = id;
  g_field_veiled = false;
  dressed_mode = g_nodes[id].flags & (NF_PASS | NF_MULTI);
  memset(&dress, 0xff, sizeof dress); // 强制重新穿一遍
#if KUAW_MOBILE_CAP
  core_ensure_field_visible();
#endif
  field_sync();
  if (!g_field) return;
  set_control(g_nodes[id].text ? g_nodes[id].text : "", g_nodes[id].len);
  core_notify_damage(id);
}
void field_enter(uint32_t id) { // 用节点所在窗口的那套控件：记到别的窗口名下的话，字会打进不相干的地方
  KWin *was = core_goto(id);
  enter(id);
  g_kw = was;
}
