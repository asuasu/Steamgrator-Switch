#pragma once
#include <cstdint>
#include <string>

struct LibraryHost {
  bool (*client_ok)(uint32_t net_ip);              // local network only
  void (*seen)(const std::string& ip);
  void (*log)(const char* fmt, ...);
  void (*count)(long long bytes);
};

// -1 when Steam isn't installed.
int library_scan(const std::string& steam_dir);
// Returns right away, it runs on its own threads.
void library_serve(uintptr_t listener, const LibraryHost& host);
