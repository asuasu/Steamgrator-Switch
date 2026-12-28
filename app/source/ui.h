// UI thread only. Shared is read under its mutex.
#pragma once
#include <cstdint>
#include <string>
#include "steam.h"

class UiRenderer;

enum : uint32_t {
  kBtnA = 1u << 0, kBtnB = 1u << 1, kBtnX = 1u << 2, kBtnY = 1u << 3,
  kBtnUp = 1u << 4, kBtnDown = 1u << 5, kBtnLeft = 1u << 6, kBtnRight = 1u << 7,
  kBtnL = 1u << 8, kBtnR = 1u << 9, kBtnPlus = 1u << 10, kBtnMinus = 1u << 11,
  kBtnZR = 1u << 12,
  kBtnZL = 1u << 13,
};

// The renderer must outlive ui_shutdown. After that ui_init can run again with another one.
bool ui_init(int width, int height, UiRenderer* renderer, void (*log)(const char* line));

void ui_input(Shared& sh, uint32_t down, uint32_t repeat);

// True when the frame must be redrawn.
bool ui_update(Shared& sh);

void ui_render();

// For the preview's screenshots.
void ui_settle();

// 0 if none. Read once.
uint32_t ui_take_launch();

// 0 closes it.
void ui_set_starting(uint32_t appid);
void ui_set_starting_title(const char* text);
// False when the theme can't show it.
bool ui_ask_save(uint32_t appid);
// Read once.
bool ui_take_play_unsynced();
// Read once.
bool ui_take_play_pc();
// For wine.nro's copy of the popup.
std::string ui_export_splash(uint32_t appid, const char* path);

// Read once.
bool ui_take_restart();
// True when the caller should set Shared::hold_login, the UI clears it later.
bool ui_start_update();

std::string ui_launch_args(uint32_t appid);
// "" for the one Steam starts.
std::string ui_launch_exe(uint32_t appid);
// "" when it uses the global ones.
std::string ui_game_settings(uint32_t appid);
// The first time a game opens, looks in its executables for the signatures of the modules it has off. start once, then
// every frame: 1 = wait, 0 = go on, -1 = the popup asks and launches again.
int ui_recommend_modules(Shared& sh, uint32_t appid, bool start);
// Installs the modules the game lacks. start once, then every frame: 1 = wait, 0 = go on, -1 = don't launch,
// error is empty if the player cancelled.
int ui_prepare_modules(uint32_t appid, bool start, std::string& error);
void ui_cancel_modules();
// Lines for launch.env.
std::string ui_modules_env(uint32_t appid);
// appid 0 means every game.
bool ui_take_args(uint32_t& appid, std::string& current);
void ui_set_args(uint32_t appid, const std::string& text);

// Returns the buttons a tap pressed, for ui_input.
enum { kTouchBegin = 1, kTouchMove = 2, kTouchEnd = 3 };
uint32_t ui_touch(int kind, int x, int y);

bool ui_take_pc_ip();
bool ui_take_search(std::string& current);
void ui_set_search(const std::string& text);

// The first time takes seconds, but it can run on its own thread.
void ui_export_overlay();

void ui_shutdown();
