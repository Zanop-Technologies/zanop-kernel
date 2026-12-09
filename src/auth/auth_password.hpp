#pragma once
#include "auth_types.hpp"

namespace auth {

	bool hash_password(const char* password, char* output, size_t capacity);
	bool verify_password(const char* password, const char* stored);
	bool validate_stored_password(const char* stored);

	// An account created "without a password" stores this marker instead of a
	// hash. Such an account signs in with an empty password (see auth::login).
	constexpr char NO_PASSWORD_HASH[] = "$znop$none";
	bool is_no_password(const char* stored);

}
