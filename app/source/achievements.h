// Read only, nothing here changes achievements on Steam.
// The .sgi icon cache is shared with steamgrator/steamclient/overlay.cpp.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "image.h"

struct UserStats;

struct AchItem {
  std::string name, desc;
  std::string icon;
  bool unlocked = false, hidden = false;
  uint32_t when = 0;
};

enum class AchState {
  Ok,
  NoCache,   // no session and nothing saved
  Refused,
  Failed,
};
struct AchList {
  uint32_t appid = 0;
  uint64_t steamid = 0;
  AchState state = AchState::Failed;
  bool cached = false;
  int unlocked = 0;
  std::vector<AchItem> items;
};

enum class AchIconState { Ok, Missing, Failed };   // Failed may be retried, Missing not in this session
struct AchIcon {
  uint32_t appid = 0;
  std::string icon;
  AchIconState state = AchIconState::Failed;
  Pixels px;
};

constexpr int kAchIcon = 56;
constexpr int kSgiSide = 96;
constexpr size_t kSgiMax = 8 + size_t(kSgiSide) * kSgiSide * 3;
constexpr size_t kAchMaxItems = 20000;    // sanity limit for damaged data

void ach_build(const UserStats& u, AchList& out);

// Rejects anything unsafe to use in a path.
bool ach_icon_ok(const std::string& icon);
std::string ach_sgi_make(const Pixels& px);
bool ach_sgi_parse(const uint8_t* data, size_t size, int side, Pixels& out);
