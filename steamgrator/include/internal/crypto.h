#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
namespace crypto {
typedef std::vector<uint8_t> Bytes;
bool random(void* p, size_t n);
uint32_t crc32(const uint8_t* p, size_t n);
// RSA-OAEP(SHA1) with the Steam public-universe key.
bool rsa_encrypt_universe(const Bytes& in, Bytes& out);
// AES-256, the first 16 bytes are the ECB-encrypted IV.
bool symmetric_decrypt(const uint8_t key[32], const uint8_t* in, size_t n, Bytes& out);
void sha1(const uint8_t* p, size_t n, uint8_t out[20]);
// Used for the password login.
bool rsa_encrypt_pkcs1(const char* mod_hex, const char* exp_hex, const Bytes& in, Bytes& out);
// key_der is a SubjectPublicKeyInfo.
bool rsa_verify_sha1(const uint8_t* key_der, size_t key_len, const uint8_t* msg, size_t n, const uint8_t* sig, size_t sig_len);
// Signs app ownership tickets.
extern const uint8_t kSteamSystemKey[160];
// AES-256-CBC, IV = ECB(HMAC-SHA1(rand3+plain)[0..13]+rand3).
struct Channel {
  uint8_t key[32];
  bool encrypt(const uint8_t* in, size_t n, Bytes& out) const;
  bool decrypt(const uint8_t* in, size_t n, Bytes& out) const;
};
void ed25519_keypair(uint8_t pk[32], uint8_t sk[64], const uint8_t seed[32]);
}
