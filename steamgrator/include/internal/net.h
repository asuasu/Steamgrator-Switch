// The only OS networking the core needs. Ports add a backend here.
#pragma once
#include <cstddef>
#include <cstdint>
namespace net {
typedef intptr_t Sock;
const Sock kBad = -1;
Sock connect(const char* host, int port, int timeout_ms);  // kBad on failure
// Per thread, for logs.
const char* last_error();
uint32_t resolve4(const char* host);                       // host byte order, 0 on failure
bool send_all(Sock s, const void* p, size_t n);
bool recv_all(Sock s, void* p, size_t n, int timeout_ms);  // false on error/timeout/close
// 0 on error/timeout/close.
size_t recv_some(Sock s, void* p, size_t n, int timeout_ms);
// True also when the peer closed. Lets a loop wait without reading half a frame.
bool readable(Sock s, int timeout_ms);
void close(Sock s);
// Addresses in host byte order.
Sock udp_open();
bool udp_send(Sock s, uint32_t ip, uint16_t port, const void* p, size_t n);
// 0 on timeout/error.
size_t udp_recv(Sock s, void* p, size_t n, int timeout_ms, uint32_t* ip = nullptr, uint16_t* port = nullptr);
Sock listen_loopback(int* port);            // port gets the free port it picked
Sock accept(Sock listener, int timeout_ms); // kBad on timeout
}
