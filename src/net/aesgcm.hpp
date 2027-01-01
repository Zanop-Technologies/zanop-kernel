#ifndef NET_AESGCM_HPP
#define NET_AESGCM_HPP
// AES-128 and AES-128-GCM (NIST SP 800-38D) for the TLS record layer.
//
// Own implementation, no external license constraints. AES-128 is the
// classic table-free S-box (computed at init from GF(2^8) inversion) with
// a straight key-schedule; GCM is CTR mode with GF(2^128) multiplication
// for the tag. The GHZ multiplier is bit-serial and NOT constant time --
// the same single-user posture as the rest of the kernel crypto.
//
// Exposed as: raw AES-128 block encrypt (the TLS PRF only needs the key
// schedule), and an AEADencrypt/decrypt pair matching the TLS 1.2
// AEAD cipher suite (RFC 5246 section 6.2.3.3: explicit 8-byte nonce,
// tag appended to the ciphertext).
#include "../types.hpp"

namespace Net {
namespace AesGcm {

constexpr size_t KEY_LEN = 16;      // AES-128
constexpr size_t BLOCK_LEN = 16;
constexpr size_t TAG_LEN = 16;
constexpr size_t NONCE_LEN = 12;    // GCM standard nonce

struct KeySchedule {
    // 11 round keys of 16 bytes (round 0..10)
    uint8_t round_keys[11][BLOCK_LEN];
};

void key_expand(KeySchedule& ks, const uint8_t key[KEY_LEN]);
// One raw AES-128 block encryption (16 bytes in place).
void encrypt_block(const KeySchedule& ks, uint8_t block[BLOCK_LEN]);

// AEAD encrypt: in-place on the payload, tag written to out_tag.
// `ad` (additional data) may be null when ad_len == 0.
void seal(const KeySchedule& ks,
          const uint8_t nonce[NONCE_LEN],
          const uint8_t* ad, size_t ad_len,
          uint8_t* data, size_t data_len,
          uint8_t out_tag[TAG_LEN]);

// AEAD decrypt: verifies the tag first; on mismatch returns false and
// leaves `data` untouched. On success decrypts in place.
bool open(const KeySchedule& ks,
          const uint8_t nonce[NONCE_LEN],
          const uint8_t* ad, size_t ad_len,
          uint8_t* data, size_t data_len,
          const uint8_t tag[TAG_LEN]);

// CCM mode (NIST SP 800-38C) used by 802.11i CCMP: 13-byte nonce, 8-byte
// MIC, arbitrary-length payload.  Kept here because it reuses the AES-128
// block function and lives next to GCM in the same module.
constexpr size_t CCM_NONCE_LEN = 13;
constexpr size_t CCM_MIC_LEN = 8;
void ccm_seal(const KeySchedule& ks, const uint8_t nonce[CCM_NONCE_LEN],
              const uint8_t* ad, size_t ad_len,
              uint8_t* data, size_t data_len,
              uint8_t mic[CCM_MIC_LEN]);
bool ccm_open(const KeySchedule& ks, const uint8_t nonce[CCM_NONCE_LEN],
              const uint8_t* ad, size_t ad_len,
              uint8_t* data, size_t data_len,
              const uint8_t mic[CCM_MIC_LEN]);

} // namespace AesGcm
} // namespace Net
#endif
