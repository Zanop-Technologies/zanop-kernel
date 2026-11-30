#pragma once
#include "../types.hpp"

namespace auth {

	constexpr size_t SHA256_DIGEST_SIZE = 32;
	constexpr size_t SHA256_BLOCK_SIZE = 64;
	constexpr size_t PBKDF2_SALT_SIZE = 16;
	constexpr size_t PBKDF2_DIGEST_SIZE = 32;
	constexpr uint32_t PBKDF2_ITERATIONS = 100000;
	constexpr size_t PASSWORD_HASH_CAPACITY = 111;
	constexpr size_t GENERATED_PASSWORD_SIZE = 12;

}
