// Squash VR native shell: the 2D canvas natives (see canvas.h). The page keeps the drawing state (colours, fonts,
// line styles: js/prelude.js); the path, the transform and the clip are PlutoVG's. As in a browser, fill() and
// stroke() keep the path, and fillRect() and the text leave it alone.
#include "canvas.h"
#include "shell.h"
#include <plutovg.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace shell {

static const char* FONT_FILES[] = { "fonts/Inter-Regular.otf", "fonts/Inter-Medium.otf", "fonts/Inter-SemiBold.otf",
                                    "fonts/Inter-Bold.otf", "fonts/Inter-ExtraBold.otf", "fonts/Inter-Black.otf" };

Canvas2D::~Canvas2D() {
  if (canvas) plutovg_canvas_destroy(canvas);
  if (surface) plutovg_surface_destroy(surface);
}
void Canvas2D::resize(int nw, int nh) {
  if (canvas) plutovg_canvas_destroy(canvas);
  if (surface) plutovg_surface_destroy(surface);
  w = nw > 0 ? nw : 1; h = nh > 0 ? nh : 1;
  surface = plutovg_surface_create(w, h);
  canvas = plutovg_canvas_create(surface);
}

CanvasStore::CanvasStore(Runtime* rt) : rt_(rt) {}
CanvasStore::~CanvasStore() {
  items.clear();
  for (auto& e : text_) if (e.second.s) plutovg_surface_destroy(e.second.s);
  for (auto* f : faces_) if (f) plutovg_font_face_destroy(f);
}
int CanvasStore::create(int w, int h) {
  auto c = std::make_unique<Canvas2D>();
  c->resize(w, h);
  int id = next++;
  items[id] = std::move(c);
  return id;
}
plutovg_font_face* CanvasStore::face(int i) {
  if (!loaded_) {
    loaded_ = true;
    for (const char* f : FONT_FILES) {
      auto* data = new std::vector<uint8_t>();
      plutovg_font_face* face = nullptr;
      if (rt_->host->readAsset(f, *data) && !data->empty())
        face = plutovg_font_face_load_from_data(data->data(), (unsigned)data->size(), 0, [](void* p) { delete static_cast<std::vector<uint8_t>*>(p); }, data);
      else { delete data; rt_->host->log(2, std::string("canvas: font missing: ") + f); }
      faces_.push_back(face);
    }
  }
  if (i < 0 || i >= (int)faces_.size()) i = 0;
  if (!faces_[i]) for (auto* f : faces_) if (f) return f;
  return faces_[i];
}
// one row of premultiplied ARGB words (little-endian: B, G, R, A bytes) as RGBA bytes
static inline void convertRow(const uint32_t* src, uint32_t* dst, int n, bool premul) {
  if (premul) {
    for (int x = 0; x < n; x++) { uint32_t p = src[x]; dst[x] = (p & 0xFF00FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16); }
    return;
  }
  for (int x = 0; x < n; x++) {
    uint32_t p = src[x], a = p >> 24;
    if (a == 255 || a == 0) { dst[x] = (p & 0xFF00FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16); continue; }
    uint32_t r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
    r = (r * 255 + a / 2) / a; g = (g * 255 + a / 2) / a; b = (b * 255 + a / 2) / a;
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    dst[x] = (a << 24) | (b << 16) | (g << 8) | r;
  }
}
bool CanvasStore::rgba(int id, bool premul, bool flipY, std::vector<uint8_t>& out, int* w, int* h) {
  int y0, y1;
  return rgbaUpdate(id, premul, flipY, out, false, w, h, &y0, &y1);
}
bool CanvasStore::rgbaUpdate(int id, bool premul, bool flipY, std::vector<uint8_t>& out, bool keep, int* w, int* h, int* y0, int* y1) {
  Canvas2D* c = get(id);
  if (!c) return false;
  *w = c->w; *h = c->h;
  size_t rowBytes = (size_t)c->w * 4, total = rowBytes * c->h;
  if (out.size() != total) { out.resize(total); keep = false; }
  const uint8_t* src = plutovg_surface_get_data(c->surface);
  int stride = plutovg_surface_get_stride(c->surface);
  *y0 = c->h; *y1 = -1;
  std::vector<uint32_t> row(keep ? c->w : 0);
  for (int y = 0; y < c->h; y++) {
    const uint32_t* s = reinterpret_cast<const uint32_t*>(src + (size_t)stride * y);
    int oy = flipY ? c->h - 1 - y : y;
    uint32_t* o = reinterpret_cast<uint32_t*>(out.data() + rowBytes * oy);
    if (keep) {
      convertRow(s, row.data(), c->w, premul);
      if (!memcmp(row.data(), o, rowBytes)) continue;
      memcpy(o, row.data(), rowBytes);
    } else convertRow(s, o, c->w, premul);
    if (oy < *y0) *y0 = oy;
    if (oy > *y1) *y1 = oy;
  }
  return true;
}

// ---------------------------------------------------------------- natives
#define CV Runtime* rt = Runtime::from(a.GetIsolate()); v8::Isolate* iso = a.GetIsolate(); (void)iso; \
  Canvas2D* C = rt->canvas->get(inum(a, 0)); if (!C) return; plutovg_canvas_t* cv = C->canvas

// the current path, kept aside while something else is drawn
struct KeepPath {
  plutovg_canvas_t* cv; plutovg_path_t* saved;
  explicit KeepPath(plutovg_canvas_t* c) : cv(c), saved(plutovg_path_clone(plutovg_canvas_get_path(c))) {}
  ~KeepPath() { plutovg_canvas_new_path(cv); plutovg_canvas_add_path(cv, saved); plutovg_path_destroy(saved); }
};

static void c2dNew(const Args& a) { Runtime* rt = Runtime::from(a.GetIsolate()); a.GetReturnValue().Set(rt->canvas->create(inum(a, 0), inum(a, 1))); }
static void c2dResize(const Args& a) { CV; C->resize(inum(a, 1), inum(a, 2)); }
static void c2dSave(const Args& a) { CV; plutovg_canvas_save(cv); }
static void c2dRestore(const Args& a) { CV; plutovg_canvas_restore(cv); }
static void c2dMatrix(const Args& a) {
  CV;
  plutovg_matrix_t m;
  plutovg_matrix_init(&m, (float)num(a, 2), (float)num(a, 3), (float)num(a, 4), (float)num(a, 5), (float)num(a, 6), (float)num(a, 7));
  if (inum(a, 1)) plutovg_canvas_transform(cv, &m); else plutovg_canvas_set_matrix(cv, &m);
}
static void c2dPath(const Args& a) {
  CV;
  auto f = [&](int i) { return (float)num(a, i); };
  switch (inum(a, 1)) {
    case 0: plutovg_canvas_new_path(cv); break;
    case 1: plutovg_canvas_close_path(cv); break;
    case 2: plutovg_canvas_move_to(cv, f(2), f(3)); break;
    case 3: {
      plutovg_path_t* p = plutovg_canvas_get_path(cv);
      if (plutovg_path_get_elements(p, nullptr) == 0) plutovg_canvas_move_to(cv, f(2), f(3)); else plutovg_canvas_line_to(cv, f(2), f(3));
      break;
    }
    case 4: plutovg_canvas_quad_to(cv, f(2), f(3), f(4), f(5)); break;
    case 5: plutovg_canvas_cubic_to(cv, f(2), f(3), f(4), f(5), f(6), f(7)); break;
    case 6: if (f(4) >= 0) plutovg_canvas_arc(cv, f(2), f(3), f(4), f(5), f(6), inum(a, 7) != 0); break;
    case 7: {        // arcTo(x1, y1, x2, y2, r), as the HTML canvas has it
      float x1 = f(2), y1 = f(3), x2 = f(4), y2 = f(5), r = f(6), x0, y0;
      plutovg_path_t* p = plutovg_canvas_get_path(cv);
      if (plutovg_path_get_elements(p, nullptr) == 0) { plutovg_canvas_move_to(cv, x1, y1); break; }
      plutovg_canvas_get_current_point(cv, &x0, &y0);
      double v1x = x0 - x1, v1y = y0 - y1, v2x = x2 - x1, v2y = y2 - y1, l1 = std::hypot(v1x, v1y), l2 = std::hypot(v2x, v2y);
      double cross = v1x * v2y - v1y * v2x;
      if (r <= 0 || l1 < 1e-6 || l2 < 1e-6 || std::fabs(cross) < 1e-9 * l1 * l2) { plutovg_canvas_line_to(cv, x1, y1); break; }
      v1x /= l1; v1y /= l1; v2x /= l2; v2y /= l2;
      double th = std::acos(std::max(-1.0, std::min(1.0, v1x * v2x + v1y * v2y))), t = r / std::tan(th / 2);
      double t1x = x1 + v1x * t, t1y = y1 + v1y * t, t2x = x1 + v2x * t, t2y = y1 + v2y * t;
      double bx = v1x + v2x, by = v1y + v2y, bl = std::hypot(bx, by), dc = r / std::sin(th / 2);
      double cx = x1 + bx / bl * dc, cy = y1 + by / bl * dc;
      plutovg_canvas_line_to(cv, (float)t1x, (float)t1y);
      plutovg_canvas_arc(cv, (float)cx, (float)cy, r, (float)std::atan2(t1y - cy, t1x - cx), (float)std::atan2(t2y - cy, t2x - cx), cross > 0);
      break;
    }
    case 8: plutovg_canvas_rect(cv, f(2), f(3), f(4), f(5)); break;
    case 9: {        // ellipse(x, y, rx, ry, rotation, a0, a1, ccw): a unit arc, scaled and turned
      plutovg_path_t* e = plutovg_path_create();
      plutovg_path_t* p = plutovg_canvas_get_path(cv);
      bool empty = plutovg_path_get_elements(p, nullptr) == 0;
      plutovg_path_add_arc(e, 0, 0, 1, f(7), f(8), inum(a, 9) != 0);
      plutovg_matrix_t m, s, r2, t;      // (PlutoVG: multiply(m, a, b) applies a, then b)
      plutovg_matrix_init_scale(&s, f(4), f(5));
      plutovg_matrix_init_rotate(&r2, f(6));
      plutovg_matrix_init_translate(&t, f(2), f(3));
      plutovg_matrix_multiply(&m, &s, &r2);
      plutovg_matrix_multiply(&m, &m, &t);
      plutovg_path_transform(e, &m);
      if (!empty) {        // a line from where the path is to the arc's start, as arc() draws
        const plutovg_path_element_t* el = nullptr;
        if (plutovg_path_get_elements(e, &el) > 0) plutovg_canvas_line_to(cv, el[1].point.x, el[1].point.y);
      }
      plutovg_canvas_add_path(cv, e);
      plutovg_path_destroy(e);
      break;
    }
  }
}
static void setColor(plutovg_canvas_t* cv, const Args& a, int i) {
  if (num(a, i) < 0) return;      // a gradient set before
  plutovg_canvas_set_rgba(cv, (float)num(a, i), (float)num(a, i + 1), (float)num(a, i + 2), (float)num(a, i + 3));
}
static void c2dFill(const Args& a) {
  CV;
  setColor(cv, a, 1);
  plutovg_canvas_set_fill_rule(cv, inum(a, 5) ? PLUTOVG_FILL_RULE_EVEN_ODD : PLUTOVG_FILL_RULE_NON_ZERO);
  plutovg_canvas_fill_preserve(cv);
}
static void c2dStrokeStyle(const Args& a) {
  CV;
  plutovg_canvas_set_line_width(cv, (float)num(a, 1));
  plutovg_canvas_set_line_cap(cv, (plutovg_line_cap_t)inum(a, 2));
  plutovg_canvas_set_line_join(cv, (plutovg_line_join_t)inum(a, 3));
  plutovg_canvas_set_miter_limit(cv, (float)num(a, 4));
  std::vector<float> d;
  if (a[5]->IsArray()) {
    auto arr = a[5].As<v8::Array>();
    auto ctx = iso->GetCurrentContext();
    for (uint32_t i = 0; i < arr->Length(); i++) d.push_back((float)arr->Get(ctx, i).ToLocalChecked()->NumberValue(ctx).FromMaybe(0));
  }
  plutovg_canvas_set_dash(cv, (float)num(a, 6), d.empty() ? nullptr : d.data(), (int)d.size());
}
static void c2dStroke(const Args& a) { CV; setColor(cv, a, 1); plutovg_canvas_stroke_preserve(cv); }
static void c2dClip(const Args& a) {
  CV;
  plutovg_canvas_set_fill_rule(cv, inum(a, 1) ? PLUTOVG_FILL_RULE_EVEN_ODD : PLUTOVG_FILL_RULE_NON_ZERO);
  plutovg_canvas_clip_preserve(cv);
}
static void c2dRect(const Args& a) {
  CV;
  KeepPath keep(cv);
  int kind = inum(a, 1);
  float x = (float)num(a, 2), y = (float)num(a, 3), w = (float)num(a, 4), h = (float)num(a, 5);
  plutovg_canvas_new_path(cv);
  plutovg_canvas_rect(cv, x, y, w, h);
  if (kind == 2) {
    plutovg_canvas_save(cv);
    plutovg_canvas_set_operator(cv, PLUTOVG_OPERATOR_CLEAR);
    plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_NON_ZERO);
    plutovg_canvas_fill_preserve(cv);
    plutovg_canvas_restore(cv);
  } else {
    setColor(cv, a, 6);
    if (kind == 1) plutovg_canvas_stroke_preserve(cv);
    else { plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_NON_ZERO); plutovg_canvas_fill_preserve(cv); }
  }
}
// UTF-8 to code points
static std::vector<uint32_t> codepoints(const std::string& s) {
  std::vector<uint32_t> out;
  for (size_t i = 0; i < s.size();) {
    uint8_t c = s[i];
    uint32_t cp; int n;
    if (c < 0x80) { cp = c; n = 1; } else if ((c >> 5) == 6) { cp = c & 31; n = 2; } else if ((c >> 4) == 14) { cp = c & 15; n = 3; } else { cp = c & 7; n = 4; }
    for (int k = 1; k < n && i + k < s.size(); k++) cp = (cp << 6) | (s[i + k] & 63);
    out.push_back(cp);
    i += n;
  }
  return out;
}
static float glyphs(plutovg_font_face_t* face, float size, float spacing, const std::vector<uint32_t>& cps, plutovg_path_t* path) {
  float x = 0;
  for (uint32_t cp : cps) {
    float adv = 0;
    if (path) adv = plutovg_font_face_get_glyph_path(face, size, x, 0, cp, path);
    else plutovg_font_face_get_glyph_metrics(face, size, cp, &adv, nullptr, nullptr);
    x += adv + spacing;
  }
  return x;
}
const CanvasStore::TextImage* CanvasStore::textImage(const std::string& key, plutovg_font_face* face, float size, float spacing,
                                                     const std::string& text, float kx, float ky, float fx, float fy, const double* c) {
  auto it = text_.find(key);
  if (it != text_.end()) { it->second.used = ++textTick_; return &it->second; }
  plutovg_path_t* p = plutovg_path_create();
  glyphs(face, size, spacing, codepoints(text), p);
  plutovg_matrix_t m;
  plutovg_matrix_init_translate(&m, fx, fy);
  plutovg_matrix_scale(&m, kx, ky);
  plutovg_path_transform(p, &m);
  plutovg_rect_t r{};
  plutovg_path_extents(p, &r, false);
  TextImage ti;
  if (r.w > 0 && r.h > 0) {
    int x0 = (int)std::floor(r.x) - 1, y0 = (int)std::floor(r.y) - 1;
    int x1 = (int)std::ceil(r.x + r.w) + 1, y1 = (int)std::ceil(r.y + r.h) + 1;
    if ((long)(x1 - x0) * (y1 - y0) > (1L << 20)) { plutovg_path_destroy(p); return nullptr; }   // large text: drawn directly
    ti.ox = x0; ti.oy = y0; ti.w = x1 - x0; ti.h = y1 - y0;
    ti.s = plutovg_surface_create(ti.w, ti.h);
    plutovg_canvas_t* cv = plutovg_canvas_create(ti.s);
    plutovg_canvas_translate(cv, (float)-x0, (float)-y0);
    plutovg_canvas_add_path(cv, p);
    plutovg_canvas_set_rgba(cv, (float)c[0], (float)c[1], (float)c[2], (float)c[3]);
    plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_NON_ZERO);
    plutovg_canvas_fill(cv);
    plutovg_canvas_destroy(cv);
    ti.bytes = (size_t)ti.w * ti.h * 4;
  }
  plutovg_path_destroy(p);
  ti.bytes += key.size() + 64;
  ti.used = ++textTick_;
  // at most about 24 MB of these: the ones used longest ago go first
  if (textBytes_ + ti.bytes > (24u << 20)) {
    std::vector<std::pair<uint64_t, std::string>> order;
    order.reserve(text_.size());
    for (auto& e : text_) order.emplace_back(e.second.used, e.first);
    std::sort(order.begin(), order.end());
    for (auto& o : order) {
      if (textBytes_ + ti.bytes <= (16u << 20)) break;
      auto e = text_.find(o.second);
      if (e->second.s) plutovg_surface_destroy(e->second.s);
      textBytes_ -= e->second.bytes;
      text_.erase(e);
    }
  }
  textBytes_ += ti.bytes;
  return &(text_[key] = ti);
}
static void c2dMeasure(const Args& a) {
  Runtime* rt = Runtime::from(a.GetIsolate());
  v8::Isolate* iso = a.GetIsolate();
  plutovg_font_face_t* face = rt->canvas->face(inum(a, 1));
  float size = (float)num(a, 2), w = 0, asc = size * 0.8f, desc = size * 0.2f;
  if (face) {
    w = glyphs(face, size, (float)num(a, 3), codepoints(str(iso, a[0])), nullptr);
    float as, de, lg;
    plutovg_font_face_get_metrics(face, size, &as, &de, &lg, nullptr);
    asc = as; desc = -de;
  }
  auto ctx = iso->GetCurrentContext();
  auto arr = v8::Array::New(iso, 3);
  arr->Set(ctx, 0, v8::Number::New(iso, w)).Check();
  arr->Set(ctx, 1, v8::Number::New(iso, asc)).Check();
  arr->Set(ctx, 2, v8::Number::New(iso, desc)).Check();
  a.GetReturnValue().Set(arr);
}
static void c2dText(const Args& a) {
  CV;
  plutovg_font_face_t* face = rt->canvas->face(inum(a, 5));
  if (!face) return;
  std::string text = str(iso, a[2]);
  float x = (float)num(a, 3), y = (float)num(a, 4), size = (float)num(a, 6), spacing = (float)num(a, 7), sx = (float)num(a, 8);
  plutovg_matrix_t cm;
  plutovg_canvas_get_matrix(cv, &cm);
#ifndef SHELL_NO_TEXT_CACHE
  if (!inum(a, 1) && num(a, 9) >= 0 && cm.b == 0 && cm.c == 0 && cm.a > 0 && cm.d > 0) {
    // filled in a plain colour, not turned: the text's image, made once (CanvasStore::textImage)
    double c[4] = { num(a, 9), num(a, 10), num(a, 11), num(a, 12) };
    double dx = (double)cm.a * x + cm.e, dy = (double)cm.d * y + cm.f;
    double ix = std::floor(dx), iy = std::floor(dy);
    int qx = (int)std::lround((dx - ix) * 4), qy = (int)std::lround((dy - iy) * 4);
    if (qx == 4) { qx = 0; ix += 1; }
    if (qy == 4) { qy = 0; iy += 1; }
    float kx = sx * cm.a, ky = cm.d;
    struct { int face, qx, qy; float size, spacing, kx, ky; float c[4]; } k{ inum(a, 5), qx, qy, size, spacing, kx, ky,
                                                                            { (float)c[0], (float)c[1], (float)c[2], (float)c[3] } };
    std::string key(reinterpret_cast<const char*>(&k), sizeof k);
    key += text;
    const CanvasStore::TextImage* ti = rt->canvas->textImage(key, face, size, spacing, text, kx, ky, qx / 4.0f, qy / 4.0f, c);
    if (ti) {
      if (!ti->s) return;      // nothing to draw (spaces)
      float px = (float)(ix + ti->ox), py = (float)(iy + ti->oy);
      KeepPath keep(cv);
      plutovg_canvas_save(cv);
      plutovg_canvas_reset_matrix(cv);
      plutovg_matrix_t tm;
      plutovg_matrix_init_translate(&tm, px, py);
      plutovg_canvas_set_texture(cv, ti->s, PLUTOVG_TEXTURE_TYPE_PLAIN, 1, &tm);
      plutovg_canvas_new_path(cv);
      plutovg_canvas_rect(cv, px, py, (float)ti->w, (float)ti->h);
      plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_NON_ZERO);
      plutovg_canvas_fill(cv);
      plutovg_canvas_restore(cv);
      return;
    }
  }
#endif
  KeepPath keep(cv);
  plutovg_path_t* p = plutovg_path_create();
  glyphs(face, size, spacing, codepoints(text), p);
  plutovg_matrix_t m, t;
  plutovg_matrix_init_scale(&m, sx, 1);
  plutovg_matrix_init_translate(&t, x, y);
  plutovg_matrix_multiply(&m, &m, &t);
  plutovg_path_transform(p, &m);
  plutovg_canvas_new_path(cv);
  plutovg_canvas_add_path(cv, p);
  plutovg_path_destroy(p);
  setColor(cv, a, 9);
  if (inum(a, 1)) plutovg_canvas_stroke_preserve(cv);
  else { plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_NON_ZERO); plutovg_canvas_fill_preserve(cv); }
}
static void c2dImage(const Args& a) {
  CV;
  Canvas2D* S = rt->canvas->get(inum(a, 1));
  if (!S) return;
  float sx = (float)num(a, 2), sy = (float)num(a, 3), sw = (float)num(a, 4), sh = (float)num(a, 5);
  float dx = (float)num(a, 6), dy = (float)num(a, 7), dw = (float)num(a, 8), dh = (float)num(a, 9);
  if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
  KeepPath keep(cv);
  plutovg_matrix_t m;      // the source's pixels onto the destination rectangle
  plutovg_matrix_init_translate(&m, dx, dy);
  plutovg_matrix_scale(&m, dw / sw, dh / sh);
  plutovg_matrix_translate(&m, -sx, -sy);
  plutovg_canvas_save(cv);
  plutovg_canvas_set_texture(cv, S->surface, PLUTOVG_TEXTURE_TYPE_PLAIN, (float)num(a, 10), &m);
  plutovg_canvas_new_path(cv);
  plutovg_canvas_rect(cv, dx, dy, dw, dh);
  plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_NON_ZERO);
  plutovg_canvas_fill_preserve(cv);
  plutovg_canvas_restore(cv);
}
static void c2dGradient(const Args& a) {
  CV;
  auto ctx = iso->GetCurrentContext();
  auto co = a[2].As<v8::Array>(), st = a[3].As<v8::Array>();
  auto g = [&](v8::Local<v8::Array> arr, uint32_t i) { return (float)arr->Get(ctx, i).ToLocalChecked()->NumberValue(ctx).FromMaybe(0); };
  std::vector<plutovg_gradient_stop_t> stops;
  float alpha = (float)num(a, 4);
  for (uint32_t i = 0; i + 4 < st->Length() + 1; i += 5) {
    plutovg_gradient_stop_t s;
    s.offset = g(st, i); s.color.r = g(st, i + 1); s.color.g = g(st, i + 2); s.color.b = g(st, i + 3); s.color.a = g(st, i + 4) * alpha;
    stops.push_back(s);
  }
  if (inum(a, 1) == 0)
    plutovg_canvas_set_linear_gradient(cv, g(co, 0), g(co, 1), g(co, 2), g(co, 3), PLUTOVG_SPREAD_METHOD_PAD, stops.data(), (int)stops.size(), nullptr);
  else
    plutovg_canvas_set_radial_gradient(cv, g(co, 3), g(co, 4), g(co, 5), g(co, 0), g(co, 1), g(co, 2), PLUTOVG_SPREAD_METHOD_PAD, stops.data(), (int)stops.size(), nullptr);
}
static void c2dRead(const Args& a) {
  Runtime* rt = Runtime::from(a.GetIsolate());
  v8::Isolate* iso = a.GetIsolate();
  std::vector<uint8_t> px;
  int w = 0, h = 0;
  if (!rt->canvas->rgba(inum(a, 0), false, false, px, &w, &h)) return;
  int x0 = inum(a, 1), y0 = inum(a, 2), rw = std::max(0, inum(a, 3)), rh = std::max(0, inum(a, 4));
  auto ab = v8::ArrayBuffer::New(iso, (size_t)rw * rh * 4);
  uint8_t* o = static_cast<uint8_t*>(ab->GetBackingStore()->Data());
  memset(o, 0, (size_t)rw * rh * 4);
  for (int y = 0; y < rh; y++) for (int x = 0; x < rw; x++) {
    int sx = x0 + x, sy = y0 + y;
    if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
    memcpy(o + ((size_t)y * rw + x) * 4, px.data() + ((size_t)sy * w + sx) * 4, 4);
  }
  a.GetReturnValue().Set(v8::Uint8ClampedArray::New(ab, 0, (size_t)rw * rh * 4));
}

// a canvas as a PNG file, base64 (toDataURL)
static void c2dPng(const Args& a) {
  Runtime* rt = Runtime::from(a.GetIsolate());
  Canvas2D* C = rt->canvas->get(inum(a, 0));
  if (!C) return;
  std::string png;
  plutovg_surface_write_to_png_stream(C->surface, [](void* closure, void* data, int size) { static_cast<std::string*>(closure)->append((const char*)data, size); }, &png);
  static const char* B = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(png.size() * 4 / 3 + 4);
  for (size_t i = 0; i < png.size(); i += 3) {
    uint32_t v = (uint8_t)png[i] << 16 | (i + 1 < png.size() ? (uint8_t)png[i + 1] << 8 : 0) | (i + 2 < png.size() ? (uint8_t)png[i + 2] : 0);
    out += B[v >> 18]; out += B[(v >> 12) & 63];
    out += i + 1 < png.size() ? B[(v >> 6) & 63] : '=';
    out += i + 2 < png.size() ? B[v & 63] : '=';
  }
  a.GetReturnValue().Set(v8str(a.GetIsolate(), out));
}

void installCanvas(v8::Isolate* iso, v8::Local<v8::Object> n) {
  setFn(iso, n, "c2dPng", c2dPng);
  setFn(iso, n, "c2dNew", c2dNew);
  setFn(iso, n, "c2dResize", c2dResize);
  setFn(iso, n, "c2dSave", c2dSave);
  setFn(iso, n, "c2dRestore", c2dRestore);
  setFn(iso, n, "c2dMatrix", c2dMatrix);
  setFn(iso, n, "c2dPath", c2dPath);
  setFn(iso, n, "c2dFill", c2dFill);
  setFn(iso, n, "c2dStrokeStyle", c2dStrokeStyle);
  setFn(iso, n, "c2dStroke", c2dStroke);
  setFn(iso, n, "c2dClip", c2dClip);
  setFn(iso, n, "c2dRect", c2dRect);
  setFn(iso, n, "c2dMeasure", c2dMeasure);
  setFn(iso, n, "c2dText", c2dText);
  setFn(iso, n, "c2dImage", c2dImage);
  setFn(iso, n, "c2dGradient", c2dGradient);
  setFn(iso, n, "c2dRead", c2dRead);
}

}  // namespace shell
