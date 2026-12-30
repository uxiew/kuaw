// @kuaw-ext/htmlview：基于 litehtml v0.10（BSD-3，纯 C++17 + Gumbo HTML5，~400 KB）的零浏览器静态富 HTML 排版引擎。
// - 直接实现 litehtml::document_container 并通过 KuawExtSurfacePen 绘制到 K_SURFACE（零反向符号依赖）；
// - 严格防坑：零内置网络/cURL/不安全 TLS 代码，所有外部 CSS 与图片统一由上层通过 kuaw 原生系统 TLS fetch 获取后喂入。
#include "../ext_num.h"
#include <litehtml.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

struct HtmlFontDesc {
  float size_px;
  bool bold;
  bool italic;
  bool underline;
  bool strike;
  bool mono;
};

struct HtmlImageAsset {
  uint32_t w = 0;
  uint32_t h = 0;
  std::vector<uint32_t> argb_premul;
};

struct PaintCtx {
  void *g;
  const KuawExtSurfacePen *pen;
  float ox;
  float oy;
  float vw;
  float vh;
  float alpha;
};

static uint32_t pack_rgba(const litehtml::web_color &c, float alpha) {
  uint32_t a = (uint32_t)std::lround(std::clamp((float)c.alpha * alpha, 0.f, 255.f));
  return ((uint32_t)c.red << 24) | ((uint32_t)c.green << 16) | ((uint32_t)c.blue << 8) | a;
}

class KuawHtmlView;
static const KuawExtHostApi *g_hv_host = nullptr;
static ExtMu g_hv_mu = EXT_MU_INIT;

class KuawHtmlContainer final : public litehtml::document_container {
public:
  KuawHtmlView *owner = nullptr;
  std::vector<std::unique_ptr<HtmlFontDesc>> fonts;
  std::map<std::string, std::string> css_assets;
  std::map<std::string, HtmlImageAsset> img_assets;
  std::vector<std::string> pending_urls;
  std::string caption;
  std::string base_url;
  std::string last_clicked_url;
  float viewport_w = 640.f;
  float viewport_h = 480.f;
  float default_font_px = 14.f;

  const KuawExtSurfacePen *pen() const {
    const KuawExtUiBridge *ui = g_hv_host && g_hv_host->get_ui_bridge ? g_hv_host->get_ui_bridge() : nullptr;
    return ui ? ui->surface_pen : nullptr;
  }

  litehtml::uint_ptr create_font(const litehtml::font_description &descr, const litehtml::document *, litehtml::font_metrics *fm) override {
    auto f = std::make_unique<HtmlFontDesc>();
    f->size_px = descr.size > 0 ? (float)descr.size : default_font_px;
    f->bold = descr.weight >= 600;
    f->italic = descr.style == litehtml::font_style_italic;
    f->underline = (descr.decoration_line & litehtml::text_decoration_line_underline) != 0;
    f->strike = (descr.decoration_line & litehtml::text_decoration_line_line_through) != 0;
    std::string fam = descr.family;
    for (char &c : fam) c = (char)std::tolower((unsigned char)c);
    f->mono = fam.find("mono") != std::string::npos || fam.find("code") != std::string::npos || fam.find("consolas") != std::string::npos;
    if (fm) {
      float lh = std::ceil(f->size_px * 1.35f);
      fm->font_size = (litehtml::pixel_t)f->size_px;
      fm->ascent = (litehtml::pixel_t)std::ceil(f->size_px * 0.82f);
      fm->descent = (litehtml::pixel_t)std::max(2.f, lh - (float)fm->ascent);
      fm->height = (litehtml::pixel_t)lh;
      fm->x_height = (litehtml::pixel_t)std::ceil(f->size_px * 0.55f);
      fm->ch_width = (litehtml::pixel_t)std::ceil(f->size_px * 0.60f);
      fm->draw_spaces = true;
      fm->sub_shift = (litehtml::pixel_t)(f->size_px * 0.2f);
      fm->super_shift = (litehtml::pixel_t)(f->size_px * 0.35f);
    }
    HtmlFontDesc *raw = f.get();
    fonts.push_back(std::move(f));
    return (litehtml::uint_ptr)raw;
  }

  void delete_font(litehtml::uint_ptr) override {}

  litehtml::pixel_t text_width(const char *text, litehtml::uint_ptr hFont) override {
    if (!text || !text[0]) return 0;
    const auto *f = reinterpret_cast<const HtmlFontDesc *>(hFont);
    float sz = f ? f->size_px : default_font_px;
    uint32_t len = (uint32_t)std::strlen(text);
    const KuawExtSurfacePen *p = pen();
    if (p) {
      if (f && f->mono && p->cell) {
        float cw = 0.f, ch = 0.f;
        p->cell(sz, &cw, &ch);
        if (cw > 0.f) {
          uint32_t cols = 0;
          for (uint32_t i = 0; i < len;) {
            uint8_t c = (uint8_t)text[i];
            if (c < 0x80) { cols += 1; i += 1; }
            else if (c < 0xe0) { cols += 1; i += 2; }
            else if (c < 0xf0) { cols += 2; i += 3; }
            else { cols += 2; i += 4; }
          }
          return (litehtml::pixel_t)((float)cols * cw);
        }
      }
      if (p->measure) {
        float w = 0.f, h = 0.f;
        p->measure(text, len, sz, f ? f->bold : false, 0.f, &w, &h);
        return (litehtml::pixel_t)w;
      }
    }
    return (litehtml::pixel_t)((float)len * sz * 0.55f);
  }

  void draw_text(litehtml::uint_ptr hdc, const char *text, litehtml::uint_ptr hFont, litehtml::web_color color, const litehtml::position &pos) override {
    auto *pc = reinterpret_cast<PaintCtx *>(hdc);
    if (!pc || !pc->pen || !pc->pen->text || !text || !text[0]) return;
    float y = pc->oy + (float)pos.y;
    if (y + (float)pos.height < pc->oy - 32.f || y > pc->oy + pc->vh + 32.f) return;
    const auto *f = reinterpret_cast<const HtmlFontDesc *>(hFont);
    float sz = f ? f->size_px : default_font_px;
    uint32_t flags = 0;
    if (f) {
      if (f->bold) flags |= SURF_BOLD;
      if (f->italic) flags |= SURF_ITALIC;
      if (f->underline) flags |= SURF_UNDERLINE;
      if (f->strike) flags |= SURF_STRIKE;
    }
    float cw = 0.f;
    if (f && f->mono && pc->pen->cell) {
      float ch = 0.f;
      pc->pen->cell(sz, &cw, &ch);
    }
    pc->pen->text(pc->g, pc->ox + (float)pos.x, y, text, (uint32_t)std::strlen(text), cw, sz, flags, pack_rgba(color, pc->alpha));
  }

  litehtml::pixel_t pt_to_px(float pt) const override { return (litehtml::pixel_t)(pt * 96.f / 72.f); }
  litehtml::pixel_t get_default_font_size() const override { return (litehtml::pixel_t)default_font_px; }
  const char *get_default_font_name() const override { return "sans-serif"; }

  void draw_list_marker(litehtml::uint_ptr hdc, const litehtml::list_marker &marker) override {
    auto *pc = reinterpret_cast<PaintCtx *>(hdc);
    if (!pc || !pc->pen || !pc->pen->fill || marker.marker_type == litehtml::list_style_type_none) return;
    pc->pen->fill(pc->g, pc->ox + (float)marker.pos.x, pc->oy + (float)marker.pos.y,
                  std::max(3.f, (float)marker.pos.width), std::max(3.f, (float)marker.pos.height),
                  pack_rgba(marker.color, pc->alpha));
  }

  void record_pending(const char *src) {
    if (!src || !src[0] || pending_urls.size() >= 64) return;
    std::string s(src);
    if (img_assets.count(s) || css_assets.count(s)) return;
    if (std::find(pending_urls.begin(), pending_urls.end(), s) == pending_urls.end()) {
      pending_urls.push_back(s);
    }
  }

  void load_image(const char *src, const char *, bool) override { record_pending(src); }

  void get_image_size(const char *src, const char *, litehtml::size &sz) override {
    sz.width = 0;
    sz.height = 0;
    if (!src) return;
    auto it = img_assets.find(src);
    if (it != img_assets.end()) {
      sz.width = (litehtml::pixel_t)it->second.w;
      sz.height = (litehtml::pixel_t)it->second.h;
    }
  }

  void draw_image(litehtml::uint_ptr hdc, const litehtml::background_layer &layer, const std::string &url, const std::string &) override {
    auto *pc = reinterpret_cast<PaintCtx *>(hdc);
    if (!pc || !pc->pen || !pc->pen->blit_argb) return;
    auto it = img_assets.find(url);
    if (it == img_assets.end() || it->second.argb_premul.empty()) return;
    pc->pen->blit_argb(
      pc->g,
      pc->ox + (float)layer.border_box.x,
      pc->oy + (float)layer.border_box.y,
      (float)layer.border_box.width,
      (float)layer.border_box.height,
      it->second.argb_premul.data(),
      it->second.w,
      it->second.h,
      it->second.w,
      pc->alpha
    );
  }

  void draw_solid_fill(litehtml::uint_ptr hdc, const litehtml::background_layer &layer, const litehtml::web_color &color) override {
    auto *pc = reinterpret_cast<PaintCtx *>(hdc);
    if (!pc || !pc->pen || !pc->pen->fill || color.alpha == 0) return;
    pc->pen->fill(pc->g, pc->ox + (float)layer.border_box.x, pc->oy + (float)layer.border_box.y,
                  (float)layer.border_box.width, (float)layer.border_box.height, pack_rgba(color, pc->alpha));
  }

  void draw_linear_gradient(litehtml::uint_ptr hdc, const litehtml::background_layer &layer, const litehtml::background_layer::linear_gradient &grad) override {
    if (!grad.color_points.empty()) draw_solid_fill(hdc, layer, grad.color_points.front().color);
  }
  void draw_radial_gradient(litehtml::uint_ptr hdc, const litehtml::background_layer &layer, const litehtml::background_layer::radial_gradient &grad) override {
    if (!grad.color_points.empty()) draw_solid_fill(hdc, layer, grad.color_points.front().color);
  }
  void draw_conic_gradient(litehtml::uint_ptr hdc, const litehtml::background_layer &layer, const litehtml::background_layer::conic_gradient &grad) override {
    if (!grad.color_points.empty()) draw_solid_fill(hdc, layer, grad.color_points.front().color);
  }

  void draw_borders(litehtml::uint_ptr hdc, const litehtml::borders &b, const litehtml::position &p, bool) override {
    auto *pc = reinterpret_cast<PaintCtx *>(hdc);
    if (!pc || !pc->pen || !pc->pen->fill) return;
    float x = pc->ox + (float)p.x, y = pc->oy + (float)p.y, w = (float)p.width, h = (float)p.height;
    if (b.top.width > 0 && b.top.style != litehtml::border_style_none)
      pc->pen->fill(pc->g, x, y, w, (float)b.top.width, pack_rgba(b.top.color, pc->alpha));
    if (b.bottom.width > 0 && b.bottom.style != litehtml::border_style_none)
      pc->pen->fill(pc->g, x, y + h - (float)b.bottom.width, w, (float)b.bottom.width, pack_rgba(b.bottom.color, pc->alpha));
    if (b.left.width > 0 && b.left.style != litehtml::border_style_none)
      pc->pen->fill(pc->g, x, y, (float)b.left.width, h, pack_rgba(b.left.color, pc->alpha));
    if (b.right.width > 0 && b.right.style != litehtml::border_style_none)
      pc->pen->fill(pc->g, x + w - (float)b.right.width, y, (float)b.right.width, h, pack_rgba(b.right.color, pc->alpha));
  }

  void set_caption(const char *cap) override { caption = cap ? cap : ""; }
  void set_base_url(const char *bu) override { base_url = bu ? bu : ""; }
  void link(const std::shared_ptr<litehtml::document> &, const litehtml::element::ptr &) override {}
  void on_anchor_click(const char *url, const litehtml::element::ptr &) override;
  void on_mouse_event(const litehtml::element::ptr &, litehtml::mouse_event) override {}
  void set_cursor(const char *) override {}

  void transform_text(litehtml::string &text, litehtml::text_transform tt) override {
    if (tt == litehtml::text_transform_uppercase) {
      for (char &c : text) c = (char)std::toupper((unsigned char)c);
    } else if (tt == litehtml::text_transform_lowercase) {
      for (char &c : text) c = (char)std::tolower((unsigned char)c);
    } else if (tt == litehtml::text_transform_capitalize) {
      bool start = true;
      for (char &c : text) {
        if (std::isspace((unsigned char)c)) start = true;
        else if (start) { c = (char)std::toupper((unsigned char)c); start = false; }
      }
    }
  }

  void import_css(litehtml::string &text, const litehtml::string &url, litehtml::string &) override {
    auto it = css_assets.find(url);
    if (it != css_assets.end()) text = it->second;
    else record_pending(url.c_str());
  }

  void set_clip(const litehtml::position &, const litehtml::border_radiuses &) override {}
  void del_clip() override {}

  void get_viewport(litehtml::position &vp) const override {
    vp.x = 0;
    vp.y = 0;
    vp.width = (litehtml::pixel_t)viewport_w;
    vp.height = (litehtml::pixel_t)viewport_h;
  }

  litehtml::element::ptr create_element(const char *, const litehtml::string_map &, const std::shared_ptr<litehtml::document> &) override {
    return nullptr;
  }

  void get_media_features(litehtml::media_features &m) const override {
    m.type = litehtml::media_type_screen;
    m.width = (litehtml::pixel_t)viewport_w;
    m.height = (litehtml::pixel_t)viewport_h;
    m.device_width = m.width;
    m.device_height = m.height;
    m.color = 8;
    m.monochrome = 0;
    m.color_index = 256;
    m.resolution = 96;
  }

  void get_language(litehtml::string &lang, litehtml::string &culture) const override {
    lang = "zh";
    culture = "CN";
  }
};

class KuawHtmlView {
public:
  uint32_t id = 0;
  uint32_t node_id = 0;
  KuawHtmlContainer container;
  litehtml::document::ptr doc;
  std::string html_src;
  std::string user_css;
  float scroll_y = 0.f;
  uint32_t bg_rgba = 0xffffffffu;
  uint32_t anchor_clicks = 0;

  KuawHtmlView() { container.owner = this; }

  void rebuild_and_layout() {
    container.fonts.clear();
    if (html_src.empty()) {
      doc.reset();
      return;
    }
    doc = litehtml::document::createFromString(html_src.c_str(), &container, litehtml::master_css, user_css.c_str());
    if (doc) {
      doc->render((litehtml::pixel_t)std::max(64.f, container.viewport_w));
      clamp_scroll();
    }
  }

  void clamp_scroll() {
    float content_h = doc ? (float)doc->height() : 0.f;
    float max_sc = std::max(0.f, content_h - container.viewport_h);
    scroll_y = std::clamp(scroll_y, 0.f, max_sc);
  }
};

void KuawHtmlContainer::on_anchor_click(const char *url, const litehtml::element::ptr &) {
  if (!url || !owner) return;
  last_clicked_url = url;
  owner->anchor_clicks++;
  if (g_hv_host && g_hv_host->emit_event) {
    ExtStr ev = {};
    ext_str_add(&ev, "{\"viewId\":");
    ext_str_add_i64(&ev, owner->id);
    ext_str_add(&ev, ",\"url\":");
    ext_str_add_json_str(&ev, url);
    ext_str_add_ch(&ev, '}');
    g_hv_host->emit_event("htmlview", "link", ev.b ? ev.b : "{}", ev.len);
    ext_str_free(&ev);
  }
}

static std::map<uint32_t, std::unique_ptr<KuawHtmlView>> g_views;
static uint32_t g_next_view_id = 1;

static void hv_surf_paint(void *ud, void *g, const float box[4], const float dirty[4], float alpha) {
  (void)dirty;
  uint32_t vid = (uint32_t)(uintptr_t)ud;
  const KuawExtUiBridge *ui = g_hv_host && g_hv_host->get_ui_bridge ? g_hv_host->get_ui_bridge() : nullptr;
  const KuawExtSurfacePen *pen = ui ? ui->surface_pen : nullptr;
  if (!pen) return;
  ext_mu_lock(&g_hv_mu);
  auto it = g_views.find(vid);
  if (it == g_views.end()) {
    ext_mu_unlock(&g_hv_mu);
    return;
  }
  KuawHtmlView *v = it->second.get();
  if (v->bg_rgba & 255u) {
    uint32_t a = (uint32_t)std::lround((float)(v->bg_rgba & 255u) * alpha);
    pen->fill(g, box[0], box[1], box[2], box[3], (v->bg_rgba & 0xffffff00u) | a);
  }
  if (v->doc) {
    PaintCtx pc = {g, pen, box[0], box[1] - v->scroll_y, box[2], box[3], alpha};
    litehtml::position clip(0, (litehtml::pixel_t)v->scroll_y, (litehtml::pixel_t)box[2], (litehtml::pixel_t)box[3]);
    v->doc->draw((litehtml::uint_ptr)&pc, 0, 0, &clip);
  }
  ext_mu_unlock(&g_hv_mu);
}

static void hv_surf_resize(void *ud, float w, float h, float scale) {
  (void)scale;
  uint32_t vid = (uint32_t)(uintptr_t)ud;
  ext_mu_lock(&g_hv_mu);
  auto it = g_views.find(vid);
  if (it != g_views.end()) {
    KuawHtmlView *v = it->second.get();
    v->container.viewport_w = std::max(32.f, w);
    v->container.viewport_h = std::max(32.f, h);
    if (v->doc) {
      v->doc->render((litehtml::pixel_t)v->container.viewport_w);
      v->clamp_scroll();
    }
  }
  ext_mu_unlock(&g_hv_mu);
}

static bool hv_surf_pointer(void *ud, uint32_t phase, uint32_t button, float x, float y, uint32_t mods) {
  (void)mods;
  if (button != 0) return false;
  uint32_t vid = (uint32_t)(uintptr_t)ud;
  bool need_redraw = false;
  uint32_t nid = 0;
  ext_mu_lock(&g_hv_mu);
  auto it = g_views.find(vid);
  if (it != g_views.end() && it->second->doc) {
    KuawHtmlView *v = it->second.get();
    nid = v->node_id;
    litehtml::position::vector redraw_boxes;
    litehtml::pixel_t dx = (litehtml::pixel_t)x;
    litehtml::pixel_t dy = (litehtml::pixel_t)(y + v->scroll_y);
    if (phase == SURF_DOWN) need_redraw = v->doc->on_lbutton_down(dx, dy, dx, dy, redraw_boxes) || true;
    else if (phase == SURF_UP) need_redraw = v->doc->on_lbutton_up(dx, dy, dx, dy, redraw_boxes) || true;
    else if (phase == SURF_HOVER || phase == SURF_DRAG) need_redraw = v->doc->on_mouse_over(dx, dy, dx, dy, redraw_boxes);
  }
  ext_mu_unlock(&g_hv_mu);
  if (need_redraw && nid && g_hv_host && g_hv_host->surface_damage) {
    g_hv_host->surface_damage(nid, nullptr);
  }
  return phase == SURF_DOWN || need_redraw;
}

static bool hv_surf_wheel(void *ud, float x, float y, float dy, uint32_t mods) {
  (void)x; (void)y; (void)mods;
  uint32_t vid = (uint32_t)(uintptr_t)ud;
  uint32_t nid = 0;
  bool moved = false;
  ext_mu_lock(&g_hv_mu);
  auto it = g_views.find(vid);
  if (it != g_views.end() && it->second->doc) {
    KuawHtmlView *v = it->second.get();
    float before = v->scroll_y;
    v->scroll_y -= dy * 36.f;
    v->clamp_scroll();
    moved = std::fabs(v->scroll_y - before) > 0.01f;
    nid = v->node_id;
  }
  ext_mu_unlock(&g_hv_mu);
  if (moved && nid && g_hv_host && g_hv_host->surface_damage) {
    g_hv_host->surface_damage(nid, nullptr);
  }
  return moved;
}

static void hv_surf_drop(void *ud) {
  uint32_t vid = (uint32_t)(uintptr_t)ud;
  ext_mu_lock(&g_hv_mu);
  auto it = g_views.find(vid);
  if (it != g_views.end()) it->second->node_id = 0;
  ext_mu_unlock(&g_hv_mu);
}

static const KSurfaceOps HV_SURF_OPS = {
  hv_surf_paint,
  hv_surf_resize,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  hv_surf_pointer,
  hv_surf_wheel,
  nullptr,
  hv_surf_drop,
};

struct HvBindTask {
  uint32_t vid;
  uint32_t node_id;
  bool bind;
};

static void hv_bind_on_main(void *arg) {
  auto *t = static_cast<HvBindTask *>(arg);
  if (g_hv_host && g_hv_host->surface_bind && t->node_id) {
    if (t->bind) {
      g_hv_host->surface_bind(t->node_id, &HV_SURF_OPS, (void *)(uintptr_t)t->vid);
      g_hv_host->surface_damage(t->node_id, nullptr);
    } else {
      g_hv_host->surface_bind(t->node_id, nullptr, nullptr);
    }
  }
  const KuawExtUiBridge *ui = g_hv_host && g_hv_host->get_ui_bridge ? g_hv_host->get_ui_bridge() : nullptr;
  if (ui && ui->surface_pen && ui->surface_pen->request_frame) ui->surface_pen->request_frame();
  delete t;
}

static void hv_schedule_bind(uint32_t vid, uint32_t node_id, bool bind) {
  if (!node_id) return;
  const KuawExtUiBridge *ui = g_hv_host && g_hv_host->get_ui_bridge ? g_hv_host->get_ui_bridge() : nullptr;
  auto *t = new HvBindTask{vid, node_id, bind};
  if (ui && ui->run_on_main) ui->run_on_main(hv_bind_on_main, t);
  else hv_bind_on_main(t);
}

static void hv_damage_on_main(void *arg) {
  uint32_t nid = (uint32_t)(uintptr_t)arg;
  if (nid && g_hv_host && g_hv_host->surface_damage) g_hv_host->surface_damage(nid, nullptr);
  const KuawExtUiBridge *ui = g_hv_host && g_hv_host->get_ui_bridge ? g_hv_host->get_ui_bridge() : nullptr;
  if (ui && ui->surface_pen && ui->surface_pen->request_frame) ui->surface_pen->request_frame();
}

static void hv_request_damage(uint32_t node_id) {
  if (!node_id) return;
  const KuawExtUiBridge *ui = g_hv_host && g_hv_host->get_ui_bridge ? g_hv_host->get_ui_bridge() : nullptr;
  if (ui && ui->run_on_main) ui->run_on_main(hv_damage_on_main, (void *)(uintptr_t)node_id);
  else hv_damage_on_main((void *)(uintptr_t)node_id);
}

static void hv_create(KuawExtCall *call, KuawExtResult *res) {
  float w = (float)ext_json_f64(call->text, "width", 640.0);
  float h = (float)ext_json_f64(call->text, "height", 480.0);
  float fs = (float)ext_json_f64(call->text, "fontSize", 14.0);
  uint32_t bg = (uint32_t)ext_json_i64(call->text, "bgRgba", 0xffffffffLL);
  ext_mu_lock(&g_hv_mu);
  uint32_t vid = g_next_view_id++;
  auto v = std::make_unique<KuawHtmlView>();
  v->id = vid;
  v->container.viewport_w = std::max(32.f, w);
  v->container.viewport_h = std::max(32.f, h);
  v->container.default_font_px = std::clamp(fs, 8.f, 48.f);
  v->bg_rgba = bg;
  g_views[vid] = std::move(v);
  ext_mu_unlock(&g_hv_mu);
  ExtStr out = {};
  ext_str_add(&out, "{\"viewId\":");
  ext_str_add_i64(&out, vid);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void hv_attach(KuawExtCall *call, KuawExtResult *res) {
  uint32_t vid = (uint32_t)ext_json_i64(call->text, "viewId", 0);
  uint32_t nid = (uint32_t)ext_json_i64(call->text, "nodeId", 0);
  ext_mu_lock(&g_hv_mu);
  auto it = g_views.find(vid);
  if (it == g_views.end() || !nid) {
    ext_mu_unlock(&g_hv_mu);
    kuaw_ext_err(res, call->host, "无效的 viewId 或 nodeId");
    return;
  }
  it->second->node_id = nid;
  ext_mu_unlock(&g_hv_mu);
  hv_schedule_bind(vid, nid, true);
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static void hv_set_html(KuawExtCall *call, KuawExtResult *res) {
  uint32_t vid = (uint32_t)ext_json_i64(call->text, "viewId", 0);
  size_t css_len = 0, html_json_len = 0;
  char *css = ext_json_str_alloc(call->text, "css", &css_len);
  char *html_json = nullptr;
  const char *html_ptr = nullptr;
  size_t html_len = 0;
  if (call->input && call->input_len) {
    html_ptr = (const char *)call->input;
    html_len = call->input_len;
  } else {
    html_json = ext_json_str_alloc(call->text, "html", &html_json_len);
    html_ptr = html_json ? html_json : "";
    html_len = html_json_len;
  }
  ext_mu_lock(&g_hv_mu);
  auto it = g_views.find(vid);
  if (it == g_views.end()) {
    ext_mu_unlock(&g_hv_mu);
    free(css);
    free(html_json);
    kuaw_ext_err(res, call->host, "找不到 htmlview 实例");
    return;
  }
  KuawHtmlView *v = it->second.get();
  v->html_src.assign(html_ptr, html_len);
  if (css) v->user_css.assign(css, css_len);
  v->container.pending_urls.clear();
  v->rebuild_and_layout();
  float cw = v->doc ? (float)v->doc->width() : 0.f;
  float ch = v->doc ? (float)v->doc->height() : 0.f;
  uint32_t nid = v->node_id;
  ExtStr out = {};
  ext_str_add(&out, "{\"width\":");
  ext_str_add_f64(&out, cw, 1);
  ext_str_add(&out, ",\"height\":");
  ext_str_add_f64(&out, ch, 1);
  ext_str_add(&out, ",\"title\":");
  ext_str_add_json_str(&out, v->container.caption.c_str());
  ext_str_add(&out, ",\"pendingUrls\":[");
  for (size_t i = 0; i < v->container.pending_urls.size(); i++) {
    if (i) ext_str_add_ch(&out, ',');
    ext_str_add_json_str(&out, v->container.pending_urls[i].c_str());
  }
  ext_str_add(&out, "]}");
  ext_mu_unlock(&g_hv_mu);
  free(css);
  free(html_json);
  hv_request_damage(nid);
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void hv_set_asset(KuawExtCall *call, KuawExtResult *res) {
  uint32_t vid = (uint32_t)ext_json_i64(call->text, "viewId", 0);
  size_t url_len = 0, kind_len = 0;
  char *url = ext_json_str_alloc(call->text, "url", &url_len);
  char *kind = ext_json_str_alloc(call->text, "kind", &kind_len);
  uint32_t w = (uint32_t)ext_json_i64(call->text, "width", 0);
  uint32_t h = (uint32_t)ext_json_i64(call->text, "height", 0);
  if (!url) {
    free(kind);
    kuaw_ext_err(res, call->host, "缺少资源 url");
    return;
  }
  ext_mu_lock(&g_hv_mu);
  auto it = g_views.find(vid);
  if (it == g_views.end()) {
    ext_mu_unlock(&g_hv_mu);
    free(url);
    free(kind);
    kuaw_ext_err(res, call->host, "找不到 htmlview 实例");
    return;
  }
  KuawHtmlView *v = it->second.get();
  if (kind && std::strcmp(kind, "image") == 0 && call->input && w > 0 && h > 0 && w <= 8192u && h <= 8192u && call->input_len >= (size_t)w * (size_t)h * 4u) {
    HtmlImageAsset img;
    img.w = w;
    img.h = h;
    img.argb_premul.resize((size_t)w * h);
    std::memcpy(img.argb_premul.data(), call->input, (size_t)w * h * 4u);
    v->container.img_assets[std::string(url, url_len)] = std::move(img);
  } else if (call->input && call->input_len) {
    v->container.css_assets[std::string(url, url_len)].assign((const char *)call->input, call->input_len);
  }
  v->rebuild_and_layout();
  uint32_t nid = v->node_id;
  float ch = v->doc ? (float)v->doc->height() : 0.f;
  ext_mu_unlock(&g_hv_mu);
  free(url);
  free(kind);
  hv_request_damage(nid);
  ExtStr out = {};
  ext_str_add(&out, "{\"ok\":true,\"height\":");
  ext_str_add_f64(&out, ch, 1);
  ext_str_add_ch(&out, '}');
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void hv_metrics(KuawExtCall *call, KuawExtResult *res) {
  uint32_t vid = (uint32_t)ext_json_i64(call->text, "viewId", 0);
  ext_mu_lock(&g_hv_mu);
  auto it = g_views.find(vid);
  if (it == g_views.end()) {
    ext_mu_unlock(&g_hv_mu);
    kuaw_ext_err(res, call->host, "找不到 htmlview 实例");
    return;
  }
  KuawHtmlView *v = it->second.get();
  ExtStr out = {};
  ext_str_add(&out, "{\"width\":");
  ext_str_add_f64(&out, v->doc ? (double)v->doc->width() : 0.0, 1);
  ext_str_add(&out, ",\"height\":");
  ext_str_add_f64(&out, v->doc ? (double)v->doc->height() : 0.0, 1);
  ext_str_add(&out, ",\"scrollY\":");
  ext_str_add_f64(&out, v->scroll_y, 1);
  ext_str_add(&out, ",\"title\":");
  ext_str_add_json_str(&out, v->container.caption.c_str());
  ext_str_add(&out, ",\"anchorClicks\":");
  ext_str_add_i64(&out, v->anchor_clicks);
  ext_str_add(&out, ",\"lastUrl\":");
  ext_str_add_json_str(&out, v->container.last_clicked_url.c_str());
  ext_str_add_ch(&out, '}');
  ext_mu_unlock(&g_hv_mu);
  kuaw_ext_ok_text(res, call->host, out.b, out.len);
  ext_str_free(&out);
}

static void hv_destroy(KuawExtCall *call, KuawExtResult *res) {
  uint32_t vid = (uint32_t)ext_json_i64(call->text, "viewId", 0);
  uint32_t nid = 0;
  ext_mu_lock(&g_hv_mu);
  auto it = g_views.find(vid);
  if (it != g_views.end()) {
    nid = it->second->node_id;
    g_views.erase(it);
  }
  ext_mu_unlock(&g_hv_mu);
  if (nid) hv_schedule_bind(vid, nid, false);
  kuaw_ext_ok_cstr(res, call->host, "{\"ok\":true}");
}

static bool hv_on_init(const KuawExtHostApi *host, void **out_state) {
  g_hv_host = host;
  if (out_state) *out_state = nullptr;
  return true;
}

static void hv_on_cleanup(const KuawExtHostApi *, void *) {
  ext_mu_lock(&g_hv_mu);
  g_views.clear();
  ext_mu_unlock(&g_hv_mu);
  g_hv_host = nullptr;
}

static const KuawExtMethod HV_METHODS[] = {
  {"create", hv_create, KUAW_EXT_SYNC},
  {"attach", hv_attach, KUAW_EXT_SYNC},
  {"setHtml", hv_set_html, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"setAsset", hv_set_asset, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"metrics", hv_metrics, KUAW_EXT_SYNC},
  {"destroy", hv_destroy, KUAW_EXT_SYNC},
};

static const KuawExtensionV1 HV_EXT = {
  KUAW_EXT_ABI_V1,
  "htmlview",
  "0.10.0",
  hv_on_init,
  hv_on_cleanup,
  HV_METHODS,
  sizeof(HV_METHODS) / sizeof(HV_METHODS[0]),
};

} // namespace

extern "C" KUAW_EXT_EXPORT const KuawExtensionV1 *kuaw_ext_entry(void) { return &HV_EXT; }
