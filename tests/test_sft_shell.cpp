// SPDX-License-Identifier: AGPL-3.0-or-later
#include "../src/tools/sft_shell.hpp"

extern "C" int printf(const char* format, ...);
static int checks = 0, failures = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
	printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

int main() {
	using namespace sft_shell;

	char name[48];
	CHECK(valid_package_name("calculator"));
	CHECK(valid_package_name("zanop-tools_1.2"));
	CHECK(!valid_package_name(""));
	CHECK(!valid_package_name("bad name"));

	CHECK(parse_check("sft check pkg", name, sizeof(name)));
	CHECK(name[0] == '\0');
	CHECK(parse_check("  sft check pkg calculator", name, sizeof(name)));
	CHECK(valid_package_name(name) && name[0] == 'c');

	CHECK(parse_install("sft install calculator", name, sizeof(name)));
	CHECK(name[0] == 'c');
	CHECK(!parse_install("sft install bad name", name, sizeof(name)));

	bool bulk = false;
	CHECK(parse_remove("sft rm calculator", bulk, name, sizeof(name)));
	CHECK(!bulk && name[0] == 'c');
	CHECK(parse_remove("sft -b rm alpha beta", bulk, name, sizeof(name)));
	CHECK(bulk && name[0] == 'a');
	CHECK(parse_remove("sft --bulk rm alpha beta", bulk, name, sizeof(name)));
	CHECK(bulk && name[0] == 'a');
	CHECK(!parse_remove("sft remove calculator", bulk, name, sizeof(name)));

	if (failures == 0) {
		printf("test_sft_shell: %d checks passed\n", checks);
		return 0;
	}
	printf("test_sft_shell: %d of %d checks FAILED\n", failures, checks);
	return 1;
}
