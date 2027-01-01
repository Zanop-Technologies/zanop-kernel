// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- the developer-tool commands of the ECMXS shell (COMMANDLIST.md),
// shared by every shell that ships: the kernel's own src/shell/shell.cpp and
// zanop-desktop-os's shell/src/legacy_shell.cpp, the same way fs_shell is.
//
//   ld -o <output> <input.o> ...   the in-kernel linker        (src/tools/kld.cpp)
//   make [-f <file>] [<target>]    the in-kernel make          (src/tools/kmake.cpp)
//   py <script.py> [args...]       the in-kernel Python subset (src/tools/kpy.cpp)
//   run <program> [args...]       a static ELF64 program in ring 3 (src/process_vm.cpp)
//   java <App.class> [args...]     reports that the Java runtime is not built in
//
// The tools print through the caller's text sink and end their own lines.
#pragma once

namespace tools_shell {

using Print = void (*)(const char* text);

struct Result {
	bool handled;   // the line was one of these commands (successful or not)
	int code;       // the tool's exit code when handled
};

// Runs `line` when it is one of the commands above. `cwd` is the shell's
// current directory, which a py script sees as os.getcwd().
Result run(const char* line, Print print, const char* cwd = "/");

} // namespace tools_shell
