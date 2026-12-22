// SPDX-License-Identifier: AGPL-3.0-or-later
// Host-side tests for the in-kernel Python interpreter (src/tools/kpy.cpp).
//
// kpy.cpp is linked unmodified; the kernel services it uses (FS::, Memory::,
// Terminal::) are replaced here by host versions. Every cases/NAME.py is run
// through KTools::py_main and its output is compared with cases/NAME.out.
//   cases/NAME.in    (optional) lines served to input()
//   cases/NAME.args  (optional) script arguments, one per line
//   cases/NAME.code  (optional) expected exit code (default 0)
// Run as: test_kpy <cases-dir>
#include "../../src/tools/kpy.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <vector>
#include <algorithm>

// --- host stand-ins for the kernel services kpy.cpp links against -------------

namespace FS {
bool file_size(const char* name, unsigned long& size) {
    FILE* f = std::fopen(name, "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    size = static_cast<unsigned long>(std::ftell(f));
    std::fclose(f);
    return true;
}
bool read_file(const char* name, unsigned char* buffer, unsigned long capacity,
               unsigned long& bytes_read) {
    FILE* f = std::fopen(name, "rb");
    if (!f) return false;
    bytes_read = std::fread(buffer, 1, capacity, f);
    std::fclose(f);
    return true;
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
