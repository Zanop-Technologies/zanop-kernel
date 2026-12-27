// SPDX-License-Identifier: AGPL-3.0-or-later
// Host-side tests for the in-kernel .esh script interpreter (src/tools/esh.cpp).
//
// esh.cpp is linked unmodified; the kernel services it uses (FS::, Memory::)
// are replaced here by host versions. Every cases/NAME.esh is run through
// KTools::esh_run_source with a small fake ECMXS command set (echo, pwd, ls,
// cat, fail, ok) and its output compared with cases/NAME.out.
//   cases/NAME.args  (optional) script arguments, one per line
//   cases/NAME.code  (optional) expected exit code (default 0)
// Run as: test_esh <cases-dir>
#include "../../src/tools/esh.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <vector>
#include <algorithm>

// --- host stand-ins for the kernel services esh.cpp links against -------------
namespace {
struct FakeNode { std::string path; bool is_directory; std::string content; };
const FakeNode FAKE_TREE[] = {
    {"/", true, ""},
    {"/hello.txt", false, "hello\nworld\n"},
    {"/dir", true, ""},
    {"/dir/file.txt", false, "data"},
};
std::vector<FakeNode> g_tree;

FakeNode* fake_find(const char* path) {
    for (FakeNode& n : g_tree)
        if (n.path == path) return &n;
    return nullptr;
}
} // namespace

namespace FS {
struct DirectoryEntry {
    char name[48];
    bool is_directory;
};
bool file_size(const char* name, std::size_t& size) {
    size = 0;
    const FakeNode* n = fake_find(name);
    if (!n || n->is_directory) return false;
    size = n->content.size();
    return true;
}
bool read_file(const char* name, unsigned char* buffer, std::size_t capacity,
               std::size_t& bytes_read) {
    bytes_read = 0;
    const FakeNode* n = fake_find(name);
    if (!n || n->is_directory || n->content.size() > capacity) return false;
    std::memcpy(buffer, n->content.data(), n->content.size());
    bytes_read = n->content.size();
    return true;
}
bool is_directory(const char* path) {
    const FakeNode* n = fake_find(path);
    return n && n->is_directory;
}
} // namespace FS

namespace Memory {
void* allocate(unsigned long size, unsigned long) { return std::calloc(1, size); }
void deallocate(void* p) { std::free(p); }
} // namespace Memory

namespace {
std::string g_output;
std::string g_cwd = "/";
void capture(const char* text) { g_output += text; }

// A small ECMXS command set: enough to exercise scripts end to end.
int fake_exec(const char* command, void*) {
    std::string line = command;
    const size_t sp = line.find(' ');
    const std::string cmd = sp == std::string::npos ? line : line.substr(0, sp);
    const std::string args = sp == std::string::npos ? "" : line.substr(sp + 1);
    if (cmd == "echo") { g_output += args; g_output += "\n"; return 0; }
    if (cmd == "pwd") { g_output += g_cwd; g_output += "\n"; return 0; }
    if (cmd == "ls") { g_output += "hello.txt dir\n"; return 0; }
    if (cmd == "cat") {
        FakeNode* n = fake_find(args.c_str());
        if (!n || n->is_directory) { g_output += "cat: file not found\n"; return 1; }
        g_output += n->content;
        return 0;
    }
    if (cmd == "ok") return 0;
    if (cmd == "fail") return 1;
    g_output += "unknown command; type help\n";
    return 1;
}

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
            if (n.size() > 4 && n.compare(n.size() - 4, 4, ".esh") == 0)
                names.push_back(n.substr(0, n.size() - 4));
        }
        closedir(d);
    }
    std::sort(names.begin(), names.end());
    if (names.empty()) {
        std::fprintf(stderr, "no .esh cases in %s\n", dir.c_str());
        return 2;
    }
    int failures = 0;
    for (const std::string& name : names) {
        const std::string base = dir + "/" + name;
        std::string expected, text, source;
        if (!slurp(base + ".out", expected)) {
            std::printf("FAIL %s: missing %s.out\n", name.c_str(), name.c_str());
            ++failures;
            continue;
        }
        if (!slurp(base + ".esh", source)) {
            std::printf("FAIL %s: missing %s.esh\n", name.c_str(), name.c_str());
            ++failures;
            continue;
        }
        int want_code = 0;
        if (slurp(base + ".code", text)) want_code = std::atoi(text.c_str());
        g_tree.assign(std::begin(FAKE_TREE), std::end(FAKE_TREE));
        g_output.clear();
        g_cwd = "/";
        const int code = KTools::esh_run_source(source.c_str(), capture, fake_exec, nullptr);
        if (g_output != expected || code != want_code) {
            ++failures;
            std::printf("FAIL %s (exit %d, want %d)\n--- expected\n%s--- got\n%s---\n",
                        name.c_str(), code, want_code, expected.c_str(), g_output.c_str());
        }
    }
    std::printf("esh: %zu cases, %d failed\n", names.size(), failures);
    return failures ? 1 : 0;
}
