// Some DLCs keep their files in depots of their own app instead of the game's ("hasdepotsindlc"), and the core's
// installer only sees the game's.
// No app state here, so it can be tested on the PC.
#pragma once
#include <cstdint>
#include <set>
#include <string>
#include <vector>
#include "kv.h"

struct DlcDepot { uint32_t dlc = 0, depot = 0; uint64_t manifest = 0, size = 0; };

// The owned DLCs of the game that may have such depots. disabled: UserConfig/DisabledDLC of the manifest.
std::vector<uint32_t> dlc_candidates(const Kv& game_info, const std::set<uint32_t>& owned, const std::string& disabled);
// The Windows depots of one of them. Leaves out what the game's own list already offers.
std::vector<DlcDepot> dlc_depots(const Kv& game_info, uint32_t dlc, const Kv& dlc_info, const std::string& language);
// state: the "AppState" of the manifest.
void dlc_record(Kv& state, const DlcDepot& d);
