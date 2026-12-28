#include "drm_files.h"
#include <sys/stat.h>
#include <zlib.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "https.h"
#include "mbedtls/sha256.h"

namespace {
// Read from inside the zip. The hash is of the DLL.
// shortcut: Valve may delete this package some day, then point to a newer one.
constexpr const char* kHost = "client-update.akamai.steamstatic.com";
constexpr const char* kPackage = "/bins_win32.zip.23e34a6d4b10596a44561a5100dac5585d2517da";
struct DrmFile {
  const char* name;
  uint32_t offset, packed, size;
  const char* sha256;
};
constexpr DrmFile kFiles[] = {
  {"stubhelper.dll", 12191209, 111863, 200856, "3a9cb2108001d5bde5bdeb49c36436ce484e3ccec370330fd06e34933ec877b7"},
  {"stubhelper64.dll", 12303117, 126110, 263320, "7766b0afb01b1fc6a223d795d08be2f6f965f41d9a18e25829975f3eff812a34"},
};

bool exists(const std::string& path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0;
}

bool unpack(const DrmFile& f, std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
  out.resize(f.size);
  z_stream z = {};
  if (inflateInit2(&z, -MAX_WBITS) != Z_OK) return false;
  z.next_in = in.data();
  z.avail_in = uInt(in.size());
  z.next_out = out.data();
  z.avail_out = uInt(out.size());
  const int r = inflate(&z, Z_FINISH);
  inflateEnd(&z);
  if (r != Z_STREAM_END || z.avail_out) return false;
  uint8_t d[32];
  char hex[65];
  if (mbedtls_sha256(out.data(), out.size(), d, 0) != 0) return false;
  for (int i = 0; i < 32; i++) std::snprintf(hex + i * 2, 3, "%02x", d[i]);
  return !std::strcmp(hex, f.sha256);
}

bool get(const DrmFile& f, const std::string& path, std::string& err) {
  HttpRequest rq;
  rq.host = kHost;
  rq.path = kPackage;
  rq.tls = false;
  rq.headers = {{"Range", "bytes=" + std::to_string(f.offset) + "-" + std::to_string(f.offset + f.packed - 1)}};
  std::vector<uint8_t> packed, dll;
  const int status = http_request(rq, packed, err, 15000);
  if (status != 206) {
    if (status >= 0) err = "HTTP " + std::to_string(status);
    return false;
  }
  if (packed.size() != f.packed || !unpack(f, packed, dll)) {
    err = "the downloaded file is damaged";
    return false;
  }
  const std::string tmp = path + ".new";
  FILE* fp = std::fopen(tmp.c_str(), "wb");
  bool ok = fp && std::fwrite(dll.data(), 1, dll.size(), fp) == dll.size();
  if (fp && std::fclose(fp) != 0) ok = false;
  if (ok && std::rename(tmp.c_str(), path.c_str()) == 0) return true;
  std::remove(tmp.c_str());
  err = "cannot write " + path;
  return false;
}
}

bool drm_files_missing(const std::string& dir) {
  if (!exists(dir + "/steamclient.dll")) return false;   // no Wine on this card
  for (const DrmFile& f : kFiles)
    if (!exists(dir + "/" + f.name)) return true;
  return false;
}

bool drm_files_get(const std::string& dir, std::string& err) {
  for (const DrmFile& f : kFiles) {
    const std::string path = dir + "/" + f.name;
    if (exists(path)) continue;
    if (!get(f, path, err)) {
      err = std::string(f.name) + ": " + err;
      return false;
    }
  }
  return true;
}
