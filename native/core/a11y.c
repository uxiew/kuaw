// 跨平台统一语义无障碍树投影与 UTF-8 码点密码脱敏（同时服务 macOS VoiceOver、Win32 UIA、iOS VoiceOver、Android TalkBack 与无头宿主）。
#include "internal.h"
#include <stdio.h>

char *core_mask_alloc(const char *s, uint32_t len, const char *glyph, uint32_t *out_len) {
  uint32_t cps = 0, gl = (uint32_t)strlen(glyph);
  for (uint32_t i = 0; i < len; i++)
    if (((uint8_t)s[i] & 0xc0u) != 0x80u) cps++;
  uint32_t tot = cps * gl;
  char *buf = malloc(tot + 1);
  for (uint32_t i = 0; i < cps; i++) memcpy(buf + i * gl, glyph, gl);
  buf[tot] = 0;
  if (out_len) *out_len = tot;
  return buf;
}

static char *ax_dup(const char *s, uint32_t len) {
  char *r = malloc(len + 1);
  if (len && s) memcpy(r, s, len);
  r[len] = 0;
  return r;
}

static bool ax_has_interactive_child(uint32_t root) {
  for (uint32_t c = g_nodes[root].first; c; c = g_nodes[c].next) {
    Node *n = &g_nodes[c];
    if (node_gone(n) || n->role == AX_NONE) continue;
    if (n->kind == K_INPUT || n->kind == K_BUTTON || n->kind == K_VLIST || n->kind == K_SPLIT || (n->flags & NF_CLICK) || n->role >= AX_BUTTON) return true;
    if (ax_has_interactive_child(c)) return true;
  }
  return false;
}

typedef struct {
  char *s;
  uint32_t len, cap;
} AxStr;

static void ax_str_add(AxStr *b, const char *s, uint32_t n) {
  if (!s || !n) return;
  uint32_t sep = b->len > 0 ? 1 : 0;
  if (b->len + sep + n + 1 > b->cap) {
    uint32_t c = b->cap ? b->cap * 2 : 64;
    while (c < b->len + sep + n + 1) c *= 2;
    b->s = realloc(b->s, c);
    b->cap = c;
  }
  if (sep) b->s[b->len++] = ' ';
  memcpy(b->s + b->len, s, n);
  b->len += n;
  b->s[b->len] = 0;
}

static void ax_gather_text(uint32_t id, AxStr *b) {
  Node *n = &g_nodes[id];
  if (node_gone(n) || n->role == AX_NONE) return;
  if (n->alen) ax_str_add(b, n->aria, n->alen);
  else if ((n->kind == K_TEXT || n->kind == K_BUTTON) && n->len) ax_str_add(b, n->text, n->len);
  for (uint32_t c = n->first; c; c = g_nodes[c].next) ax_gather_text(c, b);
}

typedef struct {
  AxItem *v;
  uint32_t n, cap;
} AxVec;

static void ax_walk(uint32_t id, AxVec *out) {
  Node *n = &g_nodes[id];
  if (!n->used || node_gone(n) || n->role == AX_NONE) return;
  if (n->parent && g_nodes[n->parent].kind == K_VLIST && n->idx >= PARKED) return;
  uint32_t role = n->role, row = 0;
  bool in_table = core_row(id, &row) != 0;
  if (role == AX_AUTO) {
    if (n->kind == K_INPUT) role = AX_INPUT;
    else if (n->kind == K_BUTTON) role = AX_BUTTON;
    else if ((n->flags & NF_CLICK) && !in_table) role = AX_BUTTON;
    else if (n->kind == K_TEXT) role = AX_TEXT;
    else if ((n->kind == K_SVG || n->kind == K_IMAGE) && n->alen > 0) role = AX_IMAGE;
    else if (n->kind == K_SPLIT) role = AX_SPLITTER;
    else if (is_surface(n) && n->alen > 0) role = AX_INPUT; // 能打字的自绘区域（终端）按多行文本框报；没写 ariaLabel 的不报，读屏念不出它是什么
  }
  bool skip_children = false;
  if (role >= AX_TEXT) {
    float box[4], clip[4];
    bool ok = core_box(id, box, clip);
    if (ok && role == AX_SPLITTER && n->first && g_nodes[n->first].next) {
      uint32_t bar = g_nodes[n->first].next;
      float bb[4], bc[4];
      if (core_box(bar, bb, bc)) {
        bool is_row = (style_of(n)->flags & S_ROW) != 0;
        box[0] = is_row ? bb[0] - 4.f : bb[0];
        box[1] = is_row ? bb[1] : bb[1] - 4.f;
        box[2] = is_row ? fmaxf(bb[2], 1.f) + 8.f : bb[2];
        box[3] = is_row ? bb[3] : fmaxf(bb[3], 1.f) + 8.f;
        memcpy(clip, bc, sizeof clip);
      }
    }
    if (ok) {
      float ix0 = fmaxf(box[0], clip[0]), iy0 = fmaxf(box[1], clip[1]);
      float ix1 = fminf(box[0] + box[2], clip[0] + clip[2]);
      float iy1 = fminf(box[1] + box[3], clip[1] + clip[3]);
      if (ix1 > ix0 && iy1 > iy0) {
        char *label = NULL, *value = NULL, *hint = NULL;
        bool leaf_btn = (role == AX_BUTTON && n->kind != K_BUTTON && !ax_has_interactive_child(id));
        if (role == AX_INPUT) {
          label = n->alen ? ax_dup(n->aria, n->alen) : (n->hlen ? ax_dup(n->hint, n->hlen) : ax_dup("", 0));
          hint = n->hlen ? ax_dup(n->hint, n->hlen) : ax_dup("", 0);
          if (is_pass_input(n)) value = core_mask_alloc(n->text ? n->text : "", n->len, "\xE2\x80\xA2", NULL);
          else value = ax_dup(n->text, n->len);
        } else if (role == AX_SPLITTER) {
          const char *def = (style_of(n)->flags & S_ROW) ? "左右分栏器" : "上下分栏器";
          label = n->alen ? ax_dup(n->aria, n->alen) : ax_dup(def, (uint32_t)strlen(def));
          char vb[24];
          float sz = n->sp ? (n->sp->actual >= 0 ? n->sp->actual : n->sp->size) : 0.f;
          int vl = snprintf(vb, sizeof vb, "%.0f", sz);
          value = ax_dup(vb, vl > 0 ? (uint32_t)vl : 0);
          hint = ax_dup("", 0);
        } else {
          if (n->alen) label = ax_dup(n->aria, n->alen);
          else if (n->kind == K_TEXT || n->kind == K_BUTTON) label = ax_dup(n->text, n->len);
          else if (leaf_btn || n->role >= AX_TEXT) {
            AxStr s = {0};
            ax_gather_text(id, &s);
            label = s.s ? s.s : ax_dup("", 0);
          } else label = ax_dup("", 0);
          value = ax_dup("", 0);
          hint = ax_dup("", 0);
        }
        if (leaf_btn) skip_children = true;
        bool keep = role == AX_INPUT || role == AX_SPLITTER || (label && label[0] != 0) || (role == AX_BUTTON && n->kind == K_BUTTON);
        if (keep) {
          if (out->n == out->cap) {
            out->cap = out->cap ? out->cap * 2 : 64;
            out->v = realloc(out->v, out->cap * sizeof(AxItem));
          }
          out->v[out->n++] = (AxItem){
            .id = id,
            .role = role,
            .focused = id == g_field || (is_surface(n) && id == g_surface),
            .pass = is_pass_input(n),
            .multi = is_multi_input(n) || is_surface(n),
            .x = ix0,
            .y = iy0,
            .w = ix1 - ix0,
            .h = iy1 - iy0,
            .label = label,
            .value = value,
            .hint = hint,
          };
        } else {
          free(label);
          free(value);
          free(hint);
          skip_children = false;
        }
      }
    }
  }
  if (skip_children) return;
  for (uint32_t c = n->first; c; c = g_nodes[c].next) ax_walk(c, out);
}

uint32_t core_ax_collect(AxItem **out) {
  AxVec v = {0};
  if (core_alive(g_kw->root)) {
    uint32_t m = core_modal_root();
    if (m) {
      ax_walk(m, &v);
      uint32_t top = m;
      while (top && g_nodes[top].parent && g_nodes[top].parent != g_kw->root) top = g_nodes[top].parent;
      if (top && g_nodes[top].parent == g_kw->root) {
        for (uint32_t c = g_nodes[top].next; c; c = g_nodes[c].next)
          if (g_nodes[c].flags & NF_FLOAT) ax_walk(c, &v);
      }
    } else {
      ax_walk(g_kw->root, &v);
    }
  }
  *out = v.v;
  return v.n;
}

void core_ax_free(AxItem *items, uint32_t n) {
  if (!items) return;
  for (uint32_t i = 0; i < n; i++) {
    free(items[i].label);
    free(items[i].value);
    free(items[i].hint);
  }
  free(items);
}

bool core_ax_press(uint32_t id) {
  float b[4], c[4];
  if (!core_alive(id) || !core_in_modal_scope(id) || !core_box(id, b, c)) return false;
  for (uint32_t k = id; k; k = g_nodes[k].parent)
    if (node_gone(&g_nodes[k]) || g_nodes[k].role == AX_NONE) return false;
  float ix0 = fmaxf(b[0], c[0]), iy0 = fmaxf(b[1], c[1]);
  float ix1 = fminf(b[0] + b[2], c[0] + c[2]), iy1 = fminf(b[1] + b[3], c[1] + c[3]);
  if (ix1 <= ix0 || iy1 <= iy0) return false;
  if (g_nodes[id].kind == K_INPUT) field_enter(id);
  else if (core_is_surface(id)) core_surface_focus(id);
  else core_press(id);
  return true;
}
