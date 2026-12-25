#include "achievements.h"
#include <algorithm>
#include <cmath>
#include "userstats.h"

namespace {
std::string clip(const std::string& s, size_t max) {
  size_t n = s.size();
  if (n > max) {
    n = max;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) n--;
  }
  std::string out = s.substr(0, n);
  for (char& c : out)
    if (static_cast<unsigned char>(c) < 0x20) c = ' ';
  return out;
}
}  // namespace

bool ach_icon_ok(const std::string& icon) {
  return icon.size() == 44 && icon.compare(40, 4, ".jpg") == 0 && icon.find_first_not_of("0123456789abcdef") == 40;
}

void ach_build(const UserStats& u, AchList& out) {
  out.items.clear();
  out.unlocked = 0;
  for (const AchievementDef& a : u.achievements) {
    if (out.items.size() >= kAchMaxItems) break;
    if (a.bit < 0 || a.bit > 31) continue;
    AchItem i;
    i.hidden = a.hidden;
    i.unlocked = u.unlocked(a);
    if (!i.hidden || i.unlocked) {   // like Steam, nothing about a hidden one until it unlocks
      i.name = clip(a.display_name.empty() ? a.name : a.display_name, 200);
      i.desc = clip(a.description, 600);
      if (ach_icon_ok(a.icon)) i.icon = a.icon;
    }
    if (i.unlocked) {
      auto t = u.unlock_time.find({a.stat_id, a.bit});
      if (t != u.unlock_time.end()) i.when = t->second;
      out.unlocked++;
    }
    out.items.push_back(static_cast<AchItem&&>(i));
  }
  std::stable_sort(out.items.begin(), out.items.end(), [](const AchItem& a, const AchItem& b) {
    if (a.unlocked != b.unlocked) return a.unlocked;
    return a.when > b.when;   // keep the game's order
  });
}

std::string ach_sgi_make(const Pixels& px) {
  std::string out;
  if (!px.ok()) return out;
  const int w = px.w, h = px.h, ow = std::min(w, kSgiSide), oh = std::min(h, kSgiSide);
  out.reserve(8 + size_t(ow) * size_t(oh) * 3);
  out.assign("SGI1", 4);
  for (int v : {ow, oh}) {
    out += char(v & 255);
    out += char(v >> 8);
  }
  for (int y = 0; y < oh; y++) {   // must match overlay_icon_convert on the game side
    const int y0 = y * h / oh, y1 = std::max(y0 + 1, (y + 1) * h / oh);
    for (int x = 0; x < ow; x++) {
      const int x0 = x * w / ow, x1 = std::max(x0 + 1, (x + 1) * w / ow);
      uint32_t r = 0, g = 0, b = 0;
      for (int j = y0; j < y1; j++)
        for (int i = x0; i < x1; i++) {
          const uint32_t p = px.px[size_t(j) * size_t(w) + size_t(i)];
          r += p & 255;
          g += (p >> 8) & 255;
          b += (p >> 16) & 255;
        }
      const uint32_t n = uint32_t((x1 - x0) * (y1 - y0));
      out += char(r / n);
      out += char(g / n);
      out += char(b / n);
    }
  }
  return out;
}

bool ach_sgi_parse(const uint8_t* d, size_t size, int side, Pixels& out) {
  out.reset();
  if (!d || size < 8 || size > kSgiMax || side < 1 || side > 512) return false;
  if (d[0] != 'S' || d[1] != 'G' || d[2] != 'I' || d[3] != '1') return false;
  const int w = d[4] | d[5] << 8, h = d[6] | d[7] << 8;
  if (w < 1 || h < 1 || w > kSgiSide || h > kSgiSide || size != 8 + size_t(w) * size_t(h) * 3) return false;
  if (!out.alloc(side, side)) return false;
  const uint8_t* src = d + 8;
  const float sx = float(w) / float(side), sy = float(h) / float(side);
  for (int y = 0; y < side; y++) {
    const float fy0 = float(y) * sy, fy1 = float(y + 1) * sy;
    const int y0 = std::min(h - 1, int(fy0)), y1 = std::clamp(int(std::ceil(fy1)), y0 + 1, h);
    for (int x = 0; x < side; x++) {
      const float fx0 = float(x) * sx, fx1 = float(x + 1) * sx;
      const int x0 = std::min(w - 1, int(fx0)), x1 = std::clamp(int(std::ceil(fx1)), x0 + 1, w);
      float c[3] = {0, 0, 0}, area = 0;
      for (int j = y0; j < y1; j++) {
        const float ky = std::max(0.0f, std::min(fy1, float(j + 1)) - std::max(fy0, float(j)));
        const uint8_t* p = src + (size_t(j) * size_t(w) + size_t(x0)) * 3;
        for (int i = x0; i < x1; i++, p += 3) {
          const float k = ky * std::max(0.0f, std::min(fx1, float(i + 1)) - std::max(fx0, float(i)));
          for (int n = 0; n < 3; n++) c[n] += k * float(p[n]);
          area += k;
        }
      }
      uint32_t v[3];
      for (int n = 0; n < 3; n++) v[n] = area > 0 ? uint32_t(std::clamp(c[n] / area + 0.5f, 0.0f, 255.0f)) : 0;
      out.px[size_t(y) * size_t(side) + size_t(x)] = 0xFF000000u | v[2] << 16 | v[1] << 8 | v[0];
    }
  }
  return true;
}
