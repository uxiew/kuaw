// 界面怎么画，五个平台共用这一份：从根往下走，算出哪些看得见、什么颜色、裁到哪，再叫平台的画笔（KPaintOps）落笔。
// 以前每个平台各抄一份，慢慢就不一样了：按下的颜色有四种，安卓上子元素伸出父框会整个消失。
// 所以平台文件里只管"怎么画"，不要再判断"该不该画、画成什么颜色"。
#include "internal.h"

typedef struct {
  const KPaintOps *o;
  void *g;
  uint32_t editing, top; // top：现在套着几层 push
} Pen;

static void box(Pen *p, float x, float y, float w, float h, float rad, uint32_t bg, float bw, uint32_t line) {
  KBox b = {x, y, w, h, rad, bw, bg, line};
  if (w > 0.f && h > 0.f && ((bg & 255u) || (bw > 0.f && (line & 255u)))) p->o->box(p->g, &b);
}

static void words(Pen *p, uint32_t id, const Node *n, const float in[4], float al) {
  const KStyle *s = style_of(n);
  const char *t = n->text;
  uint32_t len = n->len, fg = s->fg, lo, hi;
  int align = text_align_of(n, s);
  char *mask = NULL;
  if (n->kind == K_INPUT) {
    if (id == p->editing && !g_field_veiled) return; // 正在编辑的由系统输入框显示
    align = KTA_LEFT;
    if (!len) t = n->hint, len = n->hlen, fg = hint_color_of(s);
    else if (is_pass_input(n)) t = mask = core_mask_alloc(n->text, n->len, "\xE2\x80\xA2", &len);
  }
  fg = fade(fg, al);
  if (t && len && ((fg & 255u) || n->nspan || (n->kind == K_TEXT && core_selection_range(id, &lo, &hi)))) p->o->text(p->g, id, in, t, len, fg, align, al);
  free(mask);
}

static void paint_node(Pen *p, uint32_t id, const float v[4], float al);
// v：当前坐标系里看得见的范围 {左, 上, 右, 下}。al：祖先的不透明度乘到这里是多少，直接乘进每种颜色里，不开离屏图层
static void paint_in(Pen *p, uint32_t id, const float v[4], float al) {
  Node *n = &g_nodes[id];
  bool scroller = n->vl || n->sc, clip = !scroller && anim_clips(n);
  bool seen = n->x < v[2] + 2.f && n->x + n->w > v[0] - 2.f && n->y < v[3] + 2.f && n->y + n->h > v[1] - 2.f; // 留 2 DIP 抗锯齿余量
  if (!seen && (scroller || clip || !n->first)) return; // 自己看不见，但子元素可能伸出来，得接着往下走
  const KStyle *s = style_of(n);
  const float full[4] = {n->x, n->y, n->w, n->h};
  float bw = border_of(s), rad = radius_of(s);
  if (seen) {
    box(p, n->x, n->y, n->w, n->h, rad, fade(bg_of(n), al), bw, fade(n->kind == K_INPUT && id == p->editing ? 0x0067c0ffu : s->border, al));
    if (n->kind == K_BUTTON) {
      uint32_t tint = id == g_down_node && (n->hot || p->o->touch) ? 0x00000024u : n->hot && !n->hsid ? 0x00000010u : 0u;
      box(p, n->x, n->y, n->w, n->h, rad, fade(tint, al), 0.f, 0u);
    }
  }
  if (clip) p->top++, p->o->push_clip(p->g, full, 0.f, false);
  if (seen) {
    float in[4];
    core_inner(n, &in[0], &in[1], &in[2], &in[3]);
    if (in[2] > 0.f && in[3] > 0.f) {
      Svg *sv = n->svg;
      if (n->kind == K_TEXT || n->kind == K_BUTTON || n->kind == K_INPUT) words(p, id, n, in, al);
      else if (n->kind == K_SVG && sv && sv->ncmd && sv->vw > 0.f && sv->vh > 0.f && (s->fg & 255u)) {
        float k = fminf(in[2] / sv->vw, in[3] / sv->vh); // 等比放进框里、居中
        p->o->svg(p->g, id, in[0] + (in[2] - sv->vw * k) * .5f - sv->vx * k, in[1] + (in[3] - sv->vh * k) * .5f - sv->vy * k, k, fmaxf(.75f, sv->sw * k), fade(s->fg, al));
      } else if (n->kind == K_IMAGE && n->img && n->img->data && n->img->size) p->o->image(p->g, id, in, fminf(fmaxf(0.f, rad - bw), fminf(in[2], in[3]) * .5f), al);
      else if (is_surface(n)) {
        p->o->push_clip(p->g, in, 0.f, false);
        core_surface_paint(id, p->g, (const float[4]){v[0], v[1], v[2] - v[0], v[3] - v[1]}, al);
        p->o->pop_clip(p->g);
      }
    }
  }
  if (!scroller) {
    for (uint32_t k = n->first; k; k = g_nodes[k].next) paint_node(p, k, v, al);
    if (clip) p->top--, p->o->pop_clip(p->g);
    return;
  }
  float sc = n->vl ? n->vl->scroll : n->sc->scroll, e = n->sc ? bw : 0.f; // 滚动区不盖住自己的边框
  const float view[4] = {n->x + e, n->y + e, fmaxf(0.f, n->w - 2.f * e), fmaxf(0.f, n->h - 2.f * e)};
  float sub[4] = {fmaxf(v[0], view[0]), fmaxf(v[1], view[1]) + sc, fminf(v[2], view[0] + view[2]), fminf(v[3], view[1] + view[3]) + sc};
  if (sub[2] > sub[0] && sub[3] > sub[1]) {
    p->top++;
    p->o->push_clip(p->g, view, sc, true);
    for (uint32_t k = n->first; k; k = g_nodes[k].next) paint_node(p, k, sub, al);
    p->o->pop_clip(p->g);
    p->top--;
  }
  float th[4];
  bool act = false;
  if (core_bar_geom(id, NULL, NULL, NULL, th, &act)) box(p, th[0], th[1], th[2], th[3], th[2] * .5f, fade(act ? 0x808080c8u : 0x80808080u, al), 0.f, 0u);
}
static void paint_node(Pen *p, uint32_t id, const float v[4], float al) {
  Node *n = &g_nodes[id];
  float m[5];
  if ((n->flags & NF_HIDE) || (al *= alpha_of(n)) < .002f) return;
  if (p->top + 4 > KPAINT_MAX_PUSH) return; // 套了两百多层滚动区或动画，正常界面到不了。留 4 层给这个节点自己：变形、裁剪、表面、图标
  if (!core_anim_xform(n, m)) {
    paint_in(p, id, v, al);
    return;
  }
  if (m[4] < 1e-3f) return;
  float rot = core_anim_rot(n), u[4] = {-1e6f, -1e6f, 1e6f, 1e6f}; // 转了角度就不算可见范围了，全画
  if (rot == 0.f)
    for (int i = 0; i < 4; i++) u[i] = m[i & 1] + (v[i] - m[i & 1] - m[2 + (i & 1)]) / m[4]; // 可见范围换到变形前的坐标，里面照常比
  p->top++;
  p->o->push_xform(p->g, m, rot);
  paint_in(p, id, u, al);
  p->o->pop_xform(p->g, rot);
  p->top--;
}

void core_paint(const KPaintOps *o, void *g, const float seen[4], uint32_t editing) {
  Pen p = {o, g, editing, 0};
  if (g_cap && g_nodes[1].used) paint_node(&p, 1, seen, 1.f);
}

uint32_t core_page_bg(void) {
  if (!g_cap || !g_nodes[1].used) return 0xffffffffu;
  uint32_t c = bg_of(&g_nodes[1]);
  for (uint32_t k = g_nodes[1].first; k && !(c & 255u); k = g_nodes[k].next)
    if (!(g_nodes[k].flags & NF_HIDE)) c = bg_of(&g_nodes[k]);
  return (c & 255u) ? (c | 255u) : 0xffffffffu;
}
