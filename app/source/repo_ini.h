// The .ini files of the public repo, cached on the SD. The first line is version=<integer>.
#pragma once
#include <functional>
#include <string>

struct RepoIni {
  const char* name;   // for the log
  const char* url;
  const char* file;
};

// Updates the caches on a thread. log is called from there.
void repo_inis_check(void (*log)(const char* line));
void repo_inis_shutdown();

// Every key=value line with its section, until the callback returns false. Don't trust the content.
void repo_ini_read(const RepoIni& ini, const std::function<bool(const std::string& section, const std::string& key, const std::string& value)>& line);

// Returns the line for the log.
std::string repo_ini_refresh(const RepoIni& ini);
