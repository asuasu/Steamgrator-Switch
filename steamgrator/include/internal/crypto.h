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
// Depot/manifest decrypt: AES-256, first 16 bytes = ECB-encrypted IV, rest CBC/PKCS7.
bool symmetric_decrypt(const uint8_t key[32], const uint8_t* in, size_t n, Bytes& out);
void sha1(const uint8_t* p, size_t n, uint8_t out[20]);
// RSA PKCS#1 v1.5 with a hex modulus/exponent (password encryption for the auth service).
bool rsa_encrypt_pkcs1(const char* mod_hex, const char* exp_hex, const Bytes& in, Bytes& out);
// RSA PKCS#1 v1.5 SHA-1 signature check with a DER SubjectPublicKeyInfo key (app ownership tickets).
bool rsa_verify_sha1(const uint8_t* key_der, size_t key_len, const uint8_t* msg, size_t n, const uint8_t* sig, size_t sig_len);
// Steam's "System" key (steamclient64.dll key table, first entry): signs app ownership tickets.
extern const uint8_t kSteamSystemKey[160];
// Steam "HMAC IV" channel cipher (AES-256-CBC/PKCS7, IV = ECB(HMAC-SHA1(rand3+plain)[0..13]+rand3)).
struct Channel {
  uint8_t key[32];
  bool encrypt(const uint8_t* in, size_t n, Bytes& out) const;
  bool decrypt(const uint8_t* in, size_t n, Bytes& out) const;
};
void ed25519_keypair(uint8_t pk[32], uint8_t sk[64], const uint8_t seed[32]);
}
