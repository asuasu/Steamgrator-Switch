#include "store.h"
#include <cstdlib>
#include <cstring>

namespace {
void put_utf8(std::string& o, uint32_t c) {
  if (c < 0x80) {
    o += char(c);
  } else if (c < 0x800) {
    o += char(0xC0 | (c >> 6));
    o += char(0x80 | (c & 0x3F));
  } else if (c < 0x10000) {
    o += char(0xE0 | (c >> 12));
    o += char(0x80 | ((c >> 6) & 0x3F));
    o += char(0x80 | (c & 0x3F));
  } else {
    o += char(0xF0 | (c >> 18));
    o += char(0x80 | ((c >> 12) & 0x3F));
    o += char(0x80 | ((c >> 6) & 0x3F));
    o += char(0x80 | (c & 0x3F));
  }
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }   // ASCII only, UTF-8 bytes stay
bool hex4(const std::string& s, size_t i, uint32_t& v) {
  if (i + 4 > s.size()) return false;
  v = 0;
  for (size_t k = i; k < i + 4; k++) {
    const char c = s[k];
    v <<= 4;
    if (is_digit(c)) v |= uint32_t(c - '0');
    else if (c >= 'a' && c <= 'f') v |= uint32_t(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') v |= uint32_t(c - 'A' + 10);
    else return false;
  }
  return true;
}

// i ends after the closing quote.
bool read_string(const std::string& s, size_t& i, std::string& out) {
  out.clear();
  if (i >= s.size() || s[i] != '"') return false;
  for (i++; i < s.size(); i++) {
    char c = s[i];
    if (c == '"') {
      i++;
      return true;
    }
    if (c != '\\') {
      out += c;
      continue;
    }
    if (++i >= s.size()) return false;
    switch (s[i]) {
      case 'n': out += '\n'; break;
      case 't': out += '\t'; break;
      case 'r': out += '\r'; break;
      case 'b': case 'f': break;
      case 'u': {
        uint32_t c1;
        if (!hex4(s, i + 1, c1)) return false;
        i += 4;
        uint32_t c2;
        if (c1 >= 0xD800 && c1 < 0xDC00 && i + 2 < s.size() && s[i + 1] == '\\' && s[i + 2] == 'u' && hex4(s, i + 3, c2) &&
            c2 >= 0xDC00 && c2 < 0xE000) {
          c1 = 0x10000 + ((c1 - 0xD800) << 10) + (c2 - 0xDC00);
          i += 6;
        } else if (c1 >= 0xD800 && c1 < 0xE000) {
          c1 = 0xFFFD;   // lone surrogate
        }
        put_utf8(out, c1);
        break;
      }
      default: out += s[i];
    }
  }
  return false;
}

size_t skip_value(const std::string& s, size_t i) {
  std::string tmp;
  if (i < s.size() && s[i] == '"') return read_string(s, i, tmp) ? i : s.size();
  int depth = 0;
  for (; i < s.size(); i++) {
    char c = s[i];
    if (c == '"') {
      if (!read_string(s, i, tmp)) return s.size();
      i--;
    } else if (c == '{' || c == '[') {
      depth++;
    } else if (c == '}' || c == ']') {
      if (depth == 0) return i;
      if (--depth == 0) return i + 1;
    } else if (depth == 0 && (c == ',')) {
      return i;
    }
  }
  return i;
}

size_t find_key(const std::string& s, const char* key, size_t from = 0, size_t to = std::string::npos) {
  const std::string k = std::string("\"") + key + "\"";
  for (size_t p = s.find(k, from); p != std::string::npos && p < to; p = s.find(k, p + 1)) {
    size_t i = p + k.size();
    while (i < s.size() && is_space(s[i])) i++;
    if (i < s.size() && s[i] == ':') {
      i++;
      while (i < s.size() && is_space(s[i])) i++;
      return i;
    }
  }
  return std::string::npos;
}

bool starts(const std::string& t, size_t i, const char* w) {
  const size_t n = std::strlen(w);
  return i <= t.size() && t.size() - i >= n && std::memcmp(t.data() + i, w, n) == 0;
}

std::string ram_text(const std::string& html) {
  struct Map { const char* from; const char* to; };
  static const Map kMap[] = {
      {"\xc2\xa0", " "},                                                          // no-break space
      {"\xd0\x93\xd0\x91", "gb"}, {"\xd0\xb3\xd0\xb1", "gb"}, {"\xd0\x93\xd0\xb1", "gb"},   // Cyrillic GB
      {"\xd0\x9c\xd0\x91", "mb"}, {"\xd0\xbc\xd0\xb1", "mb"}, {"\xd0\x9c\xd0\xb1", "mb"},   // Cyrillic MB
      {"\xef\xbc\xa7\xef\xbc\xa2", "gb"}, {"\xef\xbc\xad\xef\xbc\xa2", "mb"},               // full-width GB, MB
      {"\xe2\x80\x93", "-"}, {"\xe2\x80\x94", "-"}, {"\xef\xbd\x9e", "~"},                // dashes and wave dash
  };
  std::string t;
  t.reserve(html.size());
  for (size_t i = 0; i < html.size(); i++) {
    char c = html[i];
    if (c == '<') {
      const size_t e = html.find('>', i);
      if (e == std::string::npos) break;
      i = e;
      c = ' ';
    } else if (c == '&') {
      const size_t e = html.find(';', i);
      if (e != std::string::npos && e - i < 8) i = e;
      c = ' ';
    } else if (uint8_t(c) == 0xEF && i + 2 < html.size() && uint8_t(html[i + 1]) == 0xBC && uint8_t(html[i + 2]) >= 0x90 &&
               uint8_t(html[i + 2]) <= 0x99) {   // full-width digit
      c = char('0' + (uint8_t(html[i + 2]) - 0x90));
      i += 2;
    } else if (uint8_t(c) >= 0x80) {
      bool mapped = false;
      for (const Map& m : kMap)
        if (starts(html, i, m.from)) {
          for (const char* p = m.to; *p; p++)
            if (!(*p == ' ' && !t.empty() && t.back() == ' ')) t += *p;
          i += std::strlen(m.from) - 1;
          mapped = true;
          break;
        }
      if (mapped) continue;
    } else if (is_space(c) || c == 0) {
      c = ' ';
    }
    c = lower(c);
    if (c == ' ' && !t.empty() && t.back() == ' ') continue;
    t += c;
  }
  return t;
}

struct Num { double whole = 0; int frac_digits = 0; double frac = 0; bool sep3 = false; };
bool read_number(const std::string& t, size_t& i, Num& n) {
  n = Num();
  if (i >= t.size() || !is_digit(t[i])) return false;
  int digits = 0;
  while (i < t.size() && is_digit(t[i])) {
    if (++digits > 9) return false;   // no requirement has 10 digits
    n.whole = n.whole * 10 + (t[i++] - '0');
  }
  if (i + 1 < t.size() && (t[i] == '.' || t[i] == ',') && is_digit(t[i + 1])) {
    double f = 0.1;
    size_t k = i + 1;
    for (; k < t.size() && is_digit(t[k]) && n.frac_digits < 9; k++, f /= 10, n.frac_digits++) n.frac += (t[k] - '0') * f;
    while (k < t.size() && is_digit(t[k])) k++;
    n.sep3 = n.frac_digits == 3;   // "1,024 MB" is a thousands separator
    i = k;
  }
  return true;
}

// MB per unit, 0 when there is none.
int read_unit(const std::string& t, size_t& i) {
  static const struct { const char* w; int mb; } kUnits[] = {
      {"gigabytes", 1024}, {"gigabyte", 1024}, {"giga", 1024}, {"gib", 1024}, {"gb", 1024}, {"go", 1024}, {"g", 1024},
      {"megabytes", 1}, {"megabyte", 1}, {"mega", 1}, {"mib", 1}, {"mb", 1}, {"mo", 1},
  };
  for (const auto& u : kUnits)
    if (starts(t, i, u.w)) {
      const size_t e = i + std::strlen(u.w);
      if (e < t.size() && is_alpha(t[e]) && t.compare(e, 3, "ram") != 0) continue;
      i = e;
      return u.mb;
    }
  return 0;
}

// MB, 0 when it isn't an amount.
int amount_mb(const std::string& t, size_t i) {
  Num n;
  if (!read_number(t, i, n)) return 0;
  while (i < t.size() && t[i] == ' ') i++;
  int unit = read_unit(t, i);
  if (!unit && i < t.size() && (t[i] == '-' || t[i] == '~' || t[i] == '/' || starts(t, i, "to ") || starts(t, i, "a "))) {
    size_t j = i + (t[i] == '-' || t[i] == '~' || t[i] == '/' ? 1 : t[i] == 't' ? 3 : 2);
    while (j < t.size() && t[j] == ' ') j++;
    Num n2;
    if (read_number(t, j, n2)) {
      while (j < t.size() && t[j] == ' ') j++;
      unit = read_unit(t, j);
    }
  }
  if (!unit) return 0;
  double v = n.whole + n.frac;
  if (unit == 1 && n.sep3) v = n.whole * 1000 + n.frac * 1000;
  const double mb = v * unit;
  if (!(mb >= 1) || mb > kStoreMaxRamMb) return 0;
  return int(mb + 0.5);
}

bool digit_start(const std::string& t, size_t i) {
  return i < t.size() && is_digit(t[i]) && (i == 0 || (!is_alpha(t[i - 1]) && !is_digit(t[i - 1]) && t[i - 1] != '.' && t[i - 1] != ','));
}

bool ram_word(const std::string& t, size_t p) {
  return starts(t, p, "ram") && (p == 0 || !is_alpha(t[p - 1])) && (p + 3 >= t.size() || !is_alpha(t[p + 3]));
}

bool parse_u32(const char* b, const char* e, uint32_t& v) {
  if (b == e || e - b > 10) return false;
  uint64_t x = 0;
  for (const char* p = b; p < e; p++) {
    if (!is_digit(*p)) return false;
    x = x * 10 + uint64_t(*p - '0');
  }
  if (x > 0xFFFFFFFFull) return false;
  v = uint32_t(x);
  return true;
}

template <class F>
void each_line(const std::string& text, F f) {
  size_t p = 0;
  while (p < text.size()) {
    const size_t q = text.find('\n', p);
    if (q == std::string::npos) {
      f(text.substr(p), false);
      return;
    }
    std::string l = text.substr(p, q - p);
    if (!l.empty() && l.back() == '\r') l.pop_back();
    f(l, true);
    p = q + 1;
  }
}
}  // namespace

bool store_text_ok(const std::string& s) {
  for (size_t i = 0; i < s.size();) {
    const uint8_t c = uint8_t(s[i]);
    if (c < 0x20 || c == 0x7F) return false;
    const int n = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
    if (n < 0 || (n == 1 && c < 0xC2) || (n == 3 && c > 0xF4)) return false;
    if (s.size() - i <= size_t(n)) return false;
    for (int k = 1; k <= n; k++)
      if ((uint8_t(s[i + size_t(k)]) & 0xC0) != 0x80) return false;
    if (n == 2 && c == 0xE0 && uint8_t(s[i + 1]) < 0xA0) return false;   // overlong
    if (n == 2 && c == 0xED && uint8_t(s[i + 1]) >= 0xA0) return false;  // surrogate
    if (n == 3 && c == 0xF0 && uint8_t(s[i + 1]) < 0x90) return false;   // overlong
    if (n == 3 && c == 0xF4 && uint8_t(s[i + 1]) >= 0x90) return false;  // above U+10FFFF
    i += size_t(n) + 1;
  }
  return true;
}

int store_ram_mb(const std::string& html) {
  const std::string t = ram_text(html);
  static const char* const kLabels[] = {
      "mem",
      "m\xc3\xa9m",                               // French
      "speicher",                                 // German
      "pami\xc4\x99\xc4\x87",                     // Polish
      "pam\xc4\x9b\xc5\xa5",                      // Czech
      "bellek",                                   // Turkish
      "\xd0\xbf\xd0\xb0\xd0\xbc\xd1\x8f\xd1\x82",  // Russian
      "\xd0\x9f\xd0\xb0\xd0\xbc\xd1\x8f\xd1\x82",  // Russian, capitalized
      "\xe3\x83\xa1\xe3\x83\xa2\xe3\x83\xaa",     // Japanese
      "\xe5\x86\x85\xe5\xad\x98",                 // Simplified Chinese
      "\xe8\xa8\x98\xe6\x86\xb6\xe9\xab\x94",     // Traditional Chinese
      "\xeb\xa9\x94\xeb\xaa\xa8\xeb\xa6\xac",     // Korean
  };
  for (size_t p = 0; p < t.size(); p++) {
    size_t len = 0;
    for (const char* l : kLabels)
      if (starts(t, p, l)) {
        len = std::strlen(l);
        break;
      }
    if (!len) continue;
    for (size_t i = p + len; i < t.size() && i < p + len + 80; i++)
      if (digit_start(t, i))
        if (int mb = amount_mb(t, i)) return mb;
  }
  for (size_t p = t.find("ram"); p != std::string::npos; p = t.find("ram", p + 3)) {
    if (!ram_word(t, p)) continue;
    int found = 0;
    for (size_t i = p > 20 ? p - 20 : 0; i < p; i++)
      if (digit_start(t, i))
        if (int mb = amount_mb(t, i)) found = mb;
    if (found) return found;
  }
  for (size_t p = t.find("ram"); p != std::string::npos; p = t.find("ram", p + 3)) {
    if (!ram_word(t, p)) continue;
    for (size_t i = p + 3; i < t.size() && i < p + 23; i++)
      if (digit_start(t, i))
        if (int mb = amount_mb(t, i)) return mb;
  }
  return 0;
}

bool store_art_parse(uint32_t appid, const std::string& json, StoreArt& out) {
  out = StoreArt();
  const size_t resp = find_key(json, "response");
  if (resp == std::string::npos || !starts(json, resp, "{")) return false;
  size_t b = resp;
  const size_t end = skip_value(json, b);
  if (end <= b || end > json.size() || json[end - 1] != '}') return false;
  size_t last = json.size();
  while (last > end && is_space(json[last - 1])) last--;
  if (last == end || json[last - 1] != '}') return false;
  const size_t assets = find_key(json, "assets", resp, end);
  if (assets == std::string::npos || !starts(json, assets, "{")) return true;
  const size_t aend = skip_value(json, assets);
  auto path = [&](const char* key) -> std::string {
    size_t i = find_key(json, key, assets, aend);
    std::string f;
    if (i == std::string::npos || !read_string(json, i, f) || f.empty() || f.size() > 200) return "";
    for (char c : f)   // it goes into a request line
      if (!is_digit(c) && !is_alpha(c) && c != '.' && c != '_' && c != '-' && c != '/') return "";
    if (f[0] == '/' || f.find("..") != std::string::npos) return "";
    return "/store_item_assets/steam/apps/" + std::to_string(appid) + "/" + f;
  };
  out.capsule = path("library_capsule");
  out.header = path("header");
  out.hero = path("library_hero");
  return true;
}

bool store_parse(uint32_t appid, const std::string& json, StoreInfo& out) {
  out = StoreInfo();
  out.appid = appid;
  const size_t ok = find_key(json, "success");
  if (ok == std::string::npos) return false;
  if (!starts(json, ok, "true")) return starts(json, ok, "false");
  out.listed = true;
  const size_t data = find_key(json, "data");
  if (data == std::string::npos) return true;
  const size_t g = find_key(json, "genres", data);
  if (g != std::string::npos && g < json.size() && json[g] == '[') {
    const size_t end = skip_value(json, g);
    for (size_t d = find_key(json, "description", g, end); d != std::string::npos && d < end;
         d = find_key(json, "description", d, end)) {
      std::string name;
      size_t i = d;
      if (!read_string(json, i, name)) break;
      for (char& c : name)
        if (c == '|' || uint8_t(c) < 0x20) c = ' ';
      if (!name.empty() && name.size() <= 64 && store_text_ok(name) && out.genres.size() < 16) out.genres.push_back(name);
      d = i;
    }
  }
  const size_t req = find_key(json, "pc_requirements", data);
  if (req != std::string::npos && req < json.size() && json[req] == '{') {
    const size_t end = skip_value(json, req);
    const size_t m = find_key(json, "minimum", req, end);
    std::string html;
    size_t i = m;
    if (m != std::string::npos && read_string(json, i, html)) out.ram_mb = store_ram_mb(html);
  }
  return true;
}

std::string store_to_line(const StoreInfo& s) {
  std::string l = std::to_string(s.appid) + "\t" + (s.listed ? "1" : "0") + "\t" + std::to_string(s.ram_mb) + "\t";
  for (size_t i = 0; i < s.genres.size(); i++) {
    if (i) l += '|';
    for (char c : s.genres[i]) l += c == '|' || c == '\t' || c == '\n' || c == '\r' ? ' ' : c;
  }
  return l;
}

bool store_from_line(const std::string& line_in, StoreInfo& out) {
  out = StoreInfo();
  std::string line = line_in;
  while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
  const size_t t1 = line.find('\t');
  const size_t t2 = t1 == std::string::npos ? t1 : line.find('\t', t1 + 1);
  const size_t t3 = t2 == std::string::npos ? t2 : line.find('\t', t2 + 1);
  if (t3 == std::string::npos || line.find('\t', t3 + 1) != std::string::npos) return false;
  const char* b = line.data();
  uint32_t appid = 0, ram = 0;
  if (!parse_u32(b, b + t1, appid) || !appid) return false;
  if (t2 != t1 + 2 || (line[t1 + 1] != '0' && line[t1 + 1] != '1')) return false;
  if (!parse_u32(b + t2 + 1, b + t3, ram) || ram > uint32_t(kStoreMaxRamMb)) return false;
  std::vector<std::string> genres;
  const std::string g = line.substr(t3 + 1);
  for (size_t p = 0; p < g.size();) {
    size_t q = g.find('|', p);
    if (q == std::string::npos) q = g.size();
    if (q > p) {
      std::string name = g.substr(p, q - p);
      if (name.size() > 64 || !store_text_ok(name) || genres.size() >= 16) return false;
      genres.push_back(name);
    }
    p = q + 1;
  }
  out.appid = appid;
  out.listed = line[t1 + 1] == '1';
  out.ram_mb = int(ram);
  out.genres.swap(genres);
  return true;
}

int store_load(const std::string& text, std::vector<StoreInfo>& out) {
  int bad = 0;
  each_line(text, [&](const std::string& l, bool finished) {
    if (l.empty()) return;
    StoreInfo si;
    if (finished && store_from_line(l, si)) out.push_back(si);
    else bad++;
  });
  return bad;
}

bool collection_parse(const std::string& key, const std::string& json, UserCollection& out) {
  out = UserCollection();
  static const char kPrefix[] = "user-collections.";
  if (key.compare(0, sizeof kPrefix - 1, kPrefix) != 0 || key.size() == sizeof kPrefix - 1) return false;
  if (json.empty() || json[0] != '{') return false;
  if (find_key(json, "filterSpec") != std::string::npos) return false;   // dynamic, only Steam's client can evaluate its rules
  size_t i = find_key(json, "name");
  if (i == std::string::npos || !read_string(json, i, out.name)) return false;
  for (char& c : out.name)
    if (uint8_t(c) < 0x20) c = ' ';
  while (!out.name.empty() && out.name.back() == ' ') out.name.pop_back();
  while (!out.name.empty() && out.name[0] == ' ') out.name.erase(0, 1);
  if (out.name.empty() || out.name.size() > 128 || !store_text_ok(out.name)) return false;
  out.id = key.substr(sizeof kPrefix - 1);
  if (out.id.size() > 64 || !store_text_ok(out.id) || out.id.find('\t') != std::string::npos) return false;
  auto ids = [&](const char* k, std::vector<uint32_t>& v) -> bool {
    size_t p = find_key(json, k);
    if (p == std::string::npos) return true;
    if (p >= json.size() || json[p] != '[') return false;
    for (p++; p < json.size() && json[p] != ']';) {
      if (is_space(json[p]) || json[p] == ',') {
        p++;
        continue;
      }
      size_t e = p;
      while (e < json.size() && is_digit(json[e])) e++;
      uint32_t a = 0;
      if (!parse_u32(json.data() + p, json.data() + e, a)) return false;
      if (a && v.size() < 200000) v.push_back(a);
      p = e;
    }
    return p < json.size();
  };
  std::vector<uint32_t> removed;
  if (find_key(json, "added") == std::string::npos) return false;
  if (!ids("added", out.apps) || !ids("removed", removed)) return false;
  for (uint32_t r : removed)
    for (size_t k = 0; k < out.apps.size();)
      if (out.apps[k] == r) out.apps.erase(out.apps.begin() + long(k));
      else k++;
  return true;
}

std::string collections_to_text(const std::vector<UserCollection>& v) {
  std::string s;
  for (const UserCollection& c : v) {
    auto clean = [](const std::string& x) {
      std::string r = x;
      for (char& ch : r)
        if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
      return r;
    };
    s += clean(c.id) + "\t" + clean(c.name) + "\t";
    for (size_t i = 0; i < c.apps.size(); i++) s += (i ? "," : "") + std::to_string(c.apps[i]);
    s += "\n";
  }
  return s;
}

int collections_load(const std::string& text, std::vector<UserCollection>& out) {
  int bad = 0;
  each_line(text, [&](const std::string& l, bool finished) {
    if (l.empty()) return;
    const size_t t1 = l.find('\t'), t2 = t1 == std::string::npos ? t1 : l.find('\t', t1 + 1);
    UserCollection c;
    bool ok = finished && t2 != std::string::npos && t1 > 0 && t2 > t1 + 1 && l.find('\t', t2 + 1) == std::string::npos;
    if (ok) {
      c.id = l.substr(0, t1);
      c.name = l.substr(t1 + 1, t2 - t1 - 1);
      ok = c.id.size() <= 64 && c.name.size() <= 128 && store_text_ok(c.id) && store_text_ok(c.name);
      for (size_t p = t2 + 1; ok && p < l.size();) {
        size_t q = l.find(',', p);
        if (q == std::string::npos) q = l.size();
        uint32_t a = 0;
        ok = parse_u32(l.data() + p, l.data() + q, a) && a;
        if (ok) c.apps.push_back(a);
        p = q + 1;
      }
    }
    if (ok) out.push_back(c);
    else bad++;
  });
  return bad;
}
