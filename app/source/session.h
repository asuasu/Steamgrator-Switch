// The kaiHEN plugin that holds the Steam logon.
#pragma once
#include <string>

// Once removed, it leaves memory when the console restarts.
enum class SessionPlugin { Unavailable, Ask, Off, On };   // Unavailable: no kaiHEN on the SD
SessionPlugin session_plugin_state();
// Call once at start. Returns a line for the log, or "".
std::string session_plugin_init();
// Also saves the answer.
bool session_plugin_set(bool on);

// No restart needed. After a true, call the poll every frame until it leaves Working.
enum class PluginStart { Working, Running, NeedsRestart };
bool session_plugin_launch();
PluginStart session_plugin_launch_poll();
// False when it is not running.
bool session_plugin_start(const char* proxy);
// For the log.
std::string session_plugin_detail();
// The steps are in plugin/main.cpp.
std::string session_plugin_status();
