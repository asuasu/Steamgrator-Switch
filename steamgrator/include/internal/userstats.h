// Raw 32-bit values: int32, float bits or an achievement bitfield.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "cm.h"

struct StatDef { uint32_t id = 0; int type = 0; std::string name, display, min, max, def; };  // type: 1 int, 2 float, 3 avg-rate, 4 achievement bits
struct AchievementDef {
  uint32_t stat_id = 0;
  int bit = 0;
  std::string name, display_name, description;
  bool hidden = false;
  float min_val = 0.0f;
  float max_val = 0.0f;
  bool has_limits = false;
  std::string icon;
};

struct UserStats {
  uint32_t appid = 0, crc = 0;
  std::vector<StatDef> defs;
  std::vector<AchievementDef> achievements;
  std::map<uint32_t, uint32_t> values;                   // stat id -> raw value
  std::map<std::pair<uint32_t, int>, uint32_t> unlock_time;  // (stat id, bit) -> unix time

  const StatDef* stat_by_name(const std::string& n) const { for (const StatDef& d : defs) if (d.name == n) return &d; return nullptr; }
  const AchievementDef* ach_by_name(const std::string& n) const { for (const AchievementDef& a : achievements) if (a.name == n) return &a; return nullptr; }
  bool unlocked(const AchievementDef& a) const { auto it = values.find(a.stat_id); return it != values.end() && ((it->second >> a.bit) & 1); }
};

bool games_played(sc_session& s, uint32_t appid, uint64_t server_steamid = 0, uint32_t server_ip = 0, uint16_t server_port = 0,
                  uint32_t process_id = 0, bool is_secure = false);  // appid 0 = not playing
bool userstats_get(sc_session& s, uint32_t appid, UserStats& out, uint64_t target_steamid = 0,  // 0 = the logged-in user
                   const std::string& language = "");                  // like "brazilian", English where a text lacks it
bool userstats_store(sc_session& s, UserStats& u, const std::map<uint32_t, uint32_t>& changed, bool explicit_reset = false, uint64_t target_steamid = 0);
void userstats_parse_schema(const uint8_t* data, size_t size, UserStats& out, const std::string& language);   // the binary schema of that answer
