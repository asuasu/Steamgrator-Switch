#include "image.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <cmath>

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_MAX_DIMENSIONS 4096
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "stb_image.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

Pixels& Pixels::operator=(Pixels&& o) noexcept {
  if (this != &o) {
    reset();
    w = o.w;
    h = o.h;
    px = o.px;
    o.w = o.h = 0;
    o.px = nullptr;
  }
  return *this;
}

bool Pixels::alloc(int width, int height) {
  reset();
  if (width <= 0 || height <= 0 || width > kMaxImageSide || height > kMaxImageSide) return false;
  px = static_cast<uint32_t*>(std::malloc(size_t(width) * size_t(height) * 4));
  if (!px) return false;
  w = width;
  h = height;
  return true;
}

bool Pixels::copy_from(const Pixels& o) {
  if (!o.ok() || !alloc(o.w, o.h)) return false;
  std::memcpy(px, o.px, bytes());
  return true;
}

void Pixels::reset() {
  std::free(px);
  px = nullptr;
  w = h = 0;
}

namespace {
inline uint32_t mul8(uint32_t a, uint32_t b) {
  uint32_t t = a * b + 128;
  return (t + (t >> 8)) >> 8;
}

void resample(const uint8_t* src, int sw, int sh, Pixels& dst, int x, int y, int w, int h) {
  for (int dy = 0; dy < h; dy++) {
    int sy0 = int(int64_t(dy) * sh / h), sy1 = int(int64_t(dy + 1) * sh / h);
    if (sy1 <= sy0) sy1 = sy0 + 1;
    if (sy1 > sh) sy1 = sh;
    uint32_t* row = dst.px + size_t(y + dy) * dst.w + x;
    for (int dx = 0; dx < w; dx++) {
      int sx0 = int(int64_t(dx) * sw / w), sx1 = int(int64_t(dx + 1) * sw / w);
      if (sx1 <= sx0) sx1 = sx0 + 1;
      if (sx1 > sw) sx1 = sw;
      uint32_t r = 0, g = 0, b = 0, a = 0, n = 0;
      for (int sy = sy0; sy < sy1; sy++) {
        const uint8_t* p = src + (size_t(sy) * sw + sx0) * 4;
        for (int sx = sx0; sx < sx1; sx++, p += 4, n++) {
          r += p[0];
          g += p[1];
          b += p[2];
          a += p[3];
        }
      }
      if (!n) n = 1;
      r /= n, g /= n, b /= n, a /= n;
      row[dx] = a << 24 | mul8(b, a) << 16 | mul8(g, a) << 8 | mul8(r, a);
    }
  }
}

bool make_card(const uint8_t* img, int sw, int sh, int tw, int th, uint32_t bg, Pixels& out) {
  if (!out.alloc(tw, th)) return false;
  double sa = double(sw) / sh, ta = double(tw) / th;
  if (sa > ta * 0.95 && sa < ta * 1.05) {
    resample(img, sw, sh, out, 0, 0, tw, th);
    return true;
  }
  for (size_t i = 0, n = size_t(tw) * th; i < n; i++) out.px[i] = bg;
  int w = tw, h = int(double(tw) / sa + 0.5);
  if (h > th) { h = th; w = int(double(th) * sa + 0.5); }
  if (w < 1) w = 1;
  if (h < 1) h = 1;
  resample(img, sw, sh, out, (tw - w) / 2, (th - h) / 2, w, h);
  return true;
}
}  // namespace

bool cover_decode(const uint8_t* data, size_t size, Pixels& grid, Pixels& big) {
  grid.reset();
  big.reset();
  if (!data || !size || size > kMaxImageFile) return false;
  int w = 0, h = 0, n = 0;
  if (!stbi_info_from_memory(data, int(size), &w, &h, &n)) return false;
  if (w <= 0 || h <= 0 || w > kMaxImageSide || h > kMaxImageSide) return false;
  stbi_uc* img = stbi_load_from_memory(data, int(size), &w, &h, &n, 4);
  if (!img) return false;
  uint64_t r = 0, g = 0, b = 0;
  size_t count = size_t(w) * h;
  for (size_t i = 0; i < count; i++) {
    r += img[i * 4];
    g += img[i * 4 + 1];
    b += img[i * 4 + 2];
  }
  uint32_t bg = 0xFF000000u | uint32_t(b / count / 3) << 16 | uint32_t(g / count / 3) << 8 | uint32_t(r / count / 3);
  bool ok = make_card(img, w, h, kCoverGridW, kCoverGridH, bg, grid) && make_card(img, w, h, kCoverBigW, kCoverBigH, bg, big);
  stbi_image_free(img);
  if (!ok) {
    grid.reset();
    big.reset();
    return false;
  }
  for (size_t i = 0, k = size_t(grid.w) * grid.h; i < k; i++) grid.px[i] |= 0xFF000000u;
  for (size_t i = 0, k = size_t(big.w) * big.h; i < k; i++) big.px[i] |= 0xFF000000u;
  return true;
}

bool avatar_decode(const uint8_t* data, size_t size, int side, Pixels& out) {
  out.reset();
  if (!data || !size || size > kMaxImageFile || side <= 0 || side > 512) return false;
  int w = 0, h = 0, n = 0;
  if (!stbi_info_from_memory(data, int(size), &w, &h, &n)) return false;
  if (w <= 0 || h <= 0 || w > kMaxImageSide || h > kMaxImageSide) return false;
  stbi_uc* img = stbi_load_from_memory(data, int(size), &w, &h, &n, 4);
  if (!img) return false;
  const int s = std::min(w, h), x0 = (w - s) / 2, y0 = (h - s) / 2;
  bool ok = false;
  if (uint8_t* sq = static_cast<uint8_t*>(std::malloc(size_t(s) * s * 4))) {
    for (int y = 0; y < s; y++) std::memcpy(sq + size_t(y) * s * 4, img + (size_t(y + y0) * w + x0) * 4, size_t(s) * 4);
    ok = out.alloc(side, side);
    if (ok) resample(sq, s, s, out, 0, 0, side, side);
    std::free(sq);
  }
  stbi_image_free(img);
  if (!ok) return false;
  const float c = (side - 1) * 0.5f, r = side * 0.5f;
  for (int y = 0; y < side; y++)
    for (int x = 0; x < side; x++) {
      const float dx = x - c, dy = y - c, d = std::sqrt(dx * dx + dy * dy);
      const float cover = std::clamp(r - d, 0.0f, 1.0f);
      uint32_t& p = out.px[size_t(y) * side + x];
      p |= 0xFF000000u;
      if (cover >= 1.0f) continue;
      const uint32_t k = uint32_t(cover * 255.0f + 0.5f);
      p = mul8(p >> 24, k) << 24 | mul8((p >> 16) & 255, k) << 16 | mul8((p >> 8) & 255, k) << 8 | mul8(p & 255, k);
    }
  return true;
}

bool hero_decode(const uint8_t* data, size_t size, Pixels& out) {
  out.reset();
  if (!data || !size || size > kMaxImageFile) return false;
  int w = 0, h = 0, n = 0;
  if (!stbi_info_from_memory(data, int(size), &w, &h, &n)) return false;
  if (w <= 0 || h <= 0 || w > kMaxImageSide || h > kMaxImageSide) return false;
  stbi_uc* img = stbi_load_from_memory(data, int(size), &w, &h, &n, 4);
  if (!img) return false;
  int bh = int(int64_t(kHeroW) * h / w), sy0 = 0, srch = h;
  if (bh > kHeroH) {
    srch = int(int64_t(h) * kHeroH / bh);
    sy0 = (h - srch) / 2;
    bh = kHeroH;
  }
  if (bh < 1) bh = 1;
  if (srch < 1) srch = 1;
  uint64_t r = 0, g = 0, b = 0;
  const size_t count = size_t(w) * h;
  for (size_t i = 0; i < count; i++) {
    r += img[i * 4];
    g += img[i * 4 + 1];
    b += img[i * 4 + 2];
  }
  const uint32_t br = uint32_t(r / count / 5), bg = uint32_t(g / count / 5), bb = uint32_t(b / count / 5);
  bool ok = out.alloc(kHeroW, kHeroH);
  if (ok) {
    resample(img + size_t(sy0) * size_t(w) * 4, w, srch, out, 0, 0, kHeroW, bh);
    const int fade = std::min(160, bh);
    for (int y = 0; y < kHeroH; y++) {
      uint32_t* row = out.px + size_t(y) * kHeroW;
      const uint32_t t = y >= bh ? 0 : y < bh - fade ? 256 : uint32_t((bh - y) * 256 / fade);
      const uint32_t k = t * 115 / 256;
      for (int x = 0; x < kHeroW; x++) {
        const uint32_t p = y < bh ? row[x] : 0;
        const uint32_t pr = p & 0xFF, pg = (p >> 8) & 0xFF, pb = (p >> 16) & 0xFF;
        const uint32_t nr = (pr * k + br * (256 - t)) >> 8, ng = (pg * k + bg * (256 - t)) >> 8,
                       nb = (pb * k + bb * (256 - t)) >> 8;
        row[x] = 0xFF000000u | nb << 16 | ng << 8 | nr;
      }
    }
  }
  stbi_image_free(img);
  if (!ok) out.reset();
  return ok;
}

bool image_decode(const uint8_t* data, size_t size, int max_side, Pixels& out) {
  out.reset();
  if (!data || !size || size > kMaxImageFile) return false;
  int w = 0, h = 0, n = 0;
  if (!stbi_info_from_memory(data, int(size), &w, &h, &n)) return false;
  if (w <= 0 || h <= 0 || w > std::min(max_side, kMaxImageSide) || h > std::min(max_side, kMaxImageSide)) return false;
  stbi_uc* img = stbi_load_from_memory(data, int(size), &w, &h, &n, 3);
  if (!img) return false;
  const bool ok = out.alloc(w, h);
  for (size_t i = 0, k = ok ? size_t(w) * size_t(h) : 0; i < k; i++)
    out.px[i] = 0xFF000000u | uint32_t(img[i * 3 + 2]) << 16 | uint32_t(img[i * 3 + 1]) << 8 | img[i * 3];
  stbi_image_free(img);
  return ok;
}

bool read_file_bounded(const char* path, size_t max_bytes, uint8_t** buf, size_t* size) {
  *buf = nullptr;
  *size = 0;
  FILE* f = std::fopen(path, "rb");
  if (!f) return false;
  bool ok = false;
  long len = -1;
  if (std::fseek(f, 0, SEEK_END) == 0) len = std::ftell(f);
  if (len > 0 && size_t(len) <= max_bytes && std::fseek(f, 0, SEEK_SET) == 0) {
    uint8_t* p = static_cast<uint8_t*>(std::malloc(size_t(len)));
    if (p && std::fread(p, 1, size_t(len), f) == size_t(len)) {
      *buf = p;
      *size = size_t(len);
      ok = true;
    } else {
      std::free(p);
    }
  }
  std::fclose(f);
  return ok;
}

bool image_load_file(const std::string& path, Pixels& out) {
  out.reset();
  uint8_t* data = nullptr;
  size_t size = 0;
  if (!read_file_bounded(path.c_str(), kMaxImageFile, &data, &size)) return false;
  int w = 0, h = 0, n = 0;
  bool ok = false;
  if (stbi_info_from_memory(data, int(size), &w, &h, &n) && w > 0 && h > 0 && w <= kMaxImageSide && h <= kMaxImageSide) {
    stbi_uc* img = stbi_load_from_memory(data, int(size), &w, &h, &n, 4);
    if (img && out.alloc(w, h)) {
      for (size_t i = 0, k = size_t(w) * h; i < k; i++) {
        const stbi_uc* s = img + i * 4;
        uint32_t a = s[3];
        out.px[i] = a << 24 | mul8(s[2], a) << 16 | mul8(s[1], a) << 8 | mul8(s[0], a);
      }
      ok = true;
    }
    if (img) stbi_image_free(img);
  }
  std::free(data);
  return ok;
}
