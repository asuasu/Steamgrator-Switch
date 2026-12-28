#include "modules.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace {
bool has(const std::vector<std::string>& v, const std::string& id) { return std::find(v.begin(), v.end(), id) != v.end(); }

bool only(const std::string& s, const char* chars) { return s.find_first_not_of(chars) == std::string::npos; }

// ASCII only, the bytes may be anything.
std::string lower(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c = char(c + 32);
  return s;
}

// Goes into WINEDLLOVERRIDES as it is.
bool overrides_ok(const std::string& s) {
  return s.size() <= 1024 && only(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.,;=*");
}

// http only in a test build, whose own list comes over http.
bool url_ok(const std::string& url) {
  return url.compare(0, 8, "https://") == 0 || (std::string(SG_MODULES_URL).compare(0, 7, "http://") == 0 && url.compare(0, 7, "http://") == 0);
}

// The one written by the install: version and dlloverrides.
Module installed_info(const std::string& id) {
  Module m;
  if (!module_id_ok(id)) return m;
  const std::string file = SG_MODULES_DIR "/" + id + "/module.txt";
  repo_ini_read({"", "", file.c_str()}, [&](const std::string&, const std::string& k, const std::string& v) {
    if (k == "version") m.version = std::atoi(v.c_str());
    if (k == "dlloverrides" && overrides_ok(v)) m.overrides = v;
    return true;
  });
  return m;
}
}

bool module_id_ok(const std::string& id) {
  return !id.empty() && id.size() <= 32 && only(id, "abcdefghijklmnopqrstuvwxyz0123456789_-");
}

std::vector<std::string> module_ids(const std::string& list) {
  std::vector<std::string> ids;
  for (size_t p = 0; p <= list.size();) {
    const size_t e = std::min(list.find(',', p), list.size());
    const std::string id = list.substr(p, e - p);
    if (module_id_ok(id) && !has(ids, id) && ids.size() < 16) ids.push_back(id);   // wine.nro takes 16 too
    p = e + 1;
  }
  return ids;
}

std::string module_list(const std::vector<std::string>& ids) {
  std::string s;
  for (const std::string& id : ids) s += (s.empty() ? "" : ",") + id;
  return s;
}

std::vector<Module> modules_offered() {
  std::vector<Module> all;
  repo_ini_read(kModulesIni, [&](const std::string& id, const std::string& k, const std::string& v) {
    if (all.empty() || all.back().id != id) all.emplace_back().id = id;
    Module& m = all.back();
    if (k == "name") m.name = v;
    if (k == "version") m.version = std::atoi(v.c_str());
    if (k == "url") m.url = v;
    if (k == "size") m.size = std::strtoull(v.c_str(), nullptr, 10);
    if (k == "sha256") m.sha256 = v;
    if (k == "dlloverrides") m.overrides = v;
    if (k == "signatures") m.signatures = signatures_parse(v);
    if (k == "requires") m.needs = module_ids(v);
    if (k == "conflicts") m.conflicts = module_ids(v);
    return true;
  });
  std::vector<Module> r;
  for (Module& m : all) {
    const bool ok = module_id_ok(m.id) && !m.name.empty() && m.version > 0 && m.size > 0 && url_ok(m.url) &&
                    m.sha256.size() == 64 && only(m.sha256, "0123456789abcdef") && overrides_ok(m.overrides) &&
                    std::none_of(r.begin(), r.end(), [&](const Module& o) { return o.id == m.id; });
    if (ok) r.push_back(std::move(m));
  }
  return r;
}

int module_installed(const std::string& id) { return installed_info(id).version; }

std::vector<std::string> modules_resolve(const std::vector<std::string>& ids, const std::vector<Module>& offered) {
  auto find = [&](const std::string& id) -> const Module* {
    for (const Module& m : offered)
      if (m.id == id) return &m;
    return nullptr;
  };
  std::vector<std::string> r;
  for (const std::string& want : ids) {
    std::vector<std::string> group{want};
    for (size_t i = 0; i < group.size(); i++)
      if (const Module* m = find(group[i]))
        for (const std::string& n : m->needs)
          if (!has(group, n)) group.push_back(n);
    bool clash = false;
    for (const std::string& a : group)
      for (const std::string& b : r) {
        const Module *x = find(a), *y = find(b);
        clash |= (x && has(x->conflicts, b)) || (y && has(y->conflicts, a));
      }
    if (clash) continue;
    for (const std::string& a : group)
      if (!has(r, a)) r.push_back(a);
  }
  return r;
}

std::vector<Signature> signatures_parse(const std::string& list) {
  std::vector<Signature> r;
  for (size_t p = 0; p < list.size();) {
    Signature s;
    p = list.find_first_not_of(' ', p);
    if (p == std::string::npos) return {};
    if ((s.text = list[p] == '"')) {
      const size_t e = list.find('"', p + 1);
      if (e == std::string::npos) return {};
      s.bytes = lower(list.substr(p + 1, e - p - 1));
      p = list.find_first_not_of(' ', e + 1);
      if (p != std::string::npos && list[p] != ',') return {};
    } else {
      std::string hex;
      const size_t e = std::min(list.find(',', p), list.size());
      for (; p < e; p++)
        if (list[p] != ' ') hex += list[p];
      if (hex.size() % 2 || !only(hex, "0123456789abcdefABCDEF")) return {};
      for (size_t i = 0; i < hex.size(); i += 2) s.bytes += char(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16));
    }
    if (s.bytes.size() < 4) return {};   // would be in any file
    r.push_back(std::move(s));
    p = p >= list.size() ? list.size() : p + 1;
  }
  return r;
}

bool module_scan_wants(const std::string& path) {
  const std::string p = lower(path);
  for (const char* skip : {"redist", "instal", "setup", "report", "crash"})
    if (p.find(skip) != std::string::npos) return false;
  return true;
}

SignatureScan::SignatureScan(const std::vector<Module>& mods) {
  for (const Module& m : mods) {
    if (m.signatures.empty()) continue;
    left_.push_back(m);
    for (const Signature& s : m.signatures) keep_ = std::max(keep_, s.bytes.size() - 1);
  }
}

bool SignatureScan::feed(const char* data, size_t n) {
  const std::string raw = tail_.append(data, n), text = lower(raw);
  left_.erase(std::remove_if(left_.begin(), left_.end(), [&](const Module& m) {
    const bool hit = std::any_of(m.signatures.begin(), m.signatures.end(),
                                 [&](const Signature& s) { return (s.text ? text : raw).find(s.bytes) != std::string::npos; });
    if (hit) found.push_back(m.id);
    return hit;
  }), left_.end());
  tail_ = raw.substr(raw.size() - std::min(keep_, raw.size()));
  return !left_.empty();
}

std::string modules_env(const std::vector<std::string>& ids) {
  std::vector<std::string> on;
  std::string overrides;
  for (const std::string& id : ids) {
    const Module m = installed_info(id);
    if (!m.version) continue;
    on.push_back(id);
    if (!m.overrides.empty()) overrides += (overrides.empty() ? "" : ";") + m.overrides;
  }
  if (on.empty()) return "";
  return "SG_MODULES=" + module_list(on) + "\n" + (overrides.empty() ? "" : "SG_MODULE_OVERRIDES=" + overrides + "\n");
}
