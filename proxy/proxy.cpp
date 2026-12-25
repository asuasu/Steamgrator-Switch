// Usage: steamgrator-proxy.exe [port] [--socks PORT] [--no-socks] [--library PORT] [--no-library] [--no-announce]
//                              [--steam-dir FOLDER] [--log] [--lang pt|en] [--allow-lan] [--allow-loopback]
//
// Must never be an open proxy: only local clients, and rules are checked on the resolved address.
// No C++ threads, so it builds with every MinGW flavour.
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <mstcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <conio.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "library.h"

namespace {

int g_http = 8080, g_socks = 1080, g_library = 8090, g_games = -1;
bool g_announce = true;
std::string g_steam_dir;
bool g_allow_loopback, g_allow_lan, g_pt, g_tty;
volatile LONG g_verbose, g_open;
volatile LONG64 g_bytes;

constexpr DWORD kHandshakeMs = 15000;
constexpr DWORD kHalfClosedMs = 60000;
constexpr LONG kMaxConnections = 1024;
constexpr int kFindPort = 8091;         // fixed, the console can't learn another one
constexpr size_t kMaxUdpDests = 20000, kUdpDestLog = 32;

const char* T(const char* pt, const char* en) { return g_pt ? pt : en; }

struct Lock {
  SRWLOCK* l;
  explicit Lock(SRWLOCK* s) : l(s) { AcquireSRWLockExclusive(l); }
  ~Lock() { ReleaseSRWLockExclusive(l); }
};
SRWLOCK g_out = SRWLOCK_INIT;
std::set<std::string> g_clients;

void log(const char* fmt, ...) {
  if (!g_verbose) return;
  char line[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  SYSTEMTIME t;
  GetLocalTime(&t);
  Lock l(&g_out);
  std::printf("\r%02d:%02d:%02d %s%s\n", t.wHour, t.wMinute, t.wSecond, line, g_tty ? "          " : "");
  std::fflush(stdout);
}

void seen(const std::string& ip) {
  Lock l(&g_out);
  if (g_clients.insert(ip).second && g_tty) {
    std::printf(T("\r  Conectado: %s                                                  \n",
                  "\r  Connected: %s                                                  \n"), ip.c_str());
    std::fflush(stdout);
  }
}

struct Addr {
  sockaddr_storage ss = {};
  int len = 0;
  const sockaddr* sa() const { return reinterpret_cast<const sockaddr*>(&ss); }
  sockaddr_in& v4() { return reinterpret_cast<sockaddr_in&>(ss); }
  sockaddr_in6& v6() { return reinterpret_cast<sockaddr_in6&>(ss); }
  int family() const { return ss.ss_family; }
};

Addr make4(uint32_t ip, int port) {   // network byte order
  Addr a;
  a.v4().sin_family = AF_INET;
  a.v4().sin_addr.s_addr = ip;
  a.v4().sin_port = htons(static_cast<u_short>(port));
  a.len = sizeof(sockaddr_in);
  return a;
}

std::string text(Addr a) {
  char s[INET6_ADDRSTRLEN] = "?";
  if (a.family() == AF_INET) inet_ntop(AF_INET, &a.v4().sin_addr, s, sizeof s);
  else inet_ntop(AF_INET6, &a.v6().sin6_addr, s, sizeof s);
  return s;
}

bool in4(uint32_t h, uint32_t net, int bits) { return (h >> (32 - bits)) == (net >> (32 - bits)); }   // host byte order
bool private4(uint32_t h) { return in4(h, 0x0A000000, 8) || in4(h, 0xAC100000, 12) || in4(h, 0xC0A80000, 16); }

bool client_ok(uint32_t net_ip) {
  const uint32_t h = ntohl(net_ip);
  return private4(h) || in4(h, 0x7F000000, 8) || in4(h, 0xA9FE0000, 16);
}

template <class F> void each_adapter(F f) {
  ULONG size = 32 * 1024;
  std::vector<char> buf;
  ULONG rc = ERROR_BUFFER_OVERFLOW;
  for (int i = 0; i < 4 && rc == ERROR_BUFFER_OVERFLOW; i++) {
    buf.resize(size);
    rc = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                              GAA_FLAG_SKIP_DNS_SERVER, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &size);
  }
  if (rc != NO_ERROR) return;
  for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()); a; a = a->Next) f(*a);
}

// Connecting to one of them is as good as loopback.
bool own_address(const std::string& ip) {
  static SRWLOCK lock = SRWLOCK_INIT;
  static std::set<std::string> own;
  static ULONGLONG at;
  Lock l(&lock);
  if (!at || GetTickCount64() - at > 5000) {
    own.clear();
    each_adapter([](IP_ADAPTER_ADDRESSES& a) {
      for (auto* u = a.FirstUnicastAddress; u; u = u->Next) {
        Addr x;
        if (u->Address.iSockaddrLength > static_cast<int>(sizeof x.ss)) continue;
        std::memcpy(&x.ss, u->Address.lpSockaddr, u->Address.iSockaddrLength);
        own.insert(text(x));
      }
    });
    at = GetTickCount64();
  }
  return own.count(ip) != 0;
}

// Null when allowed, else the reason.
const char* refused4(uint32_t net_ip) {
  const uint32_t h = ntohl(net_ip);
  if (in4(h, 0, 8) || in4(h, 0xE0000000, 4) || in4(h, 0xF0000000, 4)) return T("endereço inválido", "invalid address");
  if (in4(h, 0x7F000000, 8) || own_address(text(make4(net_ip, 0))))
    return g_allow_loopback ? nullptr : T("é este PC", "it is this PC");
  if (private4(h) || in4(h, 0xA9FE0000, 16) || in4(h, 0x64400000, 10))
    return g_allow_lan ? nullptr : T("é da rede local", "it is on the local network");
  return nullptr;
}

const char* refused(Addr a) {
  if (a.family() == AF_INET) return refused4(a.v4().sin_addr.s_addr);
  const uint8_t* b = a.v6().sin6_addr.s6_addr;
  static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF}, nat64[12] = {0, 0x64, 0xFF, 0x9B};
  uint32_t inner;
  std::memcpy(&inner, b + 12, 4);
  if (!std::memcmp(b, mapped, 12) || !std::memcmp(b, nat64, 12)) return refused4(inner);
  static const uint8_t zero[12] = {};
  if (b[0] == 0xFF) return T("endereço inválido", "invalid address");
  if (!std::memcmp(b, zero, 12) || own_address(text(a)))   // also the old IPv4-compatible form
    return g_allow_loopback ? nullptr : T("é este PC", "it is this PC");
  if ((b[0] & 0xFE) == 0xFC || (b[0] == 0xFE && b[1] >= 0x80)) return g_allow_lan ? nullptr : T("é da rede local", "it is on the local network");
  return nullptr;
}

bool name_ok(const std::string& h) {   // also keeps control characters out of the window
  if (h.empty() || h.size() > 255) return false;
  for (unsigned char c : h)
    if (c <= 0x20 || c >= 0x7F) return false;
  return true;
}

std::vector<Addr> resolve(const std::string& host, int port, bool only4) {
  std::vector<Addr> out;
  if (!name_ok(host)) return out;
  addrinfo hints = {}, *res = nullptr;
  hints.ai_family = only4 ? AF_INET : AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  char ps[16];
  std::snprintf(ps, sizeof ps, "%d", port);
  if (getaddrinfo(host.c_str(), ps, &hints, &res)) return out;
  for (int fam : {AF_INET, AF_INET6})
    for (addrinfo* i = res; i; i = i->ai_next)
      if (i->ai_family == fam) {
        Addr a;
        std::memcpy(&a.ss, i->ai_addr, i->ai_addrlen);
        a.len = static_cast<int>(i->ai_addrlen);
        out.push_back(a);
      }
  freeaddrinfo(res);
  return out;
}

struct Sock {   // non-blocking
  SOCKET s;
  explicit Sock(SOCKET x = INVALID_SOCKET) : s(x) {}
  Sock(const Sock&) = delete;
  Sock& operator=(const Sock&) = delete;
  ~Sock() { reset(); }
  void reset(SOCKET x = INVALID_SOCKET) {
    if (s != INVALID_SOCKET) closesocket(s);
    s = x;
  }
  bool ok() const { return s != INVALID_SOCKET; }
};

void tune(SOCKET s) {
  u_long nb = 1;
  ioctlsocket(s, FIONBIO, &nb);
  BOOL on = TRUE;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
  setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&on), sizeof on);   // the console may go to sleep
}

// Windows resets a socket closed right after the last send, and the peer loses those bytes.
void finish(SOCKET s) {
  if (shutdown(s, SD_SEND) && WSAGetLastError() != WSAENOTCONN) return;
  for (int i = 0; i < 300; i++) {
    DWORD version = 0, got = 0;
    TCP_INFO_v0 info = {};
    if (WSAIoctl(s, SIO_TCP_INFO, &version, sizeof version, &info, sizeof info, &got, nullptr, nullptr)) return;
    if (info.State != TCPSTATE_ESTABLISHED && info.State != TCPSTATE_CLOSE_WAIT && info.State != TCPSTATE_FIN_WAIT_1 &&
        info.State != TCPSTATE_CLOSING && info.State != TCPSTATE_LAST_ACK) return;
    Sleep(10);
  }
}

bool wait(SOCKET s, bool write, ULONGLONG deadline, bool* failed = nullptr) {
  const ULONGLONG now = GetTickCount64();
  if (now >= deadline) return false;
  const DWORD ms = static_cast<DWORD>(deadline - now);
  timeval tv = {static_cast<long>(ms / 1000), static_cast<long>(ms % 1000 * 1000)};
  fd_set f, e;
  FD_ZERO(&f);
  FD_SET(s, &f);
  FD_ZERO(&e);
  FD_SET(s, &e);
  if (select(0, write ? nullptr : &f, write ? &f : nullptr, write ? &e : nullptr, &tv) <= 0) return false;
  if (write && FD_ISSET(s, &e)) {
    if (failed) *failed = true;
    return false;
  }
  return true;
}

bool send_all(SOCKET s, const void* p, size_t n) {
  const char* c = static_cast<const char*>(p);
  const ULONGLONG deadline = GetTickCount64() + kHandshakeMs;
  while (n) {
    const int r = send(s, c, static_cast<int>(n), 0);
    if (r > 0) {
      c += r;
      n -= r;
    } else if (WSAGetLastError() != WSAEWOULDBLOCK || !wait(s, true, deadline)) {
      return false;
    }
  }
  return true;
}

bool read_exact(SOCKET s, void* p, size_t n, ULONGLONG deadline) {
  char* c = static_cast<char*>(p);
  while (n) {
    const int r = recv(s, c, static_cast<int>(n), 0);
    if (r > 0) {
      c += r;
      n -= r;
    } else if (r == 0 || WSAGetLastError() != WSAEWOULDBLOCK || !wait(s, false, deadline)) {
      return false;
    }
  }
  return true;
}

enum class Dial { Ok, NoName, Forbidden, Refused, Failed };

Dial dial(const std::vector<Addr>& addrs, Sock& out, Addr& used, const char*& why) {
  if (addrs.empty()) return Dial::NoName;
  const ULONGLONG deadline = GetTickCount64() + kHandshakeMs;
  Dial result = Dial::Forbidden;
  for (const Addr& a : addrs) {
    if (const char* r = refused(a)) {
      why = r;
      continue;
    }
    result = Dial::Failed;
    Sock s(socket(a.family(), SOCK_STREAM, IPPROTO_TCP));
    if (!s.ok()) continue;
    tune(s.s);
    bool failed = false;
    ULONGLONG until = GetTickCount64() + (addrs.size() > 1 ? 6000 : kHandshakeMs);
    if (until > deadline) until = deadline;
    if (connect(s.s, a.sa(), a.len) && (WSAGetLastError() != WSAEWOULDBLOCK || !wait(s.s, true, until, &failed))) {
      int err = 0, el = sizeof err;
      if (failed && !getsockopt(s.s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &el) && err == WSAECONNREFUSED)
        result = Dial::Refused;
      continue;
    }
    used = a;
    out.reset(s.s);
    s.s = INVALID_SOCKET;
    return Dial::Ok;
  }
  return result;
}

void tunnel(SOCKET a, SOCKET b) {
  struct Way {
    SOCKET from, to;
    std::vector<char> buf;
    size_t pos = 0, end = 0;
    bool eof = false;
  } w[2];
  w[0].from = w[1].to = a;
  w[1].from = w[0].to = b;
  for (Way& x : w) x.buf.resize(128 * 1024);
  while (!(w[0].eof && w[1].eof)) {
    fd_set r, wr;
    FD_ZERO(&r);
    FD_ZERO(&wr);
    for (Way& x : w) {
      if (x.eof) continue;
      if (x.pos < x.end) FD_SET(x.to, &wr);
      else FD_SET(x.from, &r);
    }
    timeval tv = {static_cast<long>(kHalfClosedMs / 1000), 0};
    const int n = select(0, &r, &wr, nullptr, w[0].eof || w[1].eof ? &tv : nullptr);
    if (n <= 0) return;
    for (Way& x : w) {
      if (x.eof) continue;
      if (x.pos == x.end && FD_ISSET(x.from, &r)) {
        const int got = recv(x.from, x.buf.data(), static_cast<int>(x.buf.size()), 0);
        if (got == 0) {
          x.eof = true;
          shutdown(x.to, SD_SEND);
          continue;
        }
        if (got < 0) {
          if (WSAGetLastError() == WSAEWOULDBLOCK) continue;
          return;
        }
        x.pos = 0;
        x.end = static_cast<size_t>(got);
        InterlockedExchangeAdd64(&g_bytes, got);
      }
      if (x.pos < x.end) {
        const int put = send(x.to, x.buf.data() + x.pos, static_cast<int>(x.end - x.pos), 0);
        if (put > 0) x.pos += static_cast<size_t>(put);
        else if (WSAGetLastError() != WSAEWOULDBLOCK) return;
      }
    }
  }
  finish(b);   // client_thread finishes a
}

void http_client(SOCKET c, const std::string& peer) {
  const ULONGLONG deadline = GetTickCount64() + kHandshakeMs;
  std::string head;
  size_t end;
  while ((end = head.find("\r\n\r\n")) == std::string::npos) {
    char buf[4096];
    const int r = recv(c, buf, sizeof buf, 0);
    if (r > 0) {
      head.append(buf, static_cast<size_t>(r));
      if (head.size() > 8192) return;
    } else if (r == 0 || WSAGetLastError() != WSAEWOULDBLOCK || !wait(c, false, deadline)) {
      if (!head.empty()) log(T("%s: pedido incompleto (%d bytes)", "%s: incomplete request (%d bytes)"), peer.c_str(), static_cast<int>(head.size()));
      return;
    }
  }
  const std::string rest = head.substr(end + 4);
  const std::string line = head.substr(0, head.find("\r\n"));
  const size_t s1 = line.find(' '), s2 = s1 == std::string::npos ? s1 : line.find(' ', s1 + 1);
  std::string target = s2 == std::string::npos ? "" : line.substr(s1 + 1, s2 - s1 - 1), host;
  const size_t colon = target.rfind(':');
  int port = 0;
  if (colon != std::string::npos) {
    host = target.substr(0, colon);
    const std::string p = target.substr(colon + 1);
    if (!p.empty() && p.size() <= 5 && p.find_first_not_of("0123456789") == std::string::npos) port = std::atoi(p.c_str());
    if (host.size() > 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
  }
  auto answer = [&](const char* status) { send_all(c, status, std::strlen(status)); };
  static const char k403[] = "HTTP/1.1 403 Forbidden\r\n\r\n", k502[] = "HTTP/1.1 502 Bad Gateway\r\n\r\n";
  if (line.compare(0, 8, "CONNECT ") || !name_ok(host) || !(port == 80 || port == 443 || (port >= 27000 && port <= 27100))) {
    log(T("%s: recusado: só CONNECT nas portas do Steam", "%s: refused: only CONNECT to Steam's ports"), peer.c_str());
    return answer(k403);
  }
  Sock up;
  Addr used;
  const char* why = "";
  switch (dial(resolve(host, port, false), up, used, why)) {
    case Dial::Ok: break;
    case Dial::Forbidden:
      log(T("%s -> %s:%d recusado: %s", "%s -> %s:%d refused: %s"), peer.c_str(), host.c_str(), port, why);
      return answer(k403);
    default:
      log(T("%s -> %s:%d falhou", "%s -> %s:%d failed"), peer.c_str(), host.c_str(), port);
      return answer(k502);
  }
  log("%s -> %s:%d", peer.c_str(), host.c_str(), port);
  static const char k200[] = "HTTP/1.1 200 Connection established\r\n\r\n";
  if (!send_all(c, k200, sizeof k200 - 1) || !send_all(up.s, rest.data(), rest.size())) return;
  tunnel(c, up.s);
}

bool socks_reply(SOCKET c, int rep, uint32_t ip = 0, u_short net_port = 0) {
  char r[10] = {5, static_cast<char>(rep), 0, 1};
  std::memcpy(r + 4, &ip, 4);
  std::memcpy(r + 8, &net_port, 2);
  return send_all(c, r, sizeof r);
}

void udp_associate(SOCKET c, const std::string& peer, uint32_t peer_ip, int client_port) {
  Addr local;
  local.len = sizeof local.ss;
  getsockname(c, reinterpret_cast<sockaddr*>(&local.ss), &local.len);
  local.v4().sin_port = 0;
  Sock u(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
  if (!u.ok() || bind(u.s, local.sa(), local.len) || getsockname(u.s, reinterpret_cast<sockaddr*>(&local.ss), &local.len)) {
    socks_reply(c, 1);
    return;
  }
  u_long nb = 1;
  ioctlsocket(u.s, FIONBIO, &nb);
  int size = 1 << 20;
  setsockopt(u.s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&size), sizeof size);
  BOOL off = FALSE;   // one unreachable destination must not break the others
  DWORD got;
  WSAIoctl(u.s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
  log("%s udp: %s", peer.c_str(), T("aberto", "open"));
  if (!socks_reply(c, 0, local.v4().sin_addr.s_addr, local.v4().sin_port)) return;

  u_short client = htons(static_cast<u_short>(client_port));   // 0: learned from the first datagram
  std::set<uint64_t> dests;   // only accept answers from where the client sent to
  std::map<std::string, uint32_t> names;
  std::vector<char> buf(10 + 65536);
  size_t logged = 0;
  for (;;) {
    fd_set r;
    FD_ZERO(&r);
    FD_SET(c, &r);
    FD_SET(u.s, &r);
    if (select(0, &r, nullptr, nullptr, nullptr) <= 0) return;
    if (FD_ISSET(c, &r)) {   // the association lives as long as this connection
      char skip[256];
      const int n = recv(c, skip, sizeof skip, 0);
      if (n == 0 || (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK)) break;
    }
    if (!FD_ISSET(u.s, &r)) continue;
    sockaddr_in from = {};
    int fl = sizeof from;
    char* d = buf.data() + 10;   // room for the answer's header
    const int n = recvfrom(u.s, d, 65536, 0, reinterpret_cast<sockaddr*>(&from), &fl);
    if (n < 0) continue;
    if (from.sin_addr.s_addr == peer_ip && (!client || client == from.sin_port)) {
      client = from.sin_port;
      const uint8_t* q = reinterpret_cast<const uint8_t*>(d);
      if (n < 10 || q[2]) continue;   // fragments are not supported
      uint32_t ip;
      u_short port;
      int skip;
      if (q[3] == 1) {
        std::memcpy(&ip, q + 4, 4);
        skip = 10;
      } else if (q[3] == 3 && n >= 7 + q[4]) {
        const std::string host(d + 5, q[4]);
        auto it = names.find(host);
        if (it == names.end()) {
          std::vector<Addr> a = resolve(host, 0, true);
          if (a.empty()) continue;
          if (names.size() > 256) names.clear();
          it = names.emplace(host, a[0].v4().sin_addr.s_addr).first;
        }
        ip = it->second;
        skip = 7 + q[4];
      } else {
        continue;
      }
      std::memcpy(&port, q + skip - 2, 2);
      const uint64_t key = static_cast<uint64_t>(ip) << 16 | port;
      if (!dests.count(key)) {
        const char* why = refused4(ip);
        const std::string t = text(make4(ip, 0));
        if (logged++ < kUdpDestLog) log("%s udp -> %s:%d%s%s", peer.c_str(), t.c_str(), ntohs(port), why ? " X " : "", why ? why : "");
        if (why) continue;
        if (dests.size() >= kMaxUdpDests) dests.clear();
        dests.insert(key);
      }
      Addr to = make4(ip, ntohs(port));
      sendto(u.s, d + skip, n - skip, 0, to.sa(), to.len);
      InterlockedExchangeAdd64(&g_bytes, n - skip);
    } else if (client && dests.count(static_cast<uint64_t>(from.sin_addr.s_addr) << 16 | from.sin_port)) {
      char* h = buf.data();
      h[0] = h[1] = h[2] = 0;
      h[3] = 1;
      std::memcpy(h + 4, &from.sin_addr.s_addr, 4);
      std::memcpy(h + 8, &from.sin_port, 2);
      Addr to = make4(peer_ip, ntohs(client));
      sendto(u.s, h, n + 10, 0, to.sa(), to.len);
      InterlockedExchangeAdd64(&g_bytes, n);
    }
  }
  log("%s udp: %s", peer.c_str(), T("fechado", "closed"));
}

void socks_client(SOCKET c, const std::string& peer, uint32_t peer_ip) {
  const ULONGLONG deadline = GetTickCount64() + kHandshakeMs;
  uint8_t h[4], methods[255];
  if (!read_exact(c, h, 2, deadline) || h[0] != 5 || !read_exact(c, methods, h[1], deadline)) return;
  if (!std::memchr(methods, 0, h[1])) {
    send_all(c, "\x05\xFF", 2);
    return;
  }
  if (!send_all(c, "\x05\x00", 2) || !read_exact(c, h, 4, deadline) || h[0] != 5) return;
  std::vector<Addr> addrs;
  std::string host;
  uint8_t raw[256], pb[2];
  Addr lit;
  if (h[3] == 1) {
    if (!read_exact(c, raw, 4, deadline)) return;
    lit = make4(0, 0);
    std::memcpy(&lit.v4().sin_addr, raw, 4);
  } else if (h[3] == 4) {
    if (!read_exact(c, raw, 16, deadline)) return;
    lit.v6().sin6_family = AF_INET6;
    std::memcpy(&lit.v6().sin6_addr, raw, 16);
    lit.len = sizeof(sockaddr_in6);
  } else if (h[3] == 3) {
    if (!read_exact(c, raw, 1, deadline)) return;
    const size_t n = raw[0];
    if (!read_exact(c, raw, n, deadline)) return;
    host.assign(reinterpret_cast<char*>(raw), n);
  } else {
    socks_reply(c, 8);
    return;
  }
  if (!read_exact(c, pb, 2, deadline)) return;
  const int port = pb[0] << 8 | pb[1];
  if (lit.len) {
    host = text(lit);
    if (lit.family() == AF_INET) lit.v4().sin_port = htons(static_cast<u_short>(port));
    else lit.v6().sin6_port = htons(static_cast<u_short>(port));
  } else if (!name_ok(host)) {
    socks_reply(c, 4);
    return;
  }

  if (h[1] == 3) return udp_associate(c, peer, peer_ip, port);
  if (h[1] != 1 && h[1] != 0xF0) {
    socks_reply(c, 7);
    return;
  }
  if (lit.len) addrs.push_back(lit);
  else addrs = resolve(host, port, true);

  if (h[1] == 0xF0) {   // Tor's RESOLVE extension
    if (addrs.empty() || addrs[0].family() != AF_INET) {
      log(T("%s nome %s: não encontrado", "%s name %s: not found"), peer.c_str(), host.c_str());
      socks_reply(c, 4);
      return;
    }
    log(T("%s nome %s = %s", "%s name %s = %s"), peer.c_str(), host.c_str(), text(addrs[0]).c_str());
    socks_reply(c, 0, addrs[0].v4().sin_addr.s_addr);
    return;
  }
  Sock up;
  Addr used;
  const char* why = "";
  const Dial d = dial(addrs, up, used, why);
  if (d != Dial::Ok) {
    log(T("%s tcp -> %s:%d falhou%s%s", "%s tcp -> %s:%d failed%s%s"), peer.c_str(), host.c_str(), port, *why ? ": " : "", why);
    socks_reply(c, d == Dial::Forbidden ? 2 : d == Dial::Refused ? 5 : 4);
    return;
  }
  log("%s tcp -> %s:%d", peer.c_str(), host.c_str(), port);
  Addr bound;
  bound.len = sizeof bound.ss;
  getsockname(up.s, reinterpret_cast<sockaddr*>(&bound.ss), &bound.len);
  const bool is4 = bound.family() == AF_INET;
  if (socks_reply(c, 0, is4 ? bound.v4().sin_addr.s_addr : 0, is4 ? bound.v4().sin_port : 0)) tunnel(c, up.s);
}

struct Client {
  Sock s;
  sockaddr_in from;
  bool socks;
};

DWORD WINAPI client_thread(void* arg) {
  {
    std::unique_ptr<Client> c(static_cast<Client*>(arg));
    const std::string peer = text(make4(c->from.sin_addr.s_addr, 0));
    if (!client_ok(c->from.sin_addr.s_addr)) {
      log(T("%s: recusado: não é da rede local", "%s: refused: not on a local network"), peer.c_str());
    } else {
      tune(c->s.s);
      seen(peer);
      if (c->socks) socks_client(c->s.s, peer, c->from.sin_addr.s_addr);
      else http_client(c->s.s, peer);
      finish(c->s.s);
    }
  }
  InterlockedDecrement(&g_open);
  return 0;
}

struct Listener {
  SOCKET s;
  bool socks;
};

DWORD WINAPI accept_thread(void* arg) {
  const Listener l = *static_cast<Listener*>(arg);
  for (;;) {
    sockaddr_in from = {};
    int n = sizeof from;
    const SOCKET c = accept(l.s, reinterpret_cast<sockaddr*>(&from), &n);
    if (c == INVALID_SOCKET) {
      Sleep(50);
      continue;
    }
    auto* cl = new Client{Sock(c), from, l.socks};
    HANDLE t = nullptr;
    if (InterlockedIncrement(&g_open) <= kMaxConnections)
      t = CreateThread(nullptr, 512 * 1024, client_thread, cl, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (t) {
      CloseHandle(t);
    } else {
      InterlockedDecrement(&g_open);
      delete cl;
    }
  }
}

// Exclusive, or another program could silently take some of the connections.
SOCKET listen_on(int port) {
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return s;
  BOOL on = TRUE;
  setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof on);
  Addr a = make4(INADDR_ANY, port);
  if (bind(s, a.sa(), a.len) || listen(s, SOMAXCONN)) {
    closesocket(s);
    return INVALID_SOCKET;
  }
  return s;
}

std::string port_owner(int port) {
  DWORD size = 0;
  GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
  std::vector<char> buf(size + 4096);
  size = static_cast<DWORD>(buf.size());
  if (GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0)) return "";
  auto* t = reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(buf.data());
  for (DWORD i = 0; i < t->dwNumEntries; i++) {
    if (ntohs(static_cast<u_short>(t->table[i].dwLocalPort)) != port) continue;
    std::string name;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, t->table[i].dwOwningPid)) {
      wchar_t path[MAX_PATH];
      DWORD n = MAX_PATH;
      if (QueryFullProcessImageNameW(p, 0, path, &n)) {
        const wchar_t* base = wcsrchr(path, L'\\');
        char u[MAX_PATH * 3] = {};
        WideCharToMultiByte(CP_UTF8, 0, base ? base + 1 : path, -1, u, sizeof u, nullptr, nullptr);
        name = u;
      }
      CloseHandle(p);
    }
    return name;
  }
  return "";
}

std::string announcement() {
  wchar_t w[MAX_COMPUTERNAME_LENGTH + 1] = L"";
  DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
  GetComputerNameW(w, &n);
  char name[MAX_COMPUTERNAME_LENGTH * 3 + 1] = "";
  WideCharToMultiByte(CP_UTF8, 0, w, -1, name, sizeof name, nullptr, nullptr);
  char t[256];
  std::snprintf(t, sizeof t, "SGPROXY 1 http=%d socks=%d lib=%d name=%s", g_http, g_socks, g_library, name);
  return t;
}

DWORD WINAPI find_thread(void*) {
  Sock s(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
  Addr any = make4(INADDR_ANY, kFindPort);
  BOOL on = TRUE, off = FALSE;
  setsockopt(s.s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof on);
  DWORD got;
  WSAIoctl(s.s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
  if (!s.ok() || bind(s.s, any.sa(), any.len)) {
    log(T("anúncio: a porta UDP %d está em uso", "announce: UDP port %d is in use"), kFindPort);
    return 0;
  }
  const std::string answer = announcement();
  for (;;) {
    char buf[256];
    sockaddr_in from = {};
    int fl = sizeof from;
    const int n = recvfrom(s.s, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &fl);
    if (n < 0) {
      Sleep(20);
      continue;
    }
    if (n < 8 || std::memcmp(buf, "SGFIND 1", 8) || !client_ok(from.sin_addr.s_addr)) continue;
    sendto(s.s, answer.data(), static_cast<int>(answer.size()), 0, reinterpret_cast<sockaddr*>(&from), fl);
  }
}

DWORD WINAPI announce_thread(void*) {
  const std::string text = announcement();
  for (;; Sleep(4000)) {
    each_adapter([&](IP_ADAPTER_ADDRESSES& a) {
      if (a.OperStatus != IfOperStatusUp || a.IfType == IF_TYPE_SOFTWARE_LOOPBACK || a.IfType == IF_TYPE_TUNNEL) return;
      for (auto* u = a.FirstUnicastAddress; u; u = u->Next) {
        if (u->Address.lpSockaddr->sa_family != AF_INET || u->OnLinkPrefixLength < 8 || u->OnLinkPrefixLength > 30) continue;
        const uint32_t ip = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr;
        if (!private4(ntohl(ip))) continue;
        Sock s(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
        BOOL on = TRUE;
        setsockopt(s.s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof on);
        const Addr me = make4(ip, 0), all = make4(htonl(ntohl(ip) | (0xFFFFFFFFu >> u->OnLinkPrefixLength)), kFindPort);
        if (s.ok() && !bind(s.s, me.sa(), me.len)) sendto(s.s, text.data(), static_cast<int>(text.size()), 0, all.sa(), all.len);
      }
    });
  }
}

// Real adapters with a gateway go before VPNs and virtual ones.
std::vector<std::string> lan_addresses() {
  std::map<int, std::vector<std::string>> by;
  uint32_t route = 0;   // a UDP connect sends nothing, it only picks the route
  Sock s(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
  Addr out = make4(htonl(0x08080808), 53), me;
  me.len = sizeof me.ss;
  if (s.ok() && !connect(s.s, out.sa(), out.len) && !getsockname(s.s, reinterpret_cast<sockaddr*>(&me.ss), &me.len))
    route = me.v4().sin_addr.s_addr;
  each_adapter([&](IP_ADAPTER_ADDRESSES& a) {
    if (a.OperStatus != IfOperStatusUp || a.IfType == IF_TYPE_SOFTWARE_LOOPBACK || a.IfType == IF_TYPE_TUNNEL) return;
    std::wstring d = std::wstring(a.Description) + L" " + a.FriendlyName;
    for (wchar_t& c : d) c = static_cast<wchar_t>(towlower(c));
    bool fake = a.IfType != IF_TYPE_ETHERNET_CSMACD && a.IfType != IF_TYPE_IEEE80211;
    for (const wchar_t* w : {L"virtual", L"hyper-v", L"vmware", L"vpn", L"tap-", L"wireguard", L"wintun", L"zerotier", L"tailscale", L"hamachi", L"radmin", L"warp"})
      if (d.find(w) != std::wstring::npos) fake = true;
    for (auto* u = a.FirstUnicastAddress; u; u = u->Next) {
      if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
      const uint32_t ip = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr;
      if (!private4(ntohl(ip)) || (fake && !a.FirstGatewayAddress)) continue;
      by[(fake ? 4 : 0) + (a.FirstGatewayAddress ? 0 : 2) + (ip == route ? 0 : 1)].push_back(text(make4(ip, 0)));
    }
  });
  std::vector<std::string> v;
  for (auto& k : by) v.insert(v.end(), k.second.begin(), k.second.end());
  return v;
}

[[noreturn]] void leave(int code) {
  if (g_tty) {
    std::printf("%s", T("\n  Aperte qualquer tecla para fechar.\n", "\n  Press any key to close.\n"));
    std::fflush(stdout);
    _getch();
  }
  std::fflush(stdout);
  ExitProcess(static_cast<UINT>(code));
}

SOCKET open_port(int port) {
  const SOCKET s = listen_on(port);
  if (s != INVALID_SOCKET) return s;
  const std::string who = port_owner(port);
  std::printf(T("\n  Não deu para abrir a porta %d: ela já está em uso", "\n  Could not open port %d: it is already in use"), port);
  if (!who.empty()) std::printf(T(" por \"%s\"", " by \"%s\""), who.c_str());
  std::printf(".\n");
  std::printf("%s", T("  Se o Steamgrator Proxy já estiver aberto em outra janela, use aquela.\n"
                      "  Se for outro programa, feche-o e abra este de novo.\n",
                      "  If Steamgrator Proxy is already open in another window, use that one.\n"
                      "  If it is another program, close it and open this one again.\n"));
  leave(1);
}

void save_proxy_txt(const std::string& line) {
  wchar_t path[1024];
  const DWORD n = GetModuleFileNameW(nullptr, path, 900);
  wchar_t* base = n ? wcsrchr(path, L'\\') : nullptr;
  if (!base) return;
  wcscpy(base + 1, L"proxy.txt");
  FILE* f = _wfopen(path, L"wb");
  const bool ok = f && std::fprintf(f, "%s\n", line.c_str()) > 0;
  if (f) std::fclose(f);
  {
    Lock l(&g_out);
    std::printf("\r  %s                              \n", ok
      ? T("proxy.txt criado. Copie-o para a pasta \"steamgrator\" do cartão SD.", "proxy.txt created. Copy it to the \"steamgrator\" folder of the SD card.")
      : T("Não deu para criar o proxy.txt nesta pasta.", "Could not create proxy.txt in this folder."));
    std::fflush(stdout);
  }
  if (ok) ShellExecuteW(nullptr, L"open", L"explorer.exe", (std::wstring(L"/select,\"") + path + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
}

void welcome(const std::vector<std::string>& ips) {
  const std::string ip = ips.empty() ? "?" : ips[0];
  std::printf("%s", T("\n  STEAMGRATOR PROXY\n  Leva o console até o Steam pela internet deste PC. Deixe esta janela aberta.\n\n",
                "\n  STEAMGRATOR PROXY\n  Takes the console to Steam through this PC's Internet. Keep this window open.\n\n"));
  if (ips.empty()) {
    std::printf("%s", T("  ATENÇÃO: este PC não está em nenhuma rede local. Conecte-o ao mesmo roteador do\n  console e abra o programa de novo.\n\n",
                        "  WARNING: this PC is on no local network. Connect it to the console's router and\n  open the program again.\n\n"));
  } else {
    std::printf(T("      IP deste PC:  %s\n      Porta:        %d\n\n", "      This PC's IP:  %s\n      Port:          %d\n\n"), ip.c_str(), g_http);
    if (g_announce)
      std::printf("%s", T("  O console na mesma rede encontra este PC sozinho. Se não encontrar, aperte S.\n",
                          "  A console on the same network finds this PC by itself. If it does not, press S.\n"));
    else
      std::printf(T("  No cartão SD do console, o arquivo steamgrator/proxy.txt deve ter só esta linha:\n      %s:%d\n",
                    "  On the console's SD card, the file steamgrator/proxy.txt must have just this line:\n      %s:%d\n"), ip.c_str(), g_http);
    if (!g_library)
      std::printf("%s", T("  Jogos deste PC: não oferecidos ao console (--no-library).\n\n", "  This PC's games: not offered to the console (--no-library).\n\n"));
    else if (g_games < 0)
      std::printf("%s", T("  Jogos deste PC: o Steam não foi encontrado.\n\n", "  This PC's games: Steam was not found.\n\n"));
    else
      std::printf(T("  Jogos do Steam neste PC: %d. O console pode copiá-los ou jogar com os arquivos daqui.\n\n",
                    "  Steam games on this PC: %d. The console can copy them, or play with the files here.\n\n"), g_games);
    if (ips.size() > 1) {
      std::printf("%s", T("  Se não conectar, este PC também tem: ", "  If it does not connect, this PC also has: "));
      for (size_t i = 1; i < ips.size(); i++) std::printf("%s%s", i > 1 ? ", " : "", ips[i].c_str());
      std::printf("\n\n");
    }
  }
  std::printf("%s", T(
      "  FIREWALL: na primeira vez o Windows pergunta se este programa pode usar a rede.\n"
      "  Marque \"Redes privadas\" e clique em Permitir. Sem isso o console não conecta.\n"
      "  Se já clicou em Cancelar: Segurança do Windows > Firewall > Permitir um aplicativo.\n"
      "  Em rede pública (hotel, café), não use este programa.\n\n",
      "  FIREWALL: the first time, Windows asks whether this program may use the network.\n"
      "  Tick \"Private networks\" and click Allow. Without it the console cannot connect.\n"
      "  If you clicked Cancel: Windows Security > Firewall > Allow an app.\n"
      "  Do not use this program on a public network (hotel, cafe).\n\n"));
  if (g_tty)
    std::printf("%s", T("  [S] criar o proxy.txt    [L] mostrar as conexões    Para parar, feche a janela.\n\n",
                        "  [S] create proxy.txt     [L] show the connections   To stop, close the window.\n\n"));
  std::fflush(stdout);
}

void parse_args(int argc, char** argv) {
  auto port = [&](const char* s) {
    const int p = s ? std::atoi(s) : 0;
    if (p >= 1 && p <= 65535) return p;
    std::printf("steamgrator-proxy.exe [port] [--socks PORT] [--no-socks] [--library PORT] [--no-library]\n"
                "                      [--no-announce] [--steam-dir FOLDER] [--log] [--lang pt|en] [--allow-lan] [--allow-loopback]\n");
    ExitProcess(2);
  };
  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    if (a == "--socks") g_socks = port(++i < argc ? argv[i] : nullptr);
    else if (a == "--no-socks") g_socks = 0;
    else if (a == "--library") g_library = port(++i < argc ? argv[i] : nullptr);
    else if (a == "--no-library") g_library = 0;
    else if (a == "--no-announce") g_announce = false;
    else if (a == "--steam-dir") g_steam_dir = ++i < argc ? argv[i] : "";
    else if (a == "--allow-loopback") g_allow_loopback = true;
    else if (a == "--allow-lan") g_allow_lan = true;
    else if (a == "--log") g_verbose = 1;
    else if (a == "--lang") g_pt = ++i < argc && !std::strncmp(argv[i], "pt", 2);
    else g_http = port(a.c_str());
  }
}

}  // namespace

int main(int argc, char** argv) {
  SetConsoleOutputCP(CP_UTF8);
  const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
  DWORD mode;
  g_tty = GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode) && GetConsoleMode(in, &mode);
  if (g_tty) SetConsoleMode(in, (mode & ~ENABLE_QUICK_EDIT_MODE) | ENABLE_EXTENDED_FLAGS);   // a click would freeze the output
  else g_verbose = 1;
  parse_args(argc, argv);

  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa)) return 1;
  const std::vector<std::string> ips = lan_addresses();
  const std::string line = (ips.empty() ? std::string("?") : ips[0]) + ":" + std::to_string(g_http);
  static Listener l[2];
  int n = 0;
  l[n++] = {open_port(g_http), false};
  if (g_socks) l[n++] = {open_port(g_socks), true};
  if (g_library) {
    const SOCKET s = open_port(g_library);
    g_games = library_scan(g_steam_dir);
    library_serve(s, {client_ok, seen, log, [](long long b) { InterlockedExchangeAdd64(&g_bytes, b); }});
  }
  if (g_announce) {
    CloseHandle(CreateThread(nullptr, 0, find_thread, nullptr, 0, nullptr));
    CloseHandle(CreateThread(nullptr, 0, announce_thread, nullptr, 0, nullptr));
  }
  SetConsoleTitleA(("Steamgrator Proxy - " + line).c_str());
  welcome(ips);
  for (int i = 0; i < n; i++) CloseHandle(CreateThread(nullptr, 0, accept_thread, &l[i], 0, nullptr));

  for (LONG64 last = 0;;) {
    Sleep(500);
    if (!g_tty) continue;
    while (_kbhit()) {
      const int k = _getch();
      if ((k == 's' || k == 'S') && !ips.empty()) save_proxy_txt(line);
      if (k == 'l' || k == 'L') InterlockedXor(&g_verbose, 1);
    }
    const LONG64 now = InterlockedExchangeAdd64(&g_bytes, 0);
    Lock lock(&g_out);
    std::printf(T("\r  Conexões abertas: %ld   Transferido: %.1f MB   Agora: %.1f MB/s        ",
                  "\r  Open connections: %ld   Transferred: %.1f MB   Now: %.1f MB/s        "),
                static_cast<long>(g_open), now / 1e6, (now - last) * 2 / 1e6);
    std::fflush(stdout);
    last = now;
  }
}
