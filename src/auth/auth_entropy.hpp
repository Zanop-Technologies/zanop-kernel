#pragma once
#include "auth_types.hpp"

namespace auth {

	using SaltSource = void (*)(uint8_t*, size_t);

	void set_salt_source(SaltSource source);
	void fill_salt(uint8_t* output, size_t length);
	void install_kernel_entropy_source();

}
