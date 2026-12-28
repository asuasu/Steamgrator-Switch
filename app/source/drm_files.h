// Games with Steam's DRM check that steamclient.dll is signed by Valve. Ours reads these copies for that.
#pragma once
#include <string>

bool drm_files_missing(const std::string& dir);
bool drm_files_get(const std::string& dir, std::string& err);
