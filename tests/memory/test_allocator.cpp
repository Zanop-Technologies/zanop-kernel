// SPDX-License-Identifier: AGPL-3.0-or-later
// Host unit tests for the kernel heap (src/memory/allocator.cpp, built with
// -DMEMORY_TESTING over a host buffer) and for the Multiboot2 memory-map
// lookup that bounds its growth (multiboot::usable_end).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

// Declared here rather than through the kernel headers, whose freestanding
// types.hpp clashes with the host C library.
namespace Memory {
void init_for_testing(void* base, unsigned long initial, unsigned long capacity);
void* allocate(unsigned long size, unsigned long align);
void deallocate(void* ptr);
unsigned long free_bytes();
unsigned long heap_size();
unsigned long heap_capacity();
}
namespace multiboot {
unsigned long long usable_end(unsigned long long multiboot_info_addr, unsigned long long physical);
}

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        ++g_checks;                                                                \
        if (!(cond)) {                                                             \
            ++g_failures;                                                          \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
        }                                                                          \
    } while (0)

constexpr unsigned long HEADER = 24;   // sizeof(Block) in allocator.cpp
constexpr unsigned long CAPACITY = 4ul << 20;
unsigned char* g_arena = nullptr;

void fresh(unsigned long initial, unsigned long capacity = CAPACITY) {
    std::memset(g_arena, 0xEE, CAPACITY);
    Memory::init_for_testing(g_arena, initial, capacity);
}

bool inside(const void* p, unsigned long size) {
    const auto a = reinterpret_cast<std::uintptr_t>(p);
    const auto base = reinterpret_cast<std::uintptr_t>(g_arena);
    return a >= base && a + size <= base + Memory::heap_size();
}

bool aligned(const void* p, unsigned long align) {
    return (reinterpret_cast<std::uintptr_t>(p) & (align - 1)) == 0;
}

void test_basic() {
    fresh(64 * 1024);
    const unsigned long empty = Memory::free_bytes();
    CHECK(empty == CAPACITY - HEADER);
    CHECK(Memory::heap_size() == 64 * 1024);
    CHECK(Memory::heap_capacity() == CAPACITY);
    void* a = Memory::allocate(100, 8);
    void* b = Memory::allocate(1, 1);
    void* c = Memory::allocate(0, 16);
    CHECK(a && b && c);
    CHECK(a != b && b != c && a != c);
    std::memset(a, 1, 100);
    std::memset(b, 2, 1);
    CHECK(static_cast<unsigned char*>(a)[99] == 1);
    Memory::deallocate(b);
    Memory::deallocate(a);
    Memory::deallocate(c);
    CHECK(Memory::free_bytes() == empty);
    CHECK(Memory::heap_size() == 64 * 1024);   // no growth needed
}

void test_invalid() {
    fresh(64 * 1024);
    const unsigned long empty = Memory::free_bytes();
    CHECK(Memory::allocate(16, 24) == nullptr);           // not a power of two
    CHECK(Memory::allocate(CAPACITY + 1, 16) == nullptr);  // larger than the heap can ever be
    CHECK(Memory::allocate(~0ul, 16) == nullptr);
    CHECK(Memory::allocate(16, 1ul << 62) == nullptr);
    int outside = 0;
    Memory::deallocate(&outside);                          // not a heap pointer: ignored
    Memory::deallocate(nullptr);
    CHECK(Memory::free_bytes() == empty);
}

void test_alignment() {
    // Fresh heap: the first block's payload is 8 bytes off 16 (24-byte header).
    const unsigned long aligns[] = {8, 16, 32, 64, 128, 256, 4096};
    for (unsigned long align : aligns) {
        fresh(64 * 1024);
        void* p = Memory::allocate(40, align);
        CHECK(p != nullptr);
        CHECK(aligned(p, align));
        CHECK(inside(p, 40));
    }
    // Fragmented heap: odd-sized live blocks between the aligned ones.
    fresh(64 * 1024);
    std::vector<void*> live;
    for (int i = 0; i < 40; ++i) {
        void* odd = Memory::allocate(static_cast<unsigned long>(1 + i * 7), 1);
        CHECK(odd != nullptr);
        live.push_back(odd);
        const unsigned long align = aligns[i % 7];
        void* p = Memory::allocate(static_cast<unsigned long>(16 + i), align);
        CHECK(p != nullptr);
        CHECK(aligned(p, align));
        live.push_back(p);
    }
    for (void* p : live) Memory::deallocate(p);
    CHECK(Memory::free_bytes() == CAPACITY - HEADER);
}

void test_growth() {
    fresh(64 * 1024);
    // One allocation bigger than the initial heap.
    void* big = Memory::allocate(300 * 1024, 16);
    CHECK(big != nullptr);
    CHECK(Memory::heap_size() > 64 * 1024);
    CHECK(Memory::heap_size() <= CAPACITY);
    CHECK(inside(big, 300 * 1024));
    std::memset(big, 0x5A, 300 * 1024);
    // An aligned one that needs another step.
    void* page = Memory::allocate(128 * 1024, 4096);
    CHECK(page != nullptr);
    CHECK(aligned(page, 4096));
    CHECK(inside(page, 128 * 1024));
    std::memset(page, 0x3C, 128 * 1024);
    CHECK(static_cast<unsigned char*>(big)[300 * 1024 - 1] == 0x5A);
    // Many small ones: the heap grows step by step and never past its capacity.
    std::vector<void*> small;
    for (;;) {
        void* p = Memory::allocate(10000, 32);
        if (p == nullptr) break;
        CHECK(aligned(p, 32));
        CHECK(inside(p, 10000));
        std::memset(p, 0x11, 10000);
        small.push_back(p);
    }
    CHECK(small.size() > 300);
    CHECK(Memory::heap_size() <= CAPACITY);
    CHECK(Memory::heap_size() > CAPACITY - 64 * 1024);   // grew up to (nearly) the cap
    CHECK(Memory::allocate(CAPACITY / 2, 16) == nullptr);
    // Everything coalesces back, including the grown part.
    for (void* p : small) Memory::deallocate(p);
    Memory::deallocate(page);
    Memory::deallocate(big);
    CHECK(Memory::free_bytes() == CAPACITY - HEADER);
    void* whole = Memory::allocate(CAPACITY - 4096, 16);
    CHECK(whole != nullptr);
    Memory::deallocate(whole);
}

void test_capacity_not_a_step_multiple() {
    // The last step is cut short to what is left below the cap.
    const unsigned long capacity = 64 * 1024 + 10000;
    fresh(64 * 1024, capacity);
    void* a = Memory::allocate(64 * 1024 + 4000, 16);
    CHECK(a != nullptr);
    CHECK(Memory::heap_size() <= capacity);
    CHECK(Memory::allocate(9000, 16) == nullptr);
    Memory::deallocate(a);
    // No growth room at all: the heap stays its initial size.
    fresh(64 * 1024, 64 * 1024);
    CHECK(Memory::allocate(64 * 1024, 8) == nullptr);
    CHECK(Memory::allocate(32 * 1024, 8) != nullptr);
    CHECK(Memory::heap_size() == 64 * 1024);
}

void test_growth_alignment_gap() {
    // grow() must leave room for the alignment gap, not just the request:
    // with the initial heap full, a new 64 KiB step starts with a 24-byte
    // header, so a 4096-aligned payload in it loses 4072 bytes and a 61 KiB
    // request only fits if grow() takes a second step.
    fresh(64 * 1024);
    void* fill = Memory::allocate(64 * 1024 - 32, 8);   // the whole initial block
    CHECK(fill != nullptr);
    CHECK(Memory::heap_size() == 64 * 1024);
    void* p = Memory::allocate(61 * 1024, 4096);
    CHECK(p != nullptr);
    CHECK(aligned(p, 4096));
    CHECK(inside(p, 61 * 1024));
    Memory::deallocate(p);
    Memory::deallocate(fill);
    CHECK(Memory::free_bytes() == CAPACITY - HEADER);
}

void test_stress() {
    fresh(64 * 1024);
    struct Live { unsigned char* p; unsigned long size; unsigned char tag; };
    std::vector<Live> live;
    unsigned seed = 12345;
    auto next = [&]() { seed = seed * 1103515245u + 12345u; return seed >> 8; };
    for (int round = 0; round < 20000; ++round) {
        if (!live.empty() && (next() % 3 == 0 || live.size() > 400)) {
            const unsigned long i = next() % live.size();
            for (unsigned long k = 0; k < live[i].size; ++k)
                if (live[i].p[k] != live[i].tag) { CHECK(false); break; }
            Memory::deallocate(live[i].p);
            live[i] = live.back();
            live.pop_back();
            continue;
        }
        const unsigned long size = 1 + next() % (next() % 8 == 0 ? 60000 : 600);
        const unsigned long align = 1ul << (next() % 13);
        auto* p = static_cast<unsigned char*>(Memory::allocate(size, align));
        if (p == nullptr) continue;   // heap full for now
        CHECK(aligned(p, align < 8 ? 8 : align));
        CHECK(inside(p, size));
        const auto tag = static_cast<unsigned char>(next());
        std::memset(p, tag, size);
        live.push_back({p, size, tag});
    }
    for (const Live& l : live) {
        for (unsigned long k = 0; k < l.size; ++k)
            if (l.p[k] != l.tag) { CHECK(false); break; }
        Memory::deallocate(l.p);
    }
    CHECK(Memory::free_bytes() == CAPACITY - HEADER);
}

// --- multiboot::usable_end --------------------------------------------------

struct Mbi {
    alignas(8) unsigned char bytes[1024] = {};
    unsigned size = 8;
    void put32(unsigned v) { std::memcpy(bytes + size, &v, 4); size += 4; }
    void put64(unsigned long long v) { std::memcpy(bytes + size, &v, 8); size += 8; }
    void pad() { while (size % 8) bytes[size++] = 0; }
    void mmap(const unsigned long long (*entries)[3], int count) {
        put32(6); put32(16 + 24 * count); put32(24); put32(0);
        for (int i = 0; i < count; ++i) {
            put64(entries[i][0]); put64(entries[i][1]); put32(static_cast<unsigned>(entries[i][2])); put32(0);
        }
        pad();
    }
    void module(unsigned start, unsigned end) {
        put32(3); put32(16 + 6); put32(start); put32(end);
        std::memcpy(bytes + size, "MODUL", 6); size += 6;
        pad();
    }
    unsigned long long finish() {
        put32(0); put32(8);
        std::memcpy(bytes, &size, 4);
        return reinterpret_cast<std::uintptr_t>(bytes);
    }
};

constexpr unsigned long long HEAP_PHYS = 0x14400000;   // phys of HEAP_START

void test_usable_end() {
    const unsigned long long qemu[][3] = {
        {0, 0x9fc00, 1}, {0x9fc00, 0x400, 2}, {0xf0000, 0x10000, 2},
        {0x100000, 0x3fee0000 - 0x100000, 1}, {0x3fee0000, 0x20000, 2}, {0xfffc0000, 0x40000, 2}};
    {
        Mbi m; m.mmap(qemu, 6);
        CHECK(multiboot::usable_end(m.finish(), HEAP_PHYS) == 0x3fee0000);
    }
    {   // a module above the heap ends the usable range; one below does not
        Mbi m; m.module(0x200000, 0x300000); m.module(0x18000000, 0x18100000); m.mmap(qemu, 6);
        CHECK(multiboot::usable_end(m.finish(), HEAP_PHYS) == 0x18000000);
    }
    {   // a module over the heap start leaves no room
        Mbi m; m.module(0x14000000, 0x14500000); m.mmap(qemu, 6);
        CHECK(multiboot::usable_end(m.finish(), HEAP_PHYS) == HEAP_PHYS);
    }
    {   // adjacent available entries are one region
        const unsigned long long split[][3] = {
            {0x100000, 0x14000000, 1}, {0x14100000, 0x1000000, 1}, {0x15100000, 0x2000000, 1}, {0x18000000, 0x100000, 1}};
        Mbi m; m.mmap(split, 4);
        CHECK(multiboot::usable_end(m.finish(), HEAP_PHYS) == 0x17100000);
    }
    {   // too little RAM: the heap start is not in any available region
        const unsigned long long small[][3] = {{0, 0x9fc00, 1}, {0x100000, 0x7f00000, 1}};
        Mbi m; m.mmap(small, 2);
        CHECK(multiboot::usable_end(m.finish(), HEAP_PHYS) == 0);
    }
    {   // reserved memory at the heap start
        const unsigned long long hole[][3] = {{0x100000, 0x14000000, 1}, {0x14100000, 0x1000000, 2}, {0x15100000, 0x1000000, 1}};
        Mbi m; m.mmap(hole, 3);
        CHECK(multiboot::usable_end(m.finish(), HEAP_PHYS) == 0);
    }
    {   // the info block itself is reserved: it ends the range if it lies
        // above the heap start and leaves no room if it covers it
        Mbi m;
        const unsigned long long at = reinterpret_cast<std::uintptr_t>(m.bytes);
        const unsigned long long around[][3] = {{at - 0x200000, 0x400000, 1}};
        m.mmap(around, 1);
        const unsigned long long info = m.finish();
        CHECK(multiboot::usable_end(info, at - 0x100000) == at);
        CHECK(multiboot::usable_end(info, at + 16) == at + 16);
        CHECK(multiboot::usable_end(info, at + m.size) == at + 0x200000);
    }
    {   // no memory map, or no info at all
        Mbi m; m.module(0x200000, 0x300000);
        CHECK(multiboot::usable_end(m.finish(), HEAP_PHYS) == 0);
        CHECK(multiboot::usable_end(0, HEAP_PHYS) == 0);
    }
}

} // namespace

int main() {
    g_arena = static_cast<unsigned char*>(std::aligned_alloc(4096, CAPACITY));
    if (g_arena == nullptr) return 2;
    test_basic();
    test_invalid();
    test_alignment();
    test_growth();
    test_capacity_not_a_step_multiple();
    test_growth_alignment_gap();
    test_stress();
    test_usable_end();
    std::free(g_arena);
    std::printf("test_allocator: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
