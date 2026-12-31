// Requests, one line each:
//   SGLIB 1
//   PING
//   LIST
//   ACF <appid>
//   TREE <appid>
//   READ <appid> <size> <time> <offset> <length> <path>
//   CAPS
//   PACK <appid> <bytes>, then that many bytes of lines: <size> <time> <offset> <length> <path>
// Answers: "OK <bytes>\n" and the data, or "ERR <reason>\n".
//
// CAPS lists what was added after version 1. Older proxies answer "ERR request".
// PACK exists because one request per small file is too slow. After "OK 0\n" come frames of
//   <raw size> <packed size> (32 bits, little endian), then the data: one zstd frame, or stored if the sizes are equal.
// Raw size 0 is the end: packed size 0 for success, else the length of the error text.
//
// Read only, and nothing outside the games' folders can be reached.
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define NOMINMAX
#include "library.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <vector>
#include "zstd/zstd.h"

namespace {

constexpr DWORD kIdleMs = 120000;             // the console sends PING to stay connected
constexpr long long kMaxRead = 4 << 20;
constexpr LONG kMaxClients = 64;
constexpr size_t kMaxPackList = 128 << 10, kMaxPackItems = 4096;
constexpr unsigned long long kMaxPack = 8 << 20;
constexpr size_t kFrame = 1 << 20;            // the console refuses bigger ones
constexpr ULONGLONG kFrameMs = 1000;          // a slow disk must not look like a lost connection

LibraryHost g_host;
std::string g_steam_dir;
volatile LONG g_clients;

std::wstring wide(const std::string& s) {
  const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
  return w;
}

std::string utf8(const std::wstring& w) {
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
  if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
  return s;
}

std::string lower(std::string s) {   // ASCII only, same as the console
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
  return s;
}

bool number(const std::string& s, unsigned long long& v) {
  if (s.empty() || s.size() > 19 || s.find_first_not_of("0123456789") != std::string::npos) return false;
  v = std::strtoull(s.c_str(), nullptr, 10);
  return true;
}

struct Vdf {
  std::string key, value;
  std::vector<Vdf> kids;
  bool block = false;
  const Vdf* find(const char* k) const {
    for (const Vdf& v : kids)
      if (lower(v.key) == lower(k)) return &v;
    return nullptr;
  }
  std::string str(const char* k) const {
    const Vdf* v = find(k);
    return v ? v->value : "";
  }
};

bool vdf_token(const std::string& t, size_t& i, std::string& out, char& kind) {
  for (;;) {
    while (i < t.size() && std::strchr(" \t\r\n", t[i])) i++;
    if (i + 1 < t.size() && t[i] == '/' && t[i + 1] == '/') {
      while (i < t.size() && t[i] != '\n') i++;
      continue;
    }
    break;
  }
  if (i >= t.size()) return false;
  out.clear();
  if (t[i] == '{' || t[i] == '}') {
    kind = t[i++];
    return true;
  }
  kind = 's';
  if (t[i] != '"') {
    while (i < t.size() && !std::strchr(" \t\r\n{}\"", t[i])) out += t[i++];
    return true;
  }
  for (i++; i < t.size() && t[i] != '"'; i++) {
    if (t[i] == '\\' && i + 1 < t.size()) {
      const char c = t[++i];
      out += c == 'n' ? '\n' : c == 't' ? '\t' : c;
    } else {
      out += t[i];
    }
  }
  if (i >= t.size()) return false;
  i++;
  return true;
}

bool vdf_block(const std::string& t, size_t& i, Vdf& out, int depth) {
  std::string k, v;
  char kind;
  while (vdf_token(t, i, k, kind)) {
    if (kind == '}') return depth > 0;
    if (kind != 's' || depth > 32) return false;
    Vdf kid;
    kid.key = k;
    if (!vdf_token(t, i, v, kind) || kind == '}') return false;
    if (kind == '{') {
      kid.block = true;
      if (!vdf_block(t, i, kid, depth + 1)) return false;
    } else {
      kid.value = v;
    }
    out.kids.push_back(std::move(kid));
  }
  return depth == 0;
}

void vdf_write(const Vdf& v, int depth, std::string& out) {
  auto quoted = [&](const std::string& s) {
    out += '"';
    for (char c : s) {
      if (c == '"' || c == '\\') out += '\\';
      if (c == '\n') out += "\\n";
      else out += c;
    }
    out += '"';
  };
  const std::string pad(static_cast<size_t>(depth), '\t');
  out += pad;
  quoted(v.key);
  if (!v.block) {
    out += "\t\t";
    quoted(v.value);
    out += '\n';
    return;
  }
  out += "\n" + pad + "{\n";
  for (const Vdf& k : v.kids) vdf_write(k, depth + 1, out);
  out += pad + "}\n";
}

bool read_small(const std::wstring& path, std::string& out) {
  out.clear();
  const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  char buf[16384];
  DWORD n = 0;
  while (ReadFile(h, buf, sizeof buf, &n, nullptr) && n && out.size() < (8u << 20)) out.append(buf, n);
  CloseHandle(h);
  return true;
}

std::wstring reg_string(HKEY root, const wchar_t* key, const wchar_t* name) {
  wchar_t v[1024];
  DWORD n = sizeof v;
  return RegGetValueW(root, key, name, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, nullptr, v, &n) ? L"" : v;
}

bool is_dir(const std::wstring& p) {
  const DWORD a = GetFileAttributesW(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring steam_path() {
  if (!g_steam_dir.empty()) return wide(g_steam_dir);
  std::wstring p = reg_string(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
  if (p.empty() || !is_dir(p)) p = reg_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath");
  for (wchar_t& c : p)
    if (c == L'/') c = L'\\';
  return p;
}

std::vector<std::wstring> library_folders() {
  std::vector<std::wstring> out;
  std::wstring steam = steam_path();
  if (steam.empty()) return out;
  std::vector<std::wstring> all = {steam};
  std::string text;
  Vdf root;
  size_t i = 0;
  if (read_small(steam + L"\\steamapps\\libraryfolders.vdf", text) && vdf_block(text, i, root, 0) && !root.kids.empty())
    for (const Vdf& f : root.kids[0].kids) {
      const std::string p = f.block ? f.str("path") : f.value;   // old layout: "1" "D:\\Games"
      unsigned long long n;
      if (number(f.key, n) && p.size() > 2) all.push_back(wide(p));
    }
  for (std::wstring p : all) {
    while (!p.empty() && p.back() == L'\\') p.pop_back();
    bool dup = p.empty() || !is_dir(p + L"\\steamapps");
    for (const std::wstring& o : out)
      if (!_wcsicmp(o.c_str(), p.c_str())) dup = true;
    if (!dup) out.push_back(p);
  }
  return out;
}

struct Game {
  uint32_t appid = 0;
  std::string name, build, size;
  std::wstring dir;
  Vdf acf;
};

bool load_game(const std::wstring& steamapps, const std::wstring& file, Game& g) {
  std::string text;
  Vdf root;
  size_t i = 0;
  if (!read_small(steamapps + L"\\" + file, text) || !vdf_block(text, i, root, 0) || root.kids.empty()) return false;
  g.acf = root.kids[0];
  unsigned long long id = 0, flags = 0;
  if (!number(g.acf.str("appid"), id) || !id || id > 0xFFFFFFFFull || id == 228980) return false;   // 228980: Steam's redistributables
  // 4 = installed, 2 = update pending. With any other flag Steam is changing the files.
  if (!number(g.acf.str("StateFlags"), flags) || !(flags & 4) || (flags & ~6ull)) return false;
  const std::string dir = g.acf.str("installdir");
  if (dir.empty() || dir == "." || dir == ".." || dir.find_first_of("/\\:") != std::string::npos) return false;
  g.appid = static_cast<uint32_t>(id);
  g.name = g.acf.str("name");
  for (char& c : g.name)
    if (static_cast<unsigned char>(c) < 0x20) c = ' ';
  g.build = g.acf.str("buildid");
  g.size = g.acf.str("SizeOnDisk");
  unsigned long long n;
  if (!number(g.build, n)) g.build = "0";
  if (!number(g.size, n)) g.size = "0";
  g.dir = steamapps + L"\\common\\" + wide(dir);
  return is_dir(g.dir);
}

std::map<uint32_t, Game> games() {
  std::map<uint32_t, Game> out;
  for (const std::wstring& lib : library_folders()) {
    const std::wstring apps = lib + L"\\steamapps";
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileW((apps + L"\\appmanifest_*.acf").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) continue;
    do {
      Game g;
      if (load_game(apps, fd.cFileName, g)) out.emplace(g.appid, std::move(g));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  return out;
}

bool find_game(uint32_t appid, Game& g) {
  for (const std::wstring& lib : library_folders())
    if (load_game(lib + L"\\steamapps", L"appmanifest_" + std::to_wstring(appid) + L".acf", g) && g.appid == appid) return true;
  return false;
}

// Leaves out this PC's paths and the owner's SteamID.
std::string public_acf(const Game& g) {
  Vdf v = g.acf;
  v.kids.erase(std::remove_if(v.kids.begin(), v.kids.end(), [](const Vdf& k) {
    const std::string n = lower(k.key);
    return n == "lastowner" || n == "launcherpath" || n == "lastplayed";
  }), v.kids.end());
  std::string out;
  vdf_write(v, 0, out);
  return out;
}

long long unix_time(const FILETIME& t) {
  const unsigned long long v = static_cast<unsigned long long>(t.dwHighDateTime) << 32 | t.dwLowDateTime;
  return static_cast<long long>(v / 10000000ull) - 11644473600ll;
}

std::wstring long_path(const std::wstring& p) { return L"\\\\?\\" + p; }

bool tree(const Game& g, std::string& out) {
  struct Entry {
    std::string name;
    bool dir;
    unsigned long long size;
    long long time;
  };
  std::vector<std::string> dirs = {""};
  for (size_t i = 0; i < dirs.size(); i++) {
    std::wstring d = long_path(g.dir) + (dirs[i].empty() ? L"" : L"\\" + wide(dirs[i]));
    for (wchar_t& c : d)
      if (c == L'/') c = L'\\';
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileExW((d + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::vector<Entry> list;
    do {
      if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;   // a link could lead out of the game
      list.push_back({utf8(fd.cFileName), (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0,
                      static_cast<unsigned long long>(fd.nFileSizeHigh) << 32 | fd.nFileSizeLow, unix_time(fd.ftLastWriteTime)});
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(list.begin(), list.end(), [](const Entry& a, const Entry& b) { return lower(a.name) < lower(b.name); });
    for (const Entry& e : list) {
      const std::string path = (dirs[i].empty() ? "" : dirs[i] + "/") + e.name;
      out += e.dir ? "D\t0\t" : "F\t" + std::to_string(e.size) + "\t";
      out += std::to_string(e.time) + "\t" + path + "\n";
      if (e.dir) dirs.push_back(path);
    }
    if (out.size() > (256u << 20)) return false;
  }
  return true;
}

bool path_ok(const std::string& p) {
  if (p.empty() || p.size() > 2000 || p.front() == '/' || p.back() == '/') return false;
  size_t start = 0;
  for (size_t i = 0; i <= p.size(); i++) {
    if (i < p.size() && p[i] != '/') {
      if (static_cast<unsigned char>(p[i]) < 0x20 || std::strchr("\\:*?\"<>|", p[i])) return false;
      continue;
    }
    const std::string part = p.substr(start, i - start);
    if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ') return false;
    start = i + 1;
  }
  return true;
}

std::wstring final_path(HANDLE h) {
  std::wstring w(1024, L'\0');
  DWORD n = GetFinalPathNameByHandleW(h, &w[0], static_cast<DWORD>(w.size()), FILE_NAME_NORMALIZED);
  if (n > w.size()) {
    w.resize(n);
    n = GetFinalPathNameByHandleW(h, &w[0], n, FILE_NAME_NORMALIZED);
  }
  w.resize(n < w.size() ? n : 0);
  return w;
}

struct Open {
  std::string key;
  HANDLE h;
  unsigned long long used;
};

class Files {
 public:
  ~Files() {
    for (Open& o : open_) CloseHandle(o.h);
  }
  HANDLE get(uint32_t appid, unsigned long long size, long long time, const std::string& path, const char*& err) {
    const std::string key = std::to_string(appid) + "/" + std::to_string(size) + "/" + std::to_string(time) + "/" + path;
    for (Open& o : open_)
      if (o.key == key) {
        o.used = ++tick_;
        return o.h;
      }
    err = "path";
    if (!path_ok(path)) return nullptr;
    auto it = roots_.find(appid);
    if (it == roots_.end()) {
      Game g;
      err = "nogame";
      if (!find_game(appid, g)) return nullptr;
      const HANDLE d = CreateFileW(long_path(g.dir).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
      if (d == INVALID_HANDLE_VALUE) return nullptr;
      const std::wstring real = final_path(d);
      CloseHandle(d);
      if (real.empty()) return nullptr;
      it = roots_.emplace(appid, std::make_pair(g.dir, real + L"\\")).first;
    }
    std::wstring w = long_path(it->second.first) + L"\\" + wide(path);
    for (wchar_t& c : w)
      if (c == L'/') c = L'\\';
    err = "nofile";
    const HANDLE h = CreateFileW(w.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    BY_HANDLE_FILE_INFORMATION info;
    const std::wstring real = final_path(h), &root = it->second.second;
    if (!GetFileInformationByHandle(h, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        real.size() <= root.size() || _wcsnicmp(real.c_str(), root.c_str(), root.size())) {
      CloseHandle(h);
      return nullptr;
    }
    if ((static_cast<unsigned long long>(info.nFileSizeHigh) << 32 | info.nFileSizeLow) != size || unix_time(info.ftLastWriteTime) != time) {
      CloseHandle(h);
      err = "changed";
      return nullptr;
    }
    if (open_.size() >= 16) {
      auto old = std::min_element(open_.begin(), open_.end(), [](const Open& a, const Open& b) { return a.used < b.used; });
      CloseHandle(old->h);
      open_.erase(old);
    }
    open_.push_back({key, h, ++tick_});
    return h;
  }

 private:
  std::vector<Open> open_;
  std::map<uint32_t, std::pair<std::wstring, std::wstring>> roots_;
  unsigned long long tick_ = 0;
};

bool send_all(SOCKET s, const char* p, size_t n) {
  while (n) {
    const int r = send(s, p, static_cast<int>(std::min<size_t>(n, 1 << 20)), 0);
    if (r <= 0) return false;
    p += r;
    n -= static_cast<size_t>(r);
  }
  return true;
}

bool ok(SOCKET s, const std::string& body) {
  const std::string head = "OK " + std::to_string(body.size()) + "\n";
  if (!send_all(s, head.data(), head.size()) || !send_all(s, body.data(), body.size())) return false;
  g_host.count(static_cast<long long>(body.size()));
  return true;
}

bool fail(SOCKET s, const char* why) {
  const std::string t = std::string("ERR ") + why + "\n";
  return send_all(s, t.data(), t.size());
}

struct Piece {
  unsigned long long size = 0, off = 0, len = 0;
  long long time = 0;
  std::string path;
};

// "<size> <time> <offset> <length> <path>"
bool parse_piece(const std::string& args, Piece& p) {
  std::string part[4];
  size_t at = 0;
  for (std::string& v : part) {
    const size_t e = args.find(' ', at);
    if (e == std::string::npos) return false;
    v = args.substr(at, e - at);
    at = e + 1;
  }
  const bool neg = !part[1].empty() && part[1][0] == '-';
  unsigned long long time = 0;
  if (!number(part[0], p.size) || !number(neg ? part[1].substr(1) : part[1], time) || !number(part[2], p.off) || !number(part[3], p.len)) return false;
  p.time = neg ? -static_cast<long long>(time) : static_cast<long long>(time);
  p.path = args.substr(at);
  return true;
}

bool read_at(HANDLE h, unsigned long long off, char* to, size_t len) {
  for (size_t have = 0; have < len;) {
    OVERLAPPED ov = {};
    ov.Offset = static_cast<DWORD>(off + have);
    ov.OffsetHigh = static_cast<DWORD>((off + have) >> 32);
    DWORD n = 0;
    if (!ReadFile(h, to + have, static_cast<DWORD>(len - have), &n, &ov) || !n) return false;
    have += n;
  }
  return true;
}

bool do_read(SOCKET s, const std::string& args, Files& files, std::vector<char>& buf) {
  const size_t sp = args.find(' ');
  unsigned long long id = 0;
  Piece p;
  if (sp == std::string::npos || !number(args.substr(0, sp), id) || id > 0xFFFFFFFFull || !parse_piece(args.substr(sp + 1), p) ||
      p.len > static_cast<unsigned long long>(kMaxRead)) return fail(s, "request");
  const char* err = "";
  const HANDLE h = files.get(static_cast<uint32_t>(id), p.size, p.time, p.path, err);
  if (!h) return fail(s, err);
  const unsigned long long off = std::min(p.off, p.size);
  const size_t len = static_cast<size_t>(std::min(p.len, p.size - off));
  buf.resize(std::max<size_t>(len, 1));
  if (!read_at(h, off, buf.data(), len)) return fail(s, "read");
  const std::string head = "OK " + std::to_string(len) + "\n";
  if (!send_all(s, head.data(), head.size()) || !send_all(s, buf.data(), len)) return false;
  g_host.count(static_cast<long long>(len));
  return true;
}

class Packer {
 public:
  explicit Packer(SOCKET s) : s_(s), raw_(kHead + kFrame), packed_(kHead + kFrame), zstd_(ZSTD_createCCtx(), ZSTD_freeCCtx) {}
  void start() {
    used_ = 0;
    sent_ms_ = GetTickCount64();
  }
  bool add(HANDLE h, const Piece& p, const char*& err) {
    for (unsigned long long done = 0; done < p.len;) {
      const size_t n = static_cast<size_t>(std::min<unsigned long long>(kFrame - used_, p.len - done));
      if (!read_at(h, p.off + done, raw_.data() + kHead + used_, n)) {
        err = "read";
        return true;
      }
      used_ += n;
      done += n;
      if ((used_ == kFrame || GetTickCount64() - sent_ms_ >= kFrameMs) && !flush()) return false;
    }
    return true;
  }
  bool end(const char* err) {
    if (!*err) return flush() && frame(raw_, 0, 0);
    const size_t n = std::strlen(err);
    std::memcpy(raw_.data() + kHead, err, n);
    return frame(raw_, 0, n);
  }

 private:
  static constexpr size_t kHead = 8;
  bool frame(std::vector<char>& b, size_t raw, size_t packed) {
    const size_t v[2] = {raw, packed};
    for (int i = 0; i < 8; i++) b[static_cast<size_t>(i)] = static_cast<char>(v[i / 4] >> (i % 4 * 8));
    if (!send_all(s_, b.data(), kHead + packed)) return false;
    g_host.count(static_cast<long long>(kHead + packed));
    sent_ms_ = GetTickCount64();
    return true;
  }
  bool flush() {
    if (!used_) return true;
    const size_t raw = used_;
    used_ = 0;
    // Data that hardly shrinks goes as it is, to spare the console's CPU.
    const size_t n = zstd_ ? ZSTD_compressCCtx(zstd_.get(), packed_.data() + kHead, raw - raw / 32, raw_.data() + kHead, raw, 1) : 0;
    return !n || ZSTD_isError(n) || n >= raw ? frame(raw_, raw, raw) : frame(packed_, raw, n);
  }
  SOCKET s_;
  std::vector<char> raw_, packed_;
  std::unique_ptr<ZSTD_CCtx, size_t (*)(ZSTD_CCtx*)> zstd_;
  size_t used_ = 0;
  ULONGLONG sent_ms_ = 0;
};

// in: what was already received after the request line.
bool do_pack(SOCKET s, const std::string& args, std::string& in, Files& files, std::unique_ptr<Packer>& packer) {
  const size_t sp = args.find(' ');
  unsigned long long id = 0, bytes = 0, total = 0;
  if (sp == std::string::npos || !number(args.substr(0, sp), id) || id > 0xFFFFFFFFull || !number(args.substr(sp + 1), bytes) || bytes > kMaxPackList) {
    fail(s, "request");
    return false;   // the list that follows cannot be skipped
  }
  while (in.size() < bytes) {
    char tmp[4096];
    const int r = recv(s, tmp, sizeof tmp, 0);
    if (r <= 0) return false;
    in.append(tmp, static_cast<size_t>(r));
  }
  std::vector<Piece> list;
  bool good = true;
  for (size_t at = 0; good && at < bytes;) {
    const size_t e = in.find('\n', at);
    Piece p;
    good = e != std::string::npos && e < bytes && list.size() < kMaxPackItems && parse_piece(in.substr(at, e - at), p) &&
           p.off <= p.size && p.len <= p.size - p.off && p.len <= kMaxPack && (total += p.len) <= kMaxPack;
    at = e + 1;
    list.push_back(std::move(p));
  }
  in.erase(0, static_cast<size_t>(bytes));
  if (!good) return fail(s, "request");
  if (!send_all(s, "OK 0\n", 5)) return false;
  if (!packer) packer = std::make_unique<Packer>(s);
  packer->start();
  const char* err = "";
  for (const Piece& p : list) {
    const char* why = "";
    const HANDLE h = files.get(static_cast<uint32_t>(id), p.size, p.time, p.path, why);
    if (!h) err = why;
    else if (!packer->add(h, p, err)) return false;
    if (*err) break;
  }
  return packer->end(err);
}

void serve(SOCKET s, const std::string& peer) {
  std::string in;
  std::vector<char> buf;
  Files files;
  std::unique_ptr<Packer> packer;
  bool hello = false;
  for (;;) {
    size_t nl;
    while ((nl = in.find('\n')) == std::string::npos) {
      char tmp[4096];
      if (in.size() > 8192) return;
      const int r = recv(s, tmp, sizeof tmp, 0);
      if (r <= 0) return;
      in.append(tmp, static_cast<size_t>(r));
    }
    const std::string line = in.substr(0, nl);
    in.erase(0, nl + 1);
    const size_t sp = line.find(' ');
    const std::string cmd = line.substr(0, sp), args = sp == std::string::npos ? "" : line.substr(sp + 1);
    unsigned long long id = 0;
    if (!hello) {
      if (line != "SGLIB 1") {
        fail(s, "version");
        return;
      }
      hello = true;
      if (!ok(s, "")) return;
      continue;
    }
    bool alive;
    if (cmd == "PING") {
      alive = ok(s, "");
    } else if (cmd == "READ") {
      alive = do_read(s, args, files, buf);
    } else if (cmd == "PACK") {
      alive = do_pack(s, args, in, files, packer);
    } else if (cmd == "CAPS") {
      alive = ok(s, "pack=1\n");
    } else if (cmd == "LIST") {
      std::string out;
      for (const auto& g : games())
        out += std::to_string(g.first) + "\t" + g.second.build + "\t" + g.second.size + "\t" + g.second.name + "\n";
      alive = ok(s, out);
    } else if ((cmd == "ACF" || cmd == "TREE") && number(args, id) && id <= 0xFFFFFFFFull) {
      Game g;
      std::string out;
      if (!find_game(static_cast<uint32_t>(id), g)) alive = fail(s, "nogame");
      else if (cmd == "ACF") alive = ok(s, public_acf(g));
      else {
        g_host.log("%s: %s (%u)", peer.c_str(), g.name.c_str(), g.appid);
        alive = tree(g, out) ? ok(s, out) : fail(s, "read");
      }
    } else {
      alive = fail(s, "request");
    }
    if (!alive) return;
  }
}

struct Conn {
  SOCKET s;
  uint32_t ip;
};

DWORD WINAPI conn_thread(void* arg) {
  {
    const std::unique_ptr<Conn> c(static_cast<Conn*>(arg));
    char t[INET_ADDRSTRLEN] = "?";
    in_addr a;
    a.s_addr = c->ip;
    inet_ntop(AF_INET, &a, t, sizeof t);
    if (g_host.client_ok(c->ip)) {
      const DWORD ms = kIdleMs;
      BOOL on = TRUE;
      setsockopt(c->s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms);
      setsockopt(c->s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms);
      setsockopt(c->s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
      g_host.seen(t);
      serve(c->s, t);
    }
    closesocket(c->s);
  }
  InterlockedDecrement(&g_clients);
  return 0;
}

DWORD WINAPI accept_thread(void* arg) {
  const SOCKET l = reinterpret_cast<SOCKET>(arg);
  for (;;) {
    sockaddr_in from = {};
    int n = sizeof from;
    const SOCKET c = accept(l, reinterpret_cast<sockaddr*>(&from), &n);
    if (c == INVALID_SOCKET) {
      Sleep(50);
      continue;
    }
    auto* conn = new Conn{c, from.sin_addr.s_addr};
    HANDLE t = nullptr;
    if (InterlockedIncrement(&g_clients) <= kMaxClients)
      t = CreateThread(nullptr, 512 * 1024, conn_thread, conn, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (t) {
      CloseHandle(t);
    } else {
      InterlockedDecrement(&g_clients);
      closesocket(c);
      delete conn;
    }
  }
}

}  // namespace

int library_scan(const std::string& steam_dir) {
  g_steam_dir = steam_dir;
  return library_folders().empty() ? -1 : static_cast<int>(games().size());
}

void library_serve(uintptr_t listener, const LibraryHost& host) {
  g_host = host;
  CloseHandle(CreateThread(nullptr, 0, accept_thread, reinterpret_cast<void*>(listener), 0, nullptr));
}
