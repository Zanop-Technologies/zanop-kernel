#ifndef KTOOLS_KPY_HPP
#define KTOOLS_KPY_HPP

// In-kernel Python compatibility layer: a tree-walking interpreter for a
// practical subset of Python 3, enough for shell-script-grade programs on
// Zanop (glue, text processing, small tools).
//
// Supported: numbers (64-bit ints; doubles where written with a '.'),
// strings, booleans/None, lists, dicts (str/int keys, insertion order), variables, arithmetic (+ - * / // %),
// comparisons, and/or/not, indexing and slices, if/elif/else, while,
// for..in (range/list/string), break/continue, def/return/pass,
// string concatenation, f-strings, str.format, and the builtins print, len, range,
// str, int, float, abs, min, max, sum, sorted, input.
// Dicts: {k: v} literals, d[k], d[k] = v, del d[k], `in`, len, iteration (keys),
// and keys/values/items/get/pop.
// f-strings: f"{x}", {x!r}/{x!s}, nested expressions, {{ }} escapes and format
// specs ([[fill]align][sign][#][0][width][,][.prec][s d b o x X f F]), including
// nested {width}. str.format takes the same specs with positional fields only
// ({}, {0}); keyword arguments and e/g/% types are not supported.
// Exceptions: try/except [Type | (A, B)] [as e]/else/finally, raise X("msg"),
// raise X, bare raise, with the builtin types Exception, ValueError, TypeError,
// IndexError, KeyError, ZeroDivisionError, NameError, AttributeError,
// RuntimeError, MemoryError, LookupError, ArithmeticError, OverflowError and
// SyntaxError (an imported file that does not parse). The interpreter's
// own runtime errors are raised as these types, so they are catchable. An
// uncaught exception prints "Type: message" and the script exits with 1.
// Files: open(path[, mode]) with mode 'r' (default), 'w' or 'a' gives a file
// object with read([n]), readline(), readlines(), write(text), flush(),
// close(), the attribute `closed`, and `for line in f`. Paths are taken from
// the shell's current directory. At most 8 files are open at once; text
// written to a file reaches the filesystem at flush(), close() or the end of
// the run. There is no `with` statement and no binary mode.
// Modules: sys (argv, exit), os (listdir, getcwd, path.exists), math (floor,
// sqrt, pow, exp, the logarithms, the trigonometric functions and so on) and
// time (time, sleep, on the kernel timer). Any other `import name` runs name.py
// from the script's directory or else from the root of the filesystem, once per
// run and in its own namespace; __name__ is the module's name there and
// "__main__" in the script. At most 8 files; no packages.
// Not supported: generators, tuples, the `with` statement.

namespace KTools {

using PrintFn = void (*)(const char* text);

// Stack py_main needs below its caller. The interpreter recurses with the
// script's nesting and stops with a clean error once it has used this much,
// so a caller on a smaller stack (the kernel's own is far smaller) must
// switch to one of at least this size first; see tools_shell.cpp.
constexpr unsigned long PY_STACK_BYTES = 512 * 1024;

// The directory os.getcwd() reports and that relative paths given to the os
// module start from, until the next call: the calling shell's current
// directory. "/" when never set or when `cwd` is null or too long.
void py_set_cwd(const char* cwd);

// `py <script.py> [args...]` -- runs a Python source file from the root
// filesystem. Returns the script's exit code (0 on success).
int py_main(int argc, const char* const* argv, PrintFn out);

} // namespace KTools

#endif
