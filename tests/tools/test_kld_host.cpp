// Host-side harness for the in-kernel linker: compiles the same kld.cpp and
// kmake.cpp used by the kernel, with a tiny FS:: shim over real host files.
// Verifies the linker produces a runnable ELF and that make_main drives it.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#define max_align_t host_max_align_t
#include <string>
#include <vector>
#undef max_align_t
#include <unistd.h>
#include <sys/wait.h>
#include <cstdio>

// --- types.hpp shim ----------------------------------------------------------
// kld.cpp includes ../types.hpp; provide it via -Isrc trick? We instead
// pre-include nothing and let the real src/types.hpp compile (it is
// freestanding-compatible). Only Memory:: needs shimming. The include path
// is supplied with -Isrc (or -I../zanop-kernel/src from a distro layout).

#include "types.hpp"

namespace Memory {
void* allocate(size_t size, size_t align = 16) {
    (void)align;
    return malloc(size);
}
void deallocate(void* p) { free(p); }
}

// --- FS shim -----------------------------------------------------------------
namespace FS {
struct File {
    std::vector<uint8_t> data;
};
std::vector<std::pair<std::string, File>> files;

bool file_size(const char* name, size_t& size) {
    for (auto& f : files)
        if (f.first == name) { size = f.second.data.size(); return true; }
    return false;
}
bool read_file(const char* name, uint8_t* buffer, size_t capacity, size_t& bytes_read) {
    for (auto& f : files)
        if (f.first == name) {
            bytes_read = std::min(capacity, f.second.data.size());
            for (size_t i = 0; i < bytes_read; ++i) buffer[i] = f.second.data[i];
            return true;
        }
    return false;
}
bool write_file(const char* name, const uint8_t* data, size_t size) {
    for (auto& f : files)
        if (f.first == name) {
            f.second.data.assign(data, data + size);
            return true;
        }
    files.push_back({name, File{std::vector<uint8_t>(data, data + size)}});
    return true;
}
bool is_mounted() { return true; }
bool unmount() { return true; }
} // namespace FS

#include "tools/kld.hpp"
#include "tools/kmake.hpp"

static void print(const char* s) { fputs(s, stdout); }

// Runs a linked ELF image by writing it to disk and execing it directly.
static int run_elf(const char* path) {
    pid_t pid = fork();
    if (pid == 0) { execl(path, path, (char*)nullptr); _exit(127); }
    int status = 1;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

int main(int argc, char** argv) {
    const bool make_mode = argc >= 3 && strcmp(argv[1], "--make") == 0;
    if (argc < 3) {
        fprintf(stderr, "usage: %s [--make <Makefile>] <out> <in.o>...\n", argv[0]);
        return 2;
    }
    // Load the input objects (and, in make mode, the Makefile) into the FS.
    for (int i = make_mode ? 2 : 2; i < argc; ++i) {
        FILE* f = fopen(argv[i], "rb");
        if (!f) { perror(argv[i]); return 2; }
        FS::File file;
        uint8_t buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
            file.data.insert(file.data.end(), buf, buf + n);
        fclose(f);
        FS::files.push_back({argv[i], std::move(file)});
    }

    if (make_mode) {
        const char* mk[2] = {"make", nullptr};
        return KTools::make_main(1, mk, print);
    }

    // Direct linker mode: argv[1] is the output name, the rest the inputs.
    const char* ld_argv[64];
    int la = 0;
    ld_argv[la++] = "ld";
    ld_argv[la++] = "-o";
    ld_argv[la++] = argv[1];
    for (int i = 2; i < argc; ++i) ld_argv[la++] = argv[i];
    const int rc = KTools::ld_main(la, ld_argv, print);
    if (rc != 0) { fprintf(stderr, "ld failed\n"); return 1; }

    // Write the linked image to the host filesystem and run it.
    for (auto& f : FS::files) {
        if (f.first != argv[1]) continue;
        FILE* out = fopen("linked_prog", "wb");
        fwrite(f.second.data.data(), 1, f.second.data.size(), out);
        fclose(out);
    }
    chmod("linked_prog", 0755);
    return run_elf("linked_prog");
}
