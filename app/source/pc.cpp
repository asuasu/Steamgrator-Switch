#include "pc.h"
#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <set>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <zstd.h>
#ifdef __SWITCH__
#include <switch.h>
#else
#include <ifaddrs.h>
#endif

namespace {
constexpr int kFindPort = 8091;
constexpr size_t kChunk = 1u << 20;   // also the biggest frame of PACK
constexpr size_t kBatch = 2u << 20;
// The proxy does not read while it sends, so the requests must fit in the socket buffers.
constexpr size_t kBatchList = 24u << 10;
// One connection is held back by the console's receive buffer (256 KB at most).
constexpr size_t kConnections = 4;
constexpr size_t kReady = 8;   // batches in memory
constexpr int kWriters = 3;    // libnx opens 3 sessions to the file system service

long long now_ms() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

bool wait_fd(int fd, short what, int ms) {
  struct pollfd p = {fd, what, 0};
  return poll(&p, 1, ms) > 0;
}

int dial(const std::string& ip, int port, int ms) {
  struct sockaddr_in to = {};
  to.sin_family = AF_INET;
  to.sin_port = htons(uint16_t(port));
  if (inet_pton(AF_INET, ip.c_str(), &to.sin_addr) != 1) {   // a configured proxy may be a name
    struct addrinfo hints = {}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(ip.c_str(), nullptr, &hints, &res) != 0 || !res) return -1;
    to.sin_addr = reinterpret_cast<struct sockaddr_in*>(res->ai_addr)->sin_addr;
    freeaddrinfo(res);
  }
  int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1, err = 0;
  if (fd < 0) return -1;
  socklen_t len = sizeof err;
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  if (connect(fd, reinterpret_cast<struct sockaddr*>(&to), sizeof to) != 0 &&
      (errno != EINPROGRESS || !wait_fd(fd, POLLOUT, ms) || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err)) {
    close(fd);
    return -1;
  }
  return fd;
}

bool parse_answer(const char* s, PcInfo& out) {
  if (std::strncmp(s, "SGPROXY 1 ", 10) != 0) return false;
  auto port = [&](const char* key) {
    const char* p = std::strstr(s, key);
    const int v = p ? std::atoi(p + std::strlen(key)) : 0;
    return v > 0 && v < 65536 ? v : 0;
  };
  out.http = port(" http=");
  out.lib = port(" lib=");
  const char* n = std::strstr(s, " name=");
  out.name = n ? n + 6 : "";
  out.name.resize(std::strcspn(out.name.c_str(), "\r\n\t"));
  return out.http || out.lib;
}

// 255.255.255.255 alone may have no route when there is no gateway.
std::vector<uint32_t> broadcast_addresses() {
  std::vector<uint32_t> to;
#ifdef __SWITCH__
  u32 ip = 0, mask = 0, gateway = 0, dns1 = 0, dns2 = 0;
  if (R_SUCCEEDED(nifmInitialize(NifmServiceType_User))) {
    if (R_SUCCEEDED(nifmGetCurrentIpConfigInfo(&ip, &mask, &gateway, &dns1, &dns2)) && ip && mask) to.push_back(ip | ~mask);
    nifmExit();
  }
#else
  struct ifaddrs* all = nullptr;
  if (getifaddrs(&all) == 0) {
    for (struct ifaddrs* i = all; i; i = i->ifa_next)
      if (i->ifa_addr && i->ifa_netmask && i->ifa_addr->sa_family == AF_INET)
        to.push_back(reinterpret_cast<struct sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr |
                     ~reinterpret_cast<struct sockaddr_in*>(i->ifa_netmask)->sin_addr.s_addr);
    freeifaddrs(all);
  }
#endif
  to.push_back(htonl(INADDR_BROADCAST));
  return to;
}

// The PC's paths are not trusted.
bool safe_path(const std::string& p) {
  if (p.empty() || p.size() > 700 || p[0] == '/' || p.back() == '/') return false;
  for (size_t i = 0; i <= p.size();) {
    size_t j = p.find('/', i);
    if (j == std::string::npos) j = p.size();
    const std::string part = p.substr(i, j - i);
    if (part.empty() || part == "." || part == "..") return false;
    i = j + 1;
  }
  for (unsigned char c : p)
    if (c < 32 || c == ':' || c == '\\' || c == '"' || c == '*' || c == '?' || c == '<' || c == '>' || c == '|') return false;
  return true;
}

std::string journal_line(const PcFile& f) { return std::to_string(f.size) + "\t" + std::to_string(f.time) + "\t" + f.path; }

std::set<std::string> journal_load(const std::string& path) {
  std::set<std::string> done;
  if (FILE* f = std::fopen(path.c_str(), "rb")) {
    char line[1024];
    while (std::fgets(line, sizeof line, f))
      if (char* nl = std::strchr(line, '\n')) {   // cut short by a crash
        *nl = 0;
        done.insert(line);
      }
    std::fclose(f);
  }
  return done;
}

#ifdef __SWITCH__
// out needs the whole FS_MAX_PATH, the service reads all of it.
FsFileSystem* sd_path(const std::string& path, char (&out)[FS_MAX_PATH]) {
  const size_t colon = path.find(':');
  std::memset(out, 0, sizeof out);
  if (colon == std::string::npos || path.size() - colon > sizeof out) return nullptr;
  std::memcpy(out, path.data() + colon + 1, path.size() - colon - 1);
  return fsdevGetDeviceFileSystem(path.substr(0, colon).c_str());
}

// On the default core a thread competes with the UI.
void any_core() {
  u64 cores = 0;
  if (R_SUCCEEDED(svcGetInfo(&cores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) && cores) svcSetThreadCoreMask(CUR_THREAD_HANDLE, -1, u32(cores));
}
#else
void any_core() {}
#endif

// On FAT/exFAT finding one file scans its folder, so each folder is listed only once.
class Sizes {
 public:
  bool same(const std::string& path, uint64_t size) {
#ifdef __SWITCH__
    const size_t cut = path.rfind('/');
    if (cut != std::string::npos) {
      const auto [it, fresh] = folders_.try_emplace(path.substr(0, cut));
      Folder& d = it->second;
      if (fresh) d.listed = list(it->first, d.files);
      if (d.listed) {
        const auto f = d.files.find(path.substr(cut + 1));
        return f != d.files.end() && f->second == size;
      }
    }
#endif
    struct stat st;
    return stat(path.c_str(), &st) == 0 && uint64_t(st.st_size) == size;
  }

#ifdef __SWITCH__
 private:
  using Files = std::unordered_map<std::string, uint64_t>;
  struct Folder { bool listed = false; Files files; };
  static bool list(const std::string& dir, Files& out) {
    char p[FS_MAX_PATH];
    FsFileSystem* fs = sd_path(dir, p);
    FsDir d;
    if (!fs || R_FAILED(fsFsOpenDirectory(fs, p, FsDirOpenMode_ReadFiles, &d))) return false;
    std::vector<FsDirectoryEntry> part(64);
    s64 n = 0;
    Result rc;
    while (R_SUCCEEDED(rc = fsDirRead(&d, &n, part.size(), part.data())) && n > 0)
      for (s64 i = 0; i < n; i++) out[part[size_t(i)].name] = uint64_t(part[size_t(i)].file_size);
    fsDirClose(&d);
    return R_SUCCEEDED(rc);
  }
  std::unordered_map<std::string, Folder> folders_;
#endif
};

bool is_done(const PcFile& f, const std::string& dir, const std::set<std::string>& done, Sizes& sizes) {
  return done.count(journal_line(f)) && sizes.same(dir + "/" + f.path, f.size);
}

// A whole file. Returns "" or what failed.
std::string write_small(const std::string& path, const char* data, size_t n) {
  std::string bad;
#ifdef __SWITCH__
  // newlib would create it empty and then grow it, slow with thousands of files.
  auto failed = [&](const char* what, Result rc) {
    char b[48];
    std::snprintf(b, sizeof b, "%s 0x%x", what, unsigned(rc));
    if (bad.empty()) bad = b;
  };
  char p[FS_MAX_PATH];
  FsFileSystem* fs = sd_path(path, p);
  if (!fs) return "path";
  Result rc = fsFsCreateFile(fs, p, s64(n), 0);
  const bool created = R_SUCCEEDED(rc);
  if (!created && rc != 0x402) failed("create", rc);   // 0x402: it exists, an earlier copy was cut
  if (!bad.empty()) return bad;
  FsFile f;
  if (R_FAILED(rc = fsFsOpenFile(fs, p, FsOpenMode_Write, &f))) failed("open", rc);
  if (!bad.empty()) return bad;
  if (!created && R_FAILED(rc = fsFileSetSize(&f, s64(n)))) failed("resize", rc);
  if (bad.empty() && n && R_FAILED(rc = fsFileWrite(&f, 0, data, n, FsWriteOption_None))) failed("write", rc);
  fsFileClose(&f);
#else
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return "create";
  std::setvbuf(f, nullptr, _IONBF, 0);
  if (std::fwrite(data, 1, n, f) != n) bad = "write";
  if (std::fclose(f) != 0 && bad.empty()) bad = "close";
#endif
  return bad;
}

bool find(PcInfo& out, int ms, const std::function<bool()>& stop, const std::string& first, bool only, std::string* asked) {
  // Another search may share kFindPort, and only one socket would get the answer.
  int fd[2], one = 1;
  for (int& f : fd) {
    f = socket(AF_INET, SOCK_DGRAM, 0);
    if (f < 0) continue;
    fcntl(f, F_SETFL, fcntl(f, F_GETFL, 0) | O_NONBLOCK);
    setsockopt(f, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
  }
  struct sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(kFindPort);
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  if (fd[1] >= 0) {
    setsockopt(fd[1], SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(fd[1], reinterpret_cast<struct sockaddr*>(&a), sizeof a) != 0) {
      close(fd[1]);
      fd[1] = -1;
    }
  }
  struct in_addr one_ip = {};
  const bool has_first = !first.empty() && inet_pton(AF_INET, first.c_str(), &one_ip) == 1;
  const long long t0 = now_ms();
  long long ask = t0;
  bool found = false;
  while (!found && (fd[0] >= 0 || fd[1] >= 0) && now_ms() - t0 < ms && !stop()) {
    if (fd[0] >= 0 && now_ms() >= ask) {
      if (asked) asked->clear();
      std::vector<uint32_t> all;
      if (!only && (!has_first || now_ms() - t0 >= 400)) all = broadcast_addresses();
      if (has_first) all.insert(all.begin(), one_ip.s_addr);
      for (uint32_t to : all) {   // the network may have just come up
        a.sin_addr.s_addr = to;
        const bool ok = sendto(fd[0], "SGFIND 1", 8, 0, reinterpret_cast<struct sockaddr*>(&a), sizeof a) == 8;
        char ip[32] = "";
        inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
        if (asked) *asked += (asked->empty() ? "" : ", ") + std::string(ip) + (ok ? "" : " (error " + std::to_string(errno) + ")");
      }
      ask = now_ms() + 400;
    }
    struct pollfd p[2] = {{fd[0], POLLIN, 0}, {fd[1], POLLIN, 0}};   // poll ignores negative fds
    if (poll(p, 2, 100) <= 0) continue;
    for (int i = 0; i < 2 && !found; i++) {
      if (fd[i] < 0 || !p[i].revents) continue;
      char buf[512], ip[32];
      struct sockaddr_in from = {};
      socklen_t len = sizeof from;
      const ssize_t n = recvfrom(fd[i], buf, sizeof buf - 1, 0, reinterpret_cast<struct sockaddr*>(&from), &len);
      if (n <= 0) continue;
      buf[n] = 0;
      if (only && from.sin_addr.s_addr != one_ip.s_addr) continue;
      PcInfo pc;
      if (!parse_answer(buf, pc) || !inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip)) continue;
      pc.ip = ip;
      if (pc.name.empty()) pc.name = ip;
      pc.how = i == 1 ? "announced by the PC"
               : !has_first || from.sin_addr.s_addr != one_ip.s_addr ? "answer to the network search"
               : only ? "typed address" : "last address";
      out = pc;
      found = true;
    }
  }
  for (int f : fd)
    if (f >= 0) close(f);
  return found;
}
}  // namespace

bool pc_find(PcInfo& out, int ms, const std::function<bool()>& stop, const std::string& first,
             std::string* asked) {
  return find(out, ms, stop, first, false, asked);
}

bool pc_at(PcInfo& out, const std::string& ip, int ms, const std::function<bool()>& stop) {
  if (ip.empty()) return false;
  if (find(out, ms, stop, ip, true, nullptr)) return true;
  PcInfo pc;
  if (!stop() && pc_reachable(ip, 8080, 1000)) pc.http = 8080;
  if (!stop() && pc_reachable(ip, 8090, 1000)) pc.lib = 8090;
  if (!pc.http && !pc.lib) return false;
  pc.ip = pc.name = ip;
  pc.how = "open ports at the typed or last address";
  out = pc;
  return true;
}

std::string pc_parse_ip(const std::string& typed) {
  std::string t;
  for (char c : typed)
    if (c != ' ') t += c == ',' ? '.' : c;
  t = t.substr(0, t.find(':'));
  struct in_addr a;
  if (inet_pton(AF_INET, t.c_str(), &a) != 1) return "";
  const uint32_t first = ntohl(a.s_addr) >> 24;
  return first == 0 || first == 127 || first >= 224 ? "" : t;
}

std::string pc_system_proxy(bool& login) {
  login = false;
  std::string out;
#ifdef __SWITCH__
  if (R_FAILED(nifmInitialize(NifmServiceType_User))) return out;
  static NifmNetworkProfileData profile;   // callers hold the proxy lock
  if (R_SUCCEEDED(nifmGetCurrentNetworkProfile(&profile))) {
    const NifmProxySetting& p = profile.ip_setting_data.proxy_setting;
    const std::string server(p.server, strnlen(p.server, sizeof p.server));
    if (p.enabled && p.port && !server.empty()) {
      out = server + ":" + std::to_string(p.port);
      login = p.auto_auth_enabled;
    }
  }
  nifmExit();
#endif
  return out;
}

std::string pc_pick_proxy(const std::string& configured, const PcInfo& pc) {
  if (!pc.ok() || !pc.http) return configured;
  const std::string theirs = pc.ip + ":" + std::to_string(pc.http);
  const size_t colon = configured.rfind(':');
  if (configured == theirs || colon == std::string::npos) return theirs;
  return pc_reachable(configured.substr(0, colon), std::atoi(configured.c_str() + colon + 1), 1000) ? configured : theirs;
}

bool pc_reachable(const std::string& ip, int port, int ms) {
  const int fd = dial(ip, port, ms);
  if (fd >= 0) close(fd);
  return fd >= 0;
}

bool PcClient::open(const std::string& ip, int port) {
  close();
  std::string body, err;
  fd_ = dial(ip, port, 3000);
  return fd_ >= 0 && ask("SGLIB 1", body, err);
}

void PcClient::close() {
  if (fd_ >= 0) ::close(fd_);
  fd_ = -1;
}

void PcClient::shutdown() {
  if (fd_ >= 0) ::shutdown(fd_, SHUT_RDWR);
}

bool PcClient::send(const std::string& line) {
  const std::string s = line + "\n";
  for (size_t at = 0; at < s.size();) {
    const ssize_t n = fd_ < 0 ? -1 : ::send(fd_, s.data() + at, s.size() - at, 0);
    if (n > 0) at += size_t(n);
    else if (fd_ < 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
      why = "send, errno " + std::to_string(fd_ < 0 ? 0 : errno);
      return false;
    } else if (!wait_fd(fd_, POLLOUT, wait_ms)) {
      why = "the PC took nothing for " + std::to_string(wait_ms) + " ms";
      return false;
    }
  }
  return true;
}

bool PcClient::get(char* p, size_t n) {
  while (n) {
    const ssize_t r = fd_ < 0 ? 0 : recv(fd_, p, n, 0);
    if (r > 0) {
      p += r;
      n -= size_t(r);
    } else if (!r) {
      why = "closed by the PC";
      return false;
    } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
      why = "receive, errno " + std::to_string(errno);
      return false;
    } else if (!wait_fd(fd_, POLLIN, wait_ms)) {
      why = "nothing from the PC for " + std::to_string(wait_ms) + " ms";
      return false;
    }
  }
  return true;
}

bool PcClient::receive(std::string& body, std::string& err) {
  err = "network";
  char head[64];
  size_t n = 0;
  for (;;) {
    if (n == sizeof head - 1 || !get(head + n, 1)) return false;
    if (head[n] == '\n') break;
    n++;
  }
  head[n] = 0;
  if (std::strncmp(head, "ERR ", 4) == 0) {
    err = head + 4;
    return false;
  }
  if (std::strncmp(head, "OK ", 3) != 0) return false;
  const unsigned long long size = std::strtoull(head + 3, nullptr, 10);
  if (size > 256u << 20) return false;
  body.resize(size_t(size));
  if (!get(&body[0], body.size())) return false;
  err.clear();
  return true;
}

bool PcClient::can_pack() {
  std::string body, err;
  return ask("CAPS", body, err) && ("\n" + body).find("\npack=1\n") != std::string::npos;
}

bool PcClient::receive_packed(std::string& body, std::string& scratch, ZSTD_DCtx_s* zstd, std::string& err) {
  std::string none;
  if (!receive(none, err)) return false;
  err = "network";
  for (size_t at = 0;;) {
    unsigned char h[8];
    if (!get(reinterpret_cast<char*>(h), sizeof h)) return false;
    const size_t raw = h[0] | h[1] << 8 | h[2] << 16 | size_t(h[3]) << 24, packed = h[4] | h[5] << 8 | h[6] << 16 | size_t(h[7]) << 24;
    if (!raw && !packed) {
      if (at == body.size()) err.clear();
      return at == body.size();
    }
    if (!raw) {
      char why[33] = "";
      if (packed >= sizeof why || !get(why, packed)) return false;
      err = why;
      return false;
    }
    if (raw > kChunk || raw > body.size() - at || !packed || packed > raw) return false;
    if (packed == raw) {
      if (!get(&body[at], raw)) return false;
    } else {
      scratch.resize(kChunk);
      if (!get(&scratch[0], packed)) return false;
      if (!zstd || ZSTD_decompressDCtx(zstd, &body[at], raw, scratch.data(), packed) != raw) {
        err = "bad data";
        return false;
      }
    }
    at += raw;
  }
}

bool PcClient::ask(const std::string& line, std::string& body, std::string& err) {
  err = "network";
  return send(line) && receive(body, err);
}

bool PcClient::list(std::map<uint32_t, PcGame>& out, std::string& err) {
  std::string body;
  out.clear();
  if (!ask("LIST", body, err)) return false;
  for (size_t i = 0, e; (e = body.find('\n', i)) != std::string::npos; i = e + 1) {
    const std::string l = body.substr(i, e - i);
    char* p = nullptr;
    const uint32_t id = uint32_t(std::strtoul(l.c_str(), &p, 10));
    PcGame g;
    g.build = uint32_t(std::strtoul(p, &p, 10));
    g.size = std::strtoull(p, &p, 10);
    if (!id || *p != '\t') continue;
    g.name = p + 1;
    out[id] = g;
  }
  return true;
}

bool PcClient::tree(uint32_t appid, std::vector<PcFile>& out, std::string& err) {
  std::string body;
  out.clear();
  if (!ask("TREE " + std::to_string(appid), body, err)) return false;
  for (size_t i = 0, e; (e = body.find('\n', i)) != std::string::npos; i = e + 1) {
    const std::string l = body.substr(i, e - i);
    PcFile f;
    char* p = nullptr;
    if (l.size() < 2) { err = "tree"; return false; }
    f.dir = l[0] == 'D';
    f.size = std::strtoull(l.c_str() + 2, &p, 10);
    f.time = std::strtoll(p, &p, 10);
    if (*p != '\t') { err = "tree"; return false; }
    f.path = p + 1;
    out.push_back(f);
  }
  return true;
}

uint64_t pc_copy_left(const std::vector<PcFile>& files, const std::string& dir, const std::string& journal) {
  const std::set<std::string> done = journal_load(journal);
  Sizes sizes;
  uint64_t left = 0;
  for (const PcFile& f : files)
    if (!f.dir && !is_done(f, dir, done, sizes)) left += f.size;
  return left;
}

std::string pc_copy(const std::string& ip, int port, uint32_t appid, const std::vector<PcFile>& files, const std::string& dir,
                    const std::string& journal, const std::function<bool(uint64_t, uint64_t)>& progress, PcCopyStats* stats) {
  const std::set<std::string> done = journal_load(journal);
  std::vector<const PcFile*> todo;
  uint64_t total = 0;
  std::atomic<uint64_t> written{0}, fresh{0};   // fresh: in this run
  PcCopyStats own;
  PcCopyStats& st = stats ? *stats : own;
  st = PcCopyStats();
  {
    Sizes sizes;
    mkdir(dir.c_str(), 0777);
    for (const PcFile& f : files) {
      if (!safe_path(f.path)) return "path";
      if (f.dir) {
        mkdir((dir + "/" + f.path).c_str(), 0777);
        continue;
      }
      total += f.size;
      if (is_done(f, dir, done, sizes)) written += f.size;
      else todo.push_back(&f);
    }
  }
  if (!progress(written, total)) return "stopped";

  std::vector<std::unique_ptr<PcClient>> conns;
  conns.push_back(std::make_unique<PcClient>());
  if (!conns[0]->open(ip, port)) {
    st.why = "cannot connect";
    return "network";
  }
  st.packed = conns[0]->can_pack();

  // One request each: many small files or part of a big one, in the order they are written.
  struct Piece { size_t file; uint64_t off; size_t len; };
  struct Batch { std::vector<Piece> pieces; size_t raw = 0; };
  auto piece_line = [&](const Piece& p) {
    const PcFile& f = *todo[p.file];
    return std::to_string(f.size) + " " + std::to_string(f.time) + " " + std::to_string(p.off) + " " + std::to_string(p.len) + " " + f.path;
  };
  std::vector<Batch> batches;
  const size_t most = st.packed ? kBatch : kChunk;
  size_t list = 0;
  for (size_t i = 0; i < todo.size(); i++) {
    uint64_t off = 0;
    do {
      const size_t line = todo[i]->path.size() + 80;
      if (batches.empty() || batches.back().raw == most || (batches.back().raw && !st.packed) || list + line > kBatchList) {
        batches.emplace_back();
        list = 0;
      }
      Batch& b = batches.back();
      const size_t n = size_t(std::min<uint64_t>(most - b.raw, todo[i]->size - off));
      b.pieces.push_back({i, off, n});
      b.raw += n;
      off += n;
      list += line;
    } while (off < todo[i]->size);
  }

  while (conns.size() < std::min(kConnections, batches.size())) {
    auto c = std::make_unique<PcClient>();
    if (!c->open(ip, port)) break;
    conns.push_back(std::move(c));
  }
  st.connections = int(conns.size());

  std::mutex mu;
  std::condition_variable cv;
  std::map<size_t, std::string> ready;
  std::string failed, why;
  size_t next = 0;   // the batch being written
  bool stop = false;
  auto receive = [&](size_t me) {
    any_core();
    PcClient& pc = *conns[me];
    const std::unique_ptr<ZSTD_DCtx, size_t (*)(ZSTD_DCtx*)> zstd(ZSTD_createDCtx(), ZSTD_freeDCtx);
    const size_t ahead = conns.size() * (st.packed ? 3 : 6);
    std::string scratch;
    size_t asked = me;
    for (size_t i = me; i < batches.size(); i += conns.size()) {
      {
        std::unique_lock<std::mutex> l(mu);
        cv.wait(l, [&] { return stop || !failed.empty() || i < next + kReady; });
        if (stop || !failed.empty()) return;
      }
      std::string err, data;
      for (; err.empty() && asked < batches.size() && asked < i + ahead; asked += conns.size()) {
        std::string lines;
        if (!batches[asked].raw) continue;   // only empty files
        for (const Piece& p : batches[asked].pieces)
          if (p.len) lines += piece_line(p) + (st.packed ? "\n" : "");
        const std::string id = std::to_string(appid) + " ";
        // send() ends the last line
        if (st.packed) lines.pop_back();
        if (!pc.send(st.packed ? "PACK " + id + std::to_string(lines.size() + 1) + "\n" + lines : "READ " + id + lines)) err = "network";
      }
      const size_t raw = batches[i].raw;
      if (err.empty() && raw) {
        data.resize(raw);
        if (!(st.packed ? pc.receive_packed(data, scratch, zstd.get(), err) : pc.receive(data, err)) && err.empty()) err = "network";
        if (err.empty() && data.size() != raw) err = "changed";
      }
      std::lock_guard<std::mutex> l(mu);
      if (err.empty()) ready[i] = std::move(data);
      else if (failed.empty()) {
        failed = err;
        why = "connection " + std::to_string(me + 1) + ": " + (pc.why.empty() ? err : pc.why);
      }
      cv.notify_all();
      if (!err.empty()) return;
    }
  };
  std::vector<std::thread> net;
  for (size_t i = 0; i < conns.size(); i++) net.emplace_back(receive, i);

  std::string result;
  FILE *out = nullptr, *log = std::fopen(journal.c_str(), "ab");
  long long flushed = now_ms();
  if (!log) result = "write " + journal;
  else std::fputc('\n', log);   // the last line may have been cut by a crash
  std::mutex log_mu;
  auto finished = [&](const PcFile& f) {
    std::lock_guard<std::mutex> l(log_mu);
    std::fprintf(log, "%s\n", journal_line(f).c_str());
    if (now_ms() - flushed > 1000 && std::fflush(log) == 0) flushed = now_ms();
  };

  // The small files of a batch are shared between this thread and the other writers.
  struct Small { const PcFile* f; const char* data; };
  std::vector<Small> small;
  std::mutex small_mu;
  std::condition_variable small_cv;
  size_t taken = 0, turn = 0;
  int busy = 0;
  bool quit = false;
  std::string small_bad;
  auto one_small = [&] {   // false: none left
    Small s;
    {
      std::lock_guard<std::mutex> l(small_mu);
      if (taken == small.size() || !small_bad.empty()) return false;
      s = small[taken++];
    }
    const std::string path = dir + "/" + s.f->path, bad = write_small(path, s.data, size_t(s.f->size));
    if (!bad.empty()) {
      std::lock_guard<std::mutex> l(small_mu);
      if (small_bad.empty()) small_bad = "write " + path + " (" + bad + ")";
      return false;
    }
    written += s.f->size;
    fresh += s.f->size;
    finished(*s.f);
    return true;
  };
  std::vector<std::thread> writers;
  for (int i = 1; i < kWriters; i++)
    writers.emplace_back([&] {
      any_core();
      size_t seen = 0;
      std::unique_lock<std::mutex> l(small_mu);
      for (;;) {
        small_cv.wait(l, [&] { return quit || turn != seen; });
        if (quit) return;
        seen = turn;
        busy++;
        l.unlock();
        while (one_small()) {}
        l.lock();
        busy--;
        small_cv.notify_all();
      }
    });
  auto going = [&] { return progress(written, total); };

  while (result.empty() && next < batches.size()) {
    std::string data;
    {
      std::unique_lock<std::mutex> l(mu);
      cv.wait_for(l, std::chrono::milliseconds(200), [&] { return ready.count(next) || !failed.empty(); });
      const auto it = ready.find(next);
      if (it == ready.end()) {
        result = failed;
        l.unlock();
        if (result.empty() && !going()) result = "stopped";
        continue;
      }
      data = std::move(it->second);
      ready.erase(it);
      next++;
      cv.notify_all();
    }
    size_t at = 0;
    small.clear();
    for (const Piece& p : batches[next - 1].pieces) {
      const PcFile& f = *todo[p.file];
      if (p.len == f.size) {
        small.push_back({&f, data.data() + at});
        at += p.len;
        continue;
      }
      const std::string path = dir + "/" + f.path;
      const bool last = p.off + p.len == f.size;
      if (!out) {
        out = std::fopen(path.c_str(), "wb");
        if (out) std::setvbuf(out, nullptr, _IONBF, 0);   // already written in whole parts
      }
      bool ok = out && std::fwrite(data.data() + at, 1, p.len, out) == p.len;
      if (last || !ok) {
        if (out) ok = std::fclose(out) == 0 && ok;
        out = nullptr;
      }
      if (!ok) {
        result = "write " + path;
        break;
      }
      at += p.len;
      written += p.len;
      fresh += p.len;
      if (last) finished(f);
      if (!going()) {
        result = "stopped";
        break;
      }
    }
    if (result.empty() && !small.empty()) {
      {
        std::lock_guard<std::mutex> l(small_mu);
        taken = 0;
        if (small.size() > 1) turn++;
      }
      small_cv.notify_all();
      while (result.empty() && one_small())
        if (!going()) result = "stopped";
      std::unique_lock<std::mutex> l(small_mu);
      taken = small.size();   // when stopped, the rest is left
      small_cv.wait(l, [&] { return !busy; });
      if (!small_bad.empty()) result = small_bad;
    }
  }
  {
    std::lock_guard<std::mutex> l(mu);
    stop = true;
    cv.notify_all();
  }
  {
    std::lock_guard<std::mutex> l(small_mu);
    quit = true;
    small_cv.notify_all();
  }
  for (std::thread& t : writers) t.join();
  for (auto& c : conns) c->shutdown();
  for (std::thread& t : net) t.join();
  st.written = fresh;
  going();
  if (result == failed) st.why = why;
  if (out) std::fclose(out);
  if (log && std::fclose(log) != 0 && result.empty()) result = "write " + journal;
  return result;
}
