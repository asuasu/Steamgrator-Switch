// Holds the Steam logon while the app and the games come and go.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <string>
#include <cxxabi.h>
#include <switch.h>
#include <kaihen/plugin.h>
#include "daemon.h"

#define SG_DIR "sdmc:/steamgrator"

extern "C" {
u32 __nx_applet_type = AppletType_None;
size_t __nx_heap_size = 0x200000;   // until the first session, see grow_heap
u32 __nx_fs_num_sessions = 2;
void __appInit(void) {}
void __appExit(void) {}
void __libnx_init_time(void);
extern char* fake_heap_end;

// std::thread gets the lowest priority and never ran while the app was open.
Result __real_threadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack, size_t size, int prio, int cpu);
Result __wrap_threadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack, size_t size, int prio, int cpu) {
  const Result rc = __real_threadCreate(t, entry, arg, stack, size, prio > 0x2C ? 0x2C : prio, cpu);
  if (R_FAILED(rc)) std::fprintf(stderr, "[plugin] threadCreate(0x%zx): 0x%x\n", size, rc);
  return rc;
}

// newlib gives up on a std::thread it can't pin to a core, and kaiHEN's plugin process has none.
Result __real_svcGetInfo(u64* out, u32 id, Handle handle, u64 sub);
Result __wrap_svcGetInfo(u64* out, u32 id, Handle handle, u64 sub) {
  const Result rc = __real_svcGetInfo(out, id, handle, sub);
  if (R_SUCCEEDED(rc) || id != InfoType_CoreMask) return rc;
  std::fprintf(stderr, "[plugin] core mask: 0x%x\n", rc);
  *out = 0;
  return 0;
}
Result __real_svcSetThreadCoreMask(Handle thread, s32 preferred, u32 mask);
Result __wrap_svcSetThreadCoreMask(Handle thread, s32 preferred, u32 mask) {
  const Result rc = __real_svcSetThreadCoreMask(thread, preferred, mask);
  if (R_FAILED(rc)) std::fprintf(stderr, "[plugin] set core mask %d, 0x%x: 0x%x\n", preferred, mask, rc);
  return 0;
}
}

namespace {
constexpr int kIdleS = 3600;

// A failure before the log file opens shows nowhere else.
enum Step : u32 { kIdle, kThread, kHeap, kFs, kSd, kClock, kToken, kSockets, kDaemon };
struct Status {
  u32 step;     // the one that runs, or the last one that failed
  Result rc;    // of the last failure
  u32 heap_mb;
  u32 ended;    // 1 = no session thread runs
};
std::atomic<u32> g_step{kIdle}, g_rc{0}, g_heap_mb{2}, g_ended{1};

bool failed(Result rc) {
  if (R_FAILED(rc)) g_rc = rc;
  return R_FAILED(rc);
}

char g_proxy[48];
// The devkit's libkaihen_plugin counts the padding too, up to 16 bytes, and refuses more than its limit.
static_assert(sizeof g_proxy + 16 <= KAIHEN_PLUGIN_MESSAGE_SIZE);

void session();
void session_thread(void*) {
  session();
  g_ended = 1;
}

// Input is the proxy, "host:port" or empty. The thread starts here because main() doesn't run while the app
// is open.
Result on_command(u32 id, const void* in, size_t size, void* out, size_t* out_size, void*) {
  *out_size = 0;
  if (id == 1) {
    const Status st = {g_step, g_rc, g_heap_mb, g_ended};
    std::memcpy(out, &st, *out_size = sizeof st);
    return 0;
  }
  if (id != 0 || size < sizeof g_proxy) return MAKERESULT(Module_Libnx, LibnxError_BadInput);
  if (!g_ended) return 0;
  static Thread th;
  static bool started = false;
  if (started) {
    threadWaitForExit(&th);
    threadClose(&th);
    started = false;
  }
  std::memcpy(g_proxy, in, sizeof g_proxy);
  g_proxy[sizeof g_proxy - 1] = 0;
  g_step = kThread;
  g_rc = g_ended = 0;
  Result rc = threadCreate(&th, session_thread, nullptr, nullptr, 0x40000, 0x2C, -2);
  if (R_SUCCEEDED(rc) && R_FAILED(rc = threadStart(&th))) threadClose(&th);
  started = !failed(rc);
  if (!started) g_ended = 1;
  return rc;
}

// Nobody can read a file that is open for writing, so open it for each line.
_ssize_t log_write(struct _reent*, void*, const char* p, size_t n) {
  if (FILE* f = std::fopen(SG_DIR "/session.log", "ab")) {
    std::fwrite(p, 1, n, f);
    std::fclose(f);
  }
  return _ssize_t(n);
}

// An uncaught exception leaves no report. Wait so the app can read the status.
[[noreturn]] void on_terminate() {
  g_rc = MAKERESULT(Module_Libnx, LibnxError_ShouldNotHappen);
  const std::type_info* t = abi::__cxa_current_exception_type();
  std::fprintf(stderr, "[plugin] terminated: %s\n", t ? t->name() : "no exception");
  svcSleepThread(10000000000);
  svcExitProcess();
  __builtin_unreachable();
}

// 2 MB while nobody uses Steam. sbrk reads fake_heap_end on each call.
bool grow_heap() {
  static bool grown = false;
  for (size_t mb : {16, 12, 8}) {
    void* addr = nullptr;
    if (grown || failed(svcSetHeapSize(&addr, mb << 20))) continue;
    g_heap_mb = mb;
    fake_heap_end = static_cast<char*>(addr) + (mb << 20);
    grown = true;
  }
  return grown;
}

bool init_once() {
  static bool done = false;
  if (done) return true;
  g_step = kHeap;
  if (!grow_heap()) return false;
  g_step = kFs;
  if (failed(fsInitialize())) return false;
  g_step = kSd;
  if (failed(fsdevMountSdmc())) { fsExit(); return false; }
  std::remove(SG_DIR "/session.log");
  setvbuf(stderr, nullptr, _IONBF, 0);
  stderr->_write = log_write;
  // The app and the games share the logon limit, and a wrong clock would erase it.
  g_step = kClock;
  if (!failed(timeInitialize())) __libnx_init_time();
  if (std::time(nullptr) < 1700000000) {
    std::fprintf(stderr, "[plugin] no clock\n");
    timeExit();
    fsdevUnmountAll();
    fsExit();
    return false;
  }
  setenv("STEAMGRATOR_OFFLINE_DIR", SG_DIR "/offline", 1);
  setenv("STEAMGRATOR_CA_BUNDLE", SG_DIR "/wine/steam/cacert.pem", 1);
  return done = true;
}

bool load_token(std::string& account, std::string& token) {
  char a[256] = {}, t[4096] = {};
  FILE* f = std::fopen(SG_DIR "/steamgrator.token", "rb");
  if (!f) return false;
  if (std::fgets(a, sizeof a, f)) std::fgets(t, sizeof t, f);
  std::fclose(f);
  a[std::strcspn(a, "\r\n")] = 0;
  t[std::strcspn(t, "\r\n")] = 0;
  account = a;
  token = t;
  return a[0] && t[0];
}

void session() {
  if (!init_once()) return;
  std::fprintf(stderr, "[plugin] session requested\n");
  g_step = kToken;
  std::string account, token;
  if (!load_token(account, token)) { std::fprintf(stderr, "[plugin] no saved sign-in\n"); return; }
  const std::string proxy = g_proxy;
  if (proxy.empty()) unsetenv("STEAMGRATOR_PROXY");
  else setenv("STEAMGRATOR_PROXY", proxy.c_str(), 1);

  SocketInitConfig cfg = *socketGetDefaultInitConfig();
  cfg.tcp_tx_buf_max_size = cfg.tcp_rx_buf_max_size = 0x20000;
  cfg.sb_efficiency = 2;
  cfg.num_bsd_sessions = 6;   // one for each thread waiting on a socket: Steam, the listener and the clients
  g_step = kSockets;
  Result rc = socketInitialize(&cfg);
  if (R_FAILED(rc)) {
    cfg.num_bsd_sessions = 4;
    rc = socketInitialize(&cfg);
  }
  if (failed(rc)) { std::fprintf(stderr, "[plugin] socketInitialize failed: 0x%x\n", rc); return; }
  g_step = kDaemon;
  g_rc = daemon_run(account, token, kIdleS, true);
  socketExit();
}
}  // namespace

int main() {
  Handle ready = INVALID_HANDLE, control = INVALID_HANDLE;
  Result rc = pluginRuntimeInitializeWithService(&ready, &control);
  if (R_FAILED(rc)) return int(rc);
  std::set_terminate(on_terminate);
  static PluginService service;
  rc = pluginServiceStart(&service, control, on_command, nullptr);
  if (R_SUCCEEDED(rc)) rc = svcSignalEvent(ready);
  while (R_SUCCEEDED(rc)) svcSleepThread(3600000000000);   // kaiHEN ends the process
  if (service.started) pluginServiceStop(&service);
  pluginRuntimeExit();
  return int(rc);
}
