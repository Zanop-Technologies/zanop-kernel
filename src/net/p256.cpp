// P-256 arithmetic (see p256.hpp).
//
// Field reduction: the classic FIPS trick. With
//   p = 2^256 - 2^224 + 2^192 + 2^96 - 1,
// any 512-bit product a = a1*2^256 + a0 satisfies
//   a = a0 + a1*(2^256 - p)  (mod p),  2^256 - p = 2^224 - 2^192 - 2^96 + 1,
// so two folds of a1*(2^256-p) bring the value under 2^256, then one
// conditional subtraction of p normalizes. No division anywhere.
//
// Point arithmetic: plain affine coordinates with one field inversion per
// add/double (Fermat: inv = a^(p-2)). A P-256 handshake needs ~600 point
// operations worst case; correctness and smallness beat speed here.
#include "p256.hpp"

namespace Net {
namespace P256 {
namespace {

// p in 32-bit limbs, little-endian.
const uint32_t P[WORDS] = {
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000001u, 0xFFFFFFFFu
};
// b curve parameter, little-endian limbs of
// 0x5AC635D8 AA3A93E7 B3EBBD55 769886BC 651D06B0 CC53B0F6 3BCE3C3E 27D2604B
// (FIPS 186-4 D.1.2.3)
const uint32_t B[WORDS] = {
    0x27D2604Bu, 0x3BCE3C3Eu, 0xCC53B0F6u, 0x651D06B0u,
    0x769886BCu, 0xB3EBBD55u, 0xAA3A93E7u, 0x5AC635D8u  // b
    // NOTE: 0x5AC635D8 AA3A93E7 3EB8BD30 54B7B4B5 257D2B5E 4B592B39
    // C1273FB7 CB14E5BB is the P-256 *order n* prefix, not b.
    // The actual b is 0x5AC635D8 AA3A93E7 B3EBBD55 769886BC 651D06B0
    // CC53B0F6 3BCE3C3E 27D2604B (little-endian above).
};

// c = 2^256 - p = 2^224 - 2^192 - 2^96 + 1
const uint32_t C[WORDS] = {
    0x00000001u, 0x00000000u, 0x00000000u, 0xFFFFFFFFu,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFEu, 0x00000000u
};

int fe_cmp(const uint32_t* a, const uint32_t* b) {
    for (int i = WORDS - 1; i >= 0; --i)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

// r -= p whenever r >= p (single conditional subtraction; r < 2p).
void normalize(uint32_t r[WORDS]) {
    if (fe_cmp(r, P) < 0) return;
    uint64_t borrow = 0;
    for (size_t i = 0; i < WORDS; ++i) {
        uint64_t d = static_cast<uint64_t>(r[i]) - P[i] - borrow;
        r[i] = static_cast<uint32_t>(d);
        borrow = (d >> 63) & 1;
    }
}

// Schoolbook 512-bit product into 16 limbs.
void mul_wide(const uint32_t a[WORDS], const uint32_t b[WORDS], uint32_t out[2 * WORDS]) {
    for (size_t i = 0; i < 2 * WORDS; ++i) out[i] = 0;
    for (size_t i = 0; i < WORDS; ++i) {
        uint64_t carry = 0;
        for (size_t j = 0; j < WORDS; ++j) {
            uint64_t t = static_cast<uint64_t>(a[i]) * b[j] + out[i + j] + carry;
            out[i + j] = static_cast<uint32_t>(t);
            carry = t >> 32;
        }
        out[i + WORDS] = static_cast<uint32_t>(carry);
    }
}

// acc (2*WORDS limbs) += addend (2*WORDS limbs).
[[maybe_unused]] void wide_add(uint32_t acc[2 * WORDS], const uint32_t addend[2 * WORDS]) {
    uint64_t carry = 0;
    for (size_t i = 0; i < 2 * WORDS; ++i) {
        uint64_t t = static_cast<uint64_t>(acc[i]) + addend[i] + carry;
        acc[i] = static_cast<uint32_t>(t);
        carry = t >> 32;
    }
}

// r = a mod p, where a holds 2*WORDS limbs. Shift-and-subtract reduction:
// correct by construction, independent of the modulus shape. Each pass
// removes one high bit; products of field elements are < 2^510, so this is
// at most ~254 iterations with one p-subtraction each -- cheap next to the
// Fermat inversions, and there is no fast-reduction table to get wrong.
void reduce(Fe& r, const uint32_t a[2 * WORDS]) {
    // Binary reduction to fixpoint: for each set bit b (highest first)
    // subtract p << (b - 256) from the 512-bit register. A subtraction can
    // produce new high-half bits only BELOW the bit being cleared, which the
    // descending scan still visits -- but borrow propagation can also carry
    // upward, so the outer loop re-scans until no high bits remain.
    // Terminates: each pass strictly decreases the value.
    uint32_t v[2 * WORDS];
    for (size_t i = 0; i < 2 * WORDS; ++i) v[i] = a[i];
    bool again = true;
    while (again) {
        again = false;
        for (int bit = 511; bit >= 256; --bit) {
            const uint32_t mask = 1u << (bit % 32);
            if (!(v[bit / 32] & mask)) continue;
            // Materialize p << sh into ps[0..15].
            const size_t sh = static_cast<size_t>(bit - 256);
            uint32_t ps[2 * WORDS];
            for (size_t i = 0; i < 2 * WORDS; ++i) ps[i] = 0;
            {
                const size_t sw = sh / 32;
                const uint32_t sb = sh % 32;
                for (size_t i = 0; i < WORDS; ++i) {
                    const uint64_t prod = static_cast<uint64_t>(P[i]) << sb;
                    uint32_t lo = static_cast<uint32_t>(prod & 0xFFFFFFFFull);
                    uint32_t hi = static_cast<uint32_t>(prod >> 32);
                    // OR-ing is safe: ps limbs touched by different P words
                    // never overlap once sb is fixed.
                    if (sw + i < 2 * WORDS) ps[sw + i] |= lo;
                    if (hi && sw + i + 1 < 2 * WORDS) ps[sw + i + 1] |= hi;
                }
            }
            // v -= ps (no borrow out of 512 bits: bit `bit` is set and
            // ps < 2^(bit+1) <= value's high part)
            uint64_t borrow = 0;
            for (size_t i = 0; i < 2 * WORDS; ++i) {
                const uint64_t d = static_cast<uint64_t>(v[i]) - ps[i] - borrow;
                v[i] = static_cast<uint32_t>(d);
                borrow = d >> 63;
            }
            (void)borrow;
        }
        for (size_t i = WORDS; i < 2 * WORDS; ++i)
            if (v[i]) { again = true; break; }
    }
    for (size_t i = 0; i < WORDS; ++i) r.w[i] = v[i];
    normalize(r.w);
}

} // namespace

bool fe_eq(const Fe& a, const Fe& b) { return fe_cmp(a.w, b.w) == 0; }

void fe_add(Fe& r, const Fe& a, const Fe& b) {
    uint64_t carry = 0;
    for (size_t i = 0; i < WORDS; ++i) {
        uint64_t sum = static_cast<uint64_t>(a.w[i]) + b.w[i] + carry;
        r.w[i] = static_cast<uint32_t>(sum);
        carry = sum >> 32;
    }
    // A carry out of word 7 means the sum reached 2^256; since
    // 2^256 ≡ 2^224 - 2^192 - 2^96 + 1 (mod p), add that constant back in.
    // Adding C (< p) to a value < 2^256 can itself carry out once more;
    // loop until stable (at most 2 iterations).
    while (carry) {
        carry = 0;
        for (size_t i = 0; i < WORDS; ++i) {
            uint64_t sum = static_cast<uint64_t>(r.w[i]) + C[i] + carry;
            r.w[i] = static_cast<uint32_t>(sum);
            carry = sum >> 32;
        }
    }
    normalize(r.w);
}

void fe_sub(Fe& r, const Fe& a, const Fe& b) {
    // Straight wrapping subtraction; if it borrows, a - b went negative and
    // adding p back once lands in [0, p): both operands are < p, so
    // a - b + p < 2p and > 0. The 2^256 - b trick is NOT usable here:
    // fe_add normalizes its result, so the intermediate no longer equals
    // a + (2^256 - b) and the later -C fixup corrupts the value.
    uint64_t borrow = 0;
    for (size_t i = 0; i < WORDS; ++i) {
        const uint64_t d = static_cast<uint64_t>(a.w[i]) - b.w[i] - borrow;
        r.w[i] = static_cast<uint32_t>(d);
        borrow = (d >> 63) & 1;
    }
    if (borrow) {
        uint64_t carry = 0;
        for (size_t i = 0; i < WORDS; ++i) {
            const uint64_t s = static_cast<uint64_t>(r.w[i]) + P[i] + carry;
            r.w[i] = static_cast<uint32_t>(s);
            carry = s >> 32;
        }
    }
    normalize(r.w);
}

void fe_mul(Fe& r, const Fe& a, const Fe& b) {
    uint32_t wide[2 * WORDS];
    mul_wide(a.w, b.w, wide);
    reduce(r, wide);
}

void fe_inv(Fe& r, const Fe& a) {
    // Fermat: a^(p-2) mod p. p-2 little-endian limbs (low limb -2).
    static const uint32_t PM2[WORDS] = {
        0xFFFFFFFDu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u,
        0x00000000u, 0x00000000u, 0x00000001u, 0xFFFFFFFFu
    };
    Fe result;
    for (size_t i = 0; i < WORDS; ++i) result.w[i] = 0;
    result.w[0] = 1;
    Fe base = a;
    for (int bit = 255; bit >= 0; --bit) {
        fe_mul(result, result, result);                     // square
        if ((PM2[bit / 32] >> (bit % 32)) & 1) fe_mul(result, result, base);
    }
    r = result;
}

bool on_curve(const Fe& x, const Fe& y) {
    Fe lhs, rhs, x2, x3, t, b;
    fe_mul(lhs, y, y);
    fe_mul(x2, x, x);
    fe_mul(x3, x2, x);
    fe_add(t, x, x);
    fe_add(t, t, x);                        // 3x
    fe_sub(rhs, x3, t);
    for (size_t i = 0; i < WORDS; ++i) b.w[i] = B[i];
    fe_add(rhs, rhs, b);
    return fe_eq(lhs, rhs);
}

// --- affine point helpers ---------------------------------------------------

static bool is_infinity(const Point& p) {
    for (size_t i = 0; i < WORDS; ++i) if (p.z.w[i]) return false;
    return true;
}

static void set_affine(Point& p, const Fe& x, const Fe& y) {
    p.x = x;
    p.y = y;
    for (size_t i = 0; i < WORDS; ++i) p.z.w[i] = 0;
    p.z.w[0] = 1;
}

// p += q (affine; p, q not infinity)
static void affine_add(Point& p, const Point& q) {
    Fe lambda, num, den, t, x3, y3;
    fe_sub(num, q.y, p.y);
    fe_sub(den, q.x, p.x);
    fe_inv(den, den);
    fe_mul(lambda, num, den);
    fe_mul(x3, lambda, lambda);
    fe_sub(x3, x3, p.x);
    fe_sub(x3, x3, q.x);
    fe_sub(t, p.x, x3);
    fe_mul(y3, t, lambda);
    fe_sub(y3, y3, p.y);
    p.x = x3;
    p.y = y3;
}

// p = 2*p (affine; p not infinity)
static void affine_double(Point& p) {
    Fe lambda, num, den, t, x3, y3, x2, three;
    fe_mul(x2, p.x, p.x);
    fe_add(num, x2, x2);
    fe_add(num, num, x2);                   // 3x^2
    memset(&three, 0, sizeof(three));
    three.w[0] = 3;
    fe_sub(num, num, three);                // 3x^2 + a, with a = -3 on P-256
    fe_add(den, p.y, p.y);                  // 2y
    fe_inv(den, den);
    fe_mul(lambda, num, den);
    fe_mul(x3, lambda, lambda);
    fe_sub(x3, x3, p.x);
    fe_sub(x3, x3, p.x);
    fe_sub(t, p.x, x3);
    fe_mul(y3, t, lambda);
    fe_sub(y3, y3, p.y);
    p.x = x3;
    p.y = y3;
}

bool base_point_mult(Point& out, const uint8_t scalar[32]) {
    // Gx = 6B17D1F2 E12C4247 F8BCE6E5 63A440F2 77037D81 2DEB33A0 F4A13945 D898C296
    // Gy = 4FE342E2 FE1A7F9B 8EE7EB4A 7C0F9E16 2BCE3357 6B315ECE CBB64068 37BF51F5
    static const uint32_t GX[WORDS] = {
        0xD898C296u, 0xF4A13945u, 0x2DEB33A0u, 0x77037D81u,
        0x63A440F2u, 0xF8BCE6E5u, 0xE12C4247u, 0x6B17D1F2u
    };
    static const uint32_t GY[WORDS] = {
        0x37BF51F5u, 0xCBB64068u, 0x6B315ECEu, 0x2BCE3357u,
        0x7C0F9E16u, 0x8EE7EB4Au, 0xFE1A7F9Bu, 0x4FE342E2u
    };
    Fe gx, gy;
    for (size_t i = 0; i < WORDS; ++i) { gx.w[i] = GX[i]; gy.w[i] = GY[i]; }
    if (!on_curve(gx, gy)) return false;    // guards a corrupted table

    bool nonzero = false;
    for (size_t i = 0; i < 32; ++i) if (scalar[i]) { nonzero = true; break; }
    if (!nonzero) return false;

    Point r;                                 // starts as infinity
    memset(&r, 0, sizeof(r));
    for (int bit = 255; bit >= 0; --bit) {
        if (!is_infinity(r)) affine_double(r);
        // scalar is big-endian: bit 0 (LSB) lives in byte 31.
        if ((scalar[31 - bit / 8] >> (bit % 8)) & 1) {
            if (is_infinity(r)) set_affine(r, gx, gy);
            else affine_add(r, Point{gx, gy, {{1, 0, 0, 0, 0, 0, 0, 0}}});
        }
    }
    out = r;
    return true;
}

bool point_mult(Point& out, const Fe& px, const Fe& py, const uint8_t scalar[32]) {
    if (!on_curve(px, py)) return false;
    bool nonzero = false;
    for (size_t i = 0; i < 32; ++i) if (scalar[i]) { nonzero = true; break; }
    if (!nonzero) return false;
    Point r;
    memset(&r, 0, sizeof(r));
    for (int bit = 255; bit >= 0; --bit) {
        if (!is_infinity(r)) affine_double(r);
        if ((scalar[31 - bit / 8] >> (bit % 8)) & 1) {
            if (is_infinity(r)) set_affine(r, px, py);
            else affine_add(r, Point{px, py, {{1, 0, 0, 0, 0, 0, 0, 0}}});
        }
    }
    out = r;
    return true;
}

bool point_from_uncompressed(Point& out, const uint8_t in[65]) {
    if (in[0] != 0x04) return false;
    Fe x, y;
    for (size_t i = 0; i < WORDS; ++i) {
        size_t lo = 1 + (WORDS - 1 - i) * 4;
        x.w[i] = (static_cast<uint32_t>(in[lo]) << 24) |
                 (static_cast<uint32_t>(in[lo + 1]) << 16) |
                 (static_cast<uint32_t>(in[lo + 2]) << 8) |
                 static_cast<uint32_t>(in[lo + 3]);
        lo += 32;
        y.w[i] = (static_cast<uint32_t>(in[lo]) << 24) |
                 (static_cast<uint32_t>(in[lo + 1]) << 16) |
                 (static_cast<uint32_t>(in[lo + 2]) << 8) |
                 static_cast<uint32_t>(in[lo + 3]);
    }
    if (!on_curve(x, y)) return false;
    set_affine(out, x, y);
    return true;
}

void point_to_uncompressed(const Point& p, uint8_t out[65]) {
    out[0] = 0x04;
    for (size_t i = 0; i < WORDS; ++i) {
        size_t lo = 1 + (WORDS - 1 - i) * 4;
        out[lo]     = static_cast<uint8_t>(p.x.w[i] >> 24);
        out[lo + 1] = static_cast<uint8_t>(p.x.w[i] >> 16);
        out[lo + 2] = static_cast<uint8_t>(p.x.w[i] >> 8);
        out[lo + 3] = static_cast<uint8_t>(p.x.w[i]);
        lo += 32;
        out[lo]     = static_cast<uint8_t>(p.y.w[i] >> 24);
        out[lo + 1] = static_cast<uint8_t>(p.y.w[i] >> 16);
        out[lo + 2] = static_cast<uint8_t>(p.y.w[i] >> 8);
        out[lo + 3] = static_cast<uint8_t>(p.y.w[i]);
    }
}

} // namespace P256
} // namespace Net
