// @kuaw-ext/markdown：基于 md4c v0.5.3（MIT，纯 C99，~50 KB）的高速 CommonMark + GFM + LaTeX 公式解析扩展。
// - 支持 GFM 表格、任务清单（- [x]）、删除线、自动链接、Wiki 链接与 $...$ / $$...$$ 公式分段；
// - 默认净化危险原样 HTML（<script> / <iframe> / javascript:），可直接送入 @kuaw-ext/htmlview 渲染。
#include "../ext_num.h"
#include "md4c.h"
#include "md4c-html.h"
#include <ctype.h>

#define KUAW_MD_FLAGS (MD_DIALECT_GITHUB | MD_FLAG_LATEXMATHSPANS | MD_FLAG_WIKILINKS | MD_FLAG_UNDERLINE)

static void md_html_out_cb(const MD_CHAR *text, MD_SIZE size, void *userdata) {
  ext_str_add_n((ExtStr *)userdata, text, (size_t)size);
}

static bool md_ci_prefix(const char *s, size_t rem, const char *kw) {
  size_t klen = strlen(kw);
  if (rem < klen) return false;
  for (size_t i = 0; i < klen; i++) {
    if (tolower((uint8_t)s[i]) != tolower((uint8_t)kw[i])) return false;
  }
  return true;
}

static bool md_ci_eq(const char *s, size_t n, const char *kw) {
  return strlen(kw) == n && md_ci_prefix(s, n, kw);
}

static inline bool md_is_attr_name_ch(char c) {
  uint8_t u = (uint8_t)c;
  return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') ||
         c == '-' || c == '_' || c == ':' || c == '.';
}

static bool md_is_dangerous_tag(const char *s, size_t rem) {
  if (rem < 2 || s[0] != '<') return false;
  size_t off = (s[1] == '/') ? 2u : 1u;
  if (off >= rem) return false;
  static const char *const kBadTags[] = {
    "script", "iframe", "object", "embed", "applet", "meta",
    "base", "form", "link", "svg", "math", "style"
  };
  for (size_t t = 0; t < sizeof(kBadTags) / sizeof(kBadTags[0]); t++) {
    size_t klen = strlen(kBadTags[t]);
    if (md_ci_prefix(s + off, rem - off, kBadTags[t])) {
      if (off + klen == rem || !md_is_attr_name_ch(s[off + klen])) return true;
    }
  }
  return false;
}

static bool md_is_dangerous_uri(const char *v, size_t vlen) {
  char norm[28];
  size_t nlen = 0;
  size_t i = 0;
  while (i < vlen && nlen + 1 < sizeof norm) {
    uint32_t cp = (uint8_t)v[i];
    if (cp == '&' && i + 2 < vlen && v[i + 1] == '#') {
      size_t j = i + 2;
      uint32_t ent = 0;
      bool ok = false;
      if (j < vlen && (v[j] == 'x' || v[j] == 'X')) {
        j++;
        while (j < vlen) {
          int d = ext_hex_nibble(v[j]);
          if (d < 0) break;
          if (ent < 0x110000u) ent = (ent << 4) | (uint32_t)d;
          ok = true;
          j++;
        }
      } else {
        while (j < vlen && v[j] >= '0' && v[j] <= '9') {
          if (ent < 0x110000u) ent = ent * 10u + (uint32_t)(v[j] - '0');
          ok = true;
          j++;
        }
      }
      if (ok) {
        if (j < vlen && v[j] == ';') j++;
        cp = ent;
        i = j;
      } else {
        i++;
      }
    } else if (cp == '&' && md_ci_prefix(v + i, vlen - i, "&colon;")) {
      cp = ':';
      i += 7;
    } else if (cp == '&' && md_ci_prefix(v + i, vlen - i, "&tab;")) {
      i += 5;
      continue;
    } else if (cp == '&' && md_ci_prefix(v + i, vlen - i, "&newline;")) {
      i += 9;
      continue;
    } else if (cp == '%' && i + 2 < vlen) {
      int hi = ext_hex_nibble(v[i + 1]), lo = ext_hex_nibble(v[i + 2]);
      if (hi >= 0 && lo >= 0) {
        cp = (uint32_t)((hi << 4) | lo);
        i += 3;
      } else {
        i++;
      }
    } else {
      i++;
    }
    if (cp <= 0x20u || cp == 0x7fu) continue;
    norm[nlen++] = (cp < 0x80u) ? (char)tolower((int)cp) : '?';
  }
  norm[nlen] = 0;
  return strncmp(norm, "javascript:", 11) == 0 ||
         strncmp(norm, "vbscript:", 9) == 0 ||
         strncmp(norm, "data:text/", 10) == 0 ||
         strncmp(norm, "data:image/svg", 14) == 0;
}

/** 安全净化：转义危险 HTML 标签族、剥离内联 on*= 事件与 srcdoc，并解码实体/百分号拦截危险 URI 协议 */
static void md_sanitize_html(const char *in, size_t n, ExtStr *out) {
  size_t i = 0;
  while (i < n) {
    if (in[i] == '<') {
      if (md_is_dangerous_tag(in + i, n - i)) {
        ext_str_add_n(out, "&lt;", 4);
        i++;
        continue;
      }
      if (i + 1 < n && isalpha((uint8_t)in[i + 1])) {
        ext_str_add_ch(out, in[i++]);
        while (i < n && md_is_attr_name_ch(in[i])) ext_str_add_ch(out, in[i++]);
        while (i < n && in[i] != '>') {
          if (ext_is_space(in[i]) || in[i] == '/') {
            ext_str_add_ch(out, in[i++]);
            continue;
          }
          if (in[i] == '<') {
            ext_str_add_n(out, "&lt;", 4);
            i++;
            continue;
          }
          size_t an_start = i;
          while (i < n && md_is_attr_name_ch(in[i])) i++;
          size_t an_len = i - an_start;
          if (an_len == 0) {
            ext_str_add_ch(out, in[i++]);
            continue;
          }
          const char *an = in + an_start;
          bool block_attr =
            (an_len >= 2 && tolower((uint8_t)an[0]) == 'o' && tolower((uint8_t)an[1]) == 'n') ||
            md_ci_eq(an, an_len, "srcdoc");
          bool uri_attr =
            md_ci_eq(an, an_len, "href") || md_ci_eq(an, an_len, "src") ||
            md_ci_eq(an, an_len, "xlink:href") || md_ci_eq(an, an_len, "action") ||
            md_ci_eq(an, an_len, "formaction") || md_ci_eq(an, an_len, "poster") ||
            md_ci_eq(an, an_len, "data");
          if (block_attr) ext_str_add(out, "data-blocked-");
          ext_str_add_n(out, an, an_len);
          size_t ws_start = i;
          while (i < n && ext_is_space(in[i])) i++;
          if (i < n && in[i] == '=') {
            ext_str_add_n(out, in + ws_start, i - ws_start);
            ext_str_add_ch(out, in[i++]);
            while (i < n && ext_is_space(in[i])) ext_str_add_ch(out, in[i++]);
            if (i < n && (in[i] == '"' || in[i] == '\'')) {
              char q = in[i++];
              size_t vs = i;
              while (i < n && in[i] != q) i++;
              size_t ve = i;
              if (i < n && in[i] == q) i++;
              ext_str_add_ch(out, q);
              if (block_attr) ext_str_add(out, "blocked");
              else if (uri_attr && md_is_dangerous_uri(in + vs, ve - vs)) ext_str_add(out, "blocked:");
              else ext_str_add_n(out, in + vs, ve - vs);
              ext_str_add_ch(out, q);
            } else {
              size_t vs = i;
              while (i < n && !ext_is_space(in[i]) && in[i] != '>') i++;
              size_t ve = i;
              if (block_attr) ext_str_add(out, "blocked");
              else if (uri_attr && md_is_dangerous_uri(in + vs, ve - vs)) ext_str_add(out, "blocked:");
              else ext_str_add_n(out, in + vs, ve - vs);
            }
          } else {
            ext_str_add_n(out, in + ws_start, i - ws_start);
          }
        }
        if (i < n && in[i] == '>') ext_str_add_ch(out, in[i++]);
        continue;
      }
    }
    if ((in[i] == 'j' || in[i] == 'J') && md_ci_prefix(in + i, n - i, "javascript:")) {
      ext_str_add(out, "blocked:");
      i += 11;
      continue;
    }
    if ((in[i] == 'v' || in[i] == 'V') && md_ci_prefix(in + i, n - i, "vbscript:")) {
      ext_str_add(out, "blocked:");
      i += 9;
      continue;
    }
    ext_str_add_ch(out, in[i++]);
  }
}

typedef struct {
  ExtStr headings;
  ExtStr codes;
  int cur_heading_level;
  ExtStr cur_heading_text;
  bool in_code_block;
  char cur_code_lang[64];
  size_t cur_code_bytes;
  uint32_t heading_count;
  uint32_t code_count;
  uint32_t task_total;
  uint32_t task_checked;
  uint32_t link_count;
  uint32_t table_count;
  uint32_t math_inline_count;
  uint32_t math_display_count;
} MdOutlineCtx;

static void md_make_slug(const char *s, size_t n, ExtStr *slug) {
  bool prev_dash = true;
  for (size_t i = 0; i < n; i++) {
    uint8_t c = (uint8_t)s[i];
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c >= 0x80) {
      ext_str_add_ch(slug, (char)c);
      prev_dash = false;
    } else if (c >= 'A' && c <= 'Z') {
      ext_str_add_ch(slug, (char)(c + 32));
      prev_dash = false;
    } else if (!prev_dash) {
      ext_str_add_ch(slug, '-');
      prev_dash = true;
    }
  }
  while (slug->len > 0 && slug->b[slug->len - 1] == '-') {
    slug->b[--slug->len] = 0;
  }
}

static int md_enter_block(MD_BLOCKTYPE type, void *detail, void *userdata) {
  MdOutlineCtx *ctx = (MdOutlineCtx *)userdata;
  if (type == MD_BLOCK_H) {
    MD_BLOCK_H_DETAIL *d = (MD_BLOCK_H_DETAIL *)detail;
    ctx->cur_heading_level = (int)d->level;
    ctx->cur_heading_text.len = 0;
    if (ctx->cur_heading_text.b) ctx->cur_heading_text.b[0] = 0;
  } else if (type == MD_BLOCK_CODE) {
    MD_BLOCK_CODE_DETAIL *d = (MD_BLOCK_CODE_DETAIL *)detail;
    ctx->in_code_block = true;
    ctx->cur_code_bytes = 0;
    size_t ll = d && d->lang.text ? (size_t)d->lang.size : 0;
    if (ll >= sizeof ctx->cur_code_lang) ll = sizeof ctx->cur_code_lang - 1;
    if (ll) memcpy(ctx->cur_code_lang, d->lang.text, ll);
    ctx->cur_code_lang[ll] = 0;
  } else if (type == MD_BLOCK_LI) {
    MD_BLOCK_LI_DETAIL *d = (MD_BLOCK_LI_DETAIL *)detail;
    if (d && d->is_task) {
      ctx->task_total++;
      if (d->task_mark == 'x' || d->task_mark == 'X') ctx->task_checked++;
    }
  } else if (type == MD_BLOCK_TABLE) {
    ctx->table_count++;
  }
  return 0;
}

static int md_leave_block(MD_BLOCKTYPE type, void *detail, void *userdata) {
  (void)detail;
  MdOutlineCtx *ctx = (MdOutlineCtx *)userdata;
  if (type == MD_BLOCK_H && ctx->cur_heading_level > 0) {
    const char *txt = ctx->cur_heading_text.b ? ctx->cur_heading_text.b : "";
    size_t tlen = ctx->cur_heading_text.len;
    ExtStr slug = {0};
    md_make_slug(txt, tlen, &slug);
    if (ctx->heading_count++) ext_str_add_ch(&ctx->headings, ',');
    ext_str_add(&ctx->headings, "{\"level\":");
    ext_str_add_i64(&ctx->headings, ctx->cur_heading_level);
    ext_str_add(&ctx->headings, ",\"text\":");
    ext_str_add_json_str_n(&ctx->headings, txt, tlen);
    ext_str_add(&ctx->headings, ",\"slug\":");
    ext_str_add_json_str_n(&ctx->headings, slug.b ? slug.b : "", slug.len);
    ext_str_add_ch(&ctx->headings, '}');
    ext_str_free(&slug);
    ctx->cur_heading_level = 0;
  } else if (type == MD_BLOCK_CODE && ctx->in_code_block) {
    if (ctx->code_count++) ext_str_add_ch(&ctx->codes, ',');
    ext_str_add(&ctx->codes, "{\"lang\":");
    ext_str_add_json_str(&ctx->codes, ctx->cur_code_lang);
    ext_str_add(&ctx->codes, ",\"bytes\":");
    ext_str_add_i64(&ctx->codes, (int64_t)ctx->cur_code_bytes);
    ext_str_add_ch(&ctx->codes, '}');
    ctx->in_code_block = false;
  }
  return 0;
}

static int md_enter_span(MD_SPANTYPE type, void *detail, void *userdata) {
  (void)detail;
  MdOutlineCtx *ctx = (MdOutlineCtx *)userdata;
  if (type == MD_SPAN_A || type == MD_SPAN_WIKILINK) ctx->link_count++;
  else if (type == MD_SPAN_LATEXMATH) ctx->math_inline_count++;
  else if (type == MD_SPAN_LATEXMATH_DISPLAY) ctx->math_display_count++;
  return 0;
}

static int md_leave_span(MD_SPANTYPE type, void *detail, void *userdata) {
  (void)type; (void)detail; (void)userdata;
  return 0;
}

static int md_text_cb(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size, void *userdata) {
  (void)type;
  MdOutlineCtx *ctx = (MdOutlineCtx *)userdata;
  if (ctx->cur_heading_level > 0 && text && size) {
    ext_str_add_n(&ctx->cur_heading_text, text, (size_t)size);
  }
  if (ctx->in_code_block) {
    ctx->cur_code_bytes += (size_t)size;
  }
  return 0;
}

static void md_method_version(KuawExtCall *call, KuawExtResult *res) {
  kuaw_ext_ok_cstr(res, call->host, "{\"engine\":\"md4c\",\"version\":\"0.5.3\"}");
}

static void md_method_to_html(KuawExtCall *call, KuawExtResult *res) {
  const char *src = call->input && call->input_len ? (const char *)call->input : call->text;
  size_t len = call->input && call->input_len ? call->input_len : call->text_len;
  bool sanitize = true;
  if (call->input && call->input_len && call->text_len > 0) {
    sanitize = ext_json_bool(call->text, "sanitize", true);
  }
  ExtStr raw = {0};
  int rc = md_html(src ? src : "", (MD_SIZE)len, md_html_out_cb, &raw, KUAW_MD_FLAGS, MD_HTML_FLAG_SKIP_UTF8_BOM);
  if (rc != 0) {
    ext_str_free(&raw);
    kuaw_ext_err(res, call->host, "md4c 解析 Markdown 失败");
    return;
  }
  if (!sanitize) {
    kuaw_ext_ok_text(res, call->host, raw.b ? raw.b : "", raw.len);
    ext_str_free(&raw);
    return;
  }
  ExtStr clean = {0};
  md_sanitize_html(raw.b ? raw.b : "", raw.len, &clean);
  ext_str_free(&raw);
  kuaw_ext_ok_text(res, call->host, clean.b ? clean.b : "", clean.len);
  ext_str_free(&clean);
}

static void md_method_outline(KuawExtCall *call, KuawExtResult *res) {
  const char *src = call->input && call->input_len ? (const char *)call->input : call->text;
  size_t len = call->input && call->input_len ? call->input_len : call->text_len;
  MdOutlineCtx ctx;
  memset(&ctx, 0, sizeof ctx);
  MD_PARSER parser = {
    0,
    KUAW_MD_FLAGS,
    md_enter_block,
    md_leave_block,
    md_enter_span,
    md_leave_span,
    md_text_cb,
    NULL,
    NULL
  };
  int rc = md_parse(src ? src : "", (MD_SIZE)len, &parser, &ctx);
  if (rc != 0) {
    ext_str_free(&ctx.headings);
    ext_str_free(&ctx.codes);
    ext_str_free(&ctx.cur_heading_text);
    kuaw_ext_err(res, call->host, "md4c 提取文档结构失败");
    return;
  }
  ExtStr out = {0};
  ext_str_add(&out, "{\"headings\":[");
  if (ctx.headings.b) ext_str_add_n(&out, ctx.headings.b, ctx.headings.len);
  ext_str_add(&out, "],\"codeBlocks\":[");
  if (ctx.codes.b) ext_str_add_n(&out, ctx.codes.b, ctx.codes.len);
  ext_str_add(&out, "],\"tasks\":{\"total\":");
  ext_str_add_i64(&out, ctx.task_total);
  ext_str_add(&out, ",\"checked\":");
  ext_str_add_i64(&out, ctx.task_checked);
  ext_str_add(&out, "},\"tables\":");
  ext_str_add_i64(&out, ctx.table_count);
  ext_str_add(&out, ",\"links\":");
  ext_str_add_i64(&out, ctx.link_count);
  ext_str_add(&out, ",\"mathInline\":");
  ext_str_add_i64(&out, ctx.math_inline_count);
  ext_str_add(&out, ",\"mathDisplay\":");
  ext_str_add_i64(&out, ctx.math_display_count);
  ext_str_add_ch(&out, '}');
  ext_str_free(&ctx.headings);
  ext_str_free(&ctx.codes);
  ext_str_free(&ctx.cur_heading_text);
  kuaw_ext_ok_text(res, call->host, out.b ? out.b : "{}", out.len);
  ext_str_free(&out);
}

static const KuawExtMethod MD_METHODS[] = {
  {"version", md_method_version, KUAW_EXT_SYNC},
  {"toHtml", md_method_to_html, KUAW_EXT_ASYNC},
  {"toHtmlSync", md_method_to_html, KUAW_EXT_SYNC},
  {"outline", md_method_outline, KUAW_EXT_ASYNC},
};

static const KuawExtensionV1 MD_EXT = {
  KUAW_EXT_ABI_V1,
  "markdown",
  "0.5.3",
  NULL,
  NULL,
  MD_METHODS,
  sizeof(MD_METHODS) / sizeof(MD_METHODS[0]),
};

KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_entry(void) { return &MD_EXT; }
