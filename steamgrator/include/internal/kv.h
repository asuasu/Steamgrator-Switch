// Valve KeyValues: text (VDF) and binary parsers into a small tree. Values are kept as strings.
#pragma once
#include <cstdint>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

struct Kv {
  std::string name, value;
  std::vector<Kv> kids;
  bool is_obj = false;   // written as { ... } (an empty object and an empty value both have no kids)
  const Kv* get(const char* n) const {
    for (const Kv& k : kids) if (strcasecmp_(k.name, n)) return &k;
    return nullptr;
  }
  // path lookup, e.g. find("common/name")
  const Kv* find(const std::string& path) const {
    const Kv* cur = this; size_t i = 0;
    while (cur && i <= path.size()) {
      size_t j = path.find('/', i); if (j == std::string::npos) j = path.size();
      cur = cur->get(path.substr(i, j - i).c_str()); i = j + 1;
    }
    return cur;
  }
  std::string str(const std::string& path, const std::string& def = "") const { const Kv* k = find(path); return k ? k->value : def; }
 private:
  static bool strcasecmp_(const std::string& a, const char* b) {
    size_t n = std::strlen(b); if (a.size() != n) return false;
    for (size_t i = 0; i < n; i++) if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i])) return false;
    return true;
  }
};

// Binary KV (type-tagged). Returns false on malformed input. `p` advances. Parses children of one object until the end marker.
inline bool kv_parse_binary_obj(const uint8_t*& p, const uint8_t* e, Kv& out, int depth = 0) {
  if (depth > 64) return false;
  while (p < e) {
    uint8_t t = *p++;
    if (t == 8 || t == 11) return true;  // end
    const uint8_t* z = (const uint8_t*)std::memchr(p, 0, e - p); if (!z) return false;
    Kv k; k.name.assign((const char*)p, z - p); p = z + 1;
    switch (t) {
      case 0: k.is_obj = true; if (!kv_parse_binary_obj(p, e, k, depth + 1)) return false; break;
      case 1: { z = (const uint8_t*)std::memchr(p, 0, e - p); if (!z) return false; k.value.assign((const char*)p, z - p); p = z + 1; break; }
      case 2: case 3: case 4: case 6: { if (e - p < 4) return false; uint32_t v = p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; k.value = std::to_string(t == 2 ? (int64_t)(int32_t)v : (int64_t)v); p += 4; break; }
      case 7: case 10: { if (e - p < 8) return false; uint64_t v = 0; for (int i = 0; i < 8; i++) v |= uint64_t(p[i]) << (8 * i); k.value = std::to_string(v); p += 8; break; }
      default: return false;
    }
    out.kids.push_back(std::move(k));
  }
  return true;
}

// Text VDF: "key" "value" / "key" { ... }; // comments. Root returned as a nameless Kv holding the top-level pairs.
inline bool kv_parse_text(const char* s, size_t n, Kv& root) {
  struct P {
    const char* s; size_t n, i = 0;
    void ws() {
      for (;;) {
        while (i < n && (unsigned char)s[i] <= ' ') i++;
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') { while (i < n && s[i] != '\n') i++; } else break;
      }
    }
    bool tok(std::string& o, bool& brace_open, bool& brace_close) {
      ws(); brace_open = brace_close = false;
      if (i >= n) return false;
      if (s[i] == '{') { i++; brace_open = true; return true; }
      if (s[i] == '}') { i++; brace_close = true; return true; }
      o.clear();
      if (s[i] == '"') {
        i++;
        while (i < n && s[i] != '"') { if (s[i] == '\\' && i + 1 < n) { i++; o += s[i] == 'n' ? '\n' : s[i] == 't' ? '\t' : s[i]; } else o += s[i]; i++; }
        if (i >= n) return false;
        i++; return true;
      }
      while (i < n && (unsigned char)s[i] > ' ' && s[i] != '{' && s[i] != '}') o += s[i++];
      return !o.empty();
    }
    bool obj(Kv& out, int depth) {
      if (depth > 64) return false;
      for (;;) {
        std::string k, v; bool bo, bc;
        if (!tok(k, bo, bc)) return depth == 0;
        if (bc) return depth > 0;
        if (bo) return false;
        Kv kv; kv.name = k;
        size_t save = i;
        if (!tok(v, bo, bc)) return false;
        if (bo) { kv.is_obj = true; if (!obj(kv, depth + 1)) return false; }
        else if (bc) { i = save; return false; }
        else kv.value = v;
        out.kids.push_back(std::move(kv));
      }
    }
  } p{s, n};
  return p.obj(root, 0);
}

// Text VDF in Steam's own layout (tabs, "key"\t\t"value", braces on their own lines), escaping what kv_parse_text
// unescapes, so parse -> write keeps a file Steam reads (appmanifest .acf: LauncherPath carries doubled backslashes).
inline void kv_write_text(const Kv& k, std::string& out, int depth = 0) {
  auto q = [&](const std::string& s) {
    out += '"';
    for (char c : s) {
      if (c == '"' || c == '\\') { out += '\\'; out += c; }
      else if (c == '\n') out += "\\n";
      else if (c == '\t') out += "\\t";
      else out += c;
    }
    out += '"';
  };
  std::string tabs(size_t(depth), '\t');
  out += tabs; q(k.name);
  if (k.kids.empty() && !k.is_obj) { out += "\t\t"; q(k.value); out += '\n'; return; }
  out += '\n'; out += tabs; out += "{\n";
  for (const Kv& c : k.kids) kv_write_text(c, out, depth + 1);
  out += tabs; out += "}\n";
}

// The child `name` of `parent` (case-insensitive like Kv::get), created at the end when missing.
inline Kv& kv_child(Kv& parent, const char* name) {
  for (Kv& c : parent.kids) {
    if (c.name.size() != std::strlen(name)) continue;
    bool eq = true;
    for (size_t i = 0; i < c.name.size() && eq; i++) eq = std::tolower((unsigned char)c.name[i]) == std::tolower((unsigned char)name[i]);
    if (eq) return c;
  }
  parent.kids.push_back(Kv());
  parent.kids.back().name = name;
  return parent.kids.back();   // a value; set is_obj or add kids to make it an object
}
