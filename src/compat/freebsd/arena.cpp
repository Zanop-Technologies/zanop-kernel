// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#include "arena.hpp"

namespace freebsd {

namespace {

struct Block {
    size_t size;      // payload bytes after this header
    Block* next;      // next block in address order
    size_t used;      // 1 = allocated
    size_t pad;       // keeps the header at 32 bytes so payloads stay 16-aligned
};

static_assert(sizeof(Block) == 32, "Block header must be 32 bytes");

alignas(4096) uint8_t g_storage[ZANOP_ARENA_BYTES];
Block* g_first = nullptr;

inline uintptr_t address_of(const void* p) { return reinterpret_cast<uintptr_t>(p); }
inline uintptr_t round_up(uintptr_t v, uintptr_t a) { return (v + a - 1) & ~(a - 1); }

void init_once() {
    if (g_first != nullptr) return;
    g_first = reinterpret_cast<Block*>(g_storage);
    g_first->size = sizeof(g_storage) - sizeof(Block);
    g_first->next = nullptr;
    g_first->used = 0;
}

inline uint8_t* payload(Block* b) { return reinterpret_cast<uint8_t*>(b) + sizeof(Block); }

// Cuts `b` after `keep` payload bytes when the rest can hold a useful block.
void split(Block* b, size_t keep) {
    if (b->size < keep + sizeof(Block) + 16) return;
    Block* rest = reinterpret_cast<Block*>(payload(b) + keep);
    rest->size = b->size - keep - sizeof(Block);
    rest->next = b->next;
    rest->used = 0;
    b->size = keep;
    b->next = rest;
}

} // namespace

void* arena_alloc(size_t size, size_t alignment) {
    init_once();
    if (alignment != 0 && (alignment & (alignment - 1)) != 0) return nullptr;   // not a power of two
    if (alignment < 16) alignment = 16;
    size = static_cast<size_t>(round_up(size == 0 ? 1 : size, 16));

    for (Block* b = g_first; b != nullptr; b = b->next) {
        if (b->used) continue;
        uintptr_t start = address_of(payload(b));
        if ((start & (alignment - 1)) != 0) {
            // Start a new block whose payload is aligned; the front part stays
            // free (possibly header-only).
            const uintptr_t aligned = round_up(start + sizeof(Block), alignment);
            const size_t lead = static_cast<size_t>(aligned - sizeof(Block) - start);
            if (b->size < lead + sizeof(Block) + size) continue;
            Block* mid = reinterpret_cast<Block*>(aligned - sizeof(Block));
            mid->size = b->size - lead - sizeof(Block);
            mid->next = b->next;
            mid->used = 0;
            b->size = lead;
            b->next = mid;
            b = mid;
        }
        if (b->size < size) continue;
        split(b, size);
        b->used = 1;
        return payload(b);
    }
    return nullptr;
}

bool arena_owns(const void* ptr) {
    const uintptr_t a = address_of(ptr);
    return a >= address_of(g_storage) + sizeof(Block) && a < address_of(g_storage) + sizeof(g_storage);
}

void arena_free(void* ptr) {
    if (ptr == nullptr || !arena_owns(ptr)) return;
    init_once();
    Block* target = reinterpret_cast<Block*>(static_cast<uint8_t*>(ptr) - sizeof(Block));
    target->used = 0;
    // Coalesce with neighbours (single pass: the list is in address order).
    for (Block* b = g_first; b != nullptr; ) {
        if (!b->used && b->next != nullptr && !b->next->used) {
            b->size += sizeof(Block) + b->next->size;
            b->next = b->next->next;       // stay on b: it may swallow the next one too
        } else {
            b = b->next;
        }
    }
}

size_t arena_free_bytes() {
    init_once();
    size_t total = 0;
    for (Block* b = g_first; b != nullptr; b = b->next) if (!b->used) total += b->size;
    return total;
}

} // namespace freebsd
