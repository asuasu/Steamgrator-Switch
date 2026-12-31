// No app state here, so it can be tested on the PC.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

struct ZSTD_DCtx_s;

struct PcInfo {
  std::string ip, name;
  const char* how = "";
  int http = 0, lib = 0;   // 0 when that service is off
  bool ok() const { return !ip.empty(); }
};
struct PcGame { uint32_t build = 0; uint64_t size = 0; std::string name; };
struct PcFile { bool dir = false; uint64_t size = 0; long long time = 0; std::string path; };

// first gets a head start before the broadcast.
bool pc_find(PcInfo& out, int ms, const std::function<bool()>& stop, const std::string& first = "", std::string* asked = nullptr);
// Falls back to the usual ports in case only discovery is blocked.
bool pc_at(PcInfo& out, const std::string& ip, int ms, const std::function<bool()>& stop);
std::string pc_parse_ip(const std::string& typed);
bool pc_reachable(const std::string& ip, int port, int ms);
// host:port of the proxy in the console's internet settings, empty when off. login: it is set to ask for a user name.
std::string pc_system_proxy(bool& login);
std::string pc_pick_proxy(const std::string& configured, const PcInfo& pc);

// Not thread-safe.
class PcClient {
 public:
  ~PcClient() { close(); }
  bool open(const std::string& ip, int port);
  void close();
  // err is empty on success.
  bool ask(const std::string& line, std::string& body, std::string& err);
  bool list(std::map<uint32_t, PcGame>& out, std::string& err);
  bool tree(uint32_t appid, std::vector<PcFile>& out, std::string& err);
  bool send(const std::string& line);
  bool receive(std::string& body, std::string& err);
  bool can_pack();   // false with a proxy older than PACK
  // The answer to PACK, always body.size() bytes. scratch and zstd are kept between calls.
  bool receive_packed(std::string& body, std::string& scratch, ZSTD_DCtx_s* zstd, std::string& err);
  void shutdown();   // called from another thread
  int wait_ms = 8000;
  std::string why;   // of the last "network" error, for the log

 private:
  bool get(char* p, size_t n);
  int fd_ = -1;
};

struct PcCopyStats {
  bool packed = false;
  int connections = 0;
  uint64_t written = 0;
  std::string why;
};

// Resumes from the journal, files without a line there are copied again. Returns "" or the error.
std::string pc_copy(const std::string& ip, int port, uint32_t appid, const std::vector<PcFile>& files, const std::string& dir,
                    const std::string& journal, const std::function<bool(uint64_t, uint64_t)>& progress,
                    PcCopyStats* stats = nullptr);
uint64_t pc_copy_left(const std::vector<PcFile>& files, const std::string& dir, const std::string& journal);
