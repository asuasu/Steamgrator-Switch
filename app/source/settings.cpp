#include "settings.h"
#include <cstdio>
#include <mutex>
#include <vector>
#include <sys/stat.h>
#ifdef _WIN32   // update_test
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#endif

namespace {
#define SG SG_SETTINGS_DIR
struct Option {
  const char *key, *fallback, *help;
  const char* old_file;   // held only this option until 1.0.21
  bool old_wins = false;  // full packages and older apps still write the file
};
const Option kOptions[] = {
    {"offline", "0", "1 = start in Offline Mode", SG "/offline.txt"},
    {"cloud_sync", "1", "1 = keep saves equal to the ones in Steam Cloud, 0 = off", SG "/cloud_sync.txt"},
    {"ram_warning", "4", "flag games that ask for more RAM than this, in GB: 4, 6 or 8, 0 = off", SG "/ram_warn.txt"},
    {"library_order", "name", "order of the library: name, name_desc or size (installed games, largest first)", ""},
    {"language", "auto", "auto = the console's language, or en, pt-BR, es, ja", SG "/language.txt"},
    {"session_plugin", "ask", "kaiHEN plugin that keeps the Steam session open: 1 = install, 0 = remove, ask = the app asks", SG "/session_plugin.txt"},
    {"pc_ip", "", "last address of the PC running Steamgrator Proxy", SG "/pc_ip.txt"},
    {"version", "", "installed version, written by the updater", SG "/version.txt", true},
};

struct Settings {
  std::mutex mu;
  bool loaded = false, readable = true;
  std::vector<std::string> lines;   // kept as they are, so the player's own comments stay
};
Settings& settings() {   // used before main by ui.cpp
  static Settings s;
  return s;
}

std::string trim(const std::string& s) {
  const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// False when the file could not be read.
bool read_lines(const char* path, std::vector<std::string>& out) {
  FILE* f = std::fopen(path, "rb");
  if (!f) return false;
  std::string all;
  char b[512];
  for (size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) all.append(b, n);
  const bool ok = !std::ferror(f);
  std::fclose(f);
  if (all.compare(0, 3, "\xef\xbb\xbf") == 0) all.erase(0, 3);   // Notepad's mark
  for (size_t p = 0; p < all.size();) {
    size_t e = all.find('\n', p);
    if (e == std::string::npos) e = all.size();
    std::string l = all.substr(p, e - p);
    if (!l.empty() && l.back() == '\r') l.pop_back();
    out.push_back(l);
    p = e + 1;
  }
  return ok;
}

std::string* find(Settings& s, const std::string& key) {
  for (std::string& l : s.lines) {
    const std::string t = trim(l);
    const size_t eq = t.find('=');
    if (!t.empty() && t[0] != ';' && t[0] != '#' && eq != std::string::npos && trim(t.substr(0, eq)) == key) return &l;
  }
  return nullptr;
}

bool save(const Settings& s) {
  mkdir(SG, 0777);
  const char* tmp = SG_SETTINGS_FILE ".tmp";
  FILE* f = std::fopen(tmp, "wb");
  if (!f) return false;
  bool ok = true;
  for (const std::string& l : s.lines) ok = std::fprintf(f, "%s\n", l.c_str()) > 0 && ok;
  ok = std::fclose(f) == 0 && ok;
  if (!ok) return false;
  std::remove(SG_SETTINGS_FILE);   // FAT/exFAT rename doesn't replace
  return std::rename(tmp, SG_SETTINGS_FILE) == 0;
}

void load(Settings& s) {
  s.loaded = true;
  struct stat st;
  if (stat(SG_SETTINGS_FILE, &st) == 0) s.readable = read_lines(SG_SETTINGS_FILE, s.lines);
  else read_lines(SG_SETTINGS_FILE ".tmp", s.lines);   // the power went out inside save()
  bool changed = false;
  if (s.lines.empty()) s.lines = {"; Steamgrator settings. The app's Settings screen changes this file too.", "[steamgrator]"};
  for (const Option& o : kOptions) {
    std::string* line = find(s, o.key);
    if (line && !o.old_wins) continue;
    std::vector<std::string> old;
    read_lines(o.old_file, old);
    const std::string v = old.empty() ? "" : trim(old[0]);
    if (line) {
      if (v.empty()) continue;
      *line = std::string(o.key) + " = " + v;
      changed = true;
      continue;
    }
    s.lines.push_back("");
    s.lines.push_back(std::string("; ") + o.help);
    s.lines.push_back(std::string(o.key) + " = " + (v.empty() ? o.fallback : v));
    changed = true;
  }
  if (!s.readable || (changed && !save(s))) return;   // the old files still hold the choices
  for (const Option& o : kOptions) std::remove(o.old_file);
}
}

std::string setting(const char* key) {
  Settings& s = settings();
  std::lock_guard<std::mutex> l(s.mu);
  if (!s.loaded) load(s);
  const std::string* line = find(s, key);
  std::string v = line ? trim(line->substr(line->find('=') + 1)) : "";
  if (v.empty())
    for (const Option& o : kOptions)
      if (std::string(key) == o.key) v = o.fallback;
  return v;
}

bool setting_on(const char* key) { return setting(key) == "1"; }

bool set_setting(const char* key, const std::string& value) {
  Settings& s = settings();
  std::lock_guard<std::mutex> l(s.mu);
  if (!s.loaded) load(s);
  if (!s.readable) return false;   // would lose what is in the file
  std::string* line = find(s, key);
  if (!line) line = &s.lines.emplace_back();
  const std::string before = *line, now = std::string(key) + " = " + value;
  if (before == now) return true;
  *line = now;
  if (save(s)) return true;
  *find(s, key) = before;
  return false;
}
