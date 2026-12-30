// 两个模拟浏览器内核共用的“网页”：用 QuickJS 真的执行 <script>，配一套够用的假 DOM。只给 tests/m32.mjs 用。
#pragma once
#include "quickjs.h"
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char DOM_JS[] =
  "(function(g){g.window=g.self=g;var L={};"
  "g.addEventListener=function(t,f){(L[t]=L[t]||[]).push(f)};g.removeEventListener=function(t,f){L[t]=(L[t]||[]).filter(function(x){return x!==f})};"
  "g.dispatchEvent=function(e){(L[e.type]||[]).slice().forEach(function(f){f(e)});return true};"
  "g.Event=function(t){this.type=t};g.MessageEvent=function(t,o){this.type=t;this.data=o&&o.data};"
  "function El(tag){this.tagName=String(tag).toUpperCase();this.children=[];this.style={};this.attrs={};this.className='';this._t=''}"
  "El.prototype={appendChild:function(c){this.children.push(c);c.parentNode=this;return c},setAttribute:function(k,v){this.attrs[k]=String(v)},getAttribute:function(k){return this.attrs[k]},"
  "addEventListener:function(){},get textContent(){return this._t+this.children.map(function(c){return c.textContent}).join('')},set textContent(v){this._t=String(v);this.children=[]},"
  "querySelectorAll:function(c){var o=[];(function w(e){e.children.forEach(function(k){if(('.'+k.className)===c)o.push(k);w(k)})})(this);return o}};"
  "var ids={};var d=g.document={createElement:function(t){return new El(t)},addEventListener:g.addEventListener,readyState:'loading',title:'',"
  "getElementById:function(i){return ids[i]||(ids[i]=d.body.appendChild(new El('div')))}};Object.defineProperty(d,'baseURI',{get:function(){return d.__base||href}});d.documentElement=new El('html');d.body=d.documentElement.appendChild(new El('body'));d.head=new El('head');"
  "var href='about:blank';g.location={get href(){return href},set href(u){__go(String(u))},toString:function(){return href}};g.__setHref=function(u){href=u};"
  "g.localStorage={};g.isSecureContext=true;var B={},bn=0;g.Blob=function(p){this.text_=p.join('')};g.URL={createObjectURL:function(b){B['blob:'+ ++bn]=b.text_;return 'blob:'+bn}};"
  "g.setTimeout=function(f){Promise.resolve().then(f);return 1};g.clearTimeout=function(){};g.fetch=function(u){return __fetch(String(u))?Promise.resolve({ok:true}):Promise.reject(Error('fetch'))};"
  "g.Worker=function(u){var w=this,s={postMessage:function(m){Promise.resolve().then(function(){w.onmessage&&w.onmessage({data:m})})}};new Function('self','postMessage',B[u])(s,s.postMessage);"
  "w.postMessage=function(m){Promise.resolve().then(function(){s.onmessage({data:m})})}};"
  "g.__input=[];"
  "})(globalThis);";

typedef struct Page {
  JSRuntime *rt;
  JSContext *cx;
  void *ud;
  void (*go)(void *ud, const char *url);           // 页面自己改 location.href
  bool (*fetch)(void *ud, const char *url);
} Page;
static JSValue dom_go(JSContext *cx, JSValueConst self, int n, JSValueConst *v) {
  (void)self;
  Page *p = JS_GetContextOpaque(cx);
  const char *u = n ? JS_ToCString(cx, v[0]) : NULL;
  if (u && p->go) p->go(p->ud, u);
  JS_FreeCString(cx, u);
  return JS_UNDEFINED;
}
static JSValue dom_fetch(JSContext *cx, JSValueConst self, int n, JSValueConst *v) {
  (void)self;
  Page *p = JS_GetContextOpaque(cx);
  const char *u = n ? JS_ToCString(cx, v[0]) : NULL;
  bool ok = u && p->fetch && p->fetch(p->ud, u);
  JS_FreeCString(cx, u);
  return JS_NewBool(cx, ok);
}
static void page_jobs(Page *p) {
  JSContext *c;
  while (JS_ExecutePendingJob(p->rt, &c) > 0) {}
}
/** 执行一段代码。返回 malloc 的字符串：成功是结果的字符串形式（非字符串结果返回 NULL），失败是异常信息 */
static char *page_eval(Page *p, const char *code, bool *ok) {
  JSValue v = JS_Eval(p->cx, code, strlen(code), "page.js", JS_EVAL_TYPE_GLOBAL);
  char *out = NULL;
  *ok = !JS_IsException(v);
  if (!*ok) {
    JSValue e = JS_GetException(p->cx);
    const char *s = JS_ToCString(p->cx, e);
    out = strdup(s ? s : "exception");
    JS_FreeCString(p->cx, s);
    JS_FreeValue(p->cx, e);
  } else if (JS_IsString(v)) {
    const char *s = JS_ToCString(p->cx, v);
    out = strdup(s ? s : "");
    JS_FreeCString(p->cx, s);
  }
  JS_FreeValue(p->cx, v);
  page_jobs(p);
  return out;
}
static void page_run(Page *p, const char *code) {
  bool ok;
  char *r = page_eval(p, code, &ok);
  if (!ok) fprintf(stderr, "[mock-page] 脚本出错：%s\n", r);
  free(r);
}
static char *js_quote(const char *s) { // 变成 JS 字符串字面量
  char *o = malloc(strlen(s) * 6 + 3), *q = o;
  *q++ = '"';
  for (; *s; s++) {
    if (*s == '"' || *s == '\\') *q++ = '\\', *q++ = *s;
    else if ((unsigned char)*s < 32) q += sprintf(q, "\\u%04x", *s);
    else *q++ = *s;
  }
  *q++ = '"';
  *q = 0;
  return o;
}
static void page_open(Page *p, const char *url, const char *ua) {
  p->rt = JS_NewRuntime();
  p->cx = JS_NewContext(p->rt);
  JS_SetContextOpaque(p->cx, p);
  JSValue g = JS_GetGlobalObject(p->cx);
  JS_SetPropertyStr(p->cx, g, "__go", JS_NewCFunction(p->cx, dom_go, "go", 1));
  JS_SetPropertyStr(p->cx, g, "__fetch", JS_NewCFunction(p->cx, dom_fetch, "fetch", 1));
  JS_FreeValue(p->cx, g);
  page_run(p, DOM_JS);
  char *u = js_quote(url), *a = js_quote(ua && ua[0] ? ua : "MockKernel/1.0"), *s = malloc(strlen(u) + strlen(a) + 80);
  sprintf(s, "__setHref(%s);globalThis.navigator={userAgent:%s};", u, a);
  page_run(p, s);
  free(s);
  free(a);
  free(u);
}
static void page_close(Page *p) {
  if (!p->rt) return;
  JS_FreeContext(p->cx);
  JS_FreeRuntime(p->rt);
  p->rt = NULL;
  p->cx = NULL;
}

// ---------- 极简 HTML：标题、背景色、<script>、<base> ----------
static char *cut(const char *html, const char *open, const char *close) {
  const char *a = strstr(html, open);
  if (!a) return NULL;
  a += strlen(open);
  const char *b = strstr(a, close);
  return b ? strndup(a, (size_t)(b - a)) : NULL;
}
static void page_html(Page *p, const char *html) {
  char *t = cut(html, "<title>", "</title>"), *q = js_quote(t ? t : ""), *s = malloc(strlen(q) + 40);
  sprintf(s, "document.title=%s", q);
  page_run(p, s);
  free(s);
  free(q);
  free(t);
  char *base = cut(html, "<base href=\"", "\">");
  if (base) {
    char *b = js_quote(base), *c = malloc(strlen(b) + 40);
    sprintf(c, "document.__base=%s", b);
    page_run(p, c);
    free(c);
    free(b);
    free(base);
  }
  for (const char *at = html; (at = strstr(at, "<script>"));) {
    char *js = cut(at, "<script>", "</script>");
    if (!js) break;
    page_run(p, js);
    free(js);
    at += 8;
  }
}
/** background:#rrggbb 或 #rrggbbaa，默认不透明白。返回没有预乘的 r,g,b,a */
static void html_color(const char *html, uint8_t c[4]) {
  const char *b = strstr(html, "background:#");
  unsigned r = 255, g = 255, bl = 255, a = 255;
  if (b && sscanf(b + 12, "%2x%2x%2x%2x", &r, &g, &bl, &a) == 3) a = 255;
  c[0] = (uint8_t)r, c[1] = (uint8_t)g, c[2] = (uint8_t)bl, c[3] = (uint8_t)a;
}
static char *url_to_html(const char *url) { // data: 解出来；其余的按路径编一页。返回 NULL = 打不开
  if (!strncmp(url, "about:", 6)) return strdup("");
  if (!strncmp(url, "data:", 5)) {
    const char *c = strchr(url, ',');
    if (!c) return NULL;
    size_t n = strlen(++c);
    char *o = malloc(n + 1), *q = o;
    if (c - url > 8 && !strncmp(c - 8, ";base64,", 8)) {
      static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      uint32_t v = 0;
      int bits = 0;
      for (; *c && *c != '='; c++) {
        const char *k = strchr(T, *c);
        if (!k) continue;
        v = v << 6 | (uint32_t)(k - T);
        if ((bits += 6) >= 8) *q++ = (char)(v >> (bits -= 8));
      }
    } else for (; *c; c++) {
      unsigned x;
      if (*c == '%' && sscanf(c + 1, "%2x", &x) == 1) *q++ = (char)x, c += 2;
      else *q++ = *c;
    }
    *q = 0;
    return o;
  }
  if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return NULL;
  if (strstr(url, "fail")) return NULL;
  const char *path = strchr(url + 8, '/');
  char *o = malloc(strlen(url) + 200);
  sprintf(o, "<title>页面 %s</title><body style=\"background:#%s\"><script>if(window.kuaw)kuaw.postMessage('opened '+location.href)</script>", path ? path + 1 : "", strstr(url, "blue") ? "0000ff" : "336699");
  return o;
}
