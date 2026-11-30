#pragma once
#include "auth_types.hpp"

namespace auth {

	void pbkdf2_hmac_sha256(const uint8_t* password, size_t passwordLength,
		const uint8_t* salt, size_t saltLength,
		uint32_t iterations,
		uint8_t* output, size_t outputLength);

}
