// Steam Cloud (Cloud service over the CM connection; file bytes move over the HTTP(S) URLs Steam hands out).
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
#include "cm.h"

struct CloudFile {
  std::string name;               // path inside the app's remote folder
  std::vector<uint8_t> sha;       // SHA-1 of the file contents
  uint64_t time = 0;              // unix seconds
  uint32_t size = 0;
  bool deleted = false;           // deleted on the server (tombstone)
  bool synced = true;             // persisted (false: forgotten / not meant to be synced)
};

struct CloudList { uint64_t change = 0; bool delta = false; std::vector<CloudFile> files; };

struct CloudPut { std::string name; std::vector<uint8_t> data; uint64_t time = 0; };

// Files that changed after change number `since` (0 = everything).
bool cloud_changelist(sc_session& s, uint32_t appid, uint64_t since, CloudList& out);
// Downloads one file and verifies its SHA-1.
bool cloud_download(sc_session& s, uint32_t appid, const std::string& name, std::vector<uint8_t>& data, CloudFile& meta);
// Uploads and deletes files as one batch. Returns false (s.err set) if anything failed; the batch is then closed as failed.
bool cloud_upload(sc_session& s, uint32_t appid, const std::vector<CloudPut>& puts, const std::vector<std::string>& dels);

// Conflict resolution choices
enum ConflictChoice {
  kConflictSkip = 0,         // nobody to ask, both stay as they are
  kConflictKeepLocal = 1,
  kConflictKeepCloud = 2
};

// Decisions produced by comparing local save, cloud save, and baseline sync state
enum SyncDecision {
  kSyncUpToDate = 0,
  kSyncDownloadCloud,
  kSyncUploadLocal,
  kSyncConflict,
  kSyncDeleteLocal,
  kSyncDeleteCloud
};

// Pure logic evaluator for sync decisions
SyncDecision cloud_eval_sync(bool local_exists, const std::string& local_sha, uint64_t local_time,
                             bool cloud_exists, const std::string& cloud_sha, uint64_t cloud_time, bool cloud_deleted,
                             bool has_synced, const std::string& synced_sha, uint64_t synced_time);

// Callback to resolve a conflict when both local and cloud copies were modified
typedef int (*ConflictResolverFn)(const char* name, uint64_t local_time, uint64_t cloud_time, uint64_t local_size, uint64_t cloud_size, void* user);

// Default interactive prompt (supports STEAMGRATOR_CLOUD_CONFLICT env, terminal tty prompt, or Windows MessageBox)
int cloud_default_conflict_resolver(const char* name, uint64_t local_time, uint64_t cloud_time, uint64_t local_size, uint64_t cloud_size, void* user);

struct CloudSyncStats {
  int downloaded = 0;
  int uploaded = 0;
  int removed_local = 0;
  int removed_cloud = 0;
  int conflicts_resolved = 0;
};

// Full synchronization of local saves in <base>/remote against Steam Cloud
bool cloud_sync_dir(sc_session& s, uint32_t appid, const std::filesystem::path& base, bool do_upload,
                    ConflictResolverFn resolver, void* user, CloudSyncStats* stats = nullptr);

// Quick upload of any modified saves in <base>/remote to Steam Cloud (e.g. upon game exit)
bool cloud_upload_dir(sc_session& s, uint32_t appid, const std::filesystem::path& base, CloudSyncStats* stats = nullptr);

