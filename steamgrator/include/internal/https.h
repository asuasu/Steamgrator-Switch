// One-shot HTTP/1.1 request over plain TCP or TLS 1.2 (mbedTLS), with certificate verification against the OS trust store.
// Used for Steam Cloud, whose upload/download URLs are handed out by Steam together with the headers to send.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct HttpRequest {
  std::string method = "GET", host, path;
  int port = 0;                                              // 0 = 443 with TLS, 80 without
  bool tls = true;
  std::vector<std::pair<std::string, std::string>> headers;  // Host, Content-Length and Connection are added here
  std::vector<uint8_t> body;
};

// Returns the HTTP status, or -1 on transport/TLS error (then `err` says why).
// resp_headers (optional) gets the response header lines as sent, without the status line.
int http_request(const HttpRequest& req, std::vector<uint8_t>& resp_body, std::string& err, int timeout_ms = 60000, std::string* resp_headers = nullptr);

// TLS client stream over a socket the caller connected and keeps owning (the CM WebSocket). Not thread-safe: one user at a time.
struct TlsStream;
TlsStream* tls_open(intptr_t sock, const std::string& host, std::string& err, int timeout_ms);   // nullptr on failure (`err` says why)
bool tls_send(TlsStream* t, const void* p, size_t n);
size_t tls_recv(TlsStream* t, void* p, size_t n, int timeout_ms);   // 0 on close/error/timeout
bool tls_pending(TlsStream* t);   // decrypted bytes already buffered, which a readable() poll on the socket would miss
void tls_free(TlsStream* t);      // leaves the socket open
