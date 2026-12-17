#ifndef MEMORY_ALLOCATOR_HPP
#define MEMORY_ALLOCATOR_HPP

#include "../types.hpp"

namespace Memory {

// Kernel heap: a first-fit free list that grows on demand.
//
// The heap lives in the window boot.asm maps with page_table_l2_17: virtual
// 0x440000000..0x450000000 onto physical 0x10000000..0x20000000 (128 2 MiB
// pages, present in every address space because VMem copies L4 entry 0).
// The heap starts at HEAP_START with HEAP_INITIAL_SIZE bytes and grows in
// HEAP_GROW_STEP steps, up to the end of the usable RAM region that holds it
// (from the Multiboot2 memory map, minus boot modules) and never past
// HEAP_MAX_SIZE. Growth needs no page-table changes: every byte of the window
// is mapped already; what bounds it is whether the physical memory behind it
// is RAM nobody else uses, which only the memory map can tell.
constexpr std::uintptr_t HEAP_START = 0x444400000ULL;
// What the heap may use before (or without) a memory map: the 100 KiB the
// kernel has always used there.
constexpr std::size_t HEAP_INITIAL_SIZE = 100 * 1024;
// 64 MiB: whole-file reads (syscall.cpp, kernel_backend.cpp) and ELF images
// are allocated in one piece, so the cap bounds the largest such file, while
// keeping the heap's physical end (0x14400000 + 64 MiB = 388 MiB) well inside
// the window and a 1 GiB QEMU guest.
constexpr std::size_t HEAP_MAX_SIZE = 64 * 1024 * 1024;
constexpr std::size_t HEAP_GROW_STEP = 64 * 1024;
// End of the boot heap window (see above and src/compat/freebsd/dma_phys.hpp).
constexpr std::uintptr_t HEAP_WINDOW_END = 0x450000000ULL;
static_assert(HEAP_START + HEAP_MAX_SIZE <= HEAP_WINDOW_END, "heap must stay inside the boot heap window");

// Sets the heap up. With the Multiboot2 info address the heap may grow over
// the usable RAM that follows it; without it (0) it stays HEAP_INITIAL_SIZE.
// Calling it again (allocate() runs init(0) if nothing has) only updates how
// far the heap may grow and keeps every allocation.
void init(std::uint64_t multiboot_info_addr = 0);
void* allocate(std::size_t size, std::size_t align = alignof(std::max_align_t));
void deallocate(void* ptr);
// Bytes that can still be allocated: free blocks plus the room left to grow.
std::size_t free_bytes();
// Bytes the heap spans now, and the most it may grow to.
std::size_t heap_size();
std::size_t heap_capacity();

#ifdef MEMORY_TESTING
// Host tests: run the allocator over [base, base + capacity), starting with
// `initial` bytes. `base` must be 16-byte aligned.
void init_for_testing(void* base, std::size_t initial, std::size_t capacity);
#endif

} // namespace Memory

#ifndef MEMORY_TESTING
// Required for any plain `new`/`delete` used anywhere in the kernel --
// without these, such code compiles fine but fails to LINK with an
// undefined-reference error, since -nostdlib provides no default ones.
void* operator new(std::size_t size);
void* operator new[](std::size_t size);
void operator delete(void* ptr) noexcept;
void operator delete[](void* ptr) noexcept;
#endif

#endif
