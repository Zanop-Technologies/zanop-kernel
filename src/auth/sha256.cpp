#include "sha256.hpp"

namespace auth {

	static const uint32_t ROUND_CONSTANTS[64] = {
		0x428A2F98u, 0x71374491u, 0xB5C0FBCFu, 0xE9B5DBA5u,
		0x3956C25Bu, 0x59F111F1u, 0x923F82A4u, 0xAB1C5ED5u,
		0xD807AA98u, 0x12835B01u, 0x243185BEu, 0x550C7DC3u,
		0x72BE5D74u, 0x80DEB1FEu, 0x9BDC06A7u, 0xC19BF174u,
		0xE49B69C1u, 0xEFBE4786u, 0x0FC19DC6u, 0x240CA1CCu,
		0x2DE92C6Fu, 0x4A7484AAu, 0x5CB0A9DCu, 0x76F988DAu,
		0x983E5152u, 0xA831C66Du, 0xB00327C8u, 0xBF597FC7u,
		0xC6E00BF3u, 0xD5A79147u, 0x06CA6351u, 0x14292967u,
		0x27B70A85u, 0x2E1B2138u, 0x4D2C6DFCu, 0x53380D13u,
		0x650A7354u, 0x766A0ABBu, 0x81C2C92Eu, 0x92722C85u,
		0xA2BFE8A1u, 0xA81A664Bu, 0xC24B8B70u, 0xC76C51A3u,
		0xD192E819u, 0xD6990624u, 0xF40E3585u, 0x106AA070u,
		0x19A4C116u, 0x1E376C08u, 0x2748774Cu, 0x34B0BCB5u,
		0x391C0CB3u, 0x4ED8AA4Au, 0x5B9CCA4Fu, 0x682E6FF3u,
		0x748F82EEu, 0x78A5636Fu, 0x84C87814u, 0x8CC70208u,
		0x90BEFFFAu, 0xA4506CEBu, 0xBEF9A3F7u, 0xC67178F2u
	};

	static uint32_t rotate_right(uint32_t value, uint32_t amount) {
		return (value >> amount) | (value << (32u - amount));
	}

	static void transform(Sha256Context& context, const uint8_t block[SHA256_BLOCK_SIZE]) {
		uint32_t words[64];
		for (size_t index = 0; index < 16; ++index) {
			const size_t offset = index * 4;
			words[index] = (static_cast<uint32_t>(block[offset]) << 24) |
				(static_cast<uint32_t>(block[offset + 1]) << 16) |
				(static_cast<uint32_t>(block[offset + 2]) << 8) |
				static_cast<uint32_t>(block[offset + 3]);
		}
		for (size_t index = 16; index < 64; ++index) {
			const uint32_t s0 = rotate_right(words[index - 15], 7) ^
				rotate_right(words[index - 15], 18) ^ (words[index - 15] >> 3);
			const uint32_t s1 = rotate_right(words[index - 2], 17) ^
				rotate_right(words[index - 2], 19) ^ (words[index - 2] >> 10);
			words[index] = words[index - 16] + s0 + words[index - 7] + s1;
		}

		uint32_t a = context.state[0];
		uint32_t b = context.state[1];
		uint32_t c = context.state[2];
		uint32_t d = context.state[3];
		uint32_t e = context.state[4];
		uint32_t f = context.state[5];
		uint32_t g = context.state[6];
		uint32_t h = context.state[7];

		for (size_t index = 0; index < 64; ++index) {
			const uint32_t sum1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
			const uint32_t choice = (e & f) ^ ((~e) & g);
			const uint32_t temp1 = h + sum1 + choice + ROUND_CONSTANTS[index] + words[index];
			const uint32_t sum0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
			const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
			const uint32_t temp2 = sum0 + majority;
			h = g;
			g = f;
			f = e;
			e = d + temp1;
			d = c;
			c = b;
			b = a;
			a = temp1 + temp2;
		}

		context.state[0] += a;
		context.state[1] += b;
		context.state[2] += c;
		context.state[3] += d;
		context.state[4] += e;
		context.state[5] += f;
		context.state[6] += g;
		context.state[7] += h;
	}

	void sha256_init(Sha256Context& context) {
		context.state[0] = 0x6A09E667u;
		context.state[1] = 0xBB67AE85u;
		context.state[2] = 0x3C6EF372u;
		context.state[3] = 0xA54FF53Au;
		context.state[4] = 0x510E527Fu;
		context.state[5] = 0x9B05688Cu;
		context.state[6] = 0x1F83D9ABu;
		context.state[7] = 0x5BE0CD19u;
		context.length = 0;
		context.bufferLength = 0;
		memset(context.buffer, 0, sizeof(context.buffer));
	}

	void sha256_update(Sha256Context& context, const uint8_t* data, size_t length) {
		if (data == nullptr || length == 0) {
			return;
		}
		context.length += static_cast<uint64_t>(length);
		size_t offset = 0;
		if (context.bufferLength != 0) {
			const size_t available = SHA256_BLOCK_SIZE - context.bufferLength;
			const size_t chunk = length < available ? length : available;
			memcpy(context.buffer + context.bufferLength, data, chunk);
			context.bufferLength += chunk;
			offset += chunk;
			if (context.bufferLength == SHA256_BLOCK_SIZE) {
				transform(context, context.buffer);
				context.bufferLength = 0;
			}
		}
		while (offset + SHA256_BLOCK_SIZE <= length) {
			transform(context, data + offset);
			offset += SHA256_BLOCK_SIZE;
		}
		if (offset < length) {
			context.bufferLength = length - offset;
			memcpy(context.buffer, data + offset, context.bufferLength);
		}
	}

	void sha256_final(Sha256Context& context, uint8_t output[SHA256_DIGEST_SIZE]) {
		const uint64_t bitLength = context.length << 3;
		context.buffer[context.bufferLength++] = 0x80u;
		if (context.bufferLength > 56) {
			while (context.bufferLength < SHA256_BLOCK_SIZE) {
				context.buffer[context.bufferLength++] = 0;
			}
			transform(context, context.buffer);
			context.bufferLength = 0;
		}
		while (context.bufferLength < 56) {
			context.buffer[context.bufferLength++] = 0;
		}
		for (size_t index = 0; index < 8; ++index) {
			context.buffer[56 + index] = static_cast<uint8_t>(bitLength >> (56 - index * 8));
		}
		transform(context, context.buffer);
		for (size_t index = 0; index < 8; ++index) {
			const uint32_t value = context.state[index];
			output[index * 4] = static_cast<uint8_t>(value >> 24);
			output[index * 4 + 1] = static_cast<uint8_t>(value >> 16);
			output[index * 4 + 2] = static_cast<uint8_t>(value >> 8);
			output[index * 4 + 3] = static_cast<uint8_t>(value);
		}
	}

	void sha256(const uint8_t* data, size_t length, uint8_t output[SHA256_DIGEST_SIZE]) {
		Sha256Context context;
		sha256_init(context);
		sha256_update(context, data, length);
		sha256_final(context, output);
	}

	void hmac_sha256_prepare(const uint8_t* key, size_t keyLength, HmacSha256Key& prepared) {
		uint8_t block[SHA256_BLOCK_SIZE];
		memset(block, 0, sizeof(block));
		if (key != nullptr && keyLength > SHA256_BLOCK_SIZE) {
			sha256(key, keyLength, block);
		} else if (key != nullptr && keyLength != 0) {
			memcpy(block, key, keyLength);
		}
		for (size_t index = 0; index < SHA256_BLOCK_SIZE; ++index) {
			prepared.inner[index] = static_cast<uint8_t>(block[index] ^ 0x36u);
			prepared.outer[index] = static_cast<uint8_t>(block[index] ^ 0x5Cu);
		}
	}

	void hmac_sha256_compute(const HmacSha256Key& prepared,
		const uint8_t* first, size_t firstLength,
		const uint8_t* second, size_t secondLength,
		uint8_t output[SHA256_DIGEST_SIZE]) {
		uint8_t inner[SHA256_DIGEST_SIZE];
		Sha256Context context;
		sha256_init(context);
		sha256_update(context, prepared.inner, SHA256_BLOCK_SIZE);
		if (first != nullptr && firstLength != 0) {
			sha256_update(context, first, firstLength);
		}
		if (second != nullptr && secondLength != 0) {
			sha256_update(context, second, secondLength);
		}
		sha256_final(context, inner);
		sha256_init(context);
		sha256_update(context, prepared.outer, SHA256_BLOCK_SIZE);
		sha256_update(context, inner, SHA256_DIGEST_SIZE);
		sha256_final(context, output);
	}

	void hmac_sha256(const uint8_t* key, size_t keyLength,
		const uint8_t* data, size_t dataLength,
		uint8_t output[SHA256_DIGEST_SIZE]) {
		HmacSha256Key prepared;
		hmac_sha256_prepare(key, keyLength, prepared);
		hmac_sha256_compute(prepared, data, dataLength, nullptr, 0, output);
	}

}
