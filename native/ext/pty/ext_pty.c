// 官方可选原生伪终端与编程智能体协作引擎 ext-pty（kuaw_ext_v1，需 kuaw build --ext pty）：
// - 终端解析、屏幕与回滚用 libghostty-vt（见 vt_engine.h），这里负责窗格生命周期、控制服务和给前端的快照；
// - 原生支持 OSC 0/2/7/9/9;4/133/777/7501 编程智能体（Claude Code / Codex / Gemini CLI）状态与通知感知；
// - 内置 127.0.0.1 Bearer Token 认证控制服务与自动生成 bin/kex (rex) 多分屏协作 CLI；
// - 默认未声明 --ext pty 的构建 0 字节开销。
#ifndef _WIN32
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "pty_ipc.h"

typedef struct {
  PtyMutex reg_mu;
  PtyMutex spawn_mu;
  const KuawExtHostApi *host;
  PtyPane panes[KUAW_MAX_PTY_PANES];
  uint32_t next_id;

  // 本地 127.0.0.1 控制面状态
  bool srv_running;
  bool srv_stopping;
  uint16_t srv_port;
  char srv_token[65];
  char nex_home[1024];
#if !KUAW_PTY_MOBILE
  PtySock srv_sock;
#ifdef _WIN32
  HANDLE srv_thread;
#else
  pthread_t srv_thread;
  bool srv_thread_started;
  PtyWaker srv_waker;
#endif
#endif
} PtyState;

static PtyState *g_pty_singleton;

static PtyPane *pty_find_pane_locked(PtyState *st, uint32_t pane_id) {
  if (!pane_id) {
    // 未指定编号时默认返回首个活跃窗格
    for (int i = 0; i < KUAW_MAX_PTY_PANES; i++) {
      if (st->panes[i].used && st->panes[i].alive) return &st->panes[i];
    }
    for (int i = 0; i < KUAW_MAX_PTY_PANES; i++) {
      if (st->panes[i].used) return &st->panes[i];
    }
    return NULL;
  }
  for (int i = 0; i < KUAW_MAX_PTY_PANES; i++) {
    if (st->panes[i].used && st->panes[i].id == pane_id) return &st->panes[i];
  }
  return NULL;
}

#if KUAW_PTY_MOBILE
static void pty_surface_wake(uint32_t pane) { (void)pane; }
#else
#include "pty_surface.h"
#endif

static void pty_resolve_nex_home(PtyState *st, const char *requested) {
  if (requested && requested[0]) {
    snprintf(st->nex_home, sizeof st->nex_home, "%s", requested);
    return;
  }
  if (st->nex_home[0]) return;
#ifdef _WIN32
  wchar_t w[768];
  if (GetEnvironmentVariableW(L"KUAW_NEX_HOME", w, 768) > 0) {
    WideCharToMultiByte(CP_UTF8, 0, w, -1, st->nex_home, (int)sizeof st->nex_home, NULL, NULL);
    if (st->nex_home[0]) return;
  }
#else
  const char *env_h = getenv("KUAW_NEX_HOME");
  if (env_h && env_h[0]) {
    snprintf(st->nex_home, sizeof st->nex_home, "%s", env_h);
    return;
  }
#endif
  if (st->host && st->host->data_dir) {
    st->host->data_dir("kuaw-nex", st->nex_home, sizeof st->nex_home);
  } else {
    snprintf(st->nex_home, sizeof st->nex_home, "./kuaw-nex");
  }
}

static bool pty_ensure_server_locked(PtyState *st, const char *req_home, char err_out[256]);

static uint32_t pty_create_pane_internal(
  PtyState *st,
  int cols,
  int rows,
  int scrollback,
  const char *cwd,
  const char *shell_bin,
  const char *cmd_str,
  const char *type_first,
  const char *session_id,
  const char *window_id,
  const char *title,
  char err_out[256]
) {
  err_out[0] = 0;
  pty_mutex_lock(&st->reg_mu);
  char srv_err[256];
  (void)pty_ensure_server_locked(st, NULL, srv_err);

  PtyPane *slot = NULL;
  // 先回收已退出的空闲槽或完全未使用的槽
  for (int i = 0; i < KUAW_MAX_PTY_PANES; i++) {
    if (!st->panes[i].used) {
      slot = &st->panes[i];
      break;
    }
  }
  if (!slot) {
    pty_mutex_unlock(&st->reg_mu);
    snprintf(err_out, 256, "活跃终端窗格数量已达上限 (%d)", KUAW_MAX_PTY_PANES);
    return 0;
  }

  memset(slot, 0, sizeof *slot);
  slot->used = true;
  slot->id = ++st->next_id;
  slot->host = st->host;
  pty_mutex_init(&slot->mu);
#if !defined(_WIN32) && !KUAW_PTY_MOBILE
  slot->master_fd = -1;
#endif
  if (!vt_init(slot, cols, rows, scrollback)) {
    pty_mutex_destroy(&slot->mu);
    memset(slot, 0, sizeof *slot);
    pty_mutex_unlock(&st->reg_mu);
    snprintf(err_out, 256, "创建终端屏幕失败：内存不足");
    return 0;
  }
  snprintf(slot->session_id, sizeof slot->session_id, "%s", (session_id && session_id[0]) ? session_id : "main");
  snprintf(slot->window_id, sizeof slot->window_id, "%s", (window_id && window_id[0]) ? window_id : "win-1");
  if (title && title[0]) snprintf(slot->title, sizeof slot->title, "%s", title);
  snprintf(slot->agent_state, sizeof slot->agent_state, "idle");
  (void)pty_csprng_hex(slot->osc7577_token);
#if !defined(_WIN32) && !KUAW_PTY_MOBILE
  if (type_first && type_first[0]) slot->type_first = strdup(type_first);
#endif
  slot->seq = 1;
  slot->last_output_ns = st->host && st->host->now_ns ? st->host->now_ns() : 0;

  char home_copy[1024];
  snprintf(home_copy, sizeof home_copy, "%s", st->nex_home);
  uint16_t srv_port = st->srv_port;
  uint32_t new_id = slot->id;
  pty_mutex_unlock(&st->reg_mu);

  pty_mutex_lock(&st->spawn_mu);
  bool spawned = pty_os_spawn(slot, shell_bin, cmd_str, cwd, home_copy, srv_port, err_out);
  pty_mutex_unlock(&st->spawn_mu);
  if (!spawned) {
    pty_mutex_lock(&st->reg_mu);
    vt_free(slot);
    pty_mutex_destroy(&slot->mu);
    memset(slot, 0, sizeof *slot);
    pty_mutex_unlock(&st->reg_mu);
    return 0;
  }
  return new_id;
}

static bool pty_close_pane_by_id(PtyState *st, uint32_t pane_id) {
  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, pane_id);
  if (!p) {
    pty_mutex_unlock(&st->reg_mu);
    return false;
  }
  pty_mutex_unlock(&st->reg_mu);

  pty_mutex_lock(&st->spawn_mu);
  pty_os_close(p);
  pty_mutex_unlock(&st->spawn_mu);

  pty_mutex_lock(&st->reg_mu);
  if (p->used && p->id == pane_id) {
    pty_mutex_lock(&p->mu);
    vt_free(p);
    pty_mutex_unlock(&p->mu);
    pty_mutex_destroy(&p->mu);
    memset(p, 0, sizeof *p);
  }
  pty_mutex_unlock(&st->reg_mu);
  return true;
}

// ---------- 本地 127.0.0.1 控制面 HTTP/1.1 请求处理 ----------
#if !KUAW_PTY_MOBILE
typedef struct {
  PtyState *st;
  PtySock client;
} PtyIpcClientCtx;

static bool pty_constant_time_eq(const char *a, const char *b, size_t n) {
  uint8_t diff = 0;
  for (size_t i = 0; i < n; i++) diff |= (uint8_t)a[i] ^ (uint8_t)b[i];
  return diff == 0;
}

static void pty_handle_ipc_client(PtyState *st, PtySock c) {
  char req[32768];
  size_t total = 0;
  size_t hdr_end = 0;
  size_t content_len = 0;

  while (total + 1 < sizeof req) {
    int r = pty_sock_recv(c, req + total, (int)(sizeof req - 1 - total));
    if (r <= 0) break;
    total += (size_t)r;
    req[total] = 0;
    if (!hdr_end) {
      char *sep = strstr(req, "\r\n\r\n");
      if (sep) {
        hdr_end = (size_t)((sep - req) + 4);
        const char *cl = strstr(req, "Content-Length:");
        if (!cl) cl = strstr(req, "content-length:");
        if (cl && (size_t)(cl - req) < hdr_end) {
          content_len = (size_t)strtoul(cl + 15, NULL, 10);
        }
      }
    }
    if (hdr_end && total >= hdr_end + content_len) break;
  }

  if (!hdr_end) {
    pty_sock_close(c);
    return;
  }

  // 校验 Authorization: Bearer <token>
  bool authed = false;
  const char *auth = strstr(req, "Authorization: Bearer ");
  if (!auth) auth = strstr(req, "authorization: Bearer ");
  if (auth && (size_t)(auth - req) < hdr_end) {
    const char *tok = auth + 22;
    if (strlen(tok) >= 64 && pty_constant_time_eq(tok, st->srv_token, 64)) {
      char after = tok[64];
      if (after == '\r' || after == '\n' || after == ' ') authed = true;
    }
  }
  if (!authed) {
    const char *unauth = "{\"ok\":false,\"error\":\"unauthorized\"}";
    pty_http_reply(c, 401, "Unauthorized", "application/json; charset=utf-8", unauth, strlen(unauth));
    pty_sock_close(c);
    return;
  }

  char method[16] = {0}, path[256] = {0};
  sscanf(req, "%15s %255s", method, path);
  const char *body = req + hdr_end;

  PtyBuf out;
  pty_buf_init(&out, 1024);

  if (!strcmp(method, "GET") && !strncmp(path, "/v1/whoami", 10)) {
    uint32_t pid_q = 0;
    const char *pq = strstr(path, "pane=");
    if (pq) pid_q = (uint32_t)strtoul(pq + 5, NULL, 10);
    pty_mutex_lock(&st->reg_mu);
    PtyPane *p = pty_find_pane_locked(st, pid_q);
    if (!p) {
      pty_mutex_unlock(&st->reg_mu);
      pty_buf_puts(&out, "{\"ok\":false,\"error\":\"pane not found\"}");
      pty_http_reply(c, 404, "Not Found", "application/json; charset=utf-8", out.data, out.len);
    } else {
      pty_mutex_lock(&p->mu);
      (void)pty_refresh_listening_ports(p);
      pty_buf_puts(&out, "{\"ok\":true,");
      vt_meta_json(p, -1, &out);
      pty_buf_putc(&out, '}');
      pty_mutex_unlock(&p->mu);
      pty_mutex_unlock(&st->reg_mu);
      pty_http_reply(c, 200, "OK", "application/json; charset=utf-8", out.data, out.len);
    }
  } else if (!strcmp(method, "GET") && !strncmp(path, "/v1/ports", 9)) {
    uint32_t pid_q = 0;
    const char *pq = strstr(path, "pane=");
    if (pq) pid_q = (uint32_t)strtoul(pq + 5, NULL, 10);
    pty_mutex_lock(&st->reg_mu);
    PtyPane *p = pty_find_pane_locked(st, pid_q);
    if (!p) {
      pty_mutex_unlock(&st->reg_mu);
      pty_buf_puts(&out, "{\"ok\":false,\"error\":\"pane not found\"}");
      pty_http_reply(c, 404, "Not Found", "application/json; charset=utf-8", out.data, out.len);
    } else {
      pty_mutex_lock(&p->mu);
      (void)pty_refresh_listening_ports(p);
      pty_buf_printf(&out, "{\"ok\":true,\"paneId\":%u,\"ports\":[", p->id);
      for (int k = 0; k < p->listen_port_count; k++) {
        pty_buf_printf(&out, k ? ",%u" : "%u", (unsigned)p->listen_ports[k]);
      }
      pty_buf_puts(&out, "]}");
      pty_mutex_unlock(&p->mu);
      pty_mutex_unlock(&st->reg_mu);
      pty_http_reply(c, 200, "OK", "application/json; charset=utf-8", out.data, out.len);
    }
  } else if (!strcmp(method, "GET") && !strcmp(path, "/v1/ls")) {
    pty_buf_puts(&out, "{\"ok\":true,\"panes\":[");
    int cnt = 0;
    pty_mutex_lock(&st->reg_mu);
    for (int i = 0; i < KUAW_MAX_PTY_PANES; i++) {
      if (!st->panes[i].used) continue;
      PtyPane *p = &st->panes[i];
      if (cnt++) pty_buf_putc(&out, ',');
      pty_mutex_lock(&p->mu);
      (void)pty_refresh_listening_ports(p);
      pty_buf_putc(&out, '{');
      vt_meta_json(p, -1, &out);
      pty_buf_puts(&out, ",\"foreground\":");
      pty_foreground_json(p, &out);
      pty_buf_putc(&out, '}');
      pty_mutex_unlock(&p->mu);
    }
    pty_mutex_unlock(&st->reg_mu);
    pty_buf_puts(&out, "]}");
    pty_http_reply(c, 200, "OK", "application/json; charset=utf-8", out.data, out.len);
  } else if (!strcmp(method, "POST") && !strcmp(path, "/v1/run")) {
    int parent_id = pty_json_get_int(body, "parentPaneId", 0);
    bool focus = pty_json_get_bool(body, "focus", true);
    char split[32] = "right", sess[64] = "", win_id[64] = "", cwd[512] = "", title[256] = "";
    pty_json_get_str(body, "split", split, sizeof split);
    pty_json_get_str(body, "sessionId", sess, sizeof sess);
    pty_json_get_str(body, "windowId", win_id, sizeof win_id);
    pty_json_get_str(body, "cwd", cwd, sizeof cwd);
    pty_json_get_str(body, "title", title, sizeof title);
    char *cmd_str = pty_json_alloc_str(body, "cmd", NULL);

    // 若未传 cwd 或 sessionId，继承调用方所在的父窗格
    if (!cwd[0] || !sess[0] || !win_id[0]) {
      pty_mutex_lock(&st->reg_mu);
      PtyPane *parent = pty_find_pane_locked(st, (uint32_t)parent_id);
      if (parent) {
        pty_mutex_lock(&parent->mu);
        if (!cwd[0]) snprintf(cwd, sizeof cwd, "%s", parent->cwd);
        if (!sess[0] && strcmp(split, "session") != 0) snprintf(sess, sizeof sess, "%s", parent->session_id);
        if (!win_id[0] && strcmp(split, "session") != 0 && strcmp(split, "window") != 0 && strcmp(split, "tab") != 0) {
          snprintf(win_id, sizeof win_id, "%s", parent->window_id);
        }
        parent_id = (int)parent->id;
        pty_mutex_unlock(&parent->mu);
      }
      pty_mutex_unlock(&st->reg_mu);
    }

    char err[256];
    uint32_t nid = pty_create_pane_internal(
      st, KUAW_PTY_DEFAULT_COLS, KUAW_PTY_DEFAULT_ROWS, KUAW_PTY_DEFAULT_SCROLLBACK,
      cwd[0] ? cwd : NULL, NULL, (cmd_str && cmd_str[0]) ? cmd_str : NULL, NULL,
      sess[0] ? sess : "main",
      win_id[0] ? win_id : "win-1",
      title[0] ? title : (cmd_str && cmd_str[0] ? cmd_str : NULL), err
    );
    free(cmd_str);

    if (!nid) {
      pty_buf_puts(&out, "{\"ok\":false,\"error\":");
      pty_buf_json_str(&out, err);
      pty_buf_putc(&out, '}');
      pty_http_reply(c, 500, "Internal Server Error", "application/json; charset=utf-8", out.data, out.len);
    } else {
      // 通知前端工作台立刻挂载新分屏或标签页
      if (st->host && st->host->emit_event) {
        PtyBuf ev;
        pty_buf_init(&ev, 256);
        pty_buf_printf(&ev, "{\"paneId\":%u,\"parentPaneId\":%d,\"focus\":%s,\"split\":",
                       nid, parent_id, focus ? "true" : "false");
        pty_buf_json_str(&ev, split[0] ? split : "right");
        pty_buf_puts(&ev, ",\"sessionId\":");
        pty_buf_json_str(&ev, sess[0] ? sess : "main");
        pty_buf_puts(&ev, ",\"windowId\":");
        pty_buf_json_str(&ev, win_id);
        pty_buf_puts(&ev, ",\"title\":");
        pty_buf_json_str(&ev, title);
        pty_buf_putc(&ev, '}');
        if (ev.data) st->host->emit_event("pty", "cli_spawn", ev.data, ev.len);
        pty_buf_free(&ev);
      }
      pty_buf_printf(&out, "{\"ok\":true,\"paneId\":%u,\"parentPaneId\":%d}", nid, parent_id);
      pty_http_reply(c, 200, "OK", "application/json; charset=utf-8", out.data, out.len);
    }
  } else if (!strcmp(method, "POST") && !strcmp(path, "/v1/send")) {
    uint32_t pid_q = (uint32_t)pty_json_get_int(body, "paneId", 0);
    bool submit = pty_json_get_bool(body, "submit", false);
    size_t tlen = 0;
    char *txt = pty_json_alloc_str(body, "text", &tlen);
    pty_mutex_lock(&st->reg_mu);
    PtyPane *p = pty_find_pane_locked(st, pid_q);
    pty_mutex_unlock(&st->reg_mu);
    if (!p) {
      free(txt);
      pty_buf_puts(&out, "{\"ok\":false,\"error\":\"pane not found\"}");
      pty_http_reply(c, 404, "Not Found", "application/json; charset=utf-8", out.data, out.len);
    } else {
      // 对齐 Rex send --submit 规范：剥离最多 1 个末尾换行，按窗格 ?2004h 括号粘贴状态将文本与 \r 单次原子写入
      if (submit && txt && tlen > 0 && txt[tlen - 1] == '\n') {
        tlen--;
        if (tlen > 0 && txt[tlen - 1] == '\r') tlen--;
      }
      PtyBuf wb;
      pty_buf_init(&wb, tlen + 24);
      pty_mutex_lock(&p->mu);
      if (txt) vt_encode_paste(p, txt, tlen, false, &wb);
      pty_mutex_unlock(&p->mu);
      if (submit) pty_buf_putc(&wb, '\r');
      bool ok = wb.len == 0 || pty_os_write_raw(p, wb.data, wb.len);
      pty_buf_free(&wb);
      free(txt);
      pty_buf_printf(&out, "{\"ok\":%s}", ok ? "true" : "false");
      pty_http_reply(c, ok ? 200 : 500, ok ? "OK" : "Error", "application/json; charset=utf-8", out.data, out.len);
    }
  } else if (!strcmp(method, "POST") && !strcmp(path, "/v1/send-key")) {
    uint32_t pid_q = (uint32_t)pty_json_get_int(body, "paneId", 0);
    char key[64] = {0};
    pty_json_get_str(body, "key", key, sizeof key);
    pty_mutex_lock(&st->reg_mu);
    PtyPane *p = pty_find_pane_locked(st, pid_q);
    pty_mutex_unlock(&st->reg_mu);
    if (!p) {
      pty_buf_puts(&out, "{\"ok\":false,\"error\":\"pane not found\"}");
      pty_http_reply(c, 404, "Not Found", "application/json; charset=utf-8", out.data, out.len);
    } else {
      char seq_bytes[64];
      pty_mutex_lock(&p->mu);
      size_t sl = vt_encode_key(p, key, seq_bytes, sizeof seq_bytes);
      pty_mutex_unlock(&p->mu);
      bool ok = sl > 0 && pty_os_write_raw(p, seq_bytes, sl);
      pty_buf_printf(&out, "{\"ok\":%s}", ok ? "true" : "false");
      pty_http_reply(c, ok ? 200 : 400, ok ? "OK" : "Bad Request", "application/json; charset=utf-8", out.data, out.len);
    }
  } else if (!strcmp(method, "POST") && !strcmp(path, "/v1/capture")) {
    uint32_t pid_q = (uint32_t)pty_json_get_int(body, "paneId", 0);
    int lines = pty_json_get_int(body, "lines", 0);
    bool sb = pty_json_get_bool(body, "scrollback", false);
    bool trim = pty_json_get_bool(body, "trim", false);
    char fmt[16] = "plain";
    pty_json_get_str(body, "format", fmt, sizeof fmt);

    pty_mutex_lock(&st->reg_mu);
    PtyPane *p = pty_find_pane_locked(st, pid_q);
    if (!p) {
      pty_mutex_unlock(&st->reg_mu);
      pty_buf_puts(&out, "{\"ok\":false,\"error\":\"pane not found\"}");
      pty_http_reply(c, 404, "Not Found", "application/json; charset=utf-8", out.data, out.len);
    } else {
      PtyBuf cap;
      pty_buf_init(&cap, 1024);
      pty_mutex_lock(&p->mu);
      vt_capture(p, lines, sb, trim, &cap);
      uint32_t real_id = p->id;
      bool alive = p->alive;
      int ec = p->exit_code;
      pty_mutex_unlock(&p->mu);
      pty_mutex_unlock(&st->reg_mu);

      if (!strcmp(fmt, "json")) {
        pty_buf_printf(&out, "{\"ok\":true,\"paneId\":%u,\"alive\":%s,\"exitCode\":%d,\"text\":",
                       real_id, alive ? "true" : "false", ec);
        pty_buf_json_str_n(&out, cap.data ? cap.data : "", cap.len);
        pty_buf_putc(&out, '}');
        pty_http_reply(c, 200, "OK", "application/json; charset=utf-8", out.data, out.len);
      } else {
        if (cap.len > 0 && cap.data[cap.len - 1] != '\n') pty_buf_putc(&cap, '\n');
        pty_http_reply(c, 200, "OK", "text/plain; charset=utf-8", cap.data ? cap.data : "", cap.len);
      }
      pty_buf_free(&cap);
    }
  } else if (!strcmp(method, "POST") && !strcmp(path, "/v1/wait")) {
    uint32_t pid_q = (uint32_t)pty_json_get_int(body, "paneId", 0);
    int idle_ms = pty_json_get_int(body, "idleMs", 0);
    bool wait_exit = pty_json_get_bool(body, "waitExit", false);
    int timeout_ms = pty_json_get_int(body, "timeoutMs", 10000);
    if (timeout_ms < 20) timeout_ms = 20;
    if (timeout_ms > 120000) timeout_ms = 120000;
    char *pat = pty_json_alloc_str(body, "pattern", NULL);

    uint64_t t_start = st->host && st->host->now_ns ? st->host->now_ns() : 0;
    uint64_t deadline = t_start + (uint64_t)timeout_ms * 1000000ull;
    const char *reason = "timeout";
    bool matched = false;
    int exit_code = 0;

    while (!st->srv_stopping) {
      pty_mutex_lock(&st->reg_mu);
      PtyPane *p = pty_find_pane_locked(st, pid_q);
      if (!p) {
        pty_mutex_unlock(&st->reg_mu);
        reason = "closed";
        break;
      }
      PtyBuf cap;
      pty_buf_init(&cap, 512);
      pty_mutex_lock(&p->mu);
      vt_capture(p, 0, true, true, &cap);
      bool alive = p->alive;
      exit_code = p->exit_code;
      uint64_t last_out = p->last_output_ns;
      pty_mutex_unlock(&p->mu);
      pty_mutex_unlock(&st->reg_mu);

      uint64_t now = st->host && st->host->now_ns ? st->host->now_ns() : deadline;
      if (pat && pat[0] && cap.data && strstr(cap.data, pat) != NULL) {
        matched = true;
        reason = "pattern";
        pty_buf_free(&cap);
        break;
      }
      pty_buf_free(&cap);
      if (wait_exit && !alive) {
        matched = true;
        reason = "exit";
        break;
      }
      if (idle_ms > 0 && now > last_out && (now - last_out) >= (uint64_t)idle_ms * 1000000ull) {
        matched = true;
        reason = "idle";
        break;
      }
      if (now >= deadline) break;
      pty_sleep_ms(20);
    }
    free(pat);
    pty_buf_printf(&out, "{\"ok\":true,\"matched\":%s,\"reason\":\"%s\",\"exitCode\":%d}",
                   matched ? "true" : "false", reason, exit_code);
    pty_http_reply(c, 200, "OK", "application/json; charset=utf-8", out.data, out.len);
  } else if (!strcmp(method, "POST") && !strcmp(path, "/v1/agent")) {
    uint32_t pid_q = (uint32_t)pty_json_get_int(body, "paneId", 0);
    pty_mutex_lock(&st->reg_mu);
    PtyPane *p = pty_find_pane_locked(st, pid_q);
    if (!p) {
      pty_mutex_unlock(&st->reg_mu);
      pty_buf_puts(&out, "{\"ok\":false,\"error\":\"pane not found\"}");
      pty_http_reply(c, 404, "Not Found", "application/json; charset=utf-8", out.data, out.len);
    } else {
      pty_mutex_lock(&p->mu);
      int ev = vt_status_from_json(p, body);
      uint32_t real_id = p->id;
      uint64_t seq = p->seq;
      char st_copy[32], al_copy[256];
      snprintf(st_copy, sizeof st_copy, "%s", p->agent_state);
      snprintf(al_copy, sizeof al_copy, "%s", p->last_alert);
      pty_mutex_unlock(&p->mu);
      pty_mutex_unlock(&st->reg_mu);

      pty_emit_pane_event(st->host, "meta", real_id, seq, 0, "agentState", st_copy);
      if (ev & VT_EV_ALERT) pty_emit_pane_event(st->host, "alert", real_id, seq, 0, "message", al_copy);
      pty_buf_printf(&out, "{\"ok\":true,\"paneId\":%u,\"agentState\":", real_id);
      pty_buf_json_str(&out, st_copy);
      pty_buf_putc(&out, '}');
      pty_http_reply(c, 200, "OK", "application/json; charset=utf-8", out.data, out.len);
    }
  } else if (!strcmp(method, "POST") && !strcmp(path, "/v1/action")) {
    char action[48] = {0}, target[512] = {0}, name[256] = {0}, mode[24] = {0}, dir[24] = {0};
    uint32_t pid_q = (uint32_t)pty_json_get_int(body, "paneId", 0);
    int cols = pty_json_get_int(body, "cols", 0);
    int rows = pty_json_get_int(body, "rows", 0);
    int delta = pty_json_get_int(body, "delta", 5);
    pty_json_get_str(body, "action", action, sizeof action);
    pty_json_get_str(body, "target", target, sizeof target);
    pty_json_get_str(body, "name", name, sizeof name);
    pty_json_get_str(body, "mode", mode, sizeof mode);
    pty_json_get_str(body, "dir", dir, sizeof dir);

    pty_mutex_lock(&st->reg_mu);
    PtyPane *p = pty_find_pane_locked(st, pid_q);
    uint32_t real_id = p ? p->id : pid_q;
    if (p && !strcmp(action, "rename_block") && name[0]) {
      pty_mutex_lock(&p->mu);
      snprintf(p->title, sizeof p->title, "%s", name);
      p->seq++;
      pty_mutex_unlock(&p->mu);
    } else if (p && !strcmp(action, "resize_grid") && (cols > 0 || rows > 0)) {
      pty_mutex_lock(&p->mu);
      vt_resize(p, cols > 0 ? cols : p->cols, rows > 0 ? rows : p->rows);
      int nc = p->cols, nr = p->rows;
      pty_mutex_unlock(&p->mu);
      pty_os_resize(p, nc, nr);
    }
    pty_mutex_unlock(&st->reg_mu);

    if (st->host && st->host->emit_event) {
      PtyBuf ev;
      pty_buf_init(&ev, 256);
      pty_buf_printf(&ev, "{\"action\":");
      pty_buf_json_str(&ev, action);
      pty_buf_printf(&ev, ",\"paneId\":%u,\"delta\":%d,\"target\":", real_id, delta);
      pty_buf_json_str(&ev, target);
      pty_buf_puts(&ev, ",\"name\":");
      pty_buf_json_str(&ev, name);
      pty_buf_puts(&ev, ",\"mode\":");
      pty_buf_json_str(&ev, mode);
      pty_buf_puts(&ev, ",\"dir\":");
      pty_buf_json_str(&ev, dir);
      pty_buf_putc(&ev, '}');
      if (ev.data) st->host->emit_event("pty", "cli_action", ev.data, ev.len);
      pty_buf_free(&ev);
    }
    pty_buf_printf(&out, "{\"ok\":true,\"paneId\":%u}", real_id);
    pty_http_reply(c, 200, "OK", "application/json; charset=utf-8", out.data, out.len);
  } else if (!strcmp(method, "POST") && !strcmp(path, "/v1/close")) {
    uint32_t pid_q = (uint32_t)pty_json_get_int(body, "paneId", 0);
    pty_mutex_lock(&st->reg_mu);
    PtyPane *target = pty_find_pane_locked(st, pid_q);
    uint32_t real_id = target ? target->id : 0;
    pty_mutex_unlock(&st->reg_mu);

    bool ok = real_id > 0 && pty_close_pane_by_id(st, real_id);
    if (ok && st->host && st->host->emit_event) {
      char ev[64];
      int el = snprintf(ev, sizeof ev, "{\"paneId\":%u}", real_id);
      if (el > 0) st->host->emit_event("pty", "cli_close", ev, (size_t)el);
    }
    pty_buf_printf(&out, "{\"ok\":%s,\"paneId\":%u}", ok ? "true" : "false", real_id);
    pty_http_reply(c, ok ? 200 : 404, ok ? "OK" : "Not Found", "application/json; charset=utf-8", out.data, out.len);
  } else {
    pty_buf_puts(&out, "{\"ok\":false,\"error\":\"not found\"}");
    pty_http_reply(c, 404, "Not Found", "application/json; charset=utf-8", out.data, out.len);
  }

  pty_buf_free(&out);
  pty_sock_close(c);
}

#ifdef _WIN32
static unsigned __stdcall pty_ipc_client_thread(void *arg) {
  PtyIpcClientCtx *ctx = (PtyIpcClientCtx *)arg;
  pty_handle_ipc_client(ctx->st, ctx->client);
  free(ctx);
  return 0;
}
static unsigned __stdcall pty_ipc_accept_loop(void *arg) {
  PtyState *st = (PtyState *)arg;
  while (!st->srv_stopping && st->srv_sock != PTY_BAD_SOCK) {
    PtySock c = g_ws2.fn_accept(st->srv_sock, NULL, NULL);
    if (c == PTY_BAD_SOCK) {
      if (st->srv_stopping) break;
      pty_sleep_ms(10);
      continue;
    }
    PtyIpcClientCtx *ctx = (PtyIpcClientCtx *)malloc(sizeof *ctx);
    if (!ctx) { pty_sock_close(c); continue; }
    ctx->st = st;
    ctx->client = c;
    HANDLE th = (HANDLE)_beginthreadex(NULL, 512 << 10, pty_ipc_client_thread, ctx, 0, NULL);
    if (th) CloseHandle(th);
    else { pty_sock_close(c); free(ctx); }
  }
  return 0;
}
#else
static void *pty_ipc_client_thread(void *arg) {
  PtyIpcClientCtx *ctx = (PtyIpcClientCtx *)arg;
  pty_handle_ipc_client(ctx->st, ctx->client);
  free(ctx);
  return NULL;
}
#include <poll.h>
static void *pty_ipc_accept_loop(void *arg) {
  PtyState *st = (PtyState *)arg;
  while (!st->srv_stopping) {
    int lfd = st->srv_sock;
    if (lfd < 0) break;
    struct pollfd pfd[2] = {{.fd = lfd, .events = POLLIN}, {.fd = st->srv_waker.r, .events = POLLIN}};
    int pr = st->srv_waker.r > 0 ? poll(pfd, 2, -1) : poll(pfd, 1, 40);
    if (st->srv_stopping || st->srv_sock < 0) break;
    if (pr <= 0 || !(pfd[0].revents & POLLIN)) continue;
    int c = accept(lfd, NULL, NULL);
    if (c < 0) {
      if (errno == EINTR || errno == EAGAIN) continue;
      if (st->srv_stopping) break;
      pty_sleep_ms(10);
      continue;
    }
#ifdef SO_NOSIGPIPE
    int one = 1;
    (void)setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    PtyIpcClientCtx *ctx = (PtyIpcClientCtx *)malloc(sizeof *ctx);
    if (!ctx) { close(c); continue; }
    ctx->st = st;
    ctx->client = c;
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 << 10);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, pty_ipc_client_thread, ctx) != 0) {
      close(c);
      free(ctx);
    }
    pthread_attr_destroy(&attr);
  }
  return NULL;
}
#endif
#endif // !KUAW_PTY_MOBILE

static bool pty_ensure_server_locked(PtyState *st, const char *req_home, char err_out[256]) {
  err_out[0] = 0;
  pty_resolve_nex_home(st, req_home);
  if (st->srv_running) return true;
#if KUAW_PTY_MOBILE
  snprintf(err_out, 256, "移动平台不支持本地回环控制服务");
  return false;
#else
  if (!pty_csprng_hex(st->srv_token)) {
    snprintf(err_out, 256, "生成控制面安全令牌失败");
    return false;
  }
#ifdef _WIN32
  if (!ensure_win_ws2()) {
    snprintf(err_out, 256, "加载系统 ws2_32.dll 失败");
    return false;
  }
  PtySock s = g_ws2.fn_socket(2 /* AF_INET */, 1 /* SOCK_STREAM */, 6 /* IPPROTO_TCP */);
  if (s == PTY_BAD_SOCK) {
    snprintf(err_out, 256, "创建回环套接字失败");
    return false;
  }
  PtySockAddrIn addr;
  memset(&addr, 0, sizeof addr);
  addr.sin_family = 2;
  addr.sin_addr = 0x0100007Fu; // 127.0.0.1 little-endian network order
  addr.sin_port = 0;
  if (g_ws2.fn_bind(s, &addr, (int)sizeof addr) != 0 || g_ws2.fn_listen(s, 32) != 0) {
    pty_sock_close(s);
    snprintf(err_out, 256, "绑定 127.0.0.1 回环端口失败");
    return false;
  }
  int alen = (int)sizeof addr;
  if (g_ws2.fn_getsockname(s, &addr, &alen) != 0) {
    pty_sock_close(s);
    snprintf(err_out, 256, "查询回环监听端口失败");
    return false;
  }
  uint16_t port = (uint16_t)(((addr.sin_port & 0xFFu) << 8) | ((addr.sin_port >> 8) & 0xFFu));
  st->srv_sock = s;
  st->srv_port = port;
  st->srv_stopping = false;
  if (!pty_install_kex_cli(st->nex_home, port, st->srv_token)) {
    pty_sock_close(s);
    st->srv_sock = PTY_BAD_SOCK;
    snprintf(err_out, 256, "写入 server.json 与 bin/kex 失败");
    return false;
  }
  st->srv_thread = (HANDLE)_beginthreadex(NULL, 512 << 10, pty_ipc_accept_loop, st, 0, NULL);
  st->srv_running = st->srv_thread != NULL;
  return st->srv_running;
#else
  int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0) {
    snprintf(err_out, 256, "创建回环套接字失败");
    return false;
  }
  int fl = fcntl(s, F_GETFD);
  if (fl >= 0) (void)fcntl(s, F_SETFD, fl | FD_CLOEXEC);
  int one = 1;
  (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

  struct sockaddr_in addr;
  memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (bind(s, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(s, 32) != 0) {
    close(s);
    snprintf(err_out, 256, "绑定 127.0.0.1 回环端口失败");
    return false;
  }
  socklen_t alen = sizeof addr;
  if (getsockname(s, (struct sockaddr *)&addr, &alen) != 0) {
    close(s);
    snprintf(err_out, 256, "查询回环监听端口失败");
    return false;
  }
  uint16_t port = ntohs(addr.sin_port);
  st->srv_sock = s;
  st->srv_port = port;
  st->srv_stopping = false;
  if (!pty_install_kex_cli(st->nex_home, port, st->srv_token)) {
    close(s);
    st->srv_sock = -1;
    snprintf(err_out, 256, "写入 server.json 与 bin/kex 失败");
    return false;
  }
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 512 << 10);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_JOINABLE);
  pty_waker_open(&st->srv_waker);
  if (pthread_create(&st->srv_thread, &attr, pty_ipc_accept_loop, st) == 0) {
    st->srv_thread_started = true;
    st->srv_running = true;
  } else {
    pty_waker_close(&st->srv_waker);
    close(s);
    st->srv_sock = -1;
    snprintf(err_out, 256, "启动控制面监听线程失败");
  }
  pthread_attr_destroy(&attr);
  return st->srv_running;
#endif
#endif
}

// ---------- KuawExtensionV1 方法表 ----------
static bool pty_ext_init(const KuawExtHostApi *host, void **out_state) {
  PtyState *st = (PtyState *)calloc(1, sizeof *st);
  if (!st) return false;
  pty_mutex_init(&st->reg_mu);
  pty_mutex_init(&st->spawn_mu);
  st->host = host;
#if !KUAW_PTY_MOBILE
  st->srv_sock = PTY_BAD_SOCK;
#endif
  g_pty_singleton = st;
  *out_state = st;
  return true;
}

static void pty_ext_cleanup(const KuawExtHostApi *host, void *raw_state) {
  (void)host;
  PtyState *st = (PtyState *)raw_state;
  if (!st) return;

#if !KUAW_PTY_MOBILE
  pty_surface_shutdown();
  for (int i = 0; i < KUAW_MAX_PTY_PANES; i++) {
    if (!g_tvs[i]) continue;
    (void)core_surface_bind(g_tvs[i]->node, NULL, NULL); // 界面节点还在，先解绑，免得退出时又来画
    tv_free(g_tvs[i]);
  }
  st->srv_stopping = true;
#ifndef _WIN32
  if (st->srv_thread_started) { // 先等它停，再关套接字：它还在等的时候关，编号可能马上被别的文件用掉
    pty_waker_poke(&st->srv_waker);
    pthread_join(st->srv_thread, NULL);
    st->srv_thread_started = false;
    pty_waker_close(&st->srv_waker);
  }
#endif
  if (st->srv_sock != PTY_BAD_SOCK) {
    PtySock s = st->srv_sock;
    st->srv_sock = PTY_BAD_SOCK;
    pty_sock_close(s);
  }
#ifdef _WIN32
  if (st->srv_thread) {
    WaitForSingleObject(st->srv_thread, 1500);
    CloseHandle(st->srv_thread);
    st->srv_thread = NULL;
  }
#endif
  if (st->nex_home[0] && st->srv_token[0]) pty_drop_server_json(st->nex_home, st->srv_token);
#endif

  for (int i = 0; i < KUAW_MAX_PTY_PANES; i++) {
    if (st->panes[i].used) {
      uint32_t pid = st->panes[i].id;
      (void)pty_close_pane_by_id(st, pid);
    }
  }
  pty_mutex_destroy(&st->spawn_mu);
  pty_mutex_destroy(&st->reg_mu);
  if (g_pty_singleton == st) g_pty_singleton = NULL;
  free(st);
}

static void pty_m_info(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  const char *backend =
#if KUAW_PTY_MOBILE
    "unsupported-mobile";
#elif defined(_WIN32)
    "windows-conpty";
#else
    "posix-pty";
#endif
  PtyBuf b;
  pty_buf_init(&b, 256);
  pty_mutex_lock(&st->reg_mu);
  pty_resolve_nex_home(st, NULL);
  pty_buf_printf(&b, "{\"backend\":\"%s\",\"serverRunning\":%s,\"serverPort\":%u,\"maxPanes\":%d,\"nexHome\":",
                 backend, st->srv_running ? "true" : "false", (unsigned)st->srv_port, KUAW_MAX_PTY_PANES);
  pty_buf_json_str(&b, st->nex_home);
  pty_buf_putc(&b, '}');
  pty_mutex_unlock(&st->reg_mu);
  kuaw_ext_ok_text(res, call->host, b.data, b.len);
  pty_buf_free(&b);
}

static void pty_m_ensure_server(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  char req_home[1024] = {0}, err[256] = {0};
  pty_json_get_str(call->text, "nexHome", req_home, sizeof req_home);

  pty_mutex_lock(&st->reg_mu);
  bool ok = pty_ensure_server_locked(st, req_home[0] ? req_home : NULL, err);
  PtyBuf b;
  pty_buf_init(&b, 384);
  if (ok) {
    char cli_bin[1080];
#ifdef _WIN32
    snprintf(cli_bin, sizeof cli_bin, "%s\\bin\\kex", st->nex_home);
#else
    snprintf(cli_bin, sizeof cli_bin, "%s/bin/kex", st->nex_home);
#endif
    pty_buf_printf(&b, "{\"ok\":true,\"port\":%u,\"nexHome\":", (unsigned)st->srv_port);
    pty_buf_json_str(&b, st->nex_home);
    pty_buf_puts(&b, ",\"cliBin\":");
    pty_buf_json_str(&b, cli_bin);
    pty_buf_putc(&b, '}');
  }
  pty_mutex_unlock(&st->reg_mu);

  if (!ok) kuaw_ext_err(res, call->host, err);
  else kuaw_ext_ok_text(res, call->host, b.data, b.len);
  pty_buf_free(&b);
}

static void pty_m_spawn(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  int cols = pty_json_get_int(call->text, "cols", KUAW_PTY_DEFAULT_COLS);
  int rows = pty_json_get_int(call->text, "rows", KUAW_PTY_DEFAULT_ROWS);
  int sb = pty_json_get_int(call->text, "scrollback", KUAW_PTY_DEFAULT_SCROLLBACK);
  char cwd[512] = {0}, shell_bin[256] = {0}, sess[64] = {0}, win_id[64] = {0}, title[256] = {0};
  pty_json_get_str(call->text, "cwd", cwd, sizeof cwd);
  pty_json_get_str(call->text, "shell", shell_bin, sizeof shell_bin);
  pty_json_get_str(call->text, "sessionId", sess, sizeof sess);
  pty_json_get_str(call->text, "windowId", win_id, sizeof win_id);
  pty_json_get_str(call->text, "title", title, sizeof title);
  char *cmd_str = pty_json_alloc_str(call->text, "cmd", NULL);
  char *type_first = pty_json_alloc_str(call->text, "typeAtPrompt", NULL);

  char err[256];
  uint32_t id = pty_create_pane_internal(
    st, cols, rows, sb,
    cwd[0] ? cwd : NULL,
    shell_bin[0] ? shell_bin : NULL,
    (cmd_str && cmd_str[0]) ? cmd_str : NULL,
    type_first,
    sess[0] ? sess : "main",
    win_id[0] ? win_id : "win-1",
    title[0] ? title : NULL,
    err
  );
  free(cmd_str);
  free(type_first);
  if (!id) {
    kuaw_ext_err(res, call->host, err);
    return;
  }

  PtyBuf b;
  pty_buf_init(&b, 512);
  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, id);
  if (p) {
    pty_mutex_lock(&p->mu);
    pty_buf_putc(&b, '{');
    vt_meta_json(p, -1, &b);
    pty_buf_puts(&b, ",\"nexHome\":");
    pty_buf_json_str(&b, st->nex_home);
    pty_buf_putc(&b, '}');
    pty_mutex_unlock(&p->mu);
  }
  pty_mutex_unlock(&st->reg_mu);
  kuaw_ext_ok_text(res, call->host, b.data, b.len);
  pty_buf_free(&b);
}

static void pty_m_write(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  uint32_t id = (uint32_t)pty_json_get_int(call->text, "paneId", 0);
  bool paste = pty_json_get_bool(call->text, "paste", false);

  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, id);
  pty_mutex_unlock(&st->reg_mu);
  if (!p) {
    kuaw_ext_err(res, call->host, "终端窗格不存在或已关闭");
    return;
  }

  size_t tlen = call->input_len;
  char *txt = call->input && tlen > 0 ? NULL : pty_json_alloc_str(call->text, "data", &tlen);
  const void *data = txt ? (const void *)txt : (const void *)call->input;
  PtyBuf pb = {0};
  if (paste && data) {
    pty_buf_init(&pb, tlen + 24);
    pty_mutex_lock(&p->mu);
    vt_encode_paste(p, (const char *)data, tlen, true, &pb);
    pty_mutex_unlock(&p->mu);
    data = pb.data;
    tlen = pb.len;
  }
  bool ok = pty_os_write_raw(p, data, data ? tlen : 0);
  pty_buf_free(&pb);
  free(txt);

  if (!ok) kuaw_ext_err(res, call->host, "写入 PTY 输入流失败");
  else kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static void pty_m_send_key(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  uint32_t id = (uint32_t)pty_json_get_int(call->text, "paneId", 0);
  char key[64] = {0};
  pty_json_get_str(call->text, "key", key, sizeof key);

  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, id);
  pty_mutex_unlock(&st->reg_mu);
  if (!p) {
    kuaw_ext_err(res, call->host, "终端窗格不存在或已关闭");
    return;
  }
  char seq[64];
  pty_mutex_lock(&p->mu);
  size_t sl = vt_encode_key(p, key, seq, sizeof seq);
  pty_mutex_unlock(&p->mu);
  if (!sl || !pty_os_write_raw(p, seq, sl)) {
    kuaw_ext_err(res, call->host, "发送按键序列失败");
    return;
  }
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static void pty_m_resize(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  uint32_t id = (uint32_t)pty_json_get_int(call->text, "paneId", 0);
  int cols = pty_json_get_int(call->text, "cols", KUAW_PTY_DEFAULT_COLS);
  int rows = pty_json_get_int(call->text, "rows", KUAW_PTY_DEFAULT_ROWS);

  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, id);
  if (!p) {
    pty_mutex_unlock(&st->reg_mu);
    kuaw_ext_err(res, call->host, "终端窗格不存在");
    return;
  }
  pty_mutex_lock(&p->mu);
  vt_resize(p, cols, rows);
  int rc = p->cols, rr = p->rows;
  pty_mutex_unlock(&p->mu);
  pty_mutex_unlock(&st->reg_mu);

  pty_os_resize(p, rc, rr);
  char out[64];
  int n = snprintf(out, sizeof out, "{\"ok\":true,\"cols\":%d,\"rows\":%d}", rc, rr);
  kuaw_ext_ok_text(res, call->host, out, n > 0 ? (size_t)n : 0u);
}

static void pty_m_snapshot(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  uint32_t id = (uint32_t)pty_json_get_int(call->text, "paneId", 0);
  int scroll_off = pty_json_get_int(call->text, "scrollOffset", 0);
  bool show_cur = pty_json_get_bool(call->text, "focused", true);

  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, id);
  if (!p) {
    pty_mutex_unlock(&st->reg_mu);
    kuaw_ext_err(res, call->host, "终端窗格不存在");
    return;
  }
  PtyBuf b;
  pty_buf_init(&b, 4096);
  pty_mutex_lock(&p->mu);
  p->dirty_notified = false;
  vt_snapshot_json(p, scroll_off, show_cur, &b);
  pty_mutex_unlock(&p->mu);
  pty_mutex_unlock(&st->reg_mu);

  kuaw_ext_ok_text(res, call->host, b.data, b.len);
  pty_buf_free(&b);
}

static void pty_m_capture(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  uint32_t id = (uint32_t)pty_json_get_int(call->text, "paneId", 0);
  int lines = pty_json_get_int(call->text, "lines", 0);
  bool sb = pty_json_get_bool(call->text, "scrollback", true);
  bool trim = pty_json_get_bool(call->text, "trim", true);

  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, id);
  if (!p) {
    pty_mutex_unlock(&st->reg_mu);
    kuaw_ext_err(res, call->host, "终端窗格不存在");
    return;
  }
  PtyBuf b;
  pty_buf_init(&b, 1024);
  pty_mutex_lock(&p->mu);
  vt_capture(p, lines, sb, trim, &b);
  pty_mutex_unlock(&p->mu);
  pty_mutex_unlock(&st->reg_mu);

  kuaw_ext_ok_text(res, call->host, b.data ? b.data : "", b.len);
  pty_buf_free(&b);
}

static void pty_m_search(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  uint32_t id = (uint32_t)pty_json_get_int(call->text, "paneId", 0);
  bool cs = pty_json_get_bool(call->text, "caseSensitive", false);
  int max_hits = pty_json_get_int(call->text, "maxHits", 200);
  char query[256] = {0};
  pty_json_get_str(call->text, "query", query, sizeof query);

  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, id);
  if (!p) {
    pty_mutex_unlock(&st->reg_mu);
    kuaw_ext_err(res, call->host, "终端窗格不存在");
    return;
  }
  PtyBuf b;
  pty_buf_init(&b, 1024);
  pty_mutex_lock(&p->mu);
  vt_search_json(p, query, cs, max_hits, &b);
  pty_mutex_unlock(&p->mu);
  pty_mutex_unlock(&st->reg_mu);

  kuaw_ext_ok_text(res, call->host, b.data, b.len);
  pty_buf_free(&b);
}

/** 把窗格显示到一个 <Terminal> 节点上；已经显示着的再调一次，是换字号和配色 */
static void pty_m_attach(KuawExtCall *call, KuawExtResult *res) {
#if !KUAW_PTY_MOBILE
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  char *json = ui && ui->run_on_main ? (char *)malloc(call->text_len + 1) : NULL;
  if (json) {
    memcpy(json, call->text, call->text_len + 1);
    ui->run_on_main(tv_attach, json);
    kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
    return;
  }
#endif
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":false}"); // 无头环境没有界面可画
}
static void pty_m_hold_keys(KuawExtCall *call, KuawExtResult *res) {
#if !KUAW_PTY_MOBILE
  const KuawExtUiBridge *ui = kuaw_ext_get_ui_bridge();
  intptr_t id = pty_json_get_int(call->text, "paneId", 0);
  if (ui && ui->run_on_main) ui->run_on_main(tv_hold_keys, (void *)(pty_json_get_bool(call->text, "on", false) ? id : -id));
#endif
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

/** 找到并锁住窗格；没有就填好错误返回 NULL */
static PtyPane *pty_call_pane(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, (uint32_t)pty_json_get_int(call->text, "paneId", 0));
  if (p) pty_mutex_lock(&p->mu);
  pty_mutex_unlock(&st->reg_mu);
  if (!p) kuaw_ext_err(res, call->host, "终端窗格不存在");
  return p;
}
static void pty_m_scroll(KuawExtCall *call, KuawExtResult *res) {
  PtyPane *p = pty_call_pane(call, res);
  if (!p) return;
  char to[16];
  pty_json_get_str(call->text, "to", to, sizeof to);
  vt_scroll_by(p, to, pty_json_get_int(call->text, "delta", 0));
  uint32_t id = p->shown ? p->id : 0;
  pty_mutex_unlock(&p->mu);
  if (id) pty_surface_wake(id);
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}
static void pty_m_find(KuawExtCall *call, KuawExtResult *res) {
  PtyPane *p = pty_call_pane(call, res);
  if (!p) return;
  char needle[256], out[64];
  size_t count, index;
  pty_json_get_str(call->text, "query", needle, sizeof needle);
  vt_find(p, needle, pty_json_get_int(call->text, "step", 0), &count, &index);
  uint32_t id = p->shown ? p->id : 0;
  pty_mutex_unlock(&p->mu);
  if (id) pty_surface_wake(id);
  int n = snprintf(out, sizeof out, "{\"count\":%zu,\"index\":%zu}", count, index);
  kuaw_ext_ok_text(res, call->host, out, (size_t)n);
}
static void pty_m_selection(KuawExtCall *call, KuawExtResult *res) {
  PtyPane *p = pty_call_pane(call, res);
  if (!p) return;
#if !KUAW_PTY_MOBILE
  GhosttySelection sel;
  size_t n = 0;
  uint8_t *t = ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SELECTION, &sel) == GHOSTTY_SUCCESS ? vt_selection_text(p, &sel, &n) : NULL;
  pty_mutex_unlock(&p->mu);
  kuaw_ext_ok_text(res, call->host, t ? (const char *)t : "", n);
  if (t) ghostty_free(NULL, t, n);
#else
  pty_mutex_unlock(&p->mu);
  kuaw_ext_ok_cstr(res, call->host, "");
#endif
}

static void pty_m_list(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  uint64_t now = st->host && st->host->now_ns ? st->host->now_ns() : 0;
  PtyBuf b;
  pty_buf_init(&b, 1024);
  pty_buf_putc(&b, '[');
  int cnt = 0;
  pty_mutex_lock(&st->reg_mu);
  for (int i = 0; i < KUAW_MAX_PTY_PANES; i++) {
    if (!st->panes[i].used) continue;
    PtyPane *p = &st->panes[i];
    if (cnt++) pty_buf_putc(&b, ',');
    pty_mutex_lock(&p->mu);
    if (!p->last_ports_ns || now - p->last_ports_ns >= 1000000000ull) {
      p->last_ports_ns = now;
      (void)pty_refresh_listening_ports(p);
    }
    pty_buf_putc(&b, '{');
    vt_meta_json(p, -1, &b);
    pty_buf_puts(&b, ",\"foreground\":");
    pty_foreground_json(p, &b);
    pty_buf_putc(&b, '}');
    pty_mutex_unlock(&p->mu);
  }
  pty_mutex_unlock(&st->reg_mu);
  pty_buf_putc(&b, ']');
  kuaw_ext_ok_text(res, call->host, b.data, b.len);
  pty_buf_free(&b);
}

static void pty_m_clear_alerts(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  uint32_t id = (uint32_t)pty_json_get_int(call->text, "paneId", 0);
  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, id);
  if (p) {
    pty_mutex_lock(&p->mu);
    p->unread_alerts = 0;
    if (!strcmp(p->agent_state, "blocked") || !strcmp(p->agent_state, "attention") || !strcmp(p->agent_state, "done")) {
      snprintf(p->agent_state, sizeof p->agent_state, "idle");
      p->agent_kind[0] = 0;
    }
    p->seq++;
    pty_mutex_unlock(&p->mu);
  }
  pty_mutex_unlock(&st->reg_mu);
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static void pty_m_set_meta(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  uint32_t id = (uint32_t)pty_json_get_int(call->text, "paneId", 0);
  char sess[64] = {0}, win_id[64] = {0}, title[256] = {0};
  bool has_sess = pty_json_get_str(call->text, "sessionId", sess, sizeof sess);
  bool has_win = pty_json_get_str(call->text, "windowId", win_id, sizeof win_id);
  bool has_title = pty_json_get_str(call->text, "title", title, sizeof title);

  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, id);
  if (p) {
    pty_mutex_lock(&p->mu);
    if (has_sess && sess[0]) snprintf(p->session_id, sizeof p->session_id, "%s", sess);
    if (has_win && win_id[0]) snprintf(p->window_id, sizeof p->window_id, "%s", win_id);
    if (has_title && title[0]) snprintf(p->title, sizeof p->title, "%s", title);
    p->seq++;
    pty_mutex_unlock(&p->mu);
  }
  pty_mutex_unlock(&st->reg_mu);
  kuaw_ext_ok_cstr(res, call->host, p ? "{\"ok\":true}" : "{\"ok\":false}");
}

static void pty_m_feed_synthetic(KuawExtCall *call, KuawExtResult *res) {
  // 供单元测试或离线终端回放在无子进程输出时直接喂入 VT/OSC 序列校验状态机
  PtyState *st = (PtyState *)call->ext_state;
  uint32_t id = (uint32_t)pty_json_get_int(call->text, "paneId", 0);
  size_t dlen = 0;
  char *data = pty_json_alloc_str(call->text, "data", &dlen);
  pty_mutex_lock(&st->reg_mu);
  PtyPane *p = pty_find_pane_locked(st, id);
  pty_mutex_unlock(&st->reg_mu);
  if (!p) {
    free(data);
    kuaw_ext_err(res, call->host, "终端窗格不存在");
    return;
  }
  if (call->input && call->input_len > 0) pty_on_chunk_received(p, call->input, call->input_len);
  else if (data && dlen > 0) pty_on_chunk_received(p, (const uint8_t *)data, dlen);
#if !defined(_WIN32) && !KUAW_PTY_MOBILE
  pty_waker_poke(&p->waker); // 不是读线程自己收到的，得叫它起来接着管后面的定时
#endif
  free(data);
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static void pty_m_close(KuawExtCall *call, KuawExtResult *res) {
  PtyState *st = (PtyState *)call->ext_state;
  uint32_t id = (uint32_t)pty_json_get_int(call->text, "paneId", 0);
  bool ok = pty_close_pane_by_id(st, id);
  kuaw_ext_ok_cstr(res, call->host, ok ? "{\"ok\":true}" : "{\"ok\":false}");
}

#if !KUAW_PTY_MOBILE
static void pty_free_malloc_buf(void *data, size_t len, void *opaque) {
  (void)len;
  (void)opaque;
  free(data);
}
#endif

static void pty_m_read_clipboard_image(KuawExtCall *call, KuawExtResult *res) {
#if !KUAW_PTY_MOBILE
  uint32_t len = 0;
  uint8_t *png = plat_clipboard_png(&len);
  if (png && len > 0) {
    kuaw_ext_ok_buffer(res, png, (size_t)len, pty_free_malloc_buf, NULL);
    return;
  }
  free(png);
#endif
  kuaw_ext_ok_cstr(res, call->host, "");
}

static void pty_m_write_clipboard_image(KuawExtCall *call, KuawExtResult *res) {
#if !KUAW_PTY_MOBILE
  bool ok = plat_clipboard_set_png(call->input, (uint32_t)call->input_len);
  kuaw_ext_ok_cstr(res, call->host, ok ? "{\"ok\":true}" : "{\"ok\":false}");
#else
  (void)call;
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":false}");
#endif
}

static void pty_m_is_paste_safe(KuawExtCall *call, KuawExtResult *res) {
#if !KUAW_PTY_MOBILE
  const char *data = call->input ? (const char *)call->input : call->text;
  size_t len = call->input ? call->input_len : call->text_len;
  bool safe = ghostty_paste_is_safe(data ? data : "", len);
  kuaw_ext_ok_cstr(res, call->host, safe ? "{\"safe\":true}" : "{\"safe\":false}");
#else
  (void)call;
  kuaw_ext_ok_cstr(res, call->host, "{\"safe\":true}");
#endif
}

static void pty_m_ports(KuawExtCall *call, KuawExtResult *res) {
  PtyPane *p = pty_call_pane(call, res);
  if (!p) return;
  (void)pty_refresh_listening_ports(p);
  PtyBuf b;
  pty_buf_init(&b, 128);
  pty_buf_puts(&b, "{\"ports\":[");
  for (int i = 0; i < p->listen_port_count; i++) {
    pty_buf_printf(&b, i ? ",%u" : "%u", (unsigned)p->listen_ports[i]);
  }
  pty_buf_puts(&b, "]}");
  pty_mutex_unlock(&p->mu);
  kuaw_ext_ok_text(res, call->host, b.data, b.len);
  pty_buf_free(&b);
}

static const KuawExtMethod PTY_METHODS[] = {
  {"info", pty_m_info, KUAW_EXT_SYNC},
  {"ensureServer", pty_m_ensure_server, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"spawn", pty_m_spawn, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"write", pty_m_write, KUAW_EXT_ASYNC},
  {"sendKey", pty_m_send_key, KUAW_EXT_ASYNC},
  {"resize", pty_m_resize, KUAW_EXT_ASYNC},
  {"snapshot", pty_m_snapshot, KUAW_EXT_ASYNC},
  {"capture", pty_m_capture, KUAW_EXT_ASYNC},
  {"search", pty_m_search, KUAW_EXT_ASYNC},
  {"attach", pty_m_attach, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"holdKeys", pty_m_hold_keys, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"scroll", pty_m_scroll, KUAW_EXT_ASYNC},
  {"find", pty_m_find, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"selection", pty_m_selection, KUAW_EXT_ASYNC},
  {"list", pty_m_list, KUAW_EXT_ASYNC},
  {"ports", pty_m_ports, KUAW_EXT_ASYNC},
  {"clearAlerts", pty_m_clear_alerts, KUAW_EXT_ASYNC},
  {"setMeta", pty_m_set_meta, KUAW_EXT_ASYNC},
  {"feedSynthetic", pty_m_feed_synthetic, KUAW_EXT_ASYNC},
  {"readClipboardImage", pty_m_read_clipboard_image, KUAW_EXT_ASYNC},
  {"writeClipboardImage", pty_m_write_clipboard_image, KUAW_EXT_ASYNC},
  {"isPasteSafe", pty_m_is_paste_safe, KUAW_EXT_SYNC},
  {"close", pty_m_close, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
};

static const KuawExtensionV1 PTY_EXT = {
  KUAW_EXT_ABI_V1,
  "pty",
  "1.0.0",
  pty_ext_init,
  pty_ext_cleanup,
  PTY_METHODS,
  sizeof PTY_METHODS / sizeof *PTY_METHODS,
};

const KuawExtensionV1 *kuaw_ext_pty(void) { return &PTY_EXT; }
