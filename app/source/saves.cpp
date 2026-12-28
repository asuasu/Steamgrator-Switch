#include "saves.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "cm.h"
#include "i18n.h"
#include "kv.h"
#include "steamcore.h"

namespace {
#define SG_WINE_USER SG_DIR "/prefix/drive_c/users/steamuser"

// 0 when nobody played yet.
uint64_t last_player(uint32_t appid) {
  char p[160], line[256];
  std::snprintf(p, sizeof p, SG_LIBRARY_DIR "/%u/steamgrator_user_%u.txt", appid, appid);
  uint64_t id = 0;
  if (FILE* f = std::fopen(p, "rb")) {
    while (!id && std::fgets(line, sizeof line, f))
      if (!std::strncmp(line, "steamid=", 8)) id = std::strtoull(line + 8, nullptr, 10);
    std::fclose(f);
  }
  return id;
}
}  // namespace

std::string SaveSync::name_of(uint32_t appid) {
  std::lock_guard<std::mutex> l(sh.mu);
  for (const AppEntry& a : sh.apps)
    if (a.appid == appid) return a.name;
  return std::to_string(appid);
}

SaveSync::Result SaveSync::run(sc_session& s, uint64_t steamid, uint32_t appid, AutoCloudChoice choice,
                               const std::function<void()>& beat) {
  Kv info;
  if (!lib_app_info(s, appid, info)) {
    sg_log(sh, "saves %u: no data for the game: %s", appid, s.err.c_str());
    return Result::Failed;
  }
  AutoCloudGame g;
  g.appid = appid;
  autocloud_rules(info, steamid, g);
  if (g.quota <= 0) {
    sg_log(sh, "saves %u: the game does not use Steam Cloud", appid);
    return Result::Ok;
  }
  const std::string steamapps = SG_LIBRARY_DIR "/" + std::to_string(appid);
  g.base = steamapps + "/steamgrator/cloud/" + std::to_string(uint32_t(steamid)) + "/" + std::to_string(appid);
  char dir[512] = {};
  sc_acf_get(steamapps.c_str(), appid, "installdir", dir, sizeof dir);
  if (dir[0]) g.dirs.install = steamapps + "/common/" + dir;
  g.dirs.documents = SG_WINE_USER "/Documents";
  g.dirs.local = SG_WINE_USER "/AppData/Local";
  g.dirs.local_low = SG_WINE_USER "/AppData/LocalLow";
  g.dirs.roaming = SG_WINE_USER "/AppData/Roaming";
  g.dirs.saved_games = SG_WINE_USER "/Saved Games";
  g.dirs.program_data = SG_DIR "/prefix/drive_c/ProgramData";
  const uint64_t player = last_player(appid);
  g.foreign = player && player != steamid;

  auto stop = [&] {
    beat();
    return sh.quit || sh.leave || sh.save_leaving_stop;
  };
  AutoCloudResult r;
  std::string err;
  const bool ok = autocloud_sync(s, g, choice, r, err, stop, [&](const char* m) { sg_log(sh, "saves %u: %s", appid, m); });
  if (!ok) {
    sg_log(sh, "saves %u: %s", appid, err.c_str());
    return err == "stopped" ? Result::Stopped : Result::Failed;
  }
  if (r.conflict) {
    sg_log(sh, "saves %u: conflict in %d files%s; waiting for the choice", appid, r.differ, g.foreign ? " (another account played here)" : "");
    SaveConflict c;
    c.appid = appid;
    c.local_time = r.local_time;
    c.cloud_time = r.cloud_time;
    c.local_size = r.local_size;
    c.cloud_size = r.cloud_size;
    c.foreign = g.foreign;
    std::lock_guard<std::mutex> l(sh.mu);
    auto at = std::find_if(sh.save_conflicts.begin(), sh.save_conflicts.end(), [&](const SaveConflict& x) { return x.appid == appid; });
    if (at == sh.save_conflicts.end()) sh.save_conflicts.push_back(c);
    else *at = c;
    sh.gen++;
    return Result::Conflict;
  }
  sg_log(sh, "saves %u: compared (%zu rules): %d uploaded, %d downloaded, %d removed here%s", appid, g.rules.size(), r.uploaded,
         r.downloaded, r.removed_local, r.uploaded || r.downloaded || r.removed_local ? "" : "; both sides already equal");
  return Result::Ok;
}

void SaveSync::report(Result r, uint32_t appid) {
  if (r != Result::Ok && r != Result::Failed) return;
  const bool bad = r == Result::Failed;
  const std::string m = trf(bad ? "msg.saves_failed" : "msg.saves_synced", {name_of(appid)});
  std::lock_guard<std::mutex> l(sh.mu);
  sh.message = m;
  sh.message_error = bad;
  sh.gen++;
}

void SaveSync::after_game(sc_session& s, uint64_t steamid, const std::function<void()>& beat) {
  unsigned appid = 0;
  if (FILE* f = std::fopen(SG_WINE_EXITED, "rb")) {
    if (std::fscanf(f, "%u", &appid) != 1) appid = 0;
    std::fclose(f);
  }
  if (!appid || last_player(appid) != steamid) return;
  sg_log(sh, "saves %u: the game ended; syncing", appid);
  sh.save_leaving_stop = false;
  {
    std::lock_guard<std::mutex> l(sh.mu);
    sh.save_leaving = appid;
    sh.gen++;
  }
  const Result r = run(s, steamid, appid, kAutoCloudAsk, beat);
  const bool cancelled = sh.save_leaving_stop.exchange(false) && r != Result::Ok && r != Result::Conflict;
  // Otherwise the next time the app opens tries again.
  if (cancelled || r == Result::Ok || r == Result::Conflict) std::remove(SG_WINE_EXITED);
  if (!cancelled) report(r, appid);
  std::lock_guard<std::mutex> l(sh.mu);
  sh.save_leaving = 0;
  if (cancelled) {
    sh.message = tr("msg.saves_cancelled");
    sh.message_error = false;
  }
  sh.gen++;
}

void SaveSync::step(sc_session& s, uint64_t steamid, const std::function<void()>& beat) {
  if (!sg_cloud_sync()) {
    std::lock_guard<std::mutex> l(sh.mu);
    if (!sh.save_conflicts.empty()) sh.gen++;
    sh.save_conflicts.clear();
    sh.save_answers.clear();
    if (sh.save_check_state == Shared::kSaveWaiting) sh.save_check_state = Shared::kSaveGo;
    return;
  }
  if (!after_game_done) {
    after_game_done = true;
    after_game(s, steamid, beat);
  }
  uint32_t check = 0;
  SaveAnswer answer;
  {
    std::lock_guard<std::mutex> l(sh.mu);
    if (!sh.save_answers.empty()) {
      answer = sh.save_answers.front();
      sh.save_answers.erase(sh.save_answers.begin());
    } else if (sh.save_check_state == Shared::kSaveWaiting) {
      check = sh.save_check;
    }
  }
  if (answer.appid) {   // nothing is lost, the next check finds the same conflict
    report(run(s, steamid, answer.appid, answer.keep_cloud ? kAutoCloudCloud : kAutoCloudLocal, beat), answer.appid);
    return;
  }
  if (!check) return;
  const Result r = run(s, steamid, check, kAutoCloudAsk, beat);
  std::lock_guard<std::mutex> l(sh.mu);
  // A failed sync must not block the game, the next launch compares again.
  if (sh.save_check == check && sh.save_check_state == Shared::kSaveWaiting)
    sh.save_check_state = r == Result::Conflict ? Shared::kSaveConflict : Shared::kSaveGo;
}
