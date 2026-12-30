// 自绘表面（K_SURFACE）：一块由 C 扩展自己画、自己收键盘鼠标的区域，终端、代码编辑器这类界面用。
// 内核只管它在哪、裁到哪、焦点在谁手里和把事件转过去；画什么、按键怎么解释都归扩展。没绑定扩展的表面就是一块空白。
// 这里的函数都只在界面主线程上调。
#include "internal.h"

#ifdef KUAW_WITH_EXT // 没有扩展就没人能绑定，整个不编

typedef struct {
  uint32_t id;
  const KSurfaceOps *ops;
  void *ud;
  float w, h, scale; // 上次告诉扩展的尺寸
  uint32_t cursor;
} Bound;
static Bound *bound;
static uint32_t nbound, cap_bound;

static Bound *find(uint32_t id) {
  for (uint32_t i = 0; id && i < nbound; i++)
    if (bound[i].id == id) return &bound[i];
  return NULL;
}
static void tell_focus(uint32_t id, bool on) {
  Bound *b = find(id);
  if (b && b->ops->focus) b->ops->focus(b->ud, on);
  host_emit(EV_SURFACE, id, on, "", 0);
}
static void sync_one(uint32_t id) {
  KWin *was = core_goto(id); // 扩展在 resize 里会量字宽，得按它自己那个窗口的缩放量，所以回调完才切回来
  float x, y, w, h, s = core_cur_scale();
  core_inner(&g_nodes[id], &x, &y, &w, &h);
  Bound *b = find(id);
  if (b && w > 0.f && h > 0.f && (w != b->w || h != b->h || s != b->scale)) {
    b->w = w;
    b->h = h;
    b->scale = s;
    if (b->ops->resize) b->ops->resize(b->ud, w, h, s);
  }
  g_kw = was;
}

bool core_surface_bind(uint32_t id, const KSurfaceOps *ops, void *ud) {
  if (!core_is_surface(id)) return false;
  Bound *b = find(id);
  if (!ops) {
    if (b) *b = bound[--nbound];
    core_notify_damage(id);
    return true;
  }
  if (!b) {
    if (nbound == cap_bound) {
      uint32_t c = cap_bound ? cap_bound * 2 : 8;
      Bound *t = realloc(bound, c * sizeof *t);
      if (!t) return false;
      bound = t;
      cap_bound = c;
    }
    b = &bound[nbound++];
  }
  *b = (Bound){.id = id, .ops = ops, .ud = ud, .cursor = CUR_IBEAM};
  sync_one(id);
  KWin *was = core_goto(id);
  if (id == g_surface && core_win_is_active() && ops->focus) ops->focus(ud, true); // 先拿到焦点、后绑上扩展：补一次
  g_kw = was;
  core_notify_damage(id);
  return true;
}
void core_surface_set_cursor(uint32_t id, uint32_t cursor) {
  Bound *b = find(id);
  if (b && cursor <= CUR_ROW_RESIZE) b->cursor = cursor;
}
int core_surface_cursor(uint32_t id) {
  Bound *b = find(id);
  return b ? (int)b->cursor : CUR_IBEAM;
}
void core_surface_drop(uint32_t id) { // 节点正在被删：先摘掉再通知，扩展在 drop 里调回来也查不到它了
  if (id == g_surface) g_surface = 0;
  Bound *b = find(id);
  if (!b) return;
  Bound was = *b;
  *b = bound[--nbound];
  if (was.ops->drop) was.ops->drop(was.ud);
}
static void focus_here(uint32_t id) {
  if (id == g_surface || (id && !core_is_surface(id))) return;
  uint32_t was = g_surface;
  if (id) { // 一个窗口里键盘只有一个主人：输入框、划词选区都让出来
    field_leave(true);
    core_clear_selection();
  }
  g_surface = id;
  if (!core_win_is_active()) return; // 窗口不在最前面，键盘还没到它手里。等 core_win_active 再说
  if (was) tell_focus(was, false);
  if (id) tell_focus(id, true);
}
void core_surface_focus(uint32_t id) {
  KWin *was = core_goto(id);
  focus_here(id);
  g_kw = was;
}
void core_surface_tell(bool on) {
  if (g_surface) tell_focus(g_surface, on);
}
void core_surface_moved(KWin *to) {
  uint32_t id = g_surface;
  bool lit = core_win_is_active(), now = false;
  g_surface = 0;
  if (to && !to->field && !to->surface) {
    KWin *was = g_kw;
    g_kw = to;
    g_surface = id;
    now = core_win_is_active();
    g_kw = was;
  }
  if (lit != now) tell_focus(id, now);
}
void core_surface_sync(void) {
  float box[4], clip[4];
  if (g_surface && !core_rest_box(g_surface, box, clip)) core_surface_focus(0); // 被藏起来了
  for (uint32_t i = 0; i < nbound; i++)
    if (g_win_n <= 1 || core_win_of(bound[i].id) == core_win()) sync_one(bound[i].id); // 别的窗口可能还没重新排版，这时候的尺寸是旧的，等轮到它再说
}

void core_surface_paint(uint32_t id, void *g, const float dirty[4], float alpha) {
  Bound *b = find(id);
  if (!b || !b->ops->paint) return;
  float box[4];
  core_inner(&g_nodes[id], &box[0], &box[1], &box[2], &box[3]);
  if (box[2] > 0.f && box[3] > 0.f) b->ops->paint(b->ud, g, box, dirty, alpha);
}
void core_surface_damage(uint32_t id, const float *r) {
  if (!core_is_surface(id)) return;
  float box[4], clip[4];
  if (!r || core_node_visual_state(id, NULL, NULL, NULL, NULL)) { // 正在缩放、位移：局部坐标对不上，整块重画
    core_notify_damage(id);
    return;
  }
  if (!core_box(id, box, clip)) return;
  KWin *was = core_goto(id);
  float x, y, w, h;
  core_inner(&g_nodes[id], &x, &y, &w, &h);
  float part[4] = {box[0] + (x - g_nodes[id].x) + r[0], box[1] + (y - g_nodes[id].y) + r[1], r[2], r[3]};
  core_dmg_add_clipped(part, clip);
  g_kw = was;
}

int core_surface_key(const KKey *k) {
  if (!k->up && !strcmp(k->name, "Escape") && core_drag_cancel()) return SURF_KEY_APP; // 终端拿着焦点时也能按 Esc 取消拖动，这一下不传给里面的程序
  Bound *b = find(g_surface);
  int r = b && b->ops->key ? b->ops->key(b->ud, k) : SURF_KEY_APP;
  if (r == SURF_KEY_APP && !k->up && k->name[0]) host_emit(EV_KEY, g_surface, k->mods, k->name, (uint32_t)strlen(k->name));
  return r;
}
void core_surface_text(const char *s, uint32_t n) {
  Bound *b = find(g_surface);
  if (b && b->ops->text && s && n) b->ops->text(b->ud, s, n);
}
void core_surface_preedit(const char *s, uint32_t n) {
  Bound *b = find(g_surface);
  if (b && b->ops->preedit) b->ops->preedit(b->ud, s ? s : "", n);
}
bool core_surface_caret(float out[4]) {
  Bound *b = find(g_surface);
  float box[4], clip[4], r[4], x, y, w, h;
  if (!b || !b->ops->caret || !b->ops->caret(b->ud, r) || !core_box(g_surface, box, clip)) return false;
  core_inner(&g_nodes[g_surface], &x, &y, &w, &h);
  out[0] = box[0] + (x - g_nodes[g_surface].x) + r[0];
  out[1] = box[1] + (y - g_nodes[g_surface].y) + r[1];
  out[2] = r[2];
  out[3] = r[3];
  return true;
}
bool core_surface_pointer(uint32_t id, uint32_t phase, uint32_t button, float wx, float wy) {
  Bound *b = find(id);
  float x, y;
  if (!b || !b->ops->pointer || !core_node_local(id, wx, wy, &x, &y)) return false;
  return b->ops->pointer(b->ud, phase, button, x, y, core_mods());
}
bool core_surface_wheel(uint32_t id, float wx, float wy, float dy) {
  Bound *b = find(id);
  float x, y;
  if (!b || !b->ops->wheel || !core_node_local(id, wx, wy, &x, &y)) return false;
  return b->ops->wheel(b->ud, x, y, dy, core_mods());
}
#endif
