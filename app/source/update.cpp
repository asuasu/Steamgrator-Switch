#include "update.h"
#include <zlib.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <sys/stat.h>
#include "https.h"
#include "mbedtls/sha256.h"
#include "modules.h"
#include "net.h"
#include "settings.h"
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <dirent.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif

namespace upd {
namespace {

std::string trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
  return s.substr(a, b - a);
}
std::string lower(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  return s;
}
bool starts(const std::string& s, const char* p) { return s.compare(0, std::strlen(p), p) == 0; }
bool ends(const std::string& s, const char* p) {
  const size_t n = std::strlen(p);
  return s.size() >= n && s.compare(s.size() - n, n, p) == 0;
}
bool parse_u64(const std::string& s, uint64_t& v) {
  if (s.empty() || s.size() > 18 || s.find_first_not_of("0123456789") != std::string::npos) return false;
  v = std::strtoull(s.c_str(), nullptr, 10);
  return true;
}

}  // namespace

bool parse_ver(const std::string& in, Ver& v) {
  const std::string s = trim(in);
  uint64_t n[3] = {0, 0, 0};
  size_t pos = 0;
  for (int i = 0;; i++) {
    const size_t dot = s.find('.', pos);
    if (i == 3 || !parse_u64(s.substr(pos, dot == std::string::npos ? dot : dot - pos), n[i]) || n[i] > 100000) return false;
    if (dot == std::string::npos) break;
    pos = dot + 1;
  }
  v.major = int(n[0]);
  v.sub = int(n[1]);
  v.fix = int(n[2]);
  return true;
}
std::string ver_str(const Ver& v) {
  if (!v.ok()) return "?";
  return std::to_string(v.major) + "." + std::to_string(v.sub) + (v.fix ? "." + std::to_string(v.fix) : "");
}
int ver_cmp(const Ver& a, const Ver& b) {
  if (a.major != b.major) return a.major < b.major ? -1 : 1;
  if (a.sub != b.sub) return a.sub < b.sub ? -1 : 1;
  if (a.fix != b.fix) return a.fix < b.fix ? -1 : 1;
  return 0;
}

bool parse_manifest(const std::string& text, Manifest& m, std::string& err) {
  m = Manifest();
  std::string section;
  Package* cur = nullptr;
  bool have_main = false;
  size_t pos = 0;
  int lineno = 0;
  auto bad = [&](const std::string& why) {
    err = "line " + std::to_string(lineno) + ": " + why;
    return false;
  };
  while (pos <= text.size()) {
    size_t e = text.find('\n', pos);
    if (e == std::string::npos) e = text.size();
    std::string line = trim(text.substr(pos, e - pos));
    pos = e + 1;
    lineno++;
    if (lineno == 1 && line.size() >= 3 && (uint8_t)line[0] == 0xEF && (uint8_t)line[1] == 0xBB && (uint8_t)line[2] == 0xBF)
      line = trim(line.substr(3));   // UTF-8 BOM
    if (line.empty() || line[0] == ';' || line[0] == '#') continue;
    if (line[0] == '[') {
      if (line.back() != ']') return bad("section without ]");
      section = lower(trim(line.substr(1, line.size() - 2)));
      cur = nullptr;
      if (section == "steamgrator") {
        have_main = true;
        continue;
      }
      Ver v;
      if (!parse_ver(section, v)) return bad("unknown section [" + section + "]");
      if (section.find('.') == std::string::npos) {
        if (m.fulls.count(v.major)) return bad("repeated section [" + section + "]");
        cur = &m.fulls[v.major];
        cur->full = true;
        cur->ver = v;
      } else {
        if (v.sub == 0 && v.fix == 0) return bad("[" + section + "]: X.0 is the full package, section [" + std::to_string(v.major) + "]");
        if (m.diffs.count(v)) return bad("repeated section [" + section + "]");
        cur = &m.diffs[v];
        cur->ver = cur->from = v;
        (v.fix ? cur->from.fix : cur->from.sub)--;
      }
      continue;
    }
    const size_t eq = line.find('=');
    if (eq == std::string::npos) return bad("expected key = value");
    const std::string key = lower(trim(line.substr(0, eq)));
    std::string val = trim(line.substr(eq + 1));
    if (section == "steamgrator") {
      if (key == "latest") {
        if (!parse_ver(val, m.latest)) return bad("invalid latest: " + val);
      } else if (key == "notes") {
        m.notes = val;
      }   // newer manifests may add keys
      continue;
    }
    if (!cur) return bad("key outside a section");
    if (key == "url") cur->url = val;
    else if (key == "alt") cur->alt = val;
    else if (key == "sha256") {
      val = lower(val);
      if (val.size() != 64 || val.find_first_not_of("0123456789abcdef") != std::string::npos) return bad("invalid sha256");
      cur->sha256 = val;
    } else if (key == "size") {
      if (!parse_u64(val, cur->size) || !cur->size) return bad("invalid size");
    } else if (key == "notes") {
      cur->notes = val;
    } else if (key == "version" && cur->full) {
      Ver v;
      if (!parse_ver(val, v) || v.major != cur->ver.major) return bad("invalid version in [" + section + "]");
      cur->ver = v;
    } else if (key == "from" && !cur->full) {
      Ver v;
      if (!parse_ver(val, v) || v.major != cur->ver.major || ver_cmp(v, cur->ver) >= 0) return bad("invalid from in [" + section + "]");
      cur->from = v;
    }
  }
  if (!have_main) return bad("the [steamgrator] section is missing");
  if (!m.latest.ok()) return bad("latest is missing in [steamgrator]");
  auto check = [&](const Package& p) {
    if (p.url.empty() && p.alt.empty()) return "package " + ver_str(p.ver) + ": no url";
    if (p.sha256.empty()) return "package " + ver_str(p.ver) + ": no sha256";
    if (!p.size) return "package " + ver_str(p.ver) + ": no size";
    return std::string();
  };
  for (auto& f : m.fulls)
    if (!(err = check(f.second)).empty()) return false;
  for (auto& d : m.diffs)
    if (!(err = check(d.second)).empty()) return false;
  return true;
}

bool make_plan(const Manifest& m, const Ver& installed, std::vector<Package>& steps, std::string& err) {
  steps.clear();
  if (installed.ok() && ver_cmp(installed, m.latest) >= 0) return true;
  Ver at = installed;
  if (!installed.ok() || installed.major != m.latest.major) {
    auto it = m.fulls.find(m.latest.major);
    if (it == m.fulls.end()) {
      err = "the manifest has no full package of version " + std::to_string(m.latest.major);
      return false;
    }
    if (ver_cmp(it->second.ver, m.latest) > 0) {
      err = "full package " + ver_str(it->second.ver) + " is after latest";
      return false;
    }
    steps.push_back(it->second);
    at = it->second.ver;
  }
  for (auto it = m.diffs.upper_bound(at); it != m.diffs.end() && ver_cmp(it->first, m.latest) <= 0; ++it) {
    if (ver_cmp(it->second.from, at) != 0) break;
    steps.push_back(it->second);
    at = it->first;
  }
  if (ver_cmp(at, m.latest) != 0) {
    err = "the manifest has no package starting from " + ver_str(at);
    steps.clear();
    return false;
  }
  return true;
}

namespace {
struct Url {
  bool tls = true;
  std::string host;
  int port = 443;
  std::string path = "/";
};
bool parse_url(const std::string& u, Url& out) {
  size_t p;
  if (starts(lower(u.substr(0, 8)), "https://")) {
    out.tls = true;
    p = 8;
  } else if (starts(lower(u.substr(0, 7)), "http://")) {
    out.tls = false;
    p = 7;
  } else {
    return false;
  }
  size_t slash = u.find_first_of("/?#", p);
  std::string hostport = u.substr(p, slash == std::string::npos ? std::string::npos : slash - p);
  out.path = slash == std::string::npos ? "/" : u.substr(slash);
  if (out.path[0] != '/') out.path = "/" + out.path;
  const size_t hash = out.path.find('#');
  if (hash != std::string::npos) out.path.resize(hash);
  if (hostport.find('@') != std::string::npos) return false;
  out.port = out.tls ? 443 : 80;
  const size_t colon = hostport.rfind(':');
  if (colon != std::string::npos && hostport.find(']') == std::string::npos) {
    uint64_t port;
    if (!parse_u64(hostport.substr(colon + 1), port) || !port || port > 65535) return false;
    out.port = int(port);
    hostport.resize(colon);
  }
  out.host = lower(hostport);
  if (out.host.empty() || out.host.find_first_of(" \r\n\t") != std::string::npos) return false;
  // A manifest may have raw spaces.
  std::string path;
  for (char c : out.path) {
    if (c == ' ') path += "%20";
    else if ((uint8_t)c < 0x21 || (uint8_t)c >= 0x7F) {
      char b[4];
      std::snprintf(b, sizeof b, "%%%02X", (uint8_t)c);
      path += b;
    } else path += c;
  }
  out.path = path;
  return true;
}

bool mediafire_download_host(const std::string& host) {
  return starts(host, "download") && ends(host, ".mediafire.com");
}

std::string html_unescape(const std::string& s) {
  std::string o;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '&') {
      static const struct { const char* e; char c; } kE[] = {{"&amp;", '&'}, {"&quot;", '"'}, {"&#39;", '\''},
                                                             {"&lt;", '<'},  {"&gt;", '>'},   {"&#x2F;", '/'}};
      bool done = false;
      for (auto& k : kE)
        if (s.compare(i, std::strlen(k.e), k.e) == 0) {
          o += k.c;
          i += std::strlen(k.e) - 1;
          done = true;
          break;
        }
      if (done) continue;
    }
    o += s[i];
  }
  return o;
}

std::string b64_decode(const std::string& in) {
  auto val = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
  };
  std::string out;
  uint32_t acc = 0;
  int bits = 0;
  for (char c : in) {
    if (c == '=') break;
    const int v = val(c);
    if (v < 0) {
      if (c == ' ' || c == '\n' || c == '\r') continue;
      return "";
    }
    acc = (acc << 6) | uint32_t(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out += char((acc >> bits) & 0xFF);
    }
  }
  return out;
}

std::string attr(const std::string& tag, const char* name) {
  const std::string key = std::string(name) + "=";
  size_t p = 0;
  while ((p = tag.find(key, p)) != std::string::npos) {
    if (p > 0 && tag[p - 1] != ' ' && tag[p - 1] != '\t' && tag[p - 1] != '\n') {
      p += key.size();
      continue;
    }
    p += key.size();
    if (p >= tag.size()) return "";
    const char q = tag[p];
    if (q != '"' && q != '\'') return "";
    const size_t e = tag.find(q, p + 1);
    if (e == std::string::npos) return "";
    return tag.substr(p + 1, e - p - 1);
  }
  return "";
}

bool good_direct(const std::string& u) {
  Url x;
  return parse_url(u, x) && mediafire_download_host(x.host);
}
}  // namespace

bool mediafire_page(const std::string& url) {
  Url u;
  if (!parse_url(url, u)) return false;
  return (u.host == "www.mediafire.com" || u.host == "mediafire.com") &&
         (starts(u.path, "/file/") || starts(u.path, "/download/") || starts(u.path, "/file_premium/") || starts(u.path, "/?"));
}

std::string mediafire_extract(const std::string& html) {
  // The href is sometimes a placeholder, the real link is in data-scrambled-url as base64.
  size_t p = 0;
  while ((p = html.find("downloadButton", p)) != std::string::npos) {
    const size_t a = html.rfind('<', p), b = html.find('>', p);
    p += 14;
    if (a == std::string::npos || b == std::string::npos) continue;
    const std::string tag = html.substr(a, b - a + 1);
    if (attr(tag, "id") != "downloadButton") continue;
    std::string href = html_unescape(attr(tag, "href"));
    if (good_direct(href)) return href;
    std::string scr = attr(tag, "data-scrambled-url");
    if (!scr.empty()) {
      std::string d = html_unescape(b64_decode(scr));
      if (good_direct(d)) return d;
    }
  }
  // In case the button's markup changed.
  p = 0;
  while ((p = html.find("://download", p)) != std::string::npos) {
    const size_t s = html.rfind("http", p);
    p += 11;
    if (s == std::string::npos || p - s > 20) continue;
    const size_t e = html.find_first_of("\"' <>", s);
    if (e == std::string::npos) break;
    std::string u = html_unescape(html.substr(s, e - s));
    if (good_direct(u)) return u;
  }
  return "";
}

namespace {
struct Conn {
  net::Sock s = net::kBad;
  TlsStream* t = nullptr;
  ~Conn() {
    if (t) tls_free(t);
    if (s != net::kBad) net::close(s);
  }
  bool send(const std::string& d) { return t ? tls_send(t, d.data(), d.size()) : net::send_all(s, d.data(), d.size()); }
  // Short waits, so a cancel is seen quickly. 0 on close, timeout or cancel.
  size_t recv(uint8_t* p, size_t n, int timeout_ms, const std::atomic<bool>* cancel) {
    for (int waited = 0; !(t && tls_pending(t)) && !net::readable(s, 500); waited += 500)
      if ((cancel && *cancel) || waited >= timeout_ms) return 0;
    return t ? tls_recv(t, p, n, timeout_ms) : net::recv_some(s, p, n, timeout_ms);
  }
};

std::string resolve_location(const Url& base, const std::string& loc) {
  if (starts(lower(loc), "http://") || starts(lower(loc), "https://")) return loc;
  std::string origin = std::string(base.tls ? "https://" : "http://") + base.host;
  if ((base.tls && base.port != 443) || (!base.tls && base.port != 80)) origin += ":" + std::to_string(base.port);
  if (starts(loc, "//")) return std::string(base.tls ? "https:" : "http:") + loc;
  if (starts(loc, "/")) return origin + loc;
  std::string dir = base.path.substr(0, base.path.find('?'));
  dir = dir.substr(0, dir.rfind('/') + 1);
  return origin + dir + loc;
}

constexpr int kTimeoutMs = 30000;
}  // namespace

int http_fetch(const std::string& url_in, uint64_t offset, const Sink& sink, std::string& err, bool* resumed,
               int64_t* length, const std::atomic<bool>* cancel, uint64_t limit) {
  std::string url = url_in;
  if (resumed) *resumed = false;
  if (length) *length = -1;
  for (int hop = 0; hop < 8; hop++) {
    Url u;
    if (!parse_url(url, u)) {
      err = "invalid url: " + url;
      return -1;
    }
    Conn c;
    c.s = net::connect(u.host.c_str(), u.port, 15000);
    if (c.s == net::kBad) {
      err = "no connection to " + u.host + " (" + net::last_error() + ")";
      return -1;
    }
    if (u.tls && !(c.t = tls_open(c.s, u.host, err, kTimeoutMs))) return -1;
    std::string req = "GET " + u.path + " HTTP/1.1\r\nHost: " + u.host +
                      ((u.tls && u.port != 443) || (!u.tls && u.port != 80) ? ":" + std::to_string(u.port) : "") +
                      "\r\nUser-Agent: Mozilla/5.0 (Nintendo Switch; Steamgrator updater)\r\nAccept: */*\r\n"
                      "Accept-Encoding: identity\r\nConnection: close\r\n";
    if (offset || limit) req += "Range: bytes=" + std::to_string(offset) + "-" + (limit ? std::to_string(offset + limit - 1) : "") + "\r\n";
    req += "\r\n";
    if (!c.send(req)) {
      err = "sending failed to " + u.host;
      return -1;
    }
    std::string head;
    std::vector<uint8_t> rest;
    uint8_t buf[16384];
    for (;;) {
      if (cancel && *cancel) {
        err = "cancelado";
        return -1;
      }
      const size_t n = c.recv(buf, sizeof buf, kTimeoutMs, cancel);
      if (!n) {
        err = head.empty() ? "no response from " + u.host : "header cut short";
        return -1;
      }
      const size_t old = head.size();
      head.append(reinterpret_cast<char*>(buf), n);
      size_t e = head.find("\r\n\r\n", old > 3 ? old - 3 : 0);
      if (e != std::string::npos) {
        rest.assign(head.begin() + long(e + 4), head.end());
        head.resize(e);
        break;
      }
      if (head.size() > 64 * 1024) {
        err = "header too large";
        return -1;
      }
    }
    if (head.size() < 12 || !starts(head, "HTTP/1.")) {
      err = "invalid response from " + u.host;
      return -1;
    }
    const int status = std::atoi(head.c_str() + 9);
    long long clen = -1, range_start = -1, range_total = -1;
    bool chunked = false;
    std::string location;
    size_t lp = head.find("\r\n");
    while (lp != std::string::npos) {
      const size_t s = lp + 2, e = head.find("\r\n", s);
      const std::string line = head.substr(s, e == std::string::npos ? std::string::npos : e - s);
      lp = e;
      const size_t colon = line.find(':');
      if (colon == std::string::npos) continue;
      const std::string name = lower(trim(line.substr(0, colon))), value = trim(line.substr(colon + 1));
      uint64_t v;
      if (name == "content-length" && parse_u64(value, v)) clen = (long long)v;
      else if (name == "transfer-encoding" && lower(value).find("chunked") != std::string::npos) chunked = true;
      else if (name == "location") location = value;
      else if (name == "content-range") {
        const std::string r = lower(value);
        const size_t sp = r.find(' '), dash = r.find('-'), sl = r.find('/');
        if (sp != std::string::npos && dash != std::string::npos && sl != std::string::npos) {
          if (parse_u64(r.substr(sp + 1, dash - sp - 1), v)) range_start = (long long)v;
          if (parse_u64(r.substr(sl + 1), v)) range_total = (long long)v;
        }
      }
    }
    if (status >= 300 && status < 400 && status != 304 && !location.empty()) {
      url = resolve_location(u, location);
      continue;
    }
    if (status == 206) {
      if (range_start != (long long)offset) {
        err = "the server resumed from the wrong byte";
        return -1;
      }
      if (resumed) *resumed = true;
      if (length && range_total >= 0) *length = range_total;
    } else if (status == 200 && length && clen >= 0) {
      *length = clen;
    }
    if (status != 200 && status != 206) return status;
    uint64_t got = 0;
    auto give = [&](const uint8_t* p, size_t n) {
      got += n;
      return n == 0 || sink(p, n);
    };
    auto more = [&](std::vector<uint8_t>& into) {
      if (cancel && *cancel) return false;
      const size_t n = c.recv(buf, sizeof buf, kTimeoutMs, cancel);
      if (!n) return false;
      into.insert(into.end(), buf, buf + n);
      return true;
    };
    if (chunked) {
      std::vector<uint8_t> raw = std::move(rest);
      size_t p = 0;
      for (;;) {
        size_t le;
        for (;;) {
          le = std::string::npos;
          for (size_t i = p; i + 1 < raw.size(); i++)
            if (raw[i] == '\r' && raw[i + 1] == '\n') {
              le = i;
              break;
            }
          if (le != std::string::npos) break;
          if (raw.size() - p > 1024 || !more(raw)) {
            err = cancel && *cancel ? "cancelado" : "body cut short";
            return -1;
          }
        }
        std::string sz(raw.begin() + long(p), raw.begin() + long(le));
        sz = trim(sz.substr(0, sz.find(';')));
        if (sz.empty() || sz.size() > 12 || sz.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
          err = "invalid chunk";
          return -1;
        }
        const uint64_t n = std::strtoull(sz.c_str(), nullptr, 16);
        p = le + 2;
        if (!n) break;
        uint64_t left = n;
        while (left) {
          if (p >= raw.size()) {
            raw.clear();
            p = 0;
            if (!more(raw)) {
              err = cancel && *cancel ? "cancelado" : "body cut short";
              return -1;
            }
          }
          const size_t take = size_t(std::min<uint64_t>(left, raw.size() - p));
          if (!give(raw.data() + p, take)) {
            err = "interrupted";
            return -1;
          }
          p += take;
          left -= take;
        }
        while (raw.size() < p + 2)
          if (!more(raw)) {
            err = "body cut short";
            return -1;
          }
        p += 2;
        if (p > 65536) {
          raw.erase(raw.begin(), raw.begin() + long(p));
          p = 0;
        }
      }
    } else {
      if (!give(rest.data(), rest.size())) {
        err = "interrupted";
        return -1;
      }
      while (clen < 0 || got < uint64_t(clen)) {
        if (cancel && *cancel) {
          err = "cancelado";
          return -1;
        }
        const size_t n = c.recv(buf, sizeof buf, kTimeoutMs, cancel);
        if (!n) {
          if (clen < 0) break;
          err = "body cut short (" + std::to_string(got) + " of " + std::to_string(clen) + " bytes)";
          return -1;
        }
        const size_t take = clen < 0 ? n : size_t(std::min<uint64_t>(n, uint64_t(clen) - got));
        if (!give(buf, take)) {
          err = "interrupted";
          return -1;
        }
      }
    }
    return status;
  }
  err = "too many redirects";
  return -1;
}

namespace {
bool path_clean(const std::string& rel) {
  if (rel.empty() || rel[0] == '/' || rel.find('\\') != std::string::npos || rel.find(':') != std::string::npos) return false;
  for (char c : rel)
    if ((uint8_t)c < 0x20) return false;
  size_t p = 0;
  while (p <= rel.size()) {
    size_t e = rel.find('/', p);
    if (e == std::string::npos) e = rel.size();
    const std::string comp = rel.substr(p, e - p);
    if (comp.empty() || comp == "." || comp == "..") return false;
    p = e + 1;
  }
  return true;
}

// Any folder but the app's data, so that a package can move it. The installed one stays where the user put it.
bool app_nro(const std::string& l) {
  return !starts(l, "steamgrator/") && (l == "steamgrator.nro" || ends(l, "/steamgrator.nro"));
}
bool card_path(const std::string& l) {
  const std::string p = "/" + l;
  return p.find("/switch/") != std::string::npos || p.find("/steamgrator/") != std::string::npos || ends(l, ".nro");
}
}

bool path_allowed(const std::string& rel) {
  if (!path_clean(rel)) return false;
  const std::string l = lower(rel);
  if (app_nro(l) || l == "switch/wine.nro") return true;
  if (starts(l, "steamgrator/wine/")) {
    // The user's own files and choices.
    static const char* kKeep[] = {"steamgrator/wine/games/", "steamgrator/wine/modules/", "steamgrator/wine/env.txt", "steamgrator/wine/launch.env",
                                  "steamgrator/wine/return.txt", "steamgrator/wine/run.txt"};
    for (const char* k : kKeep)
      if (k[std::strlen(k) - 1] == '/' ? starts(l, k) : l == k) return false;
    return true;
  }
  if (starts(l, "steamgrator/relocs/")) return true;
  if (starts(l, "steamgrator/prefix/")) {
    if (starts(l, "steamgrator/prefix/drive_c/users/")) return false;
    if (l.find('/', 19) == std::string::npos && ends(l, ".reg")) return false;
    return true;
  }
  return false;
}

std::string package_root(const std::vector<std::string>& names) {
  auto has_data = [&](const std::string& at) {
    for (const std::string& n : names) {
      const std::string l = lower(n);
      if (!starts(l, lower(at).c_str())) continue;
      for (const char* d : {"steamgrator/wine/", "steamgrator/relocs/", "steamgrator/prefix/"})
        if (l.compare(at.size(), std::strlen(d), d) == 0) return true;
    }
    return false;
  };
  for (const std::string& n : names) {
    const std::string l = lower(n);
    if (l != "steamgrator.nro" && !ends(l, "/steamgrator.nro")) continue;
    for (size_t p = n.rfind('/'); p != std::string::npos; p = p ? n.rfind('/', p - 1) : std::string::npos)
      if (has_data(n.substr(0, p + 1))) return n.substr(0, p + 1);
    if (has_data("")) return "";
    // Only the app: its usual folder tells where the card starts.
    const size_t s = l.rfind("/switch/");
    if (s != std::string::npos) return n.substr(0, s + 1);
    if (starts(l, "switch/")) return "";
  }
  for (const std::string& n : names)
    if (n == "sg-update.txt" || ends(n, "/sg-update.txt")) return n.substr(0, n.size() - 13);
  return "";
}

}  // namespace upd

namespace {
using namespace upd;

std::mutex g_mu;
UpdateStatus g_st, g_mod;
UpdateStatus* g_cur = &g_st;   // the job that runs: the app's update or a module
std::string g_root = "sdmc:";
void (*g_log)(const char*) = nullptr;
std::thread g_thread;
std::atomic<bool> g_busy{false}, g_cancel{false}, g_quit{false};

void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void logf(const char* fmt, ...) {
  if (!g_log) return;
  char b[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  g_log((std::string("update: ") + b).c_str());
}

template <class F>
void set(F f) {
  std::lock_guard<std::mutex> l(g_mu);
  f(*g_cur);
  g_cur->gen++;
}

std::string sg_path(const std::string& rel) { return g_root + "/" + rel; }
std::string update_dir() { return sg_path("steamgrator/update"); }

int make_dir(const std::string& p) {
#ifdef _WIN32
  return _mkdir(p.c_str());
#else
  return mkdir(p.c_str(), 0777);
#endif
}
bool make_parents(const std::string& path) {
  size_t p = g_root.size() + 1;
  while ((p = path.find('/', p)) != std::string::npos) {
    const std::string d = path.substr(0, p);
    struct stat st;
    if (stat(d.c_str(), &st) != 0 && make_dir(d) != 0 && errno != EEXIST) return false;
    p++;
  }
  return true;
}
bool file_size(const std::string& p, uint64_t& n) {
  struct stat st;
  if (stat(p.c_str(), &st) != 0 || (st.st_mode & S_IFMT) != S_IFREG) return false;
  n = uint64_t(st.st_size);
  return true;
}
bool exists(const std::string& p) {
  struct stat st;
  return stat(p.c_str(), &st) == 0;
}
bool is_dir(const std::string& p) {
  struct stat st;
  return stat(p.c_str(), &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR;
}
void remove_tree(const std::string& p) {
  if (!is_dir(p)) {
    std::remove(p.c_str());
    return;
  }
  std::vector<std::string> names;
#ifdef _WIN32
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA((p + "/*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do names.push_back(fd.cFileName);
    while (FindNextFileA(h, &fd));
    FindClose(h);
  }
#else
  if (DIR* d = opendir(p.c_str())) {
    while (dirent* e = readdir(d)) names.push_back(e->d_name);
    closedir(d);
  }
#endif
  for (const std::string& n : names)
    if (n != "." && n != "..") remove_tree(p + "/" + n);
#ifdef _WIN32
  _rmdir(p.c_str());
#else
  rmdir(p.c_str());
#endif
}
bool copy_file(const std::string& from, const std::string& to) {
  FILE* a = std::fopen(from.c_str(), "rb");
  if (!a) return false;
  FILE* b = std::fopen(to.c_str(), "wb");
  if (!b) {
    std::fclose(a);
    return false;
  }
  std::vector<char> buf(1 << 16);
  bool ok = true;
  size_t n;
  while ((n = std::fread(buf.data(), 1, buf.size(), a)) > 0)
    if (std::fwrite(buf.data(), 1, n, b) != n) {
      ok = false;
      break;
    }
  ok = ok && !std::ferror(a);
  std::fclose(a);
  ok = std::fclose(b) == 0 && ok;
  if (!ok) std::remove(to.c_str());
  return ok;
}
// FAT/exFAT rename doesn't replace.
bool move_over(const std::string& from, const std::string& to) {
  std::remove(to.c_str());
  if (std::rename(from.c_str(), to.c_str()) == 0) return true;
  if (!copy_file(from, to)) return false;
  std::remove(from.c_str());
  return true;
}
bool read_text(const std::string& path, std::string& out, size_t max = 1 << 20) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  out.clear();
  char b[4096];
  size_t n;
  while ((n = std::fread(b, 1, sizeof b, f)) > 0 && out.size() <= max) out.append(b, n);
  std::fclose(f);
  return out.size() <= max;
}

std::string hex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; i++) {
    s += d[p[i] >> 4];
    s += d[p[i] & 15];
  }
  return s;
}

std::string manifest_url() {
  std::string u;
  if (read_text(sg_path("steamgrator/update_url.txt"), u, 4096)) {
    u = trim(u.substr(0, u.find('\n')));
    if (!u.empty()) return u;
  }
  return SG_UPDATE_MANIFEST_URL;
}

struct Fail {
  std::string key, detail;
};

bool fetch_small(const std::string& url, std::string& out, size_t max, std::string& err) {
  out.clear();
  bool too_big = false;
  int st = http_fetch(url, 0, [&](const uint8_t* p, size_t n) {
    too_big = out.size() + n > max;
    if (too_big) return false;
    out.append(reinterpret_cast<const char*>(p), n);
    return true;
  }, err, nullptr, nullptr, &g_cancel);
  if (st == 200) return true;
  if (st > 0) err = "HTTP " + std::to_string(st);
  else if (too_big) err = "response too large";
  return false;
}

bool fetch_manifest(Manifest& m, Fail& f) {
  const std::string url = manifest_url();
  logf("manifest: %s", url.c_str());
  if (url.find("example.invalid") != std::string::npos) {
    f = {"upd.err.no_url", url};
    return false;
  }
  std::string text, err;
  if (!fetch_small(url, text, 256 * 1024, err)) {
    f = {"upd.err.manifest", err};
    return false;
  }
  if (!parse_manifest(text, m, err)) {
    f = {"upd.err.parse", err};
    return false;
  }
  return true;
}

bool sha256_file(const std::string& path, std::string& out) {
  FILE* fp = std::fopen(path.c_str(), "rb");
  if (!fp) return false;
  mbedtls_sha256_context c;
  mbedtls_sha256_init(&c);
  mbedtls_sha256_starts(&c, 0);
  std::vector<uint8_t> buf(1 << 17);
  size_t n;
  uint64_t done = 0;
  while ((n = std::fread(buf.data(), 1, buf.size(), fp)) > 0) {
    mbedtls_sha256_update(&c, buf.data(), n);
    done += n;
    set([&](UpdateStatus& s) { s.done = done; });
    if (g_cancel) break;
  }
  const bool ok = !std::ferror(fp) && !g_cancel;
  std::fclose(fp);
  uint8_t d[32];
  mbedtls_sha256_finish(&c, d);
  mbedtls_sha256_free(&c);
  out = hex(d, 32);
  return ok;
}

bool download(const Package& p, const std::string& path, Fail& f) {
  const std::string part = path + ".part";
  uint64_t have = 0;
  std::string sum;
  if (file_size(path, have) && have == p.size) {   // a previous run stopped before applying it
    set([&](UpdateStatus& s) { s.phase = UpdateStatus::Verify; s.done = 0; s.total = p.size; });
    if (sha256_file(path, sum) && sum == p.sha256) return true;
    std::remove(path.c_str());
  }
  std::string last_err = "no link";
  for (const std::string& src : {p.url, p.alt}) {
    if (src.empty()) continue;
    for (int attempt = 0; attempt < 4 && !g_cancel; attempt++) {
      std::string url = src, err;
      if (mediafire_page(src)) {
        std::string html;
        if (!fetch_small(src, html, 4 << 20, err)) {
          last_err = "MediaFire: " + err;
          logf("%s: MediaFire page: %s", ver_str(p.ver).c_str(), err.c_str());
          continue;
        }
        url = mediafire_extract(html);
        if (url.empty()) {
          last_err = "MediaFire: download link not found in the page";
          logf("%s: %s (%zu bytes of HTML)", ver_str(p.ver).c_str(), last_err.c_str(), html.size());
          break;   // the page won't change, try the next link
        }
      }
      if (!file_size(part, have) || have > p.size) {
        std::remove(part.c_str());
        have = 0;
      }
      if (have == p.size) break;
      logf("%s: downloading %s (from %llu of %llu bytes)", ver_str(p.ver).c_str(), url.c_str(), (unsigned long long)have,
           (unsigned long long)p.size);
      set([&](UpdateStatus& s) { s.phase = UpdateStatus::Download; s.done = have; s.total = p.size; });
      FILE* out = std::fopen(part.c_str(), have ? "ab" : "wb");
      if (!out) {
        f = {"upd.err.write", part};
        return false;
      }
      uint64_t written = have, offset = have;
      bool resumed = false, too_big = false, write_err = false, no_range = false;
      int64_t len = -1;
      auto t_last = std::chrono::steady_clock::now();
      const int st = http_fetch(url, offset, [&](const uint8_t* d, size_t n) {
        if (offset && !resumed) {   // the server ignored the Range
          no_range = true;
          return false;
        }
        if (written + n > p.size) {
          too_big = true;
          return false;
        }
        if (std::fwrite(d, 1, n, out) != n) {
          write_err = true;
          return false;
        }
        written += n;
        const auto now = std::chrono::steady_clock::now();
        if (now - t_last > std::chrono::milliseconds(200)) {
          t_last = now;
          set([&](UpdateStatus& s) { s.done = written; });
        }
        return true;
      }, err, &resumed, &len, &g_cancel);
      const bool closed_ok = std::fclose(out) == 0;
      if (no_range) {
        logf("%s: the server did not resume; starting over", ver_str(p.ver).c_str());
        std::remove(part.c_str());
        continue;
      }
      if (write_err || !closed_ok) {
        f = {"upd.err.write", part};
        return false;
      }
      if (st == 416 && offset) {   // the part may already be complete
        if (have == p.size) break;
        std::remove(part.c_str());
        continue;
      }
      if (too_big) {
        last_err = "the downloaded file is larger than the manifest says";
        logf("%s: %s", ver_str(p.ver).c_str(), last_err.c_str());
        std::remove(part.c_str());
        break;
      }
      if (st != 200 && st != 206) {
        last_err = st > 0 ? "HTTP " + std::to_string(st) : err;
        logf("%s: download: %s", ver_str(p.ver).c_str(), last_err.c_str());
        if (st >= 400 && st < 500 && !mediafire_page(src)) break;   // retrying won't help
        continue;
      }
      if (written == p.size) break;
      last_err = "incomplete download (" + std::to_string(written) + " of " + std::to_string(p.size) + " bytes)";
    }
    if (g_cancel) {
      f = {"upd.err.cancelled", ""};
      return false;
    }
    if (file_size(part, have) && have == p.size) {
      set([&](UpdateStatus& s) { s.phase = UpdateStatus::Verify; s.done = 0; s.total = p.size; });
      if (!sha256_file(part, sum)) {
        f = g_cancel ? Fail{"upd.err.cancelled", ""} : Fail{"upd.err.write", part};
        return false;
      }
      if (sum == p.sha256) {
        if (!move_over(part, path)) {
          f = {"upd.err.write", path};
          return false;
        }
        return true;
      }
      last_err = "SHA-256 does not match (" + sum.substr(0, 16) + "...)";
      logf("%s: %s", ver_str(p.ver).c_str(), last_err.c_str());
      std::remove(part.c_str());
    }
  }
  f = {last_err.find("SHA-256") == 0 ? "upd.err.hash" : "upd.err.download", last_err};
  return false;
}

struct ZipEntry {
  std::string name;
  uint16_t method = 0, flags = 0;
  uint32_t crc = 0;
  uint64_t csize = 0, usize = 0, local = 0;
};

uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
uint64_t rd64(const uint8_t* p) { return uint64_t(rd32(p)) | (uint64_t(rd32(p + 4)) << 32); }

bool seek(FILE* f, uint64_t off) {
#ifdef _WIN32
  return _fseeki64(f, (long long)off, SEEK_SET) == 0;
#else
  return fseeko(f, off_t(off), SEEK_SET) == 0;
#endif
}
bool read_at(FILE* f, uint64_t off, void* p, size_t n) { return seek(f, off) && std::fread(p, 1, n, f) == n; }

bool zip_list(FILE* f, uint64_t fsize, std::vector<ZipEntry>& out, std::string& err) {
  const size_t tail = size_t(std::min<uint64_t>(fsize, 65557));
  std::vector<uint8_t> t(tail);
  if (tail < 22 || !read_at(f, fsize - tail, t.data(), tail)) {
    err = "zip too short";
    return false;
  }
  long e = -1;
  for (long i = long(tail) - 22; i >= 0; i--)
    if (rd32(&t[size_t(i)]) == 0x06054b50) {
      e = i;
      break;
    }
  if (e < 0) {
    err = "zip without a central directory";
    return false;
  }
  uint64_t count = rd16(&t[size_t(e) + 10]), cd_size = rd32(&t[size_t(e) + 12]), cd_off = rd32(&t[size_t(e) + 16]);
  if (count == 0xFFFF || cd_size == 0xFFFFFFFF || cd_off == 0xFFFFFFFF) {   // zip64
    if (e < 20 || rd32(&t[size_t(e) - 20]) != 0x07064b50) {
      err = "zip64 without a locator";
      return false;
    }
    const uint64_t eocd64 = rd64(&t[size_t(e) - 20 + 8]);
    uint8_t z[56];
    if (!read_at(f, eocd64, z, sizeof z) || rd32(z) != 0x06064b50) {
      err = "invalid zip64";
      return false;
    }
    count = rd64(z + 32);
    cd_size = rd64(z + 40);
    cd_off = rd64(z + 48);
  }
  if (cd_off + cd_size > fsize || count > 1000000 || cd_size > (256u << 20)) {
    err = "invalid central directory";
    return false;
  }
  std::vector<uint8_t> cd(static_cast<size_t>(cd_size));
  if (!read_at(f, cd_off, cd.data(), cd.size())) {
    err = "failed reading the zip";
    return false;
  }
  size_t p = 0;
  for (uint64_t i = 0; i < count; i++) {
    if (p + 46 > cd.size() || rd32(&cd[p]) != 0x02014b50) {
      err = "invalid zip entry";
      return false;
    }
    ZipEntry z;
    z.flags = rd16(&cd[p + 8]);
    z.method = rd16(&cd[p + 10]);
    z.crc = rd32(&cd[p + 16]);
    z.csize = rd32(&cd[p + 20]);
    z.usize = rd32(&cd[p + 24]);
    const size_t nlen = rd16(&cd[p + 28]), xlen = rd16(&cd[p + 30]), clen = rd16(&cd[p + 32]);
    z.local = rd32(&cd[p + 42]);
    if (p + 46 + nlen + xlen + clen > cd.size()) {
      err = "invalid zip entry";
      return false;
    }
    z.name.assign(reinterpret_cast<const char*>(&cd[p + 46]), nlen);
    for (size_t x = p + 46 + nlen; x + 4 <= p + 46 + nlen + xlen;) {   // zip64
      const uint16_t id = rd16(&cd[x]), sz = rd16(&cd[x + 2]);
      if (x + 4 + sz > p + 46 + nlen + xlen) break;
      if (id == 1) {
        size_t q = x + 4, qe = x + 4 + sz;
        if (z.usize == 0xFFFFFFFF && q + 8 <= qe) { z.usize = rd64(&cd[q]); q += 8; }
        if (z.csize == 0xFFFFFFFF && q + 8 <= qe) { z.csize = rd64(&cd[q]); q += 8; }
        if (z.local == 0xFFFFFFFF && q + 8 <= qe) { z.local = rd64(&cd[q]); q += 8; }
      }
      x += 4 + sz;
    }
    p += 46 + nlen + xlen + clen;
    out.push_back(z);
  }
  return true;
}

bool zip_extract(FILE* f, uint64_t fsize, const ZipEntry& z, const std::string& path, std::string& err,
                 const std::function<void(uint64_t)>& progress) {
  if (z.flags & 1) {
    err = z.name + ": encrypted zip";
    return false;
  }
  if (z.method != 0 && z.method != 8) {
    err = z.name + ": compression " + std::to_string(z.method) + " not supported (use deflate)";
    return false;
  }
  uint8_t lh[30];
  if (!read_at(f, z.local, lh, sizeof lh) || rd32(lh) != 0x04034b50) {
    err = z.name + ": invalid local header";
    return false;
  }
  const uint64_t data = z.local + 30 + rd16(lh + 26) + rd16(lh + 28);
  if (data + z.csize > fsize || !seek(f, data)) {
    err = z.name + ": outside the file";
    return false;
  }
  FILE* o = std::fopen(path.c_str(), "wb");
  if (!o) {
    err = "could not create " + path;
    return false;
  }
  std::vector<uint8_t> in(1 << 16), out(1 << 17);
  uLong crc = crc32(0L, Z_NULL, 0);
  uint64_t left = z.csize, produced = 0;
  bool ok = true;
  z_stream zs = {};
  if (z.method == 8 && inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
    std::fclose(o);
    err = "zlib";
    return false;
  }
  int zr = Z_OK;
  while (ok && left && !g_cancel) {
    const size_t n = size_t(std::min<uint64_t>(left, in.size()));
    if (std::fread(in.data(), 1, n, f) != n) {
      err = z.name + ": read cut short";
      ok = false;
      break;
    }
    left -= n;
    progress(n);
    if (z.method == 0) {
      crc = crc32(crc, in.data(), uInt(n));
      produced += n;
      if (std::fwrite(in.data(), 1, n, o) != n) {
        err = "failed writing " + path;
        ok = false;
      }
      continue;
    }
    zs.next_in = in.data();
    zs.avail_in = uInt(n);
    while (ok && zs.avail_in && zr != Z_STREAM_END) {
      zs.next_out = out.data();
      zs.avail_out = uInt(out.size());
      zr = inflate(&zs, Z_NO_FLUSH);
      if (zr != Z_OK && zr != Z_STREAM_END && zr != Z_BUF_ERROR) {
        err = z.name + ": invalid deflate data";
        ok = false;
        break;
      }
      const size_t got = out.size() - zs.avail_out;
      crc = crc32(crc, out.data(), uInt(got));
      produced += got;
      if (got && std::fwrite(out.data(), 1, got, o) != got) {
        err = "failed writing " + path;
        ok = false;
      }
      if (zr == Z_BUF_ERROR && !got) break;
    }
  }
  while (ok && z.method == 8 && zr != Z_STREAM_END && !g_cancel) {
    zs.next_in = nullptr;
    zs.avail_in = 0;
    zs.next_out = out.data();
    zs.avail_out = uInt(out.size());
    zr = inflate(&zs, Z_NO_FLUSH);
    const size_t got = out.size() - zs.avail_out;
    if (!got) break;
    crc = crc32(crc, out.data(), uInt(got));
    produced += got;
    if (std::fwrite(out.data(), 1, got, o) != got) {
      err = "failed writing " + path;
      ok = false;
    }
  }
  if (z.method == 8) inflateEnd(&zs);
  ok = std::fclose(o) == 0 && ok;
  if (ok && g_cancel) {
    err = "cancelado";
    ok = false;
  }
  if (ok && (produced != z.usize || crc != z.crc)) {
    err = z.name + ": CRC/size do not match";
    ok = false;
  }
  if (!ok) std::remove(path.c_str());
  return ok;
}

bool extract_all(FILE* zf, uint64_t zsize, const std::vector<ZipEntry>& entries, const std::string& stage, Fail& f) {
  std::string err;
  uint64_t total = 0, done = 0;
  for (const ZipEntry& z : entries) total += z.csize;
  set([&](UpdateStatus& s) { s.phase = UpdateStatus::Apply; s.done = 0; s.total = total; });
  for (const ZipEntry& z : entries) {
    if (z.name == "sg-update.txt" || z.name.empty() || z.name.back() == '/') continue;
    const std::string out = stage + "/" + z.name;
    if (!make_parents(out)) {
      f = {"upd.err.write", out};
      return false;
    }
    if (!zip_extract(zf, zsize, z, out, err, [&](uint64_t n) {
          done += n;
          set([&](UpdateStatus& s) { s.done = done; });
        })) {
      f = g_cancel ? Fail{"upd.err.cancelled", ""} : Fail{"upd.err.apply", err};
      return false;
    }
  }
  if (g_cancel) {
    f = {"upd.err.cancelled", ""};
    return false;
  }
  return true;
}

bool apply(const Package& p, const Ver& from, const std::string& zip_path, bool& nro_staged, Fail& f) {
  const std::string stage = update_dir() + "/stage";
  remove_tree(stage);
  FILE* zf = std::fopen(zip_path.c_str(), "rb");
  uint64_t zsize = 0;
  if (!zf || !file_size(zip_path, zsize)) {
    if (zf) std::fclose(zf);
    f = {"upd.err.apply", "could not open " + zip_path};
    return false;
  }
  std::unique_ptr<FILE, int (*)(FILE*)> hold(zf, std::fclose);
  std::vector<ZipEntry> entries;
  std::string err;
  if (!zip_list(zf, zsize, entries, err)) {
    f = {"upd.err.apply", err};
    return false;
  }
  std::string meta;
  std::vector<std::string> files, names;
  for (const ZipEntry& z : entries) {
    if (!z.name.empty() && z.name.back() == '/') continue;
    if (!path_clean(z.name)) {
      f = {"upd.err.apply", "path not allowed in the package: " + z.name};
      return false;
    }
    names.push_back(z.name);
  }
  const std::string root = package_root(names);
  if (!root.empty()) logf("%s: the SD card root in the package is %s", ver_str(p.ver).c_str(), root.c_str());
  std::vector<ZipEntry> wanted;
  for (ZipEntry& z : entries) {
    if (!z.name.empty() && z.name.back() == '/') continue;
    if (z.name == "sg-update.txt" || z.name == root + "sg-update.txt") {
      const std::string mp = stage + "/sg-update.txt";
      if (!make_parents(mp) || !zip_extract(zf, zsize, z, mp, err, [](uint64_t) {}) || !read_text(mp, meta, 4 << 20)) {
        f = {"upd.err.apply", "sg-update.txt: " + err};
        return false;
      }
      continue;
    }
    const bool inside = starts(z.name, root.c_str());
    // Texts beside the root are fine. Files of the install there mean the root is wrong.
    if (!inside && !card_path(lower(z.name))) continue;
    const std::string rel = inside ? z.name.substr(root.size()) : z.name;
    if (!inside || !path_allowed(rel)) {
      f = {"upd.err.apply", "path not allowed in the package: " + z.name};
      return false;
    }
    files.push_back(rel);
    z.name = rel;
    wanted.push_back(z);
  }
  if (meta.empty()) {
    f = {"upd.err.apply", "the package has no sg-update.txt"};
    return false;
  }
  Ver m_from, m_to;
  std::vector<std::string> removes;
  for (size_t pos = 0; pos < meta.size();) {
    size_t e = meta.find('\n', pos);
    if (e == std::string::npos) e = meta.size();
    const std::string line = trim(meta.substr(pos, e - pos));
    pos = e + 1;
    const size_t eq = line.find('=');
    if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
    const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
    if (k == "to") parse_ver(v, m_to);
    else if (k == "from") parse_ver(v, m_from);
    else if (k == "remove") {
      if (!path_allowed(v)) {
        f = {"upd.err.apply", "removal not allowed in the package: " + v};
        return false;
      }
      removes.push_back(v);
    }
  }
  if (!m_to.ok() || ver_cmp(m_to, p.ver) != 0) {
    f = {"upd.err.apply", "the package installs " + ver_str(m_to) + ", the manifest says " + ver_str(p.ver)};
    return false;
  }
  if (!p.full && (!m_from.ok() || ver_cmp(m_from, from) != 0)) {
    f = {"upd.err.apply", "the package is for version " + ver_str(m_from) + ", installed " + ver_str(from)};
    return false;
  }
  // Extract everything first, so a bad package changes nothing.
  if (!extract_all(zf, zsize, wanted, stage, f)) return false;
  hold.reset();
  // If this stops halfway the package is applied again, moving twice is fine.
  // The running NRO can't be replaced here.
  logf("%s: applying %zu files, %zu removals", ver_str(p.ver).c_str(), files.size(), removes.size());
  for (const std::string& rel : files) {
    std::string target = sg_path(rel);
    if (app_nro(lower(rel))) {
      target = update_dir() + "/steamgrator.nro";
      nro_staged = true;
    }
    if (!make_parents(target) || !move_over(stage + "/" + rel, target)) {
      f = {"upd.err.write", target};
      return false;
    }
  }
  for (const std::string& rel : removes) {
    if (app_nro(lower(rel))) continue;   // it may be the one running
    const std::string t = sg_path(rel);
    if (is_dir(t)) remove_tree(t);
    else std::remove(t.c_str());
  }
  remove_tree(stage);
  return true;
}

std::string read_installed() {
  Ver v;
  if (parse_ver(setting("version"), v)) return ver_str(v);
  return SG_VERSION;
}

void run(bool apply_all) {
  Ver installed;
  parse_ver(read_installed(), installed);
  set([&](UpdateStatus& s) {
    const bool restart = s.restart_needed || exists(update_dir() + "/steamgrator.nro");
    const int gen = s.gen;
    s = UpdateStatus();
    s.gen = gen;
    s.installed = ver_str(installed);
    s.restart_needed = restart;
    s.state = UpdateStatus::Checking;
  });
  Fail f;
  Manifest m;
  std::vector<Package> steps;
  std::string err;
  auto failed = [&](const Fail& x) {
    logf("failed: %s %s", x.key.c_str(), x.detail.c_str());
    set([&](UpdateStatus& s) {
      s.state = UpdateStatus::Failed;
      s.error_key = x.key;
      s.error_detail = x.detail;
    });
  };
  if (!fetch_manifest(m, f)) return failed(f);
  if (!make_plan(m, installed, steps, err)) return failed({"upd.err.parse", err});
  logf("installed %s, latest %s: %zu package(s)", ver_str(installed).c_str(), ver_str(m.latest).c_str(), steps.size());
  set([&](UpdateStatus& s) {
    s.latest = ver_str(m.latest);
    s.notes = m.notes;
    s.steps = int(steps.size());
    s.bytes = 0;
    for (const Package& p : steps) s.bytes += p.size;
    s.state = steps.empty() ? UpdateStatus::UpToDate : UpdateStatus::Available;
  });
  if (steps.empty() || !apply_all) return;
  const std::string dl = update_dir() + "/dl";
  if (!make_parents(dl + "/x")) return failed({"upd.err.write", dl});
  bool nro = false;
  for (size_t i = 0; i < steps.size(); i++) {
    const Package& p = steps[i];
    set([&](UpdateStatus& s) {
      s.state = UpdateStatus::Working;
      s.step = int(i + 1);
      s.step_version = ver_str(p.ver);
      s.step_full = p.full;
      s.phase = UpdateStatus::Download;
      s.done = 0;
      s.total = p.size;
    });
    const std::string zip = dl + "/" + ver_str(p.ver) + (p.full ? "-full" : "") + ".zip";
    if (!download(p, zip, f)) return failed(f);
    if (!apply(p, installed, zip, nro, f)) return failed(f);
    installed = p.ver;
    if (!set_setting("version", ver_str(installed))) return failed({"upd.err.write", SG_SETTINGS_FILE});
    std::remove(zip.c_str());
    logf("version %s installed (%zu of %zu)", ver_str(installed).c_str(), i + 1, steps.size());
    set([&](UpdateStatus& s) {
      s.installed = ver_str(installed);
      s.restart_needed = s.restart_needed || nro;
    });
  }
  set([&](UpdateStatus& s) { s.state = UpdateStatus::Done; });
}

bool module_path_allowed(const std::string& rel) {
  return path_clean(rel) && (starts(rel, "drive_c/") || rel == "system.reg" || rel == "user.reg");
}

bool enough_space(uint64_t need, Fail& f) {
#ifndef _WIN32
  struct statvfs v;
  if (statvfs((g_root + "/").c_str(), &v) == 0 && uint64_t(v.f_bavail) * (v.f_frsize ? v.f_frsize : v.f_bsize) < need) {
    f = {"upd.err.space", std::to_string((need >> 20) + 1)};
    return false;
  }
#endif
  return true;
}

std::string module_dir(const std::string& name) { return sg_path("steamgrator/wine/modules/" + name); }

// The folder gets its name at the end. The zip stays until then, so an interrupted install can go on.
bool install_module(const Module& m, Fail& f) {
  Package p;
  p.ver.major = m.version;
  p.url = m.url;
  p.sha256 = m.sha256;
  p.size = m.size;
  const std::string zip = update_dir() + "/dl/module-" + m.id + "-" + std::to_string(m.version) + ".zip";
  const std::string dir = module_dir(m.id), stage = module_dir("." + m.id + ".new"), old = module_dir("." + m.id + ".old");
  remove_tree(stage);
  remove_tree(old);
  if (!make_parents(zip) || !make_parents(dir)) {
    f = {"upd.err.write", zip};
    return false;
  }
  if (!enough_space(m.size, f)) return false;
  if (!download(p, zip, f)) {
    if (g_cancel && !g_quit) std::remove((zip + ".part").c_str());
    return false;
  }
  std::unique_ptr<FILE, int (*)(FILE*)> zf(std::fopen(zip.c_str(), "rb"), std::fclose);
  std::vector<ZipEntry> entries;
  std::string err;
  if (!zf || !zip_list(zf.get(), m.size, entries, err)) {
    f = {"upd.err.apply", zf ? err : "could not open " + zip};
    return false;
  }
  uint64_t need = 0;
  for (const ZipEntry& z : entries) {
    if (!z.name.empty() && z.name.back() == '/') continue;
    if (!module_path_allowed(z.name)) {
      f = {"upd.err.apply", "path not allowed in the package: " + z.name};
      return false;
    }
    need += z.usize + (128 << 10);   // exFAT's usual cluster
  }
  if (!enough_space(need, f)) return false;
  if (!extract_all(zf.get(), m.size, entries, stage, f)) {
    remove_tree(stage);
    return false;
  }
  zf.reset();
  const std::string info = stage + "/module.txt";
  FILE* o = make_parents(info) ? std::fopen(info.c_str(), "wb") : nullptr;
  bool ok = o && std::fprintf(o, "[module]\nversion=%d\ndlloverrides=%s\n", m.version, m.overrides.c_str()) > 0;
  ok = o && std::fclose(o) == 0 && ok;
  if (ok && is_dir(dir)) ok = std::rename(dir.c_str(), old.c_str()) == 0;
  if (!ok || std::rename(stage.c_str(), dir.c_str()) != 0) {
    std::rename(old.c_str(), dir.c_str());
    f = {"upd.err.write", dir};
    return false;
  }
  std::remove(zip.c_str());
  remove_tree(old);
  return true;
}

struct ModuleJob {
  Module m;
  std::string remove;   // a folder to delete instead
};
std::vector<ModuleJob> g_jobs;   // under g_mu, like the two below
std::string g_job;               // id
bool g_jobs_run = false;

void run_modules() {
  for (;;) {
    ModuleJob j;
    {
      std::lock_guard<std::mutex> l(g_mu);
      g_job.clear();
      if (g_jobs.empty() || g_quit) {
        g_cur = &g_st;
        g_jobs_run = false;
        g_busy = false;
        return;
      }
      j = g_jobs.front();
      g_jobs.erase(g_jobs.begin());
      g_cancel = false;
      if (j.remove.empty()) {
        const int gen = g_mod.gen + 1;
        g_mod = UpdateStatus();
        g_mod.gen = gen;
        g_mod.state = UpdateStatus::Working;
        g_mod.step_version = g_job = j.m.id;
        g_mod.total = j.m.size;
      }
    }
    if (g_quit) continue;   // it may have come before g_cancel was cleared
    if (!j.remove.empty()) {
      remove_tree(j.remove);
      continue;
    }
    Fail f;
    const bool ok = install_module(j.m, f);
    if (ok) logf("module %s: version %d installed", j.m.id.c_str(), j.m.version);
    else logf("module %s: failed: %s %s", j.m.id.c_str(), f.key.c_str(), f.detail.c_str());
    set([&](UpdateStatus& s) {
      s.state = ok ? UpdateStatus::Done : g_cancel ? UpdateStatus::Idle : UpdateStatus::Failed;
      s.error_key = f.key;
      s.error_detail = f.detail;
    });
  }
}

// needs g_mu
bool add_job(ModuleJob j) {
  if (!g_jobs_run) {
    if (g_quit || g_busy.exchange(true)) return false;
    if (g_thread.joinable()) g_thread.join();
    g_jobs_run = true;
    g_cur = &g_mod;
    g_jobs.push_back(std::move(j));
    g_thread = std::thread(run_modules);
  } else {
    g_jobs.push_back(std::move(j));
  }
  return true;
}

void start(bool apply_all) {
  if (!kSelfUpdate) return;
  if (g_busy.exchange(true)) return;
  if (g_thread.joinable()) g_thread.join();
  g_cancel = false;
  set([](UpdateStatus& s) { s.state = UpdateStatus::Checking; s.error_key.clear(); s.error_detail.clear(); });
  g_thread = std::thread([apply_all] {
    run(apply_all);
    g_busy = false;
  });
}
}  // namespace

void update_init(const std::string& root, void (*log)(const char* line)) {
  g_root = root;
  g_log = log;
  set([](UpdateStatus& s) {
    s.installed = read_installed();
    s.restart_needed = exists(update_dir() + "/steamgrator.nro");
  });
}
UpdateStatus update_status() {
  std::lock_guard<std::mutex> l(g_mu);
  return g_st;
}
void update_check() { start(false); }
void update_apply() { start(true); }
bool update_running() { return g_busy; }
void update_shutdown() {
  g_quit = g_cancel = true;
  if (g_thread.joinable()) g_thread.join();
}
std::string update_installed_version() { return read_installed(); }

bool module_busy(const std::string& id) {
  std::lock_guard<std::mutex> l(g_mu);
  return g_job == id || std::any_of(g_jobs.begin(), g_jobs.end(), [&](const ModuleJob& j) { return j.m.id == id; });
}
bool module_install(const Module& m) {
  if (module_busy(m.id)) return true;
  std::lock_guard<std::mutex> l(g_mu);
  return add_job({m, ""});
}
void module_cancel(const std::string& id) {
  std::lock_guard<std::mutex> l(g_mu);
  if (g_job == id) g_cancel = true;
  g_jobs.erase(std::remove_if(g_jobs.begin(), g_jobs.end(), [&](const ModuleJob& j) { return j.m.id == id; }), g_jobs.end());
}
bool modules_running() {
  std::lock_guard<std::mutex> l(g_mu);
  return g_jobs_run;
}
UpdateStatus module_status() {
  std::lock_guard<std::mutex> l(g_mu);
  return g_mod;
}
bool module_remove(const std::string& id) {
  if (!module_id_ok(id) || module_busy(id)) return false;
  const std::string old = module_dir("." + id + ".old");
  if (is_dir(old) || std::rename(module_dir(id).c_str(), old.c_str()) != 0) return false;
  std::lock_guard<std::mutex> l(g_mu);
  if (!add_job({{}, old})) logf("module %s: its files go with the next install", id.c_str());   // the app is updating
  return true;
}

std::string update_sd_root(const char* self) {
  const std::string path = self ? self : "";
  // From the top: a copy of the install kept in another folder must not win over the one in use.
  for (size_t p = path.find('/'); p != std::string::npos; p = path.find('/', p + 1)) {
    uint64_t n = 0;
    if (file_size(path.substr(0, p) + "/steamgrator/wine/wine.nro", n)) return path.substr(0, p);
  }
  return "sdmc:";
}

bool update_swap_nro(const std::string& root, const char* self, std::string& msg) {
  const std::string pending = root + "/steamgrator/update/steamgrator.nro";
  uint64_t n = 0;
  if (!file_size(pending, n)) return false;
  if (!kSelfUpdate) {
    std::remove(pending.c_str());
    msg = "updates are off in this build: the waiting NRO was discarded";
    return false;
  }
  std::string target = self && *self ? self : "";
  if (target.empty() || !ends(lower(target), ".nro") || (!root.empty() && target.compare(0, root.size(), root) != 0))
    target = root + (exists(root + "/switch/steamgrator/steamgrator.nro") ? "/switch/steamgrator/steamgrator.nro" : "/switch/steamgrator.nro");
  if (n < 1024) {
    std::remove(pending.c_str());
    msg = "invalid new NRO (" + std::to_string(n) + " bytes): discarded";
    return false;
  }
  if (move_over(pending, target)) {
    msg = "new NRO installed at " + target;
    return true;
  }
  std::remove(pending.c_str());   // never loop on it
  msg = "could not move the new NRO to " + target + ": discarded";
  return false;
}
