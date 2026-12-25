#include "cdn_http.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include "https.h"
#include "net.h"

namespace {
uint64_t ms_now() {
  return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
char low(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }
std::string trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t')) a++;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) b--;
  return s.substr(a, b - a);
}
size_t find_seq(const std::vector<uint8_t>& buf, size_t from, const char* seq) {
  const size_t n = std::strlen(seq);
  for (size_t i = from; i + n <= buf.size(); i++)
    if (std::memcmp(buf.data() + i, seq, n) == 0) return i;
  return std::string::npos;
}
constexpr size_t kMaxHeader = 64 * 1024;
}  // namespace

void KeepAlive::close() {
  if (t_) tls_free(t_);
  t_ = nullptr;
  if (sock_ != net::kBad) net::close(sock_);
  sock_ = net::kBad;
  uses_ = 0;
}

bool KeepAlive::send(const std::string& s) {
  return t_ ? tls_send(t_, s.data(), s.size()) : net::send_all(sock_, s.data(), s.size());
}

bool KeepAlive::fill(std::vector<uint8_t>& buf, int timeout_ms) {
  uint8_t tmp[16384];
  size_t n = t_ ? tls_recv(t_, tmp, sizeof tmp, timeout_ms) : net::recv_some(sock_, tmp, sizeof tmp, timeout_ms);
  if (!n) return false;
  buf.insert(buf.end(), tmp, tmp + n);
  return true;
}

int KeepAlive::get(const std::string& path, std::vector<uint8_t>& body, std::string& err, size_t max_body,
                   int timeout_ms, CdnTiming* timing) {
  CdnTiming t;
  bool retry = false;
  int st = attempt(path, body, err, max_body, timeout_ms, t, retry);
  if (st < 0 && retry) {   // the server may have closed the idle connection
    CdnTiming t2;
    st = attempt(path, body, err, max_body, timeout_ms, t2, retry);
    t2.http_ms += t.http_ms;
    t = t2;
  }
  if (timing) *timing = t;
  return st;
}

int KeepAlive::attempt(const std::string& path, std::vector<uint8_t>& body, std::string& err, size_t max_body,
                       int timeout_ms, CdnTiming& t, bool& retry) {
  body.clear();
  retry = false;
  // Readable while idle means closed by the server or stray bytes.
  if (sock_ != net::kBad && ((t_ && tls_pending(t_)) || net::readable(sock_, 0) || uses_ >= kMaxUses)) close();
  const bool reused = sock_ != net::kBad;
  t.reused = reused;
  if (!reused) {
    const uint64_t t0 = ms_now();
    sock_ = net::connect(host_.c_str(), port_, 15000);
    if (sock_ == net::kBad) {
      err = "no connection to " + host_ + " (" + net::last_error() + ")";
      return -1;
    }
    const uint64_t t1 = ms_now();
    t.connect_ms = uint32_t(t1 - t0);
    if (tls_) {
      t_ = tls_open(sock_, host_, err, timeout_ms);
      if (!t_) {
        close();
        return -1;
      }
      t.tls_ms = uint32_t(ms_now() - t1);
    }
    connections_++;
  }
  const uint64_t h0 = ms_now();
  auto fail = [&](const char* why) {
    close();
    body.clear();
    body.shrink_to_fit();
    err = why;
    t.http_ms = uint32_t(ms_now() - h0);
    return -1;
  };
  if (path.empty() || path[0] != '/' || path.find_first_of("\r\n ") != std::string::npos) return fail("invalid path");
  if (!send("GET " + path + " HTTP/1.1\r\nHost: " + host_ + "\r\nConnection: keep-alive\r\n\r\n")) {
    retry = reused;
    return fail("send failed");
  }
  std::vector<uint8_t> raw;
  size_t hend = std::string::npos;
  while (hend == std::string::npos) {
    if (!fill(raw, timeout_ms)) {
      retry = reused && raw.empty();
      return fail(raw.empty() ? "no response" : "header cut short");
    }
    hend = find_seq(raw, 0, "\r\n\r\n");
    if (hend == std::string::npos && raw.size() > kMaxHeader) return fail("header too large");
  }
  if (hend > kMaxHeader) return fail("header too large");
  const std::string head(raw.begin(), raw.begin() + long(hend));
  if (head.size() < 12 || head.compare(0, 7, "HTTP/1.") != 0 || (head[7] != '0' && head[7] != '1') || head[8] != ' ')
    return fail("invalid status line");
  int status = 0;
  for (int i = 9; i < 12; i++) {
    if (head[size_t(i)] < '0' || head[size_t(i)] > '9') return fail("invalid status line");
    status = status * 10 + (head[size_t(i)] - '0');
  }
  if (head.size() > 12 && head[12] != ' ' && head[12] != '\r') return fail("invalid status line");
  if (status < 200) return fail("1xx response");
  bool keep = head[7] == '1';
  bool chunked = false;
  long long clen = -1;
  size_t pos = head.find("\r\n");
  while (pos != std::string::npos) {
    size_t s = pos + 2, e = head.find("\r\n", s);
    std::string line = head.substr(s, e == std::string::npos ? std::string::npos : e - s);
    pos = e;
    size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    std::string name = trim(line.substr(0, colon)), value = trim(line.substr(colon + 1));
    for (char& c : name) c = low(c);
    for (char& c : value) c = low(c);
    if (name == "content-length") {
      if (value.empty() || value.size() > 15 || value.find_first_not_of("0123456789") != std::string::npos)
        return fail("invalid content-length");
      long long v = std::strtoll(value.c_str(), nullptr, 10);   // 15 digits can't overflow
      if (clen >= 0 && v != clen) return fail("repeated content-length");
      clen = v;
    } else if (name == "transfer-encoding") {
      if (value.find("chunked") != std::string::npos) chunked = true;
      else return fail("unknown transfer-encoding");
    } else if (name == "connection") {
      if (value.find("close") != std::string::npos) keep = false;
    }
  }
  raw.erase(raw.begin(), raw.begin() + long(hend + 4));
  if (status == 204 || status == 304) {
    if (!raw.empty()) keep = false;
  } else if (chunked) {
    size_t p = 0;
    for (;;) {
      size_t le;
      while ((le = find_seq(raw, p, "\r\n")) == std::string::npos) {
        if (raw.size() - p > 1024) return fail("invalid chunk size");
        if (!fill(raw, timeout_ms)) return fail("body cut short");
      }
      std::string sz_line(raw.begin() + long(p), raw.begin() + long(le));
      size_t semi = sz_line.find(';');
      if (semi != std::string::npos) sz_line.resize(semi);
      sz_line = trim(sz_line);
      if (sz_line.empty() || sz_line.size() > 8 || sz_line.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
        return fail("invalid chunk size");
      const size_t sz = size_t(std::strtoull(sz_line.c_str(), nullptr, 16));
      p = le + 2;
      if (!sz) break;
      if (sz > max_body - body.size()) return fail("response too large");
      while (raw.size() < p + sz + 2)
        if (!fill(raw, timeout_ms)) return fail("body cut short");
      if (raw[p + sz] != '\r' || raw[p + sz + 1] != '\n') return fail("chunk without CRLF");
      body.insert(body.end(), raw.begin() + long(p), raw.begin() + long(p + sz));
      p += sz + 2;
      if (p > 256 * 1024) {
        raw.erase(raw.begin(), raw.begin() + long(p));
        p = 0;
      }
    }
    size_t end;
    while ((end = (raw.size() >= p + 2 && raw[p] == '\r' && raw[p + 1] == '\n') ? p : find_seq(raw, p, "\r\n\r\n")) ==
           std::string::npos) {
      if (raw.size() - p > kMaxHeader) return fail("trailer too large");
      if (!fill(raw, timeout_ms)) return fail("body cut short");
    }
    const size_t stop = end == p ? p + 2 : end + 4;
    if (raw.size() > stop) keep = false;
  } else if (clen >= 0) {
    if (size_t(clen) > max_body) return fail("response too large");
    body.swap(raw);
    while (body.size() < size_t(clen))
      if (!fill(body, timeout_ms)) return fail("body cut short");
    if (body.size() > size_t(clen)) {
      body.resize(size_t(clen));
      keep = false;
    }
  } else {
    body.swap(raw);
    while (body.size() <= max_body && fill(body, timeout_ms)) {
    }
    if (body.size() > max_body) return fail("response too large");
    keep = false;
  }
  t.http_ms = uint32_t(ms_now() - h0);
  uses_++;
  if (!keep) close();
  return status;
}
