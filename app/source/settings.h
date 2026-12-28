// The app's own options, all in one file the player can also edit.
#pragma once
#include <string>

#ifndef SG_SETTINGS_DIR   // the PC tests use another folder
#define SG_SETTINGS_DIR "sdmc:/steamgrator"
#endif
#define SG_SETTINGS_FILE SG_SETTINGS_DIR "/settings.ini"

// The keys are in settings.cpp. The first call also takes in the old one-option files.
std::string setting(const char* key);
bool setting_on(const char* key);
bool set_setting(const char* key, const std::string& value);
