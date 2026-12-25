// RmlUi 6 colours and textures are already premultiplied, don't do it again.
#include "rml_cpu.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>
#ifdef __SWITCH__
#include <switch.h>
#else
#include <chrono>
#endif

namespace {
struct Geometry {
  std::vector<Rml::Vertex> v;
  std::vector<int> i;
};

inline uint32_t mul8(uint32_t a, uint32_t b) {
  const uint32_t t = a * b + 128;
  return (t + (t >> 8)) >> 8;
}

struct Edge {
  float a, b, c;
  bool own;   // shared edges must be drawn by only one triangle
};
Edge make_edge(float px, float py, float qx, float qy) {
  const float dx = qx - px, dy = qy - py;
  return {-dy, dx, dy * px - dx * py, dy > 0 || (dy == 0 && dx > 0)};
}
inline bool inside(float e, const Edge& E) { return e > 0 || (e == 0 && E.own); }
}  // namespace

struct CpuRenderer::Texture {
  Pixels px;
  bool opaque = false;
};

void CpuRenderer::init(int w, int h) {
  w_ = w;
  h_ = h;
  if (!scene_[0].alloc(w, h) || !scene_[1].alloc(w, h)) {
    scene_[0].reset();
    scene_[1].reset();
  }
  cur_ = 0;
  have_old_ = drawn_ = false;
}

bool CpuRenderer::begin_frame(bool keep) {
  if (!target_ || target_stride_ < w_) return false;
  const bool scenes = scene_[0].ok() && scene_[1].ok();
  if (scenes && keep && drawn_) {
    cur_ = 1 - cur_;
    have_old_ = true;
  }
  fb_ = scenes ? scene_[cur_].px : target_;
  fb_w_ = w_;
  fb_h_ = h_;
  stride_ = scenes ? w_ : target_stride_;
  scissor_ = false;
  // The theme's body may not cover the whole screen.
  for (int y = 0; y < h_; ++y) std::fill_n(fb_ + size_t(y) * size_t(stride_), w_, 0xFF000000u);
  return true;
}

static inline uint32_t blend_px(uint32_t o, uint32_t n, uint32_t a) {
  const uint32_t rb = ((((n & 0x00FF00FFu) * a) + ((o & 0x00FF00FFu) * (256 - a))) >> 8) & 0x00FF00FFu;
  const uint32_t g = ((((n & 0x0000FF00u) * a) + ((o & 0x0000FF00u) * (256 - a))) >> 8) & 0x0000FF00u;
  return 0xFF000000u | rb | g;
}

void CpuRenderer::end_frame(const Transition& tr) {
  const bool scenes = fb_ != target_;
  fb_ = nullptr;
  if (!scenes) return;
  drawn_ = true;
  const uint32_t* cur = scene_[cur_].px;
  const uint32_t* old = scene_[1 - cur_].px;
  const uint32_t a = uint32_t(std::clamp(tr.mix, 0.0f, 1.0f) * 256.0f + 0.5f);
  for (int y = 0; y < h_; ++y) {
    uint32_t* dst = target_ + size_t(y) * size_t(target_stride_);
    const uint32_t* n = cur + size_t(y) * size_t(w_);
    if (!tr.active() || !have_old_ || a >= 256) {
      std::memcpy(dst, n, size_t(w_) * 4);
      continue;
    }
    const uint32_t* o = old + size_t(y) * size_t(w_);
    const int shift = y >= tr.band_y0 && y < tr.band_y1 ? tr.shift : 0;
    for (int x = 0; x < w_; ++x) {
      const int sx = std::clamp(x - shift, 0, w_ - 1);
      dst[x] = blend_px(o[x], n[sx], a);
    }
  }
}

Rml::CompiledGeometryHandle CpuRenderer::CompileGeometry(Rml::Span<const Rml::Vertex> v, Rml::Span<const int> i) {
  Geometry* g = new (std::nothrow) Geometry;
  if (!g) return 0;
  g->v.assign(v.begin(), v.end());
  g->i.assign(i.begin(), i.end());
  // Bad indices would read out of bounds.
  for (int k : g->i)
    if (k < 0 || size_t(k) >= g->v.size()) {
      g->i.clear();
      break;
    }
  return reinterpret_cast<Rml::CompiledGeometryHandle>(g);
}

void CpuRenderer::ReleaseGeometry(Rml::CompiledGeometryHandle h) { delete reinterpret_cast<Geometry*>(h); }

void CpuRenderer::RenderGeometry(Rml::CompiledGeometryHandle h, Rml::Vector2f t, Rml::TextureHandle th) {
  const Geometry* g = reinterpret_cast<const Geometry*>(h);
  if (!fb_ || !g) return;
  int x0 = 0, y0 = 0, x1 = fb_w_, y1 = fb_h_;
  if (scissor_) {
    x0 = std::max(x0, scissor_rect_.Left());
    y0 = std::max(y0, scissor_rect_.Top());
    x1 = std::min(x1, scissor_rect_.Right());
    y1 = std::min(y1, scissor_rect_.Bottom());
  }
  if (x0 >= x1 || y0 >= y1) return;
  const Texture* tex = reinterpret_cast<const Texture*>(th);
  if (tex && !tex->px.ok()) tex = nullptr;
  for (size_t k = 0; k + 2 < g->i.size(); k += 3)
    triangle(g->v[size_t(g->i[k])], g->v[size_t(g->i[k + 1])], g->v[size_t(g->i[k + 2])], t, tex, x0, y0, x1, y1);
}

Rml::TextureHandle CpuRenderer::GenerateTexture(Rml::Span<const Rml::byte> src, Rml::Vector2i dim) {
  if (dim.x <= 0 || dim.y <= 0 || src.size() < size_t(dim.x) * size_t(dim.y) * 4) return 0;
  Texture* tx = new (std::nothrow) Texture;
  if (!tx) return 0;
  if (!tx->px.alloc(dim.x, dim.y)) {
    delete tx;
    return 0;
  }
  std::memcpy(tx->px.px, src.data(), tx->px.bytes());   // already premultiplied
  return reinterpret_cast<Rml::TextureHandle>(tx);
}

Rml::TextureHandle CpuRenderer::LoadTexture(Rml::Vector2i& dim, const Rml::String& source) {
  Texture* tx = new (std::nothrow) Texture;
  if (!tx) return 0;
  bool opaque = false;
  if (!load_texture_pixels(provider, source, tx->px, opaque)) {
    delete tx;
    return 0;
  }
  tx->opaque = opaque;
  dim = {tx->px.w, tx->px.h};
  return reinterpret_cast<Rml::TextureHandle>(tx);
}

void CpuRenderer::ReleaseTexture(Rml::TextureHandle th) { delete reinterpret_cast<Texture*>(th); }

void CpuRenderer::triangle(const Rml::Vertex& va, const Rml::Vertex& vb0, const Rml::Vertex& vc0, Rml::Vector2f t,
                                  const Texture* tex, int cx0, int cy0, int cx1, int cy1) {
  const Rml::Vertex* A = &va;
  const Rml::Vertex* B = &vb0;
  const Rml::Vertex* C = &vc0;
  float ax = A->position.x + t.x, ay = A->position.y + t.y;
  float bx = B->position.x + t.x, by = B->position.y + t.y;
  float cx = C->position.x + t.x, cy = C->position.y + t.y;
  if (!std::isfinite(ax + ay + bx + by + cx + cy)) return;
  float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
  if (area == 0) return;
  if (area < 0) {
    std::swap(B, C);
    std::swap(bx, cx);
    std::swap(by, cy);
    area = -area;
  }
  // Clamp as float, far vertices overflow the int conversion.
  const float fminx = std::max(float(cx0), std::floor(std::min({ax, bx, cx})));
  const float fmaxx = std::min(float(cx1 - 1), std::ceil(std::max({ax, bx, cx})));
  const float fminy = std::max(float(cy0), std::floor(std::min({ay, by, cy})));
  const float fmaxy = std::min(float(cy1 - 1), std::ceil(std::max({ay, by, cy})));
  if (fminx > fmaxx || fminy > fmaxy) return;
  const int minx = int(fminx), maxx = int(fmaxx), miny = int(fminy), maxy = int(fmaxy);

  const Edge e0 = make_edge(bx, by, cx, cy);
  const Edge e1 = make_edge(cx, cy, ax, ay);
  const Edge e2 = make_edge(ax, ay, bx, by);
  const float inv = 1.0f / area;
  const auto& ca = A->colour;
  const auto& cb = B->colour;
  const auto& cc = C->colour;
  const bool flat = ca == cb && cb == cc;
  const uint32_t* tpx = tex ? tex->px.px : nullptr;
  const int tw = tex ? tex->px.w : 0, th = tex ? tex->px.h : 0;

  for (int y = miny; y <= maxy; ++y) {
    const float sy = y + 0.5f, sx0 = minx + 0.5f;
    float w0 = e0.a * sx0 + e0.b * sy + e0.c;
    float w1 = e1.a * sx0 + e1.b * sy + e1.c;
    float w2 = e2.a * sx0 + e2.b * sy + e2.c;
    uint32_t* row = fb_ + size_t(y) * size_t(stride_);
    for (int x = minx; x <= maxx; ++x, w0 += e0.a, w1 += e1.a, w2 += e2.a) {
      if (!inside(w0, e0) || !inside(w1, e1) || !inside(w2, e2)) continue;
      const float la = w0 * inv, lb = w1 * inv, lc = w2 * inv;
      uint32_t r, g, b, a;
      if (flat) {
        r = ca.red, g = ca.green, b = ca.blue, a = ca.alpha;
      } else {
        r = uint32_t(std::clamp(la * ca.red + lb * cb.red + lc * cc.red + 0.5f, 0.f, 255.f));
        g = uint32_t(std::clamp(la * ca.green + lb * cb.green + lc * cc.green + 0.5f, 0.f, 255.f));
        b = uint32_t(std::clamp(la * ca.blue + lb * cb.blue + lc * cc.blue + 0.5f, 0.f, 255.f));
        a = uint32_t(std::clamp(la * ca.alpha + lb * cb.alpha + lc * cc.alpha + 0.5f, 0.f, 255.f));
      }
      if (tpx) {
        const float u = la * A->tex_coord.x + lb * B->tex_coord.x + lc * C->tex_coord.x;
        const float v = la * A->tex_coord.y + lb * B->tex_coord.y + lc * C->tex_coord.y;
        const int tx = int(std::clamp(u * float(tw), 0.f, float(tw - 1)));
        const int ty = int(std::clamp(v * float(th), 0.f, float(th - 1)));
        const uint32_t p = tpx[size_t(ty) * size_t(tw) + size_t(tx)];
        r = mul8(r, p & 0xFF);
        g = mul8(g, (p >> 8) & 0xFF);
        b = mul8(b, (p >> 16) & 0xFF);
        if (!tex->opaque) a = mul8(a, p >> 24);
      }
      if (a == 0) continue;
      if (a < 255) {
        const uint32_t d = row[x], k = 255 - a;
        r = std::min(255u, r + mul8(d & 0xFF, k));
        g = std::min(255u, g + mul8((d >> 8) & 0xFF, k));
        b = std::min(255u, b + mul8((d >> 16) & 0xFF, k));
      }
      row[x] = 0xFF000000u | (b << 16) | (g << 8) | r;
    }
  }
}

double CpuSystemInterface::GetElapsedTime() {
#ifdef __SWITCH__
  return double(armTicksToNs(armGetSystemTick())) / 1e9;
#else
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
#endif
}

bool CpuSystemInterface::LogMessage(Rml::Log::Type type, const Rml::String& message) {
  if (type > Rml::Log::LT_WARNING || logged_ >= 40) return true;
  char line[600];
  if (++logged_ == 40) std::snprintf(line, sizeof line, "[RmlUi] further RmlUi messages suppressed");
  else std::snprintf(line, sizeof line, "[RmlUi] %s", message.c_str());
  if (log) log(line);
  return true;
}
