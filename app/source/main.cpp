// The UI thread only draws and asks. Steam, network and SD work is in steam.cpp.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <switch.h>
#include "drm_files.h"
#include "modules.h"
#include "repo_ini.h"
#include "rml_cpu.h"
#include "rml_gles.h"
#include "i18n.h"
#include "session.h"
#include "settings.h"
#include "steam.h"
#include "steamcore.h"
#include "cm.h"
#include "ui.h"
#include "update.h"

namespace {
constexpr int kWidth = 1280, kHeight = 720;

std::atomic<bool> g_worker_done{false};
void worker_entry(void* arg) {
  steam_worker(static_cast<Shared*>(arg));
  g_worker_done = true;
}

std::atomic<bool> g_export_done{false};
void export_entry(void*) {
  ui_export_overlay();
  g_export_done = true;
}

Shared* g_sh;
void ui_log(const char* line) { sg_log(*g_sh, "%s", line); }

// Only one can use the window, so EGL goes before the framebuffer opens. After a driver crash the marker
// makes the next start use the CPU.
#define SG_GPU_MARKER SG_DIR "/gpu_init.txt"
struct Display {
  GlesRenderer gpu;
  CpuRenderer cpu;
  Framebuffer fb = {};
  bool fb_open = false;
  bool marker = false;
  UiRenderer* r = nullptr;
  bool on_gpu() const { return r == &gpu; }
};

void clear_marker(Display& d) {
  if (d.marker) std::remove(SG_GPU_MARKER);
  d.marker = false;
}

bool open_gpu(Shared& sh, Display& d) {
  struct stat st;
  if (stat(SG_GPU_MARKER, &st) == 0) {
    sg_log(sh, "gpu: off: the last GPU start did not finish (delete " SG_GPU_MARKER " to try again)");
    return false;
  }
  if (FILE* f = std::fopen(SG_GPU_MARKER, "wb")) {
    std::fputs("steamgrator: the GPU was starting. While this file is here the app uses the CPU; delete it to try the GPU.\n", f);
    std::fclose(f);
    d.marker = true;
  }
  if (d.gpu.init(kWidth, kHeight, ui_log)) {
    d.r = &d.gpu;
    return true;
  }
  clear_marker(d);   // clean failure, the next start can try the GPU again
  sg_log(sh, "gpu: did not start; using the CPU renderer");
  return false;
}

bool open_cpu(Shared& sh, Display& d) {
  // libounce only has linear mode on Switch 2.
  Result rc = framebufferCreate(&d.fb, nwindowGetDefault(), kWidth, kHeight, PIXEL_FORMAT_RGBA_8888, 2);
  d.fb_open = R_SUCCEEDED(rc);
  if (d.fb_open) rc = framebufferMakeLinear(&d.fb);
  if (R_FAILED(rc)) {
    sg_log(sh, "framebuffer failed: 0x%x", rc);
    if (d.fb_open) framebufferClose(&d.fb);
    d.fb_open = false;
    return false;
  }
  d.cpu.init(kWidth, kHeight);
  d.r = &d.cpu;
  sg_log(sh, "ui: CPU renderer on the framebuffer");
  return true;
}

// After ui_shutdown, RmlUi releases its textures through the renderer.
void close_display(Display& d) {
  if (d.on_gpu()) d.gpu.shutdown();
  if (d.fb_open) framebufferClose(&d.fb);
  d.fb_open = false;
  d.r = nullptr;
  clear_marker(d);
}

void setup_proxy(Shared& sh) {
  char proxy[128] = SG_PROXY;
  const char* from = "built in";
  if (FILE* f = std::fopen(SG_DIR "/proxy.txt", "r")) {
    from = "proxy.txt";
    if (!std::fgets(proxy, sizeof proxy, f)) proxy[0] = 0;
    std::fclose(f);
    proxy[std::strcspn(proxy, " \r\n")] = 0;
  }
  if (proxy[0]) setenv("STEAMGRATOR_PROXY", proxy, 1);
  if (proxy[0]) sg_log(sh, "proxy: %s (%s)", proxy, from);
  else sg_log(sh, "proxy: none configured; the console's internet settings and the search for the PC decide");
}

void setup_ca(Shared& sh, bool romfs) {
  struct stat st;
  if (stat(SG_DIR "/cacert.pem", &st) == 0) { sg_log(sh, "CAs: " SG_DIR "/cacert.pem"); return; }
  if (romfs && stat("romfs:/cacert.pem", &st) == 0) {
    setenv("STEAMGRATOR_CA_BUNDLE", "romfs:/cacert.pem", 1);
    sg_log(sh, "CAs: romfs:/cacert.pem (built into the NRO)");
  } else {
    sg_log(sh, "warning: no CA bundle (romfs %s); HTTPS will fail", romfs ? "has no cacert.pem" : "did not mount");
  }
}

void setup_sockets(Shared& sh) {
  // 32 connections need more than the default 3 sessions.
  SocketInitConfig cfg = *socketGetDefaultInitConfig();
  cfg.num_bsd_sessions = 8;
  Result rc = socketInitialize(&cfg);
  if (R_FAILED(rc)) {
    sg_log(sh, "socketInitialize(8 sessions) failed 0x%x; using the default", rc);
    rc = socketInitializeDefault();
  }
  if (R_FAILED(rc)) sg_log(sh, "socketInitializeDefault failed: 0x%x", rc);
}

uint32_t map_buttons(u64 b) {
  uint32_t r = 0;
  if (b & HidNpadButton_A) r |= kBtnA;
  if (b & HidNpadButton_B) r |= kBtnB;
  if (b & HidNpadButton_X) r |= kBtnX;
  if (b & HidNpadButton_Y) r |= kBtnY;
  if (b & HidNpadButton_AnyUp) r |= kBtnUp;
  if (b & HidNpadButton_AnyDown) r |= kBtnDown;
  if (b & HidNpadButton_AnyLeft) r |= kBtnLeft;
  if (b & HidNpadButton_AnyRight) r |= kBtnRight;
  if (b & HidNpadButton_L) r |= kBtnL;
  if (b & HidNpadButton_R) r |= kBtnR;
  if (b & HidNpadButton_Plus) r |= kBtnPlus;
  if (b & HidNpadButton_Minus) r |= kBtnMinus;
  if (b & HidNpadButton_ZR) r |= kBtnZR;
  if (b & HidNpadButton_ZL) r |= kBtnZL;
  return r;
}

// Own thread, slow frames were missing quick taps.
struct InputEvent { u64 down, rep; int touch, x, y; };
struct Input {
  std::mutex mu;
  std::vector<InputEvent> events;
  std::atomic<bool> stop{false};
  std::atomic<bool> plus{false};
};

constexpr u64 kRepeatable = HidNpadButton_AnyUp | HidNpadButton_AnyDown | HidNpadButton_AnyLeft | HidNpadButton_AnyRight |
                            HidNpadButton_L | HidNpadButton_R;

void input_entry(void* arg) {
  Input& in = *static_cast<Input*>(arg);
  PadState pad;
  padInitializeDefault(&pad);
  padUpdate(&pad);   // ignore buttons held since the launch
  u64 held_rep = 0, next_rep = 0;
  bool touching = false;
  int tx = 0, ty = 0;
  while (!in.stop) {
    padUpdate(&pad);
    const u64 now = armTicksToNs(armGetSystemTick()) / 1000000;
    const u64 down = padGetButtonsDown(&pad);
    const u64 rep_held = padGetButtons(&pad) & kRepeatable;
    u64 rep = down & kRepeatable;
    if (rep_held != held_rep) {
      held_rep = rep_held;
      next_rep = now + 400;
    } else if (rep_held && now >= next_rep) {
      rep |= rep_held;
      next_rep = now + 110;
    }
    if (down & HidNpadButton_Plus) in.plus = true;
    if (down || rep) {
      std::lock_guard<std::mutex> l(in.mu);
      if (in.events.size() < 64) in.events.push_back({down, rep, 0, 0, 0});
    }
    HidTouchScreenState ts = {};
    if (hidGetTouchScreenStates(&ts, 1)) {
      const bool on = ts.count > 0;
      const int x = on ? int(ts.touches[0].x) : tx, y = on ? int(ts.touches[0].y) : ty;
      const int kind = on && !touching ? kTouchBegin : on && (x != tx || y != ty) ? kTouchMove : !on && touching ? kTouchEnd : 0;
      touching = on;
      tx = x;
      ty = y;
      if (kind) {
        std::lock_guard<std::mutex> l(in.mu);
        if (kind == kTouchMove && !in.events.empty() && in.events.back().touch == kTouchMove) in.events.back() = {0, 0, kind, x, y};
        else if (in.events.size() < 64 || kind == kTouchEnd) in.events.push_back({0, 0, kind, x, y});
      }
    }
    svcSleepThread(4 * 1000 * 1000ULL);
  }
}

// Outside /switch/ so homebrew launchers only list this app. The old path still works.
#define SG_WINE_NRO SG_DIR "/wine/wine.nro"
#define SG_WINE_NRO_OLD "sdmc:/switch/wine.nro"
#define SG_WINE_RETURN SG_DIR "/wine/return.txt"

constexpr u64 kSaveWaitMs = 45000;

bool prepare_launch(Shared& sh, uint32_t appid, const char* self, std::string& args) {
  auto fail = [&](const std::string& m) {
    {
      std::lock_guard<std::mutex> l(sh.mu);
      sh.message = m;
      sh.message_error = true;
      sh.gen++;
    }
    sg_log(sh, "play %u: %s", appid, m.c_str());   // takes sh.mu
    return false;
  };
  struct stat st;
  if (!envHasNextLoad()) return fail(tr("launch.no_nextload"));
  if (update_status().state == UpdateStatus::Working) return fail(tr("launch.updating"));   // Wine's files may be half replaced
  const char* wine = stat(SG_WINE_NRO, &st) == 0 ? SG_WINE_NRO : SG_WINE_NRO_OLD;
  if (stat(wine, &st) != 0) return fail(trf("launch.no_wine", {SG_WINE_NRO}));
  if (drm_files_missing(SG_WINE_STEAM_DIR)) sg_log(sh, "play %u: the files for Steam's DRM are missing, some games will not start", appid);
  char steamapps[96], dir[512] = {}, exe[512] = {}, extra[1024] = {};
  std::snprintf(steamapps, sizeof steamapps, SG_LIBRARY_DIR "/%u", appid);
  sc_acf_get(steamapps, appid, "installdir", dir, sizeof dir);
  sc_acf_get(steamapps, appid, "sg_exe", exe, sizeof exe);
  sc_acf_get(steamapps, appid, "sg_args", extra, sizeof extra);
  if (!dir[0] || !exe[0]) return fail(tr("launch.no_exe"));
  for (char* c = exe; *c; c++)
    if (*c == '\\') *c = '/';
  const std::string game = std::string(steamapps).substr(5) + "/common/" + dir + "/";   // skip "sdmc:"
  std::string path = game + exe;
  char remote[8] = {};
  sc_acf_get(steamapps, appid, "sg_remote", remote, sizeof remote);
  PcInfo pc;
  if (remote[0] == '1') {   // checked on the PC by pc_prepare
    std::lock_guard<std::mutex> l(sh.mu);
    pc = sh.pc;
    if (!sh.pc_play_exe.empty()) path = game + sh.pc_play_exe;
  } else if (const std::string own = ui_launch_exe(appid); !own.empty()) {
    if (stat(("sdmc:" + game + own).c_str(), &st) == 0) path = game + own;
    else sg_log(sh, "play %u: %s is gone; opening Steam's executable", appid, own.c_str());
  }
  if (remote[0] == '1' && !(pc.ok() && pc.lib)) return fail(tr("pc.not_found"));
  if (!pc.ok() && stat(("sdmc:" + path).c_str(), &st) != 0) return fail(trf("launch.exe_not_found", {path}));
  if (path.find('"') != std::string::npos) return fail(trf("launch.quotes", {path}));

  mkdir(SG_DIR "/wine", 0777);
  {
    char account[256] = {}, token[4096] = {};
    if (FILE* f = std::fopen(SG_TOKEN_FILE, "rb")) {
      if (std::fgets(account, sizeof account, f)) std::fgets(token, sizeof token, f);
      std::fclose(f);
    }
    account[std::strcspn(account, "\r\n")] = 0;
    token[std::strcspn(token, "\r\n")] = 0;
    if (!account[0] || !token[0]) return fail(tr("launch.no_login"));
    unsigned long long steamid = sc_token_steamid(token);
    // Same rule as Steam: only accounts and games seen online here.
    bool offline = sg_offline_mode();
    {
      std::lock_guard<std::mutex> l(sh.mu);
      offline = offline || sh.offline;
    }
    // The game could not log on either. Offline it still has its licenses.
    if (const int wait = offline || sh.shared_logon ? 0 : logon_wait_s(); wait > 0 && sc_offline_owns(account, steamid, appid) > 0) {
      sg_log(sh, "sign-ins are paused for %d s: the game starts offline", wait);
      offline = true;
    }
    if (offline) {
      int r = sc_offline_owns(account, steamid, appid);
      if (r < 0) return fail(tr("launch.offline_never"));
      if (r == 0) return fail(tr("launch.offline_no_license"));
    }
    char persona[256] = {};
    if (sc_offline_persona(account, persona, sizeof persona) <= 0) std::snprintf(persona, sizeof persona, "%s", account);
    std::string win_apps = "Z:" + std::string(steamapps).substr(5), win_dir = win_apps + "/common/" + dir;
    for (std::string* w : {&win_apps, &win_dir})
      for (char& c : *w)
        if (c == '/') c = '\\';
    char user_file[160];
    std::snprintf(user_file, sizeof user_file, "%s/steamgrator_user_%u.txt", steamapps, appid);
    const std::string forced = i18n_game_forced(appid);
    const std::string wanted = forced.empty() ? std::string(i18n_active().steam) : forced;
    const std::string supported = i18n_game_supported(appid);
    std::string why;
    const std::string game_lang = i18n_resolve_game(wanted, supported, &why);
    std::string locale = i18n_game_wine_locale(appid);
    if (locale.empty()) {
      const Language* l = i18n_by_steam(game_lang);
      locale = std::string(l ? l->posix : "en_US") + ".UTF-8";
    }
    sg_log(sh, "play %u: language %s (asked %s%s; %s; game's languages: %s), Steam UI %s, Wine locale %s", appid,
           game_lang.c_str(), wanted.c_str(), forced.empty() ? ", the app's" : ", forced for the game", why.c_str(),
           supported.empty() ? "?" : supported.c_str(), i18n_active().steam, locale.c_str());
    FILE* u = std::fopen(user_file, "wb");
    if (!u) return fail(trf("launch.cannot_write", {user_file}));
    std::fprintf(u, "steamid=%llu\npersona=%s\nlanguage=%s\nuilanguage=%s\ninstalldir=%s\nsteamapps=%s\n",
                 steamid, persona, game_lang.c_str(), i18n_active().steam, win_dir.c_str(), win_apps.c_str());
    std::fclose(u);
    std::string win_user = "Z:" + std::string(user_file).substr(5);
    for (char& c : win_user)
      if (c == '/') c = '\\';
    FILE* e = std::fopen(SG_DIR "/wine/launch.env", "wb");
    if (!e) return fail(trf("launch.cannot_write", {SG_DIR "/wine/launch.env"}));
    // A GUI game's stderr never reaches wine.log.
    std::fprintf(e, "SteamAppId=%u\nSteamGameId=%u\nSTEAMGRATOR_USER=%s\nSTEAMGRATOR_ACCOUNT=%s\nSTEAMGRATOR_TOKEN=%s\n"
                    "STEAMGRATOR_LOG=Z:\\steamgrator\\steamclient.log\nSTEAMGRATOR_CA_BUNDLE=Z:\\steamgrator\\wine\\steam\\cacert.pem\n",   // crypt32 can't run here
                 appid, appid, win_user.c_str(), account, token);
    const char* proxy = std::getenv("STEAMGRATOR_PROXY");
    if (proxy && proxy[0]) std::fprintf(e, "STEAMGRATOR_PROXY=%s\n", proxy);
    std::fprintf(e, "STEAMGRATOR_OFFLINE_DIR=Z:\\steamgrator\\offline\nSTEAMGRATOR_DAEMON_INFO=Z:\\steamgrator\\daemon.txt\n");
    if (offline) std::fprintf(e, "STEAMGRATOR_OFFLINE=1\n");
    if (!sg_cloud_sync()) std::fprintf(e, "STEAMGRATOR_CLOUD=0\n");
    std::fprintf(e, "STEAMGRATOR_CLOUD_CONFLICT=skip\n");                     // this app asks the user, not the game
    // Some games read Windows' language instead of asking Steam.
    if (locale != "off") std::fprintf(e, "LANG=%s\nLC_ALL=%s\n", locale.c_str(), locale.c_str());
    const std::string own = ui_game_settings(appid);
    if (!own.empty()) std::fprintf(e, "SG_GAME_SETTINGS=%s\n", own.c_str());
    std::fputs(ui_modules_env(appid).c_str(), e);
    std::string name = ui_export_splash(appid, SG_DIR "/wine/splash.bin");
    for (char& c : name)
      if (c == '\n' || c == '\r') c = ' ';
    if (pc.ok())
      std::fprintf(e, "SG_REMOTE=%s:%d\nSG_REMOTE_APPID=%u\nSG_REMOTE_DIR=%s/common/%s\nSG_REMOTE_TITLE=%s\nSG_REMOTE_TEXT=%s\n",
                   pc.ip.c_str(), pc.lib, appid, steamapps + 5, dir, tr("pc.lost.title"), tr("pc.lost.text"));
    std::fprintf(e, "SG_SPLASH_TITLE=%s\nSG_SPLASH_NAME=%s\n", tr("launch.starting"), name.c_str());
    std::fclose(e);
  }
  std::remove(SG_WINE_EXITED);
  if (FILE* f = std::fopen(SG_WINE_RETURN, "wb")) {
    std::fprintf(f, "%s\n", self && *self ? self : "sdmc:/switch/steamgrator.nro");
    std::fclose(f);
  }
  args = std::string(wine) + " \"" + path + "\"";
  if (extra[0]) args += std::string(" ") + extra;
  const std::string user = ui_launch_args(appid);   // the user's go after Steam's
  if (!user.empty()) args += " " + user;
  sg_log(sh, "play %u: %s", appid, args.c_str());
  return true;
}

// Close the framebuffer first, it can't coexist with the console.
void fatal_screen(PadState& pad, const char* what) {
  consoleInit(nullptr);
  std::printf("\n  Steamgrator: %s\n\n  %s\n\n  %s\n", what, trf("fatal.details", {SG_DIR "/app.log"}).c_str(), tr("fatal.exit"));
  while (appletMainLoop()) {
    padUpdate(&pad);
    if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
    consoleUpdate(nullptr);
  }
  consoleExit(nullptr);
}
}  // namespace

int main(int argc, char** argv) {
  const char* self = argc > 0 ? argv[0] : nullptr;
  const std::string sd_root = update_sd_root(self);
  std::string launch_args;
  mkdir(SG_DIR, 0777);
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  hidInitializeTouchScreen();
  PadState pad;
  padInitializeDefault(&pad);
  padUpdate(&pad);   // ignore buttons held since the launch
  PadRepeater rep;
  padRepeaterInitialize(&rep, 20, 5);

  static Shared sh;   // outlives the worker thread
  g_sh = &sh;
  sg_log(sh, "steamgrator.nro %s (libsteamcore %s)", update_installed_version().c_str(), sc_version());
  {   // before romfs opens this file
    std::string msg;
    const bool swapped = update_swap_nro(sd_root, self, msg);
    if (!msg.empty()) sg_log(sh, "update: %s", msg.c_str());
    if (swapped && envHasNextLoad()) {
      envSetNextLoad(self && *self ? self : "sdmc:/switch/steamgrator.nro", self && *self ? self : "sdmc:/switch/steamgrator.nro");
      return 0;
    }
  }
  bool romfs = R_SUCCEEDED(romfsInit());
  if (!romfs) sg_log(sh, "warning: romfs did not mount (built-in theme and cacert.pem unavailable)");
  i18n_init(ui_log);   // before any text
  if (sd_root != "sdmc:") sg_log(sh, "update: files go to %s", sd_root.c_str());
  update_init(sd_root, ui_log);
  setup_proxy(sh);
  setup_ca(sh, romfs);
  mkdir(SG_OFFLINE_DIR, 0777);
  setenv("STEAMGRATOR_OFFLINE_DIR", SG_OFFLINE_DIR, 1);
  if (const std::string m = session_plugin_init(); !m.empty()) sg_log(sh, "%s", m.c_str());
  sg_log(sh, "offline mode: %s (%s)", sg_offline_mode() ? "on" : "off", SG_SETTINGS_FILE);

  static Display disp;   // too large for the stack
  if (!open_gpu(sh, disp) && !open_cpu(sh, disp)) {
    fatal_screen(pad, tr("fatal.no_display"));
    if (romfs) romfsExit();
    return 1;
  }
  if (!ui_init(kWidth, kHeight, disp.r, ui_log)) {
    close_display(disp);
    fatal_screen(pad, tr("fatal.no_ui"));
    if (romfs) romfsExit();
    return 1;
  }

  setup_sockets(sh);
  if (!sg_offline_mode()) sh.hold_login = ui_start_update();
  u64 sysres = 0;   // without it the games cannot get memory on demand
  if (R_SUCCEEDED(svcGetInfo(&sysres, InfoType_SystemResourceSizeTotal, CUR_PROCESS_HANDLE, 0)) && !sysres) {
    sh.low_host = true;
    sg_log(sh, "host title has no system resource: games get less memory; open the hbmenu over another game");
  }
  Result rc = 0;
  Thread worker;
  // Lower priority than the UI thread, equal ones starve each other.
  rc = threadCreate(&worker, worker_entry, &sh, nullptr, 0x100000, 0x3B, -2);
  if (R_SUCCEEDED(rc)) rc = threadStart(&worker);
  if (R_FAILED(rc)) {
    sg_log(sh, "network thread failed: 0x%x", rc);
    ui_shutdown();
    close_display(disp);
    fatal_screen(pad, tr("fatal.no_thread"));
    socketExit();
    if (romfs) romfsExit();
    return 1;
  }

  static Input input;   // outlives the input thread
  Thread input_thread;
  // Above the UI thread, to read the buttons while a frame renders.
  bool input_ok = R_SUCCEEDED(threadCreate(&input_thread, input_entry, &input, nullptr, 0x10000, 0x2B, -2)) &&
                  R_SUCCEEDED(threadStart(&input_thread));
  if (!input_ok) sg_log(sh, "input thread failed; reading the controller per frame");
  std::vector<InputEvent> events;
  bool restart = false;
  uint32_t starting = 0;
  int starting_frames = 0;
  bool scan_asked = false, modules_asked = false;
  u64 starting_t0 = 0, prepared_t = 0;
  Thread export_thread;
  bool export_ok = false;
  auto ms_since = [](u64 t) { return (unsigned long long)(armTicksToNs(armGetSystemTick() - t) / 1000000); };
  while (appletMainLoop()) {
    events.clear();
    if (input_ok) {
      std::lock_guard<std::mutex> l(input.mu);
      events.swap(input.events);
    } else {
      padUpdate(&pad);
      u64 down = padGetButtonsDown(&pad);
      padRepeaterUpdate(&rep, padGetButtons(&pad) & kRepeatable);
      if (down & HidNpadButton_Plus) input.plus = true;
      events.push_back({down, padRepeaterGetButtons(&rep), 0, 0, 0});
    }
    if (starting) input.plus = false;
    if (input.plus) break;
    bool leave = false;
    for (const InputEvent& e : events) {
      if (!e.touch) {
        if (starting && launch_args.empty() && (map_buttons(e.down) & kBtnB)) ui_cancel_modules();
        ui_input(sh, map_buttons(e.down), map_buttons(e.rep));
        continue;
      }
      const uint32_t b = ui_touch(e.touch, e.x, e.y);
      if (b & kBtnPlus) leave = true;
      else if (b) ui_input(sh, b, b);
    }
    if (leave) break;
    std::string query;
    if (ui_take_search(query)) {
      SwkbdConfig kbd;
      char out[256] = {};
      Result rc = swkbdCreate(&kbd, 0);
      if (R_SUCCEEDED(rc)) {
        swkbdConfigMakePresetDefault(&kbd);
        swkbdConfigSetHeaderText(&kbd, tr("kbd.search.header"));
        swkbdConfigSetGuideText(&kbd, tr("kbd.search.guide"));
        swkbdConfigSetInitialText(&kbd, query.c_str());
        swkbdConfigSetStringLenMax(&kbd, 64);
        rc = swkbdShow(&kbd, out, sizeof out);
        swkbdClose(&kbd);
      }
      if (R_SUCCEEDED(rc)) ui_set_search(out);
      else sg_log(sh, "keyboard: rc 0x%x (cancelled or unavailable)", rc);
    }
    if (ui_take_pc_ip()) {
      SwkbdConfig kbd;
      char out[64] = {}, last[64] = {};
      std::snprintf(last, sizeof last, "%s", setting("pc_ip").c_str());
      Result rc = swkbdCreate(&kbd, 0);
      if (R_SUCCEEDED(rc)) {
        swkbdConfigMakePresetDefault(&kbd);
        swkbdConfigSetType(&kbd, SwkbdType_NumPad);
        swkbdConfigSetLeftOptionalSymbolKey(&kbd, ".");
        swkbdConfigSetHeaderText(&kbd, tr("kbd.pc_ip.header"));
        swkbdConfigSetGuideText(&kbd, "192.168.0.10");
        swkbdConfigSetInitialText(&kbd, last);
        swkbdConfigSetStringLenMax(&kbd, 15);
        rc = swkbdShow(&kbd, out, sizeof out);
        swkbdClose(&kbd);
      }
      if (R_FAILED(rc)) sg_log(sh, "keyboard: rc 0x%x (cancelled or unavailable)", rc);
      std::lock_guard<std::mutex> l(sh.mu);
      if (R_SUCCEEDED(rc)) {
        sh.pc_ip_typed = pc_parse_ip(out);
        if (sh.pc_ip_typed.empty()) {
          sh.message = trf("pc.ip.bad", {out});
          sh.message_error = true;
          sh.gen++;
        } else if (sh.phase == Phase::Error) {
          sh.req_retry = true;
        }
      }
      sh.pc_typing = false;
    }
    uint32_t args_app = 0;
    if (ui_take_args(args_app, query)) {
      SwkbdConfig kbd;
      char out[256] = {};
      Result rc = swkbdCreate(&kbd, 0);
      if (R_SUCCEEDED(rc)) {
        swkbdConfigMakePresetDefault(&kbd);
        swkbdConfigSetHeaderText(&kbd, args_app ? tr("kbd.args.game") : tr("kbd.args.all"));
        swkbdConfigSetGuideText(&kbd, tr("kbd.args.guide"));
        swkbdConfigSetInitialText(&kbd, query.c_str());
        swkbdConfigSetStringLenMin(&kbd, 0);
        swkbdConfigSetStringLenMax(&kbd, 200);
        rc = swkbdShow(&kbd, out, sizeof out);
        swkbdClose(&kbd);
      }
      if (R_SUCCEEDED(rc)) ui_set_args(args_app, out);
      else sg_log(sh, "keyboard: rc 0x%x (cancelled or unavailable)", rc);
    }
    if (uint32_t play = ui_take_launch(); play && !starting) {
      ui_set_starting(starting = play);
      starting_frames = 0;
      scan_asked = modules_asked = false;
      starting_t0 = armGetSystemTick();
      // Skipped offline and while downloading, the next launch compares them.
      const bool skip = ui_take_play_unsynced();
      std::lock_guard<std::mutex> l(sh.mu);
      bool from_pc = ui_take_play_pc();
      for (const AppEntry& e : sh.apps) from_pc = from_pc || (e.appid == play && e.remote);
      sh.pc_play = play;
      sh.pc_play_exe = ui_launch_exe(play);
      sh.pc_play_state = from_pc ? Shared::kPcWaiting : Shared::kPcReady;
      const bool sync = !skip && sg_cloud_sync() && !sh.offline && sh.phase == Phase::Library;
      sh.save_check = play;
      sh.save_check_state = sync ? Shared::kSaveWaiting : Shared::kSaveGo;
      if (from_pc && sh.phase == Phase::Installing) {   // could take hours
        sh.message = tr("pc.busy");
        sh.message_error = true;
        sh.gen++;
        sh.pc_play_state = Shared::kPcFailed;
      }
      ui_set_starting_title(from_pc ? tr("pc.preparing") : sync ? tr("save.syncing") : tr("launch.starting"));
    }
    if (starting && launch_args.empty() && starting_frames >= 2) {
      std::lock_guard<std::mutex> l(sh.mu);
      if (sh.pc_play_state == Shared::kPcWaiting && ms_since(starting_t0) > kSaveWaitMs) {
        sh.message = tr("pc.not_found");
        sh.message_error = true;
        sh.gen++;
        sh.pc_play_state = Shared::kPcFailed;
      }
      if (sh.pc_play_state == Shared::kPcWaiting) {
        starting_frames = 1;
      } else if (sh.pc_play_state == Shared::kPcFailed) {
        sh.pc_play_state = Shared::kPcIdle;
        sh.save_check_state = Shared::kSaveIdle;
        ui_set_starting(starting = 0);
      } else if (sh.save_check_state == Shared::kSaveWaiting) {
        ui_set_starting_title(tr("save.syncing"));
      }
    }
    if (starting && launch_args.empty() && starting_frames >= 2) {
      std::unique_lock<std::mutex> l(sh.mu);
      if (sh.save_check_state == Shared::kSaveWaiting && ms_since(starting_t0) > kSaveWaitMs) {
        sh.save_check_state = Shared::kSaveGo;
        l.unlock();
        sg_log(sh, "saves %u: no answer in %llu s; starting the game anyway", starting, (unsigned long long)kSaveWaitMs / 1000);
        l.lock();
      }
      if (sh.save_check_state == Shared::kSaveWaiting) {
        starting_frames = 1;
      } else if (sh.save_check_state == Shared::kSaveConflict) {
        sh.save_check_state = Shared::kSaveGo;
        l.unlock();
        if (ui_ask_save(starting)) ui_set_starting(starting = 0);
      } else if (sh.save_check_state == Shared::kSaveGo) {
        sh.save_check_state = Shared::kSaveIdle;
        ui_set_starting_title(tr("launch.starting"));
      }
    }
    if (starting && launch_args.empty() && starting_frames >= 2 && !modules_asked) {
      const int found = ui_recommend_modules(sh, starting, !scan_asked);
      scan_asked = true;
      if (found > 0) starting_frames = 1;
      else if (found < 0) ui_set_starting(starting = 0);
    }
    if (starting && launch_args.empty() && starting_frames >= 2) {
      std::string error;
      const int modules = ui_prepare_modules(starting, !modules_asked, error);
      modules_asked = true;
      if (modules > 0) {
        starting_frames = 1;
      } else if (modules < 0) {
        if (!error.empty()) {
          std::lock_guard<std::mutex> l(sh.mu);
          sh.message = error;
          sh.message_error = true;
          sh.gen++;
        }
        ui_set_starting(starting = 0);
      }
    }
    if (starting && launch_args.empty() && starting_frames >= 2) {
      if (prepare_launch(sh, starting, self, launch_args)) {
        prepared_t = armGetSystemTick();
        // Lower priority than the UI thread.
        export_ok = R_SUCCEEDED(threadCreate(&export_thread, export_entry, nullptr, nullptr, 0x20000, 0x3B, -2));
        if (export_ok && R_FAILED(threadStart(&export_thread))) {
          threadClose(&export_thread);
          export_ok = false;
        }
        if (!export_ok) export_entry(nullptr);
        sh.quit = true;
        sh.cancel = true;
      } else {
        launch_args.clear();
        ui_set_starting(starting = 0);
      }
    }
    if (starting && !launch_args.empty() && g_export_done && g_worker_done) {
      sg_log(sh, "play %u: prepared in %llu ms, notifications and network in %llu ms", starting,
             ms_since(starting_t0) - ms_since(prepared_t), ms_since(prepared_t));
      break;
    }
    if (ui_take_restart()) {
      sg_log(sh, "update: restarting into the new NRO");
      restart = true;
      break;
    }
    const u64 t_upd = armGetSystemTick();
    if (ui_update(sh)) {
      starting_frames++;
      const u64 t0 = armGetSystemTick();
      if (disp.on_gpu()) {
        ui_render();   // paces the loop at the refresh rate
        if (disp.marker) {
          clear_marker(disp);
          sg_log(sh, "gpu: first UI frame on screen");
        }
      } else {
        u32 stride = 0;
        u32* px = static_cast<u32*>(framebufferBegin(&disp.fb, &stride));
        disp.cpu.set_target(px && stride >= kWidth * 4 ? px : nullptr, int(stride / 4));
        ui_render();
        framebufferEnd(&disp.fb);
      }
      if (disp.on_gpu() && disp.gpu.broken()) {
        sg_log(sh, "gpu: the window stopped presenting; switching to the CPU renderer");
        ui_shutdown();
        close_display(disp);
        if (!open_cpu(sh, disp) || !ui_init(kWidth, kHeight, disp.r, ui_log)) {
          sg_log(sh, "ui: the CPU renderer did not start either; leaving");
          break;
        }
      }
      static u64 frames = 0, sum_us = 0, max_us = 0, upd_us = 0, gap_sum = 0, gap_max = 0, gaps = 0, last_end = 0;
      const u64 end = armGetSystemTick();
      const u64 us = armTicksToNs(end - t0) / 1000, gap = last_end ? armTicksToNs(end - last_end) / 1000 : 0;
      last_end = end;
      sum_us += us;
      max_us = us > max_us ? us : max_us;
      upd_us += armTicksToNs(t0 - t_upd) / 1000;
      if (gap && gap < 100000) {
        gap_sum += gap;
        gap_max = gap > gap_max ? gap : gap_max;
        gaps++;
      }
      if (++frames % 100 == 0) {
        char gpu[160] = "";
        if (disp.on_gpu()) disp.gpu.take_stats(gpu, sizeof gpu);
        sg_log(sh, "ui: %llu frames, average %.1f ms, worst %.1f ms, ui_update %.1f ms; interval while moving %.1f ms "
                   "(worst %.1f, %llu); %s%s", (unsigned long long)frames, sum_us / 100 / 1000.0, max_us / 1000.0,
               upd_us / 100 / 1000.0, gaps ? gap_sum / gaps / 1000.0 : 0.0, gap_max / 1000.0, (unsigned long long)gaps,
               disp.on_gpu() ? "gpu: " : "cpu", gpu);
        sum_us = max_us = upd_us = gap_sum = gap_max = gaps = 0;
      }
    } else {
      svcSleepThread(16 * 1000 * 1000ULL);
    }
  }

  // A network call in progress can hold this until its timeout.
  sg_log(sh, "leaving");
  sh.quit = true;
  sh.cancel = true;
  if (input_ok) {
    input.stop = true;
    threadWaitForExit(&input_thread);
    threadClose(&input_thread);
  }
  if (export_ok) {   // before ui_shutdown, it reads the system fonts
    threadWaitForExit(&export_thread);
    threadClose(&export_thread);
  }
  threadWaitForExit(&worker);
  threadClose(&worker);
  update_shutdown();
  repo_inis_shutdown();
  ui_shutdown();
  close_display(disp);
  socketExit();
  if (romfs) romfsExit();
  // romfs no longer reads this NRO, so it can be replaced.
  std::string msg;
  update_swap_nro(sd_root, self, msg);
  if (!msg.empty()) sg_log(sh, "update: %s", msg.c_str());
  const char* me = self && *self ? self : "sdmc:/switch/steamgrator.nro";
  if (!launch_args.empty()) envSetNextLoad(SG_WINE_NRO, launch_args.c_str());
  else if (restart) envSetNextLoad(me, me);   // the new NRO runs next time
  return 0;
}
