// Based on Project Nayuki's QR Code generator, only what the login needs: byte mode, ECC M, versions 1-9.
#include "qr.h"
#include <algorithm>
#include <array>
#include <cstdlib>

namespace {
// Indexed by version.
const int kEccPerBlock[10] = {0, 10, 16, 26, 18, 24, 16, 18, 22, 22};
const int kBlocks[10] = {0, 1, 1, 1, 2, 2, 4, 4, 4, 5};

int raw_modules(int ver) {
  int r = (16 * ver + 128) * ver + 64;
  if (ver >= 2) {
    int n = ver / 7 + 2;
    r -= (25 * n - 10) * n - 55;
    if (ver >= 7) r -= 36;
  }
  return r;
}
int data_codewords(int ver) { return raw_modules(ver) / 8 - kEccPerBlock[ver] * kBlocks[ver]; }

uint8_t gf_mul(uint8_t x, uint8_t y) {   // GF(2^8), 0x11D
  int z = 0;
  for (int i = 7; i >= 0; i--) {
    z = (z << 1) ^ ((z >> 7) * 0x11D);
    z ^= ((y >> i) & 1) * x;
  }
  return uint8_t(z);
}
std::vector<uint8_t> rs_divisor(int degree) {
  std::vector<uint8_t> r(size_t(degree), 0);
  r[size_t(degree) - 1] = 1;
  uint8_t root = 1;
  for (int i = 0; i < degree; i++) {
    for (size_t j = 0; j < r.size(); j++) {
      r[j] = gf_mul(r[j], root);
      if (j + 1 < r.size()) r[j] ^= r[j + 1];
    }
    root = gf_mul(root, 0x02);
  }
  return r;
}
std::vector<uint8_t> rs_remainder(const std::vector<uint8_t>& data, const std::vector<uint8_t>& div) {
  std::vector<uint8_t> r(div.size(), 0);
  for (uint8_t b : data) {
    uint8_t f = uint8_t(b ^ r[0]);
    r.erase(r.begin());
    r.push_back(0);
    for (size_t i = 0; i < r.size(); i++) r[i] ^= gf_mul(div[i], f);
  }
  return r;
}

struct Builder {
  int ver, size;
  std::vector<uint8_t> mod, fn;
  explicit Builder(int v) : ver(v), size(v * 4 + 17), mod(size_t(size) * size, 0), fn(size_t(size) * size, 0) {}
  bool get(int x, int y) const { return mod[size_t(y) * size + x] != 0; }
  void set_fn(int x, int y, bool dark) { mod[size_t(y) * size + x] = dark; fn[size_t(y) * size + x] = 1; }

  std::vector<int> align_pos() const {
    if (ver == 1) return {};
    int n = ver / 7 + 2;
    int step = (ver * 4 + n * 2 + 1) / (n * 2 - 2) * 2;
    std::vector<int> r;
    for (int i = 0, pos = size - 7; i < n - 1; i++, pos -= step) r.insert(r.begin(), pos);
    r.insert(r.begin(), 6);
    return r;
  }
  void finder(int x, int y) {
    for (int dy = -4; dy <= 4; dy++)
      for (int dx = -4; dx <= 4; dx++) {
        int d = std::max(std::abs(dx), std::abs(dy)), xx = x + dx, yy = y + dy;
        if (xx >= 0 && xx < size && yy >= 0 && yy < size) set_fn(xx, yy, d != 2 && d != 4);
      }
  }
  void alignment(int x, int y) {
    for (int dy = -2; dy <= 2; dy++)
      for (int dx = -2; dx <= 2; dx++) set_fn(x + dx, y + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
  }
  void format_bits(int mask) {
    int data = (0 /* level M */ << 3) | mask, rem = data;
    for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (data << 10 | rem) ^ 0x5412;
    auto bit = [&](int i) { return ((bits >> i) & 1) != 0; };
    for (int i = 0; i <= 5; i++) set_fn(8, i, bit(i));
    set_fn(8, 7, bit(6));
    set_fn(8, 8, bit(7));
    set_fn(7, 8, bit(8));
    for (int i = 9; i < 15; i++) set_fn(14 - i, 8, bit(i));
    for (int i = 0; i < 8; i++) set_fn(size - 1 - i, 8, bit(i));
    for (int i = 8; i < 15; i++) set_fn(8, size - 15 + i, bit(i));
    set_fn(8, size - 8, true);
  }
  void version_bits() {
    if (ver < 7) return;
    int rem = ver;
    for (int i = 0; i < 12; i++) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
    long bits = long(ver) << 12 | rem;
    for (int i = 0; i < 18; i++) {
      bool b = ((bits >> i) & 1) != 0;
      int a = size - 11 + i % 3, c = i / 3;
      set_fn(a, c, b);
      set_fn(c, a, b);
    }
  }
  void function_patterns() {
    for (int i = 0; i < size; i++) {
      set_fn(6, i, i % 2 == 0);
      set_fn(i, 6, i % 2 == 0);
    }
    finder(3, 3);
    finder(size - 4, 3);
    finder(3, size - 4);
    std::vector<int> p = align_pos();
    int n = int(p.size());
    for (int i = 0; i < n; i++)
      for (int j = 0; j < n; j++)
        if (!((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0))) alignment(p[size_t(i)], p[size_t(j)]);
    format_bits(0);
    version_bits();
  }
  void codewords(const std::vector<uint8_t>& data) {
    size_t i = 0;
    for (int right = size - 1; right >= 1; right -= 2) {
      if (right == 6) right = 5;
      for (int vert = 0; vert < size; vert++)
        for (int j = 0; j < 2; j++) {
          int x = right - j;
          bool upward = ((right + 1) & 2) == 0;
          int y = upward ? size - 1 - vert : vert;
          if (!fn[size_t(y) * size + x] && i < data.size() * 8) {
            mod[size_t(y) * size + x] = (data[i >> 3] >> (7 - int(i & 7))) & 1;
            i++;
          }
        }
    }
  }
  void apply_mask(int m) {
    for (int y = 0; y < size; y++)
      for (int x = 0; x < size; x++) {
        bool inv;
        switch (m) {
          case 0: inv = (x + y) % 2 == 0; break;
          case 1: inv = y % 2 == 0; break;
          case 2: inv = x % 3 == 0; break;
          case 3: inv = (x + y) % 3 == 0; break;
          case 4: inv = (x / 3 + y / 2) % 2 == 0; break;
          case 5: inv = x * y % 2 + x * y % 3 == 0; break;
          case 6: inv = (x * y % 2 + x * y % 3) % 2 == 0; break;
          default: inv = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
        }
        if (inv && !fn[size_t(y) * size + x]) mod[size_t(y) * size + x] ^= 1;
      }
  }

  using Hist = std::array<int, 7>;
  void hist_add(int run, Hist& h) const {
    if (h[0] == 0) run += size;
    for (int i = 6; i > 0; i--) h[size_t(i)] = h[size_t(i) - 1];
    h[0] = run;
  }
  int hist_count(const Hist& h) const {
    int n = h[1];
    bool core = n > 0 && h[2] == n && h[3] == n * 3 && h[4] == n && h[5] == n;
    return (core && h[0] >= n * 4 && h[6] >= n ? 1 : 0) + (core && h[6] >= n * 4 && h[0] >= n ? 1 : 0);
  }
  int hist_end(bool color, int run, Hist& h) const {
    if (color) { hist_add(run, h); run = 0; }
    run += size;
    hist_add(run, h);
    return hist_count(h);
  }
  long line_penalty(bool rows) const {
    long r = 0;
    for (int a = 0; a < size; a++) {
      bool color = false;
      int run = 0;
      Hist h{};
      for (int b = 0; b < size; b++) {
        bool c = rows ? get(b, a) : get(a, b);
        if (c == color) {
          run++;
          if (run == 5) r += 3;
          else if (run > 5) r++;
        } else {
          hist_add(run, h);
          if (!color) r += hist_count(h) * 40;
          color = c;
          run = 1;
        }
      }
      r += hist_end(color, run, h) * 40;
    }
    return r;
  }
  long penalty() const {
    long r = line_penalty(true) + line_penalty(false);
    for (int y = 0; y < size - 1; y++)
      for (int x = 0; x < size - 1; x++) {
        bool c = get(x, y);
        if (c == get(x + 1, y) && c == get(x, y + 1) && c == get(x + 1, y + 1)) r += 3;
      }
    long dark = 0;
    for (uint8_t m : mod) dark += m;
    long total = long(size) * size;
    long k = (std::labs(dark * 20 - total * 10) + total - 1) / total - 1;
    return r + k * 10;
  }
};
}  // namespace

bool qr_encode(const std::string& text, QrCode& out) {
  out = QrCode();
  int ver = 1;
  while (ver <= 9 && 12 + 8 * text.size() > size_t(data_codewords(ver)) * 8) ver++;
  if (ver > 9) return false;
  size_t cap = size_t(data_codewords(ver));

  std::vector<uint8_t> bits;
  auto put = [&](uint32_t v, int n) { for (int i = n - 1; i >= 0; i--) bits.push_back(uint8_t((v >> i) & 1)); };
  put(0x4, 4);
  put(uint32_t(text.size()), 8);
  for (unsigned char c : text) put(c, 8);
  put(0, int(std::min<size_t>(4, cap * 8 - bits.size())));
  put(0, int((8 - bits.size() % 8) % 8));
  for (uint8_t pad = 0xEC; bits.size() < cap * 8; pad ^= 0xEC ^ 0x11) put(pad, 8);
  std::vector<uint8_t> data(cap, 0);
  for (size_t i = 0; i < bits.size(); i++) data[i >> 3] |= uint8_t(bits[i] << (7 - (i & 7)));

  int nblocks = kBlocks[ver], ecclen = kEccPerBlock[ver], raw = raw_modules(ver) / 8;
  int nshort = nblocks - raw % nblocks, shortlen = raw / nblocks;
  std::vector<uint8_t> div = rs_divisor(ecclen);
  std::vector<std::vector<uint8_t>> blocks;
  for (int i = 0, k = 0; i < nblocks; i++) {
    int len = shortlen - ecclen + (i < nshort ? 0 : 1);
    std::vector<uint8_t> d(data.begin() + k, data.begin() + k + len);
    k += len;
    std::vector<uint8_t> ecc = rs_remainder(d, div);
    if (i < nshort) d.push_back(0);
    d.insert(d.end(), ecc.begin(), ecc.end());
    blocks.push_back(d);
  }
  std::vector<uint8_t> all;
  for (size_t i = 0; i < blocks[0].size(); i++)
    for (size_t j = 0; j < blocks.size(); j++)
      if (i != size_t(shortlen - ecclen) || int(j) >= nshort) all.push_back(blocks[j][i]);

  Builder b(ver);
  b.function_patterns();
  b.codewords(all);
  int best = 0;
  long best_score = -1;
  for (int m = 0; m < 8; m++) {
    b.apply_mask(m);
    b.format_bits(m);
    long s = b.penalty();
    if (best_score < 0 || s < best_score) { best = m; best_score = s; }
    b.apply_mask(m);
  }
  b.apply_mask(best);
  b.format_bits(best);
  out.size = b.size;
  out.dark = b.mod;
  return true;
}
