// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- the developer-tool commands of the ECMXS shell (see tools_shell.hpp).
#include "tools_shell.hpp"
#include "kld.hpp"
#include "kmake.hpp"
#include "kpy.hpp"
#include "../types.hpp"
#include "../memory/allocator.hpp"
#include "../posix/posix.hpp"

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

void print_number(Print print, long long value) {
	char digits[24];
	size_t i = sizeof(digits) - 1;
	digits[i] = 0;
	do { digits[--i] = static_cast<char>('0' + value % 10); value /= 10; } while (value);
	print(digits + i);
}

const char* program_cwd = "/";

// run <program> [args...]: starts a static ELF64 executable in ring 3, in its
// own address space (execve spawns on Zanop), and waits for it. Returns the
// program's exit status, or 126/127 when it could not be started.
int run_main(int argc, const char* const* argv, Print print) {
	if (argc < 2) {
		print("usage: run <program> [args...]\n");
		return 2;
	}

	// "PWD=" and the directory; the part after it also resolves the program.
	char pwd[posix::PATH_LIMIT + 4] = "PWD=";
	size_t n = 4;
	for (size_t i = 0; program_cwd[i] && n + 1 < sizeof(pwd); ++i) pwd[n++] = program_cwd[i];
	pwd[n] = 0;
	const char* const envp[] = {"HOME=/", "PATH=/bin", pwd, nullptr};

	char path[posix::PATH_LIMIT + 256];
	n = 0;
	if (argv[1][0] != '/') {
		for (const char* p = pwd + 4; *p; ++p) path[n++] = *p;
		path[n++] = '/';
	}
	for (const char* p = argv[1]; *p && n + 1 < sizeof(path); ++p) path[n++] = *p;
	path[n] = 0;

	posix::set_console_output(print);
	const long long pid = posix::syscall(posix::nr::EXECVE,
		reinterpret_cast<posix::u64>(path), reinterpret_cast<posix::u64>(argv + 1),
		reinterpret_cast<posix::u64>(envp));
	int status = 0;
	if (pid > 0) posix::syscall(posix::nr::WAIT4, static_cast<posix::u64>(pid),
	                            reinterpret_cast<posix::u64>(&status));
	posix::set_console_output(nullptr);

	if (pid <= 0) {
		print("run: ");
		print(argv[1]);
		switch (-pid) {
		case posix::err::NOENT: print(": not found\n"); return 127;
		case posix::err::ACCES: print(": permission denied\n"); break;
		case posix::err::NOEXEC: print(": not a static ELF64 program this kernel can load\n"); break;
		case posix::err::NOMEM: print(": out of memory\n"); break;
		default:
			print(": cannot start (error ");
			print_number(print, -pid);
			print(")\n");
		}
		return 126;
	}
	const int code = (status >> 8) & 0xFF;
	if (code) {
		print("run: exit status ");
		print_number(print, code);
		print("\n");
	}
	return code;
}

} // namespace

Result run(const char* line, Print print, const char* cwd) {
	while (*line == ' ') ++line;

	ToolMain entry = nullptr;
	if (is_command(line, "ld")) entry = KTools::ld_main;
	else if (is_command(line, "make")) entry = KTools::make_main;
	else if (is_command(line, "py")) entry = KTools::py_main;
	// `run -s <script.esh>` belongs to the shell itself (src/shell/shell.cpp).
	else if (is_command(line, "run") && !(line[3] == ' ' && line[4] == '-')) entry = run_main;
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
	program_cwd = cwd;
	ToolCall call = {entry, argc, argv, print, 0};
	zanop_call_on_stack(stack + TOOL_STACK_BYTES, tool_thunk, &call);
	Memory::deallocate(stack);
	return {true, call.code};
}

} // namespace tools_shell
