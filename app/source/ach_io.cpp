#include "ach_io.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>
#include <sys/stat.h>
#include "achievements.h"
#include "cdn_http.h"
#include "cm.h"
#include "i18n.h"
#include "offline.h"
#include "steam.h"
#include "userstats.h"

namespace {
constexpr long kMaxStatsFile = 8 << 20;
constexpr size_t kMaxIconFile = 4u << 20;
constexpr int kMaxIconSource = 512;
constexpr size_t kIconsReady = 16;
#define SG_ACH_ICON_DIR SG_OFFLINE_DIR "/achievements"

// Unlocks made offline are already the user's, Steam gets them on the next online run.
std::string stats_file(uint64_t steamid, uint32_t appid) {
  return std::string(SG_OFFLINE_DIR "/stats/") + std::to_string((unsigned long long)(steamid & 0xffffffffull)) + "_" +
         std::to_string(appid) + ".txt";
}

bool load_cache(uint64_t steamid, uint32_t appid, UserStats& u, std::map<uint32_t, uint32_t>& pending) {
  struct stat st;
  if (!steamid || stat(stats_file(steamid, appid).c_str(), &st) != 0 || st.st_size <= 0 || st.st_size > kMaxStatsFile) return false;
  return userstats_cache_load(steamid, appid, u, pending);
}

void post(Shared& sh, AchList&& l) {
  std::lock_guard<std::mutex> g(sh.mu);
  sh.ach_ready = static_cast<AchList&&>(l);
  sh.gen++;
}

bool from_cache(uint64_t steamid, uint32_t appid, AchList& l) {
  UserStats cached;
  std::map<uint32_t, uint32_t> pending;
  if (!load_cache(steamid, appid, cached, pending)) return false;
  const UserStats before = cached;
  userstats_merge_pending(cached, before, pending);
  ach_build(cached, l);
  l.state = AchState::Ok;
  l.cached = true;
  return true;
}

// Leave files with unsent changes alone, and files in a language forced for the game: its notifications use them.
void save_cache(Shared& sh, uint64_t steamid, const UserStats& u, bool had, bool has_pending, const std::string& lang) {
  if (has_pending) return;
  const std::string forced = i18n_game_forced(u.appid);
  if (had && !forced.empty() && forced != lang) return;
  if (userstats_cache_save(steamid, u, {})) return;
  // FAT/exFAT rename doesn't replace.
  const std::string p = stats_file(steamid, u.appid), old = p + ".old";
  struct stat st;
  if (u.defs.empty() || stat(p.c_str(), &st) != 0) return;
  std::remove(old.c_str());
  if (std::rename(p.c_str(), old.c_str()) != 0) return;
  if (userstats_cache_save(steamid, u, {})) std::remove(old.c_str());
  else if (std::rename(old.c_str(), p.c_str()) != 0) sg_log(sh, "achievements %u: cache stayed at %s", u.appid, old.c_str());
}

AchIconState load_icon(Shared& sh, KeepAlive& assets, KeepAlive& cdn, bool online, uint32_t appid, const std::string& icon, Pixels& out) {
  if (!ach_icon_ok(icon)) return AchIconState::Missing;
  const std::string dir = std::string(SG_ACH_ICON_DIR "/") + std::to_string(appid), path = dir + "/" + icon.substr(0, 40) + ".sgi";
  uint8_t* data = nullptr;
  size_t size = 0;
  if (read_file_bounded(path.c_str(), kSgiMax, &data, &size)) {
    const bool ok = ach_sgi_parse(data, size, kAchIcon, out);
    std::free(data);
    if (ok) return AchIconState::Ok;
  }
  if (!online) return AchIconState::Missing;
  std::vector<uint8_t> body;
  std::string err;
  const std::string file = std::to_string(appid) + "/" + icon;
  // Games from about 2025 on only have the first address.
  int status = assets.get("/community_assets/images/apps/" + file, body, err, kMaxIconFile, 15000);
  if ((status == 404 || status == 403) && !sh.quit) {
    body.clear();
    status = cdn.get("/steamcommunity/public/images/apps/" + file, body, err, kMaxIconFile, 15000);
  }
  if (sh.quit) return AchIconState::Failed;
  if (status != 200) {
    static std::atomic<int> logged{0};
    if (logged++ < 10)
      sg_log(sh, "achievements %u: icon %s: %s", appid, icon.c_str(), status < 0 ? err.c_str() : ("HTTP " + std::to_string(status)).c_str());
    return status == 404 || status == 403 ? AchIconState::Missing : AchIconState::Failed;
  }
  // The name is no longer the content's SHA-1 in games from about 2025 on. TLS vouches for the picture.
  Pixels full;
  std::string sgi;
  if (image_decode(body.data(), body.size(), kMaxIconSource, full)) sgi = ach_sgi_make(full);
  if (sgi.empty() || !ach_sgi_parse(reinterpret_cast<const uint8_t*>(sgi.data()), sgi.size(), kAchIcon, out)) {
    sg_log(sh, "achievements %u: icon %s: not a usable image", appid, icon.c_str());
    return AchIconState::Missing;
  }
  mkdir(SG_OFFLINE_DIR, 0777);
  mkdir(SG_ACH_ICON_DIR, 0777);
  mkdir(dir.c_str(), 0777);
  const std::string tmp = path + ".tmp";
  if (FILE* f = std::fopen(tmp.c_str(), "wb")) {
    bool ok = std::fwrite(sgi.data(), 1, sgi.size(), f) == sgi.size();
    ok = std::fclose(f) == 0 && ok;
    if (ok) std::remove(path.c_str());   // FAT/exFAT rename doesn't replace
    if (!ok || std::rename(tmp.c_str(), path.c_str()) != 0) std::remove(tmp.c_str());
  }
  return AchIconState::Ok;
}
}  // namespace

void ach_worker_step(Shared& sh, sc_session& s) {
  AchList l;
  {
    std::lock_guard<std::mutex> g(sh.mu);
    l.appid = sh.ach_want;
    sh.ach_want = 0;
  }
  if (!l.appid) return;
  l.steamid = s.steamid;
  const std::string lang = i18n_active().steam;
  UserStats u;
  if (userstats_get(s, l.appid, u, 0, lang)) {
    UserStats cached;
    std::map<uint32_t, uint32_t> pending;
    const bool had = load_cache(l.steamid, l.appid, cached, pending);
    save_cache(sh, l.steamid, u, had, !pending.empty(), lang);   // before the merge, the cache must only have what Steam sent
    if (had) userstats_merge_pending(u, cached, pending);
    ach_build(u, l);
    l.state = AchState::Ok;
    sg_log(sh, "achievements %u: %d of %zu (%zu offline changes not sent yet)", l.appid, l.unlocked, l.items.size(), pending.size());
  } else {
    const std::string err = s.err;
    l.state = err.compare(0, 20, "stats request failed") == 0 ? AchState::Refused : AchState::Failed;
    const bool saved = from_cache(l.steamid, l.appid, l);
    sg_log(sh, "achievements %u: %s; %s", l.appid, err.c_str(), saved ? "keeping the saved ones" : "nothing saved");
  }
  post(sh, static_cast<AchList&&>(l));
}

bool ach_cover_step(Shared& sh, KeepAlive& assets, KeepAlive& cdn, bool first) {
  AchList l;
  AchIcon r;
  bool online = false;
  {
    std::lock_guard<std::mutex> g(sh.mu);
    const bool offline = sh.offline || sh.offline_chosen;
    if (sh.ach_want && (offline || sh.phase == Phase::Installing)) {
      l.appid = sh.ach_want;
      l.steamid = sh.steamid;
      sh.ach_want = 0;
    } else if (sh.ach_icons_ready.size() < kIconsReady && (first || offline || sh.phase != Phase::Installing)) {
      for (size_t i = 0; i < sh.ach_icon_want.size(); i++) {
        const std::string& w = sh.ach_icon_want[i];
        bool taken = std::find(sh.ach_icon_busy.begin(), sh.ach_icon_busy.end(), w) != sh.ach_icon_busy.end();
        for (const AchIcon& a : sh.ach_icons_ready) taken |= a.icon == w && a.appid == sh.ach_icon_appid;
        if (taken) continue;
        r.icon = w;
        r.appid = sh.ach_icon_appid;
        sh.ach_icon_want.erase(sh.ach_icon_want.begin() + long(i));
        sh.ach_icon_busy.push_back(r.icon);
        break;
      }
    }
    online = !offline;
  }
  if (l.appid) {
    if (!from_cache(l.steamid, l.appid, l)) l.state = AchState::NoCache;
    sg_log(sh, "achievements %u: not asking Steam now, %s", l.appid, l.state == AchState::Ok ? "using the saved ones" : "nothing saved");
    post(sh, static_cast<AchList&&>(l));
    return true;
  }
  if (r.icon.empty()) return false;
  r.state = load_icon(sh, assets, cdn, online, r.appid, r.icon, r.px);
  std::lock_guard<std::mutex> g(sh.mu);
  sh.ach_icon_busy.erase(std::remove(sh.ach_icon_busy.begin(), sh.ach_icon_busy.end(), r.icon), sh.ach_icon_busy.end());
  sh.ach_icons_ready.push_back(static_cast<AchIcon&&>(r));
  sh.gen++;
  return true;
}
