#include "auth_identity.hpp"
#include "auth.hpp"

namespace auth {

	uint32_t current_uid() {
		users::User user{};
		if (!current_user(user))
			return 0;
		return user.userId;
	}

	uint32_t current_gid() {
		users::User user{};
		if (!current_user(user))
			return 0;
		switch (user.role) {
			case users::Roles::USER: return 0;
			case users::Roles::ADMIN: return 1;
			case users::Roles::SUPERADMIN: return 2;
		}
		return 0;
	}

}
