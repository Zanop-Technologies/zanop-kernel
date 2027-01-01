#ifndef PROCESS_VM_HPP
#define PROCESS_VM_HPP

// Per-process user memory management: address-space regions (ELF image,
// stack, heap), the ELF64 loader, and program-argument stack setup.
//
// Every process that runs real code owns a Memory::VMem address space. This
// module fills it:
//
//   load_elf()   -- validate the ELF64 header and program headers, map each
//                   PT_LOAD segment at its p_vaddr with its own protection,
//                   zero .bss, map the stack and lay out argc/argv/envp/auxv
//                   on it as the Linux kernel does.
//   heap/brk     -- the data segment break, extended page by page.

#include "types.hpp"
#include "memory/vmem.hpp"

namespace ProcessVM {

// --- regions ----------------------------------------------------------------

constexpr uintptr_t ELF_LOAD_BASE = Memory::VMem::USER_BASE;       // L4 slot 8 + 4 MiB
constexpr uintptr_t STACK_TOP     = Memory::VMem::USER_STACK_TOP;
constexpr uintptr_t STACK_MAX_PAGES = 64;          // 256 KiB stack cap
// Nothing grows the stack on a fault, so all of it is mapped at load time.
constexpr size_t    STACK_INIT_PAGES = STACK_MAX_PAGES;

// Heap starts one page above the highest mapped ELF segment (brk_base) and
// may grow to 32 MiB into the user slot (well below the stack region).
constexpr uintptr_t HEAP_LIMIT = Memory::VMem::USER_BASE + 0x2000000ull;
constexpr uintptr_t MMAP_BASE = HEAP_LIMIT + Memory::VMem::PAGE_SIZE;
constexpr uintptr_t MMAP_LIMIT = STACK_TOP - STACK_MAX_PAGES * Memory::VMem::PAGE_SIZE;

// Load result.
struct LoadResult {
    bool ok;
    uint64_t entry;         // ELF entry point, virtual
    uintptr_t brk_base;     // first free byte above the loaded image
    uintptr_t stack_top;    // initial rsp after argv/envp/auxv setup
    // Dynamic-image fields (Stage 1 of dynamic linking, see dynlink.hpp):
    // a static image leaves `dynamic` false and `interp` empty.
    bool dynamic;
    uintptr_t dynamic_address;  // PT_DYNAMIC in memory, 0 when static
    char interp[64];            // PT_INTERP path, empty when static
};

// Parses `image` (size bytes) and maps its PT_LOAD segments into the address
// space `pml4`. `argv`/`envp` are NULL-terminated vectors (or null) copied onto
// the new stack. On failure `ok` is false and the caller destroys `pml4`.
// Callers that can be preempted hold the scheduler around the load.
//
// A dynamic image (one with PT_INTERP + PT_DYNAMIC) still has its segments
// mapped here; `out.dynamic`/`out.interp`/`out.dynamic_address` report what
// the (Stage 2) linker needs. The caller must refuse to run it until the
// interpreter is loaded -- DynLink::link_image() is the seam for that.
LoadResult load_elf(uintptr_t pml4, const uint8_t* image, size_t size,
                    const char* const* argv, const char* const* envp);

// Extends the program break. Returns the new break or 0 on failure.
uintptr_t brk(uintptr_t pml4, uintptr_t current_brk, uintptr_t new_brk);

// Maps anonymous pages in the process's mmap region. `fixed` requires the
// requested address; otherwise it is treated as a hint.
uintptr_t mmap(uintptr_t pml4, uintptr_t address, size_t length, bool fixed,
               uintptr_t prot);
bool munmap(uintptr_t pml4, uintptr_t address, size_t length);

// Frees every user page of the address space and the space itself.
void destroy(uintptr_t pml4);

// The process's initial break as recorded at load time (set by load_elf).
uintptr_t initial_brk(uintptr_t pml4);

} // namespace ProcessVM

#endif
