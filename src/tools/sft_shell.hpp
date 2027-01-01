// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

namespace sft_shell {

using Emit = void (*)(const char* line);

struct Result {
	bool handled;
	int code;
};

// Runs package-management commands:
//   sft check pkg [name]
//   sft install <package> [package...]
//   sft rm <package>
//   sft -b rm <package> [package...]
//   sft --bulk rm <package> [package...]
Result run(const char* line, Emit emit);

// Argument parsers are kept separate for host testing.
bool valid_package_name(const char* name);
bool parse_check(const char* line, char* name, unsigned name_capacity);
bool parse_install(const char* line, char* name, unsigned name_capacity);
bool parse_remove(const char* line, bool& bulk, char* first_name,
                   unsigned name_capacity);

} // namespace sft_shell
