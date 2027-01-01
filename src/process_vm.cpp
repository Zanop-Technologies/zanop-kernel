#include "process_vm.hpp"
#include "memory/vmem.hpp"
#include "drivers/serial.hpp"
#include "auth/auth_entropy.hpp"
#include "auth/auth_identity.hpp"

namespace ProcessVM {

using Memory::VMem::PAGE_SIZE;
using Memory::VMem::FLAG_WRITE;
using Memory::VMem::FLAG_USER;
using Memory::VMem::FLAG_NOEXEC;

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

// e_ident layout.
constexpr int EI_CLASS = 4;
constexpr int EI_DATA = 5;
constexpr uint8_t ELFCLASS64 = 2;
constexpr uint8_t ELFDATA2LSB = 1;
constexpr uint16_t EM_X86_64 = 62;
constexpr uint16_t ET_EXEC = 2;
constexpr uint16_t ET_DYN = 3;

// Program headers accepted per image. Linkers emit about a dozen; the cap
// bounds the per-page permission scan in segment_page_flags().
constexpr uint16_t MAX_PHDRS = 64;

// Auxiliary vector entry types (Linux x86-64 numbering).
constexpr uint64_t AT_NULL = 0;
constexpr uint64_t AT_PHDR = 3;
constexpr uint64_t AT_PHENT = 4;
constexpr uint64_t AT_PHNUM = 5;
constexpr uint64_t AT_PAGESZ = 6;
constexpr uint64_t AT_BASE = 7;
constexpr uint64_t AT_FLAGS = 8;
constexpr uint64_t AT_ENTRY = 9;
constexpr uint64_t AT_UID = 11;
constexpr uint64_t AT_EUID = 12;
constexpr uint64_t AT_GID = 13;
constexpr uint64_t AT_EGID = 14;
constexpr uint64_t AT_SECURE = 23;
constexpr uint64_t AT_RANDOM = 25;
constexpr uint64_t AT_EXECFN = 31;

constexpr size_t RANDOM_BYTES = 16;
// argv/envp strings and pointers may fill at most a quarter of the stack.
constexpr size_t MAX_ARG_BYTES = STACK_INIT_PAGES * PAGE_SIZE / 4;

bool bounds_ok(uint64_t offset, uint64_t count, uint64_t total) {
    return offset <= total && count <= total - offset;
}

uintptr_t page_down(uint64_t address) {
    return static_cast<uintptr_t>(address & ~static_cast<uint64_t>(PAGE_SIZE - 1));
}

const Elf64Phdr* phdr_at(const uint8_t* image, const Elf64Ehdr* ehdr, uint16_t index) {
    return reinterpret_cast<const Elf64Phdr*>(
        image + ehdr->e_phoff + static_cast<size_t>(index) * sizeof(Elf64Phdr));
}

bool reject(const char* why) {
    serial::write_string("pvm: ");
    serial::write_string(why);
    serial::write_string("\n");
    return false;
}

// Checks everything about the headers that mapping relies on, so nothing is
// allocated for a malformed image.
bool validate_image(const uint8_t* image, size_t size) {
    if (image == nullptr || size < sizeof(Elf64Ehdr)) return reject("not an ELF image");
    const Elf64Ehdr* ehdr = reinterpret_cast<const Elf64Ehdr*>(image);
    uint32_t magic = 0;
    for (int i = 3; i >= 0; --i) magic = (magic << 8) | ehdr->e_ident[i];
    if (magic != ELF_MAGIC) return reject("not an ELF image");
    if (ehdr->e_ident[EI_CLASS] != ELFCLASS64 || ehdr->e_ident[EI_DATA] != ELFDATA2LSB ||
        ehdr->e_machine != EM_X86_64 ||
        (ehdr->e_type != ET_EXEC && ehdr->e_type != ET_DYN))
        return reject("unsupported ELF class/machine/type");
    if (ehdr->e_phentsize != sizeof(Elf64Phdr) || ehdr->e_phnum == 0 ||
        ehdr->e_phnum > MAX_PHDRS)
        return reject("unsupported program header table");
    if (!bounds_ok(ehdr->e_phoff, static_cast<uint64_t>(ehdr->e_phnum) * sizeof(Elf64Phdr),
                   size))
        return reject("program header table out of bounds");

    bool entry_ok = false;
    for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
        const Elf64Phdr* ph = phdr_at(image, ehdr, i);
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;
        if (ph->p_filesz > ph->p_memsz) return reject("segment file size exceeds memory size");
        if (!bounds_ok(ph->p_offset, ph->p_filesz, size))
            return reject("segment data out of bounds");
        // Above HEAP_LIMIT are the mmap region and the stack.
        if (ph->p_vaddr < ELF_LOAD_BASE || ph->p_vaddr >= HEAP_LIMIT ||
            ph->p_memsz > HEAP_LIMIT - ph->p_vaddr)
            return reject("segment outside the user image region (link with src/user_link.ld)");
        if ((ph->p_flags & PF_X) && ehdr->e_entry >= ph->p_vaddr &&
            ehdr->e_entry - ph->p_vaddr < ph->p_memsz)
            entry_ok = true;
    }
    if (!entry_ok) return reject("entry point is not in an executable segment");
    return true;
}

// Protection of one page: the union of what every PT_LOAD touching it asks
// for, since two segments may share a page at their common boundary.
uint64_t segment_page_flags(const uint8_t* image, const Elf64Ehdr* ehdr, uintptr_t page) {
    uint64_t flags = FLAG_USER | FLAG_NOEXEC;
    for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
        const Elf64Phdr* ph = phdr_at(image, ehdr, i);
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;
        if (page + PAGE_SIZE <= ph->p_vaddr || page >= ph->p_vaddr + ph->p_memsz) continue;
        if (ph->p_flags & PF_W) flags |= FLAG_WRITE;
        if (ph->p_flags & PF_X) flags &= ~FLAG_NOEXEC;
    }
    return flags;
}

// Copies `count` bytes to `va` in the address space `pml4`, page by page
// through the identity map: the loader never switches CR3, and it may write
// pages the program itself only gets to read.
bool copy_to_space(uintptr_t pml4, uintptr_t va, const void* source, size_t count) {
    const uint8_t* src = static_cast<const uint8_t*>(source);
    while (count > 0) {
        const uintptr_t phys = Memory::VMem::translate_in(pml4, va);
        if (phys == 0) return false;
        size_t n = PAGE_SIZE - (va & (PAGE_SIZE - 1));
        if (n > count) n = count;
        uint8_t* dst = reinterpret_cast<uint8_t*>(phys);
        for (size_t i = 0; i < n; ++i) dst[i] = src[i];
        va += n;
        src += n;
        count -= n;
    }
    return true;
}

// Maps every page a PT_LOAD segment touches and copies its file content.
// Pages come zeroed from the pool, which is what .bss (p_memsz > p_filesz)
// and the gaps around the segment need.
bool map_segment(uintptr_t pml4, const uint8_t* image, const Elf64Ehdr* ehdr,
                 const Elf64Phdr* ph) {
    const uintptr_t end = static_cast<uintptr_t>(ph->p_vaddr + ph->p_memsz);
    for (uintptr_t page = page_down(ph->p_vaddr); page < end; page += PAGE_SIZE) {
        // Already mapped by the neighbouring segment, with the union flags.
        if (Memory::VMem::translate_in(pml4, page) != 0) continue;
        if (!Memory::VMem::alloc_page_in(pml4, page, segment_page_flags(image, ehdr, page)))
            return false;
    }
    return copy_to_space(pml4, static_cast<uintptr_t>(ph->p_vaddr), image + ph->p_offset,
                         static_cast<size_t>(ph->p_filesz));
}

// Address of the program header table in memory (AT_PHDR), 0 when no segment
// carries it.
uintptr_t find_phdr_address(const uint8_t* image, const Elf64Ehdr* ehdr) {
    for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
        const Elf64Phdr* ph = phdr_at(image, ehdr, i);
        if (ph->p_type == PT_PHDR) return static_cast<uintptr_t>(ph->p_vaddr);
    }
    const uint64_t bytes = static_cast<uint64_t>(ehdr->e_phnum) * sizeof(Elf64Phdr);
    for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
        const Elf64Phdr* ph = phdr_at(image, ehdr, i);
        if (ph->p_type == PT_LOAD && ehdr->e_phoff >= ph->p_offset &&
            bounds_ok(ehdr->e_phoff - ph->p_offset, bytes, ph->p_filesz))
            return static_cast<uintptr_t>(ph->p_vaddr + ehdr->e_phoff - ph->p_offset);
    }
    return 0;
}

// Counts a NULL-terminated string vector and adds its strings (with their
// NULs) and pointers to `bytes`. Fails once the total passes MAX_ARG_BYTES.
bool measure_strings(const char* const* strings, size_t& count, size_t& bytes) {
    count = 0;
    for (; strings && strings[count]; ++count) {
        bytes += sizeof(uint64_t);
        for (const char* p = strings[count]; ; ++p) {
            if (++bytes > MAX_ARG_BYTES) return false;
            if (*p == '\0') break;
        }
    }
    return true;
}

// Writes the process entry stack upwards from its final rsp.
struct StackWriter {
    uintptr_t pml4;
    uintptr_t words;     // next pointer/auxv slot
    uintptr_t strings;   // next string byte
    bool ok;

    void word(uint64_t value) {
        ok = ok && copy_to_space(pml4, words, &value, sizeof(value));
        words += sizeof(value);
    }
    void aux(uint64_t type, uint64_t value) { word(type); word(value); }
    void string_vector(const char* const* list, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            size_t length = 1;
            while (list[i][length - 1]) ++length;
            ok = ok && copy_to_space(pml4, strings, list[i], length);
            word(strings);
            strings += length;
        }
        word(0);
    }
};

// Builds the Linux x86-64 process-entry stack (System V ABI, 3.4.1):
//
//   rsp -> argc | argv[] NULL | envp[] NULL | auxv[] AT_NULL | padding
//          | AT_RANDOM bytes | strings | zero word | STACK_TOP
//
// rsp is 16-byte aligned. Returns it, or 0 when the arguments do not fit.
uintptr_t build_stack(uintptr_t pml4, const Elf64Ehdr* ehdr, uintptr_t phdr_address,
                      const char* const* argv, const char* const* envp) {
    size_t argc = 0;
    size_t envc = 0;
    size_t bytes = 0;
    if (!measure_strings(argv, argc, bytes) || !measure_strings(envp, envc, bytes)) {
        reject("argument list too long");
        return 0;
    }
    const size_t string_bytes = bytes - (argc + envc) * sizeof(uint64_t);

    const uint64_t uid = auth::current_uid();
    const uint64_t gid = auth::current_gid();
    const uintptr_t strings = STACK_TOP - sizeof(uint64_t) - string_bytes;
    const uintptr_t random = (strings - RANDOM_BYTES) & ~static_cast<uintptr_t>(15);
    const uint64_t auxv[][2] = {
        {AT_PHDR, phdr_address},
        {AT_PHENT, sizeof(Elf64Phdr)},
        {AT_PHNUM, ehdr->e_phnum},
        {AT_PAGESZ, PAGE_SIZE},
        {AT_BASE, 0},
        {AT_FLAGS, 0},
        {AT_ENTRY, ehdr->e_entry},
        {AT_UID, uid},
        {AT_EUID, uid},
        {AT_GID, gid},
        {AT_EGID, gid},
        {AT_SECURE, 0},
        {AT_RANDOM, random},
        {AT_EXECFN, argc > 0 ? strings : 0},   // argv[0] is the first string
        {AT_NULL, 0},
    };
    const size_t words = 1 + (argc + 1) + (envc + 1) + sizeof(auxv) / sizeof(uint64_t);
    const uintptr_t sp = (random - words * sizeof(uint64_t)) & ~static_cast<uintptr_t>(15);

    uint8_t random_bytes[RANDOM_BYTES];
    auth::fill_salt(random_bytes, sizeof(random_bytes));

    StackWriter out{pml4, sp, strings,
                    copy_to_space(pml4, random, random_bytes, sizeof(random_bytes))};
    out.word(argc);
    out.string_vector(argv, argc);
    out.string_vector(envp, envc);
    for (const auto& entry : auxv) out.aux(entry[0], entry[1]);
    return out.ok ? sp : 0;
}

} // namespace

LoadResult load_elf(uintptr_t pml4, const uint8_t* image, size_t size,
                    const char* const* argv, const char* const* envp) {
    LoadResult out{};
    if (!validate_image(image, size)) return out;
    const Elf64Ehdr* ehdr = reinterpret_cast<const Elf64Ehdr*>(image);

    // Dynamic image (Stage 1): PT_INTERP names the interpreter and PT_DYNAMIC
    // describes what the (Stage 2) linker has to map and relocate. Record
    // both so the exec path can see the image is not runnable as-is.
    for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
        const Elf64Phdr* ph = phdr_at(image, ehdr, i);
        if (ph->p_type == PT_DYNAMIC) {
            out.dynamic_address = static_cast<uintptr_t>(ph->p_vaddr);
        } else if (ph->p_type == PT_INTERP && ph->p_filesz > 0 &&
                   bounds_ok(ph->p_offset, ph->p_filesz, size)) {
            const char* src = reinterpret_cast<const char*>(image + ph->p_offset);
            size_t n = 0;
            while (n + 1 < sizeof(out.interp) && n < ph->p_filesz && src[n]) {
                out.interp[n] = src[n];
                ++n;
            }
            out.interp[n] = '\0';
        }
    }
    out.dynamic = out.dynamic_address != 0 && out.interp[0] != '\0';

    if (!Memory::VMem::alloc_pages_in(pml4, STACK_TOP - STACK_INIT_PAGES * PAGE_SIZE,
                                      STACK_INIT_PAGES,
                                      FLAG_USER | FLAG_WRITE | FLAG_NOEXEC)) {
        reject("stack allocation failed");
        return out;
    }

    uintptr_t highest = ELF_LOAD_BASE;
    for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
        const Elf64Phdr* ph = phdr_at(image, ehdr, i);
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;
        if (!map_segment(pml4, image, ehdr, ph)) {
            reject("segment mapping failed");
            return out;
        }
        const uintptr_t seg_end = static_cast<uintptr_t>(ph->p_vaddr + ph->p_memsz);
        if (seg_end > highest) highest = seg_end;
    }

    out.stack_top = build_stack(pml4, ehdr, find_phdr_address(image, ehdr), argv, envp);
    if (out.stack_top == 0) return out;
    out.entry = ehdr->e_entry;
    out.brk_base = page_down(highest + PAGE_SIZE - 1);
    out.ok = true;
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
