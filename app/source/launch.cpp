#include "launch.h"
#include <cctype>
#include <cstdlib>
#include <utility>

namespace {
// value: a comma-separated list
bool lists(const std::string& value, const char* what) {
  std::string t;
  for (char c : value + ",") {
    if (c == ',') {
      if (t == what) return true;
      t.clear();
    } else if (c != ' ') {
      t += char(std::tolower(static_cast<unsigned char>(c)));
    }
  }
  return false;
}
}

bool public_launch(const Kv& game_info, LaunchEntry& out) {
  const Kv* launch = game_info.find("config/launch");
  if (!launch) return false;
  const Kv* best = nullptr;
  std::pair<int, unsigned long> best_rank;   // Steam's order is the entry's number, not its place in the list
  for (const Kv& e : launch->kids) {
    const std::string os = e.str("config/oslist"), type = e.str("type");
    if (e.str("executable").empty() || !lists(e.str("config/betakey"), "public") || (!os.empty() && !lists(os, "windows"))) continue;
    const std::pair<int, unsigned long> rank(type.empty() || lists(type, "default") || lists(type, "none") ? 0 : 1,
                                             std::strtoul(e.name.c_str(), nullptr, 10));
    if (best && best_rank <= rank) continue;
    best = &e;
    best_rank = rank;
  }
  if (!best) return false;
  out.exe = best->str("executable");
  out.args = best->str("arguments");
  out.workdir = best->str("workingdir");
  return true;
}
