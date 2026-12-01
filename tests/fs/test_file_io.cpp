#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "../../src/fs/file_io.hpp"

namespace {
bool active = false;
BYTE mode = 0;
unsigned opens = 0, closes = 0;
bool fail_open = false, fail_io = false, short_io = false, fail_close = false;
unsigned char disk[32]{};
UINT length = 0;
}

extern "C" FRESULT f_open(FIL*, const TCHAR*, BYTE flags) {
    assert(!active);
    ++opens;
    if (fail_open) return FR_DISK_ERR;
    active = true;
    mode = flags;
    if (flags & FA_CREATE_ALWAYS) length = 0;
    return FR_OK;
}
extern "C" FRESULT f_close(FIL*) {
    assert(active);
    active = false;
    ++closes;
    return fail_close ? FR_DISK_ERR : FR_OK;
}
extern "C" FRESULT f_write(FIL*, const void* data, UINT size, UINT* written) {
    assert(active && (mode & FA_WRITE));
    if (fail_io) return FR_DISK_ERR;
    *written = short_io ? size - 1 : size;
    assert(*written <= sizeof(disk));
    std::memcpy(disk, data, *written);
    length = *written;
    return FR_OK;
}
extern "C" FRESULT f_read(FIL*, void* data, UINT size, UINT* got) {
    assert(active && mode == FA_READ);
    if (fail_io) return FR_DISK_ERR;
    *got = short_io ? size - 1 : (size < length ? size : length);
    std::memcpy(data, disk, *got);
    return FR_OK;
}

int main() {
    using namespace FS::detail;
    unsigned char output[4]{};
    for (unsigned i = 0; i < 100; ++i) {
        const unsigned char value[] = {static_cast<unsigned char>(i), 2, 3, 4};
        assert(write_all("PINS.CFG", value, sizeof(value)));
        assert(read_all("PINS.CFG", output, sizeof(output)));
        assert(std::memcmp(value, output, sizeof(value)) == 0);
        assert(!active);
    }
    assert(opens == 200 && closes == 200);
    assert(write_all("PINS.CFG", nullptr, 0));
    assert(read_all("PINS.CFG", output, 0));
    assert(!read_all("PINS.CFG", output, 4));
    fail_open = true;
    assert(!write_all("PINS.CFG", output, 4));
    assert(!read_all("PINS.CFG", output, 4));
    assert(!active && opens == closes + 2);
    fail_open = false;
    fail_io = true;
    assert(!write_all("PINS.CFG", output, 4));
    assert(!read_all("PINS.CFG", output, 4));
    fail_io = false;
    short_io = true;
    assert(!write_all("PINS.CFG", output, 4));
    assert(!read_all("PINS.CFG", output, 4));
    short_io = false;
    fail_close = true;
    assert(!write_all("PINS.CFG", output, 4));
    assert(!read_all("PINS.CFG", output, 4));
    assert(!active && opens == closes + 2);
    std::puts("100 write/read cycles and 9 failure cases passed");
}
