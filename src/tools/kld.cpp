// In-kernel static linker (see kld.hpp).
//
// Minimal GNU-ld work-alike for Zanop user programs: reads ELF64 ET_REL
// objects from the root filesystem, lays them out in the src/user_link.ld
// order (.text/.rodata in one R+X segment, .data/.bss in one R+W segment)
// starting at ProcessVM::ELF_LOAD_BASE, resolves symbols, applies
// relocations, and writes an ET_EXEC image that ProcessVM::load_elf can run
// (and the shell can start with `run <output>`).
#include "kld.hpp"
#include "../types.hpp"
#include "../fs/fs.hpp"
#include "../process_vm.hpp"
#include "../memory/allocator.hpp"

namespace KTools {
namespace {

// types.hpp only defines the unsigned fixed-width aliases; add the signed
// ones used by relocation math.
typedef int                int32_t;
typedef long long          int64_t;
typedef signed char        int8_t;
typedef short              int16_t;

using ProcessVM::ELF_LOAD_BASE;

// --- ELF64 constants ---------------------------------------------------------

constexpr uint32_t ELF_MAGIC = 0x464C457F;
constexpr uint16_t EM_X86_64 = 62;
constexpr uint16_t ET_REL = 1;
constexpr uint16_t ET_EXEC = 2;
constexpr uint32_t SHT_SYMTAB = 2;
constexpr uint32_t SHT_STRTAB = 3;
constexpr uint32_t SHT_RELA = 4;
constexpr uint32_t SHT_NOBITS = 8;
constexpr uint16_t SHN_UNDEF = 0;
constexpr uint16_t SHN_ABS = 0xFFF1;
constexpr uint16_t SHN_COMMON = 0xFFF2;
constexpr uint32_t R_X86_64_64 = 1;
constexpr uint32_t R_X86_64_PC32 = 2;
constexpr uint32_t R_X86_64_PLT32 = 4;
constexpr uint32_t R_X86_64_32 = 10;
constexpr uint32_t R_X86_64_32S = 11;
constexpr uint64_t SHF_WRITE = 1;
constexpr uint64_t SHF_ALLOC = 2;
constexpr uint64_t SHF_EXECINSTR = 4;

struct __attribute__((packed)) Ehdr {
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

struct __attribute__((packed)) Shdr {
    uint32_t sh_name;
    uint32_t sh_type;
    uint64_t sh_flags;
    uint64_t sh_addr;
    uint64_t sh_offset;
    uint64_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint64_t sh_addralign;
    uint64_t sh_entsize;
};

struct __attribute__((packed)) Sym {
    uint32_t st_name;
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
    uint64_t st_value;
    uint64_t st_size;
};

struct __attribute__((packed)) Rela {
    uint64_t r_offset;
    uint64_t r_info;
    int64_t  r_addend;
};

struct __attribute__((packed)) Phdr {
    uint32_t p_type; uint32_t p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
};

constexpr size_t MAX_INPUTS = 16;
constexpr size_t MAX_SYMBOLS = 512;
constexpr size_t SECTIONS_PER_INPUT = 64;

size_t len(const char* s) { size_t n = 0; while (s[n]) ++n; return n; }
void copy_str(char* dst, const char* src, size_t cap) {
    size_t i = 0;
    while (i + 1 < cap && src[i]) { dst[i] = src[i]; ++i; }
    dst[i] = 0;
}
bool str_eq(const char* a, const char* b) {
    size_t i = 0;
    while (a[i] && a[i] == b[i]) ++i;
    return a[i] == b[i];
}

// --- input objects ------------------------------------------------------------

struct InputObject {
    uint8_t*    data;
    size_t      size;
    Ehdr*       eh;
    Shdr*       sections;
    const char* shstrtab;
    const char* strtab;
    Sym*        symbols;
    uint32_t    symcount;
};

// Output sections, in user_link.ld order.
enum OutSection { SEC_TEXT, SEC_RODATA, SEC_DATA, SEC_BSS, SEC_COUNT };
struct SectionInfo {
    uint64_t base;      // final vaddr (assigned after sizing)
    size_t   size;      // bytes
};
SectionInfo out_sec[SEC_COUNT];

// Where each input section lands.
struct Placed {
    int      section;   // OutSection or -1
    uint64_t offset;    // within the output section
};
Placed placements[MAX_INPUTS][SECTIONS_PER_INPUT];

InputObject inputs[MAX_INPUTS];
size_t input_count = 0;

struct OutSymbol {
    const char* name;
    uint64_t    value;
    bool        defined;
    bool        common;       // still needs space in .bss
    uint64_t    common_size;
};
OutSymbol symbols[MAX_SYMBOLS];
size_t symbol_count = 0;

uint8_t* image = nullptr;   // final output image, headers included
size_t   image_size = 0;
size_t   header_bytes = 0;  // ELF header + program headers
int      fail_count = 0;
PrintFn  say = nullptr;

void fail(const char* msg) {
    if (say) { say(msg); say("\n"); }
    ++fail_count;
}

void note(const char* msg) {
    if (say) { say(msg); say("\n"); }
}

bool load_object(const char* path, InputObject& obj) {
    obj.data = nullptr;
    obj.eh = nullptr;
    obj.sections = nullptr;
    obj.shstrtab = obj.strtab = nullptr;
    obj.symbols = nullptr;
    obj.symcount = 0;
    size_t size = 0;
    if (!FS::file_size(path, size) || size < sizeof(Ehdr)) {
        fail("ld: cannot open input object");
        return false;
    }
    obj.data = static_cast<uint8_t*>(Memory::allocate(size, 1));
    if (!obj.data) { fail("ld: out of memory"); return false; }
    size_t got = 0;
    if (!FS::read_file(path, obj.data, size, got) || got != size) {
        fail("ld: read failed");
        return false;
    }
    obj.size = size;
    obj.eh = reinterpret_cast<Ehdr*>(obj.data);
    return true;
}

bool parse_object(InputObject& obj) {
    const Ehdr* eh = obj.eh;
    if (*reinterpret_cast<const uint32_t*>(eh->e_ident) != ELF_MAGIC ||
        eh->e_ident[4] != 2 /* ELFCLASS64 */ || eh->e_machine != EM_X86_64 ||
        eh->e_type != ET_REL) {
        fail("ld: input is not an x86-64 relocatable object");
        return false;
    }
    if (!eh->e_shoff || eh->e_shnum == 0 || eh->e_shnum > SECTIONS_PER_INPUT ||
        eh->e_shoff + static_cast<size_t>(eh->e_shnum) * sizeof(Shdr) > obj.size) {
        fail("ld: section header table out of bounds");
        return false;
    }
    obj.sections = reinterpret_cast<Shdr*>(obj.data + eh->e_shoff);
    const Shdr& shstr = obj.sections[eh->e_shstrndx];
    if (shstr.sh_type != SHT_STRTAB || shstr.sh_offset + shstr.sh_size > obj.size) {
        fail("ld: section string table missing");
        return false;
    }
    obj.shstrtab = reinterpret_cast<const char*>(obj.data + shstr.sh_offset);

    for (uint16_t i = 0; i < eh->e_shnum; ++i) {
        const Shdr& s = obj.sections[i];
        if (s.sh_type != SHT_SYMTAB) continue;
        if (s.sh_offset + s.sh_size > obj.size) {
            fail("ld: symbol table out of bounds");
            return false;
        }
        obj.symbols = reinterpret_cast<Sym*>(obj.data + s.sh_offset);
        obj.symcount = static_cast<uint32_t>(s.sh_size / sizeof(Sym));
        const Shdr& strsec = obj.sections[s.sh_link];
        if (strsec.sh_type != SHT_STRTAB ||
            strsec.sh_offset + strsec.sh_size > obj.size) {
            fail("ld: symbol string table missing");
            return false;
        }
        obj.strtab = reinterpret_cast<const char*>(obj.data + strsec.sh_offset);
    }
    return true;
}

const char* sym_name(const InputObject& obj, const Sym& s) {
    if (!obj.strtab || s.st_name == 0) return "";
    return obj.strtab + s.st_name;
}

int out_section_for(const Shdr& s) {
    if (!(s.sh_flags & SHF_ALLOC)) return -1;
    if (s.sh_type == SHT_NOBITS) return SEC_BSS;
    if (s.sh_flags & SHF_EXECINSTR) return SEC_TEXT;
    if (s.sh_flags & SHF_WRITE) return SEC_DATA;
    return SEC_RODATA;
}

// Pass 1: assign sizes/offsets of every allocatable input section.
void layout_sections() {
    for (size_t i = 0; i < input_count; ++i) {
        const Ehdr* eh = inputs[i].eh;
        for (uint16_t s = 0; s < eh->e_shnum; ++s) {
            const Shdr& sec = inputs[i].sections[s];
            Placed& p = placements[i][s];
            p.section = out_section_for(sec);
            if (p.section < 0) continue;
            const uint64_t align = sec.sh_addralign ? sec.sh_addralign : 1;
            out_sec[p.section].size =
                static_cast<size_t>((out_sec[p.section].size + align - 1) & ~(align - 1));
            p.offset = out_sec[p.section].size;
            out_sec[p.section].size += static_cast<size_t>(sec.sh_size);
        }
    }
}

// Fixes final base addresses, page-aligned like user_link.ld: one R+X
// segment for text+rodata, one R+W segment for data (bss follows it).
void assign_bases() {
    constexpr uint64_t PAGE = 0x1000;
    uint64_t base = ELF_LOAD_BASE;
    out_sec[SEC_TEXT].base = base;
    out_sec[SEC_RODATA].base = base + out_sec[SEC_TEXT].size;
    uint64_t text_end = out_sec[SEC_RODATA].base + out_sec[SEC_RODATA].size;
    base = (text_end + PAGE - 1) & ~(PAGE - 1);
    out_sec[SEC_DATA].base = base;
    // .bss shares the data segment; its space lives behind .data (memsz >
    // filesz, zero-filled by the loader's fresh pages).
}

// Pass 2: copy section content into the final image.
bool copy_sections() {
    for (size_t i = 0; i < input_count; ++i) {
        const InputObject& obj = inputs[i];
        for (uint16_t s = 0; s < obj.eh->e_shnum; ++s) {
            const Shdr& sec = obj.sections[s];
            const Placed& p = placements[i][s];
            if (p.section < 0 || p.section == SEC_BSS || !sec.sh_size) continue;
            const uint64_t vaddr = out_sec[p.section].base + p.offset;
            const size_t at = static_cast<size_t>(vaddr - ELF_LOAD_BASE) + header_bytes;
            for (size_t b = 0; b < sec.sh_size; ++b) {
                if (at + b >= image_size) { fail("ld: image overflow"); return false; }
                image[at + b] = obj.data[sec.sh_offset + b];
            }
        }
    }
    return true;
}

// --- symbol resolution ----------------------------------------------------------

int intern_symbol(const char* name) {
    for (size_t i = 0; i < symbol_count; ++i)
        if (str_eq(symbols[i].name, name)) return static_cast<int>(i);
    if (symbol_count >= MAX_SYMBOLS) return -1;
    OutSymbol& s = symbols[symbol_count];
    s.name = name;
    s.value = 0;
    s.defined = false;
    s.common = false;
    s.common_size = 0;
    return static_cast<int>(symbol_count++);
}

bool resolve_symbols() {
    for (size_t i = 0; i < input_count; ++i) {
        const InputObject& obj = inputs[i];
        if (!obj.symbols) continue;
        for (uint32_t k = 0; k < obj.symcount; ++k) {
            const Sym& sym = obj.symbols[k];
            if ((sym.st_info >> 4) == 0 /* LOCAL */ || !sym.st_name) continue;
            if (sym.st_shndx == SHN_UNDEF) continue;
            const int idx = intern_symbol(sym_name(obj, sym));
            if (idx < 0) { fail("ld: too many symbols"); return false; }
            OutSymbol& out = symbols[idx];

            if (sym.st_shndx == SHN_COMMON) {
                out.common = true;
                out.defined = true;
                if (sym.st_size > out.common_size) out.common_size = sym.st_size;
                continue;
            }
            if (out.defined && !out.common) continue;   // first definition wins

            uint64_t value;
            if (sym.st_shndx == SHN_ABS) {
                value = sym.st_value;
            } else {
                if (sym.st_shndx >= obj.eh->e_shnum) continue;
                const Placed& p = placements[i][sym.st_shndx];
                if (p.section < 0) continue;
                value = out_sec[p.section].base + p.offset + sym.st_value;
            }
            out.value = value;
            out.defined = true;
            out.common = false;
        }
    }

    // Common symbols take space at the end of the data segment (bss-style).
    for (size_t i = 0; i < symbol_count; ++i) {
        if (!symbols[i].common) continue;
        symbols[i].value = out_sec[SEC_DATA].base + out_sec[SEC_DATA].size;
        out_sec[SEC_DATA].size += static_cast<size_t>(symbols[i].common_size);
        symbols[i].common = false;
    }
    return true;
}

// Finds a resolved global symbol; false when undefined.
bool lookup_symbol(const char* name, uint64_t& value) {
    for (size_t i = 0; i < symbol_count; ++i) {
        if (str_eq(symbols[i].name, name)) {
            if (!symbols[i].defined) return false;
            value = symbols[i].value;
            return true;
        }
    }
    return false;
}

bool apply_relocations() {
    for (size_t i = 0; i < input_count; ++i) {
        const InputObject& obj = inputs[i];
        if (!obj.symbols) continue;
        for (uint16_t s = 0; s < obj.eh->e_shnum; ++s) {
            const Shdr& sec = obj.sections[s];
            if (sec.sh_type != SHT_RELA) continue;
            if (sec.sh_offset + sec.sh_size > obj.size) {
                fail("ld: relocation table out of bounds");
                return false;
            }
            if (sec.sh_info >= obj.eh->e_shnum) { fail("ld: bad relocation target"); return false; }
            const Placed& placed = placements[i][sec.sh_info];
            if (placed.section < 0) continue;

            const size_t n = static_cast<size_t>(sec.sh_size / sizeof(Rela));
            for (size_t r = 0; r < n; ++r) {
                const Rela& rel = *reinterpret_cast<const Rela*>(
                    obj.data + sec.sh_offset + r * sizeof(Rela));
                const uint32_t type = static_cast<uint32_t>(rel.r_info & 0xFFFFFFFFu);
                const uint32_t symidx = static_cast<uint32_t>(rel.r_info >> 32);
                if (symidx >= obj.symcount) { fail("ld: bad relocation symbol"); return false; }
                const Sym& sym = obj.symbols[symidx];

                int64_t sval;
                if (sym.st_shndx == SHN_UNDEF) {
                    if (!lookup_symbol(sym_name(obj, sym), reinterpret_cast<uint64_t&>(sval))) {
                        fail("ld: undefined symbol");
                        if (say) { say("       "); say(sym_name(obj, sym)); say("\n"); }
                        return false;
                    }
                } else if (sym.st_shndx == SHN_ABS) {
                    sval = static_cast<int64_t>(sym.st_value);
                } else {
                    if (sym.st_shndx >= obj.eh->e_shnum) { fail("ld: bad symbol section"); return false; }
                    const Placed& sp = placements[i][sym.st_shndx];
                    if (sp.section < 0) { fail("ld: relocation in discarded section"); return false; }
                    sval = static_cast<int64_t>(out_sec[sp.section].base + sp.offset + sym.st_value);
                }

                const uint64_t place = out_sec[placed.section].base + placed.offset + rel.r_offset;
                uint8_t* at = image + static_cast<size_t>(place - ELF_LOAD_BASE) + header_bytes;
                switch (type) {
                case R_X86_64_64: {
                    const uint64_t v = static_cast<uint64_t>(sval + rel.r_addend);
                    for (int b = 0; b < 8; ++b) at[b] = static_cast<uint8_t>(v >> (8 * b));
                    break;
                }
                case R_X86_64_PC32:
                case R_X86_64_PLT32: {
                    const int64_t v = sval + rel.r_addend - static_cast<int64_t>(place);
                    const int32_t v32 = static_cast<int32_t>(v);
                    for (int b = 0; b < 4; ++b) at[b] = static_cast<uint8_t>(v32 >> (8 * b));
                    break;
                }
                case R_X86_64_32:
                case R_X86_64_32S: {
                    const uint32_t v = static_cast<uint32_t>(sval + rel.r_addend);
                    for (int b = 0; b < 4; ++b) at[b] = static_cast<uint8_t>(v >> (8 * b));
                    break;
                }
                default:
                    fail("ld: unsupported relocation type");
                    return false;
                }
            }
        }
    }
    return true;
}

// --- output image ----------------------------------------------------------------

bool build_image(const char* path) {
    const uint64_t text_base = ELF_LOAD_BASE;
    const uint64_t data_base = out_sec[SEC_DATA].base;
    const size_t text_filesz = static_cast<size_t>(data_base - text_base);
    const size_t data_filesz = out_sec[SEC_DATA].size;

    header_bytes = sizeof(Ehdr) + 2 * sizeof(Phdr);
    image_size = header_bytes + text_filesz + data_filesz;
    image = static_cast<uint8_t*>(Memory::allocate(image_size, 1));
    if (!image) { fail("ld: out of memory"); return false; }
    for (size_t i = 0; i < image_size; ++i) image[i] = 0;

    uint64_t entry = 0;
    for (size_t i = 0; i < symbol_count; ++i)
        if (str_eq(symbols[i].name, "_start")) entry = symbols[i].value;
    if (!entry) { fail("ld: _start is undefined (entry symbol missing)"); return false; }

    Ehdr eh;
    for (int i = 0; i < 16; ++i) eh.e_ident[i] = 0;
    eh.e_ident[0] = 0x7F; eh.e_ident[1] = 'E'; eh.e_ident[2] = 'L'; eh.e_ident[3] = 'F';
    eh.e_ident[4] = 2;    // ELFCLASS64
    eh.e_ident[5] = 1;    // ELFDATA2LSB
    eh.e_ident[6] = 1;    // EV_CURRENT
    eh.e_type = ET_EXEC;
    eh.e_machine = EM_X86_64;
    eh.e_version = 1;
    eh.e_entry = entry;
    eh.e_phoff = sizeof(Ehdr);
    eh.e_shoff = 0;
    eh.e_flags = 0;
    eh.e_ehsize = sizeof(Ehdr);
    eh.e_phentsize = sizeof(Phdr);
    eh.e_phnum = 2;
    eh.e_shentsize = 0;
    eh.e_shnum = 0;
    eh.e_shstrndx = 0;

    Phdr ph[2];
    ph[0].p_type = 1; ph[0].p_flags = 5;                  // R + X
    ph[0].p_offset = header_bytes;
    ph[0].p_vaddr = text_base; ph[0].p_paddr = text_base;
    ph[0].p_filesz = text_filesz; ph[0].p_memsz = text_filesz;
    ph[0].p_align = 0x1000;
    ph[1].p_type = 1; ph[1].p_flags = 6;                  // R + W
    ph[1].p_offset = header_bytes + text_filesz;
    ph[1].p_vaddr = data_base; ph[1].p_paddr = data_base;
    ph[1].p_filesz = data_filesz;
    ph[1].p_memsz = data_filesz;   // .bss already counted into SEC_DATA size
    ph[1].p_align = 0x1000;

    for (size_t i = 0; i < sizeof(Ehdr); ++i) image[i] = reinterpret_cast<const uint8_t*>(&eh)[i];
    for (int p = 0; p < 2; ++p)
        for (size_t b = 0; b < sizeof(Phdr); ++b)
            image[sizeof(Ehdr) + p * sizeof(Phdr) + b] = reinterpret_cast<const uint8_t*>(&ph[p])[b];

    if (!copy_sections()) return false;
    if (!apply_relocations()) return false;

    // The kernel's exec path replaces whole files via FS::write_file.
    if (!FS::write_file(path, image, image_size)) {
        fail("ld: write failed");
        return false;
    }
    if (say) {
        say("ld: linked ");
        say(path);
        say(" (entry 0x");
        char digits[17];
        int n = 0;
        uint64_t v = entry;
        do { digits[n++] = "0123456789abcdef"[v % 16]; v /= 16; } while (v);
        for (int i = n - 1; i >= 0; --i) { char s[2] = {digits[i], 0}; say(s); }
        say(")\n");
    }
    return true;
}

void free_inputs() {
    for (size_t i = 0; i < input_count; ++i) {
        if (inputs[i].data) Memory::deallocate(inputs[i].data);
        inputs[i].data = nullptr;
    }
    input_count = 0;
    if (image) { Memory::deallocate(image); image = nullptr; }
    image_size = 0;
}

} // namespace

int ld_main(int argc, const char* const* argv, PrintFn out_fn) {
    say = out_fn;
    fail_count = 0;
    input_count = 0;
    symbol_count = 0;
    image = nullptr;
    image_size = 0;
    header_bytes = 0;
    for (int s = 0; s < SEC_COUNT; ++s) { out_sec[s].base = 0; out_sec[s].size = 0; }

    const char* output_path = "a.out";
    const char* paths[MAX_INPUTS];

    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (str_eq(a, "-o")) {
            if (++i >= argc) { fail("ld: -o needs an argument"); free_inputs(); return 1; }
            output_path = argv[i];
        } else if (str_eq(a, "-e") || str_eq(a, "--entry")) {
            ++i;    // entry symbol: accepted, _start is always used
        } else if (a[0] == '-') {
            continue;   // tolerated no-ops: -static, -nostdlib, ...
        } else {
            if (input_count >= MAX_INPUTS) { fail("ld: too many input objects"); break; }
            paths[input_count++] = a;
        }
    }
    if (!input_count) {
        fail("usage: ld -o <output> <input.o> ...");
        return 1;
    }

    for (size_t i = 0; i < input_count; ++i) {
        if (!load_object(paths[i], inputs[i]) || !parse_object(inputs[i])) {
            free_inputs();
            return 1;
        }
    }

    layout_sections();
    assign_bases();
    if (!resolve_symbols() || fail_count) { free_inputs(); return 1; }

    const bool ok = build_image(output_path);
    free_inputs();
    return ok ? 0 : 1;
}

} // namespace KTools
