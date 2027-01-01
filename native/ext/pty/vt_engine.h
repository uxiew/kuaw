// 终端引擎：转义序列解析、屏幕与回滚、按键编码、粘贴全部交给 libghostty-vt。这里只做它不管的三件事：
// 把它的回调归纳成窗格元数据（标题、目录、智能体状态、通知），记住提示符在哪几行，把屏幕转成前端要的 JSON。
// 除非特别说明，下面的函数都要在持有 p->mu 时调用：libghostty-vt 自己不加锁，读线程和界面线程会同时进来。
#pragma once
#include "pty_proc.h"
#include "../sha256.h"
#include <time.h>

// vt_feed 的返回值：这一段输出里发生了什么，由调用方解锁后再通知前端
enum {
  VT_EV_TITLE = 1 << 0,
  VT_EV_CWD = 1 << 1,
  VT_EV_AGENT = 1 << 2,
  VT_EV_ALERT = 1 << 3,
  VT_EV_CLIP = 1 << 4,
  VT_EV_BELL = 1 << 5,
  VT_EV_FG = 1 << 6,       // 换了前台程序
  VT_EV_CMD_DONE = 1 << 7, // OSC 133 命令执行完毕
  VT_EV_PORTS = 1 << 8     // 子进程树 TCP 监听端口变化
};

// ---------- 字符串工具与 Bidi/零宽伪造清洗 ----------
/** 拷进定长缓冲，放不下就在整个字符的边界截断：截出半个汉字的话，整段 JSON 都会带上乱码 */
static void vt_put(char *dst, size_t cap, const void *src, size_t n) {
  const uint8_t *s = (const uint8_t *)src;
  if (n >= cap) {
    n = cap - 1;
    while (n > 0 && (s[n] & 0xC0) == 0x80) n--;
  }
  if (n) memcpy(dst, s, n);
  dst[n] = 0;
}

/** 剥离不可信终端标题/通知中的控制字符、Bidi 双向覆盖符（Trojan Source）与零宽隐形格式符 */
static void vt_sanitize_inplace(char *s) {
  if (!s) return;
  uint8_t *r = (uint8_t *)s, *w = (uint8_t *)s;
  while (*r) {
    uint8_t b0 = r[0];
    if (b0 < 0x20 || b0 == 0x7F) { r++; continue; }
    if (b0 == 0xC2 && r[1] >= 0x80 && r[1] <= 0x9F) { r += 2; continue; } // C1 controls
    if (b0 == 0xD8 && r[1] == 0x9C) { r += 2; continue; } // U+061C ALM
    if (b0 == 0xE2 && r[1] == 0x80 && ((r[2] >= 0x8B && r[2] <= 0x8F) || (r[2] >= 0xAA && r[2] <= 0xAE))) {
      r += 3; continue; // U+200B..U+200F & U+202A..U+202E Bidi overrides
    }
    if (b0 == 0xE2 && r[1] == 0x81 && r[2] >= 0xA0 && r[2] <= 0xA9) {
      r += 3; continue; // U+2060..U+2069 Word Joiner & Bidi isolates
    }
    if (b0 == 0xEF && r[1] == 0xBB && r[2] == 0xBF) {
      r += 3; continue; // U+FEFF BOM / ZWNBSP
    }
    *w++ = *r++;
  }
  *w = 0;
}

static void vt_put_clean(char *dst, size_t cap, const void *src, size_t n) {
  vt_put(dst, cap, src, n);
  vt_sanitize_inplace(dst);
}

static char vt_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static bool vt_ieq_n(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (!a[i] || vt_lower(a[i]) != vt_lower(b[i])) return false;
  return true;
}

static int vt_hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  c = vt_lower(c);
  return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

/** 是不是合法的 UTF-8，并且不含控制字符（C0、DEL、C1） */
static bool vt_clean_utf8(const uint8_t *s, size_t n) {
  for (size_t i = 0; i < n;) {
    uint32_t c = s[i++];
    int more = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
    if (more < 0 || i + (size_t)more > n) return false;
    if (more) c &= 0x3Fu >> more;
    for (int k = 0; k < more; k++) {
      if ((s[i] & 0xC0) != 0x80) return false;
      c = c << 6 | (s[i++] & 0x3Fu);
    }
    static const uint32_t least[] = {0, 0x80, 0x800, 0x10000};
    if (c < least[more] || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000) || c < 0x20 || (c >= 0x7F && c < 0xA0)) return false;
  }
  return true;
}

/** 解一段标准 Base64（结尾的 = 可以省，写了就得写对），返回字节数；格式不对、放不下、不是干净的 UTF-8 都返回 -1 */
static int vt_b64_text(const char *s, size_t n, char *out, size_t cap) {
  size_t pad = 0, o = 0;
  while (pad < n && s[n - 1 - pad] == '=') pad++;
  if (pad && n % 4) return -1;
  n -= pad;
  if (n % 4 == 1 || pad > 2 || (pad && pad != 4 - n % 4)) return -1;
  uint32_t acc = 0;
  int bits = 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    int v = (c >= 'A' && c <= 'Z') ? c - 'A' : (c >= 'a' && c <= 'z') ? c - 'a' + 26 : (c >= '0' && c <= '9') ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
    if (v < 0) return -1;
    acc = (acc << 6) | (uint32_t)v;
    if ((bits += 6) < 8) continue;
    bits -= 8;
    if (o + 1 >= cap) return -1;
    out[o++] = (char)(uint8_t)(acc >> bits);
  }
  out[o] = 0;
  return vt_clean_utf8((const uint8_t *)out, o) ? (int)o : -1;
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

// ---------- 窗格元数据 ----------
static void vt_set_cwd(PtyPane *p, const char *dir) {
  if (!dir[0]) return;
  snprintf(p->cwd, sizeof p->cwd, "%s", dir);
  snprintf(p->last_git_cwd, sizeof p->last_git_cwd, "%s", dir);
  vt_detect_git_branch(dir, p->git_branch);
  p->ev |= VT_EV_CWD;
}

static bool vt_state_is(const PtyPane *p, const char *s) { return !strcmp(p->agent_state, s); }
static void vt_set_state(PtyPane *p, const char *s) {
  snprintf(p->agent_state, sizeof p->agent_state, "%s", s);
  p->ev |= VT_EV_AGENT;
}
static void vt_alert(PtyPane *p, const char *text) {
  p->unread_alerts++;
  vt_put_clean(p->last_alert, sizeof p->last_alert, text, strlen(text));
  p->ev |= VT_EV_ALERT;
}

/** 从标题认出智能体。只认开头的程序名（前面可以有状态符号，比如 "✳ Claude Code"）：到处找的话，目录叫 /tmp/claude-1 也会被当成 Claude */
static void vt_infer_agent(PtyPane *p) {
  static const char *const names[] = {"claude", "codex", "gemini", "opencode", "aider"};
  const char *t = p->title;
  while ((uint8_t)*t >= 0x80 || *t == ' ' || *t == '*' || *t == '[' || *t == '(') t++;
  for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
    size_t n = strlen(names[i]);
    if (!vt_ieq_n(t, names[i], n)) continue;
    char c = vt_lower(t[n]);
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '/' || c == '\\') continue;
    snprintf(p->agent_name, sizeof p->agent_name, "%s", names[i]);
    return;
  }
}

/**
 * 智能体报告一次状态，来源是 OSC 7501 或 `kex agent` 命令。按协议每次报告整条替换：没带的字段就是没有，不沿用上一次的。
 * 唯一的例外是程序名，没带时沿用，因为后续报告通常省略它。
 */
static void vt_apply_status(PtyPane *p, const char *state, const char *kind, int progress) {
  if (!strcmp(state, "clear")) {
    p->agent_kind[0] = p->agent_title[0] = p->agent_summary[0] = p->agent_id[0] = 0;
    p->progress_state = p->progress_pct = 0;
    p->status_progress = false;
    vt_set_state(p, "idle");
    return;
  }
  snprintf(p->agent_kind, sizeof p->agent_kind, "%s", kind);
  if (!p->agent_summary[0]) snprintf(p->agent_summary, sizeof p->agent_summary, "%s", p->agent_title);
  // 进度条有两个来源：这里，和 OSC 9;4。这次没报进度时，只收回自己上次报的，不去动 OSC 9;4 的
  if (progress >= 0 || p->status_progress) {
    p->progress_pct = progress < 0 ? 0 : progress > 100 ? 100 : progress;
    p->progress_state = progress > 0 ? 1 : 0;
    p->status_progress = progress >= 0;
  }
  if (state[0]) vt_set_state(p, state);
  p->ev |= VT_EV_AGENT;
  if (vt_state_is(p, "blocked") || vt_state_is(p, "attention") || vt_state_is(p, "error") || vt_state_is(p, "done")) {
    char fallback[128];
    snprintf(fallback, sizeof fallback, "%s: %s", p->agent_name[0] ? p->agent_name : "agent", p->agent_state);
    vt_alert(p, p->agent_summary[0] ? p->agent_summary : fallback);
  }
}

/** `kex agent` 命令走本地控制接口发来的 JSON */
static int vt_status_from_json(PtyPane *p, const char *json) {
  char state[32], kind[32], name[64];
  p->ev = 0;
  pty_json_get_str(json, "state", state, sizeof state);
  pty_json_get_str(json, "kind", kind, sizeof kind);
  if (pty_json_get_str(json, "agent", name, sizeof name) && name[0]) {
    vt_sanitize_inplace(name);
    snprintf(p->agent_name, sizeof p->agent_name, "%s", name);
  }
  pty_json_get_str(json, "id", p->agent_id, sizeof p->agent_id);
  pty_json_get_str(json, "title", p->agent_title, sizeof p->agent_title);
  pty_json_get_str(json, "summary", p->agent_summary, sizeof p->agent_summary);
  vt_sanitize_inplace(p->agent_title);
  vt_sanitize_inplace(p->agent_summary);
  vt_apply_status(p, state, kind, pty_json_get_int(json, "progress", -1));
  p->seq++;
  return p->ev;
}

#if KUAW_PTY_MOBILE
// iOS / Android 不允许起子进程，窗格根本建不起来，这些只为让同一份代码能编过
static bool vt_init(PtyPane *p, int cols, int rows, int scrollback) { p->cols = cols; p->rows = rows; return true; }
static void vt_free(PtyPane *p) {}
static int vt_feed(PtyPane *p, const uint8_t *data, size_t len) { return 0; }
static void vt_resize(PtyPane *p, int cols, int rows) {}
static void vt_meta_json(PtyPane *p, int scroll, PtyBuf *out) {}
static void vt_snapshot_json(PtyPane *p, int scroll, bool show_cursor, PtyBuf *out) {}
static void vt_capture(PtyPane *p, int max_lines, bool history, bool trim, PtyBuf *out) {}
static void vt_search_json(PtyPane *p, const char *query, bool cs, int max_hits, PtyBuf *out) {}
static size_t vt_encode_key(PtyPane *p, const char *name, char *out, size_t cap) { return 0; }
static void vt_encode_paste(PtyPane *p, const char *text, size_t n, bool always, PtyBuf *out) {}
static void vt_scroll_by(PtyPane *p, const char *to, int delta) {}
static void vt_find(PtyPane *p, const char *needle, int step, size_t *count, size_t *index) { *count = *index = 0; }
#else

// ---------- libghostty-vt 回调（都在 vt_feed 里同步触发，所以已经持锁；不能在里面写 PTY 或通知前端） ----------
static void vt_on_write(GhosttyTerminal t, void *ud, const uint8_t *data, size_t len) {
  pty_buf_put_mem(&((PtyPane *)ud)->reply, (const char *)data, len);
}
static void vt_on_bell(GhosttyTerminal t, void *ud) { ((PtyPane *)ud)->ev |= VT_EV_BELL; }

static void vt_on_title(GhosttyTerminal t, void *ud) {
  PtyPane *p = (PtyPane *)ud;
  GhosttyString s = {0};
  if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_TITLE, &s) != GHOSTTY_SUCCESS) return;
  vt_put_clean(p->title, sizeof p->title, s.ptr, s.len);
  vt_infer_agent(p);
  p->ev |= VT_EV_TITLE;
}

/** 库给的是 shell 原样发来的内容：可能是 file://主机名/百分号编码的路径，也可能直接是路径 */
static void vt_on_pwd(GhosttyTerminal t, void *ud) {
  GhosttyString s = {0};
  if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_PWD, &s) != GHOSTTY_SUCCESS || !s.len) return;
  char raw[1024], dir[512];
  vt_put(raw, sizeof raw, s.ptr, s.len);
  const char *src = raw;
  if (!strncmp(raw, "file://", 7)) {
    src = strchr(raw + 7, '/');
    if (!src) return;
#ifdef _WIN32
    if (src[1] && src[2] == ':') src++; // file:///C:/x 里盘符前的斜杠不是路径的一部分
#endif
  }
  size_t o = 0;
  for (; *src && o + 1 < sizeof dir; src++) {
    int hi = src != raw && *src == '%' ? vt_hex_digit(src[1]) : -1, lo = hi >= 0 ? vt_hex_digit(src[2]) : -1;
    if (lo < 0) { dir[o++] = *src; continue; }
    dir[o++] = (char)(hi << 4 | lo);
    src += 2;
  }
  dir[o] = 0;
  ((PtyPane *)ud)->cwd_told = true;
  vt_set_cwd((PtyPane *)ud, dir);
}

static void vt_on_notify(GhosttyTerminal t, void *ud, const GhosttyTerminalDesktopNotification *n) {
  PtyPane *p = (PtyPane *)ud;
  char text[256];
  size_t o = 0;
  if (n->title.len) {
    vt_put_clean(text, sizeof text - 3, n->title.ptr, n->title.len);
    o = strlen(text);
    if (n->body.len) { memcpy(text + o, ": ", 3); o += 2; }
  }
  if (n->body.len || !o) vt_put_clean(text + o, sizeof text - o, n->body.ptr, n->body.len);
  if (!text[0]) return;
  vt_alert(p, text);
  if (vt_state_is(p, "idle") || vt_state_is(p, "working")) vt_set_state(p, "attention");
}

static void vt_on_progress(GhosttyTerminal t, void *ud, const GhosttyTerminalProgressReport *r) {
  PtyPane *p = (PtyPane *)ud;
  p->progress_state = (int)r->state;
  p->progress_pct = r->state == GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE || r->progress < 0 ? 0 : r->progress;
  p->status_progress = false;
  p->ev |= VT_EV_AGENT;
}

static void vt_on_status(GhosttyTerminal t, void *ud, const GhosttyTerminalProgramStatus *r) {
  static const char *const states[] = {"idle", "working", "done", "blocked", "error", "clear"}, *const kinds[] = {"", "permission", "question", "auth"};
  PtyPane *p = (PtyPane *)ud;
  size_t st = (size_t)r->state, kd = (size_t)r->kind;
  if (st >= sizeof states / sizeof *states) return;
  char id[sizeof p->agent_id];
  vt_put(id, sizeof id, r->id.ptr, r->id.len);
  // 清除某一条时，只有它是我们正显示的那条、或是那条的上级（build 是 build/test 的上级）才算数
  size_t n = strlen(id);
  if (r->state == GHOSTTY_PROGRAM_STATUS_STATE_CLEAR && n && (strncmp(p->agent_id, id, n) || (p->agent_id[n] && p->agent_id[n] != '/'))) return;
  memcpy(p->agent_id, id, sizeof id);
  if (r->app.len) vt_put_clean(p->agent_name, sizeof p->agent_name, r->app.ptr, r->app.len);
  vt_put_clean(p->agent_title, sizeof p->agent_title, r->title.ptr, r->title.len);
  vt_put_clean(p->agent_summary, sizeof p->agent_summary, r->message.ptr, r->message.len);
  vt_apply_status(p, states[st], kd < sizeof kinds / sizeof *kinds ? kinds[kd] : "", r->progress);
}

/** 剪贴板内容可能很大，所以按实际长度分配；要不要真写进系统剪贴板由前端决定 */
static void vt_on_clipboard(GhosttyTerminal t, void *ud, const GhosttyClipboardWrite *w) {
  PtyPane *p = (PtyPane *)ud;
  GhosttyClipboardWriteReply rep = GHOSTTY_INIT_SIZED(GhosttyClipboardWriteReply);
  rep.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_UNSUPPORTED;
  for (size_t i = 0; i < w->contents_len; i++) {
    const GhosttyClipboardContent *c = &w->contents[i];
    if (c->mime.len < 10 || memcmp(c->mime.ptr, "text/plain", 10) || !c->data.len) continue;
    char *s = (char *)malloc(c->data.len + 1);
    if (!s) break;
    memcpy(s, c->data.ptr, c->data.len);
    s[c->data.len] = 0;
    free(p->clip);
    p->clip = s;
    p->ev |= VT_EV_CLIP;
    rep.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_SUCCESS;
    break;
  }
  w->reply(w, &rep);
}

static bool vt_prompt_at(GhosttyTrackedGridRef ref, uint32_t *y) {
  GhosttyPointCoordinate at;
  if (ghostty_tracked_grid_ref_point(ref, GHOSTTY_POINT_TAG_SCREEN, &at) != GHOSTTY_SUCCESS) return false;
  *y = at.y;
  return true;
}
/** 记住当前行是一条提示符。用跟踪引用而不是行号：回滚淘汰旧行、改列宽重新折行之后，它仍指着同一行内容 */
static void vt_mark_prompt(PtyPane *p) {
  GhosttyTerminalScreen scr = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  uint16_t y = 0;
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &scr);
  if (scr != GHOSTTY_TERMINAL_SCREEN_PRIMARY || ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_CURSOR_Y, &y) != GHOSTTY_SUCCESS) return;
  GhosttyPoint pt = {.tag = GHOSTTY_POINT_TAG_ACTIVE, .value = {.coordinate = {.x = 0, .y = y}}};
  GhosttyTrackedGridRef ref = NULL;
  if (ghostty_terminal_grid_ref_track(p->term, pt, &ref) != GHOSTTY_SUCCESS) return;
  uint32_t now = 0, last = 0;
  bool dup = p->prompt_count > 0 && vt_prompt_at(ref, &now) && vt_prompt_at(p->prompts[p->prompt_count - 1], &last) && now == last;
  if (dup) { ghostty_tracked_grid_ref_free(ref); return; } // 改窗口大小后 shell 会把同一条提示符重画一遍
  if (p->prompt_count == KUAW_PTY_MAX_PROMPTS) {
    ghostty_tracked_grid_ref_free(p->prompts[0]);
    memmove(&p->prompts[0], &p->prompts[1], (KUAW_PTY_MAX_PROMPTS - 1) * sizeof p->prompts[0]);
    p->prompt_count--;
  }
  p->prompts[p->prompt_count++] = ref;
}

static void vt_finish_cmd_timing(PtyPane *p) {
  if (!p->cmd_start_ns) return;
  uint64_t now = p->host && p->host->now_ns ? p->host->now_ns() : 0;
  uint64_t dur_ms = (now > p->cmd_start_ns) ? (now - p->cmd_start_ns) / 1000000ull : 0;
  p->last_cmd_ms = dur_ms > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)dur_ms;
  p->cmd_start_ns = 0;
  p->ev |= VT_EV_CMD_DONE | VT_EV_AGENT;
}

static void vt_on_prompt(GhosttyTerminal t, void *ud, const GhosttyTerminalSemanticPrompt *e) {
  PtyPane *p = (PtyPane *)ud;
  if (e->kind == GHOSTTY_SEMANTIC_PROMPT_PROMPT_START && e->prompt_kind == GHOSTTY_SEMANTIC_PROMPT_PROMPT_PRIMARY) {
    vt_finish_cmd_timing(p);
    vt_mark_prompt(p);
    // 回到提示符说明程序已经退出，"进行中""等你确认"不可能还成立；"完成""出错"要留到人看过为止
    if (vt_state_is(p, "working") || vt_state_is(p, "blocked") || vt_state_is(p, "attention")) {
      p->agent_kind[0] = 0;
      p->progress_state = p->progress_pct = 0;
      vt_set_state(p, "idle");
    }
  } else if (e->kind == GHOSTTY_SEMANTIC_PROMPT_OUTPUT_START) {
    uint64_t now = p->host && p->host->now_ns ? p->host->now_ns() : 0;
    p->cmd_start_ns = now ? now : 1ull;
    if (!p->agent_name[0]) vt_set_state(p, "working");
  } else if (e->kind == GHOSTTY_SEMANTIC_PROMPT_COMMAND_END) {
    vt_finish_cmd_timing(p);
    if (!p->agent_name[0] && vt_state_is(p, "working")) vt_set_state(p, "idle");
  }
}

/** 正整数，不许有前导零；不合格返回 0 */
static uint64_t vt_uint(const char *s, size_t n) {
  uint64_t v = 0;
  if (!n || n > 15 || *s == '0') return 0;
  for (size_t i = 0; i < n; i++) {
    if (s[i] < '0' || s[i] > '9') return 0;
    v = v * 10 + (uint64_t)(s[i] - '0');
  }
  return v;
}

/**
 * OSC 7577：程序告诉终端"重启后用这条命令把我带回来"。规范：https://www.superlogical.com/rex/docs/build/program-resume
 * 这条命令以后会自动执行，而终端里显示的任何文字都可能带着这种序列（cat 一个文件、ssh 到别人的机器）。
 * 所以先验 mac：只有从环境变量里拿到令牌的程序才算得出来。验不过就当没看见，也不能动已有的记录。
 */
static void vt_on_unknown(GhosttyTerminal t, void *ud, const GhosttyTerminalUnknownSequence *u) {
  enum { PID, TIME, ARGV, CWD, CLEAR, NEED, KEYS };
  static const char *const names[KEYS] = {"pid", "time", "argv", "cwd", "clear", "need"};
  struct { const char *v; size_t n; } k[KEYS] = {{0}};
  PtyPane *p = (PtyPane *)ud;
  if (u->tag != GHOSTTY_TERMINAL_UNKNOWN_SEQUENCE_OSC || u->value.osc.truncated || !p->osc7577_token[0]) return;
  const char *s = (const char *)u->value.osc.content.ptr;
  size_t n = u->value.osc.content.len;
  if (n <= 5 + 69 || memcmp(s, "7577;", 5) || memcmp(s + n - 69, ":mac=", 5)) return;
  s += 5;
  n -= 5 + 69;

  static const char hx[] = "0123456789abcdef";
  uint8_t dig[32], diff = 0;
  ExtSha256 h;
  ext_sha256_init(&h);
  ext_sha256_update(&h, s, n);
  ext_sha256_update(&h, ":", 1);
  ext_sha256_update(&h, p->osc7577_token, strlen(p->osc7577_token));
  ext_sha256_final(&h, dig);
  for (int i = 0; i < 64; i++) diff |= (uint8_t)(s[n + 5 + (size_t)i] ^ hx[i & 1 ? dig[i / 2] & 15 : dig[i / 2] >> 4]);
  if (diff) return;

  bool ok = true;
  for (const char *c = s, *end = s + n; c <= end;) {
    const char *stop = (const char *)memchr(c, ':', (size_t)(end - c));
    if (!stop) stop = end;
    const char *eq = (const char *)memchr(c, '=', (size_t)(stop - c));
    if (!eq || eq == c) ok = false;
    for (const char *q = c; eq && q < eq; q++) ok = ok && *q >= 'a' && *q <= 'z';
    for (int i = 0; eq && i < KEYS; i++) {
      if (strlen(names[i]) != (size_t)(eq - c) || memcmp(names[i], c, (size_t)(eq - c))) continue;
      ok = ok && !k[i].v;
      k[i].v = eq + 1;
      k[i].n = (size_t)(stop - eq - 1);
    }
    c = stop + 1;
  }
  uint64_t at = k[TIME].v ? vt_uint(k[TIME].v, k[TIME].n) : 0, pid = k[PID].v ? vt_uint(k[PID].v, k[PID].n) : 0, now = (uint64_t)time(NULL);
  if (!at || !pid || at + 60 < now || at > now + 60) return; // 超过一分钟的是录屏回放之类的旧报告
  if (pid == p->resume_pid && at < p->resume_time) return;

  // 到这里能确定是本窗格里的程序发的。下面任何一条不合格，它以前报的命令也要作废：说明命令变了，再用旧的就错了
  for (size_t i = 0, from = 0; k[NEED].v && i <= k[NEED].n; i++) {
    if (i < k[NEED].n && k[NEED].v[i] != ',') continue;
    bool known = false;
    for (int j = 0; j < KEYS; j++) known = known || (strlen(names[j]) == i - from && !memcmp(names[j], k[NEED].v + from, i - from));
    ok = ok && known;
    from = i + 1;
  }
  ok = ok && !k[ARGV].v != !k[CLEAR].v && (!k[CLEAR].v || (k[CLEAR].n == 1 && *k[CLEAR].v == '1'));
#if defined(_WIN32)
  ok = false; // 查不出前台是谁，没法核对
  uint64_t start = 0;
#else
  PtyProc who = {0};
  ok = ok && (pid_t)pid == p->fg_pid && pty_proc_info((pid_t)pid, &who) && geteuid() != 0; // root 不收：权限低的子进程也可能拿到令牌，等于替它提权
  uint64_t start = who.start;
#endif

  char text[2048];
  PtyBuf js;
  pty_buf_init(&js, 256);
  pty_buf_puts(&js, "{\"argv\":[");
  for (size_t i = 0, from = 0; ok && k[ARGV].v && i <= k[ARGV].n; i++) {
    if (i < k[ARGV].n && k[ARGV].v[i] != ',') continue;
    int len = vt_b64_text(k[ARGV].v + from, i - from, text, sizeof text);
    if (!from) ok = len > 0 && text[0] != '-' && (text[0] == '/' || !strchr(text, '/')); // 程序名：要么光是名字，要么绝对路径
    ok = ok && len >= 0;
    if (from) pty_buf_putc(&js, ',');
    if (ok) pty_buf_json_str(&js, text);
    from = i + 1;
  }
  pty_buf_putc(&js, ']');
  if (ok && k[CWD].v) {
    ok = vt_b64_text(k[CWD].v, k[CWD].n, text, sizeof text) > 0 && text[0] == '/';
    pty_buf_puts(&js, ",\"cwd\":");
    pty_buf_json_str(&js, text);
  }
  pty_buf_putc(&js, '}');
  bool keep = ok && k[ARGV].v && !js.oom;
  if (keep || pid == p->resume_pid) {
    pty_buf_free(&p->resume);
    if (keep) p->resume = js;
    p->ev |= VT_EV_AGENT;
  }
  if (!keep) pty_buf_free(&js);
  if (keep || pid == p->resume_pid) {
    p->resume_pid = (uint32_t)pid;
    p->resume_start = start;
    p->resume_time = at;
  }
}

/** 程序在画一帧（?2026）：画完之前不通知前端，否则会看到半帧 */
static void vt_on_hold(GhosttyTerminal t, void *ud, bool held) {
  PtyPane *p = (PtyPane *)ud;
  p->held_since = held ? (p->host && p->host->now_ns ? p->host->now_ns() : 0) : 0;
}

// ---------- 生命周期 ----------
static void vt_free(PtyPane *p) {
  for (int i = 0; i < p->prompt_count; i++) ghostty_tracked_grid_ref_free(p->prompts[i]);
  p->prompt_count = 0;
  ghostty_render_state_row_cells_free(p->view_cells);
  ghostty_render_state_row_iterator_free(p->view_rows);
  ghostty_render_state_free(p->view);
  ghostty_search_free(p->find);
  ghostty_terminal_free(p->term);
  p->find = NULL;
  p->view_cells = NULL;
  p->view_rows = NULL;
  p->view = NULL;
  p->term = NULL;
  pty_buf_free(&p->reply);
  pty_buf_free(&p->out);
  pty_buf_free(&p->resume);
  free(p->clip);
  p->clip = NULL;
#ifndef _WIN32
  free(p->type_first);
  p->type_first = NULL;
#endif
}

static bool vt_init(PtyPane *p, int cols, int rows, int scrollback) {
  if (cols < 8) cols = KUAW_PTY_DEFAULT_COLS;
  if (cols > KUAW_PTY_MAX_COLS) cols = KUAW_PTY_MAX_COLS;
  if (rows < 2) rows = KUAW_PTY_DEFAULT_ROWS;
  if (rows > KUAW_PTY_MAX_ROWS) rows = KUAW_PTY_MAX_ROWS;
  if (scrollback < 100) scrollback = KUAW_PTY_DEFAULT_SCROLLBACK;
  if (scrollback > 20000) scrollback = 20000;
  if (ghostty_terminal_new(NULL, &p->term, (uint16_t)cols, (uint16_t)rows) != GHOSTTY_SUCCESS) return false;
  p->cols = cols;
  p->rows = rows;
  pty_buf_init(&p->reply, 64);

  // 字节上限默认只有 1 万字节，不放开的话行数设多少都没用；按回滚行数等比设上限（默认 3000 行 -> 6 MB），避免多窗格狂刷超长日志时单窗格膨胀到 64 MB
  size_t max_lines = (size_t)scrollback, max_bytes = max_lines * 2048u, osc_max = 2048;
  if (max_bytes < ((size_t)4 << 20)) max_bytes = (size_t)4 << 20;
  if (max_bytes > ((size_t)48 << 20)) max_bytes = (size_t)48 << 20;
  uint64_t no_images = 0; // 还画不了图片，关掉它，程序探测到不支持就会退回文字
  const struct { GhosttyTerminalOption opt; const void *val; } opts[] = {
    {GHOSTTY_TERMINAL_OPT_USERDATA, p},
    {GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES, &max_lines},
    {GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &max_bytes},
    {GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_STORAGE_LIMIT, &no_images},
    {GHOSTTY_TERMINAL_OPT_UNKNOWN_MAX_BYTES, &osc_max},
    {GHOSTTY_TERMINAL_OPT_WRITE_PTY, (const void *)vt_on_write},
    {GHOSTTY_TERMINAL_OPT_BELL, (const void *)vt_on_bell},
    {GHOSTTY_TERMINAL_OPT_TITLE_CHANGED, (const void *)vt_on_title},
    {GHOSTTY_TERMINAL_OPT_PWD_CHANGED, (const void *)vt_on_pwd},
    {GHOSTTY_TERMINAL_OPT_DESKTOP_NOTIFICATION, (const void *)vt_on_notify},
    {GHOSTTY_TERMINAL_OPT_PROGRESS_REPORT, (const void *)vt_on_progress},
    {GHOSTTY_TERMINAL_OPT_PROGRAM_STATUS, (const void *)vt_on_status},
    {GHOSTTY_TERMINAL_OPT_CLIPBOARD_WRITE, (const void *)vt_on_clipboard},
    {GHOSTTY_TERMINAL_OPT_SEMANTIC_PROMPT, (const void *)vt_on_prompt},
    {GHOSTTY_TERMINAL_OPT_UNKNOWN_SEQUENCE, (const void *)vt_on_unknown},
    {GHOSTTY_TERMINAL_OPT_RENDER_HOLD, (const void *)vt_on_hold},
  };
  for (size_t i = 0; i < sizeof opts / sizeof *opts; i++) {
    GhosttyResult r = ghostty_terminal_set(p->term, opts[i].opt, opts[i].val);
    if (r != GHOSTTY_SUCCESS && r != GHOSTTY_UNSUPPORTED) { vt_free(p); return false; }
  }
  // 组合 emoji（👩‍💻 由三个码点拼成）按一个字占两格算，和 Ghostty 的默认一致；关着的话会拆成好几个
  GhosttyTerminalModeConfig cluster = {.mode = GHOSTTY_MODE_GRAPHEME_CLUSTER, .value = true};
  (void)ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_MODE_DEFAULT, &cluster);
#ifdef _WIN32
  bool pull = false; // ConPTY 自己存着一份没有回滚的屏幕，拉高窗口时从回滚往回取行，两边内容就对不上了
  (void)ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_RESIZE_PULL_SCROLLBACK, &pull);
#endif
  return true;
}

/** 喂一段程序输出，返回发生了什么（VT_EV_*）；要写回给程序的应答攒在 p->reply 里 */
static int vt_feed(PtyPane *p, const uint8_t *data, size_t len) {
  p->ev = 0;
  p->reply.len = 0;
  ghostty_terminal_vt_write(p->term, data, len);
  p->seq++;
  return p->ev;
}

static void vt_resize(PtyPane *p, int cols, int rows) {
  cols = cols < 8 ? 8 : cols > KUAW_PTY_MAX_COLS ? KUAW_PTY_MAX_COLS : cols;
  rows = rows < 2 ? 2 : rows > KUAW_PTY_MAX_ROWS ? KUAW_PTY_MAX_ROWS : rows;
  if (ghostty_terminal_resize(p->term, (uint16_t)cols, (uint16_t)rows, 8, 16) != GHOSTTY_SUCCESS) return;
  p->cols = cols;
  p->rows = rows;
  p->seq++;
}

static bool vt_mode(const PtyPane *p, GhosttyMode mode) {
  GhosttyTerminalModeConfig m = {.mode = mode};
  return ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_MODE, &m) == GHOSTTY_SUCCESS && m.value;
}

static int vt_history_rows(const PtyPane *p) {
  size_t n = 0;
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBACK_ROWS, &n);
  return (int)n;
}

// ---------- 按键与粘贴 ----------
static const struct { const char *name; GhosttyKey key; } VT_KEYS[] = {
  {"Enter", GHOSTTY_KEY_ENTER}, {"Return", GHOSTTY_KEY_ENTER}, {"Escape", GHOSTTY_KEY_ESCAPE}, {"Esc", GHOSTTY_KEY_ESCAPE},
  {"Tab", GHOSTTY_KEY_TAB}, {"Backspace", GHOSTTY_KEY_BACKSPACE}, {"Space", GHOSTTY_KEY_SPACE},
  {"Up", GHOSTTY_KEY_ARROW_UP}, {"ArrowUp", GHOSTTY_KEY_ARROW_UP}, {"Down", GHOSTTY_KEY_ARROW_DOWN}, {"ArrowDown", GHOSTTY_KEY_ARROW_DOWN},
  {"Left", GHOSTTY_KEY_ARROW_LEFT}, {"ArrowLeft", GHOSTTY_KEY_ARROW_LEFT}, {"Right", GHOSTTY_KEY_ARROW_RIGHT}, {"ArrowRight", GHOSTTY_KEY_ARROW_RIGHT},
  {"Home", GHOSTTY_KEY_HOME}, {"End", GHOSTTY_KEY_END}, {"PageUp", GHOSTTY_KEY_PAGE_UP}, {"PageDown", GHOSTTY_KEY_PAGE_DOWN},
  {"Insert", GHOSTTY_KEY_INSERT}, {"Delete", GHOSTTY_KEY_DELETE},
};

/** 标准键名（大小写不限）对应的物理键；字母、数字以外的可见字符没有对应，返回 UNIDENTIFIED */
static GhosttyKey vt_key_of(const char *name) {
  size_t len = strlen(name);
  for (size_t i = 0; i < sizeof VT_KEYS / sizeof *VT_KEYS; i++)
    if (strlen(VT_KEYS[i].name) == len && vt_ieq_n(name, VT_KEYS[i].name, len)) return VT_KEYS[i].key;
  char c = vt_lower(name[0]);
  if (len == 1 && c >= 'a' && c <= 'z') return (GhosttyKey)(GHOSTTY_KEY_A + (c - 'a'));
  if (len == 1 && c >= '0' && c <= '9') return (GhosttyKey)(GHOSTTY_KEY_DIGIT_0 + (c - '0'));
  int fn = c == 'f' && len > 1 ? atoi(name + 1) : 0;
  return fn >= 1 && fn <= 24 ? (GhosttyKey)(GHOSTTY_KEY_F1 + fn - 1) : GHOSTTY_KEY_UNIDENTIFIED;
}

/** 按程序当前要求的键盘协议编一次按键。text 是这一下会打出的字；name 是单个字符时也当作"没按 Shift 时的字" */
static size_t vt_encode_event(PtyPane *p, const char *name, GhosttyMods mods, GhosttyKeyAction action, const char *text, char *out, size_t cap) {
  GhosttyKeyEncoder enc = NULL;
  GhosttyKeyEvent ev = NULL;
  GhosttyKey key = vt_key_of(name);
  size_t n = 0;
  uint32_t plain = key == GHOSTTY_KEY_SPACE ? ' ' : name[0] && !name[1] ? (uint8_t)vt_lower(name[0]) : 0;
  if (ghostty_key_encoder_new(NULL, &enc) == GHOSTTY_SUCCESS && ghostty_key_event_new(NULL, &ev) == GHOSTTY_SUCCESS) {
    GhosttyOptionAsAlt opt_alt = GHOSTTY_OPTION_AS_ALT_TRUE; // 走到这里的 Alt 就是要当 Alt；macOS 上用 Option 打特殊字符的，早就当普通文字送走了
    (void)ghostty_key_encoder_set_from_terminal(enc, p->term);
    (void)ghostty_key_encoder_set(enc, GHOSTTY_KEY_ENCODER_OPT_MACOS_OPTION_AS_ALT, &opt_alt);
    (void)ghostty_key_event_set_action(ev, action);
    (void)ghostty_key_event_set_key(ev, key);
    (void)ghostty_key_event_set_mods(ev, mods);
    if (text[0]) (void)ghostty_key_event_set_utf8(ev, (GhosttyString){(const uint8_t *)text, strlen(text)});
    if (plain) (void)ghostty_key_event_set_unshifted_codepoint(ev, plain);
    if (ghostty_key_encoder_encode(enc, ev, (uint8_t *)out, cap, &n) != GHOSTTY_SUCCESS) n = 0;
  }
  ghostty_key_event_free(ev);
  ghostty_key_encoder_free(enc);
  return n;
}

/** 拆开 "Ctrl+Shift+ArrowUp" 这样的写法，返回键名部分 */
static const char *vt_key_split(const char *name, GhosttyMods *mods) {
  static const struct { const char *name; GhosttyMods bit; } mod_names[] = {
    {"Ctrl+", GHOSTTY_MODS_CTRL}, {"C-", GHOSTTY_MODS_CTRL}, {"Shift+", GHOSTTY_MODS_SHIFT}, {"S-", GHOSTTY_MODS_SHIFT},
    {"Alt+", GHOSTTY_MODS_ALT}, {"M-", GHOSTTY_MODS_ALT}, {"Meta+", GHOSTTY_MODS_SUPER}, {"Cmd+", GHOSTTY_MODS_SUPER},
  };
  *mods = 0;
  for (size_t i = 0; i < sizeof mod_names / sizeof *mod_names;) {
    size_t n = strlen(mod_names[i].name);
    if (vt_ieq_n(name, mod_names[i].name, n) && name[n]) { *mods |= mod_names[i].bit; name += n; i = 0; } else i++;
  }
  if (strlen(name) == 7 && vt_ieq_n(name, "BackTab", 7)) { *mods |= GHOSTTY_MODS_SHIFT; return "Tab"; }
  return name;
}

/** 给命令行和 JS 用：把键名编成要写给程序的字节。返回 0 表示不认识 */
static size_t vt_encode_key(PtyPane *p, const char *name, char *out, size_t cap) {
  GhosttyMods mods;
  char text[2] = {0};
  name = vt_key_split(name, &mods);
  size_t len = strlen(name);
  GhosttyKey key = vt_key_of(name);
  if (len && (len == 1 || key == GHOSTTY_KEY_UNIDENTIFIED) && (!mods || len > 1)) { // 普通字符就是它自己，不用编码；认不得的长名字不发
    if (len > 4 || len > cap) return 0;
    memcpy(out, name, len);
    return len;
  }
  if (!len) return 0;
  if (key == GHOSTTY_KEY_SPACE) text[0] = ' ';
  else if (len == 1) text[0] = (mods & GHOSTTY_MODS_SHIFT) && vt_lower(name[0]) >= 'a' && vt_lower(name[0]) <= 'z' ? (char)(vt_lower(name[0]) - 32) : vt_lower(name[0]);
  return vt_encode_event(p, name, mods, GHOSTTY_KEY_ACTION_PRESS, text, out, cap);
}

/**
 * 把一段文字编成"粘贴"：程序开了括号粘贴就加上首尾标记，并滤掉文字里的 ESC 等控制字符。
 * 不滤的话，剪贴板里藏一个结束标记就能提前"粘贴完"，后面的内容会被当成命令直接执行。
 * always 为假时，程序没开括号粘贴就原样输出（`kex send` 要能发控制字符）。
 */
static void vt_encode_paste(PtyPane *p, const char *text, size_t n, bool always, PtyBuf *out) {
  bool bracketed = vt_mode(p, GHOSTTY_MODE_BRACKETED_PASTE);
  if (!n) return;
  if (!bracketed && !always) { pty_buf_put_mem(out, text, n); return; }
  char *copy = (char *)malloc(n); // 库会就地改写
  size_t w = 0;
  if (copy && pty_buf_reserve(out, n + 16)) {
    memcpy(copy, text, n);
    if (ghostty_paste_encode(copy, n, bracketed, (uint8_t *)out->data + out->len, out->cap - out->len - 1, &w) == GHOSTTY_SUCCESS) out->len += w;
    out->data[out->len] = 0;
  }
  free(copy);
}

// ---------- 屏幕转 JSON ----------
/** scroll：往回翻了几行；-1 表示报 <Terminal> 现在翻到的位置 */
static void vt_meta_json(PtyPane *p, int scroll, PtyBuf *out) {
  if (scroll < 0) {
    GhosttyTerminalScrollbar bar = {0};
    (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &bar);
    scroll = (int)(bar.total - bar.len - bar.offset);
  }
  GhosttyTerminalScreen scr = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  uint16_t cx = 0, cy = 0;
  bool visible = true;
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &scr);
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_CURSOR_X, &cx);
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_CURSOR_Y, &cy);
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_CURSOR_VISIBLE, &visible);
  bool alt = scr == GHOSTTY_TERMINAL_SCREEN_ALTERNATE;
  int mouse = vt_mode(p, GHOSTTY_MODE_MOUSE_EVENT_ANY) ? 3 : vt_mode(p, GHOSTTY_MODE_MOUSE_EVENT_BUTTON) ? 2
            : vt_mode(p, GHOSTTY_MODE_MOUSE_EVENT_NORMAL) || vt_mode(p, GHOSTTY_MODE_MOUSE_EVENT_X10) ? 1 : 0;
  if (!alt && strcmp(p->cwd, p->last_git_cwd) != 0) {
    snprintf(p->last_git_cwd, sizeof p->last_git_cwd, "%s", p->cwd);
    vt_detect_git_branch(p->cwd, p->git_branch);
  }
  pty_buf_printf(out, "\"id\":%u,\"seq\":%llu,\"cols\":%d,\"rows\":%d,\"scrollbackLen\":%d,\"scrollOffset\":%d,",
                 p->id, (unsigned long long)p->seq, p->cols, p->rows, vt_history_rows(p), scroll);
  pty_buf_printf(out, "\"altScreen\":%s,\"appCursor\":%s,\"bracketedPaste\":%s,\"mouseMode\":%d,",
                 alt ? "true" : "false", vt_mode(p, GHOSTTY_MODE_CURSOR_KEYS) ? "true" : "false",
                 vt_mode(p, GHOSTTY_MODE_BRACKETED_PASTE) ? "true" : "false", mouse);
  pty_buf_printf(out, "\"cursorRow\":%d,\"cursorCol\":%d,\"cursorVisible\":%s,", cy, cx, visible ? "true" : "false");
  pty_buf_printf(out, "\"alive\":%s,\"exitCode\":%d,\"pid\":%u,", p->alive ? "true" : "false", p->exit_code, p->pid);
  const struct { const char *key, *val; } strs[] = {
    {"sessionId", p->session_id}, {"windowId", p->window_id}, {"title", p->title}, {"cwd", p->cwd}, {"gitBranch", p->git_branch},
    {"shell", p->shell_path}, {"agentName", p->agent_name}, {"agentState", p->agent_state[0] ? p->agent_state : "idle"},
    {"agentKind", p->agent_kind}, {"agentId", p->agent_id}, {"agentTitle", p->agent_title}, {"agentSummary", p->agent_summary},
    {"lastAlert", p->last_alert},
  };
  for (size_t i = 0; i < sizeof strs / sizeof *strs; i++) {
    pty_buf_json_str(out, strs[i].key);
    pty_buf_putc(out, ':');
    pty_buf_json_str(out, strs[i].val);
    pty_buf_putc(out, ',');
  }
  pty_buf_printf(out, "\"progressState\":%d,\"progressPct\":%d,\"unreadAlerts\":%d,\"promptRows\":[", p->progress_state, p->progress_pct, p->unread_alerts);
  bool first = true;
  uint32_t y;
  for (int i = 0; i < p->prompt_count; i++) {
    if (!vt_prompt_at(p->prompts[i], &y)) continue; // 那一行已经被淘汰
    pty_buf_printf(out, first ? "%u" : ",%u", y);
    first = false;
  }
  pty_buf_printf(out, "],\"lastCommandMs\":%u,\"ports\":[", (unsigned)p->last_cmd_ms);
  for (int i = 0; i < p->listen_port_count; i++) {
    pty_buf_printf(out, i ? ",%u" : "%u", (unsigned)p->listen_ports[i]);
  }
  pty_buf_putc(out, ']');
}

/** 颜色记号：空串 = 默认色；@0～@15 = 主题的 16 色，由前端按当前主题换算，所以换主题不用重跑终端；其余直接给 #rrggbb */
static void vt_color_tag(const GhosttyStyleColor *c, const GhosttyColorRgb *palette, char out[12]) {
  out[0] = 0;
  if (c->tag == GHOSTTY_STYLE_COLOR_NONE) return;
  if (c->tag == GHOSTTY_STYLE_COLOR_PALETTE && c->value.palette < 16) { snprintf(out, 12, "@%u", c->value.palette); return; }
  GhosttyColorRgb rgb = c->tag == GHOSTTY_STYLE_COLOR_PALETTE ? palette[c->value.palette] : c->value.rgb;
  snprintf(out, 12, "#%02x%02x%02x", rgb.r, rgb.g, rgb.b);
}

typedef struct {
  GhosttyStyle st;
  bool wide;
  size_t len; // 0 = 没有字
  uint8_t text[128]; // 一整个字：可能由好几个码点拼成
} VtCell;
/** 读行里的当前格。返回 false：它是双宽字的右半格，跳过 */
static bool vt_cell_read(GhosttyRenderStateRowCells cells, VtCell *c) {
  GhosttyCell raw;
  GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
  GhosttyCellContentTag tag = GHOSTTY_CELL_CONTENT_CODEPOINT;
  bool styled = false;
  memset(&c->st, 0, sizeof c->st);
  c->len = 0;
  c->wide = false;
  if (ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &raw) != GHOSTTY_SUCCESS) return true;
  (void)ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide);
  if (wide == GHOSTTY_CELL_WIDE_SPACER_TAIL) return false;
  c->wide = wide == GHOSTTY_CELL_WIDE_WIDE;
  (void)ghostty_cell_get(raw, GHOSTTY_CELL_DATA_CONTENT_TAG, &tag);
  (void)ghostty_cell_get(raw, GHOSTTY_CELL_DATA_HAS_STYLING, &styled);
  if (styled) (void)ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &c->st);
  if (tag == GHOSTTY_CELL_CONTENT_BG_COLOR_PALETTE) { // 只有底色、没有字的格子，底色存在格子里而不是样式里
    c->st.bg_color.tag = GHOSTTY_STYLE_COLOR_PALETTE;
    (void)ghostty_cell_get(raw, GHOSTTY_CELL_DATA_COLOR_PALETTE, &c->st.bg_color.value.palette);
  } else if (tag == GHOSTTY_CELL_CONTENT_BG_COLOR_RGB) {
    c->st.bg_color.tag = GHOSTTY_STYLE_COLOR_RGB;
    (void)ghostty_cell_get(raw, GHOSTTY_CELL_DATA_COLOR_RGB, &c->st.bg_color.value.rgb);
  }
  GhosttyBuffer g = {.ptr = c->text, .cap = sizeof c->text};
  if (!(c->st.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) && ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &g) == GHOSTTY_SUCCESS) c->len = g.len;
  return true;
}

typedef struct {
  int start, end; // UTF-16 下标，前端的字符串就是按它切的
  char fg[12], bg[12];
  unsigned style; // 1 粗体，2 暗淡，4 下划线，8 光标
} VtSpan;

static void vt_row_json(PtyPane *p, const GhosttyColorRgb *palette, int cursor_col, PtyBuf *out) {
  static const uint8_t blank[1] = {' '};
  VtSpan spans[KUAW_PTY_MAX_COLS];
  VtCell c;
  PtyBuf txt;
  pty_buf_init(&txt, 256);
  int n = 0, pos = 0, keep_pos = 0, col = -1;
  size_t keep_len = 0;
  while (ghostty_render_state_row_cells_next(p->view_cells)) {
    col++;
    if (!vt_cell_read(p->view_cells, &c)) continue;
    const GhosttyStyle st = c.st;
    const uint8_t *s = c.len ? c.text : blank;
    size_t sl = c.len ? c.len : 1;
    int units = 0;
    for (size_t i = 0; i < sl; i++) units += (s[i] & 0xC0) == 0x80 ? 0 : s[i] >= 0xF0 ? 2 : 1;
    pty_buf_put_mem(&txt, (const char *)s, sl);

    VtSpan sp = {.start = pos, .end = pos + units};
    vt_color_tag(&st.fg_color, palette, sp.fg);
    vt_color_tag(&st.bg_color, palette, sp.bg);
    bool cursor = col == cursor_col, inverse = (st.flags & GHOSTTY_STYLE_FLAG_INVERSE) != 0, has_bg = sp.bg[0] != 0;
    if (inverse != cursor) {
      char fg[12];
      memcpy(fg, sp.fg, sizeof fg);
      snprintf(sp.fg, sizeof sp.fg, "%s", sp.bg[0] ? sp.bg : "@bg");
      snprintf(sp.bg, sizeof sp.bg, "%s", fg[0] ? fg : "@fg");
    }
    bool underline = GHOSTTY_STYLE_UNDERLINE(st) != 0;
    sp.style = ((st.flags & GHOSTTY_STYLE_FLAG_BOLD) ? 1u : 0u) | ((st.flags & GHOSTTY_STYLE_FLAG_FAINT) ? 2u : 0u) | (underline ? 4u : 0u) | (cursor ? 8u : 0u);
    if (sp.fg[0] || sp.bg[0] || sp.style) {
      VtSpan *prev = n ? &spans[n - 1] : NULL;
      if (prev && prev->end == pos && prev->style == sp.style && !strcmp(prev->fg, sp.fg) && !strcmp(prev->bg, sp.bg)) prev->end = sp.end;
      else if (n < KUAW_PTY_MAX_COLS) spans[n++] = sp;
    }
    pos += units;
    if ((sl != 1 || s[0] != ' ') || has_bg || inverse || underline || cursor) { keep_pos = pos; keep_len = txt.len; }
  }

  // 行尾看不见的空白不发给前端
  pty_buf_puts(out, "{\"text\":");
  pty_buf_json_str_n(out, txt.data ? txt.data : "", keep_len);
  pty_buf_puts(out, ",\"spans\":[");
  for (int i = 0; i < n && spans[i].start < keep_pos; i++) {
    pty_buf_printf(out, "%s[%d,%d,\"%s\",\"%s\",%u]", i ? "," : "", spans[i].start, spans[i].end < keep_pos ? spans[i].end : keep_pos, spans[i].fg, spans[i].bg, spans[i].style);
  }
  pty_buf_puts(out, "]}");
  pty_buf_free(&txt);
}

/** 把可见区滚到从最早那行数起的第 row 行；-1 = 最底下，并跟着新输出走 */
static void vt_scroll_to(PtyPane *p, long row) {
  GhosttyTerminalScrollViewport to = {.tag = row < 0 ? GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM : GHOSTTY_TERMINAL_SCROLL_VIEWPORT_ROW};
  if (row >= 0) to.value.row = (size_t)row;
  (void)ghostty_terminal_scroll_viewport(p->term, to);
}

static bool vt_view_update(PtyPane *p, int scroll) {
  if (!p->view) { // 后台窗格从来不画，用到时再分配
    if (ghostty_render_state_new(NULL, &p->view) != GHOSTTY_SUCCESS || ghostty_render_state_row_iterator_new(NULL, &p->view_rows) != GHOSTTY_SUCCESS ||
        ghostty_render_state_row_cells_new(NULL, &p->view_cells) != GHOSTTY_SUCCESS) return false;
  }
  bool follow = true;
  GhosttyTerminalScrollbar was = {0};
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_VIEWPORT_ACTIVE, &follow);
  (void)ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &was);
  vt_scroll_to(p, scroll > 0 ? vt_history_rows(p) - scroll : -1);
  bool ok = ghostty_render_state_update(p->view, p->term) == GHOSTTY_SUCCESS;
  vt_scroll_to(p, follow ? -1 : (long)was.offset); // 自绘表面和它共用同一个滚动位置，读完要还回去
  return ok;
}

/** scroll 是从最底下往上翻了多少行 */
static void vt_snapshot_json(PtyPane *p, int scroll, bool show_cursor, PtyBuf *out) {
  int history = vt_history_rows(p);
  scroll = scroll < 0 ? 0 : scroll > history ? history : scroll;
  pty_buf_putc(out, '{');
  vt_meta_json(p, scroll, out);
  GhosttyRenderStateCursor cur = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
  GhosttyRenderStateColors *colors = (GhosttyRenderStateColors *)calloc(1, sizeof *colors);
  bool ok = colors && vt_view_update(p, scroll);
  if (ok) {
    colors->size = sizeof *colors;
    ok = ghostty_render_state_get(p->view, GHOSTTY_RENDER_STATE_DATA_CURSOR, &cur) == GHOSTTY_SUCCESS &&
         ghostty_render_state_get(p->view, GHOSTTY_RENDER_STATE_DATA_COLORS, colors) == GHOSTTY_SUCCESS &&
         ghostty_render_state_get(p->view, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &p->view_rows) == GHOSTTY_SUCCESS;
  }
  int shape = cur.visual_style == GHOSTTY_CURSOR_STYLE_BAR ? 5 : cur.visual_style == GHOSTTY_CURSOR_STYLE_UNDERLINE ? 3 : 1;
  pty_buf_printf(out, ",\"cursorStyle\":%d,\"lines\":[", ok ? shape + (cur.blinking ? 0 : 1) : 0);
  int y = 0;
  for (; ok && y < p->rows && ghostty_render_state_row_iterator_next(p->view_rows); y++) {
    if (y) pty_buf_putc(out, ',');
    if (ghostty_render_state_row_get(p->view_rows, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &p->view_cells) != GHOSTTY_SUCCESS) { pty_buf_puts(out, "{\"text\":\"\",\"spans\":[]}"); continue; }
    bool here = show_cursor && cur.visible && cur.viewport_has_value && cur.viewport_y == y;
    vt_row_json(p, colors->palette, here ? cur.viewport_x - (cur.wide_tail ? 1 : 0) : -1, out);
  }
  pty_buf_puts(out, "]}");
  free(colors);
}

// ---------- 抓取与检索 ----------
/** 整屏文字，每行一行、不拼接折行，所以第 i 行就是屏幕第 i 行。返回值用 ghostty_free 释放 */
static uint8_t *vt_text(PtyPane *p, bool history, bool trim, size_t *len) {
  GhosttyFormatter f = NULL;
  uint8_t *text = NULL;
  *len = 0;
  if (ghostty_formatter_terminal_new(NULL, &f, p->term) != GHOSTTY_SUCCESS) return NULL;
  bool ok = ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_TRIM, &trim) == GHOSTTY_SUCCESS;
  if (ok && !history) {
    GhosttySelection sel = {0};
    GhosttyPoint a = {.tag = GHOSTTY_POINT_TAG_ACTIVE}, b = {.tag = GHOSTTY_POINT_TAG_ACTIVE, .value = {.coordinate = {.x = (uint16_t)(p->cols - 1), .y = (uint32_t)(p->rows - 1)}}};
    ok = ghostty_terminal_grid_ref(p->term, a, &sel.start) == GHOSTTY_SUCCESS && ghostty_terminal_grid_ref(p->term, b, &sel.end) == GHOSTTY_SUCCESS &&
         ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_SELECTION, &sel) == GHOSTTY_SUCCESS;
  }
  if (!ok || ghostty_formatter_format_alloc(f, NULL, &text, len) != GHOSTTY_SUCCESS) { text = NULL; *len = 0; }
  ghostty_formatter_free(f);
  return text;
}

/** 选区里的文字，用 ghostty_free 释放 */
static uint8_t *vt_selection_text(PtyPane *p, const GhosttySelection *sel, size_t *len) {
  GhosttyFormatter f = NULL;
  uint8_t *text = NULL;
  bool on = true; // 折行拼回一行、去掉行尾空白：粘贴出来就是程序原本打印的样子
  *len = 0;
  if (ghostty_formatter_terminal_new(NULL, &f, p->term) != GHOSTTY_SUCCESS) return NULL;
  (void)ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_UNWRAP, &on);
  if (ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_SELECTION, sel) != GHOSTTY_SUCCESS || ghostty_formatter_format_alloc(f, NULL, &text, len) != GHOSTTY_SUCCESS) { text = NULL; *len = 0; }
  ghostty_formatter_free(f);
  return text;
}

/** 滚动：to 是 bottom、top，或 rows / prompt 配 delta（往上往下几行、往前往后几条提示符，负数是往回） */
static void vt_scroll_by(PtyPane *p, const char *to, int delta) {
  GhosttyTerminalScrollViewport s = {.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM};
  if (!strcmp(to, "top")) s.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_TOP;
  else if (!strcmp(to, "prompt")) { s.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA_PROMPT; s.value.delta_prompt = delta; }
  else if (!strcmp(to, "rows")) { s.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA; s.value.delta = delta; }
  (void)ghostty_terminal_scroll_viewport(p->term, s);
}

/** 查找并把视口滚到当前命中处（不破坏用户原有的文字选区）。step：1 往更早找，-1 往更新找，0 只换关键词；空关键词结束查找。index 从 1 起，0 = 没有 */
static void vt_find(PtyPane *p, const char *needle, int step, size_t *count, size_t *index) {
  GhosttyString s = {(const uint8_t *)needle, strlen(needle)};
  *count = *index = 0;
  p->find_rev++;
  if (!p->find && (!s.len || ghostty_search_new(NULL, &p->find, p->term) != GHOSTTY_SUCCESS)) return;
  if (!s.len) {
    ghostty_search_free(p->find);
    p->find = NULL;
    return;
  }
  if (ghostty_search_set(p->find, GHOSTTY_SEARCH_OPT_NEEDLE, &s) != GHOSTTY_SUCCESS || ghostty_search_run(p->find) != GHOSTTY_SUCCESS) return;
  bool picked = ghostty_search_get(p->find, GHOSTTY_SEARCH_DATA_SELECTED_INDEX, index) == GHOSTTY_SUCCESS;
  if (step < 0) (void)ghostty_search_select_prev(p->find);
  else if (step > 0 || !picked) (void)ghostty_search_select_next(p->find);
  (void)ghostty_search_get(p->find, GHOSTTY_SEARCH_DATA_TOTAL_MATCHES, count);
  picked = ghostty_search_get(p->find, GHOSTTY_SEARCH_DATA_SELECTED_INDEX, index) == GHOSTTY_SUCCESS;
  *index = picked ? *index + 1 : 0;
}

static void vt_capture(PtyPane *p, int max_lines, bool history, bool trim, PtyBuf *out) {
  size_t len, from = 0;
  uint8_t *text = vt_text(p, history, trim, &len);
  if (!text) return;
  if (max_lines > 0) {
    from = len;
    for (int left = max_lines; from > 0; from--)
      if (text[from - 1] == '\n' && --left == 0) break;
  }
  pty_buf_put_mem(out, (const char *)text + from, len - from);
  ghostty_free(NULL, text, len);
}

/** 从最新的往回找，每行最多算一处。scrollOffset 是把那一行滚到屏幕中间要翻多少行 */
static void vt_search_json(PtyPane *p, const char *query, bool cs, int max_hits, PtyBuf *out) {
  size_t len = 0, qlen = strlen(query);
  uint8_t *text = qlen ? vt_text(p, true, true, &len) : NULL;
  int history = vt_history_rows(p), count = 0, line = 0;
  if (max_hits <= 0 || max_hits > 500) max_hits = 200;
  for (size_t i = 0; i < len; i++) line += text[i] == '\n';
  pty_buf_puts(out, "{\"matches\":[");
  for (size_t end = len; text && count < max_hits; line--) {
    size_t start = end;
    while (start > 0 && text[start - 1] != '\n') start--;
    const char *row = (const char *)text + start;
    size_t rl = end - start;
    for (size_t i = 0; i + qlen <= rl; i++) {
      if (cs ? memcmp(row + i, query, qlen) != 0 : !vt_ieq_n(row + i, query, qlen)) continue;
      int to = history - (line - p->rows / 2);
      char preview[161];
      vt_put(preview, sizeof preview, row, rl);
      pty_buf_printf(out, "%s{\"virtualLine\":%d,\"scrollOffset\":%d,\"byteCol\":%u,\"preview\":", count ? "," : "", line, to < 0 ? 0 : to > history ? history : to, (unsigned)i);
      pty_buf_json_str(out, preview);
      pty_buf_putc(out, '}');
      count++;
      break;
    }
    if (!start) break;
    end = start - 1;
  }
  pty_buf_printf(out, "],\"count\":%d}", count);
  if (text) ghostty_free(NULL, text, len);
}
#endif
