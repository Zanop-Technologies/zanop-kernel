#pragma once
#include "../types.hpp"

namespace auth_shell {

	struct Result {
		bool handled;
		bool logout_requested;
	};

	Result run(const char* line, void (*emit)(const char*));

}
