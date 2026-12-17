#include "allocator.hpp"
#ifndef MEMORY_TESTING
#include "paging.hpp"
#include "../framebuffer/multiboot.hpp"
#endif

namespace Memory {
namespace {
struct Block { std::size_t size; Block* next; bool free; };
// Request sizes are rounded to this, so every block header stays 8-aligned.
constexpr std::size_t GRANULE = 16;

// The heap spans [heap_base, heap_end) and may grow up to heap_limit. Blocks
// tile it in address order; the last block's payload ends at heap_end.
std::uintptr_t heap_base = 0;
std::uintptr_t heap_end = 0;
std::uintptr_t heap_limit = 0;
Block* first = nullptr;
bool initialized = false;

std::uintptr_t align_up(std::uintptr_t value, std::size_t alignment) {
    if (alignment < alignof(void*)) alignment = alignof(void*);
    if ((alignment & (alignment - 1)) != 0) return 0;
    if (value > static_cast<std::uintptr_t>(-1) - (alignment - 1)) return 0;
    return (value + alignment - 1) & ~(static_cast<std::uintptr_t>(alignment) - 1);
}
void split(Block* block, std::size_t requested) {
    if (requested > static_cast<std::size_t>(-1) - sizeof(Block) - alignof(void*) ||
        block->size < requested + sizeof(Block) + alignof(void*)) return;
    Block* tail = reinterpret_cast<Block*>(reinterpret_cast<std::uintptr_t>(block + 1) + requested);
    tail->size = block->size - requested - sizeof(Block);
    tail->next = block->next;
    tail->free = true;
    block->size = requested;
    block->next = tail;
}
void coalesce() {
    for (Block* block = first; block && block->next;) {
        if (block->free && block->next->free) {
            block->size += sizeof(Block) + block->next->size;
            block->next = block->next->next;
        } else block = block->next;
    }
}

void setup(std::uintptr_t base, std::size_t initial, std::size_t capacity) {
    heap_base = base;
    heap_end = base + initial;
    heap_limit = base + (capacity & ~(GRANULE - 1));
    first = reinterpret_cast<Block*>(base);
    first->size = initial - sizeof(Block);
    first->next = nullptr;
    first->free = true;
    initialized = true;
}

// First fit. `size` is already rounded to GRANULE.
void* fit(std::size_t size, std::size_t align) {
    for (Block* block = first; block; block = block->next) {
        if (!block->free) continue;
        std::uintptr_t payload = align_up(reinterpret_cast<std::uintptr_t>(block + 1), align);
        if (!payload) return nullptr;
        std::size_t prefix = payload - reinterpret_cast<std::uintptr_t>(block + 1);
        // A gap that is neither zero nor big enough to become a free block of
        // its own cannot be used as is (the header is not a multiple of the
        // alignment, so this is the usual case for align > 8): take the next
        // aligned address instead of skipping the block.
        while (prefix != 0 && prefix < sizeof(Block) + alignof(void*)) {
            if (payload > static_cast<std::uintptr_t>(-1) - align) break;
            payload += align;
            prefix += align;
        }
        if (block->size < prefix || block->size - prefix < size) continue;
        if (prefix >= sizeof(Block) + alignof(void*)) {
            Block* aligned = reinterpret_cast<Block*>(payload - sizeof(Block));
            aligned->size = block->size - prefix;
            aligned->next = block->next;
            aligned->free = true;
            block->size = prefix - sizeof(Block);
            block->next = aligned;
            block->free = true;
            split(aligned, size);
            aligned->free = false;
            return reinterpret_cast<void*>(payload);
        }
        if (prefix) continue;
        split(block, size);
        block->free = false;
        return reinterpret_cast<void*>(payload);
    }
    return nullptr;
}

// Extends the heap so its last block is a free block that fits `size` bytes
// at `align` (with room for the alignment gap). Grows in HEAP_GROW_STEP
// steps, or by whatever is left below heap_limit. False if that is not enough.
bool grow(std::size_t size, std::size_t align) {
    Block* last = first;
    while (last->next) last = last->next;
    // fit() may skip up to align + sizeof(Block) + 8 bytes to reach an
    // aligned payload; a new block also needs its own header.
    const std::size_t want = size + align + 2 * sizeof(Block) + GRANULE;
    const std::size_t have = last->free ? last->size + sizeof(Block) : 0;
    if (want <= have) return false;   // fit() would have used it
    std::size_t extra = want - have;
    extra = (extra + HEAP_GROW_STEP - 1) / HEAP_GROW_STEP * HEAP_GROW_STEP;
    const std::size_t room = heap_limit - heap_end;
    if (extra > room) {
        if (want - have > room) return false;
        extra = room;
    }
    if (last->free) {
        last->size += extra;
    } else {
        Block* added = reinterpret_cast<Block*>(heap_end);
        added->size = extra - sizeof(Block);
        added->next = nullptr;
        added->free = true;
        last->next = added;
    }
    heap_end += extra;
    return true;
}

#ifndef MEMORY_TESTING
// How far the heap may grow: the usable RAM after the heap's first physical
// byte (memory map minus boot modules and the info block), capped at
// HEAP_MAX_SIZE and to where the window maps the heap linearly.
std::size_t growth_capacity(std::uint64_t multiboot_info_addr) {
    const std::uintptr_t physical = Paging::translate(HEAP_START);
    if (physical == 0) return 0;
    const std::uint64_t end = multiboot::usable_end(multiboot_info_addr, physical);
    if (end <= physical) return 0;
    std::uint64_t capacity = end - physical;
    if (capacity > HEAP_MAX_SIZE) capacity = HEAP_MAX_SIZE;
    constexpr std::size_t LARGE_PAGE = 0x200000;
    for (std::uint64_t offset = 0; offset < capacity; offset += LARGE_PAGE - (offset % LARGE_PAGE)) {
        if (Paging::translate(HEAP_START + offset) != physical + offset) return static_cast<std::size_t>(offset);
    }
    if (Paging::translate(HEAP_START + capacity - 1) != physical + capacity - 1) return 0;
    return static_cast<std::size_t>(capacity);
}
#endif
} // namespace

#ifndef MEMORY_TESTING
void init(std::uint64_t multiboot_info_addr) {
    if (!initialized) {
        Paging::init();
        setup(HEAP_START, HEAP_INITIAL_SIZE, HEAP_INITIAL_SIZE);
    }
    if (multiboot_info_addr == 0) return;
    const std::size_t capacity = growth_capacity(multiboot_info_addr) & ~(GRANULE - 1);
    if (capacity > heap_limit - heap_base) heap_limit = heap_base + capacity;
}
#else
void init(std::uint64_t) {}

void init_for_testing(void* base, std::size_t initial, std::size_t capacity) {
    setup(reinterpret_cast<std::uintptr_t>(base), initial, capacity);
}
#endif

void* allocate(std::size_t size, std::size_t align) {
    if (!initialized) init();
    if (size == 0) size = 1;
    if (align < alignof(void*)) align = alignof(void*);
    const std::size_t capacity = heap_limit - heap_base;
    if ((align & (align - 1)) != 0 || size > capacity || align > capacity) return nullptr;
    size = (size + GRANULE - 1) & ~(GRANULE - 1);
    if (void* found = fit(size, align)) return found;
    if (!grow(size, align)) return nullptr;
    return fit(size, align);
}

void deallocate(void* ptr) {
    const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(ptr);
    if (!initialized || !ptr || address < heap_base + sizeof(Block) || address >= heap_end) return;
    for (Block* block = first; block; block = block->next) {
        const std::uintptr_t start = reinterpret_cast<std::uintptr_t>(block + 1);
        if (address >= start && address < start + block->size && !block->free) {
            block->free = true;
            coalesce();
            return;
        }
    }
}

std::size_t free_bytes() {
    if (!initialized) return HEAP_INITIAL_SIZE - sizeof(Block);
    std::size_t total = heap_limit - heap_end;
    for (Block* block = first; block; block = block->next) if (block->free) total += block->size;
    return total;
}

std::size_t heap_size() { return initialized ? heap_end - heap_base : 0; }

std::size_t heap_capacity() { return initialized ? heap_limit - heap_base : HEAP_INITIAL_SIZE; }

} // namespace Memory

#ifndef MEMORY_TESTING
void* operator new(std::size_t size) { return Memory::allocate(size); }
void* operator new[](std::size_t size) { return Memory::allocate(size); }
void operator delete(void* ptr) noexcept { Memory::deallocate(ptr); }
void operator delete[](void* ptr) noexcept { Memory::deallocate(ptr); }
#endif
