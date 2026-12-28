// C 微内核主线程零白屏虚拟列表槽位池、行绑定与通用滚动条几何计算引擎。
#include "internal.h"
#include <stdio.h>
#include <yoga/Yoga.h>

static void park(VList *v, uint32_t s) {
  uint32_t node = v->base + s * g_core_bps[v->bp].n;
  v->held[s] = -1;
  if (!core_alive(node)) return;
  g_nodes[node].idx = PARKED;
  YGNodeStyleSetPosition(g_nodes[node].yg, YGEdgeTop, PARKED * v->rowh);
}

static bool add_slots(uint32_t list, uint32_t want) {
  VList *v = g_nodes[list].vl;
  uint32_t bn = g_core_bps[v->bp].n;
  if (want > v->maxslot) want = v->maxslot;
  if (want <= v->nslot) return true;
  v->held = realloc(v->held, want * sizeof *v->held);
  for (uint32_t s = v->nslot; s < want; s++) {
    for (uint32_t k = 0; k < bn; k++) {
      BpNode *t = &g_core_bps[v->bp].v[k];
      uint32_t id = v->base + s * bn + k;
      if (!core_create_node(id, t->kind, t->sf)) return false;
      if (t->slots & BP_STATIC) core_set_text(id, g_core_bps[v->bp].pool + t->off, t->len, ACK_FORCE);
      core_insert_node(k ? v->base + s * bn + t->parent : list, id, 0);
    }
    v->nslot = s + 1;
  }
  for (uint32_t s = 0; s < v->nslot; s++) park(v, s);
  return true;
}

bool core_vlist_bind_rows(uint32_t list) {
  VList *v = g_nodes[list].vl;
  if (!v->row) return true;
  if (!add_slots(list, v->count)) return false;
  uint32_t bn = g_core_bps[v->bp].n;
  for (uint32_t s = 0; s < v->nslot; s++)
    if (v->held[s] >= (int32_t)v->total) park(v, s);
  for (uint32_t r = v->first; v->nslot && r < v->first + v->count && r < v->total; r++) {
    uint32_t s = r % v->nslot, node = v->base + s * bn;
    if (v->held[s] == (int32_t)r || !v->row[r] || !core_alive(node)) continue;
    v->held[s] = (int32_t)r;
    g_nodes[node].idx = r;
    YGNodeStyleSetPosition(g_nodes[node].yg, YGEdgeTop, r * v->rowh);
    const char *p = v->row[r];
    uint16_t sid;
    memcpy(&sid, p, 2);
    p += 2;
    for (uint32_t k = 0; k < bn; k++) {
      BpNode *t = &g_core_bps[v->bp].v[k];
      if (!k) core_set_style(node, (t->sf & 0xffff0000u) | (sid ? sid : t->sf & 0xffff));
      if (!(t->slots & BP_TEXT)) continue;
      uint32_t l;
      memcpy(&l, p, 4);
      memcpy(&sid, p + 4, 2);
      if (core_alive(node + k)) {
        if (k) core_set_style(node + k, (t->sf & 0xffff0000u) | (sid ? sid : t->sf & 0xffff));
        core_set_text(node + k, p + 6, l, ACK_FORCE);
      }
      p += 6 + l;
    }
  }
  return true;
}

void core_vlist_visible(uint32_t id) {
  VList *v = g_nodes[id].vl;
  float h = g_nodes[id].h, max = fmaxf(0, v->total * v->rowh - h), was = v->scroll;
  v->scroll = fminf(fmaxf(0, v->scroll), max);
  if (v->scroll != was) core_dmg_node(id, DMG_SELF);
  uint32_t f = (uint32_t)(v->scroll / v->rowh), c = (uint32_t)ceilf(h / v->rowh) + 1;
  if (f + c > v->total) c = v->total > f ? v->total - f : 0;
  if (f == v->first && c == v->count) return;
  v->first = f;
  v->count = c;
  if (v->row) core_vlist_bind_rows(id);
  else {
    char s[16];
    host_emit(EV_RANGE, id, f, s, (uint32_t)snprintf(s, sizeof s, "%u", c));
  }
}

float core_scroll_pos(uint32_t id) {
  if (!core_alive(id)) return 0;
  if (g_nodes[id].vl) return g_nodes[id].vl->scroll;
  if (g_nodes[id].sc) return g_nodes[id].sc->scroll;
  return 0;
}

bool core_scroll(uint32_t id, float to) {
  if (!core_alive(id)) return false;
  VList *v = g_nodes[id].vl;
  if (v) {
    float was = v->scroll;
    v->scroll = to;
    core_vlist_visible(id);
    if (v->scroll != was) core_notify_damage(id);
    return v->scroll != was;
  }
  Scroll *sc = g_nodes[id].sc;
  if (sc) {
    Node *n = &g_nodes[id];
#if KUAW_MOBILE_CAP
    float max = core_scroll_max_of(n), was = sc->scroll;
#else
    float max = fmaxf(0, sc->content_h - n->h), was = sc->scroll;
#endif
    sc->scroll = fminf(fmaxf(0, to), max);
    if (sc->scroll != was) core_notify_damage(id);
    return sc->scroll != was;
  }
  return false;
}

void core_emit_scroll(uint32_t id) {
  if (core_alive(id) && g_nodes[id].sc) {
    char s[24];
    host_emit(EV_SCROLL, id, 0, s, kuaw_fmt_nums(s, sizeof s, "1", &g_nodes[id].sc->scroll));
  }
}

bool core_bar_geom(uint32_t id, float *total_h, float *view_h, float *scroll_y, float thumb[4], bool *active) {
  if (!core_alive(id)) return false;
  Node *n = &g_nodes[id];
  float bt = n->sc ? bw_of(n, 2) : 0, bb = n->sc ? bw_of(n, 3) : 0, br = n->sc ? bw_of(n, 1) : 0, all = 0, vh = 0, sc = 0, top = n->y + bt;
  if (n->vl) {
    all = n->vl->total * n->vl->rowh;
    vh = n->h;
    sc = n->vl->scroll;
  } else if (n->sc) {
    all = fmaxf(0, n->sc->content_h - bt - bb);
    vh = fmaxf(0, n->h - bt - bb);
    sc = n->sc->scroll;
  } else return false;
  if (vh <= 0 || all <= vh + 0.5f) return false;
  sc = fminf(fmaxf(0, sc), all - vh);
  bool act = core_bar_is_active(id);
  float th = fminf(vh, fmaxf(24.f, vh * vh / all));
  float ty = top + (vh - th) * sc / (all - vh);
  float tw = act ? 6.f : 4.f;
  if (total_h) *total_h = all;
  if (view_h) *view_h = vh;
  if (scroll_y) *scroll_y = sc;
  if (active) *active = act;
  if (thumb) {
    thumb[0] = n->x + n->w - br - tw - (act ? 2.f : 3.f);
    thumb[1] = ty;
    thumb[2] = tw;
    thumb[3] = th;
  }
  return true;
}

int core_blank(uint32_t id) {
  VList *v = g_nodes[id].vl;
  int blank = 0;
  for (uint32_t r = v->first; r < v->first + v->count; r++) {
    bool ok = false;
    for (uint32_t c = g_nodes[id].first; c && !ok; c = g_nodes[c].next) ok = g_nodes[c].idx == r;
    blank += !ok;
  }
  return blank;
}

uint32_t core_row(uint32_t id, uint32_t *row) {
  for (uint32_t p; (p = g_nodes[id].parent); id = p) {
    if (!g_nodes[p].vl || !g_nodes[p].vl->row) continue;
    *row = g_nodes[id].idx;
    return *row < g_nodes[p].vl->total ? p : 0;
  }
  return 0;
}

bool core_vlist_resize_table(VList *v, uint32_t total) {
  if (total > v->rowcap) {
    uint32_t c = v->rowcap ? v->rowcap : 256;
    while (c < total) c *= 2;
    v->row = realloc(v->row, c * sizeof *v->row);
    memset(v->row + v->rowcap, 0, (c - v->rowcap) * sizeof *v->row);
    v->rowcap = c;
  }
  for (uint32_t i = total; i < v->total; i++) {
    free(v->row[i]);
    v->row[i] = NULL;
  }
  v->total = total;
  return true;
}
