#ifndef KTOOLS_KLD_HPP
#define KTOOLS_KLD_HPP

// In-kernel static linker: the Zanop equivalent of GNU ld for user programs.
//
// Links ELF64 relocatable object files (ET_REL, as produced by
// `clang --target=x86_64-elf -c`) into a static ET_EXEC image laid out like
// src/user_link.ld, so the result can be started with the shell's `run`
// command through the normal ProcessVM::load_elf path.
//
// Supported: .text/.rodata/.data/.bss collection, global symbol resolution
// (including undefined-strong and common symbols), and the R_X86_64_64 /
// PC32 / PLT32 / 32 / 32S relocations
// relocations, which is what -mcmodel=large freestanding objects emit.
// Not supported: dynamic linking, weak/hidden visibility subtleties,
// archives, linker scripts (the fixed user_link.ld layout is hard-wired).

namespace KTools {

// Shell-facing print function: writes one line/fragment to the console.
using PrintFn = void (*)(const char* text);

// Links object files into an output executable.
//   argv[0] is the tool name ("ld"), then any order of:
//     -o <output>     output file (default a.out)
//     <input.o>...    object files, in link order
// Returns 0 on success, 1 on failure (message goes through `out`).
int ld_main(int argc, const char* const* argv, PrintFn out);

} // namespace KTools

#endif
