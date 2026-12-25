// Synced right before a game starts because the system usually kills games on exit, leaving no time to upload.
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
  std::string name_of(uint32_t appid);

  Shared& sh;
};
