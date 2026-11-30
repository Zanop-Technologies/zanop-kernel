#pragma once
#include "auth_types.hpp"

namespace auth {

	struct Sha256Context {
		uint32_t state[8];
		uint64_t length;
		uint8_t buffer[SHA256_BLOCK_SIZE];
		size_t bufferLength;
	};

	struct HmacSha256Key {
		uint8_t inner[SHA256_BLOCK_SIZE];
		uint8_t outer[SHA256_BLOCK_SIZE];
	};

	void sha256_init(Sha256Context& context);
	void sha256_update(Sha256Context& context, const uint8_t* data, size_t length);
	void sha256_final(Sha256Context& context, uint8_t output[SHA256_DIGEST_SIZE]);
	void sha256(const uint8_t* data, size_t length, uint8_t output[SHA256_DIGEST_SIZE]);

	void hmac_sha256_prepare(const uint8_t* key, size_t keyLength, HmacSha256Key& prepared);
	void hmac_sha256_compute(const HmacSha256Key& prepared,
		const uint8_t* first, size_t firstLength,
		const uint8_t* second, size_t secondLength,
		uint8_t output[SHA256_DIGEST_SIZE]);
	void hmac_sha256(const uint8_t* key, size_t keyLength,
		const uint8_t* data, size_t dataLength,
		uint8_t output[SHA256_DIGEST_SIZE]);

}
