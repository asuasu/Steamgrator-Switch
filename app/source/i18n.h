// Tables on the SD override the ones in romfs, and a new <code>.txt there adds a language.
// A game can be forced to another one in wine/games/<appid>.lang.txt.
#pragma once
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

struct Language {
  const char* code;
  const char* native;
  const char* steam;
  const char* posix;
};

const std::vector<Language>& i18n_languages();

void i18n_init(void (*log)(const char* line));
// Call with no lock held, the app's log takes its own.
void i18n_flush_log();

// The pointer stays valid for the whole run.
const char* tr(const char* key);
// Fills {1}, {2}...
std::string trf(const char* key, std::initializer_list<std::string> args);
char i18n_decimal();

const Language& i18n_active();
const Language& i18n_system();
// -1 is automatic.
int i18n_choice();
std::vector<int> i18n_choices();
// False when it could not be saved, the choice still holds for this run.
bool i18n_set_choice(int choice);
int i18n_generation();

const Language* i18n_by_steam(const std::string& steam);

// "" when the game follows the app's language.
std::string i18n_game_forced(uint32_t appid);
std::string i18n_game_wine_locale(uint32_t appid);
// "" removes it.
bool i18n_set_game_forced(uint32_t appid, const std::string& steam);
std::string i18n_game_file(uint32_t appid);
// "" when unknown.
std::string i18n_game_supported(uint32_t appid);

// Falls back to a sibling language (latam/spanish, brazilian/portuguese), then English.
std::string i18n_resolve_game(const std::string& wanted, const std::string& supported, std::string* why = nullptr);
