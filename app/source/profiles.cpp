#include "profiles.h"

std::vector<std::pair<std::string, std::string>> profile_for(uint32_t appid) {
  std::vector<std::pair<std::string, std::string>> kv;
  const std::string wanted = std::to_string(appid);
  bool inside = false;
  repo_ini_read(kProfilesIni, [&](const std::string& section, const std::string& key, const std::string& value) {
    if (section == wanted) kv.emplace_back(key, value);
    else if (inside) return false;
    inside = section == wanted;
    return true;
  });
  return kv;
}
