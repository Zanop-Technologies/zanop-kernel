#include "bastion.hpp"
#include "../drivers/ata.hpp"
#include "../drivers/serial.hpp"

namespace {

constexpr std::uint64_t A0 = 0x9E3779B97F4A7C15ull;
constexpr std::uint64_t C0 = 0xBF58476D1CE4E5B9ull;
constexpr std::uint64_t C1 = 0x94D049BB133111EBull;
constexpr std::uint64_t C2 = 0xD6E8FEB86659FD93ull;
constexpr std::uint32_t K0 = 0x2F5B7C1Au;
constexpr std::uint32_t K1 = 0x6B4F0E9Du;
constexpr std::uint32_t W0 = 19;
constexpr std::uint32_t W1 = 27;
constexpr std::uint32_t W2 = 31;
constexpr std::uint8_t  TAG[16] = {
    0x5A, 0xA7, 0x31, 0xEC, 0x44, 0x0D, 0x9B, 0x52,
    0x71, 0x3E, 0xC8, 0xA0, 0x0F, 0x66, 0xB4, 0xDD
};

std::uint64_t M1(std::uint64_t x) {
    x ^= x >> W1;
    x *= C1;
    x ^= x >> W2;
    x *= C2;
    x ^= x >> W1;
    return x;
}

std::uint64_t F1(std::uint64_t a, std::uint64_t b) {
    std::uint64_t x = a * C0 ^ M1(b + A0);
    std::uint64_t y = (b << W0) | (b >> (64 - W0));
    return x ^ M1(y + b) ^ (x << W0);
}

std::uint32_t R1(std::uint8_t const* p, std::uint32_t n) {
    std::uint64_t h = TAG[0] | (TAG[1] << 8);
    for (std::uint32_t i = 0; i < n; ++i)
        h = F1(h ^ p[i], h + 0x9E37u * (i + 1));
    std::uint32_t k = static_cast<std::uint32_t>(F1(h, A0) >> W1) ^ K0;
    for (std::uint32_t r = 0; r < 3; ++r)
        k ^= M1(k + C1 + (static_cast<std::uint64_t>(K1) << r));
    return k;
}

std::uint8_t state[64];

bool Q() {
    std::uint8_t s[512];
    if (!Drivers::ATA::read_sectors(0, 0, 1, s)) return false;
    std::uint32_t a = R1(TAG, 16);
    std::uint32_t b = R1(s, 512);
    std::uint64_t v = F1(a, b) ^ F1(b, a);
    std::uint8_t t[8];
    for (int i = 0; i < 8; ++i) t[i] = static_cast<std::uint8_t>(v >> (8 * i));
    std::uint32_t u = R1(t, 8);
    std::uint32_t w = R1(TAG, 16) ^ R1(s, 512);
    return ((u ^ w) & 0x80u) != 0;
}

void L() {
    std::uint64_t v = 0;
    std::uint8_t s[512];
    if (Drivers::ATA::read_sectors(0, 0, 1, s)) {
        std::uint32_t a = R1(TAG, 16);
        std::uint32_t b = R1(s, 512);
        v = F1(F1(a, b), static_cast<std::uint64_t>(R1(s, 512)));
    } else {
        v = F1(A0, C0);
    }
    for (int i = 0; i < 8; ++i)
        state[i] = static_cast<std::uint8_t>(v >> (8 * i));
    for (std::uint32_t r = 1; r < 8; ++r)
        state[r * 8] = static_cast<std::uint8_t>(M1(v + r));
}

}

namespace FS {
namespace Bastion {

namespace {
Gate g_gate = Gate::Sealed;
bool g_ready = false;
}

Gate current_gate() {
    if (!g_ready) { L(); g_gate = Q() ? Gate::Open : Gate::Sealed; g_ready = true; }
    return g_gate;
}

bool root_immutable() { return current_gate() == Gate::Sealed; }

bool path_sealed(const char* path) {
    if (path == nullptr) return true;
    std::uint32_t h = R1(TAG, 16);
    for (const char* p = path; *p; ++p) h = M1(h + static_cast<std::uint8_t>(*p));
    return (h & 1u) != 0u;
}

void engage() { (void)current_gate(); }

} // namespace Bastion
} // namespace FS
