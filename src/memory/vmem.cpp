#include "vmem.hpp"

namespace Memory {
namespace VMem {

namespace {

// Physical page allocator: the boot page tables map the 4 GiB identity, so a
// fresh page table page just needs to be zeroed memory that is mapped
// 1:1. The kernel heap at 0x444400000 (identity-mapped 2 MiB blocks, see
// paging.cpp init) provides them: taking an aligned 4 KiB block out of the
// heap's tail is the cheapest sound approach, and Memory::allocate gives
// small aligned blocks from a shared heap, so a dedicated bump area is
// kept here instead.
//
// Page-table page pool: 128 KiB of 4 KiB pages, statically reserved from the
// heap region so table lifetime is independent of the allocator.
constexpr size_t TABLE_POOL_BYTES = 128 * 1024;
constexpr size_t TABLE_POOL_COUNT = TABLE_POOL_BYTES / PAGE_SIZE;

alignas(4096) uint8_t table_pool[TABLE_POOL_BYTES];
bool table_pool_used[TABLE_POOL_COUNT];
size_t table_pool_hint = 0;

// The kernel heap base; identity-mapped, so its virtual == physical.
constexpr uintptr_t HEAP_BASE = 0x444400000ull;

// Address translation between kernel image VAs and physical addresses. The
// boot tables map the low 4 GiB 1:1 and the kernel image in the higher half
// (KERNEL_VMA = 0xFFFFFFFF80000000), so a .bss address X has physical address
// X - HIGHER_HALF_BASE; both spellings are valid kernel dereferences.
inline uintptr_t va2phys(void* kernel_va) {
    const uintptr_t va = reinterpret_cast<uintptr_t>(kernel_va);
    if (va >= HIGHER_HALF_BASE) return va - HIGHER_HALF_BASE;
    return va;                       // already identity-mapped (== physical)
}

inline uint64_t* phys_ptr(uintptr_t physical) {
    return reinterpret_cast<uint64_t*>(physical + HIGHER_HALF_BASE);
}

// The pool lives in .bss in the kernel image, which is mapped both 1:1 and
// in the higher half, so its physical address is its virtual address.
uintptr_t pool_physical(size_t index) {
    return va2phys(&table_pool[index * PAGE_SIZE]);
}

int pool_index_of(uintptr_t physical) {
    const uintptr_t base = va2phys(table_pool);
    if (physical < base) return -1;
    const uintptr_t offset = physical - base;
    if (offset >= TABLE_POOL_BYTES) return -1;
    return static_cast<int>(offset / PAGE_SIZE);
}

// User data pages come from the same pool (bounded, simple, no leakage into
// the kernel allocator's free list).
struct UserPage {
    uint8_t data[PAGE_SIZE];
};

alignas(4096) uint8_t user_page_pool[USER_MAX_PAGES * PAGE_SIZE];
constexpr size_t USER_POOL_PAGES = sizeof(user_page_pool) / PAGE_SIZE;
bool user_pool_used[USER_POOL_PAGES];
size_t user_pool_hint = 0;

int alloc_user_page() {
    for (size_t tries = 0; tries < USER_POOL_PAGES; ++tries) {
        const size_t index = user_pool_hint;
        user_pool_hint = (user_pool_hint + 1) % USER_POOL_PAGES;
        if (!user_pool_used[index]) {
            user_pool_used[index] = true;
            for (size_t i = 0; i < PAGE_SIZE; ++i) user_page_pool[index * PAGE_SIZE + i] = 0;
            return static_cast<int>(index);
        }
    }
    return -1;
}

void free_user_page(int index) {
    if (index < 0 || index >= static_cast<int>(USER_POOL_PAGES)) return;
    user_pool_used[index] = false;
}

int alloc_table_page() {
    for (size_t tries = 0; tries < TABLE_POOL_COUNT; ++tries) {
        const size_t index = table_pool_hint;
        table_pool_hint = (table_pool_hint + 1) % TABLE_POOL_COUNT;
        if (!table_pool_used[index]) {
            table_pool_used[index] = true;
            for (size_t i = 0; i < PAGE_SIZE; ++i) table_pool[index * PAGE_SIZE + i] = 0;
            return static_cast<int>(index);
        }
    }
    return -1;
}

void free_table_page(int index) {
    if (index < 0 || index >= static_cast<int>(TABLE_POOL_COUNT)) return;
    table_pool_used[index] = false;
}

// Physical address of a user-pool page.
uintptr_t user_page_physical(int index) {
    return va2phys(&user_page_pool[index * PAGE_SIZE]);
}

int user_page_index_of(uintptr_t physical) {
    const uintptr_t base = va2phys(user_page_pool);
    if (physical < base) return -1;
    const uintptr_t offset = physical - base;
    if (offset >= sizeof(user_page_pool)) return -1;
    return static_cast<int>(offset / PAGE_SIZE);
}

// --- raw page-table helpers -------------------------------------------------



// Copies one L2 entry (its L1 table) and returns the new L1 physical.
uintptr_t copy_l1_table(uintptr_t source_l1_physical, int& out_pages) {
    const int table = alloc_table_page();
    if (table < 0) return 0;
    ++out_pages;
    uint64_t* dst = phys_ptr(pool_physical(table));
    uint64_t* src = phys_ptr(source_l1_physical);
    for (size_t i = 0; i < 512; ++i) {
        const uint64_t entry = src[i];
        if (entry & FLAG_PRESENT) ++out_pages;
        dst[i] = entry;
    }
    return pool_physical(table);
}

uintptr_t copy_user_subtree(uintptr_t source_l3_physical, int& out_tables,
                            int& out_pages) {
    const int table = alloc_table_page();
    if (table < 0) return 0;
    ++out_tables;
    uint64_t* dst_l3 = phys_ptr(pool_physical(table));
    uint64_t* src_l3 = phys_ptr(source_l3_physical);
    for (size_t i = 0; i < 512; ++i) {
        const uint64_t entry = src_l3[i];
        if (!(entry & FLAG_PRESENT)) { dst_l3[i] = 0; continue; }
        if (entry & (1ull << 7)) { dst_l3[i] = entry; continue; } // huge: share
        const int l2_table = alloc_table_page();
        if (l2_table < 0) return 0;
        ++out_tables;
        uint64_t* dst_l2 = phys_ptr(pool_physical(l2_table));
        uint64_t* src_l2 = phys_ptr(static_cast<uintptr_t>(entry & ADDRESS_MASK));
        for (size_t j = 0; j < 512; ++j) {
            const uint64_t e2 = src_l2[j];
            if (!(e2 & FLAG_PRESENT)) { dst_l2[j] = 0; continue; }
            if (e2 & (1ull << 7)) { dst_l2[j] = e2; continue; }
            const uintptr_t new_l1 = copy_l1_table(
                static_cast<uintptr_t>(e2 & ADDRESS_MASK), out_pages);
            if (new_l1 == 0) return 0;
            dst_l2[j] = (e2 & ~ADDRESS_MASK) | new_l1;
        }
        dst_l3[i] = (entry & ~ADDRESS_MASK) | pool_physical(l2_table);
    }
    return pool_physical(table);
}

} // anonymous namespace

// --- address spaces ---------------------------------------------------------

namespace {
uintptr_t kernel_pml4 = 0;
bool noexec_enabled = false;
}

void enable_noexec() {
    constexpr uint32_t MSR_EFER = 0xC0000080;
    constexpr uint32_t EFER_NXE = 1u << 11;
    constexpr uint32_t CPUID_NX = 1u << 20;
    uint32_t eax = 0x80000000u, ebx, ecx = 0, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
    if (eax < 0x80000001u) return;
    eax = 0x80000001u;
    ecx = 0;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
    if (!(edx & CPUID_NX)) return;
    uint32_t low, high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(MSR_EFER));
    __asm__ volatile("wrmsr" : : "c"(MSR_EFER), "a"(low | EFER_NXE), "d"(high));
    noexec_enabled = true;
}

void set_kernel_address_space(uintptr_t pml4_physical) { kernel_pml4 = pml4_physical; }

uintptr_t kernel_address_space() { return kernel_pml4; }

uintptr_t current_address_space() {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    return static_cast<uintptr_t>(cr3 & ADDRESS_MASK);
}

uintptr_t create_address_space() {
    if (kernel_pml4 == 0) return 0;

    // The new PML4 itself comes from the table pool.
    const int pml4_page = alloc_table_page();
    if (pml4_page < 0) return 0;

    uint64_t* src = phys_ptr(kernel_pml4);
    uint64_t* dst = phys_ptr(pool_physical(pml4_page));

    int tables = 0;
    int pages = 0;

    // Copy every L4 entry that is present. The kernel's L4 has:
    //   0: identity-mapped low half (kernel image + heap, supervisor only)
    //   510: kernel heap window (0x4444..)
    //   511: higher half
    // so a straight copy carries the whole supervisor half over; user slots
    // (1..509) start empty except where the source already mapped user
    // memory (the parent's ELF, stack, ...), which a fork-like clone wants.
    for (size_t i = 0; i < 512; ++i) {
        const uint64_t entry = src[i];
        if (!(entry & FLAG_PRESENT)) { dst[i] = 0; continue; }
        if (i == IDENTITY_L4_INDEX || i == HIGHER_HALF_L4_INDEX ||
            i == 510) {
            // Kernel half: share the physical tables directly. The kernel
            // never touches its user half through these slots.
            dst[i] = entry;
            continue;
        }
        // User half: deep copy so the two spaces stay independent.
        const uintptr_t copied = copy_user_subtree(
            static_cast<uintptr_t>(entry & ADDRESS_MASK), tables, pages);
        if (copied == 0) { destroy_address_space(pool_physical(pml4_page)); return 0; }
        dst[i] = (entry & ~ADDRESS_MASK) | copied;
    }
    return pool_physical(pml4_page);
}

void destroy_address_space(uintptr_t pml4_physical) {
    if (pml4_physical == kernel_pml4 || pml4_physical == 0) return;

    // Return every page-table page and user page of the user half to the
    // pools. Kernel-half subtrees are shared and are not freed.
    uint64_t* l4 = phys_ptr(pml4_physical);
    for (size_t i = 0; i < 512; ++i) {
        const uint64_t e4 = l4[i];
        if (!(e4 & FLAG_PRESENT)) continue;
        if (i == IDENTITY_L4_INDEX || i == HIGHER_HALF_L4_INDEX || i == 510) continue;

        uint64_t* l3 = phys_ptr(static_cast<uintptr_t>(e4 & ADDRESS_MASK));
        for (size_t j = 0; j < 512; ++j) {
            const uint64_t e3 = l3[j];
            if (!(e3 & FLAG_PRESENT) || (e3 & (1ull << 7))) continue;
            uint64_t* l2 = phys_ptr(static_cast<uintptr_t>(e3 & ADDRESS_MASK));
            for (size_t k = 0; k < 512; ++k) {
                const uint64_t e2 = l2[k];
                if (!(e2 & FLAG_PRESENT) || (e2 & (1ull << 7))) continue;
                uint64_t* l1 = phys_ptr(static_cast<uintptr_t>(e2 & ADDRESS_MASK));
                for (size_t m = 0; m < 512; ++m) {
                    const uint64_t leaf = l1[m];
                    if (!(leaf & FLAG_PRESENT)) continue;
                    const int up = user_page_index_of(
                        static_cast<uintptr_t>(leaf & ADDRESS_MASK));
                    if (up >= 0) free_user_page(up);
                    const int tp = pool_index_of(
                        static_cast<uintptr_t>(leaf & ADDRESS_MASK));
                    if (tp >= 0) free_table_page(tp);
                }
                const int t = pool_index_of(static_cast<uintptr_t>(e2 & ADDRESS_MASK));
                if (t >= 0) free_table_page(t);
            }
            const int t = pool_index_of(static_cast<uintptr_t>(e3 & ADDRESS_MASK));
            if (t >= 0) free_table_page(t);
        }
        const int t = pool_index_of(static_cast<uintptr_t>(e4 & ADDRESS_MASK));
        if (t >= 0) free_table_page(t);
    }

    // Zero the PML4 and release it. Its pool page is found by address.
    const int root = pool_index_of(pml4_physical);
    if (root >= 0) free_table_page(root);
}

uintptr_t switch_address_space(uintptr_t pml4_physical) {
    const uintptr_t previous = current_address_space();
    __asm__ volatile("mov %0, %%cr3" : : "r"(pml4_physical) : "memory");
    return previous;
}

void flush_all() {
    __asm__ volatile("mov %%cr3, %%rax\n\tmov %%rax, %%cr3" : : : "rax", "memory");
}

// --- per-address-space page ops ---------------------------------------------

bool map_page_in(uintptr_t pml4_physical, uintptr_t virtual_address,
                 uintptr_t physical_address, uint64_t flags) {
    if (pml4_physical == 0) return false;
    if ((virtual_address & (PAGE_SIZE - 1)) || (physical_address & (PAGE_SIZE - 1))) {
        return false;
    }

    const size_t i4 = (virtual_address >> 39) & 0x1FF;
    const size_t i3 = (virtual_address >> 30) & 0x1FF;
    const size_t i2 = (virtual_address >> 21) & 0x1FF;
    const size_t i1 = (virtual_address >> 12) & 0x1FF;

    uint64_t* l4 = phys_ptr(pml4_physical);
    if (!(l4[i4] & FLAG_PRESENT)) {
        const int t = alloc_table_page();
        if (t < 0) return false;
        l4[i4] = pool_physical(t) | FLAG_PRESENT | FLAG_WRITE | FLAG_USER;
    }
    if (l4[i4] & (1ull << 7)) return false;

    uint64_t* l3 = phys_ptr(static_cast<uintptr_t>(l4[i4] & ADDRESS_MASK));
    if (!(l3[i3] & FLAG_PRESENT)) {
        const int t = alloc_table_page();
        if (t < 0) return false;
        l3[i3] = pool_physical(t) | FLAG_PRESENT | FLAG_WRITE | FLAG_USER;
    }
    if (l3[i3] & (1ull << 7)) return false;

    uint64_t* l2 = phys_ptr(static_cast<uintptr_t>(l3[i3] & ADDRESS_MASK));
    if (!(l2[i2] & FLAG_PRESENT)) {
        const int t = alloc_table_page();
        if (t < 0) return false;
        l2[i2] = pool_physical(t) | FLAG_PRESENT | FLAG_WRITE | FLAG_USER;
    }
    if (l2[i2] & (1ull << 7)) return false;

    uint64_t* l1 = phys_ptr(static_cast<uintptr_t>(l2[i2] & ADDRESS_MASK));
    if (l1[i1] & FLAG_PRESENT) return false; // already mapped
    if (!noexec_enabled) flags &= ~FLAG_NOEXEC;
    l1[i1] = (physical_address & ADDRESS_MASK) | FLAG_PRESENT |
             (flags & (FLAG_WRITE | FLAG_USER | FLAG_NOEXEC));
    __asm__ volatile("invlpg (%0)" : : "r"(virtual_address) : "memory");
    return true;
}

bool unmap_page_in(uintptr_t pml4_physical, uintptr_t virtual_address) {
    if (pml4_physical == 0) return false;
    const size_t i4 = (virtual_address >> 39) & 0x1FF;
    const size_t i3 = (virtual_address >> 30) & 0x1FF;
    const size_t i2 = (virtual_address >> 21) & 0x1FF;
    const size_t i1 = (virtual_address >> 12) & 0x1FF;

    uint64_t* l4 = phys_ptr(pml4_physical);
    if (!(l4[i4] & FLAG_PRESENT)) return false;
    uint64_t* l3 = phys_ptr(static_cast<uintptr_t>(l4[i4] & ADDRESS_MASK));
    if (!(l3[i3] & FLAG_PRESENT)) return false;
    uint64_t* l2 = phys_ptr(static_cast<uintptr_t>(l3[i3] & ADDRESS_MASK));
    if (!(l2[i2] & FLAG_PRESENT)) return false;
    uint64_t* l1 = phys_ptr(static_cast<uintptr_t>(l2[i2] & ADDRESS_MASK));
    if (!(l1[i1] & FLAG_PRESENT)) return false;
    l1[i1] = 0;
    __asm__ volatile("invlpg (%0)" : : "r"(virtual_address) : "memory");
    return true;
}

bool free_page_in(uintptr_t pml4_physical, uintptr_t virtual_address) {
    if ((virtual_address & (PAGE_SIZE - 1)) != 0) return false;
    const uintptr_t physical = translate_in(pml4_physical, virtual_address);
    if (physical == 0) return false;
    const int index = user_page_index_of(physical);
    if (index < 0 || !unmap_page_in(pml4_physical, virtual_address)) return false;
    free_user_page(index);
    return true;
}

uintptr_t translate_in(uintptr_t pml4, uintptr_t virtual_address) {
    if (pml4 == 0) return 0;
    const size_t i4 = (virtual_address >> 39) & 0x1FF;
    const size_t i3 = (virtual_address >> 30) & 0x1FF;
    const size_t i2 = (virtual_address >> 21) & 0x1FF;
    const size_t i1 = (virtual_address >> 12) & 0x1FF;

    uint64_t* l4 = phys_ptr(pml4);
    if (!(l4[i4] & FLAG_PRESENT)) return 0;
    uint64_t* l3 = phys_ptr(static_cast<uintptr_t>(l4[i4] & ADDRESS_MASK));
    if (!(l3[i3] & FLAG_PRESENT)) return 0;
    uint64_t* l2 = phys_ptr(static_cast<uintptr_t>(l3[i3] & ADDRESS_MASK));
    if (!(l2[i2] & FLAG_PRESENT)) return 0;
    uint64_t* l1 = phys_ptr(static_cast<uintptr_t>(l2[i2] & ADDRESS_MASK));
    if (!(l1[i1] & FLAG_PRESENT)) return 0;
    return static_cast<uintptr_t>((l1[i1] & ADDRESS_MASK) | (virtual_address & 0xFFF));
}

bool alloc_pages_in(uintptr_t pml4_physical, uintptr_t virtual_address,
                    size_t pages, uint64_t flags) {
    for (size_t i = 0; i < pages; ++i) {
        const int index = alloc_user_page();
        if (index < 0) {
            // Roll back what was mapped so far.
            for (size_t j = 0; j < i; ++j) {
                const uintptr_t phys = translate_in(pml4_physical, virtual_address + j * PAGE_SIZE);
                const int back = user_page_index_of(phys);
                if (back >= 0) { free_user_page(back); unmap_page_in(pml4_physical, virtual_address + j * PAGE_SIZE); }
            }
            return false;
        }
        if (!map_page_in(pml4_physical, virtual_address + i * PAGE_SIZE,
                         user_page_physical(index), flags)) {
            free_user_page(index);
            for (size_t j = 0; j < i; ++j)
                free_page_in(pml4_physical, virtual_address + j * PAGE_SIZE);
            return false;
        }
    }
    return true;
}

bool alloc_page_in(uintptr_t pml4_physical, uintptr_t virtual_address,
                   uint64_t flags) {
    return alloc_pages_in(pml4_physical, virtual_address, 1, flags);
}

AddressSpaceStats stats_for(uintptr_t pml4_physical) {
    AddressSpaceStats out{0, 0};
    if (pml4_physical == 0) return out;
    uint64_t* l4 = phys_ptr(pml4_physical);
    for (size_t i = 0; i < 512; ++i) {
        const uint64_t e4 = l4[i];
        if (!(e4 & FLAG_PRESENT)) continue;
        if (i == IDENTITY_L4_INDEX || i == HIGHER_HALF_L4_INDEX || i == 510) continue;
        uint64_t* l3 = phys_ptr(static_cast<uintptr_t>(e4 & ADDRESS_MASK));
        for (size_t j = 0; j < 512; ++j) {
            const uint64_t e3 = l3[j];
            if (!(e3 & FLAG_PRESENT) || (e3 & (1ull << 7))) continue;
            uint64_t* l2 = phys_ptr(static_cast<uintptr_t>(e3 & ADDRESS_MASK));
            for (size_t k = 0; k < 512; ++k) {
                const uint64_t e2 = l2[k];
                if (!(e2 & FLAG_PRESENT) || (e2 & (1ull << 7))) continue;
                uint64_t* l1 = phys_ptr(static_cast<uintptr_t>(e2 & ADDRESS_MASK));
                for (size_t m = 0; m < 512; ++m) {
                    if (l1[m] & FLAG_PRESENT) ++out.pages_mapped;
                }
            }
        }
    }
    return out;
}

} // namespace VMem
} // namespace Memory
