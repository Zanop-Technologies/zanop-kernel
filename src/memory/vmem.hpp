#ifndef MEMORY_VMEM_HPP
#define MEMORY_VMEM_HPP

// Per-process virtual memory.
//
// The original kernel had one address space (the boot page tables, built
// with 2 MiB pages) and one user region at 0x0C000000. Preemptive
// multitasking needs each process to own its own address space, so this
// module adds:
//
//   AddressSpace -- an independent PML4 the kernel builds by copying the
//                   kernel's higher-half mappings (all kernel mappings are
//                   above KERNEL_VMA and are mapped 1:1 in the boot
//                   page-table walk, so copying the L4 entries at 510/511
//                   carries the whole higher half over).
//   region ops   -- user region bookkeeping (load, stack, heap, brk) on top
//                   of the page tables, all in USER_BASE..USER_TOP.
//
// Kernel code is identity-mapped in the lower half (the .text/.data/.heap
// 2 MiB pages the boot code maps) plus the higher half, so both halves are
// copied and the child sees the kernel exactly as the parent did.

#include "../types.hpp"

namespace Memory {
namespace VMem {

constexpr uintptr_t PAGE_SIZE = 4096;
constexpr uint64_t FLAG_PRESENT  = 1ull << 0;
constexpr uint64_t FLAG_WRITE    = 1ull << 1;
constexpr uint64_t FLAG_USER     = 1ull << 2;
constexpr uint64_t FLAG_NOEXEC   = 1ull << 63;
constexpr uint64_t FLAG_GLOBAL   = 1ull << 8;

// Higher-half window. The boot page tables map the kernel here (see
// src/arch/x86_64/linker.ld: KERNEL_VMA = 0xFFFFFFFF80000000).
constexpr uintptr_t HIGHER_HALF_BASE = 0xFFFFFFFF80000000ull;
constexpr uintptr_t HIGHER_HALF_L4_INDEX = 511;
// The boot code also maps everything 1:1 in the low 4 GiB, entry 0 of L4.
constexpr uintptr_t IDENTITY_L4_INDEX = 0;

constexpr uintptr_t ADDRESS_MASK = 0x000FFFFFFFFFF000ull;

// Physical memory. The boot code identity-maps the first 4 GiB with 2 MiB
// pages (see boot.asm setup_page_tables), so any physical page below 4 GiB
// is already mapped in every address space after the clone.
constexpr uintptr_t PHYS_LIMIT = 0x100000000ull;

// --- address spaces ---------------------------------------------------------

// Creates an address space by cloning the kernel's current one. Returns the
// physical address of the new PML4, or 0 on failure (out of page tables).
uintptr_t create_address_space();

// Destroys an address space: frees its PML4 and the page tables it owns.
void destroy_address_space(uintptr_t pml4_physical);

// Switches the CPU to `pml4_physical`. Returns the previous physical CR3.
uintptr_t switch_address_space(uintptr_t pml4_physical);

// The current address space's physical PML4.
uintptr_t current_address_space();

// The kernel's own (boot) address space, valid after init().
uintptr_t kernel_address_space();

// Records the current (boot) PML4 as the kernel address space. Call once
// from Memory::init() after the boot page tables are live.
void set_kernel_address_space(uintptr_t pml4_physical);

// Turns on no-execute pages (EFER.NXE) when the CPU has them. Until then, and
// on CPUs without the feature, FLAG_NOEXEC is dropped from new mappings: the
// bit is reserved and would fault.
void enable_noexec();

// Reloads CR3 from its current value: flushes all non-global translations.
void flush_all();

// --- per-address-space page ops ---------------------------------------------
//
// These take an explicit PML4 so the kernel can load an ELF image into a
// process's address space before running it.

bool map_page_in(uintptr_t pml4_physical, uintptr_t virtual_address,
                 uintptr_t physical_address, uint64_t flags);
bool unmap_page_in(uintptr_t pml4_physical, uintptr_t virtual_address);
bool free_page_in(uintptr_t pml4_physical, uintptr_t virtual_address);
uintptr_t translate_in(uintptr_t pml4, uintptr_t virtual_address);

// Allocates a physical page (from the 2 MiB block region under the kernel
// heap) and maps it at `virtual_address` with `flags`.
bool alloc_page_in(uintptr_t pml4_physical, uintptr_t virtual_address,
                   uint64_t flags);

// Allocates and maps `pages` consecutive pages. The first allocation fails
// clean if the allocator is exhausted.
bool alloc_pages_in(uintptr_t pml4_physical, uintptr_t virtual_address,
                    size_t pages, uint64_t flags);

// --- user region layout -----------------------------------------------------

// User region layout (per address space).
//
// User VAs live in L4 slot 8 (VA 0x400_0000_0000 .. +512 GiB), which
// the boot page tables never touch: slot 0 is the supervisor identity map
// (2 MiB huge pages, shared), slot 510/511 the kernel heap/higher half.
// Keeping user memory in its own slot means the per-process L4 user entry
// can be built freely with 4 KiB pages without colliding with the shared
// huge-page identity mapping.
constexpr uintptr_t USER_L4_INDEX = 8;
constexpr uintptr_t USER_L4_VA = USER_L4_INDEX << 39;   // 0x40000000000 (512 GiB slot)

// Offsets within the user slot:
//   +0x00400000  load base (ELF segments)
//   +0x04000000  stack top (grows down), 64 MiB into the slot
constexpr uintptr_t USER_BASE = USER_L4_VA + 0x400000ull;      // ELF load base
constexpr uintptr_t USER_STACK_TOP = USER_L4_VA + 0x4000000ull;

// Max user memory per process: 16 MiB of 4K pages. Enough for the test
// programs and a small libc; the process table bounds the total.
constexpr size_t USER_MAX_PAGES = 4096;

struct AddressSpaceStats {
    size_t pages_mapped;    // 4K pages currently mapped in user half
    size_t tables_used;     // page-table pages owned by this space
};

AddressSpaceStats stats_for(uintptr_t pml4_physical);

} // namespace VMem
} // namespace Memory

#endif
