// Byte mode, ECC M, versions 1-9.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct QrCode {
  int size = 0;
  std::vector<uint8_t> dark;
  bool at(int x, int y) const { return dark[size_t(y) * size + x] != 0; }
};

// False when the text doesn't fit.
bool qr_encode(const std::string& text, QrCode& out);
