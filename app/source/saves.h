// Synced before a game starts, there is no time to upload when it closes.
#pragma once
#include <functional>
#include <string>
#include <vector>
#include "autocloud.h"
#include "steam.h"

class SaveSync {
 public:
  explicit SaveSync(Shared& s) : sh(s) {}
  void step(sc_session& s, uint64_t steamid, const std::function<void()>& beat);

 private:
  enum class Result { Ok, Conflict, Failed, Stopped };
  Result run(sc_session& s, uint64_t steamid, uint32_t appid, AutoCloudChoice choice, const std::function<void()>& beat);
  void report(Result r, uint32_t appid);
  void after_game(sc_session& s, uint64_t steamid, const std::function<void()>& beat);
  std::string name_of(uint32_t appid);

  Shared& sh;
  bool after_game_done = false;
};
