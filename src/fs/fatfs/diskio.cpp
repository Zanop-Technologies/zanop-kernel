/* FatFs disk I/O glue for Zanop OS -- talks to the ATA driver.
 *
 * One logical disk (pdrv 0) backed by the first ATA device. The FAT volume
 * starts at an offset so the boot sector chain is left alone (fs.cpp sets
 * it via diskio_bind before mounting).
 */
/* C++ headers first (operator new/delete in allocator.hpp must see C++
 * linkage) ... */
#include "../../drivers/ata.hpp"
#include "../../drivers/serial.hpp"
/* ...then re-open extern "C" around the FatFs headers so every FatFs
 * symbol keeps C linkage. Memory allocation operators stay C++ because
 * they were declared before the extern "C" block opened. */
extern "C" {
#include "ff.h"
#include "diskio.h"
}

namespace {

DSTATUS disk_state = STA_NOINIT;
uint32_t ata_device = 0;
uint32_t volume_start_lba = 1;   // set by diskio_bind() before mount
bool    device_bound = false;

// Backing store for DISKIO_RAM_DEVICE (zero-filled .bss, so free in the image).
alignas(16) uint8_t ram_storage[DISKIO_RAM_SECTORS * 512u];

inline bool device_present() {
    return ata_device == DISKIO_RAM_DEVICE || Drivers::ATA::device_info(ata_device) != nullptr;
}

bool read_device(uint32_t lba, UINT count, BYTE* buff) {
    if (ata_device == DISKIO_RAM_DEVICE) return ramdisk_read(lba, count, buff) != 0;
    return Drivers::ATA::read_sectors(ata_device, lba, static_cast<uint8_t>(count), buff);
}

bool write_device(uint32_t lba, UINT count, const BYTE* buff) {
    if (ata_device == DISKIO_RAM_DEVICE) return ramdisk_write(lba, count, buff) != 0;
    return Drivers::ATA::write_sectors(ata_device, lba, static_cast<uint8_t>(count), buff);
}

inline BYTE status() {
    if (!device_present()) return STA_NOINIT | STA_NODISK;
    disk_state &= ~STA_NODISK;
    return disk_state;
}

} // namespace

// Called by fs.cpp before mounting: which ATA device to back pdrv 0 with
// and where the FAT volume begins on it.
void diskio_bind(uint32_t device, uint32_t start_lba) {
    ata_device = device;
    volume_start_lba = start_lba;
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
    if (!read_device(static_cast<uint32_t>(sector) + volume_start_lba, count, buff)) return RES_ERROR;
    return RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE* buff, LBA_t sector, UINT count) {
    if (pdrv != 0 || !device_bound) return RES_NOTRDY;
    if (!write_device(static_cast<uint32_t>(sector) + volume_start_lba, count, buff)) return RES_ERROR;
    return RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void* buff) {
    if (pdrv != 0 || !device_bound) return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC:
        return RES_OK; // ATA driver writes synchronously
    default:
        return RES_PARERR; // GET_SECTOR_COUNT etc. only needed by f_mkfs
    }
}

} // extern "C"
