// 虚拟终端双屏幕网格（Primary + Alternate Screen）、环形历史回滚（Scrollback）、双宽字符擦写保护、
// 256/24-bit 颜色编码、RLE 富文本快照合成、纯文本抓取（capture）与全文检索（search）。
#pragma once
#include "vt_utf8.h"

static inline VtCell vt_blank_cell(uint32_t bg, uint16_t bg_flags) {
  VtCell c;
  c.ch = ' ';
  c.fg = 0;
  c.bg = (bg_flags & (VT_BG_IDX | VT_BG_TRUE)) ? bg : 0;
  c.flags = (uint16_t)(bg_flags & (VT_BG_IDX | VT_BG_TRUE));
  return c;
}

static void vt_line_alloc(VtLine *ln, int cols) {
  ln->cols = cols;
  ln->wrapped = false;
  ln->cells = (VtCell *)malloc((size_t)cols * sizeof(VtCell));
  if (ln->cells) {
    VtCell blank = vt_blank_cell(0, 0);
    for (int i = 0; i < cols; i++) ln->cells[i] = blank;
  }
}

static void vt_line_free(VtLine *ln) {
  free(ln->cells);
  ln->cells = NULL;
  ln->cols = 0;
  ln->wrapped = false;
}

static void vt_line_clear_range(VtLine *ln, int c0, int c1, uint32_t bg, uint16_t bg_flags) {
  if (!ln->cells) return;
  if (c0 < 0) c0 = 0;
  if (c1 > ln->cols) c1 = ln->cols;
  if (c0 >= c1) return;
  // 若切开双宽字符左/右半格，把残留的另一半一并清空，杜绝半个汉字悬空
  if (c0 > 0 && (ln->cells[c0].flags & VT_ATTR_WIDE_CONT)) {
    ln->cells[c0 - 1] = vt_blank_cell(bg, bg_flags);
  }
  if (c1 < ln->cols && (ln->cells[c1 - 1].flags & VT_ATTR_WIDE_HEAD) && c1 < ln->cols) {
    ln->cells[c1] = vt_blank_cell(bg, bg_flags);
  }
  VtCell blank = vt_blank_cell(bg, bg_flags);
  for (int i = c0; i < c1; i++) ln->cells[i] = blank;
}

static void vt_grid_init(VtGrid *g, int cols, int rows) {
  memset(g, 0, sizeof *g);
  g->n_cols = cols;
  g->n_rows = rows;
  g->scroll_top = 0;
  g->scroll_bot = rows - 1;
  g->rows = (VtLine *)calloc((size_t)rows, sizeof(VtLine));
  for (int r = 0; r < rows; r++) vt_line_alloc(&g->rows[r], cols);
}

static void vt_grid_free(VtGrid *g) {
  if (g->rows) {
    for (int r = 0; r < g->n_rows; r++) vt_line_free(&g->rows[r]);
    free(g->rows);
  }
  memset(g, 0, sizeof *g);
}

static void vt_grid_resize(VtGrid *g, int new_cols, int new_rows) {
  if (new_cols == g->n_cols && new_rows == g->n_rows) return;
  VtLine *nr = (VtLine *)calloc((size_t)new_rows, sizeof(VtLine));
  if (!nr) return;
  // 保持底部或光标可见行不丢失：旧行数多于新行数且光标靠近底部时裁掉顶部超出部分
  int row_shift = 0;
  if (g->n_rows > new_rows && g->cur_r >= new_rows) {
    row_shift = g->cur_r - (new_rows - 1);
    if (row_shift > g->n_rows - new_rows) row_shift = g->n_rows - new_rows;
  }
  for (int r = 0; r < new_rows; r++) {
    vt_line_alloc(&nr[r], new_cols);
    int sr = r + row_shift;
    if (sr >= 0 && sr < g->n_rows && g->rows[sr].cells && nr[r].cells) {
      int copy_c = g->n_cols < new_cols ? g->n_cols : new_cols;
      memcpy(nr[r].cells, g->rows[sr].cells, (size_t)copy_c * sizeof(VtCell));
      // 防止新右边界恰好截断一个双宽字符的左半格
      if (copy_c > 0 && (nr[r].cells[copy_c - 1].flags & VT_ATTR_WIDE_HEAD) && copy_c == new_cols) {
        nr[r].cells[copy_c - 1] = vt_blank_cell(0, 0);
      }
      nr[r].wrapped = g->rows[sr].wrapped;
    }
  }
  for (int r = 0; r < g->n_rows; r++) vt_line_free(&g->rows[r]);
  free(g->rows);
  g->rows = nr;
  g->n_cols = new_cols;
  g->n_rows = new_rows;
  g->cur_r -= row_shift;
  if (g->cur_r < 0) g->cur_r = 0;
  if (g->cur_r >= new_rows) g->cur_r = new_rows - 1;
  if (g->cur_c >= new_cols) g->cur_c = new_cols - 1;
  if (g->saved_r >= new_rows) g->saved_r = new_rows - 1;
  if (g->saved_c >= new_cols) g->saved_c = new_cols - 1;
  g->scroll_top = 0;
  g->scroll_bot = new_rows - 1;
  g->pending_wrap = false;
}

static int vt_trimmed_line_cols(const VtLine *ln);

static void vt_sb_push(PtyPane *p, const VtLine *src) {
  if (!p->sb_lines || p->sb_cap <= 0 || !src->cells) return;
  int slot;
  if (p->sb_len < p->sb_cap) {
    slot = (p->sb_head + p->sb_len) % p->sb_cap;
    p->sb_len++;
  } else {
    slot = p->sb_head;
    p->sb_head = (p->sb_head + 1) % p->sb_cap;
    vt_line_free(&p->sb_lines[slot]);
    // 环形回滚淘汰最旧一行时同步平移已记录的 OSC 133 提示符虚拟行号
    int dst = 0;
    for (int i = 0; i < p->prompt_count; i++) {
      int shifted = p->prompt_rows[i] - 1;
      if (shifted >= 0) p->prompt_rows[dst++] = shifted;
    }
    p->prompt_count = dst;
  }
  // 只存到最后一个有内容的格子：回滚行不会再被改写，行尾空白存了也是白占。所以回滚行的 cols 可能比窗格窄，空行是 0 且 cells 为 NULL
  int keep = vt_trimmed_line_cols(src);
  VtLine *dst_ln = &p->sb_lines[slot];
  dst_ln->cells = keep > 0 ? (VtCell *)malloc((size_t)keep * sizeof(VtCell)) : NULL;
  dst_ln->cols = dst_ln->cells ? keep : 0;
  dst_ln->wrapped = src->wrapped;
  if (dst_ln->cells) memcpy(dst_ln->cells, src->cells, (size_t)keep * sizeof(VtCell));
}

static void vt_sb_clear(PtyPane *p) {
  if (!p->sb_lines) return;
  for (int i = 0; i < p->sb_len; i++) {
    int slot = (p->sb_head + i) % p->sb_cap;
    vt_line_free(&p->sb_lines[slot]);
  }
  p->sb_head = 0;
  p->sb_len = 0;
  p->prompt_count = 0;
}

static void vt_record_prompt_row(PtyPane *p) {
  if (p->alt_active) return;
  int virt_row = p->sb_len + p->primary.cur_r;
  if (p->prompt_count > 0 && p->prompt_rows[p->prompt_count - 1] == virt_row) return;
  if (p->prompt_count >= 64) {
    memmove(&p->prompt_rows[0], &p->prompt_rows[1], 63 * sizeof(int));
    p->prompt_count = 63;
  }
  p->prompt_rows[p->prompt_count++] = virt_row;
}

static void vt_pane_screen_init(PtyPane *p, int cols, int rows, int scrollback) {
  if (cols < 8) cols = KUAW_PTY_DEFAULT_COLS;
  if (cols > KUAW_PTY_MAX_COLS) cols = KUAW_PTY_MAX_COLS;
  if (rows < 2) rows = KUAW_PTY_DEFAULT_ROWS;
  if (rows > KUAW_PTY_MAX_ROWS) rows = KUAW_PTY_MAX_ROWS;
  if (scrollback < 100) scrollback = KUAW_PTY_DEFAULT_SCROLLBACK;
  if (scrollback > 20000) scrollback = 20000;

  vt_grid_init(&p->primary, cols, rows);
  vt_grid_init(&p->alt, cols, rows);
  p->alt_active = false;
  p->sb_cap = scrollback;
  p->sb_head = 0;
  p->sb_len = 0;
  p->sb_lines = (VtLine *)calloc((size_t)scrollback, sizeof(VtLine));
  p->pen_fg = 0;
  p->pen_bg = 0;
  p->pen_flags = 0;
  p->app_cursor = false;
  p->bracketed_paste = false;
  p->cursor_visible = true;
  p->auto_wrap = true;
  p->prompt_count = 0;
  memset(&p->parser, 0, sizeof p->parser);
}

static void vt_pane_screen_free(PtyPane *p) {
  vt_sb_clear(p);
  free(p->sb_lines);
  p->sb_lines = NULL;
  vt_grid_free(&p->primary);
  vt_grid_free(&p->alt);
}

static inline VtGrid *vt_active_grid(PtyPane *p) {
  return p->alt_active ? &p->alt : &p->primary;
}

static void vt_pane_resize_grids(PtyPane *p, int cols, int rows) {
  if (cols < 8) cols = 8;
  if (cols > KUAW_PTY_MAX_COLS) cols = KUAW_PTY_MAX_COLS;
  if (rows < 2) rows = 2;
  if (rows > KUAW_PTY_MAX_ROWS) rows = KUAW_PTY_MAX_ROWS;
  vt_grid_resize(&p->primary, cols, rows);
  vt_grid_resize(&p->alt, cols, rows);
  p->seq++;
}

static void vt_scroll_up_region(PtyPane *p, VtGrid *g, int top, int bot, int count) {
  if (top < 0) top = 0;
  if (bot >= g->n_rows) bot = g->n_rows - 1;
  if (top > bot || count <= 0) return;
  int span = bot - top + 1;
  if (count > span) count = span;
  for (int i = 0; i < count; i++) {
    if (!p->alt_active && top == 0) vt_sb_push(p, &g->rows[top + i]);
    vt_line_free(&g->rows[top + i]);
  }
  if (span > count) {
    memmove(&g->rows[top], &g->rows[top + count], (size_t)(span - count) * sizeof(VtLine));
  }
  for (int r = bot - count + 1; r <= bot; r++) {
    vt_line_alloc(&g->rows[r], g->n_cols);
    vt_line_clear_range(&g->rows[r], 0, g->n_cols, p->pen_bg, p->pen_flags);
  }
}

static void vt_scroll_down_region(PtyPane *p, VtGrid *g, int top, int bot, int count) {
  if (top < 0) top = 0;
  if (bot >= g->n_rows) bot = g->n_rows - 1;
  if (top > bot || count <= 0) return;
  int span = bot - top + 1;
  if (count > span) count = span;
  for (int i = 0; i < count; i++) {
    vt_line_free(&g->rows[bot - i]);
  }
  if (span > count) {
    memmove(&g->rows[top + count], &g->rows[top], (size_t)(span - count) * sizeof(VtLine));
  }
  for (int r = top; r < top + count; r++) {
    vt_line_alloc(&g->rows[r], g->n_cols);
    vt_line_clear_range(&g->rows[r], 0, g->n_cols, p->pen_bg, p->pen_flags);
  }
}

static void vt_linefeed(PtyPane *p) {
  VtGrid *g = vt_active_grid(p);
  g->pending_wrap = false;
  if (g->cur_r == g->scroll_bot) {
    vt_scroll_up_region(p, g, g->scroll_top, g->scroll_bot, 1);
  } else if (g->cur_r + 1 < g->n_rows) {
    g->cur_r++;
  }
}

static void vt_reverse_index(PtyPane *p) {
  VtGrid *g = vt_active_grid(p);
  g->pending_wrap = false;
  if (g->cur_r == g->scroll_top) {
    vt_scroll_down_region(p, g, g->scroll_top, g->scroll_bot, 1);
  } else if (g->cur_r > 0) {
    g->cur_r--;
  }
}

static void vt_put_char(PtyPane *p, uint32_t cp) {
  int w = vt_wcwidth(cp);
  if (w <= 0) return;
  VtGrid *g = vt_active_grid(p);
  if (g->n_cols <= 0 || g->n_rows <= 0) return;
  if (w == 2 && g->n_cols == 1) w = 1;

  if (g->pending_wrap) {
    if (p->auto_wrap) {
      g->rows[g->cur_r].wrapped = true;
      g->cur_c = 0;
      vt_linefeed(p);
    } else {
      g->pending_wrap = false;
    }
  }
  // 双宽字符落在最后一列放不下时，清空最后一列并自动折到下一行第 0 列
  if (w == 2 && g->cur_c == g->n_cols - 1) {
    if (p->auto_wrap) {
      vt_line_clear_range(&g->rows[g->cur_r], g->cur_c, g->cur_c + 1, p->pen_bg, p->pen_flags);
      g->rows[g->cur_r].wrapped = true;
      g->cur_c = 0;
      vt_linefeed(p);
    } else {
      return;
    }
  }

  VtLine *ln = &g->rows[g->cur_r];
  if (!ln->cells) return;
  vt_line_clear_range(ln, g->cur_c, g->cur_c + w, p->pen_bg, p->pen_flags);

  VtCell head;
  head.ch = cp;
  head.fg = p->pen_fg;
  head.bg = p->pen_bg;
  head.flags = (uint16_t)(p->pen_flags | (w == 2 ? VT_ATTR_WIDE_HEAD : 0));
  ln->cells[g->cur_c] = head;

  if (w == 2 && g->cur_c + 1 < g->n_cols) {
    VtCell cont;
    cont.ch = 0;
    cont.fg = p->pen_fg;
    cont.bg = p->pen_bg;
    cont.flags = (uint16_t)((p->pen_flags & ~VT_ATTR_WIDE_HEAD) | VT_ATTR_WIDE_CONT);
    ln->cells[g->cur_c + 1] = cont;
  }

  if (g->cur_c + w >= g->n_cols) {
    g->cur_c = g->n_cols - 1;
    g->pending_wrap = p->auto_wrap;
  } else {
    g->cur_c += w;
    g->pending_wrap = false;
  }
}

static void vt_enter_alt(PtyPane *p, bool clear_alt) {
  if (!p->alt_active) {
    p->primary.saved_r = p->primary.cur_r;
    p->primary.saved_c = p->primary.cur_c;
    p->primary.saved_fg = p->pen_fg;
    p->primary.saved_bg = p->pen_bg;
    p->primary.saved_flags = p->pen_flags;
    p->alt_active = true;
  }
  if (clear_alt) {
    for (int r = 0; r < p->alt.n_rows; r++) {
      vt_line_clear_range(&p->alt.rows[r], 0, p->alt.n_cols, 0, 0);
      p->alt.rows[r].wrapped = false;
    }
    p->alt.cur_r = 0;
    p->alt.cur_c = 0;
    p->alt.pending_wrap = false;
  }
}

static void vt_leave_alt(PtyPane *p) {
  if (p->alt_active) {
    p->alt_active = false;
    p->primary.cur_r = p->primary.saved_r < p->primary.n_rows ? p->primary.saved_r : p->primary.n_rows - 1;
    p->primary.cur_c = p->primary.saved_c < p->primary.n_cols ? p->primary.saved_c : p->primary.n_cols - 1;
    p->primary.pending_wrap = false;
    p->pen_fg = p->primary.saved_fg;
    p->pen_bg = p->primary.saved_bg;
    p->pen_flags = p->primary.saved_flags;
  }
}

// ---------- xterm 256 色转 0xRRGGBB（0..15 留作索引交由前端终端主题色板映射，实现换主题零终端重跑） ----------
static uint32_t vt_xterm256_rgb(uint32_t idx) {
  static const uint8_t cube[6] = {0, 95, 135, 175, 215, 255};
  if (idx >= 16 && idx <= 231) {
    uint32_t n = idx - 16;
    uint32_t r = cube[(n / 36) % 6];
    uint32_t g = cube[(n / 6) % 6];
    uint32_t b = cube[n % 6];
    return (r << 16) | (g << 8) | b;
  }
  if (idx >= 232 && idx <= 255) {
    uint32_t v = 8 + (idx - 232) * 10;
    return (v << 16) | (v << 8) | v;
  }
  return 0;
}

// 编码颜色为紧凑标记："" = 默认；"@0".."@15" = ANSI 16 主题色槽；"#rrggbb" = 256/24-bit 真彩
static void vt_format_color_tag(uint32_t val, bool is_idx, bool is_true, char out[12]) {
  if (is_true) {
    snprintf(out, 12, "#%06x", (unsigned)(val & 0xFFFFFFu));
    return;
  }
  if (is_idx) {
    uint32_t idx = val & 0xFFu;
    if (idx < 16u) {
      snprintf(out, 12, "@%u", (unsigned)idx);
      return;
    }
    snprintf(out, 12, "#%06x", (unsigned)vt_xterm256_rgb(idx));
    return;
  }
  out[0] = 0;
}

// ---------- 纯 C11 轻量 Git 分支检测（向上查找 .git/HEAD，零子进程 fork 开销） ----------
static void vt_detect_git_branch(const char *cwd, char out[128]) {
  out[0] = 0;
  if (!cwd || !cwd[0]) return;
  char dir[512];
  snprintf(dir, sizeof dir, "%s", cwd);
  for (int depth = 0; depth < 12 && dir[0]; depth++) {
    char head_path[640];
#ifdef _WIN32
    snprintf(head_path, sizeof head_path, "%s\\.git\\HEAD", dir);
#else
    snprintf(head_path, sizeof head_path, "%s/.git/HEAD", dir);
#endif
    FILE *f = fopen(head_path, "rb");
    if (!f) {
      // Git Worktree 情况下 .git 是指向 gitdir: <path> 的单行文件
      char git_file[640];
#ifdef _WIN32
      snprintf(git_file, sizeof git_file, "%s\\.git", dir);
#else
      snprintf(git_file, sizeof git_file, "%s/.git", dir);
#endif
      FILE *gf = fopen(git_file, "rb");
      if (gf) {
        char gline[512] = {0};
        if (fgets(gline, sizeof gline, gf) && !strncmp(gline, "gitdir:", 7)) {
          char *gp = gline + 7;
          while (*gp == ' ' || *gp == '\t') gp++;
          size_t gl = strlen(gp);
          while (gl > 0 && (gp[gl - 1] == '\n' || gp[gl - 1] == '\r')) gp[--gl] = 0;
          if (gp[0] == '/' || (gp[0] && gp[1] == ':')) snprintf(head_path, sizeof head_path, "%s/HEAD", gp);
          else snprintf(head_path, sizeof head_path, "%s/%s/HEAD", dir, gp);
          f = fopen(head_path, "rb");
        }
        fclose(gf);
      }
    }
    if (f) {
      char line[256] = {0};
      if (fgets(line, sizeof line, f)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = 0;
        const char *prefix = "ref: refs/heads/";
        if (!strncmp(line, prefix, strlen(prefix))) {
          snprintf(out, 128, "%s", line + strlen(prefix));
        } else if (l >= 7) {
          snprintf(out, 128, "%.7s", line);
        }
      }
      fclose(f);
      return;
    }
    // 退向父目录
    size_t dl = strlen(dir);
    while (dl > 1 && (dir[dl - 1] == '/' || dir[dl - 1] == '\\')) dir[--dl] = 0;
    char *slash = strrchr(dir, '/');
#ifdef _WIN32
    char *bslash = strrchr(dir, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
#endif
    if (!slash || slash == dir) break;
    *slash = 0;
  }
}

static const VtLine *vt_get_virtual_line(const PtyPane *p, int virt_idx, int total_sb, const VtGrid *g) {
  if (virt_idx < total_sb) {
    int slot = (p->sb_head + virt_idx) % p->sb_cap;
    return &p->sb_lines[slot];
  }
  int gr = virt_idx - total_sb;
  if (gr >= 0 && gr < g->n_rows) return &g->rows[gr];
  return NULL;
}

static int vt_trimmed_line_cols(const VtLine *ln) {
  if (!ln || !ln->cells) return 0;
  int end = ln->cols;
  while (end > 0) {
    const VtCell *c = &ln->cells[end - 1];
    if ((c->flags & VT_ATTR_WIDE_CONT) || (c->ch != ' ' && c->ch != 0) ||
        (c->flags & (VT_BG_IDX | VT_BG_TRUE | VT_ATTR_INVERSE | VT_ATTR_UNDERLINE))) {
      break;
    }
    end--;
  }
  return end;
}

typedef struct {
  int start16;
  int end16;
  char fg[12];
  char bg[12];
  uint16_t style_bits; // bit0=bold, bit1=dim, bit2=underline, bit3=cursor
} VtRleSpan;

static void vt_serialize_row_json(const VtLine *ln, int cursor_col, PtyBuf *out) {
  int trim_cols = vt_trimmed_line_cols(ln);
  if (cursor_col >= 0 && cursor_col + 1 > trim_cols) {
    trim_cols = cursor_col + 1;
    if (ln && trim_cols > ln->cols) trim_cols = ln->cols;
  }

  PtyBuf row_txt;
  pty_buf_init(&row_txt, (size_t)(trim_cols * 2 + 16));
  VtRleSpan spans[512];
  int n_spans = 0;
  int u16_pos = 0;

  for (int c = 0; c < trim_cols; c++) {
    VtCell cell = (ln && ln->cells && c < ln->cols) ? ln->cells[c] : vt_blank_cell(0, 0);
    if (cell.flags & VT_ATTR_WIDE_CONT) continue;
    uint32_t cp = cell.ch ? cell.ch : ' ';
    char u8[4];
    size_t u8_len = vt_utf8_encode(cp, u8);
    pty_buf_put_mem(&row_txt, u8, u8_len);
    int u16_w = vt_utf16_units(cp);

    char fg[12], bg[12];
    vt_format_color_tag(cell.fg, (cell.flags & VT_FG_IDX) != 0, (cell.flags & VT_FG_TRUE) != 0, fg);
    vt_format_color_tag(cell.bg, (cell.flags & VT_BG_IDX) != 0, (cell.flags & VT_BG_TRUE) != 0, bg);
    bool is_cursor = (c == cursor_col);
    bool inv = ((cell.flags & VT_ATTR_INVERSE) != 0) ^ is_cursor;
    if (inv) {
      char tmp[12];
      memcpy(tmp, fg, sizeof tmp);
      snprintf(fg, sizeof fg, "%s", bg[0] ? bg : "@bg");
      snprintf(bg, sizeof bg, "%s", tmp[0] ? tmp : "@fg");
    }
    uint16_t sbits = (uint16_t)(
      ((cell.flags & VT_ATTR_BOLD) ? 1u : 0u) |
      ((cell.flags & VT_ATTR_DIM) ? 2u : 0u) |
      ((cell.flags & VT_ATTR_UNDERLINE) ? 4u : 0u) |
      (is_cursor ? 8u : 0u)
    );

    if (fg[0] || bg[0] || sbits) {
      if (n_spans > 0) {
        VtRleSpan *prev = &spans[n_spans - 1];
        if (prev->end16 == u16_pos && prev->style_bits == sbits &&
            !strcmp(prev->fg, fg) && !strcmp(prev->bg, bg)) {
          prev->end16 = u16_pos + u16_w;
          u16_pos += u16_w;
          continue;
        }
      }
      if (n_spans < 512) {
        VtRleSpan *sp = &spans[n_spans++];
        sp->start16 = u16_pos;
        sp->end16 = u16_pos + u16_w;
        memcpy(sp->fg, fg, 12);
        memcpy(sp->bg, bg, 12);
        sp->style_bits = sbits;
      }
    }
    u16_pos += u16_w;
  }

  pty_buf_puts(out, "{\"text\":");
  pty_buf_json_str_n(out, row_txt.data ? row_txt.data : "", row_txt.len);
  pty_buf_puts(out, ",\"spans\":[");
  for (int i = 0; i < n_spans; i++) {
    if (i) pty_buf_putc(out, ',');
    pty_buf_printf(out, "[%d,%d,", spans[i].start16, spans[i].end16);
    pty_buf_json_str(out, spans[i].fg);
    pty_buf_putc(out, ',');
    pty_buf_json_str(out, spans[i].bg);
    pty_buf_printf(out, ",%u]", (unsigned)spans[i].style_bits);
  }
  pty_buf_puts(out, "]}");
  pty_buf_free(&row_txt);
}

static void vt_append_pane_meta_fields(PtyPane *p, int eff_scroll, PtyBuf *out) {
  if (!p->alt_active && strcmp(p->cwd, p->last_git_cwd) != 0) {
    snprintf(p->last_git_cwd, sizeof p->last_git_cwd, "%s", p->cwd);
    vt_detect_git_branch(p->cwd, p->git_branch);
  }
  VtGrid *g = vt_active_grid(p);
  int total_sb = p->alt_active ? 0 : p->sb_len;
  pty_buf_printf(out, "\"id\":%u,\"seq\":%llu,\"cols\":%d,\"rows\":%d,\"scrollbackLen\":%d,\"scrollOffset\":%d,",
                 p->id, (unsigned long long)p->seq, g->n_cols, g->n_rows, total_sb, eff_scroll);
  pty_buf_printf(out, "\"altScreen\":%s,\"appCursor\":%s,\"bracketedPaste\":%s,",
                 p->alt_active ? "true" : "false",
                 p->app_cursor ? "true" : "false",
                 p->bracketed_paste ? "true" : "false");
  pty_buf_printf(out, "\"mouseMode\":%d,\"cursorStyle\":%d,", p->mouse_mode, p->cursor_style);
  pty_buf_printf(out, "\"cursorRow\":%d,\"cursorCol\":%d,\"cursorVisible\":%s,",
                 g->cur_r, g->cur_c, p->cursor_visible ? "true" : "false");
  pty_buf_printf(out, "\"alive\":%s,\"exitCode\":%d,\"pid\":%u,",
                 p->alive ? "true" : "false", p->exit_code, p->pid);
  pty_buf_puts(out, "\"sessionId\":"); pty_buf_json_str(out, p->session_id);
  pty_buf_puts(out, ",\"windowId\":"); pty_buf_json_str(out, p->window_id);
  pty_buf_puts(out, ",\"title\":"); pty_buf_json_str(out, p->title);
  pty_buf_puts(out, ",\"cwd\":"); pty_buf_json_str(out, p->cwd);
  pty_buf_puts(out, ",\"gitBranch\":"); pty_buf_json_str(out, p->git_branch);
  pty_buf_puts(out, ",\"shell\":"); pty_buf_json_str(out, p->shell_path);
  pty_buf_puts(out, ",\"agentName\":"); pty_buf_json_str(out, p->agent_name);
  pty_buf_puts(out, ",\"agentState\":"); pty_buf_json_str(out, p->agent_state[0] ? p->agent_state : "idle");
  pty_buf_puts(out, ",\"agentKind\":"); pty_buf_json_str(out, p->agent_kind);
  pty_buf_puts(out, ",\"agentId\":"); pty_buf_json_str(out, p->agent_id);
  pty_buf_puts(out, ",\"agentTitle\":"); pty_buf_json_str(out, p->agent_title);
  pty_buf_puts(out, ",\"agentSummary\":"); pty_buf_json_str(out, p->agent_summary);
  pty_buf_puts(out, ",\"resumeCmd\":"); pty_buf_json_str(out, p->resume_cmd);
  pty_buf_printf(out, ",\"progressState\":%d,\"progressPct\":%d,\"unreadAlerts\":%d,\"lastAlert\":",
                 p->progress_state, p->progress_pct, p->unread_alerts);
  pty_buf_json_str(out, p->last_alert);
  pty_buf_puts(out, ",\"promptRows\":[");
  for (int i = 0; i < p->prompt_count; i++) {
    if (i) pty_buf_putc(out, ',');
    pty_buf_printf(out, "%d", p->prompt_rows[i]);
  }
  pty_buf_putc(out, ']');
}

static void vt_build_snapshot_json(PtyPane *p, int scroll_offset, bool show_cursor, PtyBuf *out) {
  VtGrid *g = vt_active_grid(p);
  int total_sb = p->alt_active ? 0 : p->sb_len;
  int eff_scroll = scroll_offset;
  if (eff_scroll < 0) eff_scroll = 0;
  if (eff_scroll > total_sb) eff_scroll = total_sb;
  int start_virt = total_sb - eff_scroll;

  pty_buf_putc(out, '{');
  vt_append_pane_meta_fields(p, eff_scroll, out);
  pty_buf_puts(out, ",\"lines\":[");
  for (int r = 0; r < g->n_rows; r++) {
    if (r) pty_buf_putc(out, ',');
    int virt = start_virt + r;
    const VtLine *ln = vt_get_virtual_line(p, virt, total_sb, g);
    int ccol = (show_cursor && p->cursor_visible && eff_scroll == 0 && r == g->cur_r) ? g->cur_c : -1;
    vt_serialize_row_json(ln, ccol, out);
  }
  pty_buf_puts(out, "]}");
}

static void vt_capture_text(const PtyPane *p, int max_lines, bool include_scrollback, bool trim_trailing, PtyBuf *out) {
  const VtGrid *g = p->alt_active ? &p->alt : &p->primary;
  int total_sb = (!p->alt_active && include_scrollback) ? p->sb_len : 0;
  int total = total_sb + g->n_rows;
  int start = (max_lines > 0 && max_lines < total) ? (total - max_lines) : 0;

  // 若启用 trim_trailing，先去掉底部完全空白的尾行
  int end_virt = total;
  if (trim_trailing) {
    while (end_virt > start) {
      const VtLine *ln = include_scrollback && !p->alt_active
        ? vt_get_virtual_line(p, end_virt - 1, p->sb_len, g)
        : &g->rows[end_virt - 1];
      if (vt_trimmed_line_cols(ln) > 0) break;
      end_virt--;
    }
  }

  for (int v = start; v < end_virt; v++) {
    const VtLine *ln = include_scrollback && !p->alt_active
      ? vt_get_virtual_line(p, v, p->sb_len, g)
      : &g->rows[v];
    int cols = ln ? (trim_trailing ? vt_trimmed_line_cols(ln) : ln->cols) : 0;
    for (int c = 0; c < cols; c++) {
      if (!ln || !ln->cells) break;
      if (ln->cells[c].flags & VT_ATTR_WIDE_CONT) continue;
      char u8[4];
      size_t n = vt_utf8_encode(ln->cells[c].ch ? ln->cells[c].ch : ' ', u8);
      pty_buf_put_mem(out, u8, n);
    }
    if (!trim_trailing) // 回滚行存的时候去掉了行尾空白，要求原样时补回来
      for (int c = cols; c < g->n_cols; c++) pty_buf_putc(out, ' ');
    if (v + 1 < end_virt) pty_buf_putc(out, '\n');
  }
}

static char vt_ascii_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static bool vt_substr_match(const char *hay, size_t hlen, const char *needle, size_t nlen, bool cs, size_t *out_pos) {
  if (!nlen || nlen > hlen) return false;
  for (size_t i = 0; i + nlen <= hlen; i++) {
    bool ok = true;
    for (size_t k = 0; k < nlen; k++) {
      char a = hay[i + k], b = needle[k];
      if (!(cs ? (a == b) : (vt_ascii_lower(a) == vt_ascii_lower(b)))) { ok = false; break; }
    }
    if (ok) {
      if (out_pos) *out_pos = i;
      return true;
    }
  }
  return false;
}

static void vt_search_screen_json(const PtyPane *p, const char *query, bool cs, int max_hits, PtyBuf *out) {
  const VtGrid *g = p->alt_active ? &p->alt : &p->primary;
  int total_sb = p->alt_active ? 0 : p->sb_len;
  int total = total_sb + g->n_rows;
  size_t qlen = query ? strlen(query) : 0;
  if (max_hits <= 0 || max_hits > 500) max_hits = 200;

  pty_buf_puts(out, "{\"matches\":[");
  int count = 0;
  if (qlen > 0) {
    PtyBuf line_buf;
    pty_buf_init(&line_buf, 256);
    for (int v = total - 1; v >= 0 && count < max_hits; v--) {
      line_buf.len = 0;
      if (line_buf.data) line_buf.data[0] = 0;
      const VtLine *ln = vt_get_virtual_line(p, v, total_sb, g);
      int cols = vt_trimmed_line_cols(ln);
      for (int c = 0; c < cols; c++) {
        if (ln->cells[c].flags & VT_ATTR_WIDE_CONT) continue;
        char u8[4];
        size_t n = vt_utf8_encode(ln->cells[c].ch ? ln->cells[c].ch : ' ', u8);
        pty_buf_put_mem(&line_buf, u8, n);
      }
      size_t pos = 0;
      if (line_buf.data && vt_substr_match(line_buf.data, line_buf.len, query, qlen, cs, &pos)) {
        if (count > 0) pty_buf_putc(out, ',');
        // 计算将该行滚入视口中央所需的 scrollOffset
        int target_scroll = total_sb - (v - g->n_rows / 2);
        if (target_scroll < 0) target_scroll = 0;
        if (target_scroll > total_sb) target_scroll = total_sb;
        pty_buf_printf(out, "{\"virtualLine\":%d,\"scrollOffset\":%d,\"byteCol\":%u,\"preview\":",
                       v, target_scroll, (unsigned)pos);
        pty_buf_json_str_n(out, line_buf.data, line_buf.len > 160 ? 160 : line_buf.len);
        pty_buf_putc(out, '}');
        count++;
      }
    }
    pty_buf_free(&line_buf);
  }
  pty_buf_printf(out, "],\"count\":%d}", count);
}
