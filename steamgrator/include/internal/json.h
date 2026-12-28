// Keys are only looked up inside their own object.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

struct Json {
  enum Type { None, Null, Bool, Num, Str, Arr, Obj };   // None: not there
  Type type = None;
  std::string name;         // key, when inside an object
  std::string str;          // the string, or the number / true / false as written
  std::vector<Json> kids;
  size_t from = 0, to = 0;  // where it is in the text

  explicit operator bool() const { return type != None; }
  bool is_true() const { return type == Bool && str == "true"; }
  // Missing keys give an empty Json, so a["b"]["c"] is always safe.
  const Json& operator[](const char* key) const {
    static const Json none;
    if (type == Obj)
      for (const Json& k : kids)
        if (k.name == key) return k;
    return none;
  }
  // Steam sends some numbers as strings, these take both.
  double num() const { return type == Num || type == Str ? std::strtod(str.c_str(), nullptr) : 0; }
  uint64_t u64() const { return type == Num || type == Str ? std::strtoull(str.c_str(), nullptr, 10) : 0; }
};

class JsonReader {
 public:
  explicit JsonReader(const std::string& text) : s(text) {}
  bool read(Json& out) {
    out = Json();
    if (value(out, 0)) {
      space();
      if (i == s.size()) return true;
    }
    out = Json();
    return false;
  }

 private:
  const std::string& s;
  size_t i = 0;

  char cur() const { return i < s.size() ? s[i] : '\0'; }
  bool eat(char c) {
    if (i >= s.size() || s[i] != c) return false;
    i++;
    return true;
  }
  void space() { while (cur() == ' ' || cur() == '\t' || cur() == '\n' || cur() == '\r') i++; }
  bool digits() {
    const size_t b = i;
    while (cur() >= '0' && cur() <= '9') i++;
    return i > b;
  }

  bool value(Json& v, int depth) {
    if (depth > 64) return false;
    space();
    v.from = i;
    bool ok;
    switch (cur()) {
      case '{': ok = list(v, Json::Obj, '}', depth); break;
      case '[': ok = list(v, Json::Arr, ']', depth); break;
      case '"': v.type = Json::Str; ok = string(v.str); break;
      case 't': ok = word(v, Json::Bool, "true"); break;
      case 'f': ok = word(v, Json::Bool, "false"); break;
      case 'n': ok = word(v, Json::Null, "null"); break;
      default: ok = number(v);
    }
    v.to = i;
    return ok;
  }

  bool list(Json& v, Json::Type t, char end, int depth) {
    v.type = t;
    i++;
    space();
    if (eat(end)) return true;
    do {
      Json k;
      if (t == Json::Obj) {
        space();
        if (!string(k.name)) return false;
        space();
        if (!eat(':')) return false;
      }
      if (!value(k, depth + 1)) return false;
      v.kids.push_back(std::move(k));
      space();
    } while (eat(','));
    return eat(end);
  }

  bool word(Json& v, Json::Type t, const char* w) {
    const std::string x = w;
    if (s.compare(i, x.size(), x) != 0) return false;
    i += x.size();
    v.type = t;
    v.str = x;
    return true;
  }

  bool number(Json& v) {
    const size_t b = i;
    eat('-');
    if (!eat('0') && !digits()) return false;
    if (eat('.') && !digits()) return false;
    if (cur() == 'e' || cur() == 'E') {
      i++;
      if (!eat('+')) eat('-');
      if (!digits()) return false;
    }
    v.type = Json::Num;
    v.str = s.substr(b, i - b);
    return true;
  }

  bool hex4(uint32_t& v) {
    v = 0;
    for (int k = 0; k < 4; k++, i++) {
      const char c = cur();
      int d;
      if (c >= '0' && c <= '9') d = c - '0';
      else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
      else return false;
      v = v * 16 + uint32_t(d);
    }
    return true;
  }

  static void utf8(std::string& o, uint32_t c) {
    if (c < 0x80) { o += char(c); return; }
    if (c < 0x800) o += char(0xC0 | (c >> 6));
    else {
      if (c < 0x10000) o += char(0xE0 | (c >> 12));
      else {
        o += char(0xF0 | (c >> 18));
        o += char(0x80 | ((c >> 12) & 0x3F));
      }
      o += char(0x80 | ((c >> 6) & 0x3F));
    }
    o += char(0x80 | (c & 0x3F));
  }

  bool string(std::string& out) {
    if (!eat('"')) return false;
    while (i < s.size()) {
      char c = s[i++];
      if (c == '"') return true;
      if (c != '\\') { out += c; continue; }
      c = cur();
      i++;
      switch (c) {
        case '"': case '\\': case '/': out += c; break;
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'u': {
          uint32_t a, b;
          if (!hex4(a)) return false;
          if (a >= 0xD800 && a < 0xDC00 && s.compare(i, 2, "\\u") == 0) {
            const size_t back = i;
            i += 2;
            if (!hex4(b)) return false;
            if (b >= 0xDC00 && b < 0xE000) a = 0x10000 + ((a - 0xD800) << 10) + (b - 0xDC00);
            else i = back;
          }
          utf8(out, a >= 0xD800 && a < 0xE000 ? 0xFFFD : a);   // half an emoji
          break;
        }
        default: return false;
      }
    }
    return false;
  }
};

inline bool json_parse(const std::string& text, Json& out) { return JsonReader(text).read(out); }
