#ifndef KTOOLS_KMAKE_HPP
#define KTOOLS_KMAKE_HPP

// In-kernel make: the Zanop equivalent of GNU make, driving the in-kernel
// linker (`ld`) over Makefiles stored on the root filesystem.
//
// Supported Makefile subset (what a freestanding "hello world" project needs):
//   # comments
//   CC = clang                       variables (expanded in rules)
//   target: dep1 dep2                explicit rules with TAB-indented recipes
//       recipe line
//   .o files may be produced by recipes that call `ld` or copy/cat via
//   write-file recipes:  >file<<text
//
// Recipes run inside the kernel: `ld ...` invokes the in-kernel linker,
// `echo <text> > <file>` writes a file, `run <prog>` starts an ELF.
// The `$(VAR)` and `${VAR}` forms expand variables in prerequisites and
// recipes. There are no implicit rules, wildcards or pattern rules.

namespace KTools {

using PrintFn = void (*)(const char* text);

// `make [file]` -- parses <file> (default "Makefile") from the root
// filesystem and builds the first target. Returns 0 on success.
int make_main(int argc, const char* const* argv, PrintFn out);

} // namespace KTools

#endif
