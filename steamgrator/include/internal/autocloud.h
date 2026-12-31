// Steam Cloud for a game that is not running, both Auto-Cloud files and ISteamRemoteStorage ones.
// No save may be lost: conflicts wait for the caller, the cloud is never deleted from and replaced files go to
// <base>/backup.
// Steam doesn't say what was deleted on another machine, so such a save goes back to the cloud.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "cloud.h"

struct Kv;

// local_*: where the files are on Windows, "rootoverrides" can move them.
// '/' separated, no slash at the ends.
struct AutoCloudRule { std::string root, path, pattern; bool recursive = false; std::string local_root, local_path; };

// An empty one leaves its rules out.
struct AutoCloudDirs { std::string install, documents, local, local_low, roaming, saved_games, program_data; };

struct AutoCloudGame {
  uint32_t appid = 0;
  std::string base;                     // <steamapps>/steamgrator/cloud/<account>/<appid>
  AutoCloudDirs dirs;
  bool foreign = false;                 // last synced by another account, ask first
  int64_t quota = 0;                    // 0: the app does not use Steam Cloud
  std::vector<AutoCloudRule> rules;
};
void autocloud_rules(const Kv& appinfo, uint64_t steamid, AutoCloudGame& g);

enum AutoCloudChoice { kAutoCloudAsk = 0, kAutoCloudLocal = 1, kAutoCloudCloud = 2 };

struct AutoCloudResult {
  bool conflict = false;                // both sides changed: nothing was transferred, call again with a choice
  uint64_t local_time = 0, cloud_time = 0, local_size = 0, cloud_size = 0;   // the newest file and the total size of what differs
  int differ = 0;                       // conflict: how many files
  int downloaded = 0, uploaded = 0, removed_local = 0, skipped = 0;
};

// Replaced in the tests.
struct AutoCloudOps {
  std::function<bool(std::vector<CloudFile>&)> list;                                    // the whole list
  std::function<bool(const std::string&, std::vector<uint8_t>&, CloudFile&)> download;
  std::function<bool(const std::vector<CloudPut>&)> upload;
  std::function<bool()> stop;                                                           // give up between files
  std::function<void(const char*)> log;
};
// False if something failed. What was already transferred is remembered.
bool autocloud_sync(const AutoCloudGame& g, AutoCloudChoice choice, const AutoCloudOps& ops, AutoCloudResult& out, std::string& err);
bool autocloud_sync(sc_session& s, const AutoCloudGame& g, AutoCloudChoice choice, AutoCloudResult& out, std::string& err,
                    std::function<bool()> stop, std::function<void(const char*)> log);
