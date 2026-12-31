// The running NRO can't be replaced, so the new one waits in steamgrator/update/ until the app closes or starts again.
// Packages are applied in order and version.txt is written after each one, so an interrupted update resumes.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

// Without a manifest the app never updates itself: it checks nothing, ignores update_url.txt and drops a waiting NRO.
#ifdef SG_UPDATE_MANIFEST_URL
constexpr bool kSelfUpdate = true;
#else
constexpr bool kSelfUpdate = false;
#define SG_UPDATE_MANIFEST_URL ""
#endif
#ifndef SG_VERSION
#define SG_VERSION "1.0"
#endif

namespace upd {

struct Ver {
  int major = -1, sub = 0, fix = 0;
  bool ok() const { return major >= 0; }
};
bool parse_ver(const std::string& s, Ver& v);
std::string ver_str(const Ver& v);              // leaves out a fix of 0
int ver_cmp(const Ver& a, const Ver& b);
inline bool operator<(const Ver& a, const Ver& b) { return ver_cmp(a, b) < 0; }

struct Package {
  Ver ver;
  Ver from;
  bool full = false;
  std::string url, alt, sha256;
  uint64_t size = 0;
  std::string notes;
};
struct Manifest {
  Ver latest;
  std::string notes;
  std::map<int, Package> fulls;
  std::map<Ver, Package> diffs;
};
bool parse_manifest(const std::string& text, Manifest& m, std::string& err);
// Empty when up to date. False when the manifest lacks a package.
bool make_plan(const Manifest& m, const Ver& installed, std::vector<Package>& steps, std::string& err);

bool mediafire_page(const std::string& url);
std::string mediafire_extract(const std::string& html);

// Limits what a package can write or remove on the SD.
bool path_allowed(const std::string& rel);
// The folder of the zip that stands for the root of the SD card ("" or ending in /), found from the app inside it.
std::string package_root(const std::vector<std::string>& names);

// Returns the status, -1 on a transport error. The sink returns false to stop.
using Sink = std::function<bool(const uint8_t* p, size_t n)>;
int http_fetch(const std::string& url, uint64_t offset, const Sink& sink, std::string& err, bool* resumed = nullptr,
               int64_t* length = nullptr, const std::atomic<bool>* cancel = nullptr, uint64_t limit = 0);

}  // namespace upd

struct UpdateStatus {
  enum State { Idle, Checking, UpToDate, Available, Working, Done, Failed };
  State state = Idle;
  std::string installed, latest, notes;
  int step = 0, steps = 0;
  std::string step_version;
  bool step_full = false;
  enum Phase { Download, Verify, Apply };
  Phase phase = Download;
  uint64_t done = 0, total = 0;
  std::string error_key, error_detail;   // i18n key and the technical reason
  bool restart_needed = false;
  uint64_t bytes = 0;
  int gen = 0;
};

// The folder that stands for the root of the SD card: the one above the app's NRO that holds steamgrator/wine/.
std::string update_sd_root(const char* self);
// log may be null and is called from the update's thread.
void update_init(const std::string& root, void (*log)(const char* line));
UpdateStatus update_status();
void update_check();
void update_apply();
bool update_running();
void update_shutdown();   // it resumes next time
std::string update_installed_version();
// Call before romfsInit or after romfsExit.
bool update_swap_nro(const std::string& root, const char* self, std::string& msg);
