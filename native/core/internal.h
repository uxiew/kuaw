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

static inline bool core_alive(uint32_t id) { return id && id < g_cap && g_nodes[id].used; }
static inline uint32_t core_edge(uint32_t v, int i) { return (v >> (i * 8)) & 255u; }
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

// core.c 提供的内部布局与视觉同步原语
void core_apply_visual_style(uint32_t id, uint16_t prev_asid);
float core_split_clamp(const Node *n, float want);
void core_emit_scroll(uint32_t id);
void core_restyle(uint32_t id);
void core_notify_damage(uint32_t id);
void core_notify_subtree_damage(uint32_t id);
void core_damage_paint_now(uint32_t id);

// anim.c
bool core_anim_valid(uint32_t mask, const uint32_t *v);
void core_anim_start(uint32_t id, uint32_t seq, uint32_t cfg, uint32_t delay_ms, const uint32_t *v); // 参数已经校验过
void core_anim_sizes(uint32_t id);
void core_anim_drop(uint32_t id);
void core_anim_reset(void);

// input.c 提供的交互状态生命周期钩子
void core_forget_interaction(uint32_t id);
void core_reset_interaction(void);
bool core_bar_is_active(uint32_t id);
void core_validate_selection(void);
void core_clear_selection_on(uint32_t id);

