#include "pc.h"
#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <fcntl.h>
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
#ifdef __SWITCH__
#include <switch.h>
#else
#include <ifaddrs.h>
#endif

namespace {
constexpr int kFindPort = 8091;
constexpr size_t kChunk = 1u << 20;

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

bool is_done(const PcFile& f, const std::string& dir, const std::set<std::string>& done) {
  struct stat st;
  return done.count(journal_line(f)) && stat((dir + "/" + f.path).c_str(), &st) == 0 && uint64_t(st.st_size) == f.size;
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
               : only ? "typed address" : "last address, pc_ip.txt";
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
    else if (fd_ < 0 || (errno != EAGAIN && errno != EWOULDBLOCK) || !wait_fd(fd_, POLLOUT, wait_ms)) return false;
  }
  return true;
}

bool PcClient::receive(std::string& body, std::string& err) {
  auto get = [&](char* p, size_t n) -> ssize_t {
    for (;;) {
      const ssize_t r = fd_ < 0 ? 0 : recv(fd_, p, n, 0);
      if (r > 0) return r;
      if (!r || (errno != EAGAIN && errno != EWOULDBLOCK) || !wait_fd(fd_, POLLIN, wait_ms)) return -1;
    }
  };
  err = "network";
  char head[64];
  size_t n = 0;
  for (;;) {
    if (n == sizeof head - 1 || get(head + n, 1) != 1) return false;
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
  for (size_t at = 0; at < body.size();) {
    const ssize_t r = get(&body[at], body.size() - at);
    if (r <= 0) return false;
    at += size_t(r);
  }
  err.clear();
  return true;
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
  uint64_t left = 0;
  for (const PcFile& f : files)
    if (!f.dir && !is_done(f, dir, done)) left += f.size;
  return left;
}

std::string pc_copy(const std::string& ip, int port, uint32_t appid, const std::vector<PcFile>& files, const std::string& dir,
                    const std::string& journal, const std::function<bool(uint64_t, uint64_t)>& progress) {
  const std::set<std::string> done = journal_load(journal);
  std::vector<const PcFile*> todo;
  uint64_t total = 0, written = 0;
  mkdir(dir.c_str(), 0777);
  for (const PcFile& f : files) {
    if (!safe_path(f.path)) return "path";
    if (f.dir) {
      mkdir((dir + "/" + f.path).c_str(), 0777);
      continue;
    }
    total += f.size;
    if (is_done(f, dir, done)) written += f.size;
    else todo.push_back(&f);
  }
  if (!progress(written, total)) return "stopped";

  // Two threads so the network and the SD work at the same time.
  struct Part { size_t file; bool last; std::string data; };
  std::mutex mu;
  std::condition_variable cv;
  std::deque<Part> ready;
  std::string failed;
  bool stop = false, ended = false;
  PcClient pc;
  if (!pc.open(ip, port)) return "network";
  std::thread net([&] {
    struct Ask { size_t file; uint64_t off; size_t len; bool last; };
    std::deque<Ask> sent;
    size_t file = 0;
    uint64_t off = 0;
    std::string err;
    while (file < todo.size() || !sent.empty()) {
      {
        std::unique_lock<std::mutex> l(mu);
        cv.wait(l, [&] { return stop || ready.size() < 8; });
        if (stop) break;
      }
      while (file < todo.size() && sent.size() < 6 && err.empty()) {
        const PcFile& f = *todo[file];
        Ask a = {file, off, size_t(std::min<uint64_t>(kChunk, f.size - off)), false};
        a.last = off + a.len == f.size;
        if (a.len && !pc.send("READ " + std::to_string(appid) + " " + std::to_string(f.size) + " " + std::to_string(f.time) + " " +
                              std::to_string(off) + " " + std::to_string(a.len) + " " + f.path)) err = "network";
        sent.push_back(a);
        off += a.len;
        if (a.last) { file++; off = 0; }
      }
      const Ask a = sent.front();
      sent.pop_front();
      Part p = {a.file, a.last, std::string()};
      if (err.empty() && a.len && pc.receive(p.data, err) && p.data.size() != a.len) err = "changed";
      std::lock_guard<std::mutex> l(mu);
      if (!err.empty()) {
        failed = err;
        break;
      }
      ready.push_back(std::move(p));
      cv.notify_all();
    }
    std::lock_guard<std::mutex> l(mu);
    ended = true;
    cv.notify_all();
  });

  std::string result;
  FILE *out = nullptr, *log = std::fopen(journal.c_str(), "ab");
  long long flushed = now_ms();
  if (!log) result = "write " + journal;
  else std::fputc('\n', log);   // the last line may have been cut by a crash
  for (size_t finished = 0; result.empty() && finished < todo.size();) {
    Part p;
    {
      std::unique_lock<std::mutex> l(mu);
      cv.wait_for(l, std::chrono::milliseconds(200), [&] { return !ready.empty() || ended; });
      if (ready.empty()) {
        if (ended) result = failed.empty() ? "network" : failed;
        l.unlock();
        if (result.empty() && !progress(written, total)) result = "stopped";
        continue;
      }
      p = std::move(ready.front());
      ready.pop_front();
      cv.notify_all();
    }
    const PcFile& f = *todo[p.file];
    const std::string path = dir + "/" + f.path;
    if (!out) {
      out = std::fopen(path.c_str(), "wb");
      if (out) std::setvbuf(out, nullptr, _IONBF, 0);   // already written in whole parts
    }
    bool ok = out && std::fwrite(p.data.data(), 1, p.data.size(), out) == p.data.size();
    if (p.last || !ok) {
      if (out) ok = std::fclose(out) == 0 && ok;
      out = nullptr;
    }
    if (!ok) {
      result = "write " + path;
      break;
    }
    written += p.data.size();
    if (p.last) {
      finished++;
      std::fprintf(log, "%s\n", journal_line(f).c_str());
      if (now_ms() - flushed > 1000 && std::fflush(log) == 0) flushed = now_ms();
    }
    if (!progress(written, total)) result = "stopped";
  }
  {
    std::lock_guard<std::mutex> l(mu);
    stop = true;
    cv.notify_all();
  }
  pc.shutdown();
  net.join();
  if (out) std::fclose(out);
  if (log && std::fclose(log) != 0 && result.empty()) result = "write " + journal;
  return result;
}
