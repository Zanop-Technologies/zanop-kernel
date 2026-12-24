// White-box test for the internals of src/net/p256.cpp: the reduce() helper
// is namespace-private, so this test includes the .cpp directly.
#include "../../src/net/p256.cpp"
#include <cstdio>
using namespace Net::P256;

int main() {
    int fails = 0;
    // 2^256 mod p = 2^256 - p = C (little-endian limbs).
    {
        uint32_t a[16]; for (int i = 0; i < 16; ++i) a[i] = 0;
        a[8] = 1;
        Fe r; reduce(r, a);
        if (!fe_eq(r, *reinterpret_cast<const Fe*>(C))) {
            printf("FAIL 2^256 mod p: w0=%08x\n", r.w[0]);
            ++fails;
        }
    }
    // 2^511 mod p (reference from python pow(2,511,p)).
    {
        uint32_t a[16]; for (int i = 0; i < 16; ++i) a[i] = 0;
        a[15] = 0x80000000u;
        Fe r; reduce(r, a);
        const uint32_t exp[4] = {0x00000001u, 0x80000000u, 0x7FFFFFFFu, 0x7FFFFFFEu};
        for (int i = 0; i < 4; ++i)
            if (r.w[i] != exp[i]) { printf("FAIL 2^511 limb %d: %08x != %08x\n", i, r.w[i], exp[i]); ++fails; }
    }
    // (2^256-1)^2 mod p via fe_mul (reference: python).
    {
        Fe b, r;
        for (size_t i = 0; i < WORDS; ++i) b.w[i] = 0xFFFFFFFFu;
        fe_mul(r, b, b);
        const uint32_t exp[8] = {2, 0, 0xFFFFFFFFu, 0xFFFFFFFDu, 0xFFFFFFFEu, 0xFFFFFFFFu, 0xFFFFFFFFu, 2};
        for (int i = 0; i < 8; ++i)
            if (r.w[i] != exp[i]) { printf("FAIL (2^256-1)^2 limb %d: %08x != %08x\n", i, r.w[i], exp[i]); ++fails; }
    }
    // inv(2) * 2 == 1.
    {
        Fe two, r;
        for (size_t i = 0; i < WORDS; ++i) { two.w[i] = 0; r.w[i] = 0; }
        two.w[0] = 2;
        fe_inv(r, two);
        fe_mul(r, r, two);
        if (r.w[0] != 1) { printf("FAIL inv(2): w0=%08x\n", r.w[0]); ++fails; }
    }
    if (!fails) puts("test_p256_reduce: all OK");
    return fails ? 1 : 0;
}
