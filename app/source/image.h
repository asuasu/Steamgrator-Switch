// Allocations are always checked, the console can't recover from a fault.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// 0xAABBGGRR, premultiplied alpha.
struct Pixels {
  int w = 0, h = 0;
  uint32_t* px = nullptr;

  Pixels() = default;
  Pixels(const Pixels&) = delete;
  Pixels& operator=(const Pixels&) = delete;
  Pixels(Pixels&& o) noexcept { *this = static_cast<Pixels&&>(o); }
  Pixels& operator=(Pixels&& o) noexcept;
  ~Pixels() { reset(); }

  bool alloc(int width, int height);
  bool copy_from(const Pixels& o);
  void reset();
  bool ok() const { return px != nullptr; }
  size_t bytes() const { return size_t(w) * size_t(h) * 4; }
};

// Must match the theme, which shows them 1:1.
constexpr int kCoverGridW = 160, kCoverGridH = 240;
constexpr int kCoverBigW = 300, kCoverBigH = 450;

constexpr size_t kMaxImageFile = 8u << 20;
constexpr int kMaxImageSide = 4096;

bool cover_decode(const uint8_t* data, size_t size, Pixels& grid, Pixels& big);

constexpr int kHeroW = 1280, kHeroH = 720;
bool hero_decode(const uint8_t* data, size_t size, Pixels& out);

constexpr int kAvatarSmall = 44, kAvatarBig = 72;   // the theme shows them 1:1
bool avatar_decode(const uint8_t* data, size_t size, int side, Pixels& out);

bool image_decode(const uint8_t* data, size_t size, int max_side, Pixels& out);

bool image_load_file(const std::string& path, Pixels& out);

// The caller frees buf.
bool read_file_bounded(const char* path, size_t max_bytes, uint8_t** buf, size_t* size);
