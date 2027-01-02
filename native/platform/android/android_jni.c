// Android 原生宿主 JNI 桥接层（零 JIT QuickJS-NG + 512 槽位文字测量缓存 + 单 DirectByteBuffer 帧绘制指令编码）：
// - 每帧仅需 1 次 JNI 调用（nativeStep）即可在 C 微内核内完成业务帧消费、120Hz 指数衰减惯性步进、Yoga 增量排版，
//   并将整帧可见节点的圆角矩形、文字、三次贝塞尔 <Svg>、滚动裁剪区与三态 EditText 同步指令一次性写入 DirectByteBuffer；
// - C 侧维护 512 槽位 FNV-1a 文字度量缓存，命中时零 JNI 开销，未命中时回调 Kotlin StaticLayout.Builder 精确测量中日韩折行；
// - 完整支持 BaseInputConnection 拼音预编辑防吞字（composing 门控）、灵动挖孔/手势导航栏安全区、剪贴板/菜单/分享/流式 HTTPS 与 TalkBack。
#define _POSIX_C_SOURCE 200809L
#include "jni_abi.h"
#include "kuaw.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static JavaVM *g_jvm;
static JNIEnv *g_ui_env;
static jobject g_view_ref;
static jmethodID g_mid_tls;
static jmethodID g_mid_measure, g_mid_frame, g_mid_sched_main, g_mid_wv_op;
static pthread_t g_ui_tid;
static atomic_bool g_ui_tid_set;
static float g_win_w = 390.f, g_win_h = 844.f, g_scale = 3.f;
static FrameInfo g_fi;
static uint32_t g_frames, g_rejects, g_draws;

// ---------- 标准 UTF-8 转 JNI Modified UTF-8（防 Android ART CheckJNI 在 4 字节 Emoji 0xF0..0xF4 或 \0 处触发崩溃）----------
char *kuaw_android_utf8_to_mutf8(const char *s, size_t n) {
  char *out = (char *)malloc(n * 3u + 1u);
  if (!out) return NULL;
  size_t i = 0, o = 0;
  while (i < n) {
    uint8_t c0 = (uint8_t)s[i];
    if (c0 == 0) {
      out[o++] = (char)0xC0u;
      out[o++] = (char)0x80u;
      i++;
    } else if (c0 < 0x80u) {
      out[o++] = (char)c0;
      i++;
    } else if ((c0 & 0xE0u) == 0xC0u && i + 1 < n && ((uint8_t)s[i + 1] & 0xC0u) == 0x80u) {
      out[o++] = (char)c0;
      out[o++] = s[i + 1];
      i += 2;
    } else if ((c0 & 0xF0u) == 0xE0u && i + 2 < n &&
               ((uint8_t)s[i + 1] & 0xC0u) == 0x80u && ((uint8_t)s[i + 2] & 0xC0u) == 0x80u) {
      out[o++] = (char)c0;
      out[o++] = s[i + 1];
      out[o++] = s[i + 2];
      i += 3;
    } else if ((c0 & 0xF8u) == 0xF0u && i + 3 < n &&
               ((uint8_t)s[i + 1] & 0xC0u) == 0x80u &&
               ((uint8_t)s[i + 2] & 0xC0u) == 0x80u &&
               ((uint8_t)s[i + 3] & 0xC0u) == 0x80u) {
      uint32_t cp = ((uint32_t)(c0 & 0x07u) << 18) |
                    ((uint32_t)((uint8_t)s[i + 1] & 0x3Fu) << 12) |
                    ((uint32_t)((uint8_t)s[i + 2] & 0x3Fu) << 6) |
                    (uint32_t)((uint8_t)s[i + 3] & 0x3Fu);
      i += 4;
      if (cp >= 0x10000u && cp <= 0x10FFFFu) {
        uint32_t v = cp - 0x10000u;
        uint32_t hi = 0xD800u + ((v >> 10) & 0x3FFu);
        uint32_t lo = 0xDC00u + (v & 0x3FFu);
        out[o++] = (char)(0xE0u | (hi >> 12));
        out[o++] = (char)(0x80u | ((hi >> 6) & 0x3Fu));
        out[o++] = (char)(0x80u | (hi & 0x3Fu));
        out[o++] = (char)(0xE0u | (lo >> 12));
        out[o++] = (char)(0x80u | ((lo >> 6) & 0x3Fu));
        out[o++] = (char)(0x80u | (lo & 0x3Fu));
      } else {
        out[o++] = (char)0xEFu;
        out[o++] = (char)0xBFu;
        out[o++] = (char)0xBDu;
      }
    } else {
      out[o++] = (char)0xEFu;
      out[o++] = (char)0xBFu;
      out[o++] = (char)0xBDu;
      i++;
    }
  }
  out[o] = 0;
  return out;
}

// JNI GetStringUTFChars 返回的 Modified UTF-8（6 字节 CESU-8 代理对 ED A0..AF .. + ED B0..BF .. 与 C0 80 空字符）
// 还原为标准 4 字节 UTF-8，保证 QuickJS-NG 与 JSON 解析器无损处理 Android 输入法/剪贴板/WebView Emoji。
char *kuaw_android_mutf8_to_utf8(const char *s, uint32_t *out_len) {
  if (!s) {
    if (out_len) *out_len = 0u;
    return strdup("");
  }
  size_t n = strlen(s);
  char *out = (char *)malloc(n + 1u);
  if (!out) {
    if (out_len) *out_len = 0u;
    return NULL;
  }
  size_t i = 0, o = 0;
  while (i < n) {
    uint8_t c0 = (uint8_t)s[i];
    if (c0 == 0xC0u && i + 1 < n && (uint8_t)s[i + 1] == 0x80u) {
      out[o++] = 0;
      i += 2;
    } else if (c0 == 0xEDu && i + 5 < n &&
               ((uint8_t)s[i + 1] >= 0xA0u && (uint8_t)s[i + 1] <= 0xAFu) &&
               (((uint8_t)s[i + 2] & 0xC0u) == 0x80u) &&
               (uint8_t)s[i + 3] == 0xEDu &&
               ((uint8_t)s[i + 4] >= 0xB0u && (uint8_t)s[i + 4] <= 0xBFu) &&
               (((uint8_t)s[i + 5] & 0xC0u) == 0x80u)) {
      uint32_t hi = (0xD000u | ((uint32_t)((uint8_t)s[i + 1] & 0x3Fu) << 6) | (uint32_t)((uint8_t)s[i + 2] & 0x3Fu));
      uint32_t lo = (0xD000u | ((uint32_t)((uint8_t)s[i + 4] & 0x3Fu) << 6) | (uint32_t)((uint8_t)s[i + 5] & 0x3Fu));
      uint32_t cp = 0x10000u + (((hi - 0xD800u) << 10) | (lo - 0xDC00u));
      out[o++] = (char)(0xF0u | (cp >> 18));
      out[o++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
      out[o++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
      out[o++] = (char)(0x80u | (cp & 0x3Fu));
      i += 6;
    } else if (c0 == 0xEDu && i + 2 < n &&
               ((uint8_t)s[i + 1] >= 0xA0u && (uint8_t)s[i + 1] <= 0xBFu) &&
               (((uint8_t)s[i + 2] & 0xC0u) == 0x80u)) {
      out[o++] = (char)0xEFu;
      out[o++] = (char)0xBFu;
      out[o++] = (char)0xBDu;
      i += 3;
    } else {
      out[o++] = (char)c0;
      i++;
    }
  }
  out[o] = 0;
  if (out_len) *out_len = (uint32_t)o;
  return out;
}

static char *jni_get_utf8_alloc(JNIEnv *env, jstring str, uint32_t *out_len) {
  if (!env || !str) {
    if (out_len) *out_len = 0u;
    return strdup("");
  }
  const char *raw = (*env)->GetStringUTFChars(env, str, NULL);
  char *u = kuaw_android_mutf8_to_utf8(raw ? raw : "", out_len);
  if (raw) (*env)->ReleaseStringUTFChars(env, str, raw);
  if (!u) {
    if (out_len) *out_len = 0u;
    return strdup("");
  }
  return u;
}

static jstring jni_new_utf8(JNIEnv *env, const char *s, size_t n) {
#ifdef __ANDROID__
  char *mutf = kuaw_android_utf8_to_mutf8(s ? s : "", n);
  jstring jstr = (*env)->NewStringUTF(env, mutf ? mutf : "");
  free(mutf);
  return jstr;
#else
  char *tmp = (char *)malloc(n + 1u);
  if (!tmp) return (*env)->NewStringUTF(env, "");
  if (n && s) memcpy(tmp, s, n);
  tmp[n] = 0;
  jstring jstr = (*env)->NewStringUTF(env, tmp);
  free(tmp);
  return jstr;
#endif
}

static void drain_main_tasks_android(void);

// ---------- 512 槽位 C 侧文字测量缓存 + Kotlin StaticLayout 回调与 UTF-8 兜底 ----------
typedef struct {
  uint64_t key;
  uint32_t len;
  float size, maxw, w, h;
  bool bold, mono, used;
  char sample[48];
} MeasSlot;
static MeasSlot g_mcache[512];
static uint32_t g_mcache_hits;

uint32_t kuaw_android_measure_cache_hits(void) { return g_mcache_hits; }

// 逐个走节点上的分段，换算成 Kotlin 要的 UTF-16 下标
typedef struct {
  const Node *n;
  const KSpan *sp;
  uint32_t i, b, u, st, ed; // st、ed：这一段的 UTF-16 起止
} SpanIt;
static bool span_next(SpanIt *it) {
  for (uint32_t st, ed; it->n && it->i < it->n->nspan;) {
    it->sp = &it->n->spans[it->i++];
    if (!core_span_clip(it->n, it->sp, &st, &ed)) continue;
    it->st = it->u + core_u8_advance_u16(it->n->text, it->n->len, it->b, st);
    it->u = it->ed = it->st + core_u8_advance_u16(it->n->text, it->n->len, st, ed);
    it->b = ed;
    return true;
  }
  return false;
}
static uint32_t span_font(const SpanIt *it) { // KDS_*；0 = 这一段只改颜色，不影响排版
  bool bold, mono;
  core_span_resolve(it->n, it->sp, NULL, NULL, &bold, &mono);
  return (it->sp->mask & KSPAN_BOLD ? (bold ? KDS_BOLD : KDS_NORMAL) : 0u) | (it->sp->mask & KSPAN_MONO ? (mono ? KDS_MONO : KDS_SANS) : 0u);
}

static uint64_t fnv1a_meas(const Node *rich, const char *s, uint32_t n, float size, bool bold, bool mono, float maxw) {
  uint64_t h = 14695981039346656037ull;
  for (uint32_t i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 1099511628211ull;
  uint32_t sq = (uint32_t)lroundf(size * 16.f);
  uint32_t mq = maxw > 0 ? (uint32_t)lroundf(maxw * 4.f) : 0u;
  h = (h ^ sq) * 1099511628211ull;
  h = (h ^ mq) * 1099511628211ull;
  h = (h ^ (uint32_t)(bold | mono << 1)) * 1099511628211ull;
  for (SpanIt it = {.n = rich}; span_next(&it);) {
    uint32_t f = span_font(&it);
    if (f) h = (((h ^ it.st) * 1099511628211ull ^ it.ed) * 1099511628211ull ^ f) * 1099511628211ull;
  }
  return h ? h : 1ull;
}

static uint32_t u8_next(const char *s, uint32_t n, uint32_t *i) {
  uint8_t c = (uint8_t)s[(*i)++];
  if (c < 0x80) return c;
  int extra = (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : 0;
  uint32_t cp = c & (0x3f >> extra);
  while (extra-- > 0 && *i < n && ((uint8_t)s[*i] & 0xc0) == 0x80) cp = (cp << 6) | ((uint8_t)s[(*i)++] & 0x3f);
  return cp;
}
static void fallback_measure(const Node *rich, const char *s, uint32_t n, float size, bool bold, bool mono, float maxw, float *w, float *h) {
  float lh = ceilf(size * 1.35f);
  if (!s || !n) { *w = 0.f; *h = lh; return; }
  float cur = 0.f, best = 0.f;
  int lines = 1;
  uint32_t i = 0, u = 0; // u：走到第几个 UTF-16 码元
  SpanIt it = {.n = rich};
  bool in = span_next(&it), b0 = bold, m0 = mono;
  while (i < n) {
    while (in && u >= it.ed) in = span_next(&it);
    bold = b0, mono = m0;
    if (in && u >= it.st) core_span_resolve(rich, it.sp, NULL, NULL, &bold, &mono);
    uint32_t cp = u8_next(s, n, &i);
    u += cp > 0xffff ? 2 : 1;
    if (cp == '\r') continue;
    if (cp == '\n') { if (cur > best) best = cur; cur = 0.f; lines++; continue; }
    float adv = mono && cp < 0x80 ? size * (bold ? 0.62f : 0.60f) : cp == ' ' ? size * 0.34f : cp < 0x80 ? size * (bold ? 0.60f : 0.56f) : cp >= 0x2E80 ? size * (bold ? 1.03f : 1.0f) : size * 0.66f;
    if (maxw > 0 && cur > 0 && cur + adv > maxw) {
      if (cur > best) best = cur;
      cur = 0.f;
      lines++;
      if (cp == ' ') continue;
    }
    cur += adv;
  }
  if (cur > best) best = cur;
  *w = ceilf(maxw > 0 ? fminf(best, maxw) : best);
  *h = ceilf((float)lines * lh);
}

static void measure(const Node *rich, const char *s, uint32_t n, float size, bool bold, bool mono, float maxw, float *w, float *h) {
  if (!s || !n) {
    *w = 0.f;
    *h = ceilf(size * 1.35f);
    return;
  }
  uint64_t key = fnv1a_meas(rich, s, n, size, bold, mono, maxw);
  MeasSlot *sl = &g_mcache[key & 511u];
  uint32_t cmp_len = n < sizeof sl->sample ? n : (uint32_t)sizeof sl->sample;
  if (sl->used && sl->key == key && sl->len == n && sl->bold == bold && sl->mono == mono &&
      fabsf(sl->size - size) < 0.05f && fabsf(sl->maxw - (maxw > 0 ? maxw : 0.f)) < 0.25f &&
      !memcmp(sl->sample, s, cmp_len)) {
    g_mcache_hits++;
    *w = sl->w;
    *h = sl->h;
    return;
  }
  if (g_ui_env && g_view_ref && g_mid_measure) {
    JNIEnv *env = g_ui_env;
    jstring jstr = jni_new_utf8(env, s, n);
    jfloatArray jout = (*env)->NewFloatArray(env, 2);
    jintArray jspans = NULL; // 影响排版的分段，三个一组 {起, 止, KDS_*}；一个都没有就给 null
    if (rich && rich->nspan) {
      jint *sp = malloc(rich->nspan * 3 * sizeof *sp), c = 0;
      for (SpanIt it = {.n = rich}; span_next(&it);) {
        uint32_t f = span_font(&it);
        if (f) sp[c++] = (jint)it.st, sp[c++] = (jint)it.ed, sp[c++] = (jint)f;
      }
      if (c && (jspans = (*env)->NewIntArray(env, c))) (*env)->SetIntArrayRegion(env, jspans, 0, c, sp);
      free(sp);
    }
    (*env)->CallVoidMethod(env, g_view_ref, g_mid_measure, jstr, size, (jboolean)(bold ? JNI_TRUE : JNI_FALSE), (jboolean)(mono ? JNI_TRUE : JNI_FALSE), maxw, jspans, jout);
    if (jspans) (*env)->DeleteLocalRef(env, jspans);
    jfloat pair[2] = {0.f, 0.f};
    (*env)->GetFloatArrayRegion(env, jout, 0, 2, pair);
    (*env)->DeleteLocalRef(env, jout);
    (*env)->DeleteLocalRef(env, jstr);
    *w = ceilf(pair[0]);
    *h = ceilf(pair[1] > 0 ? pair[1] : size * 1.35f);
  } else {
    fallback_measure(rich, s, n, size, bold, mono, maxw, w, h);
  }
  sl->used = true;
  sl->key = key;
  sl->len = n;
  sl->size = size;
  sl->maxw = maxw > 0 ? maxw : 0.f;
  sl->bold = bold;
  sl->mono = mono;
  sl->w = *w;
  sl->h = *h;
  memcpy(sl->sample, s, cmp_len);
}
void plat_measure(const char *s, uint32_t n, float size, bool bold, float maxw, float *w, float *h) {
  measure(NULL, s, n, size, bold, false, maxw, w, h);
}
void plat_measure_node(const Node *n, float maxw, float *w, float *h) {
  const KStyle *s = style_of(n);
  measure(n, n->text, n->len, font_of(s), (s->flags & S_BOLD) != 0, (s->flags & S_MONO) != 0, maxw, w, h);
}
uint32_t plat_text_hit(uint32_t id, float lx, float ly) {
  if (!id || id >= g_cap || !g_nodes[id].used) return 0;
  Node *n = &g_nodes[id];
  if (!n->text || !n->len) return 0;
  const KStyle *s = style_of(n);
  float ix, iy, iw, ih, size = font_of(s), lh = ceilf(size * 1.35f);
  core_inner(n, &ix, &iy, &iw, &ih);
  if (iw <= 0.f || ih <= 0.f) return lx <= 0.f ? 0 : n->len;
  if (ly < -6.f) return 0;
  if (ly > ih + 6.f) return n->len;
  int want_line = ly > 0.f ? (int)(ly / fmaxf(1.f, lh)) : 0;
  int cur_line = 0;
  float cur_x = 0.f;
  bool bold = (s->flags & S_BOLD) != 0, mono = (s->flags & S_MONO) != 0;
  bool wrap = !core_single(n);
  uint32_t i = 0;
  while (i < n->len) {
    uint32_t st = i;
    uint32_t cp = u8_next(n->text, n->len, &i);
    if (cp == '\r') continue;
    if (cp == '\n') {
      if (cur_line == want_line) return st;
      cur_line++;
      cur_x = 0.f;
      continue;
    }
    float adv = mono && cp < 0x80 ? size * (bold ? 0.62f : 0.60f) : cp == ' ' ? size * 0.34f : cp < 0x80 ? size * (bold ? 0.60f : 0.56f) : cp >= 0x2E80 ? size * (bold ? 1.03f : 1.0f) : size * 0.66f;
    if (wrap && iw > 0.f && cur_x > 0.f && cur_x + adv > iw) {
      if (cur_line == want_line) return st;
      cur_line++;
      cur_x = 0.f;
    }
    if (cur_line == want_line && lx <= cur_x + adv * 0.5f) return st;
    cur_x += adv;
  }
  return n->len;
}

// ---------- 三态共享 EditText 同步状态机 ----------
static bool g_ed_shown, g_ed_composing, g_ed_dirty_set, g_ed_veiled;
static uint32_t g_ed_node, g_ed_mode, g_ed_fg;
static float g_ed_box[4], g_ed_font = 13.f;
static char *g_ed_buf;
static uint32_t g_ed_len;

static void ed_store(const char *s, uint32_t n) {
  char *cpy = malloc(n + 1);
  if (n && s) memcpy(cpy, s, n);
  cpy[n] = 0;
  free(g_ed_buf);
  g_ed_buf = cpy;
  g_ed_len = n;
}
bool plat_edit_composing(void) { return g_ed_composing; }
void plat_edit_end_composition(bool commit) {
  (void)commit;
  g_ed_composing = false;
}
char *plat_edit_get(uint32_t *n) {
  if (n) *n = g_ed_len;
  return strdup(g_ed_buf ? g_ed_buf : "");
}
void plat_edit_set(const char *s, uint32_t n) {
  g_ed_composing = false;
  ed_store(s ? s : "", n);
  g_ed_dirty_set = true;
}
bool plat_edit_show(uint32_t id, const float box[4], const float clip[4], bool restyle) {
  (void)restyle;
  float x0 = fmaxf(0.f, fmaxf(box[0], clip[0])), y0 = fmaxf(0.f, fmaxf(box[1], clip[1]));
  float x1 = fminf(g_win_w, fminf(box[0] + box[2], clip[0] + clip[2]));
  float y1 = fminf(g_win_h, fminf(box[1] + box[3], clip[1] + clip[3]));
  if (x1 <= x0 || y1 <= y0) return false;
  Node *n = &g_nodes[id];
  const KStyle *s = style_of(n);
  float ix, iy, iw, ih;
  core_inner(n, &ix, &iy, &iw, &ih);
  if (!g_ed_shown || g_ed_node != id) {
    ed_store(n->text ? n->text : "", n->len);
    g_ed_composing = false;
    g_ed_dirty_set = true;
  }
  g_ed_shown = true;
  g_ed_veiled = false;
  g_ed_node = id;
  g_ed_mode = (is_pass_input(n) ? 1u : is_multi_input(n) ? 2u : 0u) | (s->flags & S_BOLD ? 256u : 0u) | (s->flags & S_MONO ? 512u : 0u);
  g_ed_box[0] = ix;
  g_ed_box[1] = iy + (box[1] - n->y);
  g_ed_box[2] = iw;
  g_ed_box[3] = ih;
  g_ed_font = font_of(s);
  g_ed_fg = s->fg;
  return true;
}
void plat_edit_hide(void) {
  g_ed_veiled = g_field != 0; // 只是遮一下：控件挪到屏幕外面，键盘不收、焦点不丢
  if (g_ed_veiled) return;
  g_ed_shown = false;
  g_ed_composing = false;
}
void plat_destroy(uint32_t id) { g_nodes[id].view = NULL; }
// 手机上只有一个窗口
void plat_win_open(uint32_t win) { (void)win; }
void plat_win_change(uint32_t win) { (void)win; }
void plat_win_close(uint32_t win) { (void)win; }
void plat_damage(uint32_t id) { (void)id; }

// ---------- 业务帧队列与原生平台能力队列（剪贴板 / PopupMenu / SAF 文件框 / 分享 / 系统 TLS 流式 HTTP）----------
typedef struct Q {
  struct Q *next;
  size_t n;
  uint8_t b[];
} Q;
static Q *qh, **qt = &qh;
static pthread_mutex_t q_mu = PTHREAD_MUTEX_INITIALIZER;

typedef struct CmdItem {
  struct CmdItem *next;
  uint32_t req, cmd, a, b, len;
  char s[];
} CmdItem;
static CmdItem *ch, **ct = &ch;
static char *g_and_clip;

// 告诉视图有新帧或新平台命令要消费。业务线程自己发起的更新（定时器、fetch 网络请求、退场播完后删节点）没有触摸事件陪着，不通知就要等到下一次触摸才执行
static void request_frame(void) {
  JNIEnv *env = NULL;
  if (!g_jvm || !g_view_ref || !g_mid_frame) return;
  if ((*g_jvm)->GetEnv(g_jvm, (void **)&env, JNI_VERSION_1_6) != JNI_OK && (*g_jvm)->AttachCurrentThread(g_jvm, &env, NULL) != JNI_OK) return; // 业务线程和进程同寿命，挂上就不摘了
  (*env)->CallVoidMethod(env, g_view_ref, g_mid_frame);
}
void host_submit(const uint8_t *b, size_t n) {
  Q *q = malloc(sizeof *q + n);
  q->next = NULL;
  q->n = n;
  if (n) memcpy(q->b, b, n);
  pthread_mutex_lock(&q_mu);
  bool first = !qh;
  *qt = q;
  qt = &q->next;
  if (first) request_frame(); // 在锁里调：nativeDestroy 会在同一把锁里把视图引用清掉
  pthread_mutex_unlock(&q_mu);
}

void host_emit(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n) {
  js_event(kind, node, seq, s, n);
}

char *plat_tls_open(const char *host, int port, int fd) {
  JNIEnv *env = NULL;
  if (!g_jvm || (*g_jvm)->AttachCurrentThread(g_jvm, &env, NULL) != JNI_OK) {
    close(fd);
    return strdup("界面还没准备好");
  }
  pthread_mutex_lock(&q_mu); // 界面线程可能正在 nativeDestroy，先在锁里攥住一份引用
  jobject view = g_view_ref ? (*env)->NewLocalRef(env, g_view_ref) : NULL;
  jmethodID open = g_mid_tls;
  pthread_mutex_unlock(&q_mu);
  char *r;
  if (view && open) {
    jstring h = (*env)->NewStringUTF(env, host);
    jstring e = (jstring)(*env)->CallObjectMethod(env, view, open, h, (jint)port, (jint)fd);
    if ((*env)->ExceptionCheck(env)) { // 有没处理的异常时，再调别的 JNI 函数会直接崩
      (*env)->ExceptionClear(env);
      e = NULL;
      r = strdup("Java 那边出错了");
    } else {
      const char *u = e ? (*env)->GetStringUTFChars(env, e, NULL) : NULL;
      r = u ? strdup(u) : NULL;
      if (u) (*env)->ReleaseStringUTFChars(env, e, u);
    }
    if (e) (*env)->DeleteLocalRef(env, e);
    if (h) (*env)->DeleteLocalRef(env, h);
  } else {
    close(fd);
    r = strdup("界面还没准备好");
  }
  if (view) (*env)->DeleteLocalRef(env, view);
  (*g_jvm)->DetachCurrentThread(g_jvm); // 这是网络线程，用完就退出；不摘下来系统会直接让应用崩溃
  return r;
}
void plat_cmd(uint32_t req_id, uint32_t cmd, uint32_t a, uint32_t b, const char *s, uint32_t len) {
  if (cmd == CMD_WS) { // 收发都在 C 里，不用经过 Java
    kuaw_ws_cmd(a, b, s, len);
    return;
  }
  if (cmd == CMD_TRAY || cmd == CMD_GLOBAL_KEY) {
    host_emit(EV_REPLY, req_id, 0, "", 0);
    return;
  }
  if (cmd == CMD_SHELL && (a != SHELL_OPEN_URL || !kuaw_safe_ext_url(s, len))) {
    host_emit(EV_REPLY, req_id, 0, "", 0);
    return;
  }
  if (cmd == CMD_WINDOW) {
    if (a == WIN_OP_GET) {
      char buf[80];
      int n = snprintf(buf, sizeof buf, "0,0,%.0f,%.0f,1,0", g_win_w, g_win_h);
      host_emit(EV_REPLY, req_id, n > 0 ? 1u : 0u, n > 0 ? buf : "", n > 0 ? (uint32_t)n : 0u);
    } else {
      host_emit(EV_REPLY, req_id, 0, "", 0);
    }
    return;
  }
  if (cmd == CMD_CLIP_SET) {
    free(g_and_clip);
    g_and_clip = malloc(len + 1);
    if (len && s) memcpy(g_and_clip, s, len);
    g_and_clip[len] = 0;
  }
  if (!g_view_ref) {
    if (cmd == CMD_HTTP) {
      kuaw_http_async(req_id, a, s, len);
      return;
    }
    if (cmd == CMD_HTTP_STREAM) {
      kuaw_http_stream(req_id, a, s, len);
      return;
    }
    if (cmd == CMD_HTTP_ABORT) {
      bool ok = kuaw_http_abort(a);
      host_emit(EV_REPLY, req_id, ok ? 1u : 0u, "", 0);
      return;
    }
    if (cmd == CMD_CLIP_SET || cmd == CMD_TITLE) {
      if (req_id) host_emit(EV_REPLY, req_id, 1, "", 0);
    } else if (cmd == CMD_CLIP_GET) {
      const char *u = g_and_clip ? g_and_clip : "";
      uint32_t ul = (uint32_t)strlen(u);
      host_emit(EV_REPLY, req_id, ul > 0, u, ul);
    } else {
      host_emit(EV_REPLY, req_id, 0, "", 0);
    }
    return;
  }
  CmdItem *ci = malloc(sizeof *ci + len + 1);
  ci->next = NULL;
  ci->req = req_id; ci->cmd = cmd; ci->a = a; ci->b = b; ci->len = len;
  if (len && s) memcpy(ci->s, s, len);
  ci->s[len] = 0;
  pthread_mutex_lock(&q_mu);
  bool first_cmd = !ch;
  *ct = ci;
  ct = &ci->next;
  if (first_cmd) request_frame();
  pthread_mutex_unlock(&q_mu);
}

static bool drain_frames_android(void) {
  bool any = false;
  for (;;) {
    pthread_mutex_lock(&q_mu);
    Q *q = qh;
    if (q && !(qh = q->next)) qt = &qh;
    pthread_mutex_unlock(&q_mu);
    if (!q) break;
    FrameInfo f;
    memset(&f, 0, sizeof f);
    uint64_t t = kuaw_now();
    const char *e = core_apply(q->b, q->n, &f);
    f.decode_ms = (double)(kuaw_now() - t) / 1e6;
    g_fi = f;
    g_frames++;
    if (e) {
      fprintf(stderr, "拒收一帧: %s\n", e);
      g_rejects++;
    }
    free(q);
    any = true;
  }
  return any;
}

// ---------- 单缓冲区二进制显示列表（Display List）编码器 ----------
typedef struct {
  uint8_t *b;
  size_t len, cap;
  bool oom;
  uint32_t sent_n, sent_id[256], sent_rev[256];
} DlBuf;

static void dl_u32(DlBuf *d, uint32_t v) {
  if (d->len + 4 > d->cap) { d->oom = true; return; }
  memcpy(d->b + d->len, &v, 4);
  d->len += 4;
}
static void dl_f32(DlBuf *d, float v) {
  uint32_t u = 0;
  memcpy(&u, &v, 4);
  dl_u32(d, u);
}
static void dl_bytes(DlBuf *d, const char *s, uint32_t n) {
  uint32_t pad = (4u - (n & 3u)) & 3u;
  dl_u32(d, n);
  if (d->len + n + pad > d->cap) { d->oom = true; return; }
  if (n && s) memcpy(d->b + d->len, s, n);
  d->len += n;
  if (pad) {
    memset(d->b + d->len, 0, pad);
    d->len += pad;
  }
}

// 画笔：不直接落笔，编成指令交给 Kotlin 那边画（KuawView.kt）。一帧一整张清单，系统的硬件画布自己会算哪里变了，所以不裁脏区
static void pen_box(void *g, const KBox *b) {
  dl_u32(g, KDL_RRECT);
  dl_f32(g, b->x); dl_f32(g, b->y); dl_f32(g, b->w); dl_f32(g, b->h); dl_f32(g, b->rad); dl_f32(g, b->bw);
  dl_u32(g, b->bg); dl_u32(g, b->line);
}
static void pen_text(void *g, uint32_t id, const float in[4], const char *s_ptr, uint32_t s_len, uint32_t fg, int align, float al) {
  DlBuf *d = g;
  Node *n = &g_nodes[id];
  uint32_t sel_lo = 0, sel_hi = 0;
  bool has_sel = n->kind == K_TEXT && core_selection_range(id, &sel_lo, &sel_hi);
  const KStyle *s = style_of(n);
  uint32_t flags = ((s->flags & S_BOLD) ? 1u : 0u)
                 | (core_single(n) ? 2u : 0u)
                 | ((s->flags & S_ELLIPSIS) ? 4u : 0u)
                 | ((align == KTA_CENTER) ? 8u : 0u)
                 | ((n->kind != K_TEXT && !is_multi_input(n)) ? 16u : 0u)
                 | ((align == KTA_RIGHT) ? 32u : 0u)
                 | ((s->flags & S_MONO) ? 64u : 0u);
  dl_u32(d, KDL_TEXT);
  for (int i = 0; i < 4; i++) dl_f32(d, in[i]);
  dl_f32(d, font_of(s));
  dl_u32(d, fg); dl_u32(d, flags);
  dl_bytes(d, s_ptr, s_len);
  size_t at = d->len; // 有几段要走完才知道，先占个位
  uint32_t cnt = 0;
  dl_u32(d, 0);
  for (SpanIt it = {.n = n}; span_next(&it); cnt++) {
    uint32_t c, bg;
    core_span_resolve(n, it.sp, &c, &bg, NULL, NULL);
    c = fade(c, al), bg = fade(bg, al);
    dl_u32(d, it.st);
    dl_u32(d, it.ed);
    dl_u32(d, it.sp->mask & KSPAN_FG ? (c ? c : 0xffffff00u) : 0u); // 设成了全透明的黑正好也是 0，换一个同样看不见的值，别当成没设
    dl_u32(d, (bg & 255u) ? bg : 0u);
    dl_u32(d, span_font(&it));
  }
  if (has_sel) {
    uint32_t u0 = core_u8_advance_u16(s_ptr, s_len, 0, sel_lo);
    uint32_t u1 = u0 + core_u8_advance_u16(s_ptr, s_len, sel_lo, sel_hi);
    uint32_t sbg = fade(KSEL_BG, al);
    if (u1 > u0 && (sbg & 255u)) {
      dl_u32(d, u0);
      dl_u32(d, u1);
      dl_u32(d, 0u);
      dl_u32(d, sbg);
      dl_u32(d, 0u);
      cnt++;
    }
  }
  if (cnt && !d->oom) memcpy(d->b + at, &cnt, 4);
}
static void dl_path(DlBuf *d, float ox, float oy, float k, float lw, uint32_t rgba, uint32_t mode, const SvgCmd *cmd, uint32_t n) {
  dl_u32(d, KDL_SVG);
  dl_f32(d, ox); dl_f32(d, oy); dl_f32(d, k); dl_f32(d, lw);
  dl_u32(d, rgba); dl_u32(d, mode); dl_u32(d, n);
  for (uint32_t i = 0; i < n; i++) {
    dl_u32(d, cmd[i].op);
    for (int j = 0; j < 6; j++) dl_f32(d, cmd[i].p[j]);
  }
}
static void pen_svg(void *d, uint32_t id, float ox, float oy, float k, float lw, uint32_t rgba) {
  const Svg *sv = g_nodes[id].svg;
  dl_path(d, ox, oy, k, lw, rgba, sv->mode, sv->cmds, sv->ncmd);
}
static void pen_path(void *d, const SvgCmd *cmd, uint32_t n, uint32_t rgba) { dl_path(d, 0.f, 0.f, 1.f, 1.f, rgba, SVG_FILL | SVG_EVENODD, cmd, n); }
static void pen_image(void *g, uint32_t id, const float in[4], float rad, float al) {
  DlBuf *d = g;
  Node *n = &g_nodes[id];
  Img *im = n->img;
  float dst[4];
  core_image_fit_rect(im->fit, in[2], in[3], (float)im->nat_w, (float)im->nat_h, dst);
  bool need_payload = (uintptr_t)n->view != (uintptr_t)im->rev; // 图片内容只送一次，之后只送编号
  dl_u32(d, KDL_IMAGE);
  dl_u32(d, id);
  dl_u32(d, im->rev);
  for (int i = 0; i < 4; i++) dl_f32(d, in[i]);
  dl_f32(d, rad);
  dl_f32(d, in[0] + dst[0]); dl_f32(d, in[1] + dst[1]); dl_f32(d, dst[2]); dl_f32(d, dst[3]);
  dl_f32(d, al);
  dl_u32(d, need_payload ? 1u : 0u);
  if (!need_payload) return;
  dl_bytes(d, (const char *)im->data, im->size);
  if (d->sent_n < 256) {
    d->sent_id[d->sent_n] = id;
    d->sent_rev[d->sent_n++] = im->rev;
  }
}
static void pen_clip(void *d, const float r[4], float scroll, bool scroller) {
  (void)scroller;
  dl_u32(d, KDL_CLIP_PUSH);
  for (int i = 0; i < 4; i++) dl_f32(d, r[i]);
  dl_f32(d, scroll);
}
static void pen_unclip(void *d) { dl_u32(d, KDL_CLIP_POP); }
static void pen_xform(void *d, const float m[5], float rot) {
  dl_u32(d, KDL_XFORM_PUSH);
  for (int i = 0; i < 5; i++) dl_f32(d, m[i]);
  if (rot == 0.f) return;
  dl_u32(d, KDL_ROTATE_PUSH);
  dl_f32(d, m[0]); dl_f32(d, m[1]); dl_f32(d, rot * 57.2957795f);
}
static void pen_unxform(void *d, float rot) {
  if (rot != 0.f) dl_u32(d, KDL_XFORM_POP);
  dl_u32(d, KDL_XFORM_POP);
}

void plat_frame(void) {
  pthread_mutex_lock(&q_mu); // request_frame 要在锁里调，见 host_submit
  request_frame();
  pthread_mutex_unlock(&q_mu);
}
void plat_surface_cell(float size, float *w, float *h) {
  *w = size * 0.6f;
  *h = ceilf(size * 1.25f);
}
void plat_surface_fill(void *g, float x, float y, float w, float h, uint32_t rgba) {
  if (!g || !(rgba & 255u) || w <= 0.f || h <= 0.f) return;
  KBox b = {x, y, w, h, 0.f, 0.f, rgba, 0u};
  pen_box(g, &b);
}
void plat_surface_text(void *g, float x, float y, const char *s, uint32_t n, float cell_w, float size, uint32_t flags, uint32_t rgba) {
  if (!g || !s || !n || !(rgba & 255u)) return;
  DlBuf *d = (DlBuf *)g;
  uint32_t tf = ((flags & SURF_BOLD) ? 1u : 0u) | 2u | (cell_w > 0.f ? 64u : 0u);
  dl_u32(d, KDL_TEXT);
  dl_f32(d, x); dl_f32(d, y); dl_f32(d, 1e5f); dl_f32(d, size * 1.5f);
  dl_f32(d, size);
  dl_u32(d, rgba); dl_u32(d, tf);
  dl_bytes(d, s, n);
  dl_u32(d, 0u);
}
#ifdef KUAW_WITH_EXT
void plat_surface_blit(void *g, float x, float y, float w, float h, const uint32_t *argb_premul, uint32_t px_w, uint32_t px_h, uint32_t stride_px, float alpha) {
  if (!g || !argb_premul || !px_w || !px_h || px_w > 8192u || px_h > 8192u || w <= 0.f || h <= 0.f || alpha <= 0.f) return;
  DlBuf *d = (DlBuf *)g;
  uint32_t row_px = stride_px >= px_w ? stride_px : px_w;
  uint32_t total_bytes = px_w * px_h * 4u;
  dl_u32(d, KDL_BLIT_ARGB);
  dl_f32(d, x); dl_f32(d, y); dl_f32(d, w); dl_f32(d, h); dl_f32(d, alpha);
  dl_u32(d, px_w); dl_u32(d, px_h);
  dl_u32(d, total_bytes);
  if (d->len + total_bytes > d->cap) { d->oom = true; return; }
  uint8_t *dst = d->b + d->len;
  // Android Skia Bitmap.Config.ARGB_8888 在 copyPixelsFromBuffer 时按预乘 RGBA_8888 字节序 [pr, pg, pb, a] 直填，避免 createBitmap(IntArray) 二次预乘变暗
  for (uint32_t r = 0; r < px_h; r++) {
    const uint32_t *src_row = argb_premul + (size_t)r * row_px;
    uint8_t *dst_row = dst + (size_t)r * px_w * 4u;
    for (uint32_t c = 0; c < px_w; c++) {
      uint32_t pm = src_row[c];
      dst_row[c * 4u + 0] = (uint8_t)((pm >> 16) & 255u);
      dst_row[c * 4u + 1] = (uint8_t)((pm >> 8) & 255u);
      dst_row[c * 4u + 2] = (uint8_t)(pm & 255u);
      dst_row[c * 4u + 3] = (uint8_t)(pm >> 24);
    }
  }
  d->len += total_bytes;
}
void plat_surface_set_font(const char *family) { (void)family; }
uint8_t *plat_clipboard_png(uint32_t *out_len) { if (out_len) *out_len = 0; return NULL; }
bool plat_clipboard_set_png(const uint8_t *png, uint32_t len) { (void)png; (void)len; return false; }
#endif

size_t kuaw_android_encode_display_list(uint8_t *buf, size_t cap) {
  if (!buf || cap < 32 || !g_cap) return 0;
  DlBuf d = {.b = buf, .len = 0, .cap = cap, .oom = false, .sent_n = 0};
  dl_u32(&d, KDL_MAGIC);
  dl_u32(&d, KDL_VERSION);
  dl_u32(&d, KDL_CLEAR);
  dl_u32(&d, core_page_bg());
  static const KPaintOps ops = {pen_box, pen_text, pen_svg, pen_image, pen_path, pen_clip, pen_unclip, pen_xform, pen_unxform, true};
  core_paint(&ops, &d, (const float[4]){0.f, 0.f, g_win_w, g_win_h}, g_field);

  dl_u32(&d, KDL_EDIT_SYNC);
  dl_u32(&d, g_ed_shown ? 1u : 0u);
  dl_u32(&d, g_ed_shown ? g_ed_node : 0u);
  dl_u32(&d, g_ed_mode);
  dl_u32(&d, g_ed_dirty_set ? 1u : 0u);
  dl_f32(&d, g_ed_veiled ? -32000.f : g_ed_box[0]); dl_f32(&d, g_ed_box[1]); dl_f32(&d, g_ed_box[2]); dl_f32(&d, g_ed_box[3]);
  dl_f32(&d, g_ed_font);
  dl_u32(&d, g_ed_fg);
  const char *txt = (g_ed_shown && g_ed_buf) ? g_ed_buf : "";
  uint32_t tlen = (g_ed_shown && g_ed_buf) ? g_ed_len : 0u;
  const char *hnt = (g_ed_shown && g_ed_node < g_cap && g_nodes[g_ed_node].hint) ? g_nodes[g_ed_node].hint : "";
  uint32_t hlen = (g_ed_shown && g_ed_node < g_cap && g_nodes[g_ed_node].hint) ? g_nodes[g_ed_node].hlen : 0u;
  dl_bytes(&d, txt, tlen);
  dl_bytes(&d, hnt, hlen);

  dl_u32(&d, KDL_END);
  if (d.oom) return 0;
  for (uint32_t i = 0; i < d.sent_n; i++) {
    if (d.sent_id[i] < g_cap && g_nodes[d.sent_id[i]].used) {
      g_nodes[d.sent_id[i]].view = (void *)(uintptr_t)d.sent_rev[i];
    }
  }
  g_ed_dirty_set = false;
  return d.len;
}

size_t kuaw_android_encode_ax(uint8_t *buf, size_t cap) {
  if (!buf || cap < 16 || !g_cap) return 0;
  AxItem *items = NULL;
  uint32_t count = core_ax_collect(&items);
  DlBuf d = {.b = buf, .len = 0, .cap = cap, .oom = false, .sent_n = 0};
  dl_u32(&d, KAX_MAGIC);
  dl_u32(&d, count);
  for (uint32_t i = 0; i < count; i++) {
    const AxItem *it = &items[i];
    uint32_t flags = (it->focused ? 1u : 0u) | (it->pass ? 2u : 0u) | (it->multi ? 4u : 0u);
    dl_u32(&d, it->id);
    dl_u32(&d, it->role);
    dl_u32(&d, flags);
    dl_f32(&d, it->x); dl_f32(&d, it->y); dl_f32(&d, it->w); dl_f32(&d, it->h);
    dl_bytes(&d, it->label ? it->label : "", (uint32_t)strlen(it->label ? it->label : ""));
    dl_bytes(&d, it->value ? it->value : "", (uint32_t)strlen(it->value ? it->value : ""));
    dl_bytes(&d, it->hint ? it->hint : "", (uint32_t)strlen(it->hint ? it->hint : ""));
  }
  core_ax_free(items, count);
  return d.oom ? 0 : d.len;
}

// ---------- JNI 导出入口（对应 package dev.kuaw; class KuawView）----------
JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
  (void)reserved;
  g_jvm = vm;
  return JNI_VERSION_1_6;
}

#ifdef KUAW_WITH_EXT
static KuawAndroidWvEventFn g_and_wv_ev_cb;
static KuawAndroidWvEvalCbFn g_and_wv_eval_cb;
#endif
static pthread_key_t g_env_key;
static pthread_once_t g_env_once = PTHREAD_ONCE_INIT;
static void env_detach(void *unused) { // 挂着的线程没摘就退出，ART 会直接中止进程
  (void)unused;
  if (g_jvm) (*g_jvm)->DetachCurrentThread(g_jvm);
}
static void env_key_init(void) { pthread_key_create(&g_env_key, env_detach); }
JNIEnv *kuaw_android_env(void) {
  JNIEnv *env = NULL;
  if (!g_jvm) return NULL;
  if ((*g_jvm)->GetEnv(g_jvm, (void **)&env, JNI_VERSION_1_6) == JNI_OK) return env;
  if ((*g_jvm)->AttachCurrentThread(g_jvm, &env, NULL) != JNI_OK) return NULL;
  pthread_once(&g_env_once, env_key_init);
  pthread_setspecific(g_env_key, env);
  return env;
}

// JS 引擎和界面树跟着进程走，KuawView 只是一扇窗，随时会换：按返回退出再打开、装完新版系统自动重开，都在同一个进程里。
// 而且新窗先建好，旧窗才收到 onStop 和销毁。所以同一时刻只认一个，别的窗调进来一律不算数
static void take_view(JNIEnv *env, jobject thiz) {
  pthread_mutex_lock(&q_mu);
  if (g_view_ref) (*env)->DeleteGlobalRef(env, g_view_ref);
  g_ui_tid = pthread_self();
  atomic_store_explicit(&g_ui_tid_set, true, memory_order_release);
  g_view_ref = (*env)->NewGlobalRef(env, thiz);
  jclass cls = (*env)->GetObjectClass(env, thiz);
  g_mid_measure = cls ? (*env)->GetMethodID(env, cls, "measureText", "(Ljava/lang/String;FZZF[I[F)V") : NULL;
  g_mid_frame = cls ? (*env)->GetMethodID(env, cls, "requestFrame", "()V") : NULL;
  g_mid_tls = cls ? (*env)->GetMethodID(env, cls, "tlsOpen", "(Ljava/lang/String;II)Ljava/lang/String;") : NULL;
  g_mid_sched_main = cls ? (*env)->GetMethodID(env, cls, "scheduleMainTasks", "()V") : NULL;
  g_mid_wv_op = cls ? (*env)->GetMethodID(env, cls, "webViewOp", "(IIILjava/lang/String;Ljava/lang/String;[F)Ljava/lang/String;") : NULL;
  if (cls) (*env)->DeleteLocalRef(env, cls);
  pthread_mutex_unlock(&q_mu);
}
/** 返回 false：这是已经被换下来的旧窗，调用方什么都别做 */
static bool bind_view(JNIEnv *env, jobject thiz) {
  g_ui_env = env;
  if (!thiz) return true;
  if (!g_view_ref) take_view(env, thiz); // 同一个视图从窗口上摘下来又装回去
  return (*env)->IsSameObject(env, g_view_ref, thiz);
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeSetDataDir(JNIEnv *env, jobject thiz, jstring dirPath) {
  (void)thiz;
  if (!dirPath) return;
  const char *u = (*env)->GetStringUTFChars(env, dirPath, NULL);
  if (u && u[0]) setenv("KUAW_DATA_DIR", u, 1);
  if (u) (*env)->ReleaseStringUTFChars(env, dirPath, u);
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeInit(JNIEnv *env, jobject thiz, jstring jsPath, jfloat scale) {
  static bool started;
  g_ui_env = env;
  if (thiz) take_view(env, thiz);
  memset(g_mcache, 0, sizeof g_mcache);
  g_mcache_hits = 0;
  g_scale = scale > 0.f ? scale : 3.f;
  if (started) { // 换窗。再起一个引擎的话，两个会抢同一棵界面树，屏幕就白了
    if (g_field) field_leave(true);
    core_scale(g_scale);
    for (uint32_t i = 1; i < g_cap; i++) if (g_nodes[i].used) g_nodes[i].view = NULL; // 图片存在旧窗里，要重新送
#ifdef KUAW_WITH_EXT
    if (g_and_wv_ev_cb) g_and_wv_ev_cb(0u, WV_HOST_REPLACED, NULL, NULL, false, false);
#endif
    return;
  }
  started = true;
  core_reset();
  core_scale(g_scale);
  const char *path = jsPath ? (*env)->GetStringUTFChars(env, jsPath, NULL) : NULL;
#ifdef KUAW_BUNDLE
  js_start((path && path[0]) ? path : NULL);
#else
  (void)path;
#endif
  if (jsPath && path) (*env)->ReleaseStringUTFChars(env, jsPath, path);
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeReduceMotion(JNIEnv *env, jobject thiz, jboolean on) {
  if (!bind_view(env, thiz)) return;
  core_set_reduce_motion(on != JNI_FALSE);
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeDestroy(JNIEnv *env, jobject thiz) {
  if (thiz && g_view_ref && !(*env)->IsSameObject(env, g_view_ref, thiz)) return; // 新窗已经接手
  if (g_field) field_leave(true);
  pthread_mutex_lock(&q_mu);
  if (g_view_ref && env) {
    (*env)->DeleteGlobalRef(env, g_view_ref);
    g_view_ref = NULL;
    g_mid_measure = g_mid_frame = g_mid_sched_main = g_mid_wv_op = g_mid_tls = NULL;
  }
  pthread_mutex_unlock(&q_mu);
  drain_main_tasks_android();
  g_ui_env = NULL;
  atomic_store_explicit(&g_ui_tid_set, false, memory_order_release);
  free(g_ed_buf);
  g_ed_buf = NULL;
  g_ed_len = 0;
  free(g_and_clip);
  g_and_clip = NULL;
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeResize(
    JNIEnv *env, jobject thiz, jfloat w, jfloat h, jfloat scale, jfloat top, jfloat right, jfloat bottom, jfloat left) {
  if (!bind_view(env, thiz)) return;
  if (w > 0.f) g_win_w = w;
  if (h > 0.f) g_win_h = h;
  if (scale > 0.f && fabsf(scale - g_scale) > 0.01f) {
    g_scale = scale;
    core_scale(g_scale);
    memset(g_mcache, 0, sizeof g_mcache);
  }
  core_safe_insets(top, right, bottom, left);
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeKeyboard(JNIEnv *env, jobject thiz, jfloat heightDip) {
  if (!bind_view(env, thiz)) return;
  core_keyboard_inset(heightDip);
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeLifecycle(JNIEnv *env, jobject thiz, jint state) {
  if (!bind_view(env, thiz)) return;
  core_lifecycle((uint32_t)state);
}

JNIEXPORT jint JNICALL Java_dev_kuaw_KuawView_nativeStep(JNIEnv *env, jobject thiz, jlong nowNs, jobject directBuf) {
  if (!bind_view(env, thiz)) return 1; // 没东西可画。不能回 0，那是“缓冲区不够大”的意思
  drain_frames_android();
  uint64_t ts = nowNs > 0 ? (uint64_t)nowNs : kuaw_now();
  bool moving = core_flinging() ? core_fling_tick(ts) : false;
  moving |= core_anim_tick(ts, NULL); // 下面反正要重排，不用管它要不要
  uint64_t t0 = kuaw_now();
  g_measured = 0;
  g_fi.laid = core_layout(g_win_w, g_win_h);
  g_fi.measured = g_measured;
  field_sync();
  drain_main_tasks_android();
  KDamage dmg;
  core_take_damage(g_win_w, g_win_h, &dmg);
  g_fi.layout_ms = (double)(kuaw_now() - t0) / 1e6;

  uint8_t *ptr = (uint8_t *)(*env)->GetDirectBufferAddress(env, directBuf);
  jlong cap = (*env)->GetDirectBufferCapacity(env, directBuf);
  uint64_t td = kuaw_now();
  size_t n = (ptr && cap > 0) ? kuaw_android_encode_display_list(ptr, (size_t)cap) : 0;
  g_fi.draw_ms = (double)(kuaw_now() - td) / 1e6;
  g_draws++;
  if (!n) return 0;
  return (jint)((n & 0x3fffffffu) | (moving ? (1u << 30) : 0u));
}

JNIEXPORT jboolean JNICALL Java_dev_kuaw_KuawView_nativeTouch(JNIEnv *env, jobject thiz, jint action, jfloat x, jfloat y, jlong timeNs) {
  if (!bind_view(env, thiz)) return JNI_FALSE;
  uint64_t ts = timeNs > 0 ? (uint64_t)timeNs : kuaw_now();
  if (action == 0) {
    uint32_t id = 0;
    core_touch_down(x, y, ts, &id);
    return JNI_TRUE;
  }
  if (action == 2) {
    bool nl = false;
    bool moved = core_touch_move(x, y, ts, &nl);
    return (moved || nl) ? JNI_TRUE : JNI_FALSE;
  }
  if (action == 1) {
    bool fling = core_touch_up(x, y, ts);
    (void)fling;
    return JNI_TRUE;
  }
  core_touch_cancel();
  return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL Java_dev_kuaw_KuawView_nativeLongPress(JNIEnv *env, jobject thiz, jfloat x, jfloat y) {
  if (!bind_view(env, thiz)) return JNI_FALSE;
  core_touch_cancel();
  return core_context(x, y) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeOnInput(JNIEnv *env, jobject thiz, jstring text, jboolean composing) {
  if (!bind_view(env, thiz)) return;
  uint32_t ulen = 0;
  char *u = jni_get_utf8_alloc(env, text, &ulen);
  ed_store(u, ulen);
  free(u);
  g_ed_composing = composing != JNI_FALSE;
  field_changed();
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeBlurInput(JNIEnv *env, jobject thiz) {
  if (!bind_view(env, thiz)) return;
  if (g_field) field_leave(true);
}

JNIEXPORT jboolean JNICALL Java_dev_kuaw_KuawView_nativeKey(JNIEnv *env, jobject thiz, jstring key, jint mods) {
  if (!bind_view(env, thiz)) return JNI_FALSE;
  char *u = jni_get_utf8_alloc(env, key, NULL);
  bool handled = u[0] ? core_key(u, (uint32_t)mods) : false;
  free(u);
  return handled ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL Java_dev_kuaw_KuawView_nativeCollectAx(JNIEnv *env, jobject thiz, jobject directBuf) {
  if (!bind_view(env, thiz)) return 0;
  uint8_t *ptr = (uint8_t *)(*env)->GetDirectBufferAddress(env, directBuf);
  jlong cap = (*env)->GetDirectBufferCapacity(env, directBuf);
  if (!ptr || cap <= 0) return 0;
  return (jint)kuaw_android_encode_ax(ptr, (size_t)cap);
}

JNIEXPORT jboolean JNICALL Java_dev_kuaw_KuawView_nativeAxPress(JNIEnv *env, jobject thiz, jint id) {
  if (!bind_view(env, thiz)) return JNI_FALSE;
  return core_ax_press((uint32_t)id) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL Java_dev_kuaw_KuawView_nativeTakePendingCmd(JNIEnv *env, jobject thiz) {
  if (!bind_view(env, thiz)) return NULL; // 弹窗、选文件这些要在看得见的那扇窗里做
  pthread_mutex_lock(&q_mu);
  CmdItem *ci = ch;
  if (ci && !(ch = ci->next)) ct = &ch;
  pthread_mutex_unlock(&q_mu);
  if (!ci) return NULL;
  char hdr[96];
  int hl = snprintf(hdr, sizeof hdr, "%u\t%u\t%u\t%u\n", ci->req, ci->cmd, ci->a, ci->b);
  size_t tot = (size_t)hl + ci->len;
  char *out = malloc(tot + 1u);
  memcpy(out, hdr, (size_t)hl);
  if (ci->len) memcpy(out + hl, ci->s, ci->len);
  out[tot] = 0;
  jstring jres = jni_new_utf8(env, out, tot);
  free(out);
  free(ci);
  return jres;
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeReplyCmd(JNIEnv *env, jobject thiz, jint reqId, jint ok, jstring payload) {
  (void)thiz;
  uint32_t ulen = 0;
  char *u = jni_get_utf8_alloc(env, payload, &ulen);
  if (reqId != 0) host_emit(EV_REPLY, (uint32_t)reqId, ok >= 0 ? (uint32_t)ok : 0u, u, ulen);
  free(u);
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeHttpStream(JNIEnv *env, jobject thiz, jint reqId, jint seq, jstring payload) {
  (void)thiz;
  uint32_t ulen = 0;
  char *u = jni_get_utf8_alloc(env, payload, &ulen);
  if (reqId != 0) host_emit(EV_HTTP_STREAM, (uint32_t)reqId, seq >= 0 ? (uint32_t)seq : 0u, u, ulen);
  free(u);
}

#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
typedef struct MainTask {
  struct MainTask *next;
  void (*fn)(void *);
  void *ud;
} MainTask;
static MainTask *g_main_h, **g_main_t = &g_main_h;

static JNIEnv *ui_thread_env(void) {
  if (g_ui_env) return g_ui_env;
  JNIEnv *env = NULL;
  if (g_jvm && (*g_jvm)->GetEnv(g_jvm, (void **)&env, JNI_VERSION_1_6) == JNI_OK) return env;
  return NULL;
}

static void schedule_main_wakeup_locked(void) {
  JNIEnv *env = NULL;
  if (!g_jvm || !g_view_ref) return;
  if ((*g_jvm)->GetEnv(g_jvm, (void **)&env, JNI_VERSION_1_6) != JNI_OK &&
      (*g_jvm)->AttachCurrentThread(g_jvm, &env, NULL) != JNI_OK) {
    return;
  }
  if (g_mid_sched_main) (*env)->CallVoidMethod(env, g_view_ref, g_mid_sched_main);
  else if (g_mid_frame) (*env)->CallVoidMethod(env, g_view_ref, g_mid_frame);
}

static void drain_main_tasks_android(void) {
  pthread_mutex_lock(&q_mu);
  bool has_tasks = g_main_h != NULL;
  pthread_mutex_unlock(&q_mu);
  if (!has_tasks) return;
  if (g_view_ref && drain_frames_android()) {
    g_measured = 0;
    g_fi.laid = core_layout(g_win_w, g_win_h);
    g_fi.measured = g_measured;
    field_sync();
    pthread_mutex_lock(&q_mu);
    request_frame();
    pthread_mutex_unlock(&q_mu);
  }
  for (;;) {
    pthread_mutex_lock(&q_mu);
    MainTask *t = g_main_h;
    if (t && !(g_main_h = t->next)) g_main_t = &g_main_h;
    pthread_mutex_unlock(&q_mu);
    if (!t) break;
    if (t->fn) t->fn(t->ud);
    free(t);
  }
}

static void android_wv_set_callbacks(KuawAndroidWvEventFn on_ev, KuawAndroidWvEvalCbFn on_eval) {
  g_and_wv_ev_cb = on_ev;
  g_and_wv_eval_cb = on_eval;
}

static char *android_wv_host_op(
    int op_code, uint32_t wv_id, uint32_t aux_id, const char *s1, const char *s2, const float geom8[8]) {
  JNIEnv *env = ui_thread_env();
  if (!env || !g_view_ref || !g_mid_wv_op) return NULL;
  jstring js1 = s1 ? jni_new_utf8(env, s1, strlen(s1)) : NULL;
  jstring js2 = s2 ? jni_new_utf8(env, s2, strlen(s2)) : NULL;
  jfloatArray jg = NULL;
  if (geom8) {
    jg = (*env)->NewFloatArray(env, 8);
    if (jg) (*env)->SetFloatArrayRegion(env, jg, 0, 8, geom8);
  }
  jstring jret = (jstring)(*env)->CallObjectMethod(
    env, g_view_ref, g_mid_wv_op, (jint)op_code, (jint)wv_id, (jint)aux_id, js1, js2, jg);
  if (jg) (*env)->DeleteLocalRef(env, jg);
  if (js2) (*env)->DeleteLocalRef(env, js2);
  if (js1) (*env)->DeleteLocalRef(env, js1);
  if (!jret) return NULL;
  char *out = jni_get_utf8_alloc(env, jret, NULL);
  (*env)->DeleteLocalRef(env, jret);
  return out;
}

static const KuawAndroidWvHostApi g_android_wv_api = {
  android_wv_set_callbacks,
  android_wv_host_op,
};

static void *android_ext_root_view(void) { return (void *)g_view_ref; }
static float android_ext_scale(void) { return g_scale > 0.f ? g_scale : 3.0f; }
static float android_ext_page_scroll(void) { return 0.f; }
static bool android_ext_is_main(void) {
  return atomic_load_explicit(&g_ui_tid_set, memory_order_acquire) &&
         pthread_equal(pthread_self(), g_ui_tid) != 0;
}
static void android_ext_run_main(void (*fn)(void *), void *ud) {
  if (!fn) return;
  if (android_ext_is_main() && g_view_ref != NULL) {
    if (!core_applying() && drain_frames_android()) {
      g_measured = 0;
      g_fi.laid = core_layout(g_win_w, g_win_h);
      g_fi.measured = g_measured;
      field_sync();
    }
    fn(ud);
    return;
  }
  MainTask *t = (MainTask *)malloc(sizeof *t);
  if (!t) return;
  t->next = NULL;
  t->fn = fn;
  t->ud = ud;
  pthread_mutex_lock(&q_mu);
  bool first = !g_main_h;
  *g_main_t = t;
  g_main_t = &t->next;
  if (first) schedule_main_wakeup_locked();
  pthread_mutex_unlock(&q_mu);
}
static void *android_ext_aux_api(void) { return (void *)&g_android_wv_api; }

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeDrainMainTasks(JNIEnv *env, jobject thiz) {
  bind_view(env, thiz);
  drain_main_tasks_android();
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeWebViewEvent(
    JNIEnv *env, jobject thiz, jint wvId, jint kind, jstring s1, jstring s2, jboolean canBack, jboolean canFwd) {
  if (!bind_view(env, thiz)) return;
  if (!g_and_wv_ev_cb || wvId <= 0) return;
  char *u1 = jni_get_utf8_alloc(env, s1, NULL);
  char *u2 = jni_get_utf8_alloc(env, s2, NULL);
  g_and_wv_ev_cb((uint32_t)wvId, (int)kind, u1, u2, canBack != JNI_FALSE, canFwd != JNI_FALSE);
  free(u1);
  free(u2);
}

JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeWebViewEvalDone(
    JNIEnv *env, jobject thiz, jint evalId, jint ok, jstring result) {
  if (!bind_view(env, thiz)) return;
  if (!g_and_wv_eval_cb || evalId <= 0) return;
  char *u = jni_get_utf8_alloc(env, result, NULL);
  g_and_wv_eval_cb((uint32_t)evalId, ok != 0, u);
  free(u);
}
__attribute__((constructor)) static void android_ext_register_ui_bridge(void) {
  static const KuawExtUiBridge b = {
    KUAW_EXT_UI_ANDROID,
    android_ext_root_view,
    android_ext_scale,
    android_ext_page_scroll,
    android_ext_is_main,
    android_ext_run_main,
    android_ext_aux_api,
    NULL,
  };
  kuaw_ext_set_ui_bridge(&b);
}
#else
static void drain_main_tasks_android(void) {}
JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeDrainMainTasks(JNIEnv *env, jobject thiz) {
  (void)env; (void)thiz;
}
JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeWebViewEvent(
    JNIEnv *env, jobject thiz, jint wvId, jint kind, jstring s1, jstring s2, jboolean canBack, jboolean canFwd) {
  (void)env; (void)thiz; (void)wvId; (void)kind; (void)s1; (void)s2; (void)canBack; (void)canFwd;
}
JNIEXPORT void JNICALL Java_dev_kuaw_KuawView_nativeWebViewEvalDone(
    JNIEnv *env, jobject thiz, jint evalId, jint ok, jstring result) {
  (void)env; (void)thiz; (void)evalId; (void)ok; (void)result;
}
#endif
