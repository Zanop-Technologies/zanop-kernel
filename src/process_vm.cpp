#include "process_vm.hpp"
#include "process.hpp"
#include "memory/vmem.hpp"
#include "drivers/serial.hpp"
#include "auth/auth_entropy.hpp"

namespace ProcessVM {

using Memory::VMem::PAGE_SIZE;
using Memory::VMem::FLAG_WRITE;
using Memory::VMem::FLAG_USER;

namespace {

// --- ELF64 constants --------------------------------------------------------

constexpr uint32_t ELF_MAGIC = 0x464C457F;   // \x7fELF little-endian read

struct __attribute__((packed)) Elf64Ehdr {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
};
static_assert(sizeof(Elf64Ehdr) == 64, "ELF64 header must be 64 bytes");

struct __attribute__((packed)) Elf64Phdr {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
};
static_assert(sizeof(Elf64Phdr) == 56, "ELF64 program header must be 56 bytes");

constexpr uint32_t PT_LOAD = 1;
constexpr uint32_t PT_DYNAMIC = 2;
constexpr uint32_t PT_INTERP = 3;
constexpr uint32_t PT_PHDR = 6;
constexpr uint32_t PF_X = 1;
constexpr uint32_t PF_W = 2;
constexpr uint32_t PF_R = 4;

// e_ident layout.
constexpr int EI_CLASS = 4;
constexpr int EI_DATA = 5;
constexpr uint8_t ELFCLASS64 = 2;
constexpr uint8_t ELFDATA2LSB = 1;
constexpr uint16_t EM_X86_64 = 62;
constexpr uint16_t ET_EXEC = 2;
constexpr uint16_t ET_DYN = 3;

bool bounds_ok(size_t offset, size_t count, size_t total) {
    return offset <= total && count <= total - offset;
}

// Maps `count` bytes starting at `va` (page-aligned down), copying from the
// image where the segment has file content and zeroing the rest.
bool map_segment(uintptr_t pml4, uint64_t va, uint64_t memsz,
                 const uint8_t* file_data, uint64_t filesz, uint64_t flags) {
    const uintptr_t start = static_cast<uintptr_t>(va & ~0xFFFull);
    const size_t pages = static_cast<size_t>((memsz + PAGE_SIZE - 1) / PAGE_SIZE);
    const uint64_t page_flags = FLAG_USER | flags;

    for (size_t i = 0; i < pages; ++i) {
        const uintptr_t page_va = start + i * PAGE_SIZE;
        // An already-mapped page (segments may share a page) is left alone.
        if (Memory::VMem::translate_in(pml4, page_va) != 0) continue;
        if (!Memory::VMem::alloc_page_in(pml4, page_va, page_flags)) return false;
    }

    // Copy the file content page by page through the identity map (the
    // kernel never switches CR3 for the child; user pages are reachable at
    // their physical addresses).
    const size_t copy_end = filesz < memsz ? static_cast<size_t>(filesz)
                                           : static_cast<size_t>(memsz);
    size_t done = 0;
    while (done < copy_end) {
        const uintptr_t page_va = (static_cast<uintptr_t>(va) + done) & ~0xFFFull;
        const uintptr_t phys = Memory::VMem::translate_in(pml4, page_va);
        if (phys == 0) return false;
        uint8_t* dst = reinterpret_cast<uint8_t*>(phys);
        const size_t chunk_start = static_cast<size_t>(va) + done - page_va;
        size_t n = PAGE_SIZE - chunk_start;
        if (n > copy_end - done) n = copy_end - done;
        for (size_t i = 0; i < n; ++i) dst[chunk_start + i] = file_data[done + i];
        done += n;
    }
    // memsz > filesz is .bss: the pool zeroed the pages at allocation.
    return true;
}

// Pushes one 8-byte value onto the stack (grows down), returning the new sp
// or 0 on failure.
uintptr_t stack_push64(uintptr_t pml4, uintptr_t sp, uint64_t value) {
    uintptr_t addr = sp - 8;
    // A qword must not straddle two pages: translate_in() only sees the
    // first page, so writing 8 bytes across the boundary would corrupt the
    // neighbour. Drop below the page edge instead (the loader's sp is
    // 8-aligned, so this can only trigger at a page end).
    if ((addr & ~0xFFFull) != ((addr + 7) & ~0xFFFull)) {
        addr = (addr & ~0xFFFull) - 8;
    }
    const uintptr_t phys = Memory::VMem::translate_in(pml4, addr);
    if (phys == 0) return 0;
    *reinterpret_cast<uint64_t*>(phys) = value;
    return addr;
}

// Copies a NUL-terminated string onto the stack, byte by byte, growing down.
// Returns the address of the string's first byte, or 0 on failure.
uintptr_t stack_push_string(uintptr_t pml4, uintptr_t sp, const char* s) {
    const size_t len = [](const char* str) {
        size_t n = 0;
        while (str[n]) ++n;
        return n;
    }(s);
    // Keep the whole string (plus NUL) inside one page for the same reason.
    uintptr_t addr = sp - (len + 1);
    if ((addr & ~0xFFFull) != ((addr + len) & ~0xFFFull)) {
        addr = ((addr + len) & ~0xFFFull) - (len + 1);
    }
    const uintptr_t phys = Memory::VMem::translate_in(pml4, addr);
    if (phys == 0) return 0;
    char* dst = reinterpret_cast<char*>(phys);
    for (size_t i = 0; i <= len; ++i) dst[i] = s[i];
    return addr;
}

uintptr_t stack_push_bytes(uintptr_t pml4, uintptr_t sp, const uint8_t* bytes,
                           size_t length) {
    uintptr_t addr = sp - length;
    if ((addr & ~0xFFFull) != ((addr + length - 1) & ~0xFFFull))
        addr = ((addr + length - 1) & ~0xFFFull) - length;
    const uintptr_t phys = Memory::VMem::translate_in(pml4, addr);
    if (phys == 0) return 0;
    uint8_t* dst = reinterpret_cast<uint8_t*>(phys);
    for (size_t i = 0; i < length; ++i) dst[i] = bytes[i];
    return addr;
}

bool stack_push_auxv(uintptr_t pml4, uintptr_t& sp, uint64_t type,
                     uint64_t value) {
    uintptr_t next = stack_push64(pml4, sp, value);
    if (next == 0) return false;
    next = stack_push64(pml4, next, type);
    if (next == 0) return false;
    sp = next;
    return true;
}

} // namespace

LoadResult load_elf(uintptr_t pml4, const uint8_t* image, size_t size,
                    const char* const* argv, const char* const* envp) {
    LoadResult out{};
    out.ok = false;

    if (image == nullptr || size < sizeof(Elf64Ehdr)) {
       
        return out;
    }

    const Elf64Ehdr* ehdr = reinterpret_cast<const Elf64Ehdr*>(image);
    if (__builtin_bswap32(*reinterpret_cast<const uint32_t*>(ehdr->e_ident)) != ELF_MAGIC &&
        *reinterpret_cast<const uint32_t*>(ehdr->e_ident) != ELF_MAGIC) {
        serial::write_string("pvm: not an ELF image\n");
       
        return out;
    }
    if (ehdr->e_ident[EI_CLASS] != ELFCLASS64 || ehdr->e_ident[EI_DATA] != ELFDATA2LSB ||
        ehdr->e_machine != EM_X86_64 ||
        (ehdr->e_type != ET_EXEC && ehdr->e_type != ET_DYN)) {
        serial::write_string("pvm: unsupported ELF class/machine/type\n");
       
        return out;
    }
    if (!bounds_ok(ehdr->e_phoff,
                   static_cast<size_t>(ehdr->e_phnum) * ehdr->e_phentsize, size)) {
        serial::write_string("pvm: program header table out of bounds\n");
       
        return out;
    }

    uintptr_t phdr_address = 0;
    const size_t phdr_bytes = static_cast<size_t>(ehdr->e_phnum) * ehdr->e_phentsize;
    for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
        const Elf64Phdr* ph = reinterpret_cast<const Elf64Phdr*>(
            image + ehdr->e_phoff + static_cast<size_t>(i) * ehdr->e_phentsize);
        if (ph->p_type == PT_PHDR) {
            phdr_address = static_cast<uintptr_t>(ph->p_vaddr);
            break;
        }
    }
    if (phdr_address == 0) {
        for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
            const Elf64Phdr* ph = reinterpret_cast<const Elf64Phdr*>(
                image + ehdr->e_phoff + static_cast<size_t>(i) * ehdr->e_phentsize);
            if (ph->p_type == PT_LOAD && ehdr->e_phoff >= ph->p_offset &&
                ehdr->e_phoff - ph->p_offset <= ph->p_filesz &&
                phdr_bytes <= ph->p_filesz - (ehdr->e_phoff - ph->p_offset)) {
                phdr_address = static_cast<uintptr_t>(
                    ph->p_vaddr + ehdr->e_phoff - ph->p_offset);
                break;
            }
        }
    }

    // Dynamic image (Stage 1): PT_INTERP names the interpreter and PT_DYNAMIC
    // describes what the (Stage 2) linker has to map and relocate. Record
    // both so the exec path can see the image is not runnable as-is.
    for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
        const Elf64Phdr* ph = reinterpret_cast<const Elf64Phdr*>(
            image + ehdr->e_phoff + static_cast<size_t>(i) * ehdr->e_phentsize);
        if (ph->p_type == PT_DYNAMIC) {
            out.dynamic_address = static_cast<uintptr_t>(ph->p_vaddr);
        } else if (ph->p_type == PT_INTERP) {
            if (bounds_ok(static_cast<size_t>(ph->p_offset),
                          static_cast<size_t>(ph->p_filesz), size) && ph->p_filesz > 0) {
                const char* src = reinterpret_cast<const char*>(image + ph->p_offset);
                size_t n = 0;
                while (n + 1 < sizeof(out.interp) && n < ph->p_filesz && src[n]) {
                    out.interp[n] = src[n];
                    ++n;
                }
                out.interp[n] = '\0';
            }
        }
    }
    out.dynamic = out.dynamic_address != 0 && out.interp[0] != '\0';

    // Map the stack first so setup_stack() has pages to push onto.
    if (!Memory::VMem::alloc_pages_in(pml4, STACK_TOP - STACK_INIT_PAGES * PAGE_SIZE,
                                      STACK_INIT_PAGES, FLAG_USER | FLAG_WRITE)) {
        serial::write_string("pvm: stack allocation failed\n");
       
        return out;
    }

    // Pass 1: load segments.
    uintptr_t highest = ELF_LOAD_BASE;
    for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
        const Elf64Phdr* ph = reinterpret_cast<const Elf64Phdr*>(
            image + ehdr->e_phoff + static_cast<size_t>(i) * ehdr->e_phentsize);
        if (ph->p_type != PT_LOAD) continue;
        if (!bounds_ok(static_cast<size_t>(ph->p_offset),
                       static_cast<size_t>(ph->p_filesz), size)) {
            serial::write_string("pvm: segment data out of bounds\n");
           
            return out;
        }
        if (ph->p_vaddr < ELF_LOAD_BASE || ph->p_vaddr >= STACK_TOP) {
            serial::write_string("pvm: segment outside user region\n");
           
            return out;
        }
        const uint64_t flags = (ph->p_flags & PF_W) ? FLAG_WRITE : 0;
        if (!map_segment(pml4, ph->p_vaddr, ph->p_memsz,
                         image + ph->p_offset, ph->p_filesz, flags)) {
            serial::write_string("pvm: segment mapping failed\n");
           
            return out;
        }
        const uintptr_t seg_end = static_cast<uintptr_t>(ph->p_vaddr + ph->p_memsz);
        if (seg_end > highest) highest = seg_end;
    }

    out.entry = ehdr->e_entry;
    out.brk_base = (highest + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    out.ok = true;

    // Pass 2: build the initial stack: argv strings, envp strings,
    // auxv, envp pointers, argv pointers, argc. Layout follows the Linux
    // x86-64 process-start ABI.
    uintptr_t sp = STACK_TOP;

    // Strings first.
    uintptr_t argv_addrs[16] = {0};
    int argc = 0;
    for (; argv && argv[argc] && argc < 16; ++argc) {
        const uintptr_t a = stack_push_string(pml4, sp, argv[argc]);
        if (a == 0) { out.ok = false; return out; }
        argv_addrs[argc] = a;
        sp = a;
    }
    uintptr_t envp_addrs[16] = {0};
    int envc = 0;
    for (; envp && envp[envc] && envc < 16; ++envc) {
        const uintptr_t a = stack_push_string(pml4, sp, envp[envc]);
        if (a == 0) { out.ok = false; return out; }
        envp_addrs[envc] = a;
        sp = a;
    }

    // Align to 16 bytes for the pointer array.
    sp &= ~static_cast<uintptr_t>(0xF);

    uint8_t random_bytes[16];
    auth::fill_salt(random_bytes, sizeof(random_bytes));
    const uintptr_t random_address =
        stack_push_bytes(pml4, sp, random_bytes, sizeof(random_bytes));
    if (random_address == 0) { out.ok = false; return out; }
    sp = random_address;

    // Linux x86-64 auxv values consumed by musl during startup.
    if (!stack_push_auxv(pml4, sp, 0, 0) ||
        !stack_push_auxv(pml4, sp, 31, argc > 0 ? argv_addrs[0] : 0) ||
        !stack_push_auxv(pml4, sp, 25, random_address) ||
        !stack_push_auxv(pml4, sp, 23, 0) ||
        !stack_push_auxv(pml4, sp, 14, 0) ||
        !stack_push_auxv(pml4, sp, 13, 0) ||
        !stack_push_auxv(pml4, sp, 12, 0) ||
        !stack_push_auxv(pml4, sp, 11, 0) ||
        !stack_push_auxv(pml4, sp, 9, ehdr->e_entry) ||
        !stack_push_auxv(pml4, sp, 8, 0) ||
        !stack_push_auxv(pml4, sp, 7, 0) ||
        !stack_push_auxv(pml4, sp, 6, PAGE_SIZE) ||
        !stack_push_auxv(pml4, sp, 5, ehdr->e_phnum) ||
        !stack_push_auxv(pml4, sp, 4, ehdr->e_phentsize) ||
        !stack_push_auxv(pml4, sp, 3, phdr_address)) {
        out.ok = false;
        return out;
    }

    // envp array: pushed NULL-first so it lands highest, envp[0] lowest.
    for (int i = envc; i >= 0; --i) {
        const uintptr_t value = (i == envc) ? 0 : envp_addrs[i];
        sp = stack_push64(pml4, sp, value);
    }

    // argv array: pushed NULL-first, argv[0] lowest. The Linux x86-64
    // process-start ABI has [rsp]=argc and argv[0] at [rsp+8], i.e. the
    // array itself immediately above argc -- no array pointers are pushed.
    for (int i = argc; i >= 0; --i) {
        const uintptr_t value = (i == argc) ? 0 : argv_addrs[i];
        sp = stack_push64(pml4, sp, value);
    }

    // argc is the last push: rsp now points at it, argv[0] at rsp+8.
    sp = stack_push64(pml4, sp, static_cast<uint64_t>(argc));
    out.stack_top = sp;
    
   
    Process::release_scheduler();
    return out;
}

uintptr_t brk(uintptr_t pml4, uintptr_t current_brk, uintptr_t new_brk) {
    if (new_brk < ELF_LOAD_BASE || new_brk > HEAP_LIMIT) return 0;
    const uintptr_t old_page = (current_brk + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    const uintptr_t new_page = (new_brk + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    if (new_page <= old_page) return new_brk;   // shrink: pages stay mapped
    for (uintptr_t page = old_page; page < new_page; page += PAGE_SIZE) {
        if (Memory::VMem::translate_in(pml4, page) != 0) continue;
        if (!Memory::VMem::alloc_page_in(pml4, page, FLAG_USER | FLAG_WRITE)) return 0;
    }
    return new_brk;
}

uintptr_t mmap(uintptr_t pml4, uintptr_t address, size_t length, bool fixed,
               uintptr_t prot) {
    if (length == 0 || length > static_cast<size_t>(MMAP_LIMIT - MMAP_BASE))
        return 0;
    const size_t pages = (length + PAGE_SIZE - 1) / PAGE_SIZE;
    if (pages > static_cast<size_t>(-1) / PAGE_SIZE) return 0;
    const uintptr_t size = pages * PAGE_SIZE;

    auto in_range = [size](uintptr_t start) {
        return start >= MMAP_BASE && start <= MMAP_LIMIT &&
               size <= MMAP_LIMIT - start;
    };
    auto is_free = [pml4, pages](uintptr_t start) {
        for (size_t i = 0; i < pages; ++i)
            if (Memory::VMem::translate_in(pml4, start + i * PAGE_SIZE) != 0)
                return false;
        return true;
    };
    if (fixed) {
        if ((address & (PAGE_SIZE - 1)) != 0) return 0;
        if (in_range(address) && is_free(address)) {
            return Memory::VMem::alloc_pages_in(
                       pml4, address, pages, FLAG_USER | FLAG_WRITE)
                       ? address : 0;
        }
        if (prot == 0 && address >= ELF_LOAD_BASE &&
            address <= HEAP_LIMIT && size <= HEAP_LIMIT - address) {
            for (size_t i = 0; i < pages; ++i)
                if (Memory::VMem::translate_in(pml4, address + i * PAGE_SIZE) == 0)
                    return 0;
            return address;
        }
        return 0;
    }

    if ((address & (PAGE_SIZE - 1)) == 0 && in_range(address) &&
        is_free(address)) {
        return Memory::VMem::alloc_pages_in(
                   pml4, address, pages, FLAG_USER | FLAG_WRITE)
                   ? address : 0;
    }
    for (uintptr_t candidate = MMAP_BASE; in_range(candidate);
         candidate += PAGE_SIZE) {
        if (!is_free(candidate)) continue;
        return Memory::VMem::alloc_pages_in(
                   pml4, candidate, pages, FLAG_USER | FLAG_WRITE)
                   ? candidate : 0;
    }
    return 0;
}

bool munmap(uintptr_t pml4, uintptr_t address, size_t length) {
    if ((address & (PAGE_SIZE - 1)) != 0 || length == 0 ||
        length > static_cast<size_t>(MMAP_LIMIT - MMAP_BASE))
        return false;
    const size_t pages = (length + PAGE_SIZE - 1) / PAGE_SIZE;
    if (address < MMAP_BASE || address > MMAP_LIMIT ||
        pages > (MMAP_LIMIT - address) / PAGE_SIZE)
        return false;
    for (size_t i = 0; i < pages; ++i) {
        const uintptr_t page = address + i * PAGE_SIZE;
        const uintptr_t physical = Memory::VMem::translate_in(pml4, page);
        if (physical != 0 && !Memory::VMem::free_page_in(pml4, page))
            return false;
    }
    return true;
}

void destroy(uintptr_t pml4) {
    Memory::VMem::destroy_address_space(pml4);
}

uintptr_t initial_brk(uintptr_t) { return 0; }   // tracked by the process slot

} // namespace ProcessVM
