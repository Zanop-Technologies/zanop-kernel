#ifndef KTOOLS_ESH_HPP
#define KTOOLS_ESH_HPP

// ECMXS shell scripts (.esh): a bash-flavoured script language whose commands
// are the ECMXS shell's own commands and whose variables are declared with a
// typed `def(...)` statement.
//
// Syntax summary:
//   # comment
//   def(str)   name=text              string (rest of line; optional quotes)
//   def(int)   count=42               integer
//   def(bool)  flag=true              boolean (true/false)
//   def(null)  nothing=               null (empty content, or the word null)
//   def(array) items=a b c            whitespace-separated list
//
// Variables are referenced as $name or ${name}; ${name[1]} indexes an array
// (0-based). $? is the exit status of the last command and $# the number of
// positional arguments. A command line is an ECMXS command after variable
// expansion (the caller executes it), with the usual quoting:
//   echo "hello $name"      double quotes: expansion happens
//   echo 'hello $name'      single quotes: literal text
//   echo hello\ world       backslash escapes the next character
// The status of a command is its exit code (0 = success).
//
// Control flow (bash style, either newline- or `;`-separated):
//   if <cond>; then ... elif <cond>; then ... else ... fi
//   for <var> in <words...>; do ... done
//   while <cond>; do ... done
//   break / continue
//   exit [status]
// A condition is true when it is `true`, a bool variable holding true, a
// comparison (`a = b`, `a != b`, `a == b`, numeric `-eq -ne -lt -le -gt -ge`),
// a file test (`-f path`, `-d path`, `-e path`) or a command that exits 0.
//
// Not supported: pipes, redirection (use the ECMXS commands' own options),
// subshells, functions, background jobs and arithmetic expansion.

namespace KTools {

using PrintFn = void (*)(const char* text);

// Executes one ECMXS command line (already variable-expanded) and returns its
// exit status: 0 for success, non-zero for failure. `ctx` is passed through.
using EshExecFn = int (*)(const char* command, void* ctx);

// Stack esh_run needs below its caller. Like the other interpreters it recurses
// with the script's nesting, so a caller on a small stack (the kernel's own is
// far smaller) must switch to one of at least this size first; see
// tools_shell.cpp / src/shell/shell.cpp.
constexpr unsigned long ESH_STACK_BYTES = 256 * 1024;

// Runs `source` (the text of a .esh script). `exec` runs each ECMXS command.
// Returns the script's exit status.
int esh_run_source(const char* source, PrintFn out, EshExecFn exec, void* ctx);

// `esh <script.esh> [args...]` -- reads the script from the root filesystem and
// runs it. `cwd` is the shell's current directory (relative script paths and
// file tests resolve against it). Returns the script's exit status.
int esh_main(int argc, const char* const* argv, PrintFn out, EshExecFn exec,
             void* ctx, const char* cwd = "/");

} // namespace KTools

#endif
