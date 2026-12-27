// VT100 / VT220 / xterm 状态机与 OSC 0/2/7/9/9;4/133/777/7501 智能体协议解析器。
#pragma once
#include "vt_screen.h"

typedef void (*VtReplyWriteFn)(PtyPane *p, const char *data, size_t len);

enum {
  VT_OSC_NONE = 0,
  VT_OSC_TITLE = 1 << 0,
  VT_OSC_CWD = 1 << 1,
  VT_OSC_ALERT = 1 << 2,
  VT_OSC_AGENT = 1 << 3,
  VT_OSC_CLIP = 1 << 4,
  VT_OSC_BELL = 1 << 5
};

static int vt_hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static void vt_percent_decode(const char *src, char *dst, size_t cap) {
  if (!cap) return;
  size_t o = 0;
  for (size_t i = 0; src[i] && o + 1 < cap; i++) {
    if (src[i] == '%' && src[i + 1] && src[i + 2]) {
      int hi = vt_hex_digit(src[i + 1]);
      int lo = vt_hex_digit(src[i + 2]);
      if (hi >= 0 && lo >= 0) {
        dst[o++] = (char)((hi << 4) | lo);
        i += 2;
        continue;
      }
    }
    dst[o++] = src[i];
  }
  dst[o] = 0;
}

static int vt_b64_val(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

static bool vt_base64_decode(const char *src, size_t slen, char *dst, size_t cap, size_t *out_len, bool strict_pad) {
  if (!dst || !cap) return false;
  dst[0] = 0;
  if (strict_pad && (slen < 4 || (slen & 3u) != 0)) return false;
  size_t o = 0;
  uint32_t acc = 0;
  int bits = 0;
  bool saw_pad = false;
  for (size_t i = 0; i < slen; i++) {
    char c = src[i];
    if (!strict_pad && (c == ' ' || c == '\r' || c == '\n' || c == '\t')) continue;
    if (c == '=') {
      saw_pad = true;
      continue;
    }
    if (saw_pad) return false;
    int v = vt_b64_val(c);
    if (v < 0) return false;
    acc = (acc << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (o + 1 >= cap) break;
      dst[o++] = (char)((acc >> bits) & 0xFFu);
    }
  }
  dst[o] = 0;
  if (out_len) *out_len = o;
  return o > 0 || slen == 0;
}

static bool vt_is_printable_utf8(const char *s, size_t n) {
  size_t i = 0;
  while (i < n) {
    uint8_t b = (uint8_t)s[i];
    if (b < 0x80) {
      if (b < 0x20 && b != '\n' && b != '\r' && b != '\t') return false;
      if (b == 0x7F) return false;
      i++;
    } else if ((b & 0xE0) == 0xC0) {
      if (b < 0xC2 || i + 1 >= n || ((uint8_t)s[i + 1] & 0xC0) != 0x80) return false;
      i += 2;
    } else if ((b & 0xF0) == 0xE0) {
      if (i + 2 >= n) return false;
      uint8_t b1 = (uint8_t)s[i + 1], b2 = (uint8_t)s[i + 2];
      if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return false;
      if (b == 0xE0 && b1 < 0xA0) return false;
      if (b == 0xED && b1 >= 0xA0) return false;
      i += 3;
    } else if ((b & 0xF8) == 0xF0) {
      if (b > 0xF4 || i + 3 >= n) return false;
      uint8_t b1 = (uint8_t)s[i + 1], b2 = (uint8_t)s[i + 2], b3 = (uint8_t)s[i + 3];
      if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) return false;
      if (b == 0xF0 && b1 < 0x90) return false;
      if (b == 0xF4 && b1 >= 0x90) return false;
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

static void vt_copy_maybe_b64(const char *val, size_t vlen, bool allow_auto_b64, char *out, size_t cap) {
  if (!cap) return;
  if (vlen > 4 && !strncmp(val, "b64:", 4)) {
    size_t dl = 0;
    if (vt_base64_decode(val + 4, vlen - 4, out, cap, &dl, false) && vt_is_printable_utf8(out, dl)) return;
  }
  if (allow_auto_b64 && vlen >= 4 && (vlen & 3u) == 0) {
    char tmp[2048];
    size_t dl = 0;
    size_t tcap = cap < sizeof tmp ? cap : sizeof tmp;
    if (vt_base64_decode(val, vlen, tmp, tcap, &dl, true) && dl > 0 && vt_is_printable_utf8(tmp, dl)) {
      memcpy(out, tmp, dl + 1);
      return;
    }
  }
  size_t cl = vlen < cap - 1 ? vlen : cap - 1;
  memcpy(out, val, cl);
  out[cl] = 0;
}

static bool vt_is_osc7501_key(const char *s) {
  static const char *const keys[] = {
    "state=", "id=", "kind=", "progress=", "app=", "agent=", "title=", "msg=", "summary="
  };
  for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) {
    if (!strncmp(s, keys[i], strlen(keys[i]))) return true;
  }
  return false;
}

static void vt_infer_agent_from_title(PtyPane *p, const char *title) {
  if (!title || !title[0]) return;
  char low[256];
  size_t i = 0;
  for (; title[i] && i + 1 < sizeof low; i++) low[i] = vt_ascii_lower(title[i]);
  low[i] = 0;
  if (strstr(low, "claude")) snprintf(p->agent_name, sizeof p->agent_name, "claude");
  else if (strstr(low, "codex")) snprintf(p->agent_name, sizeof p->agent_name, "codex");
  else if (strstr(low, "gemini")) snprintf(p->agent_name, sizeof p->agent_name, "gemini");
  else if (strstr(low, "opencode")) snprintf(p->agent_name, sizeof p->agent_name, "opencode");
  else if (strstr(low, "aider")) snprintf(p->agent_name, sizeof p->agent_name, "aider");
}

// 解析 OSC 7501 (rev 0.4) 编程智能体状态协议：
// 1. 特性握手：ESC ] 7501 ; ? ST -> 原样终结符回写 ?:states=idle,working,done,blocked,error:kinds=permission,question,auth
// 2. Rex rev 0.4 冒号键值：7501;state=blocked:kind=permission:id=claude/1:app=claude:progress=42:title=<b64>:msg=<b64>
// 3. 分号键值与 JSON 载荷兼容：7501;state=attention;agent=claude;msg=Approve patch 或 JSON
static int vt_handle_osc_7501(PtyPane *p, const char *payload, bool st_is_bel, VtReplyWriteFn reply_fn) {
  if (!payload) return VT_OSC_NONE;
  while (*payload == ' ') payload++;
  if (!strcmp(payload, "?")) {
    if (reply_fn) {
      const char *body = "\x1b]7501;?:states=idle,working,done,blocked,error:kinds=permission,question,auth";
      char resp[128];
      int n = snprintf(resp, sizeof resp, "%s%s", body, st_is_bel ? "\x07" : "\x1b\\");
      if (n > 0) reply_fn(p, resp, (size_t)n);
    }
    return VT_OSC_NONE;
  }

  char state[32] = {0}, agent[64] = {0}, kind[32] = {0}, aid[96] = {0}, title[196] = {0}, summary[256] = {0};
  int progress = -1;
  bool has_kind_key = false, has_title_key = false, has_msg_key = false;

  if (*payload == '{') {
    pty_json_get_str(payload, "state", state, sizeof state);
    if (!pty_json_get_str(payload, "agent", agent, sizeof agent)) {
      pty_json_get_str(payload, "app", agent, sizeof agent);
    }
    has_kind_key = pty_json_get_str(payload, "kind", kind, sizeof kind);
    pty_json_get_str(payload, "id", aid, sizeof aid);
    has_title_key = pty_json_get_str(payload, "title", title, sizeof title);
    if (pty_json_get_str(payload, "summary", summary, sizeof summary)) {
      has_msg_key = true;
    } else if (pty_json_get_str(payload, "msg", summary, sizeof summary)) {
      has_msg_key = true;
    }
    progress = pty_json_get_int(payload, "progress", -1);
  } else if (vt_is_osc7501_key(payload) || strstr(payload, ";state=") || strstr(payload, ":state=")) {
    bool use_semi = strchr(payload, ';') != NULL;
    const char *cur = payload;
    while (*cur) {
      const char *next_sep = NULL;
      if (use_semi) {
        next_sep = strchr(cur, ';');
      } else {
        const char *scan = cur;
        while ((scan = strchr(scan, ':')) != NULL) {
          if (vt_is_osc7501_key(scan + 1)) {
            next_sep = scan;
            break;
          }
          scan++;
        }
      }
      size_t len = next_sep ? (size_t)(next_sep - cur) : strlen(cur);
      if (len > 6 && !strncmp(cur, "state=", 6)) {
        size_t vl = len - 6 < sizeof state - 1 ? len - 6 : sizeof state - 1;
        memcpy(state, cur + 6, vl); state[vl] = 0;
      } else if (len > 6 && !strncmp(cur, "agent=", 6)) {
        size_t vl = len - 6 < sizeof agent - 1 ? len - 6 : sizeof agent - 1;
        memcpy(agent, cur + 6, vl); agent[vl] = 0;
      } else if (len > 4 && !strncmp(cur, "app=", 4)) {
        size_t vl = len - 4 < sizeof agent - 1 ? len - 4 : sizeof agent - 1;
        memcpy(agent, cur + 4, vl); agent[vl] = 0;
      } else if (len >= 5 && !strncmp(cur, "kind=", 5)) {
        has_kind_key = true;
        size_t vl = len - 5 < sizeof kind - 1 ? len - 5 : sizeof kind - 1;
        memcpy(kind, cur + 5, vl); kind[vl] = 0;
      } else if (len > 3 && !strncmp(cur, "id=", 3)) {
        size_t vl = len - 3 < sizeof aid - 1 ? len - 3 : sizeof aid - 1;
        memcpy(aid, cur + 3, vl); aid[vl] = 0;
      } else if (len > 9 && !strncmp(cur, "progress=", 9)) {
        progress = (int)strtol(cur + 9, NULL, 10);
      } else if (len >= 6 && !strncmp(cur, "title=", 6)) {
        has_title_key = true;
        vt_copy_maybe_b64(cur + 6, len - 6, !use_semi, title, sizeof title);
      } else if (len > 4 && !strncmp(cur, "msg=", 4)) {
        has_msg_key = true;
        vt_copy_maybe_b64(cur + 4, len - 4, !use_semi, summary, sizeof summary);
      } else if (len > 8 && !strncmp(cur, "summary=", 8)) {
        has_msg_key = true;
        vt_copy_maybe_b64(cur + 8, len - 8, !use_semi, summary, sizeof summary);
      }
      if (!next_sep) break;
      cur = next_sep + 1;
    }
  } else {
    const char *semi = strchr(payload, ';');
    if (semi) {
      size_t sl = (size_t)(semi - payload);
      if (sl >= sizeof state) sl = sizeof state - 1;
      memcpy(state, payload, sl); state[sl] = 0;
      snprintf(summary, sizeof summary, "%s", semi + 1);
      has_msg_key = true;
    } else {
      snprintf(state, sizeof state, "%s", payload);
    }
  }

  if (!strcmp(state, "clear")) {
    snprintf(p->agent_state, sizeof p->agent_state, "idle");
    p->agent_kind[0] = 0;
    p->agent_title[0] = 0;
    p->agent_summary[0] = 0;
    p->progress_state = 0;
    p->progress_pct = 0;
    return VT_OSC_AGENT;
  }

  if (agent[0]) snprintf(p->agent_name, sizeof p->agent_name, "%s", agent);
  if (aid[0]) snprintf(p->agent_id, sizeof p->agent_id, "%s", aid);
  if (state[0]) snprintf(p->agent_state, sizeof p->agent_state, "%s", state);
  if (has_kind_key) snprintf(p->agent_kind, sizeof p->agent_kind, "%s", kind);
  else if (state[0] && strcmp(state, "blocked") != 0 && strcmp(state, "attention") != 0) p->agent_kind[0] = 0;
  if (has_title_key) snprintf(p->agent_title, sizeof p->agent_title, "%s", title);
  if (has_msg_key || !strcmp(state, "idle")) {
    snprintf(p->agent_summary, sizeof p->agent_summary, "%s", summary);
  } else if (title[0] && !p->agent_summary[0]) {
    snprintf(p->agent_summary, sizeof p->agent_summary, "%s", title);
  }
  if (progress >= 0) {
    if (progress > 100) progress = 100;
    p->progress_state = progress > 0 ? 1 : 0;
    p->progress_pct = progress;
  }

  int ev = VT_OSC_AGENT;
  if (!strcmp(p->agent_state, "blocked") || !strcmp(p->agent_state, "attention") ||
      !strcmp(p->agent_state, "error") || !strcmp(p->agent_state, "done")) {
    p->unread_alerts++;
    const char *alert_txt = summary[0] ? summary : title;
    if (alert_txt[0]) snprintf(p->last_alert, sizeof p->last_alert, "%s", alert_txt);
    else snprintf(p->last_alert, sizeof p->last_alert, "%s: %s", p->agent_name[0] ? p->agent_name : "agent", p->agent_state);
    ev |= VT_OSC_ALERT;
  }
  return ev;
}

static int vt_handle_osc_7577(PtyPane *p, const char *payload) {
  if (!payload || !payload[0]) return VT_OSC_NONE;
  int ev = VT_OSC_NONE;
  const char *cur = payload;
  while (*cur) {
    const char *colon = strchr(cur, ':');
    size_t len = colon ? (size_t)(colon - cur) : strlen(cur);
    if (len > 4 && !strncmp(cur, "cwd=", 4)) {
      char dec[512];
      size_t dl = 0;
      if (vt_base64_decode(cur + 4, len - 4, dec, sizeof dec, &dl, false) && dl > 0 && vt_is_printable_utf8(dec, dl)) {
        snprintf(p->cwd, sizeof p->cwd, "%s", dec);
        snprintf(p->last_git_cwd, sizeof p->last_git_cwd, "%s", dec);
        vt_detect_git_branch(dec, p->git_branch);
        ev |= VT_OSC_CWD;
      }
    } else if (len > 5 && !strncmp(cur, "argv=", 5)) {
      const char *ap = cur + 5;
      const char *ae = cur + len;
      PtyBuf cmdb;
      pty_buf_init(&cmdb, 128);
      int argc = 0;
      while (ap < ae) {
        const char *comma = (const char *)memchr(ap, ',', (size_t)(ae - ap));
        size_t al = comma ? (size_t)(comma - ap) : (size_t)(ae - ap);
        char arg_dec[256];
        size_t dl = 0;
        if (al > 0 && vt_base64_decode(ap, al, arg_dec, sizeof arg_dec, &dl, false) && dl > 0 && vt_is_printable_utf8(arg_dec, dl)) {
          if (argc++) pty_buf_putc(&cmdb, ' ');
          bool has_sp = strchr(arg_dec, ' ') != NULL;
          if (has_sp) pty_buf_putc(&cmdb, '\'');
          pty_buf_put_mem(&cmdb, arg_dec, dl);
          if (has_sp) pty_buf_putc(&cmdb, '\'');
        }
        if (!comma) break;
        ap = comma + 1;
      }
      if (cmdb.data && cmdb.len > 0) {
        snprintf(p->resume_cmd, sizeof p->resume_cmd, "%s", cmdb.data);
        ev |= VT_OSC_AGENT;
      }
      pty_buf_free(&cmdb);
    }
    if (!colon) break;
    cur = colon + 1;
  }
  return ev;
}

static int vt_dispatch_osc(PtyPane *p, bool st_is_bel, VtReplyWriteFn reply_fn) {
  p->parser.osc_buf[p->parser.osc_len] = 0;
  const char *buf = p->parser.osc_buf;
  const char *semi = strchr(buf, ';');
  if (!semi) return VT_OSC_NONE;
  int code = (int)strtol(buf, NULL, 10);
  const char *arg = semi + 1;

  if (code == 0 || code == 2) {
    snprintf(p->title, sizeof p->title, "%s", arg);
    vt_infer_agent_from_title(p, arg);
    return VT_OSC_TITLE;
  }
  if (code == 7) {
    // file://hostname/path/to/dir
    const char *path = arg;
    if (!strncmp(path, "file://", 7)) {
      path += 7;
      const char *slash = strchr(path, '/');
      if (slash) {
#ifdef _WIN32
        if (slash[1] && slash[2] == ':') path = slash + 1;
        else path = slash;
#else
        path = slash;
#endif
      }
    }
    char decoded[512];
    vt_percent_decode(path, decoded, sizeof decoded);
    if (decoded[0]) {
      snprintf(p->cwd, sizeof p->cwd, "%s", decoded);
      snprintf(p->last_git_cwd, sizeof p->last_git_cwd, "%s", decoded);
      vt_detect_git_branch(decoded, p->git_branch);
      return VT_OSC_CWD;
    }
    return VT_OSC_NONE;
  }
  if (code == 9) {
    // OSC 9;4;<state>;<pct> 进度指示，或 OSC 9;<message> 终端通知
    if (!strncmp(arg, "4;", 2)) {
      int st = (int)strtol(arg + 2, NULL, 10);
      const char *s2 = strchr(arg + 2, ';');
      int pct = s2 ? (int)strtol(s2 + 1, NULL, 10) : 0;
      if (st < 0 || st > 4) st = 0;
      if (pct < 0) pct = 0;
      if (pct > 100) pct = 100;
      p->progress_state = st;
      p->progress_pct = st == 0 ? 0 : pct;
      return VT_OSC_AGENT;
    }
    if (arg[0]) {
      p->unread_alerts++;
      snprintf(p->last_alert, sizeof p->last_alert, "%s", arg);
      if (!p->agent_state[0] || !strcmp(p->agent_state, "working")) {
        snprintf(p->agent_state, sizeof p->agent_state, "attention");
      }
      return VT_OSC_ALERT | VT_OSC_AGENT;
    }
    return VT_OSC_NONE;
  }
  if (code == 52) {
    // OSC 52 ; <selection> ; <base64-data>
    const char *s2 = strchr(arg, ';');
    const char *b64 = s2 ? (s2 + 1) : arg;
    if (b64[0] && strcmp(b64, "?") != 0) {
      size_t dl = 0;
      if (vt_base64_decode(b64, strlen(b64), p->osc52_clip, sizeof p->osc52_clip, &dl, false) &&
          vt_is_printable_utf8(p->osc52_clip, dl)) {
        return VT_OSC_CLIP;
      }
    }
    return VT_OSC_NONE;
  }
  if (code == 133) {
    // FinalTerm / Shell Integration 命令生命周期：133;A 提示符就绪（记录跳转行并依 OSC 7501 规范自动清理 working/blocked）
    if (arg[0] == 'A') {
      vt_record_prompt_row(p);
      if (!strcmp(p->agent_state, "working") || !strcmp(p->agent_state, "blocked") || !strcmp(p->agent_state, "attention")) {
        snprintf(p->agent_state, sizeof p->agent_state, "idle");
        p->agent_kind[0] = 0;
        p->progress_state = 0;
        p->progress_pct = 0;
        return VT_OSC_AGENT;
      }
      return VT_OSC_NONE;
    }
    if (arg[0] == 'C') {
      if (!p->agent_name[0]) {
        snprintf(p->agent_state, sizeof p->agent_state, "working");
      }
      return VT_OSC_AGENT;
    }
    if (arg[0] == 'D') {
      if (!p->agent_name[0] && !strcmp(p->agent_state, "working")) {
        snprintf(p->agent_state, sizeof p->agent_state, "idle");
      }
      return VT_OSC_AGENT;
    }
    return VT_OSC_NONE;
  }
  if (code == 777) {
    // OSC 777;notify;<title>;<body>
    if (!strncmp(arg, "notify;", 7)) {
      const char *rest = arg + 7;
      const char *s2 = strchr(rest, ';');
      p->unread_alerts++;
      if (s2) snprintf(p->last_alert, sizeof p->last_alert, "%.*s: %s", (int)(s2 - rest), rest, s2 + 1);
      else snprintf(p->last_alert, sizeof p->last_alert, "%s", rest);
      return VT_OSC_ALERT;
    }
    return VT_OSC_NONE;
  }
  if (code == 7501) {
    return vt_handle_osc_7501(p, arg, st_is_bel, reply_fn);
  }
  if (code == 7577) {
    return vt_handle_osc_7577(p, arg);
  }
  return VT_OSC_NONE;
}

static void vt_apply_sgr(PtyPane *p, const int *params, int n, uint16_t sub) {
  if (n <= 0) {
    p->pen_fg = 0;
    p->pen_bg = 0;
    p->pen_flags = 0;
    return;
  }
  for (int i = 0; i < n; i++) {
    if (sub >> i & 1) continue; // 没被主参数用掉的子参数，单独拿出来没有意义
    int c = params[i];
    if (c == 0) {
      p->pen_fg = 0;
      p->pen_bg = 0;
      p->pen_flags = 0;
    } else if (c == 1) {
      p->pen_flags = (uint16_t)((p->pen_flags | VT_ATTR_BOLD) & ~VT_ATTR_DIM);
    } else if (c == 2) {
      p->pen_flags = (uint16_t)((p->pen_flags | VT_ATTR_DIM) & ~VT_ATTR_BOLD);
    } else if (c == 3) {
      p->pen_flags |= VT_ATTR_ITALIC;
    } else if (c == 4) {
      if (i + 1 < n && (sub >> (i + 1) & 1) && params[i + 1] == 0) p->pen_flags &= (uint16_t)~VT_ATTR_UNDERLINE; // 4:0 是取消
      else p->pen_flags |= VT_ATTR_UNDERLINE;
    } else if (c == 7) {
      p->pen_flags |= VT_ATTR_INVERSE;
    } else if (c == 22) {
      p->pen_flags &= (uint16_t)~(VT_ATTR_BOLD | VT_ATTR_DIM);
    } else if (c == 23) {
      p->pen_flags &= (uint16_t)~VT_ATTR_ITALIC;
    } else if (c == 24) {
      p->pen_flags &= (uint16_t)~VT_ATTR_UNDERLINE;
    } else if (c == 27) {
      p->pen_flags &= (uint16_t)~VT_ATTR_INVERSE;
    } else if (c >= 30 && c <= 37) {
      p->pen_fg = (uint32_t)(c - 30);
      p->pen_flags = (uint16_t)((p->pen_flags | VT_FG_IDX) & ~VT_FG_TRUE);
    } else if (c == 39) {
      p->pen_fg = 0;
      p->pen_flags &= (uint16_t)~(VT_FG_IDX | VT_FG_TRUE);
    } else if (c >= 40 && c <= 47) {
      p->pen_bg = (uint32_t)(c - 40);
      p->pen_flags = (uint16_t)((p->pen_flags | VT_BG_IDX) & ~VT_BG_TRUE);
    } else if (c == 49) {
      p->pen_bg = 0;
      p->pen_flags &= (uint16_t)~(VT_BG_IDX | VT_BG_TRUE);
    } else if (c >= 90 && c <= 97) {
      p->pen_fg = (uint32_t)(8 + (c - 90));
      p->pen_flags = (uint16_t)((p->pen_flags | VT_FG_IDX) & ~VT_FG_TRUE);
    } else if (c >= 100 && c <= 107) {
      p->pen_bg = (uint32_t)(8 + (c - 100));
      p->pen_flags = (uint16_t)((p->pen_flags | VT_BG_IDX) & ~VT_BG_TRUE);
    } else if (c == 38 || c == 48) {
      bool is_fg = (c == 38);
      if (i + 2 < n && params[i + 1] == 5) {
        uint32_t idx = (uint32_t)(params[i + 2] & 0xFF);
        if (is_fg) {
          p->pen_fg = idx;
          p->pen_flags = (uint16_t)((p->pen_flags | VT_FG_IDX) & ~VT_FG_TRUE);
        } else {
          p->pen_bg = idx;
          p->pen_flags = (uint16_t)((p->pen_flags | VT_BG_IDX) & ~VT_BG_TRUE);
        }
        i += 2;
      } else if (i + 4 < n && params[i + 1] == 2) {
        int at = i + 2, subs = 0;
        while (i + 1 + subs < n && (sub >> (i + 1 + subs) & 1)) subs++;
        if (subs >= 5) at++; // 冒号写法 38:2::r:g:b 中间多一个色彩空间字段，分号写法没有
        uint32_t r = (uint32_t)(params[at] & 0xFF);
        uint32_t g = (uint32_t)(params[at + 1] & 0xFF);
        uint32_t b = (uint32_t)(params[at + 2] & 0xFF);
        uint32_t rgb = (r << 16) | (g << 8) | b;
        if (is_fg) {
          p->pen_fg = rgb;
          p->pen_flags = (uint16_t)((p->pen_flags | VT_FG_TRUE) & ~VT_FG_IDX);
        } else {
          p->pen_bg = rgb;
          p->pen_flags = (uint16_t)((p->pen_flags | VT_BG_TRUE) & ~VT_BG_IDX);
        }
        i += 4;
      }
    }
  }
}

static inline int vt_csi_param(const VtParser *vp, int idx, int def_val) {
  if (idx >= vp->n_params) return def_val;
  return vp->params[idx] > 0 ? vp->params[idx] : def_val;
}

static void vt_dispatch_csi(PtyPane *p, char final_ch, VtReplyWriteFn reply_fn) {
  VtParser *vp = &p->parser;
  VtGrid *g = vt_active_grid(p);

  if (vp->prefix == '?') {
    if (final_ch == 'h' || final_ch == 'l') {
      bool on = (final_ch == 'h');
      for (int i = 0; i < vp->n_params; i++) {
        int mode = vp->params[i];
        if (mode == 1) p->app_cursor = on;
        else if (mode == 7) p->auto_wrap = on;
        else if (mode == 25) p->cursor_visible = on;
        else if (mode == 47 || mode == 1047) {
          if (on) vt_enter_alt(p, mode == 1047);
          else vt_leave_alt(p);
        } else if (mode == 1049) {
          if (on) vt_enter_alt(p, true);
          else vt_leave_alt(p);
        } else if (mode == 2004) {
          p->bracketed_paste = on;
        } else if (mode == 1000 || mode == 1002 || mode == 1003) {
          p->mouse_mode = on ? (uint8_t)(mode == 1000 ? 1 : mode == 1002 ? 2 : 3) : 0;
        } else if (mode == 1004) {
          p->focus_events = on;
        } else if (mode == 1006) {
          p->mouse_sgr = on;
        } else if (mode == 2026) {
          p->sync_output = on;
        }
      }
    } else if (final_ch == 'p' && vp->inter == '$' && reply_fn && vp->n_params > 0) { // DECRQM：程序先问支不支持，不答它就不用
      int mode = vp->params[0];
      int st = mode == 1 ? (p->app_cursor ? 1 : 2)
             : mode == 7 ? (p->auto_wrap ? 1 : 2)
             : mode == 25 ? (p->cursor_visible ? 1 : 2)
             : mode == 1000 ? (p->mouse_mode == 1 ? 1 : 2)
             : mode == 1002 ? (p->mouse_mode == 2 ? 1 : 2)
             : mode == 1003 ? (p->mouse_mode == 3 ? 1 : 2)
             : mode == 1004 ? (p->focus_events ? 1 : 2)
             : mode == 1006 ? (p->mouse_sgr ? 1 : 2)
             : mode == 1049 ? (p->alt_active ? 1 : 2)
             : mode == 2004 ? (p->bracketed_paste ? 1 : 2)
             : mode == 2026 ? (p->sync_output ? 1 : 2)
             : 0;
      char resp[32];
      int rl = snprintf(resp, sizeof resp, "\x1b[?%d;%d$y", mode, st);
      if (rl > 0) reply_fn(p, resp, (size_t)rl);
    }
    return;
  }
  // 带 < = > 前缀的是另一套指令（kitty 键盘协议 CSI > 1 u、modifyOtherKeys CSI > 4 ; 2 m）。
  // 漏到下面会被当成"恢复光标"和"下划线"执行，画面直接乱掉
  if (vp->prefix) {
    if (vp->prefix == '>' && final_ch == 'c' && reply_fn) reply_fn(p, "\x1b[>1;10;0c", 10); // DA2
    return;
  }
  if (vp->inter) { // 中间字节同理：CSI 2 SP q 是光标形状，不是别的
    if (vp->inter == ' ' && final_ch == 'q') {
      int st = vp->n_params > 0 ? vp->params[0] : 0;
      p->cursor_style = (uint8_t)(st >= 0 && st <= 6 ? st : 0);
    }
    return;
  }

  switch (final_ch) {
    case 'A': { // CUU 上移
      int n = vt_csi_param(vp, 0, 1);
      int floor_r = (g->cur_r >= g->scroll_top) ? g->scroll_top : 0;
      g->cur_r -= n;
      if (g->cur_r < floor_r) g->cur_r = floor_r;
      g->pending_wrap = false;
      break;
    }
    case 'B': { // CUD 下移
      int n = vt_csi_param(vp, 0, 1);
      int ceil_r = (g->cur_r <= g->scroll_bot) ? g->scroll_bot : (g->n_rows - 1);
      g->cur_r += n;
      if (g->cur_r > ceil_r) g->cur_r = ceil_r;
      g->pending_wrap = false;
      break;
    }
    case 'C': { // CUF 右移
      int n = vt_csi_param(vp, 0, 1);
      g->cur_c += n;
      if (g->cur_c >= g->n_cols) g->cur_c = g->n_cols - 1;
      g->pending_wrap = false;
      break;
    }
    case 'D': { // CUB 左移
      int n = vt_csi_param(vp, 0, 1);
      g->cur_c -= n;
      if (g->cur_c < 0) g->cur_c = 0;
      g->pending_wrap = false;
      break;
    }
    case 'E': { // CNL
      int n = vt_csi_param(vp, 0, 1);
      g->cur_r += n;
      if (g->cur_r >= g->n_rows) g->cur_r = g->n_rows - 1;
      g->cur_c = 0;
      g->pending_wrap = false;
      break;
    }
    case 'F': { // CPL
      int n = vt_csi_param(vp, 0, 1);
      g->cur_r -= n;
      if (g->cur_r < 0) g->cur_r = 0;
      g->cur_c = 0;
      g->pending_wrap = false;
      break;
    }
    case 'G':
    case '`': { // CHA 移至列
      int col = vt_csi_param(vp, 0, 1) - 1;
      if (col < 0) col = 0;
      if (col >= g->n_cols) col = g->n_cols - 1;
      g->cur_c = col;
      g->pending_wrap = false;
      break;
    }
    case 'd': { // VPA 移至行
      int row = vt_csi_param(vp, 0, 1) - 1;
      if (row < 0) row = 0;
      if (row >= g->n_rows) row = g->n_rows - 1;
      g->cur_r = row;
      g->pending_wrap = false;
      break;
    }
    case 'H':
    case 'f': { // CUP 光标定位
      int row = vt_csi_param(vp, 0, 1) - 1;
      int col = vt_csi_param(vp, 1, 1) - 1;
      if (row < 0) row = 0;
      if (row >= g->n_rows) row = g->n_rows - 1;
      if (col < 0) col = 0;
      if (col >= g->n_cols) col = g->n_cols - 1;
      g->cur_r = row;
      g->cur_c = col;
      g->pending_wrap = false;
      break;
    }
    case 'J': { // ED 擦除屏幕
      int mode = vp->n_params > 0 ? vp->params[0] : 0;
      if (mode == 0) {
        vt_line_clear_range(&g->rows[g->cur_r], g->cur_c, g->n_cols, p->pen_bg, p->pen_flags);
        g->rows[g->cur_r].wrapped = false;
        for (int r = g->cur_r + 1; r < g->n_rows; r++) {
          vt_line_clear_range(&g->rows[r], 0, g->n_cols, p->pen_bg, p->pen_flags);
          g->rows[r].wrapped = false;
        }
      } else if (mode == 1) {
        for (int r = 0; r < g->cur_r; r++) {
          vt_line_clear_range(&g->rows[r], 0, g->n_cols, p->pen_bg, p->pen_flags);
          g->rows[r].wrapped = false;
        }
        vt_line_clear_range(&g->rows[g->cur_r], 0, g->cur_c + 1, p->pen_bg, p->pen_flags);
      } else if (mode == 2 || mode == 3) {
        for (int r = 0; r < g->n_rows; r++) {
          vt_line_clear_range(&g->rows[r], 0, g->n_cols, p->pen_bg, p->pen_flags);
          g->rows[r].wrapped = false;
        }
        if (mode == 3) vt_sb_clear(p);
      }
      g->pending_wrap = false;
      break;
    }
    case 'K': { // EL 擦除当前行
      int mode = vp->n_params > 0 ? vp->params[0] : 0;
      if (mode == 0) {
        vt_line_clear_range(&g->rows[g->cur_r], g->cur_c, g->n_cols, p->pen_bg, p->pen_flags);
        g->rows[g->cur_r].wrapped = false;
      } else if (mode == 1) {
        vt_line_clear_range(&g->rows[g->cur_r], 0, g->cur_c + 1, p->pen_bg, p->pen_flags);
      } else if (mode == 2) {
        vt_line_clear_range(&g->rows[g->cur_r], 0, g->n_cols, p->pen_bg, p->pen_flags);
        g->rows[g->cur_r].wrapped = false;
      }
      g->pending_wrap = false;
      break;
    }
    case 'L': { // IL 插入空行
      int n = vt_csi_param(vp, 0, 1);
      if (g->cur_r >= g->scroll_top && g->cur_r <= g->scroll_bot) {
        vt_scroll_down_region(p, g, g->cur_r, g->scroll_bot, n);
      }
      g->pending_wrap = false;
      break;
    }
    case 'M': { // DL 删除行
      int n = vt_csi_param(vp, 0, 1);
      if (g->cur_r >= g->scroll_top && g->cur_r <= g->scroll_bot) {
        int span = g->scroll_bot - g->cur_r + 1;
        if (n > span) n = span;
        for (int i = 0; i < n; i++) vt_line_free(&g->rows[g->cur_r + i]);
        if (span > n) {
          memmove(&g->rows[g->cur_r], &g->rows[g->cur_r + n], (size_t)(span - n) * sizeof(VtLine));
        }
        for (int r = g->scroll_bot - n + 1; r <= g->scroll_bot; r++) {
          vt_line_alloc(&g->rows[r], g->n_cols);
          vt_line_clear_range(&g->rows[r], 0, g->n_cols, p->pen_bg, p->pen_flags);
        }
      }
      g->pending_wrap = false;
      break;
    }
    case '@': { // ICH 插入空白字符
      int n = vt_csi_param(vp, 0, 1);
      VtLine *ln = &g->rows[g->cur_r];
      if (ln->cells && g->cur_c < ln->cols) {
        int rem = ln->cols - g->cur_c;
        if (n > rem) n = rem;
        vt_line_clear_range(ln, g->cur_c, g->cur_c + 1, p->pen_bg, p->pen_flags);
        if (rem > n) {
          memmove(&ln->cells[g->cur_c + n], &ln->cells[g->cur_c], (size_t)(rem - n) * sizeof(VtCell));
        }
        vt_line_clear_range(ln, g->cur_c, g->cur_c + n, p->pen_bg, p->pen_flags);
      }
      g->pending_wrap = false;
      break;
    }
    case 'P': { // DCH 删除字符
      int n = vt_csi_param(vp, 0, 1);
      VtLine *ln = &g->rows[g->cur_r];
      if (ln->cells && g->cur_c < ln->cols) {
        int rem = ln->cols - g->cur_c;
        if (n > rem) n = rem;
        vt_line_clear_range(ln, g->cur_c, g->cur_c + n, p->pen_bg, p->pen_flags);
        if (rem > n) {
          memmove(&ln->cells[g->cur_c], &ln->cells[g->cur_c + n], (size_t)(rem - n) * sizeof(VtCell));
        }
        vt_line_clear_range(ln, ln->cols - n, ln->cols, p->pen_bg, p->pen_flags);
      }
      g->pending_wrap = false;
      break;
    }
    case 'X': { // ECH 擦除字符（不移动光标）
      int n = vt_csi_param(vp, 0, 1);
      int end_c = g->cur_c + n;
      if (end_c > g->n_cols) end_c = g->n_cols;
      vt_line_clear_range(&g->rows[g->cur_r], g->cur_c, end_c, p->pen_bg, p->pen_flags);
      g->pending_wrap = false;
      break;
    }
    case 'S': { // SU 向上滚屏
      int n = vt_csi_param(vp, 0, 1);
      vt_scroll_up_region(p, g, g->scroll_top, g->scroll_bot, n);
      break;
    }
    case 'T': { // SD 向下滚屏
      int n = vt_csi_param(vp, 0, 1);
      vt_scroll_down_region(p, g, g->scroll_top, g->scroll_bot, n);
      break;
    }
    case 'm': { // SGR 样式与颜色
      vt_apply_sgr(p, vp->params, vp->n_params, vp->sub_mask);
      break;
    }
    case 'r': { // DECSTBM 滚动区域
      int top = vt_csi_param(vp, 0, 1) - 1;
      int bot = (vp->n_params >= 2 && vp->params[1] > 0 ? vp->params[1] : g->n_rows) - 1;
      if (top < 0) top = 0;
      if (bot >= g->n_rows) bot = g->n_rows - 1;
      if (top < bot) {
        g->scroll_top = top;
        g->scroll_bot = bot;
        g->cur_r = 0;
        g->cur_c = 0;
        g->pending_wrap = false;
      }
      break;
    }
    case 's': {
      g->saved_r = g->cur_r;
      g->saved_c = g->cur_c;
      break;
    }
    case 'u': {
      g->cur_r = g->saved_r < g->n_rows ? g->saved_r : g->n_rows - 1;
      g->cur_c = g->saved_c < g->n_cols ? g->saved_c : g->n_cols - 1;
      g->pending_wrap = false;
      break;
    }
    case 'c': { // DA1 设备属性查询
      if (!vp->prefix && reply_fn) reply_fn(p, "\x1b[?62;c", 7);
      break;
    }
    case 'n': { // DSR 光标坐标查询 (CSI 6 n)
      if (vp->n_params > 0 && vp->params[0] == 6 && reply_fn) {
        char resp[32];
        int rl = snprintf(resp, sizeof resp, "\x1b[%d;%dR", g->cur_r + 1, g->cur_c + 1);
        if (rl > 0) reply_fn(p, resp, (size_t)rl);
      }
      break;
    }
    default:
      break;
  }
}

static int vt_exec_c0(PtyPane *p, uint8_t b) {
  VtGrid *g = vt_active_grid(p);
  switch (b) {
    case 0x07: // BEL
      return VT_OSC_BELL;
    case 0x08: // BS
      if (g->pending_wrap) g->pending_wrap = false;
      else if (g->cur_c > 0) g->cur_c--;
      break;
    case 0x09: { // HT 制表符
      g->pending_wrap = false;
      int next_tab = ((g->cur_c / 8) + 1) * 8;
      if (next_tab >= g->n_cols) next_tab = g->n_cols - 1;
      g->cur_c = next_tab;
      break;
    }
    case 0x0A: // LF
    case 0x0B: // VT
    case 0x0C: // FF
      vt_linefeed(p);
      break;
    case 0x0D: // CR
      g->cur_c = 0;
      g->pending_wrap = false;
      break;
    default:
      break;
  }
  return 0;
}

/**
 * 向终端状态机喂入一段原始字节流，返回期间触发的 VT_OSC_* 标志位掩码。
 */
static int vt_parser_feed(PtyPane *p, const uint8_t *data, size_t len, VtReplyWriteFn reply_fn) {
  VtParser *vp = &p->parser;
  int osc_mask = 0;

  for (size_t i = 0; i < len; i++) {
    uint8_t b = data[i];

    // OSC 与 DCS 字符串收集态优先处理
    if (vp->state == VT_PARSE_OSC) {
      if (b == 0x07) { // BEL 结束 OSC
        osc_mask |= vt_dispatch_osc(p, true, reply_fn);
        vp->state = VT_PARSE_GROUND;
      } else if (b == 0x1B) {
        vp->state = VT_PARSE_OSC_ESC;
      } else if (b == 0x18 || b == 0x1A) {
        vp->state = VT_PARSE_GROUND;
      } else if (vp->osc_len + 1 < sizeof vp->osc_buf) {
        vp->osc_buf[vp->osc_len++] = (char)b;
      }
      continue;
    }
    if (vp->state == VT_PARSE_OSC_ESC) {
      if (b == '\\') { // ST (ESC \) 结束 OSC
        osc_mask |= vt_dispatch_osc(p, false, reply_fn);
        vp->state = VT_PARSE_GROUND;
        continue;
      }
      // 非 ST，退回常规 ESC 处理
      vp->state = VT_PARSE_ESC;
    }
    if (vp->state == VT_PARSE_DCS) {
      if (b == 0x1B) vp->state = VT_PARSE_DCS_ESC;
      else if (b == 0x07 || b == 0x18 || b == 0x1A) vp->state = VT_PARSE_GROUND;
      continue;
    }
    if (vp->state == VT_PARSE_DCS_ESC) {
      vp->state = (b == '\\') ? VT_PARSE_GROUND : VT_PARSE_DCS;
      continue;
    }

    // 任何状态遇到 ESC 立即切入 ESC 态并清空残余 UTF-8
    if (b == 0x1B) {
      vp->utf8.rem = 0;
      vp->utf8.cp = 0;
      vp->state = VT_PARSE_ESC;
      vp->prefix = 0;
      vp->inter = 0;
      continue;
    }
    if (b == 0x18 || b == 0x1A) { // CAN / SUB 取消当前转义序列
      vp->state = VT_PARSE_GROUND;
      continue;
    }

    if (vp->state == VT_PARSE_GROUND) {
      if (vp->utf8.rem > 0) {
        uint32_t cp = 0;
        int rc = vt_utf8_feed(&vp->utf8, b, &cp);
        if (rc == 1) {
          vt_put_char(p, cp);
          continue;
        }
        if (rc == 0) continue;
        // rc < 0：非法续字节，先输出替换符再按新字节继续处理
        vt_put_char(p, 0xFFFDu);
      }
      if (b < 0x20) {
        osc_mask |= vt_exec_c0(p, b);
      } else if (b == 0x7F) {
        // DEL 忽略
      } else if (b < 0x80) {
        vt_put_char(p, (uint32_t)b);
      } else {
        uint32_t cp = 0;
        if (vt_utf8_feed(&vp->utf8, b, &cp) == 1) {
          vt_put_char(p, cp);
        }
      }
      continue;
    }

    // ESC / CSI 期间夹杂 C0 控制码时直接按标准立即执行
    if (b < 0x20) {
      osc_mask |= vt_exec_c0(p, b);
      continue;
    }

    if (vp->state == VT_PARSE_ESC) {
      if (b == '[') {
        vp->state = VT_PARSE_CSI;
        vp->n_params = 0;
        vp->params[0] = 0;
        vp->sub_mask = 0;
        vp->param_has_digit = false;
        vp->prefix = 0;
        vp->inter = 0;
      } else if (b == ']') {
        vp->state = VT_PARSE_OSC;
        vp->osc_len = 0;
      } else if (b == 'P' || b == 'X' || b == '^' || b == '_') {
        vp->state = VT_PARSE_DCS;
      } else if (b >= 0x20 && b <= 0x2F) {
        vp->inter = (char)b;
        vp->state = VT_PARSE_ESC_INTER;
      } else {
        VtGrid *g = vt_active_grid(p);
        if (b == '7') {
          g->saved_r = g->cur_r;
          g->saved_c = g->cur_c;
          g->saved_fg = p->pen_fg;
          g->saved_bg = p->pen_bg;
          g->saved_flags = p->pen_flags;
        } else if (b == '8') {
          g->cur_r = g->saved_r < g->n_rows ? g->saved_r : g->n_rows - 1;
          g->cur_c = g->saved_c < g->n_cols ? g->saved_c : g->n_cols - 1;
          g->pending_wrap = false;
          p->pen_fg = g->saved_fg;
          p->pen_bg = g->saved_bg;
          p->pen_flags = g->saved_flags;
        } else if (b == 'D') {
          vt_linefeed(p);
        } else if (b == 'M') {
          vt_reverse_index(p);
        } else if (b == 'E') {
          g->cur_c = 0;
          vt_linefeed(p);
        } else if (b == 'c') {
          // RIS 全重置
          vt_leave_alt(p);
          for (int r = 0; r < p->primary.n_rows; r++) {
            vt_line_clear_range(&p->primary.rows[r], 0, p->primary.n_cols, 0, 0);
            p->primary.rows[r].wrapped = false;
          }
          p->primary.cur_r = 0;
          p->primary.cur_c = 0;
          p->primary.scroll_top = 0;
          p->primary.scroll_bot = p->primary.n_rows - 1;
          p->primary.pending_wrap = false;
          p->pen_fg = p->pen_bg = 0;
          p->pen_flags = 0;
          p->app_cursor = false;
          p->bracketed_paste = false;
          p->cursor_visible = true;
          p->auto_wrap = true;
          p->mouse_mode = p->cursor_style = 0;
          p->mouse_sgr = p->focus_events = p->sync_output = false;
        }
        vp->state = VT_PARSE_GROUND;
      }
      continue;
    }

    if (vp->state == VT_PARSE_ESC_INTER) {
      if (b >= 0x30 && b <= 0x7E) vp->state = VT_PARSE_GROUND;
      continue;
    }

    if (vp->state == VT_PARSE_CSI) {
      if (b >= '0' && b <= '9') {
        if (vp->n_params == 0) {
          vp->n_params = 1;
          vp->params[0] = 0;
        }
        int idx = vp->n_params - 1;
        if (idx < 16) {
          int cur = vp->params[idx];
          if (cur < 9999) vp->params[idx] = cur * 10 + (b - '0');
        }
        vp->param_has_digit = true;
      } else if (b == ';' || b == ':') {
        if (vp->n_params == 0) {
          vp->params[0] = 0;
          vp->n_params = 1;
        }
        if (vp->n_params < 16) {
          if (b == ':') vp->sub_mask |= (uint16_t)(1u << vp->n_params);
          vp->params[vp->n_params++] = 0;
        }
        vp->param_has_digit = false;
      } else if (b >= '<' && b <= '?') {
        if (!vp->prefix && vp->n_params == 0 && !vp->param_has_digit) vp->prefix = (char)b;
      } else if (b >= 0x20 && b <= 0x2F) {
        vp->inter = (char)b;
      } else if (b >= 0x40 && b <= 0x7E) {
        vt_dispatch_csi(p, (char)b, reply_fn);
        vp->state = VT_PARSE_GROUND;
      }
      continue;
    }
  }

  p->seq++;
  return osc_mask;
}

// ---------- 跨平台命名按键 → VT100/xterm 按键序列编码 ----------
static size_t vt_encode_named_key(const char *key, bool app_cursor, char out[32]) {
  if (!key || !key[0]) return 0;
  // 支持 Ctrl+X / C-x 写法
  if ((!strncmp(key, "Ctrl+", 5) || !strncmp(key, "ctrl+", 5)) && key[5] && !key[6]) {
    char ch = vt_ascii_lower(key[5]);
    if (ch >= 'a' && ch <= 'z') {
      out[0] = (char)(ch - 'a' + 1);
      return 1;
    }
    if (ch == '[' || ch == ' ') {
      out[0] = ch == '[' ? '\x1b' : '\x00';
      return 1;
    }
  }
  if (!strcmp(key, "Enter") || !strcmp(key, "Return")) { out[0] = '\r'; return 1; }
  if (!strcmp(key, "Escape") || !strcmp(key, "Esc")) { out[0] = '\x1b'; return 1; }
  if (!strcmp(key, "Tab")) { out[0] = '\t'; return 1; }
  if (!strcmp(key, "Shift+Tab") || !strcmp(key, "BackTab")) { memcpy(out, "\x1b[Z", 3); return 3; }
  if (!strcmp(key, "Backspace")) { out[0] = '\x7f'; return 1; }
  if (!strcmp(key, "Space")) { out[0] = ' '; return 1; }
  if (!strcmp(key, "Up") || !strcmp(key, "ArrowUp")) {
    memcpy(out, app_cursor ? "\x1bOA" : "\x1b[A", 3); return 3;
  }
  if (!strcmp(key, "Down") || !strcmp(key, "ArrowDown")) {
    memcpy(out, app_cursor ? "\x1bOB" : "\x1b[B", 3); return 3;
  }
  if (!strcmp(key, "Right") || !strcmp(key, "ArrowRight")) {
    memcpy(out, app_cursor ? "\x1bOC" : "\x1b[C", 3); return 3;
  }
  if (!strcmp(key, "Left") || !strcmp(key, "ArrowLeft")) {
    memcpy(out, app_cursor ? "\x1bOD" : "\x1b[D", 3); return 3;
  }
  if (!strcmp(key, "Home")) {
    memcpy(out, app_cursor ? "\x1bOH" : "\x1b[H", 3); return 3;
  }
  if (!strcmp(key, "End")) {
    memcpy(out, app_cursor ? "\x1bOF" : "\x1b[F", 3); return 3;
  }
  if (!strcmp(key, "Delete")) { memcpy(out, "\x1b[3~", 4); return 4; }
  if (!strcmp(key, "Insert")) { memcpy(out, "\x1b[2~", 4); return 4; }
  if (!strcmp(key, "PageUp")) { memcpy(out, "\x1b[5~", 4); return 4; }
  if (!strcmp(key, "PageDown")) { memcpy(out, "\x1b[6~", 4); return 4; }
  if (!strcmp(key, "F1")) { memcpy(out, "\x1bOP", 3); return 3; }
  if (!strcmp(key, "F2")) { memcpy(out, "\x1bOQ", 3); return 3; }
  if (!strcmp(key, "F3")) { memcpy(out, "\x1bOR", 3); return 3; }
  if (!strcmp(key, "F4")) { memcpy(out, "\x1bOS", 3); return 3; }
  if (!strcmp(key, "F5")) { memcpy(out, "\x1b[15~", 5); return 5; }
  if (!strcmp(key, "F6")) { memcpy(out, "\x1b[17~", 5); return 5; }
  if (!strcmp(key, "F7")) { memcpy(out, "\x1b[18~", 5); return 5; }
  if (!strcmp(key, "F8")) { memcpy(out, "\x1b[19~", 5); return 5; }
  if (!strcmp(key, "F9")) { memcpy(out, "\x1b[20~", 5); return 5; }
  if (!strcmp(key, "F10")) { memcpy(out, "\x1b[21~", 5); return 5; }
  if (!strcmp(key, "F11")) { memcpy(out, "\x1b[23~", 5); return 5; }
  if (!strcmp(key, "F12")) { memcpy(out, "\x1b[24~", 5); return 5; }

  // 单字符直通
  size_t kl = strlen(key);
  if (kl <= 4) {
    memcpy(out, key, kl);
    return kl;
  }
  return 0;
}
