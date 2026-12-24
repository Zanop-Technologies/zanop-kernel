// Host tests for AES-128-GCM against NIST test vectors:
//   * FIPS-197 AES-128 single block vector
//   * NIST GCM Test Case 3 (SP 800-38D) and Test Case 4
//   * a corrupted-tag roundtrip through open()
#include "net/aesgcm.hpp"
#include <stdio.h>

using namespace Net::AesGcm;

static int failures = 0;

static void check(const char* name, bool ok) {
    printf("%-40s %s\n", name, ok ? "PASS" : "FAIL");
    if (!ok) ++failures;
}

int main() {
    // FIPS-197 Appendix C.1: AES-128 single block
    {
        KeySchedule ks;
        const uint8_t key[16] = {0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,
                                 0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f};
        uint8_t block[16] = {0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,
                             0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
        const uint8_t expect[16] = {0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,
                                    0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a};
        key_expand(ks, key);
        encrypt_block(ks, block);
        check("FIPS-197 C.1 AES-128 block", memcmp(block, expect, 16) == 0);
    }

    // NIST SP 800-38D Test Case 3
    {
        KeySchedule ks;
        const uint8_t key[16] = {0xfe,0xff,0xe9,0x92,0x86,0x65,0x73,0x1c,
                                 0x6d,0x6a,0x8f,0x94,0x67,0x30,0x83,0x08};
        const uint8_t nonce[12] = {0xca,0xfe,0xba,0xbe,0xfa,0xce,0xdb,0xad,
                                   0xde,0xca,0xf8,0x88};
        uint8_t pt[4] = {0xd9,0x31,0x32,0x25};
        const uint8_t expect_ct[4] = {0x42,0x83,0x1e,0xc2};
        const uint8_t expect_tag[16] = {0x4d,0x5c,0x2a,0xf3,0x27,0xcd,0x8a,0x44,
                                        0x3e,0xf7,0x2e,0x83,0x5d,0x94,0x87,0x0b};
        uint8_t data[4], tag[16];
        memcpy(data, pt, 4);
        key_expand(ks, key);
        seal(ks, nonce, nullptr, 0, data, 4, tag);
        bool ok = memcmp(data, expect_ct, 4) == 0 &&
                  memcmp(tag, expect_tag, 16) == 0;
        check("NIST GCM test case 3", ok);
        // decrypt back
        ok = open(ks, nonce, nullptr, 0, data, 4, tag) && memcmp(data, pt, 4) == 0;
        check("NIST GCM case 3 roundtrip", ok);
    }

    // NIST SP 800-38D Test Case 4 (one full block of plaintext)
    {
        KeySchedule ks;
        const uint8_t key[16] = {0xfe,0xff,0xe9,0x92,0x86,0x65,0x73,0x1c,
                                 0x6d,0x6a,0x8f,0x94,0x67,0x30,0x83,0x08};
        const uint8_t nonce[12] = {0xca,0xfe,0xba,0xbe,0xfa,0xce,0xdb,0xad,
                                   0xde,0xca,0xf8,0x88};
        const uint8_t pt[16] = {0xd9,0x31,0x32,0x25,0xf8,0x84,0x06,0xe5,
                                0xa5,0x59,0x09,0xc5,0xaf,0xf5,0x26,0x9a};
        const uint8_t ad[16]  = {0xfe,0xed,0xfa,0xce,0xde,0xad,0xbe,0xef,
                                 0xfe,0xed,0xfa,0xce,0xde,0xad,0xbe,0xef};
        uint8_t data[16], tag[16];
        memcpy(data, pt, 16);
        key_expand(ks, key);
        seal(ks, nonce, ad, 16, data, 16, tag);
        // Ciphertext known from the vector
        const uint8_t expect_ct[16] = {0x42,0x83,0x1e,0xc2,0x21,0x77,0x74,0x24,
                                       0x4b,0x72,0x24,0xb9,0x7c,0x51,0x8d,0xc7};
        check("NIST GCM test case 4 ciphertext",
              memcmp(data, expect_ct, 16) == 0);
        // Corrupted tag must be rejected, then the real one accepted
        uint8_t bad[16];
        memcpy(bad, tag, 16);
        bad[0] ^= 1;
        uint8_t copy[16];
        memcpy(copy, data, 16);
        check("GCM rejects corrupted tag", !open(ks, nonce, ad, 16, copy, 16, bad));
        check("GCM accepts valid tag", open(ks, nonce, ad, 16, data, 16, tag)
              && memcmp(data, pt, 16) == 0);
    }

    printf(failures ? "\nFAILURES: %d\n" : "\nAll tests passed.\n", failures);
    return failures ? 1 : 0;
}
