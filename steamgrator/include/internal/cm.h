#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "crypto.h"
#include "net.h"
#include "pb.h"


struct CmMsg {
  uint32_t emsg = 0;
  bool proto = false;
  pb::Bytes header;  // CMsgProtoBufHeader (proto only)
  pb::Bytes body;
  uint64_t steamid = 0; int32_t session_id = 0; int32_t eresult = 2; uint64_t job_target = ~0ull; uint64_t job_source = ~0ull;  // from header
};

struct License {
  uint32_t package_id = 0; uint64_t token = 0;
  uint32_t time_created = 0, flags = 0, license_type = 0, owner_id = 0, payment_method = 0;
  int32_t minute_limit = 0, minutes_used = 0;
};
// What Steam says about the user's right to run one app (best license across all packages that contain it).
struct AppLicense { uint32_t earliest = 0, owner_id = 0, flags = 0; int32_t minute_limit = 0, minutes_used = 0; bool shared = false; };
struct LibApp { uint32_t appid; std::string name, type; };
struct PackageContents { uint32_t billing = 0; std::vector<uint32_t> apps, depots; };   // PICS package info

struct IssuedTicket { uint32_t appid, crc; std::vector<uint8_t> ticket; std::string server_secret; };
struct ValidatingTicket { uint64_t steamid; uint32_t appid, crc; std::vector<uint8_t> ticket; };   // a remote user's ticket we asked Steam about

struct CmWs;   // cm.cpp: the CM WebSocket (TLS stream, its lock, bytes read ahead)

constexpr int kLogonNoAnswer = -1;

struct sc_session {
  std::string lib_cache;             // sc_library_cache: names and types kept between fetches (lib.cpp)
  int lib_missing = 0;              // owned apps the last fetch could not name
  std::deque<std::string> connect_tokens;
  std::vector<IssuedTicket> issued;
  std::vector<ValidatingTicket> validating;
  uint32_t auth_list_seq = 0;       // CMsgClientAuthList.message_sequence
  bool last_ticket_acked = false;   // Steam listed the last issued ticket in its ClientAuthListAck
  bool got_licenses = false;
  std::vector<License> licenses;
  std::vector<LibApp> apps;
  std::set<uint32_t> owned_apps;
  std::map<uint32_t, AppLicense> app_license;
  std::map<uint32_t, PackageContents> packages;   // licensed packages, from lib_fetch
  std::map<uint32_t, uint32_t> app_change;        // PICS change number of each app lib_app_info looked up
  std::string cm_host; int cm_port = 0;
  std::string cm_dc;   // the CM's data center ("gru1", from the directory); names its P2P STUN host
  std::vector<std::pair<std::string, std::string>> cm_spare;   // not tried yet, a logon refused with 20/48 moves on to the next
  std::deque<CmMsg> queue;
  void (*tap)(sc_session&, const CmMsg&) = nullptr;   // sees every received message (also those a cm_call skips over)
  net::Sock sock = net::kBad;
  std::shared_ptr<CmWs> ws;         // set on a CM connection; null on the daemon link (plain frames)
  bool encrypted = false;
  crypto::Channel chan;
  uint64_t steamid = 0;
  int32_t session_id = 0;
  std::string err;
  int logon_eresult = 0;            // last logon: Steam's EResult, kLogonNoAnswer, or 0 when nothing was sent
  uint32_t routing_appid = 0;       // proto header routing_appid for app-scoped requests (leaderboards...)
  bool dead = false;                // connection lost (as opposed to a plain receive timeout)
  bool via_daemon = false;          // attached to the steamgrator daemon, which owns the CM connection (and answers it)
  int heartbeat_s = 9;
  uint32_t server_time = 0;         // Steam time at logon (unix), see server_time_now()
  uint64_t server_time_mono_ms = 0; // local monotonic clock when server_time was received
  std::string ip_country;
  uint32_t public_ip = 0;           // our address as Steam sees it (host order), from the logon response
  std::string status;  // human-readable current activity (e.g. file being downloaded)
  bool preparing = false;           // an install is checking the disk, nothing downloads yet; set before each progress call
  uint32_t prep_done = 0, prep_total = 0;   // files of the depot checked so far (total 0: manifest not here yet)
  uint64_t next_job = 1;
  // auth flow state
  uint64_t auth_client_id = 0; std::string auth_request_id; uint64_t auth_steamid = 0;
  std::vector<int> auth_guards; std::string refresh_token, account;
};


bool cm_connect(sc_session& s, const char* host, int port);
bool cm_send(sc_session& s, uint32_t emsg, const pb::Writer& body);
bool cm_send_reply(sc_session& s, uint32_t emsg, const pb::Writer& body, uint64_t job_target);
bool cm_recv(sc_session& s, CmMsg& m, int timeout_ms);
bool cm_logon_anonymous(sc_session& s);
// Unified-message call (Service.Method#1). Waits for the matching ServiceMethodResponse; eresult in `resp.eresult`.
bool cm_call(sc_session& s, const char* method, const pb::Writer& body, bool authed, CmMsg& resp);
bool cm_logon_token(sc_session& s, const std::string& account, const std::string& refresh_token);
// Shared by every process of this user. Ask logon_wait_s before connecting, to save the connection.
int logon_wait_s();                       // 0 = now
bool logon_count();                       // false = too many in the last hour
void logon_result(int eresult);             // sc_session::logon_eresult
bool logon_token_rejected(int eresult);     // only a new sign-in helps
// Game server logon: GSLT (non-empty token) or anonymous. See docs/auth.md.
bool cm_logon_gameserver(sc_session& s, const std::string& token, uint32_t appid);
bool auth_begin(sc_session& s, const std::string& account, const std::string& password);
bool auth_submit_code(sc_session& s, const std::string& code, int type);
int auth_poll(sc_session& s);
void on_license_list(sc_session& s, const CmMsg& m);
bool lib_fetch(sc_session& s, bool resolve_names = true);
struct Kv;
bool lib_app_info(sc_session& s, uint32_t appid, Kv& out);
void on_game_connect_tokens(sc_session& s, const CmMsg& m);
bool cm_get_networking_cert(sc_session& s, uint32_t appid, const uint8_t pubkey[32],
                            std::vector<uint8_t>& cert, uint64_t& ca_key_id, std::vector<uint8_t>& ca_signature);
// Raw packets (emsg + header + body, after channel decryption / before encryption), used by the daemon to relay traffic.
bool cm_send_raw(sc_session& s, const pb::Bytes& packet);
bool cm_recv_raw(sc_session& s, pb::Bytes& packet, int timeout_ms);
pb::Bytes cm_pack(const CmMsg& proto_msg);
uint32_t server_time_now(const sc_session& s);
uint64_t mono_ms();
// Time budget for waiting on a reply. Waits are bounded by time, not by message count: unrelated traffic (a burst of friend
// persona updates, for instance) must not make a request give up early.
struct Deadline {
  uint64_t end;
  explicit Deadline(int ms) : end(mono_ms() + uint64_t(ms)) {}
  bool left() const { return mono_ms() < end; }
  int ms() const { uint64_t n = mono_ms(); return n < end ? int(end - n) : 0; }
};
