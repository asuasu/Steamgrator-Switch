// The UI thread only reads this and posts requests, it never touches the network or the SD.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include "achievements.h"
#include "image.h"
#include "modules.h"
#include "pc.h"
#include "store.h"

enum class Phase { FindingPc, Connecting, LoggingOn, Qr, FetchingLibrary, Library, Installing, Error };

struct AppEntry {
  uint32_t appid = 0;
  std::string name, type;
  bool installed = false;
  bool remote = false;
  uint64_t size = 0;   // on the SD card, 0 when not there
};

// Failed may be retried, Missing is final.
enum class CoverState { Ok, Missing, Failed };
struct CoverResult {
  uint32_t appid = 0;
  CoverState state = CoverState::Failed;
  Pixels grid, big;
};

// Times are 0 when unknown.
struct SaveConflict {
  uint32_t appid = 0;
  uint64_t local_time = 0, cloud_time = 0, local_size = 0, cloud_size = 0;
  bool foreign = false;   // another account played last
};
struct SaveAnswer {
  uint32_t appid = 0;
  bool keep_cloud = false;
};

struct Shared {
  std::mutex mu;   // guards everything below that isn't atomic
  Phase phase = Phase::Connecting;
  int gen = 0;
  std::string qr_url;
  std::string account;
  std::atomic<bool> hold_login{false};
  std::atomic<bool> pc_typing{false};
  std::string pc_ip_typed;
  std::atomic<bool> skip_pc{false};
  bool offline = false;
  bool low_host = false;   // set before the UI's first frame
  std::vector<AppEntry> apps;
  int apps_gen = 0;
  std::string message;         // already in the app's language
  bool message_error = false;  // set with every message
  std::vector<std::string> log_tail;
  uint32_t install_appid = 0;
  std::string install_name;
  std::atomic<uint64_t> done{0}, total{0};
  std::atomic<bool> preparing{false};   // the install is still checking the SD
  std::atomic<uint32_t> prep_done{0}, prep_total{0};   // files
  std::atomic<uint64_t> sd_free{0}, sd_total{0};   // 0 = not known yet

  // The UI replaces cover_want, most wanted first, and drains covers_ready.
  std::vector<uint32_t> cover_want, cover_busy;
  std::vector<CoverResult> covers_ready;
  // The UI sets hero_want and clears hero_taken, a cover thread fills hero_ready*.
  uint32_t hero_want = 0, hero_taken = 0, hero_ready_appid = 0;
  CoverState hero_ready_state = CoverState::Failed;
  Pixels hero_ready;

  // The store thread does store_first before the rest of the library.
  uint32_t store_first = 0;
  std::vector<StoreInfo> store_ready;
  std::vector<UserCollection> collections;
  int collections_gen = 0;

  // The worker or, when it's busy or offline, a cover thread answers ach_want. The UI takes ach_ready.
  uint32_t ach_want = 0, ach_icon_appid = 0;
  AchList ach_ready;
  std::vector<std::string> ach_icon_want, ach_icon_busy;
  std::vector<AchIcon> ach_icons_ready;

  // The UI thread sets kSaveWaiting before a game starts and waits for kSaveGo or kSaveConflict.
  enum SaveCheck { kSaveIdle, kSaveWaiting, kSaveGo, kSaveConflict };
  std::vector<SaveConflict> save_conflicts;
  std::vector<SaveAnswer> save_answers;
  uint32_t save_check = 0;
  int save_check_state = kSaveIdle;
  uint32_t save_leaving = 0;   // the game that just ended, while its saves sync
  std::atomic<bool> save_leaving_stop{false};

  // The worker clears requests once taken.
  // A queue from a previous launch comes back as interrupted, so nothing downloads without asking.
  std::vector<uint32_t> queue, interrupted;
  int queue_gen = 0;
  uint32_t req_uninstall = 0;
  std::atomic<uint32_t> deleting{0};
  bool req_new_qr = false, req_retry = false;
  bool req_offline = false;
  std::atomic<bool> cancel{false};
  std::atomic<bool> quit{false};

  // pc.ip is empty while there is no PC. The UI sets kPcWaiting and waits for kPcReady or kPcFailed.
  enum PcPlay { kPcIdle, kPcWaiting, kPcReady, kPcFailed };
  PcInfo pc;
  std::map<uint32_t, PcGame> pc_games;
  int pc_gen = 0;
  std::vector<uint32_t> pc_copy;
  uint32_t pc_play = 0;
  int pc_play_state = kPcIdle;
  std::string pc_play_exe;   // "" for Steam's

  // pc_thread answers exe_want in exe_for.
  uint32_t exe_want = 0, exe_for = 0;
  std::vector<std::string> exes;
  std::string exe_default;
  bool exe_failed = false;
  int exe_gen = 0;

  // The UI sets scan_want, scan_exe and scan_mods, pc_thread answers in scan_found and clears scan_want.
  uint32_t scan_want = 0;
  std::string scan_exe;   // the one that opens, "" for Steam's
  std::vector<Module> scan_mods;
  std::vector<std::string> scan_found;
  bool scan_failed = false;
  std::atomic<bool> scan_stop{false};

  uint64_t steamid = 0;
  std::string persona;
  std::vector<std::string> saved_accounts;
  Pixels avatar_small, avatar_big;
  int avatar_gen = 0;

  // Set leave together with req_session. session_gen changes when the new session starts.
  enum SessionReq { kSessNone, kSessSwitch, kSessAdd, kSessLogout, kSessMode };
  int req_session = kSessNone;
  std::string req_account;
  std::atomic<bool> leave{false};
  int session_gen = 0;
  std::atomic<bool> offline_chosen{false};
  std::atomic<bool> shared_logon{false};   // the session plugin holds the logon: a game needs none of its own

  void set_phase(Phase p) { std::lock_guard<std::mutex> l(mu); phase = p; gen++; }
};

#define SG_DIR "sdmc:/steamgrator"
#define SG_TOKEN_FILE SG_DIR "/steamgrator.token"   // same format as the CLI
#define SG_LIBRARY_DIR SG_DIR "/library"
#define SG_COVER_DIR SG_DIR "/cache/covers"
#define SG_OFFLINE_DIR SG_DIR "/offline"
#define SG_WINE_STEAM_DIR SG_DIR "/wine/steam"
#define SG_WINE_EXITED SG_DIR "/wine/exited.txt"   // appid of a game that ended by itself, written by wine.nro
#define SG_STORE_FILE SG_DIR "/cache/store.txt"
#define SG_DOWNLOADS_FILE SG_DIR "/downloads.txt"   // the queue first, then the interrupted ones
#define SG_ACCOUNTS_DIR SG_DIR "/accounts"
#define SG_AVATAR_DIR SG_DIR "/cache/avatars"

void sg_log(Shared& sh, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void steam_worker(Shared* sh);
bool sg_offline_mode();
bool sg_set_offline_mode(bool on);
bool sg_cloud_sync();
bool sg_set_cloud_sync(bool on);
