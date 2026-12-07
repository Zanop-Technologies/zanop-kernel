#ifndef PROCESS_VM_HPP
#define PROCESS_VM_HPP

// Per-process user memory management: address-space regions (ELF image,
// stack, heap), the ELF64 loader, and program-argument stack setup.
//
// Every process that runs real code owns a Memory::VMem address space. This
// module fills it:
//
//   load_elf()   -- parse the ELF64 header and program headers, map each
//                   PT_LOAD segment at its p_vaddr with the right
//                   protection, zero .bss, and return the entry point.
//   setup_stack()-- map the stack pages and push argv/envp/auxv so a
//                   freshly loaded program sees the standard C main ABI
//                   (argc/argv/envp/auxv), as the Linux kernel does.
//   heap/brk     -- the data segment break, extended page by page.

#include "types.hpp"
#include "memory/vmem.hpp"

namespace ProcessVM {

// --- regions ----------------------------------------------------------------

constexpr uintptr_t ELF_LOAD_BASE = 0x400000ull;   // 4 MiB: classic Linux ET_EXEC base
constexpr uintptr_t STACK_TOP     = 0x4000000ull;  // 64 MiB: stack grows down
constexpr uintptr_t STACK_MAX_PAGES = 64;          // 256 KiB stack cap
constexpr size_t    STACK_INIT_PAGES = 8;          // 32 KiB to start

// Heap starts one page above the highest mapped ELF segment (brk_base), and
// grows up to HEAP_LIMIT.
constexpr uintptr_t HEAP_LIMIT = 0x2000000ull;     // 32 MiB

// Load result.
struct LoadResult {
    bool ok;
    uint64_t entry;         // ELF entry point, virtual
    uintptr_t brk_base;     // first free byte above the loaded image
    uintptr_t stack_top;    // initial rsp after argv/envp/auxv setup
};

// Parses `image` (size bytes) and maps its PT_LOAD segments into the address
// space `pml4`. `argv`/`envp` are NUL-terminated strings copied onto the new
// stack. Returns entry/brk/stack in `out`.
LoadResult load_elf(uintptr_t pml4, const uint8_t* image, size_t size,
                    const char* const* argv, const char* const* envp);

// Extends the program break. Returns the new break or 0 on failure.
uintptr_t brk(uintptr_t pml4, uintptr_t current_brk, uintptr_t new_brk);

// Frees every user page of the address space and the space itself.
void destroy(uintptr_t pml4);

// The process's initial break as recorded at load time (set by load_elf).
uintptr_t initial_brk(uintptr_t pml4);

} // namespace ProcessVM

#endif
