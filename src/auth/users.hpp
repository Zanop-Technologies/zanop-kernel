#pragma once
#include "../types.hpp"

namespace users {

	constexpr size_t USER_NAME_CAPACITY = 32;
	constexpr size_t USER_HASH_CAPACITY = 128;

	enum class Roles {
		USER,
		ADMIN,
		SUPERADMIN
	};

	struct UserHandle {

		uint16_t slot;
		uint16_t generation;
	};


	struct User {

		uint16_t userId;
		char userName[USER_NAME_CAPACITY];
		char hashPassword[USER_HASH_CAPACITY];
		Roles role;

	};
}
