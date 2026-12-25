// Only keeps what Steam sent while online, see docs/offline.md.
#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "cm.h"
#include "userstats.h"

struct OfflineAccount {
  std::string account, persona;
  uint64_t steamid = 0;
  uint32_t validated = 0;                          // unix time
  std::vector<License> licenses;
  std::map<uint32_t, PackageContents> packages;
};

// STEAMGRATOR_OFFLINE_DIR overrides it.
std::string offline_dir();
std::string offline_path(const std::string& account);
bool offline_save(const OfflineAccount& a);
bool offline_load(const std::string& account, OfflineAccount& out);
// Call after lib_fetch. Does nothing for anonymous sessions.
void offline_save_session(const sc_session& s);
// Does nothing when the account has no cache yet.
void offline_set_persona(const std::string& account, uint64_t steamid, const std::string& persona);

// Own licenses win over Family Sharing, then the earliest purchase.
void resolve_app_licenses(uint64_t steamid, const std::vector<License>& licenses, const std::map<uint32_t, PackageContents>& packages,
                          std::set<uint32_t>& owned, std::map<uint32_t, AppLicense>& app_license);
// Same codes as sc_owns_app.
int offline_access(const OfflineAccount& a, uint32_t appid);

// pending holds the offline changes Steam doesn't have yet.
bool userstats_cache_save(uint64_t steamid, const UserStats& u, const std::map<uint32_t, uint32_t>& pending);
bool userstats_cache_load(uint64_t steamid, uint32_t appid, UserStats& u, std::map<uint32_t, uint32_t>& pending);
// Achievement bits are OR-ed, so an unlock is never lost. Returns the changes to store.
std::map<uint32_t, uint32_t> userstats_merge_pending(UserStats& fresh, const UserStats& cached, const std::map<uint32_t, uint32_t>& pending);
