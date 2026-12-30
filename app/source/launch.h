// The core skips every launch entry tied to a branch, also the ones for "public", which is the branch it installs.
// No app state here, so it can be tested on the PC.
#pragma once
#include <string>
#include "kv.h"

struct LaunchEntry { std::string exe, args, workdir; };

// The Windows entry for the public branch, the default one first. False when the game has none.
bool public_launch(const Kv& game_info, LaunchEntry& out);
