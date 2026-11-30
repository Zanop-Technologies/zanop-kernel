#include "auth_entropy.hpp"

namespace auth {

	static uint64_t deterministicCounter = 0x243F6A8885A308D3ull;
	static SaltSource activeSource = nullptr;

	static uint64_t mix64(uint64_t value) {
		value += 0x9E3779B97F4A7C15ull;
		value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
		value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
		return value ^ (value >> 31);
	}

	static void fill_from_state(uint8_t* output, size_t length, uint64_t seed) {
		for (size_t index = 0; index < length; ++index) {
			const uint64_t mixed = mix64(seed + static_cast<uint64_t>(index) * 0x9E3779B97F4A7C15ull);
			output[index] = static_cast<uint8_t>(mixed >> ((index % 8) * 8));
		}
	}

	static void deterministic_source(uint8_t* output, size_t length) {
		if (output == nullptr) {
			return;
		}
		const uint64_t seed = deterministicCounter;
		deterministicCounter = mix64(deterministicCounter);
		fill_from_state(output, length, seed);
	}

	void set_salt_source(SaltSource source) {
		activeSource = source;
	}

	void fill_salt(uint8_t* output, size_t length) {
		if (output == nullptr || length == 0) {
			return;
		}
		SaltSource source = activeSource;
		if (source == nullptr) {
			source = deterministic_source;
		}
		source(output, length);
	}

#if defined(__x86_64__) && defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 0)

	static uint64_t entropyCounter = 0x13198A2E03707344ull;

	static uint8_t port_in(uint16_t port) {
		uint8_t value;
		__asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
		return value;
	}

	static void port_out(uint16_t port, uint8_t value) {
		__asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
	}

	static uint8_t cmos_read(uint8_t index) {
		port_out(0x70, static_cast<uint8_t>(index | 0x80));
		return port_in(0x71);
	}

	static uint64_t read_cycle_counter() {
		uint32_t low = 0;
		uint32_t high = 0;
		__asm__ __volatile__("rdtsc" : "=a"(low), "=d"(high));
		return (static_cast<uint64_t>(high) << 32) | static_cast<uint64_t>(low);
	}

	static void kernel_source(uint8_t* output, size_t length) {
		if (output == nullptr) {
			return;
		}
		uint64_t seed = read_cycle_counter();
		seed ^= static_cast<uint64_t>(cmos_read(0x00)) << 0;
		seed ^= static_cast<uint64_t>(cmos_read(0x02)) << 8;
		seed ^= static_cast<uint64_t>(cmos_read(0x04)) << 16;
		seed ^= static_cast<uint64_t>(cmos_read(0x07)) << 24;
		seed ^= static_cast<uint64_t>(cmos_read(0x08)) << 32;
		seed ^= static_cast<uint64_t>(cmos_read(0x09)) << 40;
		seed ^= entropyCounter;
		entropyCounter = mix64(entropyCounter + seed + 0xA4093822299F31D0ull);
		seed ^= mix64(entropyCounter ^ read_cycle_counter());
		fill_from_state(output, length, seed);
	}

	void install_kernel_entropy_source() {
		activeSource = kernel_source;
	}

#else

	void install_kernel_entropy_source() {
		activeSource = deterministic_source;
	}

#endif

}
