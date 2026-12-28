// Session daemon: keeps one Steam logon alive for all local clients (see daemon.cpp).
#pragma once
#include <string>
#include "cm.h"

std::string user_dir();           // per-user folder shared by steamgrator processes (created on demand by writers)
std::string daemon_info_path();   // per-user file with the daemon's port and secret
// Serves until idle for idle_s seconds without clients (0 = forever). Returns 0 on a normal exit.
// on_demand also returns when a logon fails or the connection drops with no clients, the plugin starts it again.
int daemon_run(const std::string& account, const std::string& token, int idle_s, bool on_demand = false);
// Waits for a logon in progress. False if there is none.
bool daemon_attach(sc_session& s, const std::string& account);
bool daemon_kill();   // asks the running daemon to log off and exit; false if none answered
