// Optional Windows components a game can turn on, listed in modules/modules.ini in the public data branch.
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "repo_ini.h"
#include "update.h"

#ifndef SG_MODULES_URL
#define SG_MODULES_URL "https://raw.githubusercontent.com/marcussacana/Steamgrator-Switch/data/modules/modules.ini"
#endif
#ifndef SG_MODULES_ROOT   // the PC test uses another place
#define SG_MODULES_ROOT "sdmc:"
#endif
#define SG_MODULES_FILE SG_MODULES_ROOT "/steamgrator/wine/modules.ini"
#define SG_MODULES_DIR SG_MODULES_ROOT "/steamgrator/wine/modules"

constexpr RepoIni kModulesIni = {"modules", SG_MODULES_URL, SG_MODULES_FILE};

// Bytes that tell a game needs the module. Text ignores case, for DLL names.
struct Signature { std::string bytes; bool text = false; };

struct Module {
  std::string id, name, url, sha256, overrides;
  int version = 0;
  uint64_t size = 0;
  std::vector<std::string> needs, conflicts;
  std::vector<Signature> signatures;   // one is enough
};

// It becomes a folder name here and in wine.nro.
bool module_id_ok(const std::string& id);
// "a,b", without the invalid and the repeated ones.
std::vector<std::string> module_ids(const std::string& list);
std::string module_list(const std::vector<std::string>& ids);
// Only the ones that can be downloaded.
std::vector<Module> modules_offered();
// 0 when it isn't.
int module_installed(const std::string& id);
// The game's modules and what they need, without the conflicts.
std::vector<std::string> modules_resolve(const std::vector<std::string>& ids, const std::vector<Module>& offered);
// "text",42 53 4a 42: text in quotes or hex, at least 4 bytes. Empty when any is wrong.
std::vector<Signature> signatures_parse(const std::string& list);
// False for installers and crash reporters, which come with games that don't need the module.
bool module_scan_wants(const std::string& path);
// Looks for the signatures in files given in pieces.
class SignatureScan {
 public:
  explicit SignatureScan(const std::vector<Module>& mods);
  // False when there is nothing left to look for.
  bool feed(const char* data, size_t n);
  void next_file() { tail_.clear(); }
  std::vector<std::string> found;   // module ids

 private:
  std::vector<Module> left_;
  std::string tail_;
  size_t keep_ = 0;
};
// For launch.env, "" without modules. Only what is installed.
std::string modules_env(const std::vector<std::string>& ids);

// These are in update.cpp, only one download runs at a time. False while the app itself updates.
bool module_install(const Module& m);
bool module_busy(const std::string& id);
void module_cancel(const std::string& id);
bool modules_running();
// Of the last one, whose id is in step_version.
UpdateStatus module_status();
// False when it is being installed or could not be moved away.
bool module_remove(const std::string& id);
