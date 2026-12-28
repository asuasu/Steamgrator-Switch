// Minimal protobuf wire codec: only what the Steam CM messages we use need.
#pragma once
#include <cstdint>
#include <string>
#include <vector>
namespace pb {
typedef std::vector<uint8_t> Bytes;

struct Writer {
  Bytes b;
  void varint(uint64_t v) { while (v >= 0x80) { b.push_back(uint8_t(v) | 0x80); v >>= 7; } b.push_back(uint8_t(v)); }
  void tag(uint32_t f, uint32_t wt) { varint((uint64_t(f) << 3) | wt); }
  void u(uint32_t f, uint64_t v) { tag(f, 0); varint(v); }
  void fixed64(uint32_t f, uint64_t v) { tag(f, 1); for (int i = 0; i < 8; i++) b.push_back(uint8_t(v >> (8 * i))); }
  void fixed32(uint32_t f, uint32_t v) { tag(f, 5); for (int i = 0; i < 4; i++) b.push_back(uint8_t(v >> (8 * i))); }
  void bytes(uint32_t f, const void* p, size_t n) { tag(f, 2); varint(n); b.insert(b.end(), (const uint8_t*)p, (const uint8_t*)p + n); }
  void str(uint32_t f, const std::string& s) { bytes(f, s.data(), s.size()); }
  void msg(uint32_t f, const Writer& w) { bytes(f, w.b.data(), w.b.size()); }
};

// Iterates fields of a message; unknown fields are simply skipped by the caller.
struct Reader {
  const uint8_t* p; const uint8_t* e;
  uint32_t field = 0, wt = 0; uint64_t v = 0; const uint8_t* data = nullptr; size_t len = 0;
  Reader(const uint8_t* d, size_t n) : p(d), e(d + n) {}
  bool varint(uint64_t& o) {
    o = 0;
    for (int s = 0; p < e && s < 64; s += 7) { uint8_t c = *p++; o |= uint64_t(c & 0x7f) << s; if (!(c & 0x80)) return true; }
    return false;
  }
  // false at end or on malformed input
  bool next() {
    uint64_t t;
    if (p >= e || !varint(t)) return false;
    field = uint32_t(t >> 3); wt = uint32_t(t & 7); data = nullptr; len = 0; v = 0;
    switch (wt) {
      case 0: return varint(v);
      case 1: if (e - p < 8) return false; for (int i = 0; i < 8; i++) v |= uint64_t(p[i]) << (8 * i); p += 8; return true;
      case 5: if (e - p < 4) return false; for (int i = 0; i < 4; i++) v |= uint64_t(p[i]) << (8 * i); p += 4; return true;
      case 2: { uint64_t n; if (!varint(n) || n > uint64_t(e - p)) return false; data = p; len = size_t(n); p += n; return true; }
      default: return false;
    }
  }
  std::string str() const { return std::string((const char*)data, len); }
};
}  // namespace pb
