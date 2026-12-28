// Blocking TCP sockets plus UDP datagrams (server queries): the only OS networking the core needs (port: add a backend here).
#pragma once
#include <cstddef>
#include <cstdint>
namespace net {
typedef intptr_t Sock;
const Sock kBad = -1;
Sock connect(const char* host, int port, int timeout_ms);  // kBad on failure
// Why this thread's last connect() failed, for logs.
const char* last_error();
uint32_t resolve4(const char* host);                       // first IPv4 address (host byte order), 0 on failure
bool send_all(Sock s, const void* p, size_t n);
bool recv_all(Sock s, void* p, size_t n, int timeout_ms);  // false on error/timeout/close
// Reads 1..n bytes; returns 0 on error/timeout/close.
size_t recv_some(Sock s, void* p, size_t n, int timeout_ms);
// True when data (or a close) is waiting; false on timeout. Lets a poll loop wait without risking a half-read frame.
bool readable(Sock s, int timeout_ms);
void close(Sock s);
// UDP (addresses in host byte order). The socket may send to broadcast addresses.
Sock udp_open();
bool udp_send(Sock s, uint32_t ip, uint16_t port, const void* p, size_t n);
// One datagram, or 0 on timeout/error; the sender goes to *ip / *port when given.
size_t udp_recv(Sock s, void* p, size_t n, int timeout_ms, uint32_t* ip = nullptr, uint16_t* port = nullptr);
Sock listen_loopback(int* port);            // 127.0.0.1 on a free port (written to *port)
Sock accept(Sock listener, int timeout_ms); // kBad on timeout
}
