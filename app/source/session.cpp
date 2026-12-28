#include "session.h"
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <sys/stat.h>
#include <unistd.h>
#include <switch.h>
#include <kaihen.h>
#include "settings.h"
#include "steam.h"
#include "steamgrator-session_nso.h"

#define SG_PLUGIN "steamgrator-session"
#define SG_PLUGIN_DIR "sdmc:/kaihen/plugins"
#define SG_PLUGIN_FILE SG_PLUGIN_DIR "/" SG_PLUGIN ".nso"
// Newer kaiHENs move the file there when they start.
#define SG_PLUGIN_FOLDER SG_PLUGIN_DIR "/" SG_PLUGIN
#define SG_PLUGIN_MOVED SG_PLUGIN_FOLDER "/" SG_PLUGIN ".nso"

namespace {
const u8* const kNso = steamgrator_session_nso;
const size_t kNsoSize = steamgrator_session_nso_size;
std::atomic<SessionPlugin> g_state{SessionPlugin::Unavailable};

bool exists(const char* path) {
  struct stat st;
  return stat(path, &st) == 0;
}

bool up_to_date() {
  FILE* f = std::fopen(exists(SG_PLUGIN_FILE) ? SG_PLUGIN_FILE : SG_PLUGIN_MOVED, "rb");
  if (!f) return false;
  std::unique_ptr<u8[]> b(new (std::nothrow) u8[kNsoSize + 1]);
  const bool same = b && std::fread(b.get(), 1, kNsoSize + 1, f) == kNsoSize && !std::memcmp(b.get(), kNso, kNsoSize);
  std::fclose(f);
  return same;
}

bool installed() { return exists(SG_PLUGIN_FILE) || exists(SG_PLUGIN_MOVED); }

bool remove_plugin() {
  std::remove(SG_PLUGIN_FILE);
  std::remove(SG_PLUGIN_MOVED);
  if (installed()) return false;
  std::remove(SG_PLUGIN_FOLDER "/" SG_PLUGIN ".nsp");   // kaiHEN's package of it
  rmdir(SG_PLUGIN_FOLDER);                              // stays if the player keeps something there
  return true;
}

bool running();

bool write_plugin() {
  if (up_to_date()) return true;
  mkdir(SG_PLUGIN_DIR, 0777);
  const char* tmp = SG_PLUGIN_FILE ".new";   // kaiHEN only loads *.nso
  FILE* f = std::fopen(tmp, "wb");
  bool ok = f && std::fwrite(kNso, 1, kNsoSize, f) == kNsoSize;
  if (f) ok = std::fclose(f) == 0 && ok;
  if (ok) std::remove(SG_PLUGIN_FILE);   // FAT/exFAT rename doesn't replace
  ok = ok && std::rename(tmp, SG_PLUGIN_FILE) == 0;
  if (!ok) std::remove(tmp);
  return ok;
}
}

SessionPlugin session_plugin_state() { return g_state; }

std::string session_plugin_init() {
  if (!exists("sdmc:/kaihen")) return "session plugin: no kaiHEN folder on the SD";
  const std::string answer = setting("session_plugin");
  if (answer != "0" && answer != "1") {
    g_state = SessionPlugin::Ask;
    return "session plugin: not chosen yet";
  }
  // The file may have been edited, so the SD follows it.
  if (answer == "0") {
    g_state = SessionPlugin::Off;
    return !installed() ? "session plugin: off" : remove_plugin() ? "session plugin: removed" : "session plugin: could not remove it";
  }
  g_state = SessionPlugin::On;
  const bool same = up_to_date();
  if (same && running()) return "";
  if (same || write_plugin()) {   // before the network thread, so that it finds the new one
    PluginStart r = session_plugin_launch() ? PluginStart::Working : PluginStart::NeedsRestart;
    while (r == PluginStart::Working) {
      svcSleepThread(50000000);
      r = session_plugin_launch_poll();
    }
    return std::string("session plugin: ") + (same ? "was not running, now " : "updated, ") + (r == PluginStart::Running ? "running" : "it did not start") + " (" +
           session_plugin_detail() + ")";
  }
  if (!installed()) g_state = SessionPlugin::Off;
  return "session plugin: could not write " SG_PLUGIN_FILE;
}

bool session_plugin_set(bool on) {
  const bool ok = on ? write_plugin() : remove_plugin();
  g_state = ok == on ? SessionPlugin::On : SessionPlugin::Off;
  return ok && set_setting("session_plugin", on ? "1" : "0");
}

namespace {
bool open_hen(Service* hen) {
  Service ro;
  return R_SUCCEEDED(kaihenGetRoSession(&ro)) && R_SUCCEEDED(kaihenOpenHomebrewSession(&ro, hen));
}

Result open_plugin(Service* hen, Service* plugin) {
  const HenPluginName name = {SG_PLUGIN};
  return henOpenPlugin(hen, &name, plugin);
}

bool running() {
  Service hen, plugin;
  if (!open_hen(&hen)) return false;
  const bool ok = R_SUCCEEDED(open_plugin(&hen, &plugin));
  serviceClose(&hen);
  if (ok) serviceClose(&plugin);
  return ok;
}

// From kaihen/protocol.h; the devkit's copy is older.
enum { kCmdPluginAction = 100, kCmdPluginActionStatus = 101 };
constexpr u32 kActionRestart = 3, kPhaseFinished = 3;   // restart also starts one that is not running
struct ActionRequest {
  HenPluginName name;
  u32 action, reserved;
};
struct ActionStatus {
  u32 phase, stage;
  Result result;
  u32 outcome;
  u64 process_id;
};
constexpr u64 kStartWaitNs = 30000000000ull;
Service g_hen;
u64 g_start_t0 = 0;
std::mutex g_detail_mu;   // the UI and the network thread
std::string g_detail;

void detail(const char* fmt, ...) {
  char b[256];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  std::lock_guard<std::mutex> l(g_detail_mu);
  g_detail = b;
}
}

std::string session_plugin_detail() {
  std::lock_guard<std::mutex> l(g_detail_mu);
  return g_detail;
}

bool session_plugin_launch() {
  serviceClose(&g_hen);   // a start the player gave up on
  if (!open_hen(&g_hen)) {
    detail("no kaiHEN session");
    return false;
  }
  const ActionRequest in = {{SG_PLUGIN}, kActionRestart, 0};
  const Result rc = serviceDispatchIn(&g_hen, kCmdPluginAction, in);
  g_start_t0 = armGetSystemTick();
  if (R_SUCCEEDED(rc)) return true;
  detail("start request: 0x%x", rc);
  serviceClose(&g_hen);   // an older kaiHEN, or it is busy
  return false;
}

PluginStart session_plugin_launch_poll() {
  ActionStatus st = {};
  const Result rc = serviceDispatchOut(&g_hen, kCmdPluginActionStatus, st);
  detail("status 0x%x, phase %u, stage %u, result 0x%x, outcome %u, pid 0x%llx", rc, st.phase, st.stage, st.result, st.outcome,
         (unsigned long long)st.process_id);
  Service plugin;
  PluginStart r = PluginStart::Working;
  if (R_FAILED(rc) || st.phase == kPhaseFinished || armTicksToNs(armGetSystemTick() - g_start_t0) > kStartWaitNs) {
    r = PluginStart::NeedsRestart;
    if (R_SUCCEEDED(open_plugin(&g_hen, &plugin))) {
      serviceClose(&plugin);
      r = PluginStart::Running;
    }
  }
  if (r != PluginStart::Working) serviceClose(&g_hen);
  return r;
}

bool session_plugin_start(const char* proxy) {
  char in[48] = {};   // command 0 of plugin/main.cpp
  if (std::strlen(proxy) >= sizeof in) return false;
  std::strcpy(in, proxy);
  Service hen, plugin;
  if (!open_hen(&hen)) {
    detail("no kaiHEN session");
    return false;
  }
  Result rc = open_plugin(&hen, &plugin);
  serviceClose(&hen);
  if (R_FAILED(rc)) {
    detail("open: 0x%x", rc);
    return false;
  }
  rc = serviceDispatchIn(&plugin, 0, in);
  detail("command: 0x%x", rc);
  serviceClose(&plugin);
  return R_SUCCEEDED(rc);
}

std::string session_plugin_status() {
  struct { u32 step; Result rc; u32 heap_mb, ended; } st = {};
  Service hen, plugin;
  if (!open_hen(&hen)) return "no kaiHEN session";
  Result rc = open_plugin(&hen, &plugin);
  serviceClose(&hen);
  if (R_SUCCEEDED(rc)) {
    rc = serviceDispatchOut(&plugin, 1, st);
    serviceClose(&plugin);
  }
  char b[96];
  if (R_FAILED(rc)) std::snprintf(b, sizeof b, "no status: 0x%x", rc);
  else std::snprintf(b, sizeof b, "step %u, result 0x%x, heap %u MB%s", st.step, st.rc, st.heap_mb, st.ended ? ", ended" : "");
  return b;
}
