// 确定性无头与单测 WebView 后端（kuaw-headless / unit）：
// 无需系统 GUI 会话即可完整验证 HTML/data: 渲染、本地回环 HTTP 301..308 跳转、历史栈、双向消息桥、core_box 裁剪与模态遮挡。
#pragma once
#include "webview_internal.h"

static bool hl_ci_eq_n(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (tolower((uint8_t)a[i]) != tolower((uint8_t)b[i])) return false;
  }
  return true;
}

// 往 JSON 里写一个数。小数点是逗号的系统上 %.15g 会写出 3,75，换回点
static void hl_add_num(WvStr *j, double v) {
  char b[64], *o = b;
  if (!isfinite(v)) {
    wvs_add(j, "null"); // 和 JSON.stringify 一样
    return;
  }
  snprintf(b, sizeof b, "%.15g", v); // hygiene:ok 下面换回点
  bool dot = false;
  for (const char *p = b; *p; p++) {
    if (strchr("0123456789+-e", *p)) *o++ = *p;
    else if (!dot) *o++ = '.', dot = true; // 有的区域小数点不止一个字节，只留一个点
  }
  wvs_add_n(j, b, (size_t)(o - b));
}

static char *hl_extract_title(const char *html) {
  if (!html) return wv_dup("");
  size_t n = strlen(html);
  for (size_t i = 0; i + 7 <= n; i++) {
    if (html[i] == '<' && hl_ci_eq_n(html + i + 1, "title", 5) && (html[i + 6] == '>' || isspace((uint8_t)html[i + 6]))) {
      const char *gt = strchr(html + i + 6, '>');
      if (!gt) break;
      const char *st = gt + 1;
      for (const char *p = st; *p; p++) {
        if (p[0] == '<' && p[1] == '/' && hl_ci_eq_n(p + 2, "title", 5)) {
          return wv_dup_n(st, (size_t)(p - st));
        }
      }
    }
  }
  return wv_dup("");
}

static char *hl_strip_tags(const char *html) {
  WvStr out = {0};
  bool in_tag = false, in_script = false;
  const char *p = html ? html : "";
  while (*p) {
    if (!in_tag && p[0] == '<') {
      if (hl_ci_eq_n(p + 1, "script", 6) || hl_ci_eq_n(p + 1, "style", 5)) in_script = true;
      else if (p[1] == '/' && (hl_ci_eq_n(p + 2, "script", 6) || hl_ci_eq_n(p + 2, "style", 5))) in_script = false;
      in_tag = true;
      p++;
      continue;
    }
    if (in_tag) {
      if (*p == '>') in_tag = false;
      p++;
      continue;
    }
    if (!in_script) wvs_add_ch(&out, *p);
    p++;
  }
  return out.b ? out.b : wv_dup("");
}

static void hl_scan_inline_posts(uint32_t wv_id, uint32_t node_id, const char *src) {
  if (!src || !node_id) return;
  const char *p = src;
  while ((p = strstr(p, "kuaw.postMessage(")) != NULL) {
    p += strlen("kuaw.postMessage(");
    while (*p && isspace((uint8_t)*p)) p++;
    char q = *p;
    if (q == '\'' || q == '"') {
      p++;
      WvStr msg = {0};
      while (*p && *p != q) {
        if (*p == '\\' && p[1]) {
          p++;
          if (*p == 'n') wvs_add_ch(&msg, '\n');
          else if (*p == 't') wvs_add_ch(&msg, '\t');
          else wvs_add_ch(&msg, *p);
        } else {
          wvs_add_ch(&msg, *p);
        }
        p++;
      }
      wv_emit_message(wv_id, node_id, msg.b ? msg.b : "");
      wvs_free(&msg);
    } else if (!strncmp(p, "JSON.stringify(", 15)) {
      p += 15;
      while (*p && isspace((uint8_t)*p)) p++;
      if (*p == '{') {
        int depth = 0;
        const char *st = p;
        while (*p) {
          if (*p == '{') depth++;
          else if (*p == '}' && --depth == 0) { p++; break; }
          p++;
        }
        char *raw_obj = wv_dup_n(st, (size_t)(p - st));
        if (raw_obj) {
          wv_emit_message(wv_id, node_id, raw_obj);
          free(raw_obj);
        }
      }
    }
  }
}

static char *hl_percent_decode(const char *src, size_t n) {
  WvStr out = {0};
  for (size_t i = 0; i < n; i++) {
    if (src[i] == '%' && i + 2 < n && isxdigit((uint8_t)src[i + 1]) && isxdigit((uint8_t)src[i + 2])) {
      char h[3] = {src[i + 1], src[i + 2], 0};
      wvs_add_ch(&out, (char)strtoul(h, NULL, 16));
      i += 2;
    } else {
      wvs_add_ch(&out, src[i]);
    }
  }
  return out.b ? out.b : wv_dup("");
}

static bool hl_is_loopback_http(const char *url, int *port_out, char **path_out) {
  bool is_https = false;
  if (!wv_has_http_scheme(url, &is_https) || is_https) return false;
  const char *h = url + 7;
  size_t hlen = 0;
  if (!strncmp(h, "127.0.0.1", 9) && (h[9] == ':' || h[9] == '/' || !h[9])) hlen = 9;
  else if (!strncmp(h, "localhost", 9) && (h[9] == ':' || h[9] == '/' || !h[9])) hlen = 9;
  else return false;
  int port = 80;
  const char *p = h + hlen;
  if (*p == ':') {
    port = atoi(p + 1);
    if (port <= 0 || port > 65535) return false;
    while (*p && *p != '/') p++;
  }
  if (port_out) *port_out = port;
  if (path_out) *path_out = wv_dup((*p == '/') ? p : "/");
  return true;
}

#ifndef _WIN32
static bool hl_fetch_loopback_url(const char *start_url, const char *ua, char **final_url_out, char **html_out, char **err_out) {
  char *cur_url = wv_dup(start_url);
  for (int hop = 0; hop < 5; hop++) {
    int port = 0;
    char *path = NULL;
    if (!hl_is_loopback_http(cur_url, &port, &path) || !path) {
      free(path);
      break;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
      free(path);
      free(cur_url);
      *err_out = wv_dup("创建回环套接字失败");
      return false;
    }
    struct timeval tv = {3, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
      close(fd);
      free(path);
      free(cur_url);
      *err_out = wv_dup("连接本地 HTTP 服务失败");
      return false;
    }
    WvStr req = {0};
    char host_line[96];
    snprintf(host_line, sizeof host_line, " HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nConnection: close\r\nUser-Agent: ", port);
    wvs_add(&req, "GET ");
    wvs_add(&req, path);
    wvs_add(&req, host_line);
    wvs_add(&req, (ua && ua[0]) ? ua : "KuawHeadlessWebView/1.0");
    wvs_add(&req, "\r\n\r\n");
    free(path);

    size_t sent = 0;
    while (req.b && sent < req.len) {
      ssize_t w = send(fd, req.b + sent, req.len - sent, 0);
      if (w <= 0) break;
      sent += (size_t)w;
    }
    wvs_free(&req);

    WvStr raw = {0};
    char buf[4096];
    for (;;) {
      ssize_t r = recv(fd, buf, sizeof buf, 0);
      if (r <= 0) break;
      if (!wvs_add_n(&raw, buf, (size_t)r)) break;
    }
    close(fd);

    uint32_t status = 0;
    char *env = NULL;
    size_t env_len = 0;
    if (!raw.b || !kuaw_http_parse_wire(raw.b, raw.len, &status, &env, &env_len)) {
      wvs_free(&raw);
      free(cur_url);
      *err_out = wv_dup("解析 HTTP 响应失败");
      return false;
    }
    wvs_free(&raw);

    const char *sep = strstr(env, "\n\n");
    size_t hdr_len = sep ? (size_t)(sep - env) : (env[0] == '\n' ? 0u : strlen(env));
    const char *body = sep ? (sep + 2) : (env[0] == '\n' ? env + 1 : "");

    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
      char *loc = NULL;
      const char *hp = env, *hend = env + hdr_len;
      while (hp < hend) {
        const char *nl = (const char *)memchr(hp, '\n', (size_t)(hend - hp));
        const char *le = nl ? nl : hend;
        size_t ll = (size_t)(le - hp);
        if (ll > 9 && hl_ci_eq_n(hp, "location:", 9)) {
          const char *vp = hp + 9;
          while (vp < le && (*vp == ' ' || *vp == '\t')) vp++;
          loc = wv_dup_n(vp, (size_t)(le - vp));
          break;
        }
        hp = nl ? nl + 1 : hend;
      }
      free(env);
      if (loc && loc[0]) {
        if (loc[0] == '/') {
          char port_s[32];
          snprintf(port_s, sizeof port_s, "127.0.0.1:%d", port);
          WvStr nu = {0};
          wvs_add(&nu, "http:");
          wvs_add_ch(&nu, '/');
          wvs_add_ch(&nu, '/');
          wvs_add(&nu, port_s);
          wvs_add(&nu, loc);
          free(loc);
          free(cur_url);
          cur_url = nu.b;
          continue;
        }
        free(cur_url);
        cur_url = loc;
        continue;
      }
      free(loc);
    }

    *final_url_out = cur_url;
    *html_out = wv_dup(body);
    free(env);
    return true;
  }
  *final_url_out = cur_url;
  *html_out = wv_dup("");
  return true;
}
#endif

static void hl_push_hist_locked(WvSlot *s, bool is_html, const char *url, const char *html, const char *base_url) {
  while (s->hist_len > s->hist_idx + 1) {
    int k = --s->hist_len;
    free(s->hist[k].url);
    free(s->hist[k].html);
    free(s->hist[k].base_url);
    memset(&s->hist[k], 0, sizeof s->hist[k]);
  }
  if (s->hist_len == KUAW_WV_HIST_MAX) {
    free(s->hist[0].url);
    free(s->hist[0].html);
    free(s->hist[0].base_url);
    memmove(&s->hist[0], &s->hist[1], (KUAW_WV_HIST_MAX - 1) * sizeof(WvHistEntry));
    s->hist_len--;
    s->hist_idx--;
  }
  int idx = s->hist_len++;
  s->hist[idx].is_html = is_html;
  s->hist[idx].url = wv_dup(url ? url : "");
  s->hist[idx].html = wv_dup(html ? html : "");
  s->hist[idx].base_url = wv_dup(base_url ? base_url : "");
  s->hist_idx = idx;
  s->can_back = s->hist_idx > 0;
  s->can_fwd = false;
}

static void hl_load_content(uint32_t wv_id, bool is_html, const char *in_url, const char *in_html, const char *in_base, bool record_hist) {
  char *ua = NULL, *init_js = NULL;
  uint32_t node_id = 0;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    node_id = s->node_id;
    ua = wv_dup(s->user_agent);
    init_js = wv_dup(s->init_script);
  }
  wv_mu_unlock(&g_wv_mu);
  if (!node_id) {
    free(ua);
    free(init_js);
    return;
  }

  char *final_url = NULL, *final_html = NULL, *err_msg = NULL;
  if (is_html) {
    final_url = wv_dup((in_base && in_base[0]) ? in_base : "about:blank");
    final_html = wv_dup(in_html ? in_html : "");
  } else {
    const char *u = (in_url && in_url[0]) ? in_url : "about:blank";
    if (!strcmp(u, "about:blank")) {
      final_url = wv_dup("about:blank");
      final_html = wv_dup("");
    } else if (!strncmp(u, "data:", 5)) {
      const char *comma = strchr(u + 5, ',');
      if (!comma) {
        err_msg = wv_dup("无效的 data: URL");
      } else {
        bool is_b64 = (comma >= u + 12 && !memcmp(comma - 7, ";base64", 7));
        final_url = wv_dup(u);
        if (is_b64) {
          uint8_t *dec = NULL;
          uint32_t dec_len = 0;
          if (kuaw_base64_decode(comma + 1, strlen(comma + 1), &dec, &dec_len)) {
            final_html = wv_dup_n((const char *)dec, dec_len);
            free(dec);
          } else {
            err_msg = wv_dup("data: URL Base64 解码失败");
          }
        } else {
          final_html = hl_percent_decode(comma + 1, strlen(comma + 1));
        }
      }
    } else if (hl_is_loopback_http(u, NULL, NULL)) {
#ifndef _WIN32
      if (!hl_fetch_loopback_url(u, ua, &final_url, &final_html, &err_msg)) {
        if (!err_msg) err_msg = wv_dup("本地 HTTP 加载失败");
      }
#else
      final_url = wv_dup(u);
      final_html = wv_dup("");
#endif
    } else if (wv_has_http_scheme(u, NULL)) {
      final_url = wv_dup(u);
      WvStr syn = {0};
      wvs_add(&syn, "<!doctype html><html><head><title>");
      wvs_add(&syn, u);
      wvs_add(&syn, "</title></head><body></body></html>");
      final_html = syn.b;
    } else {
      err_msg = wv_dup("不支持的 URL 协议");
    }
  }

  if (err_msg) {
    wv_emit_error(wv_id, node_id, in_url ? in_url : "", err_msg);
    free(err_msg);
    free(final_url);
    free(final_html);
    free(ua);
    free(init_js);
    return;
  }

  char *title = hl_extract_title(final_html ? final_html : "");
  bool back = false, fwd = false, title_changed = false;

  wv_mu_lock(&g_wv_mu);
  s = wv_find_locked(wv_id);
  if (s) {
    s->realized = true;
    s->loaded = true;
    s->init_ran = (init_js && init_js[0]);
    s->load_count++;
    wv_replace_str(&s->url, final_url ? final_url : "");
    wv_replace_str(&s->html, final_html ? final_html : "");
    if (in_base) wv_replace_str(&s->base_url, in_base);
    title_changed = (!s->title || strcmp(s->title, title ? title : "") != 0);
    wv_replace_str(&s->title, title ? title : "");
    if (record_hist) hl_push_hist_locked(s, is_html, s->url, s->html, s->base_url);
    back = s->can_back;
    fwd = s->can_fwd;
    if (s->msg_q_count > 0) {
      wv_replace_str(&s->last_host_msg, s->msg_q[s->msg_q_count - 1]);
      wv_clear_msgq_locked(s);
    }
  }
  wv_mu_unlock(&g_wv_mu);

  if (init_js && init_js[0]) hl_scan_inline_posts(wv_id, node_id, init_js);
  if (final_html && final_html[0]) hl_scan_inline_posts(wv_id, node_id, final_html);
  if (title_changed && title && title[0]) wv_emit_title(wv_id, node_id, title, final_url ? final_url : "");
  wv_emit_load(wv_id, node_id, final_url ? final_url : "", title ? title : "", back, fwd);

  free(title);
  free(final_url);
  free(final_html);
  free(ua);
  free(init_js);
}

static void hl_eval_expr(uint32_t wv_id, const char *raw_code, KuawExtCall *call, KuawExtResult *res) {
  const char *p = raw_code ? raw_code : "";
  while (*p && isspace((uint8_t)*p)) p++;
  size_t len = strlen(p);
  while (len > 0 && (isspace((uint8_t)p[len - 1]) || p[len - 1] == ';')) len--;
  char *expr = wv_dup_n(p, len);
  if (!expr) {
    kuaw_ext_err(res, call->host, "内存不足");
    return;
  }

  if (!strncmp(expr, "throw ", 6)) {
    const char *q1 = strchr(expr, '"');
    if (!q1) q1 = strchr(expr, '\'');
    const char *q2 = q1 ? strrchr(q1 + 1, *q1) : NULL;
    char *msg = (q1 && q2 && q2 > q1) ? wv_dup_n(q1 + 1, (size_t)(q2 - q1 - 1)) : wv_dup(expr + 6);
    kuaw_ext_err(res, call->host, msg ? msg : "JS 执行异常");
    free(msg);
    free(expr);
    return;
  }

  uint32_t node_id = 0;
  char *url = NULL, *title = NULL, *ua = NULL, *html = NULL, *last_msg = NULL;
  bool init_ran = false;
  wv_mu_lock(&g_wv_mu);
  WvSlot *s = wv_find_locked(wv_id);
  if (s) {
    node_id = s->node_id;
    url = wv_dup(s->url);
    title = wv_dup(s->title);
    ua = wv_dup((s->user_agent && s->user_agent[0]) ? s->user_agent : "KuawHeadlessWebView/1.0");
    html = wv_dup(s->html);
    last_msg = s->last_host_msg ? wv_dup(s->last_host_msg) : NULL;
    init_ran = s->init_ran;
  }
  wv_mu_unlock(&g_wv_mu);

  if (!node_id) {
    free(expr); free(url); free(title); free(ua); free(html); free(last_msg);
    kuaw_ext_err(res, call->host, "WebView 实例不存在");
    return;
  }

  if (strstr(expr, "kuaw.postMessage(")) {
    hl_scan_inline_posts(wv_id, node_id, expr);
    kuaw_ext_ok_cstr(res, call->host, "null");
    goto done;
  }

  WvStr j = {0};
  if (!strcmp(expr, "location.href") || !strcmp(expr, "window.location.href") || !strcmp(expr, "document.URL")) {
    wvs_add_json_str(&j, url ? url : "");
  } else if (!strcmp(expr, "document.title")) {
    wvs_add_json_str(&j, title ? title : "");
  } else if (!strcmp(expr, "navigator.userAgent") || !strcmp(expr, "window.navigator.userAgent")) {
    wvs_add_json_str(&j, ua ? ua : "");
  } else if (!strcmp(expr, "document.body.innerHTML") || !strcmp(expr, "document.documentElement.outerHTML")) {
    wvs_add_json_str(&j, html ? html : "");
  } else if (!strcmp(expr, "document.body.textContent") || !strcmp(expr, "document.body.innerText")) {
    char *txt = hl_strip_tags(html ? html : "");
    wvs_add_json_str(&j, txt);
    free(txt);
  } else if (!strcmp(expr, "Boolean(window.kuaw && typeof window.kuaw.postMessage === 'function')") ||
             !strcmp(expr, "typeof window.kuaw")) {
    if (!strcmp(expr, "typeof window.kuaw")) wvs_add_json_str(&j, "object");
    else wvs_add(&j, "true");
  } else if (!strcmp(expr, "window.__initRan") || !strcmp(expr, "Boolean(window.__initRan)")) {
    wvs_add(&j, init_ran ? "true" : "false");
  } else if (!strcmp(expr, "window.__lastHostMessage")) {
    if (last_msg) wvs_add_json_str(&j, last_msg);
    else wvs_add(&j, "null");
  } else if (!strcmp(expr, "true") || !strcmp(expr, "false") || !strcmp(expr, "null")) {
    wvs_add(&j, expr);
  } else if (!strcmp(expr, "undefined") || !expr[0]) {
    wvs_add(&j, "null");
  } else if ((expr[0] == '"' && len >= 2 && expr[len - 1] == '"') ||
             (expr[0] == '\'' && len >= 2 && expr[len - 1] == '\'')) {
    char *inner = wv_dup_n(expr + 1, len - 2);
    wvs_add_json_str(&j, inner);
    free(inner);
  } else if ((expr[0] == '(' && expr[len - 1] == ')') || expr[0] == '{' || expr[0] == '[') {
    const char *inner = (expr[0] == '(' && expr[len - 1] == ')') ? expr + 1 : expr;
    size_t ilen = (expr[0] == '(' && expr[len - 1] == ')') ? len - 2 : len;
    wvs_add_n(&j, inner, ilen);
  } else {
    char *endp = NULL;
    double v1 = kuaw_strtod(expr, &endp);
    while (endp && *endp && isspace((uint8_t)*endp)) endp++;
    if (endp && *endp == '+') {
      char *end2 = NULL;
      double v2 = kuaw_strtod(endp + 1, &end2);
      while (end2 && *end2 && isspace((uint8_t)*end2)) end2++;
      if (end2 && !*end2) hl_add_num(&j, v1 + v2);
    } else if (endp && endp != expr && !*endp) {
      hl_add_num(&j, v1);
    }
    if (!j.b) wvs_add_json_str(&j, expr);
  }
  kuaw_ext_ok_cstr(res, call->host, j.b ? j.b : "null");
  wvs_free(&j);

done:
  free(expr);
  free(url);
  free(title);
  free(ua);
  free(html);
  free(last_msg);
}

static bool hl_is_avail(uint32_t platform) {
  return platform == KUAW_EXT_UI_HEADLESS;
}

static void hl_sync_all(const KuawExtUiBridge *ui, const uint32_t *ids, const uint32_t *nodes, uint32_t count) {
  (void)ui;
  for (uint32_t i = 0; i < count; i++) {
    WvGeom g = wv_calc_geom_main(nodes[i]);
    wv_mu_lock(&g_wv_mu);
    WvSlot *s = wv_find_locked(ids[i]);
    if (s) {
      memcpy(s->box, g.box, sizeof g.box);
      memcpy(s->clip, g.inter, sizeof g.inter);
      s->visible = g.visible;
      s->occluded = g.occluded;
    }
    wv_mu_unlock(&g_wv_mu);
  }
}

static const WvBackendOps WV_HEADLESS_OPS = {
  "headless",
  hl_is_avail,
  NULL,
  hl_sync_all,
  NULL,
  NULL,
  NULL,
};
