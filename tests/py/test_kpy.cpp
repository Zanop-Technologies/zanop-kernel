// SPDX-License-Identifier: AGPL-3.0-or-later
// Host-side tests for the in-kernel Python interpreter (src/tools/kpy.cpp).
//
// kpy.cpp is linked unmodified; the kernel services it uses (FS::, Memory::,
// Terminal::, Arch::Timer::) are replaced here by host versions. Every cases/NAME.py is run
// through KTools::py_main and its output is compared with cases/NAME.out.
//   cases/NAME.in    (optional) lines served to input()
//   cases/NAME.args  (optional) script arguments, one per line
//   cases/NAME.code  (optional) expected exit code (default 0)
//   cases/NAME.cwd   (optional) the shell's current directory (default /)
//   cases/NAME.mods/ (optional) .py files placed next to the script, for import
//   cases/NAME.root/ (optional) .py files placed in the root directory
// The script itself is read from the host; every other path a script asks
// about (the os module, open()) is answered from a small tree in memory that
// starts every case as FAKE_TREE. Files a script writes go into that tree;
// /etc refuses writes, like a folder the kernel protects.
// Run as: test_kpy <cases-dir>
#include "../../src/tools/kpy.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <iterator>
#include <string>
#include <vector>
#include <algorithm>

// --- host stand-ins for the kernel services kpy.cpp links against -------------

namespace {
std::string g_script;   // host path of the case being run

// What the kernel filesystem holds, as far as the scripts can tell. Entries
// are listed in the order a directory returns them (not sorted, like a disk).
struct FakeNode { std::string path; bool is_directory; std::string content; };
const FakeNode FAKE_TREE[] = {
    {"/", true, ""},
    {"/home", true, ""},
    {"/etc", true, ""},
    {"/hello.txt", false, "hello\nworld\n"},
    {"/etc/motd", false, "Welcome to Zanop"},
    {"/home/notes.txt", false, "one\ntwo\nthree\n"},
    {"/home/docs", true, ""},
    {"/home/a.py", false, ""},
};
std::vector<FakeNode> g_tree;   // FAKE_TREE plus what the running case wrote

FakeNode* fake_find(const char* path) {
    for (FakeNode& n : g_tree)
        if (n.path == path) return &n;
    return nullptr;
}

// Name of `n` when it sits directly in directory `dir`, else nullptr.
const char* fake_child(const FakeNode& n, const char* dir) {
    const char* path = n.path.c_str();
    size_t len = std::strlen(dir);
    if (len == 1) len = 0;   // "/" is the prefix of "/name" without its slash
    if (std::strncmp(path, dir, len) != 0 || path[len] != '/' || !path[len + 1]) return nullptr;
    const char* name = path + len + 1;
    return std::strchr(name, '/') ? nullptr : name;
}
} // namespace

namespace FS {
// As in src/fs/fs.hpp, which cannot be included next to the host's libc.
struct DirectoryEntry {
    char name[48];
    bool is_directory;
};
bool file_size(const char* name, std::size_t& size) {
    size = 0;
    if (g_script != name) {
        const FakeNode* n = fake_find(name);
        if (!n || n->is_directory) return false;
        size = n->content.size();
        return true;
    }
    FILE* f = std::fopen(name, "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    size = static_cast<std::size_t>(std::ftell(f));
    std::fclose(f);
    return true;
}
bool read_file(const char* name, unsigned char* buffer, std::size_t capacity,
               std::size_t& bytes_read) {
    bytes_read = 0;
    if (g_script != name) {
        const FakeNode* n = fake_find(name);
        if (!n || n->is_directory || n->content.size() > capacity) return false;
        std::memcpy(buffer, n->content.data(), n->content.size());
        bytes_read = n->content.size();
        return true;
    }
    FILE* f = std::fopen(name, "rb");
    if (!f) return false;
    bytes_read = std::fread(buffer, 1, capacity, f);
    std::fclose(f);
    return true;
}
// Replaces the whole file, creating it when its directory exists.
bool write_file(const char* name, const unsigned char* data, std::size_t size) {
    const std::string path = name;
    const size_t slash = path.rfind('/');
    if (slash == std::string::npos) return false;
    const std::string parent = slash == 0 ? "/" : path.substr(0, slash);
    const FakeNode* dir = fake_find(parent.c_str());
    if (!dir || !dir->is_directory || parent == "/etc") return false;
    const std::string content(reinterpret_cast<const char*>(data), size);
    if (FakeNode* n = fake_find(name)) {
        if (n->is_directory) return false;
        n->content = content;
    } else {
        g_tree.push_back({path, false, content});
    }
    return true;
}
bool is_directory(const char* path) {
    const FakeNode* n = fake_find(path);
    return n && n->is_directory;
}
std::size_t directory_entry_count(const char* path) {
    std::size_t count = 0;
    if (is_directory(path))
        for (const FakeNode& n : g_tree) if (fake_child(n, path)) ++count;
    return count;
}
bool directory_entry(const char* path, std::size_t index, DirectoryEntry& entry) {
    if (!is_directory(path)) return false;
    for (const FakeNode& n : g_tree) {
        const char* name = fake_child(n, path);
        if (!name || index-- != 0) continue;
        std::snprintf(entry.name, sizeof(entry.name), "%s", name);
        entry.is_directory = n.is_directory;
        return true;
    }
    return false;
}
} // namespace FS

namespace Memory {
void* allocate(unsigned long size, unsigned long) { return std::calloc(1, size); }
void deallocate(void* p) { std::free(p); }
} // namespace Memory

namespace {
std::vector<std::string> g_input;
size_t g_input_pos = 0;
std::string g_output;
void capture(const char* text) { g_output += text; }
} // namespace

namespace Terminal {
unsigned long read_line(char* buffer, unsigned long capacity) {
    std::string line;
    if (g_input_pos < g_input.size()) line = g_input[g_input_pos++];
    std::strncpy(buffer, line.c_str(), capacity - 1);
    buffer[capacity - 1] = 0;
    return std::strlen(buffer);
}
} // namespace Terminal

// A clock that moves only when a script sleeps, so the cases are repeatable.
// Each run starts at 2023-11-14 22:13:20 UTC.
namespace Arch { namespace Timer {
unsigned long long g_ticks = 1000;
unsigned long long ticks() { return g_ticks; }
unsigned int frequency() { return 250; }
void wait_until(unsigned long long tick) { if (g_ticks < tick) g_ticks = tick; }
unsigned long long unix_time() { return 1700000000; }
} } // namespace Arch::Timer

// --- runner --------------------------------------------------------------------

namespace {

bool slurp(const std::string& path, std::string& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[4096];
    size_t n;
    out.clear();
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    std::fclose(f);
    return true;
}

std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> v;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        v.push_back(text.substr(pos, nl - pos));
        pos = nl + 1;
    }
    return v;
}

// Adds the files in the host directory `from` to the fake tree, under `to`.
void add_files(const std::string& from, const std::string& to) {
    DIR* d = opendir(from.c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        std::string content;
        if (n[0] != '.' && slurp(from + "/" + n, content)) g_tree.push_back({to + "/" + n, false, content});
    }
    closedir(d);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <cases-dir>\n", argv[0]);
        return 2;
    }
    const std::string dir = argv[1];
    std::vector<std::string> names;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n.size() > 3 && n.compare(n.size() - 3, 3, ".py") == 0)
                names.push_back(n.substr(0, n.size() - 3));
        }
        closedir(d);
    }
    std::sort(names.begin(), names.end());
    if (names.empty()) {
        std::fprintf(stderr, "no .py cases in %s\n", dir.c_str());
        return 2;
    }

    int failures = 0;
    for (const std::string& name : names) {
        const std::string base = dir + "/" + name;
        std::string expected, text;
        if (!slurp(base + ".out", expected)) {
            std::printf("FAIL %s: missing %s.out\n", name.c_str(), name.c_str());
            ++failures;
            continue;
        }
        g_input.clear();
        g_input_pos = 0;
        if (slurp(base + ".in", text)) g_input = lines_of(text);
        std::vector<std::string> args = {"py", base + ".py"};
        if (slurp(base + ".args", text))
            for (const std::string& a : lines_of(text)) args.push_back(a);
        int want_code = 0;
        if (slurp(base + ".code", text)) want_code = std::atoi(text.c_str());

        std::string cwd = "/";
        if (slurp(base + ".cwd", text) && !lines_of(text).empty()) cwd = lines_of(text)[0];
        KTools::py_set_cwd(cwd.c_str());
        g_script = args[1];
        g_tree.assign(std::begin(FAKE_TREE), std::end(FAKE_TREE));
        add_files(base + ".mods", dir);
        add_files(base + ".root", "");

        std::vector<const char*> cargv;
        for (const std::string& a : args) cargv.push_back(a.c_str());
        g_output.clear();
        const int code = KTools::py_main(static_cast<int>(cargv.size()), cargv.data(), capture);

        if (g_output != expected || code != want_code) {
            ++failures;
            std::printf("FAIL %s (exit %d, want %d)\n--- expected\n%s--- got\n%s---\n",
                        name.c_str(), code, want_code, expected.c_str(), g_output.c_str());
        }
    }
    std::printf("kpy: %zu cases, %d failed\n", names.size(), failures);
    return failures ? 1 : 0;
}
