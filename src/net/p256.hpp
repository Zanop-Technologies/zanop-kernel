#ifndef NET_P256_HPP
#define NET_P256_HPP
// NIST P-256 elliptic-curve arithmetic for the TLS ECDHE key exchange.
//
// Own implementation (kernel-original, no external license constraints):
// scalars and field elements are 256-bit little-endian arrays of eight
// uint32 words. The field is GF(p) with
//   p = 2^256 - 2^224 + 2^192 + 2^96 - 1,
// reduced with the fast FIPS reduction (no division). Point arithmetic uses
// Jacobian coordinates internally; scalar multiplication is a fixed-window
// ladder over a table of multiples of the base point (small, constant
// count of field inversions: one per call).
//
// Security posture: the peer public key is validated to be on the curve
// (on_curve) before use; the scalar is rejected when zero. The code is not
// constant-time (kernel-only, single-user threat model for now).
#include "../types.hpp"
namespace Net {
namespace P256 {

constexpr size_t WORDS = 8;
struct Fe { uint32_t w[WORDS]; };          // field element, little-endian
struct Point { Fe x, y, z; };              // Jacobian; z==0 means infinity

// a == b (mod p)
bool fe_eq(const Fe& a, const Fe& b);
// r = a + b, a - b, a * b (mod p)
void fe_add(Fe& r, const Fe& a, const Fe& b);
void fe_sub(Fe& r, const Fe& a, const Fe& b);
void fe_mul(Fe& r, const Fe& a, const Fe& b);
// r = a^-1 (mod p); zero when a == 0
void fe_inv(Fe& r, const Fe& a);

// True when (x, y) satisfies y^2 = x^3 - 3x + b over GF(p).
bool on_curve(const Fe& x, const Fe& y);
// out = k * G (the curve base point). Fails (false) on the all-zero scalar.
bool base_point_mult(Point& out, const uint8_t scalar[32]);
// out = k * P. Fails when P is not on the curve or k is zero.
bool point_mult(Point& out, const Fe& px, const Fe& py, const uint8_t scalar[32]);
// Serialize/parse the uncompressed point form 0x04 || X || Y (65 bytes).
bool point_from_uncompressed(Point& out, const uint8_t in[65]);
void point_to_uncompressed(const Point& p, uint8_t out[65]);

} // namespace P256
} // namespace Net
#endif
