#ifndef STEAMCORE_H
#define STEAMCORE_H
#include <stdint.h>
#ifdef _WIN32
#  ifdef STEAMCORE_BUILD
#    define SC_API __declspec(dllexport)
#  else
#    define SC_API __declspec(dllimport)
#  endif
#else
#  define SC_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif
typedef struct sc_session sc_session;

/* Guard types (EAuthSessionGuardType). */
enum { SC_GUARD_NONE = 1, SC_GUARD_EMAIL_CODE = 2, SC_GUARD_DEVICE_CODE = 3, SC_GUARD_DEVICE_CONFIRM = 4, SC_GUARD_EMAIL_CONFIRM = 5 };

SC_API const char* sc_version(void);
SC_API sc_session* sc_open(void);
SC_API void sc_close(sc_session*);
SC_API void sc_abort(sc_session*);
/* Return 1 on success, 0 on failure; sc_error() has the reason. */
SC_API int sc_connect(sc_session*, const char* host, int port);
SC_API int sc_logon_anonymous(sc_session*);
SC_API uint64_t sc_steamid(const sc_session*);
SC_API const char* sc_error(const sc_session*);

/* Password login: begin -> (guard) -> poll until token -> logon_token. */
SC_API int sc_auth_begin(sc_session*, const char* account, const char* password);
SC_API int sc_auth_guard_count(const sc_session*);
SC_API int sc_auth_guard_type(const sc_session*, int index);
SC_API int sc_auth_submit_code(sc_session*, const char* code, int guard_type);
/* 1 = token ready, 0 = pending (call again), -1 = error */
SC_API int sc_auth_poll(sc_session*);
SC_API const char* sc_refresh_token(const sc_session*);
SC_API int sc_logon_token(sc_session*, const char* account, const char* refresh_token);
/* Session daemon: one Steam logon shared by every local client. sc_daemon_run serves until idle for idle_seconds without
 * clients (0 = never exits). sc_daemon_attach makes a fresh session (from sc_open) logged on through the running daemon of
 * that account, with no new Steam logon; it returns 0 when no daemon is running. */
SC_API int sc_daemon_run(const char* account, const char* refresh_token, int idle_seconds);
SC_API int sc_daemon_attach(sc_session*, const char* account);
SC_API int sc_daemon_kill(void);   /* asks the running daemon to exit; 0 if none answered */
/* Library: sc_library_fetch waits for the license list, then resolves app names via PICS. */
/* File where the library keeps app names and types between fetches (Steam meters app info per account); set before
 * sc_library_fetch. sc_library_missing: owned apps the last fetch had to leave out, for lack of that budget. */
SC_API void sc_library_cache(sc_session*, const char* path);
SC_API int sc_library_missing(const sc_session*);
SC_API int sc_library_fetch(sc_session*);
SC_API int sc_library_count(const sc_session*);
SC_API uint32_t sc_library_appid(const sc_session*, int index);
SC_API const char* sc_library_name(const sc_session*, int index);
SC_API const char* sc_library_type(const sc_session*, int index);
/* Access to an app from the license list: 1 = own license, 2 = Family Sharing, 0 = none, -1 = the list could not be read. */
SC_API int sc_owns_app(sc_session*, uint32_t appid);
/* Dumps an app's PICS "appinfo" as indented text (caller frees with sc_free). Public apps work anonymously. */
SC_API char* sc_app_info_text(sc_session*, uint32_t appid);
/* The public branch's current build id (PICS appinfo depots/branches/public/buildid); 0 if unknown. */
SC_API uint32_t sc_app_public_buildid(sc_session*, uint32_t appid);
SC_API void sc_free(void*);
/* Downloads one depot manifest into dir. progress may be NULL. */
typedef void (*sc_progress_fn)(uint64_t done, uint64_t total, void* user);
SC_API int sc_depot_download(sc_session*, uint32_t appid, uint32_t depotid, uint64_t manifest_gid, const char* dir, sc_progress_fn progress, void* user);
/* Installs an app into <steamapps>/common/<installdir> and writes appmanifest_<id>.acf. os: "windows"/"linux"/"macos" (NULL = host). */
/* Launch executable + arguments + workingdir for this OS from the app's PICS appinfo (works for apps installed by other clients). */
SC_API int sc_app_launch_info(sc_session*, uint32_t appid, char* exe, int exe_cap, char* args, int args_cap, char* workdir, int workdir_cap);
/* Steam Cloud. list: "change <n>" then one line per file "name<TAB>size<TAB>unix time<TAB>sha1<TAB>state" (free with sc_free). */
SC_API char* sc_cloud_list(sc_session*, uint32_t appid);
SC_API int sc_cloud_get(sc_session*, uint32_t appid, const char* name, const char* out_path);
SC_API int sc_cloud_put(sc_session*, uint32_t appid, const char* name, const char* in_path);
SC_API int sc_cloud_delete(sc_session*, uint32_t appid, const char* name);
/* Conflict choice callback: return 1 = keep local, 2 = keep cloud */
typedef int (*sc_conflict_fn)(const char* name, uint64_t local_time, uint64_t cloud_time, uint64_t local_size, uint64_t cloud_size, void* user);
/* Bidirectional synchronization of app's cloud saves (<steamapps>/steamgrator/cloud/<account>/<appid>/remote).
 * Compares local vs cloud saves, downloads newer cloud saves, uploads newer local saves,
 * and calls resolver (or prompts user) when both were modified. Returns 1 on success, 0 on error. */
SC_API int sc_cloud_sync_app(sc_session* s, uint32_t appid, const char* steamapps_dir, int upload_after_pull, sc_conflict_fn resolver, void* user);
/* Uploads modified local saves to Steam Cloud after game exit. Returns 1 on success, 0 on error. */
SC_API int sc_cloud_upload_app(sc_session* s, uint32_t appid, const char* steamapps_dir);
SC_API int sc_app_install(sc_session*, uint32_t appid, const char* steamapps_dir, const char* os, const char* language, sc_progress_fn progress, void* user);
/* Auth session ticket for an owned app (logged-in user). Copies up to cap bytes into buf, sets *len (needed size)
 * and *handle (for sc_ticket_cancel). Returns 0 if buf is too small or on error. */
SC_API int sc_ticket_acked(const sc_session*);   /* Steam confirmed the last ticket in ClientAuthListAck */
SC_API int sc_get_auth_ticket(sc_session*, uint32_t appid, uint8_t* buf, uint32_t cap, uint32_t* len, uint32_t* handle);
/* Web API ticket (ISteamUser::GetAuthTicketForWebApi): bound to the identity of the service that will validate it. */
SC_API int sc_get_webapi_ticket(sc_session*, uint32_t appid, const char* identity, uint8_t* buf, uint32_t cap, uint32_t* len, uint32_t* handle);
SC_API void sc_ticket_cancel(sc_session*, uint32_t handle);
/* Local state helpers (no network). acf_get reads a top-level key of appmanifest_<id>.acf; returns its length (0 = missing).
 * Keys written by sc_app_install: name, installdir, buildid, sg_exe, sg_args, sg_owned (comma-separated app ids). */
SC_API int sc_acf_get(const char* steamapps_dir, uint32_t appid, const char* key, char* buf, int cap);
/* SteamID64 inside a refresh token (JWT "sub"), 0 if unparsable. */
SC_API uint64_t sc_token_steamid(const char* token);
/* Short description of what the session is doing right now (valid until the next call). */
SC_API const char* sc_status(const sc_session*);
/* Declares "playing appid" to Steam (needed before stats/tickets of that game); 0 = stop. */
SC_API int sc_games_played(sc_session*, uint32_t appid);
/* Text dump of the logged-in user's real stats and achievements for an app (caller frees with sc_free). */
SC_API char* sc_stats_dump(sc_session*, uint32_t appid);
/* Unlocks an achievement and notifies Steam servers. Returns 1 on success, 0 on error. */
SC_API int sc_achievement_unlock(sc_session*, uint32_t appid, const char* name);
/* Clears an achievement and notifies Steam servers. Returns 1 on success, 0 on error. */
SC_API int sc_achievement_clear(sc_session*, uint32_t appid, const char* name);
/* Sets an integer stat and stores it to Steam servers. Returns 1 on success, 0 on error. */
SC_API int sc_stat_set_int(sc_session*, uint32_t appid, const char* name, int32_t val);
/* Sets a float stat and stores it to Steam servers. Returns 1 on success, 0 on error. */
SC_API int sc_stat_set_float(sc_session*, uint32_t appid, const char* name, float val);
/* Real number of players currently in an app, and a text dump of a leaderboard (info + top entries); caller frees text with sc_free. */
SC_API int sc_current_players(sc_session*, uint32_t appid, int32_t* count);
SC_API char* sc_leaderboard_dump(sc_session*, uint32_t appid, const char* name);
/* Internet server list of an app from Steam's directory, one server per line (caller frees with sc_free):
 * ip:game_port 	 query_port 	 players 	 max_players 	 bots 	 ping 	 flags (1 password, 2 secure) 	 name 	 map. */
SC_API char* sc_server_list(sc_session*, uint32_t appid, const char* filter, int max_servers);
/* Per-user folder for files shared between steamgrator processes (daemon info, game mailboxes). */
SC_API const char* sc_user_dir(void);
/* Offline mode, see docs/offline.md. An account needs one online logon here first.
 * sc_offline_owns: 1 own license, 2 Family Sharing, 0 not owned, -1 no cache or another SteamID (0 = don't check). */
SC_API int sc_offline_owns(const char* account, uint64_t steamid, uint32_t appid);
SC_API uint64_t sc_offline_steamid(const char* account);                     /* 0 without a cache */
SC_API uint32_t sc_offline_validated(const char* account);                   /* 0 = never */
SC_API int sc_offline_persona(const char* account, char* buf, int cap);      /* persona name length; 0 if unknown */
SC_API int sc_offline_apps(const char* account, uint32_t* out, int cap);     /* the count may exceed cap, -1 no cache */
#ifdef __cplusplus
}
#endif
#endif
