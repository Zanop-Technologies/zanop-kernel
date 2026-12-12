#include "net/ipv4_addr.hpp"

extern "C" int printf(const char* format, ...);

static int checks = 0;
static int failures = 0;

#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
	printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

static constexpr uint32_t ip(unsigned a, unsigned b, unsigned c, unsigned d) {
	return (a << 24) | (b << 16) | (c << 8) | d;
}

int main() {
	using Net::ipv4_is_broadcast;
	const uint32_t mask24 = ip(255, 255, 255, 0);
	const uint32_t me = ip(10, 0, 2, 15);

	// Limited broadcast is always a broadcast, configured or not (DHCP
	// DISCOVER goes out before we have any lease).
	CHECK(ipv4_is_broadcast(ip(255, 255, 255, 255), 0, 0, false));
	CHECK(ipv4_is_broadcast(ip(255, 255, 255, 255), me, mask24, true));

	// Directed broadcast of our subnet.
	CHECK(ipv4_is_broadcast(ip(10, 0, 2, 255), me, mask24, true));
	CHECK(ipv4_is_broadcast(ip(10, 0, 255, 255), ip(10, 0, 2, 15), ip(255, 255, 0, 0), true));

	// Ordinary hosts are not.
	CHECK(!ipv4_is_broadcast(ip(10, 0, 2, 2), me, mask24, true));
	CHECK(!ipv4_is_broadcast(me, me, mask24, true));
	CHECK(!ipv4_is_broadcast(ip(10, 0, 3, 255), me, mask24, true));
	CHECK(!ipv4_is_broadcast(ip(8, 8, 8, 8), me, mask24, true));

	// Not configured yet: the default subnet's .255 is not trusted.
	CHECK(!ipv4_is_broadcast(ip(10, 0, 2, 255), me, mask24, false));

	// /0 and /32 have no directed broadcast.
	CHECK(!ipv4_is_broadcast(ip(10, 0, 2, 255), me, 0, true));
	CHECK(!ipv4_is_broadcast(me, me, 0xFFFFFFFFu, true));

	printf("net ipv4_addr: %d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
