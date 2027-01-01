// AES-128 + GCM -- see aesgcm.hpp for scope and limits.
#include "aesgcm.hpp"

namespace Net {
namespace AesGcm {
namespace {

// ---- GF(2^8) arithmetic (AES polynomial 0x11B) ----

uint8_t gf_mul8(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        bool hi = a & 0x80;
        a = (uint8_t)(a << 1);
        if (hi) a ^= 0x1B;
        b >>= 1;
    }
    return r;
}

uint8_t gf_inv8(uint8_t v) {
    if (v == 0) return 0;
    for (uint8_t y = 1;; ++y)
        if (gf_mul8(v, y) == 1) return y;
}

uint8_t sbox_val(uint8_t b) {
    uint8_t inv = gf_inv8(b);
    uint8_t r = 0;
    for (int i = 0; i < 8; ++i) {
        // s_i = inv_i ^ inv_{i+4} ^ inv_{i+5} ^ inv_{i+6} ^ inv_{i+7} ^ c_i
        int bit = ((inv >> i) & 1)
                ^ ((inv >> ((i + 4) % 8)) & 1)
                ^ ((inv >> ((i + 5) % 8)) & 1)
                ^ ((inv >> ((i + 6) % 8)) & 1)
                ^ ((inv >> ((i + 7) % 8)) & 1)
                ^ ((0x63 >> i) & 1);
        r |= (uint8_t)(bit << i);
    }
    return r;
}

// ---- GF(2^128) for GHASH (NIST bit order: block bit 0 = x^0 is the MSB
// of byte 0) ----

struct Block128 { uint8_t b[16]; };

void gf128_mul(Block128& X, const Block128& H) {
    Block128 Z{};
    Block128 V = H;
    for (int i = 0; i < 128; ++i) {
        if ((X.b[i / 8] >> (7 - i % 8)) & 1) {
            for (int k = 0; k < 16; ++k) Z.b[k] ^= V.b[k];
        }
        // V = V * x  (SP 800-38D Algorithm 1: right shift, reduce by R)
        bool lsb = V.b[15] & 1;        // coefficient of x^127
        for (int k = 15; k > 0; --k)
            V.b[k] = (uint8_t)((V.b[k] >> 1) | (uint8_t)(V.b[k - 1] << 7));
        V.b[0] >>= 1;
        if (lsb) V.b[0] ^= 0xE1;       // R = 11100001 || 0^120
    }
    X = Z;
}

// Y = GHASH of ad || pad || ct || pad || len block, starting from Y0.
void ghash(Block128& Y, const uint8_t* ad, size_t ad_len,
           const uint8_t* ct, size_t ct_len, const Block128& H) {
    auto absorb = [&](const uint8_t* p, size_t len) {
        size_t full = len / 16;
        for (size_t i = 0; i < full; ++i) {
            for (int k = 0; k < 16; ++k) Y.b[k] ^= p[i * 16 + k];
            gf128_mul(Y, H);
        }
        size_t rem = len % 16;
        if (rem) {
            for (size_t k = 0; k < rem; ++k) Y.b[k] ^= p[full * 16 + k];
            gf128_mul(Y, H);
        }
    };
    absorb(ad, ad_len);
    absorb(ct, ct_len);
    uint8_t lens[16];
    uint64_t ad_bits = (uint64_t)ad_len * 8;
    uint64_t ct_bits = (uint64_t)ct_len * 8;
    for (int i = 0; i < 8; ++i) lens[i] = (uint8_t)(ad_bits >> (56 - 8 * i));
    for (int i = 0; i < 8; ++i) lens[8 + i] = (uint8_t)(ct_bits >> (56 - 8 * i));
    for (int k = 0; k < 16; ++k) Y.b[k] ^= lens[k];
    gf128_mul(Y, H);
}

// J0 = nonce || 0x00000001 (nonce is exactly 12 bytes here)
void make_j0(Block128& j0, const uint8_t nonce[NONCE_LEN]) {
    memcpy(j0.b, nonce, NONCE_LEN);
    j0.b[12] = 0; j0.b[13] = 0; j0.b[14] = 0; j0.b[15] = 1;
}

void inc32(Block128& b) {
    for (int i = 15; i >= 12; --i)
        if (++b.b[i] != 0) break;
}

void ctr_xor(const KeySchedule& ks, const Block128& iv, uint8_t* data, size_t len) {
    Block128 ctr = iv, stream;
    size_t off = 0;
    while (off < len) {
        stream = ctr;
        encrypt_block(ks, stream.b);
        size_t n = len - off < 16 ? len - off : 16;
        for (size_t k = 0; k < n; ++k) data[off + k] ^= stream.b[k];
        off += n;
        if (off < len) inc32(ctr);
    }
}

} // namespace

void key_expand(KeySchedule& ks, const uint8_t key[KEY_LEN]) {
    static const uint8_t rcon[10] = {0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1B,0x36};
    memcpy(ks.round_keys[0], key, KEY_LEN);
    for (int r = 1; r <= 10; ++r) {
        const uint8_t* prev = ks.round_keys[r - 1];
        uint8_t* cur = ks.round_keys[r];
        uint8_t t[4] = {                       // RotWord + SubWord + Rcon
            sbox_val(prev[13]), sbox_val(prev[14]),
            sbox_val(prev[15]), sbox_val(prev[12])
        };
        t[0] ^= rcon[r - 1];
        for (int i = 0; i < 4; ++i) cur[i] = (uint8_t)(prev[i] ^ t[i]);
        for (int i = 4; i < 16; ++i) cur[i] = (uint8_t)(prev[i] ^ cur[i - 4]);
    }
}

void encrypt_block(const KeySchedule& ks, uint8_t block[BLOCK_LEN]) {
    for (int i = 0; i < 16; ++i) block[i] ^= ks.round_keys[0][i];
    for (int r = 1; r <= 10; ++r) {
        for (int i = 0; i < 16; ++i) block[i] = sbox_val(block[i]);
        // ShiftRows: state byte i is row i%4, column i/4 (row r shifts left r)
        uint8_t t;
        t = block[1];  block[1]  = block[5];  block[5]  = block[9];  block[9]  = block[13]; block[13] = t;
        t = block[2];  block[2]  = block[10]; block[10] = t;
        t = block[6];  block[6]  = block[14]; block[14] = t;
        t = block[15]; block[15] = block[11]; block[11] = block[7]; block[7]  = block[3];  block[3]  = t;
        if (r != 10) {                         // MixColumns
            for (int c = 0; c < 4; ++c) {
                uint8_t a0 = block[c*4], a1 = block[c*4+1],
                        a2 = block[c*4+2], a3 = block[c*4+3];
                block[c*4+0] = (uint8_t)(gf_mul8(a0, 2) ^ gf_mul8(a1, 3) ^ a2 ^ a3);
                block[c*4+1] = (uint8_t)(a0 ^ gf_mul8(a1, 2) ^ gf_mul8(a2, 3) ^ a3);
                block[c*4+2] = (uint8_t)(a0 ^ a1 ^ gf_mul8(a2, 2) ^ gf_mul8(a3, 3));
                block[c*4+3] = (uint8_t)(gf_mul8(a0, 3) ^ a1 ^ a2 ^ gf_mul8(a3, 2));
            }
        }
        for (int i = 0; i < 16; ++i) block[i] ^= ks.round_keys[r][i];
    }
}

void seal(const KeySchedule& ks,
          const uint8_t nonce[NONCE_LEN],
          const uint8_t* ad, size_t ad_len,
          uint8_t* data, size_t data_len,
          uint8_t out_tag[TAG_LEN]) {
    Block128 j0;
    make_j0(j0, nonce);

    // H = AES_K(0^128)
    Block128 H{};
    encrypt_block(ks, H.b);

    // Encrypt: CTR starting at J0 + 1
    Block128 ctr = j0;
    inc32(ctr);
    ctr_xor(ks, ctr, data, data_len);

    // Tag = GHASH(A || C || len) ^ AES_K(J0)
    Block128 Y{};
    ghash(Y, ad, ad_len, data, data_len, H);
    Block128 e0 = j0;
    encrypt_block(ks, e0.b);
    for (size_t k = 0; k < TAG_LEN; ++k) out_tag[k] = (uint8_t)(Y.b[k] ^ e0.b[k]);
}

bool open(const KeySchedule& ks,
          const uint8_t nonce[NONCE_LEN],
          const uint8_t* ad, size_t ad_len,
          uint8_t* data, size_t data_len,
          const uint8_t tag[TAG_LEN]) {
    Block128 j0;
    make_j0(j0, nonce);

    Block128 H{};
    encrypt_block(ks, H.b);

    // Verify the tag over the (still encrypted) ciphertext first.
    Block128 Y{};
    ghash(Y, ad, ad_len, data, data_len, H);
    Block128 e0 = j0;
    encrypt_block(ks, e0.b);
    uint8_t diff = 0;
    for (size_t k = 0; k < TAG_LEN; ++k) diff |= (uint8_t)(Y.b[k] ^ e0.b[k] ^ tag[k]);
    if (diff != 0) return false;

    Block128 ctr = j0;
    inc32(ctr);
    ctr_xor(ks, ctr, data, data_len);
    return true;
}


// ---------------------------------------------------------------------------
// CCM (SP 800-38C) for 802.11i CCMP: 13-byte nonce, 8-byte MIC, 2-byte
// length field (L=2), Adata-encoded AAD (l(a) + a).
// ---------------------------------------------------------------------------
namespace {

void ccm_b0(uint8_t b0[16], const uint8_t nonce[CCM_NONCE_LEN], size_t ad_len,
            size_t msg_len) {
    for (int i = 0; i < 16; ++i) b0[i] = 0;
    // Adata bit 6, M' = (8-2)/2 = 3 -> bits 5..3, L' = L-1 = 1.
    b0[0] = static_cast<uint8_t>((ad_len > 0 ? 0x40u : 0u) |
                                 (((CCM_MIC_LEN - 2) / 2) << 3) | 1u);
    for (size_t i = 0; i < CCM_NONCE_LEN; ++i) b0[1 + i] = nonce[i];
    b0[14] = static_cast<uint8_t>(msg_len >> 8);
    b0[15] = static_cast<uint8_t>(msg_len & 0xFF);
}

void ccm_ctr_block(uint8_t out[16], const uint8_t nonce[CCM_NONCE_LEN], uint16_t counter) {
    for (int i = 0; i < 16; ++i) out[i] = 0;
    out[0] = 1;                                   // L = 2: flags = L-1 = 1
    for (size_t i = 0; i < CCM_NONCE_LEN; ++i) out[1 + i] = nonce[i];
    out[14] = static_cast<uint8_t>(counter >> 8);
    out[15] = static_cast<uint8_t>(counter & 0xFF);
}

// CBC-MAC over B0 || AAD || payload; `payload` is plaintext.
void ccm_cbc_mac(const KeySchedule& ks, const uint8_t b0[16],
                 const uint8_t* ad, size_t ad_len,
                 const uint8_t* payload, size_t payload_len,
                 uint8_t x[16]) {
    for (int i = 0; i < 16; ++i) x[i] = 0;
    for (int i = 0; i < 16; ++i) x[i] ^= b0[i];
    encrypt_block(ks, x);
    if (ad_len > 0) {
        // l(a) is 2 bytes when the AAD length fits (always the case for CCMP
        // which carries a 22-byte masked header).
        uint8_t block[16];
        size_t pos = 0;
        // Encode length || AAD in 16-byte blocks fed to CBC-MAC.
        uint8_t aad_buf[64];
        if (ad_len + 2 > sizeof(aad_buf)) return;
        aad_buf[0] = static_cast<uint8_t>(ad_len >> 8);
        aad_buf[1] = static_cast<uint8_t>(ad_len & 0xFF);
        for (size_t i = 0; i < ad_len; ++i) aad_buf[2 + i] = ad[i];
        const size_t total = ad_len + 2;
        while (pos < total) {
            const size_t take = (total - pos) < 16 ? (total - pos) : 16;
            for (int i = 0; i < 16; ++i) block[i] = 0;
            for (size_t i = 0; i < take; ++i) block[i] = aad_buf[pos + i];
            for (int i = 0; i < 16; ++i) x[i] ^= block[i];
            encrypt_block(ks, x);
            pos += take;
        }
    }
    size_t pos = 0;
    while (pos < payload_len) {
        const size_t take = (payload_len - pos) < 16 ? (payload_len - pos) : 16;
        uint8_t block[16];
        for (int i = 0; i < 16; ++i) block[i] = 0;
        for (size_t i = 0; i < take; ++i) block[i] = payload[pos + i];
        for (int i = 0; i < 16; ++i) x[i] ^= block[i];
        encrypt_block(ks, x);
        pos += take;
    }
}

void ccm_ctr(const KeySchedule& ks, const uint8_t nonce[CCM_NONCE_LEN],
             uint8_t* data, size_t len) {
    uint16_t counter = 1;
    size_t pos = 0;
    while (pos < len) {
        uint8_t block[16];
        ccm_ctr_block(block, nonce, counter++);
        encrypt_block(ks, block);
        const size_t take = (len - pos) < 16 ? (len - pos) : 16;
        for (size_t i = 0; i < take; ++i) data[pos + i] ^= block[i];
        pos += take;
    }
}

} // namespace

void ccm_seal(const KeySchedule& ks, const uint8_t nonce[CCM_NONCE_LEN],
              const uint8_t* ad, size_t ad_len,
              uint8_t* data, size_t data_len,
              uint8_t mic[CCM_MIC_LEN]) {
    uint8_t b0[16];
    ccm_b0(b0, nonce, ad_len, data_len);
    uint8_t x[16];
    ccm_cbc_mac(ks, b0, ad, ad_len, data, data_len, x);
    uint8_t a0[16];
    ccm_ctr_block(a0, nonce, 0);
    encrypt_block(ks, a0);
    for (size_t i = 0; i < CCM_MIC_LEN; ++i) mic[i] = static_cast<uint8_t>(x[i] ^ a0[i]);
    ccm_ctr(ks, nonce, data, data_len);
}

bool ccm_open(const KeySchedule& ks, const uint8_t nonce[CCM_NONCE_LEN],
              const uint8_t* ad, size_t ad_len,
              uint8_t* data, size_t data_len,
              const uint8_t mic[CCM_MIC_LEN]) {
    uint8_t b0[16];
    ccm_b0(b0, nonce, ad_len, data_len);
    uint8_t x[16];
    uint8_t a0[16];
    ccm_ctr_block(a0, nonce, 0);
    encrypt_block(ks, a0);
    // Decrypt first, then compute the CBC-MAC over the plaintext.
    uint8_t tmp[2048];
    if (data_len > sizeof(tmp)) return false;
    for (size_t i = 0; i < data_len; ++i) tmp[i] = data[i];
    ccm_ctr(ks, nonce, tmp, data_len);
    ccm_cbc_mac(ks, b0, ad, ad_len, tmp, data_len, x);
    uint8_t diff = 0;
    for (size_t i = 0; i < CCM_MIC_LEN; ++i) {
        diff |= static_cast<uint8_t>(x[i] ^ a0[i] ^ mic[i]);
    }
    if (diff != 0) return false;
    for (size_t i = 0; i < data_len; ++i) data[i] = tmp[i];
    return true;
}

} // namespace AesGcm
} // namespace Net
