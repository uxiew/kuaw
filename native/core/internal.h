// 微内核内部共享契约（仅限 native/core/*.c 内部包含，绝不暴露给外部平台宿主）。
#pragma once
#include "kuaw.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PARKED (1u << 23) // 停在视口外的槽位用的行号，任何真实行号都到不了
#define MAX_ID (1u << 20)
#define MAX_ROWS (1u << 22)
#define MAX_DEPTH 128

enum { DMG_SELF = 1, DMG_SUBTREE = 2 };

typedef struct {
  uint32_t kind, parent, sf, slots, off, len;
} BpNode;
typedef struct {
  uint32_t n; // 0 = 没定义过
  BpNode *v;
  char *pool;
} Blueprint;

extern Blueprint *g_core_bps;

static inline bool core_alive(uint32_t id) { return id && id < g_cap && g_nodes[id].used; }
static inline bool core_is_root(uint32_t id) { return id == 1 || g_nodes[id].kind == K_WINDOW; } // 窗口的根
static inline uint32_t core_edge(uint32_t v, int i) { return (v >> (i * 8)) & 255u; }
// i：左右上下
static inline float pad_of(const Node *n, int i) { const KStyleMore *e = more_of(n); return e ? e->pad[i] : (float)core_edge(style_of(n)->pad, i); }
static inline float margin_of(const Node *n, int i) { const KStyleMore *e = more_of(n); return e ? e->margin[i] : (float)core_edge(style_of(n)->margin, i); }
static inline float bw_of(const Node *n, int i) { const KStyleMore *e = more_of(n); return e ? e->bw[i] : border_of(style_of(n)); }
static inline bool has_border(const Node *n) { return bw_of(n, 0) + bw_of(n, 1) + bw_of(n, 2) + bw_of(n, 3) > 0.f; }
static inline int32_t z_of(const Node *n) { const KStyleMore *e = more_of(n); return e ? e->z : 0; }
extern uint32_t core_z_styles; // 有几个样式写了 z-index。0 的话画和点都不用排序
uint32_t core_next_below(const Node *n, uint32_t at); // 子节点从最上面往下数：at 是上一个，0 = 从头
void core_shadow_out(const Node *n, float out[4]);    // 阴影往左右上下各伸出去多少
static inline bool core_has_scroll(const Node *n, float *s) {
  if (n->vl) {
    *s = n->vl->scroll;
    return true;
  }
  if (n->sc) {
    *s = n->sc->scroll;
    return true;
  }
  return false;
}
static inline bool core_in_rect(float x, float y, const float r[4]) {
  return r[2] > 0 && r[3] > 0 && x >= r[0] && x < r[0] + r[2] && y >= r[1] && y < r[1] + r[3];
}

// pack.c：PE 文件里载荷区的终点（签过名的要刨掉末尾的证书）
uint64_t pack_pe_end(const uint8_t *head, size_t n, uint64_t file_size);

// core.c 提供的内部场景树、布局与视觉同步原语
float core_cur_scale(void);
bool core_node_draws_or_clips(const Node *n);
bool core_create_node(uint32_t id, uint32_t kind, uint32_t sf);
bool core_insert_node(uint32_t p, uint32_t c, uint32_t before);
void core_set_style(uint32_t id, uint32_t sf);
void core_set_text(uint32_t id, const char *s, uint32_t len, uint32_t ack);
void core_apply_visual_style(uint32_t id, uint16_t prev_asid);
float core_split_clamp(const Node *n, float want);
float core_split_size(const Node *n, float px);
void core_restyle(uint32_t id);
#if KUAW_MOBILE_CAP
float core_scroll_max_of(const Node *n);
#endif

// damage.c 提供的细粒度 4 槽位不相交脏矩形代数与脏队列原语
bool core_dmg_is_full(void);
void core_dmg_reset(void);
void core_dmg_before(uint32_t id, uint8_t mode);
void core_dmg_queue(uint32_t id, uint8_t mode);
void core_dmg_node(uint32_t id, uint8_t mode);
void core_dmg_add_clipped(const float box[4], const float clip[4]);
void core_notify_damage(uint32_t id);
void core_notify_subtree_damage(uint32_t id);
void core_damage_paint_now(uint32_t id);

// vlist.c 提供的零白屏虚拟列表槽位池与滚动几何原语
bool core_vlist_resize_table(VList *v, uint32_t total);
bool core_vlist_bind_rows(uint32_t list);
void core_vlist_visible(uint32_t id);
void core_emit_scroll(uint32_t id);

// anim.c
bool core_anim_valid(uint32_t mask, const uint32_t *v);
void core_anim_start(uint32_t id, uint32_t seq, uint32_t cfg, uint32_t delay_ms, const uint32_t *v); // 参数已经校验过
void core_anim_sizes(uint32_t id);
void core_anim_drop(uint32_t id);
void core_anim_reset(void);
void core_trans_style_change(uint32_t id, uint16_t prev_asid, uint16_t now_asid);
void core_trans_drop(uint32_t id);

// input.c 提供的交互状态生命周期钩子
void core_forget_interaction(uint32_t id);
void core_reset_interaction(void);
bool core_bar_is_active(uint32_t id);
bool core_auto_tint_node(const Node *n);
void core_validate_selection(void);
void core_clear_selection_on(uint32_t id);
bool core_node_local(uint32_t id, float wx, float wy, float *lx_out, float *ly_out); // 窗口坐标 → 节点内容区坐标

// surface.c
bool core_win_is_active(void); // core.c：当前窗口是不是系统把键盘给了的那个
#ifdef KUAW_WITH_EXT
void core_surface_tell(bool on);     // 当前窗口拿到、失去键盘：告诉它里面有焦点的表面
void core_surface_moved(KWin *to);   // 当前窗口里有焦点的表面跟着面板搬走了：焦点带到 to 去，不用用户再点一下。NULL = 只是摘下来
static inline bool core_is_surface(uint32_t id) { return core_alive(id) && g_nodes[id].kind == K_SURFACE; }
void core_surface_drop(uint32_t id);
bool core_surface_pointer(uint32_t id, uint32_t phase, uint32_t button, float wx, float wy);
bool core_surface_wheel(uint32_t id, float wx, float wy, float dy);
#else
static inline bool core_is_surface(uint32_t id) { (void)id; return false; }
static inline void core_surface_drop(uint32_t id) { (void)id; }
static inline void core_surface_tell(bool on) { (void)on; }
static inline void core_surface_moved(KWin *to) { (void)to; }
static inline bool core_surface_pointer(uint32_t id, uint32_t phase, uint32_t button, float wx, float wy) { (void)id; (void)phase; (void)button; (void)wx; (void)wy; return false; }
static inline bool core_surface_wheel(uint32_t id, float wx, float wy, float dy) { (void)id; (void)wx; (void)wy; (void)dy; return false; }
#endif
