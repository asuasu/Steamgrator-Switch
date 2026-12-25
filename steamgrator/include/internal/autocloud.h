// No save may be lost: conflicts wait for the caller's choice, nothing is deleted from the cloud and replaced files
// go to <base>/backup.
// Steam doesn't tell what was deleted on another machine, so those saves go back to the cloud.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "cloud.h"

struct Kv;

struct AutoCloudRule { std::string root, path, pattern; bool recursive = false; };   // '/' separated, no slash at the ends

// An empty folder leaves its rules out.
struct AutoCloudDirs { std::string install, documents, local, local_low, roaming, saved_games, program_data; };

struct AutoCloudGame {
  uint32_t appid = 0;
  std::string base;
  AutoCloudDirs dirs;
  bool foreign = false;                 // ask before giving another account's saves to this one
  int64_t quota = 0;                    // 0: no Steam Cloud
  std::vector<AutoCloudRule> rules;
};
void autocloud_rules(const Kv& appinfo, uint64_t steamid, AutoCloudGame& g);

enum AutoCloudChoice { kAutoCloudAsk = 0, kAutoCloudLocal = 1, kAutoCloudCloud = 2 };

struct AutoCloudResult {
  bool conflict = false;                // nothing was transferred, call again with a choice
  uint64_t local_time = 0, cloud_time = 0, local_size = 0, cloud_size = 0;
  int differ = 0;
  int downloaded = 0, uploaded = 0, removed_local = 0, skipped = 0;
};

// Replaceable, so tests run without Steam.
struct AutoCloudOps {
  std::function<bool(std::vector<CloudFile>&)> list;
  std::function<bool(const std::string&, std::vector<uint8_t>&, CloudFile&)> download;
  std::function<bool(const std::vector<CloudPut>&)> upload;
  std::function<bool()> stop;
  std::function<void(const char*)> log;
};
// What was already transferred is remembered on failure.
bool autocloud_sync(const AutoCloudGame& g, AutoCloudChoice choice, const AutoCloudOps& ops, AutoCloudResult& out, std::string& err);
bool autocloud_sync(sc_session& s, const AutoCloudGame& g, AutoCloudChoice choice, AutoCloudResult& out, std::string& err,
                    std::function<bool()> stop, std::function<void(const char*)> log);
