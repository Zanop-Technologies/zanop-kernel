#pragma once
#include "auth_types.hpp"

namespace auth {

	bool hash_password(const char* password, char* output, size_t capacity);
	bool verify_password(const char* password, const char* stored);
	bool validate_stored_password(const char* stored);

}
