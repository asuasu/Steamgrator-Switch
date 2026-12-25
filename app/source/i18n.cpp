#include "i18n.h"
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <sys/stat.h>
#include "steam.h"
#ifdef __SWITCH__
#include <switch.h>
#endif

namespace {

const std::vector<Language> kLanguages = {
    {"pt-BR", "Português (Brasil)", "brazilian", "pt_BR"},
    {"en", "English", "english", "en_US"},
    {"es", "Español (España)", "spanish", "es_ES"},
    {"es-419", "Español (Latinoamérica)", "latam", "es_MX"},
    {"ja", "日本語", "japanese", "ja_JP"},
    {"fr", "Français", "french", "fr_FR"},
    {"de", "Deutsch", "german", "de_DE"},
    {"it", "Italiano", "italian", "it_IT"},
    {"pt-PT", "Português (Portugal)", "portuguese", "pt_PT"},
    {"nl", "Nederlands", "dutch", "nl_NL"},
    {"ru", "Русский", "russian", "ru_RU"},
    {"ko", "한국어", "koreana", "ko_KR"},
    {"zh-Hans", "简体中文", "schinese", "zh_CN"},
    {"zh-Hant", "繁體中文", "tchinese", "zh_TW"},
    {"pl", "Polski", "polish", "pl_PL"},
    {"cs", "Čeština", "czech", "cs_CZ"},
    {"da", "Dansk", "danish", "da_DK"},
    {"fi", "Suomi", "finnish", "fi_FI"},
    {"no", "Norsk", "norwegian", "nb_NO"},
    {"sv", "Svenska", "swedish", "sv_SE"},
    {"el", "Ελληνικά", "greek", "el_GR"},
    {"hu", "Magyar", "hungarian", "hu_HU"},
    {"ro", "Română", "romanian", "ro_RO"},
    {"bg", "Български", "bulgarian", "bg_BG"},
    {"uk", "Українська", "ukrainian", "uk_UA"},
    {"tr", "Türkçe", "turkish", "tr_TR"},
    {"th", "ไทย", "thai", "th_TH"},
    {"vi", "Tiếng Việt", "vietnamese", "vi_VN"},
    {"id", "Bahasa Indonesia", "indonesian", "id_ID"},
    {"ar", "العربية", "arabic", "ar_SA"},
};
constexpr int kEnglish = 1;

const char* const kChoiceFile = SG_DIR "/language.txt";

using Table = std::map<std::string, std::string>;
// Never freed, so pointers from tr() stay valid when another thread switches the language.
struct Chain { std::vector<const Table*> tables; char decimal = '.'; };

std::mutex g_mu;
std::map<std::string, Table*> g_tables;
std::atomic<const Chain*> g_chain{nullptr};
std::atomic<int> g_gen{0};
int g_choice = -1, g_system = kEnglish;
std::atomic<int> g_active{kEnglish};
void (*g_log)(const char*) = nullptr;
std::set<std::string> g_missing;
// Callers may hold the lock the app's log takes, so these can't log directly. Needs g_mu.
std::vector<std::string> g_pending;

void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void logf(const char* fmt, ...) {
  char line[512];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  if (g_pending.size() < 64) g_pending.push_back(line);
}

std::vector<std::string> lang_dirs() {   // later files win
#ifdef __SWITCH__
  return {"romfs:/lang/", SG_DIR "/lang/"};
#else
  const char* e = std::getenv("SG_LANG_DIR");
  std::string d = e && *e ? e : "app/romfs/lang";
  if (d.back() != '/') d += '/';
  return {d};
#endif
}

void unescape(std::string& v) {
  std::string o;
  o.reserve(v.size());
  for (size_t i = 0; i < v.size(); i++) {
    if (v[i] == '\\' && i + 1 < v.size()) {
      char c = v[++i];
      o += c == 'n' ? '\n' : c == 't' ? '\t' : c;
    } else {
      o += v[i];
    }
  }
  v.swap(o);
}

bool read_table(const std::string& path, Table& t) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  char buf[4096];
  int n = 0;
  while (std::fgets(buf, sizeof buf, f)) {
    std::string l(buf);
    while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
    if (l.size() >= 3 && (unsigned char)l[0] == 0xEF && (unsigned char)l[1] == 0xBB && (unsigned char)l[2] == 0xBF) l.erase(0, 3);
    size_t s = l.find_first_not_of(" \t");
    if (s == std::string::npos || l[s] == '#') continue;
    size_t eq = l.find('=');
    if (eq == std::string::npos) continue;
    std::string k = l.substr(s, eq - s), v = l.substr(eq + 1);
    while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
    if (!v.empty() && v[0] == ' ') v.erase(0, 1);
    unescape(v);
    t[k] = v;
    n++;
  }
  std::fclose(f);
  return n > 0;
}

// Needs g_mu.
const Table* table(const std::string& code) {
  auto it = g_tables.find(code);
  if (it != g_tables.end()) return it->second;
  Table* t = new Table;
  bool any = false;
  for (const std::string& d : lang_dirs()) any = read_table(d + code + ".txt", *t) || any;
  if (!any) {
    delete t;
    t = nullptr;
  }
  g_tables[code] = t;
  return t;
}

// Needs g_mu.
const Chain* make_chain(int i) {
  Chain* c = new Chain;
  std::string code = kLanguages[size_t(i)].code, base = code.substr(0, code.find('-'));
  auto add = [&](const Table* t) {
    if (t && std::find(c->tables.begin(), c->tables.end(), t) == c->tables.end()) c->tables.push_back(t);
  };
  add(table(code));
  if (base != code) add(table(base));
  for (const Language& l : kLanguages)
    if (std::string(l.code).rfind(base + "-", 0) == 0) add(table(l.code));
  add(table("en"));
  c->decimal = '.';
  for (const Table* t : c->tables) {
    auto it = t->find("fmt.decimal");
    if (it != t->end() && !it->second.empty()) {
      c->decimal = it->second[0];
      break;
    }
  }
  return c;
}

int index_of_code(const std::string& code) {
  for (size_t i = 0; i < kLanguages.size(); i++)
    if (code == kLanguages[i].code) return int(i);
  return -1;
}

int system_language(std::string& what) {
#ifdef __SWITCH__
  u64 code = 0;
  SetLanguage sl = SetLanguage_ENUS;
  Result rc = setInitialize();
  if (R_SUCCEEDED(rc)) {
    rc = setGetSystemLanguage(&code);
    if (R_SUCCEEDED(rc)) rc = setMakeLanguage(code, &sl);
    setExit();
  }
  char tag[9] = {};
  std::memcpy(tag, &code, 8);
  char b[96];
  std::snprintf(b, sizeof b, "set: rc 0x%x, LanguageCode \"%s\", SetLanguage %d", rc, tag, int(sl));
  what = b;
  if (R_FAILED(rc)) return kEnglish;
  switch (sl) {
    case SetLanguage_JA: return index_of_code("ja");
    case SetLanguage_ENUS:
    case SetLanguage_ENGB: return index_of_code("en");
    case SetLanguage_FR:
    case SetLanguage_FRCA: return index_of_code("fr");
    case SetLanguage_DE: return index_of_code("de");
    case SetLanguage_IT: return index_of_code("it");
    case SetLanguage_ES: return index_of_code("es");
    case SetLanguage_ES419: return index_of_code("es-419");
    case SetLanguage_ZHCN:
    case SetLanguage_ZHHANS: return index_of_code("zh-Hans");
    case SetLanguage_ZHTW:
    case SetLanguage_ZHHANT: return index_of_code("zh-Hant");
    case SetLanguage_KO: return index_of_code("ko");
    case SetLanguage_NL: return index_of_code("nl");
    case SetLanguage_PT: return index_of_code("pt-PT");
    case SetLanguage_RU: return index_of_code("ru");
    case SetLanguage_PTBR: return index_of_code("pt-BR");
    default: return kEnglish;
  }
#else
  const char* e = std::getenv("SG_SYSTEM_LANG");
  what = std::string("SG_SYSTEM_LANG=") + (e ? e : "(none)");
  int i = e ? index_of_code(e) : -1;
  return i >= 0 ? i : kEnglish;
#endif
}

// Needs g_mu.
void activate() {
  g_active = g_choice >= 0 ? g_choice : g_system;
  g_chain.store(make_chain(g_active));
  g_gen++;
}

std::string trim(std::string s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
  while (!s.empty() && (s[0] == ' ' || s[0] == '\t')) s.erase(0, 1);
  return s;
}

bool csv_has(const std::string& csv, const std::string& v) {
  size_t i = 0;
  while (i <= csv.size()) {
    size_t j = csv.find(',', i);
    if (j == std::string::npos) j = csv.size();
    if (trim(csv.substr(i, j - i)) == v) return true;
    i = j + 1;
  }
  return false;
}

std::map<std::string, std::string> game_file(uint32_t appid) {
  std::map<std::string, std::string> kv;
  if (FILE* f = std::fopen(i18n_game_file(appid).c_str(), "rb")) {
    char line[256];
    while (std::fgets(line, sizeof line, f)) {
      std::string l = trim(line);
      size_t eq = l.find('=');
      if (eq != std::string::npos && l[0] != '#') kv[trim(l.substr(0, eq))] = trim(l.substr(eq + 1));
    }
    std::fclose(f);
  }
  return kv;
}

}  // namespace

const std::vector<Language>& i18n_languages() { return kLanguages; }

void i18n_flush_log() {
  std::vector<std::string> lines;
  void (*log)(const char*) = nullptr;
  {
    std::lock_guard<std::mutex> l(g_mu);
    lines.swap(g_pending);
    log = g_log;
  }
  if (log)
    for (const std::string& s : lines) log(s.c_str());
}

void i18n_init(void (*log)(const char* line)) {
  struct Flush { ~Flush() { i18n_flush_log(); } } flush;   // must run after g_mu is released
  std::lock_guard<std::mutex> l(g_mu);
  g_log = log;
  std::string what;
  g_system = system_language(what);
  g_choice = -1;
  std::string saved = "auto";
  if (FILE* f = std::fopen(kChoiceFile, "rb")) {
    char b[32] = {};
    if (std::fgets(b, sizeof b, f)) saved = trim(b);
    std::fclose(f);
    if (saved != "auto") g_choice = index_of_code(saved);
  }
  activate();
  const Chain* c = g_chain.load();
  logf("language: system %s (%s), chosen %s, active %s (%zu tables; Steam \"%s\")", kLanguages[size_t(g_system)].code,
       what.c_str(), g_choice < 0 ? "automatico" : saved.c_str(), kLanguages[size_t(g_active.load())].code, c->tables.size(),
       kLanguages[size_t(g_active.load())].steam);
  if (!table("en")) logf("language: no English table (lang/en.txt): texts show as keys");
}

const char* tr(const char* key) {
  const Chain* c = g_chain.load();
  if (c)
    for (const Table* t : c->tables) {
      auto it = t->find(key);
      if (it != t->end()) return it->second.c_str();
    }
  std::lock_guard<std::mutex> l(g_mu);
  if (g_missing.insert(key).second) logf("language: key without text: %s", key);
  return g_missing.find(key)->c_str();
}

std::string trf(const char* key, std::initializer_list<std::string> args) {
  const std::string f = tr(key);
  std::string o;
  o.reserve(f.size() + 32);
  for (size_t i = 0; i < f.size(); i++) {
    if (f[i] == '{' && i + 2 < f.size() && f[i + 1] >= '1' && f[i + 1] <= '9' && f[i + 2] == '}') {
      size_t n = size_t(f[i + 1] - '1');
      if (n < args.size()) o += *(args.begin() + n);
      i += 2;
    } else {
      o += f[i];
    }
  }
  return o;
}

char i18n_decimal() {
  const Chain* c = g_chain.load();
  return c ? c->decimal : '.';
}

const Language& i18n_active() { return kLanguages[size_t(g_active.load())]; }
const Language& i18n_system() { return kLanguages[size_t(g_system)]; }
int i18n_choice() { return g_choice; }
int i18n_generation() { return g_gen.load(); }

std::vector<int> i18n_choices() {
  std::lock_guard<std::mutex> l(g_mu);
  std::vector<int> v = {-1};
  for (size_t i = 0; i < kLanguages.size(); i++)
    if (table(kLanguages[i].code)) v.push_back(int(i));
  return v;
}

bool i18n_set_choice(int choice) {
  std::lock_guard<std::mutex> l(g_mu);
  if (choice < -1 || choice >= int(kLanguages.size())) return false;
  g_choice = choice;
  activate();
  mkdir(SG_DIR, 0777);
  FILE* f = std::fopen(kChoiceFile, "wb");
  bool ok = f && std::fprintf(f, "%s\n", choice < 0 ? "auto" : kLanguages[size_t(choice)].code) > 0;
  if (f) ok = std::fclose(f) == 0 && ok;
  logf("language: chosen %s, active %s%s", choice < 0 ? "automatico" : kLanguages[size_t(choice)].code,
       kLanguages[size_t(g_active.load())].code, ok ? "" : " (not saved)");
  return ok;
}

const Language* i18n_by_steam(const std::string& steam) {
  for (const Language& l : kLanguages)
    if (steam == l.steam) return &l;
  return nullptr;
}

std::string i18n_game_file(uint32_t appid) { return SG_DIR "/wine/games/" + std::to_string(appid) + ".lang.txt"; }

std::string i18n_game_forced(uint32_t appid) {
  auto kv = game_file(appid);
  auto it = kv.find("language");
  return it == kv.end() || !i18n_by_steam(it->second) ? std::string() : it->second;
}

std::string i18n_game_wine_locale(uint32_t appid) {
  auto kv = game_file(appid);
  auto it = kv.find("wine_locale");
  return it == kv.end() ? std::string() : it->second;
}

bool i18n_set_game_forced(uint32_t appid, const std::string& steam) {
  const std::string path = i18n_game_file(appid);
  const std::string loc = i18n_game_wine_locale(appid);
  if (steam.empty() && loc.empty()) {
    std::remove(path.c_str());
    struct stat st;
    return stat(path.c_str(), &st) != 0;
  }
  mkdir(SG_DIR "/wine", 0777);
  mkdir(SG_DIR "/wine/games", 0777);
  const std::string tmp = path + ".tmp";
  FILE* f = std::fopen(tmp.c_str(), "wb");
  bool ok = f != nullptr;
  if (f) {
    if (!steam.empty()) ok = std::fprintf(f, "language=%s\n", steam.c_str()) > 0;
    if (!loc.empty()) ok = std::fprintf(f, "wine_locale=%s\n", loc.c_str()) > 0 && ok;
    ok = std::fclose(f) == 0 && ok;
  }
  if (ok) {
    std::remove(path.c_str());   // FAT/exFAT rename doesn't replace
    ok = std::rename(tmp.c_str(), path.c_str()) == 0;
  }
  if (!ok) std::remove(tmp.c_str());
  return ok;
}

std::string i18n_game_supported(uint32_t appid) {
  char p[160];
  std::snprintf(p, sizeof p, SG_LIBRARY_DIR "/%u/appmanifest_%u.acf", appid, appid);
  if (FILE* f = std::fopen(p, "rb")) {
    char line[2048];
    std::string v;
    while (v.empty() && std::fgets(line, sizeof line, f)) {
      const char* k = std::strstr(line, "\"sg_languages\"");
      if (!k) continue;
      const char* a = std::strchr(k + 14, '"');
      const char* b = a ? std::strchr(a + 1, '"') : nullptr;
      if (b) v.assign(a + 1, b);
    }
    std::fclose(f);
    if (!v.empty()) return v;
  }
  std::snprintf(p, sizeof p, SG_OFFLINE_DIR "/apps/%u.txt", appid);
  if (FILE* f = std::fopen(p, "rb")) {
    char line[2048];
    std::string v;
    while (v.empty() && std::fgets(line, sizeof line, f))
      if (!std::strncmp(line, "languages\t", 10)) v = trim(line + 10);
    std::fclose(f);
    return v;
  }
  return "";
}

std::string i18n_resolve_game(const std::string& wanted, const std::string& supported, std::string* why) {
  std::string w = wanted.empty() ? "english" : wanted;
  if (supported.empty()) {
    if (why) *why = "the game's languages are unknown";
    return w;
  }
  if (csv_has(supported, w)) {
    if (why) *why = "the game has it";
    return w;
  }
  static const char* const kSiblings[][2] = {{"latam", "spanish"}, {"spanish", "latam"}, {"brazilian", "portuguese"},
                                             {"portuguese", "brazilian"}};
  for (const auto& s : kSiblings)
    if (w == s[0] && csv_has(supported, s[1])) {
      if (why) *why = std::string("the game does not have ") + w + ", only " + s[1];
      return s[1];
    }
  if (why) *why = "the game does not have " + w;
  return "english";
}
