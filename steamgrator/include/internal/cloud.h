#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
#include "cm.h"

struct CloudFile {
  std::string name;               // relative to the app's remote folder
  std::vector<uint8_t> sha;
  uint64_t time = 0;              // unix seconds
  uint32_t size = 0;
  bool deleted = false;
  bool synced = true;
};

struct CloudList { uint64_t change = 0; bool delta = false; std::vector<CloudFile> files; };

struct CloudPut { std::string name; std::vector<uint8_t> data; uint64_t time = 0; };

// since = 0 returns everything.
bool cloud_changelist(sc_session& s, uint32_t appid, uint64_t since, CloudList& out);
bool cloud_download(sc_session& s, uint32_t appid, const std::string& name, std::vector<uint8_t>& data, CloudFile& meta);
// False (s.err set) if anything failed.
bool cloud_upload(sc_session& s, uint32_t appid, const std::vector<CloudPut>& puts, const std::vector<std::string>& dels);

enum ConflictChoice {
  kConflictSkip = 0,         // nobody to ask, both stay as they are
  kConflictKeepLocal = 1,
  kConflictKeepCloud = 2
};

enum SyncDecision {
  kSyncUpToDate = 0,
  kSyncDownloadCloud,
  kSyncUploadLocal,
  kSyncConflict,
  kSyncDeleteLocal,
  kSyncDeleteCloud
};

SyncDecision cloud_eval_sync(bool local_exists, const std::string& local_sha, uint64_t local_time,
                             bool cloud_exists, const std::string& cloud_sha, uint64_t cloud_time, bool cloud_deleted,
                             bool has_synced, const std::string& synced_sha, uint64_t synced_time);

typedef int (*ConflictResolverFn)(const char* name, uint64_t local_time, uint64_t cloud_time, uint64_t local_size, uint64_t cloud_size, void* user);

// STEAMGRATOR_CLOUD_CONFLICT skips the prompt.
int cloud_default_conflict_resolver(const char* name, uint64_t local_time, uint64_t cloud_time, uint64_t local_size, uint64_t cloud_size, void* user);

struct CloudSyncStats {
  int downloaded = 0;
  int uploaded = 0;
  int removed_local = 0;
  int removed_cloud = 0;
  int conflicts_resolved = 0;
};

bool cloud_sync_dir(sc_session& s, uint32_t appid, const std::filesystem::path& base, bool do_upload,
                    ConflictResolverFn resolver, void* user, CloudSyncStats* stats = nullptr);

bool cloud_upload_dir(sc_session& s, uint32_t appid, const std::filesystem::path& base, CloudSyncStats* stats = nullptr);

