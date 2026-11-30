#include "pbkdf2.hpp"
#include "sha256.hpp"

namespace auth {

	void pbkdf2_hmac_sha256(const uint8_t* password, size_t passwordLength,
		const uint8_t* salt, size_t saltLength,
		uint32_t iterations,
		uint8_t* output, size_t outputLength) {
		if (output == nullptr || outputLength == 0) {
			return;
		}
		HmacSha256Key prepared;
		hmac_sha256_prepare(password, passwordLength, prepared);
		uint8_t block[SHA256_DIGEST_SIZE];
		uint8_t accumulated[SHA256_DIGEST_SIZE];
		uint8_t counter[4];
		uint32_t blockIndex = 1;
		size_t written = 0;
		while (written < outputLength) {
			counter[0] = static_cast<uint8_t>(blockIndex >> 24);
			counter[1] = static_cast<uint8_t>(blockIndex >> 16);
			counter[2] = static_cast<uint8_t>(blockIndex >> 8);
			counter[3] = static_cast<uint8_t>(blockIndex);
			hmac_sha256_compute(prepared, salt, saltLength, counter, sizeof(counter), block);
			for (size_t index = 0; index < SHA256_DIGEST_SIZE; ++index) {
				accumulated[index] = block[index];
			}
			for (uint32_t iteration = 1; iteration < iterations; ++iteration) {
				hmac_sha256_compute(prepared, block, SHA256_DIGEST_SIZE, nullptr, 0, block);
				for (size_t index = 0; index < SHA256_DIGEST_SIZE; ++index) {
					accumulated[index] = static_cast<uint8_t>(accumulated[index] ^ block[index]);
				}
			}
			const size_t remaining = outputLength - written;
			const size_t chunk = remaining < SHA256_DIGEST_SIZE ? remaining : SHA256_DIGEST_SIZE;
			memcpy(output + written, accumulated, chunk);
			written += chunk;
			if (blockIndex == 0xFFFFFFFFu) {
				break;
			}
			++blockIndex;
		}
	}

}
