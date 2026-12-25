// The core's http_request opens a new connection per request, and on the console the TLS handshake is most of a
// cover's time.
// Not thread-safe, use one per thread.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct TlsStream;

struct CdnTiming {
  uint32_t connect_ms = 0;
  uint32_t tls_ms = 0;
  uint32_t http_ms = 0;
  bool reused = false;
};

class KeepAlive {
 public:
  explicit KeepAlive(const std::string& host, int port = 443, bool tls = true) : host_(host), port_(port), tls_(tls) {}
  ~KeepAlive() { close(); }
  KeepAlive(const KeepAlive&) = delete;
  KeepAlive& operator=(const KeepAlive&) = delete;

  int get(const std::string& path, std::vector<uint8_t>& body, std::string& err, size_t max_body, int timeout_ms,
          CdnTiming* timing = nullptr);
  void close();
  bool is_open() const { return sock_ != -1; }
  int connections() const { return connections_; }

  static constexpr int kMaxUses = 100;

 private:
  int attempt(const std::string& path, std::vector<uint8_t>& body, std::string& err, size_t max_body, int timeout_ms,
              CdnTiming& t, bool& retry);
  bool send(const std::string& s);
  bool fill(std::vector<uint8_t>& buf, int timeout_ms);

  std::string host_;
  int port_;
  bool tls_;
  intptr_t sock_ = -1;
  TlsStream* t_ = nullptr;
  int uses_ = 0, connections_ = 0;
};
