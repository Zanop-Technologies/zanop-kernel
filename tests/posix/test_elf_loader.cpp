// SPDX-License-Identifier: AGPL-3.0-or-later
// Host unit tests for the ELF64 loader (src/process_vm.cpp): segment mapping
// and protection, .bss, the process-entry stack (argc/argv/envp/auxv) and the
// refusal of malformed images. The page tables are replaced by a map from
// virtual page to host page:  make test-elf
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

// The parts of <elf.h> used below; macOS has no such header.
struct Elf64_Ehdr {
    uint8_t e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint64_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
};
struct Elf64_Phdr {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
};
static_assert(sizeof(Elf64_Ehdr) == 64 && sizeof(Elf64_Phdr) == 56, "ELF64 layout");
enum { EI_CLASS = 4, EI_DATA = 5, ELFCLASS32 = 1, ELFCLASS64 = 2, ELFDATA2LSB = 1 };
enum { ET_REL = 1, ET_EXEC = 2, EM_X86_64 = 62, EM_AARCH64 = 183 };
enum { PT_LOAD = 1, PT_DYNAMIC = 2, PT_INTERP = 3, PF_X = 1, PF_W = 2, PF_R = 4 };
enum { AT_NULL = 0, AT_PHDR = 3, AT_PHENT = 4, AT_PHNUM = 5, AT_PAGESZ = 6, AT_ENTRY = 9,
       AT_UID = 11, AT_EUID = 12, AT_GID = 13, AT_EGID = 14, AT_SECURE = 23,
       AT_RANDOM = 25, AT_EXECFN = 31 };

// Declared here rather than through the kernel headers, whose freestanding
// types.hpp clashes with the host C library. Keep in step with
// src/process_vm.hpp and src/memory/vmem.hpp.
namespace ProcessVM {
struct LoadResult {
    bool ok;
    unsigned long long entry;
    uintptr_t brk_base;
    uintptr_t stack_top;
    bool dynamic;
    uintptr_t dynamic_address;
    char interp[64];
};
LoadResult load_elf(uintptr_t pml4, const uint8_t* image, size_t size,
                    const char* const* argv, const char* const* envp);
}

namespace {

constexpr uintptr_t PAGE = 4096;
constexpr uintptr_t BASE = 0x40000400000;      // ELF_LOAD_BASE
constexpr uintptr_t LIMIT = BASE + 0x2000000;  // HEAP_LIMIT
constexpr uintptr_t STACK_TOP = 0x40004000000;
constexpr unsigned long long WRITE = 1ull << 1, USER = 1ull << 2, NX = 1ull << 63;

struct Page { uint8_t* data; unsigned long long flags; };
std::map<uintptr_t, Page> pages;
size_t page_budget = 0;

int g_checks = 0;
int g_failures = 0;
#define CHECK(cond)                                                        \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(cond)) {                                                     \
            ++g_failures;                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
        }                                                                  \
    } while (0)

void reset(size_t budget = 4096) {
    for (auto& p : pages) std::free(p.second.data);
    pages.clear();
    page_budget = budget;
}

} // namespace

// ---- stand-ins for the kernel side ------------------------------------------
namespace Memory { namespace VMem {
uintptr_t translate_in(uintptr_t, uintptr_t va) {
    const auto it = pages.find(va & ~(PAGE - 1));
    return it == pages.end() ? 0
        : reinterpret_cast<uintptr_t>(it->second.data) + (va & (PAGE - 1));
}
bool alloc_pages_in(uintptr_t, uintptr_t va, size_t count, unsigned long long flags) {
    for (size_t i = 0; i < count; ++i, va += PAGE) {
        if (page_budget == 0 || (va & (PAGE - 1)) || pages.count(va)) return false;
        --page_budget;
        void* data = nullptr;
        if (posix_memalign(&data, PAGE, PAGE) != 0) std::abort();
        std::memset(data, 0, PAGE);
        pages[va] = {static_cast<uint8_t*>(data), flags};
    }
    return true;
}
bool alloc_page_in(uintptr_t pml4, uintptr_t va, unsigned long long flags) {
    return alloc_pages_in(pml4, va, 1, flags);
}
bool free_page_in(uintptr_t, uintptr_t) { return false; }
void destroy_address_space(uintptr_t) {}
} }
namespace serial { void write_string(const char*) {} }
namespace auth {
void fill_salt(uint8_t* out, size_t n) { std::memset(out, 0xA7, n); }
uint32_t current_uid() { return 1000; }
uint32_t current_gid() { return 100; }
}

namespace {

uint8_t byte_at(uintptr_t va) {
    const uintptr_t p = Memory::VMem::translate_in(1, va);
    return p ? *reinterpret_cast<uint8_t*>(p) : 0xEE;
}
uint64_t word_at(uintptr_t va) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | byte_at(va + static_cast<unsigned>(i));
    return v;
}
std::string string_at(uintptr_t va) {
    std::string s;
    while (s.size() < 100000 && byte_at(va)) s += static_cast<char>(byte_at(va++));
    return s;
}
unsigned long long flags_at(uintptr_t va) {
    const auto it = pages.find(va & ~(PAGE - 1));
    return it == pages.end() ? 0 : it->second.flags;
}

struct Image {
    Elf64_Ehdr eh{};
    std::vector<Elf64_Phdr> ph;
    std::vector<uint8_t> body = std::vector<uint8_t>(0x3000);

    Image() {
        std::memcpy(eh.e_ident, "\x7f" "ELF", 4);
        eh.e_ident[EI_CLASS] = ELFCLASS64;
        eh.e_ident[EI_DATA] = ELFDATA2LSB;
        eh.e_type = ET_EXEC;
        eh.e_machine = EM_X86_64;
        eh.e_phoff = sizeof(Elf64_Ehdr);
        eh.e_phentsize = sizeof(Elf64_Phdr);
        eh.e_entry = BASE + 0x200;
        for (size_t i = 0; i < body.size(); ++i) body[i] = static_cast<uint8_t>(i * 7 + 1);
        // Text carries the headers; data starts mid-page and ends in .bss.
        add(PT_LOAD, PF_R | PF_X, 0, BASE, 0x1100, 0x1100);
        add(PT_LOAD, PF_R | PF_W, 0x1F80, BASE + 0x2F80, 0x100, 0x1100);
    }
    void add(uint32_t type, uint32_t flags, uint64_t offset, uint64_t va,
             uint64_t filesz, uint64_t memsz) {
        Elf64_Phdr p{};
        p.p_type = type; p.p_flags = flags; p.p_offset = offset; p.p_vaddr = va;
        p.p_filesz = filesz; p.p_memsz = memsz; p.p_align = PAGE;
        ph.push_back(p);
        eh.e_phnum = static_cast<uint16_t>(ph.size());
    }
    std::vector<uint8_t> bytes() const {
        std::vector<uint8_t> out = body;
        std::memcpy(out.data(), &eh, sizeof(eh));
        std::memcpy(out.data() + sizeof(eh), ph.data(), ph.size() * sizeof(Elf64_Phdr));
        return out;
    }
};

ProcessVM::LoadResult load(const Image& image, const char* const* argv = nullptr,
                           const char* const* envp = nullptr, size_t budget = 4096) {
    reset(budget);
    const std::vector<uint8_t> bytes = image.bytes();
    return ProcessVM::load_elf(1, bytes.data(), bytes.size(), argv, envp);
}

void test_segments() {
    const Image image;
    const std::vector<uint8_t> file = image.bytes();
    const ProcessVM::LoadResult r = load(image);
    CHECK(r.ok);
    CHECK(r.entry == BASE + 0x200);
    CHECK(!r.dynamic);
    bool same = true;
    for (size_t i = 0; i < 0x1100; ++i) same = same && byte_at(BASE + i) == file[i];
    CHECK(same);
    same = true;
    for (size_t i = 0; i < 0x100; ++i) same = same && byte_at(BASE + 0x2F80 + i) == file[0x1F80 + i];
    CHECK(same);   // crosses a page boundary
    // 0x2F80 + 0x1100 ends in a third page that memsz / PAGE alone would miss.
    bool zero = true;
    for (uintptr_t a = BASE + 0x3080; a < BASE + 0x4080; ++a) zero = zero && byte_at(a) == 0;
    CHECK(zero);
    CHECK(r.brk_base == BASE + 0x5000);
    CHECK(flags_at(BASE) == USER);
    CHECK(flags_at(BASE + 0x1000) == USER);
    CHECK(flags_at(BASE + 0x2000) == (USER | WRITE | NX));
    CHECK(flags_at(BASE + 0x4000) == (USER | WRITE | NX));
    CHECK(flags_at(STACK_TOP - 1) == (USER | WRITE | NX));
}

void test_shared_page() {
    // Read-only text and writable data meeting inside one page, as `ld -N`
    // style layouts do: the page needs the permissions of both.
    Image image;
    image.ph.clear();
    image.add(PT_LOAD, PF_R | PF_X, 0, BASE, 0x800, 0x800);
    image.add(PT_LOAD, PF_R | PF_W, 0x800, BASE + 0x800, 0x100, 0x200);
    image.add(PT_LOAD, PF_R, 0x1000, BASE + 0x1000, 0x10, 0x10);
    image.add(PT_LOAD, 0, 0, 0, 0, 0);   // empty segments are ignored
    const std::vector<uint8_t> file = image.bytes();
    CHECK(load(image).ok);
    CHECK(flags_at(BASE) == (USER | WRITE));
    CHECK(flags_at(BASE + 0x1000) == (USER | NX));
    CHECK(byte_at(BASE + 0x7FF) == file[0x7FF]);
    CHECK(byte_at(BASE + 0x800) == file[0x800]);
    CHECK(byte_at(BASE + 0x900) == 0);
}

void check_stack(const std::vector<std::string>& args, const std::vector<std::string>& env) {
    std::vector<const char*> argv, envp;
    for (const auto& s : args) argv.push_back(s.c_str());
    for (const auto& s : env) envp.push_back(s.c_str());
    argv.push_back(nullptr);
    envp.push_back(nullptr);
    const ProcessVM::LoadResult r = load(Image(), argv.data(), envp.data());
    CHECK(r.ok);
    if (!r.ok) return;
    CHECK(r.stack_top % 16 == 0);
    uintptr_t p = r.stack_top;
    CHECK(word_at(p) == args.size());
    p += 8;
    for (const auto& s : args) { CHECK(string_at(word_at(p)) == s); p += 8; }
    CHECK(word_at(p) == 0);
    p += 8;
    for (const auto& s : env) { CHECK(string_at(word_at(p)) == s); p += 8; }
    CHECK(word_at(p) == 0);
    p += 8;
    std::map<uint64_t, uint64_t> aux;
    for (; word_at(p) != AT_NULL && p < STACK_TOP; p += 16) aux[word_at(p)] = word_at(p + 8);
    CHECK(aux[AT_PHDR] == BASE + sizeof(Elf64_Ehdr));
    CHECK(aux[AT_PHENT] == sizeof(Elf64_Phdr));
    CHECK(aux[AT_PHNUM] == 2);
    CHECK(aux[AT_PAGESZ] == PAGE);
    CHECK(aux[AT_ENTRY] == BASE + 0x200);
    CHECK(aux[AT_UID] == 1000 && aux[AT_EUID] == 1000);
    CHECK(aux[AT_GID] == 100 && aux[AT_EGID] == 100);
    CHECK(aux.count(AT_SECURE) && aux[AT_SECURE] == 0);
    CHECK(aux[AT_RANDOM] > p);
    CHECK(word_at(aux[AT_RANDOM]) == 0xA7A7A7A7A7A7A7A7ull);
    CHECK(word_at(aux[AT_RANDOM] + 8) == 0xA7A7A7A7A7A7A7A7ull);
    if (args.empty()) CHECK(aux[AT_EXECFN] == 0);
    else CHECK(string_at(aux[AT_EXECFN]) == args[0]);
}

void test_stack() {
    check_stack({}, {});
    check_stack({"hello"}, {});              // odd and even word counts
    check_stack({"hello", "one"}, {});
    check_stack({"hello", "one", ""}, {"HOME=/", "PATH=/bin"});
    check_stack(std::vector<std::string>(40, "argument"), std::vector<std::string>(30, "K=V"));
    check_stack({"hello", std::string(9000, 'x')}, {"A=" + std::string(5000, 'y')});

    const std::string huge(70000, 'z');
    const char* argv[] = {"hello", huge.c_str(), nullptr};
    CHECK(!load(Image(), argv).ok);
}

void test_rejects() {
    const auto refused = [](void (*change)(Image&)) {
        Image image;
        change(image);
        const bool ok = load(image).ok;
        return !ok && pages.empty();   // refused before anything was mapped
    };
    CHECK(refused([](Image& i) { i.eh.e_ident[0] = 0; }));
    CHECK(refused([](Image& i) { i.eh.e_ident[EI_CLASS] = ELFCLASS32; }));
    CHECK(refused([](Image& i) { i.eh.e_machine = EM_AARCH64; }));
    CHECK(refused([](Image& i) { i.eh.e_type = ET_REL; }));
    CHECK(refused([](Image& i) { i.eh.e_phentsize = 32; }));
    CHECK(refused([](Image& i) { i.eh.e_phnum = 0; }));
    CHECK(refused([](Image& i) { i.eh.e_phnum = 0xFFFF; }));
    CHECK(refused([](Image& i) { i.eh.e_phoff = ~0ull - 8; }));
    CHECK(refused([](Image& i) { i.eh.e_entry = BASE + 0x3000; }));           // not executable
    CHECK(refused([](Image& i) { i.eh.e_entry = 0; }));
    CHECK(refused([](Image& i) { i.ph[1].p_filesz = i.ph[1].p_memsz + 1; }));
    CHECK(refused([](Image& i) { i.ph[1].p_offset = ~0ull - 4; }));
    CHECK(refused([](Image& i) { i.ph[1].p_offset = 0x2F01; }));              // one byte short
    CHECK(refused([](Image& i) { i.ph[1].p_vaddr = 0x400000; }));             // stock link address
    CHECK(refused([](Image& i) { i.ph[1].p_vaddr = LIMIT - 0x1000; }));
    CHECK(refused([](Image& i) { i.ph[1].p_memsz = ~0ull; }));                // wraps around

    reset();
    const std::vector<uint8_t> bytes = Image().bytes();
    CHECK(!ProcessVM::load_elf(1, bytes.data(), 63, nullptr, nullptr).ok);
    CHECK(!ProcessVM::load_elf(1, nullptr, 0, nullptr, nullptr).ok);
    CHECK(!load(Image(), nullptr, nullptr, 10).ok);   // out of pages for the stack
    CHECK(!load(Image(), nullptr, nullptr, 66).ok);   // and for the segments
}

void test_dynamic() {
    Image image;
    std::memcpy(image.body.data() + 0x1000, "/lib/ld.so", 11);
    image.add(PT_INTERP, PF_R, 0x1000, BASE + 0x1000, 11, 11);
    image.add(PT_DYNAMIC, PF_R | PF_W, 0x1F80, BASE + 0x2F80, 0x40, 0x40);
    const ProcessVM::LoadResult r = load(image);
    CHECK(r.ok && r.dynamic);
    CHECK(std::string(r.interp) == "/lib/ld.so");
    CHECK(r.dynamic_address == BASE + 0x2F80);
}

} // namespace

int main() {
    test_segments();
    test_shared_page();
    test_stack();
    test_rejects();
    test_dynamic();
    reset();
    std::printf("ELF loader: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
