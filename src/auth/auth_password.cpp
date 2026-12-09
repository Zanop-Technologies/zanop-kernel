#include "auth_password.hpp"
#include "auth_entropy.hpp"
#include "pbkdf2.hpp"

namespace auth {

	static const char HEX_DIGITS[] = "0123456789abcdef";

	static bool decode_hex(const char* text, uint8_t* output, size_t length) {
		for (size_t index = 0; index < length; ++index) {
			uint8_t high = 0;
			uint8_t low = 0;
			const char first = text[index * 2];
			const char second = text[index * 2 + 1];
			if (first >= '0' && first <= '9') high = static_cast<uint8_t>(first - '0');
			else if (first >= 'a' && first <= 'f') high = static_cast<uint8_t>(first - 'a' + 10);
			else return false;
			if (second >= '0' && second <= '9') low = static_cast<uint8_t>(second - '0');
			else if (second >= 'a' && second <= 'f') low = static_cast<uint8_t>(second - 'a' + 10);
			else return false;
			output[index] = static_cast<uint8_t>((high << 4) | low);
		}
		return true;
	}

	static void encode_hex(const uint8_t* data, size_t length, char* output) {
		for (size_t index = 0; index < length; ++index) {
			output[index * 2] = HEX_DIGITS[data[index] >> 4];
			output[index * 2 + 1] = HEX_DIGITS[data[index] & 0x0Fu];
		}
	}

	static bool parse_stored(const char* stored, uint32_t& iterations,
		uint8_t* salt, uint8_t* digest) {
		if (stored == nullptr) {
			return false;
		}
		const size_t storedLength = strnlen(stored, 128);
		if (storedLength < 6 || storedLength >= 128) {
			return false;
		}
		if (stored[0] != '$' || stored[1] != 'z' || stored[2] != 'n' ||
			stored[3] != 'o' || stored[4] != 'p' || stored[5] != '$') {
			return false;
		}
		const char* cursor = stored + 6;
		uint32_t parsedIterations = 0;
		size_t digits = 0;
		while (*cursor >= '0' && *cursor <= '9') {
			if (digits >= 8) {
				return false;
			}
			parsedIterations = parsedIterations * 10 + static_cast<uint32_t>(*cursor - '0');
			++cursor;
			++digits;
		}
		if (digits == 0 || parsedIterations == 0 || parsedIterations > 10000000u) {
			return false;
		}
		if (*cursor != '$') {
			return false;
		}
		++cursor;
		const size_t saltStart = static_cast<size_t>(cursor - stored);
		const size_t saltAndDigestLength =
			PBKDF2_SALT_SIZE * 2 + 1 + PBKDF2_DIGEST_SIZE * 2;
		if (storedLength < saltStart + saltAndDigestLength) {
			return false;
		}
		if (!decode_hex(cursor, salt, PBKDF2_SALT_SIZE)) {
			return false;
		}
		cursor += PBKDF2_SALT_SIZE * 2;
		if (*cursor != '$') {
			return false;
		}
		++cursor;
		if (!decode_hex(cursor, digest, PBKDF2_DIGEST_SIZE)) {
			return false;
		}
		cursor += PBKDF2_DIGEST_SIZE * 2;
		if (*cursor != '\0') {
			return false;
		}
		iterations = parsedIterations;
		return true;
	}

	bool hash_password(const char* password, char* output, size_t capacity) {
		if (password == nullptr || password[0] == '\0' || output == nullptr) {
			return false;
		}
		if (capacity < PASSWORD_HASH_CAPACITY) {
			return false;
		}
		uint8_t salt[PBKDF2_SALT_SIZE];
		uint8_t digest[PBKDF2_DIGEST_SIZE];
		fill_salt(salt, sizeof(salt));
		pbkdf2_hmac_sha256(reinterpret_cast<const uint8_t*>(password), strlen(password),
			salt, sizeof(salt), PBKDF2_ITERATIONS, digest, sizeof(digest));

		char* cursor = output;
		cursor[0] = '$';
		cursor[1] = 'z';
		cursor[2] = 'n';
		cursor[3] = 'o';
		cursor[4] = 'p';
		cursor[5] = '$';
		cursor += 6;

		char iterationDigits[10];
		size_t digitCount = 0;
		uint32_t value = PBKDF2_ITERATIONS;
		while (value != 0) {
			iterationDigits[digitCount++] = static_cast<char>('0' + (value % 10));
			value /= 10;
		}
		for (size_t index = 0; index < digitCount; ++index) {
			cursor[index] = iterationDigits[digitCount - 1 - index];
		}
		cursor += digitCount;
		*cursor++ = '$';
		encode_hex(salt, sizeof(salt), cursor);
		cursor += PBKDF2_SALT_SIZE * 2;
		*cursor++ = '$';
		encode_hex(digest, sizeof(digest), cursor);
		cursor += PBKDF2_DIGEST_SIZE * 2;
		*cursor = '\0';
		return true;
	}

	bool verify_password(const char* password, const char* stored) {
		if (password == nullptr || password[0] == '\0' || stored == nullptr) {
			return false;
		}
		uint32_t iterations = 0;
		uint8_t salt[PBKDF2_SALT_SIZE];
		uint8_t expected[PBKDF2_DIGEST_SIZE];
		if (!parse_stored(stored, iterations, salt, expected)) {
			return false;
		}
		uint8_t computed[PBKDF2_DIGEST_SIZE];
		pbkdf2_hmac_sha256(reinterpret_cast<const uint8_t*>(password), strlen(password),
			salt, sizeof(salt), iterations, computed, sizeof(computed));
		uint8_t difference = 0;
		for (size_t index = 0; index < PBKDF2_DIGEST_SIZE; ++index) {
			difference = static_cast<uint8_t>(difference | (computed[index] ^ expected[index]));
		}
		return difference == 0;
	}

	bool is_no_password(const char* stored) {
		return stored != nullptr && strcmp(stored, NO_PASSWORD_HASH) == 0;
	}

	bool validate_stored_password(const char* stored) {
		if (is_no_password(stored))
			return true;
		uint32_t iterations = 0;
		uint8_t salt[PBKDF2_SALT_SIZE];
		uint8_t digest[PBKDF2_DIGEST_SIZE];
		return parse_stored(stored, iterations, salt, digest);
	}

}
