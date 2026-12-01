#pragma once
#include "fatfs/ff.h"

namespace FS::detail {

// Each operation owns its handle. FatFs must not reopen an existing FIL or
// reuse a write-only handle for reading. f_close also flushes pending writes.
inline bool write_all(const char* path, const void* data, UINT size) {
    FIL file{};
    if (f_open(&file, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    UINT written = 0;
    const FRESULT result = size == 0 ? FR_OK : f_write(&file, data, size, &written);
    const FRESULT closed = f_close(&file);
    return result == FR_OK && written == size && closed == FR_OK;
}

inline bool read_all(const char* path, void* buffer, UINT size) {
    FIL file{};
    if (f_open(&file, path, FA_READ) != FR_OK) return false;
    UINT got = 0;
    const FRESULT result = size == 0 ? FR_OK : f_read(&file, buffer, size, &got);
    const FRESULT closed = f_close(&file);
    return result == FR_OK && got == size && closed == FR_OK;
}

} // namespace FS::detail
