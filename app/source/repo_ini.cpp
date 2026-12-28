#include "repo_ini.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include "modules.h"
#include "profiles.h"
#include "update.h"

namespace {
constexpr size_t kMaxSize = 4 << 20, kHeadSize = 64;
std::mutex g_file_mu;   // a cache is replaced while the UI may read it
std::atomic<bool> g_cancel{false};
std::thread g_thread;

std::string trim(const std::string& s) {
  const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// 0 unless the text starts with a whole "version=<integer>" line.
int parse_version(const std::string& text) {
  const size_t start = text.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0, end = text.find('\n');
  if (end == std::string::npos || end < start) return 0;
  const std::string line = text.substr(start, end - start);
  const size_t eq = line.find('=');
  if (eq == std::string::npos || trim(line.substr(0, eq)) != "version") return 0;
  const std::string v = trim(line.substr(eq + 1));
  if (v.empty() || v.size() > 9 || v.find_first_not_of("0123456789") != std::string::npos) return 0;
  return std::atoi(v.c_str());
}

int cached_version(const char* file) {
  FILE* f = std::fopen(file, "rb");
  if (!f) return 0;
  char b[kHeadSize];
  const size_t n = std::fread(b, 1, sizeof b, f);
  std::fclose(f);
  return parse_version(std::string(b, n));
}

bool store(const char* file, const std::string& text) {
  const std::string tmp = std::string(file) + ".tmp";
  FILE* f = std::fopen(tmp.c_str(), "wb");
  if (!f) return false;
  bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  ok = std::fclose(f) == 0 && ok;
  if (ok) {
    std::lock_guard<std::mutex> l(g_file_mu);
    std::remove(file);   // FAT/exFAT rename doesn't replace
    ok = std::rename(tmp.c_str(), file) == 0;
  }
  if (!ok) std::remove(tmp.c_str());
  return ok;
}
}

std::string repo_ini_refresh(const RepoIni& ini) {
  const int have = cached_version(ini.file);
  const std::string cached = std::string(ini.name) + ": cached version " + std::to_string(have) + ", ";
  std::string head, text, err;
  int st = upd::http_fetch(ini.url, 0, [&](const uint8_t* p, size_t n) {
    head.append(reinterpret_cast<const char*>(p), n);
    return head.size() < kHeadSize && head.find('\n') == std::string::npos;   // the server may ignore the range
  }, err, nullptr, nullptr, &g_cancel, kHeadSize);
  const int remote = parse_version(head);
  if (!remote) return cached + "check failed: " + (st > 0 ? "HTTP " + std::to_string(st) + ", no version" : head.empty() ? err : "no version");
  if (remote <= have) return cached + "up to date";
  st = upd::http_fetch(ini.url, 0, [&](const uint8_t* p, size_t n) {
    if (text.size() + n > kMaxSize) return false;
    text.append(reinterpret_cast<const char*>(p), n);
    return true;
  }, err, nullptr, nullptr, &g_cancel);
  if (st != 200) return cached + "download failed: " + (st > 0 ? "HTTP " + std::to_string(st) : err);
  const int got = parse_version(text);   // the CDN may serve another version than the one just seen
  if (got <= have) return cached + "the download has version " + std::to_string(got) + ", ignored";
  if (!store(ini.file, text)) return cached + "could not write " + ini.file;
  return cached + "updated to " + std::to_string(got);
}

void repo_ini_read(const RepoIni& ini, const std::function<bool(const std::string&, const std::string&, const std::string&)>& line) {
  std::lock_guard<std::mutex> l(g_file_mu);
  FILE* f = std::fopen(ini.file, "rb");
  if (!f) return;
  std::string section;
  char b[1024];
  while (std::fgets(b, sizeof b, f)) {
    const std::string s = trim(b);
    if (s.empty() || s[0] == ';' || s[0] == '#') continue;
    if (s[0] == '[') {
      section = s.back() == ']' ? s.substr(1, s.size() - 2) : "";
      continue;
    }
    const size_t eq = s.find('=');
    if (!section.empty() && eq != std::string::npos && !line(section, trim(s.substr(0, eq)), trim(s.substr(eq + 1)))) break;
  }
  std::fclose(f);
}

void repo_inis_check(void (*log)(const char* line)) {
  if (g_thread.joinable()) return;
  g_thread = std::thread([log] {
    for (const RepoIni* ini : {&kProfilesIni, &kModulesIni})
      if (!g_cancel) log(repo_ini_refresh(*ini).c_str());
  });
}

void repo_inis_shutdown() {
  g_cancel = true;
  if (g_thread.joinable()) g_thread.join();
}

