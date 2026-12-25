// Input comes from the network and the SD, so nothing here may crash on garbage: it just becomes unknown.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct StoreInfo {
  uint32_t appid = 0;
  bool listed = false;               // false for delisted apps and tools
  std::vector<std::string> genres;
  int ram_mb = 0;                    // 0 = not stated
};

// False means fetch again later.
bool store_parse(uint32_t appid, const std::string& json, StoreInfo& out);
// Games published since 2025 only have art under a hashed folder, the fixed addresses return 404.
struct StoreArt {
  std::string capsule, header, hero;
};
// False means ask again later. A game without a page is still a valid answer.
bool store_art_parse(uint32_t appid, const std::string& json, StoreArt& out);
// MB, 0 when there is none or it makes no sense.
int store_ram_mb(const std::string& html);
constexpr int kStoreMaxRamMb = 1024 * 1024;

// Rejects anything malformed, the file may be corrupted.
std::string store_to_line(const StoreInfo& s);
bool store_from_line(const std::string& line, StoreInfo& out);
// Drops a last line without "\n", the app stopped mid-write. Returns how many lines were rejected.
int store_load(const std::string& text, std::vector<StoreInfo>& out);

// Dynamic collections are skipped, only Steam's client can evaluate their rules.
struct UserCollection {
  std::string id, name;
  std::vector<uint32_t> apps;
};
bool collection_parse(const std::string& key, const std::string& json, UserCollection& out);
// Returns how many lines were rejected.
std::string collections_to_text(const std::vector<UserCollection>& v);
int collections_load(const std::string& text, std::vector<UserCollection>& out);

bool store_text_ok(const std::string& s);
