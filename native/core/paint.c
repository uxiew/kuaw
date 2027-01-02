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

bool core_auto_tint_node(const Node *n) {
  if (!(core_interact() & INTERACT_HOVER)) return false;
  if (n->kind == K_BUTTON) return true;
  const KStyle *s = style_of(n);
  return n->kind == K_BOX && (n->flags & NF_CLICK) && n->role == AX_BUTTON &&
         ((s->bg & 255u) >= 24u || has_border(n)) &&
         n->w > 0.f && n->h > 0.f && n->w <= 480.f && n->h <= 64.f;
}

// ---------- 不常见的框：阴影、四角圆角、单边边框 ----------
void core_shadow_out(const Node *n, float o[4]) {
  const KStyleMore *e = more_of(n);
  bool on = e && e->mask & KX_SHADOW;
  for (int i = 0; i < 4; i++) o[i] = on ? fmaxf(0.f, e->shadow[2] + (i & 1 ? 1.f : -1.f) * e->shadow[i >> 1]) : 0.f;
}
uint32_t core_next_below(const Node *n, uint32_t at) {
  if (!core_z_styles) return at ? g_nodes[at].prev : n->last;
  int32_t z = at ? z_of(&g_nodes[at]) : INT32_MAX, bz = 0;
  uint32_t best = 0;
  for (uint32_t k = at ? g_nodes[at].prev : 0; k; k = g_nodes[k].prev)
    if (z_of(&g_nodes[k]) == z) return k;
  for (uint32_t k = n->last; k; k = g_nodes[k].prev) {
    int32_t kz = z_of(&g_nodes[k]);
    if (kz < z && (!best || kz > bz)) best = k, bz = kz;
  }
  return best;
}
enum { RRECT = 9 }; // 一个圆角矩形是 9 条指令
// r：左上、右上、右下、左下各自的 {横, 竖} 半径。椭圆角是因为左右边框和上下边框可以不一样粗，里圈的角就不圆了
static uint32_t rrect(SvgCmd *c, float x, float y, float w, float h, const float r[4][2]) {
  const float X[4] = {x, x + w, x + w, x}, Y[4] = {y, y, y + h, y + h}, K = .44771525f; // 1 - 0.5523：贝塞尔曲线近似四分之一圆
  uint32_t n = 0;
  for (int i = 0; i < 4; i++) {
    float sx = i == 0 || i == 3 ? 1.f : -1.f, sy = i < 2 ? 1.f : -1.f, hx = X[i] + sx * r[i][0], vy = Y[i] + sy * r[i][1]; // 横边上的切点、竖边上的切点
    bool in_v = !(i & 1); // 顺时针走：左上、右下从竖边进来，另外两个从横边进来
    float ax = in_v ? X[i] : hx, ay = in_v ? vy : Y[i], bx = in_v ? hx : X[i], by = in_v ? Y[i] : vy;
    c[n++] = (SvgCmd){i ? SVG_L : SVG_M, {0, 0, 0, 0, ax, ay}};
    c[n++] = (SvgCmd){SVG_C, {in_v ? X[i] : X[i] + sx * r[i][0] * K, in_v ? Y[i] + sy * r[i][1] * K : Y[i], in_v ? X[i] + sx * r[i][0] * K : X[i], in_v ? Y[i] : Y[i] + sy * r[i][1] * K, bx, by}};
  }
  c[n++] = (SvgCmd){SVG_Z, {0}};
  return n;
}
static float corners(const Node *n, float r[4]) { // 圆角太大就按比例缩，免得相邻两个角叠上。四角一样时返回它，不一样返回 -1
  const KStyleMore *e = more_of(n);
  float u = radius_of(style_of(n));
  for (int i = 0; i < 4; i++) r[i] = e ? e->rad[i] : u;
  if (!e || (r[0] == r[1] && r[1] == r[2] && r[2] == r[3])) return r[0];
  float k = 1.f;
  for (int i = 0; i < 4; i++) {
    float side = i & 1 ? n->h : n->w, sum = r[i] + r[(i + 1) & 3];
    if (sum > side) k = fminf(k, side / sum);
  }
  for (int i = 0; i < 4; i++) r[i] *= k;
  return -1.f;
}
// 节点自己的形状。edge = false：不算边框，整个框盖满（按钮按下、悬停时叠的那层颜色）
static void shape(Pen *p, const Node *n, uint32_t bg, uint32_t line, bool edge) {
  const KStyleMore *e = more_of(n);
  float r[4], u = corners(n, r), b = edge ? bw_of(n, 0) : 0.f;
  bool even = !edge || !e || (e->bw[1] == b && e->bw[2] == b && e->bw[3] == b);
  if (u >= 0.f && even) {
    box(p, n->x, n->y, n->w, n->h, u, bg, b, line);
    return;
  }
  if (n->w <= 0.f || n->h <= 0.f) return;
  const float *w = e->bw;
  if (u == 0.f) { // 直角：底色一块，每条边一条
    box(p, n->x, n->y, n->w, n->h, 0.f, bg, 0.f, 0u);
    float t = fminf(w[2], n->h), m = fminf(w[3], n->h - t), mid = n->h - t - m;
    box(p, n->x, n->y, n->w, t, 0.f, line, 0.f, 0u);
    box(p, n->x, n->y + n->h - m, n->w, m, 0.f, line, 0.f, 0u);
    box(p, n->x, n->y + t, fminf(w[0], n->w), mid, 0.f, line, 0.f, 0u);
    box(p, n->x + n->w - fminf(w[1], n->w), n->y + t, fminf(w[1], n->w), mid, 0.f, line, 0.f, 0u);
    return;
  }
  SvgCmd c[2 * RRECT];
  float o[4][2], in[4][2];
  for (int i = 0; i < 4; i++) {
    o[i][0] = o[i][1] = r[i];
    in[i][0] = fmaxf(0.f, r[i] - w[i == 1 || i == 2]);
    in[i][1] = fmaxf(0.f, r[i] - w[i < 2 ? 2 : 3]);
  }
  uint32_t k = rrect(c, n->x, n->y, n->w, n->h, o);
  if (bg & 255u) p->o->path(p->g, c, k, bg);
  float iw = n->w - w[0] - w[1], ih = n->h - w[2] - w[3];
  if (!edge || !(line & 255u) || !has_border(n)) return;
  if (iw > 0.f && ih > 0.f) k += rrect(c + k, n->x + w[0], n->y + w[2], iw, ih, in); // 外圈减里圈就是边框
  p->o->path(p->g, c, k, line);
}
// 阴影：从外到里叠好几层很淡的圆角框，叠出来的浓度接近高斯模糊。不用各平台自带的模糊：Cairo 没有，Direct2D 的要另一种画布。
// 框下面的部分会挖掉（留 1 DIP 压在框底下，免得接缝处漏光），所以大卡片也不慢
static void shadow(Pen *p, const Node *n, const KStyleMore *e, float al) {
  uint32_t c = fade(e->shadow_color, al), a = c & 255u;
  float dx = e->shadow[0], dy = e->shadow[1], blur = e->shadow[2], r[4], off = fmaxf(fabsf(dx), fabsf(dy)), done = 0.f;
  if (!a || n->w <= 0.f || n->h <= 0.f) return;
  corners(n, r);
  int all = blur > 0.f ? (int)fminf(64.f, fmaxf(6.f, ceilf(blur))) : 1; // 每层最多差 2 DIP，再粗就看得出一圈一圈的。浓度没变的层下面会跳过
  for (int i = 0; i < all; i++) {
    float d = blur - ((float)i + .5f) * 2.f * blur / (float)all; // 这一层比框大多少，从 +blur 走到 -blur
    if (d < -off && i) break;                                    // 再往里全压在框底下，看不见
    float cover = blur > 0.f ? .5f * erfcf(d * 1.41421356f / blur) : 1.f, want = roundf(cover * (float)a) / 255.f; // 到这一层累计该有多浓。模糊半径是两个标准差
    float layer = want >= 1.f ? 1.f : 1.f - (1.f - want) / (1.f - done);
    uint32_t la = (uint32_t)roundf(fmaxf(0.f, layer) * 255.f);
    float x = n->x + dx - d, y = n->y + dy - d, w = n->w + 2.f * d, h = n->h + 2.f * d;
    if (!la || w <= 0.f || h <= 0.f) continue;
    done = 1.f - (1.f - done) * (1.f - (float)la / 255.f);
    SvgCmd s[2 * RRECT];
    float o[4][2], in[4][2];
    for (int j = 0; j < 4; j++) {
      o[j][0] = o[j][1] = fminf(r[j] + (blur + d) * .5f, fminf(w, h) * .5f); // 模糊之后直角也会变圆，越往外越圆
      in[j][0] = in[j][1] = fmaxf(0.f, fminf(r[j], fminf(n->w, n->h) * .5f) - 1.f);
    }
    uint32_t k = rrect(s, x, y, w, h, o);
    if (n->w > 2.f && n->h > 2.f && d >= off) k += rrect(s + k, n->x + 1.f, n->y + 1.f, n->w - 2.f, n->h - 2.f, in);
    p->o->path(p->g, s, k, (c & 0xffffff00u) | la);
  }
}

static void words(Pen *p, uint32_t id, const Node *n, const float in[4], float al) {
  const KStyle *s = style_of(n);
  const char *t = n->text;
  uint32_t len = n->len, fg = 0, lo, hi;
  core_paint_colors(n, s, NULL, &fg, NULL);
  int align = text_align_of(n, s);
  char *mask = NULL;
  if (n->kind == K_INPUT) {
    if (id == p->editing && !g_field_veiled) return; // 正在编辑的由系统输入框显示
    align = KTA_LEFT;
    if (!len) t = n->hint, len = n->hlen, fg = (fg & 0xffffff00u) | (((fg & 0xffu) * 115u) / 255u);
    else if (is_pass_input(n)) t = mask = core_mask_alloc(n->text, n->len, "\xE2\x80\xA2", &len);
  }
  fg = fade(fg, al);
  if (t && len && ((fg & 255u) || n->nspan || (n->kind == K_TEXT && core_selection_range(id, &lo, &hi)))) p->o->text(p->g, id, in, t, len, fg, align, al);
  free(mask);
}

static void paint_node(Pen *p, uint32_t id, const float v[4], float al);
static void kids(Pen *p, const Node *n, const float v[4], float al) {
  bool more = true;
  if (!core_z_styles) {
    for (uint32_t k = n->first; k; k = g_nodes[k].next) paint_node(p, k, v, al);
    return;
  }
  for (int32_t z = INT32_MIN, next = 0; more; z = next) { // z-index 从小到大一层层画，同一层按先后
    more = false;
    for (uint32_t k = n->first; k; k = g_nodes[k].next) {
      int32_t kz = z_of(&g_nodes[k]);
      if (kz == z) paint_node(p, k, v, al);
      else if (kz > z && (!more || kz < next)) next = kz, more = true;
    }
  }
}
// v：当前坐标系里看得见的范围 {左, 上, 右, 下}。al：祖先的不透明度乘到这里是多少，直接乘进每种颜色里，不开离屏图层
static void paint_in(Pen *p, uint32_t id, const float v[4], float al) {
  Node *n = &g_nodes[id];
  bool scroller = n->vl || n->sc, clip = !scroller && anim_clips(n);
  float o[4];
  core_shadow_out(n, o);
  bool seen = n->x - o[0] < v[2] + 2.f && n->x + n->w + o[1] > v[0] - 2.f && n->y - o[2] < v[3] + 2.f && n->y + n->h + o[3] > v[1] - 2.f; // 留 2 DIP 抗锯齿余量
  if (!seen && (scroller || clip || !n->first)) return; // 自己看不见，但子元素可能伸出来，得接着往下走
  const KStyle *s = style_of(n);
  uint32_t pbg = 0, pfg = 0, pbd = 0;
  core_paint_colors(n, s, &pbg, &pfg, &pbd);
  const float full[4] = {n->x, n->y, n->w, n->h};
  const KStyleMore *e = more_of(n);
  if (seen) {
    if (e && e->mask & KX_SHADOW) shadow(p, n, e, al);
    shape(p, n, fade(pbg, al), fade(n->kind == K_INPUT && id == p->editing ? 0x0067c0ffu : pbd, al), true);
    if (core_auto_tint_node(n)) {
      uint32_t eff_bg = (pbg & 255u) >= 64u ? pbg : core_page_bg();
      bool dark_bg = ((eff_bg >> 24) * 3u + ((eff_bg >> 16) & 255u) * 6u + ((eff_bg >> 8) & 255u)) < 1280u;
      uint32_t press_tint = dark_bg ? 0xffffff22u : 0x00000024u;
      uint32_t hover_tint = dark_bg ? 0xffffff12u : 0x00000010u;
      uint32_t tint = id == g_down_node && (n->hot || p->o->touch) && !n->psid ? press_tint : n->hot && !n->hsid ? hover_tint : 0u;
      if (tint) shape(p, n, fade(tint, al), 0u, false);
    }
  }
  if (clip) p->top++, p->o->push_clip(p->g, full, 0.f, false);
  if (seen) {
    float in[4];
    core_inner(n, &in[0], &in[1], &in[2], &in[3]);
    if (in[2] > 0.f && in[3] > 0.f) {
      Svg *sv = n->svg;
      if (n->kind == K_TEXT || n->kind == K_BUTTON || n->kind == K_INPUT) words(p, id, n, in, al);
      else if (n->kind == K_SVG && sv && sv->ncmd && sv->vw > 0.f && sv->vh > 0.f && (pfg & 255u)) {
        float k = fminf(in[2] / sv->vw, in[3] / sv->vh); // 等比放进框里、居中
        p->o->svg(p->g, id, in[0] + (in[2] - sv->vw * k) * .5f - sv->vx * k, in[1] + (in[3] - sv->vh * k) * .5f - sv->vy * k, k, fmaxf(.75f, sv->sw * k), fade(pfg, al));
      } else if (n->kind == K_IMAGE && n->img && n->img->data && n->img->size) {
        float r[4];
        p->o->image(p->g, id, in, fminf(fmaxf(0.f, corners(n, r) - bw_of(n, 0)), fminf(in[2], in[3]) * .5f), al); // 四角不一样的图片按直角裁
      }
      else if (is_surface(n)) {
        p->o->push_clip(p->g, in, 0.f, false);
        core_surface_paint(id, p->g, (const float[4]){v[0], v[1], v[2] - v[0], v[3] - v[1]}, al);
        p->o->pop_clip(p->g);
      }
    }
  }
  if (!scroller) {
    kids(p, n, v, al);
    if (clip) p->top--, p->o->pop_clip(p->g);
    return;
  }
  float sc = n->vl ? n->vl->scroll : n->sc->scroll, b[4] = {0};
  if (n->sc) for (int i = 0; i < 4; i++) b[i] = bw_of(n, i); // 滚动区不盖住自己的边框
  const float view[4] = {n->x + b[0], n->y + b[2], fmaxf(0.f, n->w - b[0] - b[1]), fmaxf(0.f, n->h - b[2] - b[3])};
  float sub[4] = {fmaxf(v[0], view[0]), fmaxf(v[1], view[1]) + sc, fminf(v[2], view[0] + view[2]), fminf(v[3], view[1] + view[3]) + sc};
  if (sub[2] > sub[0] && sub[3] > sub[1]) {
    p->top++;
    p->o->push_clip(p->g, view, sc, true);
    kids(p, n, sub, al);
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
  if (core_alive(g_kw->root)) paint_node(&p, g_kw->root, seen, 1.f);
}

uint32_t core_page_bg(void) {
  uint32_t top = g_kw->root;
  if (!core_alive(top)) return 0xffffffffu;
  uint32_t c = bg_of(&g_nodes[top]);
  for (uint32_t k = g_nodes[top].first; k && !(c & 255u); k = g_nodes[k].next)
    if (!(g_nodes[k].flags & NF_HIDE)) c = bg_of(&g_nodes[k]);
  return (c & 255u) ? (c | 255u) : 0xffffffffu;
}
