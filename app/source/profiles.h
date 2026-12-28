// Game settings shared by the players, from profiles/profiles.ini in the public data branch.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include "repo_ini.h"

#ifndef SG_PROFILES_URL
#define SG_PROFILES_URL "https://raw.githubusercontent.com/marcussacana/Steamgrator-Switch/data/profiles/profiles.ini"
#endif
#ifndef SG_PROFILES_FILE   // the PC test uses another place
#define SG_PROFILES_FILE "sdmc:/steamgrator/wine/profiles.ini"
#endif

constexpr RepoIni kProfilesIni = {"profiles", SG_PROFILES_URL, SG_PROFILES_FILE};

// The game's key=value lines, empty without a profile. Don't trust the content.
std::vector<std::pair<std::string, std::string>> profile_for(uint32_t appid);
