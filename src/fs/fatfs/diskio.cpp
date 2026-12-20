/* FatFs disk I/O glue for Zanop OS -- talks to the VFS block-device layer.
 *
 * One logical disk (pdrv 0), backed by whichever VFS block device the FatFs
 * driver (fatfs_vfs.cpp) bound with diskio_bind() before mounting. FatFs
 * sector numbers are relative to that device, whose start_lba (1 for the
 * legacy volume window) the VFS applies, so the boot sector chain at LBA 0 is
 * left alone.
 */
/* C++ headers first (operator new/delete in allocator.hpp must see C++
 * linkage) ... */
#include "../../types.hpp"
#include "../vfs.hpp"
/* ...then re-open extern "C" around the FatFs headers so every FatFs
 * symbol keeps C linkage. Memory allocation operators stay C++ because
 * they were declared before the extern "C" block opened. */
extern "C" {
#include "ff.h"
#include "diskio.h"
}

namespace {

DSTATUS disk_state = STA_NOINIT;
int vfs_device = -1;             // set by diskio_bind() before mount
bool device_bound = false;

// Backing store for DISKIO_RAM_DEVICE (zero-filled .bss, so free in the image).
alignas(16) uint8_t ram_storage[DISKIO_RAM_SECTORS * 512u];

inline bool device_present() { return VFS::block_device(vfs_device) != nullptr; }

inline BYTE status() {
    if (!device_present()) return STA_NOINIT | STA_NODISK;
    disk_state &= ~STA_NODISK;
    const VFS::BlockDevice* device = VFS::block_device(vfs_device);
    if (device->read_only) return disk_state | STA_PROTECT;
    return disk_state;
}

} // namespace

// Called by the FatFs VFS driver before mounting: which block device backs
// pdrv 0.
void diskio_bind(int device_id) {
    vfs_device = device_id;
}

int ramdisk_read(unsigned int lba, unsigned int count, unsigned char* buff) {
    if (lba + count > DISKIO_RAM_SECTORS || lba + count < lba) return 0;
    const uint8_t* from = ram_storage + static_cast<size_t>(lba) * 512u;
    for (size_t i = 0; i < static_cast<size_t>(count) * 512u; ++i) buff[i] = from[i];
    return 1;
}

int ramdisk_write(unsigned int lba, unsigned int count, const unsigned char* buff) {
    if (lba + count > DISKIO_RAM_SECTORS || lba + count < lba) return 0;
    uint8_t* to = ram_storage + static_cast<size_t>(lba) * 512u;
    for (size_t i = 0; i < static_cast<size_t>(count) * 512u; ++i) to[i] = buff[i];
    return 1;
}

// Re-run initialization on the next disk_initialize (e.g. after format()).
void diskio_reset() {
    device_bound = false;
    disk_state = STA_NOINIT;
}

extern "C" {

DSTATUS disk_initialize(BYTE pdrv) {
    if (pdrv != 0) return STA_NOINIT;
    if (!device_present()) return STA_NOINIT | STA_NODISK;
    device_bound = true;
    disk_state &= ~(STA_NOINIT | STA_NODISK);
    return status();
}

DSTATUS disk_status(BYTE pdrv) {
    if (pdrv != 0) return STA_NOINIT | STA_NODISK;
    return status();
}

DRESULT disk_read(BYTE pdrv, BYTE* buff, LBA_t sector, UINT count) {
    if (pdrv != 0 || !device_bound) return RES_NOTRDY;
    if (!VFS::device_read(vfs_device, sector, count, buff)) return RES_ERROR;
    return RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE* buff, LBA_t sector, UINT count) {
    if (pdrv != 0 || !device_bound) return RES_NOTRDY;
    if (VFS::block_device(vfs_device) == nullptr) return RES_NOTRDY;
    if (VFS::block_device(vfs_device)->read_only) return RES_WRPRT;
    if (!VFS::device_write(vfs_device, sector, count, buff)) return RES_ERROR;
    return RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void* buff) {
    if (pdrv != 0 || !device_bound) return RES_NOTRDY;
    const VFS::BlockDevice* device = VFS::block_device(vfs_device);
    if (device == nullptr) return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC:
        return RES_OK; // block drivers write synchronously
    case GET_SECTOR_COUNT:
        if (buff == nullptr || device->sector_count > 0xFFFFFFFFull) return RES_PARERR;
        *static_cast<LBA_t*>(buff) = static_cast<LBA_t>(device->sector_count);
        return RES_OK;
    case GET_SECTOR_SIZE:
        if (buff == nullptr || device->sector_size > 0xFFFFu) return RES_PARERR;
        *static_cast<WORD*>(buff) = static_cast<WORD>(device->sector_size);
        return RES_OK;
    case GET_BLOCK_SIZE:
        if (buff == nullptr) return RES_PARERR;
        *static_cast<DWORD*>(buff) = 1;
        return RES_OK;
    default:
        return RES_PARERR;
    }
}

} // extern "C"
