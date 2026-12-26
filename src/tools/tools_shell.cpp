// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- the developer-tool commands of the ECMXS shell (see tools_shell.hpp).
#include "tools_shell.hpp"
#include "kld.hpp"
#include "kmake.hpp"
#include "kpy.hpp"
#include "../types.hpp"
#include "../memory/allocator.hpp"

// The shell runs on the kernel's boot stack, which is 16 KiB. The tools
// recurse with their input (kpy with the script's nesting) and keep kilobyte
// buffers in their frames, so each run gets a stack of its own from the heap.
//
// zanop_call_on_stack(top, fn, ctx): calls fn(ctx) with rsp = top (16-byte
// aligned), then returns on the caller's stack.
extern "C" void zanop_call_on_stack(void* stack_top, void (*fn)(void*), void* ctx);
__asm__(
    ".pushsection .text\n"
    ".globl zanop_call_on_stack\n"
    ".type zanop_call_on_stack, @function\n"
    "zanop_call_on_stack:\n"
    "    pushq %rbp\n"
    "    movq %rsp, %rbp\n"
    "    movq %rdi, %rsp\n"
    "    movq %rdx, %rdi\n"
    "    callq *%rsi\n"
    "    movq %rbp, %rsp\n"
    "    popq %rbp\n"
    "    retq\n"
    ".size zanop_call_on_stack, .-zanop_call_on_stack\n"
    ".popsection\n");

namespace tools_shell {
namespace {

// Room below the tool's entry point: what kpy asks for, plus space for the
// interrupt frames that land on the same stack while it runs.
constexpr size_t TOOL_STACK_BYTES = KTools::PY_STACK_BYTES + 32 * 1024;

using ToolMain = int (*)(int argc, const char* const* argv, Print print);

struct ToolCall {
	ToolMain entry;
	int argc;
	const char* const* argv;
	Print print;
	int code;
};

void tool_thunk(void* p) {
	ToolCall* call = static_cast<ToolCall*>(p);
	call->code = call->entry(call->argc, call->argv, call->print);
}

// True when `line` is `word` alone or `word` followed by a space.
bool is_command(const char* line, const char* word) {
	size_t i = 0;
	while (word[i] && line[i] == word[i]) ++i;
	return !word[i] && (line[i] == 0 || line[i] == ' ');
}

} // namespace

Result run(const char* line, Print print, const char* cwd) {
	while (*line == ' ') ++line;

	ToolMain entry = nullptr;
	if (is_command(line, "ld")) entry = KTools::ld_main;
	else if (is_command(line, "make")) entry = KTools::make_main;
	else if (is_command(line, "py")) entry = KTools::py_main;
	else if (is_command(line, "java")) {
		print("java: the Java runtime is not built into this kernel yet\n");
		return {true, 2};
	}
	else return {false, 0};

	// Split the line into argv in place (in a copy).
	char args[256];
	size_t n = 0;
	while (n + 1 < sizeof(args) && line[n]) { args[n] = line[n]; ++n; }
	args[n] = 0;
	const char* argv[16];
	int argc = 0;
	size_t p = 0;
	while (args[p] && argc < 15) {
		while (args[p] == ' ') ++p;
		if (!args[p]) break;
		argv[argc++] = args + p;
		while (args[p] && args[p] != ' ') ++p;
		if (args[p]) args[p++] = 0;
	}
	argv[argc] = nullptr;

	uint8_t* stack = static_cast<uint8_t*>(Memory::allocate(TOOL_STACK_BYTES, 16));
	if (!stack) {
		print(argv[0]);
		print(": out of memory\n");
		return {true, 2};
	}
	KTools::py_set_cwd(cwd);
	ToolCall call = {entry, argc, argv, print, 0};
	zanop_call_on_stack(stack + TOOL_STACK_BYTES, tool_thunk, &call);
	Memory::deallocate(stack);
	return {true, call.code};
}

} // namespace tools_shell
